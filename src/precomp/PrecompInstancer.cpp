#include "entity/precomp/PrecompInstancer.hpp"

#include "entity/director/PreviewDoubles.hpp"
#include "entity/components/ClipDecodeState.hpp"
#include "entity/components/SolidLayerState.hpp"
#include "entity/components/TextLayerState.hpp"
#include "entity/media/Decoder.hpp"
#include "entity/components/Precomp.hpp"
#include "entity/components/TimelineTrack.hpp"
#include "entity/precomp/PrecompLibrary.hpp"
#include "entity/timeline/LayerSnapshot.hpp"
#include "entity/timeline/Timeline.hpp"

#include <algorithm>
#include <unordered_map>
#include <vector>

namespace entity {

namespace {

template <typename T>
void copyComponent(entt::registry& registry, entt::entity from, entt::entity to) {
    if (const T* src = registry.try_get<T>(from)) {
        T value = *src;  // the pool may move
        registry.emplace_or_replace<T>(to, std::move(value));
    } else {
        registry.remove<T>(to);
    }
}

// The copy keeps its own nodes: ids of the original belong to the original.
void copyEffects(entt::registry& registry, entt::entity from, entt::entity to) {
    const auto* src = registry.try_get<EffectChain>(from);
    auto* dst = registry.try_get<EffectChain>(to);
    const std::size_t wanted = src ? src->nodes.size() : 0;

    std::vector<entt::entity> nodes = dst ? dst->nodes : std::vector<entt::entity>{};
    while (nodes.size() > wanted) {
        if (registry.valid(nodes.back())) registry.destroy(nodes.back());
        nodes.pop_back();
    }
    while (nodes.size() < wanted) nodes.push_back(registry.create());
    if (!src) {
        registry.remove<EffectChain>(to);
        return;
    }

    EffectChain chain = *src;
    std::unordered_map<entt::entity, entt::entity> copyOf;
    for (std::size_t i = 0; i < wanted; ++i) {
        const entt::entity node = chain.nodes[i];
        copyOf[node] = nodes[i];
        copyComponent<Effect>(registry, node, nodes[i]);
        copyComponent<EffectParameters>(registry, node, nodes[i]);
        copyComponent<EffectAnimatedParameters>(registry, node, nodes[i]);
        if (auto* fx = registry.try_get<Effect>(nodes[i])) fx->ownerLayer = to;
    }
    const auto remap = [&](entt::entity e) {
        const auto it = copyOf.find(e);
        return it != copyOf.end() ? it->second : entt::entity{entt::null};
    };
    for (EffectConnection& c : chain.connections) {
        c.srcNode = remap(c.srcNode);
        c.dstNode = remap(c.dstNode);
    }
    chain.outputNode = remap(chain.outputNode);
    chain.nodes      = std::move(nodes);
    registry.emplace_or_replace<EffectChain>(to, std::move(chain));
}

void copyClip(const Clip& from, Clip& to) {
    Clip c     = from.authoredCopy();
    // These describe the file the copy has opened.
    c.loaded   = to.loaded;
    c.decoding = to.decoding;
    if (to.loaded) {
        c.mediaType        = to.mediaType;
        c.width            = to.width;
        c.height           = to.height;
        c.hasAlpha         = to.hasAlpha;
        c.totalMediaFrames = to.totalMediaFrames;
    }
    to = std::move(c);
}

void copyGenerative(entt::registry& registry, entt::entity from, entt::entity to) {
    copyComponent<Layer>(registry, from, to);
    copyComponent<SolidLayerState>(registry, from, to);

    GenerativeLayer gen = registry.get<GenerativeLayer>(from);
    const GenerativeLayer* old = registry.try_get<GenerativeLayer>(to);
    gen.targetScreen     = entt::null;
    gen.renderTargetSlot = old ? old->renderTargetSlot : -1;
    const bool resized = !old || old->renderWidth != gen.renderWidth ||
                         old->renderHeight != gen.renderHeight;
    registry.emplace_or_replace<GenerativeLayer>(to, gen);

    if (const auto* src = registry.try_get<TextLayerState>(from)) {
        TextLayerState wanted = *src;
        // The copy has its own texture, and is only drawn again when it differs.
        const auto* has = registry.try_get<TextLayerState>(to);
        const TextLayerState now = has ? *has : TextLayerState{};
        wanted.textureSlot       = now.textureSlot;
        wanted.textureGeneration = now.textureGeneration;
        wanted.bakedWidth        = now.bakedWidth;
        wanted.bakedHeight       = now.bakedHeight;
        wanted.dirty = !has || now.dirty || resized || now.text != wanted.text ||
                       now.fontFamily != wanted.fontFamily || now.fontSize != wanted.fontSize ||
                       now.color != wanted.color || now.alignment != wanted.alignment ||
                       now.bold != wanted.bold || now.italic != wanted.italic;
        // Assigned, not replaced: TextSystem frees the texture when it is destroyed.
        registry.get_or_emplace<TextLayerState>(to) = std::move(wanted);
    }
}

} // namespace

bool canBeInPrecomp(const entt::registry& registry, entt::entity layer) {
    return registry.any_of<Clip, TextLayerState, SolidLayerState>(layer);
}

void adoptPrecompMember(entt::registry& registry, entt::entity layer,
                        const std::string& definitionId) {
    registry.emplace_or_replace<PrecompMember>(layer, definitionId);
    registry.remove<VideoTexture, FrameBuffer, AudioSource, ClipDecodeState, RemotePatch,
                    ContentRouting, ContentRoutingRef>(layer);
    // The old link too, or a copy pasted back out would play on that screen.
    if (auto* clip = registry.try_get<Clip>(layer)) clip->targetScreen = entt::null;
    if (auto* gen = registry.try_get<GenerativeLayer>(layer)) gen->targetScreen = entt::null;
}

PrecompInstancer::PrecompInstancer(entt::registry& registry, PrecompLibrary& library,
                                   ProvisionFn provision)
    : m_registry(registry), m_library(library), m_provision(std::move(provision)) {}

void PrecompInstancer::update(const std::string& openDefinition) {
    // Copies whose instance was deleted, or is waiting in the undo history.
    std::vector<entt::entity> orphans;
    for (auto [e, shadow] : m_registry.view<PrecompShadow>(entt::exclude<PreviewDouble>).each()) {
        if (!m_registry.valid(shadow.instance) ||
            !m_registry.all_of<PrecompInstance>(shadow.instance)) {
            orphans.push_back(e);
        }
    }
    for (entt::entity e : orphans) destroyLayerEntities(m_registry, e);

    std::vector<entt::entity> instances;
    for (entt::entity e : m_registry.view<PrecompInstance>()) instances.push_back(e);
    for (entt::entity e : instances) {
        auto& pre = m_registry.get<PrecompInstance>(e);
        const PrecompDefinition* def = m_library.findDefinition(pre.definitionId);
        if (!def) {
            // Stays on the timeline, empty (the file may come from elsewhere).
            pre.definitionDuration = 0;
            pre.materializedVersion = 0;
            continue;
        }
        if (pre.materializedVersion == def->version && def->id != openDefinition) continue;
        sync(e, *def);
    }
}

void PrecompInstancer::sync(entt::entity instance, const PrecompDefinition& def) {
    {
        auto& pre = m_registry.get<PrecompInstance>(instance);
        pre.materializedVersion = def.version;
        pre.definitionDuration  = def.durationFrames;
        pre.definitionFrameRate = def.frameRate;
        if (auto* gen = m_registry.try_get<GenerativeLayer>(instance)) {
            gen->renderWidth  = def.canvasWidth;
            gen->renderHeight = def.canvasHeight;
        }
    }

    std::unordered_map<entt::entity, entt::entity> shadowOf;  // by original
    for (auto [e, shadow] : m_registry.view<PrecompShadow>(entt::exclude<PreviewDouble>).each()) {
        if (shadow.instance == instance) shadowOf[shadow.masterEntity] = e;
    }

    for (entt::entity track : def.timeline->getTracks()) {
        const auto* comp = m_registry.try_get<TimelineTrack>(track);
        if (!comp) continue;
        const std::vector<entt::entity> layers = comp->layers;
        for (entt::entity master : layers) {
            if (!canBeInPrecomp(m_registry, master)) continue;
            const bool isClip = m_registry.all_of<Clip>(master);

            entt::entity e = entt::null;
            if (const auto it = shadowOf.find(master); it != shadowOf.end()) {
                e = it->second;
                shadowOf.erase(it);
                if (isClip &&
                    m_registry.get<Clip>(e).filepath != m_registry.get<Clip>(master).filepath) {
                    destroyLayerEntities(m_registry, e);
                    e = entt::null;
                }
            }
            const bool isNew = e == entt::null;
            if (isNew) {
                e = m_registry.create();
                m_registry.emplace<PrecompShadow>(e, instance, master);
            }

            if (isClip) {
                if (isNew) m_registry.emplace<Clip>(e);
                copyClip(m_registry.get<Clip>(master), m_registry.get<Clip>(e));
                m_registry.get<Clip>(e).targetScreen = entt::null;
            } else {
                copyGenerative(m_registry, master, e);
            }
            // Only what authoring changes. TimelineTrack, routing and remote
            // control are the main timeline's business.
            copyComponent<Transform>(m_registry, master, e);
            copyComponent<MediaLayer>(m_registry, master, e);
            copyComponent<AnimatedProperties>(m_registry, master, e);
            copyEffects(m_registry, master, e);

            if (isNew && isClip && m_provision) {
                const std::string filepath = m_registry.get<Clip>(e).filepath;
                if (!filepath.empty()) m_provision(e, filepath);
            }
        }
    }
    for (const auto& [master, e] : shadowOf) destroyLayerEntities(m_registry, e);
}

} // namespace entity
