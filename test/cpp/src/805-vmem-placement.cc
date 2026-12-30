#include <algorithm>
#include <catch.hpp>
#include <vector>

#include "defaults.hpp"
#include "dram_controller.h"
#include "vmem.h"

namespace
{
using seed_type = std::optional<uint64_t>;
using champsim::page_number;

struct test_vmem {
  MEMORY_CONTROLLER dram;
  VirtualMemory uut;

  // A row is 512 KiB of memory
  test_vmem(std::size_t rows, seed_type seed)
      : dram(champsim::modules::ModuleBuilder{"t805_dram", "DEFAULT_MEMORY_CONTROLLER", champsim::defaults::default_memory_controller()}.add_parameter("rows",
                                                                                                                                                       rows)),
        uut(champsim::modules::ModuleBuilder{"t805_uut", "DEFAULT_VMEM", champsim::defaults::default_vmem()}
                .add_parameter("dram", static_cast<champsim::modules::memory_controller_module*>(&dram))
                .add_parameter("randomization_seed", seed))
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
  THEN("These pages are used") { REQUIRE(place(1) == std::vector<uint64_t>{0x840, 0x100b, 0x47d, 0x109f, 0xb18}); }
  THEN("Another seed uses other pages") { REQUIRE(place(1) != place(2)); }
  THEN("Without a seed, the pages are in the order in which they are touched")
  {
    REQUIRE(place(std::nullopt) == std::vector<uint64_t>{0x1100, 0x1101, 0x1102, 0x1103, 0x1104});
  }
}
