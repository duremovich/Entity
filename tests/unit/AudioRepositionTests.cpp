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

// The same, but the editor was late too: it saw the old position only 54 ms ago.
TEST(AudioReposition, CatchingUpSeenLateIsNotAJump) {
    const AudioSteerPoint last{samples(200), kNow - 54 * kMs, kNow - 54 * kMs, 7'000'000};
    EXPECT_FALSE(isAudioReposition(last, samples(400), kNow, kRate, kFps, 0, 7'200'000));
    EXPECT_TRUE(isAudioReposition(last, samples(800), kNow, kRate, kFps, 0, 7'200'000));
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

// #78: a 2 s loop. From 1.99 s to 0.02 s is 30 ms on; to 1 s is a jump.
TEST(AudioReposition, LoopWrapIsNotAJump) {
    const AudioSteerPoint last{samples(1990), kNow - 16 * kMs, kNow - 16 * kMs};
    EXPECT_FALSE(isAudioReposition(last, samples(20), kNow, kRate, kFps, samples(2000)));
    EXPECT_TRUE(isAudioReposition(last, samples(1000), kNow, kRate, kFps, samples(2000)));
    EXPECT_TRUE(isAudioReposition(last, samples(20), kNow, kRate, kFps)) << "not a loop";
}

// An editor stall of 5 s that takes in two and a half loops.
TEST(AudioReposition, StallAcrossSeveralLoopsIsNotAJump) {
    const AudioSteerPoint last{samples(500), kNow - 5000 * kMs, kNow - 5000 * kMs};
    EXPECT_FALSE(isAudioReposition(last, samples(1500), kNow, kRate, kFps, samples(2000)));
}
