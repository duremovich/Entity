#include "entity/director/HeldProgram.hpp"

#include "entity/components/AnimatedProperties.hpp"
#include "entity/components/AudioSource.hpp"
#include "entity/components/ClipDecodeState.hpp"
#include "entity/components/ClipPlaybackPhase.hpp"
#include "entity/components/ContentRouting.hpp"
#include "entity/components/ContentRoutingRef.hpp"
#include "entity/components/Effect.hpp"
#include "entity/components/EffectAnimatedParameters.hpp"
#include "entity/components/EffectChain.hpp"
#include "entity/components/EffectChainRenderTargets.hpp"
#include "entity/components/EffectParameters.hpp"
#include "entity/components/FrameBuffer.hpp"
#include "entity/components/GenerativeLayer.hpp"
#include "entity/components/HeldMedia.hpp"
#include "entity/components/Layer.hpp"
#include "entity/components/LayerTrackUiState.hpp"
#include "entity/components/MediaLayer.hpp"
#include "entity/components/MunchersGameState.hpp"
#include "entity/components/ObjectAnimationLayer.hpp"
#include "entity/components/ObjectAnimationOutput.hpp"
#include "entity/components/Precomp.hpp"
#include "entity/components/ParkedEntity.hpp"
#include "entity/components/RemotePatch.hpp"
#include "entity/components/ScaleLock.hpp"
#include "entity/components/SignalLayer.hpp"
#include "entity/components/SolidLayerState.hpp"
#include "entity/components/TextLayerState.hpp"
#include "entity/components/Transform.hpp"
#include "entity/components/VideoTexture.hpp"
#include "entity/media/Decoder.hpp"

#include <algorithm>
#include <iostream>

