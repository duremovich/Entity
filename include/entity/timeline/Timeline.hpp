#pragma once

#include "entity/core/Types.hpp"
#include "entity/components/AnimatedProperties.hpp"
#include "entity/components/Clip.hpp"
#include "entity/components/GenerativeLayer.hpp"
#include "entity/components/Layer.hpp"
#include "entity/components/MediaLayer.hpp"
#include "entity/components/MunchersGameState.hpp"
#include "entity/components/ObjectAnimationLayer.hpp"
#include "entity/components/TextLayerState.hpp"
#include "entity/components/Transform.hpp"
#include "entity/components/AudioSource.hpp"
#include "entity/components/TrackUiState.hpp"
#include "entity/timeline/CueTag.hpp"
#include "entity/timeline/LayerSnapshot.hpp"
#include <entt/entt.hpp>
#include <array>
#include <vector>
#include <algorithm>
#include <utility>
#include <string>
#include <functional>
#include <optional>
#include <unordered_set>
#include <cmath>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <mutex>
#include <shared_mutex>

namespace entity {

// Called for every layer that appears on the timeline by split, duplicate,
// paste, undo or redo, so the Engine can attach its runtime resources.
// Parameters: layer entity, clip filepath (empty for layers without media)
using ClipCreatedCallback = std::function<void(entt::entity, const std::string&)>;

/**
 * PlaybackState - Current state of timeline playback
 */
enum class PlaybackState {
    Stopped,
    Playing,
    Paused
};

struct LayerPlacement {
    entt::entity track{entt::null};
    FrameNumber  startFrame{0};
    FrameNumber  duration{0};

    bool operator==(const LayerPlacement&) const = default;
};

struct TrackSnapshot {
    entt::entity                entity{entt::null};
    size_t                      index{0};
    std::optional<TrackUiState> uiState;
    std::vector<LayerSnapshot>  layers;  // in track order

    bool valid() const { return entity != entt::null; }
};

struct LayerTiming {
    entt::entity   layer{entt::null};
    LayerPlacement placement;
    std::optional<AnimatedProperties> keyframes;
    std::vector<std::pair<entt::entity, EffectAnimatedParameters>> effectKeyframes;
};

/**
 * Timeline - Manages timeline state, tracks, and playback
 *
 * The Timeline class manages:
 * - Current playback position and state
 * - List of track entities (stored in ECS with TimelineTrack component)
 * - Timeline duration and frame rate
 * - Playback control (play, pause, stop, seek)
 *
 * This is a non-ECS class that works alongside the ECS registry.
 * Tracks are represented as entities with TimelineTrack components.
 */
class Timeline {
public:
    Timeline(entt::registry& registry);
    ~Timeline() = default;

    /// MediaLayer::zOrder for a layer on this track: track 0 is frontmost.
    static constexpr uint32_t zOrderForTrack(uint32_t trackIndex) {
        return trackIndex < 1000u ? 1000u - trackIndex : 0u;
    }

    // Non-copyable
    Timeline(const Timeline&) = delete;
    Timeline& operator=(const Timeline&) = delete;

    /**
     * Update timeline (should be called every frame).
     * Advances current time if playing.
     * @param deltaTime Time elapsed since last frame (seconds)
     */
    void update(double deltaTime);

    // Playback control
    void play();
    void pause();
    void stop();
    void seek(Timecode time);

    // Time getters
    struct Playhead {
        Timecode time;
        Timecode played;  // two of these differ by what was played in between, without the jumps
    };
    // Both from the same moment.
    Playhead getPlayhead() const;
    Timecode getCurrentTime() const { return m_currentTime.load(std::memory_order_relaxed); }
    Timecode getDuration() const { return m_duration.load(std::memory_order_relaxed); }
    PlaybackState getPlaybackState() const { return m_playbackState.load(); }
    double getFrameRate() const { return m_frameRate; }

    // Scrubbing mode - when true, DecodeSystem won't trigger seeks (prevents buffer thrashing)
    void setScrubbing(bool scrubbing) { m_isScrubbing.store(scrubbing); }
    bool isScrubbing() const { return m_isScrubbing.load(); }

