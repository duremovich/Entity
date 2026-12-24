#pragma once
// SPDX-License-Identifier: GPL-3.0-or-later WITH Plugin-Linking-Exception
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdlib>

namespace entity {

// Where an audio worker was last told to be. Times are steady_clock ns.
struct AudioSteerPoint {
    int64_t expected;  // output samples, as AudioSpanReader::seek counts them
    int64_t steeredNs; // when it was last steered
    int64_t movedNs;   // when `expected` last changed, or the transport was last
                       // seen not playing
    int64_t playedUs{0};  // the playhead without its jumps (Timeline::getJumpedTime)
};

// Did the playhead jump (scrub, seek), so the audio must seek too? A seek
// empties the ring buffer, which is an audible dropout, so anything ordinary
// playback explains must not count. Within 3 timeline ticks of jitter, that is:
//   - it stood still (paused, or idle since the last steer);
//   - it kept playing since the last steer (editor stall, #74);
//   - it froze while playing and then caught up (show-thread hitch: the steering
//     thread went on ticking against a frozen playhead). The sound card played
//     through that, so the audio already is where the playhead lands.
//     The times say little if the steering thread was late as well, so the
//     timeline also keeps count of what was played.
// Each is an exact position, not a range: accepting everything in between would
// swallow real scrubs and leave the audio at the wrong place for good.
//
// `period` is audioLoopPeriod(): the end of a loop is next to its start, and the
// worker loops by itself, so a wrap is no jump (#78).
inline bool isAudioReposition(const AudioSteerPoint& last, int64_t expected,
                              int64_t nowNs, int rate, double timelineFps,
                              int64_t period = 0, int64_t playedUs = 0) {
    const auto elapsedSamples = [&](int64_t sinceNs) {
        return sinceNs > 0 && nowNs > sinceNs
            ? static_cast<int64_t>(std::ceil(static_cast<double>(nowNs - sinceNs) * 1e-9 * rate))
            : int64_t{0};
    };
    const auto distance = [&](int64_t samples) {
        if (period <= 0) return std::abs(samples);
        const int64_t d = std::abs(samples) % period;
        return std::min(d, period - d);
    };
    const int64_t moved  = expected - last.expected;
    const int64_t played = static_cast<int64_t>(
        static_cast<double>(playedUs - last.playedUs) * 1e-6 * rate);
    const int64_t off   = std::min({distance(moved),
                                    distance(moved - elapsedSamples(last.steeredNs)),
                                    distance(moved - elapsedSamples(last.movedNs)),
                                    distance(moved - played)});
    return off > static_cast<int64_t>(std::ceil(rate / timelineFps * 3.0));
}

} // namespace entity
