// ComposeTargetPool (#119, #117): who owns which compose target.
#include "entity/render/ComposeTargetPool.hpp"
#include <gtest/gtest.h>

#include <map>
#include <set>
#include <vector>

using namespace entity;

namespace {

struct FakeBackend : ComposeTargetPool::Backend {
    std::map<uint32_t, std::pair<uint32_t, uint32_t>> size;
    int  resizes = 0;      // that changed something
    bool defer = false;
    uint32_t create(uint32_t w, uint32_t h) override {
        const auto slot = static_cast<uint32_t>(size.size());
        size[slot] = {w, h};
        return slot;
    }
    bool resize(uint32_t slot, uint32_t w, uint32_t h) override {
        if (size.at(slot) == std::pair{w, h}) return true;
        if (defer) return false;
        size[slot] = {w, h};
        ++resizes;
        return true;
    }
    std::vector<uint32_t> discarded;
    void discard(uint32_t slot) override { discarded.push_back(slot); }
};

struct Rig {
    FakeBackend gpu;
    ComposeTargetPool pool;
    explicit Rig(uint32_t capacity = 4) : pool(gpu, capacity) {}
    void idle(uint32_t ticks) { for (uint32_t i = 0; i < ticks; ++i) pool.beginTick(); }
};

constexpr uint32_t kNone = ComposeTargetPool::kNone;
constexpr uint32_t kLong = ComposeTargetPool::kKeepTicks + 2;

} // namespace

TEST(ComposeTargetPool, OwnerKeepsItsSlot) {
    Rig r;
    const uint32_t a = r.pool.acquire(7, 100, 50);
    const uint32_t b = r.pool.acquire(8, 100, 50);
    EXPECT_NE(a, b);
    for (int i = 0; i < 200; ++i) {
        r.pool.beginTick();
        EXPECT_EQ(r.pool.acquire(7, 100, 50), a);
        EXPECT_EQ(r.pool.keep(8), b);
    }
}

// #119: this used to fail for good after 64 layers.
TEST(ComposeTargetPool, SlotsOfDeletedLayersAreReused) {
    Rig r;
    for (uint64_t layer = 0; layer < 100; ++layer) {
        r.pool.beginTick();
        ASSERT_NE(r.pool.acquire(layer, 100, 50), kNone) << "layer " << layer;
        r.idle(kLong);
    }
    EXPECT_EQ(r.pool.slotCount(), 1u);
    EXPECT_EQ(r.gpu.resizes, 0);
}

// Changing an effect's size used to leave the old size's slots behind.
TEST(ComposeTargetPool, ScratchOfOldSizesIsReused) {
    Rig r;
    for (uint32_t size = 1; size <= 100; ++size) {
        r.pool.beginTick();
        const uint32_t a = r.pool.acquireScratch(size, size);
        const uint32_t b = r.pool.acquireScratch(size, size);
        ASSERT_NE(a, kNone) << "size " << size;
        ASSERT_NE(b, kNone) << "size " << size;
        EXPECT_NE(a, b);
        EXPECT_EQ(r.gpu.size[a], (std::pair{size, size}));
        r.idle(1);
    }
    EXPECT_LE(r.pool.slotCount(), 4u);
}

// Reopening a project: the old owners are gone but not yet timed out.
TEST(ComposeTargetPool, FullPoolTakesSlotsFromAbsentOwnersAtOnce) {
    Rig r;
    for (uint64_t s = 0; s < 4; ++s) r.pool.acquire(s, 100, 50);
    r.idle(2);
    std::set<uint32_t> slots;
    for (uint64_t s = 10; s < 14; ++s) slots.insert(r.pool.acquire(s, 100, 50));
    EXPECT_EQ(slots.size(), 4u);
    EXPECT_FALSE(slots.contains(kNone));
}

TEST(ComposeTargetPool, FullPoolOfLiveOwnersRefuses) {
    Rig r(2);
    const uint32_t a = r.pool.acquire(1, 100, 50);
    r.pool.beginTick();
    EXPECT_EQ(r.pool.acquire(1, 100, 50), a);
    const uint32_t b = r.pool.acquire(2, 100, 50);
    EXPECT_EQ(r.pool.acquire(3, 100, 50), kNone);
    EXPECT_EQ(r.pool.acquireScratch(100, 50), kNone);
    r.pool.beginTick();
    EXPECT_EQ(r.pool.acquire(3, 100, 50), kNone) << "1 and 2 were drawn a tick ago";
    EXPECT_EQ(r.pool.acquire(2, 100, 50), b);
}

