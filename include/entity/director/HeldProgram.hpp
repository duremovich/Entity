#pragma once

#include "entity/components/Clip.hpp"

#include <entt/entt.hpp>

#include <functional>
#include <string>
#include <unordered_set>
#include <vector>

namespace entity {

/**
 * The show as it was when the operator pressed Hold (ADR-0031): a copy of everything
 * that plays, in a registry of its own, under the same entity ids. Decode workers,
 * cached frames and render targets go by id, so a clip that didn't change plays
 * through a hold and a take as if nothing had happened.
 *
 * The systems that play the show run on this registry while it exists; the editor and
 * the commands stay on the document. Screens, projectors, outputs and routings are not
 * copied: they are never held.
 *
 * Editor thread only.
 */
class HeldProgram {
public:
    using ColorSpaceOf = std::function<std::string(const Clip&)>;

    HeldProgram(entt::registry& document, const ColorSpaceOf& colorSpaceOf);

    entt::registry& registry() { return m_registry; }

    bool plays(entt::entity e) const {
        return m_registry.valid(e) && m_registry.all_of<Clip>(e);
    }
    bool playsFile(const std::string& path) const;
    bool usesSlot(uint32_t videoTextureSlot) const;

    /** Text textures it shows. The document must not draw into them. */
    const std::unordered_set<int>& textSlots() const { return m_textSlots; }

    /** A texture slot that was asked for before the hold and came after it. */
    void giveSlot(entt::entity e, uint32_t slot, uint32_t generation);

    /** Components of what is held that are neither copied nor known to be left out. */
    std::vector<std::string> forgottenComponents(const entt::registry& document) const;

    /** Take: what happened on the way (breaks, the game) goes back to the document. */
    void handBack(entt::registry& document) const;

    /** Clips that play another file in the document, or none. */
    std::vector<entt::entity> clipsWithOtherMedia(const entt::registry& document) const;

    /** Text textures made during the hold, which the document knows nothing of. */
    std::vector<int> ownTextSlots() const;

private:
    entt::registry          m_registry;
    std::unordered_set<int> m_textSlots;
};

} // namespace entity
