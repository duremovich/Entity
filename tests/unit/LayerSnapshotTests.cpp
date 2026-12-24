#include <gtest/gtest.h>

#include "entity/components/ParkedEntity.hpp"
#include "entity/components/ContentRoutingAsset.hpp"
#include "entity/components/Screen.hpp"
#include "entity/timeline/LayerSnapshot.hpp"

using namespace entity;

// The one snapshot type split, duplicate, paste and delete-undo share.

namespace {

struct Fixture {
    entt::registry registry;
    entt::entity   screen{registry.create()};
    entt::entity   asset{registry.create()};
    entt::entity   layer{entt::null};
    entt::entity   fxA{entt::null};
    entt::entity   fxB{entt::null};

    Fixture() {
        registry.emplace<Screen>(screen);
        registry.emplace<ContentRoutingAsset>(asset);
        fxA = effect(1.0f);
        fxB = effect(2.0f);
        layer = registry.create();
        registry.emplace<Layer>(layer);
        auto& clip = registry.emplace<Clip>(layer);
        clip.filepath     = "media/a.mov";
        clip.startFrame   = 10;
        clip.duration     = 50;
        clip.targetScreen = screen;
        clip.loaded       = true;
        clip.streamIndex  = 3;
        registry.emplace<Transform>(layer);
        registry.emplace<MediaLayer>(layer).opacity = 0.25f;
        registry.emplace<AnimatedProperties>(layer)
            .addKeyframe(AnimatableProperty::Opacity, 5, 0.5f);
        registry.emplace<ContentRoutingRef>(layer).asset = asset;
        registry.emplace<ContentRouting>(layer);
        auto& gen = registry.emplace<GenerativeLayer>(layer);
        gen.targetScreen     = screen;
        gen.renderTargetSlot = 4;
        registry.emplace<TextLayerState>(layer).textureSlot = 6;
        registry.emplace<SolidLayerState>(layer).color = {0.1f, 0.2f, 0.3f, 0.4f};
        registry.emplace<MunchersGameState>(layer);
        registry.emplace<ObjectAnimationLayer>(layer).target = screen;
        registry.emplace<SignalLayer>(layer);
        registry.emplace<PrecompInstance>(layer);
        registry.emplace<PrecompMember>(layer);
        auto& patch = registry.emplace<RemotePatch>(layer);
        patch.patchId        = "video1";
        patch.armedByDefault = true;
        patch.storeSlot      = 9;
        registry.emplace<ScaleLock>(layer).uniform = false;
        registry.emplace<AudioSource>(layer).hasAudioStream = true;
        registry.emplace<LayerTrackUiState>(layer);
        registry.emplace<VideoTexture>(layer).descriptorSlot = 7;
        registry.emplace<FrameBuffer>(layer);
        auto& chain = registry.emplace<EffectChain>(layer);
        chain.nodes       = {fxA, fxB};
        chain.connections = {{entt::null, fxA, 0, 0}, {fxA, fxB, 0, 1}, {fxB, entt::null, 0, 0}};
        chain.outputNode  = fxB;
    }

    entt::entity effect(float value) {
        const entt::entity e = registry.create();
        registry.emplace<Effect>(e).kindId = 42;
        registry.emplace<EffectParameters>(e).values.push_back(ParamValue::makeFloat(value));
        EffectAnimatedParameters::NamedTrack t;
        t.paramKeyHash = 11;
        t.addKeyframe(3, value);
        registry.emplace<EffectAnimatedParameters>(e).tracks.push_back(t);
        return e;
    }
};

}  // namespace

// Fails when a new component type can sit on a layer and nobody taught
// LayerSnapshot about it... provided it is added to the fixture above.
TEST(LayerSnapshot, CoversEveryLayerComponent) {
    Fixture f;
    EXPECT_TRUE(unsnapshottedComponents(f.registry, f.layer).empty());

    struct Unknown { int x; };
    f.registry.emplace<Unknown>(f.layer, 1);
    EXPECT_EQ(unsnapshottedComponents(f.registry, f.layer).size(), 1u);
}

