// SPDX-License-Identifier: GPL-3.0-or-later WITH Plugin-Linking-Exception
#include "entity/command/StageEdit.hpp"

#include "entity/components/Clip.hpp"
#include "entity/components/ContentRoutingAssetOps.hpp"
#include "entity/components/GenerativeLayer.hpp"
#include "entity/components/ParkedEntity.hpp"
#include "entity/profile/Tracy.hpp"
#include "entity/timeline/LayerSnapshot.hpp"

#include <vector>

namespace entity {

namespace {

template <class... C>
void captureAll(const entt::registry& registry, StageEdit::State& state) {
    const auto one = [&]<class T>(std::type_identity<T>) {
        for (const entt::entity e : registry.view<const T>()) {
            state.objects.try_emplace(e, EntityEdit::capture(registry, e));
        }
    };
    (one(std::type_identity<C>{}), ...);
}

bool isParked(const entt::registry& registry, entt::entity e) {
    return registry.valid(e) && registry.all_of<ParkedEntity>(e);
}

void putBack(entt::registry& registry, entt::entity e, const EntityEdit::State& state) {
    std::apply([&](const auto&... c) {
        ((c ? void(registry.emplace_or_replace<std::decay_t<decltype(*c)>>(e, *c)) : void()), ...);
    }, state);
    // The renderer's, from before the delete. An output comes back dark: Ctrl+Z
    // must not light a projector.
    if (auto* screen = registry.try_get<Screen>(e)) {
        screen->renderTargetSlot  = UINT32_MAX;
        screen->renderTargetValid = false;
    }
    if (auto* output = registry.try_get<OutputDisplay>(e)) {
        output->enabled          = false;
        output->outputWindowSlot = UINT32_MAX;
    }
}

}  // namespace

StageEdit::State StageEdit::capture(const entt::registry& registry) {
    ZoneScopedN("StageEdit::capture");
    State state;
    captureAll<Screen, Prop, Projector, OutputDisplay, OutputSurface, ContentRoutingAsset>(
        registry, state);
    for (auto [e, ref] : registry.view<const ContentRoutingRef>().each()) {
        state.routings.emplace(e, ref.asset);
    }
    return state;
}

void StageEdit::add(const State& before, const State& after) {
    for (const auto& [e, was] : before.objects) {
        const auto now = after.objects.find(e);
        auto it = m_objects.find(e);
        if (now == after.objects.end()) {
            if (it == m_objects.end()) it = m_objects.emplace(e, Change{was, {}, {}}).first;
            it->second.after.reset();
            continue;
        }
        EntityEdit fields;
        fields.add(was, now->second);
        if (fields.empty()) continue;
        if (it == m_objects.end()) it = m_objects.emplace(e, Change{was, {}, {}}).first;
        it->second.after = now->second;
        it->second.fields.add(was, now->second);
    }
    for (const auto& [e, now] : after.objects) {
        if (!before.objects.contains(e)) m_objects[e].after = now;
    }
    for (const auto& [e, now] : after.routings) {
        const auto was = before.routings.find(e);
        if (was == before.routings.end() || was->second == now) continue;
        m_routings.try_emplace(e, Routing{was->second, now}).first->second.after = now;
    }
}

bool StageEdit::empty() const {
    for (const auto& [e, c] : m_objects) {
        if (c.before.has_value() != c.after.has_value()) return false;
        if (c.before && !c.fields.empty()) return false;
    }
    for (const auto& [e, r] : m_routings) {
        if (r.before != r.after) return false;
    }
    return true;
}

bool StageEdit::apply(entt::registry& registry, EntityEdit::Side side) const {
    const bool back = side == EntityEdit::Side::Before;
    const auto there = [&](const Change& c) -> const auto& { return back ? c.before : c.after; };
    const auto other = [&](const Change& c) -> const auto& { return back ? c.after : c.before; };

    // Objects first: the routings below point at them.
    std::vector<entt::entity> returned;
    for (const auto& [e, c] : m_objects) {
        if (!there(c) || other(c)) continue;
        if (!unparkEntity(registry, e)) {
            for (const entt::entity r : returned) parkEntity(registry, r);
            return false;
        }
        returned.push_back(e);
    }
    for (const entt::entity e : returned) putBack(registry, e, *there(m_objects.at(e)));
    // A screen has one automatic routing. It may have got a new one since.
    for (const entt::entity e : returned) {
        const auto* asset = registry.try_get<ContentRoutingAsset>(e);
        if (!asset || asset->autoBoundScreen == entt::null) continue;
        std::vector<entt::entity> extra;
        for (auto [a, candidate] : registry.view<ContentRoutingAsset>().each()) {
            if (a != e && candidate.autoBoundScreen == asset->autoBoundScreen) extra.push_back(a);
        }
        for (const entt::entity a : extra) {
            for (auto [layer, ref] : registry.view<ContentRoutingRef>().each()) {
                if (ref.asset == a) ref.asset = e;
            }
            deleteStageObject(registry, a);
        }
    }

    for (const auto& [e, c] : m_objects) {
        if (c.before && c.after && registry.valid(e) && !isParked(registry, e)) {
            c.fields.apply(registry, e, side);
        }
    }
    for (const auto& [e, c] : m_objects) {
        if (!there(c) && other(c)) deleteStageObject(registry, e);
    }
    for (const auto& [e, r] : m_routings) {
        // Only layers that are still as this left them. "All screens" may also be
        // no component at all.
        if (!registry.valid(e) || !registry.all_of<Layer>(e)) continue;
        const auto* ref = registry.try_get<ContentRoutingRef>(e);
        const entt::entity now = ref ? ref->asset : entt::entity{entt::null};
        if (now != (back ? r.after : r.before)) continue;
        registry.get_or_emplace<ContentRoutingRef>(e).asset = back ? r.before : r.after;
        const auto* asset  = routing::tryGetAsset(registry, e);
        const auto  screen = asset && asset->kind == RouteMode::Direct && asset->targets.size() == 1
                                 ? asset->targets.front().screen : entt::entity{entt::null};
        if (auto* clip = registry.try_get<Clip>(e)) clip->targetScreen = screen;
        if (auto* gen = registry.try_get<GenerativeLayer>(e)) gen->targetScreen = screen;
        dropStaleReferences(registry, e);
    }
    return true;
}

bool StageEdit::targetGone(const entt::registry& registry) const {
    for (const auto& [e, c] : m_objects) {
        if (registry.valid(e)) return false;
    }
    for (const auto& [e, r] : m_routings) {
        if (registry.valid(e)) return false;
    }
    return true;
}

void deleteStageObject(entt::registry& registry, entt::entity e) {
    if (!registry.valid(e) || isParked(registry, e)) return;
    std::vector<entt::entity> routings;
    if (registry.all_of<ContentRoutingAsset>(e)) routings.push_back(e);
    if (registry.all_of<Screen>(e)) {
        for (auto [a, asset] : registry.view<ContentRoutingAsset>().each()) {
            if (asset.autoBoundScreen == e) routings.push_back(a);
        }
    }
    for (const entt::entity a : routings) {
        for (auto [layer, ref] : registry.view<ContentRoutingRef>().each()) {
            if (ref.asset != a) continue;
            ref.asset = entt::null;
            // Without its old link too. Undo derives it from the routing.
            if (auto* clip = registry.try_get<Clip>(layer)) clip->targetScreen = entt::null;
            if (auto* gen = registry.try_get<GenerativeLayer>(layer)) gen->targetScreen = entt::null;
        }
        if (a != e) parkEntity(registry, a);
    }
    parkEntity(registry, e);
}

}  // namespace entity
