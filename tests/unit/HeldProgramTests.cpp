// Hold (ADR-0031): the copy that plays on while the document is edited. No Engine, no GPU.

#include "entity/bus/Serialization.hpp"
#include "entity/components/AnimatedProperties.hpp"
#include "entity/components/ClipPlaybackPhase.hpp"
#include "entity/components/ContentRouting.hpp"
#include "entity/components/Effect.hpp"
#include "entity/components/EffectChain.hpp"
#include "entity/components/GenerativeLayer.hpp"
#include "entity/components/Layer.hpp"
#include "entity/components/MediaLayer.hpp"
#include "entity/components/ObjectAnimationLayer.hpp"
#include "entity/components/Precomp.hpp"
#include "entity/components/RemotePatch.hpp"
#include "entity/components/Screen.hpp"
#include "entity/components/SignalLayer.hpp"
#include "entity/components/SolidLayerState.hpp"
#include "entity/components/TextLayerState.hpp"
#include "entity/components/Transform.hpp"
#include "entity/components/VideoTexture.hpp"
#include "entity/director/HeldProgram.hpp"
#include "entity/director/PlaybackTimeAuthority.hpp"
#include "entity/director/SectionScheduler.hpp"
#include "entity/remote/RemoteControlStore.hpp"
#include "entity/timeline/Timeline.hpp"

#include <gtest/gtest.h>

using namespace entity;

namespace {

class HeldProgramTest : public ::testing::Test {
protected:
    void SetUp() override {
        timeline.setFrameRate(30.0);
        timeline.setDuration(timeline.frameToTime(1000));
        screen = doc.create();
        doc.emplace<Screen>(screen).name = "S";
    }

    entt::entity layer(FrameNumber start, FrameNumber duration, int z) {
        const auto e = doc.create();
        auto& l      = doc.emplace<Layer>(e);
        l.startFrame = start;
        l.duration   = duration;
        doc.emplace<MediaLayer>(e).zOrder = z;
        doc.emplace<Transform>(e);
        return e;
    }

    entt::entity clip(FrameNumber start, FrameNumber duration, int z, uint32_t slot) {
        const auto e = layer(start, duration, z);
        auto& c      = doc.emplace<Clip>(e);
        c.filepath         = "a.mov";
        c.startFrame       = start;
        c.duration         = duration;
        c.framerate        = 30.0;
        c.totalMediaFrames = 1000;
        c.mediaOutFrame    = 999;
        doc.emplace<VideoTexture>(e).descriptorSlot = slot;
        return e;
    }

    std::vector<std::uint8_t> snapshot() {
        bus::SceneSnapshot s;
        authority.buildSceneSnapshot(s);
        return bus::serialize(bus::Message{s});
    }
    bus::SceneSnapshot scene() {
        bus::SceneSnapshot s;
        authority.buildSceneSnapshot(s);
        return s;
    }

