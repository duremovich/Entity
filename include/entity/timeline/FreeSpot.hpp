#pragma once
// SPDX-License-Identifier: GPL-3.0-or-later WITH Plugin-Linking-Exception
#include "entity/components/Clip.hpp"
#include "entity/components/Layer.hpp"
#include "entity/core/Types.hpp"

#include <entt/entt.hpp>

#include <algorithm>
#include <cstdlib>
#include <optional>
#include <utility>
#include <vector>

namespace entity {

/** Start and end on the timeline. Edits of a media clip's length change its Clip;
 *  Layer has the rest. */
inline std::optional<std::pair<FrameNumber, FrameNumber>> layerSpan(const entt::registry& registry,
                                                                    entt::entity          e) {
    if (const auto* clip = registry.try_get<Clip>(e)) {
        return std::pair{clip->startFrame, clip->startFrame + clip->duration};
    }
    if (const auto* layer = registry.try_get<Layer>(e)) {
        return std::pair{layer->startFrame, layer->startFrame + layer->duration};
    }
    return std::nullopt;
}

/** The start nearest to `wanted` where `duration` frames touch none of `taken`
 *  (start, end). There is always one: after the last. */
inline FrameNumber nearestFreeStart(FrameNumber wanted, FrameNumber duration,
                                    const std::vector<std::pair<FrameNumber, FrameNumber>>& taken) {
    wanted = std::max<FrameNumber>(wanted, 0);
    std::vector<FrameNumber> candidates{wanted};
    for (const auto& [start, end] : taken) {
        candidates.push_back(end);
        candidates.push_back(start - duration);
    }
    FrameNumber best = -1;
    for (const FrameNumber at : candidates) {
        const bool free = at >= 0 && std::none_of(taken.begin(), taken.end(), [&](const auto& t) {
            return at < t.second && at + duration > t.first;
        });
        if (free && (best < 0 || std::abs(at - wanted) < std::abs(best - wanted))) best = at;
    }
    return best;
}

}  // namespace entity
