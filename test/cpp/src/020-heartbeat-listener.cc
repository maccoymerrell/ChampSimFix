#include <catch.hpp>
#include <sstream>
#include <string>
#include <vector>

#include "hooks.h"
#include "listeners/heartbeat.h"
#include "modules.h"
#include "packet_consumer.h"
#include "stat_report.h"

namespace
{

// A core that only reports: the heartbeat line it words is core_module's own (production) formatter,
// so the "Heartbeat CPU ..." text asserted below is the text a real core prints.
struct hb_consumer : champsim::modules::core_module {
  explicit hb_consumer(int id) : core_module(champsim::chrono::picoseconds{250}) { set_consumer_id(id); }

  void push_instruction(ooo_model_instr) override {}
  std::size_t instructions_requested() override { return 0; }
  uint64_t sim_instr() const override { return 0; }
  uint64_t sim_cycle() const override { return 0; }
  long operate() override { return 0; }
  cpu_stats get_sim_stats() const override { return {}; }
};

std::vector<std::string> split_lines(const std::string& text)
{
  std::vector<std::string> lines;
  std::istringstream stream{text};
  for (std::string line; std::getline(stream, line);)
    lines.push_back(line);
  return lines;
}

// The builder a configured heartbeat is constructed from.
champsim::modules::ModuleBuilder heartbeat_builder(uint64_t frequency)
{
  champsim::modules::ModuleBuilder builder{"hb", "HEARTBEAT"};
  builder.add_parameter("frequency", frequency);
  return builder;
}

// Emissions go to the named hook, not to a particular listener -- whoever subscribed hears them.
void emit_progress(const hb_consumer& consumer, uint64_t total, uint64_t cycles)
{
  champsim::hooks::progress.emit(static_cast<const champsim::modules::packet_consumer&>(consumer), total, cycles);
}

void emit_begin_phase(bool is_warmup) { champsim::hooks::phase_begin.emit(champsim::phase_info{"Test", is_warmup, !is_warmup, 0}); }

} // namespace

TEST_CASE("The heartbeat prints one line after 10M packets of progress") {
    std::ostringstream capture{};
    champsim::listeners::heartbeat hb{heartbeat_builder(10000000ULL)};
    hb.set_output(capture);
    hb_consumer cpu0{0};

    emit_begin_phase(false);

    uint64_t total = 0;
    for (int i = 0; i < 5000000; ++i) {
        total += 2;
        emit_progress(cpu0, total, static_cast<uint64_t>(i));
    }

    std::string res = capture.str();
    std::string rest = res.substr(res.find('\n')+1);

    REQUIRE_THAT(res, Catch::Matchers::StartsWith("Heartbeat CPU 0 instructions: 10000000 cycles: 4999999 heartbeat IPC: 2 cumulative IPC: 2 "));
    REQUIRE(rest.length() < 2);
}

TEST_CASE("The heartbeat prints cumulative and heartbeat IPC correctly after a phase change") {
    std::ostringstream capture{};
    champsim::listeners::heartbeat hb{heartbeat_builder(10000000ULL)};
    hb.set_output(capture);
    hb_consumer cpu0{0};

    emit_begin_phase(true);

    uint64_t total = 0;
    for (int i = 0; i < 11000000; ++i) {
        if (i == 5000000) {
          emit_begin_phase(false);
        }

        if (i < 4000000) {
          total += 4;
        } else {
          total += 2;
        }
        emit_progress(cpu0, total, static_cast<uint64_t>(i));
    }

    std::string res = capture.str();
    std::vector<std::string> lines;
    std::istringstream stream{res};
    for (std::string line; std::getline(stream, line);) lines.push_back(line);

    REQUIRE(lines.size() == 3);
    REQUIRE_THAT(lines[0], Catch::Matchers::StartsWith("Heartbeat CPU 0 instructions: 10000000 cycles: 2499999 heartbeat IPC: 4 cumulative IPC: 4 "));
    REQUIRE_THAT(lines[1], Catch::Matchers::StartsWith("Heartbeat CPU 0 instructions: 20000000 cycles: 5999999 heartbeat IPC: 2.857 cumulative IPC: 2 "));
    REQUIRE_THAT(lines[2], Catch::Matchers::StartsWith("Heartbeat CPU 0 instructions: 30000000 cycles: 10999999 heartbeat IPC: 2 cumulative IPC: 2 "));
}