    entt::registry        doc;
    Timeline              timeline{doc};
    PlaybackTimeAuthority authority{doc, &timeline};
    entt::entity          screen{entt::null};
};

TEST_F(HeldProgramTest, PlaysExactlyWhatTheDocumentPlayed) {
    // Holes in the ids, and two layers with the same z.
    std::vector<entt::entity> gone;
    for (int i = 0; i < 20; ++i) gone.push_back(doc.create());
    const auto a = clip(0, 100, 5, 1);
    clip(50, 100, 5, 2);
    for (auto e : gone) doc.destroy(e);
    const auto c = clip(0, 300, 1, 3);

    auto& phase = doc.emplace<ClipPlaybackPhase>(a);
    phase.postBreakMediaAnchor = 7;
    phase.anchorTimelineFrame  = 3;
    AnimatedProperties anim;
    anim.getOrCreateTrack(AnimatableProperty::Opacity).addKeyframe(0, 0.5f);
    doc.emplace<AnimatedProperties>(c, anim);
    doc.emplace<RemotePatch>(c).storeSlot = 4;

    const auto fx = doc.create();
    auto& effect  = doc.emplace<Effect>(fx);
    effect.kindId     = 99;
    effect.ownerLayer = c;
    doc.emplace<EffectChain>(c).nodes = {fx};

    const auto solid = layer(0, 200, 7);
    doc.emplace<GenerativeLayer>(solid).targetScreen = screen;
    doc.emplace<SolidLayerState>(solid).color = {1.0f, 0.5f, 0.25f, 1.0f};
    const auto text = layer(0, 200, 8);
    doc.emplace<GenerativeLayer>(text);
    doc.emplace<TextLayerState>(text).textureSlot = 9;
    const auto pre = layer(0, 200, 9);
    doc.emplace<GenerativeLayer>(pre);
    doc.emplace<PrecompInstance>(pre).definitionDuration = 60;
    const auto shadow = clip(0, 60, 0, 10);
    doc.emplace<PrecompShadow>(shadow, pre, entt::entity{entt::null});
    const auto signal = layer(10, 5, 0);
    doc.emplace<SignalLayer>(signal).address = "/go";
    const auto oa = layer(0, 100, 0);
    doc.emplace<ObjectAnimationLayer>(oa).target = screen;
    doc.emplace<AnimatedProperties>(oa, anim);
    timeline.addCueTag({1.0, 30, "x"});

    const auto before = snapshot();
    HeldProgram held(doc, nullptr);
    authority.setProgram(&held.registry());
    timeline.holdForPlayback();
    EXPECT_EQ(snapshot(), before);

    // Everything goes, and the show plays on.
    std::vector<entt::entity> layers;
    for (auto e : doc.view<Layer>()) layers.push_back(e);
    for (auto e : layers) doc.destroy(e);
    doc.destroy(fx);
    timeline.clearCueTags();
    clip(0, 100, 5, 11);
    EXPECT_EQ(snapshot(), before);

    authority.setProgram(nullptr);
    timeline.releasePlayback();
    EXPECT_EQ(scene().clipCatalog.size(), 1u);
    EXPECT_TRUE(scene().cues.empty());
}

TEST_F(HeldProgramTest, TheStageIsNotHeld) {
    HeldProgram held(doc, nullptr);
    authority.setProgram(&held.registry());
    doc.get<Screen>(screen).position = {1.0f, 2.0f, 3.0f};
    ASSERT_EQ(scene().screens.size(), 1u);
    EXPECT_EQ(scene().screens[0].position[1], 2.0f);
}

TEST_F(HeldProgramTest, PrecompPreviewFollowsTheDocument) {
    const auto preview = layer(0, 100, 0);
    doc.emplace<GenerativeLayer>(preview);
    doc.emplace<PrecompInstance>(preview).definitionDuration = 60;
    doc.emplace<PrecompPreview>(preview);
    HeldProgram held(doc, nullptr);
    authority.setProgram(&held.registry());
    EXPECT_FALSE(held.registry().valid(preview));
    doc.get<MediaLayer>(preview).opacity = 0.25f;
    ASSERT_EQ(scene().generativeLayers.size(), 1u);
    EXPECT_EQ(scene().generativeLayers[0].opacity, 0.25f);
}

TEST_F(HeldProgramTest, BreaksOfTheHeldShow) {
    timeline.addSectionBreak(50);
    timeline.holdForPlayback();
    timeline.removeSectionBreak(50);
    timeline.addSectionBreak(70);
    timeline.setDuration(timeline.frameToTime(10));
    ASSERT_EQ(timeline.copySectionsAndRate().first.size(), 1u);
    EXPECT_EQ(timeline.copySectionsAndRate().first[0].breakFrame, 50);
    timeline.seekToFrame(60);  // still inside the held show
    EXPECT_EQ(timeline.getCurrentFrame(), 60);
    timeline.releasePlayback();
    EXPECT_EQ(timeline.copySectionsAndRate().first[0].breakFrame, 70);
}

TEST_F(HeldProgramTest, TakeHandsTheBreakStateBack) {
    const auto kept  = clip(0, 300, 1, 1);
    const auto stale = clip(0, 300, 2, 2);
    HeldProgram held(doc, nullptr);
    doc.emplace<ClipPlaybackPhase>(stale).inContinuation = true;
    auto& phase = held.registry().emplace<ClipPlaybackPhase>(kept);
    phase.postBreakMediaAnchor = 42;
    held.handBack(doc);
    ASSERT_TRUE(doc.all_of<ClipPlaybackPhase>(kept));
    EXPECT_EQ(doc.get<ClipPlaybackPhase>(kept).postBreakMediaAnchor, 42);
    EXPECT_FALSE(doc.get<ClipPlaybackPhase>(stale).inContinuation);
}

TEST_F(HeldProgramTest, AForgottenComponentIsReported) {
    struct SomethingNew { int x{0}; };
    const auto e = clip(0, 100, 0, 1);
    doc.emplace<ContentRouting>(e);  // as after loading a project
    EXPECT_TRUE(HeldProgram(doc, nullptr).forgottenComponents(doc).empty());
    doc.emplace<SomethingNew>(e);
    EXPECT_EQ(HeldProgram(doc, nullptr).forgottenComponents(doc).size(), 1u);
}

TEST_F(HeldProgramTest, ASlotThatComesLateStillArrives) {
    const auto e = clip(0, 100, 0, 1);
    doc.get<VideoTexture>(e) = {};
    HeldProgram held(doc, nullptr);
    held.giveSlot(e, 7, 3);
    held.giveSlot(e, 8, 4);  // it has one
    held.giveSlot(screen, 9, 5);
    EXPECT_EQ(held.registry().get<VideoTexture>(e).descriptorSlot, 7u);
    EXPECT_EQ(held.registry().get<VideoTexture>(e).generation, 3u);
}

TEST(HeldRemoteSlots, ASlotTakenOverByItsOldNameKeepsThat) {
    remote::RemoteControlStore store;
    const auto works = [&](const char* id) {
        return store.setParamById(id, remote::RemoteParam::Opacity, 0.5f);
    };
    const int slot = store.allocateSlot("a");
    store.holdFrees(true);
    ASSERT_TRUE(store.renameSlot(slot, "b"));
    store.freeSlot(slot);
    ASSERT_EQ(store.allocateSlot("a"), slot);
    store.holdFrees(false);
    EXPECT_TRUE(works("a"));
    EXPECT_FALSE(works("b"));
}

TEST(HeldRemoteSlots, KeepTheirOldNameUntilTheTake) {
    remote::RemoteControlStore store;
    const auto works = [&](const char* id) {
        return store.setParamById(id, remote::RemoteParam::Opacity, 0.5f);
    };
    const int slot = store.allocateSlot("a");
    store.holdFrees(true);
    ASSERT_TRUE(store.renameSlot(slot, "b"));
    EXPECT_TRUE(works("a"));
    EXPECT_TRUE(works("b"));
    ASSERT_TRUE(store.renameSlot(slot, "a"));  // undo
    ASSERT_TRUE(store.renameSlot(slot, "c"));
    store.holdFrees(false);
    EXPECT_FALSE(works("a"));
    EXPECT_FALSE(works("b"));
    EXPECT_TRUE(works("c"));
}

TEST(HeldRemoteSlots, FollowTheirIdUntilTheTake) {
    remote::RemoteControlStore store;
    const int slot = store.allocateSlot("title");
    store.setEngaged(slot, true);
    store.holdFrees(true);
    store.freeSlot(slot);  // the layer was deleted
    EXPECT_TRUE(store.setParamById("title", remote::RemoteParam::Opacity, 0.5f));
    EXPECT_TRUE(store.sample(slot).engaged);
    EXPECT_NE(store.allocateSlot("other"), slot);
    EXPECT_EQ(store.allocateSlot("title"), slot);  // brought back by undo
    store.freeSlot(slot);
    store.holdFrees(false);
    EXPECT_FALSE(store.setParamById("title", remote::RemoteParam::Opacity, 0.5f));
}

} // namespace
