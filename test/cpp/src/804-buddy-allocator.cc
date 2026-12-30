#include <algorithm>
#include <catch.hpp>
#include <map>
#include <optional>
#include <set>
#include <vector>

#include "buddy_allocator.h"

using champsim::buddy_allocator;
using champsim::page_number;

namespace
{
// Checks that the blocks are aligned and in the memory, and that they do not overlap
struct used_pages {
  uint64_t begin;
  std::vector<bool> is_used;
  bool correct = true;

  used_pages(uint64_t begin_, uint64_t end) : begin(begin_), is_used(end, false) {}

  void add(page_number block, std::size_t order)
  {
    const uint64_t first = block.to<uint64_t>(), last = first + (1ull << order) - 1;
    correct &= first % (1ull << order) == 0 && first >= begin && last < std::size(is_used);
    for (auto page = first; correct && page <= last; ++page) {
      correct &= !is_used.at(page);
      is_used.at(page) = true;
    }
  }

  // Is there an aligned block of this size with only free pages?
  bool has_free_block(std::size_t order) const
  {
    for (uint64_t first = 0; first + (1ull << order) <= std::size(is_used); first += 1ull << order) {
      const auto it = std::next(std::begin(is_used), static_cast<long>(first));
      if (first >= begin && std::none_of(it, std::next(it, 1l << order), [](bool x) { return x; })) {
        return true;
      }
    }
    return false;
  }
};
} // namespace

SCENARIO("The buddy allocator splits the smallest block that is large enough")
{
  GIVEN("A memory of 16 pages, with lists that are only refilled when they are empty")
  {
    buddy_allocator uut{page_number{0}, page_number{16}, std::nullopt, 0};

    WHEN("A page is allocated")
    {
      REQUIRE(uut.allocate(0, 0) == page_number{0});

      THEN("The next blocks come from the remaining halves, and not from a larger block")
      {
        REQUIRE(uut.allocate(0, 0) == page_number{1});
        REQUIRE(uut.allocate(0, 0) == page_number{2});
        REQUIRE(uut.allocate(1, 0) == page_number{4});
        REQUIRE(uut.allocate(0, 0) == page_number{3});
        REQUIRE(uut.allocate(3, 0) == page_number{8});
        REQUIRE_FALSE(uut.allocate(2, 0).has_value());
        REQUIRE(uut.allocate(1, 0) == page_number{6});
        REQUIRE_FALSE(uut.allocate(0, 0).has_value());
      }
    }
  }
}

SCENARIO("The buddy allocator merges free blocks")
{
  auto min_blocks = GENERATE(as<std::size_t>{}, 0, 16, 2048);

  GIVEN("A memory with these bounds that is allocated in blocks of different sizes")
  {
    auto [begin, end] = GENERATE(table<uint64_t, uint64_t>({{0, 4096}, {256, 4096}, {3, 3001}}));
    buddy_allocator uut{page_number{begin}, page_number{end}, 1, min_blocks};
    used_pages used{begin, end};
    std::vector<std::pair<page_number, std::size_t>> blocks{};
    for (uint64_t i = 0; i < 4 * end; ++i) {
      const std::size_t order = i < 200 ? i * 7 % 5 : 0;
      if (auto block = uut.allocate(order, i); block.has_value()) {
        used.add(*block, order);
        blocks.emplace_back(*block, order);
      }
    }
    REQUIRE(used.correct);
    REQUIRE(uut.available_pages() == 0);

    WHEN("All of them are freed in another order")
    {
      std::sort(std::begin(blocks), std::end(blocks),
                [](auto x, auto y) { return x.first.template to<uint64_t>() * 7919 % 4099 < y.first.template to<uint64_t>() * 7919 % 4099; });
      for (auto [block, order] : blocks) {
        uut.release(block, order);
      }

      THEN("The largest blocks are available again")
      {
        REQUIRE(uut.available_pages() == end - begin);
        used_pages used_again{begin, end};
        for (std::size_t order = 13; order-- > 0;) {
          for (auto block = uut.allocate(order, 0); block.has_value(); block = uut.allocate(order, 0)) {
            used_again.add(*block, order);
          }
          REQUIRE_FALSE(used_again.has_free_block(order));
        }
        REQUIRE(used_again.correct);
        REQUIRE(uut.available_pages() == 0);
      }
    }
  }
}

