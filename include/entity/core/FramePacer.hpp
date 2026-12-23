#pragma once
// SPDX-License-Identifier: GPL-3.0-or-later WITH Plugin-Linking-Exception
#include <chrono>

namespace entity {

// Deadlines for a fixed-rate loop. A frame that runs late is made up for by the
// next ones, which keeps the average rate; after a longer stall the missed ticks
// are dropped instead, or the loop would run flat out until it caught up (#134).
class FramePacer {
public:
    using Clock = std::chrono::steady_clock;

    FramePacer(Clock::time_point start, std::chrono::nanoseconds period)
        : m_period(period), m_next(start + period) {}

    // End of a tick: sleep until the returned time (it may already have passed).
    Clock::time_point next(Clock::time_point now) {
        if (now > m_next + kMaxLate * m_period) m_next = now;
        const Clock::time_point wake = m_next;
        m_next += m_period;
        return wake;
    }

private:
    static constexpr int kMaxLate = 3;  // ticks

    std::chrono::nanoseconds m_period;
    Clock::time_point        m_next;
};

} // namespace entity
