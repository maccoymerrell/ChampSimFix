/*
 *    Copyright 2023 The ChampSim Contributors
 *
 * Licensed under the Apache License, Version 2.0 (the "License");
 * you may not use this file except in compliance with the License.
 * You may obtain a copy of the License at
 *
 * http://www.apache.org/licenses/LICENSE-2.0
 *
 * Unless required by applicable law or agreed to in writing, software
 * distributed under the License is distributed on an "AS IS" BASIS,
 * WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
 * See the License for the specific language governing permissions and
 * limitations under the License.
 */

#include "dram_controller.h"

#include <algorithm>
#include <cfenv>
#include <cmath>
#include <string>
#include <vector>
#include <fmt/core.h>
#include <nlohmann/json.hpp>

#include "deadlock.h"
#include "instruction.h"
#include "json_stat_builder.h"
#include "util/bits.h" // for lg2, bitmask
#include "util/span.h"
#include "util/stat_format.h"
#include "util/units.h"

namespace
{
// How many channel widths make up a block. A channel is at least a byte wide and cannot be wider than a block.
auto widths_per_block(const champsim::modules::ModuleBuilder& builder, unsigned block_size, champsim::data::bytes channel_width)
{
  if (channel_width.count() < 1 || channel_width.count() > block_size) {
    builder.bad_parameter("channel_width", "must be at least one byte and not larger than block_size");
  }
  return block_size / channel_width.count();
}
} // namespace

MEMORY_CONTROLLER::MEMORY_CONTROLLER(champsim::modules::ModuleBuilder builder)
    : champsim::modules::memory_controller_module(builder.get_parameter<champsim::chrono::picoseconds>("mc_period")),
      queues(std::move(builder.get_parameter<std::vector<channel_type*>>("ul_channels"))),
      channel_width(builder.get_parameter<champsim::data::bytes>("channel_width")),
      block_size_(builder.get_parameter<unsigned>("block_size", true, 64u)),
      address_mapping(channel_width, widths_per_block(builder, block_size_, channel_width), builder.get_parameter<std::size_t>("channels"),
                      builder.get_parameter<std::size_t>("bankgroups"), builder.get_parameter<std::size_t>("banks"),
                      builder.get_parameter<std::size_t>("columns"), builder.get_parameter<std::size_t>("ranks"), builder.get_parameter<std::size_t>("rows")),
      data_bus_period(builder.get_parameter<champsim::chrono::picoseconds>("dbus_period"))
{
  if (data_bus_period <= champsim::chrono::picoseconds::zero()) {
    builder.bad_parameter("dbus_period", "must be positive");
  }
  // A size is a signed 64-bit count of bytes; 2^62 leaves a factor of two between the memory's size and the largest count.
  constexpr std::size_t max_size_bits = 62;
  if (address_mapping.address_slicer.bit_size() > max_size_bits) {
    builder.bad_parameter("channels", fmt::format("together with ranks, bankgroups, banks, rows and columns addresses more than 2^{} bytes", max_size_bits));
  }
  for (const auto* at_least_one : {"refreshes_per_period", "rq_size", "wq_size"}) {
    if (builder.get_parameter<std::size_t>(at_least_one) < 1) {
      builder.bad_parameter(at_least_one, "must be at least 1");
    }
  }
  auto num_channels = address_mapping.channels();
  for (std::size_t i{0}; i < num_channels; ++i) {
    channels.emplace_back(
        data_bus_period, builder.get_parameter<champsim::chrono::picoseconds>("mc_period"), builder.get_parameter<std::size_t>("n_rp"),
        builder.get_parameter<std::size_t>("n_rcd"), builder.get_parameter<std::size_t>("n_cas"), builder.get_parameter<std::size_t>("n_ras"),
        builder.get_parameter<champsim::chrono::microseconds>("refresh_period"), builder.get_parameter<std::size_t>("refreshes_per_period"),
        channel_width, builder.get_parameter<std::size_t>("rq_size"), builder.get_parameter<std::size_t>("wq_size"), address_mapping);
    if (channels.back().tREF <= champsim::chrono::clock::duration::zero()) {
      builder.bad_parameter("refresh_period", "must be at least one microsecond for each of the refreshes_per_period");
    }
  }
}

