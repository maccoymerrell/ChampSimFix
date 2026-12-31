#include <algorithm>
#include <catch.hpp>
#include <limits>
#include <set>
#include <vector>

#include "defaults.hpp"
#include "dram_controller.h"
#include "page_size.hpp"
#include "vmem.h"

namespace
{
using seed_type = std::optional<uint64_t>;
using champsim::page_number;
using namespace champsim::data::data_literals;

struct test_vmem {
  MEMORY_CONTROLLER dram;
  VirtualMemory uut;

  // A row is 512 KiB of memory
  test_vmem(std::size_t rows, seed_type seed, champsim::data::bytes table_page_size = 4_kiB, std::size_t levels = 5)
      : dram(champsim::modules::ModuleBuilder{"t805_dram", "DEFAULT_MEMORY_CONTROLLER", champsim::defaults::default_memory_controller()}.add_parameter("rows",
                                                                                                                                                       rows)),
        uut(champsim::modules::ModuleBuilder{"t805_uut", "DEFAULT_VMEM", champsim::defaults::default_vmem()}
                .add_parameter("dram", static_cast<champsim::modules::memory_controller_module*>(&dram))
                .add_parameter("randomization_seed", seed)
                .add_parameter("page_table_page_size", table_page_size)
                .add_parameter("page_table_levels", levels))
  {
  }

  page_number operator()(uint64_t vpage, uint32_t cpu = 0) { return uut.va_to_pa(cpu, page_number{vpage}).first; }
};
} // namespace

SCENARIO("The virtual memory hands out every physical page once")
{
  auto seed = GENERATE(as<seed_type>{}, std::nullopt, 1, 2);
  auto num_cpus = GENERATE(as<uint32_t>{}, 1, 3);

  GIVEN("A memory of 32 MiB, of which the lowest 1 MiB is not used")
  {
    test_vmem vmem{64, seed};
    const auto num_pages = vmem.uut.available_ppages();
    REQUIRE(num_pages == 8192 - 256);

    WHEN("As many pages are touched as there are free")
    {
      std::vector<page_number> pages{};
      bool counted = true;
      for (std::size_t i = 0; i < num_pages; ++i) {
        counted &= vmem.uut.available_ppages() == num_pages - i;
        pages.push_back(vmem(i / num_cpus * 3, static_cast<uint32_t>(i % num_cpus)));
      }
      std::sort(std::begin(pages), std::end(pages));

      THEN("Each one was given to one of them")
      {
        REQUIRE(counted);
        for (std::size_t i = 0; i < num_pages; ++i) {
          REQUIRE(pages.at(i) == page_number{256 + i});
        }
      }
      THEN("All pages are available again") { REQUIRE(vmem.uut.available_ppages() == num_pages); }
    }
  }
}

SCENARIO("The placement of the pages is reproducible")
{
  auto place = [](seed_type seed) {
    test_vmem vmem{32768, seed}; // 16 GiB
    for (uint64_t vpage = 0; vpage < 4096; ++vpage) {
      vmem(vpage);
    }
    std::vector<uint64_t> pages{};
    for (auto vpage : {0x12345ull, 0x12346ull, 0xabcdeull, 0x7ffff0000ull}) {
      pages.push_back(vmem(vpage).to<uint64_t>());
    }
    pages.push_back(page_number{vmem.uut.get_pte_pa(0, page_number{0x12345}, 1).first}.to<uint64_t>());
    return pages;
  };

  // These must be the same with each compiler and standard library. If they change, so do the results of every simulation.
  THEN("These pages are used") { REQUIRE(place(1) == std::vector<uint64_t>{0x1ab9, 0x5953, 0x27b7, 0x2458, 0x2b11}); }
  THEN("Another seed uses other pages") { REQUIRE(place(1) != place(2)); }
  THEN("Without a seed, the pages are in the order in which they are touched")
  {
    REQUIRE(place(std::nullopt) == std::vector<uint64_t>{0x1100, 0x1101, 0x1102, 0x1103, 0x1104});
  }
}

SCENARIO("The virtual memory supports all page sizes and all of the address space")
{
  using champsim::data::bytes;
  // The last page table translates all 64 bits of an address
  auto [page_size, table_page_size, levels] = GENERATE(table<bytes, bytes, std::size_t>({{2_kiB, 2_kiB, 5},
                                                                                         {4_kiB, 2_kiB, 5},
                                                                                         {4_kiB, 4_kiB, 5},
                                                                                         {16_kiB, 16_kiB, 4},
                                                                                         {64_kiB, 4_kiB, 5},
                                                                                         {2_MiB, 4_kiB, 4},
                                                                                         {1_GiB, 4_kiB, 3},
                                                                                         {1_GiB, 64_kiB, 2},
                                                                                         {1_GiB, 1_MiB, 2}}));
  auto rows = GENERATE(as<std::size_t>{}, 8192, 1ull << 22); // 4 GiB and 2 TiB

  GIVEN("Pages at both ends of the address space, in two address spaces")
  {
    champsim::test::with_page_size guard{page_size};
    test_vmem vmem{rows, 1, table_page_size, levels};
    const page_number first{champsim::lowest_address_for_size(std::max<bytes>(page_size, 1_MiB))};
    const page_number end{champsim::lowest_address_for_size(vmem.dram.size())};
    REQUIRE(vmem.uut.available_ppages() == champsim::uoffset(first, end));

    std::vector<std::pair<uint32_t, page_number>> pages{};
    const auto num_pages = std::min<std::size_t>(vmem.uut.available_ppages() / 2, 1000);
    const page_number last{champsim::address{std::numeric_limits<uint64_t>::max()}};
    for (std::size_t i = 0; i < num_pages; ++i) {
      const auto offset = static_cast<page_number::difference_type>(i / 4 * 7);
      pages.emplace_back(i % 2 == 0 ? 0 : std::numeric_limits<uint32_t>::max(), i / 2 % 2 == 0 ? page_number{} + offset : last - offset);
    }

    THEN("Each one gets its own physical page in the memory, and keeps it")
    {
      std::vector<page_number> found{};
      for (auto [cpu, vpage] : pages) {
        found.push_back(vmem.uut.va_to_pa(cpu, vpage).first);
      }
      REQUIRE(std::size(std::set<page_number>{std::begin(found), std::end(found)}) == std::size(pages));
      REQUIRE(*std::min_element(std::begin(found), std::end(found)) >= first);
      REQUIRE(*std::max_element(std::begin(found), std::end(found)) < end);
      REQUIRE(std::equal(std::begin(pages), std::end(pages), std::begin(found), [&](auto page, auto expected) {
        const auto [ppage, penalty] = vmem.uut.va_to_pa(page.first, page.second);
        return ppage == expected && penalty == champsim::chrono::clock::duration::zero();
      }));
    }
    THEN("Each one has a page table entry at every level that is in the memory")
    {
      bool correct = true;
      for (std::size_t i = 0; i < std::min<std::size_t>(num_pages, 8); ++i) {
        for (auto level = levels; level > 0; --level) {
          const auto entry = vmem.uut.get_pte_pa(pages.at(i).first, pages.at(i).second, level).first;
          correct &= page_number{entry} < end && vmem.uut.get_pte_pa(pages.at(i).first, pages.at(i).second, level).first == entry;
        }
      }
      REQUIRE(correct);
    }
  }
}
