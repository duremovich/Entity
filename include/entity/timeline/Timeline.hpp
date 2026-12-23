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
#include "entity/timeline/CueTag.hpp"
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
#include <shared_mutex>

namespace entity {

// Callback for when a new clip is created (split, duplicate)
// Parameters: new clip entity, source clip filepath
using ClipCreatedCallback = std::function<void(entt::entity, const std::string&)>;

/**
 * PlaybackState - Current state of timeline playback
 */
enum class PlaybackState {
    Stopped,
    Playing,
    Paused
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
    Timecode getCurrentTime() const { return m_currentTime.load(std::memory_order_relaxed); }
    Timecode getDuration() const { return m_duration; }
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
    void setSeekSyncGate(bool v) { m_seekSyncGate.store(v, std::memory_order_release); }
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
    void setDuration(Timecode duration) { m_duration = duration; }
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
     * Delete a clip from its track.
     * Removes clip from track's clip list and destroys the entity.
     */
    void deleteClip(entt::entity clipEntity);

    // ============================================================================
    // Delete-clip undo support. DeleteClipCommand captures the snapshot before
    // destroying the entity, then restores it via restoreDeletedClip on undo.
    // Used for both Clip-backed and OA-layer entities; kind discriminator
    // selects which set of fields restore reads.
    //
    // FFmpeg context pointers and GPU descriptor slots are deliberately NOT
    // captured -- they're regenerated by the clip-created callback (decoder
    // open + slot provision), so a restored clip gets a fresh entity ID and
    // fresh resources but identical user-visible state.
    // ============================================================================
    enum class DeletedLayerKind : std::uint8_t {
        Clip            = 0,
        ObjectAnimation = 1,
        Generative      = 2,
    };

    struct DeletedClipSnapshot {
        DeletedLayerKind kind{DeletedLayerKind::Clip};
        entt::entity     trackEntity{entt::null};

        // Layer placement (used by both archetypes).
        FrameNumber          startFrame{0};
        FrameNumber          duration{0};
        std::string          layerName;
        std::array<float, 4> layerColor{0.4f, 0.6f, 0.9f, 1.0f};

        // Clip-only data (FFmpeg pointers excluded -- restored entity opens
        // its own). Unused when kind == ObjectAnimation.
        std::string     filepath;
        MediaType       mediaType{MediaType::Unknown};
        FrameNumber     mediaStartFrame{0};
        FrameNumber     mediaOutFrame{-1};
        FrameNumber     totalMediaFrames{0};
        double          framerate{30.0};
        PlaybackMode    playbackMode{PlaybackMode::Freeze};
        SectionBehavior sectionBehavior{SectionBehavior::Normal};
        uint32_t        width{0};
        uint32_t        height{0};
        bool            hasAlpha{false};
        bool            frameBlending{false};
        entt::entity    targetScreen{entt::null};

        // Clip auxiliary components -- absence flag plus by-value snapshot.
        bool               hadTransform{false};
        Transform          transform{};
        bool               hadMediaLayer{false};
        MediaLayer         mediaLayer{};
        bool               hadVideoTexture{false};
        uint32_t           videoTexWidth{0};
        uint32_t           videoTexHeight{0};
        bool               hadFrameBuffer{false};

        // OA-only data. Unused when kind == Clip or Generative.
        entt::entity                          oaTarget{entt::null};
        SectionBehavior                       oaSectionBehavior{SectionBehavior::Normal};
        ObjectAnimationLayer::EndBehavior     oaEndBehavior{ObjectAnimationLayer::EndBehavior::Hold};

        // Generative-only data. Unused when kind == Clip or ObjectAnimation.
        GenerativeLayer                       genLayer{};
        bool                                  hadMuncher{false};
        MunchersGameState                     munchersState{};  // only simFrame; resets on restore
        bool                                  hadTextLayerState{false};
        TextLayerState                        textLayerState{};

        // Clip audio state (v23+). Unused when kind != Clip.
        bool        hadAudioSource{false};
        AudioSource audioSource{};

        // Shared — animated keyframes (clip Transform/Opacity/etc. or OA
        // Position/Rotation/Scale tracks).
        bool               hadAnimatedProperties{false};
        AnimatedProperties animatedProperties{};

        bool valid() const { return trackEntity != entt::null; }
    };

    /** Capture every piece of state restoreDeletedClip will need. Returns an
     *  invalid snapshot (trackEntity == entt::null) if the clip can't be
     *  located (no Clip component, or not in any track). */
    DeletedClipSnapshot snapshotClipForDelete(entt::entity clipEntity) const;

