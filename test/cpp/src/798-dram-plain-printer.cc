#include <catch.hpp>

#include "defaults.hpp"
#include "dram_controller.h"
#include "dram_stats.h"
#include "modules.h"
#include "stat_report.h"

namespace
{
// The plaintext half of the merged stat formatter, for a single channel.
std::vector<std::string> plaintext(const dram_stats& stats)
{
  champsim::stat_report report;
  champsim::modules::memory_controller_module::format_stats(stats, 0, report);
  return report.text();
}
} // namespace

TEST_CASE("An empty DRAM stats prints zero")
{
  dram_stats given{};
  given.name = "test_channel";

  std::vector<std::string> expected{"test_channel RQ ROW_BUFFER_HIT:          0",
                                    "  ROW_BUFFER_MISS:          0",
                                    "  AVG DBUS CONGESTED CYCLE: -",
                                    "test_channel WQ ROW_BUFFER_HIT:          0",
                                    "  ROW_BUFFER_MISS:          0",
                                    "  FULL:          0",
                                    "test_channel REFRESHES ISSUED: -"};

  REQUIRE_THAT(plaintext(given), Catch::Matchers::RangeEquals(expected));
}

TEST_CASE("The DRAM RQ row buffer hit counter increments the printed stats")
{
  dram_stats given{};
  given.name = "test_channel";
  given.RQ_ROW_BUFFER_HIT = 255;

  std::vector<std::string> expected{"test_channel RQ ROW_BUFFER_HIT:        255",
                                    "  ROW_BUFFER_MISS:          0",
                                    "  AVG DBUS CONGESTED CYCLE: -",
                                    "test_channel WQ ROW_BUFFER_HIT:          0",
                                    "  ROW_BUFFER_MISS:          0",
                                    "  FULL:          0",
                                    "test_channel REFRESHES ISSUED: -"};

  REQUIRE_THAT(plaintext(given), Catch::Matchers::RangeEquals(expected));
}

TEST_CASE("The DRAM RQ row buffer miss counter increments the printed stats")
{
  dram_stats given{};
  given.name = "test_channel";
  given.RQ_ROW_BUFFER_MISS = 255;

  std::vector<std::string> expected{"test_channel RQ ROW_BUFFER_HIT:          0",
                                    "  ROW_BUFFER_MISS:        255",
                                    "  AVG DBUS CONGESTED CYCLE: -",
                                    "test_channel WQ ROW_BUFFER_HIT:          0",
                                    "  ROW_BUFFER_MISS:          0",
                                    "  FULL:          0",
                                    "test_channel REFRESHES ISSUED: -"};

  REQUIRE_THAT(plaintext(given), Catch::Matchers::RangeEquals(expected));
}

TEST_CASE("The DRAM WQ row buffer hit counter increments the printed stats")
{
  dram_stats given{};
  given.name = "test_channel";
  given.WQ_ROW_BUFFER_HIT = 255;

  std::vector<std::string> expected{"test_channel RQ ROW_BUFFER_HIT:          0",
                                    "  ROW_BUFFER_MISS:          0",
                                    "  AVG DBUS CONGESTED CYCLE: -",
                                    "test_channel WQ ROW_BUFFER_HIT:        255",
                                    "  ROW_BUFFER_MISS:          0",
                                    "  FULL:          0",
                                    "test_channel REFRESHES ISSUED: -"};

  REQUIRE_THAT(plaintext(given), Catch::Matchers::RangeEquals(expected));
}

TEST_CASE("The DRAM WQ row buffer miss counter increments the printed stats")
{
  dram_stats given{};
  given.name = "test_channel";
  given.WQ_ROW_BUFFER_MISS = 255;

  std::vector<std::string> expected{"test_channel RQ ROW_BUFFER_HIT:          0",
                                    "  ROW_BUFFER_MISS:          0",
                                    "  AVG DBUS CONGESTED CYCLE: -",
                                    "test_channel WQ ROW_BUFFER_HIT:          0",
                                    "  ROW_BUFFER_MISS:        255",
                                    "  FULL:          0",
                                    "test_channel REFRESHES ISSUED: -"};

  REQUIRE_THAT(plaintext(given), Catch::Matchers::RangeEquals(expected));
}

