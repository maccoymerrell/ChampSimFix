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
#include <set>
#include <utility>
#include <vector>

#include "address.h"
#include "champsim.h"

namespace champsim
{
/**
 * A buddy allocator for physical memory, in which the address of a page does not depend on small changes in the order of the page faults.
 *
 * A block can have any power-of-two size of at least one page, and is aligned to its size. There is a list of free blocks for each size, and a page always
 * comes from the list of its own size. Only free blocks are stored, so the size of this structure does not depend on the size of the memory.
 *
 * Each list is a hash list. A page uses the first free block at or after the position that the seed and the page give it. The position of a block only depends
 * on the seed and its address, so it stays the same when other blocks are added or removed.
 *
 * This is only stable if there are many blocks to choose from. A list that gets low is refilled before it is empty: the smallest larger block is broken down,
 * or, if there is none, pairs of smaller blocks are merged.
 */
class buddy_allocator
{
  using free_list = std::set<std::pair<uint64_t, page_number>>; // the position and the first page of each block

  std::optional<uint64_t> seed;
  std::size_t min_blocks;
  std::size_t num_free;
  uint64_t num_splits = 0;
  std::vector<free_list> free_blocks{}; // the blocks in list n are 2^n pages

  enum class use : uint64_t { BLOCK, PAGE, SPLIT };
  template <typename... Values>
  [[nodiscard]] uint64_t position(use kind, Values... values) const;
  [[nodiscard]] free_list::value_type entry(page_number block) const;

  page_number take(std::size_t order, uint64_t pos);
  bool split_larger_block(std::size_t order);
  bool merge_smaller_blocks(std::size_t order);

public:
  /**
   * The page that uses a block. With the same seed, it always has the same position on the lists.
   */
  struct owner {
    uint32_t address_space;
    std::size_t level;       // of a page table page, or 0 for a page of the program
    page_number first_vpage; // that is in the page, or that is translated by the page table page
  };

  /**
   * :param begin: The first page of the memory.
   * :param end: The page after the last one.
   * :param seed: Decides where the pages are. Without a seed, the free block with the lowest address is used.
   * :param min_blocks: A list with no more blocks than this is refilled. With more blocks, the addresses are more stable, but more large blocks are broken
   * down.
   */
  buddy_allocator(page_number begin, page_number end, std::optional<uint64_t> seed, std::size_t min_blocks = 2048);

  /**
   * Allocate a block.
   *
   * :param size: The size of the block. This must be a power of two, and at least one page.
   * :param page: The page that uses the block.
   * :returns: The first page of the block, or nothing if there is no free block of this size.
   */
  std::optional<page_number> allocate(data::bytes size, owner page);

  /**
   * Free a block. It is merged with its buddy, the other half of the larger block, if that is free and the list has enough other blocks.
   */
  void release(page_number block, data::bytes size);

  /**
   * The number of free pages, in blocks of any size.
   */
  [[nodiscard]] std::size_t available_pages() const;
};
} // namespace champsim

#endif
