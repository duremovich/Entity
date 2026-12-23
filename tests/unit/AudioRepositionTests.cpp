// isAudioReposition: which playhead moves must re-seek the audio.
#include "entity/audio/AudioReposition.hpp"
#include <gtest/gtest.h>

using namespace entity;

namespace {
constexpr int     kRate = 48000;
constexpr double  kFps  = 30.0;
constexpr int64_t kMs   = 1'000'000;
constexpr int64_t kNow  = 100'000 * kMs;
constexpr int64_t samples(int64_t ms) { return ms * kRate / 1000; }

// The playhead moved `movedMs` since a steer `steerAgo` ms ago; it had last
// moved `moveAgo` ms ago.
bool jumps(int64_t movedMs, int64_t steerAgo, int64_t moveAgo) {
    const AudioSteerPoint last{samples(10'000), kNow - steerAgo * kMs, kNow - moveAgo * kMs};
    return isAudioReposition(last, samples(10'000 + movedMs), kNow, kRate, kFps);
}
} // namespace

TEST(AudioReposition, OrdinaryPlaybackIsNotAJump) {
    EXPECT_FALSE(jumps(33, 16, 33));
    EXPECT_FALSE(jumps(0, 16, 16));
}

TEST(AudioReposition, StandingStillIsNotAJump) { EXPECT_FALSE(jumps(0, 5000, 5000)); }

TEST(AudioReposition, EditorStallIsNotAJump) { EXPECT_FALSE(jumps(1500, 1500, 1500)); }

// The editor steered 16 ms ago, but the show thread was stuck for 400 ms.
TEST(AudioReposition, CatchingUpAfterAShowHitchIsNotAJump) {
    EXPECT_FALSE(jumps(400, 16, 400));
}

TEST(AudioReposition, ScrubsAreJumps) {
    EXPECT_TRUE(jumps(500, 16, 16));
    EXPECT_TRUE(jumps(-500, 16, 16));
    EXPECT_TRUE(jumps(-3000, 16, 33));
}

// Somewhere between "stood still" and "caught up" is a scrub.
TEST(AudioReposition, PartWayThroughAHitchIsAJump) {
    EXPECT_TRUE(jumps(1000, 16, 2000));
    EXPECT_TRUE(jumps(1000, 2000, 2000));
}
