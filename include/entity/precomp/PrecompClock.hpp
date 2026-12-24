#pragma once

// Which clock a layer runs on. A layer on the main timeline runs on the main
// playhead. The hidden copies that make up a precomp instance (PrecompShadow)
// keep their precomp's own frame numbers, and run on whatever frame of the
// precomp the instance shows (ADR-0029 Decision 4). Editor thread; the show side
// has catalogClock() in CatalogClipMath.hpp.

#include "entity/components/Clip.hpp"
#include "entity/timeline/PrecompMath.hpp"
#include "entity/timeline/SectionFade.hpp"

#include <entt/entt.hpp>
#include <optional>

namespace entity {

class Timeline;

struct LayerClock {
    bool        active{true};   // false: the precomp instance isn't showing
    FrameNumber frame{0};       // in the frame numbers the layer is placed with
    double      fps{30.0};      // of those frames
    bool        reverse{false}; // the frame is running backwards (PingPong)
};

/** Placement and speed of an instance. nullopt if `instance` isn't one, or its precomp is missing. */
std::optional<PrecompInstanceParams> precompParams(const entt::registry& registry,
                                                   const Timeline& mainTimeline,
                                                   entt::entity instance);

/** The clock of `layer` when the main timeline is at `mainFrame`. */
LayerClock layerClock(const entt::registry& registry, const Timeline& mainTimeline,
                      entt::entity layer, FrameNumber mainFrame);

/** How long a clip shows, on its own clock. Section breaks only exist on the main timeline. */
timeline::ClipWindow layerWindow(const entt::registry& registry, const Timeline& mainTimeline,
                                 entt::entity layer, const Clip& clip);

/** Frame of its precomp that a layer in an instance is first seen at. */
FrameNumber precompEntryFrame(const PrecompInstanceParams& params, double mainFps,
                              FrameNumber layerStart);

} // namespace entity
