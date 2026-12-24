#include "entity/precomp/PrecompClock.hpp"

#include "entity/components/Layer.hpp"
#include "entity/components/Precomp.hpp"
#include "entity/timeline/Timeline.hpp"

#include <algorithm>

namespace entity {

std::optional<PrecompInstanceParams> precompParams(const entt::registry& registry,
                                                   const Timeline& mainTimeline,
                                                   entt::entity instance) {
    if (!registry.valid(instance)) return std::nullopt;
    const auto* pre   = registry.try_get<PrecompInstance>(instance);
    const auto* layer = registry.try_get<Layer>(instance);
    if (!pre || !layer || pre->definitionDuration <= 0) return std::nullopt;

    PrecompInstanceParams p;
    p.instanceStartFrame = layer->startFrame;
    // Like any other layer it stays for the fade of a break at its end.
    const FrameNumber end = layer->startFrame + layer->duration;
    p.instanceDuration    = layer->duration + timeline::sectionFadeTailFrames(mainTimeline, end);
    p.innerStartFrame     = pre->innerStartFrame;
    p.leadFrames          = pre->leadFrames;
    p.definitionDuration  = pre->definitionDuration;
    p.definitionFrameRate = pre->definitionFrameRate;
    p.speed               = pre->speed;
    p.playbackMode        = pre->playbackMode;
    return p;
}

LayerClock layerClock(const entt::registry& registry, const Timeline& mainTimeline,
                      entt::entity layer, FrameNumber mainFrame) {
    const double mainFps = mainTimeline.getFrameRate() > 0.0 ? mainTimeline.getFrameRate() : 30.0;
    const auto* shadow = registry.try_get<PrecompShadow>(layer);
    if (!shadow) return {true, mainFrame, mainFps, false};

    const auto params = precompParams(registry, mainTimeline, shadow->instance);
    if (!params) return {false, 0, mainFps, false};
    const PrecompFrameResult r = mapOuterToInnerFrame(*params, mainFrame, mainFps);
    return {r.active, r.innerFrame, params->definitionFrameRate, r.pingPongReverse};
}

timeline::ClipWindow layerWindow(const entt::registry& registry, const Timeline& mainTimeline,
                                 entt::entity layer, const Clip& clip) {
    if (!registry.all_of<PrecompShadow>(layer)) return timeline::clipWindow(mainTimeline, clip);
    timeline::ClipWindow w;
    w.realEnd = w.activeEnd = clip.startFrame + clip.duration;
    return w;
}

FrameNumber precompEntryFrame(const PrecompInstanceParams& params, double mainFps,
                              FrameNumber layerStart) {
    return std::max(mapOuterToInnerFrame(params, params.instanceStartFrame, mainFps).innerFrame,
                    layerStart);
}

} // namespace entity
