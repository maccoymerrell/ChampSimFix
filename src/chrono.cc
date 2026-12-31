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

#include "chrono.h"

#include <cstdlib>
#include <fmt/core.h>

auto champsim::chrono::clock::now() const noexcept -> time_point { return m_now; }
void champsim::chrono::clock::tick(duration amount)
{
  if (amount > time_point::max() - m_now) {
    fmt::print("ERROR: the simulation passed {} simulated seconds, the most its clock can count\n", seconds{time_point::max().time_since_epoch()}.to<double>());
    std::exit(-1);
  }
  m_now += amount;
}
