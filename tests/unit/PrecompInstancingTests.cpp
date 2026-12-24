// Precomp instances (ADR-0029): the copies PrecompInstancer makes, and what the
// show side draws from them. No Engine, no GPU.

#include "entity/bus/Serialization.hpp"
#include "entity/command/CommandDispatcher.hpp"
#include "entity/command/Commands.hpp"
#include "entity/components/ClipDecodeState.hpp"
#include "entity/components/ClipPlaybackPhase.hpp"
#include "entity/components/MunchersGameState.hpp"
#include "entity/components/Precomp.hpp"
#include "entity/components/SolidLayerState.hpp"
#include "entity/components/TextLayerState.hpp"
#include "entity/components/TimelineTrack.hpp"
#include "entity/director/CatalogClipMath.hpp"
#include "entity/director/PlaybackTimeAuthority.hpp"
#include "entity/director/SectionScheduler.hpp"
#include "entity/media/Decoder.hpp"
#include "entity/precomp/PrecompClock.hpp"
#include "entity/precomp/PrecompInstancer.hpp"
#include "entity/precomp/PrecompLibrary.hpp"
#include "entity/project/ProjectManager.hpp"
#include "entity/project/ProjectSerializer.hpp"
#include "entity/timeline/Timeline.hpp"

#include <gtest/gtest.h>

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <vector>

using namespace entity;

namespace {

class PrecompInstancingTest : public ::testing::Test {
protected:
    void SetUp() override {
        main.setFrameRate(30.0);
        main.setDuration(main.frameToTime(100000));
        main.createTrack("1");
        main.createTrack("2");
        def = library.createDefinition("P", 640, 360, 30.0, 60);
        def->timeline->createTrack("a");
        def->timeline->createTrack("b");
    }

    entt::entity addMember(int track, FrameNumber start, FrameNumber duration,
                           const std::string& file = "a.mov") {
        const auto e = registry.create();
        auto& clip = registry.emplace<Clip>(e);
        clip.filepath         = file;
        clip.startFrame       = start;
        clip.duration         = duration;
        clip.framerate        = 30.0;
        clip.totalMediaFrames = 1000;
        clip.mediaOutFrame    = 999;
        auto& lay = registry.emplace<Layer>(e);
        lay.startFrame = start;
        lay.duration   = duration;
        registry.emplace<Transform>(e);
        registry.emplace<MediaLayer>(e).zOrder = Timeline::zOrderForTrack(track);
        adoptPrecompMember(registry, e, def->id);
        registry.get<TimelineTrack>(def->timeline->getTracks()[track]).addLayer(e);
        library.touch(def->id);
        return e;
    }

    template <typename State>
    entt::entity addGenerativeMember(int track, FrameNumber start, FrameNumber duration) {
        const auto e = registry.create();
        auto& lay = registry.emplace<Layer>(e);
        lay.kind       = Layer::Kind::Generative;
        lay.startFrame = start;
        lay.duration   = duration;
        registry.emplace<GenerativeLayer>(e);
        registry.emplace<State>(e);
        registry.emplace<Transform>(e);
        registry.emplace<MediaLayer>(e).zOrder = Timeline::zOrderForTrack(track);
        adoptPrecompMember(registry, e, def->id);
        registry.get<TimelineTrack>(def->timeline->getTracks()[track]).addLayer(e);
        library.touch(def->id);
        return e;
    }

    bus::RenderFrame frameAt(FrameNumber at) {
        PlaybackTimeAuthority auth(registry, &main);
        main.seekToFrame(at);
        bus::SceneSnapshot scene;
        auth.buildSceneSnapshot(scene);
        // As it arrives over the bus.
        const auto sent = std::get<bus::SceneSnapshot>(
            *bus::deserialize(bus::serialize(bus::Message{scene})));
        bus::RenderFrame rf;
        auth.buildRenderFrame(rf, sent);
        return rf;
    }

    entt::entity addInstance(int track, FrameNumber start, FrameNumber duration,
                             PlaybackMode mode = PlaybackMode::Freeze, double speed = 1.0) {
        const auto e = registry.create();
        auto& lay = registry.emplace<Layer>(e);
        lay.kind       = Layer::Kind::Precomp;
        lay.startFrame = start;
        lay.duration   = duration;
        registry.emplace<GenerativeLayer>(e);
        registry.emplace<MediaLayer>(e).zOrder = Timeline::zOrderForTrack(track);
        registry.emplace<Transform>(e);
        auto& pre = registry.emplace<PrecompInstance>(e);
        pre.definitionId = def->id;
        pre.playbackMode = mode;
        pre.speed        = speed;
        registry.get<TimelineTrack>(main.getTracks()[track]).addLayer(e);
        return e;
    }

