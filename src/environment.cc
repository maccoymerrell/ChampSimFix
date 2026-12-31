/*
 * Explicit environment: builds the module hierarchy from hierarchical JSON; "@name"
 * refs resolve in declaration order. Fully generic — no interface/model names hardcoded.
 */

#include "environment.h"

#include <algorithm>
#include <cmath>
#include <functional>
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

// The value of a $-variable: what the command line gave, else the root key of that name, else the
// entry of that name in the root "globals". A root value may itself be a variable.
json variable_value(const std::string& vn, const json& root, const json& cli_args, const std::string& where, int depth)
{
  if (cli_args.contains(vn)) {
    return cli_args[vn];
  }
  const auto is_value = [](const json& candidate) { return !candidate.is_structured() && !candidate.is_null(); };
  const json* fallback = nullptr;
  if (auto it = root.find(vn); it != root.end() && is_value(*it)) {
    fallback = &*it;
  } else if (auto globals = root.find("globals"); globals != root.end() && globals->is_object() && globals->contains(vn) && is_value((*globals)[vn])) {
    fallback = &(*globals)[vn];
  }
  constexpr int max_depth = 16;
  if (fallback != nullptr && depth < max_depth) {
    if (fallback->is_string() && is_var(fallback->get<std::string>())) {
      return variable_value(var_name(fallback->get<std::string>()), root, cli_args, where, depth + 1);
    }
    return *fallback;
  }
  if (fallback != nullptr) {
    fmt::print("[ENVIRONMENT] ERROR: $-variable '{}' (used at {}) is defined in terms of itself\n", vn, where);
  } else if (vn.size() > 5 && vn.compare(0, 5, "trace") == 0 && std::all_of(std::next(std::begin(vn), 5), std::end(vn), ::isdigit)) {
    fmt::print("[ENVIRONMENT] ERROR: the configuration reads ${0} (used at {1}), but fewer than {2} traces were given on the command line\n", vn, where,
               std::stoul(vn.substr(5)) + 1);
  } else {
    fmt::print("[ENVIRONMENT] ERROR: $-variable '{0}' (used at {1}) was not given: pass --{0} or define a root-level \"{0}\" key\n", vn, where);
  }
  std::exit(-1);
}

// Replace every "$name" string in the configuration with its value, wherever it appears.
void substitute_variables(json& node, const json& root, const json& cli_args, const std::string& where)
{
  if (node.is_string() && is_var(node.get<std::string>())) {
    node = variable_value(var_name(node.get<std::string>()), root, cli_args, where, 0);
  } else if (node.is_object()) {
    const auto name = node.contains("name") && node["name"].is_string() ? node["name"].get<std::string>() : std::string{};
    for (auto& [key, val] : node.items()) {
      substitute_variables(val, root, cli_args, name.empty() ? where + "/" + key : fmt::format("'{}' {}", name, key));
    }
  } else if (node.is_array()) {
    for (std::size_t i = 0; i < node.size(); ++i) {
      substitute_variables(node[i], root, cli_args, fmt::format("{}[{}]", where, i));
    }
  }
}

// Add one JSON parameter. Env handles only structural cases (null skip, @-ref);
// everything else flows through type_registry::try_convert, so new types are registry-only.
void add_param(ModuleBuilder& builder, const std::string& key, const json& val, const std::string& mod_name,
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
    std::vector<std::string> ref_ifaces;
    for (auto& elem : val) {
      auto rn = *try_parse_ref(elem.get<std::string>());
      auto mit = modules_by_name.find(rn);
      if (mit == modules_by_name.end()) {
        fmt::print("[ENVIRONMENT] ERROR: @-reference '{}' not found (in array param '{}' of '{}')\n", rn, key, mod_name);
        std::exit(-1);
      }
      refs.push_back(mit->second);
      ref_ifaces.push_back(module_interfaces.at(rn));
    }
    bool homogeneous = true;
    for (const auto& iface : ref_ifaces) {
      homogeneous = homogeneous && (iface == ref_ifaces.front());
    }
    if (homogeneous) {
      builder.add_raw_parameter(key, interface_registry::make_vector(ref_ifaces.front(), refs));
      return;
    }
    // Members of different interfaces are legal only when they share the module_lifecycle interface
    // (module_lifecycle-havers, e.g. a phase controller's governed set): resolve the array under it.
    std::vector<champsim::module_lifecycle*> module_lifecycles;
    for (std::size_t i = 0; i < refs.size(); ++i) {
      auto to_module_lifecycle = interface_registry::get_to_module_lifecycle(ref_ifaces[i]);
      auto* lifecycle = to_module_lifecycle ? to_module_lifecycle(refs[i]) : nullptr;
      if (lifecycle == nullptr) {
        fmt::print("[ENVIRONMENT] ERROR: mixed-interface @-reference array '{}' of '{}' has a member that is not a module_lifecycle\n", key, mod_name);
        std::exit(-1);
      }
      module_lifecycles.push_back(lifecycle);
    }
    builder.add_raw_parameter(key, std::any{module_lifecycles});
    return;
  }

  // Everything else: typed objects via named-type registrations, bare scalars/arrays via kind defaults.
  std::any converted;
  if (champsim::type_registry::try_convert(val, converted)) {
    builder.add_raw_parameter(key, std::move(converted));
  }
}

