/*
 * Default environment implementation for ChampSim.
 * Reads a JSON configuration file and constructs the entire simulation hierarchy
 * using the module system, mirroring what the Python config scripts generate at compile time.
 */

#include "legacy_environment.h"

#include <algorithm>
#include <any>
#include <array>
#include <cmath>
#include <fstream>
#include <limits>
#include <map>
#include <optional>
#include <stdexcept>
#include <string>
#include <vector>
#include <fmt/core.h>
#include <nlohmann/json.hpp>

#include "champsim.h"
#include "chrono.h"
#include "defaults.hpp"
#include "phase_controller.h"
#include "util/bits.h"

using json = nlohmann::json;
using namespace champsim::modules;

namespace
{

// Helper: convert frequency in MHz to clock period in picoseconds
int64_t freq_to_period(double freq_mhz) { return static_cast<int64_t>(1000000.0 / freq_mhz); }

// Helper: the whole of a string as an integer, times a unit. Spaces may follow the integer ("2 MB").
// Throws if the string is not an integer or the product overflows.
int64_t scaled_integer(const std::string& text, int64_t unit)
{
  std::size_t parsed = 0;
  auto number = std::stoll(text, &parsed);
  parsed = std::min(text.find_first_not_of(' ', parsed), text.size());
  if (parsed != text.size() || number > std::numeric_limits<int64_t>::max() / unit || number < std::numeric_limits<int64_t>::min() / unit)
    throw std::out_of_range{text};
  return number * unit;
}

// Helper: parse a size value that may be an integer or a string with suffix (e.g. "2MB", "4kB", "64B")
int64_t parse_size_value(const json& val)
{
  if (val.is_number())
    return val.get<int64_t>();
  if (!val.is_string())
    return 0;
  auto s = val.get<std::string>();
  // Ordered longest-suffix-first to avoid prefix ambiguity (e.g. "kB" before "k")
  static const std::pair<std::string, int64_t> suffixes[] = {{"TiB", int64_t{1} << 40},
                                                             {"TB", int64_t{1} << 40},
                                                             {"GiB", int64_t{1} << 30},
                                                             {"GB", int64_t{1} << 30},
                                                             {"MiB", int64_t{1} << 20},
                                                             {"MB", int64_t{1} << 20},
                                                             {"kiB", int64_t{1} << 10},
                                                             {"kB", int64_t{1} << 10},
                                                             {"T", int64_t{1} << 40},
                                                             {"G", int64_t{1} << 30},
                                                             {"M", int64_t{1} << 20},
                                                             {"k", int64_t{1} << 10},
                                                             {"B", 1}};
  try {
    for (auto& [suffix, mult] : suffixes) {
      if (s.size() > suffix.size() && s.compare(s.size() - suffix.size(), suffix.size(), suffix) == 0) {
        return scaled_integer(s.substr(0, s.size() - suffix.size()), mult);
      }
    }
    return scaled_integer(s, 1);
  } catch (const std::logic_error&) {
    fmt::print("[LEGACY_ENVIRONMENT] ERROR: the size \"{}\" is not a number followed by an optional unit\n", s);
    std::exit(-1);
  }
}

// Helper: parse prefetch_activate string like "LOAD,PREFETCH" into access_type vector
std::vector<access_type> parse_pref_activate(const json& j)
{
  std::vector<access_type> result;
  std::string s;
  if (j.is_string()) {
    s = j.get<std::string>();
  } else if (j.is_array()) {
    for (auto& elem : j) {
      s += elem.get<std::string>() + ",";
    }
  }
  // Parse comma-separated values
  std::string token;
  for (char c : s) {
    if (c == ',') {
      if (!token.empty()) {
        if (token == "LOAD")
          result.push_back(access_type::LOAD);
        else if (token == "RFO")
          result.push_back(access_type::RFO);
        else if (token == "PREFETCH")
          result.push_back(access_type::PREFETCH);
        else if (token == "WRITE")
          result.push_back(access_type::WRITE);
        else if (token == "TRANSLATION")
          result.push_back(access_type::TRANSLATION);
        token.clear();
      }
    } else if (c != ' ') {
      token += c;
    }
  }
  if (!token.empty()) {
    if (token == "LOAD")
      result.push_back(access_type::LOAD);
    else if (token == "RFO")
      result.push_back(access_type::RFO);
    else if (token == "PREFETCH")
      result.push_back(access_type::PREFETCH);
    else if (token == "WRITE")
      result.push_back(access_type::WRITE);
    else if (token == "TRANSLATION")
      result.push_back(access_type::TRANSLATION);
  }
  return result;
}

// The name of a submodule built from a legacy module list. A list may repeat a model; every
// instance needs its own name, so a repeat is numbered.
std::string submodule_name(const std::string& owner, const std::string& model, std::map<std::string, int>& names_used)
{
  const auto repeat = names_used[model]++;
  return repeat == 0 ? owner + "." + model : fmt::format("{}.{}.{}", owner, model, repeat + 1);
}

// Helper: parse replacement/prefetcher/branch/btb module name(s) from JSON into string vector
std::vector<std::string> parse_module_list(const json& j, const std::string& key, const std::string& default_val)
{
  if (!j.contains(key))
    return {default_val};
  auto& v = j[key];
  if (v.is_string())
    return {v.get<std::string>()};
  if (v.is_array()) {
    std::vector<std::string> result;
    for (auto& elem : v) {
      if (elem.is_string())
        result.push_back(elem.get<std::string>());
      else if (elem.is_object() && elem.contains("model"))
        result.push_back(elem["model"].get<std::string>());
    }
    return result;
  }
  if (v.is_object() && v.contains("model"))
    return {v["model"].get<std::string>()};
  return {default_val};
}

// Helper: extract per-module parameter maps from a nested module spec
// Supports: "prefetcher": "no", "prefetcher": {"model": "ip_stride", "degree": 4},
//           "prefetcher": ["no", {"model": "ip_stride", "degree": 4}]
// Returns map from model name -> ModuleBuilder containing per-model params
using param_map_type = ModuleBuilder::module_builder_map_type;
param_map_type parse_module_params(const json& j, const std::string& key)
{
  param_map_type result;
  if (!j.contains(key))
    return result;
  auto& v = j[key];

  auto extract_params = [](const json& obj) -> ModuleBuilder {
    auto model = obj.contains("model") ? obj["model"].get<std::string>() : std::string{};
    ModuleBuilder params{"", model};
    for (auto& [k, val] : obj.items()) {
      if (k == "model")
        continue;
      if (val.is_number_integer())
        params.add_parameter(k, val.get<int64_t>());
      else if (val.is_number_unsigned())
        params.add_parameter(k, val.get<uint64_t>());
      else if (val.is_number_float())
        params.add_parameter(k, val.get<double>());
      else if (val.is_boolean())
        params.add_parameter(k, val.get<bool>());
      else if (val.is_string())
        params.add_parameter(k, val.get<std::string>());
    }
    return params;
  };

  if (v.is_object() && v.contains("model")) {
    result[v["model"].get<std::string>()] = extract_params(v);
  } else if (v.is_array()) {
    for (auto& elem : v) {
      if (elem.is_object() && elem.contains("model")) {
        result[elem["model"].get<std::string>()] = extract_params(elem);
      }
    }
  }
  return result;
}

// Helper: forward all JSON scalar values to a ModuleBuilder.
// For ints: stored as int64_t (numeric_any_cast handles conversion to uint32_t, size_t, etc.)
// For objects/arrays: stored as json (useful for nested module specs)
// renames maps JSON key names to builder parameter names.
void add_json_params(ModuleBuilder& builder, const json& j, const std::map<std::string, std::string>& renames = {})
{
  for (auto& [key, val] : j.items()) {
    std::string param_name = key;
    if (auto it = renames.find(key); it != renames.end())
      param_name = it->second;
    if (val.is_boolean())
      builder.add_parameter(param_name, val.get<bool>());
    else if (val.is_number_integer())
      builder.add_parameter(param_name, val.get<int64_t>());
    else if (val.is_number_float())
      builder.add_parameter(param_name, val.get<double>());
    else if (val.is_string())
      builder.add_parameter(param_name, val.get<std::string>());
    else
      builder.add_parameter(param_name, val); // objects, arrays
  }
}

// Helper: run a read of a key in a section of the configuration. A value there that is not of the
// type the read takes ends the run with a message that names the section and the key.
template <typename F, typename... Args>
auto reading(const std::string& section, const std::string& key, F&& read, Args&&... args)
{
  try {
    return read(std::forward<Args>(args)...);
  } catch (const json::exception& e) {
    fmt::print("[LEGACY_ENVIRONMENT] ERROR: \"{}\" in {} is not of the type the key takes: {}\n", key, section, e.what());
    std::exit(-1);
  }
}

// Helper: read a key of a section of the configuration, or the fallback if the section does not have it
template <typename T>
T read(const json& section, const std::string& name, const std::string& key, const T& fallback)
{
  return reading(name, key, [&] { return section.value(key, fallback); });
}

// Helper: the same, for one of the structs below, which holds its section as "config" beside its "name"
template <typename Section, typename T>
auto read(const Section& of, const std::string& key, const T& fallback) -> decltype(read(of.config, of.name, key, fallback))
{
  return read(of.config, of.name, key, fallback);
}

// Helper: read a frequency in MHz. Its clock period must be at least a picosecond.
int read_frequency(const json& section, const std::string& name, const std::string& key, int fallback)
{
  constexpr int highest_mhz = 1000000;
  auto frequency = read(section, name, key, fallback);
  if (frequency < 1 || frequency > highest_mhz) {
    fmt::print("[LEGACY_ENVIRONMENT] ERROR: \"{}\" in {} must be a frequency from 1 to {} MHz\n", key, name, highest_mhz);
    std::exit(-1);
  }
  return frequency;
}

// Helper: read a bandwidth, which cannot be negative
champsim::bandwidth::maximum_type read_bandwidth(const json& val, const std::string& json_key, const std::string& module_name)
{
  auto width = reading(module_name, json_key, [&] { return val.get<long long>(); });
  if (width < 0) {
    fmt::print("[LEGACY_ENVIRONMENT] ERROR: \"{}\" in {} must not be negative or too large\n", json_key, module_name);
    std::exit(-1);
  }
  return champsim::bandwidth::maximum_type{width};
}

// Helper: set a bandwidth::maximum_type parameter from JSON if present
void json_bandwidth(ModuleBuilder& builder, const json& j, const std::string& json_key, const std::string& param_name)
{
  if (j.contains(json_key))
    builder.add_parameter(param_name, read_bandwidth(j[json_key], json_key, builder.get_name()));
}

// "section" names the section j is, when it is not the builder's own
void json_bandwidth_or_wrapped(ModuleBuilder& builder, const json& j, const std::string& json_key, const std::string& param_name,
                               const std::string& section = {})
{
  if (!j.contains(json_key))
    return;

  const auto& v = j.at(json_key);
  if (v.is_object() && v.contains("bandwidth"))
    builder.add_parameter(param_name, read_bandwidth(v.at("bandwidth"), json_key, section.empty() ? builder.get_name() : section));
  else
    builder.add_parameter(param_name, read_bandwidth(v, json_key, section.empty() ? builder.get_name() : section));
}

// Struct to hold info about a cache before construction
struct cache_config {
  std::string name;
  std::string model = "DEFAULT_CACHE";
  std::string lower_level;     // name of lower-level cache or "DRAM"
  std::string lower_translate; // name of TLB cache for translation
  ModuleBuilder defaults_builder;
  bool is_tlb = false;
  bool first_level = false;
  bool is_instruction_cache = false;

