#pragma once

#include "Command.hpp"
#include "UndoableCommand.hpp"
#include "entity/components/ContentRoutingAsset.hpp"
#include "entity/command/EntityEdit.hpp"
#include "entity/command/StageEdit.hpp"
#include "entity/core/ClipClipboard.hpp"
#include "entity/core/Types.hpp"
#include "entity/components/Clip.hpp"   // PlaybackMode
#include "entity/components/AnimatedProperties.hpp"  // AnimatableProperty, InterpolationType
#include "entity/command/KeyframeAddr.hpp"  // KeyframeAddr (multi-select commands)
#include "entity/components/EffectChain.hpp"  // EffectConnection
#include "entity/components/EffectParam.hpp"  // ParamValue
#include "entity/timeline/Timeline.hpp"  // Ripple{Insert,Delete}Result
#include "entity/timeline/CueTag.hpp"
#include <entt/entt.hpp>
#include <nlohmann/json.hpp>
#include <cstdint>
#include <memory>
#include <string>
#include <optional>
#include <array>
#include <vector>

namespace entity {

// ============================================================================
// Transport Commands
// ============================================================================

class PlayCommand : public Command {
public:
    bool execute(Engine& engine) override;
    const char* getTypeName() const override { return "Play"; }
    bool isTransport() const override { return true; }
    nlohmann::json toJson() const override { return {{"type", "Play"}}; }
    Affinity getAffinity() const override { return Affinity::Editor; }
    static CommandPtr fromJson(const nlohmann::json& j);
};

class PauseCommand : public Command {
public:
    bool execute(Engine& engine) override;
    const char* getTypeName() const override { return "Pause"; }
    bool isTransport() const override { return true; }
    nlohmann::json toJson() const override { return {{"type", "Pause"}}; }
    Affinity getAffinity() const override { return Affinity::Editor; }
    static CommandPtr fromJson(const nlohmann::json& j);
};

class TogglePlayPauseCommand : public Command {
public:
    bool execute(Engine& engine) override;
    const char* getTypeName() const override { return "TogglePlayPause"; }
    bool isTransport() const override { return true; }
    nlohmann::json toJson() const override { return {{"type", "TogglePlayPause"}}; }
    Affinity getAffinity() const override { return Affinity::Editor; }
    static CommandPtr fromJson(const nlohmann::json& j);
};

class SeekCommand : public Command {
public:
    explicit SeekCommand(Timecode time) : m_time(time) {}

    bool execute(Engine& engine) override;
    const char* getTypeName() const override { return "Seek"; }
    bool isTransport() const override { return true; }
    nlohmann::json toJson() const override {
        return {{"type", "Seek"}, {"time", m_time}};
    }
    std::string getDescription() const override;
    Affinity getAffinity() const override { return Affinity::Editor; }
    static CommandPtr fromJson(const nlohmann::json& j);

private:
    Timecode m_time;
};

class SeekToFrameCommand : public Command {
public:
    explicit SeekToFrameCommand(FrameNumber frame) : m_frame(frame) {}

    bool execute(Engine& engine) override;
    const char* getTypeName() const override { return "SeekToFrame"; }
    bool isTransport() const override { return true; }
    nlohmann::json toJson() const override {
        return {{"type", "SeekToFrame"}, {"frame", m_frame}};
    }
    std::string getDescription() const override;
    Affinity getAffinity() const override { return Affinity::Editor; }
    static CommandPtr fromJson(const nlohmann::json& j);

private:
    FrameNumber m_frame;
};

// ============================================================================
// Navigation Commands
// ============================================================================

class SeekToStartCommand : public Command {
public:
    bool execute(Engine& engine) override;
    const char* getTypeName() const override { return "SeekToStart"; }
    bool isTransport() const override { return true; }
    nlohmann::json toJson() const override { return {{"type", "SeekToStart"}}; }
    Affinity getAffinity() const override { return Affinity::Editor; }
    static CommandPtr fromJson(const nlohmann::json& j);
};

class SeekToEndCommand : public Command {
public:
    bool execute(Engine& engine) override;
    const char* getTypeName() const override { return "SeekToEnd"; }
    bool isTransport() const override { return true; }
    nlohmann::json toJson() const override { return {{"type", "SeekToEnd"}}; }
    Affinity getAffinity() const override { return Affinity::Editor; }
    static CommandPtr fromJson(const nlohmann::json& j);
};

class StepForwardCommand : public Command {
public:
    explicit StepForwardCommand(int32_t frames = 1) : m_frames(frames) {}

    bool execute(Engine& engine) override;
    const char* getTypeName() const override { return "StepForward"; }
    bool isTransport() const override { return true; }
    nlohmann::json toJson() const override {
        return {{"type", "StepForward"}, {"frames", m_frames}};
    }
    Affinity getAffinity() const override { return Affinity::Editor; }
    static CommandPtr fromJson(const nlohmann::json& j);

private:
    int32_t m_frames;
};

class StepBackwardCommand : public Command {
public:
    explicit StepBackwardCommand(int32_t frames = 1) : m_frames(frames) {}

    bool execute(Engine& engine) override;
    const char* getTypeName() const override { return "StepBackward"; }
    bool isTransport() const override { return true; }
    nlohmann::json toJson() const override {
        return {{"type", "StepBackward"}, {"frames", m_frames}};
    }
    Affinity getAffinity() const override { return Affinity::Editor; }
    static CommandPtr fromJson(const nlohmann::json& j);

private:
    int32_t m_frames;
};

// ============================================================================
// Clip Commands
// ============================================================================

class SelectClipCommand : public Command {
public:
    // Select by track and clip index (for scripts), optionally expand to show property tracks
    SelectClipCommand(int trackIndex, int clipIndex, bool expand = false)
        : m_trackIndex(trackIndex), m_clipIndex(clipIndex), m_expand(expand) {}

    // Select by entity ID (for internal use)
    explicit SelectClipCommand(uint32_t entityId, bool expand = false)
        : m_entityId(entityId), m_expand(expand) {}

    bool execute(Engine& engine) override;
    const char* getTypeName() const override { return "SelectClip"; }
    nlohmann::json toJson() const override;
    std::string getDescription() const override;

    static CommandPtr fromJson(const nlohmann::json& j);

private:
    std::optional<int> m_trackIndex;
    std::optional<int> m_clipIndex;
    std::optional<uint32_t> m_entityId;
    bool m_expand{false};
};

class DeselectAllCommand : public Command {
public:
    bool execute(Engine& engine) override;
    const char* getTypeName() const override { return "DeselectAll"; }
    nlohmann::json toJson() const override { return {{"type", "DeselectAll"}}; }

    static CommandPtr fromJson(const nlohmann::json& j);
};

class SplitClipCommand : public UndoableCommand {
public:
    // Split selected clip at playhead (default)
    SplitClipCommand() = default;

    // Split specific entity at specific frame
    SplitClipCommand(uint32_t entityId, FrameNumber frame)
        : m_entityId(entityId), m_frame(frame) {}

    bool execute(Engine& engine) override;
    bool undo(Engine& engine) override;
    bool redo(Engine& engine) override;
    const char* getTypeName() const override { return "SplitClip"; }
    nlohmann::json toJson() const override;
    std::string getDescription() const override;

    static CommandPtr fromJson(const nlohmann::json& j);

private:
    std::optional<uint32_t> m_entityId;
    std::optional<FrameNumber> m_frame;

    LayerTiming                m_before;  // the left half's layer, unsplit
    LayerTiming                m_after;
    entt::entity               m_rightEntity{entt::null};
    std::vector<LayerSnapshot> m_right;   // while undone
};

/** Base of the commands that put new layers on the timeline: undo takes them off again. */
class CreateLayersCommand : public UndoableCommand {
public:
    bool undo(Engine& engine) override;
    bool redo(Engine& engine) override;

    /** Select what was created, as a drop on the timeline does. */
    void selectCreated() { m_select = true; }

protected:
    /** Remembers the layer `execute` made. False if there is none. */
    bool created(Engine& engine, entt::entity layer);

    std::vector<entt::entity>  m_created;
    std::vector<LayerSnapshot> m_removed;  // while undone
    bool                       m_select{false};
};

class DuplicateClipCommand : public CreateLayersCommand {
public:
    // Duplicate selected clip (default)
    DuplicateClipCommand() = default;

    // Duplicate specific entity
    explicit DuplicateClipCommand(uint32_t entityId) : m_entityId(entityId) {}

    bool execute(Engine& engine) override;
    const char* getTypeName() const override { return "DuplicateClip"; }
    nlohmann::json toJson() const override;

    static CommandPtr fromJson(const nlohmann::json& j);

private:
    std::optional<uint32_t> m_entityId;
};

// ============================================================================
// Clip Clipboard Commands (Cut / Copy / Paste).
//
// Copy + Cut mutate the in-process clipboard slot on Engine. Clipboard
// mutation is *not* on the undo stack (matches every NLE — Premiere /
// Resolve / FCP all treat the clipboard as out-of-band). Cut additionally
// enqueues a DeleteClipCommand, which IS undoable; undo of cut restores
// the clip but leaves the clipboard contents intact.
//
// Paste materializes a fresh clip from the clipboard snapshot at the
// current playhead on the currently selected clip's track (falls back to
// the clipboard's source track, then track 0). Overlaps with existing
// clips are allowed.
// ============================================================================

class CopyClipCommand : public Command {
public:
    CopyClipCommand() = default;
    explicit CopyClipCommand(uint32_t entityId) : m_entityId(entityId) {}

    bool execute(Engine& engine) override;
    const char* getTypeName() const override { return "CopyClip"; }
    nlohmann::json toJson() const override;
    Affinity getAffinity() const override { return Affinity::Editor; }
    static CommandPtr fromJson(const nlohmann::json& j);

private:
    std::optional<uint32_t> m_entityId;
};

class CutClipCommand : public Command {
public:
    CutClipCommand() = default;
    explicit CutClipCommand(uint32_t entityId) : m_entityId(entityId) {}

    bool execute(Engine& engine) override;
    const char* getTypeName() const override { return "CutClip"; }
    nlohmann::json toJson() const override;
    Affinity getAffinity() const override { return Affinity::Editor; }
    static CommandPtr fromJson(const nlohmann::json& j);

private:
    std::optional<uint32_t> m_entityId;
};

class PasteClipCommand : public CreateLayersCommand {
public:
    // Default: paste at the playhead on the currently-selected clip's
    // track (falls back to clipboard source-track, then track 0).
    PasteClipCommand() = default;

    // Explicit-position form. Used by the timeline track right-click
    // menu: targetFrame is captured from the mouse position at the
    // right-click, floor-snapped to the active tick grid.
    PasteClipCommand(FrameNumber targetFrame, int trackIndex)
        : m_targetFrame(targetFrame), m_targetTrack(trackIndex) {}

    bool execute(Engine& engine) override;
    const char* getTypeName() const override { return "PasteClip"; }
    nlohmann::json toJson() const override;
    static CommandPtr fromJson(const nlohmann::json& j);

private:
    std::optional<FrameNumber> m_targetFrame;
    std::optional<int>         m_targetTrack;
};

// ============================================================================
// Set a clip's media. Atomic swap: filepath + media metadata
// (mediaType, width, height, framerate, totalMediaFrames, hasAlpha) all
// change together. Resets mediaStartFrame=0 / mediaOutFrame=-1 because
// they index into the previous source.
//
// JSON format:
// {
//     "type": "SetClipMedia",
//     "trackIndex": 0,
//     "clipIndex":  0,
//     "filepath":   "content/foo.mov"
// }
// ============================================================================
class SetClipMediaCommand : public UndoableCommand {
public:
    SetClipMediaCommand(int trackIndex, int clipIndex, std::string filepath)
        : m_trackIndex(trackIndex), m_clipIndex(clipIndex), m_filepath(std::move(filepath)) {}

    bool execute(Engine& engine) override;
    bool undo(Engine& engine) override;
    const char* getTypeName() const override { return "SetClipMedia"; }
    nlohmann::json toJson() const override;
    std::string getDescription() const override;
    static CommandPtr fromJson(const nlohmann::json& j);

private:
    int         m_trackIndex{0};
    int         m_clipIndex{0};
    std::string m_filepath;

    // Captured-on-first-execute previous state. Restored verbatim by
    // undo() so a swap between two files of different framerates / sizes
    // round-trips cleanly.
    bool         m_captured{false};
    std::string  m_prevFilepath;
    MediaType    m_prevMediaType{MediaType::Unknown};
    std::uint32_t m_prevWidth{0};
    std::uint32_t m_prevHeight{0};
    double       m_prevFramerate{30.0};
    FrameNumber  m_prevTotalMediaFrames{0};
    FrameNumber  m_prevMediaStartFrame{0};
    FrameNumber  m_prevLeadFrames{0};
    FrameNumber  m_prevMediaOutFrame{-1};
    bool         m_prevHasAlpha{false};
};

/**
 * SetClipMedia for several clips in one undo step, e.g. to pin the selection to a
 * version of its file, or let it follow the latest again.
 *
 * JSON: { "type": "SetClipsMedia", "clips": [[0, 0], [1, 2]],
 *         "filepath": "content/intro_v06.mov" }
 */
class SetClipsMediaCommand : public UndoableCommand {
public:
    SetClipsMediaCommand(std::vector<std::pair<int, int>> clips, std::string filepath);

    bool execute(Engine& engine) override;
    bool undo(Engine& engine) override;
    const char* getTypeName() const override { return "SetClipsMedia"; }
    nlohmann::json toJson() const override;
    std::string getDescription() const override;
    static CommandPtr fromJson(const nlohmann::json& j);

private:
    std::vector<std::pair<int, int>>                  m_clips;
    std::string                                       m_filepath;
    std::vector<std::unique_ptr<SetClipMediaCommand>> m_steps;
    std::vector<std::size_t>                          m_done;
};

class DeleteClipCommand : public UndoableCommand {
public:
    // Delete selected clip (default)
    DeleteClipCommand() = default;

    // Delete specific entity
    explicit DeleteClipCommand(uint32_t entityId) : m_entityId(entityId) {}

    bool execute(Engine& engine) override;
    bool undo(Engine& engine) override;
    const char* getTypeName() const override { return "DeleteClip"; }
    nlohmann::json toJson() const override;

    static CommandPtr fromJson(const nlohmann::json& j);

private:
    std::optional<uint32_t> m_entityId;
    std::vector<LayerSnapshot> m_removed;
};

// Group delete (Phase 12). Deletes N clips as a SINGLE undoable step,
// snapshotting each before destruction and restoring them all on undo. Targets
// are addressed by (trackIndex, layerIndex) pairs — stable across save/load,
// unlike runtime entity ids — so a serialized/replayed command resolves
// deterministically (same addressing as SelectClipCommand). An empty target
// list means "use the timeline's current multi-selection at execute time".
class DeleteClipsCommand : public UndoableCommand {
public:
    using TrackClip = std::pair<int, int>;  // (trackIndex, layerIndex)

    DeleteClipsCommand() = default;
    explicit DeleteClipsCommand(std::vector<TrackClip> targets)
        : m_targets(std::move(targets)) {}

    bool execute(Engine& engine) override;
    bool undo(Engine& engine) override;
    const char* getTypeName() const override { return "DeleteClips"; }
    nlohmann::json toJson() const override;
    std::string getDescription() const override;

    static CommandPtr fromJson(const nlohmann::json& j);

private:
    // (track, layer) targets; empty means "use the current multi-selection at
    // execute time" (which execute() resolves + records here so toJson/redo
    // stay deterministic).
    std::vector<TrackClip> m_targets;
    std::vector<entt::entity>  m_layers;   // m_targets, resolved on first execute
    std::vector<LayerSnapshot> m_removed;  // in delete order
};

// ============================================================================
// Media Commands
// ============================================================================

class ImportVideoCommand : public CreateLayersCommand {
public:
    explicit ImportVideoCommand(std::string filepath, int trackIndex = 0, Timecode position = 0)
        : m_filepath(std::move(filepath)), m_trackIndex(trackIndex), m_position(position) {}

    bool execute(Engine& engine) override;
    bool undo(Engine& engine) override;
    bool redo(Engine& engine) override;
    const char* getTypeName() const override { return "ImportVideo"; }
    nlohmann::json toJson() const override;
    std::string getDescription() const override;

    static CommandPtr fromJson(const nlohmann::json& j);

private:
    std::string m_filepath;
    int m_trackIndex;
    Timecode m_position;

    // The import adds a track when every track is taken, and makes the timeline
    // longer when the clip doesn't fit.
    entt::entity  m_newTrack{entt::null};
    TrackSnapshot m_removedTrack;
    Timecode      m_durationBefore{0};
    Timecode      m_durationAfter{0};
};

// ============================================================================
// Project Commands
// ============================================================================

// `expectFailure: true` inverts the result: the command succeeds only if
// the save/load FAILS. Used by persistence tests that drive a bad file or
// path on purpose and then assert the editor state survived.
class SaveProjectCommand : public Command {
public:
    explicit SaveProjectCommand(std::string filepath = "", bool expectFailure = false)
        : m_filepath(std::move(filepath)), m_expectFailure(expectFailure) {}

    bool execute(Engine& engine) override;
    const char* getTypeName() const override { return "SaveProject"; }
    nlohmann::json toJson() const override;
    std::string getDescription() const override;

    static CommandPtr fromJson(const nlohmann::json& j);

private:
    std::string m_filepath;
    bool        m_expectFailure{false};
};

// LoadProject `recoverAs: <path>` runs the device-lost recovery load:
// load `filepath` (the autosave) and adopt `recoverAs` as the project path
// (Engine::loadRecoveredProject).
class LoadProjectCommand : public Command {
public:
    explicit LoadProjectCommand(std::string filepath, bool expectFailure = false,
                                std::string recoverAs = {})
        : m_filepath(std::move(filepath)), m_expectFailure(expectFailure),
          m_recoverAs(std::move(recoverAs)) {}

    bool execute(Engine& engine) override;
    const char* getTypeName() const override { return "LoadProject"; }
    nlohmann::json toJson() const override;
    std::string getDescription() const override;

    static CommandPtr fromJson(const nlohmann::json& j);

private:
    std::string m_filepath;
    bool        m_expectFailure{false};
    std::string m_recoverAs;
};

/**
 * WriteDeviceLostAutosave { [endsWith] } — diagnostic: run the same
 * autosave the bus::DeviceLost handler writes (Engine::
 * writeDeviceLostAutosave) without losing the device or requesting a
 * relaunch. Fails if nothing was written or, with `endsWith`, if the
 * written path doesn't end with it (forward slashes).
 */
class WriteDeviceLostAutosaveCommand : public Command {
public:
    explicit WriteDeviceLostAutosaveCommand(std::string endsWith) : m_endsWith(std::move(endsWith)) {}
    bool execute(Engine& engine) override;
    const char* getTypeName() const override { return "WriteDeviceLostAutosave"; }
    nlohmann::json toJson() const override;
    std::string getDescription() const override;
    static CommandPtr fromJson(const nlohmann::json& j);
private:
    std::string m_endsWith;
};

/**
 * Test asserts on project-level state (no undo).
 *   AssertNotice            { contains, [present=true] } - a queued user
 *                           notice (NoticeCenter) whose title or message
 *                           contains `contains`; present=false asserts none.
 *   AssertMediaLibraryCount { count } - ProjectManager media library size.
 *   AssertProjectPath       { endsWith } - current project path ends with
 *                           `endsWith` (forward slashes); "" asserts untitled.
 */
class AssertNoticeCommand : public Command {
public:
    AssertNoticeCommand(std::string contains, bool present)
        : m_contains(std::move(contains)), m_present(present) {}
    bool execute(Engine& engine) override;
    const char* getTypeName() const override { return "AssertNotice"; }
    nlohmann::json toJson() const override;
    std::string getDescription() const override;
    static CommandPtr fromJson(const nlohmann::json& j);
private:
    std::string m_contains;
    bool        m_present{true};
};

class AssertMediaLibraryCountCommand : public Command {
public:
    explicit AssertMediaLibraryCountCommand(size_t count) : m_count(count) {}
    bool execute(Engine& engine) override;
    const char* getTypeName() const override { return "AssertMediaLibraryCount"; }
    nlohmann::json toJson() const override;
    std::string getDescription() const override;
    static CommandPtr fromJson(const nlohmann::json& j);
private:
    size_t m_count{0};
};

class AssertProjectPathCommand : public Command {
public:
    explicit AssertProjectPathCommand(std::string endsWith) : m_endsWith(std::move(endsWith)) {}
    bool execute(Engine& engine) override;
    const char* getTypeName() const override { return "AssertProjectPath"; }
    nlohmann::json toJson() const override;
    std::string getDescription() const override;
    static CommandPtr fromJson(const nlohmann::json& j);
private:
    std::string m_endsWith;
};

/**
 * Imports files as if dropped on the Media Bin or (.obj) the Model Bin, with the
 * same dialogs.
 * JSON: { "type": "ImportFiles", "files": ["a.mov", "b.obj"] }
 */
class ImportFilesCommand : public Command {
public:
    explicit ImportFilesCommand(std::vector<std::string> files) : m_files(std::move(files)) {}
    bool execute(Engine& engine) override;
    const char* getTypeName() const override { return "ImportFiles"; }
    nlohmann::json toJson() const override;
    Affinity getAffinity() const override { return Affinity::Editor; }
    static CommandPtr fromJson(const nlohmann::json& j);
private:
    std::vector<std::string> m_files;
};

/**
 * Whether File > Open / Close / Exit would ask about unsaved changes now.
 * JSON: { "type": "AssertUnsavedChanges", "expected": true }
 */
class AssertUnsavedChangesCommand : public Command {
public:
    explicit AssertUnsavedChangesCommand(bool expected) : m_expected(expected) {}
    bool execute(Engine& engine) override;
    const char* getTypeName() const override { return "AssertUnsavedChanges"; }
    nlohmann::json toJson() const override;
    Affinity getAffinity() const override { return Affinity::Editor; }
    static CommandPtr fromJson(const nlohmann::json& j);
private:
    bool m_expected;
};

/**
 * Script counterparts of the media bin and File menu media actions.
 * JSON: { "type": "TranscodeMedia", "path": "content/a.mov" }
 *         Waits until the job is finished and in place; fails if it failed.
 *         With "wait": false it only starts the job.
 *       { "type": "CancelTranscodeMedia", "path": "content/a.mov" }
 *         Starts a transcode, cancels it at once and waits for it to stop.
 *       { "type": "RestoreOriginalMedia", "path": "content/a.mov" }
 *       { "type": "FindMissingMedia", "path": "<folder to search>" }
 */
class MediaActionCommand : public Command {
public:
    MediaActionCommand(std::string action, std::string path, bool wait = true)
        : m_action(std::move(action)), m_path(std::move(path)), m_wait(wait) {}
    bool execute(Engine& engine) override;
    const char* getTypeName() const override { return m_action.c_str(); }
    nlohmann::json toJson() const override;
    Affinity getAffinity() const override { return Affinity::Editor; }
    static CommandPtr fromJson(const nlohmann::json& j);
private:
    std::string m_action;
    std::string m_path;
    bool        m_wait;
};

// ============================================================================
// Timeline Structure Commands
// ============================================================================

/** JSON: { "type": "AddTrack", "index": 0 }. Without an index: at the bottom. */
class AddTrackCommand : public UndoableCommand {
public:
    AddTrackCommand() = default;
    explicit AddTrackCommand(int index) : m_index(index) {}

    bool execute(Engine& engine) override;
    bool undo(Engine& engine) override;
    bool redo(Engine& engine) override;
    const char* getTypeName() const override { return "AddTrack"; }
    nlohmann::json toJson() const override;
    std::string getDescription() const override { return "Add track"; }
    static CommandPtr fromJson(const nlohmann::json& j);

private:
    std::optional<int> m_index;
    TrackSnapshot      m_removed;  // while undone
};

/** Delete a track and every layer on it. JSON: { "type": "DeleteTrack", "trackIndex": 0 } */
class DeleteTrackCommand : public UndoableCommand {
public:
    explicit DeleteTrackCommand(int trackIndex) : m_trackIndex(trackIndex) {}

    bool execute(Engine& engine) override;
    bool undo(Engine& engine) override;
    const char* getTypeName() const override { return "DeleteTrack"; }
    nlohmann::json toJson() const override;
    std::string getDescription() const override;
    static CommandPtr fromJson(const nlohmann::json& j);

private:
    int           m_trackIndex;
    TrackSnapshot m_removed;
};

/**
 * Move and/or resize layers as one undo step: a drag, a group drag or a trim.
 * All or nothing.
 *
 * JSON format (indices are those before the move; omitted fields don't change):
 * {
 *     "type": "MoveLayers",
 *     "layers": [ { "trackIndex": 0, "layerIndex": 1,
 *                   "toTrackIndex": 2, "startFrame": 100, "duration": 50 } ]
 * }
 */
class MoveLayersCommand : public UndoableCommand {
public:
    using Placements = std::vector<std::pair<entt::entity, LayerPlacement>>;
    struct Address {
        int trackIndex{-1};
        int layerIndex{-1};
        std::optional<int>         toTrackIndex;
        std::optional<FrameNumber> startFrame;
        std::optional<FrameNumber> duration;
    };

    explicit MoveLayersCommand(std::vector<Address> addresses)
        : m_addresses(std::move(addresses)) {}
    // For a gesture that has already applied `after`. Same layers in both.
    MoveLayersCommand(Placements before, Placements after)
        : m_before(std::move(before)), m_after(std::move(after)) {}

