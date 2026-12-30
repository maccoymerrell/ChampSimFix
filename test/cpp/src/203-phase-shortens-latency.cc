#include <catch.hpp>

#include "defaults.hpp"
#include "instr.h"
#include "mocks.hpp"
#include "ooo_cpu.h"

namespace
{
// The cycle at which each address first reached the L1D.
std::vector<std::pair<int, champsim::address>> arrivals_when_warmup_follows(unsigned schedule_latency, unsigned execute_latency, int measured_cycles)
{
  do_nothing_MRC mock_L1I, mock_L1D;
  O3_CPU uut{champsim::modules::ModuleBuilder{"t203_core", "DEFAULT_CORE", test_core_defaults("t203_core_producer")}
                 .add_parameter("fetch_queues", static_cast<champsim::modules::channel_module*>(&mock_L1I.queues))
                 .add_parameter("data_queues", static_cast<champsim::modules::channel_module*>(&mock_L1D.queues))
                 .add_parameter("schedule_latency", schedule_latency)
                 .add_parameter("execute_latency", execute_latency)};
  std::array<champsim::operable*, 3> elements{{&uut, &mock_L1I, &mock_L1D}};

  std::vector<std::pair<int, champsim::address>> arrivals;
  int cycle = 0;
  auto run = [&](int cycles) {
    for (int i = 0; i < cycles; ++i, ++cycle) {
      const auto seen = std::size(mock_L1D.addresses);
      for (auto op : elements)
        op->_operate();
      for (auto idx = seen; idx < std::size(mock_L1D.addresses); ++idx)
        arrivals.emplace_back(cycle, mock_L1D.addresses.at(idx));
    }
  };
  auto dispatch_load = [&](uint64_t id, champsim::address ip, champsim::address location) {
    auto load = champsim::test::instruction_with_ip_and_source_memory(ip, location);
    load.instr_id = id;
    load.ready_time = champsim::chrono::clock::time_point{};
    uut.DISPATCH_BUFFER.push_back(load);
  };

  // An elder load enters during a measured phase and takes the full latencies...
  uut._begin_phase(false);
  dispatch_load(1, champsim::address{2000}, champsim::address{0xaaaa0000});
  run(measured_cycles);

  // ...then a warmup phase begins, where latencies are zero, and a younger load follows it.
  uut._begin_phase(true);
  dispatch_load(2, champsim::address{2004}, champsim::address{0xbbbb0000});
  run(30);

  return arrivals;
}
} // namespace

SCENARIO("An instruction that becomes ready before its elders is not held behind them")
{
  const champsim::address elder{0xaaaa0000};
  const champsim::address younger{0xbbbb0000};
  auto cycle_of = [](const auto& arrivals, champsim::address location) {
    auto found = std::find_if(std::begin(arrivals), std::end(arrivals), [location](const auto& arrival) { return arrival.second == location; });
    return found != std::end(arrivals) ? found->first : -1;
  };

  GIVEN("A long scheduling latency in the measured phase")
  {
    auto arrivals = arrivals_when_warmup_follows(6, 0, 2);
    THEN("The younger load, dispatched in warmup, reaches the cache first")
    {
      REQUIRE(cycle_of(arrivals, younger) == 5);
      REQUIRE(cycle_of(arrivals, elder) == 8);
    }
  }

  GIVEN("A long execution latency in the measured phase")
  {
    auto arrivals = arrivals_when_warmup_follows(0, 6, 4);
    THEN("The younger load, executed in warmup, reaches the cache first")
    {
      REQUIRE(cycle_of(arrivals, younger) == 7);
      REQUIRE(cycle_of(arrivals, elder) == 9);
    }
  }
}
