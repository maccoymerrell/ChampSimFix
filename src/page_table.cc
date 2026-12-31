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
#include <stdexcept>

#include "util/bits.h"

namespace
{
constexpr std::size_t WORD_BITS = 64;
std::size_t count_bits(uint64_t word) { return std::bitset<WORD_BITS>{word}.count(); }

bool is_aligned(champsim::page_number page, champsim::data::bits order) { return page.slice_lower(order).to<uint64_t>() == 0; }
} // namespace

champsim::page_table::entry::entry(page_number ppage, data::bits order) : value(address{splice(ppage, page_offset{to_underlying(order) << 1})}.to<uint64_t>())
{
}

champsim::page_table::entry::entry(std::size_t node) : value((uint64_t{node} << 1) | 1) {}

bool champsim::page_table::entry::is_node() const { return value % 2 == 1; }

std::size_t champsim::page_table::entry::node() const { return value >> 1; }

champsim::page_number champsim::page_table::entry::ppage() const { return page_number{address{value}}; }

champsim::data::bits champsim::page_table::entry::order() const { return data::bits{page_offset{address{value}}.to<uint64_t>() >> 1}; }

champsim::page_table::node::node(std::size_t max_entries) : in_use((max_entries + WORD_BITS - 1) / WORD_BITS) {}

bool champsim::page_table::node::has(std::size_t index) const { return (in_use[index / WORD_BITS] >> (index % WORD_BITS)) % 2 == 1; }

// The number of entries in use before this one
std::size_t champsim::page_table::node::position(std::size_t index) const
{
  std::size_t result = 0;
  for (std::size_t i = 0; i < index / WORD_BITS; ++i) {
    result += count_bits(in_use[i]);
  }
  return result + count_bits(in_use[index / WORD_BITS] & bitmask(data::bits{index % WORD_BITS}));
}

void champsim::page_table::node::insert(std::size_t index, entry value)
{
  if (std::size(entries) == entries.capacity()) {
    entries.reserve(std::size(entries) + std::size(entries) / 4 + 1); // most nodes do not grow much, so do not double the size
  }
  entries.insert(std::next(std::begin(entries), static_cast<std::vector<entry>::difference_type>(position(index))), value);
  in_use[index / WORD_BITS] |= 1ull << (index % WORD_BITS);
}

champsim::page_table::page_table(data::bits index_width_) : index_width(index_width_)
{
  if (index_width == data::bits{}) {
    throw std::invalid_argument{"A page table page must have more than one entry"};
  }
  if (data::bits{LOG2_PAGE_SIZE} < entry::offset_bits) {
    throw std::invalid_argument{"The page size is too small for the page table"};
  }
  num_levels = (size(page_number_extent{}) + to_underlying(index_width) - 1) / to_underlying(index_width);
  nodes.emplace_back(max_entries());
}

std::size_t champsim::page_table::max_entries() const { return std::size_t{1} << to_underlying(index_width); }

std::size_t champsim::page_table::index(page_number vpage, std::size_t level) const
{
  const auto lower = (level - 1) * index_width;
  return vpage.slice(dynamic_extent{lower + index_width, lower}).to<std::size_t>();
}

// The node for this page at the given level, or nothing if the page is a part of a larger one
std::optional<std::size_t> champsim::page_table::find_or_create_node(page_number vpage, std::size_t level)
{
  std::size_t current = 0;
  for (auto i = num_levels; i > level; --i) {
    auto& parent = nodes[current];
    const auto idx = index(vpage, i);
    if (!parent.has(idx)) {
      parent.insert(idx, entry{std::size(nodes)});
      current = std::size(nodes);
      nodes.emplace_back(max_entries());
    } else if (const auto next = parent.entries[parent.position(idx)]; next.is_node()) {
      current = next.node();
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
      const auto order = found.order();
      return translation{page_number{splice(found.ppage(), vpage.slice_lower(order))}, data::bytes{PAGE_SIZE} * (1ll << to_underlying(order))};
    }
    current = found.node();
  }
  return std::nullopt;
}

bool champsim::page_table::insert(page_number vpage, page_number ppage, data::bytes page_size)
{
  if (page_size < data::bytes{PAGE_SIZE} || !is_power_of_2(page_size.count())) {
    throw std::invalid_argument{"The size of a page must be a power of two, and at least PAGE_SIZE"};
  }
  const data::bits order{lg2(page_size.count()) - LOG2_PAGE_SIZE};
  if (!is_aligned(vpage, order) || !is_aligned(ppage, order)) {
    throw std::invalid_argument{"A page must be aligned to its size"};
  }

  const auto level = order / index_width + 1;
  const auto found = find_or_create_node(vpage, level);
  if (!found.has_value()) {
    return false;
  }

  auto& table = nodes[*found];
  const auto begin = index(vpage, level);
  const auto end = begin + (std::size_t{1} << to_underlying(order % index_width));
  for (auto idx = begin; idx < end; ++idx) {
    if (table.has(idx)) {
      return false;
    }
  }
  for (auto idx = begin; idx < end; ++idx) {
    table.insert(idx, entry{ppage, order});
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
