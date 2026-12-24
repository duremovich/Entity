#include <gtest/gtest.h>

#include "entity/components/Clip.hpp"
#include "entity/components/ContentRoutingRef.hpp"
#include "entity/components/GenerativeLayer.hpp"
#include "entity/components/Layer.hpp"
#include "entity/components/MediaLayer.hpp"
#include "entity/components/Screen.hpp"
#include "entity/components/SolidLayerState.hpp"
#include "entity/components/TextLayerState.hpp"
#include "entity/components/Transform.hpp"
#include "entity/components/VideoTexture.hpp"
#include "entity/director/CatalogClipMath.hpp"
#include "entity/director/PlaybackTimeAuthority.hpp"
#include "entity/director/SectionScheduler.hpp"
#include "entity/timeline/Timeline.hpp"

#include <entt/entt.hpp>

#include <algorithm>

using namespace entity;

namespace {

// Helper to fill in just the Clip fields the time authority cares about.
// Clip is move-only (RAII over FFmpeg contexts) so we mutate via reference
// after emplacing into the registry.
void fillClip(Clip& c,
              FrameNumber start,
              FrameNumber duration,
              FrameNumber totalMediaFrames,
              double clipFps,
              PlaybackMode mode = PlaybackMode::Freeze) {
    c.startFrame       = start;
    c.duration         = duration;
    c.mediaStartFrame  = 0;
    c.totalMediaFrames = totalMediaFrames;
    c.framerate        = clipFps;
    c.playbackMode     = mode;
}

} // namespace

class PlaybackTimeAuthorityTest : public ::testing::Test {
protected:
    entt::registry registry;
    Timeline timeline{registry};
    PlaybackTimeAuthority auth{registry, &timeline};
};

// --- isClipActiveAtFrame --------------------------------------------------

TEST_F(PlaybackTimeAuthorityTest, IsClipActiveAtFrame_HalfOpenInterval) {
    // The clip occupies [start, start + duration) -- start is included,
    // start + duration is the first non-active frame. This is the same
    // invariant Timeline / DecodeSystem rely on.
    Clip c;
    fillClip(c, /*start*/10, /*duration*/5, /*total*/5, 30.0);
    EXPECT_FALSE(auth.isClipActiveAtFrame(c, 9));
    EXPECT_TRUE (auth.isClipActiveAtFrame(c, 10));
    EXPECT_TRUE (auth.isClipActiveAtFrame(c, 14));
    EXPECT_FALSE(auth.isClipActiveAtFrame(c, 15));
}

TEST_F(PlaybackTimeAuthorityTest, IsClipActiveAtFrame_ZeroDurationIsAlwaysInactive) {
    Clip c;
    fillClip(c, 5, 0, 0, 30.0);
    EXPECT_FALSE(auth.isClipActiveAtFrame(c, 5));
}

TEST_F(PlaybackTimeAuthorityTest, IsClipActiveAtFrame_TrailingEdge_IncludesBreakFrameWithZeroFade) {
    // Regression: a clip whose end aligns exactly with a section break used
    // to drop out of the active set the moment the playhead reached the break
    // when fadeSeconds == 0. sectionFadeTailFrames now always returns >= 1
    // for break-aligned ends, so the clip stays visible for the at-break park
    // frame and only drops on the next frame (instant cut after GO).
    timeline.setFrameRate(30.0);
    timeline.addSectionBreak(/*breakFrame*/60, /*color*/0u, /*fadeSeconds*/0.0);
    Clip c;
    fillClip(c, /*start*/0, /*duration*/60, /*total*/60, 30.0);

    EXPECT_TRUE (auth.isClipActiveAtFrame(c, 59));  // inside clip, normal
    EXPECT_TRUE (auth.isClipActiveAtFrame(c, 60));  // at break - one-frame hold
    EXPECT_FALSE(auth.isClipActiveAtFrame(c, 61));  // post-GO, instant cut
}

TEST_F(PlaybackTimeAuthorityTest, IsClipActiveAtFrame_TrailingEdge_PreservesFadeTailWindow) {
    // With fadeSeconds > 0, the tail window covers ceil(fadeSeconds * fps)
    // frames -- unchanged by the Fix 1 minimum-1 rule (max(1, ceil(...)) ==
    // ceil(...) whenever ceil(...) >= 1, which it is for any positive ramp).
    timeline.setFrameRate(30.0);
    timeline.addSectionBreak(60, 0u, /*fadeSeconds*/0.5);  // 15 frames at 30fps
    Clip c;
    fillClip(c, 0, 60, 60, 30.0);

    EXPECT_TRUE (auth.isClipActiveAtFrame(c, 60));  // at break
    EXPECT_TRUE (auth.isClipActiveAtFrame(c, 74));  // last frame in fade tail
    EXPECT_FALSE(auth.isClipActiveAtFrame(c, 75));  // tail closed
}

TEST_F(PlaybackTimeAuthorityTest, ComputeSectionFadeMultiplier_TrailingEdge_HoldsAtBreakWithZeroFade) {
    // At the at-break park frame the multiplier must be 1.0 even when
    // fadeSeconds == 0. The fade-ramp branches are skipped (fadeSeconds gate)
    // and the at-break visibility gate only fires for clips that START at
    // the break, so the multiplier defaults to 1.0 -- which is exactly the
    // "held visible while parked" behavior we want.
    timeline.setFrameRate(30.0);
    timeline.addSectionBreak(60, 0u, /*fadeSeconds*/0.0);
    Clip c;
    fillClip(c, 0, 60, 60, 30.0);
    timeline.seekToFrame(60);

    EXPECT_NEAR(auth.computeSectionFadeMultiplier(c), 1.0f, 1e-4f);
}

