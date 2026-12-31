/*
 * Built-in JSON type-key converters (e.g. {"frequency": "4G"} -> typed std::any).
 * Modules add more via static champsim::type_registry::register_type_helper objects.
 */

#include "type_registry.h"

#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <optional>
#include <stdexcept>
#include <string>
#include <type_traits>
#include <typeindex>
#include <utility>
#include <vector>
#include <fmt/core.h>

#include "access_type.h"
#include "bandwidth.h"
#include "chrono.h"
#include "modules.h"
#include "util/units.h"

using json = nlohmann::json;

namespace
{

// ====== Shared parsing helpers ======

std::pair<double, std::string> parse_number_and_suffix(const std::string& s)
{
  std::size_t pos = 0;
  double value = 0;
  try {
    value = std::stod(s, &pos);
  } catch (const std::exception&) {
    throw std::invalid_argument(fmt::format("'{}' does not start with a number", s));
  }
  if (!std::isfinite(value))
    throw std::invalid_argument(fmt::format("'{}' is not a finite number", s));
  return {value, s.substr(pos)};
}

// Look up a suffix multiplier (empty suffix → 1); error-exit on an unknown suffix.
long long lookup_multiplier(const std::string& suffix, std::initializer_list<std::pair<const char*, long long>> table, const std::string& s)
{
  if (suffix.empty())
    return 1LL;
  for (const auto& [suf, mult] : table)
    if (suffix == suf)
      return mult;
  fmt::print("[TYPE_REGISTRY] ERROR: unknown suffix '{}' in '{}'\n", suffix, s);
  std::exit(-1);
}

// ====== Individual type parsers ======

// "frequency": "4G"  →  champsim::chrono::picoseconds (period)
// The text of a typed value. A bare number is its own text, so {"bits": 6} reads as {"bits": "6"}.
std::string text_of(const json& val) { return val.is_number() ? val.dump() : val.get<std::string>(); }

std::any parse_frequency(const json& val)
{
  auto s = text_of(val);
  auto [value, suffix] = parse_number_and_suffix(s);
  auto multiplier = static_cast<double>(lookup_multiplier(suffix, {{"K", 1000LL}, {"M", 1000000LL}, {"G", 1000000000LL}, {"T", 1000000000000LL}}, s));
  if (!(value > 0)) {
    fmt::print("[TYPE_REGISTRY] ERROR: a frequency must be positive, got '{}'\n", s);
    std::exit(-1);
  }
  auto ps = static_cast<int64_t>(std::round(1e12 / (value * multiplier)));
  if (ps <= 0)
    throw std::invalid_argument("its period is shorter than a picosecond");
  return champsim::chrono::picoseconds{ps};
}

// "time": "200n"  →  champsim::chrono::{pico,nano,micro,milli,}seconds
std::any parse_time(const json& val)
{
  auto s = text_of(val);
  auto [value, suffix] = parse_number_and_suffix(s);
  if (value < 0)
    throw std::invalid_argument("a time cannot be negative");
  auto int_val = static_cast<int64_t>(std::round(value));
  // A whole number keeps its own unit. A fraction of a unit ("0.25n") is kept in picoseconds,
  // scaled before it is rounded, so it is not rounded away.
  const bool whole = (static_cast<double>(int_val) == value);
  auto in_picoseconds = [value](double picoseconds_per_unit) {
    return champsim::chrono::picoseconds{static_cast<int64_t>(std::round(value * picoseconds_per_unit))};
  };
  if (suffix.empty() || suffix == "p")
    return champsim::chrono::picoseconds{int_val};
  else if (suffix == "n")
    return whole ? std::any{champsim::chrono::nanoseconds{int_val}} : std::any{in_picoseconds(1e3)};
  else if (suffix == "u")
    return whole ? std::any{champsim::chrono::microseconds{int_val}} : std::any{in_picoseconds(1e6)};
  else if (suffix == "m")
    return whole ? std::any{champsim::chrono::milliseconds{int_val}} : std::any{in_picoseconds(1e9)};
  else if (suffix == "s")
    return whole ? std::any{champsim::chrono::seconds{int_val}} : std::any{in_picoseconds(1e12)};
  fmt::print("[TYPE_REGISTRY] ERROR: unknown time suffix '{}' in '{}'\n", suffix, s);
  std::exit(-1);
}

// A time written in one unit can be read in another when it is a whole number of that unit:
// {"time": "1n"} is the same parameter value as {"time": "1000p"}.
template <typename To, typename From>
void register_duration_conversion()
{
  champsim::modules::ModuleBuilder::any_converters()[std::type_index{typeid(To)}].push_back([](const std::any& stored) -> std::any {
    const auto* from = std::any_cast<From>(&stored);
    if (from == nullptr)
      return {};
    const auto to = std::chrono::duration_cast<To>(*from);
    if (std::chrono::duration_cast<From>(to) != *from)
      return {}; // not a whole number of the requested unit
    return to;
  });
}

template <typename... Units>
struct duration_conversions {
  duration_conversions()
  {
    auto from_each = [](auto to_tag) {
      (register_from<typename decltype(to_tag)::type, Units>(), ...);
    };
    (from_each(tag<Units>{}), ...);
  }

private:
  template <typename U>
  struct tag {
    using type = U;
  };
  template <typename To, typename From>
  static void register_from()
  {
    if constexpr (!std::is_same_v<To, From>)
      register_duration_conversion<To, From>();
  }
};
const duration_conversions<champsim::chrono::picoseconds, champsim::chrono::nanoseconds, champsim::chrono::microseconds, champsim::chrono::milliseconds,
                           champsim::chrono::seconds>
    reg_duration_conversions;

// A whole number can be read as a string, so a label (a producer group, say) may be a number.
const bool reg_string_from_integer = [] {
  champsim::modules::ModuleBuilder::any_converters()[std::type_index{typeid(std::string)}].push_back([](const std::any& stored) -> std::any {
    long long number{};
    if (stored.type() == typeid(bool) || stored.type() == typeid(float) || stored.type() == typeid(double) || !champsim::numeric_any_cast(stored, number))
      return {};
    return std::to_string(number);
  });
  return true;
}();

// "bytes": "2Mi"  →  champsim::data::bytes (always stored as bytes base unit)
std::any parse_bytes(const json& val)
{
  auto s = text_of(val);
  auto [value, suffix] = parse_number_and_suffix(s);
  auto mult = lookup_multiplier(suffix,
                                {{"Ki", 1024LL},
                                 {"Mi", 1048576LL},
                                 {"Gi", 1073741824LL},
                                 {"Ti", 1099511627776LL},
                                 {"K", 1000LL},
                                 {"M", 1000000LL},
                                 {"G", 1000000000LL},
                                 {"T", 1000000000000LL}},
                                s);
  if (value < 0 || value * static_cast<double>(mult) >= std::ldexp(1.0, 62))
    throw std::invalid_argument("a size in bytes cannot be negative or 2^62 and above");
  // Scale, then round: "1.5Ki" is 1536 bytes.
  return champsim::data::bytes{static_cast<long long>(std::round(value * static_cast<double>(mult)))};
}

// "bits": "64"  →  champsim::data::bits
std::any parse_bits(const json& val)
{
  auto s = text_of(val);
  auto [value, suffix] = parse_number_and_suffix(s);
  auto mult = static_cast<double>(lookup_multiplier(suffix, {{"K", 1000LL}, {"M", 1000000LL}, {"G", 1000000000LL}}, s));
  if (value < 0 || value * mult >= std::ldexp(1.0, 62))
    throw std::invalid_argument("a number of bits cannot be negative or 2^62 and above");
  return champsim::data::bits{static_cast<unsigned long long>(std::round(value * mult))};
}

// "bandwidth": 2  →  champsim::bandwidth::maximum_type
std::any parse_bandwidth(const json& val)
{
  if (!champsim::type_registry::is_count(val))
    throw std::invalid_argument("a bandwidth is a whole number that is not negative");
  return champsim::bandwidth::maximum_type{val.get<long long>()};
}

// "optional_uint64": 42 | null  →  std::optional<uint64_t>
std::any parse_optional_uint64(const json& val)
{
  if (val.is_null())
    return std::optional<uint64_t>{};
  if (!champsim::type_registry::is_count(val))
    throw std::invalid_argument("expected null or a whole number that is not negative");
  return std::optional<uint64_t>{val.get<uint64_t>()};
}

// "null": "channel"  →  typed null pointer via interface_registry
std::any parse_null_pointer(const json& val) { return champsim::modules::interface_registry::make_null_pointer(val.get<std::string>()); }

// "access_types": ["LOAD", "PREFETCH"]  →  std::vector<access_type>
std::any parse_access_types(const json& val)
{
  std::vector<access_type> result;
  if (!val.is_array())
    throw std::invalid_argument("expected a list of access type names");
  for (auto& elem : val) {
    auto at = access_type_from_string(elem.get<std::string>());
    if (at == access_type::NUM_TYPES)
      throw std::invalid_argument(fmt::format("'{}' is not an access type", elem.get<std::string>()));
    result.push_back(at);
  }
  return result;
}

} // anonymous namespace

