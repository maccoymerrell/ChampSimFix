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

#ifndef BUDDY_ALLOCATOR_H
#define BUDDY_ALLOCATOR_H

#include <cstddef>
#include <cstdint>
#include <optional>
#include <utility>
#include <vector>

#include "address.h"
#include "champsim.h"

namespace champsim
{
/**
 * A buddy allocator for physical memory, in which the address of a page does not depend on small changes in the order of the page faults.
 *
 * A block can have any power-of-two size of at least one page, and is aligned to its size. There is a table of free blocks for each size. Only free blocks are
 * stored, so the size of this structure does not depend on the size of the memory.
 *
 * Each table is divided into slots, and a page always uses the same slot. Among the first few blocks in the slot, it uses the one that matches it best, which
 * is most often the same one even if there are other pages. If there are not enough blocks to choose from, blocks from the table of the next larger size are
 * split. The two halves of a block are buddies, and are put into two neighboring slots. The larger block is found in the same way: two neighboring slots always
 * use the same slots of the next table.
 *
 * A block that is freed goes to the end of its slot, which only depends on its number. Before a larger block is split, smaller blocks are merged if all of the
 * parts are free, and none of them is one that a page can choose at the moment.
 *
 * The seed decides which address a number stands for, so it can move blocks of every size. The largest block of the memory is used first. Without a seed, the
 * numbers are in the order of the addresses.
 */
class buddy_allocator
{
  struct table {
    std::vector<std::vector<uint64_t>> slots; // the numbers of the free blocks. The halves of block n are the blocks 2n and 2n + 1.
    std::vector<std::size_t> num_splits;      // for each pair of slots, how many larger blocks were split for it
    std::size_t num_choices;                  // how many blocks of a slot a request can choose from
  };

  using iterator = std::vector<uint64_t>::const_iterator;

  uint64_t seed;
  std::size_t num_free = 0;
  std::vector<table> tables{};                                  // the blocks in table n are 2^n pages
  std::vector<std::pair<page_number, std::size_t>> remainder{}; // free blocks that are only used if there are no others

  template <typename... Values>
  [[nodiscard]] uint64_t hash_of(Values... values) const;
  [[nodiscard]] bool is_swapped(uint64_t block, std::size_t order) const;
  [[nodiscard]] uint64_t number_of(page_number page, std::size_t order) const;
  [[nodiscard]] page_number page_of(uint64_t block, std::size_t order) const;
  [[nodiscard]] uint64_t next_split(std::size_t slot, std::size_t order) const;
  [[nodiscard]] bool can_split_for(std::size_t slot, std::size_t order) const;
  bool split_for(std::size_t& slot, std::size_t order);
  std::optional<uint64_t> take(std::size_t slot, uint64_t request, std::size_t order);
  void insert(uint64_t block, std::size_t order);
  void insert_remainder();
  bool remove(uint64_t block, std::size_t order);
  [[nodiscard]] iterator end_of_choices(std::size_t slot, std::size_t order) const;
  [[nodiscard]] bool is_free(uint64_t block, std::size_t order, bool keep_choices) const;
  void remove_parts(uint64_t block, std::size_t order);
  bool merge_for(std::size_t slot, std::size_t order, bool keep_choices);

public:
  /**
   * The page that uses a block. With the same seed, it always uses the same slot, and prefers the same blocks.
   */
  struct owner {
    uint32_t address_space;
    std::size_t level; // of a page table page, or 0 for a page of the program
    uint64_t index;    // of the page, among the pages of this size and level
  };

  /**
   * :param begin: The first page of the memory.
   * :param end: The page after the last one.
   * :param seed: Decides where the pages are. Without a seed, or with zero, consecutive pages use consecutive slots, and get ascending addresses.
   * :param page_sizes: The sizes of the pages that are going to be allocated. Other sizes work too, but the addresses of these are the stable ones.
   * :param num_slots: The number of slots for the smallest size. Each larger size has half as many. This must be a power of two.
   * :param min_slots: The lowest number of slots for each of the page sizes other than the smallest. This must be a power of two.
   */
  buddy_allocator(page_number begin, page_number end, std::optional<uint64_t> seed, const std::vector<data::bytes>& page_sizes, std::size_t num_slots = 512,
                  std::size_t min_slots = 256);

  /**
   * Allocate a block.
   *
   * :param size: The size of the block. This must be a power of two, and at least one page.
   * :param page: The page that uses the block.
   * :returns: The first page of the block, or nothing if there is no free block of this size.
   */
  std::optional<page_number> allocate(data::bytes size, owner page);

  /**
   * Free a block.
   */
  void release(page_number block, data::bytes size);

  /**
   * The number of free pages, in blocks of any size.
   */
  [[nodiscard]] std::size_t available_pages() const;
};
} // namespace champsim

#endif
