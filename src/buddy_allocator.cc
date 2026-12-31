/*
 *    Copyright 2023 The ChampSim Contributors
 *
 * Licensed under the Apache License, Version 2.0 (the "License");
 * you may not use this file except in compliance with the License.
 * You may obtain a copy of the License at
 *
 * http://www.apache.org/licenses/LICENSE-2.0
 *
 * Unless required by applicable law or agreed to in writing, software
 * distributed under the License is distributed on an "AS IS" BASIS,
 * WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
 * See the License for the specific language governing permissions and
 * limitations under the License.
 */

#include "buddy_allocator.h"

#include <algorithm>
#include <stdexcept>

#include "util/bits.h"

namespace
{
constexpr auto pages_in(std::size_t order) { return champsim::page_number::difference_type{1} << order; }

bool is_aligned(champsim::page_number block, std::size_t order) { return block.slice_lower(champsim::data::bits{order}).to<uint64_t>() == 0; }

std::size_t order_of(champsim::data::bytes size)
{
  if (size < champsim::data::bytes{PAGE_SIZE} || !champsim::is_power_of_2(size.count())) {
    throw std::invalid_argument{"The size of a block must be a power of two, and at least one page"};
  }
  return champsim::lg2(size.count()) - LOG2_PAGE_SIZE;
}

// SplitMix64. This is the same with each compiler and standard library, unlike std::hash.
constexpr uint64_t hash(uint64_t value)
{
  value += 0x9e3779b97f4a7c15;
  value = (value ^ (value >> 30)) * 0xbf58476d1ce4e5b9;
  value = (value ^ (value >> 27)) * 0x94d049bb133111eb;
  return value ^ (value >> 31);
}
} // namespace

champsim::buddy_allocator::buddy_allocator(page_number begin, page_number end, std::optional<uint64_t> seed_, std::size_t min_blocks_)
    : seed(seed_), min_blocks(min_blocks_), num_free(begin < end ? uoffset(begin, end) : 0)
{
  // Cover the memory with the largest aligned blocks that fit
  while (begin < end) {
    std::size_t order = lg2(uoffset(begin, end));
    while (!is_aligned(begin, order)) {
      --order;
    }
    if (order >= std::size(free_blocks)) {
      free_blocks.resize(order + 1);
    }
    free_blocks[order].insert(entry(begin));
    begin += pages_in(order);
  }
}

// Without a seed, all positions are 0. The blocks are then sorted by their address, and the first one is used.
template <typename... Values>
uint64_t champsim::buddy_allocator::position(use kind, Values... values) const
{
  if (!seed.has_value()) {
    return 0;
  }
  auto result = hash(hash(*seed) + static_cast<uint64_t>(kind));
  ((result = hash(result ^ uint64_t{values})), ...);
  return result;
}

champsim::buddy_allocator::free_list::value_type champsim::buddy_allocator::entry(page_number block) const
{
  return {position(use::BLOCK, block.to<uint64_t>()), block};
}

// Remove the first block at or after this position from the list
champsim::page_number champsim::buddy_allocator::take(std::size_t order, uint64_t pos)
{
  auto& list = free_blocks[order];
  auto found = list.lower_bound({pos, page_number{}});
  if (found == std::end(list)) {
    found = std::begin(list);
  }
  const auto block = found->second;
  list.erase(found);
  return block;
}

// Break the smallest larger block down into blocks of this order
bool champsim::buddy_allocator::split_larger_block(std::size_t order)
{
  auto n = order + 1;
  while (n < std::size(free_blocks) && std::empty(free_blocks[n])) {
    ++n;
  }
  if (n >= std::size(free_blocks)) {
    return false;
  }

  const auto pos = position(use::SPLIT, ++num_splits);
  auto block = take(n, pos);
  for (; n > order + 1 && (1ull << (n - order)) > min_blocks; --n) { // only use one half if there are more blocks in it than needed
    const auto upper_half = block + pages_in(n - 1);
    const bool use_upper_half = (pos >> n) % 2 == 1;
    free_blocks[n - 1].insert(entry(use_upper_half ? block : upper_half));
    block = use_upper_half ? upper_half : block;
  }
  for (const auto end = block + pages_in(n); block < end; block += pages_in(order)) {
    free_blocks[order].insert(entry(block));
  }
  return true;
}

// Merge pairs of smaller blocks until they have this order. The smaller lists keep enough blocks, unless there is no block of this order at all.
bool champsim::buddy_allocator::merge_smaller_blocks(std::size_t order)
{
  const auto num_before = std::size(free_blocks[order]);
  const auto min_smaller = num_before > 0 ? min_blocks : 0;
  for (std::size_t n = 0; n < order; ++n) {
    auto& list = free_blocks[n];
    std::vector<page_number> pairs{};
    for (const auto& [pos, block] : list) {
      if (is_aligned(block, n + 1) && list.count(entry(block + pages_in(n))) > 0) {
        pairs.push_back(block);
      }
    }
    for (auto it = std::begin(pairs); it != std::end(pairs) && std::size(list) > min_smaller; ++it) {
      list.erase(entry(*it));
      list.erase(entry(*it + pages_in(n)));
      free_blocks[n + 1].insert(entry(*it));
    }
  }
  return std::size(free_blocks[order]) > num_before;
}

std::optional<champsim::page_number> champsim::buddy_allocator::allocate(data::bytes size, owner page)
{
  const auto order = order_of(size);
  if (order >= std::size(free_blocks)) {
    return std::nullopt;
  }
  while (std::size(free_blocks[order]) <= min_blocks && (split_larger_block(order) || merge_smaller_blocks(order))) {
  }
  if (std::empty(free_blocks[order])) {
    return std::nullopt;
  }
  num_free -= 1ull << order;
  return take(order, position(use::PAGE, page.address_space, page.level, page.first_vpage.to<uint64_t>()));
}

void champsim::buddy_allocator::release(page_number block, data::bytes size)
{
  auto order = order_of(size);
  num_free += 1ull << order;
  for (; order + 1 < std::size(free_blocks) && std::size(free_blocks[order]) > min_blocks; ++order) {
    const auto buddy = is_aligned(block, order + 1) ? block + pages_in(order) : block - pages_in(order);
    if (free_blocks[order].erase(entry(buddy)) == 0) {
      break;
    }
    block = std::min(block, buddy);
  }
  free_blocks[order].insert(entry(block));
}

std::size_t champsim::buddy_allocator::available_pages() const { return num_free; }
