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

#ifndef UTIL_UNITS_H
#define UTIL_UNITS_H

#include <map>
#include <numeric>
#include <ratio>
#include <string_view>
#include <type_traits>
#include <fmt/core.h>
#include <fmt/ostream.h>

#include "bit_enum.h"
#include "ratio.h"
#include "to_underlying.h"

namespace champsim
{
namespace data
{
/**
 * The size of a byte
 */
inline constexpr unsigned bits_per_byte = 8;

/**
 * A class to represent data sizes as they are passed around the program.
 * The size is held as an exact number of bytes. The units are views of it: they convert to each other without loss, and only ``to()`` yields a number.
 *
 * \tparam Rep The type of the underlying number of bytes.
 * \tparam Unit A specialization of `std::ratio` that represents the multiple of a single byte.
 */
template <typename Rep, typename Unit>
class size
{
public:
  using rep = Rep;
  using unit = typename Unit::type;
  constexpr static auto byte_multiple{unit::num};

private:
  rep m_bytes{};

  template <typename Rep2, typename Unit2>
  friend class size;

  template <class Rep1, class Unit1, class Rep2, class Unit2>
  friend constexpr auto operator/(const size<Rep1, Unit1>& lhs, const size<Rep2, Unit2>& rhs);
  template <class Rep1, class Unit1, class Rep2, class Unit2>
  friend constexpr auto operator==(const size<Rep1, Unit1>& lhs, const size<Rep2, Unit2>& rhs);
  template <class Rep1, class Unit1, class Rep2, class Unit2>
  friend constexpr auto operator<(const size<Rep1, Unit1>& lhs, const size<Rep2, Unit2>& rhs);

public:
  size() = default;
  size(const size<Rep, Unit>& other) = default;
  size<Rep, Unit>& operator=(const size<Rep, Unit>& other) = default;

  /**
   * Construct the given number of this unit. A fractional number is kept to the whole byte.
   */
  template <typename T, typename = std::enable_if_t<std::is_arithmetic_v<T>>>
  constexpr explicit size(T other) : m_bytes(static_cast<rep>(other * static_cast<std::common_type_t<T, rep>>(byte_multiple)))
  {
  }

  /**
   * Implicitly convert between data sizes.
   *
   * This permits constructions like
   *
   * \code{.cpp}
   *     void func(champsim::data::kibibytes x);
   *     func(champsim::data::bytes{1024});
   * \endcode
   */
  template <typename Rep2, typename Unit2>
  constexpr size(const size<Rep2, Unit2>& other) : m_bytes(other.m_bytes)
  {
  }

  /**
   * The value as a number of this unit: truncated toward zero for an integral ``T``, exact for a floating-point ``T``.
   */
  template <typename T>
  constexpr T to() const
  {
    if constexpr (std::is_integral_v<T>)
      return static_cast<T>(m_bytes / byte_multiple);
    else
      return static_cast<T>(static_cast<double>(m_bytes) / static_cast<double>(byte_multiple));
  }

  constexpr size<Rep, Unit> operator+() const { return *this; }

  constexpr size<Rep, Unit> operator-() const { return size<Rep, Unit>{} -= *this; }

  constexpr size<Rep, Unit>& operator+=(const size<Rep, Unit>& other)
  {
    m_bytes += other.m_bytes;
    return *this;
  }

  constexpr size<Rep, Unit>& operator-=(const size<Rep, Unit>& other)
  {
    m_bytes -= other.m_bytes;
    return *this;
  }

  constexpr size<Rep, Unit>& operator*=(const rep& other)
  {
    m_bytes *= other;
    return *this;
  }

  constexpr size<Rep, Unit>& operator/=(const rep& other)
  {
    m_bytes /= other;
    return *this;
  }

  constexpr size<Rep, Unit>& operator%=(const rep& other)
  {
    m_bytes %= other * byte_multiple;
    return *this;
  }

