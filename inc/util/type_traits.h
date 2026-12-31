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

#ifndef UTIL_TYPE_TRAITS_H
#define UTIL_TYPE_TRAITS_H

#include <any>
#include <cmath>
#include <cstdlib>
#include <cxxabi.h>
#include <limits>
#include <memory>
#include <string>
#include <type_traits>
#include <typeinfo>

namespace champsim
{
template <typename T, template <typename...> typename Primary>
inline constexpr bool is_specialization_v = false;

template <template <typename...> typename Primary, typename... Args>
inline constexpr bool is_specialization_v<Primary<Args...>, Primary> = true;

template <typename T, template <typename...> typename Primary>
struct is_specialization : std::bool_constant<is_specialization_v<T, Primary>> {
};

// A type's name as a person would write it, for error messages.
inline std::string readable_type_name(const std::type_info& type)
{
  if (type == typeid(std::string)) {
    return "string";
  }
  int status = 0;
  std::unique_ptr<char, void (*)(void*)> demangled{abi::__cxa_demangle(type.name(), nullptr, nullptr, &status), std::free};
  return (status == 0 && demangled != nullptr) ? std::string{demangled.get()} : std::string{type.name()};
}

// Try to extract a numeric value from std::any by attempting casts from common stored types.
// Returns true and sets 'out' on success.
template <typename T>
auto numeric_any_cast(const std::any& val, T& out) -> std::enable_if_t<std::is_arithmetic_v<T>, bool>
{
  // Try each common numeric type that Python config might produce
  if (auto* p = std::any_cast<int>(&val)) {
    out = static_cast<T>(*p);
    return true;
  }
  if (auto* p = std::any_cast<unsigned>(&val)) {
    out = static_cast<T>(*p);
    return true;
  }
  if (auto* p = std::any_cast<long>(&val)) {
    out = static_cast<T>(*p);
    return true;
  }
  if (auto* p = std::any_cast<unsigned long>(&val)) {
    out = static_cast<T>(*p);
    return true;
  }
  if (auto* p = std::any_cast<long long>(&val)) {
    out = static_cast<T>(*p);
    return true;
  }
  if (auto* p = std::any_cast<unsigned long long>(&val)) {
    out = static_cast<T>(*p);
    return true;
  }
  if (auto* p = std::any_cast<uint8_t>(&val)) {
    out = static_cast<T>(*p);
    return true;
  }
  if (auto* p = std::any_cast<uint16_t>(&val)) {
    out = static_cast<T>(*p);
    return true;
  }
  if (auto* p = std::any_cast<uint32_t>(&val)) {
    out = static_cast<T>(*p);
    return true;
  }
  if (auto* p = std::any_cast<uint64_t>(&val)) {
    out = static_cast<T>(*p);
    return true;
  }
  if (auto* p = std::any_cast<int8_t>(&val)) {
    out = static_cast<T>(*p);
    return true;
  }
  if (auto* p = std::any_cast<int16_t>(&val)) {
    out = static_cast<T>(*p);
    return true;
  }
  if (auto* p = std::any_cast<int32_t>(&val)) {
    out = static_cast<T>(*p);
    return true;
  }
  if (auto* p = std::any_cast<int64_t>(&val)) {
    out = static_cast<T>(*p);
    return true;
  }
  if (auto* p = std::any_cast<float>(&val)) {
    out = static_cast<T>(*p);
    return true;
  }
  if (auto* p = std::any_cast<double>(&val)) {
    out = static_cast<T>(*p);
    return true;
  }
  return false;
}

// Whether the number held by 'val' can be represented by T: in range, and whole if T is integral.
// True for anything that is not a number, which is not this function's to judge.
template <typename T>
auto numeric_any_fits(const std::any& val) -> std::enable_if_t<std::is_arithmetic_v<T>, bool>
{
  long double held{};
  if (std::is_same_v<T, bool> || val.type() == typeid(bool) || !numeric_any_cast(val, held)) {
    return true;
  }
  if (std::is_integral_v<T> && held != std::floor(held)) {
    return false;
  }
  return held >= static_cast<long double>(std::numeric_limits<T>::lowest()) && held <= static_cast<long double>(std::numeric_limits<T>::max());
}

template <typename T>
auto numeric_any_fits(const std::any&) -> std::enable_if_t<!std::is_arithmetic_v<T>, bool>
{
  return true;
}

template <typename T>
auto numeric_any_cast(const std::any&, T&) -> std::enable_if_t<!std::is_arithmetic_v<T>, bool>
{
  return false;
}

} // namespace champsim

#endif
