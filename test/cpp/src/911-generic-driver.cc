#include <catch2/catch_test_macros.hpp>
#include <functional>
#include <string>
#include <vector>
#include <nlohmann/json.hpp>

#include "chrono.h"
#include "modules.h"
#include "operable.h"
#include "phase_controller.h"
#include "phase_info.h"

// The orchestration entry points of champsim.cc. do_cycle ticks the operables once; main is the whole
// run: it assigns identities, initializes the operables, and drives every phase controller until each
// is DONE, returning the stats of the measured phases. These cases run the real main against a mock
// environment. (main's abort path calls std::exit, so it cannot be exercised in-process.)
namespace champsim
{
long do_cycle(std::vector<std::reference_wrapper<champsim::operable>>& operables, champsim::chrono::clock& global_clock);
std::vector<phase_stats> main(modules::environment_module& env);
} // namespace champsim

namespace
{

// A controller that runs a single ROI phase of the given length (nothing is passed in from outside).
nlohmann::json single_phase(const std::string& name, uint64_t length)
{
  nlohmann::json phases = nlohmann::json::array();
  phases.push_back({{"name", name}, {"is_warmup", false}, {"length", length}});
  return phases;
}

// A trivial operable that counts how many times it was operated
struct counting_operable : public champsim::operable {
  long op_count = 0;
  int init_count = 0;
  bool phase_begun = false;
  std::vector<unsigned> ended_phases;

  counting_operable() : champsim::operable(champsim::chrono::picoseconds{250}) {}

  void initialize() override { ++init_count; }

  long operate() override
  {
    ++op_count;
    return 1; // always make progress
  }

  void begin_phase(bool) override { phase_begun = true; }
  void end_phase(champsim::stat_report&) override { ended_phases.push_back(0); }
};

// Mock core whose instruction count advances one per operated cycle, so phases complete naturally.
struct mock_core_911 : public champsim::modules::core_module {
  uint64_t instr_count = 0;
  uint8_t cpu_num_ = 0;
  bool producers_eof_ = false; // a live core with attached producers is not at EOF
  std::vector<bool> phases_begun; // the warmup flag of each phase this core was told began

  explicit mock_core_911(champsim::modules::ModuleBuilder builder) : core_module(champsim::chrono::picoseconds{250})
  {
    cpu_num_ = builder.get_parameter<uint8_t>("cpu_num", true, uint8_t{0});
    set_consumer_id(static_cast<int>(cpu_num_));
  }

  void push_instruction(ooo_model_instr) override {}
  std::size_t instructions_requested() override { return 0; }
  uint64_t sim_instr() const override { return instr_count; }
  uint64_t sim_cycle() const override { return 0; }
  long operate() override
  {
    ++instr_count;
    return 1;
  }
  cpu_stats get_sim_stats() const override { return {}; }
  bool producers_eof() const override { return producers_eof_; }
  void begin_phase(bool warmup) override { phases_begun.push_back(warmup); }
};

static champsim::modules::core_module::register_module<mock_core_911> mock_core_reg_911("MOCK_CORE_911");

// Mock environment that tracks custom operables, mock cores, and the phase controllers main drives
struct mock_env_911 : public champsim::modules::environment_module {
  std::vector<champsim::operable*> operables_;
  std::vector<mock_core_911*> cores_;
  std::vector<champsim::modules::phase_controller*> controllers_;

  explicit mock_env_911(champsim::modules::ModuleBuilder) {}

  std::vector<std::any> view(const std::string& interface_type) const override
  {
    std::vector<std::any> result;
    if (interface_type == "operable") {
      for (auto* op : operables_)
        result.push_back(op);
      for (auto* c : cores_)
        result.push_back(static_cast<champsim::operable*>(static_cast<champsim::modules::core_module*>(c)));
    } else if (interface_type == "module_lifecycle") {
      for (auto* op : operables_)
        result.push_back(static_cast<champsim::module_lifecycle*>(op));
      for (auto* c : cores_)
        result.push_back(static_cast<champsim::module_lifecycle*>(static_cast<champsim::operable*>(static_cast<champsim::modules::core_module*>(c))));
    } else if (interface_type == "core") {
      for (auto* c : cores_)
        result.push_back(static_cast<champsim::modules::core_module*>(c));
    } else if (interface_type == "packet_consumer") {
      for (auto* c : cores_)
        result.push_back(static_cast<champsim::modules::packet_consumer*>(static_cast<champsim::modules::core_module*>(c)));
    } else if (interface_type == "phase_controller") {
      for (auto* pc : controllers_)
        result.push_back(pc);
    }
    return result; // "packet_producer" / "vmem" intentionally resolve to an empty view
  }

