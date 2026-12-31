#include <algorithm>
#include <catch.hpp>

#include "defaults.hpp"
#include "dram_controller.h"
#include "mocks.hpp"

namespace
{
// A read of the given block that asks for its response
champsim::channel::request_type read_of_704(uint64_t block)
{
  champsim::channel::request_type request;
  request.type = access_type::LOAD;
  request.address = champsim::address{block << 6};
  request.v_address = request.address;
  request.data = champsim::address{block};
  request.response_requested = true;
  return request;
}

// Operate the controller until a bank holds the request, without letting it finish
void operate_until_in_flight_704(MEMORY_CONTROLLER& uut)
{
  auto in_flight = [&uut] {
    const auto& banks = uut.channels[0].bank_request;
    return std::any_of(std::begin(banks), std::end(banks), [](const auto& bank) { return bank.valid; });
  };
  for (int cycle = 0; cycle < 100 && !in_flight(); ++cycle) {
    uut._operate();
  }
  REQUIRE(in_flight());
}

std::size_t operate_and_count_responses_704(MEMORY_CONTROLLER& uut, champsim::channel& upper, int cycles)
{
  std::size_t responses = 0;
  for (int cycle = 0; cycle < cycles; ++cycle) {
    uut._operate();
    responses += std::size(upper.returned);
    upper.returned.clear();
  }
  return responses;
}
} // namespace

SCENARIO("A DRAM request in flight when a warmup phase begins is answered once")
{
  GIVEN("A memory controller with a read that a bank has started on")
  {
    champsim::channel upper{champsim::modules::ModuleBuilder{"t704_channel", "DEFAULT_CHANNEL", champsim::defaults::default_channel()}
                                .add_parameter("rq_size", std::size_t{32})
                                .add_parameter("pq_size", std::size_t{32})
                                .add_parameter("wq_size", std::size_t{32})
                                .add_parameter("offset_bits", champsim::data::bits{6})};
    MEMORY_CONTROLLER uut{
        champsim::modules::ModuleBuilder{"t704_uut", "DEFAULT_MEMORY_CONTROLLER", champsim::defaults::default_memory_controller()}.add_parameter(
            "ul_channels", std::vector<champsim::modules::channel_module*>{&upper})};
    uut._begin_phase(false);
    REQUIRE(upper.add_rq(read_of_704(1)));
    operate_until_in_flight_704(uut);
    REQUIRE(std::empty(upper.returned));

    WHEN("A warmup phase begins and the controller operates in it")
    {
      uut._begin_phase(true);

      THEN("No bank or data bus still holds the request")
      {
        const auto& channel = uut.channels[0];
        REQUIRE(std::none_of(std::begin(channel.bank_request), std::end(channel.bank_request), [](const auto& bank) { return bank.valid; }));
        REQUIRE(channel.active_request == std::end(channel.bank_request));
      }

      auto responses = operate_and_count_responses_704(uut, upper, 1);
      THEN("Warmup answers the request at once") { REQUIRE(responses == 1); }

      AND_WHEN("A measured phase follows")
      {
        uut._begin_phase(false);
        responses += operate_and_count_responses_704(uut, upper, 2000);
        THEN("The request is not answered a second time") { REQUIRE(responses == 1); }
      }
    }

    WHEN("A warmup phase begins and ends before the controller operates again")
    {
      uut._begin_phase(true);
      uut._begin_phase(false);

      THEN("The request waits to be scheduled afresh")
      {
        const auto& queue = uut.channels[0].RQ;
        auto waiting = std::find_if(std::begin(queue), std::end(queue), [](const auto& entry) { return entry.has_value(); });
        REQUIRE(waiting != std::end(queue));
        REQUIRE_FALSE(waiting->value().scheduled);
      }

      const auto responses = operate_and_count_responses_704(uut, upper, 2000);
      THEN("The request is still answered, once") { REQUIRE(responses == 1); }
    }
  }
}
