#include "entity/timeline/LayerSnapshot.hpp"

#include "entity/components/ClipDecodeState.hpp"
#include "entity/components/ClipPlaybackPhase.hpp"
#include "entity/components/ContentRoutingAsset.hpp"
#include "entity/components/EffectChainRenderTargets.hpp"
#include "entity/components/ObjectAnimationOutput.hpp"
#include "entity/components/ParkedEntity.hpp"
#include "entity/components/Prop.hpp"
#include "entity/components/Screen.hpp"

#include <algorithm>
#include <iostream>
#include <type_traits>
#include <unordered_map>
#include <unordered_set>
#include <utility>

namespace entity {

namespace {

// Copy of a component with everything the runtime owns reset, so the layer it
// lands on provisions its own decoder, texture slot and patch slot.
template <typename T>
T authoredCopy(const T& v) { return v; }

Clip authoredCopy(const Clip& c) { return c.authoredCopy(); }

Transform authoredCopy(const Transform& t) {
    Transform out = t;
    out.dirty = true;
    return out;
}

VideoTexture authoredCopy(const VideoTexture& t) {
    VideoTexture out;
    out.width  = t.width;
    out.height = t.height;
    return out;
}

TextLayerState authoredCopy(const TextLayerState& t) {
    TextLayerState out = t;
    out.dirty             = true;
    out.textureSlot       = -1;
    out.textureGeneration = 0;
    out.bakedWidth        = 0;
    out.bakedHeight       = 0;
    return out;
}

// A game in progress isn't authored state; the copy starts over.
MunchersGameState authoredCopy(const MunchersGameState&) { return {}; }

PrecompInstance authoredCopy(const PrecompInstance& p) {
    PrecompInstance out = p;
    out.materializedVersion = 0;  // its copies are made again
    return out;
}

RemotePatch authoredCopy(const RemotePatch& p) {
    RemotePatch out = p;
    out.storeSlot   = -1;
    out.lastTextGen = 0;
    return out;
}

template <typename T>
void captureOne(const entt::registry& registry, entt::entity e, std::optional<T>& out) {
    if (!registry.all_of<T>(e)) return;
    if constexpr (std::is_empty_v<T>) {
        out.emplace();
    } else {
        out.emplace(authoredCopy(registry.get<T>(e)));
    }
}

template <typename... Ts>
void captureAll(const entt::registry& registry, entt::entity e,
                std::tuple<std::optional<Ts>...>& out) {
    (captureOne<Ts>(registry, e, std::get<std::optional<Ts>>(out)), ...);
}

template <typename T>
void emplaceOne(entt::registry& registry, entt::entity e, const std::optional<T>& in) {
    if (!in) return;
    if constexpr (std::is_empty_v<T>) {
        registry.emplace<T>(e);
    } else {
        registry.emplace<T>(e, authoredCopy(*in));
    }
}

template <typename... Ts>
void emplaceAll(entt::registry& registry, entt::entity e,
                const std::tuple<std::optional<Ts>...>& in) {
    (emplaceOne<Ts>(registry, e, std::get<std::optional<Ts>>(in)), ...);
}

template <typename... Ts>
bool isSnapshotted(const entt::type_info& info, LayerComponentList<Ts...>) {
    return ((info == entt::type_id<Ts>()) || ...);
}

bool isRuntimeOnlyLayerComponent(const entt::type_info& info) {
    return info == entt::type_id<ClipDecodeState>()
        || info == entt::type_id<ClipPlaybackPhase>()
        || info == entt::type_id<ObjectAnimationOutput>()
        || info == entt::type_id<EffectChainRenderTargets>();
}

void emplaceEffectNode(entt::registry& registry, entt::entity e,
                       const LayerSnapshot::EffectNode& node, entt::entity owner) {
    if (node.effect) {
        registry.emplace<Effect>(e, *node.effect).ownerLayer = owner;
    }
    if (node.params)     registry.emplace<EffectParameters>(e, *node.params);
    if (node.animParams) registry.emplace<EffectAnimatedParameters>(e, *node.animParams);
}

bool canUnpark(const entt::registry& registry, entt::entity e) {
    if (e == entt::null) return false;
    if (registry.valid(e)) return registry.all_of<ParkedEntity>(e);
    return true;  // destroyed; unparkEntity finds out whether the id is free
}

} // namespace

// The library objects a layer points at can be deleted while the snapshot sits
// in the undo stack or the clipboard, and their ids reused. Links to a parked one
// stay: undo may bring it back.
void dropStaleReferences(entt::registry& registry, entt::entity e) {
    auto isScreen = [&](entt::entity t) {
        return registry.valid(t) && registry.any_of<Screen, ParkedEntity>(t);
    };
    if (auto* ref = registry.try_get<ContentRoutingRef>(e);
        ref && !(registry.valid(ref->asset) &&
              registry.any_of<ContentRoutingAsset, ParkedEntity>(ref->asset))) {
        // Kept, but empty: "all screens". Without it the old link below would count.
        ref->asset = entt::null;
    }
    if (auto* clip = registry.try_get<Clip>(e); clip && !isScreen(clip->targetScreen)) {
        clip->targetScreen = entt::null;
    }
    if (auto* gen = registry.try_get<GenerativeLayer>(e); gen && !isScreen(gen->targetScreen)) {
        gen->targetScreen = entt::null;
    }
    if (auto* oa = registry.try_get<ObjectAnimationLayer>(e);
        oa && !isScreen(oa->target) &&
        !(registry.valid(oa->target) && registry.all_of<Prop>(oa->target))) {
        oa->target = entt::null;
    }
}

void LayerSnapshot::setPlacement(FrameNumber start, FrameNumber dur) {
    if (Layer* l = get<Layer>()) {
        l->startFrame = start;
        l->duration   = dur;
    }
    if (Clip* c = get<Clip>()) {
        c->startFrame = start;
        c->duration   = dur;
    }
}

LayerSnapshot captureLayerState(const entt::registry& registry, entt::entity layer) {
    LayerSnapshot snap;
    snap.entity = layer;
    if (!registry.valid(layer)) return snap;

    captureAll(registry, layer, snap.components);

    // Clip is the source of truth for clip placement; Layer mirrors it.
    if (const Clip* clip = snap.get<Clip>()) {
        auto& lay = std::get<std::optional<Layer>>(snap.components);
        if (!lay) lay.emplace();
        lay->startFrame = clip->startFrame;
        lay->duration   = clip->duration;
    }

    if (const EffectChain* chain = snap.get<EffectChain>()) {
        for (entt::entity node : chain->nodes) {
            snap.effectNodes.push_back(captureEffectNode(registry, node));
        }
    }

    for (const std::string& name : unsnapshottedComponents(registry, layer)) {
        static std::unordered_set<std::string> reported;  // editor thread only
        if (reported.insert(name).second) {
            std::cerr << "[LayerSnapshot] component not covered, copies and undo will lose it: "
                      << name << std::endl;
        }
    }
    return snap;
}

LayerSnapshot::EffectNode captureEffectNode(const entt::registry& registry, entt::entity node) {
    LayerSnapshot::EffectNode n;
    n.entity = node;
    if (registry.valid(node)) {
        captureOne(registry, node, n.effect);
        captureOne(registry, node, n.params);
        captureOne(registry, node, n.animParams);
    }
    return n;
}

bool restoreEffectNode(entt::registry& registry, const LayerSnapshot::EffectNode& node,
                       entt::entity ownerLayer) {
    if (!unparkEntity(registry, node.entity)) return false;
    emplaceEffectNode(registry, node.entity, node, ownerLayer);
    return true;
}

bool restoreLayerState(entt::registry& registry, const LayerSnapshot& snapshot) {
    if (!canUnpark(registry, snapshot.entity)) return false;
    for (const auto& node : snapshot.effectNodes) {
        if (!canUnpark(registry, node.entity)) return false;
    }

    if (!unparkEntity(registry, snapshot.entity)) return false;
    for (const auto& node : snapshot.effectNodes) {
        if (!unparkEntity(registry, node.entity)) {
            parkEntity(registry, snapshot.entity);
            return false;
        }
    }

    emplaceAll(registry, snapshot.entity, snapshot.components);
    for (const auto& node : snapshot.effectNodes) {
        emplaceEffectNode(registry, node.entity, node, snapshot.entity);
    }
    dropStaleReferences(registry, snapshot.entity);
    return true;
}

entt::entity cloneLayerState(entt::registry& registry, const LayerSnapshot& snapshot) {
    const entt::entity dst = registry.create();
    emplaceAll(registry, dst, snapshot.components);

    // Render targets are per layer. A restored layer gets its old one back
    // (they're never released), a clone needs its own.
    if (auto* gen = registry.try_get<GenerativeLayer>(dst)) gen->renderTargetSlot = -1;

    if (snapshot.has<EffectChain>()) {
        std::unordered_map<entt::entity, entt::entity> cloneOf;
        std::vector<entt::entity> nodes;
        for (const auto& node : snapshot.effectNodes) {
            const entt::entity e = registry.create();
            emplaceEffectNode(registry, e, node, dst);
            cloneOf[node.entity] = e;
            nodes.push_back(e);
        }
        // entt::null is the layer-source / final-output end of a link.
        auto remap = [&](entt::entity e) {
            auto it = cloneOf.find(e);
            return it != cloneOf.end() ? it->second : entt::entity{entt::null};
        };
        auto& chain = registry.get<EffectChain>(dst);
        chain.nodes = std::move(nodes);
        for (EffectConnection& c : chain.connections) {
            c.srcNode = remap(c.srcNode);
            c.dstNode = remap(c.dstNode);
        }
        chain.outputNode = remap(chain.outputNode);
    }

    dropStaleReferences(registry, dst);
    return dst;
}

namespace {
void stripComponents(entt::registry& registry, entt::entity e) {
    // Collected first: an on_destroy listener may create a new pool, which
    // would invalidate the pool iterators.
    std::vector<entt::registry::common_type*> pools;
    for (auto&& [id, pool] : registry.storage()) pools.push_back(&pool);
    for (auto* pool : pools) pool->remove(e);
}
} // namespace

void parkEntity(entt::registry& registry, entt::entity e) {
    if (!registry.valid(e)) return;
    stripComponents(registry, e);
    registry.emplace<ParkedEntity>(e);
}

namespace {
std::vector<entt::entity> effectNodesOf(const entt::registry& registry, entt::entity layer) {
    if (!registry.valid(layer)) return {};
    const auto* chain = registry.try_get<EffectChain>(layer);
    return chain ? chain->nodes : std::vector<entt::entity>{};
}
} // namespace

void parkLayerEntities(entt::registry& registry, entt::entity layer) {
    for (entt::entity node : effectNodesOf(registry, layer)) parkEntity(registry, node);
    parkEntity(registry, layer);
}

void destroyLayerEntities(entt::registry& registry, entt::entity layer) {
    for (entt::entity node : effectNodesOf(registry, layer)) {
        if (registry.valid(node)) registry.destroy(node);
    }
    if (registry.valid(layer)) registry.destroy(layer);
}

bool unparkEntity(entt::registry& registry, entt::entity e) {
    if (e == entt::null) return false;
    if (registry.valid(e)) {
        if (!registry.all_of<ParkedEntity>(e)) return false;
        // Not just the tag: something may have written to the id while parked.
        stripComponents(registry, e);
        return true;
    }
    const entt::entity created = registry.create(e);
    if (created == e) return true;
    registry.destroy(created);
    return false;
}

void destroyParkedEntities(entt::registry& registry) {
    std::vector<entt::entity> parked;
    for (entt::entity e : registry.view<ParkedEntity>()) parked.push_back(e);
    for (entt::entity e : parked) registry.destroy(e);
}

std::vector<std::string> unsnapshottedComponents(const entt::registry& registry,
                                                 entt::entity layer) {
    std::vector<std::string> out;
    for (auto&& [id, pool] : registry.storage()) {
        if (!pool.contains(layer)) continue;
        const entt::type_info& info = pool.info();
        if (isRuntimeOnlyLayerComponent(info)) continue;
        if (isSnapshotted(info, LayerComponents{})) continue;
        out.emplace_back(info.name());
    }
    return out;
}

SplitKeyframes splitKeyframesAt(const std::vector<Keyframe>& keys, FrameNumber offset) {
    SplitKeyframes out;
    if (keys.empty()) return out;

    auto rebased = [offset](Keyframe k) {
        k.frame -= offset;
        return k;
    };

    auto next = std::lower_bound(keys.begin(), keys.end(), offset,
        [](const Keyframe& k, FrameNumber f) { return k.frame < f; });

    out.left.assign(keys.begin(), next);
    for (auto it = next; it != keys.end(); ++it) out.right.push_back(rebased(*it));

    if (next != keys.end() && next->frame == offset) {
        out.left.push_back(*next);  // a key on the cut belongs to both halves
        return out;
    }
    if (next == keys.begin()) {
        // Every key is after the cut: the left half holds the first value.
        out.left.push_back(Keyframe{0, next->value, InterpolationType::Linear});
        return out;
    }

    const Keyframe prev = *(next - 1);
    if (next == keys.end()) {
        out.right.push_back(Keyframe{0, prev.value, InterpolationType::Linear});
        return out;
    }
    if (prev.interpolation == InterpolationType::Step) {
        // The left half already holds prev's value to its end.
        out.right.insert(out.right.begin(), Keyframe{0, prev.value, InterpolationType::Step});
        return out;
    }

    // The arriving keyframe decides the shape of the segment. t^2 cut at s is
    // still t^2 on the left, and 1-(1-t)^2 is still itself on the right.
    const InterpolationType shape = next->interpolation;
    const bool easeIn  = shape == InterpolationType::EaseIn;
    const bool easeOut = shape == InterpolationType::EaseOut;
    const bool bezier  = shape == InterpolationType::EaseInOut;
    const float value  = evaluateKeyframes(keys, offset, prev.value);

    if (easeOut || bezier) {
        out.left.push_back(*next);
    } else {
        out.left.push_back(Keyframe{offset, value,
            easeIn ? InterpolationType::EaseIn : InterpolationType::Linear});
    }
    if (easeIn || bezier) {
        out.right.insert(out.right.begin(), rebased(prev));
    } else {
        out.right.insert(out.right.begin(), Keyframe{0, value, InterpolationType::Linear});
    }
    return out;
}

} // namespace entity