  constexpr size<Rep, Unit>& operator%=(const size<Rep, Unit>& other)
  {
    m_bytes %= other.m_bytes;
    return *this;
  }
};

template <class Rep1, class Unit1, class Rep2, class Unit2>
auto constexpr operator+(const size<Rep1, Unit1>& lhs, const size<Rep2, Unit2>& rhs)
{
  using result_type = typename std::common_type<std::decay_t<decltype(lhs)>, std::decay_t<decltype(rhs)>>::type;
  result_type retval{lhs};
  retval += rhs;
  return retval;
}

template <class Rep1, class Unit1, class Rep2, class Unit2>
auto constexpr operator-(const size<Rep1, Unit1>& lhs, const size<Rep2, Unit2>& rhs)
{
  using result_type = typename std::common_type<std::decay_t<decltype(lhs)>, std::decay_t<decltype(rhs)>>::type;
  result_type retval{lhs};
  retval -= rhs;
  return retval;
}

template <class Rep1, class Unit1, class Rep2>
auto constexpr operator*(const size<Rep1, Unit1>& lhs, const Rep2& rhs)
{
  using result_type = size<typename std::common_type<Rep1, Rep2>::type, Unit1>;
  result_type retval{lhs};
  retval *= rhs;
  return retval;
}

template <class Rep1, class Rep2, class Unit2>
auto constexpr operator*(const Rep1& lhs, const size<Rep2, Unit2>& rhs)
{
  return rhs * lhs;
}

template <class Rep1, class Unit1, class Rep2>
auto constexpr operator/(const size<Rep1, Unit1>& lhs, const Rep2& rhs)
{
  using result_type = size<typename std::common_type<Rep1, Rep2>::type, Unit1>;
  result_type retval{lhs};
  retval /= rhs;
  return retval;
}

template <class Rep1, class Unit1, class Rep2, class Unit2>
auto constexpr operator/(const size<Rep1, Unit1>& lhs, const size<Rep2, Unit2>& rhs)
{
  return lhs.m_bytes / rhs.m_bytes;
}

template <class Rep1, class Unit1, class Rep2>
auto constexpr operator%(const size<Rep1, Unit1>& lhs, const Rep2& rhs)
{
  using result_type = size<typename std::common_type<Rep1, Rep2>::type, Unit1>;
  result_type retval{lhs};
  retval %= result_type{rhs};
  return retval;
}

template <class Rep1, class Unit1, class Rep2, class Unit2>
auto constexpr operator%(const size<Rep1, Unit1>& lhs, const size<Rep2, Unit2>& rhs)
{
  using result_type = typename std::common_type<std::decay_t<decltype(lhs)>, std::decay_t<decltype(rhs)>>::type;
  result_type retval{lhs};
  retval %= rhs;
  return retval;
}

template <class Rep1, class Unit1, class Rep2, class Unit2>
auto constexpr operator==(const size<Rep1, Unit1>& lhs, const size<Rep2, Unit2>& rhs)
{
  return lhs.m_bytes == rhs.m_bytes;
}

template <class Rep1, class Unit1, class Rep2, class Unit2>
auto constexpr operator!=(const size<Rep1, Unit1>& lhs, const size<Rep2, Unit2>& rhs)
{
  return !(lhs == rhs);
}

template <class Rep1, class Unit1, class Rep2, class Unit2>
auto constexpr operator<(const size<Rep1, Unit1>& lhs, const size<Rep2, Unit2>& rhs)
{
  return lhs.m_bytes < rhs.m_bytes;
}

template <class Rep1, class Unit1, class Rep2, class Unit2>
auto constexpr operator<=(const size<Rep1, Unit1>& lhs, const size<Rep2, Unit2>& rhs)
{
  return lhs < rhs || lhs == rhs;
}

template <class Rep1, class Unit1, class Rep2, class Unit2>
auto constexpr operator>(const size<Rep1, Unit1>& lhs, const size<Rep2, Unit2>& rhs)
{
  return !(lhs <= rhs);
}

template <class Rep1, class Unit1, class Rep2, class Unit2>
auto constexpr operator>=(const size<Rep1, Unit1>& lhs, const size<Rep2, Unit2>& rhs)
{
  return !(lhs < rhs);
}

/**
 * Provides a set of literals to the user.
 *
 *     1024_kiB => champsim::data::kibibytes{1024}
 */
namespace data_literals
{

/**
 * Specify a literal number of ``champsim::data::bits``.
 */
constexpr auto operator""_b(unsigned long long val) -> bits { return bits{val}; }

/**
 * Specify a literal number of ``champsim::data::bytes``.
 */
constexpr auto operator""_B(unsigned long long val) -> size<long long, std::ratio<1>> { return size<long long, std::ratio<1>>{static_cast<long long>(val)}; }

/**
 * Specify a literal number of ``champsim::data::kibibytes``.
 */
constexpr auto operator""_kiB(unsigned long long val) -> size<long long, kibi> { return size<long long, kibi>{static_cast<long long>(val)}; }

/**
 * Specify a literal number of ``champsim::data::mebibytes``.
 */
constexpr auto operator""_MiB(unsigned long long val) -> size<long long, mebi> { return size<long long, mebi>{static_cast<long long>(val)}; }

/**
 * Specify a literal number of ``champsim::data::gibibytes``.
 */
constexpr auto operator""_GiB(unsigned long long val) -> size<long long, gibi> { return size<long long, gibi>{static_cast<long long>(val)}; }

/**
 * Specify a literal number of ``champsim::data::tebibytes``.
 */
constexpr auto operator""_TiB(unsigned long long val) -> size<long long, tebi> { return size<long long, tebi>{static_cast<long long>(val)}; }
} // namespace data_literals
} // namespace data
} // namespace champsim

