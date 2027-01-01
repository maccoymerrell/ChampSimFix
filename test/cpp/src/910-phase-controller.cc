#include <catch2/catch_test_macros.hpp>
#include <vector>
#include <string>
#include <any>
#include <map>
#include <functional>
#include <nlohmann/json.hpp>

#include "modules.h"
#include "phase_controller.h"
#include "operable.h"

namespace {

// The controller owns its phases; a test supplies them through the builder. begin_phase() then
// steps to the next one and informs the operables, exactly as it does under the real environment.
nlohmann::json one_phase(const std::string& name, bool warmup, uint64_t length)
{
  nlohmann::json phases = nlohmann::json::array();
  phases.push_back({{"name", name}, {"is_warmup", warmup}, {"length", length}});
  return phases;
}

// Mock core with controllable instruction count and EOF state
struct mock_core : public champsim::modules::core_module {
  uint64_t instr_count = 0;
  uint64_t cycle_count = 0;
  uint8_t cpu_num_ = 0;
  bool producers_eof_ = false; // a live core with attached producers is not at EOF

  explicit mock_core(champsim::modules::ModuleBuilder builder)
    : core_module(champsim::chrono::picoseconds{250}) {
    cpu_num_ = builder.get_parameter<uint8_t>("cpu_num", true, uint8_t{0});
    set_consumer_id(static_cast<int>(cpu_num_));
  }

  void push_instruction(ooo_model_instr) override {}
  std::size_t instructions_requested() override { return 0; }
  uint64_t sim_instr() const override { return instr_count; }
  uint64_t sim_cycle() const override { return cycle_count; }
  long operate() override { return 0; }
  cpu_stats get_sim_stats() const override { return {}; }
  bool producers_eof() const override { return producers_eof_; }
  void begin_phase(bool) override {}
};

static champsim::modules::core_module::register_module<mock_core> mock_core_reg_910("MOCK_CORE_910");

// Mock environment that returns controllable mock cores
struct mock_environment : public champsim::modules::environment_module {
  std::vector<mock_core*> cores_;
  int deadlock_cycles_ = 500;

  explicit mock_environment(champsim::modules::ModuleBuilder) {}

  std::vector<std::any> view(const std::string& interface_type) const override {
    std::vector<std::any> result;
    if (interface_type == "core") {
      for (auto* c : cores_) {
        result.push_back(static_cast<champsim::modules::core_module*>(c));
      }
    } else if (interface_type == "operable") {
      for (auto* c : cores_) {
        result.push_back(static_cast<champsim::operable*>(static_cast<champsim::modules::core_module*>(c)));
      }
    } else if (interface_type == "module_lifecycle") {
      for (auto* c : cores_) {
        result.push_back(static_cast<champsim::module_lifecycle*>(static_cast<champsim::operable*>(static_cast<champsim::modules::core_module*>(c))));
      }
    } else if (interface_type == "packet_consumer") {
      for (auto* c : cores_) {
        result.push_back(static_cast<champsim::modules::packet_consumer*>(static_cast<champsim::modules::core_module*>(c)));
      }
    }
    return result;
  }

  int get_deadlock_cycles() const override { return deadlock_cycles_; }

  const champsim::modules::ModuleBuilder get_builder_params(const std::string&) const override {
    return champsim::modules::ModuleBuilder();
  }
};

static champsim::modules::environment_module::register_module<mock_environment> mock_env_reg_910("MOCK_ENV_910");

} // anonymous namespace