    bool execute(Engine& engine) override;
    bool undo(Engine& engine) override;
    const char* getTypeName() const override { return "MoveLayers"; }
    nlohmann::json toJson() const override;
    std::string getDescription() const override;
    static CommandPtr fromJson(const nlohmann::json& j);

private:
    std::vector<Address> m_addresses;
    Placements           m_before;
    Placements           m_after;
};

// ============================================================================
// Script Control Commands
// ============================================================================

class WaitFramesCommand : public Command {
public:
    explicit WaitFramesCommand(uint32_t count) : m_count(count) {}

    bool execute(Engine& engine) override;
    const char* getTypeName() const override { return "WaitFrames"; }
    nlohmann::json toJson() const override {
        return {{"type", "WaitFrames"}, {"count", m_count}};
    }
    std::string getDescription() const override;
    Affinity getAffinity() const override { return Affinity::Editor; }
    static CommandPtr fromJson(const nlohmann::json& j);

private:
    uint32_t m_count;
};

class WaitSecondsCommand : public Command {
public:
    explicit WaitSecondsCommand(double count) : m_count(count) {}

    bool execute(Engine& engine) override;
    const char* getTypeName() const override { return "WaitSeconds"; }
    nlohmann::json toJson() const override {
        return {{"type", "WaitSeconds"}, {"count", m_count}};
    }
    std::string getDescription() const override;
    Affinity getAffinity() const override { return Affinity::Editor; }
    static CommandPtr fromJson(const nlohmann::json& j);

private:
    double m_count;
};

/**
 * WaitUntil* — condition-polling waits with a wall-clock timeout. The
 * machine-speed-independent replacement for WaitSeconds/WaitFrames followed
 * by a racy assert: the script resumes the first editor tick the condition
 * holds (fast machines lose nothing) and fails the script with the last
 * observed value if the timeout elapses (slow CI runners get slack without
 * weakening the invariant). One class, six script-facing type names:
 *
 *   WaitUntilPlaybackState        {state, timeoutSeconds}
 *   WaitUntilPlayheadAtLeast      {frame, timeoutSeconds}
 *   WaitUntilShowFrameCountAtLeast{minCount, timeoutSeconds}
 *   WaitUntilClipMediaFrame       {trackIndex, clipIndex, expected,
 *                                  tolerance, mode: equal|notEqual,
 *                                  timeoutSeconds}
 *   WaitUntilClipPresentedFrame   {same as WaitUntilClipMediaFrame}
 *   WaitUntilOutputPixels         {output, points: [{x, y, rgb}], tolerance=40,
 *                                  timeoutSeconds}  what the output window shows;
 *                                  x and y are 0..1, rgb 0..255. Passes when the
 *                                  machine has no display to put it on.
 *
 * timeoutSeconds defaults to 10. Clip-addressed kinds keep polling through
 * "clip not resolvable yet" states rather than failing immediately, so they
 * are safe to place right after an ImportVideo.
 */
class WaitUntilCommand : public Command {
public:
    enum class Kind {
        PlaybackState,
        PlayheadAtLeast,
        ShowFrameCountAtLeast,
        ClipMediaFrame,
        ClipPresentedFrame,
        OutputPixels,
    };
    enum class FrameMode { Equal, NotEqual };

    WaitUntilCommand(Kind kind, double timeoutSeconds)
        : m_kind(kind), m_timeoutSeconds(timeoutSeconds) {}

    bool execute(Engine& engine) override;
    const char* getTypeName() const override;
    nlohmann::json toJson() const override;
    std::string getDescription() const override;
    Affinity getAffinity() const override { return Affinity::Editor; }

    static CommandPtr fromJson(const nlohmann::json& j);

    // Per-kind parameters (only the relevant subset is used per kind).
    PlaybackState m_state{PlaybackState::Stopped};
    FrameNumber   m_frame{0};
    uint64_t      m_minCount{0};
    int           m_trackIndex{0};
    int           m_clipIndex{0};
    FrameNumber   m_expected{0};
    FrameNumber   m_tolerance{0};
    FrameMode     m_frameMode{FrameMode::Equal};
    struct PixelPoint { float x, y; std::array<int, 3> rgb; };
    std::string             m_output;
    std::vector<PixelPoint> m_points;

private:
    Kind   m_kind;
    double m_timeoutSeconds;
};

/**
 * Ui* — drive real editor widgets through the ImGui Test Engine harness
 * (ENTITY_ENABLE_UI_TESTS builds; on other builds these fail with a clear
 * error). One class, eight type names:
 *
 *   UiSetRef            {ref}                 set path prefix for later ops
 *   UiClick             {ref}                 click item by path
 *   UiCheck             {ref, checked=true}   set a checkbox state
 *   UiInputValue        {ref, value}          type into item; value is JSON
 *                                             number (int/float) or string
 *   UiMenuClick         {ref}                 e.g. "//DockSpace Window/File/Open"
 *   UiFocusWindow       {ref}                 raise window (pair with
 *                                             CaptureScreenshot fullWindow)
 *   UiAssertItemExists  {ref}                 fail if item path unresolvable
 *   UiDrag              {ref, from, to}       left-drag inside a window; ref is
 *                                             the window, from/to are [x, y] in
 *                                             pixels from its top left. The same
 *                                             point twice is a click. "button":
 *                                             "right" for the other button.
 *   UiType              {value}               type text into the focused field,
 *                                             without Enter
 *
 * All accept optional timeoutSeconds (default 10). Completion rides the
 * dispatcher wait-predicate: the command returns after enqueueing and the
 * script drain resumes when the harness marks the action done; failures
 * land in script_result.json errors.
 */
class UiActionCommand : public Command {
public:
    UiActionCommand(std::string typeName, double timeoutSeconds)
        : m_typeName(std::move(typeName)), m_timeoutSeconds(timeoutSeconds) {}

    bool execute(Engine& engine) override;
    const char* getTypeName() const override { return m_typeName.c_str(); }
    nlohmann::json toJson() const override;
    std::string getDescription() const override;
    Affinity getAffinity() const override { return Affinity::Editor; }

    static CommandPtr fromJson(const nlohmann::json& j);

    std::string m_ref;
    bool        m_checked{true};
    // InputValue payload
    int         m_valueKind{0};   // 0 none, 1 int, 2 float, 3 text
    double      m_numericValue{0.0};
    std::string m_textValue;
    bool m_rightButton{false};
    std::array<float, 2> m_from{};
    std::array<float, 2> m_to{};

private:
    std::string m_typeName;
    double      m_timeoutSeconds;
};

class CaptureScreenshotCommand : public Command {
public:
    enum class Region {
        ComposeTarget,  // Video output only
        FullWindow      // Entire window with UI
    };

    explicit CaptureScreenshotCommand(std::string filepath, Region region = Region::ComposeTarget,
                                      std::uint32_t composeSlot = 0, std::string screen = {},
                                      std::string compareWith = {}, int maxDifference = 1)
        : m_filepath(std::move(filepath)), m_region(region), m_composeSlot(composeSlot)
        , m_screen(std::move(screen)), m_compareWith(std::move(compareWith))
        , m_maxDifference(maxDifference) {}

    bool execute(Engine& engine) override;
    const char* getTypeName() const override { return "CaptureScreenshot"; }
    nlohmann::json toJson() const override;
    std::string getDescription() const override;

    static CommandPtr fromJson(const nlohmann::json& j);

private:
    std::string m_filepath;
    Region m_region;
    std::uint32_t m_composeSlot{0};
    std::string   m_screen;  // if set, its render target instead of m_composeSlot
    // An earlier picture that this one must match, with up to so much difference
    // (of 255) per channel: for the same picture made another way.
    std::string   m_compareWith;
    int           m_maxDifference{1};
};

// Capture a pixel-hash of a compose target. Used by integration tests for
// deterministic output comparison. `screen` (a name) is safer than `composeSlot`:
// effects and precomps take slots too, and which one a screen gets depends on timing.
// Writes "<hex> <WxH>\n" to `hashFilepath`.
// If `goldenFilepath` is non-empty, fails on mismatch with the golden file.
class CaptureHashCommand : public Command {
public:
    CaptureHashCommand(std::string hashFilepath,
                       std::string goldenFilepath = "",
                       uint32_t composeSlot = 0, std::string screen = {})
        : m_hashFilepath(std::move(hashFilepath))
        , m_goldenFilepath(std::move(goldenFilepath))
        , m_composeSlot(composeSlot)
        , m_screen(std::move(screen)) {}

    bool execute(Engine& engine) override;
    const char* getTypeName() const override { return "CaptureHash"; }
    nlohmann::json toJson() const override;
    std::string getDescription() const override;

    static CommandPtr fromJson(const nlohmann::json& j);

private:
    std::string m_hashFilepath;
    std::string m_goldenFilepath;
    uint32_t m_composeSlot;
    std::string m_screen;
};

// ============================================================================
// Application Commands
// ============================================================================

class ExitCommand : public Command {
public:
    bool execute(Engine& engine) override;
    const char* getTypeName() const override { return "Exit"; }
    nlohmann::json toJson() const override { return {{"type", "Exit"}}; }
    // Editor (not Either): otherwise the show thread eats Exit out of order
    // while skipping Editor-affinity commands (AddScreen, ImportVideo, ...)
    // queued ahead of it by a script, terminating the run early.
    Affinity getAffinity() const override { return Affinity::Editor; }
    static CommandPtr fromJson(const nlohmann::json& j);
};

// ============================================================================
// Property Commands (for debugging and scripting)
// ============================================================================

class SetClipBlendModeCommand : public UndoableCommand {
public:
    SetClipBlendModeCommand(int trackIndex, int clipIndex, BlendMode mode)
        : m_trackIndex(trackIndex), m_clipIndex(clipIndex), m_blendMode(mode) {}

    // UI sets this to the pre-edit value so undo restores the right state.
    // Scripts can skip it and execute() will auto-capture from live state.
    void setPreviousMode(BlendMode prev) { m_previousMode = prev; }

    bool execute(Engine& engine) override;
    bool undo(Engine& engine) override;
    const char* getTypeName() const override { return "SetClipBlendMode"; }
    nlohmann::json toJson() const override;
    std::string getDescription() const override;

    static CommandPtr fromJson(const nlohmann::json& j);

private:
    int m_trackIndex;
    int m_clipIndex;
    BlendMode m_blendMode;
    std::optional<BlendMode> m_previousMode;
};

class SetClipOpacityCommand : public UndoableCommand {
public:
    SetClipOpacityCommand(int trackIndex, int clipIndex, float opacity)
        : m_trackIndex(trackIndex), m_clipIndex(clipIndex), m_opacity(opacity) {}

    void setPreviousOpacity(float prev) { m_previousOpacity = prev; }

    bool execute(Engine& engine) override;
    bool undo(Engine& engine) override;
    const char* getTypeName() const override { return "SetClipOpacity"; }
    nlohmann::json toJson() const override;
    std::string getDescription() const override;

    static CommandPtr fromJson(const nlohmann::json& j);

private:
    int m_trackIndex;
    int m_clipIndex;
    float m_opacity;
    std::optional<float> m_previousOpacity;
};

// --- Remote-control patching (ADR-0028) ---

class PatchLayerRemoteCommand : public UndoableCommand {
public:
    PatchLayerRemoteCommand(int trackIndex, int layerIndex,
                            std::string explicitId = {})
        : m_trackIndex(trackIndex), m_layerIndex(layerIndex),
          m_explicitId(std::move(explicitId)) {}
    bool execute(Engine& engine) override;
    bool undo(Engine& engine) override;
    const char* getTypeName() const override { return "PatchLayerRemote"; }
    nlohmann::json toJson() const override;
    std::string getDescription() const override;
    static CommandPtr fromJson(const nlohmann::json& j);
private:
    int m_trackIndex;
    int m_layerIndex;
    std::string m_explicitId;     // empty -> auto id
    std::string m_assignedId;     // captured at execute for undo/redo
};

class UnpatchLayerRemoteCommand : public UndoableCommand {
public:
    UnpatchLayerRemoteCommand(int trackIndex, int layerIndex)
        : m_trackIndex(trackIndex), m_layerIndex(layerIndex) {}
    bool execute(Engine& engine) override;
    bool undo(Engine& engine) override;
    const char* getTypeName() const override { return "UnpatchLayerRemote"; }
    nlohmann::json toJson() const override;
    std::string getDescription() const override;
    static CommandPtr fromJson(const nlohmann::json& j);
private:
    int m_trackIndex;
    int m_layerIndex;
    std::string m_previousId;
    bool m_previousArmed{false};
};

class RenameRemotePatchCommand : public UndoableCommand {
public:
    RenameRemotePatchCommand(int trackIndex, int layerIndex, std::string newId)
        : m_trackIndex(trackIndex), m_layerIndex(layerIndex),
          m_newId(std::move(newId)) {}
    bool execute(Engine& engine) override;
    bool undo(Engine& engine) override;
    const char* getTypeName() const override { return "RenameRemotePatch"; }
    nlohmann::json toJson() const override;
    std::string getDescription() const override;
    static CommandPtr fromJson(const nlohmann::json& j);
private:
    int m_trackIndex;
    int m_layerIndex;
    std::string m_newId;
    std::string m_previousId;
};

class SetRemotePatchArmedCommand : public UndoableCommand {
public:
    SetRemotePatchArmedCommand(int trackIndex, int layerIndex, bool armed)
        : m_trackIndex(trackIndex), m_layerIndex(layerIndex), m_armed(armed) {}
    bool execute(Engine& engine) override;
    bool undo(Engine& engine) override;
    const char* getTypeName() const override { return "SetRemotePatchArmed"; }
    nlohmann::json toJson() const override;
    std::string getDescription() const override;
    static CommandPtr fromJson(const nlohmann::json& j);
private:
    int m_trackIndex;
    int m_layerIndex;
    bool m_armed;
    bool m_previousArmed{false};
};

/**
 * A live value for a patched layer, like OSC sends to /entity/layer/<patchId>/<param>.
 * JSON: { "type": "SetRemoteParam", "patchId": "title", "param": "opacity", "value": 1 }
 */
class SetRemoteParamCommand : public Command {
public:
    SetRemoteParamCommand(std::string patchId, std::string param, double value)
        : m_patchId(std::move(patchId)), m_param(std::move(param)), m_value(value) {}
    bool execute(Engine& engine) override;
    const char* getTypeName() const override { return "SetRemoteParam"; }
    nlohmann::json toJson() const override;
    static CommandPtr fromJson(const nlohmann::json& j);
private:
    std::string m_patchId;
    std::string m_param;
    double      m_value;
};

class RenameTrackCommand : public UndoableCommand {
public:
    RenameTrackCommand(int trackIndex, std::string newName)
        : m_trackIndex(trackIndex), m_newName(std::move(newName)) {}
    bool execute(Engine& engine) override;
    bool undo(Engine& engine) override;
    const char* getTypeName() const override { return "RenameTrack"; }
    nlohmann::json toJson() const override;
    std::string getDescription() const override;
    static CommandPtr fromJson(const nlohmann::json& j);
private:
    int         m_trackIndex;
    std::string m_newName;
    std::string m_previousName;
};

class LogClipStateCommand : public Command {
public:
    // Log all clips state
    LogClipStateCommand() = default;

    // Log specific clip
    LogClipStateCommand(int trackIndex, int clipIndex)
        : m_trackIndex(trackIndex), m_clipIndex(clipIndex) {}

    bool execute(Engine& engine) override;
    const char* getTypeName() const override { return "LogClipState"; }
    nlohmann::json toJson() const override;

    static CommandPtr fromJson(const nlohmann::json& j);

private:
    std::optional<int> m_trackIndex;
    std::optional<int> m_clipIndex;
};

// ============================================================================
// UI Commands
// ============================================================================

class SelectTabCommand : public Command {
public:
    SelectTabCommand(const std::string& tabName) : m_tabName(tabName) {}

    bool execute(Engine& engine) override;
    const char* getTypeName() const override { return "SelectTab"; }
    nlohmann::json toJson() const override;

    static CommandPtr fromJson(const nlohmann::json& j);

private:
    std::string m_tabName;  // "Stage" or "Outputs"
};

class SetClipRotationCommand : public UndoableCommand {
public:
    SetClipRotationCommand(int trackIndex, int clipIndex, float rotX, float rotY, float rotZ)
        : m_trackIndex(trackIndex), m_clipIndex(clipIndex),
          m_rotX(rotX), m_rotY(rotY), m_rotZ(rotZ) {}

    void setPreviousRotation(float prevX, float prevY, float prevZ) {
        m_previousRotation = std::array<float, 3>{prevX, prevY, prevZ};
    }

    bool execute(Engine& engine) override;
    bool undo(Engine& engine) override;
    const char* getTypeName() const override { return "SetClipRotation"; }
    nlohmann::json toJson() const override;
    std::string getDescription() const override;

    static CommandPtr fromJson(const nlohmann::json& j);

private:
    int m_trackIndex;
    int m_clipIndex;
    float m_rotX, m_rotY, m_rotZ;
    std::optional<std::array<float, 3>> m_previousRotation;
};

/**
 * Values changed directly in the Properties window: one drag, one typed text, one
 * click. For widgets that have no command of their own. UI only, not scriptable.
 */
class EditPropertiesCommand : public UndoableCommand {
public:
    EditPropertiesCommand(entt::entity entity, EntityEdit edit)
        : m_entity(entity), m_edit(std::move(edit)) {}

    bool execute(Engine& engine) override;
    bool undo(Engine& engine) override;
    bool targetGone(Engine& engine) const override;
    /** A screen, an output and the like: never held (ADR-0031). */
    bool editsStage(Engine& engine) const;
    const char* getTypeName() const override { return "EditProperties"; }
    nlohmann::json toJson() const override;
    std::string getDescription() const override { return "Edit properties"; }

private:
    entt::entity m_entity;
    EntityEdit   m_edit;
};

/** What a stage or routing window did. It wrote to the registry itself. */
class EditStageCommand : public UndoableCommand {
public:
    explicit EditStageCommand(StageEdit edit) : m_edit(std::move(edit)) {}

    // Not if a project was loaded in between.
    bool execute(Engine& engine) override { return !targetGone(engine); }
    bool undo(Engine& engine) override { return takeBack(engine, m_edit, m_undone); }
    bool redo(Engine& engine) override { return takeBack(engine, m_undone, m_edit); }
    bool targetGone(Engine& engine) const override;
    const char* getTypeName() const override { return "EditStage"; }
    nlohmann::json toJson() const override;
    std::string getDescription() const override { return "Edit stage"; }

private:
    // Undoing a new screen also removes the routing it got since. So each way
    // records what it changed, for the way back.
    static bool takeBack(Engine& engine, const StageEdit& edit, StageEdit& reverse);

    StageEdit m_edit;
    StageEdit m_undone;
};

/** JSON: { "type": "SetTimelineDuration", "duration": 60000000 }  (microseconds) */
class SetTimelineDurationCommand : public UndoableCommand {
public:
    explicit SetTimelineDurationCommand(Timecode duration) : m_duration(duration) {}
    void setPreviousDuration(Timecode previous) { m_previous = previous; }

    bool execute(Engine& engine) override;
    bool undo(Engine& engine) override;
    const char* getTypeName() const override { return "SetTimelineDuration"; }
    nlohmann::json toJson() const override;
    static CommandPtr fromJson(const nlohmann::json& j);

private:
    Timecode                m_duration;
    std::optional<Timecode> m_previous;
};

/**
 * Set a clip's scale vector, undoably.
 *
 * Scale used to be live-write-only (no scalar command existed), which was
 * survivable while an edit only touched the axis you dragged. The uniform-scale
 * lock (ScaleLock) breaks that: a locked Scale X drag also moves Y and Z, and if
 * X is animated its keyframe is undoable while a static Y/Z is not — undo would
 * restore X and leave Y/Z scaled, permanently skewing the layer. Committing the
 * whole vector keeps undo coherent whichever axes happen to be animated.
 *
 * JSON format:
 * { "type": "SetClipScale", "trackIndex": 0, "clipIndex": 0, "x": 1.5, "y": 1.5, "z": 1.5 }
 */
class SetClipScaleCommand : public UndoableCommand {
public:
    SetClipScaleCommand(int trackIndex, int clipIndex, float x, float y, float z)
        : m_trackIndex(trackIndex), m_clipIndex(clipIndex),
          m_x(x), m_y(y), m_z(z) {}

    void setPreviousScale(float prevX, float prevY, float prevZ) {
        m_previousScale = std::array<float, 3>{prevX, prevY, prevZ};
    }

    bool execute(Engine& engine) override;
    bool undo(Engine& engine) override;
    const char* getTypeName() const override { return "SetClipScale"; }
    nlohmann::json toJson() const override;
    std::string getDescription() const override;

    static CommandPtr fromJson(const nlohmann::json& j);

private:
    int m_trackIndex;
    int m_clipIndex;
    float m_x, m_y, m_z;
    std::optional<std::array<float, 3>> m_previousScale;
};

// ============================================================================
// Keyframe Animation Commands
// ============================================================================

/**
 * Add a keyframe to a clip's animated property.
 *
 * JSON format:
 * {
 *     "type": "AddKeyframe",
 *     "trackIndex": 0,
 *     "clipIndex": 0,
 *     "property": "PositionX",  // PositionX, PositionY, Rotation, ScaleX, ScaleY, Opacity
 *     "frame": 30,              // Frame relative to clip start
 *     "value": 100.0,
 *     "interpolation": "Linear" // Linear, Step, EaseIn, EaseOut, EaseInOut (optional, default: Linear)
 * }
 */
class AddKeyframeCommand : public Command {
public:
    AddKeyframeCommand(int trackIndex, int clipIndex, const std::string& property,
                       FrameNumber frame, float value, const std::string& interpolation = "Linear")
        : m_trackIndex(trackIndex), m_clipIndex(clipIndex), m_property(property),
          m_frame(frame), m_value(value), m_interpolation(interpolation) {}

    bool execute(Engine& engine) override;
    const char* getTypeName() const override { return "AddKeyframe"; }
    nlohmann::json toJson() const override;
    std::string getDescription() const override;

    static CommandPtr fromJson(const nlohmann::json& j);

private:
    int m_trackIndex;
    int m_clipIndex;
    std::string m_property;
    FrameNumber m_frame;
    float m_value;
    std::string m_interpolation;
};

/**
 * Add-or-update a single keyframe on an animated-property track. Used by
 * the PropertyWindow sliders when they detect the property is already
 * keyframed — dragging the slider rewrites the keyframe at the current
 * frame (After Effects-style), and this command lets that action be
 * undone. Pre-edit state is either "keyframe at this frame had value V"
 * or "no keyframe existed at this frame" (undo removes the new one).
 *
 * Unlike AddKeyframeCommand, this one is undoable and round-trips both
 * existing-keyframe overwrite and new-keyframe insert. Not currently
 * exposed to JSON scripts — emitted only from UI paths.
 */
class UpsertKeyframeCommand : public UndoableCommand {
public:
    // interp defaults to nullopt = "preserve whatever easing the keyframe already
    // has". Value-edit callers must leave it unset, or they silently reset an
    // Easy Ease keyframe back to Linear on every drag.
    UpsertKeyframeCommand(int trackIndex, int clipIndex,
                          AnimatableProperty property, FrameNumber frame,
                          float newValue,
                          std::optional<InterpolationType> interp = std::nullopt)
        : m_trackIndex(trackIndex), m_clipIndex(clipIndex),
          m_property(property), m_frame(frame),
          m_newValue(newValue), m_interp(interp) {}

    // Pre-edit state. setPreviousValue(nullopt) means no keyframe existed
    // at m_frame before the drag — undo then removes the new one.
    void setPreviousValue(std::optional<float> prev) {
        m_previousValue = prev;
        m_hasPreviousState = true;
    }

    // Pre-edit easing, restored by undo alongside the value. Only meaningful
    // when a keyframe existed at m_frame. execute() auto-captures this when the
    // caller doesn't supply it.
    void setPreviousEasing(InterpolationType interp, float easeIn, float easeOut) {
        m_previousInterp    = interp;
        m_previousEaseIn    = easeIn;
        m_previousEaseOut   = easeOut;
        m_hasPreviousEasing = true;
    }

    bool execute(Engine& engine) override;
    bool undo(Engine& engine) override;
    const char* getTypeName() const override { return "UpsertKeyframe"; }
    nlohmann::json toJson() const override;
    std::string getDescription() const override;

    static CommandPtr fromJson(const nlohmann::json& j);

private:
    int m_trackIndex;
    int m_clipIndex;
    AnimatableProperty m_property;
    FrameNumber m_frame;
    float m_newValue;
    std::optional<InterpolationType> m_interp;  // nullopt = preserve existing
    bool m_hasPreviousState{false};
    std::optional<float> m_previousValue;  // nullopt = keyframe didn't exist
    bool m_hasPreviousEasing{false};
    InterpolationType m_previousInterp{InterpolationType::Linear};
    float m_previousEaseIn{0.42f};
    float m_previousEaseOut{0.58f};
};

/**
 * Change a keyframe's interpolation type and bezier control points.
 * Operates on an existing keyframe; no-op if the keyframe is missing.
 * Carries both pickable type and the easeIn/easeOut control points so
 * the bezier-tangent UI can commit a single command on drag-end.
 */
class SetKeyframeInterpolationCommand : public UndoableCommand {
public:
    SetKeyframeInterpolationCommand(int trackIndex, int clipIndex,
                                    AnimatableProperty property, FrameNumber frame,
                                    InterpolationType newInterp,
                                    float newEaseIn, float newEaseOut)
        : m_trackIndex(trackIndex), m_clipIndex(clipIndex),
          m_property(property), m_frame(frame),
          m_newInterp(newInterp),
          m_newEaseIn(newEaseIn), m_newEaseOut(newEaseOut) {}

