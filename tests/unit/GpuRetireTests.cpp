// RetireGate and SlotRetireQueue (#92): when a GPU resource that editor or show
// command lists may reference can be destroyed.
#include "entity/render/GpuRetire.hpp"
#include <gtest/gtest.h>

#include <atomic>
#include <chrono>
#include <thread>
#include <vector>

using namespace entity;

namespace {

struct FakeFences : IRetireFences {
    uint64_t copySignaled = 0, directSignaled = 0;
    uint64_t copyDone = 0, directDone = 0;
    uint64_t signalCopy() override { return ++copySignaled; }
    uint64_t signalDirect() override { return ++directSignaled; }
    uint64_t copyCompleted() override { return copyDone; }
    uint64_t directCompleted() override { return directDone; }
    void finishAll() { copyDone = copySignaled; directDone = directSignaled; }
};

struct Rig {
    EditorFrameTracker tracker;
    FakeFences fences;
    SlotRetireQueue<4> queue;
    std::vector<uint32_t> freed;

    void begin() {
        queue.beginTick(tracker, fences,
                        [this](uint32_t s) {
                            EXPECT_FALSE(queue.isReadable(s)) << "reopened before the free";
                            freed.push_back(s);
                        });
    }
    void tick() { begin(); queue.endTick(); }
};

using Slots = std::vector<uint32_t>;

} // namespace

TEST(RetireGate, RecreateWaitsForTheEditorFrameBeingRecorded) {
    EditorFrameTracker tracker;
    RetireGate gate;
    tracker.beginFrame();
    EXPECT_FALSE(gate.tryBeginRecreate(tracker));
    EXPECT_FALSE(gate.isReadable());
    gate.endTick();
    EXPECT_FALSE(gate.isReadable()) << "retried every tick: must stay closed";
    tracker.endFrame();
    EXPECT_TRUE(gate.tryBeginRecreate(tracker));
    gate.open();
    EXPECT_TRUE(gate.isReadable());
}

TEST(RetireGate, AbandonedRecreateReopens) {
    EditorFrameTracker tracker;
    RetireGate gate;
    tracker.beginFrame();
    gate.tryBeginRecreate(tracker);
    gate.endTick();   // the attempt was made this tick
    gate.endTick();   // no attempt this tick
    EXPECT_TRUE(gate.isReadable());
}

TEST(SlotRetireQueue, FreesOnlyAfterBothQueuesHavePassed) {
    Rig r;
    r.queue.schedule(2);
    r.tick();
    EXPECT_FALSE(r.queue.isReadable(2));
    EXPECT_TRUE(r.queue.isRetiring(2));
    r.fences.directDone = r.fences.directSignaled;
    r.tick();
    EXPECT_TRUE(r.freed.empty()) << "copy queue still busy";
    r.fences.finishAll();
    r.tick();
    EXPECT_EQ(r.freed, Slots{2});
    EXPECT_TRUE(r.queue.isReadable(2));
    EXPECT_FALSE(r.queue.isRetiring(2));
}

// The direct-queue signal is only proof if it is enqueued after the editor
// frame that may use the slot has been submitted.
TEST(SlotRetireQueue, DirectSignalWaitsForEditorSubmit) {
    Rig r;
    r.tracker.beginFrame();
    r.queue.schedule(0);
    for (int i = 0; i < 3; ++i) { r.tick(); r.fences.finishAll(); }
    EXPECT_EQ(r.fences.directSignaled, 0u);
    EXPECT_TRUE(r.freed.empty());
    r.tracker.endFrame();
    r.tick();
    EXPECT_EQ(r.fences.directSignaled, 1u);
    EXPECT_TRUE(r.freed.empty());
    r.fences.finishAll();
    r.tick();
    EXPECT_EQ(r.freed, Slots{0});
}

// A slot retired later must not ride on an earlier slot's signal, on either
// queue.
TEST(SlotRetireQueue, LaterSlotGetsItsOwnTargets) {
    for (bool copyLags : {true, false}) {
        SCOPED_TRACE(copyLags ? "copy queue lags" : "direct queue lags");
        Rig r;
        r.queue.schedule(0);
        r.tick();
        r.queue.schedule(1);
        r.tick();
        r.fences.finishAll();
        (copyLags ? r.fences.copyDone : r.fences.directDone) = 1;
        r.tick();
        EXPECT_EQ(r.freed, Slots{0});
        r.fences.finishAll();
        r.tick();
        EXPECT_EQ(r.freed, (Slots{0, 1}));
    }
}

TEST(SlotRetireQueue, SlotsRetiredTogetherShareOneSignalPerQueue) {
    Rig r;
    r.queue.schedule(0);
    r.queue.schedule(1);
    r.queue.schedule(3);
    r.tick();
    EXPECT_EQ(r.fences.copySignaled, 1u);
    EXPECT_EQ(r.fences.directSignaled, 1u);
}

TEST(SlotRetireQueue, SchedulingTwiceFreesOnce) {
    Rig r;
    r.queue.schedule(1);
    r.queue.schedule(1);
    r.tick();
    r.queue.schedule(1);
    r.tick();
    r.fences.finishAll();
    r.tick();
    r.tick();
    EXPECT_EQ(r.freed, Slots{1});
}