    std::vector<entt::entity> copiesIn(entt::entity instance) {
        std::vector<entt::entity> out;
        for (auto [e, s] : registry.view<PrecompShadow>().each()) {
            if (s.instance == instance) out.push_back(e);
        }
        return out;
    }

    entt::registry registry;
    Timeline       main{registry};
    PrecompLibrary library{registry};
    PrecompDefinition* def{nullptr};
    int provisioned{0};
    PrecompInstancer instancer{registry, library, [this](entt::entity e, const std::string&) {
        ++provisioned;
        registry.get<Clip>(e).loaded = true;
        registry.emplace<FrameBuffer>(e);
        registry.emplace<VideoTexture>(e).descriptorSlot = static_cast<uint32_t>(provisioned);
    }};
};

} // namespace

TEST_F(PrecompInstancingTest, EveryInstanceGetsItsOwnCopies) {
    addMember(0, 0, 60);
    addMember(1, 10, 20);
    const auto a = addInstance(0, 0, 60);
    const auto b = addInstance(1, 30, 60);
    instancer.update();

    EXPECT_EQ(copiesIn(a).size(), 2u);
    EXPECT_EQ(copiesIn(b).size(), 2u);
    EXPECT_EQ(provisioned, 4);
    EXPECT_EQ(registry.get<GenerativeLayer>(a).renderWidth, 640u);
    EXPECT_EQ(registry.get<PrecompInstance>(a).definitionDuration, 60);
    for (const auto e : copiesIn(a)) {
        EXPECT_FALSE((registry.any_of<PrecompMember, AudioSource, ClipPlaybackPhase>(e)));
    }
    instancer.update();
    EXPECT_EQ(provisioned, 4) << "nothing changed";
}

TEST_F(PrecompInstancingTest, AnEditReachesTheCopiesWithoutReopeningMedia) {
    const auto member = addMember(0, 0, 60);
    const auto fx = registry.create();
    registry.emplace<Effect>(fx).ownerLayer = member;
    registry.emplace<EffectChain>(member).nodes = {fx};
    const auto a = addInstance(0, 0, 60);
    instancer.update();
    const auto copy = copiesIn(a).at(0);
    const auto copyFx = registry.get<EffectChain>(copy).nodes.at(0);
    EXPECT_NE(copyFx, fx);
    EXPECT_EQ(registry.get<Effect>(copyFx).ownerLayer, copy);

    registry.get<Clip>(member).startFrame = 5;
    registry.get<MediaLayer>(member).opacity = 0.25f;
    instancer.update();
    EXPECT_EQ(registry.get<Clip>(copy).startFrame, 0) << "not told yet";
    library.touch(def->id);
    instancer.update();
    EXPECT_EQ(copiesIn(a).at(0), copy);
    EXPECT_EQ(registry.get<EffectChain>(copy).nodes.at(0), copyFx);
    EXPECT_EQ(registry.get<Clip>(copy).startFrame, 5);
    EXPECT_TRUE(registry.get<Clip>(copy).loaded);
    EXPECT_FLOAT_EQ(registry.get<MediaLayer>(copy).opacity, 0.25f);
    EXPECT_EQ(provisioned, 1);

    // While its tab is open, without being told.
    registry.get<MediaLayer>(member).opacity = 0.75f;
    instancer.update(def->id);
    EXPECT_FLOAT_EQ(registry.get<MediaLayer>(copy).opacity, 0.75f);

    // Another file needs another decoder.
    registry.get<Clip>(member).filepath = "b.mov";
    library.touch(def->id);
    instancer.update();
    ASSERT_EQ(copiesIn(a).size(), 1u);
    EXPECT_EQ(registry.get<Clip>(copiesIn(a)[0]).filepath, "b.mov");
    EXPECT_EQ(provisioned, 2);
}

