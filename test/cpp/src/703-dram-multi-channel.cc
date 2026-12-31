#include <algorithm>
#include <catch.hpp>
#include <set>

#include "defaults.hpp"
#include "dram_controller.h"
#include "mocks.hpp"

namespace
{
champsim::channel make_upper_channel_703()
{
  return champsim::channel{champsim::modules::ModuleBuilder{"t703_channel", "DEFAULT_CHANNEL", champsim::defaults::default_channel()}
                               .add_parameter("rq_size", std::size_t{64})
                               .add_parameter("pq_size", std::size_t{64})
                               .add_parameter("wq_size", std::size_t{64})
                               .add_parameter("offset_bits", champsim::data::bits{6})};
}

champsim::modules::ModuleBuilder controller_builder_703(std::size_t dram_channels, champsim::channel& upper)
{
  return champsim::modules::ModuleBuilder{"t703_uut", "DEFAULT_MEMORY_CONTROLLER", champsim::defaults::default_memory_controller()}
      .add_parameter("channels", dram_channels)
      .add_parameter("ul_channels", std::vector<champsim::modules::channel_module*>{&upper});
}

// A read of the given block that asks for its response
champsim::channel::request_type read_of_703(uint64_t block)
{
  champsim::channel::request_type request;
  request.type = access_type::LOAD;
  request.address = champsim::address{block << 6};
  request.v_address = request.address;
  request.data = champsim::address{block};
  request.response_requested = true;
  return request;
}
} // namespace

SCENARIO("A memory controller with several channels serves the requests of each of them")
{
  GIVEN("A memory controller with more than one channel")
  {
    const auto dram_channels = GENERATE(as<std::size_t>{}, 2, 4);
    auto upper = make_upper_channel_703();
    MEMORY_CONTROLLER uut{controller_builder_703(dram_channels, upper)};
    uut.warmup = false;
    uut.begin_phase();

    THEN("It has that many channels") { REQUIRE(uut.get_num_channels() == dram_channels); }

    WHEN("Reads that between them use every channel are issued and the controller is operated")
    {
      // Consecutive blocks differ in the address bits just above the block offset, which select the channel.
      const uint64_t num_requests = 4 * dram_channels;
      std::set<unsigned long> channels_used;
      for (uint64_t block = 0; block < num_requests; ++block) {
        auto request = read_of_703(block);
        channels_used.insert(uut.channels[0].address_mapping.get_channel(request.address));
        REQUIRE(upper.add_rq(request));
      }
      REQUIRE(channels_used.size() == dram_channels);

      std::set<champsim::address> answered;
      for (int cycle = 0; cycle < 20000 && answered.size() < num_requests; ++cycle) {
        uut._operate();
        for (const auto& response : upper.returned) {
          answered.insert(response.data);
        }
        upper.returned.clear();
      }

      THEN("Every read is answered") { REQUIRE(answered.size() == num_requests); }

      THEN("Every channel took the reads addressed to it")
      {
        for (std::size_t i = 0; i < dram_channels; ++i) {
          const auto stats = uut.get_sim_stats(i);
          CAPTURE(i);
          REQUIRE(stats.RQ_ROW_BUFFER_HIT + stats.RQ_ROW_BUFFER_MISS == num_requests / dram_channels);
        }
      }

      THEN("No channel is left with a transfer in flight")
      {
        for (const auto& channel : uut.channels) {
          REQUIRE(std::none_of(std::begin(channel.bank_request), std::end(channel.bank_request), [](const auto& bank) { return bank.valid; }));
        }
      }
    }
  }
}
