#include <catch2/catch_test_macros.hpp>
#include <algorithm>
#include <array>
#include <deque>
#include <initializer_list>
#include <string>
#include <vector>

#include "bandwidth.h"
#include "defaults.hpp"
#include "instr.h"
#include "instruction_producer.h"
#include "mocks.hpp"
#include "modules.h"
#include "ooo_cpu.h"
#include "origin.h"

namespace {

// A controllable instruction producer for testing
struct mock_producer_913 : public champsim::modules::instruction_producer {
  std::deque<ooo_model_instr> instructions_;

  explicit mock_producer_913(champsim::modules::ModuleBuilder) {}

  const ooo_model_instr* peek() override {
    return instructions_.empty() ? nullptr : &instructions_.front();
  }

  void consume() override { instructions_.pop_front(); }

  [[nodiscard]] bool eof() const override { return instructions_.empty(); }
};

static champsim::modules::instruction_producer::register_module<mock_producer_913>
    mock_producer_reg("MOCK_PRODUCER_913");

// A minimal no-op producer to test default hook behavior
struct noop_producer_913 : public champsim::modules::instruction_producer {
  explicit noop_producer_913(champsim::modules::ModuleBuilder) {}
  const ooo_model_instr* peek() override { return nullptr; }
  void consume() override {}
  [[nodiscard]] bool eof() const override { return true; }
  // No override of hooks — uses defaults
};

static champsim::modules::instruction_producer::register_module<noop_producer_913>
    noop_producer_reg("NOOP_PRODUCER_913");

// Mock core that only constructs and holds its producers, for the cases below that exercise the
// producer interface itself (and for 503, which needs a core model that accepts producer children).
// The core's side of the contract -- fill_from_producers / producers_eof / push_instruction -- is
// tested against the real O3_CPU further down.
struct mock_core_913 : public champsim::modules::core_module {
  std::vector<champsim::modules::instruction_producer*> producers_;

  explicit mock_core_913(champsim::modules::ModuleBuilder builder)
    : core_module(champsim::chrono::picoseconds{250})
  {
    for (const auto& sub : builder.get_submodules("instruction_producer", true))
      producers_.push_back(dynamic_cast<champsim::modules::instruction_producer*>(
          champsim::modules::instruction_producer::create_instance(sub, static_cast<champsim::modules::packet_consumer*>(this))));
  }

  void push_instruction(ooo_model_instr) override {}
  std::size_t instructions_requested() override { return 0; }
  uint64_t sim_instr() const override { return 0; }
  uint64_t sim_cycle() const override { return 0; }
  long operate() override { return 0; }
  cpu_stats get_sim_stats() const override { return {}; }
};

static champsim::modules::core_module::register_module<mock_core_913>
    mock_core_reg("MOCK_CORE_913");

// Helper environment for creating modules
struct mock_env_913 : public champsim::modules::environment_module {
  explicit mock_env_913(champsim::modules::ModuleBuilder) {}
  std::vector<std::any> view(const std::string&) const override { return {}; }
  const champsim::modules::ModuleBuilder get_builder_params(const std::string&) const override {
    return champsim::modules::ModuleBuilder();
  }
};

static champsim::modules::environment_module::register_module<mock_env_913>
    mock_env_reg("MOCK_ENV_913");

// A real O3_CPU fed by MOCK_PRODUCER_913 producers (in declaration order) instead of a trace. With a
// fetch width of 2 the core's input queue holds 4 instructions.
struct real_core_913 {
  do_nothing_MRC mock_L1I, mock_L1D;
  O3_CPU uut;

  static champsim::modules::ModuleBuilder builder(const std::string& name, std::size_t num_producers, do_nothing_MRC& l1i, do_nothing_MRC& l1d)
  {
    auto b = champsim::modules::ModuleBuilder{name, "DEFAULT_CORE", champsim::defaults::default_core()};
    for (std::size_t i = 0; i < num_producers; ++i)
      b.add_submodule("instruction_producer", champsim::modules::ModuleBuilder{name + "_producer" + std::to_string(i), "MOCK_PRODUCER_913"});
    b.add_parameter("fetch_width", champsim::bandwidth::maximum_type{2})
        .add_parameter("fetch_queues", static_cast<champsim::modules::channel_module*>(&l1i.queues))
        .add_parameter("data_queues", static_cast<champsim::modules::channel_module*>(&l1d.queues));
    return b;
  }