// Populate a ModuleBuilder from a JSON node (full type support + recursive children).
void populate_builder(const json& node, ModuleBuilder& builder, const std::map<std::string, std::any>& modules_by_name,
                      const std::map<std::string, std::string>& module_interfaces, std::vector<ModuleBuilder::scope_frame_type> frames)
{
  const std::string& name = builder.get_name();

  // A "globals" object opens a lexical scope inherited by this module and everything
  // beneath it (shadowable by more local defs); ordinary params stay module-local.
  if (auto it = node.find("globals"); it != node.end() && it->is_object()) {
    ModuleBuilder frame_builder{name + ".globals", "<scope>"};
    for (auto& [key, val] : it->items()) {
      add_param(frame_builder, key, val, name, modules_by_name, module_interfaces);
    }
    frames.insert(std::begin(frames), std::make_shared<const std::map<std::string, std::any>>(frame_builder.get_parameters()));
  }
  builder.inherit_scope(frames);

  // Process all JSON parameters (skip reserved keys)
  for (auto& [key, val] : node.items()) {
    if (key == "name" || key == "module" || key == "model" || key == "children" || key == "_comment" || key == "globals")
      continue;
    add_param(builder, key, val, name, modules_by_name, module_interfaces);
  }

  // Recursively handle nested children as submodules
  if (node.contains("children")) {
    for (auto& sub : node["children"]) {
      if (!sub.contains("name") || !sub.contains("module") || !sub.contains("model")) {
        fmt::print("[ENVIRONMENT] ERROR: submodule of '{}' missing 'name', 'module', or 'model'\n", name);
        std::exit(-1);
      }
      std::string sub_iface = sub["module"].get<std::string>();
      std::string sub_name = sub["name"].get<std::string>();
      std::string sub_model = sub["model"].get<std::string>();

      ModuleBuilder child_builder{sub_name, sub_model};
      populate_builder(sub, child_builder, modules_by_name, module_interfaces, frames);
      builder.add_submodule(sub_iface, std::move(child_builder));
    }
  }
}

} // anonymous namespace

static environment_module::register_module<champsim::environment> explicit_env_register("ENVIRONMENT");