TEST_CASE("Phase controller completes when all cores reach instruction count")
{
  auto env_builder = champsim::modules::ModuleBuilder("test_env", "MOCK_ENV_910");
  auto* env = champsim::modules::environment_module::create_instance(env_builder, static_cast<champsim::modules::environment_module*>(nullptr));
  auto* mock_env = dynamic_cast<mock_environment*>(env);

  auto core0_builder = champsim::modules::ModuleBuilder("core0", "MOCK_CORE_910")
    .add_parameter("cpu_num", uint8_t{0});
  auto* core0 = champsim::modules::core_module::create_instance(core0_builder, env);
  auto* mc0 = dynamic_cast<mock_core*>(core0);

  auto core1_builder = champsim::modules::ModuleBuilder("core1", "MOCK_CORE_910")
    .add_parameter("cpu_num", uint8_t{1});
  auto* core1 = champsim::modules::core_module::create_instance(core1_builder, env);
  auto* mc1 = dynamic_cast<mock_core*>(core1);

  mock_env->cores_ = {mc0, mc1};

  auto pc_builder = champsim::modules::ModuleBuilder("pc", "PHASE_CONTROLLER")
    .add_parameter("deadlock_cycles", 1000)
    .add_parameter("phases", one_phase("Test", false, 100));
  auto* pc = champsim::modules::phase_controller::create_instance(pc_builder, env);

  pc->advance(0);

  // Neither core has completed
  auto s = pc->advance(1);
  REQUIRE(s == champsim::modules::phase_controller::status::CONTINUE);
  REQUIRE(pc->newly_completed_consumers().empty());

  // Core 0 reaches target
  mc0->instr_count = 100;
  s = pc->advance(1);
  REQUIRE(s == champsim::modules::phase_controller::status::CONTINUE);
  auto completed = pc->newly_completed_consumers();
  REQUIRE(completed.size() == 1);
  REQUIRE(completed[0] == 0);

  // Core 0 should not re-fire
  s = pc->advance(1);
  REQUIRE(s == champsim::modules::phase_controller::status::CONTINUE);
  REQUIRE(pc->newly_completed_consumers().empty());

  // Core 1 reaches target -> the phase completes; the following advance() reports DONE (no phases left)
  mc1->instr_count = 100;
  s = pc->advance(1);
  REQUIRE(s == champsim::modules::phase_controller::status::COMPLETE);
  completed = pc->newly_completed_consumers();
  REQUIRE(completed.size() == 1);
  REQUIRE(completed[0] == 1);
  REQUIRE(pc->advance(0) == champsim::modules::phase_controller::status::DONE);
}

TEST_CASE("Phase controller detects deadlock on stalled cycles")
{
  auto env_builder = champsim::modules::ModuleBuilder("test_env_dl", "MOCK_ENV_910");
  auto* env = champsim::modules::environment_module::create_instance(env_builder, static_cast<champsim::modules::environment_module*>(nullptr));
  auto* mock_env = dynamic_cast<mock_environment*>(env);

  auto core0_builder = champsim::modules::ModuleBuilder("core_dl0", "MOCK_CORE_910")
    .add_parameter("cpu_num", uint8_t{0});
  auto* core0 = champsim::modules::core_module::create_instance(core0_builder, env);
  auto* mc0 = dynamic_cast<mock_core*>(core0);
  mock_env->cores_ = {mc0};

  // Use a small deadlock cycle limit for testing
  auto pc_builder = champsim::modules::ModuleBuilder("pc_dl", "PHASE_CONTROLLER")
    .add_parameter("deadlock_cycles", 5)
    .add_parameter("phases", one_phase("Deadlock Test", false, 1000));
  auto* pc = champsim::modules::phase_controller::create_instance(pc_builder, env);

  pc->advance(0);

  // Progress > 0: no deadlock
  for (int i = 0; i < 10; ++i) {
    auto s = pc->advance(1);
    REQUIRE(s == champsim::modules::phase_controller::status::CONTINUE);
  }

  // 4 stalled cycles: still CONTINUE
  for (int i = 0; i < 4; ++i) {
    auto s = pc->advance(0);
    REQUIRE(s == champsim::modules::phase_controller::status::CONTINUE);
  }

  // 5th stalled cycle: ABORT
  auto s = pc->advance(0);
  REQUIRE(s == champsim::modules::phase_controller::status::ABORT);
}