DRAM_CHANNEL::DRAM_CHANNEL(champsim::chrono::picoseconds dbus_period, champsim::chrono::picoseconds mc_period, std::size_t n_rp, std::size_t n_rcd,
                           std::size_t n_cas, std::size_t n_ras, champsim::chrono::microseconds refresh_period, std::size_t refreshes_per_period,
                           champsim::data::bytes width, std::size_t rq_size, std::size_t wq_size, DRAM_ADDRESS_MAPPING addr_mapper)
    : champsim::operable(mc_period), address_mapping(addr_mapper), WQ{wq_size}, RQ{rq_size}, channel_width(width),
      DRAM_ROWS_PER_REFRESH(address_mapping.rows() / refreshes_per_period), tRP(n_rp * mc_period), tRCD(n_rcd * mc_period), tCAS(n_cas * mc_period),
      tRAS(n_ras * mc_period), tREF(refresh_period / refreshes_per_period),
      tRFC(std::chrono::duration_cast<champsim::chrono::clock::duration>(
          std::sqrt(champsim::data::bits_per_byte * (double)champsim::data::gibibytes{density()}.count()) * mc_period * n_ras)),
      DRAM_DBUS_TURN_AROUND_TIME(tRAS),
      DRAM_DBUS_RETURN_TIME(std::chrono::duration_cast<champsim::chrono::clock::duration>(dbus_period * address_mapping.prefetch_size)),
      DRAM_DBUS_BANKGROUP_STALL(
          std::chrono::duration_cast<champsim::chrono::clock::duration>((dbus_period * std::max(address_mapping.prefetch_size / 3, std::size_t{1})))),
      data_bus_period(dbus_period)
{
  request_array_type br(address_mapping.ranks() * address_mapping.banks() * address_mapping.bankgroups());
  bank_request = br;
  active_request = std::end(bank_request);
  write_high_wm_ = (std::size(WQ) * 7) >> 3; // 7/8th
  write_low_wm_ = (std::size(WQ) * 6) >> 3;  // 6/8th
}

DRAM_ADDRESS_MAPPING::DRAM_ADDRESS_MAPPING(champsim::data::bytes channel_width_, std::size_t pref_size_, std::size_t channels_, std::size_t bankgroups_,
                                           std::size_t banks_, std::size_t columns_, std::size_t ranks_, std::size_t rows_)
    : address_slicer(make_slicer(channel_width_, pref_size_, channels_, bankgroups_, banks_, columns_, ranks_, rows_)), prefetch_size(pref_size_)
{
  // assert prefetch size is not zero
  assert(prefetch_size != 0);
  // burst size well-formed: channel_width * prefetch_size is a power of 2
  assert(champsim::is_power_of_2(channel_width_.count() * prefetch_size));

  // mapping sanity check
  assert(columns() >= 1 && columns() == columns_);
  assert(rows() >= 1 && rows() == rows_);
  assert(banks() >= 1 && banks() == banks_);
  assert(bankgroups() >= 1 && bankgroups() == bankgroups_);
  assert(ranks() >= 1 && ranks() == ranks_);
  assert(channels() >= 1 && channels() == channels_);
}

auto DRAM_ADDRESS_MAPPING::make_slicer(champsim::data::bytes channel_width, std::size_t pref_size, std::size_t channels, std::size_t bankgroups,
                                       std::size_t banks, std::size_t columns, std::size_t ranks, std::size_t rows) -> slicer_type
{
  std::array<std::size_t, slicer_type::size()> params{};
  params.at(SLICER_ROW_IDX) = rows;
  params.at(SLICER_COLUMN_IDX) = columns / pref_size;
  params.at(SLICER_RANK_IDX) = ranks;
  params.at(SLICER_BANK_IDX) = banks;
  params.at(SLICER_BANKGROUP_IDX) = bankgroups;
  params.at(SLICER_CHANNEL_IDX) = channels;
  params.at(SLICER_OFFSET_IDX) = channel_width.count() * pref_size;
  return std::apply([](auto... p) { return champsim::make_contiguous_extent_set(0, champsim::lg2(p)...); }, params);
}

long MEMORY_CONTROLLER::operate()
{
  long progress{0};

  initiate_requests();

  for (auto& channel : channels) {
    progress += channel._operate();
  }

  return progress;
}

long MEMORY_CONTROLLER::poll_cycle()
{
  // Skippable only when no upper channel has a waiting request and no DRAM channel has pending/timer-due work (bank, dbus, due refresh, unsettled
  // write mode). Skip at most 1 cycle: work can arrive on the uppers any cycle.
  const bool uppers_idle = std::all_of(std::cbegin(queues), std::cend(queues),
                                       [](auto* ul) { return std::empty(ul->get_rq()) && std::empty(ul->get_wq()) && std::empty(ul->get_pq()); });
  if (!uppers_idle) {
    return 0;
  }
  // Channels are parent-ticked and lag one period behind this controller's current_time; probe them at the time they would reach.
  const bool channels_idle =
      std::all_of(std::cbegin(channels), std::cend(channels), [](const auto& chan) { return !chan.would_do_work_at(chan.current_time + chan.clock_period); });
  if (!channels_idle) {
    return 0;
  }

  // Keep the parent-ticked channels' clocks in lockstep across the skipped cycle, or their refresh timers and timestamps fall permanently behind.
  for (auto& channel : channels) {
    channel.current_time += channel.clock_period;
  }
  return 1;
}

bool DRAM_CHANNEL::would_do_work_at(champsim::chrono::clock::time_point t) const
{
  // A due refresh mutates bank state and counts progress.
  if (t >= last_refresh + tREF) {
    return true;
  }
  // An unsettled write burst: swap_write_mode() flips to read mode next operated cycle even with empty queues, so run it for real to land the
  // turn-around penalty on time.
  if (write_mode) {
    return true;
  }
  // Any bank or data-bus activity in flight.
  if (active_request != std::cend(bank_request) || valid_bank_count > 0 || refresh_pending_banks > 0) {
    return true;
  }
  // Any queued request.
  return rq_occupancy_ct > 0 || wq_occupancy_ct > 0;
}

