#include "common/clock.h"

#include <catch2/catch_test_macros.hpp>

using namespace dk::clock;

TEST_CASE("tick conversion is exact for the common 10 MHz QPC", "[clock]") {
    constexpr int64_t f = 10'000'000;
    STATIC_REQUIRE(ticksToNs(f, f) == 1'000'000'000);
    STATIC_REQUIRE(ticksToNs(1, f) == 100);
    STATIC_REQUIRE(nsToTicks(1'000'000'000, f) == f);
    STATIC_REQUIRE(nsToTicks(ticksToNs(123'456'789, f), f) == 123'456'789);
}

TEST_CASE("tick conversion doesn't overflow over long uptimes or fast counters", "[clock]") {
    // One year of uptime at 10 MHz: the naive ticks * 1e9 would overflow int64.
    constexpr int64_t f = 10'000'000;
    constexpr int64_t oneYearTicks = 365LL * 24 * 3600 * f;
    STATIC_REQUIRE(ticksToNs(oneYearTicks, f) == 365LL * 24 * 3600 * 1'000'000'000LL);

    // TSC-based QPC can run at several GHz.
    constexpr int64_t tsc = 3'000'000'000;
    STATIC_REQUIRE(ticksToNs(tsc * 3600, tsc) == 3600LL * 1'000'000'000LL);
    STATIC_REQUIRE(ticksToNs(tsc - 1, tsc) == 999'999'999);
}

TEST_CASE("live clock is monotonic", "[clock]") {
    const auto a = nowTicks();
    const auto b = nowTicks();
    CHECK(b >= a);
    CHECK(frequency() > 0);
}