  const champsim::modules::ModuleBuilder get_builder_params(const std::string&) const override { return champsim::modules::ModuleBuilder(); }
};

static champsim::modules::environment_module::register_module<mock_env_911> mock_env_reg_911("MOCK_ENV_911");

} // anonymous namespace

TEST_CASE("do_cycle operates all operables and returns progress")
{
  auto env_builder = champsim::modules::ModuleBuilder("env_dc", "MOCK_ENV_911");
  auto* env = champsim::modules::environment_module::create_instance(env_builder, static_cast<champsim::modules::environment_module*>(nullptr));
  auto* mock_env = dynamic_cast<mock_env_911*>(env);

  counting_operable op1, op2;
  mock_env->operables_ = {&op1, &op2};

  champsim::chrono::clock clock;
  clock.tick(champsim::chrono::picoseconds{250});

  auto operables = env->typed_view<champsim::operable>("operable");
  auto progress = champsim::do_cycle(operables, clock);

  REQUIRE(progress == 2);
  REQUIRE(op1.op_count == 1);
  REQUIRE(op2.op_count == 1);
}

TEST_CASE("do_cycle operates the operable furthest behind first")
{
  // Records the order in which the operables of one cycle ran
  struct ordered_operable : public champsim::operable {
    std::vector<int>& order;
    int tag;
    ordered_operable(std::vector<int>& order_, int tag_) : champsim::operable(champsim::chrono::picoseconds{250}), order(order_), tag(tag_) {}
    long operate() override
    {
      order.push_back(tag);
      return 0;
    }
  };

  std::vector<int> order;
  ordered_operable ahead{order, 1}, behind{order, 2};

  // Advance only the first operable, so the second is the one furthest behind
  champsim::chrono::clock clock;
  clock.tick(champsim::chrono::picoseconds{250});
  ahead.operate_on(clock);
  REQUIRE(order == std::vector<int>{1});
  order.clear();

  std::vector<std::reference_wrapper<champsim::operable>> operables{ahead, behind};
  clock.tick(champsim::chrono::picoseconds{250});
  auto progress = champsim::do_cycle(operables, clock);

  REQUIRE(progress == 0);
  // The one behind goes first (and catches up both of the cycles it is owed) before the one ahead
  REQUIRE(order == std::vector<int>{2, 2, 1});
  // The caller's list is left in its declared order: the sort is on a per-cycle copy
  REQUIRE(&operables.front().get() == &ahead);
}

TEST_CASE("main completes a phase when the consumer reaches the phase length")
{
  auto env_builder = champsim::modules::ModuleBuilder("env_hook", "MOCK_ENV_911");
  auto* env = champsim::modules::environment_module::create_instance(env_builder, static_cast<champsim::modules::environment_module*>(nullptr));
  auto* mock_env = dynamic_cast<mock_env_911*>(env);

  // The mock core retires one instruction per cycle
  auto core_builder = champsim::modules::ModuleBuilder("core_hook0", "MOCK_CORE_911").add_parameter("cpu_num", uint8_t{0});
  auto* core = champsim::modules::core_module::create_instance(core_builder, env);
  auto* mc = dynamic_cast<mock_core_911*>(core);
  mock_env->cores_ = {mc};

  counting_operable custom_op;
  mock_env->operables_ = {&custom_op};

  auto pc_builder =
      champsim::modules::ModuleBuilder("pc_hook", "PHASE_CONTROLLER").add_parameter("deadlock_cycles", 1000).add_parameter("phases", single_phase("LengthTest", 5));
  mock_env->controllers_ = {champsim::modules::phase_controller::create_instance(pc_builder, env)};

  auto results = champsim::main(*env);

  // The run stops on the cycle the consumer reaches the phase length, not before and not after
  REQUIRE(mc->instr_count == 5);
  REQUIRE(custom_op.op_count == 5);
  // main initialized the operables once and the controller told them the (non-warmup) phase began
  REQUIRE(custom_op.init_count == 1);
  REQUIRE(custom_op.phase_begun);
  REQUIRE(mc->phases_begun == std::vector<bool>{false});
  REQUIRE(custom_op.ended_phases.size() == 2); // the operables reported when the consumer finished and when the phase ended

  // The measured phase is returned, with the consumer's region of interest recorded under its name
  REQUIRE(results.size() == 1);
  REQUIRE(results.front().name == "LengthTest");
  REQUIRE(results.front().roi.count("core_hook0") == 1);
}

