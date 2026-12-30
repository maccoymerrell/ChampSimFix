#include <catch.hpp>
#include <map>
#include <random>

#include "page_table.h"

using champsim::page_number;
using champsim::page_table;

SCENARIO("A page table finds the pages that were inserted")
{
  auto entries_per_node = GENERATE(as<std::size_t>{}, 32, 256, 512, 2048);

  GIVEN("Pages in dense and sparse regions, and at both ends of the address space")
  {
    page_table uut{entries_per_node, 5};
    std::map<uint64_t, uint64_t> expected{};
    std::mt19937_64 rng{1};
    bool correct = true;
    constexpr uint64_t last_page = (1ull << 52) - 1;
    for (uint64_t i = 0; i < 20000; ++i) {
      for (auto vpage : {i, 0x7ffff0000 + rng() % 65536, rng() % (last_page + 1), last_page - i * 3}) {
        const auto [it, is_new] = expected.try_emplace(vpage, rng() % (1ull << 40));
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
        num_correct += found.has_value() && found->ppage == page_number{ppage} && found->order == 0;
      }
      REQUIRE(num_correct == std::size(expected));
    }
    THEN("No other pages are found")
    {
      std::size_t wrong = 0;
      for (int i = 0; i < 20000; ++i) {
        const auto vpage = rng() % (last_page + 1);
        wrong += uut.find(page_number{vpage}).has_value() != (expected.count(vpage) > 0);
      }
      REQUIRE(wrong == 0);
    }
  }
}

SCENARIO("A page table can have pages of different sizes")
{
  auto entries_per_node = GENERATE(as<std::size_t>{}, 256, 512, 2048);

  GIVEN("Pages of all sizes from 1 to 2^20 pages next to each other")
  {
    page_table uut{entries_per_node, 5};
    constexpr std::size_t max_order = 20;
    for (std::size_t order = 0; order <= max_order; ++order) {
      REQUIRE(uut.insert(page_number{1ull << order}, page_number{3ull << (order + 21)}, order));
    }

    THEN("Each part of them has the right translation")
    {
      bool correct = true;
      for (std::size_t order = 0; order <= max_order; ++order) {
        const uint64_t size = 1ull << order;
        for (uint64_t part = 0; part < size; part += 1 + size / 1024) {
          const auto found = uut.find(page_number{size + part});
          correct &= found.has_value() && found->ppage == page_number{(3ull << (order + 21)) + part} && found->order == order;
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
        REQUIRE_FALSE(uut.insert(page_number{0}, page_number{0}, order + 1));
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
    page_table uut{512, 5};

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
      uut.insert(page_number{512}, page_number{512}, 9);
      THEN("There is a page table page for the larger page, but not below it")
      {
        REQUIRE_NOTHROW(uut.table_location(page_number{513}, 2));
        REQUIRE_THROWS(uut.table_location(page_number{513}, 1));
      }
    }
  }
}
