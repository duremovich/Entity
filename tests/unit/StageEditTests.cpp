#include "entity/command/StageEdit.hpp"

#include "entity/components/Clip.hpp"
#include "entity/components/ParkedEntity.hpp"
#include "entity/systems/RoutingLibrarySystem.hpp"
#include "entity/timeline/LayerSnapshot.hpp"

#include <gtest/gtest.h>

using namespace entity;
using Side = EntityEdit::Side;

namespace {

struct StageEditTest : ::testing::Test {
    entt::registry registry;

    // What WindowManager does around a window, and EditStageCommand on the way back.
    template <class Act> StageEdit record(Act&& act) {
        StageEdit edit;
        const auto before = StageEdit::capture(registry);
        act();
        edit.add(before, StageEdit::capture(registry));
        return edit;
    }
    StageEdit takeBack(const StageEdit& edit) {
        return record([&] { EXPECT_TRUE(edit.apply(registry, Side::Before)); });
    }
    entt::entity addScreen(const char* name) {
        const auto e = registry.create();
        registry.emplace<Screen>(e).name = name;
        return e;
    }
    entt::entity routingOf(entt::entity screen) {
        for (auto [e, a] : registry.view<ContentRoutingAsset>().each()) {
            if (a.autoBoundScreen == screen) return e;
        }
        return entt::null;
    }
};

}  // namespace

// The routing a screen got by itself, and the clips on it, go and come back with it.
TEST_F(StageEditTest, DeletedScreenComesBackWithItsRouting) {
    RoutingLibrarySystem routing;
    const auto screen = addScreen("Left");
    const auto output = registry.create();
    registry.emplace<OutputDisplay>(output).sourceScreen = screen;
    routing.reconcileNow(registry);
    const auto asset = routingOf(screen);
    const auto clip  = registry.create();
    registry.emplace<Layer>(clip);
    registry.emplace<ContentRoutingRef>(clip).asset = asset;

    auto edit = record([&] { deleteStageObject(registry, screen); });
    routing.reconcileNow(registry);
    EXPECT_TRUE(registry.all_of<ParkedEntity>(screen));
    EXPECT_TRUE(registry.get<ContentRoutingRef>(clip).asset == entt::null);

    for (int i = 0; i < 2; ++i) {
        const auto redo = takeBack(edit);
        routing.reconcileNow(registry);
        ASSERT_TRUE(registry.all_of<Screen>(screen));
        EXPECT_EQ(registry.get<Screen>(screen).name, "Left");
        EXPECT_TRUE(routingOf(screen) == asset);
        EXPECT_TRUE(registry.get<ContentRoutingRef>(clip).asset == asset);
        EXPECT_TRUE(registry.get<OutputDisplay>(output).sourceScreen == screen);
        edit = takeBack(redo);
        EXPECT_FALSE(registry.all_of<Screen>(screen));
    }
}

// The routing is made after the step. Redo has to bring back the same one, or a
// later step that put a clip on it would find nothing.
TEST_F(StageEditTest, RedoneScreenHasItsOldRouting) {
    RoutingLibrarySystem routing;
    entt::entity screen{entt::null};
    const auto edit = record([&] { screen = addScreen("New"); });
    routing.reconcileNow(registry);
    const auto asset = routingOf(screen);
    const auto redo = takeBack(edit);
    EXPECT_TRUE(registry.view<Screen>().empty());
    EXPECT_TRUE(registry.view<ContentRoutingAsset>().empty());
    (void)takeBack(redo);
    routing.reconcileNow(registry);
    EXPECT_TRUE(routingOf(screen) == asset);
}

TEST_F(StageEditTest, DragIsOneEditAndTouchesOnlyItsFields) {
    const auto e = registry.create();
    auto& surface = registry.emplace<OutputSurface>(e);
    const auto start = surface.corners[0];
    StageEdit edit;
    for (const float x : {0.1f, 0.2f, 0.3f}) {
        const auto before = StageEdit::capture(registry);
        surface.corners[0].x = x;
        edit.add(before, StageEdit::capture(registry));
    }
    surface.brightness = 0.5f;  // a script, meanwhile
    const auto redo = takeBack(edit);
    EXPECT_EQ(surface.corners[0], start);
    EXPECT_EQ(surface.brightness, 0.5f);
    (void)takeBack(redo);
    EXPECT_EQ(surface.corners[0].x, 0.3f);
}

TEST_F(StageEditTest, OutputSwitchIsNotAnEdit) {
    const auto e = registry.create();
    registry.emplace<OutputDisplay>(e);
    EXPECT_TRUE(record([&] { registry.get<OutputDisplay>(e).enabled = false; }).empty());
    EXPECT_TRUE(record([&] {
        const auto made = addScreen("x");
        registry.destroy(made);
    }).empty());
}

