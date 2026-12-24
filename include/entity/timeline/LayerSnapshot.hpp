#pragma once

#include "entity/components/AnimatedProperties.hpp"
#include "entity/components/AudioSource.hpp"
#include "entity/components/Clip.hpp"
#include "entity/components/ContentRouting.hpp"
#include "entity/components/ContentRoutingRef.hpp"
#include "entity/components/Effect.hpp"
#include "entity/components/EffectAnimatedParameters.hpp"
#include "entity/components/EffectChain.hpp"
#include "entity/components/EffectParameters.hpp"
#include "entity/components/FrameBuffer.hpp"
#include "entity/components/GenerativeLayer.hpp"
#include "entity/components/Layer.hpp"
#include "entity/components/LayerTrackUiState.hpp"
#include "entity/components/MediaLayer.hpp"
#include "entity/components/MunchersGameState.hpp"
#include "entity/components/ObjectAnimationLayer.hpp"
#include "entity/components/Precomp.hpp"
#include "entity/components/RemotePatch.hpp"
#include "entity/components/ScaleLock.hpp"
#include "entity/components/SignalLayer.hpp"
#include "entity/components/SolidLayerState.hpp"
#include "entity/components/TextLayerState.hpp"
#include "entity/components/Transform.hpp"
#include "entity/components/VideoTexture.hpp"
#include "entity/core/Types.hpp"

#include <entt/entt.hpp>
#include <optional>
#include <string>
#include <tuple>
#include <vector>

namespace entity {

// ============================================================================
// LayerSnapshot - a by-value copy of everything the user authored on a layer.
//
// Split, duplicate, copy/paste, ripple delete and delete-undo all go through
// this one type. They used to have a hand-written copy list each, and each list
// had forgotten different components.
//
// Adding a component that can sit on a layer entity? Add it to LayerComponents
// below, or to isRuntimeOnlyLayerComponent() in LayerSnapshot.cpp if it is
// rebuilt at runtime. captureLayerState() logs any component that is in
// neither, and LayerSnapshotTests fails on it.
// ============================================================================

template <typename... Ts>
struct LayerComponentList {
    using Optionals = std::tuple<std::optional<Ts>...>;
};

using LayerComponents = LayerComponentList<
    Layer, Clip, Transform, MediaLayer, AnimatedProperties,
    ContentRoutingRef, ContentRouting,
    GenerativeLayer, TextLayerState, SolidLayerState, MunchersGameState,
    ObjectAnimationLayer, SignalLayer, PrecompInstance, PrecompMember,
    RemotePatch, ScaleLock, AudioSource, LayerTrackUiState,
    VideoTexture, FrameBuffer, EffectChain>;

struct LayerSnapshot {
    entt::entity entity{entt::null};       // the layer this was captured from
    entt::entity trackEntity{entt::null};  // set by Timeline::captureLayer
    int          layerIndex{-1};           // position in the track's layer list

    LayerComponents::Optionals components;

    // One entry per EffectChain node, in chain order.
    struct EffectNode {
        entt::entity                            entity{entt::null};
        std::optional<Effect>                   effect;
        std::optional<EffectParameters>         params;
        std::optional<EffectAnimatedParameters> animParams;
    };
    std::vector<EffectNode> effectNodes;

    bool valid() const { return trackEntity != entt::null; }

    template <typename T> bool has() const {
        return std::get<std::optional<T>>(components).has_value();
    }
    template <typename T> const T* get() const {
        const auto& c = std::get<std::optional<T>>(components);
        return c ? &*c : nullptr;
    }
    template <typename T> T* get() {
        auto& c = std::get<std::optional<T>>(components);
        return c ? &*c : nullptr;
    }

    FrameNumber startFrame() const {
        const Layer* l = get<Layer>();
        return l ? l->startFrame : 0;
    }
    FrameNumber duration() const {
        const Layer* l = get<Layer>();
        return l ? l->duration : 0;
    }
    /** Set placement on both Layer and, for clip layers, Clip. */
    void setPlacement(FrameNumber start, FrameNumber duration);
};

/** Copy a layer's components and effect nodes. Track fields are left unset. */
LayerSnapshot captureLayerState(const entt::registry& registry, entt::entity layer);

/**
 * Put the snapshot back on the entities it came from: same layer id, same
 * effect ids. The ids must be parked (or, failing that, free to re-create);
 * returns false without touching anything if another live entity holds one.
 */
bool restoreLayerState(entt::registry& registry, const LayerSnapshot& snapshot);

/**
 * Build an independent copy on new entities. Effect nodes are cloned and the
 * chain's links remapped to the clones. The RemotePatch id is copied as is; the
 * caller has to make it unique.
 */
entt::entity cloneLayerState(entt::registry& registry, const LayerSnapshot& snapshot);

/** The same pair for a single effect node. */
LayerSnapshot::EffectNode captureEffectNode(const entt::registry& registry, entt::entity node);
bool restoreEffectNode(entt::registry& registry, const LayerSnapshot::EffectNode& node,
                       entt::entity ownerLayer);

/** Strip every component and reserve the id. See ParkedEntity.hpp. */
void parkEntity(entt::registry& registry, entt::entity e);

/** Park a layer together with its effect nodes. */
void parkLayerEntities(entt::registry& registry, entt::entity layer);

/** Destroy a layer together with its effect nodes. No undo afterwards. */
void destroyLayerEntities(entt::registry& registry, entt::entity layer);

/**
 * Make `e` usable again as an empty entity. True on success; false if the id
 * now belongs to something live.
 */
bool unparkEntity(entt::registry& registry, entt::entity e);

/** Release every parked id. Call only after the undo history was cleared. */
void destroyParkedEntities(entt::registry& registry);

/** Type names of components on `layer` that a snapshot would lose. */
std::vector<std::string> unsnapshottedComponents(const entt::registry& registry,
                                                 entt::entity layer);

// ============================================================================
// Splitting keyframes
// ============================================================================

struct SplitKeyframes {
    std::vector<Keyframe> left;
    std::vector<Keyframe> right;  // re-based so the split point is frame 0
};

/**
 * Divide a keyframe list at clip-local frame `offset` (> 0) so that the two
 * halves together play the same values as the original at every frame.
 *
 * Where the curve allows it, both halves get a keyframe at the cut. An eased
 * segment can't always be cut that way (half an ease isn't an ease), so there
 * the half keeps the segment's outer keyframe instead, past its own edge.
 */
SplitKeyframes splitKeyframesAt(const std::vector<Keyframe>& keys, FrameNumber offset);

/** Clear a layer's references to screens, props and routings that no longer exist. */
void dropStaleReferences(entt::registry& registry, entt::entity layer);

} // namespace entity