    // Seek-sync gate — when true, Timeline::update() does not advance the
    // playhead. Set by play() (Phase 4) before audio workers begin seeking;
    // released by SeekSyncController once all workers are primed. Cleared
    // automatically by pause(), stop(), seek(), and clear() so a stale gate
    // never locks the timeline.
    void setSeekSyncGate(bool v);
    bool isSeekSyncGated() const { return m_seekSyncGate.load(std::memory_order_acquire); }
    // Wall-clock nanoseconds (steady_clock) when the gate was last set by play().
    // SeekSyncController reads this to compute preroll elapsed time so the timeout
    // is measured from play()-time, not from the first tick() after play().
    int64_t getSeekSyncEngageTimeNs() const {
        return m_seekSyncEngageTimeNs.load(std::memory_order_acquire);
    }

    /**
     * Convert a frame number to a Timecode (microseconds).
     * Uses std::round so seekToFrame(N) -> getCurrentFrame() round-trips to N.
     */
    Timecode frameToTime(FrameNumber frame) const {
        return static_cast<Timecode>(std::round((frame / m_frameRate) * 1000000.0));
    }

    /**
     * Convert a Timecode (microseconds) to a frame number.
     * Rounds to nearest. Single source of truth for time->frame across the app.
     */
    FrameNumber timeToFrame(Timecode time) const {
        return static_cast<FrameNumber>(std::round((time / 1000000.0) * m_frameRate));
    }

    /**
     * Get current frame number based on timeline position.
     */
    FrameNumber getCurrentFrame() const { return timeToFrame(getCurrentTime()); }

    /**
     * Seek to a specific integer frame. Round-trip safe with getCurrentFrame().
     */
    void seekToFrame(FrameNumber frame) { seek(frameToTime(frame)); }

    // Time setters
    void setDuration(Timecode duration) { m_duration.store(duration, std::memory_order_relaxed); }
    void setFrameRate(double frameRate); // non-inline: takes exclusive lock on m_sectionsMutex

    // Track management
    entt::entity createTrack(const std::string& name);
    void deleteTrack(entt::entity track);

    /**
     * Insert a new empty track at the given position, shifting all tracks at
     * and after that index down by one. `index` is clamped to [0, trackCount].
     * Calls reindexTracks() so Layer::trackIndex and MediaLayer::zOrder are
     * consistent with the new order.
     * @return The new track entity.
     */
    entt::entity insertTrackAt(size_t index);

    const std::vector<entt::entity>& getTracks() const { return m_tracks; }
    size_t getTrackCount() const { return m_tracks.size(); }

    /**
     * Clear all tracks and clips from the timeline.
     * Used when loading a new project.
     */
    void clear();

    /**
     * Destroy a layer for good, along with its effects. Edits the user can undo
     * go through captureLayer() + parkLayer() instead.
     */
    void deleteClip(entt::entity clipEntity);

    // ============================================================================
    // Undoable layer edits
    //
    // Entity ids are the identity undo relies on: a layer that is removed and
    // brought back is the same entity, so every other command in the undo stack
    // still finds it. removal = captureLayer() + parkLayer(); undo of a removal
    // = restoreLayer(). See LayerSnapshot.hpp.
    // ============================================================================

    /** Snapshot of a layer. Invalid if it isn't on one of this timeline's tracks. */
    LayerSnapshot captureLayer(entt::entity layer) const;

    /** Take a layer off the timeline, keeping its id (and its effects' ids) reserved. */
    void parkLayer(entt::entity layer);

    /**
     * Undo of parkLayer: same entity, same track, same position in the track.
     * Fires the layer-created callback. When undoing several removals, restore
     * in the reverse order. False if the track is gone.
     */
    bool restoreLayer(const LayerSnapshot& snapshot);

    /** Independent copy on a new entity. Fires the layer-created callback. */
    entt::entity cloneLayer(const LayerSnapshot& snapshot, entt::entity trackEntity,
                            FrameNumber startFrame);

    /** Take a track and its layers off the timeline; restoreTrack() undoes it. */
    TrackSnapshot removeTrack(entt::entity track);
    bool restoreTrack(const TrackSnapshot& snapshot);

    /** Where a layer sits. nullopt if it isn't on a track. */
    std::optional<LayerPlacement> placementOf(entt::entity layer) const;

    /** Write start and duration to Clip and Layer, whichever the layer has. */
    static void writePlacement(entt::registry& registry, entt::entity layer,
                               FrameNumber start, FrameNumber duration);