TEST_F(PrecompInstancingTest, CopiesGoWithTheirOriginalOrInstance) {
    const auto member = addMember(0, 0, 60);
    addMember(1, 0, 60);
    const auto a = addInstance(0, 0, 60);
    instancer.update();
    EXPECT_FALSE(library.canDelete(def->id));

    const LayerSnapshot cut = def->timeline->captureLayer(member);
    def->timeline->parkLayer(member);
    library.touch(def->id);
    instancer.update();
    EXPECT_EQ(copiesIn(a).size(), 1u);
    ASSERT_TRUE(def->timeline->restoreLayer(cut));
    EXPECT_TRUE(registry.all_of<PrecompMember>(member));
    library.touch(def->id);
    instancer.update();
    EXPECT_EQ(copiesIn(a).size(), 2u);

    // Delete and undo on the main timeline.
    const LayerSnapshot instance = main.captureLayer(a);
    main.parkLayer(a);
    instancer.update();
    EXPECT_TRUE(registry.view<PrecompShadow>().empty());
    EXPECT_TRUE(library.canDelete(def->id));
    ASSERT_TRUE(main.restoreLayer(instance));
    instancer.update();
    EXPECT_EQ(copiesIn(a).size(), 2u);
}

TEST_F(PrecompInstancingTest, AMissingDefinitionLeavesTheInstanceEmpty) {
    addMember(0, 0, 60);
    const auto a = addInstance(0, 0, 60);
    registry.get<PrecompInstance>(a).definitionId = "gone";
    instancer.update();
    EXPECT_TRUE(copiesIn(a).empty());
    EXPECT_FALSE(precompParams(registry, main, a).has_value());
}

// The reason each instance has copies: the same clip at two frames at once.
TEST_F(PrecompInstancingTest, TwoInstancesShowTheirOwnFrames) {
    addMember(0, 0, 60);
    const auto a = addInstance(0, 0, 300, PlaybackMode::Loop);
    const auto b = addInstance(1, 20, 300, PlaybackMode::Freeze, 0.5);
    instancer.update();

    PlaybackTimeAuthority auth(registry, &main);
    const auto framesAt = [&](FrameNumber at) {
        main.seekToFrame(at);
        bus::SceneSnapshot scene;
        auth.buildSceneSnapshot(scene);
        bus::RenderFrame rf;
        auth.buildRenderFrame(rf, scene);
        std::pair<FrameNumber, FrameNumber> frames{-1, -1};
        for (const auto& c : rf.activeClips) {
            const auto e = static_cast<entt::entity>(c.entity);
            const auto instance = registry.get<PrecompShadow>(e).instance;
            (instance == a ? frames.first : frames.second) = c.mediaFrame;
            EXPECT_EQ(auth.mediaFrameAt(e, registry.get<Clip>(e), at), c.mediaFrame);
        }
        // Drawn into their instance; the instances go to the screens.
        for (const auto& cl : rf.contentLayers) {
            const auto e = static_cast<entt::entity>(cl.entity);
            const auto* s = registry.try_get<PrecompShadow>(e);
            EXPECT_EQ(cl.precompTarget, s ? static_cast<std::uint64_t>(s->instance) : UINT64_MAX);
        }
        return frames;
    };
    EXPECT_EQ(framesAt(10), (std::pair<FrameNumber, FrameNumber>{10, -1}));
    EXPECT_EQ(framesAt(70), (std::pair<FrameNumber, FrameNumber>{10, 25}));
    EXPECT_EQ(framesAt(200), (std::pair<FrameNumber, FrameNumber>{20, 59}));
    EXPECT_EQ(framesAt(310), (std::pair<FrameNumber, FrameNumber>{-1, 59}));
    (void)b;
}

TEST_F(PrecompInstancingTest, TextIsOnlyDrawnAgainWhenItChanged) {
    const auto member = addGenerativeMember<TextLayerState>(0, 0, 60);
    addGenerativeMember<MunchersGameState>(1, 0, 60);  // not in a precomp
    const auto a = addInstance(0, 0, 60);
    instancer.update();
    ASSERT_EQ(copiesIn(a).size(), 1u);
    const auto copy = copiesIn(a)[0];
    EXPECT_FALSE(registry.all_of<PrecompMember>(copy));
    auto& text = registry.get<TextLayerState>(copy);
    EXPECT_TRUE(text.dirty);
    text.dirty       = false;  // TextSystem drew it
    text.textureSlot = 7;
    registry.get<GenerativeLayer>(copy).renderTargetSlot = 3;

    registry.get<MediaLayer>(member).opacity = 0.5f;
    instancer.update(def->id);
    EXPECT_FLOAT_EQ(registry.get<MediaLayer>(copy).opacity, 0.5f);
    EXPECT_FALSE(registry.get<TextLayerState>(copy).dirty);

    registry.get<TextLayerState>(member).text = "other";
    instancer.update(def->id);
    EXPECT_EQ(registry.get<TextLayerState>(copy).text, "other");
    EXPECT_TRUE(registry.get<TextLayerState>(copy).dirty);
    EXPECT_EQ(registry.get<TextLayerState>(copy).textureSlot, 7);
    EXPECT_EQ(registry.get<GenerativeLayer>(copy).renderTargetSlot, 3);

    registry.get<TextLayerState>(copy).dirty = false;
    registry.get<GenerativeLayer>(member).renderWidth = 100;
    instancer.update(def->id);
    EXPECT_TRUE(registry.get<TextLayerState>(copy).dirty) << "another size";
    EXPECT_EQ(registry.get<GenerativeLayer>(copy).renderWidth, 100u);
}

