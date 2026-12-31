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
#include <map>
#include <optional>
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
 * Each list is divided into queues. A page always uses the same queue, and takes the block whose hash matches it best. Other pages only change this if they
 * take the same block.
 *
 * If the queue is empty, a larger block is broken down: the smallest one that has a block for every queue, or the smallest one if there is none. If there is no
 * larger block, the next queue is used. If all queues are empty, pairs of smaller blocks are merged.
 */
class buddy_allocator
{
  struct free_list {
    std::map<uint64_t, std::vector<page_number>> queues{}; // only those that are not empty. The blocks in a queue are sorted by address.
    uint64_t num_refills = 0;
  };

  std::optional<uint64_t> seed;
  std::size_t num_queues;
  std::size_t num_free;
  std::vector<free_list> free_blocks{}; // the blocks in list n are 2^n pages

  enum class use : uint64_t { BLOCK, PAGE, REFILL };
  template <typename... Values>
  [[nodiscard]] uint64_t hash_of(use kind, Values... values) const;
  [[nodiscard]] uint64_t queue_of(page_number block, std::size_t order) const;

  void insert(page_number block, std::size_t order);
  bool remove(page_number block, std::size_t order);
  page_number take(std::size_t order, uint64_t user_hash);
  bool split_larger_block(std::size_t order);
  void merge_smaller_blocks(std::size_t order);

public:
  /**
   * The page that uses a block. With the same seed, it always has the same hash.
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
   * :param num_queues: The number of queues for each size. This must be a power of two. With more queues, the addresses are more stable, but more large blocks
   * are broken down.
   */
  buddy_allocator(page_number begin, page_number end, std::optional<uint64_t> seed, std::size_t num_queues = 2048);

  /**
   * Allocate a block.
   *
   * :param size: The size of the block. This must be a power of two, and at least one page.
   * :param page: The page that uses the block.
   * :returns: The first page of the block, or nothing if there is no free block of this size.
   */
  std::optional<page_number> allocate(data::bytes size, owner page);

  /**
   * Free a block. It is merged with its buddy, the other half of the larger block, if that is free.
   */
  void release(page_number block, data::bytes size);

  /**
   * The number of free pages, in blocks of any size.
   */
  [[nodiscard]] std::size_t available_pages() const;
};
} // namespace champsim

#endif