    /** Move and resize several layers, all or nothing, and re-sort their tracks. */
    bool applyPlacements(const std::vector<std::pair<entt::entity, LayerPlacement>>& placements);

    /** The part of a layer a split changes. */
    LayerTiming captureTiming(entt::entity layer) const;
    bool applyTiming(const LayerTiming& timing);
    /** Only the keyframes of `t`, its effects' included. */
    void applyKeyframes(const LayerTiming& t);

    /**
     * Split a layer at a timeline frame. The original becomes the left half; the
     * right half is a full copy (effects, routing, audio, ...) whose keyframes
     * and media in-point continue where the left half stops.
     * @return The right half, or entt::null if the layer can't be split there.
     */
    entt::entity splitClip(entt::entity layer, FrameNumber splitFrame);

    /**
     * Find which track contains a clip.
     * @return Track entity containing the clip, or entt::null if not found
     */
    entt::entity findTrackForClip(entt::entity clipEntity) const;

    /**
     * Mirror Clip::startFrame / Clip::duration onto the entity's Layer component.
     * Called any time clip placement changes (split, duplicate, drag, trim, load).
     * No-op if the entity has no Layer component (pre-migration or non-clip entity).
     */
    static void syncLayerFromClip(entt::registry& registry, entt::entity entity);

    /**
     * Move a clip from one track to another.
     * @param clipEntity The clip to move
     * @param newTrackIndex The target track index
     * @return True if move was successful
     */
    bool moveClipToTrack(entt::entity clipEntity, int newTrackIndex);

    // Section break marker (full definition; the Section-break API block
    // below uses it). Defined here so RippleDeleteResult can hold sections
    // by value. Single point on the timeline; the owning m_sections vector is
    // kept sorted ascending by breakFrame.
    struct Section {
        FrameNumber breakFrame{0};      // Single point on the timeline (integer timeline frame)
        uint32_t    color{0xFF6090C8};  // ImU32 (ABGR), default cool blue
        double      fadeSeconds{0.0};   // auto-fade envelope duration, in seconds
    };

    // ============================================================================
    // Ripple time edits (Phase C #4) — undoable via the captured records below.
    // Helpers operate directly on the registry so they can be unit-tested
    // without spinning up an Engine; the matching Commands wrap these and
    // own the captured-state vectors for undo.
    // ============================================================================

    // Placement-bearing entity whose start frame moved. Used by both ripple
    // ops; archetype-generic (Clip / OA / Generative / Text / Signal — all
    // carry either a Clip or a Layer that the placement helpers read/write).
    struct ClipShiftRecord {
        entt::entity entity{entt::null};
        FrameNumber oldStartFrame{0};
    };
    // An entity whose duration changed (insert lengthen, delete head/tail
    // trim, delete-spanning shorten). For tail-trim of a Clip layer the
    // media in-point also slips — oldMediaStartFrame captures it (sentinel
    // -1 = "this record didn't touch mediaStartFrame", e.g. a Layer-only
    // entity or a non-tail case).
    struct ClipResizeRecord {
        entt::entity entity{entt::null};
        FrameNumber oldStartFrame{0};
        FrameNumber oldDuration{0};
        FrameNumber oldMediaStartFrame{-1};
        FrameNumber oldLeadFrames{0};
    };
    // Whole-component snapshot of an entity's keyframe tracks taken before a
    // ripple mutated them (insert keyframe-shift, delete keyframe-window
    // removal). hadAnimProps=false means the entity had no AnimatedProperties
    // before the op, so undo removes the component entirely.
    // A cue whose frame moved. Keyed by the cue's stable `number` (the
    // owning vector is sorted by number, not frame, so shifting frames never
    // reorders it).
    struct CueShiftRecord {
        double      number{0.0};
        FrameNumber oldFrame{0};
    };
    // A section break whose breakFrame moved.
    struct SectionShiftRecord {
        FrameNumber oldBreakFrame{0};
        FrameNumber newBreakFrame{0};
    };