namespace entity {

namespace {

// A pool in the order it has: layers with the same z are drawn in that order.
template <typename C, typename Fn>
void inPoolOrder(const entt::registry& from, const entt::registry& to, Fn&& fn) {
    const auto* pool = from.storage<C>();
    if (!pool) return;
    const entt::sparse_set& entities = *pool;
    for (std::size_t i = 0; i < entities.size(); ++i) {
        const entt::entity e = entities.data()[i];
        if (entities.contains(e) && to.valid(e)) fn(e);
    }
}

// A component that playback reads belongs in this list.
using Copied = entt::type_list<
    Layer, FrameBuffer, VideoTexture, AudioSource, ClipPlaybackPhase, Transform, MediaLayer,
    AnimatedProperties, RemotePatch, ContentRoutingRef, EffectChain, Effect, EffectParameters,
    EffectAnimatedParameters, EffectChainRenderTargets, GenerativeLayer, MunchersGameState,
    TextLayerState, SolidLayerState, PrecompInstance, PrecompShadow, ObjectAnimationLayer,
    ObjectAnimationOutput, SignalLayer>;

// Clip is copied by hand, its open decoder is in HeldMedia, the rest is for the editor
// (ContentRouting: the loader's copy, playback reads the asset).
using LeftOut = entt::type_list<Clip, ClipDecodeState, ContentRouting, LayerTrackUiState,
                                ScaleLock, ParkedEntity>;

template <typename... C>
bool isOneOf(const entt::type_info& type, entt::type_list<C...>) {
    return ((type == entt::type_id<C>()) || ...);
}

template <typename... C>
void copyPools(const entt::registry& from, entt::registry& to, entt::type_list<C...>) {
    (inPoolOrder<C>(from, to, [&](entt::entity e) {
        if constexpr (std::is_empty_v<C>) {
            to.emplace<C>(e);
        } else {
            to.emplace<C>(e, from.get<C>(e));
        }
    }), ...);
}

// Not part of the show: the originals inside a precomp, and the precomp editor's preview.
bool isEditorOnly(const entt::registry& doc, entt::entity e) {
    if (doc.any_of<PrecompMember, PrecompPreview>(e)) return true;
    const auto* shadow = doc.try_get<PrecompShadow>(e);
    return shadow && doc.valid(shadow->instance) &&
           doc.all_of<PrecompPreview>(shadow->instance);
}

} // namespace

HeldProgram::HeldProgram(entt::registry& document, const ColorSpaceOf& colorSpaceOf) {
    const auto add = [&](entt::entity e) {
        if (m_registry.valid(e) || isEditorOnly(document, e)) return;
        if (m_registry.create(e) != e) {
            std::cerr << "[HeldProgram] entity " << static_cast<uint32_t>(e)
                      << " can't keep its id - left out" << std::endl;
        }
    };
    for (entt::entity e : document.view<Layer>()) add(e);
    for (entt::entity e : document.view<Clip>()) add(e);
    for (entt::entity e : document.view<Effect>()) add(e);

    copyPools(document, m_registry, Copied{});
    for (const std::string& name : forgottenComponents(document)) {
        std::cerr << "[HeldProgram] component not covered, a hold ignores it: " << name
                  << std::endl;
    }

    inPoolOrder<Clip>(document, m_registry, [&](entt::entity e) {
        const Clip& clip = document.get<Clip>(e);
        Clip held   = clip.authoredCopy();
        held.loaded = clip.loaded;
        HeldMedia media{clip.filepath, clip.mediaType,
                        colorSpaceOf ? colorSpaceOf(clip) : std::string{}, nullptr};
        if (const auto* state = document.try_get<ClipDecodeState>(e); state && state->decoder) {
            media.path  = state->decoder->getFilePath();
            media.type  = state->decoder->getMediaType();
            media.locks = state->locks;
        }
        m_registry.emplace<Clip>(e, std::move(held));
        m_registry.emplace<HeldMedia>(e, std::move(media));
    });
    for (auto [e, texture] : m_registry.view<VideoTexture>().each()) {
        texture.currentFrame = nullptr;
        texture.needsUpload  = false;
    }

    for (auto [e, text] : m_registry.view<TextLayerState>().each()) {
        if (text.textureSlot >= 0) m_textSlots.insert(text.textureSlot);
    }
}

bool HeldProgram::playsFile(const std::string& path) const {
    for (auto [e, media] : m_registry.view<HeldMedia>().each()) {
        if (media.path == path) return true;
    }
    return false;
}

bool HeldProgram::usesSlot(uint32_t videoTextureSlot) const {
    for (auto [e, texture] : m_registry.view<VideoTexture>().each()) {
        if (texture.descriptorSlot == videoTextureSlot) return true;
    }
    return false;
}

void HeldProgram::giveSlot(entt::entity e, uint32_t slot, uint32_t generation) {
    auto* texture = m_registry.valid(e) ? m_registry.try_get<VideoTexture>(e) : nullptr;
    if (!texture || texture->isAllocated()) return;
    texture->descriptorSlot = slot;
    texture->generation     = generation;
}

std::vector<std::string> HeldProgram::forgottenComponents(const entt::registry& document) const {
    std::vector<std::string> out;
    for (auto&& [id, pool] : document.storage()) {
        const entt::type_info& type = pool.info();
        if (type == entt::type_id<entt::entity>()) continue;
        if (isOneOf(type, Copied{}) || isOneOf(type, LeftOut{})) continue;
        if (std::any_of(pool.begin(), pool.end(),
                        [&](entt::entity e) { return m_registry.valid(e); })) {
            out.emplace_back(type.name());
        }
    }
    return out;
}

void HeldProgram::handBack(entt::registry& document) const {
    for (auto [e, phase] : m_registry.view<ClipPlaybackPhase>().each()) {
        if (document.valid(e) && document.all_of<Clip>(e)) {
            document.emplace_or_replace<ClipPlaybackPhase>(e, phase);
        }
    }
    // Not held on either side: a break that was passed since then ended these.
    for (auto [e, phase] : document.view<ClipPlaybackPhase>().each()) {
        if (!m_registry.valid(e) || !m_registry.all_of<ClipPlaybackPhase>(e)) phase = {};
    }
    for (auto [e, layer] : m_registry.view<ObjectAnimationLayer>().each()) {
        if (!document.valid(e)) continue;
        if (auto* now = document.try_get<ObjectAnimationLayer>(e)) now->frozen = layer.frozen;
    }
    for (auto [e, game] : m_registry.view<MunchersGameState>().each()) {
        if (!document.valid(e)) continue;
        if (auto* now = document.try_get<MunchersGameState>(e)) *now = game;
    }
}

std::vector<entt::entity> HeldProgram::clipsWithOtherMedia(const entt::registry& document) const {
    std::vector<entt::entity> out;
    for (auto [e, media] : m_registry.view<HeldMedia>().each()) {
        const auto* state = document.valid(e) ? document.try_get<ClipDecodeState>(e) : nullptr;
        if (!state || !state->decoder || state->decoder->getFilePath() != media.path) {
            out.push_back(e);
        }
    }
    return out;
}

std::vector<int> HeldProgram::ownTextSlots() const {
    std::vector<int> out;
    for (auto [e, text] : m_registry.view<TextLayerState>().each()) {
        if (text.textureSlot >= 0 && !m_textSlots.contains(text.textureSlot)) {
            out.push_back(text.textureSlot);
        }
    }
    return out;
}

} // namespace entity
