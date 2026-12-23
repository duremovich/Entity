// FramePacer (#134): the show loop's tick deadlines.
#include "entity/core/FramePacer.hpp"
#include <gtest/gtest.h>

using namespace entity;
using namespace std::chrono_literals;

namespace {
constexpr auto kPeriod = 10ms;
const FramePacer::Clock::time_point t0{1s};

// Ticks that start without sleeping when the loop does no work, from `now` on.
int burst(FramePacer& p, FramePacer::Clock::time_point now) {
    int n = 0;
    while (p.next(now) <= now) ++n;
    return n;
}
} // namespace

TEST(FramePacer, SteadyTicksLandOnThePeriod) {
    FramePacer p(t0, kPeriod);
    EXPECT_EQ(p.next(t0 + 2ms), t0 + 10ms);
    EXPECT_EQ(p.next(t0 + 12ms), t0 + 20ms);
    EXPECT_EQ(p.next(t0 + 29ms), t0 + 30ms);
}

TEST(FramePacer, OneLateTickKeepsTheAverageRate) {
    FramePacer p(t0, kPeriod);
    EXPECT_LE(p.next(t0 + 25ms), t0 + 25ms);  // late: run at once
    EXPECT_LE(p.next(t0 + 25ms), t0 + 25ms);
    EXPECT_EQ(p.next(t0 + 26ms), t0 + 30ms);  // back on the grid
}

TEST(FramePacer, LongStallIsNotRepaidInABurst) {
    FramePacer p(t0, kPeriod);
    p.next(t0 + 1ms);
    EXPECT_LE(burst(p, t0 + 20s), 1);
    EXPECT_EQ(p.next(t0 + 20s), t0 + 20s + 2 * kPeriod);
}