// What the renderer and the calibration window kept in it is from another time.
TEST_F(StageEditTest, RestoredOutputStartsWithoutRuntimeState) {
    const auto screen = addScreen("s"), projector = registry.create();
    const auto e = registry.create();
    auto& out = registry.emplace<OutputDisplay>(e);
    out.sourceScreen     = screen;
    out.outputWindowSlot = 2;
    beginCalibrationRoute(out, projector);
    (void)takeBack(record([&] { deleteStageObject(registry, e); }));
    const auto& back = registry.get<OutputDisplay>(e);
    EXPECT_FALSE(back.enabled) << "undo must not light a projector";
    EXPECT_TRUE(back.sourceScreen == screen);
    EXPECT_FALSE(back.calibrationRouteBackup.active);
    EXPECT_EQ(back.outputWindowSlot, UINT32_MAX);
}

// Any undo step of the layer in between removes its empty reference.
TEST_F(StageEditTest, LayersFindTheirWayBackAfterEditsInBetween) {
    const auto asset = registry.create();
    registry.emplace<ContentRoutingAsset>(asset);
    const auto screen = addScreen("s");
    const auto clip = registry.create(), animation = registry.create();
    registry.emplace<Layer>(clip);
    registry.emplace<ContentRoutingRef>(clip).asset = asset;
    registry.emplace<ObjectAnimationLayer>(animation).target = screen;

    const auto edit = record([&] {
        deleteStageObject(registry, asset);
        deleteStageObject(registry, screen);
    });
    dropStaleReferences(registry, clip);
    dropStaleReferences(registry, animation);
    (void)takeBack(edit);
    ASSERT_TRUE(registry.all_of<ContentRoutingRef>(clip));
    EXPECT_TRUE(registry.get<ContentRoutingRef>(clip).asset == asset);
    EXPECT_TRUE(registry.get<ObjectAnimationLayer>(animation).target == screen);
}

TEST_F(StageEditTest, ScreenKeepsOneAutomaticRouting) {
    RoutingLibrarySystem routing;
    const auto screen = addScreen("s");
    routing.reconcileNow(registry);
    const auto first = routingOf(screen);
    const auto edit = record([&] { deleteStageObject(registry, first); });
    routing.reconcileNow(registry);
    const auto second = routingOf(screen);
    const auto redo = takeBack(edit);
    EXPECT_EQ(registry.view<ContentRoutingAsset>().size(), 1u);
    EXPECT_TRUE(routingOf(screen) == first);
    (void)takeBack(redo);
    EXPECT_EQ(registry.view<ContentRoutingAsset>().size(), 1u);
    EXPECT_TRUE(routingOf(screen) == second);
}

TEST_F(StageEditTest, NothingIsWrittenToAParkedObject) {
    const auto screen = addScreen("s");
    EntityEdit edit;
    const auto before = EntityEdit::capture(registry, screen);
    registry.get<Screen>(screen).name = "t";
    edit.add(before, EntityEdit::capture(registry, screen));
    deleteStageObject(registry, screen);
    EXPECT_FALSE(edit.apply(registry, screen, Side::Before));
    EXPECT_FALSE(registry.all_of<Screen>(screen));
}

// Undo while the calibration window has the output on its projector.
TEST_F(StageEditTest, SourceUndoneDuringCalibration) {
    const auto left = addScreen("l"), right = addScreen("r"), projector = registry.create();
    const auto e = registry.create();
    auto& out = registry.emplace<OutputDisplay>(e);
    out.sourceScreen = left;
    const auto edit = record([&] { out.sourceScreen = right; });
    EXPECT_TRUE(record([&] { beginCalibrationRoute(out, projector); }).empty());
    (void)takeBack(edit);
    EXPECT_TRUE(out.sourceScreen == left);
    EXPECT_TRUE(out.sourceProjector == entt::null);
}

// "Default (All)": the clip must not stay on the screen of the deleted routing.
TEST_F(StageEditTest, DeletedRoutingLeavesNoOldLink) {
    RoutingLibrarySystem routing;
    const auto screen = addScreen("Left");
    routing.reconcileNow(registry);
    const auto asset = routingOf(screen);
    const auto e = registry.create();
    registry.emplace<Layer>(e);
    registry.emplace<ContentRoutingRef>(e).asset = asset;
    registry.emplace<Clip>(e).targetScreen = screen;

    const auto edit = record([&] { deleteStageObject(registry, asset); });
    EXPECT_TRUE(registry.get<Clip>(e).targetScreen == entt::null);
    (void)takeBack(edit);
    EXPECT_TRUE(registry.get<ContentRoutingRef>(e).asset == asset);
    EXPECT_TRUE(registry.get<Clip>(e).targetScreen == screen);  // "Route to" undoes to this
}