    void setPreviousState(InterpolationType prev, float prevEaseIn, float prevEaseOut) {
        m_prevInterp = prev;
        m_prevEaseIn = prevEaseIn;
        m_prevEaseOut = prevEaseOut;
        m_hasPreviousState = true;
    }

    bool execute(Engine& engine) override;
    bool undo(Engine& engine) override;
    const char* getTypeName() const override { return "SetKeyframeInterpolation"; }
    nlohmann::json toJson() const override;
    std::string getDescription() const override;

    static CommandPtr fromJson(const nlohmann::json& j);

private:
    int m_trackIndex;
    int m_clipIndex;
    AnimatableProperty m_property;
    FrameNumber m_frame;
    InterpolationType m_newInterp;
    float m_newEaseIn;
    float m_newEaseOut;
    bool m_hasPreviousState{false};
    InterpolationType m_prevInterp{InterpolationType::Linear};
    float m_prevEaseIn{0.42f};
    float m_prevEaseOut{0.58f};
};

/**
 * Move a keyframe on an animated-property track from one frame to another,
 * preserving its value, interpolation type and bezier control points.
 * Used by the timeline's keyframe drag-to-move interaction. Undoable.
 * No-op if no keyframe exists at oldFrame; refuses (returns false) if a
 * different keyframe already occupies newFrame.
 *
 * JSON format:
 * {
 *     "type": "MoveKeyframe",
 *     "trackIndex": 0,
 *     "clipIndex": 0,
 *     "property": "PositionX",
 *     "oldFrame": 10,
 *     "newFrame": 25
 * }
 */
class MoveKeyframeCommand : public UndoableCommand {
public:
    MoveKeyframeCommand(int trackIndex, int clipIndex,
                        AnimatableProperty property,
                        FrameNumber oldFrame, FrameNumber newFrame)
        : m_trackIndex(trackIndex), m_clipIndex(clipIndex),
          m_property(property), m_oldFrame(oldFrame), m_newFrame(newFrame) {}

    bool execute(Engine& engine) override;
    bool undo(Engine& engine) override;
    const char* getTypeName() const override { return "MoveKeyframe"; }
    nlohmann::json toJson() const override;
    std::string getDescription() const override;

    static CommandPtr fromJson(const nlohmann::json& j);

private:
    int m_trackIndex;
    int m_clipIndex;
    AnimatableProperty m_property;
    FrameNumber m_oldFrame;
    FrameNumber m_newFrame;
    // Snapshot of the moved keyframe, captured on first execute for undo —
    // KeyframeTrack::addKeyframe only carries value+interp, so the bezier
    // tangents must be re-applied after the re-insert.
    bool m_hasPreviousState{false};
    float m_movedValue{0.0f};
    InterpolationType m_movedInterp{InterpolationType::Linear};
    float m_movedEaseIn{0.42f};
    float m_movedEaseOut{0.58f};
};

/**
 * Remove a single keyframe from an animated-property track. Undoable —
 * the keyframe's value / interpolation / bezier tangents are snapshotted
 * on execute and restored on undo. Used by the timeline's Delete-key path.
 * Unlike ClearKeyframesCommand this targets one keyframe, not the whole
 * AnimatedProperties component.
 *
 * JSON format:
 * {
 *     "type": "RemoveKeyframe",
 *     "trackIndex": 0,
 *     "clipIndex": 0,
 *     "property": "PositionX",
 *     "frame": 10
 * }
 */
class RemoveKeyframeCommand : public UndoableCommand {
public:
    RemoveKeyframeCommand(int trackIndex, int clipIndex,
                          AnimatableProperty property, FrameNumber frame)
        : m_trackIndex(trackIndex), m_clipIndex(clipIndex),
          m_property(property), m_frame(frame) {}

    bool execute(Engine& engine) override;
    bool undo(Engine& engine) override;
    const char* getTypeName() const override { return "RemoveKeyframe"; }
    nlohmann::json toJson() const override;
    std::string getDescription() const override;

    static CommandPtr fromJson(const nlohmann::json& j);

private:
    int m_trackIndex;
    int m_clipIndex;
    AnimatableProperty m_property;
    FrameNumber m_frame;
    bool m_hasPreviousState{false};
    float m_removedValue{0.0f};
    InterpolationType m_removedInterp{InterpolationType::Linear};
    float m_removedEaseIn{0.42f};
    float m_removedEaseOut{0.58f};
};

/**
 * Move a whole selection of keyframes by the same frame delta, as one undo step.
 *
 * Atomic: validates every destination first and fails without mutating anything
 * if any would land before frame 0 or on top of a keyframe that isn't part of the
 * selection. A group drag can't silently eat a keyframe it didn't select.
 *
 * JSON format:
 * {
 *     "type": "MoveKeyframes",
 *     "delta": 12,
 *     "keyframes": [
 *         {"trackIndex":0,"clipIndex":0,"property":"ScaleX","frame":30},
 *         {"effectEntity":17,"paramName":"blur","frame":45}
 *     ]
 * }
 */
class MoveKeyframesCommand : public UndoableCommand {
public:
    MoveKeyframesCommand(std::vector<KeyframeAddr> addrs, FrameNumber delta)
        : m_addrs(std::move(addrs)), m_delta(delta) {}

    bool execute(Engine& engine) override;
    bool undo(Engine& engine) override;
    const char* getTypeName() const override { return "MoveKeyframes"; }
    nlohmann::json toJson() const override;
    std::string getDescription() const override;
    static CommandPtr fromJson(const nlohmann::json& j);

private:
    std::vector<KeyframeAddr> m_addrs;
    FrameNumber m_delta;
    bool m_hasPreviousState{false};
    std::vector<Keyframe> m_originals;  // parallel to m_addrs; full pre-move keyframes
};

/**
 * Set the interpolation (and bezier handles) on a whole selection, as one undo step.
 *
 * JSON format:
 * {
 *     "type": "SetKeyframesInterpolation",
 *     "interpolation": "ease_in_out",
 *     "easeIn": 0.42, "easeOut": 0.58,
 *     "keyframes": [ ... same addr shape as MoveKeyframes ... ]
 * }
 */
class SetKeyframesInterpolationCommand : public UndoableCommand {
public:
    SetKeyframesInterpolationCommand(std::vector<KeyframeAddr> addrs,
                                     InterpolationType interp,
                                     float easeIn = 0.42f, float easeOut = 0.58f)
        : m_addrs(std::move(addrs)), m_interp(interp),
          m_easeIn(easeIn), m_easeOut(easeOut) {}

    bool execute(Engine& engine) override;
    bool undo(Engine& engine) override;
    const char* getTypeName() const override { return "SetKeyframesInterpolation"; }
    nlohmann::json toJson() const override;
    std::string getDescription() const override;
    static CommandPtr fromJson(const nlohmann::json& j);

private:
    std::vector<KeyframeAddr> m_addrs;
    InterpolationType m_interp;
    float m_easeIn;
    float m_easeOut;
    bool m_hasPreviousState{false};
    std::vector<Keyframe> m_originals;  // parallel to m_addrs
};

/**
 * Set the value on a whole selection, as one undo step. Easing is untouched —
 * same contract as a single-keyframe value edit.
 *
 * JSON format:
 * {
 *     "type": "SetKeyframesValue",
 *     "value": 1.5,
 *     "keyframes": [ ... ]
 * }
 */
class SetKeyframesValueCommand : public UndoableCommand {
public:
    SetKeyframesValueCommand(std::vector<KeyframeAddr> addrs, float value)
        : m_addrs(std::move(addrs)), m_value(value) {}

    bool execute(Engine& engine) override;
    bool undo(Engine& engine) override;
    const char* getTypeName() const override { return "SetKeyframesValue"; }
    nlohmann::json toJson() const override;
    std::string getDescription() const override;
    static CommandPtr fromJson(const nlohmann::json& j);

private:
    std::vector<KeyframeAddr> m_addrs;
    float m_value;
    bool m_hasPreviousState{false};
    std::vector<float> m_previousValues;  // parallel to m_addrs
};

/**
 * Delete a whole selection of keyframes, as one undo step.
 *
 * JSON format:
 * { "type": "RemoveKeyframes", "keyframes": [ ... ] }
 */
class RemoveKeyframesCommand : public UndoableCommand {
public:
    explicit RemoveKeyframesCommand(std::vector<KeyframeAddr> addrs)
        : m_addrs(std::move(addrs)) {}

    bool execute(Engine& engine) override;
    bool undo(Engine& engine) override;
    const char* getTypeName() const override { return "RemoveKeyframes"; }
    nlohmann::json toJson() const override;
    std::string getDescription() const override;
    static CommandPtr fromJson(const nlohmann::json& j);

private:
    std::vector<KeyframeAddr> m_addrs;
    bool m_hasPreviousState{false};
    std::vector<Keyframe> m_originals;  // parallel to m_addrs
};

/**
 * Delete EVERY keyframe on one property of one layer — the AE stopwatch's
 * "toggle animation off" behavior. The property then holds a static value.
 *
 * Distinct from ClearKeyframesCommand, which removes the whole
 * AnimatedProperties component (every property on the clip) and isn't undoable.
 *
 * `holdValue` is the value the property should keep once its animation is gone —
 * normally the track's evaluated value at the playhead, so toggling the stopwatch
 * off doesn't make the layer jump. The UI passes it; the script path may omit it,
 * in which case the static slot is left as-is.
 *
 * JSON format:
 * {
 *     "type": "ClearPropertyKeyframes",
 *     "trackIndex": 0,
 *     "clipIndex": 1,
 *     "property": "ScaleX",
 *     "holdValue": 1.5          // optional
 * }
 */
class ClearPropertyKeyframesCommand : public UndoableCommand {
public:
    ClearPropertyKeyframesCommand(int trackIndex, int clipIndex,
                                  AnimatableProperty property,
                                  std::optional<float> holdValue = std::nullopt)
        : m_trackIndex(trackIndex), m_clipIndex(clipIndex),
          m_property(property), m_holdValue(holdValue) {}

    bool execute(Engine& engine) override;
    bool undo(Engine& engine) override;
    const char* getTypeName() const override { return "ClearPropertyKeyframes"; }
    nlohmann::json toJson() const override;
    std::string getDescription() const override;

    static CommandPtr fromJson(const nlohmann::json& j);

private:
    int m_trackIndex;
    int m_clipIndex;
    AnimatableProperty m_property;
    std::optional<float> m_holdValue;

    bool m_hasPreviousState{false};
    std::vector<Keyframe> m_removedKeyframes;  // full track, restored verbatim by undo
    bool  m_removedTrackEnabled{true};
    std::optional<float> m_previousSlotValue;  // static slot before the hold-write
};

/**
 * Per-parameter sibling of ClearPropertyKeyframesCommand for effect params
 * (hash-keyed EffectAnimatedParameters tracks).
 *
 * JSON format:
 * {
 *     "type": "ClearEffectParamKeyframes",
 *     "effectEntity": 17,
 *     "paramName": "brightness",
 *     "holdValue": 0.5          // optional
 * }
 */

/**
 * Script-style effect addressing. Scripts can't know entity IDs ahead of
 * time, so every effect command's JSON alternatively accepts
 * { "trackIndex": 0, "clipIndex": 0, "effectIndex": 0 } and resolves it
 * to (layer, effect) entities at execute time via the layer's EffectChain
 * node order. Commands that only need the layer (AddEffect) ignore
 * effectIndex.
 */
struct EffectScriptAddr {
    int trackIndex{0};
    int clipIndex{0};
    int effectIndex{0};
};

class ClearEffectParamKeyframesCommand : public UndoableCommand {
public:
    ClearEffectParamKeyframesCommand(entt::entity effectEntity, std::string paramName,
                                     std::optional<float> holdValue = std::nullopt)
        : m_effectEntity(effectEntity), m_paramName(std::move(paramName)),
          m_holdValue(holdValue) {}

    void setScriptAddress(const EffectScriptAddr& a) { m_scriptAddr = a; }

    bool execute(Engine& engine) override;
    bool undo(Engine& engine) override;
    const char* getTypeName() const override { return "ClearEffectParamKeyframes"; }
    nlohmann::json toJson() const override;
    std::string getDescription() const override;

    static CommandPtr fromJson(const nlohmann::json& j);

private:
    entt::entity m_effectEntity;
    std::string  m_paramName;
    std::optional<float> m_holdValue;
    std::optional<EffectScriptAddr> m_scriptAddr;

    bool m_hasPreviousState{false};
    std::vector<Keyframe> m_removedKeyframes;
    std::optional<float> m_previousSlotValue;
};

/**
 * Insert / overwrite a keyframe on an effect parameter (hash-keyed, on
 * EffectAnimatedParameters). Parallel to UpsertKeyframeCommand but
 * keyed by (effectEntity, paramName) — the effect param namespace is
 * open (Brightness / Contrast / Radius / …) so we don't have a closed
 * enum like AnimatableProperty to use. paramName goes on the wire as
 * a string; FNV-1a-rehashed on receipt.
 *
 * JSON format:
 * {
 *     "type": "UpsertEffectKeyframe",
 *     "effectEntity": 17,
 *     "paramName": "brightness",
 *     "frame": 30,
 *     "value": 0.5
 * }
 */
class UpsertEffectKeyframeCommand : public UndoableCommand {
public:
    // interp nullopt = "preserve the keyframe's existing easing" — see
    // UpsertKeyframeCommand, which has the same contract for transform tracks.
    UpsertEffectKeyframeCommand(entt::entity effectEntity, std::string paramName,
                                FrameNumber frame, float newValue,
                                std::optional<InterpolationType> interp = std::nullopt)
        : m_effectEntity(effectEntity), m_paramName(std::move(paramName)),
          m_frame(frame), m_newValue(newValue), m_interp(interp) {}

    void setPreviousValue(std::optional<float> prev) {
        m_previousValue = prev;
        m_hasPreviousState = true;
    }

    void setScriptAddress(const EffectScriptAddr& a) { m_scriptAddr = a; }

    bool execute(Engine& engine) override;
    bool undo(Engine& engine) override;
    const char* getTypeName() const override { return "UpsertEffectKeyframe"; }
    nlohmann::json toJson() const override;
    std::string getDescription() const override;

    static CommandPtr fromJson(const nlohmann::json& j);

private:
    entt::entity      m_effectEntity;
    std::string       m_paramName;
    FrameNumber       m_frame;
    float             m_newValue;
    std::optional<InterpolationType> m_interp;  // nullopt = preserve existing
    std::optional<EffectScriptAddr>  m_scriptAddr;
    bool                 m_hasPreviousState{false};
    std::optional<float> m_previousValue;  // nullopt = no kf at this frame before exec
    bool                 m_hasPreviousEasing{false};
    InterpolationType    m_previousInterp{InterpolationType::Linear};
    float                m_previousEaseIn{0.42f};
    float                m_previousEaseOut{0.58f};
};

/**
 * Remove a keyframe from an effect parameter track (hash-keyed,
 * EffectAnimatedParameters). Parallel to RemoveKeyframeCommand.
 * Snapshots value/interp/tangents on execute so undo can restore.
 *
 * JSON format:
 * {
 *     "type": "RemoveEffectKeyframe",
 *     "effectEntity": 17,
 *     "paramName": "brightness",
 *     "frame": 30
 * }
 */
class RemoveEffectKeyframeCommand : public UndoableCommand {
public:
    RemoveEffectKeyframeCommand(entt::entity effectEntity, std::string paramName,
                                FrameNumber frame)
        : m_effectEntity(effectEntity), m_paramName(std::move(paramName)),
          m_frame(frame) {}

    void setScriptAddress(const EffectScriptAddr& a) { m_scriptAddr = a; }

    bool execute(Engine& engine) override;
    bool undo(Engine& engine) override;
    const char* getTypeName() const override { return "RemoveEffectKeyframe"; }
    nlohmann::json toJson() const override;
    std::string getDescription() const override;

    static CommandPtr fromJson(const nlohmann::json& j);

private:
    entt::entity      m_effectEntity;
    std::string       m_paramName;
    FrameNumber       m_frame;
    std::optional<EffectScriptAddr> m_scriptAddr;
    bool                m_hasPreviousState{false};
    float               m_removedValue{0.0f};
    InterpolationType   m_removedInterp{InterpolationType::Linear};
    float               m_removedEaseIn{0.42f};
    float               m_removedEaseOut{0.58f};
};

/**
 * Clear all keyframes from a clip.
 *
 * JSON format:
 * {
 *     "type": "ClearKeyframes",
 *     "trackIndex": 0,
 *     "clipIndex": 0
 * }
 */
class ClearKeyframesCommand : public Command {
public:
    ClearKeyframesCommand(int trackIndex, int clipIndex)
        : m_trackIndex(trackIndex), m_clipIndex(clipIndex) {}

    bool execute(Engine& engine) override;
    const char* getTypeName() const override { return "ClearKeyframes"; }
    nlohmann::json toJson() const override;
    std::string getDescription() const override;

    static CommandPtr fromJson(const nlohmann::json& j);

private:
    int m_trackIndex;
    int m_clipIndex;
};

// ============================================================================
// Screen Commands
// ============================================================================

/**
 * Add a new screen to the project.
 *
 * JSON format:
 * {
 *     "type": "AddScreen",
 *     "name": "New Screen",
 *     "width": 1920,
 *     "height": 1080
 * }
 */
class AddScreenCommand : public Command {
public:
    AddScreenCommand(const std::string& name, uint32_t width = 1920, uint32_t height = 1080)
        : m_name(name), m_width(width), m_height(height) {}

    bool execute(Engine& engine) override;
    const char* getTypeName() const override { return "AddScreen"; }
    nlohmann::json toJson() const override;
    std::string getDescription() const override;

    static CommandPtr fromJson(const nlohmann::json& j);

private:
    std::string m_name;
    uint32_t m_width;
    uint32_t m_height;
};

/**
 * Set a clip's target screen.
 *
 * JSON format:
 * {
 *     "type": "SetClipTargetScreen",
 *     "trackIndex": 0,
 *     "clipIndex": 0,
 *     "screenName": "Main Screen"  // Use "All Screens" for null target
 * }
 */
class SetClipTargetScreenCommand : public UndoableCommand {
public:
    // By name, as in the JSON. "All Screens" or empty: every visible screen.
    SetClipTargetScreenCommand(int trackIndex, int clipIndex, const std::string& screenName)
        : m_trackIndex(trackIndex), m_clipIndex(clipIndex), m_screenName(screenName) {}

    bool execute(Engine& engine) override;
    bool undo(Engine& engine) override;
    const char* getTypeName() const override { return "SetClipTargetScreen"; }
    nlohmann::json toJson() const override;
    std::string getDescription() const override;

    static CommandPtr fromJson(const nlohmann::json& j);

private:
    int m_trackIndex;
    int m_clipIndex;
    std::string m_screenName;
    struct Previous {
        entt::entity asset{entt::null};
        entt::entity screen{entt::null};
    };
    std::optional<Previous> m_previous;
};

/**
 * Replace a clip's full ContentRouting (Plane A per ADR-0021 M3).
 *
 * Carries the routing as `{ "mode": "Direct" | "Tiled", "targets": [ ... ] }`
 * where each target is `{ "screenName": "...", "uvRect": [x, y, w, h] }`.
 * Screen names — not entt::entity values — match SetClipTargetScreen's
 * cross-session-stable convention. Empty targets array means "render on
 * all visible screens" (the legacy null-target semantic).
 *
 * Used by ContentRoutingWindow to author multi-screen feed maps and by
 * PropertyWindow when the user picks a single target (the command falls
 * back to the same path as SetClipTargetScreen in that case). Full-
 * component replace gives trivial undo.
 *
 * JSON format:
 * {
 *     "type": "SetContentRouting",
 *     "trackIndex": 0,
 *     "clipIndex": 0,
 *     "mode": "Tiled",
 *     "targets": [
 *         {"screenName": "Left LED",   "uvRect": [0.0, 0.0, 0.333, 1.0]},
 *         {"screenName": "Middle LED", "uvRect": [0.333, 0.0, 0.333, 1.0]},
 *         {"screenName": "Right LED",  "uvRect": [0.666, 0.0, 0.334, 1.0]}
 *     ]
 * }
 */
class SetContentRoutingCommand : public UndoableCommand {
public:
    struct TargetSpec {
        std::string screenName;
        std::array<float, 4> uvRect{0.0f, 0.0f, 1.0f, 1.0f};
    };

    SetContentRoutingCommand(int trackIndex, int clipIndex,
                              const std::string& mode,
                              std::vector<TargetSpec> targets)
        : m_trackIndex(trackIndex), m_clipIndex(clipIndex),
          m_mode(mode), m_targets(std::move(targets)) {}

    bool execute(Engine& engine) override;
    bool undo(Engine& engine) override;
    const char* getTypeName() const override { return "SetContentRouting"; }
    nlohmann::json toJson() const override;
    std::string getDescription() const override;

    static CommandPtr fromJson(const nlohmann::json& j);

private:
    int m_trackIndex;
    int m_clipIndex;
    std::string m_mode;                // "Direct" or "Tiled"
    std::vector<TargetSpec> m_targets;

    // Captured on first execute for undo. Use the same TargetSpec/mode
    // shape so undo restores name-based routing across project reloads.
    bool m_previousCaptured{false};
    std::string m_previousMode;
    std::vector<TargetSpec> m_previousTargets;

    // During a hold a custom routing is a new asset, as the outputs use the old one.
    // Undo goes back to that, and parks the new one.
    struct Held {
        entt::entity        before{entt::null};
        entt::entity        screenBefore{entt::null};
        entt::entity        made{entt::null};  // or null: a screen, or all of them
        ContentRoutingAsset parked;
        bool                isParked{false};
    };
    std::optional<Held> m_held;
};

/**
 * Assert that a Screen with the given name exists in the registry.
 * Fails the script (non-zero exit) if absent. Used by integration tests
 * to verify project-load preserved screens by name.
 *
 * JSON format:
 * {
 *     "type": "AssertScreenExists",
 *     "name": "Main Screen"
 * }
 */
class AssertScreenExistsCommand : public Command {
public:
    explicit AssertScreenExistsCommand(const std::string& name) : m_name(name) {}

    bool execute(Engine& engine) override;
    const char* getTypeName() const override { return "AssertScreenExists"; }
    nlohmann::json toJson() const override;
    std::string getDescription() const override;

    static CommandPtr fromJson(const nlohmann::json& j);

private:
    std::string m_name;
};

/**
 * Assert that the registry contains exactly N Screen entities.
 *
 * JSON format:
 * {
 *     "type": "AssertScreenCount",
 *     "count": 2
 * }
 */
class AssertScreenCountCommand : public Command {
public:
    explicit AssertScreenCountCommand(size_t count) : m_count(count) {}

    bool execute(Engine& engine) override;
    const char* getTypeName() const override { return "AssertScreenCount"; }
    nlohmann::json toJson() const override;
    std::string getDescription() const override;

    static CommandPtr fromJson(const nlohmann::json& j);

private:
    size_t m_count;
};

/**
 * Assert that the renderer's video texture slot pool currently has exactly N
 * allocated slots. Used to verify the on_destroy<VideoTexture> deferred-free
 * path (Phase 1 of the stress_16screen follow-up). The count updates after the
 * show thread drains its deferred-free queue, so call after a WaitFrames/WaitSeconds
 * to give the show thread time to process.
 *
 * JSON format:
 * {
 *     "type": "AssertVideoTextureSlotsAllocated",
 *     "count": 1
 * }
 */
class AssertVideoTextureSlotsAllocatedCommand : public Command {
public:
    explicit AssertVideoTextureSlotsAllocatedCommand(uint32_t count) : m_count(count) {}

    bool execute(Engine& engine) override;
    const char* getTypeName() const override { return "AssertVideoTextureSlotsAllocated"; }
    nlohmann::json toJson() const override;
    std::string getDescription() const override;

    static CommandPtr fromJson(const nlohmann::json& j);

private:
    uint32_t m_count;
};

/**
 * Assert that a renderer stale-generation skip counter is at least `min` (#90).
 * When a video-texture upload/draw is rejected because its captured slot
 * generation no longer matches the slot's current generation — the cross-tick
 * stale-cached-snapshot case — the renderer bumps a monotonic counter. There
 * are two counters: one for rejected UPLOADS, one for skipped DRAWS.
 *
 * `kind` selects which: "upload" (default — preserves the original
 * upload-only semantics), "draw", or "any" (upload + draw summed). A value
 * >= `min` proves the corresponding generation guard actually fired.
 *
 * JSON format:
 * {
 *     "type": "AssertVideoTextureStaleGenerationSkips",
 *     "min": 1,
 *     "kind": "upload"   // optional: "upload" | "draw" | "any"
 * }
 */
class AssertVideoTextureStaleGenerationSkipsCommand : public Command {
public:
    enum class Kind { Upload, Draw, Any };
    AssertVideoTextureStaleGenerationSkipsCommand(uint64_t min, Kind kind)
        : m_min(min), m_kind(kind) {}

    bool execute(Engine& engine) override;
    const char* getTypeName() const override { return "AssertVideoTextureStaleGenerationSkips"; }
    nlohmann::json toJson() const override;
    std::string getDescription() const override;

