#pragma once

#include <entt/entt.hpp>

#include <functional>
#include <string>

namespace entity {

class PrecompLibrary;

/** Turn a layer that sits in a precomp's timeline into authoring data: no decoder,
 *  texture, sound or remote control. What plays are the copies in each instance. */
void adoptPrecompMember(entt::registry& registry, entt::entity layer,
                        const std::string& definitionId);

/** Clips, text and solids (ADR-0029 Decision 7). */
bool canBeInPrecomp(const entt::registry& registry, entt::entity layer);

/**
 * Keeps every precomp instance on the main timeline filled with copies of its
 * precomp's layers (PrecompShadow, ADR-0029 Decisions 1 and 9). Editor thread,
 * once per tick, after commands ran and before the snapshot is baked.
 *
 * An edit in the precomp is written into the existing copies, so that decoders
 * and textures stay. A copy is replaced only when its media file changed.
 */
class PrecompInstancer {
public:
    /** Gives a new copy its decoder and texture; Engine::onClipCreated. */
    using ProvisionFn = std::function<void(entt::entity, const std::string& filepath)>;

    PrecompInstancer(entt::registry& registry, PrecompLibrary& library, ProvisionFn provision);

    /** `openDefinition`: its layers are being edited right now, so follow every tick. */
    void update(const std::string& openDefinition = {});

private:
    void sync(entt::entity instance, const struct PrecompDefinition& definition);

    entt::registry& m_registry;
    PrecompLibrary& m_library;
    ProvisionFn     m_provision;
};

} // namespace entity
