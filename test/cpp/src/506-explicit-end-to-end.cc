#include <algorithm>
#include <chrono>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>
#include <catch.hpp>
#include <nlohmann/json.hpp>

#include "environment.h"
#include "modules.h"
#include "operable.h"
#include "phase_controller.h"
#include "phase_info.h"
#include "trace_instruction.h"

// The explicit ENVIRONMENT, run from configuration to statistics through the real champsim::main:
// a trace file on disk feeds the configured core through its INSTRUCTION_PRODUCER, and the phase
// controller declared in the configuration decides when the run is over.
namespace champsim
{
std::vector<phase_stats> main(modules::environment_module& env);
}

namespace
{
using json = nlohmann::json;
using champsim::modules::ModuleBuilder;

// A file in the system temp directory that is removed again however the test ends.
struct temp_file_506 {
  std::filesystem::path path;

  explicit temp_file_506(const std::string& tag)
  {
    static int serial = 0;
    const auto stamp = std::chrono::steady_clock::now().time_since_epoch().count();
    path = std::filesystem::temp_directory_path() / ("champsim_t506_" + tag + "_" + std::to_string(stamp) + "_" + std::to_string(serial++) + ".champsimtrace");
  }
  temp_file_506(const temp_file_506&) = delete;
  temp_file_506& operator=(const temp_file_506&) = delete;
  ~temp_file_506()
  {
    std::error_code ignored;
    std::filesystem::remove(path, ignored);
  }
};

constexpr std::size_t t506_trace_length = 400;

// Write an uncompressed trace of t506_trace_length distinct instructions (raw 64-byte input_instr
// records), one per cache block so the code outgrows the decoded-instruction buffer and keeps
// fetching. Every fourth instruction loads and every tenth stores, across a handful of pages.
void write_trace(const std::filesystem::path& path)
{
  static_assert(sizeof(input_instr) == 64);
  std::ofstream out{path, std::ios::binary};
  REQUIRE(out.is_open());
  for (std::size_t i = 0; i < t506_trace_length; ++i) {
    input_instr instr;
    std::memset(&instr, 0, sizeof(instr));
    instr.ip = 0x400000 + 64 * i;
    instr.destination_registers[0] = static_cast<unsigned char>(40 + (i % 8));
    instr.source_registers[0] = static_cast<unsigned char>(40 + ((i + 3) % 8));
    if (i % 4 == 0) {
      instr.source_memory[0] = 0x7f0000001000 + 64 * (i % 256);
    }
    if (i % 10 == 5) {
      instr.destination_memory[0] = 0x7f0000100000 + 64 * (i % 128);
    }
    out.write(reinterpret_cast<const char*>(&instr), sizeof(instr)); // NOLINT(cppcoreguidelines-pro-type-reinterpret-cast): raw trace record
  }
  out.close();
  REQUIRE(std::filesystem::file_size(path) == 64 * t506_trace_length);
}

json load_config(const std::string& filename)
{
  std::ifstream ifs(std::string{TEST_CONFIG_DIR} + filename);
  REQUIRE(ifs.is_open());
  return json::parse(ifs);
}

constexpr uint64_t t506_warmup = 500;
constexpr uint64_t t506_simulation = 3000;

// Build the environment the way main.cc does for an explicit configuration.
champsim::modules::environment_module* make_env(const std::string& name, const json& config, const std::filesystem::path& trace)
{
  auto builder = ModuleBuilder{name, "ENVIRONMENT"};
  builder.add_parameter("config_json", config);
  builder.add_parameter("cli_args",
                        json{{"trace0", trace.string()}, {"warmup_instructions", t506_warmup}, {"simulation_instructions", t506_simulation}, {"cloudsuite", false}});
  builder.add_parameter("cloudsuite", false);
  builder.add_parameter("repeat", true); // what main passes when -i is given; the fixture's producer repeats by its own default
  return champsim::modules::environment_module::create_instance(builder, static_cast<champsim::modules::environment_module*>(nullptr));
}

bool contains_line(const std::vector<std::string>& lines, const std::string& needle)
{
  return std::any_of(std::begin(lines), std::end(lines), [&](const auto& line) { return line.find(needle) != std::string::npos; });
}

uint64_t total(const json& counts)
{
  uint64_t sum = 0;
  for (const auto& count : counts)
    sum += count.get<uint64_t>();
  return sum;
}

// A core that retires one instruction per cycle and counts the phase edges it is told about.
struct lifecycle_core_506 : public champsim::modules::core_module {
  uint64_t instr_count = 0;
  int phases_begun = 0;
  explicit lifecycle_core_506(ModuleBuilder) : core_module(champsim::chrono::picoseconds{250}) {}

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
  bool producers_eof() const override { return false; }
  void begin_phase(bool) override { ++phases_begun; }
};
champsim::modules::core_module::register_module<lifecycle_core_506> lifecycle_core_reg_506("LIFECYCLE_CORE_506");

champsim::module_lifecycle* as_lifecycle(champsim::modules::core_module& core) { return static_cast<champsim::operable*>(&core); }

} // namespace

