#include <catch.hpp>
#include <functional>
#include <string>
#include <utility>
#include <vector>
#include <nlohmann/json.hpp>

#include "chrono.h"
#include "modules.h"
#include "phase_controller.h"
#include "operable.h"
#include "phase_info.h"

namespace
{

// Records the warmup flag its phase hooks observe, and how many phases it was driven through.
struct phase_probe_915 : public champsim::operable {
  std::vector<bool> begins;
  int ends = 0;
  phase_probe_915() : champsim::operable(champsim::chrono::picoseconds{250}) {}
  long operate() override { return 1; }
  void begin_phase(bool warmup_phase) override { begins.push_back(warmup_phase); }
  void end_phase(champsim::stat_report&) override { ++ends; }
};

struct mock_core_915 : public champsim::modules::core_module {
  uint64_t instr_count = 0;
  explicit mock_core_915(champsim::modules::ModuleBuilder)
    : core_module(champsim::chrono::picoseconds{250}) {}
  void push_instruction(ooo_model_instr) override {}
  std::size_t instructions_requested() override { return 0; }
  uint64_t sim_instr() const override { return instr_count; }
  uint64_t sim_cycle() const override { return 0; }
  long operate() override { ++instr_count; return 1; }
  cpu_stats get_sim_stats() const override { return {}; }
  bool producers_eof() const override { return false; }
};
static champsim::modules::core_module::register_module<mock_core_915> core_reg_915("MOCK_CORE_915");

struct mock_env_915 : public champsim::modules::environment_module {
  std::vector<champsim::operable*> operables_;
  std::vector<mock_core_915*> cores_;
  explicit mock_env_915(champsim::modules::ModuleBuilder) {}
  std::vector<std::any> view(const std::string& interface_type) const override {
    std::vector<std::any> result;
    if (interface_type == "operable") {
      for (auto* op : operables_) result.push_back(op);
      for (auto* c : cores_) result.push_back(static_cast<champsim::operable*>(static_cast<champsim::modules::core_module*>(c)));
    } else if (interface_type == "module_lifecycle") {
      for (auto* op : operables_) result.push_back(static_cast<champsim::module_lifecycle*>(op));
      for (auto* c : cores_)
        result.push_back(static_cast<champsim::module_lifecycle*>(static_cast<champsim::operable*>(static_cast<champsim::modules::core_module*>(c))));
    } else if (interface_type == "packet_consumer") {
      for (auto* c : cores_) result.push_back(static_cast<champsim::modules::packet_consumer*>(static_cast<champsim::modules::core_module*>(c)));
    }
    return result;
  }
  const champsim::modules::ModuleBuilder get_builder_params(const std::string&) const override {
    return champsim::modules::ModuleBuilder();
  }
};
static champsim::modules::environment_module::register_module<mock_env_915> env_reg_915("MOCK_ENV_915");

} // namespace

TEST_CASE("A phase controller's config can declare non-warmup phases outside the ROI")
{
  using status = champsim::modules::phase_controller::status;

  auto env_builder = champsim::modules::ModuleBuilder("env_roi_cfg", "MOCK_ENV_915");
  auto* env = champsim::modules::environment_module::create_instance(env_builder, static_cast<champsim::modules::environment_module*>(nullptr));
  auto* mock_env = dynamic_cast<mock_env_915*>(env);

  auto core_builder = champsim::modules::ModuleBuilder("core_roi_cfg", "MOCK_CORE_915");
  auto* core = dynamic_cast<mock_core_915*>(champsim::modules::core_module::create_instance(core_builder, env));
  mock_env->cores_ = {core};

  auto phases_json = nlohmann::json::array({
      nlohmann::json{{"name", "Warmup"}, {"is_warmup", true}, {"length", 10}},
      nlohmann::json{{"name", "FastForward"}, {"is_warmup", false}, {"roi", false}, {"length", 20}},
      nlohmann::json{{"name", "Measured"}, {"is_warmup", false}, {"length", 30}},
  });
  auto pc_builder = champsim::modules::ModuleBuilder("pc_roi_cfg", "PHASE_CONTROLLER")
    .add_parameter("deadlock_cycles", 1000)
    .add_parameter("phases", phases_json);
  auto* pc = champsim::modules::phase_controller::create_instance(pc_builder, env);

  // The controller owns its phases; stepping through them exposes each phase's parsed roi flag.
  pc->advance(0);
  REQUIRE(pc->phase().name == "Warmup");
  REQUIRE(pc->phase().is_warmup); // roi defaults to !is_warmup
  REQUIRE_FALSE(pc->phase().roi);
  core->instr_count = 10;
  REQUIRE(pc->advance(1) == status::COMPLETE);

  pc->advance(0);
  REQUIRE(pc->phase().name == "FastForward");
  REQUIRE_FALSE(pc->phase().is_warmup); // non-warmup, explicitly unmeasured
  REQUIRE_FALSE(pc->phase().roi);
  core->instr_count = 30;
  REQUIRE(pc->advance(1) == status::COMPLETE);

  pc->advance(0);
  REQUIRE(pc->phase().name == "Measured");
  REQUIRE_FALSE(pc->phase().is_warmup); // roi defaults on
  REQUIRE(pc->phase().roi);
  core->instr_count = 60;
  REQUIRE(pc->advance(1) == status::COMPLETE); // the final phase ends
  REQUIRE(pc->advance(0) == status::DONE);     // no phases left
}