// --- mapToMediaFrame ------------------------------------------------------

TEST_F(PlaybackTimeAuthorityTest, MapToMediaFrame_SameFrameRate_IsIdentityFromOffset) {
    timeline.setFrameRate(30.0);
    Clip c;
    fillClip(c, /*start*/0, /*duration*/16, /*total*/16, 30.0);
    EXPECT_EQ(auth.mapToMediaFrame(c, 0),  0);
    EXPECT_EQ(auth.mapToMediaFrame(c, 5),  5);
    EXPECT_EQ(auth.mapToMediaFrame(c, 15), 15);
}

TEST_F(PlaybackTimeAuthorityTest, MapToMediaFrame_NonZeroStartFrameOffsetsCorrectly) {
    timeline.setFrameRate(30.0);
    Clip c;
    fillClip(c, /*start*/100, /*duration*/16, /*total*/16, 30.0);
    EXPECT_EQ(auth.mapToMediaFrame(c, 100), 0);
    EXPECT_EQ(auth.mapToMediaFrame(c, 105), 5);
}

TEST_F(PlaybackTimeAuthorityTest, MapToMediaFrame_MixedFps_FloorsRatio) {
    // Mirrors integration_mixed_fps: 24fps clip on a 30fps timeline.
    // tl 10 -> floor(10 * 24/30) = src 8.
    timeline.setFrameRate(30.0);
    Clip c;
    fillClip(c, /*start*/0, /*duration*/20, /*total*/16, 24.0);
    EXPECT_EQ(auth.mapToMediaFrame(c, 0),  0);
    EXPECT_EQ(auth.mapToMediaFrame(c, 10), 8);
}

TEST_F(PlaybackTimeAuthorityTest, MapToMediaFrame_FreezeClampsToLastFrame) {
    timeline.setFrameRate(30.0);
    Clip c;
    fillClip(c, /*start*/0, /*duration*/5, /*total*/5, 30.0,
             PlaybackMode::Freeze);
    EXPECT_EQ(auth.mapToMediaFrame(c, 10), 4);  // past end -> last frame held
}

TEST_F(PlaybackTimeAuthorityTest, MapToMediaFrame_LoopWrapsModulo) {
    timeline.setFrameRate(30.0);
    Clip c;
    fillClip(c, /*start*/0, /*duration*/100, /*total*/8, 30.0,
             PlaybackMode::Loop);
    EXPECT_EQ(auth.mapToMediaFrame(c, 0),  0);
    EXPECT_EQ(auth.mapToMediaFrame(c, 7),  7);
    EXPECT_EQ(auth.mapToMediaFrame(c, 8),  0);
    EXPECT_EQ(auth.mapToMediaFrame(c, 15), 7);
    EXPECT_EQ(auth.mapToMediaFrame(c, 24), 0);
}

TEST_F(PlaybackTimeAuthorityTest, MapToMediaFrame_PingPongMirrorsOnOddCycle) {
    // Mirrors integration_ping_pong: 16-frame clip stretched to 64
    // timeline frames. tl 24 lands in reverse phase at index
    // (15 - (24 % 16)) = 15 - 8 = 7.
    timeline.setFrameRate(30.0);
    Clip c;
    fillClip(c, /*start*/0, /*duration*/64, /*total*/16, 30.0,
             PlaybackMode::PingPong);
    EXPECT_EQ(auth.mapToMediaFrame(c, 0),  0);
    EXPECT_EQ(auth.mapToMediaFrame(c, 8),  8);
    EXPECT_EQ(auth.mapToMediaFrame(c, 15), 15);
    EXPECT_EQ(auth.mapToMediaFrame(c, 16), 15);  // start of reverse phase
    EXPECT_EQ(auth.mapToMediaFrame(c, 24), 7);
    EXPECT_EQ(auth.mapToMediaFrame(c, 31), 0);
    EXPECT_EQ(auth.mapToMediaFrame(c, 32), 0);   // forward phase resumes
}

// Fix 5 (2026-05-23 follow-up) — trimmed-clip tail held-frame regression.
// A clip whose authored timeline duration is shorter than its trimmed
// source range (e.g. a long MP4 cut down to a 3000-frame slot) used to
// return `mediaStartFrame + sourceLength - 1` past clipEnd — the trimmed
// source's last frame, which the decoder never reached. That asked the
// FrameCache for a frame it would never have, stalling the seek-sync gate
// for its full 3-second preroll timeout on every Section GO with
// fadeSeconds > 0. The held frame is now the media frame the clip
// displayed at its last authored timeline frame (clipEnd - 1) with the
// usual wrap math, NOT the trimmed source end.
TEST_F(PlaybackTimeAuthorityTest,
       MapToMediaFrame_TrimmedClipPastEnd_HoldsAtLastPlayedFrame) {
    timeline.setFrameRate(30.0);
    Clip c;
    // 3000-frame timeline window over a 19036-frame source — reproduces
    // the operator log (mediaFrame=19035 vs lastReq=4710 before the fix).
    fillClip(c, /*start*/0, /*duration*/3000, /*total*/19036, 30.0,
             PlaybackMode::Freeze);
    c.mediaOutFrame = 19035;
    // clipEnd = 3000. Tail frames 3000, 3001, 3010, ... must all map to
    // mediaStartFrame + (clip.duration - 1) = 2999, NOT 19035.
    EXPECT_EQ(auth.mapToMediaFrame(c, 3000), 2999);
    EXPECT_EQ(auth.mapToMediaFrame(c, 3001), 2999);
    EXPECT_EQ(auth.mapToMediaFrame(c, 3149), 2999);
}

