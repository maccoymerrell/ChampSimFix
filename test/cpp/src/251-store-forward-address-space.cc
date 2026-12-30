#include <catch.hpp>

#include "defaults.hpp"
#include "instr.h"
#include "mocks.hpp"
#include "ooo_cpu.h"

SCENARIO("A store forwards to a later load only within its own address space")
{
  GIVEN("A store and a load of the same virtual address")
  {
    auto load_asid = GENERATE(champsim::origin::id_type{0}, champsim::origin::id_type{1});

    do_nothing_MRC mock_L1I, mock_L1D;
    O3_CPU uut{champsim::modules::ModuleBuilder{"t251_core", "DEFAULT_CORE", test_core_defaults("t251_core_producer")}
                   .add_parameter("fetch_queues", static_cast<champsim::modules::channel_module*>(&mock_L1I.queues))
                   .add_parameter("data_queues", static_cast<champsim::modules::channel_module*>(&mock_L1D.queues))
                   .add_parameter("dispatch_width", champsim::bandwidth::maximum_type{2})};

    const champsim::address location{0xcafe0000};

    auto store = champsim::test::instruction_with_ip(champsim::address{2000});
    store.destination_memory.push_back(location);
    store.instr_id = 1;
    store.origin = champsim::origin{0, 0};

    auto load = champsim::test::instruction_with_ip_and_source_memory(champsim::address{2004}, location);
    load.instr_id = 2;
    load.origin = champsim::origin{0, load_asid};

    uut.DISPATCH_BUFFER.push_back(store);
    uut.DISPATCH_BUFFER.push_back(load);
    for (auto& instr : uut.DISPATCH_BUFFER)
      instr.ready_time = champsim::chrono::clock::time_point{};

    WHEN("Both run to completion")
    {
      for (int i = 0; i < 200; ++i) {
        for (auto op : std::array<champsim::operable*, 3>{{&uut, &mock_L1I, &mock_L1D}})
          op->_operate();
      }

      if (load_asid == 0) {
        THEN("The load takes its data from the store: only the store reaches the cache") { REQUIRE(mock_L1D.packet_count() == 1); }
      } else {
        THEN("The load reads the cache: the store wrote a different address space") { REQUIRE(mock_L1D.packet_count() == 2); }
      }
    }
  }
}
