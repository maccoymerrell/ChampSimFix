#include <catch.hpp>

#include <array>

#include "bandwidth.h"
#include "core_stats.h"
#include "defaults.hpp"
#include "instr.h"
#include "mocks.hpp"
#include "modules.h"
#include "ooo_cpu.h"
#include "stat_report.h"

namespace
{
// The plaintext half of the merged stat formatter.
std::vector<std::string> plaintext(const cpu_stats& stats)
{
  champsim::stat_report report;
  champsim::modules::core_module::format_stats(stats, report);
  return report.text();
}
} // namespace

TEST_CASE("An empty core stats prints zero")
{
  cpu_stats given{};
  given.name = "test_cpu";

  std::vector<std::string> expected{"test_cpu cumulative IPC: - instructions: 0 cycles: 0",
                                    "test_cpu Branch Prediction Accuracy: -% MPKI: - Average ROB Occupancy at Mispredict: -",
                                    "Branch type MPKI",
                                    "BRANCH_DIRECT_JUMP: -",
                                    "BRANCH_INDIRECT: -",
                                    "BRANCH_CONDITIONAL: -",
                                    "BRANCH_DIRECT_CALL: -",
                                    "BRANCH_INDIRECT_CALL: -",
                                    "BRANCH_RETURN: -"};

  REQUIRE_THAT(plaintext(given), Catch::Matchers::RangeEquals(expected));
}

TEST_CASE("The number of instructions and cycles modifies the IPC")
{
  cpu_stats given{};
  given.name = "test_cpu";
  given.begin_instrs = 0;
  given.begin_cycles = 0;
  given.end_instrs = 100;
  given.end_cycles = 50;

  std::vector<std::string> expected{"test_cpu cumulative IPC: 2 instructions: 100 cycles: 50",
                                    "test_cpu Branch Prediction Accuracy: -% MPKI: 0 Average ROB Occupancy at Mispredict: -",
                                    "Branch type MPKI",
                                    "BRANCH_DIRECT_JUMP: 0",
                                    "BRANCH_INDIRECT: 0",
                                    "BRANCH_CONDITIONAL: 0",
                                    "BRANCH_DIRECT_CALL: 0",
                                    "BRANCH_INDIRECT_CALL: 0",
                                    "BRANCH_RETURN: 0"};

  REQUIRE_THAT(plaintext(given), Catch::Matchers::RangeEquals(expected));
}

TEST_CASE("The number of mispredictions modifies the MPKI")
{
  auto num_misses = 255;
  auto [line_index, miss_type, expected_line] =
      GENERATE(as<std::tuple<std::size_t, branch_type, std::string>>{}, std::tuple{3, branch_type::BRANCH_DIRECT_JUMP, "BRANCH_DIRECT_JUMP: 255"},
               std::tuple{4, branch_type::BRANCH_INDIRECT, "BRANCH_INDIRECT: 255"}, std::tuple{5, branch_type::BRANCH_CONDITIONAL, "BRANCH_CONDITIONAL: 255"},
               std::tuple{6, branch_type::BRANCH_DIRECT_CALL, "BRANCH_DIRECT_CALL: 255"},
               std::tuple{7, branch_type::BRANCH_INDIRECT_CALL, "BRANCH_INDIRECT_CALL: 255"}, std::tuple{8, branch_type::BRANCH_RETURN, "BRANCH_RETURN: 255"});

  cpu_stats given{};
  given.name = "test_cpu";
  given.begin_instrs = 0;
  given.begin_cycles = 0;
  given.end_instrs = 1000;
  given.end_cycles = 500;
  given.total_branch_types.set(miss_type, 2 * num_misses);
  given.branch_type_misses.set(miss_type, num_misses);

  std::vector<std::string> expected{"test_cpu cumulative IPC: 2 instructions: 1000 cycles: 500",
                                    "test_cpu Branch Prediction Accuracy: 50% MPKI: 255 Average ROB Occupancy at Mispredict: 0",
                                    "Branch type MPKI",
                                    "BRANCH_DIRECT_JUMP: 0",
                                    "BRANCH_INDIRECT: 0",
                                    "BRANCH_CONDITIONAL: 0",
                                    "BRANCH_DIRECT_CALL: 0",
                                    "BRANCH_INDIRECT_CALL: 0",
                                    "BRANCH_RETURN: 0"};
  expected.at(line_index) = expected_line;

  REQUIRE_THAT(plaintext(given), Catch::Matchers::RangeEquals(expected));
}