    static CommandPtr fromJson(const nlohmann::json& j);

private:
    uint64_t m_min;
    Kind     m_kind;
};

/**
 * Assert how often a video frame didn't fit the texture made for its clip, so
 * that the output waited for the GPU to make another one. Counts from the start.
 * JSON: { "type": "AssertVideoTextureRebuilds", "count": 0 }
 */
class AssertVideoTextureRebuildsCommand : public Command {
public:
    explicit AssertVideoTextureRebuildsCommand(uint64_t count) : m_count(count) {}
    bool execute(Engine& engine) override;
    const char* getTypeName() const override { return "AssertVideoTextureRebuilds"; }
    nlohmann::json toJson() const override;
    std::string getDescription() const override { return "Assert video texture rebuilds"; }
    static CommandPtr fromJson(const nlohmann::json& j);
private:
    uint64_t m_count;
};

/**
 * Hold and take (ADR-0031): the show plays on as it is while the project is changed,
 * and gets all the changes at once. Neither is undoable; both only change what plays.
 * See DropProgramCommand for the way back.
 * JSON: { "type": "HoldProgram" }, { "type": "TakeProgram" }
 */
class HoldProgramCommand : public Command {
public:
    explicit HoldProgramCommand(bool hold) : m_hold(hold) {}
    bool execute(Engine& engine) override;
    const char* getTypeName() const override { return m_hold ? "HoldProgram" : "TakeProgram"; }
    nlohmann::json toJson() const override { return {{"type", getTypeName()}}; }
    std::string getDescription() const override { return m_hold ? "Hold program" : "Take"; }
    static CommandPtr holdFromJson(const nlohmann::json&) {
        return std::make_unique<HoldProgramCommand>(true);
    }
    static CommandPtr takeFromJson(const nlohmann::json&) {
        return std::make_unique<HoldProgramCommand>(false);
    }
private:
    bool m_hold;
};

/**
 * Ends a hold without its changes. One step to undo, which holds the program again. The
 * stage, master audio and input mappings are never held, so changes to them stay.
 * JSON: { "type": "DropProgram" }
 */
class DropProgramCommand : public Command {
public:
    bool execute(Engine& engine) override;
    const char* getTypeName() const override { return "DropProgram"; }
    nlohmann::json toJson() const override { return {{"type", getTypeName()}}; }
    std::string getDescription() const override { return "Drop held changes"; }
    static CommandPtr fromJson(const nlohmann::json&) {
        return std::make_unique<DropProgramCommand>();
    }
};

/** Opens the Preview window. JSON: { "type": "ShowPreview", "visible": true } */
class ShowPreviewCommand : public Command {
public:
    explicit ShowPreviewCommand(bool visible) : m_visible(visible) {}
    bool execute(Engine& engine) override;
    const char* getTypeName() const override { return "ShowPreview"; }
    nlohmann::json toJson() const override { return {{"type", "ShowPreview"}, {"visible", m_visible}}; }
    std::string getDescription() const override { return m_visible ? "Show preview" : "Hide preview"; }
    static CommandPtr fromJson(const nlohmann::json& j) {
        return std::make_unique<ShowPreviewCommand>(j.value("visible", true));
    }
private:
    bool m_visible;
};

/** JSON: { "type": "AssertProgramHeld", "held": true } */
class AssertProgramHeldCommand : public Command {
public:
    explicit AssertProgramHeldCommand(bool held) : m_held(held) {}
    bool execute(Engine& engine) override;
    const char* getTypeName() const override { return "AssertProgramHeld"; }
    nlohmann::json toJson() const override { return {{"type", getTypeName()}, {"held", m_held}}; }
    std::string getDescription() const override { return "Assert program held"; }
    static CommandPtr fromJson(const nlohmann::json& j) {
        return std::make_unique<AssertProgramHeldCommand>(j.value("held", true));
    }
private:
    bool m_held;
};

/**
 * No show frame waited for a pipeline that could have been built ahead
 * (IRenderer::prepareInputColorSpace), or at most maxCount did.
 * JSON: { "type": "AssertPipelinesBuiltWhileDrawing", "maxCount": 0 }
 */
class AssertPipelinesBuiltWhileDrawingCommand : public Command {
public:
    explicit AssertPipelinesBuiltWhileDrawingCommand(uint64_t maxCount) : m_maxCount(maxCount) {}
    bool execute(Engine& engine) override;
    const char* getTypeName() const override { return "AssertPipelinesBuiltWhileDrawing"; }
    nlohmann::json toJson() const override;
    std::string getDescription() const override { return "Assert pipelines built while drawing"; }
    static CommandPtr fromJson(const nlohmann::json& j);
private:
    uint64_t m_maxCount;
};

/**
 * The media bin's "input colour space" of a library file; "" = as decoded.
 * JSON: { "type": "SetInputColorSpace", "filepath": "...", "colorSpace": "ACEScg" }
 */
class SetInputColorSpaceCommand : public Command {
public:
    SetInputColorSpaceCommand(std::string filepath, std::string colorSpace)
        : m_filepath(std::move(filepath)), m_colorSpace(std::move(colorSpace)) {}
    bool execute(Engine& engine) override;
    const char* getTypeName() const override { return "SetInputColorSpace"; }
    nlohmann::json toJson() const override;
    std::string getDescription() const override { return "Set input colour space"; }
    static CommandPtr fromJson(const nlohmann::json& j);
private:
    std::string m_filepath;
    std::string m_colorSpace;
};

/**
 * Assert that the engine-global FrameCache currently holds an exact entry
 * for (clipEntity at trackIndex/clipIndex, sourceFrame). This is the gate
 * for the click-to-recently-viewed-frame fast path — Phase C.10's promise
 * is that re-seeking to a recently-decoded source frame is a cache hit, not
 * a re-decode.
 *
 * Usage in tests: warm the cache by seeking to N, seek elsewhere, seek back
 * to N, then AssertFrameCached the source frame N maps to. Failure here means
 * either the cache evicted under-budget (regression in eviction policy), or
 * the producer/consumer wiring is broken (frames aren't landing in the cache).
 *
 * JSON:
 * {
 *     "type": "AssertFrameCached",
 *     "trackIndex": 0,
 *     "clipIndex": 0,
 *     "sourceFrame": 8
 * }
 */
class AssertFrameCachedCommand : public Command {
public:
    AssertFrameCachedCommand(int trackIndex, int clipIndex, FrameNumber sourceFrame)
        : m_trackIndex(trackIndex), m_clipIndex(clipIndex), m_sourceFrame(sourceFrame) {}

    bool execute(Engine& engine) override;
    const char* getTypeName() const override { return "AssertFrameCached"; }
    nlohmann::json toJson() const override;
    std::string getDescription() const override;

    static CommandPtr fromJson(const nlohmann::json& j);

private:
    int         m_trackIndex;
    int         m_clipIndex;
    FrameNumber m_sourceFrame;
};

/**
 * Live-set the engine-global FrameCache budget. Used by the budget-stress
 * test to shrink the cache below a clip's working set, forcing the LRU
 * eviction path to do real work.
 *
 * JSON:
 * {
 *     "type": "SetFrameCacheBudget",
 *     "bytes": 81920
 * }
 */
class SetFrameCacheBudgetCommand : public Command {
public:
    explicit SetFrameCacheBudgetCommand(uint64_t bytes) : m_bytes(bytes) {}

    bool execute(Engine& engine) override;
    const char* getTypeName() const override { return "SetFrameCacheBudget"; }
    nlohmann::json toJson() const override;
    std::string getDescription() const override;

    static CommandPtr fromJson(const nlohmann::json& j);

private:
    uint64_t m_bytes;
};

/**
 * Assert the cache invariant `bytesUsed <= maxBytes && entryCount > 0`.
 *
 * The `entryCount > 0` check guards against the trivial-pass: a cache with
 * zero entries trivially satisfies the budget. We want to prove the cache
 * is *alive* (decoder is filling it) AND staying within budget.
 *
 * JSON:
 * {
 *     "type": "AssertFrameCacheBudgetOK"
 * }
 */
class AssertFrameCacheBudgetOKCommand : public Command {
public:
    AssertFrameCacheBudgetOKCommand() = default;

    bool execute(Engine& engine) override;
    const char* getTypeName() const override { return "AssertFrameCacheBudgetOK"; }
    nlohmann::json toJson() const override { return {{"type", "AssertFrameCacheBudgetOK"}}; }
    std::string getDescription() const override { return "Assert FrameCache stays within budget"; }

    static CommandPtr fromJson(const nlohmann::json&) {
        return std::make_unique<AssertFrameCacheBudgetOKCommand>();
    }
};

// ============================================================================
// Playback-mode / framerate / duration overrides (for integration tests)
// ============================================================================

/**
 * Override a clip's PlaybackMode.
 *
 * JSON format:
 * {
 *     "type": "SetClipPlaybackMode",
 *     "trackIndex": 0,
 *     "clipIndex": 0,
 *     "mode": "PingPong"   // Freeze | Loop | PingPong
 * }
 */
class SetClipPlaybackModeCommand : public UndoableCommand {
public:
    SetClipPlaybackModeCommand(int trackIndex, int clipIndex, PlaybackMode mode)
        : m_trackIndex(trackIndex), m_clipIndex(clipIndex), m_mode(mode) {}

    void setPreviousMode(PlaybackMode prev) { m_previousMode = prev; }

    bool execute(Engine& engine) override;
    bool undo(Engine& engine) override;
    const char* getTypeName() const override { return "SetClipPlaybackMode"; }
    nlohmann::json toJson() const override;
    std::string getDescription() const override;

    static CommandPtr fromJson(const nlohmann::json& j);

private:
    int m_trackIndex;
    int m_clipIndex;
    PlaybackMode m_mode;
    std::optional<PlaybackMode> m_previousMode;
};

/**
 * Override a clip's source framerate. Also recomputes `clip.duration` from
 * `totalMediaFrames * (timelineFrameRate / clip.framerate)` so the clip's
 * natural length on the timeline matches the new rate — mirroring the behavior
 * of ProjectSerializer::load and Engine import paths. Use to drive mixed-fps
 * tests that exercise the sourceFrame = localFrame * (srcFps / tlFps) mapping
 * in DecodeSystem / PlaybackTimeAuthority.
 *
 * JSON format:
 * {
 *     "type": "SetClipFramerate",
 *     "trackIndex": 0,
 *     "clipIndex": 0,
 *     "framerate": 24.0
 * }
 */
class SetClipFramerateCommand : public UndoableCommand {
public:
    SetClipFramerateCommand(int trackIndex, int clipIndex, double framerate)
        : m_trackIndex(trackIndex), m_clipIndex(clipIndex), m_framerate(framerate) {}

    // Framerate changes recompute clip duration — both need to restore.
    void setPreviousState(double prevFramerate, FrameNumber prevDuration) {
        m_previousFramerate = prevFramerate;
        m_previousDuration = prevDuration;
    }

    bool execute(Engine& engine) override;
    bool undo(Engine& engine) override;
    const char* getTypeName() const override { return "SetClipFramerate"; }
    nlohmann::json toJson() const override;
    std::string getDescription() const override;

    static CommandPtr fromJson(const nlohmann::json& j);

private:
    int m_trackIndex;
    int m_clipIndex;
    double m_framerate;
    std::optional<double> m_previousFramerate;
    std::optional<FrameNumber> m_previousDuration;
};

/**
 * Override a clip's duration in timeline frames. Mirrors what UI trim does.
 * Required for ping-pong tests because the Freeze/Loop/PingPong branch in
 * DecodeSystem only triggers when sourceLocalFrame >= sourceLength, which
 * requires duration > natural length.
 *
 * JSON format:
 * {
 *     "type": "SetClipDuration",
 *     "trackIndex": 0,
 *     "clipIndex": 0,
 *     "duration": 64
 * }
 */
// ============================================================================
// Section break-point commands (Phase B refactor of Phase C #5).
// Sections live on the timeline as point markers; old `{start, end}` regional
// `AddSection` is kept as a deprecated alias that emits two break points for
// backwards compatibility with v8 project files / legacy scripts.
// ============================================================================

/**
 * Add a section break at the given timeline frame. Undoable.
 *
 * JSON: {"type":"AddSectionBreak","breakFrame":<frame>,
 *        "color":4286074559,"fadeSeconds":0.0}
 */
class AddSectionBreakCommand : public UndoableCommand {
public:
    AddSectionBreakCommand(FrameNumber breakFrame,
                           uint32_t color = 0xFF6090C8, double fadeSeconds = 0.0)
        : m_breakFrame(breakFrame),
          m_color(color), m_fadeSeconds(fadeSeconds) {}

    bool execute(Engine& engine) override;
    bool undo(Engine& engine) override;
    bool redo(Engine& engine) override;
    const char* getTypeName() const override { return "AddSectionBreak"; }
    nlohmann::json toJson() const override;
    std::string getDescription() const override;
    static CommandPtr fromJson(const nlohmann::json& j);

private:
    FrameNumber m_breakFrame;
    uint32_t    m_color;
    double      m_fadeSeconds;
    bool        m_inserted{false};
};

/**
 * Remove a section break at the given timeline frame. Captures pre-state
 * for undo. JSON: {"type":"RemoveSectionBreak","breakFrame":<frame>}
 */
class RemoveSectionBreakCommand : public UndoableCommand {
public:
    explicit RemoveSectionBreakCommand(FrameNumber breakFrame) : m_breakFrame(breakFrame) {}

    bool execute(Engine& engine) override;
    bool undo(Engine& engine) override;
    bool redo(Engine& engine) override;
    const char* getTypeName() const override { return "RemoveSectionBreak"; }
    nlohmann::json toJson() const override;
    std::string getDescription() const override;
    static CommandPtr fromJson(const nlohmann::json& j);

private:
    FrameNumber m_breakFrame;
    bool        m_captured{false};
    Timeline::Section m_previousState;
};

/**
 * Edit an existing section break. UI sets `setPreviousState` to the pre-edit
 * snapshot so undo restores the original even when `breakFrame` changed.
 *
 * JSON: {"type":"EditSectionBreak","oldBreakFrame":...,"newBreakFrame":...,
 *        "newColor":...,"newFadeSeconds":0.0}
 */
class EditSectionBreakCommand : public UndoableCommand {
public:
    EditSectionBreakCommand(FrameNumber oldBreakFrame, FrameNumber newBreakFrame,
                            uint32_t newColor, double newFadeSeconds)
        : m_oldBreakFrame(oldBreakFrame), m_newBreakFrame(newBreakFrame),
          m_newColor(newColor), m_newFadeSeconds(newFadeSeconds) {}

    void setPreviousState(Timeline::Section prev) {
        m_previousState = std::move(prev);
        m_hasPreviousState = true;
    }

    bool execute(Engine& engine) override;
    bool undo(Engine& engine) override;
    bool redo(Engine& engine) override;
    const char* getTypeName() const override { return "EditSectionBreak"; }
    nlohmann::json toJson() const override;
    std::string getDescription() const override;
    static CommandPtr fromJson(const nlohmann::json& j);

private:
    FrameNumber m_oldBreakFrame;
    FrameNumber m_newBreakFrame;
    uint32_t    m_newColor;
    double      m_newFadeSeconds;
    bool        m_hasPreviousState{false};
    Timeline::Section m_previousState;
};

/**
 * Spacebar GO when the timeline is at a section break. Not undoable —
 * playback transport changes stay outside the undo stack (matches the
 * Play/Pause/Seek pattern).
 *
 * JSON: {"type":"SectionGo"}
 */
class SectionGoCommand : public Command {
public:
    bool execute(Engine& engine) override;
    const char* getTypeName() const override { return "SectionGo"; }
    bool isTransport() const override { return true; }
    bool executeOnShow(Engine& engine) override;
    nlohmann::json toJson() const override { return {{"type", "SectionGo"}}; }
    std::string getDescription() const override { return "Section GO"; }
    Affinity getAffinity() const override { return Affinity::Editor; }
    static CommandPtr fromJson(const nlohmann::json&) {
        return std::make_unique<SectionGoCommand>();
    }
};

/**
 * Set a clip's section behavior policy (Normal | Locked). Phase B serializes
 * the value but treats every clip as Locked at runtime; Phase C activates
 * the Normal continuation path.
 *
 * JSON: {"type":"SetClipSectionBehavior","trackIndex":0,"clipIndex":0,
 *        "behavior":"Locked"}
 */
class SetClipSectionBehaviorCommand : public UndoableCommand {
public:
    SetClipSectionBehaviorCommand(int trackIndex, int clipIndex, SectionBehavior behavior)
        : m_trackIndex(trackIndex), m_clipIndex(clipIndex), m_behavior(behavior) {}

    void setPreviousBehavior(SectionBehavior prev) { m_previousBehavior = prev; }

    bool execute(Engine& engine) override;
    bool undo(Engine& engine) override;
    const char* getTypeName() const override { return "SetClipSectionBehavior"; }
    nlohmann::json toJson() const override;
    std::string getDescription() const override;
    static CommandPtr fromJson(const nlohmann::json& j);

private:
    int m_trackIndex;
    int m_clipIndex;
    SectionBehavior m_behavior;
    std::optional<SectionBehavior> m_previousBehavior;
};

/**
 * Deprecated: legacy region-style section command. Phase B keeps it as an
 * alias that emits TWO break points (start + end) so v8 scripts and project
 * files keep working without rewriting. Prefer AddSectionBreak for new code.
 *
 * JSON: {"type":"AddSection","name":"Verse 1","start":1000000,"end":5000000,"color":...}
 */
class AddSectionCommand : public Command {
public:
    AddSectionCommand(std::string name, Timecode start, Timecode end, uint32_t color = 0xFF6090C8)
        : m_name(std::move(name)), m_start(start), m_end(end), m_color(color) {}

    bool execute(Engine& engine) override;
    const char* getTypeName() const override { return "AddSection"; }
    nlohmann::json toJson() const override;
    std::string getDescription() const override;
    static CommandPtr fromJson(const nlohmann::json& j);

private:
    std::string m_name;
    Timecode m_start;
    Timecode m_end;
    uint32_t m_color;
};

class AssertSectionCountCommand : public Command {
public:
    explicit AssertSectionCountCommand(size_t count) : m_count(count) {}
    bool execute(Engine& engine) override;
    const char* getTypeName() const override { return "AssertSectionCount"; }
    nlohmann::json toJson() const override;
    std::string getDescription() const override;
    static CommandPtr fromJson(const nlohmann::json& j);
private:
    size_t m_count;
};

/**
 * Assert the timeline's playhead currently sits at the given frame number.
 * Used by section-pause integration tests to verify the SectionScheduler
 * snapped the playhead at the expected break.
 *
 * JSON: {"type":"AssertPlayheadAtFrame","frame":60}
 */
class AssertPlayheadAtFrameCommand : public Command {
public:
    AssertPlayheadAtFrameCommand(FrameNumber frame, FrameNumber tolerance = 0)
        : m_frame(frame), m_tolerance(tolerance) {}

    bool execute(Engine& engine) override;
    const char* getTypeName() const override { return "AssertPlayheadAtFrame"; }
    nlohmann::json toJson() const override;
    std::string getDescription() const override;
    static CommandPtr fromJson(const nlohmann::json& j);

private:
    FrameNumber m_frame;
    FrameNumber m_tolerance;
};

/**
 * Assert a single keyframe's interpolation type (and optionally its bezier
 * handles). Gates the "editing a keyframe's value must not reset its easing"
 * contract at the command layer, where the UI actually goes through.
 *
 * Interp strings: "Linear" | "Step" | "EaseIn" | "EaseOut" | "EaseInOut".
 *
 * JSON:
 * {"type":"AssertKeyframeInterpolation","trackIndex":0,"clipIndex":0,
 *  "property":"ScaleX","frame":30,"interpolation":"EaseInOut",
 *  "easeIn":0.25,"easeOut":0.75}     // easeIn/easeOut optional
 */
class AssertKeyframeInterpolationCommand : public Command {
public:
    AssertKeyframeInterpolationCommand(int trackIndex, int clipIndex,
                                       AnimatableProperty property, FrameNumber frame,
                                       InterpolationType interp,
                                       std::optional<float> easeIn = std::nullopt,
                                       std::optional<float> easeOut = std::nullopt)
        : m_trackIndex(trackIndex), m_clipIndex(clipIndex), m_property(property),
          m_frame(frame), m_interp(interp), m_easeIn(easeIn), m_easeOut(easeOut) {}

    bool execute(Engine& engine) override;
    const char* getTypeName() const override { return "AssertKeyframeInterpolation"; }
    nlohmann::json toJson() const override;
    std::string getDescription() const override;
    static CommandPtr fromJson(const nlohmann::json& j);

private:
    int m_trackIndex;
    int m_clipIndex;
    AnimatableProperty m_property;
    FrameNumber m_frame;
    InterpolationType m_interp;
    std::optional<float> m_easeIn;
    std::optional<float> m_easeOut;
};

/**
 * Assert the timeline is currently in the requested playback state.
 * State strings: "Stopped" | "Playing" | "Paused".
 *
 * JSON: {"type":"AssertPlaybackState","state":"Paused"}
 */
class AssertPlaybackStateCommand : public Command {
public:
    explicit AssertPlaybackStateCommand(PlaybackState state) : m_state(state) {}

    bool execute(Engine& engine) override;
    const char* getTypeName() const override { return "AssertPlaybackState"; }
    nlohmann::json toJson() const override;
    std::string getDescription() const override;
    static CommandPtr fromJson(const nlohmann::json& j);

private:
    PlaybackState m_state;
};

/**
 * Assert the clip at (trackIndex, clipIndex) currently maps to `expected`
 * source-media frame. Used by Phase C continuation tests to verify that
 * Loop / PingPong clips keep cycling while the playhead is parked at a
 * section break, and that Locked clips freeze. Calls
 * PlaybackTimeAuthority::mapToMediaFrame with the entity handle so the
 * ClipPlaybackPhase override fires when set.
 *
 * The `mode` controls how the result is compared:
 *   - "equal"    (default): pass when |actual - expected| <= tolerance.
 *   - "notEqual"          : pass when |actual - expected| >  tolerance
 *                           (used to verify continuation drift away from
 *                           a known seed value).
 *
 * JSON: {"type":"AssertClipMediaFrame","trackIndex":0,"clipIndex":0,
 *        "expected":12,"tolerance":1,"mode":"equal"}
 */
class AssertClipMediaFrameCommand : public Command {
public:
    // NotNatural: assert the mapped frame differs from the phase-discarding
    // natural mapping evaluated at the same playhead instant. This is the
    // machine-speed-independent form of "the anchor/continuation branch is
    // steering": valid at any playhead, unlike notEqual against a
    // hard-coded natural value that is only correct at one specific frame.
    // `expected` is ignored in this mode; `tolerance` widens the exclusion
    // bracket around the natural value.
    enum class Mode { Equal, NotEqual, NotNatural };

    AssertClipMediaFrameCommand(int trackIndex, int clipIndex,
                                FrameNumber expected,
                                FrameNumber tolerance = 0,
                                Mode mode = Mode::Equal)
        : m_trackIndex(trackIndex)
        , m_clipIndex(clipIndex)
        , m_expected(expected)
        , m_tolerance(tolerance)
        , m_mode(mode) {}

    bool execute(Engine& engine) override;
    const char* getTypeName() const override { return "AssertClipMediaFrame"; }
    nlohmann::json toJson() const override;
    std::string getDescription() const override;
    static CommandPtr fromJson(const nlohmann::json& j);

private:
    int         m_trackIndex;
    int         m_clipIndex;
    FrameNumber m_expected;
    FrameNumber m_tolerance;
    Mode        m_mode;
};

/**
 * Assert the media frame the clip has actually PRESENTED — the last frame
 * uploaded to its GPU texture (PlaybackPresenter::presentedFrame) — against
 * `expected` within `tolerance`.
 *
 * Distinct from AssertClipMediaFrame, which asserts the *mapped* frame (what
 * the engine decided to show). The two diverge exactly when an upload is
 * skipped, which is what a frozen picture is; a test on the mapped frame alone
 * passes happily while the screen holds a stale image. Use `notEqual` against
 * the frame a frozen clip would be stuck on to prove the picture is moving.
 */
class AssertClipPresentedFrameCommand : public Command {
public:
    enum class Mode { Equal, NotEqual };

    AssertClipPresentedFrameCommand(int trackIndex, int clipIndex,
                                    FrameNumber expected,
                                    FrameNumber tolerance = 0,
                                    Mode mode = Mode::Equal)
        : m_trackIndex(trackIndex)
        , m_clipIndex(clipIndex)
        , m_expected(expected)
        , m_tolerance(tolerance)
        , m_mode(mode) {}

    bool execute(Engine& engine) override;
    Affinity getAffinity() const override { return Affinity::Editor; }
    const char* getTypeName() const override { return "AssertClipPresentedFrame"; }
    nlohmann::json toJson() const override;
    std::string getDescription() const override;
    static CommandPtr fromJson(const nlohmann::json& j);

private:
    int         m_trackIndex;
    int         m_clipIndex;
    FrameNumber m_expected;
    FrameNumber m_tolerance;
    Mode        m_mode;
};

/**
 * Diagnostic: dump the clip's live transport state to stdout — the same
 * fields the Clip Info "Playback (live)" panel shows. Read-only.
 *
 * The load-bearing pair is mapped vs presented: `mapped` is the source frame
 * the engine decided the clip should show, `presented` is the one that last
 * reached its GPU texture. A frozen picture with an advancing `mapped` is
 * invisible to AssertClipMediaFrame (which only sees `mapped`), so this
 * exists to make the upload side observable from a headless script.
 */
class LogClipPlaybackCommand : public Command {
public:
    LogClipPlaybackCommand(int trackIndex, int clipIndex, std::string label = "")
        : m_trackIndex(trackIndex)
        , m_clipIndex(clipIndex)
        , m_label(std::move(label)) {}

