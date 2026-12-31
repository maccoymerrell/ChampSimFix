#include <algorithm>
#include <catch.hpp>
#include <iterator>
#include <numeric>
#include <optional>
#include <set>
#include <vector>

#include "buddy_allocator.h"
#include "page_size.hpp"

using champsim::buddy_allocator;
using champsim::page_number;
using champsim::test::pages;
using namespace champsim::data::data_literals;

namespace
{
buddy_allocator::owner page(uint64_t vpage) { return {0, 0, page_number{vpage}}; }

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
  GIVEN("A memory of 16 pages, without a seed")
  {
    buddy_allocator uut{page_number{0}, page_number{16}, std::nullopt};

    WHEN("A page is allocated")
    {
      REQUIRE(uut.allocate(pages(0), page(0)) == page_number{0});

      THEN("The next blocks come from the remaining halves, and not from a larger block")
      {
        REQUIRE(uut.allocate(pages(0), page(0)) == page_number{1});
        REQUIRE(uut.allocate(pages(0), page(0)) == page_number{2});
        REQUIRE(uut.allocate(pages(1), page(0)) == page_number{4});
        REQUIRE(uut.allocate(pages(0), page(0)) == page_number{3});
        REQUIRE(uut.allocate(pages(3), page(0)) == page_number{8});
        REQUIRE_FALSE(uut.allocate(pages(2), page(0)).has_value());
        REQUIRE(uut.allocate(pages(1), page(0)) == page_number{6});
        REQUIRE_FALSE(uut.allocate(pages(0), page(0)).has_value());
      }
    }
  }
}