long DRAM_CHANNEL::operate()
{
  long progress{0};

  if (is_warmup()) {
    if (rq_occupancy_ct > 0) {
      for (auto& entry : RQ) {
        if (entry.has_value()) {
          response_type response{entry->address, entry->v_address, entry->data, entry->pf_metadata, entry->instr_depend_on_me, entry->origin};
          for (auto* ret : entry.value().to_return) {
            ret->push_back_grow(response);
          }

          ++progress;
          if (!entry->forward_checked) {
            --rq_unchecked_ct;
          }
          entry.reset();
          --rq_occupancy_ct;
        }
      }
    }

    if (wq_occupancy_ct > 0) {
      for (auto& entry : WQ) {
        if (entry.has_value()) {
          ++progress;
          if (!entry->forward_checked) {
            --wq_unchecked_ct;
          }
          --wq_occupancy_ct;
        }
        entry.reset();
      }
    }
  }

  check_write_collision();
  check_read_collision();
  progress += finish_dbus_request();
  swap_write_mode();
  schedule_refresh();
  progress += populate_dbus();
  // With the active queue empty, schedule_packet's scan selects nothing and service_packet no-ops — skip both.
  if ((write_mode ? wq_occupancy_ct : rq_occupancy_ct) > 0) {
    progress += service_packet(schedule_packet());
  }

  // Timer-scheduled work in flight — an active data-bus transfer, or a bank busy/mid-refresh — does
  // no request work this cycle but is liveness, not a stall. Report it as progress so a stalled-but-
  // waiting system (e.g. behind a refresh) is not flagged as deadlocked.
  if (progress == 0 && (active_request != std::cend(bank_request) || std::any_of(std::cbegin(bank_request), std::cend(bank_request), [](const auto& b_req) {
                          return b_req.valid || b_req.need_refresh || b_req.under_refresh;
                        }))) {
    progress = 1;
  }

  return progress;
}

long DRAM_CHANNEL::finish_dbus_request()
{
  long progress{0};

  if (active_request != std::end(bank_request) && active_request->ready_time <= current_time) {
    response_type response{active_request->pkt->value().address,     active_request->pkt->value().v_address,          active_request->pkt->value().data,
                           active_request->pkt->value().pf_metadata, active_request->pkt->value().instr_depend_on_me, active_request->pkt->value().origin};
    for (auto* ret : active_request->pkt->value().to_return) {
      ret->push_back_grow(response);
    }

    active_request->valid = false;
    --valid_bank_count;

    if (active_request->pkt->has_value() && !active_request->pkt->value().forward_checked) {
      // scheduled entries are always checked; defensive for injected state
      (active_request->pkt_is_write ? wq_unchecked_ct : rq_unchecked_ct)--;
    }
    active_request->pkt->reset();
    (active_request->pkt_is_write ? wq_occupancy_ct : rq_occupancy_ct)--;
    active_request = std::end(bank_request);
    ++progress;
  }

  return progress;
}

void DRAM_CHANNEL::schedule_refresh()
{
  bool schedule_refresh = current_time >= last_refresh + tREF;

  // With no refresh due and none pending, the bank loop below is a provable no-op.
  if (!schedule_refresh && refresh_pending_banks == 0) {
    return;
  }
  // if so, record stats
  if (schedule_refresh) {
    last_refresh = current_time;
    refresh_row += DRAM_ROWS_PER_REFRESH;
    sim_stats.refresh_cycles++;
    if (refresh_row >= address_mapping.rows())
      refresh_row -= address_mapping.rows();
  }

  // Handle refreshes per bank. A refresh services no request, but operate() still reports it as
  // progress (a busy/mid-refresh bank is liveness), so a system stalled behind one is not deadlocked.
  for (auto& b_req : bank_request) {
    // refresh is now needed for this bank
    if (schedule_refresh) {
      if (!b_req.need_refresh && !b_req.under_refresh) {
        ++refresh_pending_banks;
      }
      b_req.need_refresh = true;
    }
    // refresh is being scheduled for this bank
    if (b_req.need_refresh && !b_req.valid) {
      b_req.ready_time = current_time + tRFC;
      b_req.need_refresh = false;
      b_req.under_refresh = true;
    }
    // refresh is done for this bank
    else if (b_req.under_refresh && b_req.ready_time <= current_time) {
      b_req.under_refresh = false;
      b_req.open_row.reset();
      if (!b_req.need_refresh) {
        --refresh_pending_banks;
      }
    }
  }
}

