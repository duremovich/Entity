#include "entity/timeline/PlaybackWrap.hpp"
#include <gtest/gtest.h>

#include "entity/command/CommandDispatcher.hpp"
#include "entity/command/Commands.hpp"
#include "entity/command/EntityEdit.hpp"
#include "entity/components/ContentRoutingAsset.hpp"
#include "entity/components/ContentRoutingRef.hpp"
#include "entity/components/TimelineTrack.hpp"
#include "entity/core/Engine.hpp"
#include "entity/timeline/Timeline.hpp"

using namespace entity;

// The Timeline operations the undoable clip and track commands are made of.
// The commands themselves need an Engine; scripts/integration/undo_*.json runs
// those.

namespace {

class LayerEditTest : public ::testing::Test {
protected:
    entt::registry registry;
    Timeline       timeline{registry};
    entt::entity   top{timeline.createTrack("top")};
    entt::entity   bottom{timeline.createTrack("bottom")};

    LayerEditTest() { timeline.setFrameRate(30.0); }

    entt::entity addClip(entt::entity track, FrameNumber start, FrameNumber dur) {
        const entt::entity e = registry.create();
        auto& clip = registry.emplace<Clip>(e);
        clip.startFrame       = start;
        clip.duration         = dur;
        clip.framerate        = 30.0;
        clip.totalMediaFrames = 1000;
        registry.emplace<Layer>(e);
        registry.emplace<MediaLayer>(e);
        Timeline::syncLayerFromClip(registry, e);
        auto& layers = registry.get<TimelineTrack>(track).layers;
        layers.push_back(e);
        const auto& tracks = timeline.getTracks();
        for (size_t i = 0; i < tracks.size(); ++i) {
            if (tracks[i] == track) registry.get<Layer>(e).trackIndex = static_cast<uint32_t>(i);
        }
        return e;
    }
    const std::vector<entt::entity>& layersOf(entt::entity track) {
        return registry.get<TimelineTrack>(track).layers;
    }
};

}  // namespace

TEST_F(LayerEditTest, SplitSharesOutTimeAndMedia) {
    const auto left = addClip(top, 100, 60);
    registry.get<Clip>(left).framerate       = 60.0;  // twice the timeline rate
    registry.get<Clip>(left).mediaStartFrame = 10;
    registry.emplace<AudioSource>(left).hasAudioStream = true;

    const auto right = timeline.splitClip(left, 120);
    ASSERT_FALSE(right == entt::null);
    EXPECT_EQ(registry.get<Clip>(left).duration, 20);
    EXPECT_EQ(registry.get<Clip>(right).startFrame, 120);
    EXPECT_EQ(registry.get<Clip>(right).duration, 40);
    EXPECT_EQ(registry.get<Clip>(right).mediaStartFrame, 50);
    EXPECT_EQ(registry.get<Layer>(right).startFrame, 120);
    EXPECT_TRUE(registry.get<AudioSource>(right).hasAudioStream);
    EXPECT_TRUE(layersOf(top) == (std::vector<entt::entity>{left, right}));
}

TEST_F(LayerEditTest, SplitPastTheEndOfTheSource) {
    struct Case { PlaybackMode mode; FrameNumber want; };
    // 10 source frames, cut 13 frames in.
    for (const Case c : {Case{PlaybackMode::Freeze, 9}, Case{PlaybackMode::Loop, 3},
                         Case{PlaybackMode::PingPong, 6}}) {
        const auto left = addClip(top, 0, 40);
        registry.get<Clip>(left).totalMediaFrames = 10;
        registry.get<Clip>(left).playbackMode     = c.mode;
        const auto right = timeline.splitClip(left, 13);
        ASSERT_FALSE(right == entt::null);
        EXPECT_EQ(firstMediaFrame(registry.get<Clip>(right), timeline.getFrameRate()), c.want);
        timeline.deleteClip(left);
        timeline.deleteClip(right);
    }
}