TEST(SlotRetireQueue, StaysRetiringUntilTheTickThatFreedItEnds) {
    Rig r;
    r.queue.schedule(0);
    r.tick();
    r.fences.finishAll();
    r.begin();
    EXPECT_EQ(r.freed, Slots{0});
    EXPECT_TRUE(r.queue.isRetiring(0)) << "this tick's frame may be stale";
    r.queue.endTick();
    EXPECT_FALSE(r.queue.isRetiring(0));
}

// The editor can hand a freed slot out again and drop it within the same tick.
TEST(SlotRetireQueue, SlotReusedAndDroppedInTheFreeingTickIsFreedAgain) {
    Rig r;
    r.queue.schedule(0);
    r.tick();
    r.fences.finishAll();
    r.begin();
    r.queue.schedule(0);
    r.queue.endTick();
    r.tick();
    r.fences.finishAll();
    r.tick();
    EXPECT_EQ(r.freed, (Slots{0, 0}));
}

TEST(SlotRetireQueue, GateStaysClosedOnTicksThatSkipBeginTick) {
    Rig r;
    r.queue.schedule(0);
    r.tick();
    r.queue.endTick();
    r.queue.endTick();
    EXPECT_FALSE(r.queue.isReadable(0));
    EXPECT_TRUE(r.queue.isRetiring(0));
}

TEST(SlotRetireQueue, FreeTakesOverAPendingRecreate) {
    Rig r;
    r.tracker.beginFrame();
    EXPECT_FALSE(r.queue[0].tryBeginRecreate(r.tracker));
    r.queue.schedule(0);
    r.tick();
    r.tracker.endFrame();
    r.tick();
    r.fences.finishAll();
    r.tick();
    EXPECT_EQ(r.freed, Slots{0});
    EXPECT_TRUE(r.queue.isReadable(0));
}

TEST(SlotRetireQueue, HasPendingUntilEveryScheduledFreeIsDone) {
    Rig r;
    EXPECT_FALSE(r.queue.hasPending());
    r.queue.schedule(0);
    r.queue.schedule(0);  // counted once done, not leaked
    EXPECT_TRUE(r.queue.hasPending()) << "before the show thread has seen it";
    r.tick();
    EXPECT_TRUE(r.queue.hasPending());
    r.fences.finishAll();
    r.tick();
    EXPECT_FALSE(r.queue.hasPending());
}

TEST(SlotRetireQueue, ResetForgetsPendingFrees) {
    Rig r;
    r.queue.schedule(0);
    r.tick();
    r.queue.schedule(1);
    r.queue[2].tryBeginRecreate(r.tracker);
    r.queue.reset();
    EXPECT_FALSE(r.queue.hasPending());
    for (uint32_t s = 0; s < 4; ++s) {
        EXPECT_TRUE(r.queue.isReadable(s));
        EXPECT_FALSE(r.queue.isRetiring(s));
    }
    r.fences.finishAll();
    r.tick();
    EXPECT_TRUE(r.freed.empty());
}

TEST(SlotRetireQueue, OutOfRangeSlotIsIgnored) {
    Rig r;
    r.queue.schedule(4);
    r.queue.schedule(UINT32_MAX);
    r.tick();
    EXPECT_EQ(r.fences.copySignaled, 0u);
    EXPECT_FALSE(r.queue.isReadable(4));
    EXPECT_FALSE(r.queue.isRetiring(4));
}

// An editor thread reads the slot while recording and "submits" at endFrame;
// the show thread retires it over and over. No frame that passed the gate may
// see the slot freed before it is submitted.
TEST(SlotRetireQueue, StressNoReaderSeesAFreedSlot) {
    EditorFrameTracker tracker;
    SlotRetireQueue<1> queue;
    FakeFences fences;
    std::atomic<bool> alive{true}, stop{false}, bad{false};

    std::thread editor([&] {
        while (!stop.load()) {
            tracker.beginFrame();
            if (queue.isReadable(0)) {
                for (int i = 0; i < 20; ++i) {
                    if (!alive.load()) bad = true;
                    if (i % 8 == 0) std::this_thread::yield();
                }
            }
            tracker.endFrame();
        }
    });
    while (tracker.framesBegun() == 0) std::this_thread::yield();
    // Until enough frees happened while the editor was recording a frame, or
    // the test would prove nothing.
    int overlapped = 0;
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(20);
    while (overlapped < 500 && std::chrono::steady_clock::now() < deadline) {
        queue.schedule(0);
        queue.beginTick(tracker, fences, [&](uint32_t) {
            const bool recording = tracker.framesBegun() != tracker.framesSubmitted();
            alive = false;
            if (recording) ++overlapped;
            std::this_thread::yield();
            alive = true;  // reallocated before the gate reopens
        });
        queue.endTick();
        fences.finishAll();
    }
    stop = true;
    editor.join();
    EXPECT_FALSE(bad.load());
    EXPECT_GE(overlapped, 500);
}