void DRAM_CHANNEL::swap_write_mode()
{
  // these values control when to send out a burst of writes
  const std::size_t DRAM_WRITE_HIGH_WM = write_high_wm_; // 7/8th
  const std::size_t DRAM_WRITE_LOW_WM = write_low_wm_;   // 6/8th
  // const std::size_t MIN_DRAM_WRITES_PER_SWITCH = ((std::size(WQ) * 1) >> 2); // 1/4

  // Check queue occupancy
  auto wq_occu = static_cast<std::size_t>(wq_occupancy_ct);
  auto rq_occu = static_cast<std::size_t>(rq_occupancy_ct);

  // Change modes if the queues are unbalanced
  if ((!write_mode && (wq_occu >= DRAM_WRITE_HIGH_WM || (rq_occu == 0 && wq_occu > 0)))
      || (write_mode && (wq_occu == 0 || (rq_occu > 0 && wq_occu < DRAM_WRITE_LOW_WM)))) {
    // Reset scheduled requests
    for (auto it = std::begin(bank_request); it != std::end(bank_request); ++it) {
      // Leave active request on the data bus
      if (it != active_request && it->valid) {
        // Leave rows charged
        if (it->ready_time < (current_time + tCAS)) {
          it->open_row.reset();
        }

        // This bank is ready for another DRAM request
        it->valid = false;
        --valid_bank_count;
        it->pkt->value().scheduled = false;
        it->pkt->value().ready_time = current_time;
      }
    }

    // Add data bus turn-around time
    if (active_request != std::end(bank_request)) {
      dbus_cycle_available = active_request->ready_time + DRAM_DBUS_TURN_AROUND_TIME; // After ongoing finish
    } else {
      dbus_cycle_available = current_time + DRAM_DBUS_TURN_AROUND_TIME;
    }

    // Invert the mode
    write_mode = !write_mode;
  }
}

// Look for requests to put on the bus
long DRAM_CHANNEL::populate_dbus()
{
  long progress{0};

  // With no valid bank request the min_element scan finds nothing; skip the walk.
  if (valid_bank_count == 0) {
    return progress;
  }

  auto iter_next_process = std::min_element(std::begin(bank_request), std::end(bank_request),
                                            [](const auto& lhs, const auto& rhs) { return lhs.valid && (!rhs.valid || lhs.ready_time < rhs.ready_time); });
  if (iter_next_process->valid && iter_next_process->ready_time <= current_time) {
    if (active_request == std::end(bank_request) && dbus_cycle_available <= current_time) {
      // Bus is available
      // Put this request on the data bus

      // get which bankgroup we are in
      auto op_bankgroup = iter_next_process->pkt->value().bankgroup_req_idx;
      auto bankgroup_ready_time = bankgroup_readytime[op_bankgroup];

      active_request = iter_next_process;

      // set return time. Incur penalty if bankgroup is on cooldown
      if (bankgroup_ready_time > current_time)
        active_request->ready_time = bankgroup_ready_time + DRAM_DBUS_RETURN_TIME;
      else
        active_request->ready_time = current_time + DRAM_DBUS_RETURN_TIME;

      // set when bankgroup dbus will be next ready
      bankgroup_readytime[op_bankgroup] = current_time + DRAM_DBUS_RETURN_TIME + DRAM_DBUS_BANKGROUP_STALL;

      if (iter_next_process->row_buffer_hit) {
        if (write_mode) {
          ++sim_stats.WQ_ROW_BUFFER_HIT;
        } else {
          ++sim_stats.RQ_ROW_BUFFER_HIT;
        }
      } else if (write_mode) {
        ++sim_stats.WQ_ROW_BUFFER_MISS;
      } else {
        ++sim_stats.RQ_ROW_BUFFER_MISS;
      }

      ++progress;
    } else {
      // Bus is congested
      if (active_request != std::end(bank_request)) {
        sim_stats.dbus_cycle_congested += (active_request->ready_time - current_time) / data_bus_period;
      } else {
        sim_stats.dbus_cycle_congested += (dbus_cycle_available - current_time) / data_bus_period;
      }
      ++sim_stats.dbus_count_congested;
    }
  }

  return progress;
}

std::size_t DRAM_CHANNEL::bank_request_index(champsim::address addr) const
{
  auto op_bank = address_mapping.get_bank(addr);

  return (bankgroup_request_index(addr) * address_mapping.banks() + op_bank);
}

std::size_t DRAM_CHANNEL::bankgroup_request_index(champsim::address addr) const
{
  auto op_rank = address_mapping.get_rank(addr);
  auto op_bankgroup = address_mapping.get_bankgroup(addr);

  return (op_rank * address_mapping.bankgroups() + op_bankgroup);
}

// Look for queued packets that have not been scheduled
DRAM_CHANNEL::queue_type::iterator DRAM_CHANNEL::schedule_packet()
{
  // Look for queued packets that have not been scheduled
  // prioritize packets that are ready to execute, bank is free
  auto next_schedule = [this](const auto& lhs, const auto& rhs) {
    if (!(rhs.has_value() && !rhs.value().scheduled)) {
      return true;
    }
    if (!(lhs.has_value() && !lhs.value().scheduled)) {
      return false;
    }

    auto lop_idx = lhs.value().bank_req_idx;
    auto rop_idx = rhs.value().bank_req_idx;
    auto rready = !this->bank_request[rop_idx].valid;
    auto lready = !this->bank_request[lop_idx].valid;
    return (rready == lready) ? lhs.value().ready_time <= rhs.value().ready_time : lready;
  };
  queue_type::iterator iter_next_schedule;
  if (write_mode) {
    iter_next_schedule = std::min_element(std::begin(WQ), std::end(WQ), next_schedule);
  } else {
    iter_next_schedule = std::min_element(std::begin(RQ), std::end(RQ), next_schedule);
  }
  return (iter_next_schedule);
}