// Loop clip in the tail without continuation — the clip authored 250
// timeline frames over a 100-frame source so it wraps 2.5× naturally.
// Past clipEnd, the held frame is what was on screen at clipEnd - 1
// (timeline frame 249, sourceLocalFrame 249, Loop-wrap to 49) — NOT
// the trimmed source's last frame (99).
TEST_F(PlaybackTimeAuthorityTest,
       MapToMediaFrame_LoopClipPastEnd_HoldsAtLastWrappedFrame) {
    timeline.setFrameRate(30.0);
    Clip c;
    fillClip(c, /*start*/0, /*duration*/250, /*total*/100, 30.0,
             PlaybackMode::Loop);
    // Pre-tail still wraps as before.
    EXPECT_EQ(auth.mapToMediaFrame(c, 0),   0);
    EXPECT_EQ(auth.mapToMediaFrame(c, 99),  99);
    EXPECT_EQ(auth.mapToMediaFrame(c, 100), 0);
    EXPECT_EQ(auth.mapToMediaFrame(c, 249), 49);   // last authored frame
    // Past clipEnd (250) — the held frame is what 249 mapped to (49),
    // not the trimmed source's last frame (99).
    EXPECT_EQ(auth.mapToMediaFrame(c, 250), 49);
    EXPECT_EQ(auth.mapToMediaFrame(c, 260), 49);
}

// Backward-compat — Freeze clip whose authored duration matches its
// source range still holds at the source's last frame past the end.
// This was already covered by MapToMediaFrame_FreezeClampsToLastFrame
// above; this case adds explicit coverage of the post-end frames the
// section-fade tail uses (clipEnd, clipEnd + tailFrames - 1) so a
// regression in the wrap math at exact clipEnd-1 shows up here.
TEST_F(PlaybackTimeAuthorityTest,
       MapToMediaFrame_FreezeUntrimmedPastEnd_StillReturnsSourceEnd) {
    timeline.setFrameRate(30.0);
    Clip c;
    fillClip(c, /*start*/0, /*duration*/5, /*total*/5, 30.0,
             PlaybackMode::Freeze);
    // duration == sourceLength == 5: clipEnd-1=4 maps to source frame 4,
    // which is also sourceLength-1. No behavior change pre/post fix.
    EXPECT_EQ(auth.mapToMediaFrame(c, 4),  4);
    EXPECT_EQ(auth.mapToMediaFrame(c, 5),  4);  // at clipEnd
    EXPECT_EQ(auth.mapToMediaFrame(c, 10), 4);
}

// --- buildActiveSet -------------------------------------------------------

TEST_F(PlaybackTimeAuthorityTest, BuildActiveSet_OnlyIncludesAllocatedActiveClips) {
    timeline.setFrameRate(30.0);
    timeline.seekToFrame(5);

    // Active + allocated: included
    auto includedEntity = registry.create();
    auto& clipA = registry.emplace<Clip>(includedEntity);
    fillClip(clipA, 0, 10, 10, 30.0);
    auto& texA = registry.emplace<VideoTexture>(includedEntity);
    texA.descriptorSlot = 7;

    // Active but unallocated: skipped
    auto unallocatedEntity = registry.create();
    auto& clipB = registry.emplace<Clip>(unallocatedEntity);
    fillClip(clipB, 0, 10, 10, 30.0);
    registry.emplace<VideoTexture>(unallocatedEntity);  // descriptorSlot stays UINT32_MAX

    // Allocated but inactive (clip ends at frame 4, current frame is 5)
    auto inactiveEntity = registry.create();
    auto& clipC = registry.emplace<Clip>(inactiveEntity);
    fillClip(clipC, 0, 4, 4, 30.0);
    auto& texC = registry.emplace<VideoTexture>(inactiveEntity);
    texC.descriptorSlot = 9;

    std::vector<ActiveClip> active;
    auth.buildActiveSet(active);

    ASSERT_EQ(active.size(), 1u);
    EXPECT_EQ(active[0].entity, includedEntity);
    EXPECT_EQ(active[0].descriptorSlot, 7u);
    EXPECT_EQ(active[0].mediaFrame, 5);
    EXPECT_TRUE(active[0].ocioOverride.empty());
}

TEST_F(PlaybackTimeAuthorityTest, BuildActiveSet_RespectsMixedFpsAtCurrentFrame) {
    // Same setup as integration_mixed_fps -- a 24fps clip on a 30fps
    // timeline at tl frame 10 should report sourceFrame 8 in the active
    // set tuple.
    timeline.setFrameRate(30.0);
    timeline.seekToFrame(10);

    auto e = registry.create();
    auto& clip = registry.emplace<Clip>(e);
    fillClip(clip, 0, 20, 16, 24.0);
    auto& tex = registry.emplace<VideoTexture>(e);
    tex.descriptorSlot = 3;

    std::vector<ActiveClip> active;
    auth.buildActiveSet(active);

    ASSERT_EQ(active.size(), 1u);
    EXPECT_EQ(active[0].entity, e);
    EXPECT_EQ(active[0].mediaFrame, 8);
}