TEST_CASE("A module is driven identically through measured and unmeasured phases")
{
  using status = champsim::modules::phase_controller::status;

  auto env_builder = champsim::modules::ModuleBuilder("env_roi_run", "MOCK_ENV_915");
  auto* env = champsim::modules::environment_module::create_instance(env_builder, static_cast<champsim::modules::environment_module*>(nullptr));
  auto* mock_env = dynamic_cast<mock_env_915*>(env);

  auto core_builder = champsim::modules::ModuleBuilder("core_roi_run", "MOCK_CORE_915");
  auto* core = dynamic_cast<mock_core_915*>(champsim::modules::core_module::create_instance(core_builder, env));
  mock_env->cores_ = {core};

  phase_probe_915 probe;
  mock_env->operables_ = {&probe};

  // A warmup phase, an unmeasured non-warmup phase, and a measured one.
  auto phases_json = nlohmann::json::array({
      nlohmann::json{{"name", "Warmup"}, {"is_warmup", true}, {"length", 5}},
      nlohmann::json{{"name", "FastForward"}, {"is_warmup", false}, {"roi", false}, {"length", 5}},
      nlohmann::json{{"name", "Measured"}, {"is_warmup", false}, {"roi", true}, {"length", 5}},
  });
  auto pc_builder = champsim::modules::ModuleBuilder("pc_roi_run", "PHASE_CONTROLLER")
    .add_parameter("deadlock_cycles", 1000)
    .add_parameter("phases", phases_json);
  auto* pc = champsim::modules::phase_controller::create_instance(pc_builder, env);

  for (uint64_t target : {uint64_t{5}, uint64_t{10}, uint64_t{15}}) {
    pc->advance(0);
    core->instr_count = target;
    REQUIRE(pc->advance(1) == status::COMPLETE);
  }
  REQUIRE(pc->advance(0) == status::DONE); // no phases left

  // Whether a phase is measured is the controller's business: the module hears every phase edge the
  // same way and is told only whether it is warming up. Nothing about roi reaches it.
  REQUIRE(probe.begins == std::vector<bool>{true, false, false});
  REQUIRE(probe.ends == 6); // per phase: when its consumer finished, and when the phase ended
}

namespace
{
// A consumer that reports how far it has run.
struct progress_core_915 : public mock_core_915 {
  using mock_core_915::mock_core_915;
  void end_phase(champsim::stat_report& out) override { out.json().add("progress", instr_count); }
};
static champsim::modules::core_module::register_module<progress_core_915> progress_core_reg_915("PROGRESS_CORE_915");
} // namespace

TEST_CASE("A consumer's region of interest is every module's report at the moment it finished the phase")
{
  using status = champsim::modules::phase_controller::status;

  auto env_builder = champsim::modules::ModuleBuilder("env_roi_region", "MOCK_ENV_915");
  auto* env = champsim::modules::environment_module::create_instance(env_builder, static_cast<champsim::modules::environment_module*>(nullptr));
  auto* mock_env = dynamic_cast<mock_env_915*>(env);

  auto fast_builder = champsim::modules::ModuleBuilder("fast", "PROGRESS_CORE_915");
  auto slow_builder = champsim::modules::ModuleBuilder("slow", "PROGRESS_CORE_915");
  auto* fast = dynamic_cast<progress_core_915*>(champsim::modules::core_module::create_instance(fast_builder, env));
  auto* slow = dynamic_cast<progress_core_915*>(champsim::modules::core_module::create_instance(slow_builder, env));
  fast->set_consumer_id(0);
  slow->set_consumer_id(1);
  mock_env->cores_ = {fast, slow};

  auto phases_json = nlohmann::json::array({nlohmann::json{{"name", "Measured"}, {"is_warmup", false}, {"length", 10}}});
  auto pc_builder = champsim::modules::ModuleBuilder("pc_roi_region", "PHASE_CONTROLLER")
    .add_parameter("deadlock_cycles", 1000)
    .add_parameter("phases", phases_json);
  auto* pc = champsim::modules::phase_controller::create_instance(pc_builder, env);

  pc->advance(0);

  // The fast consumer reaches the phase length while the slow one is partway there.
  fast->instr_count = 10;
  slow->instr_count = 3;
  REQUIRE(pc->advance(1) == status::CONTINUE);

  // The fast consumer keeps running until the slow one finishes.
  fast->instr_count = 25;
  slow->instr_count = 10;
  REQUIRE(pc->advance(1) == status::COMPLETE);

  auto stats = pc->take_phase_stats();
  REQUIRE(stats.has_value());
  REQUIRE(stats->roi.size() == 2);

  auto progress = [](const nlohmann::json& collected, const std::string& name) {
    return collected.at("core").at("PROGRESS_CORE_915").at(name).at("progress").get<uint64_t>();
  };

  // Each region holds every module, as it stood when that consumer finished.
  REQUIRE(progress(stats->roi.at("fast").stats, "fast") == 10);
  REQUIRE(progress(stats->roi.at("fast").stats, "slow") == 3);
  REQUIRE(progress(stats->roi.at("slow").stats, "fast") == 25);
  REQUIRE(progress(stats->roi.at("slow").stats, "slow") == 10);

  // The whole phase ends with its last consumer, so it agrees with that consumer's region alone.
  REQUIRE(stats->stats == stats->roi.at("slow").stats);
  REQUIRE(stats->stats != stats->roi.at("fast").stats);
}
