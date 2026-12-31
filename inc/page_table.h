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
  // Like in a real page table, an entry is an address with other information in the bits of the page offset. It is not stored as an address or a page number,
  // because these also store their extent.
  class entry
  {
    uint64_t value;

  public:
    constexpr static data::bits offset_bits{7}; // one for the type of the entry, and six for the size of the page

    entry(page_number ppage, data::bits order);
    explicit entry(std::size_t node);

    [[nodiscard]] bool is_node() const;
    [[nodiscard]] std::size_t node() const;
    [[nodiscard]] page_number ppage() const;
    [[nodiscard]] data::bits order() const; // the size of the page is PAGE_SIZE * 2^order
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

  data::bits index_width;
  std::size_t num_levels;
  std::deque<node> nodes{}; // the first one is the root

  [[nodiscard]] std::size_t max_entries() const;
  [[nodiscard]] std::size_t index(page_number vpage, std::size_t level) const;
  std::optional<std::size_t> find_or_create_node(page_number vpage, std::size_t level);

public:
  struct translation {
    page_number ppage;
    data::bytes page_size; // of the page that it belongs to
  };

  /**
   * There are as many levels as are needed to translate all of the bits of a page number.
   *
   * :param index_width: The number of address bits that are translated by each level. A page table page has 2^index_width entries.
   */
  explicit page_table(data::bits index_width);

  /**
   * Find the physical page for a virtual page, which can be any part of a larger page.
   *
   * :returns: The physical page, or nothing if the virtual page is not mapped.
   */
  [[nodiscard]] std::optional<translation> find(page_number vpage) const;

  /**
   * Map a page.
   *
   * :param vpage: The first virtual page. This must be aligned to the size of the page.
   * :param ppage: The first physical page. This must be aligned to the size of the page.
   * :param page_size: The size of the page. This must be a power of two, and at least PAGE_SIZE.
   * :returns: Whether the page was mapped. No translation changes if a part of it is already in use.
   */
  bool insert(page_number vpage, page_number ppage, data::bytes page_size = data::bytes{PAGE_SIZE});

  /**
   * The physical address of the page table page that translates this virtual page at the given level. It has no value until one is assigned.
   */
  std::optional<address>& table_location(page_number vpage, std::size_t level);
};
} // namespace champsim

#endif
