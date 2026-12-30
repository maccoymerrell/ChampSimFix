#include <catch.hpp>

#include "defaults.hpp"
#include "instr.h"
#include "mocks.hpp"
#include "ooo_cpu.h"

SCENARIO("An instruction may carry more memory operands than a trace record holds")
{
  GIVEN("An instruction with six loads and six stores")
  {
    do_nothing_MRC mock_L1I, mock_L1D;
    O3_CPU uut{champsim::modules::ModuleBuilder{"t252_core", "DEFAULT_CORE", test_core_defaults("t252_core_producer")}
                   .add_parameter("fetch_queues", static_cast<champsim::modules::channel_module*>(&mock_L1I.queues))
                   .add_parameter("data_queues", static_cast<champsim::modules::channel_module*>(&mock_L1D.queues))};

    auto instr = champsim::test::instruction_with_ip(champsim::address{2000});
    instr.instr_id = 1;
    for (uint64_t i = 0; i < 6; ++i) {
      instr.source_memory.push_back(champsim::address{0xaaaa0000 + 0x1000 * i});
      instr.destination_memory.push_back(champsim::address{0xbbbb0000 + 0x1000 * i});
    }
    instr.ready_time = champsim::chrono::clock::time_point{};
    uut.DISPATCH_BUFFER.push_back(instr);

    WHEN("It runs to completion")
    {
      for (int i = 0; i < 200; ++i) {
        for (auto op : std::array<champsim::operable*, 3>{{&uut, &mock_L1I, &mock_L1D}})
          op->_operate();
      }

      THEN("Every operand reached the cache and the instruction retired")
      {
        REQUIRE(mock_L1D.packet_count() == 12);
        REQUIRE(uut.num_retired == 1);
      }
    }
  }
}