TEST_CASE("Phase controller completes all consumers when one producer hits EOF (complete_all)")
{
  auto env_builder = champsim::modules::ModuleBuilder("test_env_eof", "MOCK_ENV_910");
  auto* env = champsim::modules::environment_module::create_instance(env_builder, static_cast<champsim::modules::environment_module*>(nullptr));
  auto* mock_env = dynamic_cast<mock_environment*>(env);

  auto core0_builder = champsim::modules::ModuleBuilder("core_eof0", "MOCK_CORE_910")
    .add_parameter("cpu_num", uint8_t{0});
  auto* core0 = champsim::modules::core_module::create_instance(core0_builder, env);
  auto* mc0 = dynamic_cast<mock_core*>(core0);

  auto core1_builder = champsim::modules::ModuleBuilder("core_eof1", "MOCK_CORE_910")
    .add_parameter("cpu_num", uint8_t{1});
  auto* core1 = champsim::modules::core_module::create_instance(core1_builder, env);
  auto* mc1 = dynamic_cast<mock_core*>(core1);

  mock_env->cores_ = {mc0, mc1};

  auto pc_builder = champsim::modules::ModuleBuilder("pc_eof", "PHASE_CONTROLLER")
    .add_parameter("deadlock_cycles", 1000)
    .add_parameter("phases", one_phase("EOF Test", false, 1000000));
  auto* pc = champsim::modules::phase_controller::create_instance(pc_builder, env);

  pc->advance(0);

  auto s = pc->advance(1);
  REQUIRE(s == champsim::modules::phase_controller::status::CONTINUE);

  // Core 0's producers reach EOF: default policy ends the (only) phase for everyone
  mc0->producers_eof_ = true;
  s = pc->advance(1);
  REQUIRE(s == champsim::modules::phase_controller::status::COMPLETE);
  auto completed = pc->newly_completed_consumers();
  REQUIRE(completed.size() == 2);
  REQUIRE(pc->advance(0) == champsim::modules::phase_controller::status::DONE);
}

TEST_CASE("Phase controller completes only the exhausted consumer under complete_consumer policy")
{
  auto env_builder = champsim::modules::ModuleBuilder("test_env_eofs", "MOCK_ENV_910");
  auto* env = champsim::modules::environment_module::create_instance(env_builder, static_cast<champsim::modules::environment_module*>(nullptr));
  auto* mock_env = dynamic_cast<mock_environment*>(env);

  auto core0_builder = champsim::modules::ModuleBuilder("core_eofs0", "MOCK_CORE_910")
    .add_parameter("cpu_num", uint8_t{0});
  auto* core0 = champsim::modules::core_module::create_instance(core0_builder, env);
  auto* mc0 = dynamic_cast<mock_core*>(core0);

  auto core1_builder = champsim::modules::ModuleBuilder("core_eofs1", "MOCK_CORE_910")
    .add_parameter("cpu_num", uint8_t{1});
  auto* core1 = champsim::modules::core_module::create_instance(core1_builder, env);
  auto* mc1 = dynamic_cast<mock_core*>(core1);

  mock_env->cores_ = {mc0, mc1};

  auto pc_builder = champsim::modules::ModuleBuilder("pc_eofs", "PHASE_CONTROLLER")
    .add_parameter("deadlock_cycles", 1000)
    .add_parameter("eof_policy", std::string{"complete_consumer"})
    .add_parameter("phases", one_phase("EOF Producer Test", false, 100));
  auto* pc = champsim::modules::phase_controller::create_instance(pc_builder, env);

  pc->advance(0);

  // Core 0's producers reach EOF: only consumer 0 completes
  mc0->producers_eof_ = true;
  auto s = pc->advance(1);
  REQUIRE(s == champsim::modules::phase_controller::status::CONTINUE);
  auto completed = pc->newly_completed_consumers();
  REQUIRE(completed.size() == 1);
  REQUIRE(completed[0] == 0);

  // Core 1 finishes by progress: the (only) phase completes
  mc1->instr_count = 100;
  s = pc->advance(1);
  REQUIRE(s == champsim::modules::phase_controller::status::COMPLETE);
  completed = pc->newly_completed_consumers();
  REQUIRE(completed.size() == 1);
  REQUIRE(completed[0] == 1);
  REQUIRE(pc->advance(0) == champsim::modules::phase_controller::status::DONE);
}