TEST(ComposeTargetPool, ScratchIsReusedWithinATickOnlyAfterRelease) {
    Rig r;
    const uint32_t a = r.pool.acquireScratch(10, 10);
    EXPECT_NE(r.pool.acquireScratch(10, 10), a);
    r.pool.releaseScratch(a);
    EXPECT_EQ(r.pool.acquireScratch(10, 10), a);
    r.pool.beginTick();
    EXPECT_NE(r.pool.acquireScratch(10, 10), kNone);
    EXPECT_EQ(r.pool.slotCount(), 2u);
}

TEST(ComposeTargetPool, ScratchNeverHasTheWrongSize) {
    Rig r(1);
    r.pool.acquireScratch(10, 10);
    r.idle(3);
    r.gpu.defer = true;
    EXPECT_EQ(r.pool.acquireScratch(20, 20), kNone);
    r.pool.beginTick();
    EXPECT_EQ(r.pool.acquireScratch(10, 10), kNone) << "size unknown while deferred";
    r.idle(2);
    r.gpu.defer = false;
    const uint32_t s = r.pool.acquireScratch(20, 20);
    ASSERT_NE(s, kNone);
    EXPECT_EQ(r.gpu.size[s], (std::pair{20u, 20u}));
}

TEST(ComposeTargetPool, DeferredResizeKeepsTheOwnersSlot) {
    Rig r;
    const uint32_t a = r.pool.acquire(1, 100, 50);
    r.gpu.defer = true;
    r.pool.beginTick();
    EXPECT_EQ(r.pool.acquire(1, 200, 50), a);
    r.gpu.defer = false;
    r.pool.beginTick();
    EXPECT_EQ(r.pool.acquire(1, 200, 50), a);
    EXPECT_EQ(r.gpu.size[a], (std::pair{200u, 50u}));
}

// A take that changes a layer's size showed it at the old size until the resize was done.
TEST(ComposeTargetPool, AfterATakeANewSizeDoesntWaitForAResize) {
    Rig r(64);
    // However many are out of use.
    for (uint32_t w = 1; w <= 20; ++w) r.pool.acquireScratch(w, 10);
    const uint32_t a = r.pool.acquire(1, 100, 50);
    const auto stay = [&](uint32_t w) {
        for (uint32_t i = 0; i < kLong; ++i) {
            r.pool.beginTick();
            r.pool.acquire(1, w, 50);
        }
    };
    stay(100);
    r.gpu.defer = true;
    r.pool.beginTick();
    r.pool.allowJumps(5);
    const uint32_t b = r.pool.acquire(1, 200, 50);
    EXPECT_NE(b, a);
    EXPECT_EQ(r.gpu.size[b], (std::pair{200u, 50u}));
    r.pool.beginTick();
    EXPECT_EQ(r.pool.acquire(1, 200, 50), b);
    // Another take right after it, on a machine that draws few frames.
    r.pool.beginTick();
    r.pool.allowJumps(5);
    r.pool.beginTick();
    const uint32_t c = r.pool.acquire(1, 300, 50);
    EXPECT_EQ(r.gpu.size[c], (std::pair{300u, 50u}));
    r.pool.beginTick();
    r.pool.allowJumps(5);
    r.pool.acquire(1, 200, 50);
    // And back again: the first one is still there.
    stay(200);
    r.pool.allowJumps(5);
    const size_t made = r.gpu.size.size();
    EXPECT_EQ(r.pool.acquire(1, 100, 50), a);
    EXPECT_EQ(r.gpu.size.size(), made);
}

TEST(ComposeTargetPool, OtherwiseASizeTakesNoSlots) {
    Rig r(64);
    const uint32_t a = r.pool.acquire(1, 100, 50);
    r.idle(1);
    for (uint32_t w = 100; w < 160; ++w) {
        for (uint32_t i = 0; i < 60; ++i) {
            r.pool.beginTick();
            EXPECT_EQ(r.pool.acquire(1, w, 50), a);
        }
    }
    // Nor does dragging it right after a take.
    r.pool.allowJumps(1000);
    for (uint32_t w = 200; w < 300; ++w) {
        r.pool.beginTick();
        r.pool.acquire(1, w, 50);
    }
    EXPECT_LE(r.gpu.size.size(), 2u);
}

// The picture of the last owner used to show for one frame.
TEST(ComposeTargetPool, NewOwnerNeverSeesTheOldPicture) {
    Rig r;
    const uint32_t a = r.pool.acquire(1, 100, 50);
    r.gpu.discarded.clear();
    r.pool.beginTick();
    r.pool.acquire(1, 100, 50);
    EXPECT_TRUE(r.gpu.discarded.empty()) << "an owner keeps its own picture";
    r.idle(kLong);
    EXPECT_EQ(r.pool.acquire(2, 100, 50), a);
    EXPECT_EQ(r.gpu.discarded, std::vector<uint32_t>{a});
}

