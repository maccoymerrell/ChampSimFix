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

#ifndef CHRONO_H
#define CHRONO_H

#include <cstdint>
#include <cstdlib>
#include <limits>
#include <ratio>
#include <string_view>
#include <type_traits>
#include <fmt/core.h>

namespace champsim
{
namespace chrono
{
// The unit every time is counted in: a femtosecond, of which a signed 64-bit count spans about 2.6 simulated hours.
using base_unit = std::femto;

/**
 * A length of simulated time, held as an exact count of ``base_unit``.
 * The units are views of that count: they convert to each other without loss, and only ``to()`` yields a number.
 *
 * \tparam Period A specialization of ``std::ratio`` that represents the unit as a fraction of a second.
 */
template <typename Period>
class duration
{
public:
  using rep = std::int64_t;
  using period = typename Period::type;
  constexpr static rep base_per_unit{std::ratio_divide<Period, base_unit>::num};
  static_assert(std::ratio_divide<Period, base_unit>::den == 1, "a unit is a whole number of base units");

private:
  rep m_base{};

  template <typename Period2>
  friend class duration;

public:
  constexpr duration() = default;

  /**
   * Construct the given number of this unit. A fractional number is kept to the nearest ``base_unit``.
   */
  template <typename T, typename = std::enable_if_t<std::is_arithmetic_v<T>>>
  constexpr explicit duration(T count) : m_base(base_per_unit)
  {
    *this *= count;
  }

  /**
   * Implicitly convert between units.
   */
  template <typename Period2>
  constexpr duration(duration<Period2> other) : m_base(other.m_base)
  {
  }

  /**
   * The value as a number of this unit: truncated toward zero for an integral ``T``, exact for a floating-point ``T``.
   */
  template <typename T>
  constexpr T to() const
  {
    if constexpr (std::is_integral_v<T>)
      return static_cast<T>(m_base / base_per_unit);
    else
      return static_cast<T>(static_cast<double>(m_base) / static_cast<double>(base_per_unit));
  }

  constexpr static duration zero() { return {}; }

  constexpr static duration max()
  {
    duration retval{};
    retval.m_base = std::numeric_limits<rep>::max();
    return retval;
  }

  constexpr duration& operator+=(duration other)
  {
    m_base += other.m_base;
    return *this;
  }

  constexpr duration& operator-=(duration other)
  {
    m_base -= other.m_base;
    return *this;
  }

  template <typename T, typename = std::enable_if_t<std::is_arithmetic_v<T>>>
  constexpr duration& operator*=(T factor)
  {
    if constexpr (std::is_integral_v<T>) {
      m_base *= static_cast<rep>(factor);
    } else {
      const auto scaled = static_cast<T>(m_base) * factor;
      m_base = static_cast<rep>(scaled + (scaled < 0 ? T{-0.5} : T{0.5}));
    }
    return *this;
  }

  constexpr duration& operator/=(rep divisor)
  {
    m_base /= divisor;
    return *this;
  }

  constexpr duration& operator%=(duration other)
  {
    m_base %= other.m_base;
    return *this;
  }

  constexpr rep operator/(duration other) const { return m_base / other.m_base; }

  constexpr bool operator==(duration other) const { return m_base == other.m_base; }
  constexpr bool operator!=(duration other) const { return m_base != other.m_base; }
  constexpr bool operator<(duration other) const { return m_base < other.m_base; }
  constexpr bool operator<=(duration other) const { return m_base <= other.m_base; }
  constexpr bool operator>(duration other) const { return m_base > other.m_base; }
  constexpr bool operator>=(duration other) const { return m_base >= other.m_base; }
};

using picoseconds = duration<std::pico>;
using nanoseconds = duration<std::nano>;
using microseconds = duration<std::micro>;
using milliseconds = duration<std::milli>;
using seconds = duration<std::ratio<1>>;

// The result of arithmetic on two units is in the finer of them
template <typename Period1, typename Period2>
using finer_duration = duration<std::conditional_t<std::ratio_less_v<Period1, Period2>, Period1, Period2>>;

template <typename Period1, typename Period2>
constexpr auto operator+(duration<Period1> lhs, duration<Period2> rhs)
{
  return finer_duration<Period1, Period2>{lhs} += rhs;
}

template <typename Period1, typename Period2>
constexpr auto operator-(duration<Period1> lhs, duration<Period2> rhs)
{
  return finer_duration<Period1, Period2>{lhs} -= rhs;
}

template <typename Period1, typename Period2>
constexpr auto operator%(duration<Period1> lhs, duration<Period2> rhs)
{
  return finer_duration<Period1, Period2>{lhs} %= rhs;
}

template <typename Period, typename T, typename = std::enable_if_t<std::is_arithmetic_v<T>>>
constexpr auto operator*(duration<Period> lhs, T rhs)
{
  return lhs *= rhs;
}

template <typename Period, typename T, typename = std::enable_if_t<std::is_arithmetic_v<T>>>
constexpr auto operator*(T lhs, duration<Period> rhs)
{
  return rhs *= lhs;
}

template <typename Period, typename T, typename = std::enable_if_t<std::is_integral_v<T>>>
constexpr auto operator/(duration<Period> lhs, T rhs)
{
  return lhs /= static_cast<typename duration<Period>::rep>(rhs);
}

/**
 * A point in simulated time, held as the duration since the start of the simulation.
 */
class time_point
{
public:
  using duration = picoseconds;