TEST_F(PlaybackTimeAuthorityTest, BuildActiveSet_ClearsCallerVectorBeforeAppending) {
    // Caller may reuse a long-lived vector across ticks -- buildActiveSet
    // must clear it (not append) so stale entries from a previous tick
    // don't bleed through.
    timeline.setFrameRate(30.0);
    timeline.seekToFrame(0);

    std::vector<ActiveClip> active;
    ActiveClip stale;
    stale.entity = static_cast<entt::entity>(99);
    stale.descriptorSlot = 42;
    active.push_back(std::move(stale));
    ASSERT_EQ(active.size(), 1u);

    auth.buildActiveSet(active);
    EXPECT_TRUE(active.empty());
}

// --- Timing ---------------------------------------------------------------

TEST_F(PlaybackTimeAuthorityTest, Timing_StartTimingResetsCounters) {
    auth.incrementFrameCount();
    auth.incrementFrameCount();
    EXPECT_EQ(auth.getFrameCount(), 2u);

    auth.startTiming();
    EXPECT_EQ(auth.getFrameCount(), 0u);
    EXPECT_DOUBLE_EQ(auth.getDeltaTime(), 0.0);
    EXPECT_DOUBLE_EQ(auth.getElapsedTime(), 0.0);
}

// --- Normal-mode break-aligned active-window extension (2026-05-23) -------
//
// A Normal-mode clip whose timeline-end aligns with a section break AND
// has source content past that point extends its active window past
// clip.duration up to the source-out-equivalent timeline frame. Within
// the extension window, mapToMediaFrame walks naturally through the
// remaining source frames; PlaybackMode (Freeze/Loop/PingPong) wraps at
// source-out as usual. Locked clips, non-break-aligned ends, and clips
// whose source isn't longer than their timeline footprint all preserve
// the original behavior unchanged.
//
// See ADR-0012 amendment 2026-05-23. The four EXTENDED predicate cases:
//   * Normal + break-aligned + source > duration  → EXTENDS (new)
//   * Locked + break-aligned + source > duration  → NO extension
//   * Normal + not break-aligned + source > duration → NO extension
//   * Normal + break-aligned + source <= duration → NO extension (max wins)

TEST_F(PlaybackTimeAuthorityTest,
       NormalExtension_ExtendsActiveWindowWhenSourceLongerThanDuration) {
    timeline.setFrameRate(30.0);
    timeline.addSectionBreak(/*breakFrame*/30, /*color*/0u, /*fadeSeconds*/0.0);
    Clip c;
    // clip.duration=30 timeline frames, source 100 frames at 30fps.
    // sourceTimelineFrames = ceil(100 / 1.0) = 100. extension applies.
    // extendedEnd = 100.
    fillClip(c, /*start*/0, /*duration*/30, /*total*/100, 30.0);
    c.sectionBehavior = SectionBehavior::Normal;

    // Inside the authored window: unchanged.
    EXPECT_TRUE(auth.isClipActiveAtFrame(c, 29));
    // At the break: included (also covered by the trailing-edge tail test
    // up top, but explicit here so a regression is unambiguous).
    EXPECT_TRUE(auth.isClipActiveAtFrame(c, 30));
    // Inside the extension window: new active range.
    EXPECT_TRUE(auth.isClipActiveAtFrame(c, 60));
    EXPECT_TRUE(auth.isClipActiveAtFrame(c, 99));
    // Past extendedEnd: inactive (no break at 100, so no tail).
    EXPECT_FALSE(auth.isClipActiveAtFrame(c, 100));
    EXPECT_FALSE(auth.isClipActiveAtFrame(c, 150));
}

// #88: the source runs out 10 frames into a one-second fade. The clip holds its
// last frame until the fade is over, and everything that decodes or plays it
// (they all use clipWindow and mapClipToMediaFrame) agrees on which one that is.
TEST_F(PlaybackTimeAuthorityTest, FadeOutlastsTheSource) {
    timeline.setFrameRate(30.0);
    timeline.addSectionBreak(30, 0u, 1.0);
    for (const PlaybackMode mode :
         {PlaybackMode::Freeze, PlaybackMode::Loop, PlaybackMode::PingPong}) {
        Clip c;
        fillClip(c, 0, 30, 40, 30.0, mode);
        c.sectionBehavior = SectionBehavior::Normal;
        const timeline::ClipWindow w = timeline::clipWindow(timeline, c);
        EXPECT_EQ(w.realEnd, 40);
        EXPECT_EQ(w.activeEnd, 60);
        EXPECT_TRUE(auth.isClipActiveAtFrame(c, 40)) << "popped off mid-fade";
        EXPECT_TRUE(auth.isClipActiveAtFrame(c, 59));
        EXPECT_FALSE(auth.isClipActiveAtFrame(c, 60));
        EXPECT_EQ(auth.mapToMediaFrame(c, 39), 39);
        EXPECT_EQ(auth.mapToMediaFrame(c, 50), 39);

        const auto held = mapClipToMediaFrame(c, nullptr, w.realEnd, 50, 30.0);
        EXPECT_EQ(held.mediaFrame, 39);
        EXPECT_TRUE(held.inTailHold);

        // Held at what was on screen at GO, when the clip cycled at the break.
        ClipPlaybackPhase phase;
        phase.tailHoldMediaFrame = 17;
        EXPECT_EQ(mapClipToMediaFrame(c, &phase, w.realEnd, 50, 30.0).mediaFrame, 17);
    }
}

