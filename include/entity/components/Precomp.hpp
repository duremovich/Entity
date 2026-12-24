#pragma once

#include "entity/components/Clip.hpp"   // PlaybackMode
#include "entity/core/Types.hpp"

#include <entt/entt.hpp>

#include <cstdint>
#include <string>

namespace entity {

/**
 * PrecompMember - on every layer that sits in a precomp's own timeline. Such a
 * layer is only authored, never played: it has no texture, decoder or sound
 * (adoptPrecompMember in PrecompInstancer.hpp keeps it that way), and systems
 * that walk plain Clips or AnimatedProperties exclude this tag. What plays are
 * its copies, one per instance (ADR-0029 Decision 4).
 */
struct PrecompMember {
    std::string definitionId;
};

/**
 * PrecompShadow - on such a copy. It is an ordinary layer for decoding, upload and
 * drawing, on no track, and runs on the clock of its instance (PrecompClock.hpp)
 * instead of the main playhead. PrecompInstancer makes and removes them; they
 * never get a ClipPlaybackPhase or AudioSource and are never saved.
 */
struct PrecompShadow {
    entt::entity instance{entt::null};
    entt::entity masterEntity{entt::null};
};

/**
 * PrecompInstance - a precomp placed on the main timeline. To the rest of the
 * engine it is a generative layer (it has a GenerativeLayer too, with the
 * precomp's canvas as its render size) whose picture is made from its copies.
 */
struct PrecompInstance {
    std::string  definitionId;
    FrameNumber  innerStartFrame{0};  // trim, in frames of the precomp
    double       speed{1.0};
    FrameNumber  leadFrames{0};       // main timeline frames cut off the front, like Clip::leadFrames
    PlaybackMode playbackMode{PlaybackMode::Freeze};

    // Kept up to date from the definition by PrecompInstancer. Duration 0 =
    // nothing to show, the precomp is missing.
    std::uint64_t materializedVersion{0};
    FrameNumber   definitionDuration{0};
    double        definitionFrameRate{30.0};
};

/**
 * PrecompPreview - on the instance that makes the picture for the tab a precomp is
 * edited in. It is on no track, on no screen and never saved, and it stands still at
 * the tab's playhead (`frame`) instead of following the main one.
 */
struct PrecompPreview {
    FrameNumber frame{0};
};

} // namespace entity
