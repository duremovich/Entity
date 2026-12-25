#pragma once

#include "Command.hpp"
#include "UndoableCommand.hpp"
#include <memory>
#include <optional>
#include <atomic>
#include <deque>
#include <mutex>
#include <functional>
#include <unordered_map>
#include <vector>
#include <chrono>
#include <nlohmann/json.hpp>

namespace entity {

/**
 * CommandDispatcher - Central hub for command execution.
 *
 * Responsibilities:
 * - Maintain thread-safe command queue
 * - Execute commands on main thread
 * - Provide factory registration for JSON deserialization
 * - Handle WaitFrames by pausing command processing
 * - Optional: Record executed commands for macro export
 *
 * Thread Safety (post-ADR-0014):
 * - enqueue() is thread-safe (can be called from any thread)
 * - processQueue() runs on the editor thread (Affinity::Editor) AND the
 *   show thread (Affinity::Show). Only the queue itself is locked.
 * - The undo/redo stacks are editor-thread-only. Enforced structurally:
 *   UndoableCommand::getAffinity() is final Affinity::Editor, so the show
 *   thread can never drain a command that reaches the undo-stack push.
 *   undo()/redo()/clearHistory() are editor-only.
 * - While the editor is stalled, the show thread also calls
 *   processTransportDuringStall(), which can report failures;
 *   m_scriptResults has its own mutex for that.
 * - The recording buffer is NOT locked. setRecording() has no callers today;
 *   lock it before wiring up recording (not with m_queueMutex).
 */
class CommandDispatcher {
public:
    // Factory function type for creating commands from JSON
    using CommandFactory = std::function<CommandPtr(const nlohmann::json&)>;

    CommandDispatcher();
    ~CommandDispatcher();

    /**
     * Enqueue a command for execution.
     * Thread-safe - can be called from script threads, UI callbacks, etc.
     */
    void enqueue(CommandPtr command);

    /** For windows that are about the main timeline whichever tab is open. */
    void enqueueForMain(CommandPtr command);

    /**
     * While blocked, enqueue() ignores transport commands (with a log line).
     * Held during a project load or close: a GO pressed then was meant for the
     * show that is going away, and must not fire on the next one. Commands
     * queued before the block still run. Nests; thread-safe.
     */
    void blockTransport(bool block);

    /**
     * The precomp whose tab is open: layer commands that the UI enqueues from
     * now on are for its timeline. Empty = the main timeline. Editor thread.
     */
    void setOpenPrecomp(std::string id) { m_openPrecomp = std::move(id); }

    /** Called when the UI asks for something in a precomp's tab that only the main
     *  timeline has (breaks, cues, layers other than clips). */
    void setNotInPrecompCallback(std::function<void()> callback) {
        m_notInPrecomp = std::move(callback);
    }

    /** Commands that can edit a precomp's timeline: a "precomp" key, or its open tab. */
    static bool worksInPrecomp(const Command& command);

    /**
     * Enqueue a command by type name and JSON parameters.
     * @param typeName Command type (e.g., "ImportVideo")
     * @param params JSON object with command parameters
     * @return true if command was created and enqueued
     */
    bool enqueue(const std::string& typeName, const nlohmann::json& params = {});

    /**
     * Process all queued commands matching `affinity` (until WaitFrames or empty).
     * Editor thread passes Affinity::Editor; show thread passes Affinity::Show.
     * Either-affinity commands are consumed by whichever thread drains first.
     * @param engine Reference to engine for command execution
     * @param affinity Thread context of the caller
     * @return Number of commands executed
     */
    size_t processQueue(Engine& engine, Affinity affinity = Affinity::Editor);

    /**
     * Show thread only, and only while the editor thread is stalled: run every
     * transport command in the runtime queue via executeOnShow(), in order,
     * leaving everything else for the editor. Script commands are never taken;
     * their pacing belongs to the editor. Not recorded for macro export.
     */
    size_t processTransportDuringStall(Engine& engine);

    /**
     * Register a command factory for JSON deserialization.
     * Call once during initialization for each command type.
     */
    void registerFactory(const std::string& typeName, CommandFactory factory);

    /**
     * Register all built-in command factories.
     * Called automatically during construction.
     */
    void registerBuiltinFactories();

    /**
     * Create a command from JSON.
     * @return Command pointer, or nullptr if type unknown
     */
    CommandPtr createFromJson(const nlohmann::json& json);

    /**
     * Execute a script file (JSON array of commands).
     * @param filepath Path to script file
     * @return true if file was loaded and commands enqueued
     */
    bool loadScript(const std::string& filepath);

    /**
     * Enable/disable command recording for macro export.
     */
    void setRecording(bool enabled) { m_recording = enabled; }
    bool isRecording() const { return m_recording; }

    /**
     * Get recorded commands as JSON array.
     */
    nlohmann::json getRecordedCommands() const;

