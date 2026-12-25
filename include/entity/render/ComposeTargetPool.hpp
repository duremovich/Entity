#pragma once
// SPDX-License-Identifier: GPL-3.0-or-later WITH Plugin-Linking-Exception
#include <algorithm>
#include <cstdint>
#include <vector>

namespace entity {

// Who owns which compose target (#119). Screens, generative layers and effect
// intermediates share the renderer's fixed set of slots, which it can create and
// resize but not destroy, so a slot that falls out of use is handed out again.
//
// This is the only record of ownership. The slot stored in Screen or
// GenerativeLayer is a copy for the editor, and can be stale (undo brought the
// layer back) or belong to someone else (a duplicated screen, #117).
//
// Show thread only. No D3D12, so it is unit-tested.
class ComposeTargetPool {
public:
    static constexpr uint32_t kNone = UINT32_MAX;
    // How long an unused slot stays with its owner, so that a layer that blinks
    // in and out doesn't keep swapping slots.
    static constexpr uint32_t kKeepTicks = 60;
    // How long a guest's new size has to stand still before it gets it.
    static constexpr uint32_t kSettleTicks = 30;

    struct Backend {
        virtual ~Backend() = default;
        virtual uint32_t create(uint32_t width, uint32_t height) = 0;  // kNone = failed
        // False = deferred or failed: the old size still applies, try again.
        virtual bool resize(uint32_t slot, uint32_t width, uint32_t height) = 0;
        // The slot has a new owner: nobody may see the last one's picture.
        virtual void discard(uint32_t slot) = 0;
    };

    ComposeTargetPool(Backend& backend, uint32_t capacity)
        : m_backend(backend), m_capacity(capacity) {}

    // Start of a show tick, before anything is recorded.
    void beginTick() {
        ++m_tick;
        for (Entry& e : m_entries) {
            e.idleTicks = e.used ? 0 : e.idleTicks + 1;
            e.used = e.busy = false;
            if (e.idleTicks > kKeepTicks) e.state = State::Free;
        }
    }

    // After a take, for so many ticks: an owner whose size changes gets another slot, once.
    // A resize is deferred for a frame or more, and the outputs would show the old size.
    // Otherwise it is resized, because slots are never destroyed.
    void allowJumps(uint32_t ticks) {
        m_jumpsSince = m_tick;
        m_jumpsUntil = m_tick + ticks;
    }

    // The slot of a screen or layer, for this tick; kNone if there is none left.
    // While a resize is deferred the slot still has its old size.
    uint32_t acquire(uint64_t owner, uint32_t width, uint32_t height) {
        if (Entry* e = find(owner)) {
            e->used = true;
            if (m_guest && !e->is(width, height)) return guestResize(e->slot, width, height);
            if (jumps(*e, width, height)) {
                const uint32_t next = replace(e->slot, width, height);
                if (next != kNone) return next;
                e = find(owner);  // take() can move the entries
            }
            // Every tick, even at the right size: that is what cancels an
            // abandoned resize and rebuilds a target whose resize failed (#75).
            resize(*e, width, height);
            e->wantWidth = e->wantHeight = 0;
            return e->slot;
        }
        Entry* e = take(width, height);
        if (!e) return kNone;
        e->state     = State::Owned;
        e->owner     = owner;
        e->sizeSince = m_tick;
        m_backend.discard(e->slot);
        return e->slot;
    }

    // The owner still exists but draws nothing this tick. Returns its slot.
    uint32_t keep(uint64_t owner) {
        Entry* e = find(owner);
        if (!e) return kNone;
        e->used = true;
        return e->slot;
    }

    // A target of exactly this size for intermediate results. Free again after
    // releaseScratch(), or at the next beginTick().
    uint32_t acquireScratch(uint32_t width, uint32_t height) {
        for (Entry& e : m_entries) {
            // Reuse within a tick is fine: the compose-target barriers order the
            // earlier read before the clear.
            if (e.state == State::Scratch && !e.busy && e.is(width, height)) {
                e.used = e.busy = true;
                return e.slot;
            }
        }
        // A resize that was deferred: go on with the same slot, because starting
        // over with another one each tick might never finish.
        Entry* e = nullptr;
        for (Entry& p : m_entries) {
            if (p.state == State::Scratch && p.wantWidth == width && p.wantHeight == height) e = &p;
        }
        if (e) {
            e->used = true;
            resize(*e, width, height);
        } else {
            e = take(width, height);
            if (!e) return kNone;
            e->state = State::Scratch;
        }
        const bool ready = e->is(width, height);
        e->wantWidth  = ready ? 0 : width;
        e->wantHeight = ready ? 0 : height;
        e->busy       = ready;
        return ready ? e->slot : kNone;
    }

    void releaseScratch(uint32_t slot) {
        for (Entry& e : m_entries) {
            if (e.slot == slot && e.state == State::Scratch) e.busy = false;
        }
    }

    // Between these two the slots go to a guest: somebody who may only have what the
    // others leave. `leave` slots stay for them (a number: their sizes may not fit),
    // and nobody has to give one up. Nothing a guest does waits for the GPU, except that
    // it goes on with a scratch resize the others started.
    void beginGuest(uint32_t leave) {
        m_guest        = true;
        m_leave        = leave;
        m_guestRefused = false;
    }
    // False if it didn't get everything.
    bool endGuest() {
        m_guest = false;
        return !m_guestRefused;
    }

