#pragma once
// SPDX-License-Identifier: GPL-3.0-or-later WITH Plugin-Linking-Exception
//
// The one way to destroy or replace a GPU resource that editor or show command
// lists may still reference (#92). Pure logic, no D3D12, so it is unit-tested.
//
//   RetireGate       one resource. Used directly for in-place recreates
//                    (compose-target resize, video-slot dimension change).
//   SlotRetireQueue  a pool of slots whose frees are scheduled from any thread
//                    and carried out by the show thread without blocking
//                    (video textures, meshes).
//
// Everything belongs to the show thread, except isReadable(), schedule() and
// hasPending() (any thread) and reset() (after both threads have stopped).
//
// Not covered here: a stale reference to a slot that has since been given to
// someone else. That is TextureUploader's slot generation (#90), which has to
// be checked under the pool's own lock together with the upload.
#include "entity/profile/Tracy.hpp"
#include "entity/render/EditorReadGate.hpp"

#include <array>
#include <atomic>
#include <cstdint>
#include <mutex>
#include <vector>

namespace entity {

class RetireGate {
public:
    // Editor thread. False = skip this resource for the rest of the frame.
    // Check before any other read of it.
    bool isReadable() const { return m_gate.isReadable(); }

    // Recreate in place. Call every tick until it returns true: editor frames
    // that may hold the old handles have then been submitted. The caller must
    // still prove the GPU idle before touching the resource. If the calls stop
    // (the change was reverted, the owner went away), endTick() reopens the
    // gate, so an abandoned attempt can't blank the resource for good.
    bool tryBeginRecreate(const EditorFrameTracker& tracker) {
        m_driven = true;
        m_gate.close(tracker);
        return m_gate.mayMutate(tracker);
    }

    // The new resource can be read now, or the recreate isn't needed after all.
    // When its contents are only recorded and not yet executed, don't call
    // this: endTick() of the next frame reopens the gate after they have run.
    void open() { m_gate.open(); }

    // Show-side draws and uploads must refuse a retiring resource, or the
    // retire's fence targets would not cover them. Stays true until the end of
    // the tick that freed it: a frame built before the free must not write into
    // the slot if the editor has already handed it out again.
    bool isRetiring() const { return m_state != State::Live; }

    // End of a show tick.
    void endTick() {
        if (m_state == State::Freed) m_state = State::Live;
        // A retiring gate stays closed even on a tick that skipped the queue.
        if (!m_driven && m_state == State::Live) m_gate.open();
        m_driven = false;
    }

private:
    template <uint32_t N> friend class SlotRetireQueue;
    enum class State : uint8_t { Live, Retiring, Freed };

    EditorReadGate m_gate;
    bool  m_driven{false};  // touched this tick, so the closed gate is intended
    State m_state{State::Live};
};

// The fences a SlotRetireQueue uses as proof of completion. A signal enqueued
// on a queue completes only after everything enqueued on it before. Each fence
// must be signaled only through this interface.
struct IRetireFences {
    virtual ~IRetireFences() = default;
    virtual uint64_t signalCopy() = 0;    // returns the value signaled
    virtual uint64_t signalDirect() = 0;
    virtual uint64_t copyCompleted() = 0;
    virtual uint64_t directCompleted() = 0;
};

template <uint32_t N>
class SlotRetireQueue {
public:
    // Any thread. The caller must have dropped its own reference to the slot.
    void schedule(uint32_t slot) {
        if (slot >= N) return;
        m_outstanding.fetch_add(1);
        std::lock_guard<LockableBase(std::mutex)> lk(m_mutex);
        m_scheduled.push_back(slot);
    }

    // Any thread. True while a scheduled free has not been carried out.
    bool hasPending() const { return m_outstanding.load() != 0; }

    // Forget everything pending. Only when neither thread is running and the
    // pool's resources are being destroyed anyway.
    void reset() {
        for (const Pending& p : m_pending) {
            m_gates[p.slot].m_state = RetireGate::State::Live;
        }
        m_pending.clear();
        m_scheduled.clear();
        m_outstanding = 0;
        endTick();  // gates driven this tick
        endTick();
    }

    RetireGate&       operator[](uint32_t slot)       { return m_gates[slot]; }
    const RetireGate& operator[](uint32_t slot) const { return m_gates[slot]; }

    bool isReadable(uint32_t slot) const { return slot < N && m_gates[slot].isReadable(); }
    bool isRetiring(uint32_t slot) const { return slot < N && m_gates[slot].isRetiring(); }

    // Start of a show tick, before anything is recorded. Calls freeSlot(slot)
    // for each slot nothing can reference any more. Never waits for the GPU:
    // this runs at section breaks and clip deletes, where that would hitch the
    // output. (Releasing the resources does cost this thread some time.)
    template <typename FreeFn>
    void beginTick(const EditorFrameTracker& tracker, IRetireFences& fences,
                   FreeFn&& freeSlot) {
        const size_t firstNew = m_pending.size();
        {
            std::lock_guard<LockableBase(std::mutex)> lk(m_mutex);
            for (uint32_t slot : m_scheduled) {
                RetireGate& g = m_gates[slot];
                if (g.m_state != RetireGate::State::Live) {  // scheduled twice
                    m_outstanding.fetch_sub(1);
                    continue;
                }
                g.m_gate.close(tracker);
                g.m_state = RetireGate::State::Retiring;
                m_pending.push_back({slot});
            }
            m_scheduled.clear();
        }
        if (m_pending.empty()) return;
        ZoneScopedN("SlotRetireQueue");

        // Copy queue: the slot takes no uploads from here on, so one signal now
        // covers them all.
        if (firstNew < m_pending.size()) {
            const uint64_t value = fences.signalCopy();
            for (size_t i = firstNew; i < m_pending.size(); ++i) {
                m_pending[i].copyTarget = value;
            }
        }

        const uint64_t copyDone   = fences.copyCompleted();
        const uint64_t directDone = fences.directCompleted();
        uint64_t directSignal = 0;  // at most one per tick
        size_t kept = 0;
        for (Pending p : m_pending) {
            RetireGate& g = m_gates[p.slot];
            // Direct queue: wait until the editor frames that could have used
            // the slot are submitted, so the signal lands behind them.
            if (p.directTarget == 0 && g.m_gate.mayMutate(tracker)) {
                if (directSignal == 0) directSignal = fences.signalDirect();
                p.directTarget = directSignal;
            }
            const bool idle = p.directTarget != 0 && directDone >= p.directTarget &&
                              copyDone >= p.copyTarget;
            if (!idle) {
                m_pending[kept++] = p;
                continue;
            }
            // Free, then reopen: a reader that gets through the gate must never
            // see the resource half destroyed.
            freeSlot(p.slot);
            g.m_gate.open();
            g.m_state = RetireGate::State::Freed;
            m_outstanding.fetch_sub(1);
        }
        m_pending.resize(kept);
    }

    // End of a show tick. Must run on every tick, including failed ones, and
    // ticks that render nothing need beginTick() too, or frees pile up.
    void endTick() {
        for (RetireGate& g : m_gates) g.endTick();
    }

private:
    struct Pending {
        uint32_t slot{0};
        uint64_t copyTarget{0};
        uint64_t directTarget{0};  // 0 = not signaled yet
    };

    std::array<RetireGate, N> m_gates;
    std::vector<Pending>      m_pending;    // show thread
    TracyLockable(std::mutex, m_mutex);
    std::vector<uint32_t>     m_scheduled;  // guarded by m_mutex
    std::atomic<uint32_t>     m_outstanding{0};
};

} // namespace entity