template <class Rep1, class Unit1, class Rep2, class Unit2>
struct std::common_type<champsim::data::size<Rep1, Unit1>, champsim::data::size<Rep2, Unit2>> {
  using type = champsim::data::size<typename std::common_type<Rep1, Rep2>::type,
                                    typename std::ratio<std::gcd(Unit1::num, Unit2::num), std::lcm(Unit1::den, Unit2::den)>::type>;
};

template <>
struct fmt::formatter<champsim::data::bits> : fmt::formatter<std::underlying_type_t<champsim::data::bits>> {
  auto format(const champsim::data::bits& val, format_context& ctx) const -> format_context::iterator
  {
    return fmt::formatter<std::underlying_type_t<champsim::data::bits>>::format(champsim::to_underlying(val), ctx);
  }
};

template <typename Rep, typename Unit>
struct fmt::formatter<champsim::data::size<Rep, Unit>> {
  using value_type = champsim::data::size<Rep, Unit>;
  constexpr auto parse(format_parse_context& ctx) -> format_parse_context::iterator
  {
    // Check if reached the end of the range:
    if (ctx.begin() != ctx.end())
      throw fmt::format_error{"invalid format"};

    // Return an iterator past the end of the parsed range:
    return ctx.end();
  }

  auto format(const value_type& val, format_context& ctx) const -> format_context::iterator
  {
    const static std::map<unsigned long long, std::string_view> suffix_map{
        {champsim::data::size<long long, std::ratio<1>>::byte_multiple, std::string_view{"B"}},
        {champsim::data::size<long long, champsim::kibi>::byte_multiple, std::string_view{"KiB"}},
        {champsim::data::size<long long, champsim::mebi>::byte_multiple, std::string_view{"MiB"}},
        {champsim::data::size<long long, champsim::gibi>::byte_multiple, std::string_view{"GiB"}},
        {champsim::data::size<long long, champsim::tebi>::byte_multiple, std::string_view{"TiB"}}};

    auto suffix_it = suffix_map.find(value_type::byte_multiple);
    std::string_view suffix{};
    if (suffix_it != std::end(suffix_map)) {
      suffix = suffix_it->second;
    }
    return fmt::format_to(ctx.out(), "{} {}", val.template to<double>(), suffix);
  }
};

template <typename Ostr, typename Rep, typename Unit>
auto operator<<(Ostr& os, champsim::data::size<Rep, Unit>& val) -> decltype(os)
{
  fmt::print(os, "{}", val);
  return os;
}

#endif
