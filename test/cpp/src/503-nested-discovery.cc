#include <catch.hpp>
#include <nlohmann/json.hpp>

#include "environment.h"
#include "modules.h"

// Uses PROBE_CORE_504 (a registered core model that accepts optional
// btb children) and PROBE_BTB_504 (test-only btb).

TEST_CASE("Nested submodule instances enroll with the explicit environment's views")
{
  nlohmann::json config = {
      {"children", nlohmann::json::array({
          nlohmann::json{
              {"name", "c0"},
              {"module", "core"},
              {"model", "PROBE_CORE_504"},
              {"children", nlohmann::json::array({
                  nlohmann::json{{"name", "c0_src"}, {"module", "btb"}, {"model", "PROBE_BTB_504"}},
              })},
          },
      })},
  };

  auto env_builder = champsim::modules::ModuleBuilder("t503_env", "ENVIRONMENT")
    .add_parameter("config_json", config)
    .add_parameter("cli_args", nlohmann::json::object());
  auto* env = champsim::modules::environment_module::create_instance(env_builder, static_cast<champsim::modules::environment_module*>(nullptr));

  SECTION("The nested btb is visible by its interface name") {
    REQUIRE(env->view("btb").size() == 1);
    REQUIRE(env->get_num("btb") == 1);
  }

  SECTION("Aggregate views and counts agree (the 'Trace producers: 0' bug)") {
    REQUIRE(env->get_num("packet_consumer") == env->view("packet_consumer").size());
    REQUIRE(env->get_num("packet_consumer") == 1);
    REQUIRE(env->get_num("operable") == env->view("operable").size());
  }

  SECTION("The core is discovered as both operable and consumer") {
    REQUIRE(env->typed_view<champsim::operable>("operable").size() == 1);
    REQUIRE(env->typed_view<champsim::modules::packet_consumer>("packet_consumer").size() == 1);
  }
}