    /**
     * Clear recorded commands.
     */
    void clearRecording();

    /**
     * Get number of pending commands in queue.
     */
    size_t getPendingCount() const;

    /**
     * Check if currently waiting (WaitFrames or WaitUntil active).
     */
    bool isWaiting() const {
        return m_waitFramesRemaining > 0 || m_waitUntilActive || m_waitPredicateActive;
    }

    /**
     * Get remaining wait frames.
     */
    uint32_t getWaitFramesRemaining() const { return m_waitFramesRemaining; }

    /**
     * Set wait frames (called by WaitFramesCommand).
     */
    void setWaitFrames(uint32_t frames) {
        if (refuseWaitOverwrite("WaitFrames")) return;
        m_waitFramesRemaining = frames;
    }

    /**
     * Pause script execution until the given time point passes.
     * processQueue() returns immediately each tick while the deadline hasn't
     * elapsed — the editor thread stays unblocked and the show thread runs
     * freely. Called by WaitSecondsCommand instead of a blocking sleep.
     */
    void setWaitUntil(std::chrono::steady_clock::time_point deadline) {
        if (refuseWaitOverwrite("WaitUntil")) return;
        m_waitUntil = deadline;
        m_waitUntilActive = true;
    }

    /**
     * Pause script execution until `predicate` returns true, or fail the
     * script when `timeoutSeconds` elapses first. The predicate is polled
     * once per editor drain (editor thread — registry reads are safe) and
     * may write a human-readable observation ("playhead=69") into its
     * second argument; the last observation is included in the timeout
     * error. This is the machine-speed-independent replacement for
     * fixed-WaitSeconds-then-assert sequences: on a fast machine the wait
     * ends the first tick the condition holds, on a slow CI runner it
     * simply takes more ticks. Called by WaitUntilCommand.
     */
    using WaitPredicate = std::function<bool(Engine&, std::string& observedOut)>;
    void setWaitPredicate(std::string label, WaitPredicate predicate,
                          double timeoutSeconds) {
        if (refuseWaitOverwrite(label.c_str())) return;
        m_waitPredicateLabel = std::move(label);
        m_waitPredicate = std::move(predicate);
        m_waitPredicateDeadline = std::chrono::steady_clock::now() +
            std::chrono::duration_cast<std::chrono::steady_clock::duration>(
                std::chrono::duration<double>(timeoutSeconds));
        m_waitPredicateActive = true;
    }

    /**
     * Show-frame-count mark for delta assertions
     * (MarkShowFrameCount / AssertShowFrameCountAdvancedBy). Editor-drain
     * only, like the wait state.
     */
    void markShowFrameCount(uint64_t value) { m_markedShowFrameCount = value; }
    uint64_t markedShowFrameCount() const { return m_markedShowFrameCount; }

    /**
     * Check if a script is currently running.
     */
    bool isScriptRunning() const { return m_scriptRunning; }

    /**
     * Get script execution results.
     */
    const nlohmann::json& getScriptResults() const { return m_scriptResults; }

    /**
     * True if any command has failed, thrown, or failed to parse since
     * results were last reset. Used by the integration test harness to
     * propagate failure to the process exit code.
     */
    bool hasErrors() const {
        std::lock_guard<std::mutex> lock(m_resultsMutex);
        auto it = m_scriptResults.find("errors");
        return it != m_scriptResults.end() && it->is_array() && !it->empty();
    }

    /**
     * True if a script is loaded, the queue has drained, and no
     * `WaitFrames` is in progress. The Engine main loop calls this after
     * the bus resolves any outstanding capture replies and only then
     * calls `finishScript()` -- so the written `script_result.json`
     * reflects the final state of all asynchronous work.
     */
    bool scriptReadyToFinish() const;

    /**
     * Mark script as complete (called when queue empties after script load).
     */
    void finishScript();

    /**
     * Add a screenshot path to results.
     */
    void addScreenshotToResults(const std::string& path);

    /**
     * Add an error to results.
     */
    void addErrorToResults(const std::string& error);

    /**
     * Undo the most recently executed undoable command.
     * Non-undoable commands (e.g. Seek, Save) are skipped by the stack —
     * they never land on it in the first place, so they don't block undo.
     * @return true if a command was undone.
     */
    bool undo(Engine& engine);

    /**
     * Redo the most recently undone command.
     * @return true if a command was redone.
     */
    bool redo(Engine& engine);

    /** Whether undo() would undo something; it skips steps of what is gone. */
    bool canUndo(Engine& engine) const;
    bool canRedo(Engine& engine) const;

    size_t getUndoDepth() const { return m_undoStack.size(); }
    size_t getRedoDepth() const { return m_redoStack.size(); }

    /**
     * Clear undo + redo stacks. Called on project load so that you can't
     * undo past the project boundary into a state that doesn't match the
     * currently loaded entities.
     */
    void clearHistory();