// A looping clip that cycled at a break carries on from there after GO. Parked at
// its end, it holds the frame it had come to, not the one it would have without
// the first break.
TEST_F(PlaybackTimeAuthorityTest, HeldFrameFollowsTheAnchorAfterABreak) {
    timeline.setFrameRate(30.0);
    Clip c;
    fillClip(c, 0, 90, 20, 30.0, PlaybackMode::Loop);
    ClipPlaybackPhase phase;
    phase.postBreakMediaAnchor = 7;
    phase.anchorTimelineFrame  = 30;
    const auto last = mapClipToMediaFrame(c, &phase, 90, 89, 30.0);
    const auto held = mapClipToMediaFrame(c, &phase, 90, 90, 30.0);
    EXPECT_EQ(last.mediaFrame, (7 + 59) % 20);
    EXPECT_EQ(held.mediaFrame, last.mediaFrame);
    EXPECT_FALSE(last.inTailHold);
    EXPECT_TRUE(held.inTailHold);
}

TEST_F(PlaybackTimeAuthorityTest,
       NormalExtension_MapToMediaFrame_NaturalPlaythroughPastClipEnd) {
    timeline.setFrameRate(30.0);
    timeline.addSectionBreak(30, 0u, 0.0);
    Clip c;
    fillClip(c, 0, 30, 100, 30.0, PlaybackMode::Freeze);
    c.sectionBehavior = SectionBehavior::Normal;

    // Inside authored window: identity.
    EXPECT_EQ(auth.mapToMediaFrame(c, 0),  0);
    EXPECT_EQ(auth.mapToMediaFrame(c, 29), 29);
    // Inside extension window: keeps walking past clipEnd.
    EXPECT_EQ(auth.mapToMediaFrame(c, 30), 30);
    EXPECT_EQ(auth.mapToMediaFrame(c, 60), 60);
    EXPECT_EQ(auth.mapToMediaFrame(c, 99), 99);  // last source frame
    // Past extendedEnd: clamps to realEnd-1 → wrap math returns last
    // source frame (Freeze).
    EXPECT_EQ(auth.mapToMediaFrame(c, 100), 99);
    EXPECT_EQ(auth.mapToMediaFrame(c, 200), 99);
}

TEST_F(PlaybackTimeAuthorityTest,
       NormalExtension_MapToMediaFrame_LoopWrapsInsideExtensionWindow) {
    timeline.setFrameRate(30.0);
    timeline.addSectionBreak(30, 0u, 0.0);
    Clip c;
    // Source 50 frames; clip duration 30; extension to 50.
    fillClip(c, 0, 30, 50, 30.0, PlaybackMode::Loop);
    c.sectionBehavior = SectionBehavior::Normal;

    // Within authored window: identity.
    EXPECT_EQ(auth.mapToMediaFrame(c, 29), 29);
    // Within extension window: identity (within source range still).
    EXPECT_EQ(auth.mapToMediaFrame(c, 49), 49);
    // Past extendedEnd: clamped to realEnd-1=49, no wrap needed. Loop wrap
    // would only kick in if extendedDuration > sourceTimelineFrames.
    EXPECT_EQ(auth.mapToMediaFrame(c, 50), 49);
}

TEST_F(PlaybackTimeAuthorityTest,
       NormalExtension_LockedSkipsExtension) {
    timeline.setFrameRate(30.0);
    timeline.addSectionBreak(30, 0u, 0.0);
    Clip c;
    fillClip(c, 0, 30, 100, 30.0);
    c.sectionBehavior = SectionBehavior::Locked;

    // Locked clip ends at clipEnd + section-fade tail (1 frame for fade=0).
    // No extension to source-out — the explicit "pause at the break" semantic.
    EXPECT_TRUE (auth.isClipActiveAtFrame(c, 29));
    EXPECT_TRUE (auth.isClipActiveAtFrame(c, 30));  // one-frame at-break hold
    EXPECT_FALSE(auth.isClipActiveAtFrame(c, 31));  // post-break — inactive
    EXPECT_FALSE(auth.isClipActiveAtFrame(c, 60));
}

TEST_F(PlaybackTimeAuthorityTest,
       NormalExtension_NotBreakAlignedSkipsExtension) {
    timeline.setFrameRate(30.0);
    // Break at frame 45, not at clipEnd (30). No alignment → no extension.
    timeline.addSectionBreak(45, 0u, 0.0);
    Clip c;
    fillClip(c, 0, 30, 100, 30.0);
    c.sectionBehavior = SectionBehavior::Normal;

    EXPECT_TRUE (auth.isClipActiveAtFrame(c, 29));
    EXPECT_FALSE(auth.isClipActiveAtFrame(c, 30));  // clipEnd, no break-tail
    EXPECT_FALSE(auth.isClipActiveAtFrame(c, 60));
}

TEST_F(PlaybackTimeAuthorityTest,
       NormalExtension_ShorterSourceLeavesDurationUnchanged) {
    timeline.setFrameRate(30.0);
    timeline.addSectionBreak(50, 0u, 0.0);
    Clip c;
    // duration=50 > source=20 frames. extendedDuration = max(50, 20) = 50.
    // No extension; clip ends at the break per the original semantics.
    fillClip(c, 0, 50, 20, 30.0, PlaybackMode::Loop);
    c.sectionBehavior = SectionBehavior::Normal;

    EXPECT_TRUE (auth.isClipActiveAtFrame(c, 49));
    EXPECT_TRUE (auth.isClipActiveAtFrame(c, 50));  // at-break tail
    EXPECT_FALSE(auth.isClipActiveAtFrame(c, 51));  // post-tail
    EXPECT_FALSE(auth.isClipActiveAtFrame(c, 60));
}