    struct RippleInsertResult {
        bool success{false};
        std::vector<ClipShiftRecord>   shifted;   // start >= insertFrame, shifted +D
        std::vector<ClipResizeRecord>  lengthened;// spanning clips, duration += D
        std::vector<LayerTiming>   keyframes; // keyframe shift on spanning clips
        std::vector<CueShiftRecord>    cues;      // cues at/after insertFrame, +D
        std::vector<SectionShiftRecord> sections; // sections at/after insertFrame, +D
    };
    struct RippleDeleteResult {
        bool success{false};
        std::vector<ClipShiftRecord>   shifted;   // entirely after range, shifted -removeDur
        std::vector<ClipResizeRecord>  resized;   // head/tail straddle + spanning shorten
        std::vector<LayerTiming>   keyframes; // keyframe-window removal on spanning clips
        std::vector<LayerSnapshot>     deleted;   // fully-inside layers, parked
        std::vector<CueShiftRecord>    cuesShifted;  // cues after range, -removeDur
        std::vector<CueTag>            cuesDeleted;  // cues inside range, removed
        std::vector<SectionShiftRecord> sectionsShifted; // sections after range, -removeDur
        std::vector<Section>           sectionsDeleted; // sections inside range, removed
    };

    /**
     * Insert `durationFrames` of empty time at `insertFrame`. Spanning
     * clips (start < insertFrame < end) are LENGTHENED (duration += D) and
     * their keyframes at clip-relative frame >= (insertFrame - start) shift
     * +D; every entity starting at or after `insertFrame` shifts +D, across
     * all layer kinds. Cues and section breaks at/after `insertFrame` shift
     * +D too. Capture the returned record to undo.
     */
    RippleInsertResult rippleInsertTime(FrameNumber insertFrame, FrameNumber durationFrames);
    void undoRippleInsertTime(RippleInsertResult& record);

    /**
     * Delete the time span `[rangeStart, rangeEnd)` from every track, across
     * all layer kinds. Per entity: fully inside → removed; straddles
     * the range start → tail trimmed off; straddles the range end → head
     * trimmed and (for Clip layers) media in-point slipped so surviving
     * timeline positions show identical content; spans the whole range →
     * shortened with the deleted clip-relative keyframe window removed and
     * later keyframes pulled earlier; entirely after → shifted left by
     * `(rangeEnd - rangeStart)`. Cues / sections inside the range are deleted,
     * those after shift left. Capture the returned
     * record to undo.
     */
    RippleDeleteResult rippleDeleteTime(FrameNumber rangeStart, FrameNumber rangeEnd);
    void undoRippleDeleteTime(RippleDeleteResult& record);

    // Get registry reference
    entt::registry& getRegistry() { return m_registry; }
    const entt::registry& getRegistry() const { return m_registry; }

    // ============================================================================
    // Section break points (Phase B refactor of the original Phase C #5 region
    // type). Sections are now point markers that split the timeline into
    // contiguous spans -- span N is `[breaks[N].breakFrame, breaks[N+1].breakFrame)`
    // (or to the end of the timeline after the last break). The vector is kept
    // sorted ascending by `breakFrame`. `fadeSeconds` is serialized now;
    // Phase D activates it as the auto-fade envelope around boundary clips.
    // (struct Section is defined above, before the ripple-result structs that
    // hold it by value.)
    // ============================================================================

    const std::vector<Section>& getSections() const { return m_sections; }

    /** Hold (ADR-0031): from now on the show plays with the breaks, cues and length
     *  of this moment, whatever is edited. Editor thread. */
    void holdForPlayback();
    void releasePlayback();
    /** The cues the show plays with. Editor thread. */
    const std::vector<CueTag>& playbackCues() const { return m_held ? m_held->cues : m_cueTags; }
    const CueTag* findPlaybackCue(double number) const;

    /** Thread-safe copy of the section list the show plays with (the held one
     *  during a hold) + current frame rate for callers
     *  that need to iterate sections under a lock without holding the lock
     *  across the iteration. Returns a value pair so the caller can release
     *  the shared lock before doing any heavy work.
     *  Safe to call from the show thread. */
    std::pair<std::vector<Section>, double> copySectionsAndRate() const;

    /** Thread-safe snapshot of sections + frame rate for plugin worker threads.
     *  Takes a shared lock on m_sectionsMutex internally. Outputs active and
     *  next section index/frame relative to `currentFrame`. Indices are -1
     *  when there is no active / next section. */
    void snapshotSectionsAndRate(FrameNumber currentFrame,
                                 double&   outFrameRate,
                                 int&      outActiveIdx,
                                 int64_t&  outActiveFrame,
                                 int&      outNextIdx,
                                 int64_t&  outNextFrame) const;

