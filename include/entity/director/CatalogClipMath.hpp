#pragma once

// Which frame of its media a clip shows at a timeline frame, and the same from a
// bus::ClipCatalogEntry instead of the live registry. Everything that shows,
// decodes or plays a clip uses mapClipToMediaFrame (#88), so what is decoded is
// what is shown, on either thread. Pure functions: no registry, no Timeline, no
// locks.

#include "entity/bus/Message.hpp"
#include "entity/components/Clip.hpp"
#include "entity/components/ClipPlaybackPhase.hpp"
#include "entity/precomp/PrecompClock.hpp"

#include <cstdint>
#include <vector>

namespace entity {

// Reconstruct a Clip value from a ClipCatalogEntry for use with the pure
// mapToMediaFrame(const Clip&, FrameNumber) overload, isClipActiveAtFrame,
// computeSectionFadeMultiplier, and computeExtendedDuration.
// FFmpeg pointer fields stay null — only the scheduling/math fields matter.
Clip clipFromCatalog(const bus::ClipCatalogEntry& e);

// The clock a catalog entry runs on when the main timeline is at `mainFrame`: that
// frame itself, or for a clip in a precomp instance the frame of the precomp it
// shows. Everything below that takes a timeline frame and rate wants this one.
LayerClock catalogClock(const bus::PrecompClockSnapshot& c, FrameNumber mainFrame, double mainFps);

// Is the clip showing? `clock` from catalogClock.
bool isShowing(const bus::ClipCatalogEntry& e, const LayerClock& clock);

struct MappedMediaFrame {
    FrameNumber mediaFrame{0};
    // PingPong cycle parity of whichever branch produced mediaFrame (true =
    // odd cycle, playing in reverse). Always false for Freeze/Loop.
    bool pingPongReverse{false};
    // True when the clip is past its real end and mediaFrame is a held
    // frame (phase tail-hold or the realEnd-1 clamp): steer with no
    // decode-ahead and skip cache-miss recovery.
    bool inTailHold{false};
    // True when a Freeze clip has used up its source: the picture stays, the
    // sound is over.
    bool sourceEnded{false};
};

// True while the clip keeps running at a section break where the playhead is
// parked. `phase` may be null.
bool isInContinuation(const Clip& clip, const ClipPlaybackPhase* phase);

// `realEnd` is timeline::ClipWindow::realEnd. `phase` may be null.
MappedMediaFrame mapClipToMediaFrame(const Clip& clip,
                                     const ClipPlaybackPhase* phase,
                                     FrameNumber realEnd,
                                     FrameNumber timelineFrame,
                                     double timelineFrameRate);

// mapClipToMediaFrame from a catalog entry.
// nowNs is the active rate source's current time in nanoseconds (callers
// pass rateNow()*1e9 so the continuation anchor and the show-thread
// re-derivation share the same clock domain as the editor-side seed).
MappedMediaFrame mapToMediaFrameFromCatalogEx(
    const bus::ClipCatalogEntry& e,
    FrameNumber timelineFrame,
    double timelineFrameRate,
    std::int64_t nowNs);

// Frame-only convenience wrapper (buildRenderFrame's original interface).
FrameNumber mapToMediaFrameFromCatalog(const bus::ClipCatalogEntry& e,
                                       FrameNumber timelineFrame,
                                       double timelineFrameRate,
                                       std::int64_t nowNs);

// Section GO applied to the show thread's clip catalog while the editor is
// stalled. Mirrors SectionScheduler::handleGoAt: every continuing clip resumes
// (or holds, if it ends at the break) from the source frame on screen at
// `nowNs`. Keep the two in lockstep.
void applySectionGoToCatalog(std::vector<bus::ClipCatalogEntry>& catalog,
                             FrameNumber breakFrame,
                             double timelineFrameRate,
                             std::int64_t nowNs);

// End at-break continuation without a GO (the playhead was moved, or Play was
// pressed at the break). Mirrors SectionScheduler::clearAllContinuation.
void clearCatalogContinuation(std::vector<bus::ClipCatalogEntry>& catalog);

} // namespace entity
