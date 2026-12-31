#include <catch.hpp>
#include <string>
#include <nlohmann/json.hpp>

#include "environment.h"
#include "modules.h"

using json = nlohmann::json;

namespace
{
// Probe core: records what its constructor reads for a set of parameters
struct probe_core_507 : public champsim::modules::core_module {
  long number;
  std::string label;
  bool flag;

  explicit probe_core_507(champsim::modules::ModuleBuilder builder)
      : core_module(champsim::chrono::picoseconds{250}), number(builder.get_parameter<long>("t507_number", true, -1)),
        label(builder.get_parameter<std::string>("t507_label", true, std::string{"<none>"})), flag(builder.get_parameter<bool>("t507_flag", true, false))
  {
  }

  void push_instruction(ooo_model_instr) override {}
  std::size_t instructions_requested() override { return 0; }
  uint64_t sim_instr() const override { return 0; }
  uint64_t sim_cycle() const override { return 0; }
  long operate() override { return 0; }
  void quiet(bool) override {}
  uint8_t get_cpu_num() const override { return 0; }
  cpu_stats get_sim_stats() const override { return {}; }
  cpu_stats get_roi_stats() const override { return {}; }
};

static champsim::modules::core_module::register_module<probe_core_507> probe_core_reg_507("PROBE_CORE_507");

// Build an environment whose one module is the probe, with the given parameters and command-line variables
probe_core_507& probe_507(const json& parameters, const json& cli_args)
{
  json probe = {{"name", "t507_probe"}, {"module", "core"}, {"model", "PROBE_CORE_507"}};
  probe.update(parameters);
  json root = {{"children", json::array({probe})}};

  auto env_builder = champsim::modules::ModuleBuilder("t507_env", "ENVIRONMENT").add_parameter("config_json", root).add_parameter("cli_args", cli_args);
  auto* env = champsim::modules::environment_module::create_instance(env_builder, static_cast<champsim::modules::environment_module*>(nullptr));
  return dynamic_cast<probe_core_507&>(env->typed_view<champsim::modules::core_module>("core").at(0).get());
}
} // namespace

TEST_CASE("A variable takes its value from the command line, wherever it is written")
{
  SECTION("as a parameter")
  {
    auto& probe = probe_507({{"t507_number", "$t507_n"}, {"t507_flag", "$t507_f"}}, {{"t507_n", 7}, {"t507_f", true}});
    CHECK(probe.number == 7);
    CHECK(probe.flag);
  }

  SECTION("inside a module's globals")
  {
    auto& probe = probe_507({{"globals", {{"t507_number", "$t507_n"}}}}, {{"t507_n", 9}});
    CHECK(probe.number == 9);
  }
}

TEST_CASE("A number given through a variable reaches a parameter read as a string")
{
  SECTION("a number is read as its text")
  {
    auto& probe = probe_507({{"t507_label", "$t507_n"}}, {{"t507_n", 7}});
    CHECK(probe.label == "7");
  }

  SECTION("text given through a variable stays text")
  {
    auto& probe = probe_507({{"t507_label", "$t507_n"}}, {{"t507_n", "007"}});
    CHECK(probe.label == "007");
  }
}
