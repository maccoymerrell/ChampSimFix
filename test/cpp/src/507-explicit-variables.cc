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
  double ratio;
  bool flag;

  explicit probe_core_507(champsim::modules::ModuleBuilder builder)
      : core_module(champsim::chrono::picoseconds{250}), number(builder.get_parameter<long>("t507_number", true, -1)),
        label(builder.get_parameter<std::string>("t507_label", true, std::string{"<none>"})), ratio(builder.get_parameter<double>("t507_ratio", true, -1.0)),
        flag(builder.get_parameter<bool>("t507_flag", true, false))
  {
  }

  void push_instruction(ooo_model_instr) override {}
  std::size_t instructions_requested() override { return 0; }
  uint64_t sim_instr() const override { return 0; }
  uint64_t sim_cycle() const override { return 0; }
  long operate() override { return 0; }
  cpu_stats get_sim_stats() const override { return {}; }
  bool producers_eof() const override { return true; }
};

static champsim::modules::core_module::register_module<probe_core_507> probe_core_reg_507("PROBE_CORE_507");

// Build an environment whose one module is the probe, with the given parameters, root keys and command-line variables
probe_core_507& probe_507(const json& parameters, json root, const json& cli_args)
{
  json probe = {{"name", "t507_probe"}, {"module", "core"}, {"model", "PROBE_CORE_507"}};
  probe.update(parameters);
  root["children"] = json::array({probe});

  auto env_builder = champsim::modules::ModuleBuilder("t507_env", "ENVIRONMENT").add_parameter("config_json", root).add_parameter("cli_args", cli_args);
  auto* env = champsim::modules::environment_module::create_instance(env_builder, static_cast<champsim::modules::environment_module*>(nullptr));
  return dynamic_cast<probe_core_507&>(env->typed_view<champsim::modules::core_module>("core").at(0).get());
}
} // namespace

TEST_CASE("A variable takes its value from the command line, else the root, else the root globals")
{
  const json root = {{"t507_a", 1}, {"t507_b", "from the root"}, {"globals", {{"t507_c", 2.5}, {"t507_a", 100}}}};

  SECTION("the command line wins over the root")
  {
    auto& probe = probe_507({{"t507_number", "$t507_a"}}, root, {{"t507_a", 10}});
    CHECK(probe.number == 10);
  }

  SECTION("the root wins over the root globals")
  {
    auto& probe = probe_507({{"t507_number", "$t507_a"}, {"t507_label", "$t507_b"}}, root, json::object());
    CHECK(probe.number == 1);
    CHECK(probe.label == "from the root");
  }

  SECTION("the root globals are the last resort")
  {
    auto& probe = probe_507({{"t507_ratio", "$t507_c"}}, root, json::object());
    CHECK(probe.ratio == 2.5);
  }

  SECTION("a variable is replaced wherever it is written, not only as a whole parameter")
  {
    auto& probe = probe_507({{"globals", {{"t507_number", "$t507_a"}}}}, root, json::object());
    CHECK(probe.number == 1);
  }
}

TEST_CASE("A variable may be defined by another, through a chain of any length")
{
  json root = json::object();
  const int links = 40;
  for (int i = 0; i < links; ++i) {
    root["t507_v" + std::to_string(i)] = "$t507_v" + std::to_string(i + 1);
  }
  root["t507_v" + std::to_string(links)] = 42;

  auto& probe = probe_507({{"t507_number", "$t507_v0"}}, root, json::object());
  CHECK(probe.number == 42);
}

TEST_CASE("A command-line value that names a variable is followed like one in the configuration")
{
  auto& probe = probe_507({{"t507_number", "$t507_given"}}, {{"t507_target", 5}}, {{"t507_given", "$t507_target"}});
  CHECK(probe.number == 5);
}

TEST_CASE("A number or boolean given through a variable reaches a parameter of either type")
{
  SECTION("from the command line")
  {
    auto& probe =
        probe_507({{"t507_number", "$t507_n"}, {"t507_label", "$t507_n"}, {"t507_flag", "$t507_f"}}, json::object(), {{"t507_n", 7}, {"t507_f", true}});
    CHECK(probe.number == 7);
    CHECK(probe.label == "7");
    CHECK(probe.flag);
  }

  SECTION("from the root")
  {
    auto& probe = probe_507({{"t507_number", "$t507_n"}, {"t507_label", "$t507_n"}}, {{"t507_n", 8}}, json::object());
    CHECK(probe.number == 8);
    CHECK(probe.label == "8");
  }

  SECTION("through an enclosing scope")
  {
    auto& probe = probe_507({{"globals", {{"t507_label", "$t507_n"}}}}, json::object(), {{"t507_n", 9}});
    CHECK(probe.label == "9");
  }

  SECTION("text given through a variable stays text")
  {
    auto& probe = probe_507({{"t507_label", "$t507_n"}}, json::object(), {{"t507_n", "007"}});
    CHECK(probe.label == "007");
  }
}
