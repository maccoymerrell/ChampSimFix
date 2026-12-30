#include <catch.hpp>

#include "cache.h"
#include "defaults.hpp"
#include "mocks.hpp"

#pragma GCC diagnostic ignored "-Wdeprecated-declarations" // get_set() is the public view of the set index

SCENARIO("A cache whose set count is not a power of two indexes with the low bits that fit")
{
  GIVEN("A cache with 1000 sets")
  {
    do_nothing_MRC mock_ll;
    to_rq_MRP mock_ul;
    CACHE uut{champsim::modules::ModuleBuilder{"t418_cache", "DEFAULT_CACHE", champsim::defaults::default_l1d()}
                  .add_parameter("num_sets", static_cast<uint32_t>(1000))
                  .add_parameter("mshr_size", static_cast<uint32_t>(8))
                  .add_parameter("upper_levels", std::vector<champsim::modules::channel_module*>{&mock_ul.queues})
                  .add_parameter("lower_level", static_cast<champsim::modules::channel_module*>(&mock_ll.queues))};

    const auto offset_bits = champsim::to_underlying(uut.OFFSET_BITS);

    THEN("The index is the nine bits above the block offset")
    {
      for (uint64_t block : {0ULL, 1ULL, 511ULL, 512ULL, 999ULL, 1000ULL, 1023ULL, 0xdeadbeefULL}) {
        REQUIRE(uut.get_set(block << offset_bits) == (block & 511));
      }
    }
  }
}