TEST_CASE("main runs a zero-length phase to completion on its first cycle")
{
  auto env_builder = champsim::modules::ModuleBuilder("env_null", "MOCK_ENV_911");
  auto* env = champsim::modules::environment_module::create_instance(env_builder, static_cast<champsim::modules::environment_module*>(nullptr));
  auto* mock_env = dynamic_cast<mock_env_911*>(env);

  auto core_builder = champsim::modules::ModuleBuilder("core_null0", "MOCK_CORE_911").add_parameter("cpu_num", uint8_t{0});
  auto* core = champsim::modules::core_module::create_instance(core_builder, env);
  auto* mc = dynamic_cast<mock_core_911*>(core);
  mock_env->cores_ = {mc};

  auto pc_builder =
      champsim::modules::ModuleBuilder("pc_null", "PHASE_CONTROLLER").add_parameter("deadlock_cycles", 1000).add_parameter("phases", single_phase("NullTest", 0));
  mock_env->controllers_ = {champsim::modules::phase_controller::create_instance(pc_builder, env)};

  auto results = champsim::main(*env);

  // length=0 completes on the first advance that follows a cycle
  REQUIRE(mc->instr_count == 1);
  REQUIRE(results.size() == 1);
  REQUIRE(results.front().name == "NullTest");
}

TEST_CASE("main steps through a controller's phases in order and returns only the measured ones")
{
  auto env_builder = champsim::modules::ModuleBuilder("env_seq", "MOCK_ENV_911");
  auto* env = champsim::modules::environment_module::create_instance(env_builder, static_cast<champsim::modules::environment_module*>(nullptr));
  auto* mock_env = dynamic_cast<mock_env_911*>(env);

  auto core_builder = champsim::modules::ModuleBuilder("core_seq0", "MOCK_CORE_911").add_parameter("cpu_num", uint8_t{0});
  auto* mc = dynamic_cast<mock_core_911*>(champsim::modules::core_module::create_instance(core_builder, env));
  mock_env->cores_ = {mc};

  nlohmann::json phases = nlohmann::json::array();
  phases.push_back({{"name", "Warm"}, {"is_warmup", true}, {"length", 3}});
  phases.push_back({{"name", "Measured"}, {"is_warmup", false}, {"length", 4}});
  auto pc_builder = champsim::modules::ModuleBuilder("pc_seq", "PHASE_CONTROLLER").add_parameter("deadlock_cycles", 1000).add_parameter("phases", phases);
  mock_env->controllers_ = {champsim::modules::phase_controller::create_instance(pc_builder, env)};

  auto results = champsim::main(*env);

  // Each phase began before its first cycle (warmup flag first), and the phases ran back to back
  REQUIRE(mc->phases_begun == std::vector<bool>{true, false});
  REQUIRE(mc->instr_count == 3 + 4);

  // The warmup phase is not collected
  REQUIRE(results.size() == 1);
  REQUIRE(results.front().name == "Measured");
}