    /** Insert a section break at the given integer timeline frame. Returns
     *  false if a break already exists at that exact frame. Sorted-insert; no
     *  snapping (callers snap to the tick grid before invoking). */
    bool addSectionBreak(FrameNumber breakFrame,
                         uint32_t color = 0xFF6090C8, double fadeSeconds = 0.0);

    /** Remove the break at `breakFrame`. Returns true on success. */
    bool removeSectionBreak(FrameNumber breakFrame);

    /** Edit an existing break. If `newBreakFrame != oldBreakFrame`, fails when
     *  another break already sits at `newBreakFrame`. Re-sorts on change. */
    bool editSectionBreak(FrameNumber oldBreakFrame, FrameNumber newBreakFrame,
                          uint32_t newColor, double newFadeSeconds);

    /** Look up the first break strictly after `afterFrame`. Binary search.
     *  nullptr if none. */
    const Section* findNextBreakAfter(FrameNumber afterFrame) const;

    /** Find a break within ±tolerance frames of `frame`. Used by the ruler
     *  hit-test for right-click on a break line. nullptr if none. */
    const Section* findSectionBreakNear(FrameNumber frame, FrameNumber tolerance) const;

    /** Drop every section. Used by Timeline::clear() and the project loader. */
    void clearSections(); // non-inline: takes exclusive lock on m_sectionsMutex

    /** True when the SectionScheduler has parked the playhead at a break this
     *  tick. UI uses this for spacebar dispatch + playhead visual feedback;
     *  Engine reads it before enqueueing TogglePlayPause vs SectionGo. */
    bool sectionAtBreak() const { return m_atSectionBreak.load(); }
    void setSectionAtBreak(bool v) { m_atSectionBreak.store(v); }

    /** Show thread: pause on `breakFrame` and raise sectionAtBreak(). */
    void parkAtBreak(FrameNumber breakFrame);

    /**
     * sectionAtBreak(), but never in the middle of parkAtBreak(), where the
     * playhead already stands still and the flag isn't up yet. For deciding what
     * a GO means.
     */
    bool isParkedAtBreak() const;

    /**
     * Lowers sectionAtBreak() if the timeline plays. Breaks aren't looked for while
     * it is up. True if it did. A park that happens right now stays.
     */
    bool clearBreakIfPlaying();

    // Section-break selection — mutually exclusive with clip/screen/projector/cue
    // (mirrors the cue-selection slot from Phase A). Setting a break clears the
    // others; setting any of the others clears this. Selection is stored by
    // breakFrame because vector indices shift across edits.
    void setSelectedSectionBreak(std::optional<FrameNumber> breakFrame) {
        m_selectedSectionBreakFrame = breakFrame;
        if (breakFrame.has_value()) {
            m_selectedClip = entt::null;
            m_selectedClips.clear();
            m_selectedScreen = entt::null;
            m_selectedProjector = entt::null;
            m_selectedProp = entt::null;
            m_selectedCueNumber.reset();
        }
    }
    std::optional<FrameNumber> getSelectedSectionBreak() const {
        return m_selectedSectionBreakFrame;
    }

    // ============================================================================
    // Cue tags — numbered timeline markers fired by command to seek-and-play.
    // Sorted ascending by `number`; uniqueness enforced on insert/edit.
    // ============================================================================
    const std::vector<CueTag>& getCueTags() const { return m_cueTags; }

    /** Insert a cue. Returns false if a cue with the same `number` already
     *  exists (no-op in that case). Sorted insert via lower_bound. */
    bool addCueTag(CueTag tag);

    /** Remove the cue with the given number. Returns true if a cue was
     *  removed. */
    bool removeCueTag(double number);

    /** Look up a cue by number. Returns nullptr if absent. */
    const CueTag* findCueTag(double number) const;

    /** Edit an existing cue. If `newNumber != oldNumber`, fails when
     *  another cue already uses `newNumber`. Re-sorts the vector if the
     *  number changed. Returns true on success. */
    bool editCueTag(double oldNumber, double newNumber,
                    FrameNumber newFrame, std::string newLabel);

    /** Drop every cue. Used by Timeline::clear() and the project loader. */
    void clearCueTags() { m_cueTags.clear(); }

