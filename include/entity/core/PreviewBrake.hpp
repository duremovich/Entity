#pragma once

#include <chrono>

namespace entity {

/**
 * When the show thread may draw the preview of a hold (ADR-0031). The program comes
 * first: a show frame that is late, or that had a lot to do, stops the preview for half
 * a second. Twice a second it gets its turn all the same, or the picture would stand
 * still without a word.
 */
class PreviewBrake {
public:
    using Clock = std::chrono::steady_clock;
    static constexpr std::chrono::milliseconds kPause{500};
    static constexpr std::chrono::milliseconds kMuchWork{8};

    /** Every show frame. `work`: what it took so far, without waiting for the GPU. */
    void frame(Clock::time_point now, Clock::duration work) {
        const double ms = std::chrono::duration<double, std::milli>(now - m_lastFrame).count();
        m_lastFrame     = now;
        // The first frame, or one after a break (project load): nothing to compare with.
        const bool gap = ms > 250.0;
        if (work > kMuchWork || gap || (m_usualMs > 0.0 && ms > 1.4 * m_usualMs)) m_late = now;
        if (!gap) m_usualMs = m_usualMs > 0.0 ? m_usualMs + 0.02 * (ms - m_usualMs) : ms;
    }

    bool mayDraw(Clock::time_point now) const {
        return now - m_late >= kPause || now - m_drawn >= kPause;
    }
    void drawn(Clock::time_point now) { m_drawn = now; }

private:
    Clock::time_point m_lastFrame{};
    Clock::time_point m_late{};
    Clock::time_point m_drawn{};
    double            m_usualMs{0.0};
};

} // namespace entity