TEST_CASE("The DRAM WQ full counter increments the printed stats")
{
  dram_stats given{};
  given.name = "test_channel";
  given.WQ_FULL = 255;

  std::vector<std::string> expected{"test_channel RQ ROW_BUFFER_HIT:          0",
                                    "  ROW_BUFFER_MISS:          0",
                                    "  AVG DBUS CONGESTED CYCLE: -",
                                    "test_channel WQ ROW_BUFFER_HIT:          0",
                                    "  ROW_BUFFER_MISS:          0",
                                    "  FULL:        255",
                                    "test_channel REFRESHES ISSUED: -"};

  REQUIRE_THAT(plaintext(given), Catch::Matchers::RangeEquals(expected));
}

TEST_CASE("The DRAM dbus congestion counters increment the printed stats")
{
  dram_stats given{};
  given.name = "test_channel";
  given.dbus_cycle_congested = 100;
  given.dbus_count_congested = 100;

  std::vector<std::string> expected{"test_channel RQ ROW_BUFFER_HIT:          0",
                                    "  ROW_BUFFER_MISS:          0",
                                    "  AVG DBUS CONGESTED CYCLE: 1",
                                    "test_channel WQ ROW_BUFFER_HIT:          0",
                                    "  ROW_BUFFER_MISS:          0",
                                    "  FULL:          0",
                                    "test_channel REFRESHES ISSUED: -"};

  REQUIRE_THAT(plaintext(given), Catch::Matchers::RangeEquals(expected));
}

TEST_CASE("The DRAM refresh counters increment the printed stats")
{
  dram_stats given{};
  given.name = "test_channel";
  given.refresh_cycles = 100;

  std::vector<std::string> expected{"test_channel RQ ROW_BUFFER_HIT:          0", "  ROW_BUFFER_MISS:          0", "  AVG DBUS CONGESTED CYCLE: -",
                                    "test_channel WQ ROW_BUFFER_HIT:          0", "  ROW_BUFFER_MISS:          0", "  FULL:          0",
                                    "test_channel REFRESHES ISSUED:        100"};

  REQUIRE_THAT(plaintext(given), Catch::Matchers::RangeEquals(expected));
}

TEST_CASE("The memory controller's end_phase reports every channel under a DRAM header")
{
  MEMORY_CONTROLLER uut{
      champsim::modules::ModuleBuilder{"t798_uut", "DRAM", champsim::defaults::default_memory_controller()}.add_parameter("channels", std::size_t{2})};
  uut._begin_phase(false);

  // What the second channel counted during the phase
  uut.channels.at(1).sim_stats.RQ_ROW_BUFFER_HIT = 7;
  uut.channels.at(1).sim_stats.WQ_FULL = 3;

  champsim::stat_report report;
  uut.end_phase(report);

  std::vector<std::string> expected{"",
                                    "DRAM Statistics",
                                    "",
                                    "Channel 0 RQ ROW_BUFFER_HIT:          0",
                                    "  ROW_BUFFER_MISS:          0",
                                    "  AVG DBUS CONGESTED CYCLE: -",
                                    "Channel 0 WQ ROW_BUFFER_HIT:          0",
                                    "  ROW_BUFFER_MISS:          0",
                                    "  FULL:          0",
                                    "Channel 0 REFRESHES ISSUED: -",
                                    "",
                                    "Channel 1 RQ ROW_BUFFER_HIT:          7",
                                    "  ROW_BUFFER_MISS:          0",
                                    "  AVG DBUS CONGESTED CYCLE: -",
                                    "Channel 1 WQ ROW_BUFFER_HIT:          0",
                                    "  ROW_BUFFER_MISS:          0",
                                    "  FULL:          3",
                                    "Channel 1 REFRESHES ISSUED: -"};
  REQUIRE_THAT(report.text(), Catch::Matchers::RangeEquals(expected));

  const auto& json = report.json_object();
  REQUIRE(json.size() == 2);
  REQUIRE(json.at("channel 0").at("RQ ROW_BUFFER_HIT") == 0);
  REQUIRE(json.at("channel 0").at("REFRESHES ISSUED") == 0);
  REQUIRE(json.at("channel 1").at("RQ ROW_BUFFER_HIT") == 7);
  REQUIRE(json.at("channel 1").at("RQ ROW_BUFFER_MISS") == 0);
  REQUIRE(json.at("channel 1").at("WQ ROW_BUFFER_HIT") == 0);
  REQUIRE(json.at("channel 1").at("WQ ROW_BUFFER_MISS") == 0);

  // A new phase starts every channel's counters afresh
  uut._begin_phase(false);
  champsim::stat_report next_report;
  uut.end_phase(next_report);
  REQUIRE(next_report.text().at(11) == "Channel 1 RQ ROW_BUFFER_HIT:          0");
  REQUIRE(next_report.json_object().at("channel 1").at("RQ ROW_BUFFER_HIT") == 0);
}
