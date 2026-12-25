#include "entity/director/PreviewDoubles.hpp"

#include "entity/components/AudioSource.hpp"
#include "entity/components/Clip.hpp"
#include "entity/components/ClipDecodeState.hpp"
#include "entity/components/ClipPlaybackPhase.hpp"
#include "entity/components/FrameBuffer.hpp"
#include "entity/components/HeldMedia.hpp"
#include "entity/components/Precomp.hpp"
#include "entity/components/VideoTexture.hpp"
#include "entity/media/Decoder.hpp"

#include <algorithm>

namespace entity {

namespace {

// The file its decoder has open: the media bin may play another one than the clip names.
const Decoder* openFile(const entt::registry& document, entt::entity clip) {
    if (!document.valid(clip) || !document.all_of<Clip>(clip)) return nullptr;
    const auto* state = document.try_get<ClipDecodeState>(clip);
    return state ? state->decoder.get() : nullptr;
}

} // namespace

void PreviewDoubles::update(const std::vector<entt::entity>& changed, bool forTake) {
    const std::size_t most = forTake ? kMostAtTake : kMost;
    std::vector<entt::entity> wanted;
    for (entt::entity e : changed) {
        if (wanted.size() < most && openFile(m_document, e)) wanted.push_back(e);
    }

    std::erase_if(m_doubles, [&](Double& d) {
        d.idle = std::count(wanted.begin(), wanted.end(), d.of) ? 0 : d.idle + 1;
        const Decoder* file = openFile(m_document, d.of);
        if (file && file->getFilePath() == m_document.get<HeldMedia>(d.entity).path &&
            d.idle <= kKeepUpdates) {
            return false;
        }
        m_document.destroy(d.entity);
        return true;
    });

    for (entt::entity e : wanted) {
        if (of(e) != entt::null) continue;
        if (m_doubles.size() >= most) {
            const auto idlest = std::max_element(
                m_doubles.begin(), m_doubles.end(),
                [](const Double& a, const Double& b) { return a.idle < b.idle; });
            m_document.destroy(idlest->entity);
            m_doubles.erase(idlest);
        }
        add(e);
    }
    for (const Double& d : m_doubles) sync(d);
}

void PreviewDoubles::add(entt::entity clip) {
    const Decoder& file   = *openFile(m_document, clip);
    const entt::entity d  = m_document.create();
    m_document.emplace<PreviewDouble>(d).of = clip;
    m_document.emplace<HeldMedia>(d).path = file.getFilePath();
    m_document.get<HeldMedia>(d).type     = file.getMediaType();
    m_document.emplace<Clip>(d);
    m_document.emplace<FrameBuffer>(d);
    m_document.emplace<VideoTexture>(d);
    m_doubles.push_back({d, clip});
    sync(m_doubles.back());
    m_provision(d);
}

void PreviewDoubles::sync(const Double& d) {
    const Clip& from  = m_document.get<Clip>(d.of);
    Clip clip         = from.authoredCopy();
    clip.loaded       = from.loaded;
    clip.targetScreen = entt::null;
    auto& texture     = m_document.get<VideoTexture>(d.entity);
    texture.width     = clip.width;
    texture.height    = clip.height;
    m_document.get<Clip>(d.entity) = std::move(clip);

    // Opened when a take waits, not before (AudioSystem::setDocument).
    if (const auto* sound = m_document.try_get<AudioSource>(d.of)) {
        const AudioSource copy = *sound;  // the pool may move
        m_document.emplace_or_replace<AudioSource>(d.entity, copy);
    }
    // In a precomp it runs on the clock of the same instance.
    if (const auto* shadow = m_document.try_get<PrecompShadow>(d.of)) {
        const PrecompShadow copy = *shadow;
        m_document.emplace_or_replace<PrecompShadow>(d.entity, copy);
    }
    if (const auto* phase = m_document.try_get<ClipPlaybackPhase>(d.of)) {
        const ClipPlaybackPhase copy = *phase;  // the pool may move
        m_document.emplace_or_replace<ClipPlaybackPhase>(d.entity, copy);
    } else {
        m_document.remove<ClipPlaybackPhase>(d.entity);
    }
}

entt::entity PreviewDoubles::of(entt::entity clip) const {
    for (const Double& d : m_doubles) {
        if (d.of == clip) return d.entity;
    }
    return entt::null;
}

void PreviewDoubles::clear() {
    for (const Double& d : m_doubles) {
        if (m_document.valid(d.entity)) m_document.destroy(d.entity);
    }
    m_doubles.clear();
}

} // namespace entity