TEST_CASE("The heartbeat tracks each consumer independently") {
    std::ostringstream capture{};
    champsim::listeners::heartbeat hb{heartbeat_builder(10000000ULL)};
    hb.set_output(capture);
    hb_consumer cpu_a{0}, cpu_b{1}, cpu_c{2}, cpu_d{3};
    std::vector<hb_consumer*> cpus{&cpu_a, &cpu_b, &cpu_c, &cpu_d};

    emit_begin_phase(false);

    std::vector<uint64_t> totals(4, 0);
    for (int i = 0; i < 5000000; ++i) {
        for (int c = 0; c < 4; ++c) {
            totals[static_cast<std::size_t>(c)] += 2;
            emit_progress(*cpus[static_cast<std::size_t>(c)], totals[static_cast<std::size_t>(c)], static_cast<uint64_t>(i));
        }
    }

    std::string res = capture.str();
    std::vector<std::string> lines;
    std::istringstream stream{res};
    for (std::string line; std::getline(stream, line);) lines.push_back(line);

    REQUIRE(lines.size() == 4);
    REQUIRE_THAT(lines[0], Catch::Matchers::StartsWith("Heartbeat CPU 0 instructions: 10000000 cycles: 4999999 heartbeat IPC: 2 cumulative IPC: 2 "));
    REQUIRE_THAT(lines[1], Catch::Matchers::StartsWith("Heartbeat CPU 1 instructions: 10000000 cycles: 4999999 heartbeat IPC: 2 cumulative IPC: 2 "));
    REQUIRE_THAT(lines[2], Catch::Matchers::StartsWith("Heartbeat CPU 2 instructions: 10000000 cycles: 4999999 heartbeat IPC: 2 cumulative IPC: 2 "));
    REQUIRE_THAT(lines[3], Catch::Matchers::StartsWith("Heartbeat CPU 3 instructions: 10000000 cycles: 4999999 heartbeat IPC: 2 cumulative IPC: 2 "));
}

TEST_CASE("The heartbeat honors a configured interval") {
    std::ostringstream capture{};
    champsim::listeners::heartbeat hb{heartbeat_builder(1000000ULL)};
    hb.set_output(capture);
    hb_consumer cpu0{0};

    emit_begin_phase(false);

    uint64_t total = 0;
    for (int i = 0; i < 500000; ++i) {
        total += 2;
        emit_progress(cpu0, total, static_cast<uint64_t>(i));
    }

    auto lines = split_lines(capture.str());
    REQUIRE(lines.size() == 1);
    REQUIRE_THAT(lines[0], Catch::Matchers::StartsWith("Heartbeat CPU 0 instructions: 1000000 cycles: 499999 heartbeat IPC: 2 cumulative IPC: 2 "));
}

TEST_CASE("The heartbeat interval falls back to the global heartbeat_frequency") {
    // No "frequency" of its own: the root-level heartbeat_frequency is what it falls through to.
    champsim::modules::ModuleBuilder::globals().add_parameter("heartbeat_frequency", uint64_t{7});

    std::ostringstream capture{};
    champsim::listeners::heartbeat hb{champsim::modules::ModuleBuilder{"hb", "HEARTBEAT"}};
    hb.set_output(capture);
    hb_consumer cpu0{0};

    emit_begin_phase(false);
    emit_progress(cpu0, 6, 3);
    REQUIRE(capture.str().empty());

    emit_progress(cpu0, 7, 4);
    auto lines = split_lines(capture.str());
    REQUIRE(lines.size() == 1);
    REQUIRE_THAT(lines[0], Catch::Matchers::StartsWith("Heartbeat CPU 0 instructions: 7 cycles: 4 "));
}