TEST_CASE("The ROB occupancy modifies the flush penalty")
{
  auto num_misses = 100;

  cpu_stats given{};
  given.name = "test_cpu";
  given.begin_instrs = 0;
  given.begin_cycles = 0;
  given.end_instrs = 1000;
  given.end_cycles = 500;
  given.total_branch_types.set(branch_type::BRANCH_DIRECT_JUMP, 2 * num_misses);
  given.branch_type_misses.set(branch_type::BRANCH_DIRECT_JUMP, num_misses);
  given.total_rob_occupancy_at_branch_mispredict = (uint64_t)(10 * num_misses);

  std::vector<std::string> expected{"test_cpu cumulative IPC: 2 instructions: 1000 cycles: 500",
                                    "test_cpu Branch Prediction Accuracy: 50% MPKI: 100 Average ROB Occupancy at Mispredict: 10",
                                    "Branch type MPKI",
                                    "BRANCH_DIRECT_JUMP: 100",
                                    "BRANCH_INDIRECT: 0",
                                    "BRANCH_CONDITIONAL: 0",
                                    "BRANCH_DIRECT_CALL: 0",
                                    "BRANCH_INDIRECT_CALL: 0",
                                    "BRANCH_RETURN: 0"};

  REQUIRE_THAT(plaintext(given), Catch::Matchers::RangeEquals(expected));
}

TEST_CASE("The core's end_phase reports the instructions and cycles of its own phase")
{
  do_nothing_MRC mock_L1I, mock_L1D;
  O3_CPU uut{champsim::modules::ModuleBuilder{"t198_core", "DEFAULT_CORE", test_core_defaults("t198_core_producer")}
                 .add_parameter("fetch_queues", static_cast<champsim::modules::channel_module*>(&mock_L1I.queues))
                 .add_parameter("data_queues", static_cast<champsim::modules::channel_module*>(&mock_L1D.queues))};

  // Feed the core some instructions and run it until they have all retired; returns the cycles taken.
  uint64_t next_id = 1;
  auto run_instructions = [&](std::size_t count) {
    const auto target = uut.num_retired + static_cast<long long>(count);
    for (std::size_t i = 0; i < count; ++i) {
      auto instr = champsim::test::instruction_with_ip(0x1000 + 4 * next_id);
      instr.instr_id = next_id++;
      uut.modify_ifetch_buffer([&](auto& buf) { buf.push_back(instr); });
    }
    long long cycles = 0;
    while (uut.num_retired < target && cycles < 1000) {
      for (auto* op : std::array<champsim::operable*, 3>{{&uut, &mock_L1I, &mock_L1D}})
        op->_operate();
      ++cycles;
    }
    REQUIRE(uut.num_retired == target);
    return cycles;
  };

  uut._begin_phase(true);
  run_instructions(5);

  // The measured phase: only what happens from here on is its to report
  uut._begin_phase(false);
  const auto cycles = run_instructions(3);

  champsim::stat_report report;
  uut.end_phase(report);

  std::vector<std::string> expected{fmt::format("CPU 0 cumulative IPC: {:.4g} instructions: 3 cycles: {}", 3.0 / static_cast<double>(cycles), cycles),
                                    "CPU 0 Branch Prediction Accuracy: -% MPKI: 0 Average ROB Occupancy at Mispredict: -",
                                    "Branch type MPKI",
                                    "BRANCH_DIRECT_JUMP: 0",
                                    "BRANCH_INDIRECT: 0",
                                    "BRANCH_CONDITIONAL: 0",
                                    "BRANCH_DIRECT_CALL: 0",
                                    "BRANCH_INDIRECT_CALL: 0",
                                    "BRANCH_RETURN: 0"};
  REQUIRE_THAT(report.text(), Catch::Matchers::RangeEquals(expected));

  const auto& json = report.json_object();
  REQUIRE(json.at("instructions") == 3);
  REQUIRE(json.at("cycles") == cycles);
  REQUIRE(json.at("mispredict").size() == 6);
  REQUIRE(json.at("mispredict").at("BRANCH_CONDITIONAL") == 0);
}
