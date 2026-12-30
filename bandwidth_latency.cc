// The bandwidth-latency curve of one DRAM channel: a program that only drives MEMORY_CONTROLLER, without a core or caches.
//
// usage: bandwidth_latency <pattern> <offered load, as a fraction of the peak bandwidth>
//   pattern 0: one stream of reads to consecutive blocks, 1: random reads, 2: random reads and writes, 2:1
// prints: pattern, load, GB/s, average read latency (ns), fastest read (cycles), smallest distance between the ends of two transfers (cycles), transfers
//
// Requests arrive at random at the given rate. One that finds its queue full waits, and holds up the ones after it. The latency of a read is the time from
// entering the read queue to its response.

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <deque>
#include <random>
#include <unordered_map>

#include "defaults.hpp"
#include "dram_controller.h"

unsigned BLOCK_SIZE = 64, PAGE_SIZE = 4096, LOG2_BLOCK_SIZE = 6, LOG2_PAGE_SIZE = 12;

int main(int argc, char** argv)
{
  if (argc != 3) {
    return 1;
  }
  const int pattern = std::atoi(argv[1]);
  const double load = std::atof(argv[2]);
  const long warmup = 50000, cycles = 2050000;
  const long burst = 4; // cycles per 64 byte transfer
  const double ns_per_cycle = 0.416;

  // DDR5-4800, one 64-bit channel
  using ps = champsim::chrono::picoseconds;
  MEMORY_CONTROLLER controller{champsim::modules::ModuleBuilder{"curve", "DRAM", champsim::defaults::default_memory_controller()}
                                   .add_parameter("channels", std::size_t{1})
                                   .add_parameter("dbus_period", ps{208})
                                   .add_parameter("mc_period", ps{416})
                                   .add_parameter("n_rp", std::size_t{36})
                                   .add_parameter("n_rcd", std::size_t{36})
                                   .add_parameter("n_cas", std::size_t{36})
                                   .add_parameter("n_ras", std::size_t{78})
                                   .add_parameter("rows", std::size_t{262144})};
  auto& channel = controller.channels.front();
  controller.warmup = false;
  channel.warmup = false;

  std::mt19937_64 rng(7 + pattern);
  std::uniform_real_distribution<double> uniform(0, 1);
  auto random_block = [&rng]() {
    return (rng() % (1ull << 36)) & ~63ull;
  };
  uint64_t stream = random_block();

  struct arrival {
    uint64_t address;
    bool is_write;
  };
  std::deque<arrival> waiting;
  std::deque<champsim::response> responses;
  std::unordered_map<uint64_t, long> entered; // the reads in the queue
  std::size_t writes_queued = 0;

  auto enqueue = [&](DRAM_CHANNEL::queue_type& queue, uint64_t address, bool is_read) {
    auto entry = std::find_if(std::begin(queue), std::end(queue), [](const auto& x) { return !x.has_value(); });
    if (entry == std::end(queue)) {
      return false;
    }
    champsim::request request;
    request.address = champsim::address{address};
    *entry = DRAM_CHANNEL::request_type{request};
    (*entry)->forward_checked = true;
    (*entry)->ready_time = channel.current_time;
    if (is_read) {
      (*entry)->to_return = {&responses};
    }
    return true;
  };

  long transfers = 0, reads = 0, latency = 0, fastest = 1l << 40, distance = 1l << 40, last_transfer = -1;
  for (long now = 0; now < cycles; ++now) {
    if (now == warmup) {
      transfers = reads = latency = 0;
    }

    if (uniform(rng) < load / burst && std::size(waiting) < 4) {
      const bool is_write = pattern == 2 && uniform(rng) < 1.0 / 3;
      waiting.push_back({pattern == 0 ? (stream += 64) : random_block(), is_write});
    }
    while (!std::empty(waiting)) {
      const auto [address, is_write] = waiting.front();
      if (!entered.count(address)) {
        if (!enqueue(is_write ? channel.WQ : channel.RQ, address, !is_write)) {
          break;
        }
        if (is_write) {
          ++writes_queued;
        } else {
          entered[address] = now;
        }
      }
      waiting.pop_front();
    }

    channel._operate();

    long finished = 0;
    for (; !std::empty(responses); responses.pop_front(), ++finished) {
      const auto it = entered.find(responses.front().address.to<uint64_t>());
      const long time = now - it->second;
      entered.erase(it);
      latency += time;
      fastest = std::min(fastest, time);
      ++reads;
    }
    const auto writes_left = static_cast<std::size_t>(std::count_if(std::begin(channel.WQ), std::end(channel.WQ), [](const auto& x) { return x.has_value(); }));
    finished += static_cast<long>(writes_queued - writes_left);
    writes_queued = writes_left;

    if (finished > 0) {
      if (last_transfer >= 0) {
        distance = std::min(distance, finished > 1 ? 0 : now - last_transfer);
      }
      last_transfer = now;
      transfers += finished;
    }
  }

  const double ns = static_cast<double>(cycles - warmup) * ns_per_cycle;
  std::printf("%d,%.3f,%.3f,%.2f,%ld,%ld,%ld\n", pattern, load, static_cast<double>(transfers * 64) / ns,
              static_cast<double>(latency) * ns_per_cycle / static_cast<double>(reads), fastest, distance, transfers);
}