TEST_F(LayerEditTest, SplitRefusals) {
    const auto clip = addClip(top, 100, 60);
    EXPECT_TRUE(timeline.splitClip(clip, 100) == entt::null);
    EXPECT_TRUE(timeline.splitClip(clip, 160) == entt::null);
    registry.emplace<SignalLayer>(clip);
    EXPECT_TRUE(timeline.splitClip(clip, 120) == entt::null);
    EXPECT_EQ(registry.get<Clip>(clip).duration, 60);
}

TEST_F(LayerEditTest, SplitDividesKeyframesAndUndoes) {
    const auto left = addClip(top, 0, 100);
    registry.emplace<AnimatedProperties>(left).addKeyframe(AnimatableProperty::Opacity, 0, 0.0f);
    registry.get<AnimatedProperties>(left).addKeyframe(AnimatableProperty::Opacity, 100, 1.0f);
    const auto fx = registry.create();
    registry.emplace<Effect>(fx).ownerLayer = left;
    EffectAnimatedParameters::NamedTrack nt;
    nt.addKeyframe(0, 0.0f);
    nt.addKeyframe(100, 10.0f);
    registry.emplace<EffectAnimatedParameters>(fx).tracks.push_back(nt);
    auto& chain = registry.emplace<EffectChain>(left);
    chain.nodes = {fx};
    chain.outputNode = fx;

    const auto before = timeline.captureTiming(left);
    const auto right  = timeline.splitClip(left, 40);
    ASSERT_FALSE(right == entt::null);
    const auto after = timeline.captureTiming(left);

    const auto valueAt = [&](entt::entity e, FrameNumber f) {
        return evaluateKeyframes(
            registry.get<AnimatedProperties>(e).getTrack(AnimatableProperty::Opacity)->keyframes,
            f, -1.0f);
    };
    EXPECT_NEAR(valueAt(left, 39), 0.39f, 1e-4f);
    EXPECT_NEAR(valueAt(right, 0), 0.40f, 1e-4f);
    EXPECT_NEAR(valueAt(right, 59), 0.99f, 1e-4f);
    const auto rightFx = registry.get<EffectChain>(right).nodes.at(0);
    ASSERT_FALSE(rightFx == fx);
    EXPECT_NEAR(evaluateKeyframes(
        registry.get<EffectAnimatedParameters>(rightFx).tracks[0].keyframes, 0, -1.0f), 4.0f, 1e-3f);

    // Undo, then redo, as SplitClipCommand does it.
    const auto rightSnap = timeline.captureLayer(right);
    timeline.parkLayer(right);
    ASSERT_TRUE(timeline.applyTiming(before));
    EXPECT_EQ(registry.get<Clip>(left).duration, 100);
    EXPECT_NEAR(valueAt(left, 80), 0.8f, 1e-4f);
    EXPECT_EQ(registry.get<EffectAnimatedParameters>(fx).tracks[0].keyframes.back().frame, 100);

    ASSERT_TRUE(timeline.applyTiming(after));
    ASSERT_TRUE(timeline.restoreLayer(rightSnap));
    EXPECT_EQ(registry.get<Clip>(left).duration, 40);
    EXPECT_NEAR(valueAt(right, 0), 0.40f, 1e-4f);
}

TEST_F(LayerEditTest, TrackDeleteRoundTrip) {
    const auto a = addClip(top, 0, 10);
    const auto b = addClip(top, 20, 10);
    const auto c = addClip(bottom, 0, 10);
    registry.emplace<TrackUiState>(top, TrackUiState{"Main", true});
    timeline.setSelectedClip(a);

    const auto snap = timeline.removeTrack(top);
    ASSERT_TRUE(snap.valid());
    EXPECT_EQ(timeline.getTrackCount(), 1u);
    EXPECT_EQ(registry.get<Layer>(c).trackIndex, 0u);
    EXPECT_TRUE(timeline.getSelectedClip() == entt::null);

    ASSERT_TRUE(timeline.restoreTrack(snap));
    ASSERT_EQ(timeline.getTrackCount(), 2u);
    EXPECT_TRUE(timeline.getTracks()[0] == top);
    EXPECT_TRUE(layersOf(top) == (std::vector<entt::entity>{a, b}));
    EXPECT_EQ(registry.get<TrackUiState>(top).name, "Main");
    EXPECT_TRUE(registry.get<TrackUiState>(top).shy);
    EXPECT_EQ(registry.get<Layer>(c).trackIndex, 1u);
}

