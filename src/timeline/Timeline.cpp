/**
 * Timeline Implementation
 *
 * Manages timeline state, playback, and track organization.
 */

#include "entity/timeline/Timeline.hpp"
#include "entity/profile/Tracy.hpp"
#include "entity/components/TimelineTrack.hpp"
#include "entity/components/Clip.hpp"
#include "entity/components/Layer.hpp"
#include "entity/components/Transform.hpp"
#include "entity/components/MediaLayer.hpp"
#include "entity/components/VideoTexture.hpp"
#include "entity/components/FrameBuffer.hpp"
#include "entity/components/AnimatedProperties.hpp"
#include "entity/components/EffectAnimatedParameters.hpp"
#include "entity/components/EffectChain.hpp"
#include <iostream>
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <limits>

namespace entity {

Timeline::Timeline(entt::registry& registry)
    : m_registry(registry)
{
    std::cout << "[Timeline] Created" << std::endl;
}

static int64_t steadyNowNs() {
    return std::chrono::duration_cast<std::chrono::nanoseconds>(
        std::chrono::steady_clock::now().time_since_epoch()).count();
}

void Timeline::setSeekSyncGate(bool v) {
    if (!v && isSeekSyncGated()) m_startedNs.store(steadyNowNs(), std::memory_order_release);
    m_seekSyncGate.store(v, std::memory_order_release);
}

void Timeline::jumpTo(Timecode time) {
    const std::lock_guard lock(m_jumpMutex);
    m_jumped += time - m_currentTime.exchange(time, std::memory_order_relaxed);
}

Timeline::Playhead Timeline::getPlayhead() const {
    const std::lock_guard lock(m_jumpMutex);
    const Timecode        time = getCurrentTime();
    return {time, time - m_jumped};
}

void Timeline::update(double deltaTime) {
    ZoneScopedN("Timeline::update");
    if (m_playbackState.load() == PlaybackState::Playing &&
        !m_seekSyncGate.load(std::memory_order_acquire)) {
        // A tick can begin before Play was pressed, or before the gate opened.
        // That part must not count: it would skip the start of the show.
        deltaTime = std::min(deltaTime, static_cast<double>(
            steadyNowNs() - m_startedNs.load(std::memory_order_acquire)) * 1e-9);
        // Advance current time based on deltaTime
        // What the whole microseconds leave over counts next time: dropping it
        // is 0.1 s per hour.
        const double   exact         = deltaTime * 1000000.0 + m_timeRemainder;
        const Timecode deltaTimecode = static_cast<Timecode>(exact);
        m_timeRemainder              = exact - static_cast<double>(deltaTimecode);
        const Timecode newTime = m_currentTime.fetch_add(deltaTimecode,
                                                         std::memory_order_relaxed)
                                 + deltaTimecode;

        // Clamp to duration. Tiny race window between fetch_add and the
        // clamp store: a concurrent seek() can land here and get overwritten,
        // but seek pauses playback so we won't be advancing the next tick.
        const Timecode held     = m_heldDuration.load(std::memory_order_relaxed);
        const Timecode duration = held >= 0 ? held : getDuration();
        if (newTime > duration) {
            jumpTo(duration);
            m_playbackState.store(PlaybackState::Stopped); // Stop at end
            std::cout << "[Timeline] Reached end, stopping playback" << std::endl;
        }
    }
}

void Timeline::play() {
    if (m_playbackState.load() != PlaybackState::Playing) {
        // Engage the seek-sync gate before transitioning to Playing so
        // Timeline::update() holds the playhead parked until
        // SeekSyncController confirms all active decoders are prerolled.
        // pause(), stop(), seek(), and clear() clear the gate on any
        // non-play transition so a stale gate can never lock the timeline.
        const int64_t now = steadyNowNs();
        m_seekSyncEngageTimeNs.store(now, std::memory_order_release);
        m_startedNs.store(now, std::memory_order_release);
        m_seekSyncGate.store(true, std::memory_order_release);
        m_playbackState.store(PlaybackState::Playing);
        std::cout << "[Timeline] Playing from " << getCurrentTime() << std::endl;
    }
}

void Timeline::pause() {
    m_seekSyncGate.store(false, std::memory_order_release);
    if (m_playbackState.load() == PlaybackState::Playing) {
        m_playbackState.store(PlaybackState::Paused);
        // Playhead is frame-quantized at rest. Snap on the play->pause
        // transition so the paused position lands exactly on a frame —
        // keyframe diamonds and the playhead line sit at the same pixel.
        const Timecode now = m_currentTime.load(std::memory_order_relaxed);
        const Timecode snapped = frameToTime(timeToFrame(now));
        jumpTo(snapped);
        std::cout << "[Timeline] Paused at " << getCurrentTime() << std::endl;
    }
}

void Timeline::stop() {
    m_seekSyncGate.store(false, std::memory_order_release);
    m_playbackState.store(PlaybackState::Stopped);
    jumpTo(0);
    std::cout << "[Timeline] Stopped, reset to 0" << std::endl;
}

void Timeline::parkAtBreak(FrameNumber breakFrame) {
    std::lock_guard<std::mutex> lock(m_parkMutex);
    seekToFrame(breakFrame);
    setSectionAtBreak(true);
}

bool Timeline::isParkedAtBreak() const {
    std::lock_guard<std::mutex> lock(m_parkMutex);
    return sectionAtBreak();
}

bool Timeline::clearBreakIfPlaying() {
    std::lock_guard<std::mutex> lock(m_parkMutex);
    if (!sectionAtBreak() || getPlaybackState() != PlaybackState::Playing) return false;
    setSectionAtBreak(false);
    return true;
}

void Timeline::seek(Timecode time) {
    m_seekSyncGate.store(false, std::memory_order_release);
    // Pause playback when seeking to prevent freezes
    // (ring buffer gets cleared on seek, main thread would block waiting for frames)
    if (m_playbackState.load() == PlaybackState::Playing) {
        m_playbackState.store(PlaybackState::Paused);
        std::cout << "[Timeline] Auto-paused for seek" << std::endl;
    }

    // Snap to nearest integer frame. The playhead has no sub-frame
    // semantics at rest — see feedback_playhead_frame_quantized_at_rest.
    // Per-tick playback advance in update() keeps sub-frame precision
    // for smooth motion; only user-driven rests are quantized.
    const Timecode snapped = frameToTime(timeToFrame(time));
    const Timecode clamped = std::max<Timecode>(0, std::min(
        snapped, std::max(getDuration(), m_heldDuration.load(std::memory_order_relaxed))));
    jumpTo(clamped);

    // At-break state is owned by SectionScheduler's park flow, not by manual
    // seeks. Any user-driven seek (UI scrub, script SeekToFrame, command
    // playback) breaks the at-break invariant — clear it so the Phase 5
    // visibility gate doesn't misfire on the new playhead position.
    setSectionAtBreak(false);

    std::cout << "[Timeline] Seek to " << clamped << std::endl;
}

entt::entity Timeline::createTrack(const std::string& name) {
    // Create track entity
    entt::entity trackEntity = m_registry.create();

    // Add TimelineTrack component
    auto& track = m_registry.emplace<TimelineTrack>(trackEntity);
    track.trackIndex = static_cast<uint32_t>(m_tracks.size());

    // Add to tracks list
    m_tracks.push_back(trackEntity);

    std::cout << "[Timeline] Created track " << track.trackIndex
              << " (" << name << "), entity=" << static_cast<uint32_t>(trackEntity) << std::endl;

    return trackEntity;
}

void Timeline::deleteTrack(entt::entity track) {
    auto it = std::find(m_tracks.begin(), m_tracks.end(), track);
    if (it == m_tracks.end()) return;
    m_tracks.erase(it);

    if (m_registry.valid(track)) {
        if (const auto* trackComponent = m_registry.try_get<TimelineTrack>(track)) {
            const std::vector<entt::entity> layers = trackComponent->layers;
            for (entt::entity layerEntity : layers) {
                dropFromSelection(layerEntity);
                destroyLayerEntities(m_registry, layerEntity);
            }
        }
        m_registry.destroy(track);
        std::cout << "[Timeline] Deleted track entity=" << static_cast<uint32_t>(track) << std::endl;
    }

    // Layer::trackIndex and MediaLayer::zOrder follow the new order.
    reindexTracks();
}

TrackSnapshot Timeline::removeTrack(entt::entity track) {
    TrackSnapshot snap;
    auto it = std::find(m_tracks.begin(), m_tracks.end(), track);
    if (it == m_tracks.end() || !m_registry.valid(track)) return snap;

    snap.entity = track;
    snap.index  = static_cast<size_t>(it - m_tracks.begin());
    if (const auto* ui = m_registry.try_get<TrackUiState>(track)) snap.uiState = *ui;

    if (const auto* comp = m_registry.try_get<TimelineTrack>(track)) {
        const std::vector<entt::entity> layers = comp->layers;
        for (entt::entity e : layers) {
            LayerSnapshot layer = captureLayer(e);
            if (layer.valid()) snap.layers.push_back(std::move(layer));
        }
        for (entt::entity e : layers) parkLayer(e);
    }

    m_tracks.erase(it);
    parkEntity(m_registry, track);
    reindexTracks();
    std::cout << "[Timeline] Removed track " << snap.index << " ("
              << snap.layers.size() << " layers)" << std::endl;
    return snap;
}

bool Timeline::restoreTrack(const TrackSnapshot& snap) {
    if (!snap.valid() || !unparkEntity(m_registry, snap.entity)) return false;

    m_registry.emplace<TimelineTrack>(snap.entity);
    if (snap.uiState) m_registry.emplace<TrackUiState>(snap.entity, *snap.uiState);
    const size_t index = std::min(snap.index, m_tracks.size());
    m_tracks.insert(m_tracks.begin() + static_cast<std::ptrdiff_t>(index), snap.entity);
    reindexTracks();

    bool ok = true;
    for (const LayerSnapshot& layer : snap.layers) ok = restoreLayer(layer) && ok;
    std::cout << "[Timeline] Restored track " << index << " ("
              << snap.layers.size() << " layers)" << std::endl;
    return ok;
}

void Timeline::reindexTracks() {
    for (size_t i = 0; i < m_tracks.size(); ++i) {
        entt::entity trackEnt = m_tracks[i];
        if (!m_registry.valid(trackEnt)) continue;

        auto* trackComp = m_registry.try_get<TimelineTrack>(trackEnt);
        if (!trackComp) continue;

        trackComp->trackIndex = static_cast<uint32_t>(i);

        for (entt::entity layerEnt : trackComp->layers) {
            if (!m_registry.valid(layerEnt)) continue;

            if (auto* lay = m_registry.try_get<Layer>(layerEnt)) {
                lay->trackIndex = static_cast<uint32_t>(i);
            }
            if (auto* ml = m_registry.try_get<MediaLayer>(layerEnt)) {
                ml->zOrder = zOrderForTrack(static_cast<uint32_t>(i));
            }
        }
    }
}

entt::entity Timeline::insertTrackAt(size_t index) {
    // Clamp to valid insertion range.
    if (index > m_tracks.size()) {
        index = m_tracks.size();
    }

    entt::entity trackEntity = m_registry.create();
    auto& track = m_registry.emplace<TimelineTrack>(trackEntity);
    track.trackIndex = static_cast<uint32_t>(index);  // will be corrected by reindexTracks()

    m_tracks.insert(m_tracks.begin() + static_cast<std::ptrdiff_t>(index), trackEntity);

    reindexTracks();

    std::cout << "[Timeline] Inserted track at index " << index
              << ", entity=" << static_cast<uint32_t>(trackEntity) << std::endl;

    return trackEntity;
}

void Timeline::clear() {
    std::cout << "[Timeline] Clearing all tracks and clips..." << std::endl;

    // Delete all tracks and their clips
    for (entt::entity trackEntity : m_tracks) {
        if (m_registry.valid(trackEntity)) {
            auto* trackComponent = m_registry.try_get<TimelineTrack>(trackEntity);
            if (trackComponent) {
                // Delete all layers in this track
                const std::vector<entt::entity> layers = trackComponent->layers;
                for (entt::entity layerEntity : layers) {
                    destroyLayerEntities(m_registry, layerEntity);
                }
            }
            // Delete track entity
            m_registry.destroy(trackEntity);
        }
    }

    // Clear tracks list
    m_tracks.clear();

    // Clear named sections too — they were tied to the project being unloaded.
    // Use clearSections() to take the exclusive lock (plugin worker threads
    // may concurrently call snapshotSectionsAndRate).
    clearSections();

    // Cue tags belong to the project; drop them with the timeline.
    m_cueTags.clear();

    // Reset selection (Phase 12: drop the multi-select set too — its entity
    // ids point at clips this clear() just destroyed).
    m_selectedClip = entt::null;
    m_selectedClips.clear();
    m_selectedCueNumber.reset();
    m_selectedSectionBreakFrame.reset();

    // Reset timeline state
    m_seekSyncGate.store(false, std::memory_order_release);
    jumpTo(0);
    m_playbackState.store(PlaybackState::Stopped);
    m_atSectionBreak.store(false);

    std::cout << "[Timeline] Cleared" << std::endl;
}

void Timeline::detachLayer(entt::entity layer) {
    if (auto* track = m_registry.try_get<TimelineTrack>(findTrackForClip(layer))) {
        track->removeLayer(layer);
    }
    dropFromSelection(layer);
}

void Timeline::dropFromSelection(entt::entity layer) {
    // Never leave a dangling id in the set or as the primary: a recycled id
    // would show up as a phantom highlight.
    m_selectedClips.erase(
        std::remove(m_selectedClips.begin(), m_selectedClips.end(), layer),
        m_selectedClips.end());
    if (m_selectedClip == layer) {
        m_selectedClip = m_selectedClips.empty() ? entt::null : m_selectedClips.back();
    }
}

void Timeline::deleteClip(entt::entity clipEntity) {
    if (!m_registry.valid(clipEntity)) return;
    detachLayer(clipEntity);
    destroyLayerEntities(m_registry, clipEntity);
    std::cout << "[Timeline] Deleted layer entity=" << static_cast<uint32_t>(clipEntity) << std::endl;
}

// ============================================================================
// Undoable layer edits. See LayerSnapshot.hpp.
// ============================================================================

LayerSnapshot Timeline::captureLayer(entt::entity layer) const {
    const auto [trackIdx, layerIdx] = clipIndices(layer);
    if (trackIdx < 0) return {};
    LayerSnapshot snap = captureLayerState(m_registry, layer);
    if (!snap.has<Layer>()) return {};
    snap.trackEntity = m_tracks[static_cast<size_t>(trackIdx)];
    snap.layerIndex  = layerIdx;
    return snap;
}

void Timeline::parkLayer(entt::entity layer) {
    if (!m_registry.valid(layer)) return;
    detachLayer(layer);
    parkLayerEntities(m_registry, layer);
    std::cout << "[Timeline] Removed layer entity=" << static_cast<uint32_t>(layer) << std::endl;
}

int Timeline::trackIndexOf(entt::entity track) const {
    if (!m_registry.valid(track) || !m_registry.all_of<TimelineTrack>(track)) return -1;
    auto it = std::find(m_tracks.begin(), m_tracks.end(), track);
    return it != m_tracks.end() ? static_cast<int>(it - m_tracks.begin()) : -1;
}

void Timeline::assignTrack(entt::entity layer, int trackIndex) {
    const auto index = static_cast<uint32_t>(trackIndex);
    if (auto* lay = m_registry.try_get<Layer>(layer)) lay->trackIndex = index;
    if (auto* ml = m_registry.try_get<MediaLayer>(layer)) ml->zOrder = zOrderForTrack(index);
}

void Timeline::notifyLayerCreated(entt::entity layer) {
    if (!m_clipCreatedCallback) return;
    const auto* clip = m_registry.try_get<Clip>(layer);
    // By value: the callback may emplace components and move the Clip.
    const std::string filepath = clip ? clip->filepath : std::string{};
    m_clipCreatedCallback(layer, filepath);
}

bool Timeline::restoreLayer(const LayerSnapshot& snap) {
    const int trackIdx = trackIndexOf(snap.trackEntity);
    if (!snap.valid() || trackIdx < 0) {
        std::cerr << "[Timeline] restoreLayer: the layer's track is gone" << std::endl;
        return false;
    }
    if (!restoreLayerState(m_registry, snap)) {
        std::cerr << "[Timeline] restoreLayer: entity="
                  << static_cast<uint32_t>(snap.entity) << " is in use" << std::endl;
        return false;
    }
    // Only when the track moved: a MediaLayer's zOrder is otherwise part of
    // the state being restored.
    if (static_cast<int>(m_registry.get<Layer>(snap.entity).trackIndex) != trackIdx) {
        assignTrack(snap.entity, trackIdx);
    }

    auto& layers = m_registry.get<TimelineTrack>(snap.trackEntity).layers;
    const size_t at = std::min(static_cast<size_t>(std::max(snap.layerIndex, 0)), layers.size());
    layers.insert(layers.begin() + static_cast<std::ptrdiff_t>(at), snap.entity);

    std::cout << "[Timeline] Restored layer entity=" << static_cast<uint32_t>(snap.entity)
              << " on track " << trackIdx << std::endl;
    notifyLayerCreated(snap.entity);
    return true;
}

entt::entity Timeline::cloneLayer(const LayerSnapshot& snap, entt::entity trackEntity,
                                  FrameNumber startFrame) {
    const int trackIdx = trackIndexOf(trackEntity);
    if (trackIdx < 0 || !snap.has<Layer>()) {
        std::cerr << "[Timeline] cloneLayer: no such track, or an empty snapshot" << std::endl;
        return entt::null;
    }
    const entt::entity e = cloneLayerState(m_registry, snap);
    writePlacement(m_registry, e, startFrame, snap.duration());
    assignTrack(e, trackIdx);

    auto& track = m_registry.get<TimelineTrack>(trackEntity);
    track.layers.push_back(e);
    track.sortLayers(m_registry);

    std::cout << "[Timeline] Cloned layer entity=" << static_cast<uint32_t>(e)
              << " track=" << trackIdx << " frame=" << startFrame << std::endl;
    notifyLayerCreated(e);
    return e;
}

std::optional<LayerPlacement> Timeline::placementOf(entt::entity layer) const {
    const entt::entity track = findTrackForClip(layer);
    if (track == entt::null) return std::nullopt;
    if (const auto* clip = m_registry.try_get<Clip>(layer)) {
        return LayerPlacement{track, clip->startFrame, clip->duration};
    }
    if (const auto* lay = m_registry.try_get<Layer>(layer)) {
        return LayerPlacement{track, lay->startFrame, lay->duration};
    }
    return std::nullopt;
}

void Timeline::writePlacement(entt::registry& registry, entt::entity layer,
                              FrameNumber start, FrameNumber duration) {
    if (auto* clip = registry.try_get<Clip>(layer)) {
        clip->startFrame = start;
        clip->duration   = duration;
        syncLayerFromClip(registry, layer);
    } else if (auto* lay = registry.try_get<Layer>(layer)) {
        lay->startFrame = start;
        lay->duration   = duration;
    }
}

bool Timeline::applyPlacements(
    const std::vector<std::pair<entt::entity, LayerPlacement>>& placements) {
    // Validate everything first so a bad entry can't leave half a group moved.
    for (const auto& [layer, p] : placements) {
        if (!placementOf(layer) || trackIndexOf(p.track) < 0 ||
            p.startFrame < 0 || p.duration < 1) {
            return false;
        }
    }
    std::vector<entt::entity> touched;
    for (const auto& [layer, p] : placements) {
        const entt::entity from = findTrackForClip(layer);
        if (from != p.track) {
            m_registry.get<TimelineTrack>(from).removeLayer(layer);
            m_registry.get<TimelineTrack>(p.track).layers.push_back(layer);
            assignTrack(layer, trackIndexOf(p.track));
        }
        writePlacement(m_registry, layer, p.startFrame, p.duration);
        touched.push_back(p.track);
    }
    for (entt::entity track : touched) {
        m_registry.get<TimelineTrack>(track).sortLayers(m_registry);
    }
    return true;
}

LayerTiming Timeline::captureTiming(entt::entity layer) const {
    LayerTiming t;
    const auto placement = placementOf(layer);
    if (!placement) return t;
    t.layer     = layer;
    t.placement = *placement;
    if (const auto* ap = m_registry.try_get<AnimatedProperties>(layer)) t.keyframes = *ap;
    if (const auto* chain = m_registry.try_get<EffectChain>(layer)) {
        for (entt::entity node : chain->nodes) {
            if (const auto* anim = m_registry.try_get<EffectAnimatedParameters>(node)) {
                t.effectKeyframes.emplace_back(node, *anim);
            }
        }
    }
    return t;
}

bool Timeline::applyTiming(const LayerTiming& t) {
    if (!applyPlacements({{t.layer, t.placement}})) return false;
    applyKeyframes(t);
    return true;
}

void Timeline::applyKeyframes(const LayerTiming& t) {
    if (!m_registry.valid(t.layer)) return;
    if (t.keyframes) {
        m_registry.emplace_or_replace<AnimatedProperties>(t.layer, *t.keyframes);
    } else {
        m_registry.remove<AnimatedProperties>(t.layer);
    }
    for (const auto& [node, anim] : t.effectKeyframes) {
        if (m_registry.valid(node) && m_registry.all_of<Effect>(node)) {
            m_registry.emplace_or_replace<EffectAnimatedParameters>(node, anim);
        }
    }
}

entt::entity Timeline::splitClip(entt::entity layer, FrameNumber splitFrame) {
    const auto placement = placementOf(layer);
    if (!placement) {
        std::cout << "[Timeline] splitClip: not a layer on a track" << std::endl;
        return entt::null;
    }
    // A signal layer fires when the playhead enters it, so two halves would
    // fire twice.
    if (m_registry.all_of<SignalLayer>(layer)) {
        std::cout << "[Timeline] splitClip: this kind of layer can't be split" << std::endl;
        return entt::null;
    }
    const FrameNumber start = placement->startFrame;
    const FrameNumber end   = start + placement->duration;
    if (splitFrame <= start || splitFrame >= end) {
        std::cout << "[Timeline] splitClip: Split frame " << splitFrame
                  << " is outside clip range [" << start << ", " << end << ")" << std::endl;
        return entt::null;
    }
    const FrameNumber offset = splitFrame - start;

    LayerSnapshot right = captureLayer(layer);
    if (!right.valid()) return entt::null;
    right.setPlacement(splitFrame, end - splitFrame);
    if (Clip* clip = right.get<Clip>()) {
        trimClipFront(*clip, offset, m_frameRate);
    }
    if (auto* pre = right.get<PrecompInstance>()) pre->leadFrames += offset;

    // Divide the keyframes: the left halves go back on the live layer.
    if (AnimatedProperties* props = right.get<AnimatedProperties>()) {
        auto& live = m_registry.get<AnimatedProperties>(layer);
        for (size_t i = 0; i < props->tracks.size(); ++i) {
            SplitKeyframes halves = splitKeyframesAt(props->tracks[i].keyframes, offset);
            live.tracks[i].keyframes  = std::move(halves.left);
            props->tracks[i].keyframes = std::move(halves.right);
        }
    }
    for (auto& node : right.effectNodes) {
        if (!node.animParams) continue;
        auto& live = m_registry.get<EffectAnimatedParameters>(node.entity);
        for (size_t i = 0; i < node.animParams->tracks.size(); ++i) {
            SplitKeyframes halves =
                splitKeyframesAt(node.animParams->tracks[i].keyframes, offset);
            live.tracks[i].keyframes            = std::move(halves.left);
            node.animParams->tracks[i].keyframes = std::move(halves.right);
        }
    }
    writePlacement(m_registry, layer, start, offset);

    const entt::entity newLayer = cloneLayer(right, placement->track, splitFrame);
    setSelectedClip(entt::null);  // which half would it be?
    std::cout << "[Timeline] Split at frame " << splitFrame << ": left entity="
              << static_cast<uint32_t>(layer) << ", right entity="
              << static_cast<uint32_t>(newLayer) << std::endl;
    return newLayer;
}

std::pair<int, int> Timeline::clipIndices(entt::entity clip) const {
    for (int t = 0; t < static_cast<int>(m_tracks.size()); ++t) {
        const auto* track = m_registry.try_get<TimelineTrack>(m_tracks[t]);
        if (!track) continue;
        for (int l = 0; l < static_cast<int>(track->layers.size()); ++l) {
            if (track->layers[l] == clip) return {t, l};
        }
    }
    return {-1, -1};
}

entt::entity Timeline::findTrackForClip(entt::entity clipEntity) const {
    for (entt::entity trackEntity : m_tracks) {
        const auto* track = m_registry.try_get<TimelineTrack>(trackEntity);
        if (track) {
            auto it = std::find(track->layers.begin(), track->layers.end(), clipEntity);
            if (it != track->layers.end()) {
                return trackEntity;
            }
        }
    }
    return entt::null;
}

bool Timeline::moveClipToTrack(entt::entity clipEntity, int newTrackIndex) {
    // Validate target track index
    if (newTrackIndex < 0 || newTrackIndex >= static_cast<int>(m_tracks.size())) {
        return false;
    }

    // Find current track containing the clip
    entt::entity currentTrackEntity = findTrackForClip(clipEntity);
    if (currentTrackEntity == entt::null) {
        return false;
    }

    // Get current and target track components
    auto* currentTrack = m_registry.try_get<TimelineTrack>(currentTrackEntity);
    auto* targetTrack = m_registry.try_get<TimelineTrack>(m_tracks[newTrackIndex]);

    if (!currentTrack || !targetTrack) {
        return false;
    }

    // Check if already on target track
    if (currentTrackEntity == m_tracks[newTrackIndex]) {
        return true;  // Already on correct track
    }

    // Remove from current track
    auto it = std::find(currentTrack->layers.begin(), currentTrack->layers.end(), clipEntity);
    if (it != currentTrack->layers.end()) {
        currentTrack->layers.erase(it);
    }

    // Add to target track
    targetTrack->layers.push_back(clipEntity);

    // Update zOrder to match new track
    // Track 0 (top of timeline UI) should render on top = highest z-order
    auto* layer = m_registry.try_get<MediaLayer>(clipEntity);
    if (layer) {
        layer->zOrder = zOrderForTrack(static_cast<uint32_t>(newTrackIndex));
        std::cout << "[Timeline] Updated clip zOrder to " << layer->zOrder << " (track " << newTrackIndex << ")" << std::endl;
    }
    if (auto* lay = m_registry.try_get<Layer>(clipEntity)) {
        lay->trackIndex = static_cast<uint32_t>(newTrackIndex);
    }

    std::cout << "[Timeline] Moved clip entity=" << static_cast<uint32_t>(clipEntity)
              << " from track " << currentTrack->trackIndex
              << " to track " << targetTrack->trackIndex << std::endl;

    return true;
}

// ============================================================================
// Ripple time edits
//
// Both ops are archetype-generic: they read/write placement through the two
// file-local helpers below so Clip-backed and Layer-only (OA / Generative /
// Text / Signal) entities all participate. Clip is the source of truth for
// Clip-backed entities (the Layer mirror is re-synced via syncLayerFromClip);
// Layer is the source of truth for Layer-only entities.
// ============================================================================

namespace {

struct RipplePlacement {
    FrameNumber startFrame{0};
    FrameNumber duration{0};
    bool        isClip{false};   // true → Clip is source of truth (media slip applies)
    bool        valid{false};
};

RipplePlacement readRipplePlacement(entt::registry& reg, entt::entity e) {
    if (const auto* clip = reg.try_get<Clip>(e)) {
        return {clip->startFrame, clip->duration, true, true};
    }
    if (const auto* lay = reg.try_get<Layer>(e)) {
        return {lay->startFrame, lay->duration, false, true};
    }
    return {};
}

// Write start frame + duration back to whichever component owns placement.
// Clip-backed entities re-sync the Layer mirror.
void writeRipplePlacement(entt::registry& reg, entt::entity e,
                          FrameNumber startFrame, FrameNumber duration) {
    if (auto* clip = reg.try_get<Clip>(e)) {
        clip->startFrame = startFrame;
        clip->duration   = duration;
        Timeline::syncLayerFromClip(reg, e);
        return;
    }
    if (auto* lay = reg.try_get<Layer>(e)) {
        lay->startFrame = startFrame;
        lay->duration   = duration;
    }
}

// `edit(std::vector<Keyframe>&)` for every keyframe track of a layer, its effects'
// included.
template <typename Edit>
void editKeyframes(entt::registry& reg, entt::entity layer, Edit edit) {
    if (auto* ap = reg.try_get<AnimatedProperties>(layer)) {
        for (auto& track : ap->tracks) edit(track.keyframes);
    }
    if (const auto* chain = reg.try_get<EffectChain>(layer)) {
        for (entt::entity node : chain->nodes) {
            if (auto* anim = reg.try_get<EffectAnimatedParameters>(node)) {
                for (auto& track : anim->tracks) edit(track.keyframes);
            }
        }
    }
}

} // namespace

Timeline::RippleInsertResult Timeline::rippleInsertTime(FrameNumber insertFrame, FrameNumber durationFrames) {
    RippleInsertResult result{};
    if (insertFrame < 0 || durationFrames <= 0) {
        std::cerr << "[Timeline] rippleInsertTime: bad args (insertFrame=" << insertFrame
                  << ", durationFrames=" << durationFrames << ")" << std::endl;
        return result;
    }

    // Entities: lengthen spanning clips (and shift their later keyframes),
    // shift everything at/after the insert point. All layer kinds.
    for (entt::entity trackEntity : m_tracks) {
        auto* track = m_registry.try_get<TimelineTrack>(trackEntity);
        if (!track) continue;
        for (entt::entity e : track->layers) {
            RipplePlacement p = readRipplePlacement(m_registry, e);
            if (!p.valid) continue;
            const FrameNumber endF = p.startFrame + p.duration;

            if (p.startFrame >= insertFrame) {
                // Entirely at/after the insert point — shift right.
                result.shifted.push_back({e, p.startFrame});
                writeRipplePlacement(m_registry, e, p.startFrame + durationFrames, p.duration);
            } else if (endF > insertFrame) {
                // Spans the insert point — lengthen rather than split.
                ClipResizeRecord rr;
                rr.entity        = e;
                rr.oldStartFrame = p.startFrame;
                rr.oldDuration   = p.duration;
                result.lengthened.push_back(rr);
                writeRipplePlacement(m_registry, e, p.startFrame, p.duration + durationFrames);

                // Shift keyframes at/after the (clip-relative) insert point so
                // the animation tail stays glued to the content after it.
                const FrameNumber pivot = insertFrame - p.startFrame;
                LayerTiming       before = captureTiming(e);
                bool              moved  = false;
                editKeyframes(m_registry, e, [&](std::vector<Keyframe>& keys) {
                    for (Keyframe& k : keys) {
                        if (k.frame < pivot) continue;
                        k.frame += durationFrames;
                        moved = true;
                    }
                });
                if (moved) result.keyframes.push_back(std::move(before));
            }
            // else: entirely before insertFrame — untouched.
        }
    }

    // Cues at/after the insert point shift +D.
    // THREADING: m_cueTags is mutated here WITHOUT a lock, unlike m_sections
    // (m_sectionsMutex). Safe ONLY because every cue reader today is on the
    // editor thread. If a show-thread cue reader is ever added (e.g. the
    // show-control GO-direction work on the roadmap), m_cueTags needs a guard
    // like m_sectionsMutex — racing this in-place edit is a crash-class bug.
    for (auto& cue : m_cueTags) {
        if (cue.frame >= insertFrame) {
            result.cues.push_back({cue.number, cue.frame});
            cue.frame += durationFrames;
        }
    }

    // Section breaks at/after the insert point shift +D. m_sections is sorted
    // ascending by breakFrame; a uniform +D on a contiguous tail preserves
    // order, so an in-place edit is safe.
    {
        std::unique_lock lock(m_sectionsMutex);
        for (auto& sec : m_sections) {
            if (sec.breakFrame >= insertFrame) {
                result.sections.push_back({sec.breakFrame, sec.breakFrame + durationFrames});
                sec.breakFrame += durationFrames;
            }
        }
    }

    result.success = true;
    std::cout << "[Timeline] rippleInsertTime: inserted " << durationFrames
              << " frames at " << insertFrame
              << " (lengthened " << result.lengthened.size()
              << ", shifted " << result.shifted.size()
              << ", cues " << result.cues.size()
              << ", sections " << result.sections.size() << ")" << std::endl;
    return result;
}

void Timeline::undoRippleInsertTime(RippleInsertResult& record) {
    if (!record.success) return;

    // Restore section breaks (reverse the +D).
    {
        std::unique_lock lock(m_sectionsMutex);
        for (auto& sr : record.sections) {
            auto it = std::lower_bound(m_sections.begin(), m_sections.end(), sr.newBreakFrame,
                [](const Section& s, FrameNumber v) { return s.breakFrame < v; });
            if (it != m_sections.end() && it->breakFrame == sr.newBreakFrame) {
                it->breakFrame = sr.oldBreakFrame;
            }
        }
        std::sort(m_sections.begin(), m_sections.end(),
                  [](const Section& a, const Section& b) { return a.breakFrame < b.breakFrame; });
    }
    record.sections.clear();

    // Restore cue frames. THREADING: lock-free m_cueTags mutation — see the
    // note at the rippleInsertTime cue-shift site (editor-thread-only readers).
    for (auto& cr : record.cues) {
        for (auto& cue : m_cueTags) {
            if (cue.number == cr.number) { cue.frame = cr.oldFrame; break; }
        }
    }
    record.cues.clear();

    // Restore keyframes (whole-component snapshots taken pre-mutation).
    for (const LayerTiming& t : record.keyframes) applyKeyframes(t);
    record.keyframes.clear();

    // Restore lengthened (spanning) clips' duration.
    for (auto& rr : record.lengthened) {
        if (!m_registry.valid(rr.entity)) continue;
        writeRipplePlacement(m_registry, rr.entity, rr.oldStartFrame, rr.oldDuration);
    }
    record.lengthened.clear();

    // Restore shifted start frames.
    for (auto& s : record.shifted) {
        if (!m_registry.valid(s.entity)) continue;
        RipplePlacement p = readRipplePlacement(m_registry, s.entity);
        writeRipplePlacement(m_registry, s.entity, s.oldStartFrame, p.duration);
    }
    record.shifted.clear();
    record.success = false;
}

Timeline::RippleDeleteResult Timeline::rippleDeleteTime(FrameNumber rangeStart, FrameNumber rangeEnd) {
    RippleDeleteResult result{};
    if (rangeStart < 0 || rangeEnd <= rangeStart) {
        std::cerr << "[Timeline] rippleDeleteTime: bad range [" << rangeStart << ", " << rangeEnd << ")" << std::endl;
        return result;
    }
    const FrameNumber removeDur = rangeEnd - rangeStart;

    // Collect the entities to act on first, because snapshot-delete mutates
    // track->layers underneath the iteration.
    std::vector<entt::entity> entities;
    for (entt::entity trackEntity : m_tracks) {
        auto* track = m_registry.try_get<TimelineTrack>(trackEntity);
        if (!track) continue;
        for (entt::entity e : track->layers) {
            if (readRipplePlacement(m_registry, e).valid) entities.push_back(e);
        }
    }

    for (entt::entity e : entities) {
        RipplePlacement p = readRipplePlacement(m_registry, e);
        if (!p.valid) continue;
        const FrameNumber startF = p.startFrame;
        const FrameNumber endF   = startF + p.duration;

        const bool fullyInside    = (startF >= rangeStart && endF <= rangeEnd);
        const bool straddlesStart = (startF < rangeStart && endF > rangeStart && endF <= rangeEnd);
        const bool straddlesEnd   = (startF >= rangeStart && startF < rangeEnd && endF > rangeEnd);
        const bool spansRange     = (startF < rangeStart && endF > rangeEnd);
        const bool entirelyAfter  = (startF >= rangeEnd);

        if (fullyInside) {
            LayerSnapshot snap = captureLayer(e);
            if (snap.valid()) {
                result.deleted.push_back(std::move(snap));
                parkLayer(e);
            }
        } else if (straddlesStart) {
            // Range cuts off this entity's tail — keep only the head up to
            // rangeStart.
            result.resized.push_back({e, startF, p.duration, -1});
            writeRipplePlacement(m_registry, e, startF, rangeStart - startF);
        } else if (straddlesEnd) {
            // Range cuts off this entity's head — survivor starts at rangeStart
            // (post-shift) and keeps the [rangeEnd, endF) tail, with the same
            // content.
            FrameNumber oldMediaStart = -1, oldLead = 0;
            if (p.isClip) {
                if (auto* clip = m_registry.try_get<Clip>(e)) {
                    oldMediaStart = clip->mediaStartFrame;
                    oldLead       = clip->leadFrames;
                    trimClipFront(*clip, rangeEnd - startF, m_frameRate);
                }
            } else if (auto* pre = m_registry.try_get<PrecompInstance>(e)) {
                oldMediaStart = pre->innerStartFrame;  // unchanged
                oldLead       = pre->leadFrames;
                pre->leadFrames += rangeEnd - startF;
            }
            // The animation stays with the picture.
            result.keyframes.push_back(captureTiming(e));
            editKeyframes(m_registry, e, [&](std::vector<Keyframe>& keys) {
                keys = splitKeyframesAt(keys, rangeEnd - startF).right;
            });
            result.resized.push_back({e, startF, p.duration, oldMediaStart, oldLead});
            writeRipplePlacement(m_registry, e, rangeStart, endF - rangeEnd);
        } else if (spansRange) {
            // Range carved out of the middle — shorten by removeDur, and on the
            // keyframe track drop the deleted clip-relative window and pull the
            // tail keyframes back.
            const FrameNumber relStart = rangeStart - startF;
            const FrameNumber relEnd   = rangeEnd - startF;
            result.keyframes.push_back(captureTiming(e));
            editKeyframes(m_registry, e, [&](std::vector<Keyframe>& keys) {
                std::erase_if(keys, [&](const Keyframe& k) {
                    return k.frame >= relStart && k.frame < relEnd;
                });
                for (Keyframe& k : keys) {
                    if (k.frame >= relEnd) k.frame -= removeDur;
                }
            });
            result.resized.push_back({e, startF, p.duration, -1});
            writeRipplePlacement(m_registry, e, startF, p.duration - removeDur);
        } else if (entirelyAfter) {
            result.shifted.push_back({e, startF});
            writeRipplePlacement(m_registry, e, startF - removeDur, p.duration);
        }
        // else: entirely before rangeStart — untouched.
    }

    // Cues: inside the range → deleted; after → shift left.
    // THREADING: lock-free m_cueTags rebuild — see the note at the
    // rippleInsertTime cue-shift site (editor-thread-only readers; a future
    // show-thread cue reader must add a guard like m_sectionsMutex).
    {
        std::vector<CueTag> survivors;
        survivors.reserve(m_cueTags.size());
        for (auto& cue : m_cueTags) {
            if (cue.frame >= rangeStart && cue.frame < rangeEnd) {
                result.cuesDeleted.push_back(cue);
            } else if (cue.frame >= rangeEnd) {
                result.cuesShifted.push_back({cue.number, cue.frame});
                cue.frame -= removeDur;
                survivors.push_back(cue);
            } else {
                survivors.push_back(cue);
            }
        }
        m_cueTags = std::move(survivors);
    }

    // Sections: inside the range → deleted; after → shift left.
    {
        std::unique_lock lock(m_sectionsMutex);
        std::vector<Section> survivors;
        survivors.reserve(m_sections.size());
        for (auto& sec : m_sections) {
            if (sec.breakFrame >= rangeStart && sec.breakFrame < rangeEnd) {
                result.sectionsDeleted.push_back(sec);
            } else if (sec.breakFrame >= rangeEnd) {
                result.sectionsShifted.push_back({sec.breakFrame, sec.breakFrame - removeDur});
                sec.breakFrame -= removeDur;
                survivors.push_back(sec);
            } else {
                survivors.push_back(sec);
            }
        }
        m_sections = std::move(survivors);
        std::sort(m_sections.begin(), m_sections.end(),
                  [](const Section& a, const Section& b) { return a.breakFrame < b.breakFrame; });
    }

    result.success = true;
    std::cout << "[Timeline] rippleDeleteTime: removed [" << rangeStart << ", " << rangeEnd
              << ") (deleted " << result.deleted.size()
              << ", resized " << result.resized.size()
              << ", shifted " << result.shifted.size()
              << ", cues -" << result.cuesDeleted.size()
              << ", sections -" << result.sectionsDeleted.size() << ")" << std::endl;
    return result;
}

void Timeline::undoRippleDeleteTime(RippleDeleteResult& record) {
    if (!record.success) return;

    // Restore sections: un-shift survivors, re-insert deleted.
    {
        std::unique_lock lock(m_sectionsMutex);
        // The last one first: a break moves back to where the next one still is
        // otherwise, and the two get mixed up.
        for (auto sr = record.sectionsShifted.rbegin(); sr != record.sectionsShifted.rend(); ++sr) {
            auto it = std::lower_bound(m_sections.begin(), m_sections.end(), sr->newBreakFrame,
                [](const Section& s, FrameNumber v) { return s.breakFrame < v; });
            if (it != m_sections.end() && it->breakFrame == sr->newBreakFrame) {
                it->breakFrame = sr->oldBreakFrame;
            }
        }
        for (auto& sec : record.sectionsDeleted) {
            m_sections.push_back(sec);
        }
        std::sort(m_sections.begin(), m_sections.end(),
                  [](const Section& a, const Section& b) { return a.breakFrame < b.breakFrame; });
    }
    record.sectionsShifted.clear();
    record.sectionsDeleted.clear();

    // Restore cues: un-shift survivors, re-insert deleted. m_cueTags is sorted
    // by number; re-sort after re-inserting. THREADING: lock-free m_cueTags
    // mutation — see the note at the rippleInsertTime cue-shift site
    // (editor-thread-only readers; add a guard like m_sectionsMutex if a
    // show-thread cue reader is ever introduced).
    for (auto& cr : record.cuesShifted) {
        for (auto& cue : m_cueTags) {
            if (cue.number == cr.number) { cue.frame = cr.oldFrame; break; }
        }
    }
    for (auto& cue : record.cuesDeleted) {
        m_cueTags.push_back(cue);
    }
    std::sort(m_cueTags.begin(), m_cueTags.end(),
              [](const CueTag& a, const CueTag& b) { return a.number < b.number; });
    record.cuesShifted.clear();
    record.cuesDeleted.clear();

    // Restore shifted start frames.
    for (auto& s : record.shifted) {
        if (!m_registry.valid(s.entity)) continue;
        RipplePlacement p = readRipplePlacement(m_registry, s.entity);
        writeRipplePlacement(m_registry, s.entity, s.oldStartFrame, p.duration);
    }
    record.shifted.clear();

    // Restore resized (head/tail trim, spanning shorten) placements + media slip.
    for (auto& rr : record.resized) {
        if (!m_registry.valid(rr.entity)) continue;
        writeRipplePlacement(m_registry, rr.entity, rr.oldStartFrame, rr.oldDuration);
        if (rr.oldMediaStartFrame >= 0) {
            if (auto* clip = m_registry.try_get<Clip>(rr.entity)) {
                clip->mediaStartFrame = rr.oldMediaStartFrame;
                clip->leadFrames      = rr.oldLeadFrames;
            } else if (auto* pre = m_registry.try_get<PrecompInstance>(rr.entity)) {
                pre->leadFrames = rr.oldLeadFrames;
            }
        }
    }
    record.resized.clear();

    // Restore keyframes (whole-component snapshots).
    for (const LayerTiming& t : record.keyframes) applyKeyframes(t);
    record.keyframes.clear();

    // Deleted layers last, in reverse: each snapshot's layerIndex was taken
    // with the later ones still in place.
    for (auto it = record.deleted.rbegin(); it != record.deleted.rend(); ++it) {
        restoreLayer(*it);
    }
    record.deleted.clear();
    record.success = false;
}

// ============================================================================
// Section break points (Phase B refactor of the original region-style API).
// Vector kept sorted ascending by `breakFrame`; lookups are binary-search.
// ============================================================================

void Timeline::setFrameRate(double frameRate) {
    if (!(frameRate > 0.0)) return;  // everything divides by it
    std::unique_lock lock(m_sectionsMutex);
    m_frameRate = frameRate;
}

void Timeline::clearSections() {
    std::unique_lock lock(m_sectionsMutex);
    m_sections.clear();
}

bool Timeline::addSectionBreak(FrameNumber breakFrame,
                               uint32_t color, double fadeSeconds) {
    std::unique_lock lock(m_sectionsMutex);
    auto it = std::lower_bound(m_sections.begin(), m_sections.end(), breakFrame,
        [](const Section& s, FrameNumber v) { return s.breakFrame < v; });
    if (it != m_sections.end() && it->breakFrame == breakFrame) {
        std::cerr << "[Timeline] addSectionBreak: rejected duplicate break at "
                  << breakFrame << std::endl;
        return false;
    }
    Section sec;
    sec.breakFrame  = breakFrame;
    sec.color       = color;
    sec.fadeSeconds = fadeSeconds;
    m_sections.insert(it, std::move(sec));
    return true;
}

bool Timeline::removeSectionBreak(FrameNumber breakFrame) {
    std::unique_lock lock(m_sectionsMutex);
    auto it = std::lower_bound(m_sections.begin(), m_sections.end(), breakFrame,
        [](const Section& s, FrameNumber v) { return s.breakFrame < v; });
    if (it == m_sections.end() || it->breakFrame != breakFrame) {
        return false;
    }
    m_sections.erase(it);
    if (m_selectedSectionBreakFrame == breakFrame) {
        m_selectedSectionBreakFrame.reset();
    }
    return true;
}

bool Timeline::editSectionBreak(FrameNumber oldBreakFrame, FrameNumber newBreakFrame,
                                uint32_t newColor, double newFadeSeconds) {
    std::unique_lock lock(m_sectionsMutex);
    auto oldIt = std::lower_bound(m_sections.begin(), m_sections.end(), oldBreakFrame,
        [](const Section& s, FrameNumber v) { return s.breakFrame < v; });
    if (oldIt == m_sections.end() || oldIt->breakFrame != oldBreakFrame) {
        std::cerr << "[Timeline] editSectionBreak: no break at "
                  << oldBreakFrame << std::endl;
        return false;
    }

    if (newBreakFrame != oldBreakFrame) {
        auto collide = std::lower_bound(m_sections.begin(), m_sections.end(), newBreakFrame,
            [](const Section& s, FrameNumber v) { return s.breakFrame < v; });
        if (collide != m_sections.end() && collide->breakFrame == newBreakFrame) {
            std::cerr << "[Timeline] editSectionBreak: a break already exists at "
                      << newBreakFrame << std::endl;
            return false;
        }
    }

    if (newBreakFrame == oldBreakFrame) {
        oldIt->color       = newColor;
        oldIt->fadeSeconds = newFadeSeconds;
    } else {
        Section updated;
        updated.breakFrame  = newBreakFrame;
        updated.color       = newColor;
        updated.fadeSeconds = newFadeSeconds;
        m_sections.erase(oldIt);
        auto insertIt = std::lower_bound(m_sections.begin(), m_sections.end(), updated.breakFrame,
            [](const Section& s, FrameNumber v) { return s.breakFrame < v; });
        m_sections.insert(insertIt, std::move(updated));
        if (m_selectedSectionBreakFrame == oldBreakFrame) {
            m_selectedSectionBreakFrame = newBreakFrame;
        }
    }
    return true;
}

const Timeline::Section* Timeline::findNextBreakAfter(FrameNumber afterFrame) const {
    // Editor-thread-only caller; no lock needed here.
    auto it = std::upper_bound(m_sections.begin(), m_sections.end(), afterFrame,
        [](FrameNumber v, const Section& s) { return v < s.breakFrame; });
    if (it == m_sections.end()) return nullptr;
    return &(*it);
}

const Timeline::Section* Timeline::findSectionBreakNear(FrameNumber frame, FrameNumber tolerance) const {
    // Editor-thread-only caller; no lock needed here.
    if (m_sections.empty()) return nullptr;
    auto it = std::lower_bound(m_sections.begin(), m_sections.end(), frame,
        [](const Section& s, FrameNumber v) { return s.breakFrame < v; });
    const Section* best = nullptr;
    FrameNumber bestDelta = std::numeric_limits<FrameNumber>::max();
    auto consider = [&](std::vector<Section>::const_iterator candidate) {
        if (candidate == m_sections.end()) return;
        FrameNumber delta = std::llabs(static_cast<long long>(candidate->breakFrame - frame));
        if (delta <= tolerance && delta < bestDelta) {
            bestDelta = delta;
            best = &(*candidate);
        }
    };
    consider(it);
    if (it != m_sections.begin()) consider(std::prev(it));
    return best;
}

std::pair<std::vector<Timeline::Section>, double>
Timeline::copySectionsAndRate() const {
    std::shared_lock lock(m_sectionsMutex);
    return { m_held ? m_held->sections : m_sections, m_frameRate };
}

void Timeline::holdForPlayback() {
    std::unique_lock lock(m_sectionsMutex);
    m_held = Held{m_sections, m_cueTags};
    m_heldDuration.store(getDuration(), std::memory_order_relaxed);
}

void Timeline::releasePlayback() {
    std::unique_lock lock(m_sectionsMutex);
    m_held.reset();
    m_heldDuration.store(-1, std::memory_order_relaxed);
}

const CueTag* Timeline::findPlaybackCue(double number) const {
    const auto& cues = playbackCues();
    const auto  it   = std::find_if(cues.begin(), cues.end(),
                                    [&](const CueTag& c) { return c.number == number; });
    return it != cues.end() ? &*it : nullptr;
}

void Timeline::snapshotSectionsAndRate(FrameNumber currentFrame,
                                       double&   outFrameRate,
                                       int&      outActiveIdx,
                                       int64_t&  outActiveFrame,
                                       int&      outNextIdx,
                                       int64_t&  outNextFrame) const {
    std::shared_lock lock(m_sectionsMutex);
    const auto& sections = m_held ? m_held->sections : m_sections;
    outFrameRate  = m_frameRate;
    outActiveIdx  = -1;
    outNextIdx    = -1;
    outActiveFrame = 0;
    outNextFrame   = 0;
    for (int i = 0; i < static_cast<int>(sections.size()); ++i) {
        // breakFrame is already an integer timeline frame.
        auto bf = static_cast<int64_t>(sections[i].breakFrame);
        if (bf <= static_cast<int64_t>(currentFrame)) {
            outActiveIdx   = i;
            outActiveFrame = bf;
        } else if (outNextIdx == -1) {
            outNextIdx   = i;
            outNextFrame = bf;
        }
    }
}

// ============================================================================
// Cue tags
// ============================================================================

bool Timeline::addCueTag(CueTag tag) {
    auto it = std::lower_bound(m_cueTags.begin(), m_cueTags.end(), tag.number,
        [](const CueTag& c, double v) { return c.number < v; });
    if (it != m_cueTags.end() && it->number == tag.number) {
        std::cerr << "[Timeline] addCueTag: rejected duplicate cue number "
                  << tag.number << std::endl;
        return false;
    }
    m_cueTags.insert(it, std::move(tag));
    return true;
}

bool Timeline::removeCueTag(double number) {
    auto it = std::lower_bound(m_cueTags.begin(), m_cueTags.end(), number,
        [](const CueTag& c, double v) { return c.number < v; });
    if (it == m_cueTags.end() || it->number != number) {
        return false;
    }
    m_cueTags.erase(it);
    if (m_selectedCueNumber == number) m_selectedCueNumber.reset();
    return true;
}

const CueTag* Timeline::findCueTag(double number) const {
    auto it = std::lower_bound(m_cueTags.begin(), m_cueTags.end(), number,
        [](const CueTag& c, double v) { return c.number < v; });
    if (it == m_cueTags.end() || it->number != number) return nullptr;
    return &(*it);
}

bool Timeline::editCueTag(double oldNumber, double newNumber,
                          FrameNumber newFrame, std::string newLabel) {
    auto oldIt = std::lower_bound(m_cueTags.begin(), m_cueTags.end(), oldNumber,
        [](const CueTag& c, double v) { return c.number < v; });
    if (oldIt == m_cueTags.end() || oldIt->number != oldNumber) {
        std::cerr << "[Timeline] editCueTag: no cue with number " << oldNumber << std::endl;
        return false;
    }

    if (newNumber != oldNumber) {
        // Reject collisions with other cues. Self-match is fine because we'll
        // erase the old slot before inserting at the new one.
        auto collide = std::lower_bound(m_cueTags.begin(), m_cueTags.end(), newNumber,
            [](const CueTag& c, double v) { return c.number < v; });
        if (collide != m_cueTags.end() && collide->number == newNumber) {
            std::cerr << "[Timeline] editCueTag: cue number " << newNumber
                      << " already exists" << std::endl;
            return false;
        }
    }

    // Mutate in place when number didn't change; otherwise erase + sorted-insert.
    if (newNumber == oldNumber) {
        oldIt->frame = newFrame;
        oldIt->label = std::move(newLabel);
    } else {
        CueTag updated{newNumber, newFrame, std::move(newLabel)};
        m_cueTags.erase(oldIt);
        auto insertIt = std::lower_bound(m_cueTags.begin(), m_cueTags.end(), updated.number,
            [](const CueTag& c, double v) { return c.number < v; });
        m_cueTags.insert(insertIt, std::move(updated));
        if (m_selectedCueNumber == oldNumber) m_selectedCueNumber = newNumber;
    }
    return true;
}

// static
void Timeline::syncLayerFromClip(entt::registry& registry, entt::entity entity) {
    const auto* clip = registry.try_get<Clip>(entity);
    auto* layer = registry.try_get<Layer>(entity);
    if (!clip || !layer) return;
    layer->startFrame = clip->startFrame;
    layer->duration   = clip->duration;
}

} // namespace entity
