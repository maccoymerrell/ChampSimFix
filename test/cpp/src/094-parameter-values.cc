#include <any>
#include <catch.hpp>
#include <chrono>
#include <limits>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <vector>
#include <nlohmann/json.hpp>

#include "access_type.h"
#include "bandwidth.h"
#include "chrono.h"
#include "modules.h"
#include "type_registry.h"
#include "util/type_traits.h"
#include "util/units.h"

using json = nlohmann::json;
using Catch::Matchers::ContainsSubstring;
using champsim::modules::ModuleBuilder;

namespace
{
// A typed value as the type registry reads it
template <typename T>
T typed_094(const json& written)
{
  std::any converted;
  REQUIRE(champsim::type_registry::convert(written, converted));
  return std::any_cast<T>(converted);
}

std::any converted_094(const json& written)
{
  std::any converted;
  champsim::type_registry::convert(written, converted);
  return converted;
}

// A time as a module reading picoseconds gets it, whatever unit it is held in
long long picoseconds_094(const json& written)
{
  return ModuleBuilder{"t094_time", "none"}.add_raw_parameter("time", converted_094(written)).get_parameter<champsim::chrono::picoseconds>("time").to<long>();
}
} // namespace

TEST_CASE("numeric_any_fits tells whether a held number can be represented by the type a module reads")
{
  using champsim::numeric_any_fits;

  SECTION("a number in range fits")
  {
    CHECK(numeric_any_fits<uint8_t>(std::any{int64_t{255}}));
    CHECK(numeric_any_fits<unsigned>(std::any{int64_t{0}}));
    CHECK(numeric_any_fits<int>(std::any{uint64_t{2147483647}}));
    CHECK(numeric_any_fits<uint64_t>(std::any{std::numeric_limits<uint64_t>::max()}));
    CHECK(numeric_any_fits<int64_t>(std::any{std::numeric_limits<int64_t>::lowest()}));
    CHECK(numeric_any_fits<double>(std::any{int64_t{-5}}));
  }

  SECTION("a negative number does not fit an unsigned type")
  {
    CHECK_FALSE(numeric_any_fits<unsigned>(std::any{int64_t{-1}}));
    CHECK_FALSE(numeric_any_fits<std::size_t>(std::any{-1}));
  }

  SECTION("a number too large for the type does not fit")
  {
    CHECK_FALSE(numeric_any_fits<uint8_t>(std::any{int64_t{256}}));
    CHECK_FALSE(numeric_any_fits<int>(std::any{uint64_t{2147483648}}));
    CHECK_FALSE(numeric_any_fits<int64_t>(std::any{std::numeric_limits<uint64_t>::max()}));
    CHECK_FALSE(numeric_any_fits<uint32_t>(std::any{1e30}));
  }

  SECTION("a fraction fits a floating-point type only")
  {
    CHECK_FALSE(numeric_any_fits<int>(std::any{1.5}));
    CHECK(numeric_any_fits<int>(std::any{2.0}));
    CHECK(numeric_any_fits<double>(std::any{1.5}));
  }

  SECTION("what is not a number is not judged")
  {
    CHECK(numeric_any_fits<int>(std::any{std::string{"text"}}));
    CHECK(numeric_any_fits<int>(std::any{true}));
    CHECK(numeric_any_fits<bool>(std::any{int64_t{7}}));
    CHECK(numeric_any_fits<std::string>(std::any{int64_t{-1}}));
  }
}

TEST_CASE("is_count accepts a whole number that is not negative, however it is written")
{
  using champsim::type_registry;

  CHECK(type_registry::is_count(json(0)));
  CHECK(type_registry::is_count(json(64)));
  CHECK(type_registry::is_count(json(64.0)));
  CHECK(type_registry::is_count(json::parse("6.4e1")));
  CHECK(type_registry::is_count(json::parse("18446744073709551615")));

  CHECK_FALSE(type_registry::is_count(json(-1)));
  CHECK_FALSE(type_registry::is_count(json(-1.0)));
  CHECK_FALSE(type_registry::is_count(json(1.5)));
  CHECK_FALSE(type_registry::is_count(json::parse("2e19"))); // 2^64 and above
  CHECK_FALSE(type_registry::is_count(json("64")));
  CHECK_FALSE(type_registry::is_count(json(true)));
  CHECK_FALSE(type_registry::is_count(json(nullptr)));
  CHECK_FALSE(type_registry::is_count(json::array({1})));
}