    bool execute(Engine& engine) override;
    Affinity getAffinity() const override { return Affinity::Editor; }
    const char* getTypeName() const override { return "LogClipPlayback"; }
    nlohmann::json toJson() const override;
    std::string getDescription() const override;
    static CommandPtr fromJson(const nlohmann::json& j);

private:
    int         m_trackIndex;
    int         m_clipIndex;
    std::string m_label;
};

/**
 * Assert the clip at (trackIndex, clipIndex) currently has a section-fade
 * envelope multiplier matching `expected` within `tolerance`. Reads
 * `PlaybackTimeAuthority::computeSectionFadeMultiplier(clip)` against the
 * timeline's current frame, so the value reflects the same envelope the
 * Director stamps on the bus payload each tick.
 *
 * JSON: {"type":"AssertClipFadeMultiplier","trackIndex":0,"clipIndex":0,
 *        "expected":0.5,"tolerance":0.05}
 */
class AssertClipFadeMultiplierCommand : public Command {
public:
    AssertClipFadeMultiplierCommand(int trackIndex, int clipIndex,
                                    float expected,
                                    float tolerance = 0.01f)
        : m_trackIndex(trackIndex)
        , m_clipIndex(clipIndex)
        , m_expected(expected)
        , m_tolerance(tolerance) {}

    bool execute(Engine& engine) override;
    const char* getTypeName() const override { return "AssertClipFadeMultiplier"; }
    nlohmann::json toJson() const override;
    std::string getDescription() const override;
    static CommandPtr fromJson(const nlohmann::json& j);

private:
    int   m_trackIndex;
    int   m_clipIndex;
    float m_expected;
    float m_tolerance;
};

/**
 * Assert that the RemoteControlStore overlay produces the expected opacity for
 * a patched layer by calling PlaybackTimeAuthority::buildRenderFrame on the
 * editor thread (same code path the show thread runs). Non-undoable.
 *
 * JSON: {"type":"AssertRemoteRenderOpacity","patchId":"muncher1","expected":1.0,"tolerance":0.01}
 */
class AssertRemoteRenderOpacityCommand : public Command {
public:
    AssertRemoteRenderOpacityCommand(std::string patchId, float expected,
                                     float tolerance = 0.01f)
        : m_patchId(std::move(patchId))
        , m_expected(expected)
        , m_tolerance(tolerance) {}

    bool execute(Engine& engine) override;
    const char* getTypeName() const override { return "AssertRemoteRenderOpacity"; }
    nlohmann::json toJson() const override;
    std::string getDescription() const override;
    static CommandPtr fromJson(const nlohmann::json& j);

private:
    std::string m_patchId;
    float       m_expected;
    float       m_tolerance;
};

// ============================================================================
// Cue Tag Commands (Phase A — numbered timeline markers)
// ============================================================================

/**
 * Fire a cue: seek the timeline to the cue's timestamp and start playback,
 * regardless of current play state. Logs a warning and fails when no cue
 * with the given number exists. Not undoable — playback transport changes
 * stay outside the undo stack (matches Seek/Play).
 *
 * JSON: {"type":"FireCue","number":1.5}
 */
class FireCueCommand : public Command {
public:
    explicit FireCueCommand(double cueNumber) : m_number(cueNumber) {}

    bool execute(Engine& engine) override;
    const char* getTypeName() const override { return "FireCue"; }
    bool isTransport() const override { return true; }
    bool executeOnShow(Engine& engine) override;
    nlohmann::json toJson() const override;
    std::string getDescription() const override;
    static CommandPtr fromJson(const nlohmann::json& j);

private:
    double m_number;
};

/**
 * Arm a cue: select it so DecodeSystem/AudioSystem prewarm its clips
 * (warm-set armed window) without seeking or changing transport state.
 * Pair with FireCue for instant distant jumps. Logs a warning and fails
 * when no cue with the given number exists. Not undoable.
 *
 * JSON: {"type":"ArmCue","number":1.5}
 */
class ArmCueCommand : public Command {
public:
    explicit ArmCueCommand(double cueNumber) : m_number(cueNumber) {}

    bool execute(Engine& engine) override;
    const char* getTypeName() const override { return "ArmCue"; }
    nlohmann::json toJson() const override;
    std::string getDescription() const override;
    static CommandPtr fromJson(const nlohmann::json& j);

private:
    double m_number;
};

// ============================================================================
// DMX commands (#13 — Phase D: DMX/Art-Net plugin)
// ============================================================================

/**
 * Set one DMX output channel. The dmx-artnet plugin's outbound sender
 * reads from a process-shared OutboundBridge; this command writes
 * through that bridge. When the plugin isn't loaded (or is disabled),
 * the command is a silent no-op.
 *
 * Routes through OutboundBridge instead of an entity-bus message:
 * see ADR-0023 (D2R/R2D doesn't fit an engine -> plugin direction).
 *
 * JSON: {"type":"SetDmxOut","universe":0,"channel":1,"value":255}
 *   universe: 0..32767 (Art-Net 15-bit), 1..63999 (sACN spec range)
 *   channel:  1..512 (1-based, matches lighting consoles)
 *   value:    0..255
 */
class SetDmxOutCommand : public Command {
public:
    SetDmxOutCommand(std::uint16_t universe, std::uint16_t channel, std::uint8_t value)
        : m_universe(universe), m_channel(channel), m_value(value) {}

    bool execute(Engine& engine) override;
    const char* getTypeName() const override { return "SetDmxOut"; }
    nlohmann::json toJson() const override;
    std::string getDescription() const override;
    Affinity getAffinity() const override { return Affinity::Either; }
    static CommandPtr fromJson(const nlohmann::json& j);

private:
    std::uint16_t m_universe;
    std::uint16_t m_channel;
    std::uint8_t  m_value;
};

/**
 * Replace the active project's DMX mapping table (#13 / #59). The
 * ShowControlWindow dispatches this on every cell edit. Undoable —
 * captures the pre-edit JSON on first execute and restores it on undo.
 * Redo re-applies the captured new JSON.
 *
 * Coalescing is intentionally not done at the command level: every
 * keystroke is a separate command. Ctrl+Z is a per-edit step-back
 * which matches the muscle-memory of every other property editor in
 * the app.
 *
 * JSON: {"type":"SetDmxMappingsJson","json":"[...]"}
 */
class SetDmxMappingsJsonCommand : public UndoableCommand {
public:
    explicit SetDmxMappingsJsonCommand(std::string newJson)
        : m_newJson(std::move(newJson)) {}

    bool execute(Engine& engine) override;
    bool undo(Engine& engine) override;
    bool redo(Engine& engine) override;
    const char* getTypeName() const override { return "SetDmxMappingsJson"; }
    nlohmann::json toJson() const override;
    std::string getDescription() const override { return "Edit DMX mappings"; }
    static CommandPtr fromJson(const nlohmann::json& j);

private:
    std::string m_newJson;
    std::string m_previousJson;
    bool        m_previousCaptured{false};
};

/** The same for the OSC In or OSC Out tab. JSON: {"type":"SetOscMappingsJson","out":false,"json":""} */
class SetOscMappingsJsonCommand : public UndoableCommand {
public:
    SetOscMappingsJsonCommand(bool out, std::string newJson)
        : m_out(out), m_newJson(std::move(newJson)) {}

    bool execute(Engine& engine) override;
    bool undo(Engine& engine) override;
    const char* getTypeName() const override { return "SetOscMappingsJson"; }
    nlohmann::json toJson() const override;
    std::string getDescription() const override { return "Edit OSC mappings"; }
    static CommandPtr fromJson(const nlohmann::json& j);

private:
    bool                       m_out;
    std::string                m_newJson;
    std::optional<std::string> m_previousJson;
};

/**
 * Add a cue tag at the given integer timeline frame. Fails if a cue with
 * the same number already exists. Undo removes the cue.
 *
 * JSON: {"type":"AddCueAt","number":1.5,"frame":30,"label":""}
 */
class AddCueAtCommand : public UndoableCommand {
public:
    AddCueAtCommand(double number, FrameNumber frame, std::string label)
        : m_number(number), m_frame(frame), m_label(std::move(label)) {}

    bool execute(Engine& engine) override;
    bool undo(Engine& engine) override;
    bool redo(Engine& engine) override;
    const char* getTypeName() const override { return "AddCueAt"; }
    nlohmann::json toJson() const override;
    std::string getDescription() const override;
    static CommandPtr fromJson(const nlohmann::json& j);

private:
    double      m_number;
    FrameNumber m_frame;
    std::string m_label;
    bool        m_inserted{false};
};

/**
 * Remove the cue with the given number. Captures the full pre-state so
 * undo can re-insert with the original timestamp + label.
 *
 * JSON: {"type":"RemoveCue","number":1.5}
 */
class RemoveCueCommand : public UndoableCommand {
public:
    explicit RemoveCueCommand(double number) : m_number(number) {}

    bool execute(Engine& engine) override;
    bool undo(Engine& engine) override;
    bool redo(Engine& engine) override;
    const char* getTypeName() const override { return "RemoveCue"; }
    nlohmann::json toJson() const override;
    std::string getDescription() const override;
    static CommandPtr fromJson(const nlohmann::json& j);

private:
    double  m_number;
    bool    m_captured{false};
    CueTag  m_previousState;
};

/**
 * Edit an existing cue's number/timestamp/label. UI sets `setPreviousState`
 * to the pre-edit snapshot so undo restores exactly that; scripts skip it
 * and execute() auto-captures from live state on first run.
 *
 * Fails if `newNumber` collides with another cue (unless == oldNumber).
 *
 * JSON: {"type":"EditCue","oldNumber":1.0,"newNumber":1.5,
 *        "newFrame":60,"newLabel":"Verse 1"}
 */
class EditCueCommand : public UndoableCommand {
public:
    EditCueCommand(double oldNumber, double newNumber,
                   FrameNumber newFrame, std::string newLabel)
        : m_oldNumber(oldNumber), m_newNumber(newNumber),
          m_newFrame(newFrame), m_newLabel(std::move(newLabel)) {}

    void setPreviousState(CueTag prev) {
        m_previousState = std::move(prev);
        m_hasPreviousState = true;
    }

    bool execute(Engine& engine) override;
    bool undo(Engine& engine) override;
    bool redo(Engine& engine) override;
    const char* getTypeName() const override { return "EditCue"; }
    nlohmann::json toJson() const override;
    std::string getDescription() const override;
    static CommandPtr fromJson(const nlohmann::json& j);

private:
    double      m_oldNumber;
    double      m_newNumber;
    FrameNumber m_newFrame;
    std::string m_newLabel;
    bool        m_hasPreviousState{false};
    CueTag      m_previousState;
};

/**
 * Assert the timeline has exactly N cue tags. Used by integration tests.
 *
 * JSON: {"type":"AssertCueCount","count":3}
 */
class AssertCueCountCommand : public Command {
public:
    explicit AssertCueCountCommand(size_t count) : m_count(count) {}
    bool execute(Engine& engine) override;
    const char* getTypeName() const override { return "AssertCueCount"; }
    nlohmann::json toJson() const override;
    std::string getDescription() const override;
    static CommandPtr fromJson(const nlohmann::json& j);
private:
    size_t m_count;
};

/**
 * Assert that a cue with the given number exists.
 *
 * JSON: {"type":"AssertCueExists","number":1.5}
 */
class AssertCueExistsCommand : public Command {
public:
    explicit AssertCueExistsCommand(double number) : m_number(number) {}
    bool execute(Engine& engine) override;
    const char* getTypeName() const override { return "AssertCueExists"; }
    nlohmann::json toJson() const override;
    std::string getDescription() const override;
    static CommandPtr fromJson(const nlohmann::json& j);
private:
    double m_number;
};

// ============================================================================
// Ripple time edits (Phase C #4) — wrap Timeline::ripple{Insert,Delete}Time
// and own the captured undo records.
// ============================================================================

class RippleInsertTimeCommand : public UndoableCommand {
public:
    RippleInsertTimeCommand(FrameNumber insertFrame, FrameNumber durationFrames)
        : m_insertFrame(insertFrame), m_duration(durationFrames) {}

    bool execute(Engine& engine) override;
    bool undo(Engine& engine) override;
    bool redo(Engine& engine) override;
    const char* getTypeName() const override { return "RippleInsertTime"; }
    nlohmann::json toJson() const override;
    std::string getDescription() const override;

    static CommandPtr fromJson(const nlohmann::json& j);

private:
    FrameNumber m_insertFrame;
    FrameNumber m_duration;
    Timeline::RippleInsertResult m_record;
};

class RippleDeleteTimeCommand : public UndoableCommand {
public:
    RippleDeleteTimeCommand(FrameNumber rangeStart, FrameNumber rangeEnd)
        : m_rangeStart(rangeStart), m_rangeEnd(rangeEnd) {}

    bool execute(Engine& engine) override;
    bool undo(Engine& engine) override;
    bool redo(Engine& engine) override;
    const char* getTypeName() const override { return "RippleDeleteTime"; }
    nlohmann::json toJson() const override;
    std::string getDescription() const override;

    static CommandPtr fromJson(const nlohmann::json& j);

private:
    FrameNumber m_rangeStart;
    FrameNumber m_rangeEnd;
    Timeline::RippleDeleteResult m_record;
};

class SetClipDurationCommand : public UndoableCommand {
public:
    SetClipDurationCommand(int trackIndex, int clipIndex, FrameNumber duration)
        : m_trackIndex(trackIndex), m_clipIndex(clipIndex), m_duration(duration) {}

    void setPreviousDuration(FrameNumber prev) { m_previousDuration = prev; }

    bool execute(Engine& engine) override;
    bool undo(Engine& engine) override;
    const char* getTypeName() const override { return "SetClipDuration"; }
    nlohmann::json toJson() const override;
    std::string getDescription() const override;

    static CommandPtr fromJson(const nlohmann::json& j);

private:
    int m_trackIndex;
    int m_clipIndex;
    FrameNumber m_duration;
    std::optional<FrameNumber> m_previousDuration;
};

/**
 * Set a layer's startFrame for any timeline-resident entity (Clip-backed or
 * Layer-only). Writes through the appropriate path: Clip + syncLayerFromClip
 * for Clip-backed entities; Layer::startFrame directly for Layer-only kinds
 * (OA / Generative / Signal). Clamps: start >= 0, duration stays unchanged
 * (neighbor collision is the caller's responsibility).
 *
 * JSON shape:
 *   { "type": "SetLayerStartFrame",
 *     "trackIndex": 0,
 *     "layerIndex": 0,
 *     "startFrame": 30 }
 */
class SetLayerStartFrameCommand : public UndoableCommand {
public:
    SetLayerStartFrameCommand(int trackIndex, int layerIndex, FrameNumber startFrame)
        : m_trackIndex(trackIndex), m_layerIndex(layerIndex), m_startFrame(startFrame) {}

    void setPreviousStartFrame(FrameNumber prev) { m_previousStartFrame = prev; }

    bool execute(Engine& engine) override;
    bool undo(Engine& engine) override;
    const char* getTypeName() const override { return "SetLayerStartFrame"; }
    nlohmann::json toJson() const override;
    std::string getDescription() const override;

    static CommandPtr fromJson(const nlohmann::json& j);

private:
    int m_trackIndex;
    int m_layerIndex;
    FrameNumber m_startFrame;
    std::optional<FrameNumber> m_previousStartFrame;
};

/**
 * Set a layer's duration for any timeline-resident entity (Clip-backed or
 * Layer-only). Writes through the appropriate path: Clip + syncLayerFromClip
 * for Clip-backed entities; Layer::duration directly for Layer-only kinds
 * (OA / Generative / Signal). Clamps: duration >= 1.
 *
 * JSON shape:
 *   { "type": "SetLayerDuration",
 *     "trackIndex": 0,
 *     "layerIndex": 0,
 *     "duration": 60 }
 */
class SetLayerDurationCommand : public UndoableCommand {
public:
    SetLayerDurationCommand(int trackIndex, int layerIndex, FrameNumber duration)
        : m_trackIndex(trackIndex), m_layerIndex(layerIndex), m_duration(duration) {}

    void setPreviousDuration(FrameNumber prev) { m_previousDuration = prev; }

    bool execute(Engine& engine) override;
    bool undo(Engine& engine) override;
    const char* getTypeName() const override { return "SetLayerDuration"; }
    nlohmann::json toJson() const override;
    std::string getDescription() const override;

    static CommandPtr fromJson(const nlohmann::json& j);

private:
    int m_trackIndex;
    int m_layerIndex;
    FrameNumber m_duration;
    std::optional<FrameNumber> m_previousDuration;
};

/**
 * Set a clip's mediaStartFrame (in-point) — slip edit. Leaves duration
 * untouched, so the timeline footprint stays the same and the source
 * window slides. Clamps to [0, totalMediaFrames - 1].
 *
 * JSON shape:
 *   { "type": "SetClipMediaStartFrame",
 *     "trackIndex": 0,
 *     "clipIndex": 0,
 *     "mediaStartFrame": 12 }
 */
class SetClipMediaStartFrameCommand : public UndoableCommand {
public:
    SetClipMediaStartFrameCommand(int trackIndex, int clipIndex, FrameNumber mediaStartFrame)
        : m_trackIndex(trackIndex), m_clipIndex(clipIndex), m_mediaStartFrame(mediaStartFrame) {}

    void setPreviousMediaStartFrame(FrameNumber prev) { m_previousMediaStartFrame = prev; }

    bool execute(Engine& engine) override;
    bool undo(Engine& engine) override;
    const char* getTypeName() const override { return "SetClipMediaStartFrame"; }
    nlohmann::json toJson() const override;
    std::string getDescription() const override;

    static CommandPtr fromJson(const nlohmann::json& j);

private:
    int m_trackIndex;
    int m_clipIndex;
    FrameNumber m_mediaStartFrame;
    std::optional<FrameNumber> m_previousMediaStartFrame;
};

/**
 * Set a clip's leadFrames: how many timeline frames into its playback (or loop)
 * the clip starts. Splitting a clip sets it on the right half (#138).
 *
 * JSON shape:
 *   { "type": "SetClipLeadFrames", "trackIndex": 0, "clipIndex": 0, "leadFrames": 12 }
 */
class SetClipLeadFramesCommand : public UndoableCommand {
public:
    SetClipLeadFramesCommand(int trackIndex, int clipIndex, FrameNumber leadFrames)
        : m_trackIndex(trackIndex), m_clipIndex(clipIndex), m_leadFrames(leadFrames) {}

    void setPreviousLeadFrames(FrameNumber prev) { m_previousLeadFrames = prev; }

    bool execute(Engine& engine) override;
    bool undo(Engine& engine) override;
    const char* getTypeName() const override { return "SetClipLeadFrames"; }
    nlohmann::json toJson() const override;
    std::string getDescription() const override;

    static CommandPtr fromJson(const nlohmann::json& j);

private:
    int m_trackIndex;
    int m_clipIndex;
    FrameNumber m_leadFrames;
    std::optional<FrameNumber> m_previousLeadFrames;
};

/**
 * Set a clip's mediaOutFrame (out-point) — controls where source playback
 * ends. INCLUSIVE: the last frame played (industry convention). Leaves
 * duration (timeline footprint) untouched: the clip keeps its timeline
 * length, but the playback window shrinks/grows. Past the out-point, the
 * clip's playbackMode (Freeze / Loop / PingPong) decides what plays.
 * Clamps to [mediaStartFrame, totalMediaFrames - 1].
 *
 * JSON shape:
 *   { "type": "SetClipMediaOutFrame",
 *     "trackIndex": 0,
 *     "clipIndex": 0,
 *     "mediaOutFrame": 30 }
 */
class SetClipMediaOutFrameCommand : public UndoableCommand {
public:
    SetClipMediaOutFrameCommand(int trackIndex, int clipIndex, FrameNumber mediaOutFrame)
        : m_trackIndex(trackIndex), m_clipIndex(clipIndex), m_mediaOutFrame(mediaOutFrame) {}

    void setPreviousMediaOutFrame(FrameNumber prev) { m_previousMediaOutFrame = prev; }

    bool execute(Engine& engine) override;
    bool undo(Engine& engine) override;
    const char* getTypeName() const override { return "SetClipMediaOutFrame"; }
    nlohmann::json toJson() const override;
    std::string getDescription() const override;

    static CommandPtr fromJson(const nlohmann::json& j);

private:
    int m_trackIndex;
    int m_clipIndex;
    FrameNumber m_mediaOutFrame;
    std::optional<FrameNumber> m_previousMediaOutFrame;
};

/**
 * Block the editor thread for `ms` milliseconds with a real wall-clock
 * sleep inside execute(). This IS an editor stall: Engine::update stops,
 * the heartbeat goes stale, and the show thread's stall fallback engages
 * (issue #74). The only script command that stalls the editor: the Wait*
 * commands only pause the script.
 *
 * `during` (optional) puts commands on the runtime queue partway through the
 * stall, the way OSC or DMX input would: each entry is a command plus `atMs`,
 * in ascending order.
 *
 * JSON: {"type":"StallEditor","ms":1500,"during":[{"atMs":300,"type":"Pause"}]}
 */
class StallEditorCommand : public Command {
public:
    explicit StallEditorCommand(uint32_t ms, nlohmann::json during = nlohmann::json::array())
        : m_ms(ms), m_during(std::move(during)) {}

    bool execute(Engine& engine) override;
    const char* getTypeName() const override { return "StallEditor"; }
    nlohmann::json toJson() const override;
    std::string getDescription() const override;
    Affinity getAffinity() const override { return Affinity::Editor; }
    static CommandPtr fromJson(const nlohmann::json& j);

private:
    uint32_t m_ms;
    nlohmann::json m_during;
};

/**
 * Hold the editor window's title bar for `ms`, as a user would before dragging it. The
 * script goes on meanwhile; AssertFramesWhileTitleBarHeld counts the editor frames.
 *
 * JSON: {"type":"HoldTitleBar","ms":1500}
 *       {"type":"AssertFramesWhileTitleBarHeld","minCount":10}
 */
class TitleBarCommand : public Command {
public:
    TitleBarCommand(std::string action, uint32_t value)
        : m_action(std::move(action)), m_value(value) {}
    bool execute(Engine& engine) override;
    const char* getTypeName() const override { return m_action.c_str(); }
    nlohmann::json toJson() const override;
    Affinity getAffinity() const override { return Affinity::Editor; }
    static CommandPtr fromJson(const nlohmann::json& j);

private:
    std::string m_action;
    uint32_t    m_value;
};

/**
 * Assert how many signals timeline layers have sent since launch (cues and streamed
 * values, whether or not an OSC sender is configured).
 *
 * JSON: {"type":"AssertSignalsSent","count":1}
 */
class AssertSignalsSentCommand : public Command {
public:
    explicit AssertSignalsSentCommand(std::uint64_t count) : m_count(std::move(count)) {}

    bool execute(Engine& engine) override;
    const char* getTypeName() const override { return "AssertSignalsSent"; }
    nlohmann::json toJson() const override { return {{"type", "AssertSignalsSent"}, {"count", m_count}}; }
    std::string getDescription() const override { return "AssertSignalsSent"; }
    Affinity getAffinity() const override { return Affinity::Editor; }
    static CommandPtr fromJson(const nlohmann::json& j) {
        return std::make_unique<AssertSignalsSentCommand>(j.value("count", std::uint64_t{0}));
    }

private:
    std::uint64_t m_count;
};

/**
 * Assert the outputIndex of every output, in ascending order.
 *
 * JSON: {"type":"AssertOutputIndices","indices":[0,1,2]}
 */
class AssertOutputIndicesCommand : public Command {
public:
    explicit AssertOutputIndicesCommand(std::vector<std::uint32_t> indices) : m_indices(std::move(indices)) {}

    bool execute(Engine& engine) override;
    const char* getTypeName() const override { return "AssertOutputIndices"; }
    nlohmann::json toJson() const override { return {{"type", "AssertOutputIndices"}, {"indices", m_indices}}; }
    std::string getDescription() const override { return "AssertOutputIndices"; }
    Affinity getAffinity() const override { return Affinity::Editor; }
    static CommandPtr fromJson(const nlohmann::json& j) {
        return std::make_unique<AssertOutputIndicesCommand>(j.value("indices", std::vector<std::uint32_t>{}));
    }

private:
    std::vector<std::uint32_t> m_indices;
};

/**
 * Block the show thread for `ms` milliseconds, as a slow GPU or a busy machine
 * would. The editor keeps running, and so does the script.
 *
 * JSON: {"type":"StallShow","ms":400}
 */
class StallShowCommand : public Command {
public:
    explicit StallShowCommand(uint32_t ms) : m_ms(ms) {}

    bool execute(Engine& engine) override;
    const char* getTypeName() const override { return "StallShow"; }
    nlohmann::json toJson() const override;
    std::string getDescription() const override;
    Affinity getAffinity() const override { return Affinity::Editor; }
    static CommandPtr fromJson(const nlohmann::json& j);

private:
    uint32_t m_ms;
};

/**
 * Assert that the show thread has completed at least `minCount` ticks since
 * the engine started. Used by integration tests to verify the show thread
 * keeps advancing even when the editor thread is stalled (Stage 3c gate).
 *
 * JSON: {"type":"AssertShowFrameCountAtLeast","minCount":10}
 */
class AssertShowFrameCountAtLeastCommand : public Command {
public:
    explicit AssertShowFrameCountAtLeastCommand(uint64_t minCount) : m_minCount(minCount) {}