    /**
     * Hold (ADR-0031): from here on the dispatcher remembers what is done and undone, so
     * that dropHeldChanges() can take it back. Nothing happens if it does already.
     */
    void beginHold();
    void endHold() { m_hold.reset(); }

    /**
     * Take back what was changed since beginHold(), as one step that can be undone;
     * undoing it holds the program again. What acts on the outputs during a hold as well
     * (the stage, master audio, input mappings) stays: the outputs must not notice.
     */
    void dropHeldChanges(Engine& engine);

private:
    using Step = std::shared_ptr<UndoableCommand>;
    struct Change {
        Step step;
        bool done;  // or undone
    };
    struct Hold {
        int                 id;
        std::deque<Step>    undoStack;  // when it began
        std::vector<Change> changes;
    };
    class DroppedChanges;
    std::optional<Hold> m_hold;
    int                 m_lastHoldId{0};
    bool                m_dropping{false};

    void remember(const Step& step, bool done);
    /** Undo or redo it, whatever the stacks say. */
    bool apply(Engine& engine, UndoableCommand& step, bool redo);

    // Two FIFOs under one mutex (#109). m_commandQueue is the RUNTIME queue:
    // UI clicks, plugins, bus handlers — anything enqueue()d while the app
    // runs. m_scriptQueue holds preloaded --script commands. processQueue
    // drains runtime first, before the wait gates, so script pacing
    // (WaitFrames/WaitUntil/predicates) never defers a UI action's effect —
    // that starvation made click-then-assert impossible for harness scripts.
    // The script queue is only touched when the runtime queue is EMPTY, so a
    // runtime command parked on the other thread's affinity is never
    // overtaken by a later script command.
    std::deque<CommandPtr> m_commandQueue;
    std::deque<CommandPtr> m_scriptQueue;
    mutable std::mutex m_queueMutex;
    int m_transportBlocks{0};  // under m_queueMutex; see blockTransport()

    std::unordered_map<std::string, CommandFactory> m_factories;

    // WaitFrames support
    uint32_t m_waitFramesRemaining{0};

    // WaitUntil support (wall-clock pause; doesn't block the editor thread)
    bool m_waitUntilActive{false};
    std::chrono::steady_clock::time_point m_waitUntil{};

    // Show-frame-count mark (MarkShowFrameCount / AssertShowFrameCountAdvancedBy)
    uint64_t m_markedShowFrameCount{0};

    // WaitPredicate support (condition poll with timeout; editor drain only)
    bool m_waitPredicateActive{false};
    WaitPredicate m_waitPredicate;
    std::chrono::steady_clock::time_point m_waitPredicateDeadline{};
    std::string m_waitPredicateLabel;

    // Recording support
    bool m_recording{false};
    std::vector<nlohmann::json> m_recordedCommands;

    // Script execution tracking. m_scriptCommandsExecuted is atomic because
    // both processQueue() callers (editor + show thread) increment it.
    bool m_scriptRunning{false};
    size_t m_scriptCommandsTotal{0};
    std::atomic<size_t> m_scriptCommandsExecuted{0};
    nlohmann::json m_scriptResults;
    mutable std::mutex m_resultsMutex;  // m_scriptResults: both threads can report errors

    // Undo / redo stacks. Bounded to MAX_UNDO_DEPTH; overflow drops the
    // oldest entry. A new non-undo execute() clears the redo stack (standard
    // editor behaviour — branching timelines aren't worth the complexity).
    static constexpr size_t MAX_UNDO_DEPTH = 200;
    void push(CommandPtr command);
    // Calls `run` with engine.editTimeline() set to the command's timeline.
    bool runOnItsTimeline(Engine& engine, Command& command, const std::function<bool()>& run);

    // Editor thread.
    std::string m_openPrecomp;
    std::function<void()> m_notInPrecomp;
    bool        m_commandRunning{false};
    std::string m_runningPrecomp;  // that command's; empty = the main timeline

    std::deque<Step> m_undoStack;
    std::deque<Step> m_redoStack;

    /**
     * Write script results to fixed path.
     */
    void writeScriptResults();

    /**
     * Drain one queue for this affinity: FIFO, peek-don't-pop on affinity
     * mismatch (never reorder), stop when a wait state activates on the
     * editor drain. countAsScript gates the m_scriptCommandsExecuted
     * increment so the finished-count log reflects script commands only.
     */
    size_t drainQueue(Engine& engine, Affinity affinity,
                      std::deque<CommandPtr>& queue, bool countAsScript);

    /**
     * True (and logs) if a wait state is already active, in which case
     * the caller must NOT install a new one. Script commands never see
     * an active wait (the gates clear before the script drain), so this
     * only fires for runtime-enqueued Wait/Ui commands executing
     * mid-script-wait (#109 drain reorder) — silently overwriting would
     * corrupt script pacing and orphan the in-flight UI action.
     */
    bool refuseWaitOverwrite(const char* what);
};

} // namespace entity