TEST_CASE("main drives multiple controllers that each govern their own consumers")
{
  auto env_builder = champsim::modules::ModuleBuilder("env_multi", "MOCK_ENV_911");
  auto* env = champsim::modules::environment_module::create_instance(env_builder, static_cast<champsim::modules::environment_module*>(nullptr));
  auto* mock_env = dynamic_cast<mock_env_911*>(env);

  // Two cores that both retire 1/cycle.
  auto core0_builder = champsim::modules::ModuleBuilder("core_multi0", "MOCK_CORE_911").add_parameter("cpu_num", uint8_t{0});
  auto* mc0 = dynamic_cast<mock_core_911*>(champsim::modules::core_module::create_instance(core0_builder, env));
  auto core1_builder = champsim::modules::ModuleBuilder("core_multi1", "MOCK_CORE_911").add_parameter("cpu_num", uint8_t{1});
  auto* mc1 = dynamic_cast<mock_core_911*>(champsim::modules::core_module::create_instance(core1_builder, env));
  mock_env->cores_ = {mc0, mc1};

  // Controller A governs core 0 only; controller B governs core 1 only (by @-ref to the module).
  // B's phase is longer, so the run must outlive A's completion.
  auto ml = [](mock_core_911* c) {
    return static_cast<champsim::module_lifecycle*>(static_cast<champsim::operable*>(static_cast<champsim::modules::core_module*>(c)));
  };
  auto pcA_builder = champsim::modules::ModuleBuilder("pc_multiA", "PHASE_CONTROLLER")
                         .add_parameter("deadlock_cycles", 1000)
                         .add_parameter("governs", std::vector<champsim::module_lifecycle*>{ml(mc0)})
                         .add_parameter("phases", single_phase("MultiA", 7));
  auto* pcA = champsim::modules::phase_controller::create_instance(pcA_builder, env);
  auto pcB_builder = champsim::modules::ModuleBuilder("pc_multiB", "PHASE_CONTROLLER")
                         .add_parameter("deadlock_cycles", 1000)
                         .add_parameter("governs", std::vector<champsim::module_lifecycle*>{ml(mc1)})
                         .add_parameter("phases", single_phase("MultiB", 11));
  auto* pcB = champsim::modules::phase_controller::create_instance(pcB_builder, env);
  mock_env->controllers_ = {pcA, pcB};

  // main() -> assign_identities bounds-checks the discovered consumers against the global num_consumers
  // (default 1 per test); this run has two, so raise it to match.
  champsim::modules::ModuleBuilder::globals().add_parameter("num_consumers", std::size_t{2});

  auto results = champsim::main(*env);

  // The run ends only when both controllers are DONE: every operable keeps ticking until the longer
  // phase completes, and each controller's phase is collected once, in completion order.
  REQUIRE(mc0->instr_count == 11);
  REQUIRE(mc1->instr_count == 11);
  REQUIRE(results.size() == 2);
  REQUIRE(results[0].name == "MultiA");
  REQUIRE(results[1].name == "MultiB");
  // Each consumer completed under its own controller only
  REQUIRE(results[0].roi.count("core_multi0") == 1);
  REQUIRE(results[0].roi.count("core_multi1") == 0);
  REQUIRE(results[1].roi.count("core_multi1") == 1);
  REQUIRE(results[1].roi.count("core_multi0") == 0);
  // Each controller informed only the core it governs, once
  REQUIRE(mc0->phases_begun.size() == 1);
  REQUIRE(mc1->phases_begun.size() == 1);
}

TEST_CASE("main stops when a producer reaches EOF")
{
  auto env_builder = champsim::modules::ModuleBuilder("env_eof2", "MOCK_ENV_911");
  auto* env = champsim::modules::environment_module::create_instance(env_builder, static_cast<champsim::modules::environment_module*>(nullptr));
  auto* mock_env = dynamic_cast<mock_env_911*>(env);

  auto core_builder = champsim::modules::ModuleBuilder("core_eof2_0", "MOCK_CORE_911").add_parameter("cpu_num", uint8_t{0});
  auto* core = champsim::modules::core_module::create_instance(core_builder, env);
  auto* mc = dynamic_cast<mock_core_911*>(core);
  mock_env->cores_ = {mc};

  // The producer is exhausted from the start; the controller observes it through producers_eof().
  mc->producers_eof_ = true;

  auto pc_builder =
      champsim::modules::ModuleBuilder("pc_eof2", "PHASE_CONTROLLER").add_parameter("deadlock_cycles", 1000).add_parameter("phases", single_phase("EOFTest", 999999));
  mock_env->controllers_ = {champsim::modules::phase_controller::create_instance(pc_builder, env)};

  auto results = champsim::main(*env);

  // The phase completed on EOF, long before its length was reached
  REQUIRE(mc->instr_count == 1);
  REQUIRE(results.size() == 1);
  REQUIRE(results.front().name == "EOFTest");
  REQUIRE(results.front().roi.count("core_eof2_0") == 1);
}