long DRAM_CHANNEL::service_packet(DRAM_CHANNEL::queue_type::iterator pkt)
{
  long progress{0};
  if (pkt->has_value() && pkt->value().ready_time <= current_time) {
    auto op_row = pkt->value().row_idx;
    auto op_idx = pkt->value().bank_req_idx;

    if (!bank_request[op_idx].valid && !bank_request[op_idx].under_refresh) {
      bool row_buffer_hit = (bank_request[op_idx].open_row.has_value() && *(bank_request[op_idx].open_row) == op_row);

      // this bank is now busy
      auto row_charge_delay = champsim::chrono::clock::duration{bank_request[op_idx].open_row.has_value() ? tRP + tRCD : tRCD};
      if (bank_request[op_idx].need_refresh) {
        // Unreachable after schedule_refresh ran this cycle; kept for counter integrity under any call order.
        --refresh_pending_banks; // LCOV_EXCL_LINE
      }
      bank_request[op_idx] = {true,  row_buffer_hit,        false,
                              false, std::optional{op_row}, current_time + tCAS + (row_buffer_hit ? champsim::chrono::clock::duration{} : row_charge_delay),
                              pkt};
      bank_request[op_idx].pkt_is_write = write_mode;
      ++valid_bank_count;
      pkt->value().scheduled = true;
      pkt->value().ready_time = champsim::chrono::clock::time_point::max();

      ++progress;
    }
  }

  return progress;
}

void MEMORY_CONTROLLER::initialize()
{
  using namespace champsim::data::data_literals;
  using namespace std::literals::chrono_literals;
  auto sz = this->size();
  if (champsim::data::gibibytes gb_sz{sz}; gb_sz > 1_GiB) {
    fmt::print("Off-chip DRAM Size: {}", gb_sz);
  } else if (champsim::data::mebibytes mb_sz{sz}; mb_sz > 1_MiB) {
    fmt::print("Off-chip DRAM Size: {}", mb_sz);
  } else if (champsim::data::kibibytes kb_sz{sz}; kb_sz > 1_kiB) {
    fmt::print("Off-chip DRAM Size: {}", kb_sz);
  } else {
    fmt::print("Off-chip DRAM Size: {}", sz);
  }
  fmt::print(" Channels: {} Width: {}-bit Data Rate: {} MT/s\n", std::size(channels), champsim::data::bits_per_byte * channel_width.count(),
             1us / (data_bus_period));
}

void DRAM_CHANNEL::initialize() {}

void MEMORY_CONTROLLER::begin_phase(bool warmup)
{
  std::size_t chan_idx = 0;
  for (auto& chan : channels) {
    DRAM_CHANNEL::stats_type new_stats;
    new_stats.name = "Channel " + std::to_string(chan_idx++);
    chan.sim_stats = new_stats;
    chan._begin_phase(warmup);
  }

  for (auto* ul : queues) {
    channel_type::stats_type ul_new_sim_stats;
    ul->get_sim_stats() = ul_new_sim_stats;
  }
}

void DRAM_CHANNEL::begin_phase(bool warmup)
{
  if (warmup) {
    // Warmup answers every queued request at once, so nothing is left for a bank or the data bus to finish.
    // A request still queued when warmup ends has to be scheduled afresh.
    for (auto& b_req : bank_request) {
      b_req.valid = false;
    }
    active_request = std::end(bank_request);
    valid_bank_count = 0;
    for (auto* queue : {&RQ, &WQ}) {
      for (auto& entry : *queue) {
        if (entry.has_value() && entry->scheduled) {
          entry->scheduled = false;
          entry->ready_time = current_time;
        }
      }
    }
  }
}

void MEMORY_CONTROLLER::end_phase(champsim::stat_report& out)
{
  out.line("");
  out.line("DRAM Statistics");
  std::size_t i = 0;
  for (const auto& chan : channels) {
    out.line("");
    format_stats(chan.sim_stats, i++, out);
  }
}

bool DRAM_ADDRESS_MAPPING::is_collision(champsim::address a, champsim::address b) const
{
  // collision if everything but offset matches
  champsim::data::bits offset_bits = champsim::data::bits{champsim::size(get<SLICER_OFFSET_IDX>(address_slicer))};
  return (a.slice_upper(offset_bits) == b.slice_upper(offset_bits));
}

void DRAM_CHANNEL::check_write_collision()
{
  // Only unchecked entries do anything in this pass
  if (wq_unchecked_ct == 0) {
    return;
  }
  for (auto wq_it = std::begin(WQ); wq_it != std::end(WQ); ++wq_it) {
    if (wq_it->has_value() && !wq_it->value().forward_checked) {
      auto checker = [addr_map = address_mapping, check_val = wq_it->value().address](const auto& pkt) {
        return pkt.has_value() && addr_map.is_collision(pkt.value().address, check_val);
      };

      auto found = std::find_if(std::begin(WQ), wq_it, checker); // Forward check
      if (found == wq_it) {
        found = std::find_if(std::next(wq_it), std::end(WQ), checker); // Backward check
      }

      if (found != std::end(WQ)) {
        wq_it->reset();
        --wq_occupancy_ct;
      } else {
        wq_it->value().forward_checked = true;
      }
      --wq_unchecked_ct;
    }
  }
}

