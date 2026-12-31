/*
 *    Copyright 2023 The ChampSim Contributors
 *
 * Licensed under the Apache License, Version 2.0 (the "License");
 * you may not use this file except in compliance with the License.
 * You may obtain a copy of the License at
 *
 * http://www.apache.org/licenses/LICENSE-2.0
 *
 * Unless required by applicable law or agreed to in writing, software
 * distributed under the License is distributed on an "AS IS" BASIS,
 * WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
 * See the License for the specific language governing permissions and
 * limitations under the License.
 */

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdlib>
#include <fstream>
#include <iostream>
#include <limits>
#include <map>
#include <new>
#include <numeric>
#include <set>
#include <string>
#include <vector>
#include <CLI/CLI.hpp>
#include <fmt/core.h>
#include <nlohmann/json.hpp>

#include "cache.h" // for CACHE
#include "champsim.h"
#include "defaults.hpp"
#include "environment.h"
#include "event_listeners.h"
#include "legacy_environment.h"
#include "modules.h"
#include "ooo_cpu.h" // for O3_CPU
#include "phase_info.h"
#include "stats_printer.h"
#include "tracereader.h"
#include "type_registry.h"
#include "vmem.h"

namespace champsim
{
std::vector<phase_stats> main(modules::environment_module& env, std::vector<phase_info>& phases, std::vector<tracereader>& traces);
}

std::size_t NUM_CPUS = 1;

// Collect all $varname references from a JSON document (recursive).
static void collect_config_vars(const nlohmann::json& node, std::set<std::string>& out_vars, int depth = 0)
{
  constexpr int max_depth = 256; // deeper nesting is refused before it can exhaust the stack
  if (depth > max_depth) {
    fmt::print("ERROR: the configuration is nested more than {} levels deep\n", max_depth);
    std::exit(-1);
  }
  if (node.is_string()) {
    const auto& s = node.get<std::string>();
    if (!s.empty() && s.front() == '$')
      out_vars.insert(s.substr(1));
  } else if (node.is_object()) {
    for (auto& [k, v] : node.items())
      if (k != "_comment" && k != "_description")
        collect_config_vars(v, out_vars, depth + 1);
  } else if (node.is_array()) {
    for (auto& elem : node)
      collect_config_vars(elem, out_vars, depth + 1);
  }
}