    bool execute(Engine& engine) override;
    const char* getTypeName() const override { return "AssertShowFrameCountAtLeast"; }
    nlohmann::json toJson() const override;
    std::string getDescription() const override;
    Affinity getAffinity() const override { return Affinity::Editor; }
    static CommandPtr fromJson(const nlohmann::json& j);

private:
    uint64_t m_minCount;
};

/**
 * MarkShowFrameCount / AssertShowFrameCountAdvancedBy — delta assertion on
 * the show-thread frame counter. Cumulative AssertShowFrameCountAtLeast
 * cannot distinguish frames produced during a window of interest (e.g. a
 * StallEditor) from frames accrued before or after it, so it either bakes
 * in a machine-speed assumption or misses resumes-after-stall regressions
 * (the Stage 3b condvar-gate class: show thread blocks only while the
 * editor is blocked, then recovers). Mark immediately before the window,
 * assert the advance in the first drain after it — the measured span then
 * covers exactly the window on any machine speed.
 */
class MarkShowFrameCountCommand : public Command {
public:
    MarkShowFrameCountCommand() = default;

    bool execute(Engine& engine) override;
    const char* getTypeName() const override { return "MarkShowFrameCount"; }
    nlohmann::json toJson() const override;
    std::string getDescription() const override;
    Affinity getAffinity() const override { return Affinity::Editor; }
    static CommandPtr fromJson(const nlohmann::json& j);
};

class AssertShowFrameCountAdvancedByCommand : public Command {
public:
    explicit AssertShowFrameCountAdvancedByCommand(uint64_t minAdvance,
                                                   uint64_t maxAdvance = UINT64_MAX)
        : m_minAdvance(minAdvance), m_maxAdvance(maxAdvance) {}

    bool execute(Engine& engine) override;
    const char* getTypeName() const override { return "AssertShowFrameCountAdvancedBy"; }
    nlohmann::json toJson() const override;
    std::string getDescription() const override;
    Affinity getAffinity() const override { return Affinity::Editor; }
    static CommandPtr fromJson(const nlohmann::json& j);

private:
    uint64_t m_minAdvance;
    uint64_t m_maxAdvance;  // optional: proves a StallShow took effect
};

/**
 * Create a synthetic Model entity with a default screen-quad mesh (no OBJ file).
 * **Test-only** — intended exclusively for headless integration scripts; no UI
 * command surface exposes it.
 *
 * Shares the pre-existing show-thread registry-read race documented at
 * OutputManager.cpp:610-612 (same race-surface as AddScreen / createDefaultScreen).
 * The fix is the OutputManager Stage 4 mesh-store refactor; tracked separately.
 *
 * JSON: {"type":"AddSyntheticModel","name":"TestModel"}
 */
class AddSyntheticModelCommand : public Command {
public:
    explicit AddSyntheticModelCommand(std::string name) : m_name(std::move(name)) {}

    bool execute(Engine& engine) override;
    const char* getTypeName() const override { return "AddSyntheticModel"; }
    nlohmann::json toJson() const override;
    std::string getDescription() const override;
    Affinity getAffinity() const override { return Affinity::Editor; }
    static CommandPtr fromJson(const nlohmann::json& j);

private:
    std::string m_name;
};

/**
 * Assert that the total mesh upload count equals exactly `expected`.
 * Used by mesh_upload_paces.json to verify the cold-start gate (0 uploads
 * before the show thread presents) and the one-per-tick steady-state cap.
 *
 * JSON: {"type":"AssertMeshUploadCount","expected":0}
 */
class AssertMeshUploadCountCommand : public Command {
public:
    explicit AssertMeshUploadCountCommand(uint64_t expected) : m_expected(expected) {}

    bool execute(Engine& engine) override;
    const char* getTypeName() const override { return "AssertMeshUploadCount"; }
    nlohmann::json toJson() const override;
    std::string getDescription() const override;
    Affinity getAffinity() const override { return Affinity::Editor; }
    static CommandPtr fromJson(const nlohmann::json& j);

private:
    uint64_t m_expected;
};

/**
 * Test fixture: build a projector-mapped physical output. Creates a Projector
 * that targets the named Screen (so its Model mesh feeds the projector
 * output's per-triangle path in OutputManager::renderToOutput) and a
 * Physical OutputDisplay sourced from it, placed at the origin of display
 * `displayIndex` with a small `width` x `height` window. With no display at
 * that index the output is created disabled (no window) and the command
 * still succeeds, like AssignScreenToDisplay. Not undoable.
 *
 * With `direct` there is no projector: the output shows the screen's content.
 * The output's name is "ProjectorOutput_<screen>" or "DirectOutput_<screen>".
 *
 * JSON: {"type":"AddProjectorOutput","screenName":"Main Screen",
 *        "displayIndex":0,"width":320,"height":180,"direct":false}
 */
class AddProjectorOutputCommand : public Command {
public:
    AddProjectorOutputCommand(std::string screenName, int32_t displayIndex,
                              int32_t width, int32_t height, bool direct,
                              float softEdgeRight = 0.0f)
        : m_screenName(std::move(screenName)), m_displayIndex(displayIndex),
          m_width(width), m_height(height), m_direct(direct),
          m_softEdgeRight(softEdgeRight) {}

    bool execute(Engine& engine) override;
    const char* getTypeName() const override { return "AddProjectorOutput"; }
    nlohmann::json toJson() const override;
    std::string getDescription() const override;
    Affinity getAffinity() const override { return Affinity::Editor; }
    static CommandPtr fromJson(const nlohmann::json& j);

private:
    std::string m_screenName;
    int32_t m_displayIndex;
    int32_t m_width;
    int32_t m_height;
    bool    m_direct;
    float   m_softEdgeRight;  // with `direct`: through a surface that fades out there
};

/**
 * Test hook: close the project, wait in launcher mode, reopen `filepath`. Fails
 * if the closed project's texture and mesh slots aren't freed while the launcher
 * is up. One command, because scripts don't run in launcher mode.
 *
 * JSON: {"type":"ReopenProjectViaLauncher","filepath":"a.entity","timeoutSeconds":5}
 */
class ReopenProjectViaLauncherCommand : public Command {
public:
    ReopenProjectViaLauncherCommand(std::string filepath, double timeoutSeconds)
        : m_filepath(std::move(filepath)), m_timeoutSeconds(timeoutSeconds) {}

    bool execute(Engine& engine) override;
    const char* getTypeName() const override { return "ReopenProjectViaLauncher"; }
    nlohmann::json toJson() const override;
    std::string getDescription() const override;
    Affinity getAffinity() const override { return Affinity::Editor; }
    static CommandPtr fromJson(const nlohmann::json& j);

private:
    std::string m_filepath;
    double m_timeoutSeconds;
};

/**
 * Test hook: replace a Model's mesh through the same path an OBJ hot reload
 * takes (Engine::replaceModelMesh), with a synthetic `subdivisions` x
 * `subdivisions` grid over the default 16:9 plane. Frees the old geometry on
 * the editor thread while the show thread may be rendering the model.
 *
 * JSON: {"type":"ReloadModelMesh","modelName":"Default 16:9 Plane","subdivisions":4}
 */
class ReloadModelMeshCommand : public Command {
public:
    ReloadModelMeshCommand(std::string modelName, int subdivisions)
        : m_modelName(std::move(modelName)), m_subdivisions(subdivisions) {}

    bool execute(Engine& engine) override;
    const char* getTypeName() const override { return "ReloadModelMesh"; }
    nlohmann::json toJson() const override;
    std::string getDescription() const override;
    Affinity getAffinity() const override { return Affinity::Editor; }
    static CommandPtr fromJson(const nlohmann::json& j);

private:
    std::string m_modelName;
    int m_subdivisions;
};

/**
 * Delete a model and its entries in the object library; the files stay on disk.
 * Screens and props keep the id: without a Model they draw a flat quad or nothing,
 * and undo puts the model back on the same entity (ADR-0030).
 *
 * JSON: {"type":"DeleteModel","modelName":"Default 16:9 Plane"}
 */
class DeleteModelCommand : public UndoableCommand {
public:
    explicit DeleteModelCommand(std::string modelName);
    explicit DeleteModelCommand(entt::entity model);
    ~DeleteModelCommand() override;

    bool execute(Engine& engine) override;
    bool undo(Engine& engine) override;
    bool targetGone(Engine& engine) const override;
    const char* getTypeName() const override { return "DeleteModel"; }
    nlohmann::json toJson() const override;
    std::string getDescription() const override;
    static CommandPtr fromJson(const nlohmann::json& j);

private:
    std::string m_modelName;
    entt::entity m_model{entt::null};
    struct Kept;  // while it is deleted
    std::unique_ptr<Kept> m_kept;
};

/**
 * Assert the show thread's mesh store (OutputManager / ShowMeshStore).
 * `meshCount` (optional, exact): meshes the show thread holds.
 * `minProjectorMeshDraws` (optional): the monotonic count of projector
 * targets drawn through the per-triangle mesh path is at least this. Skipped
 * (passes) when the machine has no display, since no output window exists.
 *
 * JSON: {"type":"AssertShowMeshState","meshCount":1,"minProjectorMeshDraws":1}
 */
class AssertShowMeshStateCommand : public Command {
public:
    AssertShowMeshStateCommand(int64_t meshCount, int64_t minProjectorMeshDraws)
        : m_meshCount(meshCount), m_minProjectorMeshDraws(minProjectorMeshDraws) {}

    bool execute(Engine& engine) override;
    const char* getTypeName() const override { return "AssertShowMeshState"; }
    nlohmann::json toJson() const override;
    std::string getDescription() const override;
    Affinity getAffinity() const override { return Affinity::Editor; }
    static CommandPtr fromJson(const nlohmann::json& j);

private:
    int64_t m_meshCount;              // -1 = not checked
    int64_t m_minProjectorMeshDraws;  // -1 = not checked
};

// ============================================================================
// Object Animation Layer commands (Phase 3.3)
// ============================================================================

/**
 * CreateObjectAnimationLayerCommand — debug / script command for Phase 3.3.
 *
 * Creates an OA layer entity on the given track at the given start frame with
 * the given duration. Sets ObjectAnimationLayer::target to the first Screen
 * entity found in the registry (placeholder — Phase 3.5 will expose a
 * target-picker in the LayersWindow).
 *
 * Params:
 *   trackIndex       — 0-based index into timeline tracks
 *   startFrame       — first frame of the OA layer on the timeline
 *   duration         — length in timeline frames
 *   sectionBehavior  — optional "Normal" (default) | "Locked" (Phase 3.8)
 */
class CreateObjectAnimationLayerCommand : public CreateLayersCommand {
public:
    CreateObjectAnimationLayerCommand(int trackIndex, FrameNumber startFrame,
                                      FrameNumber duration,
                                      SectionBehavior behavior = SectionBehavior::Normal)
        : m_trackIndex(trackIndex), m_startFrame(startFrame), m_duration(duration)
        , m_sectionBehavior(behavior) {}

    /** A Screen or Prop. Without one: the first screen. */
    void setTarget(entt::entity target) { m_target = target; }

    bool execute(Engine& engine) override;
    const char* getTypeName() const override { return "CreateObjectAnimationLayer"; }
    nlohmann::json toJson() const override;
    std::string getDescription() const override;
    static CommandPtr fromJson(const nlohmann::json& j);

private:
    int             m_trackIndex;
    FrameNumber     m_startFrame;
    FrameNumber     m_duration;
    SectionBehavior m_sectionBehavior{SectionBehavior::Normal};
    entt::entity    m_target{entt::null};
};

// ============================================================================
// Signal Output Layer commands (Phase 3)
// ============================================================================

/**
 * CreateSignalLayerCommand — script / UI command for creating a Signal Output
 * layer on the timeline.
 *
 * Archetype: Layer (Kind::Signal) + SignalLayer + AnimatedProperties.
 * NO MediaLayer, NO Transform — not a content layer. Mirrors
 * CreateObjectAnimationLayerCommand.
 *
 * Params:
 *   trackIndex — 0-based index into timeline tracks
 *   startFrame — first frame of the layer on the timeline
 *   duration   — length in timeline frames
 */
class CreateSignalLayerCommand : public CreateLayersCommand {
public:
    CreateSignalLayerCommand(int trackIndex, FrameNumber startFrame,
                             FrameNumber duration)
        : m_trackIndex(trackIndex), m_startFrame(startFrame), m_duration(duration) {}

    bool execute(Engine& engine) override;
    const char* getTypeName() const override { return "CreateSignalLayer"; }
    nlohmann::json toJson() const override;
    std::string getDescription() const override;
    static CommandPtr fromJson(const nlohmann::json& j);

private:
    int          m_trackIndex;
    FrameNumber  m_startFrame;
    FrameNumber  m_duration;
};

// ============================================================================
// Input Bus commands
// ============================================================================

/**
 * SetInputChannelCommand — write a float to a named InputBus channel.
 *
 * Lets scripts drive gameplay inputs (Muncher player axes, future
 * controllers) without a real joystick / OSC / MIDI source attached.
 * Same path OSC/MIDI plugins will eventually use, just with the value
 * arriving from a script line instead of a network packet.
 *
 * Params:
 *   channel — channel name, e.g. "muncher.input.x"
 *   value   — float; for axis channels keep in [-1, 1]
 */
class SetInputChannelCommand : public Command {
public:
    SetInputChannelCommand(std::string channel, float value)
        : m_channel(std::move(channel)), m_value(value) {}

    bool execute(Engine& engine) override;
    const char* getTypeName() const override { return "SetInputChannel"; }
    nlohmann::json toJson() const override;
    std::string getDescription() const override;
    Affinity getAffinity() const override { return Affinity::Editor; }
    static CommandPtr fromJson(const nlohmann::json& j);

private:
    std::string m_channel;
    float       m_value;
};

// ============================================================================
// Generative Layer commands (Muncher)
// ============================================================================

/**
 * CreateMuncherLayerCommand — script / UI command for creating a Muncher
 * generative layer on the timeline.
 *
 * Mirrors CreateObjectAnimationLayerCommand. Targets the first Screen
 * entity found in the registry; the user retargets via the Properties
 * panel once that surfaces for generative layers.
 *
 * Params:
 *   trackIndex — 0-based index into timeline tracks
 *   startFrame — first frame of the layer on the timeline
 *   duration   — length in timeline frames
 */
class CreateMuncherLayerCommand : public CreateLayersCommand {
public:
    CreateMuncherLayerCommand(int trackIndex, FrameNumber startFrame,
                              FrameNumber duration)
        : m_trackIndex(trackIndex), m_startFrame(startFrame), m_duration(duration) {}

    bool execute(Engine& engine) override;
    const char* getTypeName() const override { return "CreateMuncherLayer"; }
    nlohmann::json toJson() const override;
    std::string getDescription() const override;
    static CommandPtr fromJson(const nlohmann::json& j);

private:
    int          m_trackIndex;
    FrameNumber  m_startFrame;
    FrameNumber  m_duration;
};

/**
 * CreateTextLayerCommand — script / UI command for creating a Text
 * generative layer on the timeline.
 *
 * Mirrors CreateMuncherLayerCommand. Targets the first Screen entity found
 * in the registry; retargetable via the Properties panel.
 *
 * Params:
 *   trackIndex — 0-based index into timeline tracks
 *   startFrame — first frame of the layer on the timeline
 *   duration   — length in timeline frames
 */
class CreateTextLayerCommand : public CreateLayersCommand {
public:
    CreateTextLayerCommand(int trackIndex, FrameNumber startFrame,
                           FrameNumber duration)
        : m_trackIndex(trackIndex), m_startFrame(startFrame), m_duration(duration) {}

    bool execute(Engine& engine) override;
    const char* getTypeName() const override { return "CreateTextLayer"; }
    nlohmann::json toJson() const override;
    std::string getDescription() const override;
    static CommandPtr fromJson(const nlohmann::json& j);

private:
    int          m_trackIndex;
    FrameNumber  m_startFrame;
    FrameNumber  m_duration;
};

/**
 * A clip layer without media; it is picked in the Properties window.
 * JSON: { "type": "CreateClipLayer", "trackIndex": 0, "startFrame": 0, "duration": 300 }
 */
class CreateClipLayerCommand : public CreateLayersCommand {
public:
    CreateClipLayerCommand(int trackIndex, FrameNumber startFrame, FrameNumber duration)
        : m_trackIndex(trackIndex), m_startFrame(startFrame), m_duration(duration) {}

    bool execute(Engine& engine) override;
    const char* getTypeName() const override { return "CreateClipLayer"; }
    nlohmann::json toJson() const override;
    std::string getDescription() const override { return "Create clip layer"; }
    static CommandPtr fromJson(const nlohmann::json& j);

private:
    int         m_trackIndex;
    FrameNumber m_startFrame;
    FrameNumber m_duration;
};

/**
 * CreateSolidLayerCommand — script / UI command for creating a Solid
 * generative layer (flat color fill) on the timeline.
 *
 * Mirrors CreateTextLayerCommand. Targets the first Screen entity found
 * in the registry; retargetable via the Properties panel.
 *
 * Params:
 *   trackIndex — 0-based index into timeline tracks
 *   startFrame — first frame of the layer on the timeline
 *   duration   — length in timeline frames
 */
class CreateSolidLayerCommand : public CreateLayersCommand {
public:
    CreateSolidLayerCommand(int trackIndex, FrameNumber startFrame,
                            FrameNumber duration)
        : m_trackIndex(trackIndex), m_startFrame(startFrame), m_duration(duration) {}

    bool execute(Engine& engine) override;
    const char* getTypeName() const override { return "CreateSolidLayer"; }
    nlohmann::json toJson() const override;
    std::string getDescription() const override;
    static CommandPtr fromJson(const nlohmann::json& j);

private:
    int          m_trackIndex;
    FrameNumber  m_startFrame;
    FrameNumber  m_duration;
};

/**
 * AssertScreenSnapshotCommand — integration-test assertion.
 *
 * Calls PlaybackTimeAuthority::buildSceneSnapshot on demand and asserts a
 * named field of the ScreenSnapshot for a screen identified by name.
 *
 * field values:
 *   "positionX" | "positionY" | "positionZ"
 *   "rotationX" | "rotationY" | "rotationZ"
 *   "scaleX"    | "scaleY"    | "scaleZ"
 */
class AssertScreenSnapshotCommand : public Command {
public:
    AssertScreenSnapshotCommand(std::string screenName, std::string field,
                                float expected, float tolerance = 0.01f)
        : m_screenName(std::move(screenName)), m_field(std::move(field)),
          m_expected(expected), m_tolerance(tolerance) {}

    bool execute(Engine& engine) override;
    const char* getTypeName() const override { return "AssertScreenSnapshot"; }
    nlohmann::json toJson() const override;
    std::string getDescription() const override;
    Affinity getAffinity() const override { return Affinity::Editor; }
    static CommandPtr fromJson(const nlohmann::json& j);

private:
    std::string m_screenName;
    std::string m_field;
    float       m_expected;
    float       m_tolerance;
};

/**
 * AssertObjectAnimationOutputCommand — integration-test assertion.
 *
 * Resolves an OA layer entity by track index + layer index (same addressing
 * as AssertClipMediaFrame), reads its ObjectAnimationOutput component, and
 * asserts that the named field is within [expected ± tolerance].
 *
 * field values:
 *   "positionX" | "positionY" | "positionZ"
 *   "rotationX" | "rotationY" | "rotationZ"
 *   "sizeX"     | "sizeY"     | "sizeZ"
 *   "hasPosition" | "hasRotation" | "hasSize"  (assert 1.0 = true, 0.0 = false)
 */
class AssertObjectAnimationOutputCommand : public Command {
public:
    AssertObjectAnimationOutputCommand(int trackIndex, int layerIndex,
                                       std::string field, float expected, float tolerance = 0.01f)
        : m_trackIndex(trackIndex), m_layerIndex(layerIndex),
          m_field(std::move(field)), m_expected(expected), m_tolerance(tolerance) {}

    bool execute(Engine& engine) override;
    const char* getTypeName() const override { return "AssertObjectAnimationOutput"; }
    nlohmann::json toJson() const override;
    std::string getDescription() const override;
    Affinity getAffinity() const override { return Affinity::Editor; }
    static CommandPtr fromJson(const nlohmann::json& j);

private:
    int         m_trackIndex;
    int         m_layerIndex;
    std::string m_field;
    float       m_expected;
    float       m_tolerance;
};

// ============================================================================
// Per-layer effects (issue #54)
// ============================================================================

/**
 * Append a new effect of the given kind onto a layer's effect chain.
 * Creates the EffectChain component on the layer if absent and the new
 * effect entity with empty EffectParameters / EffectAnimatedParameters.
 *
 * JSON format:
 * {
 *     "type": "AddEffect",
 *     "layerEntity": 12345,    // raw entt::entity ID (uint32)
 *     "kindStableId": "core.gaussian_blur"
 * }
 *
 * Entity IDs aren't stable across project loads — use this command for
 * live UI / scripted sessions, not for project persistence.
 */
class AddEffectCommand : public UndoableCommand {
public:
    AddEffectCommand(entt::entity layerEntity, std::string kindStableId)
        : m_layerEntity(layerEntity), m_kindStableId(std::move(kindStableId)) {}

    void setScriptAddress(const EffectScriptAddr& a) { m_scriptAddr = a; }
    // Initial node-editor position (graph context menu drops the node at
    // the cursor). Unset = the graph view's auto-layout.
    void setInitialGraphPos(float x, float y) { m_graphX = x; m_graphY = y; }

    bool execute(Engine& engine) override;
    bool undo(Engine& engine) override;
    bool redo(Engine& engine) override;
    const char* getTypeName() const override { return "AddEffect"; }
    nlohmann::json toJson() const override;
    std::string getDescription() const override;
    static CommandPtr fromJson(const nlohmann::json& j);

private:
    entt::entity m_layerEntity;
    std::string  m_kindStableId;
    std::optional<EffectScriptAddr> m_scriptAddr;
    std::optional<float> m_graphX, m_graphY;

    LayerSnapshot::EffectNode  m_node;         // the created effect
    std::optional<EffectChain> m_chainBefore;  // nullopt: the layer had none
    std::optional<EffectChain> m_chainAfter;
};

/**
 * Remove an effect from its layer's chain and destroy the effect entity.
 * Records enough state to recreate it on undo.
 *
 * JSON format:
 * {
 *     "type": "RemoveEffect",
 *     "layerEntity": 12345,
 *     "effectEntity": 67890
 * }
 */
class RemoveEffectCommand : public UndoableCommand {
public:
    RemoveEffectCommand(entt::entity layerEntity, entt::entity effectEntity)
        : m_layerEntity(layerEntity), m_effectEntity(effectEntity) {}

    void setScriptAddress(const EffectScriptAddr& a) { m_scriptAddr = a; }

    bool execute(Engine& engine) override;
    bool undo(Engine& engine) override;
    const char* getTypeName() const override { return "RemoveEffect"; }
    nlohmann::json toJson() const override;
    std::string getDescription() const override;
    static CommandPtr fromJson(const nlohmann::json& j);

private:
    entt::entity m_layerEntity;
    entt::entity m_effectEntity;
    std::optional<EffectScriptAddr> m_scriptAddr;

    LayerSnapshot::EffectNode  m_node;
    std::optional<EffectChain> m_chainBefore;
};

// ============================================================================
// Generative Layer Property Commands
// ============================================================================

/**
 * SetGenerativeRenderSizeCommand — resize the render target of a Generative
 * layer (Muncher, Text, or any future sub-kind).
 *
 * Affects GenerativeLayer::renderWidth / renderHeight.
 * For Text layers, also sets TextLayerState::dirty so the rasterizer re-bakes.
 *
 * JSON format:
 * { "type": "SetGenerativeRenderSize", "layerEntity": 12345,
 *   "width": 1920, "height": 1080 }
 */
class SetGenerativeRenderSizeCommand : public UndoableCommand {
public:
    SetGenerativeRenderSizeCommand(entt::entity layerEntity,
                                   std::uint32_t width, std::uint32_t height)
        : m_layerEntity(layerEntity), m_width(width), m_height(height) {}

    void setPreviousSize(std::uint32_t w, std::uint32_t h) {
        m_prevWidth = w; m_prevHeight = h;
    }

    void setScriptAddress(const EffectScriptAddr& a) { m_scriptAddr = a; }

    bool execute(Engine& engine) override;
    bool undo(Engine& engine) override;
    const char* getTypeName() const override { return "SetGenerativeRenderSize"; }
    nlohmann::json toJson() const override;
    std::string getDescription() const override;
    static CommandPtr fromJson(const nlohmann::json& j);

private:
    entt::entity  m_layerEntity;
    std::uint32_t m_width;
    std::uint32_t m_height;
    std::optional<std::uint32_t> m_prevWidth;
    std::optional<std::uint32_t> m_prevHeight;
    std::optional<EffectScriptAddr> m_scriptAddr;
};

// ============================================================================
// Text Layer Property Commands
// ============================================================================

/**
 * SetTextContentCommand — update the text string of a Text generative layer.
 *
 * JSON format:
 * { "type": "SetTextContent", "layerEntity": 12345, "text": "Hello World" }
 *
 * Note: entity IDs are session-stable only; don't rely on them across loads.
 */
class SetTextContentCommand : public UndoableCommand {
public:
    SetTextContentCommand(entt::entity layerEntity, std::string text)
        : m_layerEntity(layerEntity), m_text(std::move(text)) {}

    void setPreviousText(std::string prev) { m_previousText = std::move(prev); }

