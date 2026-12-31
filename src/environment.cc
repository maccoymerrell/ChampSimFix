/*
 * Explicit environment implementation for ChampSim.
 * Reads a hierarchical JSON configuration where each module explicitly specifies
 * its name, interface type ("module"), and model ("model"). References to other
 * modules use "@name" syntax and are resolved in declaration order.
 *
 * This implementation is fully generic: no interface types or module names are
 * hardcoded. Any registered interface and model will work without alteration.
 */

#include "environment.h"

#include <algorithm>
#include <cmath>
#include <limits>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <vector>
#include <fmt/core.h>
#include <nlohmann/json.hpp>

#include "champsim.h"
#include "chrono.h"
#include "type_registry.h"
#include "util/bits.h"

using json = nlohmann::json;
using namespace champsim::modules;

namespace
{

// Try to parse an @-reference string, returning the referenced name if valid.
std::optional<std::string> try_parse_ref(const std::string& s)
{
  if (!s.empty() && s[0] == '@')
    return s.substr(1);
  return std::nullopt;
}

// Check if a string is a $-variable (CLI arg reference)
bool is_var(const std::string& s) { return !s.empty() && s[0] == '$'; }
std::string var_name(const std::string& s) { return s.substr(1); }

// Check if a JSON array is entirely @-references
bool is_ref_array(const json& arr)
{
  if (!arr.is_array() || arr.empty())
    return false;
  for (auto& elem : arr) {
    if (!elem.is_string() || !try_parse_ref(elem.get<std::string>()))
      return false;
  }
  return true;
}

// The value of a $-variable, which only the command line gives.
json variable_value(const std::string& vn, const json& cli_args, const std::string& where)
{
  if (auto it = cli_args.find(vn); it != cli_args.end()) {
    return *it;
  }
  fmt::print("[ENVIRONMENT] ERROR: $-variable '{0}' (used at {1}) was not given: pass --{0}\n", vn, where);
  std::exit(-1);
}

// Replace every "$name" string in the configuration with its value, wherever it appears.
void substitute_variables(json& node, const json& cli_args, const std::string& where)
{
  if (node.is_string() && is_var(node.get<std::string>())) {
    node = variable_value(var_name(node.get<std::string>()), cli_args, where);
  } else if (node.is_object()) {
    const auto name = node.contains("name") && node["name"].is_string() ? node["name"].get<std::string>() : std::string{};
    for (auto& [key, val] : node.items()) {
      if (key != "_comment" && key != "_description") {
        substitute_variables(val, cli_args, name.empty() ? where + "/" + key : fmt::format("'{}' {}", name, key));
      }
    }
  } else if (node.is_array()) {
    for (std::size_t i = 0; i < node.size(); ++i) {
      substitute_variables(node[i], cli_args, fmt::format("{}[{}]", where, i));
    }
  }
}

[[noreturn]] void malformed(const std::string& where, const std::string& problem)
{
  fmt::print("[ENVIRONMENT] ERROR: {}: {}\n", where, problem);
  std::exit(-1);
}

// A module declaration has a name, an interface and a model, all strings, and may list children.
// Every name in the configuration is used once.
void check_module_declarations(const json& children, const std::string& where, std::set<std::string>& names)
{
  if (!children.is_array()) {
    malformed(where, "\"children\" must be a list of module declarations");
  }
  for (std::size_t i = 0; i < children.size(); ++i) {
    const auto& node = children[i];
    auto here = fmt::format("{} children[{}]", where, i);
    if (!node.is_object()) {
      malformed(here, "a module declaration must be an object");
    }
    for (const auto* key : {"name", "module", "model"}) {
      if (!node.contains(key) || !node[key].is_string() || node[key].get<std::string>().empty()) {
        malformed(here, fmt::format("a module declaration needs \"{}\", a non-empty string", key));
      }
    }
    here = fmt::format("'{}'", node["name"].get<std::string>());
    if (!names.insert(node["name"].get<std::string>()).second) {
      malformed(here, "this name is used by more than one module");
    }
    if (node.contains("globals") && !node["globals"].is_object()) {
      malformed(here, "\"globals\" must be an object");
    }
    if (node.contains("children")) {
      check_module_declarations(node["children"], here, names);
    }
  }
}

// The root keys the environment reads itself.
void check_root(const json& config)
{
  const auto is_power_of_two = [](const json& value) {
    return champsim::type_registry::is_count(value) && champsim::is_power_of_2(value.get<uint64_t>());
  };
  const std::string where{"the root"};
  if (!config.contains("children")) {
    malformed(where, "the configuration must contain a \"children\" list");
  }
  if (config.contains("block_size") && (!is_power_of_two(config["block_size"]) || config["block_size"].get<uint64_t>() < 2)) {
    malformed(where, "\"block_size\" must be a power of two, in bytes");
  }
  if (config.contains("page_size") && (!is_power_of_two(config["page_size"]) || config["page_size"].get<uint64_t>() <= config.value("block_size", uint64_t{64})
                                       || config["page_size"].get<uint64_t>() > std::numeric_limits<unsigned>::max())) {
    malformed(where, "\"page_size\" must be a power of two, in bytes, larger than a block and below 4 GiB");
  }
  if (config.contains("globals") && !config["globals"].is_object()) {
    malformed(where, "\"globals\" must be an object");
  }
  std::set<std::string> names;
  check_module_declarations(config["children"], where, names);
}

// Add one JSON parameter. Env handles only structural cases (null skip, @-ref);
// everything else flows through type_registry::try_convert, so new types are registry-only.
// `written` is the parameter as the configuration wrote it, before its variables were replaced.
void add_param(ModuleBuilder& builder, const std::string& key, const json& val, const json& written, const std::string& mod_name,
               const std::map<std::string, std::any>& modules_by_name, const std::map<std::string, std::string>& module_interfaces)
{
  if (val.is_null()) {
    return;
  }
  if (auto ref = val.is_string() ? try_parse_ref(val.get<std::string>()) : std::nullopt) {
    const auto& rn = *ref;
    auto mit = modules_by_name.find(rn);
    if (mit == modules_by_name.end()) {
      fmt::print("[ENVIRONMENT] ERROR: @-reference '{}' not found (used in '{}' param '{}')\n", rn, mod_name, key);
      std::exit(-1);
    }
    builder.add_raw_parameter(key, mit->second);
    return;
  }
  if (val.is_array() && is_ref_array(val)) {
    std::vector<std::any> refs;
    std::string ref_iface;
    for (auto& elem : val) {
      auto rn = *try_parse_ref(elem.get<std::string>());
      auto mit = modules_by_name.find(rn);
      if (mit == modules_by_name.end()) {
        fmt::print("[ENVIRONMENT] ERROR: @-reference '{}' not found (in array param '{}' of '{}')\n", rn, key, mod_name);
        std::exit(-1);
      }
      std::string curr_iface = module_interfaces.at(rn);
      if (ref_iface.empty()) {
        ref_iface = curr_iface;
      } else if (curr_iface != ref_iface) {
        fmt::print("[ENVIRONMENT] ERROR: mixed interface types in array '{}' of '{}': expected '{}', got '{}' for '{}'\n", key, mod_name, ref_iface, curr_iface,
                   rn);
        std::exit(-1);
      }
      refs.push_back(mit->second);
    }
    builder.add_raw_parameter(key, interface_registry::make_vector(ref_iface, refs));
    return;
  }

  // Everything else: typed objects via named-type registrations, bare scalars/arrays via kind defaults.
  std::any converted;
  if (champsim::type_registry::try_convert(val, converted, fmt::format("'{}' {}", mod_name, key))) {
    // A number or boolean that a variable supplied has no type until a module reads it.
    if (written.is_string() && is_var(written.get<std::string>()) && !val.is_string()) {
      converted = ModuleBuilder::variable_value{converted, val.dump()};
    }
    builder.add_raw_parameter(key, std::move(converted));
    if (val.is_object() && val.contains("null")) {
      builder.mark_configured_null(key);
    }
  }
}

// Populate a ModuleBuilder with parameters from a JSON node, with full type
// support (typed objects, @-references, arrays, scalars) and recursive children.
// This handles arbitrary nesting depth for submodules.
void populate_builder(const json& node, const json& written, ModuleBuilder& builder, const std::map<std::string, std::any>& modules_by_name,
                      const std::map<std::string, std::string>& module_interfaces, std::vector<ModuleBuilder::scope_frame_type> frames)
{
  const std::string& name = builder.get_name();

  // A "globals" object opens a lexical scope inherited by this module and everything
  // beneath it (shadowable by more local defs); ordinary params stay module-local.
  if (auto it = node.find("globals"); it != node.end() && it->is_object()) {
    ModuleBuilder frame_builder{name + ".globals", "<scope>"};
    for (auto& [key, val] : it->items()) {
      add_param(frame_builder, key, val, written.at("globals").at(key), name, modules_by_name, module_interfaces);
    }
    frames.insert(std::begin(frames), std::make_shared<const std::map<std::string, std::any>>(frame_builder.get_parameters()));
  }
  builder.inherit_scope(frames);

  // Process all JSON parameters (skip reserved keys)
  for (auto& [key, val] : node.items()) {
    if (key == "name" || key == "module" || key == "model" || key == "children" || key == "_comment" || key == "globals")
      continue;
    add_param(builder, key, val, written.at(key), name, modules_by_name, module_interfaces);
  }

  // Recursively handle nested children as submodules
  if (node.contains("children")) {
    for (std::size_t i = 0; i < node["children"].size(); ++i) {
      const auto& sub = node["children"][i];
      std::string sub_iface = sub["module"].get<std::string>();
      std::string sub_name = sub["name"].get<std::string>();
      std::string sub_model = sub["model"].get<std::string>();

      ModuleBuilder child_builder{sub_name, sub_model};
      populate_builder(sub, written.at("children").at(i), child_builder, modules_by_name, module_interfaces, frames);
      builder.add_submodule(sub_iface, std::move(child_builder));
    }
  }
}

} // anonymous namespace