TEST(LayerSnapshot, RestoreBringsBackTheSameEntities) {
    Fixture f;
    const auto snap = captureLayerState(f.registry, f.layer);
    parkLayerEntities(f.registry, f.layer);
    EXPECT_FALSE(f.registry.all_of<Layer>(f.layer));
    EXPECT_FALSE(f.registry.all_of<Effect>(f.fxA));

    // Without parking, these would recycle the freed ids.
    for (int i = 0; i < 8; ++i) {
        const entt::entity e = f.registry.create();
        EXPECT_FALSE(e == f.layer || e == f.fxA || e == f.fxB);
    }

    ASSERT_TRUE(restoreLayerState(f.registry, snap));
    EXPECT_FALSE(f.registry.all_of<ParkedEntity>(f.layer));
    EXPECT_EQ(f.registry.get<Clip>(f.layer).filepath, "media/a.mov");
    EXPECT_FALSE(f.registry.get<Clip>(f.layer).loaded);
    EXPECT_FLOAT_EQ(f.registry.get<SolidLayerState>(f.layer).color[2], 0.3f);
    EXPECT_FALSE(f.registry.get<ScaleLock>(f.layer).uniform);
    EXPECT_TRUE(f.registry.get<AudioSource>(f.layer).hasAudioStream);
    EXPECT_TRUE(f.registry.get<ContentRoutingRef>(f.layer).asset == f.asset);
    EXPECT_FALSE(f.registry.get<VideoTexture>(f.layer).isAllocated());
    EXPECT_EQ(f.registry.get<TextLayerState>(f.layer).textureSlot, -1);
    // Render targets are never released, so the layer keeps the one it had.
    EXPECT_EQ(f.registry.get<GenerativeLayer>(f.layer).renderTargetSlot, 4);
    EXPECT_EQ(f.registry.get<RemotePatch>(f.layer).patchId, "video1");
    EXPECT_EQ(f.registry.get<RemotePatch>(f.layer).storeSlot, -1);

    const auto& chain = f.registry.get<EffectChain>(f.layer);
    ASSERT_EQ(chain.nodes.size(), 2u);
    EXPECT_TRUE(chain.nodes[0] == f.fxA && chain.nodes[1] == f.fxB);
    EXPECT_TRUE(chain.connections[1].srcNode == f.fxA);
    EXPECT_FLOAT_EQ(f.registry.get<EffectParameters>(f.fxB).values[0].f4[0], 2.0f);
    EXPECT_TRUE(f.registry.get<Effect>(f.fxB).ownerLayer == f.layer);
}

TEST(LayerSnapshot, RestoreRefusesAnIdThatIsInUse) {
    Fixture f;
    const auto snap = captureLayerState(f.registry, f.layer);
    EXPECT_FALSE(restoreLayerState(f.registry, snap));  // still alive
    EXPECT_TRUE(f.registry.all_of<Clip>(f.layer));
}

TEST(LayerSnapshot, CloneIsIndependent) {
    Fixture f;
    const auto copy = cloneLayerState(f.registry, captureLayerState(f.registry, f.layer));
    ASSERT_FALSE(copy == f.layer);
    EXPECT_FLOAT_EQ(f.registry.get<MediaLayer>(copy).opacity, 0.25f);
    EXPECT_EQ(f.registry.get<GenerativeLayer>(copy).renderTargetSlot, -1);

    const auto& chain = f.registry.get<EffectChain>(copy);
    ASSERT_EQ(chain.nodes.size(), 2u);
    ASSERT_EQ(chain.connections.size(), 3u);
    EXPECT_FALSE(chain.nodes[0] == f.fxA || chain.nodes[1] == f.fxB);
    EXPECT_TRUE(chain.connections[0].srcNode == entt::null);
    EXPECT_TRUE(chain.connections[1].srcNode == chain.nodes[0]);
    EXPECT_TRUE(chain.connections[1].dstNode == chain.nodes[1]);
    EXPECT_EQ(chain.connections[1].dstSocket, 1);
    EXPECT_TRUE(chain.outputNode == chain.nodes[1]);
    EXPECT_TRUE(f.registry.get<Effect>(chain.nodes[0]).ownerLayer == copy);

    f.registry.get<EffectParameters>(chain.nodes[0]).values[0].f4[0] = 99.0f;
    EXPECT_FLOAT_EQ(f.registry.get<EffectParameters>(f.fxA).values[0].f4[0], 1.0f);
}

