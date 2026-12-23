#pragma once
// SPDX-License-Identifier: GPL-3.0-or-later WITH Plugin-Linking-Exception
//
// Slot + fence-value bookkeeping for one frames-in-flight ring (editor or
// show). Pure logic, used by D3D12Renderer, so the reuse rules are
// unit-testable without a device (#81, #131).
//
// Rules that make the values usable as "is the GPU done with this?":
//   - One ring per fence, and nothing else signals that fence. A GPU drain has
//     its own fence: if a drain moved this one, a slot's wait target could be
//     reached before the slot's work had run.
//   - One value per submitted frame, strictly increasing.
//   - A slot waits for the value that was really signaled for its last use.
//
// Not thread-safe: owned by the thread that records the frames.
#include <array>
#include <cstdint>

namespace entity::render {

template <uint32_t N>
class FrameFenceRing {
    static_assert(N > 0);

public:
    // Move to the next slot. Advances by exactly one per recorded frame, the
    // same way ImGui's DX12 backend picks its vertex/index buffer slot, so for
    // the editor the slot fenced here is the slot ImGui reuses. (The swap
    // chain's back-buffer index is not a substitute: it can repeat. See
    // docs/perf/device-hung-2026-06/diagnosis.md.)
    void advance() { m_slot = nextSlot(); }

    uint32_t slot() const { return m_slot; }
    uint32_t nextSlot() const { return (m_slot + 1) % N; }

    // Fence value to reach before `slot`'s resources may be reused. 0 = never used.
    uint64_t waitValue(uint32_t slot) const { return m_slotValue[slot]; }

    // The value the frame being recorded (or, between frames, the next one)
    // will signal. Stamp resources that frame uses with this.
    uint64_t currentValue() const { return m_lastSignaled + 1; }

    // The frame's lists have been executed: returns the value to signal now.
    uint64_t submit() {
        m_slotValue[m_slot] = ++m_lastSignaled;
        return m_lastSignaled;
    }

    void reset() { *this = FrameFenceRing{}; }

private:
    std::array<uint64_t, N> m_slotValue{};
    uint64_t m_lastSignaled = 0;
    uint32_t m_slot = N - 1;  // first advance() -> slot 0
};

} // namespace entity::render
