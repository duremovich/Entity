#pragma once
// SPDX-License-Identifier: GPL-3.0-or-later WITH Plugin-Linking-Exception
#include "entity/core/Types.hpp"

#include <algorithm>
#include <cstdlib>
#include <utility>
#include <vector>

namespace entity {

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
