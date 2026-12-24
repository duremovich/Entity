#include "entity/timeline/SectionFade.hpp"

#include "entity/components/Clip.hpp"
#include "entity/timeline/Timeline.hpp"

#include <algorithm>
#include <cmath>

namespace entity::timeline {

namespace {

FrameNumber tailFramesAt(const std::vector<Timeline::Section>& sections, double rawFps,
                         FrameNumber endFrame) {
    const double timelineFrameRate = rawFps > 0.0 ? rawFps : 30.0;
    for (const auto& sec : sections) {
        // breakFrame is an integer timeline frame; the clip's end must be
        // exactly on the break to get a post-end hold + fade tail.
        if (sec.breakFrame != endFrame) continue;
        // Any clip whose end aligns with a break holds for at least 1
        // frame so it stays visible while the playhead is parked at the
        // break (independent of fadeSeconds). The hold frame is
        // breakFrame == clipEnd; post-GO behavior is governed by the
        // fade ramp (or instant cut when fadeSeconds == 0). Without
        // this, a trailing-edge clip with fadeSeconds=0 would pop out
        // the moment the playhead reaches the break.
        const FrameNumber ramp = sec.fadeSeconds > 0.0
            ? static_cast<FrameNumber>(std::ceil(sec.fadeSeconds * timelineFrameRate))
            : 0;
        return std::max<FrameNumber>(1, ramp);
    }
    return 0;
}

} // namespace

FrameNumber sectionFadeTailFrames(const Timeline& timeline,
                                  FrameNumber endFrame) {
    auto [sections, rawFps] = timeline.copySectionsAndRate();
    return tailFramesAt(sections, rawFps, endFrame);
}

ClipWindow clipWindow(const Timeline& timeline, const Clip& clip) {
    auto [sections, rawFps] = timeline.copySectionsAndRate();
    const FrameNumber clipEnd = clip.startFrame + clip.duration;
    ClipWindow w;
    for (const auto& sec : sections) {
        if (sec.breakFrame != clipEnd) continue;
        w.endsAtBreak      = true;
        w.breakFadeSeconds = std::max(sec.fadeSeconds, 0.0);
        break;
    }
    w.realEnd = clip.startFrame +
        computeExtendedDuration(clip, rawFps, w.endsAtBreak, w.breakFadeSeconds);
    // The fade at the clip's end runs its full length, also when the source
    // runs out before it does.
    w.activeEnd = clipEnd + tailFramesAt(sections, rawFps, clipEnd);
    if (w.realEnd > clipEnd) {
        w.activeEnd = std::max(w.activeEnd,
                               w.realEnd + tailFramesAt(sections, rawFps, w.realEnd));
    }
    return w;
}

double sectionFadeSecondsAtBreak(const Timeline& timeline,
                                 FrameNumber endFrame) {
    auto [sections, rawFps] = timeline.copySectionsAndRate();
    (void)rawFps;
    for (const auto& sec : sections) {
        if (sec.breakFrame != endFrame) continue;
        return sec.fadeSeconds > 0.0 ? sec.fadeSeconds : 0.0;
    }
    return 0.0;
}

} // namespace entity::timeline