    bool execute(Engine& engine) override;
    bool undo(Engine& engine) override;
    const char* getTypeName() const override { return "SetTextContent"; }
    nlohmann::json toJson() const override;
    std::string getDescription() const override;
    static CommandPtr fromJson(const nlohmann::json& j);

private:
    entt::entity m_layerEntity;
    std::string  m_text;
    std::optional<std::string> m_previousText;
};

/**
 * SetTextFontCommand — update the font family of a Text generative layer.
 *
 * JSON format:
 * { "type": "SetTextFont", "layerEntity": 12345, "fontFamily": "Arial" }
 */
class SetTextFontCommand : public UndoableCommand {
public:
    SetTextFontCommand(entt::entity layerEntity, std::string fontFamily)
        : m_layerEntity(layerEntity), m_fontFamily(std::move(fontFamily)) {}

    void setPreviousFont(std::string prev) { m_previousFont = std::move(prev); }

    bool execute(Engine& engine) override;
    bool undo(Engine& engine) override;
    const char* getTypeName() const override { return "SetTextFont"; }
    nlohmann::json toJson() const override;
    std::string getDescription() const override;
    static CommandPtr fromJson(const nlohmann::json& j);

private:
    entt::entity m_layerEntity;
    std::string  m_fontFamily;
    std::optional<std::string> m_previousFont;
};

/**
 * SetTextFontSizeCommand — update the font size of a Text generative layer.
 *
 * JSON format:
 * { "type": "SetTextFontSize", "layerEntity": 12345, "fontSize": 96.0 }
 */
class SetTextFontSizeCommand : public UndoableCommand {
public:
    SetTextFontSizeCommand(entt::entity layerEntity, float fontSize)
        : m_layerEntity(layerEntity), m_fontSize(fontSize) {}

    void setPreviousFontSize(float prev) { m_previousFontSize = prev; }

    bool execute(Engine& engine) override;
    bool undo(Engine& engine) override;
    const char* getTypeName() const override { return "SetTextFontSize"; }
    nlohmann::json toJson() const override;
    std::string getDescription() const override;
    static CommandPtr fromJson(const nlohmann::json& j);

private:
    entt::entity m_layerEntity;
    float        m_fontSize;
    std::optional<float> m_previousFontSize;
};

/**
 * SetTextColorCommand — update the RGBA color of a Text generative layer.
 *
 * JSON format:
 * { "type": "SetTextColor", "layerEntity": 12345,
 *   "r": 1.0, "g": 1.0, "b": 1.0, "a": 1.0 }
 */
class SetTextColorCommand : public UndoableCommand {
public:
    SetTextColorCommand(entt::entity layerEntity, float r, float g, float b, float a)
        : m_layerEntity(layerEntity), m_r(r), m_g(g), m_b(b), m_a(a) {}

    void setPreviousColor(float r, float g, float b, float a) {
        m_prevR = r; m_prevG = g; m_prevB = b; m_prevA = a;
    }

    bool execute(Engine& engine) override;
    bool undo(Engine& engine) override;
    const char* getTypeName() const override { return "SetTextColor"; }
    nlohmann::json toJson() const override;
    std::string getDescription() const override;
    static CommandPtr fromJson(const nlohmann::json& j);

private:
    entt::entity m_layerEntity;
    float m_r, m_g, m_b, m_a;
    std::optional<float> m_prevR, m_prevG, m_prevB, m_prevA;
};

/**
 * SetSolidColorCommand — update the fill color of a Solid generative layer.
 *
 * JSON format (scripts may pass {trackIndex, clipIndex} instead of the
 * raw layerEntity ID):
 * { "type": "SetSolidColor", "layerEntity": 12345,
 *   "r": 1.0, "g": 0.5, "b": 0.0, "a": 1.0 }
 */
class SetSolidColorCommand : public UndoableCommand {
public:
    SetSolidColorCommand(entt::entity layerEntity, float r, float g, float b, float a)
        : m_layerEntity(layerEntity), m_r(r), m_g(g), m_b(b), m_a(a) {}

    void setPreviousColor(float r, float g, float b, float a) {
        m_prevR = r; m_prevG = g; m_prevB = b; m_prevA = a;
    }
    void setScriptAddress(int trackIndex, int clipIndex) {
        m_addrTrack = trackIndex; m_addrClip = clipIndex;
    }

    bool execute(Engine& engine) override;
    bool undo(Engine& engine) override;
    const char* getTypeName() const override { return "SetSolidColor"; }
    nlohmann::json toJson() const override;
    std::string getDescription() const override;
    static CommandPtr fromJson(const nlohmann::json& j);

private:
    entt::entity m_layerEntity;
    float m_r, m_g, m_b, m_a;
    std::optional<int> m_addrTrack;
    int                m_addrClip{0};
    std::optional<float> m_prevR, m_prevG, m_prevB, m_prevA;
};

/**
 * SetTextAlignmentCommand — update the text alignment of a Text generative layer.
 *
 * JSON format:
 * { "type": "SetTextAlignment", "layerEntity": 12345, "alignment": 1 }
 * (0=Left, 1=Center, 2=Right)
 */
class SetTextAlignmentCommand : public UndoableCommand {
public:
    SetTextAlignmentCommand(entt::entity layerEntity, uint8_t alignment)
        : m_layerEntity(layerEntity), m_alignment(alignment) {}

    void setPreviousAlignment(uint8_t prev) { m_previousAlignment = prev; }

    bool execute(Engine& engine) override;
    bool undo(Engine& engine) override;
    const char* getTypeName() const override { return "SetTextAlignment"; }
    nlohmann::json toJson() const override;
    std::string getDescription() const override;
    static CommandPtr fromJson(const nlohmann::json& j);

private:
    entt::entity m_layerEntity;
    uint8_t      m_alignment;
    std::optional<uint8_t> m_previousAlignment;
};

/**
 * SetTextBoldCommand — toggle bold on a Text generative layer.
 *
 * JSON format:
 * { "type": "SetTextBold", "layerEntity": 12345, "bold": true }
 */
class SetTextBoldCommand : public UndoableCommand {
public:
    SetTextBoldCommand(entt::entity layerEntity, bool bold)
        : m_layerEntity(layerEntity), m_bold(bold) {}

    void setPreviousBold(bool prev) { m_previousBold = prev; }

    bool execute(Engine& engine) override;
    bool undo(Engine& engine) override;
    const char* getTypeName() const override { return "SetTextBold"; }
    nlohmann::json toJson() const override;
    std::string getDescription() const override;
    static CommandPtr fromJson(const nlohmann::json& j);

private:
    entt::entity m_layerEntity;
    bool         m_bold;
    std::optional<bool> m_previousBold;
};

/**
 * SetTextItalicCommand — toggle italic on a Text generative layer.
 *
 * JSON format:
 * { "type": "SetTextItalic", "layerEntity": 12345, "italic": true }
 */
class SetTextItalicCommand : public UndoableCommand {
public:
    SetTextItalicCommand(entt::entity layerEntity, bool italic)
        : m_layerEntity(layerEntity), m_italic(italic) {}

    void setPreviousItalic(bool prev) { m_previousItalic = prev; }

    bool execute(Engine& engine) override;
    bool undo(Engine& engine) override;
    const char* getTypeName() const override { return "SetTextItalic"; }
    nlohmann::json toJson() const override;
    std::string getDescription() const override;
    static CommandPtr fromJson(const nlohmann::json& j);

private:
    entt::entity m_layerEntity;
    bool         m_italic;
    std::optional<bool> m_previousItalic;
};

/**
 * Toggle a layer's uniform-scale lock (ScaleLock component).
 *
 * JSON format:
 * { "type": "SetScaleLock", "layerEntity": 12345, "uniform": true }
 */
class SetScaleLockCommand : public UndoableCommand {
public:
    SetScaleLockCommand(entt::entity layerEntity, bool uniform)
        : m_layerEntity(layerEntity), m_uniform(uniform) {}

    bool execute(Engine& engine) override;
    bool undo(Engine& engine) override;
    const char* getTypeName() const override { return "SetScaleLock"; }
    nlohmann::json toJson() const override;
    std::string getDescription() const override;
    static CommandPtr fromJson(const nlohmann::json& j);

private:
    entt::entity m_layerEntity;
    bool         m_uniform;
    std::optional<bool> m_previousUniform;
};

/**
 * Toggle an effect's enabled flag.
 *
 * JSON format:
 * { "type": "SetEffectEnabled", "effectEntity": 67890, "enabled": true }
 */
class SetEffectEnabledCommand : public UndoableCommand {
public:
    SetEffectEnabledCommand(entt::entity effectEntity, bool enabled)
        : m_effectEntity(effectEntity), m_enabled(enabled) {}

    void setPreviousEnabled(bool v) { m_previousEnabled = v; }
    void setScriptAddress(const EffectScriptAddr& a) { m_scriptAddr = a; }

    bool execute(Engine& engine) override;
    bool undo(Engine& engine) override;
    const char* getTypeName() const override { return "SetEffectEnabled"; }
    nlohmann::json toJson() const override;
    std::string getDescription() const override;
    static CommandPtr fromJson(const nlohmann::json& j);

private:
    entt::entity m_effectEntity;
    bool         m_enabled;
    std::optional<EffectScriptAddr> m_scriptAddr;
    std::optional<bool> m_previousEnabled;
};

/**
 * Update a Float parameter on an effect, identified by parameter name.
 * Slot index is resolved at execute time via EffectKindRegistry so the
 * command stays wire-stable across schema reordering.
 *
 * Only Float params are supported in v1; non-Float types arrive when
 * the UI grows color pickers / vec2 inputs in Phase 3+.
 *
 * JSON format:
 * { "type": "SetEffectFloatParam", "effectEntity": 67890,
 *   "paramName": "radius", "value": 4.5 }
 */
class SetEffectFloatParamCommand : public UndoableCommand {
public:
    SetEffectFloatParamCommand(entt::entity effectEntity,
                                std::string paramName,
                                float value)
        : m_effectEntity(effectEntity),
          m_paramName(std::move(paramName)),
          m_value(value) {}

    void setPreviousValue(float prev) { m_previousValue = prev; }
    void setScriptAddress(const EffectScriptAddr& a) { m_scriptAddr = a; }

    bool execute(Engine& engine) override;
    bool undo(Engine& engine) override;
    const char* getTypeName() const override { return "SetEffectFloatParam"; }
    nlohmann::json toJson() const override;
    std::string getDescription() const override;
    static CommandPtr fromJson(const nlohmann::json& j);

private:
    entt::entity m_effectEntity;
    std::string  m_paramName;
    float        m_value;
    std::optional<EffectScriptAddr> m_scriptAddr;
    std::optional<float> m_previousValue;
};

/**
 * Set any parameter on an effect, identified by parameter name — the
 * type-generic sibling of SetEffectFloatParamCommand. Carries a full
 * ParamValue; execute validates the value's type against the kind's
 * ParamSchema slot and fails (with a log) on mismatch. Slot index is
 * resolved at execute time via EffectKindRegistry so the command stays
 * wire-stable across schema reordering.
 *
 * JSON format (value payload shape per EffectParamJson.hpp):
 * { "type": "SetEffectParam", "effectEntity": 67890,
 *   "paramName": "tint", "value": {"type": "color", "value": [1,0,0,1]} }
 * or script-addressed:
 * { "type": "SetEffectParam", "trackIndex": 0, "clipIndex": 0,
 *   "effectIndex": 0, "paramName": "mode",
 *   "value": {"type": "enum", "value": 2} }
 */
class SetEffectParamCommand : public UndoableCommand {
public:
    SetEffectParamCommand(entt::entity effectEntity,
                          std::string paramName,
                          ParamValue value)
        : m_effectEntity(effectEntity),
          m_paramName(std::move(paramName)),
          m_value(value) {}

    void setPreviousValue(const ParamValue& prev) { m_previousValue = prev; }
    void setScriptAddress(const EffectScriptAddr& a) { m_scriptAddr = a; }

    bool execute(Engine& engine) override;
    bool undo(Engine& engine) override;
    const char* getTypeName() const override { return "SetEffectParam"; }
    nlohmann::json toJson() const override;
    std::string getDescription() const override;
    static CommandPtr fromJson(const nlohmann::json& j);

private:
    entt::entity m_effectEntity;
    std::string  m_paramName;
    ParamValue   m_value;
    std::optional<EffectScriptAddr> m_scriptAddr;
    std::optional<ParamValue> m_previousValue;
};

/**
 * Move an effect within the chain's declaration order (the stack view's
 * Up/Down buttons). Only meaningful while the chain is an implicit
 * linear stack — the UI disables reordering once explicit connections
 * exist (evaluation order is then the graph's, not the list's).
 *
 * JSON format:
 * { "type": "ReorderEffect", "trackIndex": 0, "clipIndex": 0,
 *   "fromIndex": 2, "toIndex": 1 }
 */
class ReorderEffectCommand : public UndoableCommand {
public:
    ReorderEffectCommand(entt::entity layerEntity, int fromIndex, int toIndex)
        : m_layerEntity(layerEntity), m_fromIndex(fromIndex), m_toIndex(toIndex) {}

    void setScriptAddress(int trackIndex, int clipIndex) {
        m_addrTrack = trackIndex; m_addrClip = clipIndex;
    }

    bool execute(Engine& engine) override;
    bool undo(Engine& engine) override;
    const char* getTypeName() const override { return "ReorderEffect"; }
    nlohmann::json toJson() const override;
    std::string getDescription() const override;
    static CommandPtr fromJson(const nlohmann::json& j);

private:
    entt::entity m_layerEntity;
    int m_fromIndex;
    int m_toIndex;
    std::optional<int> m_addrTrack;
    int m_addrClip{0};
    bool m_executed{false};
};

/**
 * Connect two effect nodes in a layer's effect graph (src's output feeds
 * dst's input socket). srcEffectIndex / dstEffectIndex of -1 mean the
 * layer-source / final-output sentinel respectively. The first graph
 * gesture on a never-edited chain materializes the implicit linear stack
 * into explicit connections first, so editing starts from the topology
 * the user was seeing. Connecting into an occupied (dst, dstSocket)
 * replaces the incumbent link. Fails (no mutation) if the
 * edge would create a cycle.
 *
 * Undo restores the whole pre-edit {connections, outputNode} snapshot —
 * one undo step per gesture even when the gesture implied multiple edits
 * (materialization + replacement).
 *
 * JSON format:
 * { "type": "ConnectEffect", "trackIndex": 0, "clipIndex": 0,
 *   "srcEffectIndex": 0, "dstEffectIndex": 2, "srcSocket": 0, "dstSocket": 1 }
 * (live-session alternative: "layerEntity" + "srcEffectEntity"/"dstEffectEntity")
 */
class ConnectEffectCommand : public UndoableCommand {
public:
    ConnectEffectCommand(entt::entity layerEntity,
                         entt::entity srcNode, entt::entity dstNode,
                         std::uint8_t srcSocket, std::uint8_t dstSocket)
        : m_layerEntity(layerEntity), m_srcNode(srcNode), m_dstNode(dstNode),
          m_srcSocket(srcSocket), m_dstSocket(dstSocket) {}

    // Script addressing: node indices into the chain (-1 = sentinel).
    void setScriptAddress(int trackIndex, int clipIndex,
                          int srcEffectIndex, int dstEffectIndex) {
        m_addrTrack = trackIndex; m_addrClip = clipIndex;
        m_addrSrc = srcEffectIndex; m_addrDst = dstEffectIndex;
    }

    bool execute(Engine& engine) override;
    bool undo(Engine& engine) override;
    const char* getTypeName() const override { return "ConnectEffect"; }
    nlohmann::json toJson() const override;
    std::string getDescription() const override;
    static CommandPtr fromJson(const nlohmann::json& j);

private:
    entt::entity m_layerEntity;
    entt::entity m_srcNode;
    entt::entity m_dstNode;
    std::uint8_t m_srcSocket;
    std::uint8_t m_dstSocket;
    std::optional<int> m_addrTrack;
    int m_addrClip{0}, m_addrSrc{-1}, m_addrDst{-1};

    bool m_hasSnapshot{false};
    std::vector<EffectConnection> m_prevConnections;
    entt::entity                  m_prevOutputNode{entt::null};
};

/**
 * Remove the connection feeding dst's input socket (and, when dst is the
 * -1 sentinel, the link into the final output). Same whole-topology
 * snapshot undo as ConnectEffectCommand.
 *
 * JSON format:
 * { "type": "DisconnectEffect", "trackIndex": 0, "clipIndex": 0,
 *   "dstEffectIndex": 2, "dstSocket": 1 }
 */
class DisconnectEffectCommand : public UndoableCommand {
public:
    DisconnectEffectCommand(entt::entity layerEntity,
                            entt::entity dstNode, std::uint8_t dstSocket)
        : m_layerEntity(layerEntity), m_dstNode(dstNode), m_dstSocket(dstSocket) {}

    void setScriptAddress(int trackIndex, int clipIndex, int dstEffectIndex) {
        m_addrTrack = trackIndex; m_addrClip = clipIndex; m_addrDst = dstEffectIndex;
    }

    bool execute(Engine& engine) override;
    bool undo(Engine& engine) override;
    const char* getTypeName() const override { return "DisconnectEffect"; }
    nlohmann::json toJson() const override;
    std::string getDescription() const override;
    static CommandPtr fromJson(const nlohmann::json& j);

private:
    entt::entity m_layerEntity;
    entt::entity m_dstNode;
    std::uint8_t m_dstSocket;
    std::optional<int> m_addrTrack;
    int m_addrClip{0}, m_addrDst{-1};

    bool m_hasSnapshot{false};
    std::vector<EffectConnection> m_prevConnections;
    entt::entity                  m_prevOutputNode{entt::null};
};

/**
 * Replace a layer's whole effect-graph topology in one undoable step.
 * Empty connections + null output = reset to the implicit linear stack.
 * Also the "Set as output" backing command (pass the current connections
 * with a new outputNode). Bulk escape hatch for scripts / future
 * copy-paste.
 *
 * JSON format (indices into the chain, -1 = sentinel/null):
 * { "type": "SetEffectGraphTopology", "trackIndex": 0, "clipIndex": 0,
 *   "connections": [{"src": -1, "dst": 0, "srcSocket": 0, "dstSocket": 0}],
 *   "outputNode": 0 }
 */
class SetEffectGraphTopologyCommand : public UndoableCommand {
public:
    SetEffectGraphTopologyCommand(entt::entity layerEntity,
                                  std::vector<EffectConnection> connections,
                                  entt::entity outputNode)
        : m_layerEntity(layerEntity),
          m_connections(std::move(connections)),
          m_outputNode(outputNode) {}

    // Script form: connections as node indices, resolved at execute.
    struct IndexedConnection {
        int src{-1};
        int dst{-1};
        std::uint8_t srcSocket{0};
        std::uint8_t dstSocket{0};
    };
    void setScriptAddress(int trackIndex, int clipIndex,
                          std::vector<IndexedConnection> conns, int outputIndex) {
        m_addrTrack = trackIndex; m_addrClip = clipIndex;
        m_indexedConnections = std::move(conns); m_addrOutput = outputIndex;
    }

    bool execute(Engine& engine) override;
    bool undo(Engine& engine) override;
    const char* getTypeName() const override { return "SetEffectGraphTopology"; }
    nlohmann::json toJson() const override;
    std::string getDescription() const override;
    static CommandPtr fromJson(const nlohmann::json& j);

private:
    entt::entity m_layerEntity;
    std::vector<EffectConnection> m_connections;
    entt::entity m_outputNode;
    std::optional<int> m_addrTrack;
    int m_addrClip{0}, m_addrOutput{-1};
    std::vector<IndexedConnection> m_indexedConnections;

    bool m_hasSnapshot{false};
    std::vector<EffectConnection> m_prevConnections;
    entt::entity                  m_prevOutputNode{entt::null};
};

/**
 * Test assertion: an effect parameter's keyframe track has exactly
 * `count` keyframes (0 = no track). Mirrors AssertKeyframeCount for the
 * hash-keyed EffectAnimatedParameters store.
 *
 * JSON format:
 * { "type": "AssertEffectKeyframeCount", "trackIndex": 0, "clipIndex": 0,
 *   "effectIndex": 0, "paramName": "radius", "count": 2 }
 */
class AssertEffectKeyframeCountCommand : public Command {
public:
    AssertEffectKeyframeCountCommand(int trackIndex, int clipIndex,
                                     int effectIndex, std::string paramName,
                                     std::size_t count)
        : m_trackIndex(trackIndex), m_clipIndex(clipIndex),
          m_effectIndex(effectIndex), m_paramName(std::move(paramName)),
          m_count(count) {}

    bool execute(Engine& engine) override;
    const char* getTypeName() const override { return "AssertEffectKeyframeCount"; }
    nlohmann::json toJson() const override;
    std::string getDescription() const override;
    static CommandPtr fromJson(const nlohmann::json& j);

private:
    int         m_trackIndex;
    int         m_clipIndex;
    int         m_effectIndex;
    std::string m_paramName;
    std::size_t m_count;
};

// ============================================================================
// Script Utility Commands
// ============================================================================

/**
 * UndoCommand — pops and undoes the top entry on the CommandDispatcher undo
 * stack. Fails (returns false) if the stack is empty.
 *
 * JSON format:
 * { "type": "Undo" }
 */
class UndoCommand : public Command {
public:
    bool execute(Engine& engine) override;
    const char* getTypeName() const override { return "Undo"; }
    nlohmann::json toJson() const override { return {{"type", "Undo"}}; }
    std::string getDescription() const override { return "Undo last command"; }
    Affinity getAffinity() const override { return Affinity::Editor; }
    static CommandPtr fromJson(const nlohmann::json& j);
};

/**
 * Assert where a layer sits.
 * JSON: { "type": "AssertLayerPlacement", "trackIndex": 0, "layerIndex": 0,
 *         "startFrame": 0, "duration": 100 }
 */
class AssertLayerPlacementCommand : public Command {
public:
    AssertLayerPlacementCommand(int trackIndex, int layerIndex,
                                FrameNumber startFrame, FrameNumber duration)
        : m_trackIndex(trackIndex), m_layerIndex(layerIndex),
          m_startFrame(startFrame), m_duration(duration) {}
    bool execute(Engine& engine) override;
    const char* getTypeName() const override { return "AssertLayerPlacement"; }
    nlohmann::json toJson() const override;
    Affinity getAffinity() const override { return Affinity::Editor; }
    static CommandPtr fromJson(const nlohmann::json& j);

private:
    int         m_trackIndex;
    int         m_layerIndex;
    FrameNumber m_startFrame;
    FrameNumber m_duration;
};

/** Script counterpart of Ctrl+Shift+Z. JSON: { "type": "Redo" } */
class RedoCommand : public Command {
public:
    bool execute(Engine& engine) override;
    const char* getTypeName() const override { return "Redo"; }
    nlohmann::json toJson() const override { return {{"type", "Redo"}}; }
    std::string getDescription() const override { return "Redo last undone command"; }
    Affinity getAffinity() const override { return Affinity::Editor; }
    static CommandPtr fromJson(const nlohmann::json& j);
};

/**
 * SetTextLayerPropertiesCommand — set multiple text properties on a Text
 * generative layer identified by trackIndex + layerIndex (instead of entity
 * ID). Intended for integration scripts where entity IDs aren't known ahead
 * of time.
 *
 * All property fields are optional; omitted fields are left unchanged.
 *
 * JSON format:
 * {
 *   "type": "SetTextLayerProperties",
 *   "trackIndex": 0,
 *   "layerIndex": 0,
 *   "text": "Hello",
 *   "fontFamily": "Arial",
 *   "fontSize": 72.0,
 *   "colorR": 1.0, "colorG": 0.5, "colorB": 0.0, "colorA": 1.0,
 *   "alignment": "Center",
 *   "bold": true,
 *   "italic": false
 * }
 */
class SetTextLayerPropertiesCommand : public Command {
public:
    SetTextLayerPropertiesCommand(int trackIndex, int layerIndex,
                                  const nlohmann::json& props)
        : m_trackIndex(trackIndex), m_layerIndex(layerIndex), m_props(props) {}

    bool execute(Engine& engine) override;
    const char* getTypeName() const override { return "SetTextLayerProperties"; }
    nlohmann::json toJson() const override;
    std::string getDescription() const override;
    Affinity getAffinity() const override { return Affinity::Editor; }
    static CommandPtr fromJson(const nlohmann::json& j);

private:
    int            m_trackIndex;
    int            m_layerIndex;
    nlohmann::json m_props;
};

/**
 * AssertTextLayerStateCommand — assert a named field on the TextLayerState
 * component of the layer at track[trackIndex].layers[layerIndex].
 *
 * String fields: text, fontFamily, alignment ("Left"|"Center"|"Right")
 * Float fields:  fontSize, colorR, colorG, colorB, colorA
 * Bool fields:   bold, italic (compare as float 1.0/0.0)
 *
 * JSON format:
 * { "type": "AssertTextLayerState", "trackIndex": 0, "layerIndex": 0,
 *   "field": "text", "expected": "Hello" }
 * { "type": "AssertTextLayerState", "trackIndex": 0, "layerIndex": 0,
 *   "field": "fontSize", "expectedFloat": 72.0 }
 */
class AssertTextLayerStateCommand : public Command {
public:
    // String assertion ctor
    AssertTextLayerStateCommand(int trackIndex, int layerIndex,
                                std::string field, std::string expected)
        : m_trackIndex(trackIndex), m_layerIndex(layerIndex)
        , m_field(std::move(field)), m_expectedStr(std::move(expected))
        , m_isFloat(false), m_expectedFloat(0.f), m_tolerance(0.f) {}

    // Float assertion ctor
    AssertTextLayerStateCommand(int trackIndex, int layerIndex,
                                std::string field, float expected, float tolerance)
        : m_trackIndex(trackIndex), m_layerIndex(layerIndex)
        , m_field(std::move(field)), m_isFloat(true)
        , m_expectedFloat(expected), m_tolerance(tolerance) {}