TEST_F(PlaybackTimeAuthorityTest,
       NormalExtension_MixedFps_ComputesExtensionInTimelineFrames) {
    // Clip @ 24fps, timeline @ 30fps. Source 48 frames → 60 timeline
    // frames worth of source content. Clip duration is 30 timeline
    // frames, so extension grows the active window to 60.
    timeline.setFrameRate(30.0);
    timeline.addSectionBreak(30, 0u, 0.0);
    Clip c;
    fillClip(c, /*start*/0, /*duration*/30, /*total*/48, /*clipFps*/24.0);
    c.sectionBehavior = SectionBehavior::Normal;

    // Inside authored window.
    EXPECT_TRUE(auth.isClipActiveAtFrame(c, 29));
    // Inside extension window — 30..59 inclusive at 30fps timeline.
    EXPECT_TRUE(auth.isClipActiveAtFrame(c, 30));
    EXPECT_TRUE(auth.isClipActiveAtFrame(c, 59));
    // Past extendedEnd (60).
    EXPECT_FALSE(auth.isClipActiveAtFrame(c, 60));
    EXPECT_FALSE(auth.isClipActiveAtFrame(c, 100));
}

// #121: a GO during an editor stall is applied twice, to the show thread's
// catalog and later to the registry. Both must resume every clip from the same
// source frame, or the picture jumps when the editor wakes.
TEST_F(PlaybackTimeAuthorityTest, SectionGo_ShowCatalogMatchesScheduler) {
    timeline.setFrameRate(30.0);
    timeline.addSectionBreak(30, 0u, 0.0);
    auto addClip = [&](FrameNumber start, FrameNumber duration, FrameNumber total,
                       PlaybackMode mode, SectionBehavior behavior, FrameNumber lead = 0) {
        const auto e = registry.create();
        auto& c = registry.emplace<Clip>(e);
        fillClip(c, start, duration, total, 24.0);
        c.playbackMode    = mode;
        c.sectionBehavior = behavior;
        c.leadFrames      = lead;
        registry.emplace<VideoTexture>(e).descriptorSlot = 3;
    };
    addClip(0, 200, 20, PlaybackMode::Loop, SectionBehavior::Normal);
    addClip(5, 200, 20, PlaybackMode::PingPong, SectionBehavior::Normal);
    addClip(0, 200, 500, PlaybackMode::Freeze, SectionBehavior::Normal);
    addClip(0, 30, 20, PlaybackMode::Loop, SectionBehavior::Normal);     // ends at the break
    addClip(0, 30, 500, PlaybackMode::Freeze, SectionBehavior::Normal);  // plays on past it
    addClip(30, 50, 100, PlaybackMode::Freeze, SectionBehavior::Normal); // queued
    addClip(0, 200, 500, PlaybackMode::Freeze, SectionBehavior::Locked);
    // Right halves of split clips (#138).
    addClip(10, 200, 20, PlaybackMode::PingPong, SectionBehavior::Normal, 37);
    addClip(30, 50, 20, PlaybackMode::PingPong, SectionBehavior::Normal, 33);
    addClip(30, 50, 100, PlaybackMode::Freeze, SectionBehavior::Normal, 7);

    SectionScheduler sched(registry, &timeline);
    sched.setTimeAuthority(&auth);
    timeline.play();
    timeline.seekToFrame(30);  // auto-pauses, like the show thread's park
    timeline.setSectionAtBreak(true);
    sched.handleBreakAt(30);
    ASSERT_TRUE(sched.atBreak());

    bus::SceneSnapshot show;
    auth.buildSceneSnapshot(show);
    ASSERT_EQ(show.clipCatalog.size(), 10u);
    const auto goNs = static_cast<std::int64_t>(auth.rateNow() * 1e9) + 700'000'000;
    applySectionGoToCatalog(show.clipCatalog, 30, 30.0, goNs);
    sched.handleGoAt(30, goNs);
    EXPECT_FALSE(sched.atBreak());

    bus::SceneSnapshot editor;
    auth.buildSceneSnapshot(editor);
    for (const auto& s : show.clipCatalog) {
        const auto e = std::find_if(editor.clipCatalog.begin(), editor.clipCatalog.end(),
                                    [&](const auto& c) { return c.entity == s.entity; });
        ASSERT_NE(e, editor.clipCatalog.end());
        SCOPED_TRACE("entity " + std::to_string(s.entity));
        EXPECT_FALSE(s.phase_inContinuation);
        EXPECT_FALSE(e->phase_inContinuation);
        EXPECT_EQ(s.phase_tailHoldMediaFrame, e->phase_tailHoldMediaFrame);
        EXPECT_EQ(s.phase_postBreakMediaAnchor, e->phase_postBreakMediaAnchor);
        EXPECT_EQ(s.phase_anchorTimelineFrame, e->phase_anchorTimelineFrame);
    }
}