    /** Re-create a clip from a snapshot. Allocates a fresh entity (the
     *  original entt::entity is gone), re-emplaces the captured components,
     *  inserts into the original track in start-frame order, and fires the
     *  clip-created callback so the Engine reattaches decoder + GPU
     *  resources. Returns the new entity, or entt::null if the original
     *  track is gone (project reload, track deletion -- callers should
     *  expect this and the undo stack is cleared on project load anyway). */
    entt::entity restoreDeletedClip(const DeletedClipSnapshot& snapshot);

    /**
     * Split a clip at the given frame.
     * Creates a new clip for the portion after the split point.
     * @param clipEntity The clip to split
     * @param splitFrame The frame number to split at (relative to timeline)
     * @return The new clip entity (right side), or entt::null if split failed
     */
    entt::entity splitClip(entt::entity clipEntity, FrameNumber splitFrame);

    /**
     * Duplicate a clip.
     * Creates a copy positioned immediately after the original.
     * @param clipEntity The clip to duplicate
     * @return The new clip entity, or entt::null if duplication failed
     */
    entt::entity duplicateClip(entt::entity clipEntity);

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
    };
    // Whole-component snapshot of an entity's keyframe tracks taken before a
    // ripple mutated them (insert keyframe-shift, delete keyframe-window
    // removal). hadAnimProps=false means the entity had no AnimatedProperties
    // before the op, so undo removes the component entirely.
    struct AnimPropsRecord {
        entt::entity       entity{entt::null};
        bool               hadAnimProps{false};
        AnimatedProperties oldAnimProps{};
    };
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
        std::vector<AnimPropsRecord>   keyframes; // keyframe shift on spanning clips
        std::vector<CueShiftRecord>    cues;      // cues at/after insertFrame, +D
        std::vector<SectionShiftRecord> sections; // sections at/after insertFrame, +D
    };
    struct RippleDeleteResult {
        bool success{false};
        std::vector<ClipShiftRecord>   shifted;   // entirely after range, shifted -removeDur
        std::vector<ClipResizeRecord>  resized;   // head/tail straddle + spanning shorten
        std::vector<AnimPropsRecord>   keyframes; // keyframe-window removal on spanning clips
        std::vector<DeletedClipSnapshot> deleted; // fully-inside entities, snapshot-deleted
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
     * all layer kinds. Per entity: fully inside → snapshot-deleted; straddles
     * the range start → tail trimmed off; straddles the range end → head
     * trimmed and (for Clip layers) media in-point slipped so surviving
     * timeline positions show identical content; spans the whole range →
     * shortened with the deleted clip-relative keyframe window removed and
     * later keyframes pulled earlier; entirely after → shifted left by
     * `(rangeEnd - rangeStart)`. Cues / sections inside the range are deleted,
     * those after shift left. Pre-flight aborts (returns success=false, no
     * mutation) if any fully-contained entity can't be snapshotted (Signal).
     * Capture the returned record to undo.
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

    /** Thread-safe copy of the section list + current frame rate for callers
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

    // Section-break selection — mutually exclusive with clip/screen/projector/cue
    // (mirrors the cue-selection slot from Phase A). Setting a break clears the
    // others; setting any of the others clears this. Selection is stored by
    // breakFrame because vector indices shift across edits.
    void setSelectedSectionBreak(std::optional<FrameNumber> breakFrame) {
        m_selectedSectionBreakFrame = breakFrame;
        if (breakFrame.has_value()) {
            m_selectedClip = entt::null;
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
    Timecode m_duration{600000000};  // Default: 10 minutes = 600 seconds = 600,000,000 microseconds
    std::atomic<PlaybackState> m_playbackState{PlaybackState::Stopped};
    std::atomic<bool> m_isScrubbing{false};  // True during drag-scrubbing (prevents decoder seeks)
    std::atomic<bool>    m_seekSyncGate{false};         // Set by play() (Phase 4); released by SeekSyncController when all audio workers are primed
    std::atomic<int64_t> m_seekSyncEngageTimeNs{0};    // Steady-clock ns at last gate engage (for controller timeout)
    double m_frameRate{30.0};

    // Track entities (stored in ECS)
    std::vector<entt::entity> m_tracks;

    // Guards m_sections and m_frameRate for cross-thread reads by plugin
    // worker threads (e.g. osc-sender). Editor thread takes exclusive lock
    // on all writes; plugin threads take shared lock via snapshotSectionsAndRate().
    mutable std::shared_mutex m_sectionsMutex;

    // Named time-range sections, persisted in project files.
    std::vector<Section> m_sections;

    // Numbered cue markers, sorted ascending by `number`. Persisted at v9.
    std::vector<CueTag> m_cueTags;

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