SCENARIO("The buddy allocator merges free blocks")
{
  auto num_queues = GENERATE(as<std::size_t>{}, 1, 16, 2048);

  GIVEN("A memory with these bounds that is allocated in blocks of different sizes")
  {
    auto [begin, end] = GENERATE(table<uint64_t, uint64_t>({{0, 4096}, {256, 4096}, {3, 3001}}));
    buddy_allocator uut{page_number{begin}, page_number{end}, 1, num_queues};
    used_pages used{begin, end};
    std::vector<std::pair<page_number, std::size_t>> blocks{};
    for (uint64_t i = 0; i < 4 * end; ++i) {
      const std::size_t order = i < 200 ? i * 7 % 5 : 0;
      if (auto block = uut.allocate(pages(order), page(i)); block.has_value()) {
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
        uut.release(block, pages(order));
      }

      THEN("The largest blocks are available again")
      {
        REQUIRE(uut.available_pages() == end - begin);
        used_pages used_again{begin, end};
        for (std::size_t order = 13; order-- > 0;) {
          for (auto block = uut.allocate(pages(order), page(0)); block.has_value(); block = uut.allocate(pages(order), page(0))) {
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
    std::vector<page_number> used{};
    for (uint64_t vpage = 0; vpage < 16384; ++vpage) {
      used.push_back(uut.allocate(pages(0), page(vpage)).value());
    }
    for (auto block : used) {
      uut.release(block, pages(0));
    }

    WHEN("A quarter of the memory is allocated again")
    {
      for (uint64_t vpage = 0; vpage < 4096; ++vpage) {
        uut.allocate(pages(0), page(vpage));
      }

      THEN("Most of the other memory is still in blocks of 256 pages")
      {
        std::size_t large_blocks = 0;
        while (uut.allocate(pages(8), page(large_blocks)).has_value()) {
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
  auto num_queues = GENERATE(as<std::size_t>{}, 1, 16, 256);
  champsim::test::with_page_size page_size{GENERATE(as<champsim::data::bytes>{}, 2_kiB, 4_kiB, 64_kiB, 1_GiB)};

  GIVEN("A memory of 4096 pages, of which the first 256 are not used")
  {
    constexpr uint64_t begin = 256, end = 4096;
    buddy_allocator uut{page_number{begin}, page_number{end}, seed, num_queues};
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
        const auto block = uut.allocate(pages(order), page(i));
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
        REQUIRE_FALSE(uut.allocate(pages(0), page(0)).has_value());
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
    for (uint64_t vpage = 0; vpage < 65536; ++vpage) {
      uut.allocate(pages(0), page(vpage));
    }

    THEN("Almost all of the other memory can be used as pages of 2 MiB")
    {
      std::size_t large_pages = 0;
      while (uut.allocate(pages(9), page(large_pages)).has_value()) {
        ++large_pages;
      }
      REQUIRE(large_pages >= 2047 - 128 - 128); // the small pages need 128 blocks of 2 MiB. As much is free, but broken down for the queues.
    }
  }
}

SCENARIO("The address of a page does not depend on small changes in the page faults")
{
  auto orders = GENERATE(as<std::vector<std::size_t>>{}, std::vector<std::size_t>{0}, std::vector<std::size_t>{4}, std::vector<std::size_t>{0, 0, 0, 9},
                         std::vector<std::size_t>{0, 0, 2, 0, 9, 0, 2});
  auto seed = GENERATE(as<uint64_t>{}, 1, 2);

  GIVEN("Pages of these sizes in 64 GiB of memory")
  {
    constexpr uint64_t num_pages = 32768;
    std::vector<uint64_t> faults(num_pages);
    std::iota(std::begin(faults), std::end(faults), 0);
    auto allocate = [orders](buddy_allocator& uut, uint64_t i) {
      return uut.allocate(pages(orders.at(i % std::size(orders))), page(i * 512));
    };

    buddy_allocator first{page_number{256}, page_number{1ull << 24}, seed}, second{page_number{256}, page_number{1ull << 24}, seed};
    std::vector<std::optional<page_number>> expected{};
    std::transform(std::begin(faults), std::end(faults), std::back_inserter(expected), [&](auto i) { return allocate(first, i); });

    WHEN("The order of the page faults changes")
    {
      for (auto it = std::begin(faults); it != std::end(faults); it += 8) {
        std::reverse(it, std::next(it, 8));
      }
      const auto same = std::count_if(std::begin(faults), std::end(faults), [&](auto i) { return allocate(second, i) == expected.at(i); });
      THEN("Almost all pages have the same address") { REQUIRE(same > static_cast<long>(num_pages * 98 / 100)); }
    }

    WHEN("There are a few other pages")
    {
      const auto same = std::count_if(std::begin(faults), std::end(faults), [&](auto i) {
        if (i % 10000 == 0) {
          second.allocate(pages(0), page((1ull << 40) + i));
        }
        return allocate(second, i) == expected.at(i);
      });
      THEN("Almost all pages have the same address") { REQUIRE(same > static_cast<long>(num_pages * 98 / 100)); }
    }
  }
}

SCENARIO("A page does not depend on the other pages in the same queue")
{
  GIVEN("Two buddy allocators with few queues")
  {
    buddy_allocator first{page_number{256}, page_number{1ull << 24}, 1, 256}, second{page_number{256}, page_number{1ull << 24}, 1, 256};

    WHEN("One of them has one more page for every 100 pages")
    {
      std::size_t same = 0;
      for (uint64_t vpage = 0; vpage < 32768; ++vpage) {
        if (vpage % 100 == 0) {
          second.allocate(pages(0), page((1ull << 40) + vpage));
        }
        same += first.allocate(pages(0), page(vpage)) == second.allocate(pages(0), page(vpage)) ? 1 : 0;
      }
      THEN("Most of the pages have the same address") { REQUIRE(same > 32768 * 3 / 4); }
    }
  }
}

SCENARIO("The buddy allocator supports very large memories")
{
  GIVEN("A memory of 1 EiB")
  {
    buddy_allocator uut{page_number{256}, page_number{1ull << 48}, 1};
    REQUIRE(uut.available_pages() == (1ull << 48) - 256);
    REQUIRE(uut.allocate(pages(18), page(0)).has_value());
    REQUIRE(uut.allocate(pages(0), page(0)).has_value());
  }
}

SCENARIO("The buddy allocator only has blocks of a power of two of pages")
{
  buddy_allocator uut{page_number{0}, page_number{16}, 1};
  auto size = GENERATE(as<champsim::data::bytes>{}, 0_kiB, 2_kiB, 5_kiB, 12_kiB, -4_kiB);
  THEN("Other sizes are an error")
  {
    REQUIRE_THROWS(uut.allocate(size, page(0)));
    REQUIRE_THROWS(uut.release(page_number{0}, size));
    REQUIRE(uut.available_pages() == 16);
  }
  THEN("A block that is larger than the memory is not available") { REQUIRE_FALSE(uut.allocate(1_TiB, page(0)).has_value()); }
  THEN("The number of queues must be a power of two")
  {
    auto num_queues = GENERATE(as<std::size_t>{}, 0, 3);
    REQUIRE_THROWS(buddy_allocator{page_number{0}, page_number{16}, 1, num_queues});
  }
}

SCENARIO("Each page has its own hash")
{
  GIVEN("Pages that only differ in the address space, the level, or the upper or lower bits of the address")
  {
    constexpr uint64_t last_page = (1ull << 52) - 1;
    std::vector<buddy_allocator::owner> owners{};
    for (uint32_t address_space : {0u, 1u, 256u, 0xffffffffu}) {
      for (auto level : std::vector<std::size_t>{0, 1, 16}) {
        for (uint64_t vpage : std::vector<uint64_t>{0, 1, 1ull << 51, last_page}) {
          owners.push_back({address_space, level, page_number{vpage}});
        }
      }
    }

    THEN("They get different blocks from the same memory")
    {
      buddy_allocator memory{page_number{256}, page_number{1ull << 24}, 1, 1ull << 14};
      memory.allocate(4_kiB, {}); // fills the queues
      std::set<page_number> blocks{};
      for (auto owner : owners) {
        auto uut = memory;
        blocks.insert(uut.allocate(4_kiB, owner).value());
      }
      REQUIRE(std::size(blocks) == std::size(owners));
    }
  }
}
