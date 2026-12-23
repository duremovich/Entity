#pragma once
// SPDX-License-Identifier: GPL-3.0-or-later WITH Plugin-Linking-Exception
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdlib>

namespace entity {

// Where an audio worker was last told to be. Times are steady_clock ns.
struct AudioSteerPoint {
    int64_t expected;  // clip-local output samples
    int64_t steeredNs; // when it was last steered
    int64_t movedNs;   // when `expected` last changed, or the transport was last
                       // seen not playing
};

// Did the playhead jump (scrub, seek), so the audio must seek too? A seek
// empties the ring buffer, which is an audible dropout, so anything ordinary
// playback explains must not count. Within 3 timeline ticks of jitter, that is:
//   - it stood still (paused, or idle since the last steer);
//   - it kept playing since the last steer (editor stall, #74);
//   - it froze while playing and then caught up (show-thread hitch: the steering
//     thread went on ticking against a frozen playhead). The sound card played
//     through that, so the audio already is where the playhead lands.
// Each is an exact position, not a range: accepting everything in between would
// swallow real scrubs and leave the audio at the wrong place for good.
inline bool isAudioReposition(const AudioSteerPoint& last, int64_t expected,
                              int64_t nowNs, int rate, double timelineFps) {
    const auto elapsedSamples = [&](int64_t sinceNs) {
        return sinceNs > 0 && nowNs > sinceNs
            ? static_cast<int64_t>(std::ceil(static_cast<double>(nowNs - sinceNs) * 1e-9 * rate))
            : int64_t{0};
    };
    const int64_t moved = expected - last.expected;
    const int64_t off   = std::min({std::abs(moved),
                                    std::abs(moved - elapsedSamples(last.steeredNs)),
                                    std::abs(moved - elapsedSamples(last.movedNs))});
    return off > static_cast<int64_t>(std::ceil(rate / timelineFps * 3.0));
}

} // namespace entity