void DRAM_CHANNEL::check_read_collision()
{
  // Only unchecked entries do anything in this pass
  if (rq_unchecked_ct == 0) {
    return;
  }
  for (auto rq_it = std::begin(RQ); rq_it != std::end(RQ); ++rq_it) {
    if (rq_it->has_value() && !rq_it->value().forward_checked) {
      auto checker = [addr_map = address_mapping, check_val = rq_it->value().address](const auto& x) {
        return x.has_value() && addr_map.is_collision(x.value().address, check_val);
      };
      // write forward
      if (auto wq_it = std::find_if(std::begin(WQ), std::end(WQ), checker); wq_it != std::end(WQ)) {
        response_type response{rq_it->value().address,     rq_it->value().v_address,          wq_it->value().data,
                               rq_it->value().pf_metadata, rq_it->value().instr_depend_on_me, rq_it->value().origin};
        for (auto* ret : rq_it->value().to_return) {
          ret->push_back_grow(response);
        }

        rq_it->reset();
        --rq_occupancy_ct;
        --rq_unchecked_ct;

      }
      // backwards check
      else if (auto found = std::find_if(std::begin(RQ), rq_it, checker); found != rq_it) {
        auto instr_copy = std::move(found->value().instr_depend_on_me);
        auto ret_copy = std::move(found->value().to_return);

        std::set_union(std::begin(instr_copy), std::end(instr_copy), std::begin(rq_it->value().instr_depend_on_me), std::end(rq_it->value().instr_depend_on_me),
                       std::back_inserter(found->value().instr_depend_on_me));
        std::set_union(std::begin(ret_copy), std::end(ret_copy), std::begin(rq_it->value().to_return), std::end(rq_it->value().to_return),
                       std::back_inserter(found->value().to_return));

        rq_it->reset();
        --rq_occupancy_ct;
        --rq_unchecked_ct;

      }
      // forwards check
      else if (found = std::find_if(std::next(rq_it), std::end(RQ), checker); found != std::end(RQ)) {
        auto instr_copy = std::move(found->value().instr_depend_on_me);
        auto ret_copy = std::move(found->value().to_return);

        std::set_union(std::begin(instr_copy), std::end(instr_copy), std::begin(rq_it->value().instr_depend_on_me), std::end(rq_it->value().instr_depend_on_me),
                       std::back_inserter(found->value().instr_depend_on_me));
        std::set_union(std::begin(ret_copy), std::end(ret_copy), std::begin(rq_it->value().to_return), std::end(rq_it->value().to_return),
                       std::back_inserter(found->value().to_return));

        rq_it->reset();
        --rq_occupancy_ct;
        --rq_unchecked_ct;
      } else {
        rq_it->value().forward_checked = true;
        --rq_unchecked_ct;
      }
    }
  }
}

void MEMORY_CONTROLLER::initiate_requests()
{
  // Initiate read requests
  for (auto* ul : queues) {
    for (auto q : {std::ref(ul->get_rq()), std::ref(ul->get_pq())}) {
      auto [begin, end] = champsim::get_span_p(std::cbegin(q.get()), std::cend(q.get()), [ul, this](const auto& pkt) { return this->add_rq(pkt, ul); });
      q.get().erase(begin, end);
    }

    // Initiate write requests
    auto& wq = ul->get_wq();
    auto [wq_begin, wq_end] = champsim::get_span_p(std::cbegin(wq), std::cend(wq), [this](const auto& pkt) { return this->add_wq(pkt); });
    wq.erase(wq_begin, wq_end);
  }
}

DRAM_CHANNEL::request_type::request_type(const champsim::request& req)
    : pf_metadata(req.pf_metadata), address(req.address), v_address(req.address), data(req.data), instr_depend_on_me(req.instr_depend_on_me)
{
  origin = req.origin;
}

void DRAM_CHANNEL::resync_counters()
{
  auto occupied = [](const auto& entry) {
    return entry.has_value();
  };
  auto unchecked = [](const auto& entry) {
    return entry.has_value() && !entry->forward_checked;
  };
  rq_occupancy_ct = std::count_if(std::cbegin(RQ), std::cend(RQ), occupied);
  wq_occupancy_ct = std::count_if(std::cbegin(WQ), std::cend(WQ), occupied);
  rq_unchecked_ct = std::count_if(std::cbegin(RQ), std::cend(RQ), unchecked);
  wq_unchecked_ct = std::count_if(std::cbegin(WQ), std::cend(WQ), unchecked);
  valid_bank_count = std::count_if(std::cbegin(bank_request), std::cend(bank_request), [](const auto& b) { return b.valid; });
  refresh_pending_banks = std::count_if(std::cbegin(bank_request), std::cend(bank_request), [](const auto& b) { return b.need_refresh || b.under_refresh; });
}