  real_core_913(const std::string& name, std::size_t num_producers) : uut(builder(name, num_producers, mock_L1I, mock_L1D)) { uut._begin_phase(false); }

  mock_producer_913& producer(std::size_t i) { return dynamic_cast<mock_producer_913&>(*uut.instruction_producer_pimpl.at(i)); }

  std::vector<champsim::address> input_ips() const
  {
    std::vector<champsim::address> ips;
    for (const auto& instr : uut.input_queue)
      ips.push_back(instr.ip);
    return ips;
  }
};

std::vector<champsim::address> addresses(std::initializer_list<uint64_t> values)
{
  std::vector<champsim::address> out;
  for (auto v : values)
    out.emplace_back(v);
  return out;
}

} // anonymous namespace

TEST_CASE("instruction_producer next() returns queued instructions") {
  auto env_b = champsim::modules::ModuleBuilder("t913_env", "MOCK_ENV_913");
  auto* env = champsim::modules::environment_module::create_instance(env_b, static_cast<champsim::modules::environment_module*>(nullptr));

  auto core_b = champsim::modules::ModuleBuilder("t913_core", "MOCK_CORE_913");
  auto src_b = champsim::modules::ModuleBuilder("t913_producer", "MOCK_PRODUCER_913");
  core_b.add_submodule("instruction_producer", std::move(src_b));
  auto* core = champsim::modules::core_module::create_instance(core_b, env);
  auto* mc = dynamic_cast<mock_core_913*>(core);
  REQUIRE(mc != nullptr);
  REQUIRE(mc->producers_.size() == 1);

  auto* src = dynamic_cast<mock_producer_913*>(mc->producers_.front());
  REQUIRE(src != nullptr);

  auto i1 = champsim::test::instruction_with_ip(0xDEAD);
  auto i2 = champsim::test::instruction_with_ip(0xBEEF);
  src->instructions_ = {i1, i2};

  REQUIRE_FALSE(src->eof());
  auto got1 = src->next();
  REQUIRE(got1.has_value());
  CHECK(got1->ip == champsim::address{0xDEAD});
  auto got2 = src->next();
  REQUIRE(got2.has_value());
  CHECK(got2->ip == champsim::address{0xBEEF});
  REQUIRE(src->eof());
  // Exhausted producer reports emptiness instead of invoking UB
  REQUIRE_FALSE(src->next().has_value());
}

TEST_CASE("instruction_producer peek does not consume") {
  auto env_b = champsim::modules::ModuleBuilder("env_peek", "MOCK_ENV_913");
  auto* env = champsim::modules::environment_module::create_instance(env_b, static_cast<champsim::modules::environment_module*>(nullptr));

  auto core_b = champsim::modules::ModuleBuilder("core_peek", "MOCK_CORE_913");
  auto src_b = champsim::modules::ModuleBuilder("producer_peek", "MOCK_PRODUCER_913");
  core_b.add_submodule("instruction_producer", std::move(src_b));
  auto* core = champsim::modules::core_module::create_instance(core_b, env);
  auto* mc = dynamic_cast<mock_core_913*>(core);
  auto* src = dynamic_cast<mock_producer_913*>(mc->producers_.front());

  src->instructions_.push_back(champsim::test::instruction_with_ip(0xAB));

  // Repeated peeks see the same packet without consuming it
  const auto* p1 = src->peek();
  REQUIRE(p1 != nullptr);
  CHECK(p1->ip == champsim::address{0xAB});
  const auto* p2 = src->peek();
  REQUIRE(p2 == p1);
  REQUIRE_FALSE(src->eof());

  // consume() discards the peeked packet
  src->consume();
  REQUIRE(src->eof());
  REQUIRE(src->peek() == nullptr);
}

TEST_CASE("instruction_producer eof is true when no instructions remain") {
  auto env_b = champsim::modules::ModuleBuilder("env_eof", "MOCK_ENV_913");
  auto* env = champsim::modules::environment_module::create_instance(env_b, static_cast<champsim::modules::environment_module*>(nullptr));

  auto core_b = champsim::modules::ModuleBuilder("core_eof", "MOCK_CORE_913");
  auto src_b = champsim::modules::ModuleBuilder("producers_eof", "MOCK_PRODUCER_913");
  core_b.add_submodule("instruction_producer", std::move(src_b));
  auto* core = champsim::modules::core_module::create_instance(core_b, env);
  auto* mc = dynamic_cast<mock_core_913*>(core);
  auto* src = dynamic_cast<mock_producer_913*>(mc->producers_.front());

  // Empty producer is at EOF
  REQUIRE(src->eof());
  // Add one instruction, no longer at EOF
  src->instructions_.push_back(champsim::test::instruction_with_ip(1));
  REQUIRE_FALSE(src->eof());
  src->next();
  REQUIRE(src->eof());
}