  constexpr time_point() = default;
  constexpr explicit time_point(duration since_epoch) : m_since_epoch(since_epoch) {}

  constexpr duration time_since_epoch() const { return m_since_epoch; }
  constexpr static time_point max() { return time_point{duration::max()}; }

  constexpr time_point& operator+=(duration amount)
  {
    m_since_epoch += amount;
    return *this;
  }

  constexpr time_point& operator-=(duration amount)
  {
    m_since_epoch -= amount;
    return *this;
  }

  friend constexpr time_point operator+(time_point lhs, duration rhs) { return lhs += rhs; }
  friend constexpr time_point operator-(time_point lhs, duration rhs) { return lhs -= rhs; }
  friend constexpr duration operator-(time_point lhs, time_point rhs) { return lhs.m_since_epoch - rhs.m_since_epoch; }

  friend constexpr bool operator==(time_point lhs, time_point rhs) { return lhs.m_since_epoch == rhs.m_since_epoch; }
  friend constexpr bool operator!=(time_point lhs, time_point rhs) { return lhs.m_since_epoch != rhs.m_since_epoch; }
  friend constexpr bool operator<(time_point lhs, time_point rhs) { return lhs.m_since_epoch < rhs.m_since_epoch; }
  friend constexpr bool operator<=(time_point lhs, time_point rhs) { return lhs.m_since_epoch <= rhs.m_since_epoch; }
  friend constexpr bool operator>(time_point lhs, time_point rhs) { return lhs.m_since_epoch > rhs.m_since_epoch; }
  friend constexpr bool operator>=(time_point lhs, time_point rhs) { return lhs.m_since_epoch >= rhs.m_since_epoch; }

private:
  duration m_since_epoch{};
};

class clock
{
public:
  using duration = picoseconds;
  using time_point = champsim::chrono::time_point;
  using rep = typename duration::rep;
  using period = typename duration::period;

  constexpr static bool is_steady = false;
  // Inline: now() is read in every operable's catch-up loop every cycle.
  time_point now() const noexcept { return m_now; }
  void tick(duration amount)
  {
    if (amount > time_point::max() - m_now) {
      fmt::print("ERROR: the simulation passed {} simulated seconds, the most its clock can count\n",
                 seconds{time_point::max().time_since_epoch()}.to<double>());
      std::exit(-1);
    }
    m_now += amount;
  }

private:
  time_point m_now{};
};
} // namespace chrono
} // namespace champsim

template <typename Period>
struct fmt::formatter<champsim::chrono::duration<Period>> {
  constexpr auto parse(format_parse_context& ctx) -> format_parse_context::iterator { return ctx.begin(); }

  auto format(const champsim::chrono::duration<Period>& val, format_context& ctx) const -> format_context::iterator
  {
    constexpr std::string_view suffix = std::ratio_equal_v<Period, std::pico>    ? "ps"
                                        : std::ratio_equal_v<Period, std::nano>  ? "ns"
                                        : std::ratio_equal_v<Period, std::micro> ? "µs"
                                        : std::ratio_equal_v<Period, std::milli> ? "ms"
                                                                                 : "s";
    return fmt::format_to(ctx.out(), "{}{}", val.template to<double>(), suffix);
  }
};

#endif