    // Selection management.
    //
    // Two-tier clip selection (Phase 12): m_selectedClip is the PRIMARY (last-
    // clicked) clip — PropertyWindow and every existing single-select consumer
    // read it unchanged. m_selectedClips is the full ordered, deduped multi-
    // selection set; m_selectedClip is always its primary member (or null when
    // the set is empty). setSelectedClip(e) resets the set to {e}, so callers
    // that don't care about multi-select behave exactly as before.
    void setSelectedClip(entt::entity clip) {
        m_selectedClip = clip;
        m_selectedClips.clear();
        if (clip != entt::null) {
            m_selectedClips.push_back(clip);
            m_selectedCueNumber.reset();
            m_selectedSectionBreakFrame.reset();
            // Clip selection doesn't fight with prop selection in the same way
            // it doesn't fight with screen/projector — we keep all four slots
            // independent so the user can have a clip and a prop selected at
            // once if they want to compare. The mutual exclusion is between
            // *stage* primitives (screen/projector/prop) only.
        }
    }
    entt::entity getSelectedClip() const { return m_selectedClip; }

    // ---- Multi-select (Phase 12) -------------------------------------------
    // The full selection set, in click order (deduped). Primary is the last
    // element conceptually, but is tracked explicitly via m_selectedClip.
    const std::vector<entt::entity>& getSelectedClips() const { return m_selectedClips; }

    bool isSelected(entt::entity clip) const {
        return std::find(m_selectedClips.begin(), m_selectedClips.end(), clip)
               != m_selectedClips.end();
    }

    // Toggle a clip in/out of the set (ctrl-click). Adding makes it primary;
    // removing the primary repoints the primary at the new last member (or
    // null when the set empties).
    void toggleSelected(entt::entity clip) {
        if (clip == entt::null) return;
        auto it = std::find(m_selectedClips.begin(), m_selectedClips.end(), clip);
        if (it != m_selectedClips.end()) {
            m_selectedClips.erase(it);
            m_selectedClip = m_selectedClips.empty() ? entt::null
                                                     : m_selectedClips.back();
        } else {
            m_selectedClips.push_back(clip);
            m_selectedClip = clip;  // newly toggled-on becomes primary
            m_selectedCueNumber.reset();
            m_selectedSectionBreakFrame.reset();
        }
    }

    // Replace the whole set (rubber band / programmatic). Primary becomes the
    // last entry; an empty list clears the clip selection. Deduped in order.
    void setSelection(const std::vector<entt::entity>& clips) {
        m_selectedClips.clear();
        for (entt::entity e : clips) {
            if (e != entt::null && !isSelected(e)) m_selectedClips.push_back(e);
        }
        m_selectedClip = m_selectedClips.empty() ? entt::null : m_selectedClips.back();
        if (!m_selectedClips.empty()) {
            m_selectedCueNumber.reset();
            m_selectedSectionBreakFrame.reset();
        }
    }

    // Make `clip` the primary without disturbing set membership (plain click on
    // an already-selected clip — keeps the group for a potential group drag).
    void setPrimaryClip(entt::entity clip) {
        if (clip != entt::null && isSelected(clip)) m_selectedClip = clip;
    }

    // (trackIndex, layerIndex) of a clip, or {-1,-1} if not on any track.
    // Used by command call sites that address clips by stable indices rather
    // than runtime entity ids (e.g. capturing DeleteClipsCommand targets at
    // enqueue time). Defined in Timeline.cpp (needs TimelineTrack).
    std::pair<int, int> clipIndices(entt::entity clip) const;

    void setSelectedScreen(entt::entity screen) {
        m_selectedScreen = screen;
        m_selectedProjector = entt::null;
        m_selectedProp = entt::null;
        if (screen != entt::null) {
            m_selectedCueNumber.reset();
            m_selectedSectionBreakFrame.reset();
        }
    }
    entt::entity getSelectedScreen() const { return m_selectedScreen; }

    void setSelectedProjector(entt::entity projector) {
        m_selectedProjector = projector;
        m_selectedScreen = entt::null;
        m_selectedProp = entt::null;
        if (projector != entt::null) {
            m_selectedCueNumber.reset();
            m_selectedSectionBreakFrame.reset();
        }
    }
    entt::entity getSelectedProjector() const { return m_selectedProjector; }

