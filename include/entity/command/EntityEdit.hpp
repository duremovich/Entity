#pragma once
// SPDX-License-Identifier: GPL-3.0-or-later WITH Plugin-Linking-Exception

#include "entity/components/AnimatedProperties.hpp"
#include "entity/components/Clip.hpp"
#include "entity/components/ContentRoutingAsset.hpp"
#include "entity/components/ContentRoutingRef.hpp"
#include "entity/components/GenerativeLayer.hpp"
#include "entity/components/Layer.hpp"
#include "entity/components/MediaLayer.hpp"
#include "entity/components/ObjectAnimationLayer.hpp"
#include "entity/components/OutputDisplay.hpp"
#include "entity/components/OutputSurface.hpp"
#include "entity/components/ParkedEntity.hpp"
#include "entity/components/Precomp.hpp"
#include "entity/components/Projector.hpp"
#include "entity/components/Prop.hpp"
#include "entity/components/Screen.hpp"
#include "entity/components/SignalLayer.hpp"
#include "entity/components/TextLayerState.hpp"
#include "entity/components/Transform.hpp"

#include <array>
#include <optional>
#include <tuple>
#include <type_traits>
#include <utility>

namespace entity {

// The fields the Properties window writes directly. Fields that have a command
// of their own, or that are runtime state, are left out.
template <class C> struct EditableFields;

template <> struct EditableFields<Layer> {
    static constexpr std::tuple list{&Layer::name, &Layer::color};
};
template <> struct EditableFields<Transform> {
    static constexpr std::tuple list{&Transform::position, &Transform::rotation, &Transform::scale};
};
template <> struct EditableFields<MediaLayer> {
    static constexpr std::tuple list{&MediaLayer::zOrder, &MediaLayer::opacity,
                                     &MediaLayer::blendMode, &MediaLayer::visible};
};
template <> struct EditableFields<AnimatedProperties> {
    static constexpr std::tuple list{&AnimatedProperties::tracks};
};
template <> struct EditableFields<ContentRoutingRef> {
    static constexpr std::tuple list{&ContentRoutingRef::asset};
};
template <> struct EditableFields<GenerativeLayer> {
    static constexpr std::tuple list{&GenerativeLayer::targetScreen};
};
template <> struct EditableFields<PrecompInstance> {
    static constexpr std::tuple list{&PrecompInstance::innerStartFrame, &PrecompInstance::speed,
                                     &PrecompInstance::playbackMode, &PrecompInstance::leadFrames};
};
template <> struct EditableFields<ObjectAnimationLayer> {
    static constexpr std::tuple list{&ObjectAnimationLayer::target,
                                     &ObjectAnimationLayer::sectionBehavior,
                                     &ObjectAnimationLayer::endBehavior};
};
template <> struct EditableFields<SignalLayer> {
    static constexpr std::tuple list{
        &SignalLayer::mode, &SignalLayer::transport, &SignalLayer::valueSource,
        &SignalLayer::address, &SignalLayer::args, &SignalLayer::srcMin, &SignalLayer::srcMax,
        &SignalLayer::outMin, &SignalLayer::outMax, &SignalLayer::outType};
};
// Text has commands of its own. This is for typing that is left by selecting
// something else, when its widget never gets to enqueue one.
template <> struct EditableFields<TextLayerState> {
    static constexpr std::tuple list{
        &TextLayerState::text, &TextLayerState::fontFamily, &TextLayerState::fontSize,
        &TextLayerState::color, &TextLayerState::alignment, &TextLayerState::bold,
        &TextLayerState::italic};
};
template <> struct EditableFields<Screen> {
    static constexpr std::tuple list{
        &Screen::name, &Screen::modelEntity, &Screen::width, &Screen::height, &Screen::position,
        &Screen::rotation, &Screen::size, &Screen::visible, &Screen::opacity, &Screen::zOrder,
        &Screen::type};
};
template <> struct EditableFields<Prop> {
    static constexpr std::tuple list{&Prop::name, &Prop::modelEntity, &Prop::position,
                                     &Prop::rotation, &Prop::size, &Prop::visible, &Prop::opacity,
                                     &Prop::displayColor};
};
template <> struct EditableFields<Projector> {
    static constexpr std::tuple list{
        &Projector::name, &Projector::position, &Projector::rotation, &Projector::fovDegrees,
        &Projector::nearClip, &Projector::farClip, &Projector::targetSurfaceCount, &Projector::targetSurfaces, &Projector::linkedOutput};
};
// Not `enabled`, here or above, nor the display and its geometry: Ctrl+Z must not
// turn a projector on or off, or move its window.
template <> struct EditableFields<OutputDisplay> {
    static constexpr std::tuple list{
        &OutputDisplay::name, &OutputDisplay::inputRegion, &OutputDisplay::brightness, &OutputDisplay::gamma, &OutputDisplay::ocioDisplay,
        &OutputDisplay::ocioView, &OutputDisplay::sourceScreen, &OutputDisplay::sourceProjector};
};
template <> struct EditableFields<OutputSurface> {
    static constexpr std::tuple list{
        &OutputSurface::name, &OutputSurface::corners, &OutputSurface::sourceUVs,
        &OutputSurface::softEdge, &OutputSurface::visible, &OutputSurface::brightness,
        &OutputSurface::gamma, &OutputSurface::gridSubdivisions, &OutputSurface::outputIndex,
        &OutputSurface::sourceRegion};
};
template <> struct EditableFields<ContentRoutingAsset> {
    static constexpr std::tuple list{
        &ContentRoutingAsset::name, &ContentRoutingAsset::kind, &ContentRoutingAsset::targets,
        &ContentRoutingAsset::tiledCount, &ContentRoutingAsset::tiledAxis,
        &ContentRoutingAsset::sourceWidth, &ContentRoutingAsset::sourceHeight};
};

/**
 * What a direct edit of one entity's components changed, field by field. Undo
 * touches only those fields: the rest of the component may have changed since by
 * something that isn't on the undo stack (a script, a projector calibration).
 */
class EntityEdit {
public:
    template <class C> struct Change {
        static constexpr size_t kFields = std::tuple_size_v<decltype(EditableFields<C>::list)>;
        C before{};
        C after{};
        std::array<bool, kFields> changed{};
    };

