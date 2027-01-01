#include <catch2/catch_test_macros.hpp>
#include <string>

#include "bandwidth.h"
#include "defaults.hpp"
#include "instr.h"
#include "mocks.hpp"
#include "modules.h"
#include "ooo_cpu.h"
#include "origin.h"

namespace {

// A real O3_CPU. With a fetch width of 2 the core's input queue holds 4 instructions.
struct real_core_913 {
  do_nothing_MRC mock_L1I, mock_L1D;
  O3_CPU uut;

  static champsim::modules::ModuleBuilder builder(const std::string& name, do_nothing_MRC& l1i, do_nothing_MRC& l1d)
  {
    auto b = champsim::modules::ModuleBuilder{name, "DEFAULT_CORE", champsim::defaults::default_core()};
    b.add_parameter("fetch_width", champsim::bandwidth::maximum_type{2})
        .add_parameter("fetch_queues", static_cast<champsim::modules::channel_module*>(&l1i.queues))
        .add_parameter("data_queues", static_cast<champsim::modules::channel_module*>(&l1d.queues));
    return b;
  }

  explicit real_core_913(const std::string& name) : uut(builder(name, mock_L1I, mock_L1D)) { uut._begin_phase(false); }
};

} // namespace

TEST_CASE("an instruction arriving without an origin is stamped with the core's identity") {
  real_core_913 core{"t913_real_origin"};
  core.uut.set_consumer_id(5);

  // No identity at all: consumer is the core, and the producer id defaults to the consumer id
  auto unset = champsim::test::instruction_with_ip(0x10);
  unset.origin = champsim::origin{};
  // Producer known, consumer not: only the consumer is filled in
  auto producer_only = champsim::test::instruction_with_ip(0x20);
  producer_only.origin = champsim::origin{champsim::origin::invalid_id, 9};
  // Consumer known, producer not: the producer defaults to the instruction's consumer
  auto consumer_only = champsim::test::instruction_with_ip(0x30);
  consumer_only.origin = champsim::origin{2, champsim::origin::invalid_id};
  // A complete identity is left alone
  auto complete = champsim::test::instruction_with_ip(0x40);
  complete.origin = champsim::origin{2, 7};

  for (const auto& instr : {unset, producer_only, consumer_only, complete})
    core.uut.push_instruction(instr);

  REQUIRE(core.uut.input_queue.size() == 4);
  CHECK(core.uut.input_queue[0].origin == champsim::origin{5, 5});
  CHECK(core.uut.input_queue[1].origin == champsim::origin{5, 9});
  CHECK(core.uut.input_queue[2].origin == champsim::origin{2, 2});
  CHECK(core.uut.input_queue[3].origin == champsim::origin{2, 7});
}