TEST_F(PrecompInstancingTest, SolidsShowAtTheFramesOfThePrecomp) {
    const auto member = addGenerativeMember<SolidLayerState>(0, 10, 20);
    auto& fade = registry.emplace<AnimatedProperties>(member).getOrCreateTrack(AnimatableProperty::Opacity);
    fade.addKeyframe(0, 0.0f);
    fade.addKeyframe(10, 1.0f);
    const auto a = addInstance(0, 100, 300, PlaybackMode::Loop);  // 60 frames
    const auto b = addInstance(1, 105, 300, PlaybackMode::Loop);
    main.addSectionBreak(110, 0xFFFFFFFF, 0.5);
    instancer.update();
    const auto opacityIn = [&](entt::entity instance, FrameNumber at) {
        const bus::RenderFrame rf = frameAt(at);
        float opacity = -1.0f;
        for (const auto& cl : rf.contentLayers) {
            EXPECT_NE(cl.entity, static_cast<std::uint64_t>(member));
            if (cl.precompTarget != static_cast<std::uint64_t>(instance)) continue;
            EXPECT_FLOAT_EQ(cl.sectionFadeMultiplier, 1.0f);
            opacity = cl.opacity;
        }
        return opacity;
    };
    EXPECT_FLOAT_EQ(opacityIn(a, 109), -1.0f);
    EXPECT_FLOAT_EQ(opacityIn(a, 115), 0.5f);
    EXPECT_FLOAT_EQ(opacityIn(b, 115), 0.0f);
    EXPECT_FLOAT_EQ(opacityIn(a, 129), 1.0f);
    EXPECT_FLOAT_EQ(opacityIn(a, 130), -1.0f);
    EXPECT_FLOAT_EQ(opacityIn(a, 175), 0.5f) << "second round";
}

TEST_F(PrecompInstancingTest, ThePreviewStandsAtTheTabsPlayhead) {
    addMember(0, 0, 60);
    const auto shown = addInstance(0, 0, 60);
    const auto preview = registry.create();
    registry.emplace<Layer>(preview).duration = 1 << 30;
    registry.emplace<GenerativeLayer>(preview);
    registry.emplace<PrecompInstance>(preview).definitionId = def->id;
    registry.emplace<PrecompPreview>(preview, 25);
    main.addSectionBreak(0, 0xFFFFFFFF, 0.5);
    instancer.update();
    ASSERT_EQ(copiesIn(preview).size(), 1u);

    const auto check = [&](FrameNumber at, FrameNumber frame) {
        const bus::RenderFrame rf = frameAt(at);
        bool instance = false, content = false;
        for (const auto& cl : rf.contentLayers) {
            if (cl.entity == static_cast<std::uint64_t>(preview)) {
                EXPECT_EQ(cl.precompTarget, bus::ContentLayerSnapshot::NO_SCREEN);
                EXPECT_TRUE(cl.routes.empty());
                EXPECT_FLOAT_EQ(cl.opacity * cl.sectionFadeMultiplier, 1.0f);
                instance = true;
            }
        }
        for (const auto& c : rf.activeClips) {
            if (c.entity != static_cast<std::uint64_t>(copiesIn(preview)[0])) continue;
            EXPECT_EQ(c.mediaFrame, frame);
            content = true;
        }
        EXPECT_TRUE(instance && content) << at;
    };
    check(0, 25);
    check(5000, 25);
    registry.get<PrecompPreview>(preview).frame = 9999;  // past its end
    check(10, 59);

    // It doesn't keep the precomp from being deleted.
    EXPECT_FALSE(library.canDelete(def->id));
    main.parkLayer(shown);
    EXPECT_TRUE(library.canDelete(def->id));
}