    bool execute(Engine& engine) override;
    const char* getTypeName() const override { return "AssertTextLayerState"; }
    nlohmann::json toJson() const override;
    std::string getDescription() const override;
    static CommandPtr fromJson(const nlohmann::json& j);

private:
    int         m_trackIndex;
    int         m_layerIndex;
    std::string m_field;
    std::string m_expectedStr;
    bool        m_isFloat;
    float       m_expectedFloat;
    float       m_tolerance;
};

// ============================================================================
// Output / Display Assignment Commands (B2 — multi-display stress test)
// ============================================================================

/**
 * EnumerateDisplaysCommand — diagnostic, non-undoable.
 *
 * Logs available physical displays from OutputManager::getAvailableDisplays()
 * to stdout as a single JSON object so a script or human can parse it.
 *
 * Output format:
 *   [EnumerateDisplays] {"count":2,"displays":[{"index":0,"name":"DELL U2718Q",
 *     "device":"\\\\.\\DISPLAY1","width":3840,"height":2160,"refreshRate":60,
 *     "primary":true}, ...]}
 *
 * JSON format:
 * { "type": "EnumerateDisplays" }
 */
class EnumerateDisplaysCommand : public Command {
public:
    bool execute(Engine& engine) override;
    const char* getTypeName() const override { return "EnumerateDisplays"; }
    nlohmann::json toJson() const override { return {{"type", "EnumerateDisplays"}}; }
    std::string getDescription() const override { return "Enumerate physical displays"; }
    Affinity getAffinity() const override { return Affinity::Editor; }
    static CommandPtr fromJson(const nlohmann::json& j);
};

/**
 * AssignScreenToDisplayCommand — undoable.
 *
 * Finds the Screen entity named `screenName`, then creates or reuses an
 * OutputDisplay entity targeting that screen, and calls
 * OutputManager::assignDisplay(outputEntity, displayIndex).
 *
 * If displayIndex >= available display count, logs a warning and returns
 * true (script keeps running — different machines have different counts).
 *
 * Undo reverses the assignment: restores prior enabled/sourceScreen/
 * physicalDisplayIndex state, or destroys the OutputDisplay entity if it
 * was created by execute().
 *
 * JSON format:
 * { "type": "AssignScreenToDisplay", "screenName": "Wall_R0C0", "displayIndex": 0 }
 */
class AssignScreenToDisplayCommand : public UndoableCommand {
public:
    AssignScreenToDisplayCommand(std::string screenName, int32_t displayIndex)
        : m_screenName(std::move(screenName)), m_displayIndex(displayIndex) {}

    bool execute(Engine& engine) override;
    bool undo(Engine& engine) override;
    const char* getTypeName() const override { return "AssignScreenToDisplay"; }
    nlohmann::json toJson() const override;
    std::string getDescription() const override;
    static CommandPtr fromJson(const nlohmann::json& j);

private:
    std::string  m_screenName;
    int32_t      m_displayIndex;

    // Undo state — captured on first execute.
    bool         m_executed{false};
    bool         m_createdOutput{false};          // true → undo destroys the entity
    entt::entity m_outputEntity{entt::null};      // entity that was created/found
    bool         m_prevEnabled{false};
    entt::entity m_prevSourceScreen{entt::null};
    int32_t      m_prevPhysicalDisplayIndex{-1};
};

/**
 * SetOutputEnabledCommand — undoable.
 *
 * Finds the OutputDisplay entity named `outputName` and sets its `enabled`
 * flag via the Engine::publishSetOutputEnabled bus path so the show thread
 * handles swap-chain lifecycle safely (per ADR-0014).
 *
 * Undo restores the previous enabled value via the same bus path.
 *
 * JSON format:
 * { "type": "SetOutputEnabled", "outputName": "Output_Wall_R0C0", "enabled": true }
 */
class SetOutputEnabledCommand : public UndoableCommand {
public:
    SetOutputEnabledCommand(std::string outputName, bool enabled)
        : m_outputName(std::move(outputName)), m_enabled(enabled) {}

    bool execute(Engine& engine) override;
    bool undo(Engine& engine) override;
    const char* getTypeName() const override { return "SetOutputEnabled"; }
    nlohmann::json toJson() const override;
    std::string getDescription() const override;
    static CommandPtr fromJson(const nlohmann::json& j);

private:
    std::string          m_outputName;
    bool                 m_enabled;
    std::optional<bool>  m_previousEnabled;
    entt::entity         m_outputEntity{entt::null};
};

/**
 * AssertTrackLayerCountCommand — fail the script if track[trackIndex] does
 * not contain exactly `count` layers.
 *
 * JSON format:
 * { "type": "AssertTrackLayerCount", "trackIndex": 0, "count": 2 }
 */
class AssertTrackLayerCountCommand : public Command {
public:
    AssertTrackLayerCountCommand(int trackIndex, size_t count)
        : m_trackIndex(trackIndex), m_count(count) {}

    bool execute(Engine& engine) override;
    const char* getTypeName() const override { return "AssertTrackLayerCount"; }
    nlohmann::json toJson() const override;
    std::string getDescription() const override;
    static CommandPtr fromJson(const nlohmann::json& j);

private:
    int    m_trackIndex;
    size_t m_count;
};

/**
 * Assert what the Properties window edits on a layer. Give the fields to check.
 * JSON: { "type": "AssertLayerProperties", "trackIndex": 0, "layerIndex": 0,
 *         "positionX": 0.5, "positionY": 0, "rotation": 0, "scaleX": 1, "scaleY": 1,
 *         "opacity": 1, "name": "Solid", "routing": "Main Screen" }  ("" = all screens)
 */
class AssertLayerPropertiesCommand : public Command {
public:
    explicit AssertLayerPropertiesCommand(nlohmann::json expected);
    ~AssertLayerPropertiesCommand() override;
    bool execute(Engine& engine) override;
    const char* getTypeName() const override { return "AssertLayerProperties"; }
    nlohmann::json toJson() const override;
    static CommandPtr fromJson(const nlohmann::json& j);
private:
    std::unique_ptr<nlohmann::json> m_expected;
};

/**
 * Assert the number of keyframes on a layer's animated-property track.
 * Works for any timeline layer kind (Clip / Generative / OA). Counts 0 when
 * the layer has no AnimatedProperties component or no track for the property.
 *
 * JSON format:
 * {
 *     "type": "AssertKeyframeCount",
 *     "trackIndex": 0,
 *     "clipIndex": 0,
 *     "property": "Opacity",
 *     "count": 2
 * }
 */
class AssertKeyframeCountCommand : public Command {
public:
    AssertKeyframeCountCommand(int trackIndex, int clipIndex,
                               const std::string& property, size_t count)
        : m_trackIndex(trackIndex), m_clipIndex(clipIndex),
          m_property(property), m_count(count) {}

    bool execute(Engine& engine) override;
    const char* getTypeName() const override { return "AssertKeyframeCount"; }
    nlohmann::json toJson() const override;
    std::string getDescription() const override;
    static CommandPtr fromJson(const nlohmann::json& j);

private:
    int         m_trackIndex;
    int         m_clipIndex;
    std::string m_property;
    size_t      m_count;
};

/**
 * SetAudioSourceGainCommand — set per-clip gain on AudioSource.
 *
 * JSON format:
 * { "type": "SetAudioSourceGain", "clipEntity": 12345, "gain": 0.8 }
 */
class SetAudioSourceGainCommand : public UndoableCommand {
public:
    SetAudioSourceGainCommand(entt::entity clipEntity, float gain)
        : m_clipEntity(clipEntity), m_gain(gain) {}

    void setPreviousGain(float prev) { m_previousGain = prev; }

    bool execute(Engine& engine) override;
    bool undo(Engine& engine) override;
    const char* getTypeName() const override { return "SetAudioSourceGain"; }
    nlohmann::json toJson() const override;
    std::string getDescription() const override;
    static CommandPtr fromJson(const nlohmann::json& j);

private:
    entt::entity         m_clipEntity;
    float                m_gain;
    std::optional<float> m_previousGain;
};

/**
 * SetAudioSourceMuteCommand — set per-clip mute on AudioSource.
 *
 * JSON format:
 * { "type": "SetAudioSourceMute", "clipEntity": 12345, "mute": true }
 */
class SetAudioSourceMuteCommand : public UndoableCommand {
public:
    SetAudioSourceMuteCommand(entt::entity clipEntity, bool mute)
        : m_clipEntity(clipEntity), m_mute(mute) {}

    void setPreviousMute(bool prev) { m_previousMute = prev; }

    bool execute(Engine& engine) override;
    bool undo(Engine& engine) override;
    const char* getTypeName() const override { return "SetAudioSourceMute"; }
    nlohmann::json toJson() const override;
    std::string getDescription() const override;
    static CommandPtr fromJson(const nlohmann::json& j);

private:
    entt::entity        m_clipEntity;
    bool                m_mute;
    std::optional<bool> m_previousMute;
};

/**
 * SetAudioSourceSoloCommand — set per-clip solo on AudioSource.
 *
 * JSON format:
 * { "type": "SetAudioSourceSolo", "clipEntity": 12345, "solo": true }
 */
class SetAudioSourceSoloCommand : public UndoableCommand {
public:
    SetAudioSourceSoloCommand(entt::entity clipEntity, bool solo)
        : m_clipEntity(clipEntity), m_solo(solo) {}

    void setPreviousSolo(bool prev) { m_previousSolo = prev; }

    bool execute(Engine& engine) override;
    bool undo(Engine& engine) override;
    const char* getTypeName() const override { return "SetAudioSourceSolo"; }
    nlohmann::json toJson() const override;
    std::string getDescription() const override;
    static CommandPtr fromJson(const nlohmann::json& j);

private:
    entt::entity        m_clipEntity;
    bool                m_solo;
    std::optional<bool> m_previousSolo;
};

/**
 * SetMasterGainCommand — set project master gain on AudioEngine.
 *
 * JSON format:
 * { "type": "SetMasterGain", "gain": 1.0 }
 */
class SetMasterGainCommand : public UndoableCommand {
public:
    explicit SetMasterGainCommand(float gain) : m_gain(gain) {}

    void setPreviousGain(float prev) { m_previousGain = prev; }

    bool execute(Engine& engine) override;
    bool undo(Engine& engine) override;
    const char* getTypeName() const override { return "SetMasterGain"; }
    nlohmann::json toJson() const override;
    std::string getDescription() const override;
    static CommandPtr fromJson(const nlohmann::json& j);

private:
    float                m_gain;
    std::optional<float> m_previousGain;
};

/**
 * SetMasterMuteCommand — set project master mute on AudioEngine.
 *
 * JSON format:
 * { "type": "SetMasterMute", "mute": false }
 */
class SetMasterMuteCommand : public UndoableCommand {
public:
    explicit SetMasterMuteCommand(bool mute) : m_mute(mute) {}

    void setPreviousMute(bool prev) { m_previousMute = prev; }

    bool execute(Engine& engine) override;
    bool undo(Engine& engine) override;
    const char* getTypeName() const override { return "SetMasterMute"; }
    nlohmann::json toJson() const override;
    std::string getDescription() const override;
    static CommandPtr fromJson(const nlohmann::json& j);

private:
    bool                m_mute;
    std::optional<bool> m_previousMute;
};

// ============================================================================
// Audio capture assertions (integration tests — LoopbackDevice only)
// ============================================================================

/**
 * Clear the LoopbackDevice's accumulated capture buffer. Use in integration
 * scripts to isolate a specific playback phase — e.g. clear after the
 * forward span of a PingPong clip so the subsequent AssertAudioCaptureRms
 * only sees reverse-phase audio.
 *
 * No-op (returns true) when no LoopbackDevice is present, so scripts that
 * run in non-headless mode don't hard-fail.
 *
 * JSON: {"type":"ClearAudioCapture"}
 */
class ClearAudioCaptureCommand : public Command {
public:
    bool execute(Engine& engine) override;
    const char* getTypeName() const override { return "ClearAudioCapture"; }
    nlohmann::json toJson() const override { return {{"type", "ClearAudioCapture"}}; }
    std::string getDescription() const override { return "Clear LoopbackDevice capture buffer"; }
    // Editor affinity: must respect WaitSeconds ordering relative to preceding
    // and following asserts. Either would let the show thread drain this before
    // the editor's wait deadline expires, producing 0 samples at the assert.
    Affinity getAffinity() const override { return Affinity::Editor; }
    static CommandPtr fromJson(const nlohmann::json& j);
};

/**
 * The LoopbackDevice goes away or comes back, like an unplugged interface.
 * JSON: {"type":"SetAudioDevicePresent","present":false}
 */
class SetAudioDevicePresentCommand : public Command {
public:
    explicit SetAudioDevicePresentCommand(bool present) : m_present(present) {}
    bool execute(Engine& engine) override;
    const char* getTypeName() const override { return "SetAudioDevicePresent"; }
    nlohmann::json toJson() const override {
        return {{"type", "SetAudioDevicePresent"}, {"present", m_present}};
    }
    Affinity getAffinity() const override { return Affinity::Editor; }
    static CommandPtr fromJson(const nlohmann::json& j);
private:
    bool m_present;
};

/**
 * Assert that the LoopbackDevice capture buffer's RMS is above `minRms`.
 * Fails (returns false = script abort) when:
 *   - AudioEngine is null or not running a LoopbackDevice;
 *   - RMS of capturedCopy() is <= minRms.
 *
 * Use after WaitSeconds so the device has had real time to accumulate frames.
 *
 * JSON: {"type":"AssertAudioCaptureRms","minRms":0.01}
 * Silence: {"type":"AssertAudioCaptureRms","minRms":-1,"maxRms":0.0001}
 */
class AssertAudioCaptureRmsCommand : public Command {
public:
    explicit AssertAudioCaptureRmsCommand(float minRms, float maxRms = 10.0f)
        : m_minRms(minRms), m_maxRms(maxRms) {}

    bool execute(Engine& engine) override;
    const char* getTypeName() const override { return "AssertAudioCaptureRms"; }
    nlohmann::json toJson() const override;
    std::string getDescription() const override;
    Affinity getAffinity() const override { return Affinity::Editor; }
    static CommandPtr fromJson(const nlohmann::json& j);

private:
    float m_minRms;
    float m_maxRms;
};

/**
 * Goertzel-filter assertion on the LoopbackDevice capture buffer.
 *
 * Checks that the energy at `targetHz` is at least `minRatio` times the
 * energy at `referenceHz`. Use to confirm a known tone dominates over a
 * nearby frequency bin without requiring an FFT library.
 *
 * Example (1 kHz tone vs. 500 Hz noise floor):
 *   {"type":"AssertAudioCaptureGoertzel",
 *    "targetHz":1000,"referenceHz":500,"minRatio":3.0}
 *
 * JSON: {"type":"AssertAudioCaptureGoertzel",
 *        "targetHz":1000.0,"referenceHz":500.0,"minRatio":3.0}
 */
class AssertAudioCaptureGoertzelCommand : public Command {
public:
    AssertAudioCaptureGoertzelCommand(float targetHz, float referenceHz, float minRatio)
        : m_targetHz(targetHz), m_referenceHz(referenceHz), m_minRatio(minRatio) {}

    bool execute(Engine& engine) override;
    const char* getTypeName() const override { return "AssertAudioCaptureGoertzel"; }
    nlohmann::json toJson() const override;
    std::string getDescription() const override;
    Affinity getAffinity() const override { return Affinity::Editor; }
    static CommandPtr fromJson(const nlohmann::json& j);

private:
    float m_targetHz;
    float m_referenceHz;
    float m_minRatio;
};

/**
 * Assert that the audio decode worker for the clip at (trackIndex, clipIndex)
 * was steered to a seek target within `tolerance` frames of `expected`.
 * Uses AudioSystem::getWorkerSeekTargetFrame, which converts the worker's
 * clip-local seekTarget sample back to a media frame using the clip's
 * frame rate. Returns false (fail) if the clip has no AudioSource component
 * or no live worker.
 *
 * Intended for seek-sync integration tests: after SeekToFrame + Play +
 * WaitSeconds, assert the audio worker reached the right media frame.
 *
 * JSON: {"type":"AssertAudioWorkerSeekFrame","trackIndex":0,"clipIndex":0,
 *        "expected":60,"tolerance":5}
 */
class AssertAudioWorkerSeekFrameCommand : public Command {
public:
    AssertAudioWorkerSeekFrameCommand(int trackIndex, int clipIndex,
                                      int64_t expected,
                                      int64_t tolerance = 5)
        : m_trackIndex(trackIndex)
        , m_clipIndex(clipIndex)
        , m_expected(expected)
        , m_tolerance(tolerance) {}

    bool execute(Engine& engine) override;
    const char* getTypeName() const override { return "AssertAudioWorkerSeekFrame"; }
    nlohmann::json toJson() const override;
    std::string getDescription() const override;
    Affinity getAffinity() const override { return Affinity::Editor; }
    static CommandPtr fromJson(const nlohmann::json& j);

private:
    int     m_trackIndex;
    int     m_clipIndex;
    int64_t m_expected;
    int64_t m_tolerance;
};

/**
 * AssertAudioWorkerSeekCountAtMostCommand -- assert the audio worker for a
 * clip has issued at most `maxCount` real seeks since it was created
 * (AudioDecodeWorker::seekCount). Fails when the count exceeds maxCount or
 * no worker exists.
 *
 * Intended for the NEW-09 stall-fallback tests (issue #74): every seek
 * clears the worker's ring (an audible dropout), so a stall entering/exiting
 * the show-thread fallback must NOT add seeks beyond the initial positioning
 * one — a seek storm here means the discontinuity threshold regressed.
 *
 * JSON: {"type":"AssertAudioWorkerSeekCountAtMost","trackIndex":0,
 *        "clipIndex":0,"maxCount":3}
 */
class AssertAudioWorkerSeekCountAtMostCommand : public Command {
public:
    AssertAudioWorkerSeekCountAtMostCommand(int trackIndex, int clipIndex,
                                            int64_t maxCount)
        : m_trackIndex(trackIndex)
        , m_clipIndex(clipIndex)
        , m_maxCount(maxCount) {}

    bool execute(Engine& engine) override;
    const char* getTypeName() const override { return "AssertAudioWorkerSeekCountAtMost"; }
    nlohmann::json toJson() const override;
    std::string getDescription() const override;
    Affinity getAffinity() const override { return Affinity::Editor; }
    static CommandPtr fromJson(const nlohmann::json& j);

private:
    int     m_trackIndex;
    int     m_clipIndex;
    int64_t m_maxCount;
};

// ============================================================================
// Signal Output Layer authoring commands (Phase 8)
// ============================================================================

/**
 * SetSignalModeCommand -- set SignalLayer::mode on a signal layer entity.
 *
 * JSON format:
 * { "type": "SetSignalMode", "layerEntity": 12345, "mode": "Momentary" }
 * mode: "Momentary" | "Continuous"
 */
class SetSignalModeCommand : public Command {
public:
    SetSignalModeCommand(entt::entity layerEntity, int mode)
        : m_layerEntity(layerEntity), m_mode(mode) {}

    bool execute(Engine& engine) override;
    const char* getTypeName() const override { return "SetSignalMode"; }
    nlohmann::json toJson() const override;
    std::string getDescription() const override;
    Affinity getAffinity() const override { return Affinity::Editor; }
    static CommandPtr fromJson(const nlohmann::json& j);

private:
    entt::entity m_layerEntity;
    int          m_mode{0}; // SignalLayer::Mode as int
};

/**
 * SetSignalAddressCommand -- set SignalLayer::address on a signal layer entity.
 *
 * JSON format:
 * { "type": "SetSignalAddress", "layerEntity": 12345, "address": "/foo/bar" }
 */
class SetSignalAddressCommand : public Command {
public:
    SetSignalAddressCommand(entt::entity layerEntity, std::string address)
        : m_layerEntity(layerEntity), m_address(std::move(address)) {}

    bool execute(Engine& engine) override;
    const char* getTypeName() const override { return "SetSignalAddress"; }
    nlohmann::json toJson() const override;
    std::string getDescription() const override;
    Affinity getAffinity() const override { return Affinity::Editor; }
    static CommandPtr fromJson(const nlohmann::json& j);

private:
    entt::entity m_layerEntity;
    std::string  m_address;
};

/**
 * SetSignalArgsCommand -- replace the full arg list on a signal layer entity.
 *
 * JSON format:
 * { "type": "SetSignalArgs", "layerEntity": 12345,
 *   "args": "[{\"type\":\"int\",\"i\":12},{\"type\":\"float\",\"f\":1.0,\"isValueBound\":true}]" }
 *
 * Each arg object: { "type": "int"|"float"|"string", "i": N, "f": F, "s": "...",
 *                    "isValueBound": bool }
 * All fields except "type" are optional (default 0/0.0/""/false).
 * Malformed JSON fails the command cleanly (returns false, no crash).
 */
class SetSignalArgsCommand : public Command {
public:
    SetSignalArgsCommand(entt::entity layerEntity, std::string argsJson)
        : m_layerEntity(layerEntity), m_argsJson(std::move(argsJson)) {}

    bool execute(Engine& engine) override;
    const char* getTypeName() const override { return "SetSignalArgs"; }
    nlohmann::json toJson() const override;
    std::string getDescription() const override;
    Affinity getAffinity() const override { return Affinity::Editor; }
    static CommandPtr fromJson(const nlohmann::json& j);

private:
    entt::entity m_layerEntity;
    std::string  m_argsJson;
};

/**
 * SetSignalValueSourceCommand -- set SignalLayer::valueSource (Continuous only).
 *
 * JSON format:
 * { "type": "SetSignalValueSource", "layerEntity": 12345, "valueSource": "Progress" }
 * valueSource: "Progress" | "Keyframe"
 */
class SetSignalValueSourceCommand : public Command {
public:
    SetSignalValueSourceCommand(entt::entity layerEntity, int valueSource)
        : m_layerEntity(layerEntity), m_valueSource(valueSource) {}

    bool execute(Engine& engine) override;
    const char* getTypeName() const override { return "SetSignalValueSource"; }
    nlohmann::json toJson() const override;
    std::string getDescription() const override;
    Affinity getAffinity() const override { return Affinity::Editor; }
    static CommandPtr fromJson(const nlohmann::json& j);

private:
    entt::entity m_layerEntity;
    int          m_valueSource{0}; // SignalLayer::ValueSource as int
};

/**
 * SetSignalMappingCommand -- set the range-mapping scalars + outType on a signal layer.
 *
 * JSON format:
 * { "type": "SetSignalMapping", "layerEntity": 12345,
 *   "srcMin": 0.0, "srcMax": 1.0, "outMin": 0.0, "outMax": 255.0,
 *   "outType": "Int" }
 * outType: "Int" | "Float" | "String"
 */
class SetSignalMappingCommand : public Command {
public:
    SetSignalMappingCommand(entt::entity layerEntity,
                             float srcMin, float srcMax,
                             float outMin, float outMax,
                             int   outType)
        : m_layerEntity(layerEntity)
        , m_srcMin(srcMin), m_srcMax(srcMax)
        , m_outMin(outMin), m_outMax(outMax)
        , m_outType(outType) {}

    bool execute(Engine& engine) override;
    const char* getTypeName() const override { return "SetSignalMapping"; }
    nlohmann::json toJson() const override;
    std::string getDescription() const override;
    Affinity getAffinity() const override { return Affinity::Editor; }
    static CommandPtr fromJson(const nlohmann::json& j);

private:
    entt::entity m_layerEntity;
    float m_srcMin{0.0f}, m_srcMax{1.0f};
    float m_outMin{0.0f}, m_outMax{1.0f};
    int   m_outType{0}; // SignalLayer::Arg::Type as int
};

// ============================================================================
// Signal output diagnostic commands (Phase 2 transport prover)
// ============================================================================

/**
 * TestSignalEmitCommand -- post a hard-coded SignalEmit through the
 * Engine::postSignalEmit() path so the osc-sender loopback (Phase 2
 * verification) can be exercised from a headless script.
 *
 * JSON format:
 * {
 *     "type":    "TestSignalEmit",
 *     "address": "/entity/signal/test",    // OSC address pattern; default above
 *     "iArg":    42,                       // optional int arg (omit to skip)
 *     "fArg":    1.5,                      // optional float arg (omit to skip)
 *     "sArg":    "hello"                   // optional string arg (omit to skip)
 * }
 *
 * The command is diagnostic / integration-test only. It is a permanent
 * registration so the loopback check can be scripted in CI without needing
 * the full SignalLayer authoring stack. See scripts/CLAUDE.md for usage.
 */
class TestSignalEmitCommand : public Command {
public:
    TestSignalEmitCommand(std::string address,
                          bool hasI, int32_t iArg,
                          bool hasF, float   fArg,
                          bool hasS, std::string sArg)
        : m_address(std::move(address))
        , m_hasI(hasI), m_i(iArg)
        , m_hasF(hasF), m_f(fArg)
        , m_hasS(hasS), m_s(std::move(sArg)) {}

    bool execute(Engine& engine) override;
    const char* getTypeName() const override { return "TestSignalEmit"; }
    nlohmann::json toJson() const override;
    std::string getDescription() const override;
    Affinity getAffinity() const override { return Affinity::Editor; }
    static CommandPtr fromJson(const nlohmann::json& j);

private:
    std::string m_address;
    bool        m_hasI{false};
    int32_t     m_i{0};
    bool        m_hasF{false};
    float       m_f{0.0f};
    bool        m_hasS{false};
    std::string m_s;
};

} // namespace entity