    uint32_t slotCount() const { return static_cast<uint32_t>(m_entries.size()); }

private:
    enum class State : uint8_t { Free, Owned, Scratch };

    struct Entry {
        uint32_t slot{kNone};
        uint32_t width{0}, height{0};  // 0 = unknown, a resize is under way
        uint32_t wantWidth{0}, wantHeight{0};  // scratch, guest: the size it will get
        uint64_t wantSince{0};                 // guest: the tick
        uint64_t sizeSince{0};                 // owned: the tick it got its size
        State    state{State::Free};
        uint64_t owner{0};
        bool     used{false};          // this tick
        bool     busy{false};          // scratch: holds a result still needed
        uint32_t idleTicks{0};

        bool is(uint32_t w, uint32_t h) const { return width == w && height == h; }
    };

    Entry* find(uint64_t owner) {
        for (Entry& e : m_entries) {
            if (e.state == State::Owned && e.owner == owner) return &e;
        }
        return nullptr;
    }

    // A resize waits for the GPU, so the guest gets another slot instead. Not for every
    // size on the way while somebody drags it: that would fill the pool.
    uint32_t guestResize(uint32_t slot, uint32_t width, uint32_t height) {
        const auto old = [&]() -> Entry& {  // take() can move the entries
            return *std::find_if(m_entries.begin(), m_entries.end(),
                                 [&](const Entry& e) { return e.slot == slot; });
        };
        Entry& e = old();
        if (e.wantWidth != width || e.wantHeight != height) {
            e.wantWidth  = width;
            e.wantHeight = height;
            e.wantSince  = m_tick;
        }
        if (m_tick - e.wantSince < kSettleTicks) return slot;
        const uint32_t next = replace(slot, width, height);
        return next != kNone ? next : slot;
    }

    // Once, not for each step if somebody drags the size then: that would fill the pool.
    bool jumps(const Entry& e, uint32_t width, uint32_t height) const {
        if (m_tick >= m_jumpsUntil || e.width == 0 || e.is(width, height)) return false;
        if (e.sizeSince >= m_jumpsSince) return false;
        return m_entries.size() < m_capacity ||
               std::any_of(m_entries.begin(), m_entries.end(), [&](const Entry& p) {
                   return p.state == State::Free && !p.used && p.is(width, height);
               });
    }

    // Gives the owner of a slot another one, of this size.
    uint32_t replace(uint32_t slot, uint32_t width, uint32_t height) {
        Entry* next = take(width, height);
        if (!next) return kNone;
        for (Entry& e : m_entries) {
            if (e.slot != slot) continue;
            next->state     = State::Owned;
            next->owner     = e.owner;
            next->sizeSince = m_tick;
            e.state         = State::Free;
        }
        m_backend.discard(next->slot);
        return next->slot;
    }

    void resize(Entry& e, uint32_t width, uint32_t height) {
        const bool ok = m_backend.resize(e.slot, width, height);
        if (!e.is(width, height)) e.sizeSince = m_tick;
        e.width  = ok ? width : 0;
        e.height = ok ? height : 0;
    }

    // A slot for a new user: a free one of the right size, else a new one, else
    // whichever has been out of use longest (resizing waits for the GPU, so that
    // comes last). Never one used this tick or the last: it may be in a command
    // list that isn't submitted yet, which the resize can't wait for.
    Entry* take(uint32_t width, uint32_t height) {
        Entry* pick = nullptr;
        if (m_guest) {
            uint32_t taken = 0;
            for (const Entry& e : m_entries) taken += e.state != State::Free || e.used;
            if (taken + m_leave >= m_capacity) {
                m_guestRefused = true;
                return nullptr;
            }
        }
        for (Entry& e : m_entries) {
            if (e.state == State::Free && !e.used && e.is(width, height)) pick = &e;
        }
        if (!pick && m_entries.size() + (m_guest ? m_leave : 0) < m_capacity) {
            const uint32_t slot = m_backend.create(width, height);
            if (slot != kNone) {
                m_entries.push_back({slot, width, height});
                pick = &m_entries.back();
            }
        }
        if (!pick && m_guest) {
            m_guestRefused = true;
            return nullptr;
        }
        if (!pick) {
            for (Entry& e : m_entries) {
                if (!e.used && e.idleTicks > 0 && (!pick || e.idleTicks > pick->idleTicks)) {
                    pick = &e;
                }
            }
            if (pick) resize(*pick, width, height);
        }
        if (pick) {
            pick->used = true;
            pick->idleTicks = 0;
            pick->wantWidth = pick->wantHeight = 0;
        }
        return pick;
    }

    Backend&           m_backend;
    uint32_t           m_capacity;
    std::vector<Entry> m_entries;
    bool               m_guest{false};
    bool               m_guestRefused{false};
    uint32_t           m_leave{0};
    uint64_t           m_tick{0};
    uint64_t           m_jumpsSince{0};
    uint64_t           m_jumpsUntil{0};
};

} // namespace entity