TEST_F(PrecompInstancingTest, SectionBreaksLeaveThePrecompAlone) {
    addMember(0, 0, 60);
    addInstance(0, 0, 300, PlaybackMode::Loop);
    instancer.update();
    PlaybackTimeAuthority auth(registry, &main);
    SectionScheduler sched(registry, &main);
    sched.setTimeAuthority(&auth);
    main.play();
    main.parkAtBreak(30);
    sched.handleBreakAt(30);
    ASSERT_TRUE(sched.atBreak());
    EXPECT_TRUE(registry.view<ClipPlaybackPhase>().empty());
}

// The instance stays through the fade of a break at its end, still running.
TEST_F(PrecompInstancingTest, KeepsRunningThroughTheFadeAtItsEnd) {
    addMember(0, 0, 60);
    const auto a = addInstance(0, 0, 30);
    main.addSectionBreak(30, 0xFFFFFFFF, 0.5);  // 15 frames
    instancer.update();
    const auto copy = copiesIn(a).at(0);
    EXPECT_TRUE(layerClock(registry, main, copy, 40).active);
    EXPECT_EQ(layerClock(registry, main, copy, 40).frame, 40);
    EXPECT_FALSE(layerClock(registry, main, copy, 50).active);
}

TEST_F(PrecompInstancingTest, SplitHalvesPlayOnAsOne) {
    addMember(0, 0, 60);
    for (const PlaybackMode mode : {PlaybackMode::Freeze, PlaybackMode::Loop, PlaybackMode::PingPong}) {
        const auto a = addInstance(0, 0, 300, mode, 0.7);
        instancer.update();
        std::vector<FrameNumber> whole;
        for (FrameNumber f = 0; f < 300; ++f) {
            whole.push_back(mapOuterToInnerFrame(*precompParams(registry, main, a), f, 30.0).innerFrame);
        }
        const auto b = main.splitClip(a, 131);
        ASSERT_TRUE(registry.valid(b));
        instancer.update();
        EXPECT_EQ(copiesIn(b).size(), 1u);
        for (FrameNumber f = 0; f < 300; ++f) {
            const auto half = f < 131 ? a : b;
            const auto r = mapOuterToInnerFrame(*precompParams(registry, main, half), f, 30.0);
            EXPECT_TRUE(r.active);
            EXPECT_EQ(r.innerFrame, whole[f]) << f;
        }
        main.parkLayer(a);
        main.parkLayer(b);
    }
}

// Track and clip numbers from a precomp's tab must not land on the main timeline.
TEST(PrecompCommandRules, TheTabRefusesWhatOnlyTheMainTimelineHas) {
    CommandDispatcher dispatcher;
    int refused = 0;
    dispatcher.setNotInPrecompCallback([&] { ++refused; });
    dispatcher.setOpenPrecomp("precomp-1");
    dispatcher.enqueue(std::make_unique<SetClipTargetScreenCommand>(0, 0, "Screen B"));
    dispatcher.enqueue(std::make_unique<PatchLayerRemoteCommand>(0, 0));
    dispatcher.enqueue(std::make_unique<UnpatchLayerRemoteCommand>(0, 0));
    dispatcher.enqueue(
        std::make_unique<SetClipSectionBehaviorCommand>(0, 0, SectionBehavior::Locked));
    EXPECT_EQ(refused, 4);
    EXPECT_EQ(dispatcher.getPendingCount(), 0u);

    // The Cue List is about the main timeline, whatever is open.
    dispatcher.enqueueForMain(std::make_unique<AddCueAtCommand>(1.0, 30, ""));
    EXPECT_EQ(refused, 4);
    EXPECT_EQ(dispatcher.getPendingCount(), 1u);

    // Scripts and OSC mean the main timeline.
    dispatcher.enqueue("PatchLayerRemote", {{"trackIndex", 0}, {"clipIndex", 0}});
    EXPECT_EQ(refused, 4);
    EXPECT_EQ(dispatcher.getPendingCount(), 2u);
}