// #121: the show thread can break, GO and hit the next break in one stall. The
// editor then reads both messages while parked at the second.
TEST_F(PlaybackTimeAuthorityTest, HandleBreakAt_IgnoresAnEarlierBreak) {
    timeline.setFrameRate(30.0);
    SectionScheduler sched(registry, &timeline);
    sched.setTimeAuthority(&auth);
    timeline.play();
    timeline.seekToFrame(60);
    timeline.setSectionAtBreak(true);
    sched.handleBreakAt(30);
    EXPECT_FALSE(sched.atBreak());
    sched.handleBreakAt(60);
    EXPECT_TRUE(sched.atBreak());
}

// The operator presses GO just as the playhead stops: the show thread has parked,
// the editor hasn't read its message yet. The GO used to be dropped.
TEST_F(PlaybackTimeAuthorityTest, GoRightAfterThePark_Counts) {
    timeline.setFrameRate(30.0);
    SectionScheduler sched(registry, &timeline);
    sched.setTimeAuthority(&auth);
    timeline.play();
    timeline.parkAtBreak(60);
    EXPECT_TRUE(timeline.isParkedAtBreak());

    sched.go();
    EXPECT_EQ(timeline.getPlaybackState(), PlaybackState::Playing);
    EXPECT_EQ(timeline.getCurrentFrame(), 61);

    sched.handleBreakAt(60);  // the message arrives late
    EXPECT_FALSE(sched.atBreak());
    EXPECT_EQ(timeline.getPlaybackState(), PlaybackState::Playing);
}

// Play in the same gap. The flag used to stay up, and the show thread looks for
// breaks only while it is down: every later one was played through.
TEST_F(PlaybackTimeAuthorityTest, PlayRightAfterThePark_KeepsLaterBreaks) {
    timeline.setFrameRate(30.0);
    SectionScheduler sched(registry, &timeline);
    sched.setTimeAuthority(&auth);
    timeline.play();
    sched.tick(0.016);
    timeline.parkAtBreak(60);
    timeline.play();
    sched.handleBreakAt(60);  // ignored: it plays again
    sched.tick(0.016);
    EXPECT_FALSE(timeline.sectionAtBreak());
    EXPECT_EQ(timeline.getPlaybackState(), PlaybackState::Playing);

    timeline.parkAtBreak(120);
    sched.tick(0.016);
    EXPECT_TRUE(timeline.sectionAtBreak());
}

// While the editor is stalled the show thread plays on with its last snapshot. A
// layer that starts then has to be in it.
TEST_F(PlaybackTimeAuthorityTest, AGenerativeLayerStartsDuringAStall) {
    timeline.setFrameRate(30.0);
    const auto e = registry.create();
    auto& lay = registry.emplace<Layer>(e);
    lay.kind       = Layer::Kind::Generative;
    lay.startFrame = 50;
    lay.duration   = 100;
    registry.emplace<MediaLayer>(e);
    registry.emplace<Transform>(e);
    registry.emplace<GenerativeLayer>(e);
    registry.emplace<SolidLayerState>(e);

    bus::SceneSnapshot scene;
    auth.buildSceneSnapshot(scene);
    bus::RenderFrame frame;
    auth.buildRenderFrame(frame, scene);
    EXPECT_TRUE(frame.generativeLayers.empty());
    timeline.seekToFrame(60);
    auth.buildRenderFrame(frame, scene);
    EXPECT_EQ(frame.generativeLayers.size(), 1u);
    EXPECT_EQ(frame.contentLayers.size(), 1u);
    timeline.seekToFrame(150);
    auth.buildRenderFrame(frame, scene);
    EXPECT_TRUE(frame.contentLayers.empty());
}

// MediaLayer::visible (#116): a hidden layer is left out of the draw list, but
// a hidden clip stays active so its decode and audio carry on.
TEST_F(PlaybackTimeAuthorityTest, HiddenLayers_AreNotDrawn) {
    timeline.setFrameRate(30.0);
    auto addLayer = [&](bool generative) {
        const auto e = registry.create();
        auto& lay = registry.emplace<Layer>(e);
        lay.startFrame = 0;
        lay.duration   = 100;
        registry.emplace<MediaLayer>(e);
        registry.emplace<Transform>(e);
        if (generative) {
            lay.kind = Layer::Kind::Generative;
            registry.emplace<GenerativeLayer>(e);
            registry.emplace<TextLayerState>(e);
        } else {
            fillClip(registry.emplace<Clip>(e), 0, 100, 100, 30.0);
            auto& vt = registry.emplace<VideoTexture>(e);
            vt.descriptorSlot = 3;
        }
        return e;
    };
    const auto clip = addLayer(false);
    const auto text = addLayer(true);
    timeline.seekToFrame(10);

    auto drawn = [&](entt::entity e, bool* active = nullptr) {
        bus::SceneSnapshot scene;
        auth.buildSceneSnapshot(scene);
        bus::RenderFrame frame;
        auth.buildRenderFrame(frame, scene);
        const auto id = static_cast<std::uint64_t>(e);
        if (active) {
            *active = std::any_of(frame.activeClips.begin(), frame.activeClips.end(),
                                  [&](const auto& c) { return c.entity == id; });
        }
        return std::any_of(frame.contentLayers.begin(), frame.contentLayers.end(),
                           [&](const auto& c) { return c.entity == id; });
    };
    EXPECT_TRUE(drawn(clip));
    EXPECT_TRUE(drawn(text));

    registry.get<MediaLayer>(clip).visible = false;
    registry.get<MediaLayer>(text).visible = false;
    bool active = false;
    EXPECT_FALSE(drawn(clip, &active));
    EXPECT_TRUE(active);
    EXPECT_FALSE(drawn(text));
}