// ====== Static registrations ======
// These run before main(), guaranteeing availability when any environment parses its config.

static champsim::type_registry::register_type_helper reg_frequency("frequency", parse_frequency);
static champsim::type_registry::register_type_helper reg_time("time", parse_time);
static champsim::type_registry::register_type_helper reg_bytes("bytes", parse_bytes);
static champsim::type_registry::register_type_helper reg_bits("bits", parse_bits);
static champsim::type_registry::register_type_helper reg_bandwidth("bandwidth", parse_bandwidth);
static champsim::type_registry::register_type_helper reg_optional_uint64("optional_uint64", parse_optional_uint64);
static champsim::type_registry::register_type_helper reg_null("null", parse_null_pointer);
static champsim::type_registry::register_type_helper reg_access_types("access_types", parse_access_types);

// ====== Default kind converters ======
// Cover plain scalars/arrays; modules can override any via register_kind.

namespace
{
// "true" / "false"  →  bool
std::any kind_bool(const json& v) { return v.get<bool>(); }
// 42                →  int64_t (signed)
std::any kind_integer(const json& v) { return v.get<int64_t>(); }
// 42                →  uint64_t (unsigned-tagged)
std::any kind_unsigned(const json& v) { return v.get<uint64_t>(); }
// 1.5               →  double
std::any kind_float(const json& v) { return v.get<double>(); }
// "foo"             →  std::string
std::any kind_string(const json& v) { return v.get<std::string>(); }
// {anything}        →  raw nlohmann::json (caller may further process)
std::any kind_object_passthrough(const json& v) { return v; }

// Arrays: try common shapes, else fall back to raw json for the caller.
std::any kind_array(const json& v)
{
  if (!v.empty() && v[0].is_string()) {
    std::vector<std::string> sv;
    for (auto& e : v)
      sv.push_back(e.get<std::string>());
    return sv;
  }
  if (!v.empty() && v[0].is_array()) {
    std::vector<std::array<uint32_t, 3>> dims;
    for (std::size_t i = 0; i < v.size(); i++) {
      std::array<uint32_t, 3> entry{};
      for (std::size_t j = 0; j < v[i].size() && j < 3; j++)
        entry[j] = static_cast<uint32_t>(v[i][j].get<int64_t>());
      dims.push_back(entry);
    }
    return dims;
  }
  // Pass-through for anything else
  return v;
}
} // namespace

static champsim::type_registry::register_kind_helper reg_bool(champsim::type_registry::kind::boolean, kind_bool);
static champsim::type_registry::register_kind_helper reg_int(champsim::type_registry::kind::integer, kind_integer);
static champsim::type_registry::register_kind_helper reg_uint(champsim::type_registry::kind::unsigned_integer, kind_unsigned);
static champsim::type_registry::register_kind_helper reg_float(champsim::type_registry::kind::floating_point, kind_float);
static champsim::type_registry::register_kind_helper reg_string(champsim::type_registry::kind::string, kind_string);
static champsim::type_registry::register_kind_helper reg_array(champsim::type_registry::kind::array, kind_array);
static champsim::type_registry::register_kind_helper reg_object(champsim::type_registry::kind::object, kind_object_passthrough);