TEST_F(PrecompInstancingTest, SaveAndLoad) {
    const auto member = addMember(1, 5, 40);
    registry.get<MediaLayer>(member).opacity = 0.5f;
    const auto a = addInstance(1, 20, 300, PlaybackMode::PingPong, 0.5);
    registry.get<PrecompInstance>(a).innerStartFrame = 3;
    registry.get<PrecompInstance>(a).leadFrames = 11;
    auto& lost = registry.get<PrecompInstance>(addInstance(0, 0, 10));
    lost.definitionId = "gone";
    instancer.update();

    ProjectManager pm;
    pm.setPrecompLibrary(&library);
    const auto path = std::filesystem::temp_directory_path() / "entity_precomp_roundtrip.entity";
    ASSERT_TRUE(ProjectSerializer::save(main, path, &pm));
    const std::string before = ProjectSerializer::contentFingerprint(main, &pm);
    {
        std::ifstream in(path);
        const std::string text((std::istreambuf_iterator<char>(in)), {});
        std::size_t clips = 0;
        for (std::size_t i = 0; (i = text.find("a.mov", i)) != std::string::npos; ++i) ++clips;
        EXPECT_EQ(clips, 1u) << "the copies must not be saved";
    }

    entt::registry registry2;
    Timeline       main2(registry2);
    PrecompLibrary library2(registry2);
    library2.createDefinition("left over", 64, 64, 30.0, 10);
    ProjectManager pm2;
    pm2.setPrecompLibrary(&library2);
    int opened = 0;
    ASSERT_TRUE(ProjectSerializer::load(main2, path,
                                        [&](entt::entity, const std::string&) { ++opened; }, &pm2))
        << ProjectSerializer::getLastError();
    std::filesystem::remove(path);
    EXPECT_EQ(opened, 0) << "only copies open media";
    ASSERT_EQ(library2.count(), 1u);
    const auto* def2 = library2.findDefinition(def->id);
    ASSERT_TRUE(def2);
    EXPECT_EQ(def2->canvasWidth, 640u);
    EXPECT_EQ(def2->durationFrames, 60);
    ASSERT_EQ(def2->timeline->getTracks().size(), 2u);
    PrecompInstancer instancer2(registry2, library2, nullptr);
    instancer2.update();
    EXPECT_EQ(registry2.view<PrecompMember>().size(), 1u);
    EXPECT_EQ(registry2.view<PrecompShadow>().size(), 1u);
    std::size_t seen = 0;
    for (auto [e, pre] : registry2.view<PrecompInstance>().each()) {
        ++seen;
        if (pre.definitionId == "gone") continue;
        EXPECT_EQ(registry2.get<Layer>(e).kind, Layer::Kind::Precomp);
        EXPECT_EQ(pre.innerStartFrame, 3);
        EXPECT_EQ(pre.leadFrames, 11);
        EXPECT_DOUBLE_EQ(pre.speed, 0.5);
        EXPECT_EQ(pre.playbackMode, PlaybackMode::PingPong);
    }
    EXPECT_EQ(seen, 2u) << "one without a definition stays";
    EXPECT_EQ(ProjectSerializer::contentFingerprint(main2, &pm2), before);
}

TEST_F(PrecompInstancingTest, SurvivesTheBus) {
    addMember(0, 0, 60);
    addInstance(1, 20, 300, PlaybackMode::PingPong, 0.5);
    instancer.update();
    main.seekToFrame(100);
    PlaybackTimeAuthority auth(registry, &main);
    bus::SceneSnapshot scene;
    auth.buildSceneSnapshot(scene);
    ASSERT_EQ(scene.clipCatalog.size(), 1u);
    const auto back = bus::deserialize(bus::serialize(bus::Message{scene}));
    ASSERT_TRUE(back.has_value());
    const auto& got  = std::get<bus::SceneSnapshot>(*back);
    const auto  want = catalogClock(scene.clipCatalog[0].precomp, 100, 30.0);
    const auto  have = catalogClock(got.clipCatalog[0].precomp, 100, 30.0);
    EXPECT_TRUE(have.active);
    EXPECT_EQ(have.frame, want.frame);
    EXPECT_EQ(got.generativeLayers.at(0).kind, bus::GenerativeLayerSnapshot::Kind::Precomp);
}

TEST(PrecompMembership, AdoptedLayerLosesItsScreen) {
    entt::registry registry;
    const auto screen = registry.create();
    registry.emplace<Screen>(screen);
    const auto clip = registry.create();
    registry.emplace<Clip>(clip).targetScreen = screen;
    const auto text = registry.create();
    registry.emplace<GenerativeLayer>(text).targetScreen = screen;

    adoptPrecompMember(registry, clip, "p1");
    adoptPrecompMember(registry, text, "p1");

    EXPECT_TRUE(registry.get<Clip>(clip).targetScreen == entt::null);
    EXPECT_TRUE(registry.get<GenerativeLayer>(text).targetScreen == entt::null);
}
