#include <catch.hpp>

#include "champsim.h"
#include "chrono.h"

using namespace champsim::chrono;
using namespace champsim::data;

TEST_CASE("A time converts between all units without loss")
{
  const nanoseconds written{200.5};
  CHECK(nanoseconds{picoseconds{written}} == written);
  CHECK(nanoseconds{microseconds{written}} == written);
  CHECK(nanoseconds{milliseconds{written}} == written);
  CHECK(nanoseconds{seconds{written}} == written);
  CHECK(picoseconds{seconds{milliseconds{microseconds{written}}}} == picoseconds{200500});
  CHECK(seconds{picoseconds{1}} == picoseconds{1});
  CHECK(seconds{picoseconds{1}} != seconds{});
}

TEST_CASE("A time yields a number only through to()")
{
  const nanoseconds written{200.5};
  CHECK(written.to<double>() == 200.5);
  CHECK(written.to<int>() == 200);
  CHECK(milliseconds{written}.to<double>() == 0.0002005);
  CHECK(milliseconds{written}.to<int>() == 0);
  CHECK(picoseconds{written}.to<long>() == 200500);
  CHECK((nanoseconds{} - written).to<int>() == -200);
}

TEST_CASE("Arithmetic on a time carries a fraction of its unit")
{
  const auto refresh_interval = microseconds{32000} / 8192;
  CHECK(refresh_interval.to<int>() == 3);
  CHECK(refresh_interval.to<double>() == 3.90625);
  CHECK(picoseconds{refresh_interval}.to<long>() == 3906250);
  CHECK(refresh_interval * 8192 == milliseconds{32});

  CHECK(microseconds{1} + nanoseconds{500} == picoseconds{1'500'000});
  CHECK(microseconds{1} - picoseconds{1} < microseconds{1});
  CHECK(microseconds{1} / picoseconds{250} == 4000);
  CHECK(nanoseconds{1} % picoseconds{300} == picoseconds{100});
  CHECK(1.5 * nanoseconds{1} == picoseconds{1500});
  CHECK(clock::time_point{} + refresh_interval - clock::time_point{} == refresh_interval);
  CHECK(fmt::format("{} {}", microseconds{32000}, refresh_interval) == "32000µs 3.90625µs");
}

TEST_CASE("A data size converts between all units without loss")
{
  const bytes written{1536};
  CHECK(bytes{kibibytes{written}} == written);
  CHECK(bytes{mebibytes{written}} == written);
  CHECK(bytes{gibibytes{written}} == written);
  CHECK(bytes{tebibytes{written}} == written);
  CHECK(tebibytes{bytes{1}} != tebibytes{});
  CHECK(kibibytes{1.5} == written);
}

TEST_CASE("A data size yields a number only through to()")
{
  const kibibytes written{bytes{1536}};
  CHECK(written.to<int>() == 1);
  CHECK(written.to<double>() == 1.5);
  CHECK(bytes{written}.to<int>() == 1536);
  CHECK(mebibytes{written}.to<int>() == 0);
}

TEST_CASE("Arithmetic on a data size carries a fraction of its unit")
{
  const auto third = mebibytes{1} / 3;
  CHECK(third.to<int>() == 0);
  CHECK(bytes{third}.to<int>() == 349525);
  CHECK(kibibytes{1} + bytes{512} == bytes{1536});
  CHECK(mebibytes{3} / kibibytes{1536} == 2);
  CHECK(fmt::format("{}", kibibytes{bytes{1536}}) == "1.5 KiB");
}