TEST_CASE("Phase controller resets state between phases")
{
  auto env_builder = champsim::modules::ModuleBuilder("test_env_reset", "MOCK_ENV_910");
  auto* env = champsim::modules::environment_module::create_instance(env_builder, static_cast<champsim::modules::environment_module*>(nullptr));
  auto* mock_env = dynamic_cast<mock_environment*>(env);

  auto core0_builder = champsim::modules::ModuleBuilder("core_reset0", "MOCK_CORE_910")
    .add_parameter("cpu_num", uint8_t{0});
  auto* core0 = champsim::modules::core_module::create_instance(core0_builder, env);
  auto* mc0 = dynamic_cast<mock_core*>(core0);
  mock_env->cores_ = {mc0};

  // Two phases owned by the controller: Warmup(100) then Simulation(200).
  nlohmann::json phases = nlohmann::json::array();
  phases.push_back({{"name", "Phase1"}, {"is_warmup", true}, {"length", 100}});
  phases.push_back({{"name", "Phase2"}, {"is_warmup", false}, {"length", 200}});

  auto pc_builder = champsim::modules::ModuleBuilder("pc_reset", "PHASE_CONTROLLER")
    .add_parameter("deadlock_cycles", 1000)
    .add_parameter("phases", phases);
  auto* pc = champsim::modules::phase_controller::create_instance(pc_builder, env);

  // Phase 1: complete immediately — progress reaches the phase length on first advance
  mc0->instr_count = 0;
  pc->advance(0);
  REQUIRE(pc->phase().name == "Phase1");
  mc0->instr_count = 100;  // delta = 100 - baseline(0) = 100 >= length(100) → phase 1 done, more remain
  auto s = pc->advance(1);
  REQUIRE(s == champsim::modules::phase_controller::status::COMPLETE);

  // Phase 2: baseline = 100 (instr_count at Phase 2 start), length = 200
  pc->advance(0);
  REQUIRE(pc->phase().name == "Phase2");
  s = pc->advance(1);
  REQUIRE(s == champsim::modules::phase_controller::status::CONTINUE);

  mc0->instr_count = 300;  // delta = 300 - baseline(100) = 200 >= length(200) → last phase completes
  s = pc->advance(1);
  REQUIRE(s == champsim::modules::phase_controller::status::COMPLETE);
  REQUIRE(pc->advance(0) == champsim::modules::phase_controller::status::DONE);
}

namespace
{
// An environment with the given mock cores, named apart from every other test's
struct fixture_910 {
  mock_environment* env = nullptr;
  std::vector<mock_core*> cores;

  fixture_910(const std::string& tag, uint8_t num_cores)
  {
    auto env_builder = champsim::modules::ModuleBuilder("test_env_" + tag, "MOCK_ENV_910");
    env = dynamic_cast<mock_environment*>(
        champsim::modules::environment_module::create_instance(env_builder, static_cast<champsim::modules::environment_module*>(nullptr)));
    for (uint8_t i = 0; i < num_cores; ++i) {
      auto core_builder = champsim::modules::ModuleBuilder("core_" + tag + std::to_string(i), "MOCK_CORE_910").add_parameter("cpu_num", i);
      cores.push_back(dynamic_cast<mock_core*>(champsim::modules::core_module::create_instance(core_builder, env)));
    }
    env->cores_ = cores;
  }

  champsim::modules::phase_controller* controller(champsim::modules::ModuleBuilder builder)
  {
    return champsim::modules::phase_controller::create_instance(builder, static_cast<champsim::modules::environment_module*>(env));
  }
};

using status_910 = champsim::modules::phase_controller::status;
} // namespace

TEST_CASE("Under complete_all, the end of a finished consumer's producers still ends the phase for the others")
{
  fixture_910 fixture{"eof_done", 2};
  auto* pc = fixture.controller(
      champsim::modules::ModuleBuilder("pc_eof_done", "PHASE_CONTROLLER").add_parameter("deadlock_cycles", 1000).add_parameter("phases", one_phase("Test", false, 100)));
  pc->advance(0);

  // Core 0 completes the phase on length; core 1 is still short of it
  fixture.cores[0]->instr_count = 100;
  REQUIRE(pc->advance(1) == status_910::CONTINUE);
  REQUIRE(pc->newly_completed_consumers() == std::vector<unsigned>{0});
  REQUIRE(pc->advance(1) == status_910::CONTINUE);

  // Core 0's producers then run dry: the phase ends for core 1 as well
  fixture.cores[0]->producers_eof_ = true;
  REQUIRE(pc->advance(1) == status_910::COMPLETE);
  REQUIRE(pc->newly_completed_consumers() == std::vector<unsigned>{1});
  REQUIRE(pc->advance(0) == status_910::DONE);
}