    // Prop selection — mutually exclusive with screen/projector. Props are
    // pre-vis-only stage geometry (see Prop.hpp); selecting one drives the
    // PropsWindow highlight, the 3D stage view's selection wireframe, and
    // the PropertyWindow's prop pane.
    void setSelectedProp(entt::entity prop) {
        m_selectedProp = prop;
        m_selectedScreen = entt::null;
        m_selectedProjector = entt::null;
        if (prop != entt::null) {
            m_selectedCueNumber.reset();
            m_selectedSectionBreakFrame.reset();
        }
    }
    entt::entity getSelectedProp() const { return m_selectedProp; }

    // Cue selection — mutually exclusive with clip/screen/projector/section.
    // Setting a cue clears the others; setting any of the others clears this.
    void setSelectedCueNumber(std::optional<double> number) {
        m_selectedCueNumber = number;
        if (number.has_value()) {
            m_selectedClip = entt::null;
            m_selectedClips.clear();  // or Delete would take them
            m_selectedScreen = entt::null;
            m_selectedProjector = entt::null;
            m_selectedProp = entt::null;
            m_selectedSectionBreakFrame.reset();
        }
    }
    std::optional<double> getSelectedCueNumber() const { return m_selectedCueNumber; }

    // Clear all selection (deselect clip, screen, projector, cue, section break)
    void clearSelection() {
        m_selectedClip = entt::null;
        m_selectedClips.clear();
        m_selectedScreen = entt::null;
        m_selectedProjector = entt::null;
        m_selectedProp = entt::null;
        m_selectedCueNumber.reset();
        m_selectedSectionBreakFrame.reset();
    }

    // Expansion state (for twirl-down property tracks)
    void setTrackExpanded(entt::entity track, bool expanded) {
        if (expanded) {
            m_expandedTracks.insert(static_cast<uint32_t>(track));
        } else {
            m_expandedTracks.erase(static_cast<uint32_t>(track));
        }
    }
    bool isTrackExpanded(entt::entity track) const {
        return m_expandedTracks.count(static_cast<uint32_t>(track)) > 0;
    }

    // Global "hide shy tracks" toggle (Phase 9). Editor view-state only —
    // never read by compositing. When true, tracks whose TrackUiState::shy is
    // set are skipped in the timeline's row layout (renderers + hit-tests).
    // Persisted at project["timeline"]["hideShyTracks"].
    bool getHideShyTracks() const { return m_hideShyTracks; }
    void setHideShyTracks(bool hide) { m_hideShyTracks = hide; }
    void setClipExpanded(entt::entity clip, bool expanded) {
        if (expanded) {
            m_expandedClips.insert(static_cast<uint32_t>(clip));
        } else {
            m_expandedClips.erase(static_cast<uint32_t>(clip));
        }
    }
    bool isClipExpanded(entt::entity clip) const {
        return m_expandedClips.count(static_cast<uint32_t>(clip)) > 0;
    }

    /**
     * Set callback for when new clips are created (split, duplicate).
     * Engine uses this to create decoders and GPU resources.
     */
    void setClipCreatedCallback(ClipCreatedCallback callback) { m_clipCreatedCallback = callback; }

private:
    entt::registry& m_registry;

    // Timeline state. m_currentTime and m_playbackState are atomic because
    // both the editor and show threads touch them. The show thread owns the
    // per-frame playback advance (Timeline::update, called unconditionally in
    // Engine::showThreadMain) and — since NEW-08 — also snaps + pauses the
    // playhead when its section-break detector fires (a seek() call). The
    // editor thread owns user-driven scrub / seek / play / pause / stop and
    // project load. Reads (getCurrentTime / getCurrentFrame / getPlaybackState)
    // happen on both threads, including buildRenderFrame / buildSceneSnapshot.
    std::atomic<Timecode> m_currentTime{0};
    double m_timeRemainder{0.0};  // update() only: microseconds not counted yet
    // Written by the editor, read by the show thread's update().
    std::atomic<Timecode> m_duration{600000000};  // Default: 10 minutes = 600 seconds = 600,000,000 microseconds
    std::atomic<PlaybackState> m_playbackState{PlaybackState::Stopped};
    std::atomic<bool> m_isScrubbing{false};  // True during drag-scrubbing (prevents decoder seeks)
    std::atomic<bool>    m_seekSyncGate{false};         // Set by play() (Phase 4); released by SeekSyncController when all audio workers are primed
    std::atomic<int64_t> m_seekSyncEngageTimeNs{0};    // Steady-clock ns at last gate engage (for controller timeout)
    std::atomic<int64_t> m_startedNs{0};   // Play, or the gate opening after it
    Timecode           m_jumped{0};  // how far everything but playback has moved the playhead
    mutable std::mutex m_jumpMutex;  // m_jumped, together with the jump itself
    // Every move of the playhead that is not playback.
    void jumpTo(Timecode time);
    double m_frameRate{30.0};