champsim::environment::environment(ModuleBuilder builder)
{
  builder_params_[(builder.get_name().empty() ? "ENVIRONMENT" : builder.get_name())] = builder;
  json config = builder.get_parameter<json>("config_json");
  auto cli_args = builder.get_parameter<json>("cli_args", true, json::object());
  {
    const json as_written = config;
    substitute_variables(config, as_written, cli_args, "the root");
  }

  block_size_ = config.value("block_size", 64u);
  page_size_ = config.value("page_size", 4096u);

  if (!config.contains("children")) {
    fmt::print("[ENVIRONMENT] ERROR: config must contain a 'children' array\n");
    std::exit(-1);
  }

  auto& children = config["children"];

  // Pre-construction: count consumers/producers to publish as globals before any module
  // builds — per-consumer tables (ship/drrip) size off num_consumers, so it must be exact
  // (same space assign_identities enumerates). Consumer-ness is a per-(module,model) trait;
  // configs may override via a root "num_consumers" key.
  std::size_t num_consumers = 0;
  std::size_t num_producers = 0;
  std::size_t num_producer_groups = 0;
  std::set<std::string> producer_group_labels_seen;
  std::function<void(const json&)> count_identities = [&](const json& node) {
    const auto module_key = node.value("module", "");
    const auto model_key = node.value("model", "");
    if (modules::interface_registry::model_is_producer(module_key, model_key)) {
      ++num_producers;
      // Labeled producers share one id per distinct "producer_group" label; unlabeled get their own.
      const auto label = node.value("producer_group", "");
      if (label.empty() || producer_group_labels_seen.insert(label).second) {
        ++num_producer_groups;
      }
    }
    if (modules::interface_registry::model_is_consumer(module_key, model_key)) {
      ++num_consumers;
    }
    if (node.contains("children")) {
      for (const auto& sub : node["children"]) {
        count_identities(sub);
      }
    }
  };
  for (const auto& child : children) {
    count_identities(child);
  }
  num_consumers = config.value("num_consumers", num_consumers);
  num_producer_groups = config.value("num_producer_groups", num_producer_groups);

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
      add_param(root_scope, key, val, "<root>", modules_by_name_, module_interfaces_);
    }
    if (auto it = config.find("globals"); it != config.end() && it->is_object()) {
      for (auto& [key, val] : it->items()) {
        add_param(root_scope, key, val, "<root>", modules_by_name_, module_interfaces_);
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
    g.add_parameter("num_consumers", num_consumers);
    g.add_parameter("num_producers", num_producers);
    g.add_parameter("num_producer_groups", num_producer_groups);
  }
  // Sync cached address extents with the new globals so the hot path avoids a per-slice lookup.
  champsim::refresh_address_extents();

  for (auto& child : children) {
    if (!child.contains("name") || !child.contains("module") || !child.contains("model")) {
      fmt::print("[ENVIRONMENT] ERROR: each child must have 'name', 'module', and 'model'\n");
      std::exit(-1);
    }

    std::string name = child["name"].get<std::string>();
    std::string iface = child["module"].get<std::string>();
    std::string model = child["model"].get<std::string>();

    if (modules_by_name_.count(name) != 0U) {
      fmt::print("[ENVIRONMENT] ERROR: duplicate module name '{}'\n", name);
      std::exit(-1);
    }

    auto mod_builder = ModuleBuilder{name, model};

    populate_builder(child, mod_builder, modules_by_name_, module_interfaces_, {});

    // Submodule builders self-enroll (enroll_nested_instance) so nested modules join the
    // views; top-level module registered below, preserving declaration order.
    mod_builder.set_owner_of_submodules(this);

    std::any typed_ptr = interface_registry::create(iface, mod_builder, static_cast<environment_module*>(this));
    if (auto unbuilt = mod_builder.unrequested_submodules(); !unbuilt.empty()) {
      fmt::print("[ENVIRONMENT] ERROR: children declared under an interface their parent does not build ({})\n", fmt::join(unbuilt, "; "));
      std::exit(-1);
    }
    modules_by_name_[name] = typed_ptr;
    module_interfaces_[name] = iface;
    builder_params_[name] = mod_builder;

    modules_by_type_[iface].push_back(typed_ptr);
    module_order_.emplace_back(name, iface);
  }

  // Deadlock threshold from parameter types: sum of all picosecond latencies / min
  // (the time quantum) = worst-case cycles, floored at 500.
  {
    using ps_rep = champsim::chrono::picoseconds::rep;
    ps_rep min_ps = std::numeric_limits<ps_rep>::max();
    ps_rep sum_ps = 0;
    for (auto& [name, bp] : builder_params_) {
      for (auto& [key, val] : bp.get_parameters()) {
        if (auto* p = std::any_cast<champsim::chrono::picoseconds>(&val)) {
          if (p->count() > 0) {
            min_ps = std::min(min_ps, p->count());
            sum_ps += p->count();
          }
        }
      }
    }
    if (min_ps < std::numeric_limits<ps_rep>::max() && min_ps > 0)
      deadlock_cycles_ = static_cast<int>(std::max((sum_ps / min_ps) * 3, ps_rep{500}));
  }

  validate_phase_governance();
}

// ====== Nested-instance enrollment ======

void champsim::environment::enroll_nested_instance(const std::string& interface_name, const std::string& name, std::any instance)
{
  if (interface_name.empty()) {
    return; // interface was never registered by name; nothing to file it under
  }
  if (modules_by_name_.count(name) != 0U) {
    fmt::print("[ENVIRONMENT] ERROR: duplicate module name '{}' (nested instance collides with an existing module)\n", name);
    std::exit(-1);
  }
  modules_by_name_[name] = instance;
  module_interfaces_[name] = interface_name;
  nested_by_type_[interface_name].push_back(instance);
  nested_order_.emplace_back(name, interface_name);
}

// ====== Generic view function ======

auto champsim::environment::view(const std::string& interface_type) const -> std::vector<std::any>
{
  // Aggregate view: converter-filtered walk of top-level modules (declaration order),
  // then nested instances (creation order).
  auto collect_aggregate = [this](auto&& get_converter) {
    std::vector<std::any> result;
    for (const auto* order : {&module_order_, &nested_order_}) {
      for (auto& [name, iface] : *order) {
        auto converter = get_converter(iface);
        if (converter) {
          auto& typed_ptr = modules_by_name_.at(name);
          // Per-instance dynamic_casts: nullptr for models not inheriting the mixin
          // (e.g. default channel), so only genuine matches enroll.
          if (auto* match = converter(typed_ptr)) {
            result.push_back(match);
          }
        }
      }
    }
    return result;
  };

  if (interface_type == "operable") {
    return collect_aggregate([](const std::string& iface) { return interface_registry::get_to_operable(iface); });
  }

  if (interface_type == "module_lifecycle") {
    return collect_aggregate([](const std::string& iface) { return interface_registry::get_to_module_lifecycle(iface); });
  }

  if (interface_type == "packet_consumer") {
    return collect_aggregate([](const std::string& iface) { return interface_registry::get_to_packet_consumer(iface); });
  }

  if (interface_type == "packet_producer") {
    return collect_aggregate([](const std::string& iface) { return interface_registry::get_to_packet_producer(iface); });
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
