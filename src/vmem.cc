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

#include "vmem.h"

#include <cassert>
#include <fmt/core.h>

#include "champsim.h"
#include "dram_controller.h"
#include "util/bits.h"

using namespace champsim::data::data_literals;

VirtualMemory::VirtualMemory(champsim::modules::ModuleBuilder builder)
    : randomization_seed(builder.get_parameter<std::optional<uint64_t>>("randomization_seed", true)),
      dram(builder.get_parameter<champsim::modules::memory_controller_module*>("dram")),
      minor_fault_penalty(builder.get_parameter<champsim::chrono::clock::duration>("minor_fault_penalty")),
      pt_levels(builder.get_parameter<std::size_t>("page_table_levels")), pte_page_size(builder.get_parameter<champsim::data::bytes>("page_table_page_size")),
      free_frames(all_frames()),
      next_pte_page(
          champsim::dynamic_extent{champsim::data::bits{LOG2_PAGE_SIZE}, champsim::data::bits{champsim::lg2(champsim::data::bytes{pte_page_size}.count())}}, 0)
{
  assert(pte_page_size > 1_kiB);
  assert(champsim::is_power_of_2(pte_page_size.count()));

  champsim::page_number last_vpage{
      champsim::lowest_address_for_size(champsim::data::bytes{PAGE_SIZE + champsim::ipow(pte_page_size.count(), static_cast<unsigned>(pt_levels))})};
  champsim::data::bits required_bits{LOG2_PAGE_SIZE + champsim::lg2(last_vpage.to<uint64_t>())};
  if (required_bits > champsim::address::bits) {
    fmt::print("[VMEM] WARNING: virtual memory configuration would require {} bits of addressing.\n", required_bits); // LCOV_EXCL_LINE
  }
  if (required_bits > champsim::data::bits{champsim::lg2(dram->size().count())}) {
    fmt::print("[VMEM] WARNING: physical memory size is smaller than virtual memory size.\n"); // LCOV_EXCL_LINE
  }
}

// All of the physical memory, except for the lowest 1 MiB
champsim::buddy_allocator VirtualMemory::all_frames() const
{
  assert(dram->size() > 1_MiB);
  const auto num_pages = ((dram->size() - 1_MiB) / PAGE_SIZE).count();
  assert(num_pages != 0);
  const champsim::page_number begin{champsim::lowest_address_for_size(std::max<champsim::data::mebibytes>(champsim::data::bytes{PAGE_SIZE}, 1_MiB))};
  return {begin, begin + num_pages, randomization_seed};
}

champsim::dynamic_extent VirtualMemory::extent(std::size_t level) const
{
  const champsim::data::bits lower{LOG2_PAGE_SIZE + champsim::lg2(pte_page_size.count()) * (level - 1)};
  const auto size = static_cast<std::size_t>(champsim::lg2(pte_page_size.count()));
  return champsim::dynamic_extent{lower, size};
}

champsim::data::bits VirtualMemory::shamt(std::size_t level) const { return extent(level).lower; }

uint64_t VirtualMemory::get_offset(champsim::address vaddr, std::size_t level) const { return champsim::address_slice{extent(level), vaddr}.to<uint64_t>(); }

uint64_t VirtualMemory::get_offset(champsim::page_number vaddr, std::size_t level) const { return get_offset(champsim::address{vaddr}, level); }

// Level 0 is for the pages of the program, and the others are for the page table
champsim::page_number VirtualMemory::allocate_page(uint32_t cpu_num, std::size_t level, uint64_t index)
{
  const auto page = free_frames.allocate(0, (uint64_t{level} << 60) | (uint64_t{cpu_num} << 52) | index).value();
  if (available_ppages() == 0) {
    fmt::print("[VMEM] WARNING: Out of physical memory, freeing ppages\n");
    free_frames = all_frames();
  }
  return page;
}

std::size_t VirtualMemory::available_ppages() const { return free_frames.available_pages(); }

champsim::page_table& VirtualMemory::get_page_table(uint32_t cpu_num)
{
  return page_tables.try_emplace(cpu_num, static_cast<std::size_t>(pte_page_size.count()), pt_levels).first->second;
}

std::pair<champsim::page_number, champsim::chrono::clock::duration> VirtualMemory::va_to_pa(uint32_t cpu_num, champsim::page_number vaddr)
{
  auto& page_table = get_page_table(cpu_num);
  const auto found = page_table.find(vaddr);
  const bool fault = !found.has_value();

  // this vpage doesn't yet have a ppage mapping
  const auto ppage = fault ? allocate_page(cpu_num, 0, vaddr.to<uint64_t>()) : found->ppage;
  if (fault) {
    page_table.insert(vaddr, ppage);
  }

  auto penalty = fault ? minor_fault_penalty : champsim::chrono::clock::duration::zero();

  if constexpr (champsim::debug_print) {
    fmt::print("[VMEM] {} paddr: {} vpage: {} fault: {}\n", __func__, ppage, champsim::page_number{vaddr}, fault);
  }

  return std::pair{ppage, penalty};
}

std::pair<champsim::address, champsim::chrono::clock::duration> VirtualMemory::get_pte_pa(uint32_t cpu_num, champsim::page_number vaddr, std::size_t level)
{
  auto& location = get_page_table(cpu_num).table_location(vaddr, level);
  const bool fault = !location.has_value();

  // this PTE doesn't yet have a mapping
  if (fault) {
    if (champsim::page_offset{next_pte_page} == champsim::page_offset{0}) {
      const champsim::address_slice table{champsim::dynamic_extent{champsim::address::bits, shamt(level + 1)}, vaddr};
      active_pte_page = allocate_page(cpu_num, level, table.to<uint64_t>());
    }
    location = champsim::address{champsim::splice(active_pte_page, next_pte_page)};
    next_pte_page++;
  }

  auto offset = get_offset(vaddr, level);
  champsim::address paddr{
      champsim::splice(*location, champsim::address_slice{champsim::dynamic_extent{champsim::data::bits{champsim::lg2(pte_entry::byte_multiple)},
                                                                                   static_cast<std::size_t>(champsim::lg2(pte_page_size.count()))},
                                                          offset})};
  if constexpr (champsim::debug_print) {
    fmt::print("[VMEM] {} paddr: {} vaddr: {} pt_page_offset: {} translation_level: {} fault: {}\n", __func__, paddr, vaddr, offset, level, fault);
  }

  auto penalty = minor_fault_penalty;
  if (!fault) {
    penalty = champsim::chrono::clock::duration::zero();
  }

  return {paddr, penalty};
}

std::size_t VirtualMemory::get_pt_levels() const { return pt_levels; }

champsim::modules::vmem_module::register_module<VirtualMemory> default_virtual_memory_module("DEFAULT_VMEM");