TEST_CASE("core fill_from_producers pulls instructions into the core's input") {
  real_core_913 core{"t913_real_fill", 1};
  auto& src = core.producer(0);

  for (uint64_t i = 0; i < 3; ++i)
    src.instructions_.push_back(champsim::test::instruction_with_ip(0x1000 + i));

  REQUIRE(core.uut.input_queue.empty());
  REQUIRE(core.uut.instructions_requested() == 4);

  core.uut.fill_from_producers();

  // All three arrive, in order, and occupy the space the core asked for
  REQUIRE(core.input_ips() == addresses({0x1000, 0x1001, 0x1002}));
  REQUIRE(core.uut.instructions_requested() == 1);
  REQUIRE(src.eof());
}

TEST_CASE("core fill_from_producers is bounded by the space the core requests") {
  real_core_913 core{"t913_real_bound", 1};
  auto& src = core.producer(0);

  for (uint64_t i = 0; i < 10; ++i)
    src.instructions_.push_back(champsim::test::instruction_with_ip(0x2000 + i));

  const auto space = core.uut.instructions_requested();
  REQUIRE(space == 4);

  core.uut.fill_from_producers();

  // Only as many as the core had room for; the rest stay in the producer
  REQUIRE(core.input_ips() == addresses({0x2000, 0x2001, 0x2002, 0x2003}));
  REQUIRE(src.instructions_.size() == 10 - space);
  REQUIRE(core.uut.instructions_requested() == 0);
  REQUIRE_FALSE(src.eof());

  // A full core pulls nothing more
  core.uut.fill_from_producers();
  REQUIRE(core.uut.input_queue.size() == 4);
  REQUIRE(src.instructions_.size() == 6);
}

TEST_CASE("an operating core keeps pulling from its producers without overfilling its input") {
  real_core_913 core{"t913_real_operate", 1};
  auto& src = core.producer(0);

  for (uint64_t i = 0; i < 10; ++i)
    src.instructions_.push_back(champsim::test::instruction_with_ip(0x3000 + 4 * i));

  std::size_t max_input = 0;
  for (int i = 0; i < 20 && !src.eof(); ++i) {
    for (auto* op : std::array<champsim::operable*, 3>{{&core.uut, &core.mock_L1I, &core.mock_L1D}})
      op->_operate();
    max_input = std::max(max_input, core.uut.input_queue.size());
  }

  // operate() refills the input each cycle as fetch drains it, never beyond the input's capacity
  REQUIRE(src.eof());
  REQUIRE(max_input == 4);
}

TEST_CASE("core fill_from_producers drains the first producer before the second gets slots") {
  real_core_913 core{"t913_real_priority", 2};
  auto& first = core.producer(0);
  auto& second = core.producer(1);

  SECTION("The second producer fills only the space the first leaves") {
    for (uint64_t i = 0; i < 3; ++i)
      first.instructions_.push_back(champsim::test::instruction_with_ip(0xA000 + i));
    for (uint64_t i = 0; i < 5; ++i)
      second.instructions_.push_back(champsim::test::instruction_with_ip(0xB000 + i));

    core.uut.fill_from_producers();

    REQUIRE(core.input_ips() == addresses({0xA000, 0xA001, 0xA002, 0xB000}));
    REQUIRE(first.eof());
    REQUIRE(second.instructions_.size() == 4);
  }

  SECTION("The second producer gets nothing while the first can fill the core") {
    for (uint64_t i = 0; i < 6; ++i)
      first.instructions_.push_back(champsim::test::instruction_with_ip(0xA000 + i));
    for (uint64_t i = 0; i < 5; ++i)
      second.instructions_.push_back(champsim::test::instruction_with_ip(0xB000 + i));

    core.uut.fill_from_producers();

    REQUIRE(core.input_ips() == addresses({0xA000, 0xA001, 0xA002, 0xA003}));
    REQUIRE(first.instructions_.size() == 2);
    REQUIRE(second.instructions_.size() == 5);

    // Once the core has room again the first producer is still served first
    core.uut.input_queue.clear();
    core.uut.fill_from_producers();

    REQUIRE(core.input_ips() == addresses({0xA004, 0xA005, 0xB000, 0xB001}));
    REQUIRE(first.eof());
    REQUIRE(second.instructions_.size() == 3);
  }
}

