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
#include <iterator>
#include <stdexcept>

#include "util/bits.h"

namespace
{
constexpr auto pages_in(std::size_t order) { return champsim::page_number::difference_type{1} << order; }

bool is_aligned(champsim::page_number block, std::size_t order) { return block.slice_lower(champsim::data::bits{order}).to<uint64_t>() == 0; }

// The other half of the block of the next larger size
champsim::page_number buddy_of(champsim::page_number block, std::size_t order)
{
  return is_aligned(block, order + 1) ? block + pages_in(order) : block - pages_in(order);
}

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

champsim::buddy_allocator::buddy_allocator(page_number begin, page_number end, std::optional<uint64_t> seed_, std::size_t num_queues_)
    : seed(seed_), num_queues(seed_.has_value() ? num_queues_ : 1), num_free(begin < end ? uoffset(begin, end) : 0)
{
  if (!is_power_of_2(num_queues_)) {
    throw std::invalid_argument{"The number of queues must be a power of two"};
  }

  // Cover the memory with the largest aligned blocks that fit
  while (begin < end) {
    std::size_t order = lg2(uoffset(begin, end));
    while (!is_aligned(begin, order)) {
      --order;
    }
    if (order >= std::size(free_blocks)) {
      free_blocks.resize(order + 1);
    }
    insert(begin, order);
    begin += pages_in(order);
  }
}

template <typename... Values>
uint64_t champsim::buddy_allocator::hash_of(use kind, Values... values) const
{
  if (!seed.has_value()) {
    return 0;
  }
  auto result = hash(hash(*seed) + static_cast<uint64_t>(kind));
  ((result = hash(result ^ uint64_t{values})), ...);
  return result;
}

// Neighboring blocks are in different queues, and the queues of a block and its buddy only differ in the last bit
uint64_t champsim::buddy_allocator::queue_of(page_number block, std::size_t order) const
{
  const auto index = block.to<uint64_t>() >> order;
  return (index ^ hash_of(use::BLOCK, index / num_queues)) % num_queues;
}

void champsim::buddy_allocator::insert(page_number block, std::size_t order)
{
  auto& queue = free_blocks[order].queues[queue_of(block, order)];
  queue.insert(std::upper_bound(std::begin(queue), std::end(queue), block), block);
}

// Remove this block if it is free
bool champsim::buddy_allocator::remove(page_number block, std::size_t order)
{
  auto& queues = free_blocks[order].queues;
  const auto found = queues.find(queue_of(block, order));
  if (found == std::end(queues)) {
    return false;
  }
  auto& queue = found->second;
  const auto it = std::lower_bound(std::begin(queue), std::end(queue), block);
  if (it == std::end(queue) || *it != block) {
    return false;
  }
  queue.erase(it);
  if (std::empty(queue)) {
    queues.erase(found);
  }
  return true;
}

// Remove the block that matches this hash best. If the queue is empty, the next one is used.
champsim::page_number champsim::buddy_allocator::take(std::size_t order, uint64_t user_hash)
{
  const auto& queues = free_blocks[order].queues;
  auto found = queues.lower_bound(user_hash % num_queues);
  if (found == std::end(queues)) {
    found = std::begin(queues);
  }
  const auto& queue = found->second;
  auto block = queue.front(); // without a seed, the lowest address
  if (seed.has_value()) {
    const auto match = [user_hash](page_number x) {
      return hash(user_hash ^ x.to<uint64_t>());
    };
    block = *std::min_element(std::begin(queue), std::end(queue), [match](auto x, auto y) { return match(x) < match(y); });
  }
  remove(block, order);
  return block;
}

// Break a larger block down into blocks of this order
bool champsim::buddy_allocator::split_larger_block(std::size_t order)
{
  const auto find_larger = [this](std::size_t n) {
    while (n < std::size(free_blocks) && std::empty(free_blocks[n].queues)) {
      ++n;
    }
    return n;
  };
  auto n = find_larger(std::max(order + 1, order + lg2(num_queues))); // has a block for every queue
  if (n >= std::size(free_blocks)) {
    n = find_larger(order + 1);
  }
  if (n >= std::size(free_blocks)) {
    return false;
  }

  const auto refill_hash = hash_of(use::REFILL, uint64_t{order}, ++free_blocks[order].num_refills);
  auto block = take(n, refill_hash);
  for (; n > order + 1 && (1ull << (n - order)) > num_queues; --n) { // only use one half if there are more blocks in it than queues
    const auto upper_half = block + pages_in(n - 1);
    const bool use_upper_half = (refill_hash >> n) % 2 == 1;
    insert(use_upper_half ? block : upper_half, n - 1);
    block = use_upper_half ? upper_half : block;
  }
  for (const auto end = block + pages_in(n); block < end; block += pages_in(order)) {
    insert(block, order);
  }
  return true;
}

// Merge pairs of smaller blocks until they have this order
void champsim::buddy_allocator::merge_smaller_blocks(std::size_t order)
{
  for (std::size_t n = 0; n < order; ++n) {
    std::vector<page_number> lower_halves{};
    for (const auto& [index, queue] : free_blocks[n].queues) {
      std::copy_if(std::begin(queue), std::end(queue), std::back_inserter(lower_halves), [n](auto block) { return is_aligned(block, n + 1); });
    }
    for (auto block : lower_halves) {
      if (remove(buddy_of(block, n), n)) {
        remove(block, n);
        insert(block, n + 1);
      }
    }
  }
}

std::optional<champsim::page_number> champsim::buddy_allocator::allocate(data::bytes size, owner page)
{
  const auto order = order_of(size);
  if (order >= std::size(free_blocks)) {
    return std::nullopt;
  }
  const auto& queues = free_blocks[order].queues;
  const auto page_hash = hash_of(use::PAGE, page.address_space, page.level, page.first_vpage.to<uint64_t>());
  while (queues.count(page_hash % num_queues) == 0 && split_larger_block(order)) {
  }
  if (std::empty(queues)) {
    merge_smaller_blocks(order);
  }
  if (std::empty(queues)) {
    return std::nullopt;
  }
  num_free -= 1ull << order;
  return take(order, page_hash);
}

void champsim::buddy_allocator::release(page_number block, data::bytes size)
{
  auto order = order_of(size);
  num_free += 1ull << order;
  while (order + 1 < std::size(free_blocks) && remove(buddy_of(block, order), order)) {
    block = std::min(block, buddy_of(block, order));
    ++order;
  }
  insert(block, order);
}

std::size_t champsim::buddy_allocator::available_pages() const { return num_free; }