TEST_CASE("Under complete_consumer, the end of a finished consumer's producers ends nothing more")
{
  fixture_910 fixture{"eof_done_own", 2};
  auto* pc = fixture.controller(champsim::modules::ModuleBuilder("pc_eof_done_own", "PHASE_CONTROLLER")
                                    .add_parameter("deadlock_cycles", 1000)
                                    .add_parameter("eof_policy", std::string{"complete_consumer"})
                                    .add_parameter("phases", one_phase("Test", false, 100)));
  pc->advance(0);

  fixture.cores[0]->instr_count = 100;
  REQUIRE(pc->advance(1) == status_910::CONTINUE);
  fixture.cores[0]->producers_eof_ = true;
  REQUIRE(pc->advance(1) == status_910::CONTINUE);
  REQUIRE(pc->newly_completed_consumers().empty());
}

TEST_CASE("A phase controller without a deadlock threshold takes the environment's when its first phase begins")
{
  fixture_910 fixture{"dl_env", 1};
  auto* pc = fixture.controller(champsim::modules::ModuleBuilder("pc_dl_env", "PHASE_CONTROLLER").add_parameter("phases", one_phase("Test", false, 1000)));

  // The environment settles its threshold after the controller is built
  fixture.env->deadlock_cycles_ = 3;
  pc->advance(0);
  // A later change is not picked up: the threshold was read as the first phase began
  fixture.env->deadlock_cycles_ = 1;

  REQUIRE(pc->advance(0) == status_910::CONTINUE);
  REQUIRE(pc->advance(0) == status_910::CONTINUE);
  REQUIRE(pc->advance(0) == status_910::ABORT);
}

TEST_CASE("A configured deadlock threshold wins over the environment's")
{
  fixture_910 fixture{"dl_cfg", 1};
  fixture.env->deadlock_cycles_ = 2;
  auto* pc = fixture.controller(
      champsim::modules::ModuleBuilder("pc_dl_cfg", "PHASE_CONTROLLER").add_parameter("deadlock_cycles", 4).add_parameter("phases", one_phase("Test", false, 1000)));
  pc->advance(0);

  for (int i = 0; i < 3; ++i) {
    REQUIRE(pc->advance(0) == status_910::CONTINUE);
  }
  REQUIRE(pc->advance(0) == status_910::ABORT);
}

TEST_CASE("A deadlock threshold given through an enclosing scope is a configured one")
{
  fixture_910 fixture{"dl_scope", 1};
  fixture.env->deadlock_cycles_ = 100;
  champsim::modules::ModuleBuilder::globals().add_parameter("deadlock_cycles", 2);
  auto* pc = fixture.controller(champsim::modules::ModuleBuilder("pc_dl_scope", "PHASE_CONTROLLER").add_parameter("phases", one_phase("Test", false, 1000)));
  pc->advance(0);

  REQUIRE(pc->advance(0) == status_910::CONTINUE);
  REQUIRE(pc->advance(0) == status_910::ABORT);
}