// Undo of a delete after a track was inserted above and removed again, and with
// one still there.
TEST_F(LayerEditTest, RestoredLayerFollowsItsTrack) {
    const auto a = addClip(bottom, 0, 10);
    const auto snap = timeline.captureLayer(a);
    timeline.parkLayer(a);
    timeline.insertTrackAt(0);
    ASSERT_TRUE(timeline.restoreLayer(snap));
    EXPECT_EQ(registry.get<Layer>(a).trackIndex, 2u);
    EXPECT_TRUE(layersOf(bottom) == std::vector<entt::entity>{a});
}

TEST_F(LayerEditTest, PlacementsAreAllOrNothing) {
    const auto a = addClip(top, 0, 10);
    const auto b = addClip(top, 20, 10);
    const auto pa = *timeline.placementOf(a);
    const auto pb = *timeline.placementOf(b);

    EXPECT_FALSE(timeline.applyPlacements({{a, {bottom, 5, 10}}, {b, {bottom, -1, 10}}}));
    EXPECT_TRUE(*timeline.placementOf(a) == pa);

    ASSERT_TRUE(timeline.applyPlacements({{a, {bottom, 50, 7}}, {b, {bottom, 5, 10}}}));
    EXPECT_TRUE(layersOf(bottom) == (std::vector<entt::entity>{b, a}));
    EXPECT_EQ(registry.get<Clip>(a).duration, 7);
    EXPECT_EQ(registry.get<Layer>(a).startFrame, 50);
    EXPECT_EQ(registry.get<Layer>(a).trackIndex, 1u);

    ASSERT_TRUE(timeline.applyPlacements({{a, pa}, {b, pb}}));
    EXPECT_TRUE(layersOf(top) == (std::vector<entt::entity>{a, b}));
    EXPECT_EQ(registry.get<Layer>(a).trackIndex, 0u);
}

TEST(MoveLayersJson, RoundTrip) {
    const nlohmann::json j = {{"type", "MoveLayers"}, {"layers", {
        {{"trackIndex", 0}, {"layerIndex", 1}, {"toTrackIndex", 2}, {"startFrame", 30}},
        {{"trackIndex", 1}, {"layerIndex", 0}, {"duration", 5}}}}};
    EXPECT_EQ(MoveLayersCommand::fromJson(j)->toJson(), j);
}

TEST(TransportBlock, IgnoresTransportSentWhileBlocked) {
    CommandDispatcher d;
    d.enqueue(std::make_unique<PlayCommand>());  // before the load: kept
    d.blockTransport(true);
    d.blockTransport(true);
    d.enqueue(std::make_unique<PlayCommand>());
    d.enqueue(std::make_unique<AddTrackCommand>());
    EXPECT_EQ(d.getPendingCount(), 2u);
    d.blockTransport(false);
    d.enqueue(std::make_unique<PlayCommand>());  // still inside the outer one
    EXPECT_EQ(d.getPendingCount(), 2u);
    d.blockTransport(false);
    d.enqueue(std::make_unique<PlayCommand>());
    EXPECT_EQ(d.getPendingCount(), 3u);
}

