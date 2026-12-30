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

#include "page_table.h"

#include <algorithm>
#include <bitset>
#include <cassert>
#include <stdexcept>

#include "util/bits.h"

namespace
{
constexpr std::size_t WORD_BITS = 64;
std::size_t count_bits(uint64_t word) { return std::bitset<WORD_BITS>{word}.count(); }
} // namespace

champsim::page_table::node::node(std::size_t max_entries) : in_use((max_entries + WORD_BITS - 1) / WORD_BITS) {}

bool champsim::page_table::node::has(std::size_t index) const { return (in_use[index / WORD_BITS] >> (index % WORD_BITS)) % 2 == 1; }

// The number of entries in use before this one
std::size_t champsim::page_table::node::position(std::size_t index) const
{
  std::size_t result = 0;
  for (std::size_t i = 0; i < index / WORD_BITS; ++i) {
    result += count_bits(in_use[i]);
  }
  return result + count_bits(in_use[index / WORD_BITS] & ((1ull << (index % WORD_BITS)) - 1));
}

void champsim::page_table::node::insert(std::size_t index, entry value)
{
  if (std::size(entries) == entries.capacity()) {
    entries.reserve(std::size(entries) + std::size(entries) / 4 + 1); // most nodes do not grow much, so do not double the size
  }
  entries.insert(std::next(std::begin(entries), static_cast<long>(position(index))), value);
  in_use[index / WORD_BITS] |= 1ull << (index % WORD_BITS);
}

champsim::page_table::page_table(std::size_t entries_per_node, std::size_t min_levels) : index_bits(lg2(entries_per_node))
{
  const auto page_number_bits = WORD_BITS - LOG2_PAGE_SIZE;
  num_levels = std::max(min_levels, (page_number_bits + index_bits - 1) / index_bits);
  nodes.emplace_back(1ull << index_bits);
}

std::size_t champsim::page_table::index(page_number vpage, std::size_t level) const
{
  return (vpage.to<uint64_t>() >> (index_bits * (level - 1))) % (1ull << index_bits);
}

// The node for this page at the given level, or nothing if the page is a part of a larger one
std::optional<std::size_t> champsim::page_table::find_or_create_node(page_number vpage, std::size_t level)
{
  std::size_t current = 0;
  for (auto i = num_levels; i > level; --i) {
    auto& parent = nodes[current];
    const auto idx = index(vpage, i);
    if (!parent.has(idx)) {
      parent.insert(idx, entry{std::size(nodes), 0, true});
      current = std::size(nodes);
      nodes.emplace_back(1ull << index_bits);
    } else if (const auto next = parent.entries[parent.position(idx)]; next.is_node()) {
      current = next.value();
    } else {
      return std::nullopt;
    }
  }
  return current;
}

std::optional<champsim::page_table::translation> champsim::page_table::find(page_number vpage) const
{
  std::size_t current = 0;
  for (auto level = num_levels; level > 0; --level) {
    const auto& table = nodes[current];
    const auto idx = index(vpage, level);
    if (!table.has(idx)) {
      return std::nullopt;
    }
    const auto found = table.entries[table.position(idx)];
    if (!found.is_node()) {
      return translation{page_number{found.value() + vpage.to<uint64_t>() % (1ull << found.order())}, found.order()};
    }
    current = found.value();
  }
  return std::nullopt;
}

bool champsim::page_table::insert(page_number vpage, page_number ppage, std::size_t order)
{
  assert(vpage.to<uint64_t>() % (1ull << order) == 0);
  assert(ppage.to<uint64_t>() % (1ull << order) == 0);
  const auto found = find_or_create_node(vpage, order / index_bits + 1);
  if (!found.has_value()) {
    return false;
  }

  auto& table = nodes[*found];
  const auto begin = index(vpage, order / index_bits + 1);
  const auto end = begin + (1ull << (order % index_bits));
  for (auto idx = begin; idx < end; ++idx) {
    if (table.has(idx)) {
      return false;
    }
  }
  for (auto idx = begin; idx < end; ++idx) {
    table.insert(idx, entry{ppage.to<uint64_t>(), order, false});
  }
  return true;
}

std::optional<champsim::address>& champsim::page_table::table_location(page_number vpage, std::size_t level)
{
  if (level == 0 || level > num_levels) {
    throw std::invalid_argument{"The page table does not have this level"};
  }
  const auto found = find_or_create_node(vpage, level);
  if (!found.has_value()) {
    throw std::invalid_argument{"There is no page table page at this level, because the address is in a larger page"};
  }
  return nodes[*found].location;
}