// --- Crossfade pop: live generative-layer membership re-filter -----------
//
// buildRenderFrame (show thread) re-filters generative/text layers against
// the LIVE timeline frame, mirroring the isClipActiveAtFrame re-check on the
// clip path. Membership baked editor-side in buildSceneSnapshot is stale by
// the editor's bake lag, so a break-aligned generative layer whose fade-out
// has completed must drop on the SAME live frame the fade window closes.
// Past that window computeSectionFadeMultiplier returns 1.0 — a lingering
// stale member would draw at full opacity (the "pop").
TEST_F(PlaybackTimeAuthorityTest,
       BuildRenderFrame_GenerativeLayer_DropsWhenLiveFramePassesFadeWindow) {
    timeline.setFrameRate(60.0);
    // Section break at frame 100 with fadeSeconds=0.30 → fadeFrames =
    // ceil(0.30 * 60) = 18, so the fade-out window is [100, 118).
    timeline.addSectionBreak(/*breakFrame*/100, /*color*/0u, /*fadeSeconds*/0.30);

    // Editor-baked snapshot containing a text/generative layer ending at
    // frame 100 (startFrame=40, duration=60 → layerEnd=100). The bake happens
    // at frame 110 (inside the fade window), so the layer IS a member.
    bus::SceneSnapshot scene;
    bus::GenerativeLayerSnapshot gl;
    gl.entity     = 1234;
    gl.startFrame = 40;
    gl.duration   = 60;  // layerEnd = 100, aligned with the break
    scene.generativeLayers.push_back(gl);

    // Advance the LIVE frame to 118 (= layerEnd + tail) without re-baking,
    // build the render frame. The layer must be ABSENT — before the fix it
    // lingers at sectionFadeMultiplier 1.0 (the pop).
    timeline.seekToFrame(118);
    {
        bus::RenderFrame frame;
        auth.buildRenderFrame(frame, scene);
        for (const auto& gen : frame.generativeLayers) {
            EXPECT_NE(gen.entity, 1234u)
                << "stale generative layer still present at fade-window close";
        }
    }

    // One frame earlier (117) the layer is still inside the fade window: it
    // must be PRESENT and its section-fade multiplier near zero (~1/18).
    timeline.seekToFrame(117);
    {
        bus::RenderFrame frame;
        auth.buildRenderFrame(frame, scene);
        bool found = false;
        for (const auto& gen : frame.generativeLayers) {
            if (gen.entity == 1234u) found = true;
        }
        EXPECT_TRUE(found)
            << "generative layer dropped one frame too early (inside fade)";
        EXPECT_NEAR(auth.computeSectionFadeMultiplier(/*start*/40, /*end*/100),
                    1.0f / 18.0f, 0.05f);
    }
}

TEST_F(PlaybackTimeAuthorityTest,
       NormalExtension_FadeTailAttachesAtExtendedEndIfBreakAligned) {
    // Two breaks: one at clipEnd (drives the extension), one at
    // extendedEnd (drives the tail past the extension).
    timeline.setFrameRate(30.0);
    timeline.addSectionBreak(/*breakFrame*/30,  0u, /*fadeSeconds*/0.0);
    timeline.addSectionBreak(/*breakFrame*/100, 0u, /*fadeSeconds*/0.5);  // 15-frame fade
    Clip c;
    fillClip(c, 0, 30, 100, 30.0);
    c.sectionBehavior = SectionBehavior::Normal;

    // Active through the extension.
    EXPECT_TRUE (auth.isClipActiveAtFrame(c, 99));
    EXPECT_TRUE (auth.isClipActiveAtFrame(c, 100));  // at extendedEnd / break 2
    // Section fade tail past extendedEnd (15 frames at 30fps fadeSeconds=0.5).
    EXPECT_TRUE (auth.isClipActiveAtFrame(c, 114));
    EXPECT_FALSE(auth.isClipActiveAtFrame(c, 115));
}

// The UI calls a clip without a routing "Default (All)"; the picture has to agree.
TEST_F(PlaybackTimeAuthorityTest, ClipOfADeletedScreenShowsOnAllScreens) {
    const auto screen = registry.create();
    registry.emplace<Screen>(screen);
    const auto e = registry.create();
    auto& clip = registry.emplace<Clip>(e);
    fillClip(clip, 0, 100, 100, 30.0);
    clip.loaded = true;
    clip.targetScreen = screen;
    registry.emplace<Layer>(e);
    registry.emplace<MediaLayer>(e);
    registry.emplace<Transform>(e);
    registry.emplace<VideoTexture>(e).descriptorSlot = 7;

    const auto target = [&] {
        bus::SceneSnapshot s;
        auth.buildSceneSnapshot(s);
        return s.clipCatalog.size() == 1 ? s.clipCatalog[0].targetScreen : 12345u;
    };
    EXPECT_EQ(target(), static_cast<std::uint64_t>(screen));
    // Set to "Default (All)": the old link no longer counts.
    registry.emplace<ContentRoutingRef>(e);
    EXPECT_EQ(target(), UINT64_MAX);
    registry.remove<ContentRoutingRef>(e);
    registry.remove<Screen>(screen);  // deleted, kept for undo
    EXPECT_EQ(target(), UINT64_MAX);
    registry.destroy(screen);
    EXPECT_EQ(target(), UINT64_MAX);
}