int main(int argc, char** argv) // NOLINT(bugprone-exception-escape)
{
  CLI::App app{"A microarchitecture simulator for research and education"};

  std::string config_file_path;
  bool knob_cloudsuite{false};
  bool knob_dump{false};
  bool hide_heartbeat = false;
  long long warmup_instructions = 0;
  long long simulation_instructions = std::numeric_limits<long long>::max();
  std::string json_file_name;
  std::vector<std::string> requested_listeners;
  std::vector<std::string> trace_names;

  app.add_option("--config", config_file_path, "Path to the JSON configuration file (use \"-\" for stdin)");
  app.add_flag("-c,--cloudsuite", knob_cloudsuite, "Read all traces using the cloudsuite format");
  app.add_flag("--dump", knob_dump, "Print each module builder's parameters as modules are constructed");
  app.add_flag("--hide-heartbeat", hide_heartbeat, "Hide the heartbeat output");
  auto* warmup_instr_option = app.add_option("-w,--warmup-instructions", warmup_instructions, "The number of instructions in the warmup phase");
  auto* deprec_warmup_instr_option =
      app.add_option("--warmup_instructions", warmup_instructions, "[deprecated] use --warmup-instructions instead")->excludes(warmup_instr_option);
  auto* sim_instr_option = app.add_option("-i,--simulation-instructions", simulation_instructions,
                                          "The number of instructions in the detailed phase. If not specified, run to the end of the trace.");
  auto* deprec_sim_instr_option =
      app.add_option("--simulation_instructions", simulation_instructions, "[deprecated] use --simulation-instructions instead")->excludes(sim_instr_option);

  auto* json_option =
      app.add_option("--json", json_file_name, "The name of the file to receive JSON output. If no name is specified, stdout will be used")->expected(0, 1);

  app.add_option("--listeners", requested_listeners, "A list of the listeners to be attached to the run");

  // Parse CLI first pass to get config file, then we'll know NUM_CPUS for trace validation
  app.allow_extras(true);
  try {
    app.parse(argc, argv);
  } catch (const CLI::ParseError& e) {
    return app.exit(e);
  }

  // Enable dump mode if requested
  if (knob_dump)
    fmt::print("=== Module Builder Dump ===\n");

  // Read JSON config from file or stdin
  nlohmann::json config_json;
  if (config_file_path == "-") {
    // Explicit stdin request
    try {
      config_json = nlohmann::json::parse(std::cin);
    } catch (const nlohmann::json::parse_error& e) {
      fmt::print("ERROR: Failed to parse JSON from stdin: {}\n", e.what());
      return 1;
    }
  } else {
    if (config_file_path.empty())
      config_file_path = "champsim_config.json";
    std::ifstream config_stream(config_file_path);
    if (config_stream.is_open()) {
      try {
        config_json = nlohmann::json::parse(config_stream);
      } catch (const std::exception& e) {
        fmt::print("ERROR: Failed to parse JSON config file {}: {}\n", config_file_path, e.what());
        return 1;
      }
    } else {
      fmt::print("ERROR: cannot open the configuration file {}\n", config_file_path);
      return -1;
    }
  }
  if (!config_json.is_object()) {
    fmt::print("ERROR: the configuration must be a JSON object\n");
    return -1;
  }
  if (config_json.contains("environment") && !config_json["environment"].is_string()) {
    fmt::print("ERROR: the configuration's \"environment\" must be a string\n");
    return -1;
  }

  // Print config description if present
  if (config_json.contains("_description") && config_json["_description"].is_string()) {
    fmt::print(stderr, "\nConfig: {}\n\n", config_json["_description"].get<std::string>());
  }

  // Construct the environment via the module system
  std::string env_model = config_json.value("environment", std::string("LEGACY_ENVIRONMENT"));
  bool is_legacy_env = (env_model == "LEGACY_ENVIRONMENT");
  if (is_legacy_env && config_json.contains("children")) {
    fmt::print("ERROR: the configuration declares \"children\", which only the explicit format reads; add \"environment\": \"ENVIRONMENT\"\n");
    return -1;
  }
  if (const auto num_cores = config_json.find("num_cores");
      num_cores != config_json.end()
      && (!champsim::type_registry::is_count(*num_cores) || num_cores->get<uint64_t>() < 1 || num_cores->get<uint64_t>() > std::numeric_limits<int>::max())) {
    fmt::print("ERROR: the configuration's \"num_cores\" must be a whole number from 1 to {}\n", std::numeric_limits<int>::max());
    return -1;
  }
  NUM_CPUS = config_json.value("num_cores", 1u); // default to 1 CPU if not specified, needed for trace validation

  // Apply the heartbeat printout frequency from the config (root-level
  // ``heartbeat_frequency``).  This is environment-agnostic: both the
  // ENVIRONMENT and LEGACY_ENVIRONMENT paths share the same global Heartbeat
  // listener defined in inc/event_listeners.h, so the field is honored
  // regardless of which environment model the config selects.
  if (const auto frequency = config_json.find("heartbeat_frequency");
      frequency != config_json.end() && (!champsim::type_registry::is_count(*frequency) || frequency->get<uint64_t>() < 1)) {
    fmt::print("ERROR: the configuration's \"heartbeat_frequency\" must be a whole number of at least 1\n");
    return -1;
  }
  if (config_json.contains("heartbeat_frequency")) {
    std::get<Heartbeat>(listeners).cycles_between_printouts = config_json.value("heartbeat_frequency", uint64_t{10000000});
  }

  // Scan config for $varname refs not covered by explicit CLI options; each becomes a
  // --varname option in the second pass, substituted into module params via cli_args.
  static const std::set<std::string> builtin_cli_vars = {"warmup_instructions", "simulation_instructions", "cloudsuite"};
  std::set<std::string> raw_config_vars;
  collect_config_vars(config_json, raw_config_vars);
  std::map<std::string, std::string> dynamic_cli_vars;
  for (const auto& vn : raw_config_vars) {
    if (builtin_cli_vars.count(vn))
      continue;
    // $traceN vars are handled via the positional traces argument
    if (vn.size() > 5 && vn.substr(0, 5) == "trace" && std::all_of(vn.begin() + 5, vn.end(), [](unsigned char c) { return std::isdigit(c) != 0; }))
      continue;
    dynamic_cli_vars[vn] = "";
  }

  // Re-parse with full validation now that NUM_CPUS is known
  CLI::App app2{"A microarchitecture simulator for research and education"};
  app2.add_option("--config", config_file_path, "Path to the JSON configuration file");
  app2.add_flag("-c,--cloudsuite", knob_cloudsuite, "Read all traces using the cloudsuite format");
  app2.add_flag("--dump", knob_dump, "Print each module builder's parameters as modules are constructed");
  app2.add_flag("--hide-heartbeat", hide_heartbeat, "Hide the heartbeat output");
  warmup_instr_option = app2.add_option("-w,--warmup-instructions", warmup_instructions, "The number of instructions in the warmup phase");
  deprec_warmup_instr_option =
      app2.add_option("--warmup_instructions", warmup_instructions, "[deprecated] use --warmup-instructions instead")->excludes(warmup_instr_option);
  sim_instr_option = app2.add_option("-i,--simulation-instructions", simulation_instructions,
                                     "The number of instructions in the detailed phase. If not specified, run to the end of the trace.");
  deprec_sim_instr_option =
      app2.add_option("--simulation_instructions", simulation_instructions, "[deprecated] use --simulation-instructions instead")->excludes(sim_instr_option);
  json_option =
      app2.add_option("--json", json_file_name, "The name of the file to receive JSON output. If no name is specified, stdout will be used")->expected(0, 1);
  app2.add_option("--listeners", requested_listeners, "A list of the listeners to be attached to the run");
  app2.add_option("traces", trace_names, "The paths to the traces")->required()->expected((int)NUM_CPUS)->check(CLI::ExistingFile);

  std::map<std::string, CLI::Option*> dynamic_cli_options;
  for (auto& [vn, val] : dynamic_cli_vars) {
    try {
      dynamic_cli_options[vn] = app2.add_option("--" + vn, val, "Config variable: $" + vn);
    } catch (const CLI::Error&) {
      fmt::print("ERROR: the configuration uses the variable ${0}, but --{0} cannot be made an option: it is already one, or is not a valid name\n", vn);
      return -1;
    }
  }

  CLI11_PARSE(app2, argc, argv);

  if (warmup_instructions < 0 || simulation_instructions < 0) {
    fmt::print("ERROR: the numbers of warmup and simulation instructions cannot be negative\n");
    return -1;
  }

  init_event_listeners(requested_listeners);

  const bool warmup_given = (warmup_instr_option->count() > 0) || (deprec_warmup_instr_option->count() > 0);
  const bool simulation_given = (sim_instr_option->count() > 0) || (deprec_sim_instr_option->count() > 0);

  if (deprec_warmup_instr_option->count() > 0) {
    fmt::print("WARNING: option --warmup_instructions is deprecated. Use --warmup-instructions instead.\n");
  }

  if (deprec_sim_instr_option->count() > 0) {
    fmt::print("WARNING: option --simulation_instructions is deprecated. Use --simulation-instructions instead.\n");
  }

  // A configuration that asks for $simulation_instructions takes its simulation length from -i; there is none to give it otherwise.
  if (!simulation_given && raw_config_vars.count("simulation_instructions") != 0) {
    fmt::print("ERROR: this configuration takes its simulation length from $simulation_instructions; pass -i\n");
    return -1;
  }

  if (simulation_given && !warmup_given) {
    // Warmup is 20% by default
    // NOLINTNEXTLINE(cppcoreguidelines-avoid-magic-numbers,readability-magic-numbers)
    warmup_instructions = simulation_instructions / 5;
  }

  std::vector<champsim::tracereader> traces;
  std::transform(
      std::begin(trace_names), std::end(trace_names), std::back_inserter(traces),
      [knob_cloudsuite, repeat = simulation_given, i = uint8_t(0)](auto name) mutable { return get_tracereader(name, i++, knob_cloudsuite, repeat); });

  std::vector<champsim::phase_info> phases{
      {champsim::phase_info{"Warmup", true, static_cast<uint64_t>(warmup_instructions), std::vector<std::size_t>(std::size(trace_names), 0), trace_names},
       champsim::phase_info{"Simulation", false, static_cast<uint64_t>(simulation_instructions), std::vector<std::size_t>(std::size(trace_names), 0),
                            trace_names}}};

  for (auto& p : phases) {
    std::iota(std::begin(p.trace_index), std::end(p.trace_index), 0);
  }

  // Construct the environment (after all CLI args are known); build a CLI args map for $-variable substitution.
  nlohmann::json cli_args = nlohmann::json::object();
  cli_args["warmup_instructions"] = warmup_instructions;
  cli_args["simulation_instructions"] = simulation_instructions;
  cli_args["cloudsuite"] = knob_cloudsuite;
  // Populate dynamic $-variables collected from the config. A variable given on the command line is coerced
  // to a number where the whole string is one; a variable not given is left out, so the environment falls
  // back to the configuration's own value for it or reports it as unresolved.
  for (auto& [vn, val] : dynamic_cli_vars) {
    if (dynamic_cli_options.at(vn)->count() == 0) {
      continue;
    }
    // A numeral with a leading zero ("007") is a label, and stays text.
    const auto first_digit = val.find_first_not_of("+-");
    const bool leading_zero = first_digit != std::string::npos && first_digit + 1 < val.size() && val[first_digit] == '0'
                              && std::isdigit(static_cast<unsigned char>(val[first_digit + 1])) != 0;
    std::size_t parsed = 0;
    try {
      auto as_integer = std::stoll(val, &parsed);
      if (parsed == val.size() && !leading_zero) {
        cli_args[vn] = as_integer;
        continue;
      }
    } catch (const std::exception&) {
    }
    try {
      auto as_real = std::stod(val, &parsed);
      // "inf" and "nan" read as numbers, but are not ones a parameter can take.
      if (parsed == val.size() && !leading_zero && std::isfinite(as_real)) {
        cli_args[vn] = as_real;
        continue;
      }
    } catch (const std::exception&) {
    }
    if (val == "true" || val == "false") {
      cli_args[vn] = (val == "true");
      continue;
    }
    cli_args[vn] = val;
  }
  for (std::size_t i = 0; i < trace_names.size(); ++i) {
    cli_args[fmt::format("trace{}", i)] = trace_names[i];
  }

  auto env_builder = champsim::modules::ModuleBuilder("environment", env_model).add_parameter("config_json", config_json).add_parameter("cli_args", cli_args);
  champsim::modules::ModuleBuilder::set_dump_enabled(knob_dump);
  auto* gen_environment = champsim::modules::environment_module::create_instance(env_builder, static_cast<champsim::modules::environment_module*>(nullptr));

  if (knob_dump)
    fmt::print("=== End Module Builder Dump ===\n");

  if (hide_heartbeat) {
    for (champsim::modules::core_module& cpu : gen_environment->typed_view<champsim::modules::core_module>("core")) {
      cpu.quiet(true);
    }
  }

  // A module that cannot get its memory says so as it is built. From here on, running out of memory
  // is reported wherever it happens, including where an exception could not be.
  std::set_new_handler([] {
    fmt::print("ERROR: the simulation ran out of memory\n");
    std::exit(-1);
  });

  fmt::print("\n*** ChampSim Multicore Out-of-Order Simulator ***\nWarmup Instructions: {}\nSimulation Instructions: {}\nNumber of CPUs: {}\nPage size: {}\n\n",
             phases.at(0).length, phases.at(1).length, std::size(gen_environment->typed_view<champsim::modules::core_module>("core")),
             gen_environment->get_page_size());

  auto phase_stats = champsim::main(*gen_environment, phases, traces);

  fmt::print("\nChampSim completed all CPUs\n\n");

  champsim::plain_printer{std::cout}.print(phase_stats);

  for (champsim::operable& op : gen_environment->typed_view<champsim::operable>("operable")) {
    op.end_simulation();
  }

  if (json_option->count() > 0) {
    if (json_file_name.empty()) {
      champsim::json_printer{std::cout}.print(phase_stats);
    } else {
      std::ofstream json_file{json_file_name};
      champsim::json_printer{json_file}.print(phase_stats);
    }
  }

  return 0;
}