  // JSON-specified overrides (empty if not provided - use defaults)
  json config;

  // Queue sizing
  std::size_t queue_factor = 32;

  // Computed
  int frequency = 4000;
};

// Struct to hold PTW info
struct ptw_config {
  std::string name;
  std::string model = "DEFAULT_PTW";
  std::string lower_level; // the L1D cache this PTW uses
  int frequency = 4000;
  std::size_t queue_factor = 32;
  json config;
};

// Struct to hold core info
struct core_config {
  std::string name;
  std::string model = "DEFAULT_CORE";
  int index = 0;
  int frequency = 4000;
  std::string l1i_name;
  std::string l1d_name;
  std::string itlb_name;
  std::string dtlb_name;
  std::string l2c_name;
  std::string stlb_name;
  std::string ptw_name;
  json config;
};

// An upper-lower pair for channel construction
struct ul_pair {
  std::string lower_name;
  std::string upper_name;
};

} // anonymous namespace

// Register environment as "LEGACY_ENVIRONMENT" environment model
static champsim::modules::environment_module::register_module<champsim::legacy_environment> default_env_register("LEGACY_ENVIRONMENT");

champsim::legacy_environment::legacy_environment(champsim::modules::ModuleBuilder builder)
try {
  // Store the environment builder itself
  builder_params_[(builder.get_name().empty() ? "LEGACY_ENVIRONMENT" : builder.get_name())] = builder;

  // Local variables (formerly member variables)
  std::vector<channel_module*> channels;
  memory_controller_module* DRAM = nullptr;
  vmem_module* vmem = nullptr;
  std::vector<page_table_walker_module*> ptws;
  std::vector<cache_module*> caches;
  std::vector<core_module*> cores;

  // Accept pre-parsed JSON from the builder
  json config = builder.get_parameter<json>("config_json");

  // Each section is an object; "ooo_cpu" is a list with at least one of them.
  for (const auto* section : {"L1I", "L1D", "L2C", "ITLB", "DTLB", "STLB", "LLC", "PTW", "physical_memory", "virtual_memory"}) {
    if (config.contains(section) && !config[section].is_object()) {
      fmt::print("[LEGACY_ENVIRONMENT] ERROR: \"{}\" must be an object\n", section);
      std::exit(-1);
    }
  }
  if (config.contains("ooo_cpu")
      && (!config["ooo_cpu"].is_array() || config["ooo_cpu"].empty()
          || !std::all_of(config["ooo_cpu"].begin(), config["ooo_cpu"].end(), [](const json& core) { return core.is_object(); }))) {
    fmt::print("[LEGACY_ENVIRONMENT] ERROR: \"ooo_cpu\" must be a list of at least one object\n");
    std::exit(-1);
  }

  // Extract root config (support suffixed sizes like "64B", "4kB")
  for (const auto* key : {"block_size", "page_size"}) {
    if (config.contains(key) && (parse_size_value(config[key]) < 1 || parse_size_value(config[key]) > std::numeric_limits<unsigned>::max())) {
      fmt::print("[LEGACY_ENVIRONMENT] ERROR: \"{}\" must be a size of at least one byte and less than 4 GiB\n", key);
      std::exit(-1);
    }
  }
  block_size_ = config.contains("block_size") ? static_cast<unsigned>(parse_size_value(config["block_size"])) : 64u;
  page_size_ = config.contains("page_size") ? static_cast<unsigned>(parse_size_value(config["page_size"])) : 4096u;
  unsigned log2_block_size = static_cast<unsigned>(champsim::lg2(block_size_));
  unsigned log2_page_size = static_cast<unsigned>(champsim::lg2(page_size_));
  std::size_t num_cores_cfg = config.value("num_cores", 1u);

  // Pre-construction: publish system-wide globals (readable via get_parameter fall-through).
  // Legacy env = one core + one instruction_producer per num_cores, so consumers == producers == num_cores.
  {
    auto& g = ModuleBuilder::globals();
    g.add_parameter("block_size", block_size_);
    g.add_parameter("page_size", page_size_);
    g.add_parameter("log2_block_size", log2_block_size);
    g.add_parameter("log2_page_size", log2_page_size);
    g.add_parameter("num_consumers", num_cores_cfg);
    g.add_parameter("num_producers", num_cores_cfg);
    g.add_parameter("num_producer_groups", num_cores_cfg); // one unlabeled producer per core: producer groups == producers
  }
  // Sync the cached address extents with the freshly-published globals.
  champsim::refresh_address_extents();

  // Parse cores from JSON
  auto cpu_json_array = config.value("ooo_cpu", json::array({json::object()}));
  // Duplicate to fill num_cores: CT uses repeat-each-element, then truncate
  // e.g. [A, B] with num_cores=4 → [A, A, B, B], not [A, B, A, B]
  {
    auto originals = cpu_json_array;
    auto n = originals.size();
    auto repeat_factor = (num_cores_cfg + n - 1) / n; // ceil(num_cores / n)
    cpu_json_array = json::array();
    for (const auto& entry : originals) {
      for (std::size_t r = 0; r < repeat_factor; r++)
        cpu_json_array.push_back(entry);
    }
    while (cpu_json_array.size() > num_cores_cfg)
      cpu_json_array.erase(cpu_json_array.end() - 1);
  }

  // Build core configs
  std::vector<core_config> core_cfgs;
  for (std::size_t i = 0; i < num_cores_cfg; i++) {
    core_config cc;
    cc.index = static_cast<int>(i);
    cc.name = fmt::format("cpu{}", i);
    cc.frequency = read_frequency(cpu_json_array[i], cc.name, "frequency", 4000);
    cc.config = cpu_json_array[i];

    cc.l1i_name = fmt::format("{}_L1I", cc.name);
    cc.l1d_name = fmt::format("{}_L1D", cc.name);
    cc.itlb_name = fmt::format("{}_ITLB", cc.name);
    cc.dtlb_name = fmt::format("{}_DTLB", cc.name);
    cc.l2c_name = fmt::format("{}_L2C", cc.name);
    cc.stlb_name = fmt::format("{}_STLB", cc.name);
    cc.ptw_name = fmt::format("{}_PTW", cc.name);

    core_cfgs.push_back(cc);
  }

  // Read DIB config from JSON
  json dib_json = config.value("DIB", json::object());

  // Build cache configs - for each core: L1I, L1D, ITLB, DTLB, L2C, STLB, and a shared LLC
  std::map<std::string, cache_config> cache_cfgs;

  // Read per-cache-type JSON overrides from config file
  json l1i_json = config.value("L1I", json::object());
  json l1d_json = config.value("L1D", json::object());
  json l2c_json = config.value("L2C", json::object());
  json itlb_json = config.value("ITLB", json::object());
  json dtlb_json = config.value("DTLB", json::object());
  json stlb_json = config.value("STLB", json::object());
  json llc_json = config.value("LLC", json::object());
  json ptw_json = config.value("PTW", json::object());

  // Build per-core caches
  for (std::size_t core_idx = 0; core_idx < core_cfgs.size(); core_idx++) {
    auto& cc = core_cfgs[core_idx];
    int core_freq = cc.frequency;

    // Helper: merge global cache config with per-core override from ooo_cpu[i]
    auto merge_per_core = [&](const json& global_json, const std::string& cache_type) -> json {
      json merged = global_json;
      if (cpu_json_array[core_idx].contains(cache_type)) {
        merged.merge_patch(cpu_json_array[core_idx][cache_type]);
      }
      return merged;
    };

    // L1I
    {
      cache_config c;
      c.name = cc.l1i_name;
      c.lower_level = cc.l2c_name;
      c.lower_translate = cc.itlb_name;
      c.defaults_builder = champsim::defaults::default_l1i();
      c.is_instruction_cache = true;
      c.first_level = true;
      c.queue_factor = 32;
      c.frequency = core_freq;
      c.config = merge_per_core(l1i_json, "L1I");
      cache_cfgs[c.name] = c;
    }
    // L1D
    {
      cache_config c;
      c.name = cc.l1d_name;
      c.lower_level = cc.l2c_name;
      c.lower_translate = cc.dtlb_name;
      c.defaults_builder = champsim::defaults::default_l1d();
      c.first_level = true;
      c.queue_factor = 32;
      c.frequency = core_freq;
      c.config = merge_per_core(l1d_json, "L1D");
      cache_cfgs[c.name] = c;
    }
    // ITLB
    {
      cache_config c;
      c.name = cc.itlb_name;
      c.lower_level = cc.stlb_name;
      c.defaults_builder = champsim::defaults::default_itlb();
      c.is_tlb = true;
      c.first_level = true;
      c.queue_factor = 16;
      c.frequency = core_freq;
      c.config = merge_per_core(itlb_json, "ITLB");
      cache_cfgs[c.name] = c;
    }
    // DTLB
    {
      cache_config c;
      c.name = cc.dtlb_name;
      c.lower_level = cc.stlb_name;
      c.defaults_builder = champsim::defaults::default_dtlb();
      c.is_tlb = true;
      c.first_level = true;
      c.queue_factor = 16;
      c.frequency = core_freq;
      c.config = merge_per_core(dtlb_json, "DTLB");
      cache_cfgs[c.name] = c;
    }
    // L2C
    {
      cache_config c;
      c.name = cc.l2c_name;
      c.lower_level = "LLC";
      c.lower_translate = cc.stlb_name;
      c.defaults_builder = champsim::defaults::default_l2c();
      c.queue_factor = 16;
      c.frequency = core_freq;
      c.config = merge_per_core(l2c_json, "L2C");
      cache_cfgs[c.name] = c;
    }
    // STLB
    {
      cache_config c;
      c.name = cc.stlb_name;
      c.lower_level = cc.ptw_name;
      c.defaults_builder = champsim::defaults::default_stlb();
      c.is_tlb = true;
      c.queue_factor = 16;
      c.frequency = core_freq;
      c.config = merge_per_core(stlb_json, "STLB");
      cache_cfgs[c.name] = c;
    }
  }

  // LLC (shared)
  {
    cache_config c;
    c.name = "LLC";
    c.lower_level = "DRAM";
    c.defaults_builder = champsim::defaults::default_llc();
    c.queue_factor = 32;
    // CT uses the maximum frequency across all cores for LLC (shared cache)
    int max_core_freq = core_cfgs.empty() ? 4000 : 0;
    for (auto& cc2 : core_cfgs)
      max_core_freq = std::max(max_core_freq, cc2.frequency);
    c.frequency = read_frequency(llc_json, "LLC", "frequency", max_core_freq);
    if (!llc_json.contains("frequency"))
      fmt::print(stderr, "[DEFAULT] LLC: frequency={} (inherited from max core frequency)\n", c.frequency);
    c.config = llc_json;
    cache_cfgs[c.name] = c;
  }

  // Build PTW configs
  std::vector<ptw_config> ptw_cfgs;
  for (auto& cc : core_cfgs) {
    ptw_config pc;
    pc.name = cc.ptw_name;
    pc.lower_level = cc.l1d_name;
    pc.frequency = cc.frequency;
    pc.queue_factor = 32;
    pc.config = ptw_json;
    ptw_cfgs.push_back(pc);
  }

  // Determine the order caches will be built - we use a fixed order matching the generated code:
  // LLC, then per-core: DTLB, ITLB, L1D, L1I, L2C, STLB
  std::vector<std::string> cache_build_order;
  cache_build_order.push_back("LLC");
  for (auto& cc : core_cfgs) {
    cache_build_order.push_back(cc.dtlb_name);
    cache_build_order.push_back(cc.itlb_name);
    cache_build_order.push_back(cc.l1d_name);
    cache_build_order.push_back(cc.l1i_name);
    cache_build_order.push_back(cc.l2c_name);
    cache_build_order.push_back(cc.stlb_name);
  }

  // Build the upper-level pairs (lower_name, upper_name) for channel construction
  // This follows the same order as the generated code:
  // For PTWs: (lower_level, ptw_name)
  // For caches: (lower_level, cache_name), (lower_translate, cache_name) if present
  // For cores: (L1I, core_name), (L1D, core_name)
  std::vector<ul_pair> ul_pairs;

  // PTW lower levels
  for (auto& ptw : ptw_cfgs) {
    ul_pairs.push_back({ptw.lower_level, ptw.name});
  }
  // Cache lower levels
  for (auto& cache_name : cache_build_order) {
    auto& cc = cache_cfgs[cache_name];
    ul_pairs.push_back({cc.lower_level, cc.name});
    if (!cc.lower_translate.empty()) {
      ul_pairs.push_back({cc.lower_translate, cc.name});
    }
  }
  // Core fetch/data channels
  for (auto& core : core_cfgs) {
    ul_pairs.push_back({core.l1i_name, core.name});
    ul_pairs.push_back({core.l1d_name, core.name});
  }

  // Helper to find index of a ul_pair
  auto find_ul_index = [&](const std::string& lower, const std::string& upper) -> std::size_t {
    for (std::size_t i = 0; i < ul_pairs.size(); i++) {
      if (ul_pairs[i].lower_name == lower && ul_pairs[i].upper_name == upper)
        return i;
    }
    fmt::print("ERROR: Could not find channel for pair ({}, {})\n", lower, upper);
    std::exit(-1);
  };

  // Helper to find all ul_pairs where lower == name
  auto find_upper_indices = [&](const std::string& lower_name) -> std::vector<std::size_t> {
    std::vector<std::size_t> result;
    for (std::size_t i = 0; i < ul_pairs.size(); i++) {
      if (ul_pairs[i].lower_name == lower_name)
        result.push_back(i);
    }
    return result;
  };

  // ====== Build channels ======
  // One channel per ul_pair
  channels.reserve(ul_pairs.size());
  for (std::size_t i = 0; i < ul_pairs.size(); i++) {
    auto& pair = ul_pairs[i];
    std::string ch_name = pair.upper_name + "_" + pair.lower_name + "_channel";

    // Determine queue sizes and offset bits for this channel
    std::size_t rq_size = 32, pq_size = 32, wq_size = 32;
    unsigned offset_bits = log2_block_size;
    bool match_offset = false;

    // Check if the lower is a cache
    auto cache_it = cache_cfgs.find(pair.lower_name);
    if (cache_it != cache_cfgs.end()) {
      auto& cc = cache_it->second;
      rq_size = read(cc, "rq_size", static_cast<int>(cc.queue_factor));
      wq_size = read(cc, "wq_size", static_cast<int>(cc.queue_factor));
      pq_size = read(cc, "pq_size", static_cast<int>(cc.queue_factor));
      offset_bits = cc.is_tlb ? log2_page_size : log2_block_size;
      match_offset = cc.first_level || read(cc, "wq_check_full_addr", false);
    }
    // Check if the lower is a PTW
    else {
      bool is_ptw = false;
      for (auto& ptw : ptw_cfgs) {
        if (ptw.name == pair.lower_name) {
          rq_size = read(ptw, "rq_size", static_cast<int>(ptw.queue_factor));
          wq_size = 0;
          pq_size = 0;
          offset_bits = log2_page_size;
          match_offset = false;
          is_ptw = true;
          break;
        }
      }
      if (!is_ptw && pair.lower_name == "DRAM") {
        // CT always uses infinite queue sizes for the DRAM channel, regardless of
        // what rq_size/wq_size/pq_size are set to in physical_memory config.
        rq_size = std::numeric_limits<std::size_t>::max();
        wq_size = std::numeric_limits<std::size_t>::max();
        pq_size = std::numeric_limits<std::size_t>::max();
        offset_bits = log2_block_size;
        match_offset = false;
      }
      // If it's a cache feeding a core (L1I->core or L1D->core)
      else if (!is_ptw && pair.lower_name != "DRAM") {
        // This is a core->L1I or core->L1D channel
        auto cache_check = cache_cfgs.find(pair.lower_name);
        if (cache_check != cache_cfgs.end()) {
          auto& cc2 = cache_check->second;
          rq_size = read(cc2, "rq_size", static_cast<int>(cc2.queue_factor));
          wq_size = read(cc2, "wq_size", static_cast<int>(cc2.queue_factor));
          pq_size = read(cc2, "pq_size", static_cast<int>(cc2.queue_factor));
          offset_bits = cc2.is_tlb ? log2_page_size : log2_block_size;
          match_offset = true;
        }
      }
    }

    auto ch_builder = ModuleBuilder{ch_name, "DEFAULT_CHANNEL"};
    ch_builder.add_parameter("rq_size", rq_size)
        .add_parameter("pq_size", pq_size)
        .add_parameter("wq_size", wq_size)
        .add_parameter("offset_bits", champsim::data::bits{offset_bits})
        .add_parameter("match_offset_bits", match_offset);

    builder_params_[ch_name] = ch_builder;
    channels.push_back(module_base<channel_module, environment_module>::create_instance(ch_builder, this));
  }

  // ====== Build DRAM ======
  json pmem_json = config.value("physical_memory", json::object());
  {
    // Support "frequency" as alias for "data_rate" (frequency == data_rate in DRAM context)
    int data_rate = read_frequency(pmem_json, "physical_memory", "data_rate", read_frequency(pmem_json, "physical_memory", "frequency", 3200));
    auto dram_builder = ModuleBuilder{"DRAM", "DEFAULT_MEMORY_CONTROLLER", champsim::defaults::default_memory_controller()};
    dram_builder.add_parameter("dbus_period", champsim::chrono::picoseconds{freq_to_period(data_rate)})
        .add_parameter("mc_period", champsim::chrono::picoseconds{freq_to_period(data_rate / 2.0)});

    // DRAM timing parameters: prefer n* names (cycle counts), accept deprecated t* names
    auto dram_timing = [&](const char* legacy_tUpper, const char* legacy_nUpper, int default_val) {
      if (pmem_json.contains(legacy_nUpper))
        return read(pmem_json, "physical_memory", legacy_nUpper, default_val);
      if (pmem_json.contains(legacy_tUpper)) {
        fmt::print(stderr, "[WARNING] physical_memory.{} is deprecated, use {} instead\n", legacy_tUpper, legacy_nUpper);
        return read(pmem_json, "physical_memory", legacy_tUpper, default_val);
      }
      return default_val;
    };
    dram_builder.add_parameter("n_rp", dram_timing("tRP", "nRP", 24))
        .add_parameter("n_rcd", dram_timing("tRCD", "nRCD", 24))
        .add_parameter("n_cas", dram_timing("tCAS", "nCAS", 24))
        .add_parameter("n_ras", dram_timing("tRAS", "nRAS", 52))
        .add_parameter("refresh_period", champsim::chrono::microseconds{1000 * read(pmem_json, "physical_memory", "refresh_period", 32)})
        .add_parameter("rq_size", read(pmem_json, "physical_memory", "rq_size", 64))
        .add_parameter("wq_size", read(pmem_json, "physical_memory", "wq_size", 64))
        .add_parameter("channels", read(pmem_json, "physical_memory", "channels", 1))
        .add_parameter("channel_width", champsim::data::bytes{read(pmem_json, "physical_memory", "channel_width", 8)})
        .add_parameter("rows", read(pmem_json, "physical_memory", "bank_rows", 65536))
        .add_parameter("columns", read(pmem_json, "physical_memory", "bank_columns", 1024))
        .add_parameter("ranks", read(pmem_json, "physical_memory", "ranks", 1))
        .add_parameter("bankgroups", read(pmem_json, "physical_memory", "bankgroups", 8))
        .add_parameter("banks", read(pmem_json, "physical_memory", "banks", 4))
        .add_parameter("refreshes_per_period", read(pmem_json, "physical_memory", "refreshes_per_period", 8192));

    std::vector<channel_module*> dram_ul_channels;
    for (auto idx : find_upper_indices("DRAM"))
      dram_ul_channels.push_back(channels.at(idx));
    dram_builder.add_parameter("ul_channels", dram_ul_channels);

    builder_params_["DRAM"] = dram_builder;
    DRAM = module_base<memory_controller_module, environment_module>::create_instance(dram_builder, this);
  }

  // ====== Build vmem ======
  json vmem_json = config.value("virtual_memory", json::object());
  {
    if (vmem_json.contains("pte_page_size")
        && (parse_size_value(vmem_json["pte_page_size"]) < 1 || parse_size_value(vmem_json["pte_page_size"]) > std::numeric_limits<int>::max())) {
      fmt::print("[LEGACY_ENVIRONMENT] ERROR: \"pte_page_size\" in virtual_memory must be a size of at least one byte and less than 2 GiB\n");
      std::exit(-1);
    }
    // minor_fault_penalty is an absolute time in nanoseconds (vmem has no clock).
    // Convert ns -> ps (* 1000) for internal chrono representation.
    int64_t minor_fault_ns = read(vmem_json, "virtual_memory", "minor_fault_penalty", 200);

    auto vmem_builder = ModuleBuilder{"VMEM", "DEFAULT_VMEM", champsim::defaults::default_vmem()};
    vmem_builder
        .add_parameter("page_table_page_size",
                       champsim::data::bytes{vmem_json.contains("pte_page_size") ? static_cast<int>(parse_size_value(vmem_json["pte_page_size"])) : 4096})
        .add_parameter("page_table_levels", read(vmem_json, "virtual_memory", "num_levels", 5))
        .add_parameter("minor_fault_penalty", champsim::chrono::picoseconds{minor_fault_ns * 1000})
        .add_parameter("dram", DRAM);

    // CT treats boolean false as "no shuffle" and any integer (even 0) as a seed value.
    // Only disable shuffling when the JSON value is explicitly boolean false.
    bool no_shuffle = vmem_json.contains("randomization") && vmem_json["randomization"].is_boolean() && vmem_json["randomization"].get<bool>() == false;
    auto randomization_int = read(vmem_json, "virtual_memory", "randomization", 1);
    vmem_builder.add_parameter("randomization_seed",
                               no_shuffle ? std::optional<uint64_t>{} : std::optional<uint64_t>{static_cast<uint64_t>(randomization_int)});

    builder_params_["VMEM"] = vmem_builder;
    vmem = module_base<vmem_module, environment_module>::create_instance(vmem_builder, this);
  }

  // ====== Build PTWs ======
  ptws.reserve(ptw_cfgs.size());
  for (auto& pc : ptw_cfgs) {
    auto ptw_builder = ModuleBuilder{pc.name, pc.model, champsim::defaults::default_ptw()};

    std::vector<channel_module*> ptw_ul_channels;
    for (auto idx : find_upper_indices(pc.name))
      ptw_ul_channels.push_back(channels.at(idx));
    ptw_builder.add_parameter("upper_levels", ptw_ul_channels);
    ptw_builder.add_parameter("vmem", vmem);
    ptw_builder.add_parameter("lower_level", channels.at(find_ul_index(pc.lower_level, pc.name)));
    ptw_builder.add_parameter("clock_period", champsim::chrono::picoseconds{freq_to_period(pc.frequency)});

    // Forward JSON scalar overrides (mshr_size, etc.)
    add_json_params(ptw_builder, pc.config);
    json_bandwidth(ptw_builder, pc.config, "max_read", "max_tag_check");
    json_bandwidth(ptw_builder, pc.config, "max_write", "max_fill");

    // PSCL dimensions
    std::vector<std::array<uint32_t, 3>> pscl_dims{{5, static_cast<uint32_t>(read(pc, "pscl5_set", 1)), static_cast<uint32_t>(read(pc, "pscl5_way", 2))},
                                                   {4, static_cast<uint32_t>(read(pc, "pscl4_set", 1)), static_cast<uint32_t>(read(pc, "pscl4_way", 4))},
                                                   {3, static_cast<uint32_t>(read(pc, "pscl3_set", 2)), static_cast<uint32_t>(read(pc, "pscl3_way", 4))},
                                                   {2, static_cast<uint32_t>(read(pc, "pscl2_set", 4)), static_cast<uint32_t>(read(pc, "pscl2_way", 8))}};
    ptw_builder.add_parameter("pscl_dims", pscl_dims);

    builder_params_[pc.name] = ptw_builder;
    ptws.push_back(module_base<page_table_walker_module, environment_module>::create_instance(ptw_builder, this));
  }

  // ====== Build caches ======
  std::map<std::string, std::size_t> cache_index_map;
  static const std::map<std::string, std::string> cache_renames = {{"sets", "num_sets"}, {"ways", "num_ways"}};

  caches.reserve(cache_build_order.size());
  for (auto& cache_name : cache_build_order) {
    auto& cc = cache_cfgs[cache_name];

    auto cache_builder = ModuleBuilder{cc.name, cc.model, cc.defaults_builder};

    std::vector<channel_module*> cache_ul_channels;
    for (auto idx : find_upper_indices(cc.name))
      cache_ul_channels.push_back(channels.at(idx));
    cache_builder.add_parameter("upper_levels", cache_ul_channels);
    cache_builder.add_parameter("offset_bits", champsim::data::bits{cc.is_tlb ? log2_page_size : log2_block_size});

    // Module lists and nested params from JSON → structured submodules
    // Clear defaults' submodules first since we always rebuild from JSON/defaults
    {
      cache_builder.clear_submodules("prefetcher");
      auto pref_models = reading(cc.name, "prefetcher", parse_module_list, cc.config, "prefetcher", "no");
      auto pref_params = reading(cc.name, "prefetcher", parse_module_params, cc.config, "prefetcher");
      std::map<std::string, int> names_used;
      for (auto& model_name : pref_models) {
        auto sub = ModuleBuilder{submodule_name(cache_name, model_name, names_used), model_name};
        if (auto it = pref_params.find(model_name); it != pref_params.end()) {
          for (auto& [k, v] : it->second.get_parameters())
            sub.add_raw_parameter(k, v);
        }
        cache_builder.add_submodule("prefetcher", std::move(sub));
      }
    }
    {
      cache_builder.clear_submodules("replacement");
      auto repl_models = reading(cc.name, "replacement", parse_module_list, cc.config, "replacement", "lru");
      auto repl_params = reading(cc.name, "replacement", parse_module_params, cc.config, "replacement");
      std::map<std::string, int> names_used;
      for (auto& model_name : repl_models) {
        auto sub = ModuleBuilder{submodule_name(cache_name, model_name, names_used), model_name};
        if (auto it = repl_params.find(model_name); it != repl_params.end()) {
          for (auto& [k, v] : it->second.get_parameters())
            sub.add_raw_parameter(k, v);
        }
        cache_builder.add_submodule("replacement", std::move(sub));
      }
    }

    cache_builder.add_parameter("lower_level", channels.at(find_ul_index(cc.lower_level, cc.name)));
    if (!cc.lower_translate.empty())
      cache_builder.add_parameter("lower_translate", channels.at(find_ul_index(cc.lower_translate, cc.name)));
    cache_builder.add_parameter("clock_period", champsim::chrono::picoseconds{freq_to_period(cc.frequency)});

    // Latency: support "latency" (total), "hit_latency", "fill_latency" in any combination
    {
      bool has_total = cc.config.contains("latency");
      bool has_hit = cc.config.contains("hit_latency");
      bool has_fill = cc.config.contains("fill_latency");
      if (has_total) {
        auto total = read(cc, "latency", int64_t{});
        int64_t hit, fill;
        if (has_hit && has_fill) {
          hit = read(cc, "hit_latency", int64_t{});
          fill = read(cc, "fill_latency", int64_t{});
        } else if (has_hit) {
          hit = read(cc, "hit_latency", int64_t{});
          fill = total - hit;
          fmt::print(stderr, "[DEFAULT] {}: fill_latency={} (derived from latency={} - hit_latency={})\n", cc.name, std::max(fill, int64_t{1}), total, hit);
        } else if (has_fill) {
          fill = read(cc, "fill_latency", int64_t{});
          hit = total - fill;
          fmt::print(stderr, "[DEFAULT] {}: hit_latency={} (derived from latency={} - fill_latency={})\n", cc.name, std::max(hit, int64_t{1}), total, fill);
        } else {
          hit = total / 2;
          fill = total - hit;
          fmt::print(stderr, "[DEFAULT] {}: hit_latency={}, fill_latency={} (split from latency={})\n", cc.name, std::max(hit, int64_t{1}),
                     std::max(fill, int64_t{1}), total);
        }
        cache_builder.add_parameter("hit_latency", std::max(hit, int64_t{1}));
        cache_builder.add_parameter("fill_latency", std::max(fill, int64_t{1}));
      }
    }
    // Derive sets/ways from "size" if specified (e.g. "size": "2MB" or "size": 32768)
    if (cc.config.contains("size")) {
      auto total_bytes = parse_size_value(cc.config["size"]);
      unsigned offset = cc.is_tlb ? log2_page_size : log2_block_size;
      if (!cc.config.contains("sets") && !cc.config.contains("ways")) {
        // Use default ways, derive sets. Read default from the param map directly to avoid a spurious dump line.
        auto default_ways = std::any_cast<uint32_t>(cc.defaults_builder.get_parameters().at("num_ways"));
        auto derived_sets = champsim::next_pow2(static_cast<uint32_t>(total_bytes / (default_ways * (1u << offset))));
        fmt::print(stderr, "[DEFAULT] {}: num_sets={} (derived from size={}, default ways={}, offset_bits={})\n", cc.name, derived_sets, total_bytes,
                   default_ways, offset);
        cache_builder.add_parameter("num_sets", derived_sets);
      } else if (cc.config.contains("ways") && !cc.config.contains("sets")) {
        auto ways = read(cc, "ways", uint32_t{});
        auto derived_sets = champsim::next_pow2(static_cast<uint32_t>(total_bytes / (ways * (1u << offset))));
        fmt::print(stderr, "[DEFAULT] {}: num_sets={} (derived from size={}, ways={}, offset_bits={})\n", cc.name, derived_sets, total_bytes, ways, offset);
        cache_builder.add_parameter("num_sets", derived_sets);
      } else if (cc.config.contains("sets") && !cc.config.contains("ways")) {
        auto sets = read(cc, "sets", uint32_t{});
        auto derived_ways = static_cast<uint32_t>(total_bytes / (sets * (1u << offset)));
        fmt::print(stderr, "[DEFAULT] {}: num_ways={} (derived from size={}, sets={}, offset_bits={})\n", cc.name, derived_ways, total_bytes, sets, offset);
        cache_builder.add_parameter("num_ways", derived_ways);
      }
      // If both sets and ways are explicit, size is ignored (explicit values win)
    }
    // Forward all JSON scalar overrides (sets, ways, pq_size, mshr_size, hit_latency, fill_latency, bools, etc.)
    add_json_params(cache_builder, cc.config, cache_renames);
    // Bandwidth types need explicit wrapping (enum class)
    json_bandwidth(cache_builder, cc.config, "max_tag_check", "max_tag_bandwidth");
    json_bandwidth(cache_builder, cc.config, "max_fill", "max_fill_bandwidth");
    // prefetch_activate needs special parsing
    if (cc.config.contains("prefetch_activate"))
      cache_builder.add_parameter("pref_activate_mask", reading(cc.name, "prefetch_activate", parse_pref_activate, cc.config["prefetch_activate"]));

    // Apply wq_check_full_addr to cache match_offset_bits (for dump parity with CT)
    if (cc.first_level || read(cc, "wq_check_full_addr", false))
      cache_builder.add_parameter("match_offset_bits", true);

    // ====== CT-compatible derived defaults ======
    // When values aren't explicitly set in JSON, derive them from geometry
    // using the same formulas as the CT config system.
    {
      // Step 1: Scale num_sets by upper level count (if not explicit)
      auto ul_indices = find_upper_indices(cc.name);
      std::size_t num_uppers = std::max(ul_indices.size(), std::size_t{1});

      if (!cc.config.contains("sets") && !cc.config.contains("size")) {
        // Read base from the param map directly to avoid a spurious dump line.
        uint32_t base_sets = std::any_cast<uint32_t>(cc.defaults_builder.get_parameters().at("num_sets"));
        uint32_t scaled_sets = champsim::next_pow2(static_cast<uint32_t>(base_sets * num_uppers));
        if (num_uppers > 1)
          fmt::print(stderr, "[DEFAULT] {}: num_sets={} (scaled from base={} x {} upper levels)\n", cc.name, scaled_sets, base_sets, num_uppers);
        cache_builder.add_parameter("num_sets", scaled_sets);
      }

      // Resolve final geometry for subsequent derivations
      uint32_t final_sets = cache_builder.get_parameter<uint32_t>("num_sets");
      uint32_t final_ways = cache_builder.get_parameter<uint32_t>("num_ways");

      // Step 2: Derive latency from geometry if no latency keys in JSON
      if (!cc.config.contains("latency") && !cc.config.contains("hit_latency") && !cc.config.contains("fill_latency")) {
        uint64_t total = std::max(uint64_t{2}, static_cast<uint64_t>(std::llround(std::pow(static_cast<double>(final_sets) * final_ways, 0.343) * 0.416)));
        uint64_t fill = (total + 1) / 2;
        uint64_t hit = total - fill;
        fmt::print(stderr, "[DEFAULT] {}: hit_latency={}, fill_latency={} (derived from sets={}, ways={})\n", cc.name, hit, fill, final_sets, final_ways);
        cache_builder.add_parameter("hit_latency", hit);
        cache_builder.add_parameter("fill_latency", fill);
      }

      uint64_t final_fill = cache_builder.get_parameter<uint64_t>("fill_latency");

      // Step 3: Derive bandwidth from geometry if not explicit
      if (!cc.config.contains("max_tag_check")) {
        auto derived_bw = std::max(champsim::bandwidth::maximum_type{1}, champsim::bandwidth::maximum_type{final_sets >> 9});
        fmt::print(stderr, "[DEFAULT] {}: max_tag_bandwidth={} (derived from sets={})\n", cc.name, champsim::to_underlying(derived_bw), final_sets);
        cache_builder.add_parameter("max_tag_bandwidth", derived_bw);
        if (!cc.config.contains("max_fill")) {
          fmt::print(stderr, "[DEFAULT] {}: max_fill_bandwidth={} (derived from sets={})\n", cc.name, champsim::to_underlying(derived_bw), final_sets);
          cache_builder.add_parameter("max_fill_bandwidth", derived_bw);
        }
      } else if (!cc.config.contains("max_fill")) {
        // CT copies max_tag_check -> max_fill when fill is absent (cache_builder::get_fill_bandwidth uses value_or(get_tag_bandwidth))
        auto tag_bw = cache_builder.get_parameter<champsim::bandwidth::maximum_type>("max_tag_bandwidth");
        fmt::print(stderr, "[DEFAULT] {}: max_fill_bandwidth={} (copied from max_tag_check)\n", cc.name, champsim::to_underlying(tag_bw));
        cache_builder.add_parameter("max_fill_bandwidth", tag_bw);
      }

      auto final_fill_bw = cache_builder.get_parameter<champsim::bandwidth::maximum_type>("max_fill_bandwidth");

      // Step 4: Derive MSHR size from geometry if not explicit in JSON or defaults
      // CT only sets explicit mshr_size for DTLB; all other caches use the formula
      if (!cc.config.contains("mshr_size") && cc.defaults_builder.get_parameters().count("mshr_size") == 0) {
        uint32_t derived_mshr = std::max(
            1u, static_cast<uint32_t>((static_cast<uint64_t>(final_sets) * final_fill * static_cast<uint64_t>(champsim::to_underlying(final_fill_bw))) >> 4));
        fmt::print(stderr, "[DEFAULT] {}: mshr_size={} (derived from sets={}, fill_latency={}, fill_bw={})\n", cc.name, derived_mshr, final_sets, final_fill,
                   champsim::to_underlying(final_fill_bw));
        cache_builder.add_parameter("mshr_size", derived_mshr);
      }
    }

    cache_index_map[cc.name] = caches.size();
    builder_params_[cc.name] = cache_builder;
    // Submodules (prefetchers, replacement policies) self-enroll so views cover them.
    cache_builder.set_owner_of_submodules(this);
    caches.push_back(module_base<cache_module, environment_module>::create_instance(cache_builder, this));
  }

  // ====== Build cores ======
  cores.reserve(core_cfgs.size());
  for (auto& cc : core_cfgs) {
    auto core_builder = ModuleBuilder{cc.name, cc.model, champsim::defaults::default_core()};

    auto l1i_ptr = caches.at(cache_index_map[cc.l1i_name]);
    auto l1d_ptr = caches.at(cache_index_map[cc.l1d_name]);
    core_builder.add_parameter("l1i", l1i_ptr);
    core_builder.add_parameter("l1i_bandwidth", l1i_ptr->get_max_tag_bandwidth());
    core_builder.add_parameter("fetch_queues", channels.at(find_ul_index(cc.l1i_name, cc.name)));
    core_builder.add_parameter("l1d", l1d_ptr);
    core_builder.add_parameter("l1d_bandwidth", l1d_ptr->get_max_tag_bandwidth());
    core_builder.add_parameter("data_queues", channels.at(find_ul_index(cc.l1d_name, cc.name)));

    // Build branch predictor submodules
    {
      core_builder.clear_submodules("branch_predictor");
      auto bp_models = reading(cc.name, "branch_predictor", parse_module_list, cc.config, "branch_predictor", "hashed_perceptron");
      auto bp_params = reading(cc.name, "branch_predictor", parse_module_params, cc.config, "branch_predictor");
      std::map<std::string, int> names_used;
      for (auto& model : bp_models) {
        auto sub = ModuleBuilder{submodule_name(cc.name, model, names_used), model};
        if (auto it = bp_params.find(model); it != bp_params.end()) {
          for (auto& [k, v] : it->second.get_parameters())
            sub.add_raw_parameter(k, v);
        }
        core_builder.add_submodule("branch_predictor", std::move(sub));
      }
    }
    // Build BTB submodules
    {
      core_builder.clear_submodules("btb");
      auto btb_models = reading(cc.name, "btb", parse_module_list, cc.config, "btb", "basic_btb");
      auto btb_params = reading(cc.name, "btb", parse_module_params, cc.config, "btb");
      std::map<std::string, int> names_used;
      for (auto& model : btb_models) {
        auto sub = ModuleBuilder{submodule_name(cc.name, model, names_used), model};
        if (auto it = btb_params.find(model); it != btb_params.end()) {
          for (auto& [k, v] : it->second.get_parameters())
            sub.add_raw_parameter(k, v);
        }
        core_builder.add_submodule("btb", std::move(sub));
      }
    }
    // Build the instruction_producer submodule. Default INSTRUCTION_PRODUCER (CLI traces); trace-less
    // test/validation runs override via the builder param instruction_producer_model (e.g. NULL_INSTRUCTION_PRODUCER).
    auto trace_names = builder.get_parameter<std::vector<std::string>>("traces", true, std::vector<std::string>{});
    auto producer_model = builder.get_parameter<std::string>("instruction_producer_model", true, std::string{"INSTRUCTION_PRODUCER"});
    auto producer_builder = ModuleBuilder{cc.name + ".instruction_producer", producer_model};

    if (producer_model == "INSTRUCTION_PRODUCER") {
      if (static_cast<std::size_t>(cc.index) >= trace_names.size()) {
        fmt::print("[LEGACY_ENVIRONMENT] ERROR: no trace provided for cpu{}\n", cc.index);
        std::exit(-1);
      }
      producer_builder.add_parameter("trace_file", trace_names[static_cast<std::size_t>(cc.index)]);
      producer_builder.add_parameter("cloudsuite", builder.get_parameter<bool>("cloudsuite", true, false));
      producer_builder.add_parameter("repeat", builder.get_parameter<bool>("repeat", true, true));
    }
    core_builder.add_submodule("instruction_producer", std::move(producer_builder));

    core_builder.add_parameter("clock_period", champsim::chrono::picoseconds{freq_to_period(cc.frequency)});

    // Forward all JSON scalar overrides (buffer sizes, latencies, etc.)
    add_json_params(core_builder, cc.config);
    // Bandwidth types need explicit wrapping (enum class)
    for (auto& key : {"fetch_width", "decode_width", "dispatch_width", "execute_width", "lq_width", "sq_width", "retire_width"})
      json_bandwidth(core_builder, cc.config, key, key);
    json_bandwidth(core_builder, cc.config, "scheduler_size", "schedule_width");
    // DIB parameters (from separate dib_json, not core config)
    add_json_params(core_builder, dib_json,
                    {{"sets", "dib_set"},
                     {"ways", "dib_way"},
                     {"window_size", "dib_window"},
                     {"hit_buffer_size", "dib_hit_buffer_size"},
                     {"dib_hit_buffer_size", "dib_hit_buffer_size"}});
    json_bandwidth_or_wrapped(core_builder, dib_json, "inorder_width", "dib_inorder_width", "DIB");
    json_bandwidth_or_wrapped(core_builder, dib_json, "dib_inorder_width", "dib_inorder_width", "DIB");

    // Also accept DIB parameters directly in each core config when they use the "dib_" prefix.
    // These override values from the legacy "DIB" object when both are present.
    json_bandwidth_or_wrapped(core_builder, cc.config, "dib_inorder_width", "dib_inorder_width");

    builder_params_[cc.name] = core_builder;
    // Submodules (branch predictors, BTBs, instruction producers) self-enroll so views cover them.
    core_builder.set_owner_of_submodules(this);
    cores.push_back(module_base<core_module, environment_module>::create_instance(core_builder, this));
  }
  // Deadlock threshold: CT uses a hardcoded 500,000.  We scale by the ratio of
  // the slowest to fastest operable frequency so that configs with extreme
  // frequency spreads (e.g. 6 GHz CPU + 800 MHz DRAM MC) don't false-trigger.
  {
    int max_freq = 0, min_freq = std::numeric_limits<int>::max();
    for (auto& cc : core_cfgs) {
      max_freq = std::max(max_freq, cc.frequency);
      min_freq = std::min(min_freq, cc.frequency);
    }
    for (auto& [n, cc] : cache_cfgs) {
      max_freq = std::max(max_freq, cc.frequency);
      min_freq = std::min(min_freq, cc.frequency);
    }
    for (auto& pc : ptw_cfgs) {
      max_freq = std::max(max_freq, pc.frequency);
      min_freq = std::min(min_freq, pc.frequency);
    }
    int data_rate = pmem_json.value("data_rate", pmem_json.value("frequency", 3200));
    int dram_mc_freq = data_rate / 2;
    max_freq = std::max(max_freq, dram_mc_freq);
    min_freq = std::min(min_freq, dram_mc_freq);
    deadlock_cycles_ = deadlock_cycles_for(max_freq, min_freq);
  }

  // Populate generic storage from local variables
  // Order must match CT: cores → caches → PTWs → DRAM (channels/vmem are non-operable)
  for (auto* c : cores) {
    modules_by_type_["core"].push_back(c);
    module_order_.emplace_back(c->NAME, "core");
  }
  for (auto* c : caches) {
    modules_by_type_["cache"].push_back(c);
    module_order_.emplace_back(c->NAME, "cache");
  }
  for (auto* p : ptws) {
    modules_by_type_["page_table_walker"].push_back(p);
    module_order_.emplace_back(p->NAME, "page_table_walker");
  }
  modules_by_type_["memory_controller"].push_back(DRAM);
  module_order_.emplace_back("DRAM", "memory_controller");
  modules_by_type_["vmem"].push_back(vmem);
  module_order_.emplace_back("VMEM", "vmem");
  for (auto* ch : channels) {
    modules_by_type_["channel"].push_back(ch);
    module_order_.emplace_back(ch->NAME, "channel");
  }

  // Legacy env owns the classic Warmup + Simulation phases, built from -w/-i (via cli_args). Built
  // last so the controller's default "govern all" resolves against every module_lifecycle module.
  {
    auto cli_args = builder.get_parameter<json>("cli_args", true, json::object());
    auto pc_builder = ModuleBuilder{"phase_controller", "PHASE_CONTROLLER"};
    pc_builder.add_parameter("warmup_length", static_cast<uint64_t>(cli_args.value("warmup_instructions", int64_t{0})))
        .add_parameter("simulation_length", static_cast<uint64_t>(cli_args.value("simulation_instructions", int64_t{0})));
    builder_params_["phase_controller"] = pc_builder;
    auto* phase_ctrl = module_base<phase_controller, environment_module>::create_instance(pc_builder, this);
    modules_by_type_["phase_controller"].push_back(phase_ctrl);
    module_order_.emplace_back("phase_controller", "phase_controller");
  }

  // The classic environment reports progress, so it builds the heartbeat the way it builds
  // everything else. "hide_heartbeat" (what --hide-heartbeat sets) omits it.
  if (!read(config, "the root", "hide_heartbeat", false)) {
    auto hb_builder = ModuleBuilder{"heartbeat", "HEARTBEAT"};
    hb_builder.add_parameter("frequency", read(config, "the root", "heartbeat_frequency", uint64_t{10000000}));
    builder_params_["heartbeat"] = hb_builder;
    auto* heartbeat = module_base<listener, environment_module>::create_instance(hb_builder, this);
    modules_by_type_["listener"].push_back(heartbeat);
    module_order_.emplace_back("heartbeat", "listener");
  }

  validate_phase_governance();
} catch (const json::exception& e) {
  fmt::print("[LEGACY_ENVIRONMENT] ERROR: a value in the configuration is not of the type its key takes: {}\n", e.what());
  std::exit(-1);
}

