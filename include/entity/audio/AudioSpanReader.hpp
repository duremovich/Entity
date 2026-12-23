#pragma once
// SPDX-License-Identifier: GPL-3.0-or-later WITH Plugin-Linking-Exception
#include "entity/components/Clip.hpp"  // PlaybackMode
#include <algorithm>
#include <cstdint>
#include <vector>

namespace entity {

// How many samples until a clip's audio repeats; 0 = it doesn't (Freeze).
// `span` is the length between the clip's in and out points.
inline int64_t audioLoopPeriod(PlaybackMode mode, int64_t span) {
    switch (mode) {
        case PlaybackMode::Loop:     return span;
        case PlaybackMode::PingPong: return span * 2;  // there and back
        case PlaybackMode::Freeze:   break;
    }
    return 0;
}

// Turns a decoder, which can only seek and read forward, into the endless audio
// of a clip: trimmed to its in and out points and looped, reversed or silent
// after the end. Exact to the sample, because over many loops any error adds up
// against the picture (#78). Silence where the file has no audio.
//
// Decoder: void seekToOutputSample(int64_t);
//          size_t decodeChunk(std::vector<float>& out, size_t maxFrames);
//              appends stereo frames, may append more; 0 = end of stream
template <class Decoder>
class AudioSpanReader {
public:
    explicit AudioSpanReader(Decoder& decoder) : m_decoder(decoder) {}

    // `position` counts from the in point; for PingPong the way back is
    // [span, 2*span).
    void seek(int64_t inPoint, int64_t outPoint, int64_t position) {
        m_in   = inPoint;
        m_span = std::max<int64_t>(outPoint - inPoint, 1);
        m_pos  = std::max<int64_t>(position, 0);
    }

    // Replaces `out` with exactly `frames` stereo frames.
    void read(std::vector<float>& out, size_t frames, PlaybackMode mode) {
        out.assign(frames * 2, 0.0f);
        const int64_t period = audioLoopPeriod(mode, m_span);
        int64_t done = 0;
        const int64_t total = static_cast<int64_t>(frames);
        while (done < total) {
            if (period > 0) m_pos %= period;
            float* dst = out.data() + done * 2;
            int64_t run = total - done;
            if (m_pos < m_span) {
                run = std::min(run, m_span - m_pos);
                readMedia(m_in + m_pos, run, dst);
            } else if (period > 0) {
                run = std::min(run, period - m_pos);
                readMedia(m_in + period - m_pos - run, run, dst);
                for (int64_t a = 0, b = run - 1; a < b; ++a, --b) {
                    std::swap(dst[a * 2], dst[b * 2]);
                    std::swap(dst[a * 2 + 1], dst[b * 2 + 1]);
                }
            }  // else: past the end of a Freeze clip, silence
            m_pos += run;
            done  += run;
        }
    }

private:
    void readMedia(int64_t mediaPos, int64_t frames, float* dst) {
        if (mediaPos != m_mediaPos) {
            m_decoder.seekToOutputSample(mediaPos);
            m_decoded.clear();
            m_taken = 0;
        }
        m_mediaPos = mediaPos + frames;
        while (frames > 0) {
            if (m_taken * 2 == m_decoded.size()) {
                m_decoded.clear();
                m_taken = 0;
                if (m_decoder.decodeChunk(m_decoded, static_cast<size_t>(frames)) == 0) {
                    return;  // end of file: dst is silent already
                }
            }
            const size_t n = std::min(static_cast<size_t>(frames),
                                      m_decoded.size() / 2 - m_taken);
            std::copy_n(m_decoded.data() + m_taken * 2, n * 2, dst);
            m_taken += n;
            dst     += n * 2;
            frames  -= static_cast<int64_t>(n);
        }
    }

    Decoder&           m_decoder;
    int64_t            m_in{0}, m_span{1};
    int64_t            m_pos{0};
    int64_t            m_mediaPos{INT64_MIN};  // what readMedia continues from
    std::vector<float> m_decoded;              // left over from the last chunk
    size_t             m_taken{0};             // frames of it already used
};

} // namespace entity