TEST_CASE("An explicit environment runs a trace from configuration to statistics")
{
  temp_file_506 trace{"run"};
  write_trace(trace.path);

  auto* env = make_env("t506_env_run", load_config("explicit-1core.json"), trace.path);
  auto results = champsim::main(*env);

  // The warmup phase is not reported; the simulation phase is, once
  REQUIRE(results.size() == 1);
  const auto& phase = results.front();
  REQUIRE(phase.name == "Simulation");

  // The workload is the trace, reported against the core it feeds
  REQUIRE(phase.workloads.size() == 1);
  REQUIRE(phase.workloads.front().first == 0);
  REQUIRE(phase.workloads.front().second == trace.path.string());

  SECTION("The core retired the requested instructions in the measured phase")
  {
    const auto& core = phase.stats.at("core").at("DEFAULT_CORE").at("cpu0");
    // The phase ends on the cycle the length is reached, so at most one retire width (5) beyond it
    REQUIRE(core.at("instructions").get<uint64_t>() >= t506_simulation);
    REQUIRE(core.at("instructions").get<uint64_t>() < t506_simulation + 5);
    // No more than the retire width per cycle
    REQUIRE(core.at("cycles").get<uint64_t>() >= t506_simulation / 5);
    REQUIRE(contains_line(phase.lines, "CPU 0 cumulative IPC: "));

    // The core itself counts everything it retired, warmup included -- so the trace (shorter than
    // the run) must have repeated
    auto cores = env->typed_view<champsim::modules::core_module>("core");
    REQUIRE(cores.size() == 1);
    REQUIRE(cores.front().get().sim_instr() >= t506_simulation);
    REQUIRE(t506_trace_length < t506_warmup);
  }

  SECTION("The region of interest is recorded for the core that finished")
  {
    REQUIRE(phase.roi.size() == 1);
    REQUIRE(phase.roi.count("cpu0") == 1);
    REQUIRE(phase.roi.at("cpu0").stats.at("core").at("DEFAULT_CORE").at("cpu0").at("instructions").get<uint64_t>() >= t506_simulation);
  }

  SECTION("Every cache reports, and the trace's fetches, loads and stores reached them")
  {
    const auto& caches = phase.stats.at("cache").at("DEFAULT_CACHE");
    for (const auto* name : {"LLC", "cpu0_DTLB", "cpu0_ITLB", "cpu0_L1D", "cpu0_L1I", "cpu0_L2C", "cpu0_STLB"}) {
      INFO("cache " << name);
      REQUIRE(caches.contains(name));
      REQUIRE(caches.at(name).contains("miss latency"));
    }
    REQUIRE(caches.size() == 7);

    const auto& l1i = caches.at("cpu0_L1I").at("LOAD");
    REQUIRE(total(l1i.at("hit")) + total(l1i.at("miss")) > 0);
    const auto& l1d_load = caches.at("cpu0_L1D").at("LOAD");
    REQUIRE(total(l1d_load.at("hit")) + total(l1d_load.at("miss")) > 0);
    const auto& l1d_write = caches.at("cpu0_L1D").at("WRITE");
    REQUIRE(total(l1d_write.at("hit")) + total(l1d_write.at("miss")) > 0);

    REQUIRE(contains_line(phase.lines, "cpu0->cpu0_L1D LOAD"));
    REQUIRE(contains_line(phase.lines, "cpu0->cpu0_L1I TOTAL"));
  }

  SECTION("The memory controller reports its channel under the DRAM header")
  {
    const auto& dram = phase.stats.at("memory_controller").at("DEFAULT_MEMORY_CONTROLLER").at("DRAM");
    REQUIRE(dram.contains("channel 0"));
    REQUIRE(dram.at("channel 0").contains("RQ ROW_BUFFER_HIT"));
    REQUIRE(contains_line(phase.lines, "DRAM Statistics"));
    REQUIRE(contains_line(phase.lines, "Channel 0 RQ ROW_BUFFER_HIT"));
  }
}