// ====== Nested-instance enrollment ======

void champsim::legacy_environment::enroll_nested_instance(const std::string& interface_name, const std::string& name, std::any instance)
{
  if (interface_name.empty()) {
    return; // interface was never registered by name; nothing to file it under
  }
  if (nested_by_name_.count(name) != 0U) {
    fmt::print("[LEGACY_ENVIRONMENT] ERROR: duplicate nested module name '{}'\n", name);
    std::exit(-1);
  }
  nested_by_name_[name] = instance;
  nested_by_type_[interface_name].push_back(instance);
  nested_order_.emplace_back(name, interface_name);
}

// ====== View function ======

auto champsim::legacy_environment::view(const std::string& interface_type) const -> std::vector<std::any>
{
  if (interface_type == "operable") {
    std::vector<std::any> result;
    // Use a per-type counter to map module_order_ entries to modules_by_type_ indices
    std::map<std::string, std::size_t> type_idx;
    for (auto& [name, iface] : module_order_) {
      auto to_op = champsim::modules::interface_registry::get_to_operable(iface);
      if (!to_op)
        continue;
      auto& vec = modules_by_type_.at(iface);
      auto idx = type_idx[iface]++;
      // to_operable is a per-instance dynamic_cast: advance the per-interface index for every
      // instance (to stay aligned with modules_by_type_), but enroll only real operables.
      if (auto* op = to_op(vec.at(idx))) {
        result.push_back(op);
      }
    }
    // Nested instances follow, preserving top-level ordering.
    for (auto& [name, iface] : nested_order_) {
      auto to_op = champsim::modules::interface_registry::get_to_operable(iface);
      if (!to_op)
        continue;
      if (auto* op = to_op(nested_by_name_.at(name))) {
        result.push_back(op);
      }
    }
    return result;
  }

  if (interface_type == "module_lifecycle") {
    std::vector<std::any> result;
    // Same per-instance dynamic_cast pattern as operable above: a module_lifecycle module may live under
    // any interface, so advance the index for every instance but enroll only real module_lifecycle modules.
    std::map<std::string, std::size_t> type_idx;
    for (auto& [name, iface] : module_order_) {
      auto to_lifecycle = champsim::modules::interface_registry::get_to_module_lifecycle(iface);
      if (!to_lifecycle)
        continue;
      auto& vec = modules_by_type_.at(iface);
      auto idx = type_idx[iface]++;
      if (auto* lifecycle = to_lifecycle(vec.at(idx))) {
        result.push_back(lifecycle);
      }
    }
    for (auto& [name, iface] : nested_order_) {
      auto to_lifecycle = champsim::modules::interface_registry::get_to_module_lifecycle(iface);
      if (!to_lifecycle)
        continue;
      if (auto* lifecycle = to_lifecycle(nested_by_name_.at(name))) {
        result.push_back(lifecycle);
      }
    }
    return result;
  }

  if (interface_type == "packet_consumer") {
    std::vector<std::any> result;
    std::map<std::string, std::size_t> type_idx;
    for (auto& [name, iface] : module_order_) {
      auto to_consumer = champsim::modules::interface_registry::get_to_packet_consumer(iface);
      if (!to_consumer)
        continue;
      auto& vec = modules_by_type_.at(iface);
      auto idx = type_idx[iface]++;
      // Same per-instance dynamic_cast pattern as operable above: advance the index for every
      // instance, enroll only real packet_consumers (else nulls leak into the view and get dereferenced).
      if (auto* consumer = to_consumer(vec.at(idx))) {
        result.push_back(static_cast<champsim::modules::packet_consumer*>(consumer));
      }
    }
    // Nested instances follow, preserving top-level ordering.
    for (auto& [name, iface] : nested_order_) {
      auto to_consumer = champsim::modules::interface_registry::get_to_packet_consumer(iface);
      if (!to_consumer)
        continue;
      if (auto* consumer = to_consumer(nested_by_name_.at(name))) {
        result.push_back(static_cast<champsim::modules::packet_consumer*>(consumer));
      }
    }
    return result;
  }

  if (interface_type == "packet_producer") {
    // Mirrors the packet_consumer aggregate above: per-instance dynamic_cast, null-filtered, top-level then nested.
    std::vector<std::any> result;
    std::map<std::string, std::size_t> type_idx;
    for (auto& [name, iface] : module_order_) {
      auto to_producer = champsim::modules::interface_registry::get_to_packet_producer(iface);
      if (!to_producer)
        continue;
      auto& vec = modules_by_type_.at(iface);
      auto idx = type_idx[iface]++;
      if (auto* producer = to_producer(vec.at(idx))) {
        result.push_back(static_cast<champsim::modules::packet_producer*>(producer));
      }
    }
    for (auto& [name, iface] : nested_order_) {
      auto to_producer = champsim::modules::interface_registry::get_to_packet_producer(iface);
      if (!to_producer)
        continue;
      if (auto* producer = to_producer(nested_by_name_.at(name))) {
        result.push_back(static_cast<champsim::modules::packet_producer*>(producer));
      }
    }
    return result;
  }

  std::vector<std::any> result;
  if (auto it = modules_by_type_.find(interface_type); it != modules_by_type_.end()) {
    result = it->second;
  }
  if (auto it = nested_by_type_.find(interface_type); it != nested_by_type_.end()) {
    result.insert(result.end(), it->second.begin(), it->second.end());
  }
  return result;
}