TEST_CASE("A heartbeat's own frequency takes precedence over the global heartbeat_frequency") {
    champsim::modules::ModuleBuilder::globals().add_parameter("heartbeat_frequency", uint64_t{7});

    std::ostringstream capture{};
    champsim::listeners::heartbeat hb{heartbeat_builder(20ULL)};
    hb.set_output(capture);
    hb_consumer cpu0{0};

    emit_begin_phase(false);
    emit_progress(cpu0, 19, 5);
    REQUIRE(capture.str().empty());

    emit_progress(cpu0, 20, 6);
    REQUIRE(split_lines(capture.str()).size() == 1);
}

TEST_CASE("The heartbeat interval defaults to 10M when nothing configures it") {
    REQUIRE_FALSE(champsim::modules::ModuleBuilder::globals().has_parameter("heartbeat_frequency"));

    std::ostringstream capture{};
    champsim::listeners::heartbeat hb{champsim::modules::ModuleBuilder{"hb", "HEARTBEAT"}};
    hb.set_output(capture);
    hb_consumer cpu0{0};

    emit_begin_phase(false);
    emit_progress(cpu0, 9999999, 100);
    REQUIRE(capture.str().empty());

    emit_progress(cpu0, 10000000, 101);
    auto lines = split_lines(capture.str());
    REQUIRE(lines.size() == 1);
    REQUIRE_THAT(lines[0], Catch::Matchers::StartsWith("Heartbeat CPU 0 instructions: 10000000 cycles: 101 "));
}

TEST_CASE("A global hide_heartbeat silences the heartbeat") {
    champsim::modules::ModuleBuilder::globals().add_parameter("hide_heartbeat", true);

    std::ostringstream capture{};
    champsim::listeners::heartbeat hb{heartbeat_builder(4ULL)};
    hb.set_output(capture);
    hb_consumer cpu0{0};

    emit_begin_phase(false);
    for (uint64_t total = 4; total <= 40; total += 4)
        emit_progress(cpu0, total, total);

    REQUIRE(capture.str().empty());
}

TEST_CASE("A global hide_heartbeat of false leaves the heartbeat audible") {
    champsim::modules::ModuleBuilder::globals().add_parameter("hide_heartbeat", false);

    std::ostringstream capture{};
    champsim::listeners::heartbeat hb{heartbeat_builder(4ULL)};
    hb.set_output(capture);
    hb_consumer cpu0{0};

    emit_begin_phase(false);
    for (uint64_t total = 4; total <= 40; total += 4)
        emit_progress(cpu0, total, total);

    REQUIRE(split_lines(capture.str()).size() == 10);
}

TEST_CASE("The heartbeat baseline advances by whole intervals when progress overshoots") {
    std::ostringstream capture{};
    champsim::listeners::heartbeat hb{heartbeat_builder(9ULL)};
    hb.set_output(capture);
    hb_consumer cpu0{0};

    emit_begin_phase(false);

    uint64_t total = 0;
    for (int i = 0; i < 14; ++i) {
        total += 4;
        emit_progress(cpu0, total, static_cast<uint64_t>(i));
    }

    std::string res = capture.str();
    std::vector<std::string> lines;
    std::istringstream stream{res};
    for (std::string line; std::getline(stream, line);) lines.push_back(line);

    REQUIRE(lines.size() == 6);
    REQUIRE_THAT(lines[0], Catch::Matchers::StartsWith("Heartbeat CPU 0 instructions: 12 "));
    REQUIRE_THAT(lines[1], Catch::Matchers::StartsWith("Heartbeat CPU 0 instructions: 20 "));
    REQUIRE_THAT(lines[2], Catch::Matchers::StartsWith("Heartbeat CPU 0 instructions: 28 "));
    REQUIRE_THAT(lines[3], Catch::Matchers::StartsWith("Heartbeat CPU 0 instructions: 36 "));
    REQUIRE_THAT(lines[4], Catch::Matchers::StartsWith("Heartbeat CPU 0 instructions: 48 "));
    REQUIRE_THAT(lines[5], Catch::Matchers::StartsWith("Heartbeat CPU 0 instructions: 56 "));
}

TEST_CASE("The default progress message is packet-generic") {
    champsim::modules::packet_consumer generic{};
    auto msg = generic.progress_message(100, 50, 2.0, 2.0);
    REQUIRE_THAT(msg, Catch::Matchers::StartsWith("Heartbeat consumer 0 progress: 100 cycles: 50 "));
}