TEST_CASE("A typed time is read into picoseconds from any unit")
{
  SECTION("a whole number of each unit")
  {
    CHECK(picoseconds_094({{"time", "7"}}) == 7);
    CHECK(picoseconds_094({{"time", "7p"}}) == 7);
    CHECK(picoseconds_094({{"time", "200n"}}) == 200'000);
    CHECK(picoseconds_094({{"time", "3u"}}) == 3'000'000);
    CHECK(picoseconds_094({{"time", "64m"}}) == 64'000'000'000);
    CHECK(picoseconds_094({{"time", "2s"}}) == 2'000'000'000'000);
  }

  SECTION("a fraction of each unit is kept")
  {
    CHECK(picoseconds_094({{"time", "0.25n"}}) == 250);
    CHECK(picoseconds_094({{"time", "1.5u"}}) == 1'500'000);
    CHECK(picoseconds_094({{"time", "0.5m"}}) == 500'000'000);
    CHECK(picoseconds_094({{"time", "0.001s"}}) == 1'000'000'000);
    CHECK(typed_094<champsim::chrono::picoseconds>({{"time", "0.4p"}}).to<double>() == 0.4);
    CHECK(typed_094<champsim::chrono::nanoseconds>({{"time", "0.0004n"}}).to<double>() == 0.0004);
  }

  SECTION("a bare number is a number of picoseconds")
  {
    CHECK(picoseconds_094({{"time", 5}}) == 5);
    CHECK(picoseconds_094({{"time", 0}}) == 0);
  }

  SECTION("a large whole number is scaled exactly") { CHECK(picoseconds_094({{"time", "123456789012n"}}) == 123'456'789'012'000); }

  SECTION("a time that cannot be read is rejected")
  {
    CHECK_THROWS_WITH(converted_094({{"time", "-1n"}}), ContainsSubstring("negative"));
    CHECK_THROWS_WITH(converted_094({{"time", "1e30s"}}), ContainsSubstring("seconds and above"));
    CHECK_THROWS_WITH(converted_094({{"time", "5000s"}}), ContainsSubstring("seconds and above"));
    CHECK_THROWS_WITH(converted_094({{"time", "5x"}}), ContainsSubstring("unknown suffix 'x'"));
    CHECK_THROWS_WITH(converted_094({{"time", "soon"}}), ContainsSubstring("does not start with a number"));
    CHECK_THROWS_WITH(converted_094({{"time", "nan"}}), ContainsSubstring("not a finite number"));
    CHECK_THROWS(converted_094({{"time", true}}));
    CHECK_THROWS(converted_094({{"time", json::array({1})}}));
  }
}

TEST_CASE("A typed frequency is read as its period")
{
  CHECK(picoseconds_094({{"frequency", "4G"}}) == 250);
  CHECK(picoseconds_094({{"frequency", "2.5G"}}) == 400);
  CHECK(picoseconds_094({{"frequency", "1600M"}}) == 625);
  CHECK(picoseconds_094({{"frequency", "1K"}}) == 1'000'000'000);
  CHECK(picoseconds_094({{"frequency", "1T"}}) == 1);
  CHECK(typed_094<champsim::chrono::picoseconds>({{"frequency", "3G"}}).to<double>() == 333.333);
  CHECK(picoseconds_094({{"frequency", 1}}) == 1'000'000'000'000);

  CHECK_THROWS_WITH(converted_094({{"frequency", "0"}}), ContainsSubstring("must be positive"));
  CHECK_THROWS_WITH(converted_094({{"frequency", "-4G"}}), ContainsSubstring("must be positive"));
  CHECK_THROWS_WITH(converted_094({{"frequency", "100000T"}}), ContainsSubstring("shorter than the finest unit of time"));
  CHECK_THROWS_WITH(converted_094({{"frequency", "1e-10"}}), ContainsSubstring("seconds or longer"));
  CHECK_THROWS_WITH(converted_094({{"frequency", "4Q"}}), ContainsSubstring("unknown suffix 'Q'"));
}

TEST_CASE("A typed size is read into bytes or bits")
{
  SECTION("bytes, with binary and decimal units, scaled before rounding")
  {
    CHECK(typed_094<champsim::data::bytes>({{"bytes", "64"}}).to<long long>() == 64);
    CHECK(typed_094<champsim::data::bytes>({{"bytes", 64}}).to<long long>() == 64);
    CHECK(typed_094<champsim::data::bytes>({{"bytes", "2Mi"}}).to<long long>() == 2 * 1024 * 1024);
    CHECK(typed_094<champsim::data::bytes>({{"bytes", "1.5Ki"}}).to<long long>() == 1536);
    CHECK(typed_094<champsim::data::bytes>({{"bytes", "0.5Gi"}}).to<long long>() == 512 * 1024 * 1024);
    CHECK(typed_094<champsim::data::bytes>({{"bytes", "1Ti"}}).to<long long>() == 1099511627776LL);
    CHECK(typed_094<champsim::data::bytes>({{"bytes", "3K"}}).to<long long>() == 3000);
    CHECK(typed_094<champsim::data::bytes>({{"bytes", "1.5M"}}).to<long long>() == 1'500'000);
    CHECK(typed_094<champsim::data::bytes>({{"bytes", "2G"}}).to<long long>() == 2'000'000'000);
    CHECK(typed_094<champsim::data::bytes>({{"bytes", "1T"}}).to<long long>() == 1'000'000'000'000);
  }

  SECTION("bits")
  {
    CHECK(champsim::to_underlying(typed_094<champsim::data::bits>({{"bits", "6"}})) == 6);
    CHECK(champsim::to_underlying(typed_094<champsim::data::bits>({{"bits", 12}})) == 12);
    CHECK(champsim::to_underlying(typed_094<champsim::data::bits>({{"bits", "2K"}})) == 2000);
  }

  SECTION("a size that cannot be read is rejected")
  {
    CHECK_THROWS_WITH(converted_094({{"bytes", "-1"}}), ContainsSubstring("negative"));
    CHECK_THROWS_WITH(converted_094({{"bytes", "1e30"}}), ContainsSubstring("2^62"));
    CHECK_THROWS_WITH(converted_094({{"bytes", "8Ei"}}), ContainsSubstring("unknown suffix 'Ei'"));
    CHECK_THROWS_WITH(converted_094({{"bits", "-6"}}), ContainsSubstring("negative"));
    CHECK_THROWS_WITH(converted_094({{"bits", "6Ki"}}), ContainsSubstring("unknown suffix 'Ki'"));
  }
}

TEST_CASE("The other typed values are read, and reject what they cannot hold")
{
  SECTION("a bandwidth")
  {
    CHECK(champsim::to_underlying(typed_094<champsim::bandwidth::maximum_type>({{"bandwidth", 2}})) == 2);
    CHECK(champsim::to_underlying(typed_094<champsim::bandwidth::maximum_type>({{"bandwidth", 4.0}})) == 4);
    CHECK_THROWS(converted_094({{"bandwidth", -1}}));
    CHECK_THROWS(converted_094({{"bandwidth", 1.5}}));
    CHECK_THROWS(converted_094({{"bandwidth", "2"}}));
    // Below 2^64, but more than a bandwidth holds
    CHECK_THROWS_WITH(converted_094(json::parse(R"({"bandwidth": 18446744073709551615})")), ContainsSubstring("less than 2^63"));
    CHECK_THROWS_WITH(converted_094(json::parse(R"({"bandwidth": 9223372036854775808})")), ContainsSubstring("less than 2^63"));
    CHECK(champsim::to_underlying(typed_094<champsim::bandwidth::maximum_type>(json::parse(R"({"bandwidth": 9223372036854775807})")))
          == std::numeric_limits<long long>::max());
  }

  SECTION("an optional count")
  {
    CHECK_FALSE(typed_094<std::optional<uint64_t>>({{"optional_uint64", nullptr}}).has_value());
    CHECK(typed_094<std::optional<uint64_t>>({{"optional_uint64", 42}}) == std::optional<uint64_t>{42});
    CHECK_THROWS(converted_094({{"optional_uint64", -1}}));
  }

  SECTION("a list of access types")
  {
    CHECK(typed_094<std::vector<access_type>>({{"access_types", json::array({"LOAD", "PREFETCH"})}})
          == std::vector<access_type>{access_type::LOAD, access_type::PREFETCH});
    CHECK_THROWS_WITH(converted_094({{"access_types", json::array({"LOAD", "NOPE"})}}), ContainsSubstring("'NOPE' is not an access type"));
    CHECK_THROWS(converted_094({{"access_types", "LOAD"}}));
  }

  SECTION("a plain scalar keeps its kind")
  {
    CHECK(typed_094<int64_t>(json(-3)) == -3);
    CHECK(typed_094<uint64_t>(json(3u)) == 3);
    CHECK(typed_094<double>(json(1.5)) == 1.5);
    CHECK(typed_094<bool>(json(true)));
    CHECK(typed_094<std::string>(json("text")) == "text");
  }
}

TEST_CASE("A time can be read in any unit without loss")
{
  ModuleBuilder builder{"t094_times", "none"};
  builder.add_raw_parameter("one_nanosecond", converted_094({{"time", "1n"}}));
  builder.add_raw_parameter("thousand_picoseconds", converted_094({{"time", "1000p"}}));
  builder.add_raw_parameter("refresh_in_milliseconds", converted_094({{"time", "64m"}}));
  builder.add_raw_parameter("refresh_in_microseconds", converted_094({{"time", "64000u"}}));
  builder.add_raw_parameter("refresh_in_seconds", converted_094({{"time", "0.064s"}}));
  builder.add_parameter("stored_in_nanoseconds", champsim::chrono::nanoseconds{3});

  CHECK(builder.get_parameter<champsim::chrono::picoseconds>("one_nanosecond") == builder.get_parameter<champsim::chrono::picoseconds>("thousand_picoseconds"));
  CHECK(builder.get_parameter<champsim::chrono::nanoseconds>("one_nanosecond").to<int>() == 1);
  CHECK(builder.get_parameter<champsim::chrono::nanoseconds>("thousand_picoseconds").to<int>() == 1);
  CHECK(builder.get_parameter<champsim::chrono::microseconds>("refresh_in_milliseconds").to<int>() == 64000);
  CHECK(builder.get_parameter<champsim::chrono::microseconds>("refresh_in_microseconds").to<int>() == 64000);
  CHECK(builder.get_parameter<champsim::chrono::microseconds>("refresh_in_seconds").to<int>() == 64000);
  CHECK(builder.get_parameter<champsim::chrono::picoseconds>("stored_in_nanoseconds").to<int>() == 3000);

  builder.add_raw_parameter("fraction_of_a_nanosecond", converted_094({{"time", "200.5n"}}));
  CHECK(std::any_cast<champsim::chrono::nanoseconds>(converted_094({{"time", "200.5n"}})).to<double>() == 200.5);
  CHECK(builder.get_parameter<champsim::chrono::picoseconds>("fraction_of_a_nanosecond").to<int>() == 200500);
  CHECK(builder.get_parameter<champsim::chrono::nanoseconds>("fraction_of_a_nanosecond").to<int>() == 200);
  CHECK(builder.get_parameter<champsim::chrono::microseconds>("fraction_of_a_nanosecond").to<double>() == 0.2005);
  CHECK(builder.get_parameter<champsim::chrono::microseconds>("fraction_of_a_nanosecond") == champsim::chrono::picoseconds{200500});
}

TEST_CASE("A size can be read in any unit without loss")
{
  ModuleBuilder builder{"t094_sizes", "none"};
  builder.add_raw_parameter("in_bytes", converted_094({{"bytes", "1536"}}));
  builder.add_parameter("in_kibibytes", champsim::data::kibibytes{2});

  CHECK(builder.get_parameter<champsim::data::bytes>("in_bytes").to<int>() == 1536);
  CHECK(builder.get_parameter<champsim::data::kibibytes>("in_bytes").to<int>() == 1);
  CHECK(builder.get_parameter<champsim::data::kibibytes>("in_bytes").to<double>() == 1.5);
  CHECK(builder.get_parameter<champsim::data::mebibytes>("in_bytes") == champsim::data::bytes{1536});
  CHECK(builder.get_parameter<champsim::data::bytes>("in_kibibytes").to<int>() == 2048);
}

TEST_CASE("A value given through a variable is read as the type the module asks for")
{
  ModuleBuilder builder{"t094_variables", "none"};
  builder.add_raw_parameter("label", ModuleBuilder::variable_value{std::any{int64_t{7}}, "7"});
  builder.add_raw_parameter("flag", ModuleBuilder::variable_value{std::any{true}, "true"});
  builder.add_raw_parameter("ratio", ModuleBuilder::variable_value{std::any{2.5}, "2.5"});

  CHECK(builder.get_parameter<std::string>("label") == "7");
  CHECK(builder.get_parameter<int>("label") == 7);
  CHECK(builder.get_parameter<std::size_t>("label") == 7);
  CHECK(builder.get_parameter<std::string>("flag") == "true");
  CHECK(builder.get_parameter<bool>("flag"));
  CHECK(builder.get_parameter<double>("ratio") == 2.5);
  CHECK(builder.get_parameter<std::string>("ratio") == "2.5");
}

TEST_CASE("A builder knows which of its submodules nothing asked for")
{
  ModuleBuilder builder{"t094_parent", "none"};
  builder.add_submodule("prefetcher", ModuleBuilder{"t094_pf", "none"});
  builder.add_submodule("indexer", ModuleBuilder{"t094_idx", "none"});

  SECTION("before anything is asked for, all of them")
  {
    CHECK(builder.unrequested_submodules() == std::vector<std::string>{"t094_parent: indexer", "t094_parent: prefetcher"});
  }

  SECTION("an interface asked for through a copy of the builder is no longer among them")
  {
    const ModuleBuilder given_to_module = builder;
    CHECK(given_to_module.get_submodules("prefetcher").size() == 1);
    CHECK(builder.unrequested_submodules() == std::vector<std::string>{"t094_parent: indexer"});
  }

  SECTION("a module that reads all of its submodules has asked for every interface")
  {
    const ModuleBuilder given_to_module = builder;
    CHECK(given_to_module.get_all_submodules().size() == 2);
    CHECK(builder.unrequested_submodules().empty());
  }

  SECTION("a nested builder's submodules are reported under its name")
  {
    ModuleBuilder child{"t094_child", "none"};
    child.add_submodule("replacement", ModuleBuilder{"t094_repl", "none"});
    builder.add_submodule("cache", child);
    const ModuleBuilder given_to_module = builder;
    given_to_module.get_all_submodules();
    CHECK(builder.unrequested_submodules() == std::vector<std::string>{"t094_child: replacement"});
  }

  SECTION("a builder without submodules has none to report, and can be asked for some")
  {
    const ModuleBuilder bare{"t094_bare", "none"};
    CHECK(bare.get_submodules("prefetcher", true).empty());
    CHECK(bare.get_all_submodules().empty());
    CHECK(bare.unrequested_submodules().empty());
  }

  SECTION("submodules that come with a builder's defaults are tracked like its own")
  {
    ModuleBuilder derived{"t094_derived", "none", builder};
    const ModuleBuilder given_to_module = derived;
    given_to_module.get_submodules("indexer");
    CHECK(derived.unrequested_submodules() == std::vector<std::string>{"t094_derived: prefetcher"});
    CHECK(builder.unrequested_submodules().size() == 2);
  }
}

TEST_CASE("The deadlock threshold is 500000 cycles for each whole multiple between the fastest and the slowest clock")
{
  using champsim::modules::environment_module;

  CHECK(environment_module::deadlock_cycles_for(4000, 4000) == 500000);
  CHECK(environment_module::deadlock_cycles_for(4000, 1600) == 1000000);
  CHECK(environment_module::deadlock_cycles_for(3999, 2000) == 500000);
  CHECK(environment_module::deadlock_cycles_for(6000, 800) == 3500000);
  CHECK(environment_module::deadlock_cycles_for(625, 250) == 1000000);

  SECTION("it is never less than for equal clocks")
  {
    CHECK(environment_module::deadlock_cycles_for(1, 4000) == 500000);
    CHECK(environment_module::deadlock_cycles_for(0, 4000) == 500000);
  }

  SECTION("a slowest clock of nothing counts as one")
  {
    CHECK(environment_module::deadlock_cycles_for(3, 0) == 1500000);
    CHECK(environment_module::deadlock_cycles_for(3, -5) == 1500000);
  }

  SECTION("it stops at the largest count of cycles")
  {
    CHECK(environment_module::deadlock_cycles_for(4294, 1) == 2147000000);
    CHECK(environment_module::deadlock_cycles_for(4295, 1) == std::numeric_limits<int>::max());
    CHECK(environment_module::deadlock_cycles_for(std::numeric_limits<int64_t>::max(), 1) == std::numeric_limits<int>::max());
  }
}

TEST_CASE("A scope frame pushed onto a builder is read after its own parameters and before the frames it encloses")
{
  const auto frame = [](std::map<std::string, std::any> values) {
    return std::make_shared<const std::map<std::string, std::any>>(std::move(values));
  };
  ModuleBuilder builder{"t094_scoped", "none"};
  builder.add_parameter("own", 1);
  builder.push_scope_frame(frame({{"own", std::any{2}}, {"outer", std::any{2}}, {"shadowed", std::any{2}}}));
  builder.push_scope_frame(frame({{"shadowed", std::any{3}}}));

  CHECK(builder.scope_frames().size() == 2);
  CHECK(builder.get_parameter<int>("own") == 1);
  CHECK(builder.get_parameter<int>("outer") == 2);
  CHECK(builder.get_parameter<int>("shadowed") == 3);
}

TEST_CASE("A registry can be asked whether it knows a model or a type key")
{
  CHECK(champsim::modules::prefetcher::has_model("next_line"));
  CHECK_FALSE(champsim::modules::prefetcher::has_model("t094_no_such_model"));
  CHECK(champsim::type_registry::has_type("frequency"));
  CHECK_FALSE(champsim::type_registry::has_type("t094_no_such_type"));
}