SCENARIO("Freed pages are used again before the large blocks are broken down")
{
  auto seed = GENERATE(as<std::optional<uint64_t>>{}, std::nullopt, 1, 2);

  GIVEN("A memory of 16384 pages that were all allocated one by one, and then freed")
  {
    buddy_allocator uut{page_number{0}, page_number{16384}, seed, 16};
    std::vector<page_number> pages{};
    for (uint64_t page = 0; page < 16384; ++page) {
      pages.push_back(uut.allocate(0, page).value());
    }
    for (auto page : pages) {
      uut.release(page, 0);
    }

    WHEN("A quarter of the memory is allocated again")
    {
      for (uint64_t page = 0; page < 4096; ++page) {
        uut.allocate(0, page);
      }

      THEN("Most of the other memory is still in blocks of 256 pages")
      {
        std::size_t large_blocks = 0;
        while (uut.allocate(8, large_blocks).has_value()) {
          ++large_blocks;
        }
        REQUIRE(large_blocks >= 40); // 48 is the most that fit
      }
    }
  }
}

SCENARIO("Pages of different sizes share the physical memory")
{
  auto seed = GENERATE(as<std::optional<uint64_t>>{}, std::nullopt, 1, 2);
  auto min_blocks = GENERATE(as<std::size_t>{}, 0, 16, 256);

  GIVEN("A memory of 4096 pages, of which the first 256 are not used")
  {
    constexpr uint64_t begin = 256, end = 4096;
    buddy_allocator uut{page_number{begin}, page_number{end}, seed, min_blocks};
    used_pages used{begin, end};
    REQUIRE(uut.available_pages() == end - begin);

    WHEN("Pages of six sizes are allocated until the memory is full")
    {
      std::size_t expected = end - begin;
      bool counted = true, complete = true;
      const std::vector<std::size_t> orders{0, 1, 0, 3, 0, 5, 9, 0, 11, 1};
      std::set<std::size_t> refused{};
      for (uint64_t i = 0; uut.available_pages() > 0 && i < 100000; ++i) {
        const auto order = orders.at(i % std::size(orders));
        const auto block = uut.allocate(order, i);
        if (block.has_value()) {
          used.add(*block, order);
          expected -= 1ull << order;
        } else if (refused.insert(order).second) {
          complete &= !used.has_free_block(order);
        }
        counted &= uut.available_pages() == expected;
      }

      THEN("They are aligned to their size and do not overlap") { REQUIRE(used.correct); }
      THEN("A page is only refused if there is no free block of its size") { REQUIRE(complete); }
      THEN("The whole memory is used")
      {
        REQUIRE(counted);
        REQUIRE(uut.available_pages() == 0);
        REQUIRE_FALSE(uut.allocate(0, 0).has_value());
      }
    }
  }
}

SCENARIO("Small pages do not use up the large blocks")
{
  auto seed = GENERATE(as<std::optional<uint64_t>>{}, std::nullopt, 1, 2, 3);

  GIVEN("A memory of 4 GiB, of which 256 MiB are used as pages of 4 KiB")
  {
    buddy_allocator uut{page_number{256}, page_number{1ull << 20}, seed};
    for (uint64_t page = 0; page < 65536; ++page) {
      uut.allocate(0, page);
    }

    THEN("Almost all of the other memory can be used as pages of 2 MiB")
    {
      std::size_t large_pages = 0;
      while (uut.allocate(9, large_pages).has_value()) {
        ++large_pages;
      }
      REQUIRE(large_pages >= 2047 - 128 - 8); // the small pages need 128 blocks of 2 MiB, and the list has up to 4096 other pages
    }
  }
}

SCENARIO("The address of a page does not depend on small changes in the order of the page faults")
{
  auto order = GENERATE(as<std::size_t>{}, 0, 4);
  auto stride = GENERATE(as<uint64_t>{}, 1, 512);

  GIVEN("The same page faults in two slightly different orders")
  {
    std::vector<uint64_t> pages(32768);
    std::generate(std::begin(pages), std::end(pages), [page = uint64_t{0x10000}, stride]() mutable { return page += stride; });
    buddy_allocator first{page_number{256}, page_number{1ull << 24}, 1}, second{page_number{256}, page_number{1ull << 24}, 1};
    std::map<uint64_t, std::optional<page_number>> expected{};
    for (auto page : pages) {
      expected[page] = first.allocate(order, page);
    }

    WHEN("They are allocated in the second order")
    {
      for (auto it = std::begin(pages); it != std::end(pages); it += 8) {
        std::reverse(it, std::next(it, 8));
      }
      const auto same = std::count_if(std::begin(pages), std::end(pages), [&](auto page) { return second.allocate(order, page) == expected.at(page); });
      THEN("Almost all pages have the same address") { REQUIRE(same > static_cast<long>(std::size(pages) * 97 / 100)); }
    }
  }
}

SCENARIO("The buddy allocator supports very large memories")
{
  GIVEN("A memory of 1 EiB")
  {
    buddy_allocator uut{page_number{256}, page_number{1ull << 48}, 1};
    REQUIRE(uut.available_pages() == (1ull << 48) - 256);
    REQUIRE(uut.allocate(18, 0).has_value());
    REQUIRE(uut.allocate(0, 0).has_value());
  }
}
