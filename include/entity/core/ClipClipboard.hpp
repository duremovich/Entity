#pragma once

#include "entity/timeline/LayerSnapshot.hpp"

namespace entity {

/**
 * One layer on the in-process Cut/Copy/Paste clipboard.
 *
 * The clipboard is owned by Engine and cleared on closeProject / loadProject,
 * because a snapshot refers to library objects (screens, routing assets) by
 * entity id.
 */
struct ClipClipboardSnapshot {
    LayerSnapshot layer;

    // Where the layer came from: paste falls back to this track when nothing is
    // selected, and a multi-track group keeps its vertical spread.
    int           sourceTrackIndex{-1};

    // Start frame relative to the earliest layer in the group, so a group paste
    // keeps its layout.
    FrameNumber   relativeStartOffset{0};
};

}  // namespace entity