TEST_CASE("core producers_eof is true only when every producer is exhausted") {
  real_core_913 core{"t913_real_eof", 2};
  auto& first = core.producer(0);
  auto& second = core.producer(1);

  // Both empty
  REQUIRE(core.uut.producers_eof());

  // Only the first has work
  first.instructions_.push_back(champsim::test::instruction_with_ip(1));
  REQUIRE_FALSE(core.uut.producers_eof());

  // Both have work
  second.instructions_.push_back(champsim::test::instruction_with_ip(2));
  REQUIRE_FALSE(core.uut.producers_eof());

  // Only the second has work
  first.instructions_.clear();
  REQUIRE_FALSE(core.uut.producers_eof());

  // The core pulls the last instruction: every producer is exhausted again
  core.uut.fill_from_producers();
  REQUIRE(core.uut.input_queue.size() == 1);
  REQUIRE(core.uut.producers_eof());
}

TEST_CASE("core with no instruction producers has producers_eof true") {
  // A core cannot be configured without a producer, so detach the one it was built with.
  real_core_913 core{"t913_real_nosrc", 1};
  core.producer(0).instructions_.push_back(champsim::test::instruction_with_ip(1));
  REQUIRE_FALSE(core.uut.producers_eof());

  core.uut.instruction_producer_pimpl.clear();

  REQUIRE(core.uut.producers_eof());
  core.uut.fill_from_producers();
  REQUIRE(core.uut.input_queue.empty());
}

TEST_CASE("an instruction arriving without an origin is stamped with the core's identity") {
  real_core_913 core{"t913_real_origin", 1};
  core.uut.set_consumer_id(5);
  auto& src = core.producer(0);

  // No identity at all: consumer is the core, and the producer id defaults to the consumer id
  auto unset = champsim::test::instruction_with_ip(0x10);
  unset.origin = champsim::origin{};
  // Producer known, consumer not: only the consumer is filled in
  auto producer_only = champsim::test::instruction_with_ip(0x20);
  producer_only.origin = champsim::origin{champsim::origin::invalid_id, 9};
  // Consumer known, producer not: the producer defaults to the instruction's consumer
  auto consumer_only = champsim::test::instruction_with_ip(0x30);
  consumer_only.origin = champsim::origin{2, champsim::origin::invalid_id};
  // A complete identity is left alone
  auto complete = champsim::test::instruction_with_ip(0x40);
  complete.origin = champsim::origin{2, 7};

  src.instructions_ = {unset, producer_only, consumer_only, complete};
  core.uut.fill_from_producers();

  REQUIRE(core.uut.input_queue.size() == 4);
  CHECK(core.uut.input_queue[0].origin == champsim::origin{5, 5});
  CHECK(core.uut.input_queue[1].origin == champsim::origin{5, 9});
  CHECK(core.uut.input_queue[2].origin == champsim::origin{2, 2});
  CHECK(core.uut.input_queue[3].origin == champsim::origin{2, 7});
}

TEST_CASE("default execution-driven hooks are no-ops") {
  auto env_b = champsim::modules::ModuleBuilder("env_noop", "MOCK_ENV_913");
  auto* env = champsim::modules::environment_module::create_instance(env_b, static_cast<champsim::modules::environment_module*>(nullptr));

  auto core_b = champsim::modules::ModuleBuilder("core_noop", "MOCK_CORE_913");
  auto src_b = champsim::modules::ModuleBuilder("producer_noop", "NOOP_PRODUCER_913");
  core_b.add_submodule("instruction_producer", std::move(src_b));
  auto* core = champsim::modules::core_module::create_instance(core_b, env);
  auto* mc = dynamic_cast<mock_core_913*>(core);
  auto* src = mc->producers_.front();

  auto instr = champsim::test::instruction_with_ip(0);
  // These should not crash — default implementations are no-ops
  REQUIRE_NOTHROW(src->retire_instruction(instr));
  REQUIRE_NOTHROW(src->squash_instruction(instr));
  REQUIRE_NOTHROW(src->branch_mispredict(instr));
  // Producer with no instructions is also at EOF
  REQUIRE(src->eof());
}