// #140: a screen that is gone can't be edited back. Its steps must not use up a Ctrl+Z.
TEST(UndoStack, SkipsStepsOfWhatIsGone) {
    struct Step : UndoableCommand {
        Step(std::string& log, char name, const bool& gone) : log(log), name(name), gone(gone) {}
        std::string& log; char name; const bool& gone;
        bool execute(Engine&) override { return !gone; }
        bool undo(Engine&) override { if (!gone) log += name; return !gone; }
        bool targetGone(Engine&) const override { return gone; }
        const char* getTypeName() const override { return "Step"; }
        nlohmann::json toJson() const override { return {}; }
    };
    Engine engine;
    CommandDispatcher d;
    std::string log;
    bool gone = false;
    const bool here = false;
    d.enqueue(std::make_unique<Step>(log, 'a', here));
    d.enqueue(std::make_unique<Step>(log, 'b', gone));
    d.enqueue(std::make_unique<Step>(log, 'c', gone));
    d.processQueue(engine, Affinity::Editor);
    gone = true;
    EXPECT_TRUE(d.canUndo(engine));
    EXPECT_TRUE(d.undo(engine));
    EXPECT_EQ(log, "a");
    EXPECT_FALSE(d.undo(engine));

    // With only such steps left the menu has nothing to offer.
    gone = false;
    d.enqueue(std::make_unique<Step>(log, 'd', gone));
    d.processQueue(engine, Affinity::Editor);
    EXPECT_TRUE(d.canUndo(engine));
    gone = true;
    EXPECT_EQ(d.getUndoDepth(), 1u);
    EXPECT_FALSE(d.canUndo(engine));
}

// #139: a drag in the Properties window that has no command of its own.
TEST(EntityEdit, UndoTouchesOnlyWhatTheEditChanged) {
    entt::registry registry;
    const auto e = registry.create();
    auto& screen = registry.emplace<Screen>(e);
    screen.renderTargetSlot = 3;

    EntityEdit edit;
    for (const float x : {1.0f, 2.0f, 5.0f}) {  // three frames of one drag
        const auto before = EntityEdit::capture(registry, e);
        screen.position[0] = x;
        edit.add(before, EntityEdit::capture(registry, e));
    }
    ASSERT_FALSE(edit.empty());

    // Not on the undo stack: a script turns the screen, the renderer moves its target.
    screen.rotation[1] = 90.0f;
    screen.renderTargetSlot = 7;

    ASSERT_TRUE(edit.apply(registry, e, EntityEdit::Side::Before));
    EXPECT_EQ(screen.position[0], 0.0f);
    EXPECT_EQ(screen.rotation[1], 90.0f);
    EXPECT_EQ(screen.renderTargetSlot, 7u);
    ASSERT_TRUE(edit.apply(registry, e, EntityEdit::Side::After));
    EXPECT_EQ(screen.position[0], 5.0f);

    registry.destroy(e);
    EXPECT_FALSE(edit.apply(registry, e, EntityEdit::Side::Before));
}

TEST(EntityEdit, DraggedBackToTheStartIsNoEdit) {
    entt::registry registry;
    const auto e = registry.create();
    auto& transform = registry.emplace<Transform>(e);
    EntityEdit edit;
    for (const float y : {0.5f, 0.0f}) {
        const auto before = EntityEdit::capture(registry, e);
        transform.position.y = y;
        edit.add(before, EntityEdit::capture(registry, e));
    }
    EXPECT_TRUE(edit.empty());
}

// The clip's old field for one screen has to follow the routing, also in undo.
TEST(EntityEdit, RoutingTakesTheTargetScreenAlong) {
    entt::registry registry;
    const auto screen = registry.create();
    const auto clip   = registry.create();
    const auto toScreen = registry.create(), toAll = registry.create();
    registry.emplace<Clip>(clip).targetScreen = screen;
    auto& asset = registry.emplace<ContentRoutingAsset>(toScreen);
    asset.kind  = RouteMode::Direct;
    asset.targets.emplace_back().screen = screen;
    registry.emplace<ContentRoutingAsset>(toAll).kind = RouteMode::Direct;
    registry.emplace<ContentRoutingRef>(clip).asset = toScreen;

    const auto before = EntityEdit::capture(registry, clip);
    registry.get<ContentRoutingRef>(clip).asset = toAll;
    registry.get<Clip>(clip).targetScreen       = entt::null;
    EntityEdit edit;
    edit.add(before, EntityEdit::capture(registry, clip));
    ASSERT_TRUE(edit.apply(registry, clip, EntityEdit::Side::Before));
    EXPECT_TRUE(registry.get<Clip>(clip).targetScreen == screen);
    ASSERT_TRUE(edit.apply(registry, clip, EntityEdit::Side::After));
    EXPECT_TRUE(registry.get<Clip>(clip).targetScreen == entt::null);
}