bool DRAM_CHANNEL::insert_rq(request_type entry)
{
  if (auto rq_it = std::find_if_not(std::begin(RQ), std::end(RQ), [](const auto& pkt) { return pkt.has_value(); }); rq_it != std::end(RQ)) {
    entry.bank_req_idx = bank_request_index(entry.address);
    entry.bankgroup_req_idx = bankgroup_request_index(entry.address);
    entry.row_idx = address_mapping.get_row(entry.address);
    ++rq_occupancy_ct;
    if (!entry.forward_checked) {
      ++rq_unchecked_ct;
    }
    *rq_it = std::move(entry);
    return true;
  }
  return false;
}

bool DRAM_CHANNEL::insert_wq(request_type entry)
{
  if (auto wq_it = std::find_if_not(std::begin(WQ), std::end(WQ), [](const auto& pkt) { return pkt.has_value(); }); wq_it != std::end(WQ)) {
    entry.bank_req_idx = bank_request_index(entry.address);
    entry.bankgroup_req_idx = bankgroup_request_index(entry.address);
    entry.row_idx = address_mapping.get_row(entry.address);
    ++wq_occupancy_ct;
    if (!entry.forward_checked) {
      ++wq_unchecked_ct;
    }
    *wq_it = std::move(entry);
    return true;
  }
  return false;
}

bool MEMORY_CONTROLLER::add_rq(const request_type& packet, champsim::modules::channel_module* ul)
{
  auto& channel = channels[address_mapping.get_channel(packet.address)];

  DRAM_CHANNEL::request_type entry{packet};
  entry.forward_checked = false;
  entry.scheduled = false;
  entry.ready_time = current_time;
  if (packet.response_requested)
    entry.to_return = {&ul->get_returned()};

  return channel.insert_rq(std::move(entry));
}

bool MEMORY_CONTROLLER::add_wq(const request_type& packet)
{
  auto& channel = channels[address_mapping.get_channel(packet.address)];

  DRAM_CHANNEL::request_type entry{packet};
  entry.forward_checked = false;
  entry.scheduled = false;
  entry.ready_time = current_time;

  if (channel.insert_wq(std::move(entry))) {
    return true;
  }

  ++channel.sim_stats.WQ_FULL;
  return false;
}

unsigned long DRAM_ADDRESS_MAPPING::swizzle_bits(champsim::address address, unsigned long segment_size, champsim::data::bits segment_offset,
                                                 unsigned long field, unsigned long field_bits) const
{
  champsim::address_slice row{get<SLICER_ROW_IDX>(address_slicer), address};
  unsigned long permute_field = field;

  // With one bank in one bank group there are no bits to permute, and a segment of no bits would never reach the end of the row
  if (segment_size == 0) {
    return permute_field;
  }
  for (champsim::dynamic_extent subextent{champsim::data::bits{0}, segment_size}; subextent.upper <= row.upper_extent();
       subextent = champsim::dynamic_extent{subextent.upper, segment_size}) {
    permute_field ^= row.slice(subextent).slice(champsim::dynamic_extent{segment_offset, field_bits}).to<unsigned long>();
  }
  return permute_field;
}

unsigned long DRAM_ADDRESS_MAPPING::get_channel(champsim::address address) const
{
  unsigned long channel = std::get<SLICER_CHANNEL_IDX>(address_slicer(address)).to<unsigned long>();
  // channel bits should be xor'd with each row bit
  unsigned long c_bits = champsim::size(get<SLICER_CHANNEL_IDX>(address_slicer));
  return (swizzle_bits(address, 1, champsim::data::bits{0}, channel, c_bits));
}
unsigned long DRAM_ADDRESS_MAPPING::get_rank(champsim::address address) const { return std::get<SLICER_RANK_IDX>(address_slicer(address)).to<unsigned long>(); }
unsigned long DRAM_ADDRESS_MAPPING::get_bankgroup(champsim::address address) const
{
  unsigned long bankgroup = std::get<SLICER_BANKGROUP_IDX>(address_slicer(address)).to<unsigned long>();

  unsigned long bg_bits = champsim::size(get<SLICER_BANKGROUP_IDX>(address_slicer));
  unsigned long bk_bits = champsim::size(get<SLICER_BANK_IDX>(address_slicer));
  return (swizzle_bits(address, bg_bits + bk_bits, champsim::data::bits{0}, bankgroup, bg_bits));
}
unsigned long DRAM_ADDRESS_MAPPING::get_bank(champsim::address address) const
{
  unsigned long bank = std::get<SLICER_BANK_IDX>(address_slicer(address)).to<unsigned long>();

  unsigned long bg_bits = champsim::size(get<SLICER_BANKGROUP_IDX>(address_slicer));
  unsigned long bk_bits = champsim::size(get<SLICER_BANK_IDX>(address_slicer));
  // bank bits should be xor'd with select row bits

  return (swizzle_bits(address, bg_bits + bk_bits, champsim::data::bits{bg_bits}, bank, bk_bits));
}
unsigned long DRAM_ADDRESS_MAPPING::get_row(champsim::address address) const { return std::get<SLICER_ROW_IDX>(address_slicer(address)).to<unsigned long>(); }
unsigned long DRAM_ADDRESS_MAPPING::get_column(champsim::address address) const
{
  return std::get<SLICER_COLUMN_IDX>(address_slicer(address)).to<unsigned long>();
}