TEST_CASE("A phase list accepts every form a phase may take")
{
  fixture_910 fixture{"forms", 1};
  auto& core = *fixture.cores[0];

  // Run the controller through its phases, recording each as it begins
  auto phases_of = [&](champsim::modules::phase_controller* pc) {
    std::vector<champsim::phase_info> seen;
    while (pc->advance(0) != status_910::DONE) {
      seen.push_back(pc->phase());
      core.instr_count += seen.back().length;
      REQUIRE(pc->advance(1) == status_910::COMPLETE);
    }
    return seen;
  };

  SECTION("name, length, is_warmup and roi, each with its default, and a _comment")
  {
    auto phases = nlohmann::json::parse(R"([
      {"length": 10},
      {"name": "Warm", "is_warmup": true, "length": 20},
      {"name": "Unmeasured", "is_warmup": false, "roi": false, "length": 30},
      {"name": "Measured warmup", "is_warmup": true, "roi": true, "length": 40},
      {"_comment": "a remark is not a key of the phase", "name": "Remarked", "length": 50}
    ])");
    auto seen = phases_of(fixture.controller(champsim::modules::ModuleBuilder("pc_forms", "PHASE_CONTROLLER").add_parameter("phases", phases)));

    REQUIRE(seen.size() == 5);
    CHECK(seen[0].name == "Phase");
    CHECK_FALSE(seen[0].is_warmup);
    CHECK(seen[0].roi);
    CHECK(seen[0].length == 10);
    CHECK(seen[1].name == "Warm");
    CHECK(seen[1].is_warmup);
    CHECK_FALSE(seen[1].roi);
    CHECK_FALSE(seen[2].is_warmup);
    CHECK_FALSE(seen[2].roi);
    CHECK(seen[3].is_warmup);
    CHECK(seen[3].roi);
    CHECK(seen[4].name == "Remarked");
    CHECK(seen[4].length == 50);
  }

  SECTION("warmup_length and simulation_length, read like any other parameter")
  {
    auto enclosing = std::make_shared<const std::map<std::string, std::any>>(
        std::map<std::string, std::any>{{"warmup_length", uint64_t{500}}, {"simulation_length", uint64_t{700}}});

    // A controller that gives neither takes both from an enclosing scope
    auto seen = phases_of(fixture.controller(champsim::modules::ModuleBuilder("pc_forms_scope", "PHASE_CONTROLLER").push_scope_frame(enclosing)));
    REQUIRE(seen.size() == 2);
    CHECK(seen[0].is_warmup);
    CHECK(seen[0].length == 500);
    CHECK_FALSE(seen[1].is_warmup);
    CHECK(seen[1].length == 700);

    // A controller's own length is read before the scope's
    seen = phases_of(fixture.controller(
        champsim::modules::ModuleBuilder("pc_forms_own", "PHASE_CONTROLLER").push_scope_frame(enclosing).add_parameter("simulation_length", uint64_t{100})));
    REQUIRE(seen.size() == 2);
    CHECK(seen[0].length == 500);
    CHECK(seen[1].length == 100);
  }

  SECTION("a length written as a whole number in any notation, zero included")
  {
    auto phases = nlohmann::json::parse(R"([{"length": 0}, {"length": 64.0}, {"length": 1e3}])");
    auto seen = phases_of(fixture.controller(champsim::modules::ModuleBuilder("pc_forms_len", "PHASE_CONTROLLER").add_parameter("phases", phases)));

    REQUIRE(seen.size() == 3);
    CHECK(seen[0].length == 0);
    CHECK(seen[1].length == 64);
    CHECK(seen[2].length == 1000);
  }

  SECTION("warmup_length and simulation_length in place of a list")
  {
    auto seen = phases_of(fixture.controller(champsim::modules::ModuleBuilder("pc_forms_ws", "PHASE_CONTROLLER")
                                                 .add_parameter("warmup_length", uint64_t{7})
                                                 .add_parameter("simulation_length", uint64_t{9})));

    REQUIRE(seen.size() == 2);
    CHECK(seen[0].name == "Warmup");
    CHECK(seen[0].is_warmup);
    CHECK_FALSE(seen[0].roi);
    CHECK(seen[0].length == 7);
    CHECK(seen[1].name == "Simulation");
    CHECK_FALSE(seen[1].is_warmup);
    CHECK(seen[1].roi);
    CHECK(seen[1].length == 9);
  }

  SECTION("one of the two lengths alone, the other being zero")
  {
    auto seen = phases_of(fixture.controller(champsim::modules::ModuleBuilder("pc_forms_s", "PHASE_CONTROLLER").add_parameter("simulation_length", uint64_t{9})));

    REQUIRE(seen.size() == 2);
    CHECK(seen[0].length == 0);
    CHECK(seen[1].length == 9);
  }
}
