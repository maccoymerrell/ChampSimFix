/*
 * Built-in JSON type-key converters (e.g. {"frequency": "4G"} -> typed std::any).
 * Modules add more via static champsim::type_registry::register_type_helper objects.
 */

#include "type_registry.h"

#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <limits>
#include <optional>
#include <stdexcept>
#include <string>
#include <type_traits>
#include <typeindex>
#include <utility>
#include <vector>
#include <fmt/chrono.h>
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

// Look up a suffix multiplier (empty suffix → 1). An unknown suffix cannot be read.
long long lookup_multiplier(const std::string& suffix, std::initializer_list<std::pair<const char*, long long>> table, const std::string& s)
{
  if (suffix.empty())
    return 1LL;
  for (const auto& [suf, mult] : table)
    if (suffix == suf)
      return mult;
  throw std::invalid_argument(fmt::format("unknown suffix '{}' in '{}'", suffix, s));
}

// Sizes and times are signed 64-bit counts. A typed value must stay below 2^62 of its base unit,
// which leaves a factor of two between it and the largest count.
constexpr int max_value_bits = 62;
const double max_value = std::ldexp(1.0, max_value_bits);

// ====== Individual type parsers ======

// The text of a typed value. A bare number is its own text, so {"bits": 6} reads as {"bits": "6"}.
std::string text_of(const json& val) { return val.is_number() ? val.dump() : val.get<std::string>(); }

// "frequency": "4G"  →  champsim::chrono::picoseconds (period)
std::any parse_frequency(const json& val)
{
  auto s = text_of(val);
  auto [value, suffix] = parse_number_and_suffix(s);
  auto multiplier = static_cast<double>(lookup_multiplier(suffix, {{"K", 1000LL}, {"M", 1000000LL}, {"G", 1000000000LL}, {"T", 1000000000000LL}}, s));
  if (!(value > 0))
    throw std::invalid_argument("a frequency must be positive");
  const auto period = std::round(1e12 / (value * multiplier));
  if (period < 1)
    throw std::invalid_argument("its period is shorter than a picosecond");
  if (period >= max_value)
    throw std::invalid_argument(fmt::format("its period is 2^{} picoseconds or longer", max_value_bits));
  return champsim::chrono::picoseconds{static_cast<int64_t>(period)};
}

// "time": "200n"  →  champsim::chrono::{pico,nano,micro,milli,}seconds
std::any parse_time(const json& val)
{
  auto s = text_of(val);
  auto [value, suffix] = parse_number_and_suffix(s);
  auto picoseconds_per_unit = lookup_multiplier(suffix, {{"p", 1LL}, {"n", 1000LL}, {"u", 1000000LL}, {"m", 1000000000LL}, {"s", 1000000000000LL}}, s);
  if (value < 0 || value * static_cast<double>(picoseconds_per_unit) >= max_value)
    throw std::invalid_argument(fmt::format("a time cannot be negative or 2^{} picoseconds and above", max_value_bits));
  // A whole number keeps its own unit. A fraction of a unit ("0.25n") is kept in picoseconds,
  // scaled before it is rounded, so it is not rounded away.
  if (const auto whole = static_cast<int64_t>(value); static_cast<double>(whole) == value) {
    if (suffix == "n")
      return champsim::chrono::nanoseconds{whole};
    if (suffix == "u")
      return champsim::chrono::microseconds{whole};
    if (suffix == "m")
      return champsim::chrono::milliseconds{whole};
    if (suffix == "s")
      return champsim::chrono::seconds{whole};
    return champsim::chrono::picoseconds{whole};
  }
  return champsim::chrono::picoseconds{static_cast<int64_t>(std::round(value * static_cast<double>(picoseconds_per_unit)))};
}

// A time or size held in one unit can be read in any other, rounded to the nearest whole of the unit it is
// read in: {"time": "1500p"} reads as 1500 picoseconds or 2 nanoseconds, {"bytes": "1536"} as 2 kibibytes.
template <typename To, typename Rep, typename Period>
To rounded_to(const std::chrono::duration<Rep, Period>& from)
{
  if (const auto to = std::chrono::duration_cast<To>(from); to == from)
    return to; // a whole number of the requested unit, kept exact
  return To{std::llround(std::chrono::duration<double, typename To::period>(from).count())};
}

template <typename To, typename Rep, typename Unit>
To rounded_to(const champsim::data::size<Rep, Unit>& from)
{
  if (const To to{from}; to == from)
    return to; // a whole number of the requested unit, kept exact
  using per_unit = std::ratio_divide<Unit, typename To::unit>;
  return To{std::llround(static_cast<double>(from.count()) * per_unit::num / per_unit::den)};
}

template <typename... Units>
bool register_unit_conversions()
{
  auto into = [](auto to) {
    auto from = [](auto from_unit) {
      champsim::modules::ModuleBuilder::any_converters()[std::type_index{typeid(decltype(to))}].push_back(
          [](const std::any& stored, std::string& note) -> std::any {
            const auto* held = std::any_cast<decltype(from_unit)>(&stored);
            if (held == nullptr)
              return {};
            const auto read = rounded_to<decltype(to)>(*held);
            if (!(read == *held))
              note = fmt::format("{} is read as {}, the nearest whole of the unit the module reads", *held, read);
            return read;
          });
    };
    (from(Units{}), ...);
  };
  (into(Units{}), ...);
  return true;
}
const bool reg_time_conversions = register_unit_conversions<champsim::chrono::picoseconds, champsim::chrono::nanoseconds, champsim::chrono::microseconds,
                                                            champsim::chrono::milliseconds, champsim::chrono::seconds>();
const bool reg_size_conversions = register_unit_conversions<champsim::data::bytes, champsim::data::kibibytes, champsim::data::mebibytes,
                                                            champsim::data::gibibytes, champsim::data::tebibytes>();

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
  if (value < 0 || value * static_cast<double>(mult) >= max_value)
    throw std::invalid_argument(fmt::format("a size in bytes cannot be negative or 2^{} and above", max_value_bits));
  // Scale, then round: "1.5Ki" is 1536 bytes.
  return champsim::data::bytes{static_cast<long long>(std::round(value * static_cast<double>(mult)))};
}

// "bits": "64"  →  champsim::data::bits
std::any parse_bits(const json& val)
{
  auto s = text_of(val);
  auto [value, suffix] = parse_number_and_suffix(s);
  auto mult = static_cast<double>(lookup_multiplier(suffix, {{"K", 1000LL}, {"M", 1000000LL}, {"G", 1000000000LL}}, s));
  if (value < 0 || value * mult >= max_value)
    throw std::invalid_argument(fmt::format("a number of bits cannot be negative or 2^{} and above", max_value_bits));
  return champsim::data::bits{static_cast<unsigned long long>(std::round(value * mult))};
}

// "bandwidth": 2  →  champsim::bandwidth::maximum_type
std::any parse_bandwidth(const json& val)
{
  if (!champsim::type_registry::is_count(val) || val.get<uint64_t>() > static_cast<uint64_t>(std::numeric_limits<long long>::max()))
    throw std::invalid_argument("a bandwidth is a whole number that is not negative and is less than 2^63");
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
