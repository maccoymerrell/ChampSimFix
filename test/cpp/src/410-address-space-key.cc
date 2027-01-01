#include <catch.hpp>

#include "cache.h"
#include "defaults.hpp"
#include "mocks.hpp"

namespace
{
// A lookup for the same address from the given address space.
champsim::channel::request_type lookup(champsim::origin::id_type asid, bool virtual_key)
{
  static uint64_t id = 1;
  champsim::channel::request_type pkt;
  pkt.address = champsim::address{0xdeadbeef};
  pkt.v_address = pkt.address;
  pkt.is_translated = true;
  pkt.virtual_key = virtual_key;
  pkt.instr_id = id++;
  pkt.origin = champsim::origin{0, asid};
  pkt.type = access_type::LOAD;
  return pkt;
}

long hits(const CACHE& uut) { return uut.sim_stats.hits.value_or(std::pair{access_type::LOAD, champsim::origin::id_type{0}}, 0); }
} // namespace

SCENARIO("A cache entry filled by a virtual key is only hit from its own address space")
{
  GIVEN("A cache holding an entry filled from address space 0")
  {
    auto virtual_key = GENERATE(true, false);

    do_nothing_MRC mock_ll;
    to_rq_MRP mock_ul;
    CACHE uut{champsim::modules::ModuleBuilder{"t410_cache", "DEFAULT_CACHE", champsim::defaults::default_l1d()}
                  .add_parameter("mshr_size", static_cast<uint32_t>(8))
                  .add_parameter("upper_levels", std::vector<champsim::modules::channel_module*>{&mock_ul.queues})
                  .add_parameter("lower_level", static_cast<champsim::modules::channel_module*>(&mock_ll.queues))};

    std::array<champsim::operable*, 3> elements{{&uut, &mock_ll, &mock_ul}};
    for (auto elem : elements) {
      elem->initialize();
      elem->_begin_phase(false);
    }

    REQUIRE(mock_ul.issue(lookup(0, virtual_key)));
    for (auto i = 0; i < 100; ++i)
      for (auto elem : elements)
        elem->_operate();
    const auto hits_after_fill = hits(uut);
    const auto forwarded_after_fill = mock_ll.packet_count();

    WHEN("The same address is looked up from address space 0")
    {
      REQUIRE(mock_ul.issue(lookup(0, virtual_key)));
      for (auto i = 0; i < 100; ++i)
        for (auto elem : elements)
          elem->_operate();

      THEN("It hits")
      {
        REQUIRE(hits(uut) == hits_after_fill + 1);
        REQUIRE(mock_ll.packet_count() == forwarded_after_fill);
      }
    }

    WHEN("The same address is looked up from address space 1")
    {
      REQUIRE(mock_ul.issue(lookup(1, virtual_key)));
      for (auto i = 0; i < 100; ++i)
        for (auto elem : elements)
          elem->_operate();

      if (virtual_key) {
        THEN("A virtual key misses: the address names a different page there")
        {
          REQUIRE(hits(uut) == hits_after_fill);
          REQUIRE(mock_ll.packet_count() == forwarded_after_fill + 1);
        }
      } else {
        THEN("A physical address hits: it is the same memory whoever asks")
        {
          REQUIRE(hits(uut) == hits_after_fill + 1);
          REQUIRE(mock_ll.packet_count() == forwarded_after_fill);
        }
      }
    }
  }
}

SCENARIO("An invalidation by address removes every entry at that address, or only those of the address space it is scoped to")
{
  GIVEN("A cache filled with one address from address spaces 0 and 1")
  {
    auto virtual_key = GENERATE(true, false);
    auto scoped = GENERATE(true, false);

    do_nothing_MRC mock_ll;
    to_rq_MRP mock_ul;
    CACHE uut{champsim::modules::ModuleBuilder{"t410_inval_cache", "DEFAULT_CACHE", champsim::defaults::default_l1d()}
                  .add_parameter("mshr_size", static_cast<uint32_t>(8))
                  .add_parameter("upper_levels", std::vector<champsim::modules::channel_module*>{&mock_ul.queues})
                  .add_parameter("lower_level", static_cast<champsim::modules::channel_module*>(&mock_ll.queues))};

    std::array<champsim::operable*, 3> elements{{&uut, &mock_ll, &mock_ul}};
    for (auto elem : elements) {
      elem->initialize();
      elem->_begin_phase(false);
    }
    auto look_up = [&](champsim::origin::id_type asid) {
      const auto hits_before = hits(uut);
      REQUIRE(mock_ul.issue(lookup(asid, virtual_key)));
      for (auto i = 0; i < 100; ++i)
        for (auto elem : elements)
          elem->_operate();
      return hits(uut) > hits_before;
    };
    look_up(0);
    look_up(1);

    WHEN("The address is invalidated" + std::string{scoped ? " for address space 1" : ""})
    {
      if (scoped)
        uut.invalidate_entry(champsim::address{0xdeadbeef}, champsim::origin{}.with_producer(1));
      else
        uut.invalidate_entry(champsim::address{0xdeadbeef});

      THEN("Address space 1 no longer finds it") { REQUIRE_FALSE(look_up(1)); }
      if (virtual_key && scoped) {
        THEN("Address space 0 still finds its own entry") { REQUIRE(look_up(0)); }
      } else {
        THEN("Address space 0 no longer finds it either") { REQUIRE_FALSE(look_up(0)); }
      }
    }
  }
}

SCENARIO("Outstanding misses for a virtual key merge only within one address space")
{
  GIVEN("A cache whose lower level is slow")
  {
    auto virtual_key = GENERATE(true, false);
    auto second_asid = GENERATE(champsim::origin::id_type{0}, champsim::origin::id_type{1});

    do_nothing_MRC mock_ll{20};
    to_rq_MRP mock_ul;
    CACHE uut{champsim::modules::ModuleBuilder{"t410_cache_merge", "DEFAULT_CACHE", champsim::defaults::default_l1d()}
                  .add_parameter("mshr_size", static_cast<uint32_t>(8))
                  .add_parameter("upper_levels", std::vector<champsim::modules::channel_module*>{&mock_ul.queues})
                  .add_parameter("lower_level", static_cast<champsim::modules::channel_module*>(&mock_ll.queues))};

    std::array<champsim::operable*, 3> elements{{&uut, &mock_ll, &mock_ul}};
    for (auto elem : elements) {
      elem->initialize();
      elem->_begin_phase(false);
    }

    WHEN("Two lookups of one address miss together")
    {
      REQUIRE(mock_ul.issue(lookup(0, virtual_key)));
      REQUIRE(mock_ul.issue(lookup(second_asid, virtual_key)));
      for (auto i = 0; i < 200; ++i)
        for (auto elem : elements)
          elem->_operate();

      const bool separate = virtual_key && second_asid != 0;
      THEN("They go below " + std::string{separate ? "separately" : "as one"}) { REQUIRE(mock_ll.packet_count() == (separate ? 2U : 1U)); }

      THEN("Both are answered")
      {
        REQUIRE_THAT(mock_ul.packets, Catch::Matchers::SizeIs(2));
        REQUIRE(mock_ul.packets.front().return_time > 0);
        REQUIRE(mock_ul.packets.back().return_time > 0);
      }
    }
  }
}
