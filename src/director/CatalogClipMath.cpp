#include "entity/director/CatalogClipMath.hpp"

#include "entity/timeline/PlaybackWrap.hpp"

#include <algorithm>
#include <cmath>

namespace entity {

Clip clipFromCatalog(const bus::ClipCatalogEntry& e) {
    Clip c;
    c.startFrame       = e.startFrame;
    c.duration         = e.duration;
    c.mediaStartFrame  = e.mediaStartFrame;
    c.mediaOutFrame    = e.mediaOutFrame;
    c.leadFrames       = e.leadFrames;
    c.totalMediaFrames = e.totalMediaFrames;
    c.framerate        = e.framerate;
    c.playbackMode     = static_cast<PlaybackMode>(e.playbackMode);
    c.sectionBehavior  = static_cast<SectionBehavior>(e.sectionBehavior);
    // targetScreen: convert from uint64 back to entt::entity
    c.targetScreen = (e.targetScreen == UINT64_MAX)
        ? entt::null
        : static_cast<entt::entity>(static_cast<std::uint32_t>(e.targetScreen));
    return c;
}

LayerClock catalogClock(const bus::PrecompClockSnapshot& c, FrameNumber mainFrame, double mainFps) {
    if (!c.inUse()) return {true, mainFrame, mainFps, false};
    PrecompInstanceParams p;
    p.instanceStartFrame  = c.startFrame;
    p.instanceDuration    = c.duration;
    p.innerStartFrame     = c.innerStartFrame;
    p.leadFrames          = c.leadFrames;
    p.definitionDuration  = c.definitionDuration;
    p.definitionFrameRate = c.definitionFrameRate;
    p.speed               = c.speed;
    p.playbackMode        = static_cast<PlaybackMode>(c.playbackMode);
    const PrecompFrameResult r = mapOuterToInnerFrame(p, mainFrame, mainFps);
    return {r.active, r.innerFrame, p.definitionFrameRate, r.pingPongReverse};
}

bool isShowing(const bus::ClipCatalogEntry& e, const LayerClock& clock) {
    return clock.active && clock.frame >= e.startFrame &&
           (clock.frame < e.startFrame + e.duration || clock.frame < e.activeEndFrame);
}

bool isInContinuation(const Clip& clip, const ClipPlaybackPhase* phase) {
    // The behavior dropdown is live UI: a continuing clip that is switched to
    // Locked at the break freezes, whatever its phase says.
    return phase && phase->inContinuation &&
           clip.sectionBehavior == SectionBehavior::Normal;
}

MappedMediaFrame mapClipToMediaFrame(const Clip& clip,
                                     const ClipPlaybackPhase* phase,
                                     FrameNumber realEnd,
                                     FrameNumber timelineFrame,
                                     double timelineFrameRate) {
    MappedMediaFrame result;
    const FrameNumber sourceLength = effectivePlaybackLength(clip);
    FrameNumber sourceLocalFrame = 0;

    if (timelineFrame >= realEnd && phase && phase->tailHoldMediaFrame >= 0) {
        // Hold what was on screen at GO (SectionScheduler), which for a clip
        // that cycled at the break isn't where the timeline would put it.
        result.mediaFrame = phase->tailHoldMediaFrame;
        result.inTailHold = true;
        return result;
    }

    const bool continuing = isInContinuation(clip, phase);
    // Past its real end the clip holds the last frame it showed: not the end
    // of the trimmed source, which a shorter clip never got to.
    if (!continuing && timelineFrame >= realEnd) {
        timelineFrame = realEnd - 1;
        result.inTailHold = true;
    }

    if (continuing) {
        // The timeline stands still at the break; the clip's own phase runs.
        sourceLocalFrame = static_cast<FrameNumber>(
            std::floor(std::max(phase->sourcePhaseFrames, 0.0)));
    } else if (phase && phase->postBreakMediaAnchor >= 0 &&
               timelineFrame >= phase->anchorTimelineFrame) {
        // After a GO, carry on from the frame that was on screen. An anchor
        // ahead of the playhead is stale (a slow drag back can miss the reset
        // in resetAnchorsAcrossScrub) and would freeze the clip.
        const double ratio = (timelineFrameRate > 0.0)
            ? clip.framerate / timelineFrameRate : 1.0;
        const double local =
            static_cast<double>(phase->postBreakMediaAnchor - clip.mediaStartFrame) +
            static_cast<double>(timelineFrame - phase->anchorTimelineFrame) * ratio;
        sourceLocalFrame = static_cast<FrameNumber>(std::floor(std::max(local, 0.0)));
    } else {
        sourceLocalFrame =
            sourceFramesAt(clip, timelineFrame - clip.startFrame, timelineFrameRate);
    }

    const WrapResult w = wrapLocalFrame(clip.playbackMode, sourceLength, sourceLocalFrame);
    result.mediaFrame      = clip.mediaStartFrame + w.frame;
    result.pingPongReverse = w.reverse;
    result.sourceEnded     = clip.playbackMode == PlaybackMode::Freeze &&
                             sourceLocalFrame >= sourceLength;
    return result;
}

MappedMediaFrame mapToMediaFrameFromCatalogEx(
        const bus::ClipCatalogEntry& e,
        FrameNumber timelineFrame,
        double timelineFrameRate,
        std::int64_t nowNs) {
    const Clip clip = clipFromCatalog(e);
    const FrameNumber realEnd = clip.startFrame +
        entity::computeExtendedDuration(clip, timelineFrameRate,
                                        e.endAlignsWithSectionBreak,
                                        e.endingBreakFadeSeconds);
    ClipPlaybackPhase phase;
    phase.inContinuation       = e.phase_inContinuation;
    phase.tailHoldMediaFrame   = e.phase_tailHoldMediaFrame;
    phase.postBreakMediaAnchor = e.phase_postBreakMediaAnchor;
    phase.anchorTimelineFrame  = e.phase_anchorTimelineFrame;
    phase.sourcePhaseFrames    = e.phase_sourcePhaseFrames;
    // NEW-08: the baked phase goes stale while the editor is stalled, so derive
    // it from its wall-clock anchor, as SectionScheduler::advanceContinuation
    // does. No anchor (0) = use the baked value.
    if (e.phase_continuationStartTimeNs > 0) {
        phase.sourcePhaseFrames = e.phase_continuationSeedFrames +
            static_cast<double>(nowNs - e.phase_continuationStartTimeNs) * 1e-9 *
                clip.framerate;
    }
    return mapClipToMediaFrame(clip, e.hasPhase ? &phase : nullptr, realEnd,
                               timelineFrame, timelineFrameRate);
}

FrameNumber mapToMediaFrameFromCatalog(const bus::ClipCatalogEntry& e,
                                       FrameNumber timelineFrame,
                                       double timelineFrameRate,
                                       std::int64_t nowNs) {
    return mapToMediaFrameFromCatalogEx(e, timelineFrame, timelineFrameRate,
                                        nowNs).mediaFrame;
}

void applySectionGoToCatalog(std::vector<bus::ClipCatalogEntry>& catalog,
                             FrameNumber breakFrame,
                             double timelineFrameRate,
                             std::int64_t nowNs) {
    for (auto& e : catalog) {
        const Clip clip = clipFromCatalog(e);
        if (!e.hasPhase || clip.framerate <= 0.0 ||
            clip.sectionBehavior != SectionBehavior::Normal) {
            continue;
        }
        const FrameNumber extended = entity::computeExtendedDuration(
            clip, timelineFrameRate, e.endAlignsWithSectionBreak, e.endingBreakFadeSeconds);
        const bool endsHere = clip.startFrame + clip.duration == breakFrame &&
                              extended <= clip.duration;

        if (clip.startFrame == breakFrame) {
            // Queued at the break: first visible frame is the clip's first.
            e.phase_postBreakMediaAnchor =
                clip.mediaStartFrame + sourceFramesAt(clip, 0, timelineFrameRate);
            e.phase_anchorTimelineFrame  = clip.startFrame + 1;
        } else if (e.phase_inContinuation && effectivePlaybackLength(clip) > 0) {
            const MappedMediaFrame onScreen =
                mapToMediaFrameFromCatalogEx(e, breakFrame, timelineFrameRate, nowNs);
            if (endsHere) {
                e.phase_tailHoldMediaFrame = onScreen.mediaFrame;
            } else {
                e.phase_postBreakMediaAnchor = clip.mediaStartFrame +
                    loopPosition({onScreen.mediaFrame - clip.mediaStartFrame,
                                  onScreen.pingPongReverse},
                                 effectivePlaybackLength(clip));
                e.phase_anchorTimelineFrame  = breakFrame + 1;
            }
        }
    }
    clearCatalogContinuation(catalog);
}

void clearCatalogContinuation(std::vector<bus::ClipCatalogEntry>& catalog) {
    for (auto& e : catalog) {
        e.phase_inContinuation          = false;
        e.phase_sourcePhaseFrames       = 0.0;
        e.phase_continuationStartTimeNs = 0;
        e.phase_continuationSeedFrames  = 0.0;
    }
}

} // namespace entity
