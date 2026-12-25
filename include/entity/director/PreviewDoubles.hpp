#pragma once

#include <entt/entt.hpp>

#include <cstddef>
#include <functional>
#include <utility>
#include <vector>

namespace entity {

/** On a clip that PreviewDoubles made. */
struct PreviewDouble {
    entt::entity of{entt::null};
    bool         shown{false};  // it has had a picture
};

/**
 * A clip that plays in a held program and was changed in the document (ADR-0031) needs
 * two pictures at once: the outputs show the old one, the preview the new one. The clip's
 * decoder and texture belong to the outputs. So the preview gets a double: a clip on no
 * track, with a decoder and a texture of its own, that plays what the document's does.
 *
 * It is silent, never saved, and gone when the hold ends. For another file it
 * is made anew: a texture that changes its size makes the show thread wait for the GPU.
 *
 * At the take the clip gets the double's decoder and texture for its own, so that the new
 * picture and sound are there at once. That is also why a take makes doubles.
 *
 * Editor thread only.
 */
class PreviewDoubles {
public:
    static constexpr std::size_t kMost = 4;
    static constexpr std::size_t kMostAtTake = 8;
    // How many updates one stays that isn't needed: a trimmed loop shows the frame it
    // showed before now and then, and opening the file again takes a moment.
    static constexpr int kKeepUpdates = 150;

    using ClipFn = std::function<void(entt::entity)>;

    /** `provision`: ask for a texture slot. */
    PreviewDoubles(entt::registry& document, ClipFn provision)
        : m_document(document), m_provision(std::move(provision)) {}

    /** The clips that need one now. The first few get it, for a take a few more. */
    void update(const std::vector<entt::entity>& changed, bool forTake = false);

    /** The double that plays for this clip, or null. */
    entt::entity of(entt::entity clip) const;

    void clear();

    struct Double {
        entt::entity entity{entt::null};
        entt::entity of{entt::null};
        int          idle{0};  // updates since it was needed
    };
    const std::vector<Double>& all() const { return m_doubles; }

private:
    void add(entt::entity clip);
    void sync(const Double& d);

    entt::registry&     m_document;
    ClipFn              m_provision;
    std::vector<Double> m_doubles;
};

} // namespace entity
