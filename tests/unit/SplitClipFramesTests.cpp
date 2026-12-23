// A split or front-trimmed clip shows the frames the whole clip showed (#138).
#include "entity/components/Clip.hpp"
#include "entity/timeline/PlaybackWrap.hpp"
#include <gtest/gtest.h>

using namespace entity;

namespace {

Clip makeClip(PlaybackMode mode, double fps) {
    Clip c;
    c.framerate        = fps;
    c.playbackMode     = mode;
    c.mediaStartFrame  = 7;
    c.mediaOutFrame    = 40;  // 34 frames
    c.totalMediaFrames = 100;
    c.duration         = 200;
    return c;
}

FrameNumber shown(const Clip& c, FrameNumber local, double timelineFps) {
    return c.mediaStartFrame + wrapLocalFrame(c.playbackMode, effectivePlaybackLength(c),
                                              sourceFramesAt(c, local, timelineFps)).frame;
}

constexpr PlaybackMode kModes[] = {PlaybackMode::Freeze, PlaybackMode::Loop,
                                   PlaybackMode::PingPong};
constexpr double kRates[] = {24000.0 / 1001.0, 24.0, 25.0, 30000.0 / 1001.0, 30.0, 50.0, 60.0};

} // namespace

TEST(SplitClip, RightHalfShowsWhatTheWholeClipShowed) {
    for (PlaybackMode mode : kModes) for (double fps : kRates) for (double timeline : kRates) {
        const Clip whole = makeClip(mode, fps);
        for (FrameNumber at = 1; at < whole.duration; ++at) {
            Clip right = whole.authoredCopy();
            trimClipFront(right, at, timeline);
            for (FrameNumber t = at; t < whole.duration; ++t) {
                ASSERT_EQ(shown(right, t - at, timeline), shown(whole, t, timeline))
                    << "mode " << int(mode) << ", " << fps << " on " << timeline
                    << " fps, split at " << at << ", frame " << t;
            }
        }
    }
}

TEST(SplitClip, SplittingTwiceIsTheSame) {
    for (PlaybackMode mode : kModes) for (double fps : kRates) {
        const Clip whole = makeClip(mode, fps);
        Clip right = whole.authoredCopy();
        trimClipFront(right, 13, 30.0);
        trimClipFront(right, 50, 30.0);
        for (FrameNumber t = 63; t < whole.duration; ++t) {
            ASSERT_EQ(shown(right, t - 63, 30.0), shown(whole, t, 30.0)) << fps << " fps, " << t;
        }
    }
}

TEST(SplitClip, PlainClipMovesItsInPoint) {
    Clip c = makeClip(PlaybackMode::Freeze, 30.0);
    trimClipFront(c, 10, 30.0);
    EXPECT_EQ(c.mediaStartFrame, 17);
    EXPECT_EQ(c.leadFrames, 0);
}

TEST(SplitClip, LoopRangeStaysTheSame) {
    Clip c = makeClip(PlaybackMode::Loop, 30.0);
    trimClipFront(c, 10, 30.0);
    EXPECT_EQ(c.mediaStartFrame, 7);
    EXPECT_EQ(c.leadFrames, 10);
}

// The extension past a break ends where the source does, wherever the clip began.
TEST(SplitClip, ExtensionEndsAtTheSameTimelineFrame) {
    Clip whole = makeClip(PlaybackMode::Freeze, 24.0);
    whole.duration = 20;
    Clip right = whole.authoredCopy();
    trimClipFront(right, 7, 30.0);
    right.duration = 13;
    for (double fade : {0.0, 0.5}) {
        EXPECT_EQ(7 + computeExtendedDuration(right, 30.0, true, fade),
                  computeExtendedDuration(whole, 30.0, true, fade)) << fade;
    }
}

TEST(SplitClip, LoopLongerThanItsSourceIsNotCutShortByAFade) {
    const Clip c = makeClip(PlaybackMode::Loop, 30.0);
    EXPECT_EQ(computeExtendedDuration(c, 30.0, true, 1.0), 200);
}