// Register as "ENVIRONMENT"
static environment_module::register_module<champsim::environment> explicit_env_register("ENVIRONMENT");

champsim::environment::environment(ModuleBuilder builder)
{
  builder_params_[(builder.get_name().empty() ? "ENVIRONMENT" : builder.get_name())] = builder;
  json config = builder.get_parameter<json>("config_json");
  auto cli_args = builder.get_parameter<json>("cli_args", true, json::object());
  const json as_written = config;
  substitute_variables(config, cli_args, "the root");
  check_root(config);

  block_size_ = config.value("block_size", 64u);
  page_size_ = config.value("page_size", 4096u);

  auto& children = config["children"];

  // Publish system-wide globals before construction: every non-reserved top-level scalar
  // (and a root "globals" object) becomes a global visible via get_parameter fall-through.
  {
    auto& g = ModuleBuilder::globals();

    static const std::set<std::string> reserved{"children",    "name",      "module", "model",      "_comment", "_description",
                                                "environment", "num_cores", "phases", "cycle_skip", "globals"};
    ModuleBuilder root_scope{"<root>", "<scope>"};
    for (auto& [key, val] : config.items()) {
      if (reserved.count(key) != 0 || val.is_structured() || val.is_null()) {
        continue;
      }
      add_param(root_scope, key, val, as_written.at(key), "<root>", modules_by_name_, module_interfaces_);
    }
    if (auto it = config.find("globals"); it != config.end() && it->is_object()) {
      for (auto& [key, val] : it->items()) {
        add_param(root_scope, key, val, as_written.at("globals").at(key), "<root>", modules_by_name_, module_interfaces_);
      }
    }
    for (const auto& [key, val] : root_scope.get_parameters()) {
      g.add_raw_parameter(key, val);
    }

    // Canonical system-wide values (derived where not configured)
    g.add_parameter("block_size", block_size_);
    g.add_parameter("page_size", page_size_);
    g.add_parameter("log2_block_size", static_cast<unsigned>(champsim::lg2(block_size_)));
    g.add_parameter("log2_page_size", static_cast<unsigned>(champsim::lg2(page_size_)));
  }
  // Sync cached address extents with the new globals so the hot path avoids a per-slice lookup.
  champsim::refresh_address_extents();

  for (std::size_t i = 0; i < children.size(); ++i) {
    auto& child = children[i];
    std::string name = child["name"].get<std::string>();
    std::string iface = child["module"].get<std::string>();
    std::string model = child["model"].get<std::string>();

    auto mod_builder = ModuleBuilder{name, model};

    populate_builder(child, as_written.at("children").at(i), mod_builder, modules_by_name_, module_interfaces_, {});

    // Create the module via the interface registry
    std::any typed_ptr = interface_registry::create(iface, mod_builder, static_cast<environment_module*>(this));
    if (auto unbuilt = mod_builder.unrequested_submodules(); !unbuilt.empty()) {
      fmt::print("[ENVIRONMENT] ERROR: children declared under an interface their parent does not build ({})\n", fmt::join(unbuilt, "; "));
      std::exit(-1);
    }
    modules_by_name_[name] = typed_ptr;
    module_interfaces_[name] = iface;
    builder_params_[name] = mod_builder;

    // Store in the type-indexed collection
    modules_by_type_[iface].push_back(typed_ptr);
    module_order_.emplace_back(name, iface);
  }

  // Count cores for num_cpus
  auto it = modules_by_type_.find("core");
  if (it != modules_by_type_.end()) {
    num_cpus_ = it->second.size();
  }

  // Deadlock threshold, from the periods of the slowest and the fastest clock.
  {
    using ps_rep = champsim::chrono::picoseconds::rep;
    ps_rep min_ps = std::numeric_limits<ps_rep>::max();
    ps_rep max_ps = 0;
    for (const champsim::operable& op : typed_view<champsim::operable>("operable")) {
      min_ps = std::min(min_ps, op.clock_period.to<ps_rep>());
      max_ps = std::max(max_ps, op.clock_period.to<ps_rep>());
    }
    if (max_ps > 0) {
      deadlock_cycles_ = deadlock_cycles_for(max_ps, min_ps);
    }
  }
}

// ====== Generic view function ======

auto champsim::environment::view(const std::string& interface_type) const -> std::vector<std::any>
{
  if (interface_type == "operable") {
    // Aggregate all operable modules in declaration order
    std::vector<std::any> result;
    for (auto& [name, iface] : module_order_) {
      auto to_op = interface_registry::get_to_operable(iface);
      if (to_op) {
        auto& typed_ptr = modules_by_name_.at(name);
        result.push_back(static_cast<champsim::operable*>(to_op(typed_ptr)));
      }
    }
    return result;
  }

  auto it = modules_by_type_.find(interface_type);
  if (it == modules_by_type_.end())
    return {};
  return it->second;
}
