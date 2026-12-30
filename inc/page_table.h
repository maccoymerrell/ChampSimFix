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

#ifndef PAGE_TABLE_H
#define PAGE_TABLE_H

#include <cstddef>
#include <cstdint>
#include <deque>
#include <optional>
#include <vector>

#include "address.h"
#include "champsim.h"

namespace champsim
{
/**
 * The translations of one address space.
 *
 * This is a tree in the shape of the simulated page table, with one node for each page table page. A node only stores the entries that are in use, so that a
 * program that uses few pages of a region does not need much memory for it.
 *
 * Pages can have any power-of-two size. A page is an entry of the lowest level at which one entry is not larger than the page. If the page is larger than the
 * entry, it uses as many neighboring entries as it needs.
 */
class page_table
{
  // Either a page or another node, in 64 bits
  class entry
  {
    uint64_t bits;

  public:
    entry(uint64_t value, std::size_t order, bool is_node) : bits((value << 7) | (uint64_t{order} << 1) | (is_node ? 1 : 0)) {}
    [[nodiscard]] uint64_t value() const { return bits >> 7; } // the first physical page, or the number of the node
    [[nodiscard]] std::size_t order() const { return (bits >> 1) % 64; }
    [[nodiscard]] bool is_node() const { return bits % 2 == 1; }
  };

  struct node {
    std::optional<address> location{}; // of the page table page
    std::vector<uint64_t> in_use;      // one bit for each entry
    std::vector<entry> entries{};      // only those that are in use

    explicit node(std::size_t max_entries);
    [[nodiscard]] bool has(std::size_t index) const;
    [[nodiscard]] std::size_t position(std::size_t index) const;
    void insert(std::size_t index, entry value);
  };

  std::size_t index_bits;
  std::size_t num_levels;
  std::deque<node> nodes{}; // the first one is the root

  [[nodiscard]] std::size_t index(page_number vpage, std::size_t level) const;
  std::optional<std::size_t> find_or_create_node(page_number vpage, std::size_t level);

public:
  struct translation {
    page_number ppage;
    std::size_t order; // the size of the page that it belongs to is 2^order times the smallest page
  };

  /**
   * :param entries_per_node: The number of entries in a page table page.
   * :param min_levels: The number of levels of the simulated page table. There are more levels here if that is not enough for all addresses.
   */
  page_table(std::size_t entries_per_node, std::size_t min_levels);

  /**
   * Find the physical page for a virtual page, which can be any part of a larger page.
   *
   * :returns: The physical page, or nothing if the virtual page is not mapped.
   */
  [[nodiscard]] std::optional<translation> find(page_number vpage) const;

  /**
   * Map a page. Both the virtual and the physical page must be aligned to the size of the page.
   *
   * :param order: The size of the page is 2^order times the smallest page.
   * :returns: Whether the page was mapped. Nothing changes if a part of it is already in use.
   */
  bool insert(page_number vpage, page_number ppage, std::size_t order = 0);

  /**
   * The physical address of the page table page that translates this virtual page at the given level. It has no value until one is assigned.
   */
  std::optional<address>& table_location(page_number vpage, std::size_t level);
};
} // namespace champsim

#endif