    // Track entities (stored in ECS)
    std::vector<entt::entity> m_tracks;

    // Guards m_sections and m_frameRate for cross-thread reads by plugin
    // worker threads (e.g. osc-sender). Editor thread takes exclusive lock
    // on all writes; plugin threads take shared lock via snapshotSectionsAndRate().
    mutable std::shared_mutex m_sectionsMutex;
    mutable std::mutex m_parkMutex;

    // Named time-range sections, persisted in project files.
    std::vector<Section> m_sections;

    // Numbered cue markers, sorted ascending by `number`. Persisted at v9.
    std::vector<CueTag> m_cueTags;

    struct Held {
        std::vector<Section> sections;  // guarded by m_sectionsMutex, like m_sections
        std::vector<CueTag>  cues;
    };
    std::optional<Held>   m_held;
    std::atomic<Timecode> m_heldDuration{-1};  // -1 = not held

    // Selection state. m_selectedClip is the PRIMARY clip (single-select API,
    // unchanged consumers); m_selectedClips is the full ordered multi-select
    // set (Phase 12), always containing the primary when non-empty.
    entt::entity m_selectedClip{entt::null};
    std::vector<entt::entity> m_selectedClips;
    entt::entity m_selectedScreen{entt::null};
    entt::entity m_selectedProjector{entt::null};
    entt::entity m_selectedProp{entt::null};
    std::optional<double> m_selectedCueNumber;
    // Section breaks are identified by their breakFrame because vector
    // indices shift across edits and break entries don't have a stable
    // identifier other than their position in time.
    std::optional<FrameNumber> m_selectedSectionBreakFrame;
    std::unordered_set<uint32_t> m_expandedTracks;
    std::unordered_set<uint32_t> m_expandedClips;

    // Global "hide shy tracks" view-state toggle (Phase 9). Editor-only.
    bool m_hideShyTracks{false};

    // Set by SectionScheduler when the playhead has just been parked at a
    // break this tick. Atomic so UI/keyboard threads can read coherently.
    std::atomic<bool> m_atSectionBreak{false};

    // Callback for clip creation
    ClipCreatedCallback m_clipCreatedCallback;

    /**
     * Re-derive TimelineTrack::trackIndex, Layer::trackIndex, and
     * MediaLayer::zOrder for every track in m_tracks order. Called after
     * any insertion or deletion that changes track positions.
     */
    void reindexTracks();

    void detachLayer(entt::entity layer);         // off its track and out of the selection
    void dropFromSelection(entt::entity layer);
    int  trackIndexOf(entt::entity track) const;  // -1 if not one of ours
    void assignTrack(entt::entity layer, int trackIndex);
    void notifyLayerCreated(entt::entity layer);
};

// ============================================================================
// Section color palette (Round-3 Phase 2 — auto-coloring).
// 8-entry ABGR palette. The implicit first segment uses index 0; UI-driven
// adds index by `getSections().size() + 1` so the first user-added break
// gets palette[1] and successive breaks rotate through the palette.
// `addSectionBreak` keeps its blue default for backward-compat with
// serialized projects + scripted creation; the UI add path passes a
// palette-derived color explicitly.
// ============================================================================
namespace sectionPalette {

inline constexpr std::array<uint32_t, 8> kSectionColors = {
    0xFF6090C8u,  // cool blue (matches addSectionBreak default)
    0xFFE07A7Au,  // coral
    0xFF7AC07Au,  // jade green
    0xFFD0A050u,  // amber
    0xFF9870C0u,  // violet
    0xFF50B0C0u,  // teal
    0xFFC07AA0u,  // rose
    0xFF80A050u,  // olive
};

inline uint32_t pickColor(std::size_t index) {
    return kSectionColors[index % kSectionColors.size()];
}

} // namespace sectionPalette

} // namespace entity