// A full pool, and the renderer defers the resize for a while. Starting over
// with another slot every tick never got anywhere.
TEST(ComposeTargetPool, DeferredScratchResizeGoesOnWithTheSameSlot) {
    struct Gate : FakeBackend {
        uint32_t last{kNone};
        int      ticksOnSame{0};
        bool resize(uint32_t slot, uint32_t w, uint32_t h) override {
            if (size.at(slot) == std::pair{w, h}) return true;
            ticksOnSame = slot == last ? ticksOnSame + 1 : 0;
            last = slot;
            return ticksOnSame >= 3 && FakeBackend::resize(slot, w, h);
        }
    } gpu;
    ComposeTargetPool pool(gpu, 4);
    for (uint64_t owner = 0; owner < 4; ++owner) pool.acquire(owner, 100, 50);
    pool.beginTick();
    pool.beginTick();
    uint32_t got = kNone;
    int ticks = 0;
    for (; got == kNone && ticks < 20; ++ticks) {
        pool.beginTick();
        got = pool.acquireScratch(30, 30);
    }
    EXPECT_NE(got, kNone);
    EXPECT_LE(ticks, 5);
}

// The preview of a hold: it never costs the show a slot.
TEST(ComposeTargetPool, AGuestGetsWhatTheOthersLeave) {
    Rig r(8);
    r.pool.beginTick();
    const uint32_t show = r.pool.acquire(1, 100, 50);
    r.pool.acquire(2, 100, 50);
    r.pool.beginGuest(3);
    const uint32_t guest = r.pool.acquire(101, 100, 50);
    EXPECT_NE(guest, kNone);
    EXPECT_NE(r.pool.acquireScratch(30, 30), kNone);
    EXPECT_TRUE(r.pool.endGuest());

    r.pool.beginGuest(3);
    EXPECT_NE(r.pool.acquire(102, 100, 50), kNone);
    EXPECT_EQ(r.pool.acquire(103, 100, 50), kNone);  // 5 of 8 are taken
    EXPECT_EQ(r.pool.acquireScratch(40, 40), kNone);
    EXPECT_EQ(r.pool.acquire(101, 100, 50), guest);  // keeps what it has
    EXPECT_FALSE(r.pool.endGuest());

    // The show gets its three without a resize.
    for (uint64_t layer = 3; layer <= 5; ++layer) {
        EXPECT_NE(r.pool.acquire(layer, 200, 50), kNone);
    }
    EXPECT_EQ(r.gpu.resizes, 0);
    EXPECT_EQ(r.pool.acquire(1, 100, 50), show);

    // Again and again: what the guest had before doesn't count against it for ever.
    r.idle(kLong);
    r.pool.beginGuest(3);
    EXPECT_NE(r.pool.acquire(101, 100, 50), kNone);
    EXPECT_TRUE(r.pool.endGuest());
}

TEST(ComposeTargetPool, AGuestResizesNobodysSlot) {
    Rig r(4);
    for (uint64_t layer = 1; layer <= 4; ++layer) r.pool.acquire(layer, 100, 50);
    r.idle(kLong);  // all free, of another size
    r.pool.beginGuest(1);
    EXPECT_EQ(r.pool.acquire(101, 70, 70), kNone);
    EXPECT_NE(r.pool.acquire(102, 100, 50), kNone);
    EXPECT_FALSE(r.pool.endGuest());
    EXPECT_EQ(r.gpu.resizes, 0);
}

// A layer resized during a hold: the show, which doesn't see that, must not wait for it.
TEST(ComposeTargetPool, AGuestGetsItsNewSizeOnceItStandsStill) {
    Rig r(8);
    const auto tick = [&](uint32_t width) {
        r.pool.beginTick();
        r.pool.beginGuest(3);
        const uint32_t slot = r.pool.acquire(101, width, 50);
        EXPECT_EQ(r.pool.acquire(101, width, 50), slot);
        EXPECT_TRUE(r.pool.endGuest());
        return slot;
    };
    const uint32_t first = tick(100);
    for (uint32_t width = 101; width < 200; ++width) EXPECT_EQ(tick(width), first);
    uint32_t slot = first;
    for (uint32_t i = 0; i <= ComposeTargetPool::kSettleTicks; ++i) slot = tick(200);
    EXPECT_NE(slot, first);
    EXPECT_EQ(r.gpu.size.at(slot), (std::pair{200u, 50u}));
    EXPECT_EQ(tick(200), slot);
    EXPECT_EQ(r.gpu.resizes, 0);
    EXPECT_EQ(r.pool.slotCount(), 2u);
}
