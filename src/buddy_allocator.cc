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
#include <numeric>
#include <stdexcept>

#include "util/bits.h"

namespace
{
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

champsim::buddy_allocator::buddy_allocator(page_number begin, page_number end, std::optional<uint64_t> seed_, const std::vector<data::bytes>& page_sizes,
                                           std::size_t num_slots, std::size_t min_slots)
    : seed(seed_.value_or(0))
{
  if (!is_power_of_2(num_slots) || !is_power_of_2(min_slots)) {
    throw std::invalid_argument{"The number of slots must be a power of two"};
  }

  auto first = begin.to<uint64_t>();
  const auto last = std::max(first, end.to<uint64_t>());
  tables.resize(lg2(std::max<uint64_t>(last, 1)) + 1);
  for (std::size_t order = 0; order < std::size(tables); ++order) {
    const bool has_pages = std::any_of(std::begin(page_sizes), std::end(page_sizes), [order](auto size) { return order_of(size) == order; });
    tables[order].slots.resize(order == 0 ? num_slots : std::max<std::size_t>(std::size(tables[order - 1].slots) / 2, has_pages ? min_slots : 1));
    tables[order].num_splits.resize(std::size(tables[order].slots));
    tables[order].num_choices = !has_pages ? 1 : (order == 0 ? 16 : 4);
  }

  // Cover the memory with the largest aligned blocks that fit
  while (first < last) {
    std::size_t order = lg2(last - first);
    while (first % (1ull << order) != 0) {
      --order;
    }
    remainder.emplace_back(page_number{first}, order);
    first += 1ull << order;
  }

  // The first pages of the memory are often missing, so there are smaller blocks next to them. If these were used first, the pages would be there with each
  // seed.
  if (seed != 0 && !std::empty(remainder)) {
    const auto largest = std::max_element(std::begin(remainder), std::end(remainder), [](const auto& x, const auto& y) { return x.second < y.second; });
    insert(number_of(largest->first, largest->second), largest->second);
    remainder.erase(largest);
  } else {
    insert_remainder();
  }
}

template <typename... Values>
uint64_t champsim::buddy_allocator::hash_of(Values... values) const
{
  auto result = hash(seed);
  ((result = hash(result ^ uint64_t{values})), ...);
  return result;
}

// Whether the upper half of this block comes first
bool champsim::buddy_allocator::is_swapped(uint64_t block, std::size_t order) const { return seed != 0 && hash_of(order, block) % 2 == 1; }

// Both of these begin with the largest block, and go down to the half, the quarter, and so on, that contains the page
uint64_t champsim::buddy_allocator::number_of(page_number page, std::size_t order) const
{
  auto result = page.to<uint64_t>() >> (std::size(tables) - 1);
  for (auto i = std::size(tables) - 1; i > order; --i) {
    const bool is_upper = (page.to<uint64_t>() >> (i - 1)) % 2 == 1;
    result = 2 * result + (is_upper != is_swapped(result, i) ? 1 : 0);
  }
  return result;
}

champsim::page_number champsim::buddy_allocator::page_of(uint64_t block, std::size_t order) const
{
  auto result = block >> (std::size(tables) - 1 - order);
  for (auto i = std::size(tables) - 1; i > order; --i) {
    const bool is_second = (block >> (i - 1 - order)) % 2 == 1;
    result = 2 * result + (is_second != is_swapped(block >> (i - order), i) ? 1 : 0);
  }
  return page_number{result << order};
}

// The next larger block that is split for this slot. The slots of the larger blocks are used in turn if there are more of them than pairs of slots.
uint64_t champsim::buddy_allocator::next_split(std::size_t slot, std::size_t order) const
{
  const auto num_pairs = std::max<std::size_t>(std::size(tables[order].slots) / 2, 1);
  return slot / 2 + num_pairs * tables[order].num_splits[slot / 2];
}

bool champsim::buddy_allocator::can_split_for(std::size_t slot, std::size_t order) const
{
  while (order + 1 < std::size(tables)) {
    slot = next_split(slot, order) % std::size(tables[order + 1].slots);
    ++order;
    if (!std::empty(tables[order].slots[slot])) {
      return true;
    }
  }
  return false;
}

// Split a larger block. If the memory is almost full, its halves can be in other slots.
bool champsim::buddy_allocator::split_for(std::size_t& slot, std::size_t order)
{
  if (order + 1 == std::size(tables)) {
    return false;
  }
  const auto index = next_split(slot, order);
  const auto num_larger = std::size(tables[order + 1].slots);
  const auto larger_block = take(index % num_larger, seed != 0 ? hash_of(order + 1, index) : index / num_larger, order + 1);
  if (!larger_block.has_value()) {
    return false;
  }
  ++tables[order].num_splits[slot / 2];
  insert(*larger_block * 2, order);
  insert(*larger_block * 2 + 1, order);
  slot = (*larger_block * 2 + slot % 2) % std::size(tables[order].slots);
  return true;
}

// Remove the block that matches the request best from the choices in this slot. Without a seed, this is the one with the next address.
std::optional<uint64_t> champsim::buddy_allocator::take(std::size_t slot, uint64_t request, std::size_t order)
{
  auto& [slots, num_splits, num_choices] = tables[order];
  while (std::size(slots[slot]) < num_choices && can_split_for(slot, order)) {
    split_for(slot, order);
  }

  if (std::empty(slots[slot])) { // The memory is almost full. Use the next slot that is not empty.
    const auto has_block = [](const auto& x) {
      return !std::empty(x);
    };
    const auto start = std::next(std::begin(slots), static_cast<std::ptrdiff_t>(slot));
    auto found = std::find_if(start, std::end(slots), has_block);
    if (found == std::end(slots)) {
      found = std::find_if(std::begin(slots), start, has_block);
    }
    slot = static_cast<std::size_t>(std::distance(std::begin(slots), found));
    if (std::empty(slots[slot]) && !split_for(slot, order)) {
      return std::nullopt;
    }
  }

  const auto difference = [this, request, num_slots = std::size(slots)](uint64_t block) {
    return seed != 0 ? hash(request ^ hash(block)) : request ^ (block / num_slots);
  };
  const auto best =
      std::min_element(std::cbegin(slots[slot]), end_of_choices(slot, order), [difference](auto x, auto y) { return difference(x) < difference(y); });
  const auto block = *best;
  slots[slot].erase(best);
  num_free -= 1ull << order;
  return block;
}

void champsim::buddy_allocator::insert(uint64_t block, std::size_t order)
{
  tables[order].slots[block % std::size(tables[order].slots)].push_back(block);
  num_free += 1ull << order;
}

void champsim::buddy_allocator::insert_remainder()
{
  for (const auto& [page, order] : remainder) {
    insert(number_of(page, order), order);
  }
  remainder.clear();
}

// Remove this block if it is free
bool champsim::buddy_allocator::remove(uint64_t block, std::size_t order)
{
  auto& slot = tables[order].slots[block % std::size(tables[order].slots)];
  const auto found = std::find(std::begin(slot), std::end(slot), block);
  if (found == std::end(slot)) {
    return false;
  }
  slot.erase(found);
  num_free -= 1ull << order;
  return true;
}

champsim::buddy_allocator::iterator champsim::buddy_allocator::end_of_choices(std::size_t slot, std::size_t order) const
{
  const auto& [slots, num_splits, num_choices] = tables[order];
  return std::next(std::begin(slots[slot]), static_cast<std::ptrdiff_t>(std::min(std::size(slots[slot]), num_choices)));
}

// Whether this block, or each of its parts, is free. If the choices are kept, these do not count.
bool champsim::buddy_allocator::is_free(uint64_t block, std::size_t order, bool keep_choices) const
{
  const auto index = block % std::size(tables[order].slots);
  const auto& slot = tables[order].slots[index];
  const auto first = keep_choices ? end_of_choices(index, order) : std::begin(slot);
  return std::find(first, std::end(slot), block) != std::end(slot)
         || (order > 0 && is_free(2 * block, order - 1, keep_choices) && is_free(2 * block + 1, order - 1, keep_choices));
}

// Remove this block, or each of its parts
void champsim::buddy_allocator::remove_parts(uint64_t block, std::size_t order)
{
  if (!remove(block, order)) {
    remove_parts(2 * block, order - 1);
    remove_parts(2 * block + 1, order - 1);
  }
}

// Merge smaller blocks into one for this slot
bool champsim::buddy_allocator::merge_for(std::size_t slot, std::size_t order, bool keep_choices)
{
  for (std::size_t i = order; i > 0; --i) {
    const auto num_parts = 1ull << (order - i + 1);
    const auto part_slot = slot * num_parts % std::size(tables[i - 1].slots);
    const auto& first_parts = tables[i - 1].slots[part_slot];
    const auto first = keep_choices ? end_of_choices(part_slot, i - 1) : std::begin(first_parts);
    const auto found = std::find_if(first, std::end(first_parts), [this, slot, order, num_parts, keep_choices](auto x) {
      return x % num_parts == 0 && x / num_parts % std::size(tables[order].slots) == slot && is_free(x / num_parts, order, keep_choices);
    });
    if (found != std::end(first_parts)) {
      const auto block = *found / num_parts;
      remove_parts(block, order);
      insert(block, order);
      return true;
    }
  }
  return false;
}

std::optional<champsim::page_number> champsim::buddy_allocator::allocate(data::bytes size, owner page)
{
  const auto order = order_of(size);
  if (order >= std::size(tables)) {
    return std::nullopt;
  }

  // Neighboring pages use different slots. The page prefers the blocks that are similar to the request.
  const auto num_slots = std::size(tables[order].slots);
  auto slot = page.index % num_slots;
  auto request = page.index / num_slots;
  if (seed != 0) {
    request = hash_of(order, page.address_space, page.level, page.index);
    slot = (slot ^ hash_of(order, page.address_space, page.level, page.index / num_slots)) % num_slots;
    for (std::size_t i = 0; i < 3; ++i) { // Each step maps every slot to a different one
      slot = (slot * (hash_of(order, i) | 1) + (hash_of(order, i) >> 32)) % num_slots;
      slot ^= slot >> (lg2(num_slots) / 2 + 1);
    }
  }

  while (std::size(tables[order].slots[slot]) < tables[order].num_choices && merge_for(slot, order, true)) {
  }
  if (!can_split_for(slot, order)) {
    insert_remainder();
  }
  auto block = take(slot, request, order);
  for (std::size_t i = 0; i < num_slots && !block.has_value(); ++i) { // The memory is almost full
    if (merge_for(i, order, false)) {
      block = take(i, request, order);
    }
  }
  if (!block.has_value()) {
    return std::nullopt;
  }
  return page_of(*block, order);
}

void champsim::buddy_allocator::release(page_number page, data::bytes size)
{
  const auto order = order_of(size);
  insert(number_of(page, order), order);
}

std::size_t champsim::buddy_allocator::available_pages() const
{
  return std::accumulate(std::begin(remainder), std::end(remainder), num_free, [](auto sum, const auto& x) { return sum + (1ull << x.second); });
}