    using State = std::tuple<
        std::optional<Layer>, std::optional<Transform>, std::optional<MediaLayer>,
        std::optional<AnimatedProperties>, std::optional<ContentRoutingRef>,
        std::optional<GenerativeLayer>, std::optional<ObjectAnimationLayer>,
        std::optional<SignalLayer>, std::optional<TextLayerState>,
        std::optional<Screen>, std::optional<Prop>,
        std::optional<Projector>, std::optional<PrecompInstance>, std::optional<OutputDisplay>,
        std::optional<OutputSurface>, std::optional<ContentRoutingAsset>>;

    enum class Side { Before, After };

    static State capture(const entt::registry& registry, entt::entity e) {
        State state;
        if (registry.valid(e)) {
            std::apply([&](auto&... c) { (captureOne(registry, e, c), ...); }, state);
        }
        return state;
    }

    /** Add what changed between two captures. The first `before` of a field stays. */
    void add(const State& before, const State& after) {
        addAll(before, after, std::make_index_sequence<std::tuple_size_v<State>>{});
    }

    /** True if nothing is different from where it started. */
    bool empty() const {
        return std::apply([](const auto&... c) { return (!differs(c) && ...); }, m_changes);
    }

    /** False if the entity is gone. */
    bool apply(entt::registry& registry, entt::entity e, Side side) const {
        if (!registry.valid(e) || registry.all_of<ParkedEntity>(e)) return false;
        std::apply([&](const auto&... c) { (applyOne(registry, e, c, side), ...); }, m_changes);
        return true;
    }

private:
    template <class C>
    static void captureOne(const entt::registry& registry, entt::entity e, std::optional<C>& out) {
        if (const C* c = registry.try_get<C>(e)) out = *c;
        if constexpr (std::is_same_v<C, OutputDisplay>) {
            // What the user picked, not what the calibration window borrowed it for.
            if (out) endCalibrationRoute(*out);
        }
    }

    template <class C, class F>
    static void forFields(F&& f) {
        [&]<size_t... I>(std::index_sequence<I...>) {
            (f(I, std::get<I>(EditableFields<C>::list)), ...);
        }(std::make_index_sequence<Change<C>::kFields>{});
    }

    template <size_t... I>
    void addAll(const State& before, const State& after, std::index_sequence<I...>) {
        (addOne(std::get<I>(m_changes), std::get<I>(before), std::get<I>(after)), ...);
    }

    template <class C>
    static void addOne(Change<C>& change, const std::optional<C>& before,
                       const std::optional<C>& after) {
        if (!after) return;
        // A component the edit had to create first counts as a default one.
        const C from = before.value_or(C{});
        forFields<C>([&](size_t i, auto field) {
            if (from.*field == (*after).*field) return;
            if (!change.changed[i]) change.before.*field = from.*field;
            change.changed[i] = true;
            change.after.*field = (*after).*field;
        });
    }

    template <class C> static bool differs(const Change<C>& change) {
        bool any = false;
        forFields<C>([&](size_t i, auto field) {
            any |= change.changed[i] && !(change.before.*field == change.after.*field);
        });
        return any;
    }

    template <class C>
    static void applyOne(entt::registry& registry, entt::entity e, const Change<C>& change,
                         Side side) {
        if (!differs(change)) return;
        C& c = registry.get_or_emplace<C>(e);
        if constexpr (std::is_same_v<C, OutputDisplay>) {
            // The calibration window has borrowed the output: like picking a source by
            // hand, this ends that. Only one of the two fields may have changed.
            if (c.calibrationRouteBackup.active &&
                !(change.before.sourceScreen == change.after.sourceScreen &&
                  change.before.sourceProjector == change.after.sourceProjector)) {
                endCalibrationRoute(c);
            }
        }
        const C& from = side == Side::Before ? change.before : change.after;
        forFields<C>([&](size_t i, auto field) {
            if (change.changed[i]) c.*field = from.*field;
        });
        if constexpr (std::is_same_v<C, Transform> || std::is_same_v<C, TextLayerState>) {
            c.dirty = true;
        }
        if constexpr (std::is_same_v<C, ContentRoutingRef>) {
            // The clip's old field for one screen follows.
            if (Clip* clip = registry.try_get<Clip>(e)) {
                const auto* asset = registry.valid(c.asset)
                    ? registry.try_get<ContentRoutingAsset>(c.asset) : nullptr;
                clip->targetScreen =
                    asset && asset->kind == RouteMode::Direct && asset->targets.size() == 1
                        ? asset->targets.front().screen : entt::entity{entt::null};
            }
        }
    }

    std::tuple<Change<Layer>, Change<Transform>, Change<MediaLayer>, Change<AnimatedProperties>,
               Change<ContentRoutingRef>, Change<GenerativeLayer>, Change<ObjectAnimationLayer>,
               Change<SignalLayer>, Change<TextLayerState>,
               Change<Screen>, Change<Prop>, Change<Projector>,
               Change<PrecompInstance>, Change<OutputDisplay>, Change<OutputSurface>,
               Change<ContentRoutingAsset>>
        m_changes;
};

}  // namespace entity
