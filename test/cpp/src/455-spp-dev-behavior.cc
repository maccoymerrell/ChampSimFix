#include <algorithm>
#include <catch.hpp>

#include "cache.h"
#include "defaults.hpp"
#include "mocks.hpp"

SCENARIO("The spp_dev prefetcher follows a stride within a page, whatever the size of the cache's MSHR")
{
  const auto mshr_size = GENERATE(as<uint32_t>{}, 1, 8);
  GIVEN("A cache with the spp_dev prefetcher")
  {
    do_nothing_MRC mock_ll;
    do_nothing_MRC mock_lt;
    to_rq_MRP mock_ul{[](auto x, auto y) {
      return x.v_address == y.v_address;
    }};
    CACHE uut{champsim::modules::ModuleBuilder{"t455_cache", "DEFAULT_CACHE", champsim::defaults::default_l2c()}
                  .add_parameter("mshr_size", mshr_size)
                  .add_parameter("upper_levels", std::vector<champsim::modules::channel_module*>{&mock_ul.queues})
                  .add_parameter("lower_level", static_cast<champsim::modules::channel_module*>(&mock_ll.queues))
                  .add_parameter("lower_translate", static_cast<champsim::modules::channel_module*>(&mock_lt.queues))
                  .add_submodule("prefetcher", champsim::modules::ModuleBuilder{"t455_spp_dev", "spp_dev"})};

    std::array<champsim::operable*, 4> elements{{&mock_ll, &mock_lt, &mock_ul, &uut}};
    for (auto elem : elements) {
      elem->initialize();
      elem->warmup = false;
      elem->begin_phase();
    }

    WHEN("Loads step through a page one block at a time")
    {
      const champsim::block_number first{champsim::address{0xdeadbeef0000}};
      constexpr long num_loads = 16;
      for (long i = 0; i < num_loads; ++i) {
        decltype(mock_ul)::request_type load;
        load.address = champsim::address{first + i};
        load.v_address = load.address;
        load.ip = champsim::address{0xcafecafe};
        load.instr_id = static_cast<uint64_t>(i + 1);
        load.cpu = 0;
        REQUIRE(mock_ul.issue(load));
        for (int cycle = 0; cycle < 100; ++cycle)
          for (auto elem : elements)
            elem->_operate();
      }

      THEN("A block of the page beyond the last load was asked of the lower level")
      {
        const auto beyond = std::count_if(std::begin(mock_ll.addresses), std::end(mock_ll.addresses), [&](champsim::address asked) {
          return champsim::block_number{asked} >= first + num_loads && champsim::page_number{asked} == champsim::page_number{first};
        });
        REQUIRE(beyond > 0);
      }
    }
  }
}
