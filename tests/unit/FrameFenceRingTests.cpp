#include "entity/render/FrameFenceRing.hpp"
#include <gtest/gtest.h>

#include <deque>

using entity::render::FrameFenceRing;

namespace {

constexpr uint32_t N = 2;

// A direct queue that runs only when told to: each entry is a frame's lists
// followed by its fence signal.
struct FakeQueue {
    std::deque<uint64_t> pending;
    uint64_t completed = 0;

    void enqueue(uint64_t value) { pending.push_back(value); }
    void runOne() {
        completed = pending.front();  // ID3D12Fence sets, it does not max
        pending.pop_front();
    }
    void runUntil(uint64_t value) {
        while (completed < value && !pending.empty()) runOne();
    }
};

} // namespace

// ImGui picks its buffer slot from a free-running counter (UINT_MAX, ++ before
// use). The fenced slot must follow it even when the swap chain repeats a
// back-buffer index.
TEST(FrameFenceRing, SlotMatchesImGuiCounter) {
    FrameFenceRing<N> ring;
    uint32_t imguiCounter = UINT32_MAX;
    for (int i = 0; i < 7; ++i) {
        ring.advance();
        ++imguiCounter;
        EXPECT_EQ(ring.slot(), imguiCounter % N);
        ring.submit();
    }
}

TEST(FrameFenceRing, UnusedSlotNeedsNoWait) {
    FrameFenceRing<N> ring;
    ring.advance();
    EXPECT_EQ(ring.waitValue(0), 0u);
    EXPECT_EQ(ring.waitValue(1), 0u);
}

// The old show ring signaled 1,1,2,2,...: slot 1's wait was met by slot 0's
// signal while slot 1's own frame was still running.
TEST(FrameFenceRing, EveryFrameSignalsItsOwnValue) {
    FrameFenceRing<N> ring;
    uint64_t previous = 0;
    for (int i = 0; i < 6; ++i) {
        ring.advance();
        const uint64_t stamp = ring.currentValue();
        const uint64_t signaled = ring.submit();
        EXPECT_EQ(stamp, signaled);
        EXPECT_GT(signaled, previous);
        EXPECT_EQ(ring.waitValue(ring.slot()), signaled);
        previous = signaled;
    }
}

// With the GPU as far behind as the waits allow, a slot is only ever reused
// after its previous frame has completed.
TEST(FrameFenceRing, SlotIsNeverReusedWhileItsLastFrameIsPending) {
    FrameFenceRing<N> ring;
    FakeQueue gpu;
    uint64_t lastUse[N] = {};
    for (int i = 0; i < 20; ++i) {
        ring.advance();
        gpu.runUntil(ring.waitValue(ring.slot()));
        EXPECT_GE(gpu.completed, lastUse[ring.slot()]) << "frame " << i;
        lastUse[ring.slot()] = ring.submit();
        gpu.enqueue(lastUse[ring.slot()]);
    }
    EXPECT_LE(gpu.pending.size(), N);
}

// Skipping a submit (Close failed, device lost) must not leave the slot
// waiting for a value nobody will signal.
TEST(FrameFenceRing, SkippedSubmitKeepsTheOldWaitValue) {
    FrameFenceRing<N> ring;
    ring.advance();
    const uint64_t first = ring.submit();
    ring.advance();
    ring.advance();  // slot 0 again; slot 1's frame was never submitted
    EXPECT_EQ(ring.waitValue(0), first);
    EXPECT_EQ(ring.waitValue(1), 0u);
    EXPECT_EQ(ring.currentValue(), first + 1);
}
