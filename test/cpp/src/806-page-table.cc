#include <catch.hpp>
#include <limits>
#include <map>
#include <random>

#include "page_size.hpp"
#include "page_table.h"
#include "util/bits.h"

using champsim::page_number;
using champsim::page_table;
using champsim::test::pages;
using champsim::test::with_page_size;
using namespace champsim::data::data_literals;

SCENARIO("A page table finds the pages that were inserted")
{
  auto index_width = GENERATE(1_b, 5_b, 8_b, 9_b, 11_b);
  with_page_size page_size{GENERATE(as<champsim::data::bytes>{}, 2_kiB, 4_kiB, 64_kiB, 1_GiB)};

  GIVEN("Pages in dense and sparse regions, and at both ends of the address space")
  {
    page_table uut{index_width};
    std::map<uint64_t, uint64_t> expected{};
    std::mt19937_64 rng{1};
    bool correct = true;
    const uint64_t last_page = champsim::page_number{champsim::address{std::numeric_limits<uint64_t>::max()}}.to<uint64_t>();
    for (uint64_t i = 0; i < 2000; ++i) {
      for (auto vpage : {i, last_page / 3 + rng() % 65536, rng() % (last_page + 1), last_page - i * 3, last_page / 2 - i * 3}) {
        const auto [it, is_new] = expected.try_emplace(vpage, rng() % (last_page + 1));
        const bool was_found = uut.find(page_number{vpage}).has_value();
        correct &= was_found != is_new && uut.insert(page_number{vpage}, page_number{it->second}) == is_new;
      }
    }
    REQUIRE(correct);

    THEN("All of them have the right translation")
    {
      std::size_t num_correct = 0;
      for (auto [vpage, ppage] : expected) {
        const auto found = uut.find(page_number{vpage});
        num_correct += found.has_value() && found->ppage == page_number{ppage} && found->page_size == pages(0);
      }
      REQUIRE(num_correct == std::size(expected));
    }
    THEN("No other pages are found")
    {
      std::size_t wrong = 0;
      for (int i = 0; i < 2000; ++i) {
        const auto vpage = rng() % (last_page + 1);
        wrong += uut.find(page_number{vpage}).has_value() != (expected.count(vpage) > 0);
      }
      REQUIRE(wrong == 0);
    }
  }
}

SCENARIO("A page table can have pages of different sizes")
{
  auto index_width = GENERATE(5_b, 8_b, 9_b, 11_b);
  with_page_size page_size{GENERATE(as<champsim::data::bytes>{}, 2_kiB, 4_kiB, 64_kiB, 1_GiB)};

  GIVEN("Pages of all sizes from 1 to 2^20 pages next to each other")
  {
    page_table uut{index_width};
    constexpr std::size_t max_order = 20;
    for (std::size_t order = 0; order <= max_order; ++order) {
      REQUIRE(uut.insert(page_number{1ull << order}, page_number{3ull << (order + 21)}, pages(order)));
    }

    THEN("Each part of them has the right translation")
    {
      bool correct = true;
      for (std::size_t order = 0; order <= max_order; ++order) {
        const uint64_t size = 1ull << order;
        for (uint64_t part = 0; part < size; part += 1 + size / 1024) {
          const auto found = uut.find(page_number{size + part});
          correct &= found.has_value() && found->ppage == page_number{(3ull << (order + 21)) + part} && found->page_size == pages(order);
        }
        const auto last = uut.find(page_number{2 * size - 1});
        correct &= last.has_value() && last->ppage == page_number{(3ull << (order + 21)) + size - 1};
      }
      REQUIRE(correct);
      REQUIRE_FALSE(uut.find(page_number{0}).has_value());
      REQUIRE_FALSE(uut.find(page_number{2ull << max_order}).has_value());
    }

    THEN("No page can be mapped again, as a part of a larger page or as a whole")
    {
      for (std::size_t order = 0; order <= max_order; ++order) {
        REQUIRE_FALSE(uut.insert(page_number{(1ull << order) + (1ull << order) / 2}, page_number{0}));
        REQUIRE_FALSE(uut.insert(page_number{0}, page_number{0}, pages(order + 1)));
        REQUIRE(uut.find(page_number{1ull << order})->ppage == page_number{3ull << (order + 21)});
      }
      REQUIRE_FALSE(uut.find(page_number{0}).has_value());
    }
  }
}

SCENARIO("A page table stores the address of each page table page")
{
  GIVEN("A page table with 512 entries per page table page")
  {
    page_table uut{9_b};

    WHEN("The page table pages of an address get a physical address")
    {
      const page_number vpage{0x123456789};
      for (std::size_t level = 1; level <= 5; ++level) {
        REQUIRE_FALSE(uut.table_location(vpage, level).has_value());
        uut.table_location(vpage, level) = champsim::address{level << 12};
      }

      THEN("All addresses that use the same page table page find it")
      {
        for (std::size_t level = 1; level <= 5; ++level) {
          const auto pages_per_table = 1ull << (9 * level);
          const auto first = vpage.to<uint64_t>() / pages_per_table * pages_per_table;
          REQUIRE(uut.table_location(page_number{first}, level) == champsim::address{level << 12});
          REQUIRE(uut.table_location(page_number{first + pages_per_table - 1}, level) == champsim::address{level << 12});
          REQUIRE_FALSE(uut.table_location(page_number{first + pages_per_table}, level).has_value());
        }
      }
      THEN("The address itself is not mapped") { REQUIRE_FALSE(uut.find(vpage).has_value()); }
      THEN("There is no level 0") { REQUIRE_THROWS(uut.table_location(vpage, 0)); }
    }

    WHEN("The address is in a larger page")
    {
      uut.insert(page_number{512}, page_number{512}, 2_MiB);
      THEN("There is a page table page for the larger page, but not below it")
      {
        REQUIRE_NOTHROW(uut.table_location(page_number{513}, 2));
        REQUIRE_THROWS(uut.table_location(page_number{513}, 1));
      }
    }
  }
}

SCENARIO("A page table refuses pages that cannot exist")
{
  page_table uut{9_b};
  THEN("The size must be a power of two, and at least one page")
  {
    auto size = GENERATE(as<champsim::data::bytes>{}, 0_kiB, 2_kiB, 5_kiB, 12_kiB, -4_kiB);
    REQUIRE_THROWS(uut.insert(page_number{0}, page_number{0}, size));
  }
  THEN("The addresses must be aligned to the size")
  {
    REQUIRE_THROWS(uut.insert(page_number{256}, page_number{512}, 2_MiB));
    REQUIRE_THROWS(uut.insert(page_number{512}, page_number{256}, 2_MiB));
    REQUIRE(uut.insert(page_number{512}, page_number{512}, 2_MiB));
  }
  THEN("A page table page must have more than one entry") { REQUIRE_THROWS(page_table{0_b}); }
}