TEST(LayerSnapshot, DropsReferencesToDeletedLibraryObjects) {
    Fixture f;
    const auto snap = captureLayerState(f.registry, f.layer);
    parkLayerEntities(f.registry, f.layer);
    f.registry.destroy(f.screen);
    f.registry.destroy(f.asset);
    ASSERT_TRUE(restoreLayerState(f.registry, snap));
    EXPECT_TRUE(f.registry.get<ContentRoutingRef>(f.layer).asset == entt::null);
    EXPECT_TRUE(f.registry.get<Clip>(f.layer).targetScreen == entt::null);
}

TEST(LayerSnapshot, DestroyParkedLeavesLiveEntities) {
    Fixture f;
    parkLayerEntities(f.registry, f.layer);
    destroyParkedEntities(f.registry);
    EXPECT_FALSE(f.registry.valid(f.layer));
    EXPECT_FALSE(f.registry.valid(f.fxA));
    EXPECT_TRUE(f.registry.valid(f.screen));
}

// ---- splitKeyframesAt --------------------------------------------------------

namespace {
void expectSameCurve(const std::vector<Keyframe>& keys, FrameNumber cut, FrameNumber end) {
    const SplitKeyframes s = splitKeyframesAt(keys, cut);
    for (FrameNumber f = 0; f < end; ++f) {
        const float want = evaluateKeyframes(keys, f, -1.0f);
        const float got  = f < cut ? evaluateKeyframes(s.left, f, -1.0f)
                                   : evaluateKeyframes(s.right, f - cut, -1.0f);
        ASSERT_NEAR(want, got, 1e-4f) << "frame " << f << " cut " << cut;
    }
    auto sorted = [](const std::vector<Keyframe>& k) {
        return std::is_sorted(k.begin(), k.end(), [](const Keyframe& a, const Keyframe& b) {
            return a.frame < b.frame; });
    };
    EXPECT_TRUE(sorted(s.left) && sorted(s.right));
}
}  // namespace

TEST(SplitKeyframes, BothHalvesPlayTheOriginalCurve) {
    const InterpolationType shapes[] = {
        InterpolationType::Linear, InterpolationType::Step, InterpolationType::EaseIn,
        InterpolationType::EaseOut, InterpolationType::EaseInOut};
    for (InterpolationType a : shapes) {
        for (InterpolationType b : shapes) {
            Keyframe k0{10, 1.0f, a}, k1{40, 5.0f, b}, k2{60, -2.0f, a};
            k1.easeIn = 0.25f; k1.easeOut = 0.75f;
            for (FrameNumber cut : {1, 9, 10, 11, 25, 39, 40, 50, 60, 61, 70}) {
                SCOPED_TRACE(static_cast<int>(a) * 10 + static_cast<int>(b));
                expectSameCurve({k0, k1, k2}, cut, 80);
            }
        }
    }
}

TEST(SplitKeyframes, NoKeysStaysUnanimated) {
    const auto s = splitKeyframesAt({}, 10);
    EXPECT_TRUE(s.left.empty() && s.right.empty());
}

TEST(EffectTrack, AddKeyframeKeepsOrderAndEasing) {
    EffectAnimatedParameters::NamedTrack t;
    t.addKeyframe(30, 3.0f);
    t.addKeyframe(10, 1.0f, InterpolationType::EaseInOut);
    t.addKeyframe(20, 2.0f);
    t.addKeyframe(10, 7.0f);
    ASSERT_EQ(t.keyframes.size(), 3u);
    EXPECT_EQ(t.keyframes[0].frame, 10);
    EXPECT_FLOAT_EQ(t.keyframes[0].value, 7.0f);
    EXPECT_EQ(t.keyframes[0].interpolation, InterpolationType::EaseInOut);
    EXPECT_EQ(t.keyframes[2].frame, 30);
}
