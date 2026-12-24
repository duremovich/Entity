#pragma once
// SPDX-License-Identifier: GPL-3.0-or-later WITH Plugin-Linking-Exception

#include "entity/command/EntityEdit.hpp"

#include <entt/entt.hpp>

#include <map>
#include <optional>

namespace entity {

/**
 * What a stage or routing window changed: fields of its objects, and objects
 * that came or went (#141). The windows write to the registry directly;
 * WindowManager compares it before and after each of them.
 */
class StageEdit {
public:
    struct State {
        std::map<entt::entity, EntityEdit::State> objects;  // screens, outputs, routings, ...
        std::map<entt::entity, entt::entity>      routings; // layer -> its routing
    };

    static State capture(const entt::registry& registry);

    /** Add what changed between two captures. The first `before` stays. */
    void add(const State& before, const State& after);
    bool empty() const;

    /** False, with nothing changed, if a deleted object can't come back. */
    bool apply(entt::registry& registry, EntityEdit::Side side) const;

    /** True if there is nothing left that this could change. */
    bool targetGone(const entt::registry& registry) const;

private:
    struct Change {
        std::optional<EntityEdit::State> before;  // empty: wasn't there
        std::optional<EntityEdit::State> after;   // empty: deleted
        EntityEdit fields;                        // for objects there on both sides
    };
    struct Routing {
        entt::entity before{entt::null};
        entt::entity after{entt::null};
    };
    std::map<entt::entity, Change>  m_objects;
    std::map<entt::entity, Routing> m_routings;
};

/**
 * Delete a stage object, keeping its id for undo (ADR-0030). A screen takes its
 * own routing along, and layers that used a deleted routing go back to all screens.
 * Other references (an output's source, a projector's targets) stay: they find
 * nothing until undo brings the object back.
 */
void deleteStageObject(entt::registry& registry, entt::entity e);

}  // namespace entity
