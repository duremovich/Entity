#include "entity/core/PreviewBrake.hpp"

#include <gtest/gtest.h>

using namespace entity;
using namespace std::chrono_literals;

namespace {

struct Show {
    PreviewBrake             brake;
    PreviewBrake::Clock::time_point now{1h};  // long after boot
    int                      previews{0};

    void frames(int n, PreviewBrake::Clock::duration every = 16ms,
                PreviewBrake::Clock::duration work = 1ms) {
        for (int i = 0; i < n; ++i) {
            now += every;
            brake.frame(now, work);
            if (!brake.mayDraw(now)) continue;
            brake.drawn(now);
            ++previews;
        }
    }
    int during(int n, PreviewBrake::Clock::duration every = 16ms,
               PreviewBrake::Clock::duration work = 1ms) {
        previews = 0;
        frames(n, every, work);
        return previews;
    }
};

} // namespace

TEST(PreviewBrake, DrawsWhileTheShowIsOnTime) {
    Show s;
    s.frames(60);
    EXPECT_EQ(s.during(100), 100);
}

TEST(PreviewBrake, ALateFrameStopsItForHalfASecond) {
    Show s;
    s.frames(60);
    s.frames(1, 33ms);
    EXPECT_EQ(s.during(25), 0);     // 400 ms
    EXPECT_GT(s.during(60), 40);
}

TEST(PreviewBrake, ABusyShowStillGetsItTwiceASecond) {
    Show s;
    s.frames(60);
    const int previews = s.during(125, 16ms, 10ms);  // 2 s
    EXPECT_GE(previews, 3);
    EXPECT_LE(previews, 5);
}

// The launcher, or a project load: that gap must not count as how long a frame takes.
TEST(PreviewBrake, NoticesALateFrameSoonAfterABreak) {
    Show s;
    s.frames(60);
    s.frames(1, 60s);
    s.frames(60);
    s.frames(1, 33ms);
    EXPECT_EQ(s.during(25), 0);
}

TEST(PreviewBrake, ASlowDisplayIsNotLate) {
    Show s;
    s.frames(200, 41ms);
    EXPECT_EQ(s.during(50, 41ms), 50);
}