TEST_CASE("A phase controller that lists every lifecycle module in its governs runs like one that governs by default")
{
  temp_file_506 trace{"governs"};
  write_trace(trace.path);

  // Every module_lifecycle module of the configuration, named explicitly -- across interfaces, and in
  // an order other than the declaration order (the core first).
  const std::vector<std::string> governed_names{"cpu0", "cpu0_L1I", "cpu0_L1D", "cpu0_L2C", "cpu0_ITLB", "cpu0_DTLB", "cpu0_STLB", "LLC", "cpu0_PTW", "DRAM"};

  auto config = load_config("explicit-1core.json");
  bool found_controller = false;
  for (auto& child : config["children"]) {
    if (child.value("module", "") == "phase_controller") {
      child["governs"] = json::array();
      for (const auto& name : governed_names)
        child["governs"].push_back("@" + name);
      found_controller = true;
    }
  }
  REQUIRE(found_controller);

  auto* env = make_env("t506_env_governs", config, trace.path);

  // The controller governs exactly the listed modules, in the listed order
  auto controllers = env->typed_view<champsim::modules::phase_controller>("phase_controller");
  REQUIRE(controllers.size() == 1);
  const auto& governed = controllers.front().get().governed_modules();
  REQUIRE(governed.size() == governed_names.size());
  REQUIRE(governed.size() == env->view("module_lifecycle").size());
  for (std::size_t i = 0; i < governed.size(); ++i) {
    INFO("governed module " << i);
    REQUIRE(governed[i]->stat_name() == governed_names[i]);
  }

  auto results = champsim::main(*env);
  REQUIRE(results.size() == 1);
  REQUIRE(results.front().name == "Simulation");

  // The same run under default governance (everything, implicitly) measures exactly the same
  temp_file_506 reference_trace{"governs_ref"};
  write_trace(reference_trace.path);
  auto* reference_env = make_env("t506_env_governs_ref", load_config("explicit-1core.json"), reference_trace.path);
  auto reference = champsim::main(*reference_env);
  REQUIRE(reference.size() == 1);
  // (compared as text: a cache nothing reached reports a NaN miss latency, which never equals itself)
  REQUIRE(results.front().stats.dump() == reference.front().stats.dump());
  REQUIRE(results.front().stats.at("core").at("DEFAULT_CORE").at("cpu0").at("instructions").get<uint64_t>() >= t506_simulation);
}

TEST_CASE("Phase controllers can each govern a list of same-interface modules given as @-references")
{
  // Three cores, split between two controllers by lists that name cores only.
  auto core = [](const std::string& name) {
    return json{{"name", name}, {"module", "core"}, {"model", "LIFECYCLE_CORE_506"}};
  };
  auto phases = [](const std::string& name, uint64_t length) {
    return json::array({json{{"name", name}, {"is_warmup", false}, {"length", length}}});
  };
  json config = {
      {"children", json::array({
                       core("t506_c0"),
                       core("t506_c1"),
                       core("t506_c2"),
                       json{{"name", "t506_pc_pair"},
                            {"module", "phase_controller"},
                            {"model", "PHASE_CONTROLLER"},
                            {"governs", json::array({"@t506_c2", "@t506_c0"})},
                            {"phases", phases("Pair", 4)}},
                       json{{"name", "t506_pc_single"},
                            {"module", "phase_controller"},
                            {"model", "PHASE_CONTROLLER"},
                            {"governs", json::array({"@t506_c1"})},
                            {"phases", phases("Single", 9)}},
                   })},
  };

  auto builder = ModuleBuilder{"t506_env_same_iface", "ENVIRONMENT"}.add_parameter("config_json", config).add_parameter("cli_args", json::object());
  auto* env = champsim::modules::environment_module::create_instance(builder, static_cast<champsim::modules::environment_module*>(nullptr));

  auto cores = env->typed_view<champsim::modules::core_module>("core");
  REQUIRE(cores.size() == 3);
  auto controllers = env->typed_view<champsim::modules::phase_controller>("phase_controller");
  REQUIRE(controllers.size() == 2);

  // Each controller governs exactly what its list names, in the order given
  REQUIRE(controllers[0].get().governed_modules() == std::vector<champsim::module_lifecycle*>{as_lifecycle(cores[2]), as_lifecycle(cores[0])});
  REQUIRE(controllers[1].get().governed_modules() == std::vector<champsim::module_lifecycle*>{as_lifecycle(cores[1])});

  auto results = champsim::main(*env);

  // Both controllers ran their phase to completion over their own cores
  REQUIRE(results.size() == 2);
  REQUIRE(results[0].name == "Pair");
  REQUIRE(results[0].roi.size() == 2);
  REQUIRE(results[0].roi.count("t506_c0") == 1);
  REQUIRE(results[0].roi.count("t506_c2") == 1);
  REQUIRE(results[1].name == "Single");
  REQUIRE(results[1].roi.size() == 1);
  REQUIRE(results[1].roi.count("t506_c1") == 1);

  // The run lasted as long as the longer phase, and every core heard exactly one phase begin
  for (champsim::modules::core_module& c : cores) {
    auto& typed = dynamic_cast<lifecycle_core_506&>(c);
    REQUIRE(typed.instr_count == 9);
    REQUIRE(typed.phases_begun == 1);
  }
}