champsim::data::bytes MEMORY_CONTROLLER::size() const { return champsim::data::bytes{(1ll << address_mapping.address_slicer.bit_size())}; }
champsim::data::bytes DRAM_CHANNEL::density() const
{
  return champsim::data::bytes{(long long)(address_mapping.rows() * address_mapping.columns() * address_mapping.banks() * address_mapping.bankgroups())};
}

std::size_t DRAM_ADDRESS_MAPPING::rows() const { return std::size_t{1} << champsim::size(get<SLICER_ROW_IDX>(address_slicer)); }
std::size_t DRAM_ADDRESS_MAPPING::columns() const { return prefetch_size << champsim::size(get<SLICER_COLUMN_IDX>(address_slicer)); }
std::size_t DRAM_ADDRESS_MAPPING::ranks() const { return std::size_t{1} << champsim::size(get<SLICER_RANK_IDX>(address_slicer)); }
std::size_t DRAM_ADDRESS_MAPPING::bankgroups() const { return std::size_t{1} << champsim::size(get<SLICER_BANKGROUP_IDX>(address_slicer)); }
std::size_t DRAM_ADDRESS_MAPPING::banks() const { return std::size_t{1} << champsim::size(get<SLICER_BANK_IDX>(address_slicer)); }
std::size_t DRAM_ADDRESS_MAPPING::channels() const { return std::size_t{1} << champsim::size(get<SLICER_CHANNEL_IDX>(address_slicer)); }
std::size_t DRAM_CHANNEL::bank_request_capacity() const { return std::size(bank_request); }
std::size_t DRAM_CHANNEL::bankgroup_request_capacity() const { return std::size(bankgroup_readytime); };

// LCOV_EXCL_START Exclude the following function from LCOV
void MEMORY_CONTROLLER::print_deadlock()
{
  int j = 0;
  for (auto& chan : channels) {
    fmt::print("DRAM Channel {}\n", j++);
    chan.print_deadlock();
  }
}

void DRAM_CHANNEL::print_deadlock()
{
  std::string_view q_writer{"address: {} forward_checked: {} scheduled: {}"};
  auto q_entry_pack = [](const auto& entry) {
    return std::tuple{entry->address, entry->forward_checked, entry->scheduled};
  };

  champsim::range_print_deadlock(RQ, "RQ", q_writer, q_entry_pack);
  champsim::range_print_deadlock(WQ, "WQ", q_writer, q_entry_pack);
}
// LCOV_EXCL_STOP

champsim::modules::memory_controller_module::stats_type MEMORY_CONTROLLER::get_sim_stats(std::size_t channel_no) const
{
  if (channel_no < std::size(channels)) {
    return channels[channel_no].sim_stats;
  } else {
    throw std::out_of_range("Channel number out of range");
  }
}

void champsim::modules::memory_controller_module::format_stats(const stats_type& stats, std::size_t channel_no, champsim::stat_report& out)
{
  out.line(fmt::format("{} RQ ROW_BUFFER_HIT: {:10}", stats.name, stats.RQ_ROW_BUFFER_HIT));
  out.line(fmt::format("  ROW_BUFFER_MISS: {:10}", stats.RQ_ROW_BUFFER_MISS));
  out.line(fmt::format("  AVG DBUS CONGESTED CYCLE: {}", champsim::print_ratio(stats.dbus_cycle_congested, stats.dbus_count_congested)));
  out.line(fmt::format("{} WQ ROW_BUFFER_HIT: {:10}", stats.name, stats.WQ_ROW_BUFFER_HIT));
  out.line(fmt::format("  ROW_BUFFER_MISS: {:10}", stats.WQ_ROW_BUFFER_MISS));
  out.line(fmt::format("  FULL: {:10}", stats.WQ_FULL));

  if (stats.refresh_cycles > 0)
    out.line(fmt::format("{} REFRESHES ISSUED: {:10}", stats.name, stats.refresh_cycles));
  else
    out.line(fmt::format("{} REFRESHES ISSUED: -", stats.name));

  auto b = out.json().group("channel " + std::to_string(channel_no));
  b.add("RQ ROW_BUFFER_HIT", stats.RQ_ROW_BUFFER_HIT)
      .add("RQ ROW_BUFFER_MISS", stats.RQ_ROW_BUFFER_MISS)
      .add("WQ ROW_BUFFER_HIT", stats.WQ_ROW_BUFFER_HIT)
      .add("WQ ROW_BUFFER_MISS", stats.WQ_ROW_BUFFER_MISS)
      .add("AVG DBUS CONGESTED CYCLE", std::ceil(stats.dbus_cycle_congested) / std::ceil(stats.dbus_count_congested))
      .add("REFRESHES ISSUED", stats.refresh_cycles);
}

champsim::modules::memory_controller_module::register_module<MEMORY_CONTROLLER> register_memory_controller_module("DEFAULT_MEMORY_CONTROLLER");