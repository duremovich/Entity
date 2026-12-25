#include "entity/command/CommandDispatcher.hpp"
#include "entity/command/Commands.hpp"
#include "entity/command/PrecompCommands.hpp"
#include "entity/core/Engine.hpp"
#include <algorithm>
#include <fstream>
#include <iostream>
#include <utility>
#include <filesystem>
#include <string_view>
#include <unordered_set>

namespace entity {

CommandDispatcher::CommandDispatcher() {
    registerBuiltinFactories();

    // Initialize script results
    m_scriptResults = {
        {"success", true},
        {"commandsExecuted", 0},
        {"errors", nlohmann::json::array()},
        {"screenshots", nlohmann::json::array()}
    };
}

CommandDispatcher::~CommandDispatcher() = default;

bool CommandDispatcher::worksInPrecomp(const Command& command) {
    // Not here: sections, cues, most kinds of layers, screens, routing and
    // remote control, which a precomp doesn't have.
    static const std::unordered_set<std::string_view> kNames{
        "SelectClip", "DeselectAll", "SplitClip", "DuplicateClip", "DeleteClip", "DeleteClips",
        "CopyClip", "CutClip", "PasteClip", "SetClipMedia", "SetClipsMedia", "ImportVideo", "MoveLayers",
        "AddTrack", "DeleteTrack", "RenameTrack", "EditProperties", "SetTimelineDuration",
        "SetClipBlendMode", "SetClipOpacity", "SetClipRotation", "SetClipScale", "SetScaleLock",
        "SetClipPlaybackMode", "SetClipFramerate", "SetClipDuration", "SetLayerStartFrame",
        "SetLayerDuration", "SetClipMediaStartFrame", "SetClipMediaOutFrame", "SetClipLeadFrames",
        "RippleInsertTime", "RippleDeleteTime", "AddKeyframe", "ClearKeyframes", "UpsertKeyframe",
        "SetKeyframeInterpolation", "ClearPropertyKeyframes", "ClearEffectParamKeyframes",
        "MoveKeyframes", "SetKeyframesInterpolation", "SetKeyframesValue", "RemoveKeyframes",
        "MoveKeyframe", "RemoveKeyframe", "UpsertEffectKeyframe", "RemoveEffectKeyframe",
        "AddEffect", "RemoveEffect", "SetEffectEnabled", "SetEffectFloatParam", "SetEffectParam",
        "ConnectEffect", "DisconnectEffect", "SetEffectGraphTopology", "ReorderEffect",
        "AssertLayerPlacement", "AssertTrackLayerCount", "AssertKeyframeCount",
        "AssertKeyframeInterpolation", "AssertEffectKeyframeCount", "AssertLayerProperties",
        "CreateTextLayer", "CreateSolidLayer", "SetTextContent", "SetTextFont", "SetTextFontSize",
        "SetTextColor", "SetTextAlignment", "SetTextBold", "SetTextItalic",
        "SetTextLayerProperties", "AssertTextLayerState", "SetSolidColor",
        "SetGenerativeRenderSize"};
    return kNames.contains(command.getTypeName());
}

bool CommandDispatcher::runOnItsTimeline(Engine& engine, Command& command,
                                         const std::function<bool()>& run) {
    // Also around commands for the main timeline: what they enqueue is theirs, not
    // for the tab that is open. Undo runs inside a command.
    struct Scope {
        CommandDispatcher& d;
        const bool         wasRunning = std::exchange(d.m_commandRunning, true);
        const std::string  before     = std::exchange(d.m_runningPrecomp, std::string{});
        ~Scope() { d.m_commandRunning = wasRunning; d.m_runningPrecomp = before; }
    } scope{*this};
    if (command.precomp().empty()) return run();
    auto* library = engine.getPrecompLibrary();
    auto* def = library ? library->find(command.precomp()) : nullptr;
    if (!def || !worksInPrecomp(command)) {
        std::cerr << "[Command] " << command.getTypeName()
                  << (def ? " doesn't work in a precomp" : ": no precomp '" + command.precomp() + "'")
                  << std::endl;
        return false;
    }
    command.setPrecomp(def->id);  // a rename must not redirect undo
    struct Edited {
        Engine& engine;
        ~Edited() { engine.setEditedPrecomp(nullptr); }
    } edited{engine};
    engine.setEditedPrecomp(def);
    m_runningPrecomp = def->id;
    const bool ok = run();
    // Also after a failure: it may have got halfway.
    def->durationFrames = def->timeline->timeToFrame(def->timeline->getDuration());
    library->touch(def->id);
    return ok;
}

void CommandDispatcher::enqueue(CommandPtr command) {
    // Track numbers and frames in these come from the tab the user is looking at.
    static const std::unordered_set<std::string_view> kMainOnly{
        "AddSectionBreak", "AddCueAt", "CreateObjectAnimationLayer", "CreateMuncherLayer",
        "CreateSignalLayer", "CreateClipLayer", "CreatePrecompInstance", "SetClipTargetScreen", "SetContentRouting", "PatchLayerRemote",
        "UnpatchLayerRemote", "SetClipSectionBehavior"};
    if (!m_openPrecomp.empty() && !m_commandRunning &&
        kMainOnly.contains(command->getTypeName())) {
        if (m_notInPrecomp) m_notInPrecomp();
        return;
    }
    // A command that a command makes stays on the same timeline.
    const std::string& precomp = m_commandRunning ? m_runningPrecomp : m_openPrecomp;
    if (!precomp.empty() && command->precomp().empty() && worksInPrecomp(*command)) {
        command->setPrecomp(precomp);
    }
    push(std::move(command));
}

void CommandDispatcher::enqueueForMain(CommandPtr command) {
    push(std::move(command));
}

void CommandDispatcher::push(CommandPtr command) {
    std::lock_guard<std::mutex> lock(m_queueMutex);
    if (m_transportBlocks > 0 && command->isTransport()) {
        std::cerr << "[Command] Ignored during project load/close: "
                  << command->getDescription() << std::endl;
        return;
    }
    m_commandQueue.push_back(std::move(command));
}

void CommandDispatcher::blockTransport(bool block) {
    std::lock_guard<std::mutex> lock(m_queueMutex);
    m_transportBlocks += block ? 1 : -1;
}

bool CommandDispatcher::enqueue(const std::string& typeName, const nlohmann::json& params) {
    nlohmann::json fullJson = params;
    fullJson["type"] = typeName;

    auto command = createFromJson(fullJson);
    if (!command) {
        std::cerr << "Unknown command type: " << typeName << std::endl;
        return false;
    }

    push(std::move(command));
    return true;
}

size_t CommandDispatcher::processQueue(Engine& engine, Affinity affinity) {
    // Captured before the runtime drain (editor thread only — the wait
    // members are editor-confined): a runtime WaitFrames(N) executed by
    // this call's drain must not also be decremented by this call's gate,
    // or it waits N-1 frames.
    const bool waitFramesActiveOnEntry =
        affinity != Affinity::Show && m_waitFramesRemaining > 0;

    // Runtime queue first, BEFORE the wait gates: commands enqueued by UI
    // code / plugins execute on the next drain regardless of script pacing
    // (#109). Without this, a script's WaitUntil could deadlock waiting for
    // state that only the parked runtime command would produce.
    size_t executed = drainQueue(engine, affinity, m_commandQueue, /*countAsScript=*/false);

    // Wait states only block the Editor-thread drain. The show thread's
    // Show-affinity drain skips them so transport commands stay responsive
    // during editor modal loops or script waits.
    if (affinity != Affinity::Show) {
        if (m_waitFramesRemaining > 0) {
            if (waitFramesActiveOnEntry) {
                m_waitFramesRemaining--;
            }
            if (m_waitFramesRemaining > 0) {
                return executed;
            }
        }
        if (m_waitUntilActive) {
            if (std::chrono::steady_clock::now() < m_waitUntil) {
                return executed;
            }
            m_waitUntilActive = false;
        }
        if (m_waitPredicateActive) {
            std::string observed;
            if (m_waitPredicate && m_waitPredicate(engine, observed)) {
                std::cout << "[WaitUntil] OK: " << m_waitPredicateLabel
                          << (observed.empty() ? "" : " (" + observed + ")")
                          << std::endl;
                m_waitPredicateActive = false;
                m_waitPredicate = nullptr;
            } else if (std::chrono::steady_clock::now() >= m_waitPredicateDeadline) {
                const std::string detail = observed.empty() ? "" : " (last: " + observed + ")";
                std::cerr << "[WaitUntil] TIMEOUT: " << m_waitPredicateLabel
                          << detail << std::endl;
                addErrorToResults("WaitUntil timeout: " + m_waitPredicateLabel + detail);
                m_waitPredicateActive = false;
                m_waitPredicate = nullptr;
            } else {
                return executed;
            }
        }
    }

    // The script drain never advances past pending runtime work — that
    // gate lives inside drainQueue, under the same lock as the pop, so
    // it holds between consecutive script pops too (a script command's
    // execute() may enqueue its effect as a runtime command).
    executed += drainQueue(engine, affinity, m_scriptQueue, /*countAsScript=*/true);
    return executed;
}

size_t CommandDispatcher::processTransportDuringStall(Engine& engine) {
    size_t executed = 0;
    while (true) {
        CommandPtr command;
        {
            std::lock_guard<std::mutex> lock(m_queueMutex);
            const auto it = std::find_if(m_commandQueue.begin(), m_commandQueue.end(),
                [](const CommandPtr& c) { return c->isTransport(); });
            if (it == m_commandQueue.end()) break;
            command = std::move(*it);
            m_commandQueue.erase(it);
        }

        std::cout << "[Command] Executing on show thread (editor stalled): "
                  << command->getDescription() << std::endl;
        bool success = false;
        try {
            success = command->executeOnShow(engine);
        } catch (const std::exception& e) {
            std::cerr << "[Command] Exception in " << command->getTypeName() << ": "
                      << e.what() << std::endl;
        }
        if (!success) {
            std::cerr << "[Command] Failed: " << command->getTypeName() << std::endl;
            addErrorToResults("Command failed: " + command->getDescription());
        }
        ++executed;
    }
    return executed;
}

size_t CommandDispatcher::drainQueue(Engine& engine, Affinity affinity,
                                     std::deque<CommandPtr>& queue, bool countAsScript) {
    size_t executed = 0;

    while (true) {
        CommandPtr command;

        {
            std::lock_guard<std::mutex> lock(m_queueMutex);
            if (queue.empty()) {
                break;
            }
            // Script commands never overtake pending runtime work: script
            // command N's execute() may have enqueued its UI effect as a
            // runtime command (e.g. CutClip -> DeleteClip), and command
            // N+1 must observe that effect (#109). Checked under the same
            // lock as the pop so the gate is atomic — a once-per-call
            // pre-check left a window where a script command that
            // enqueues without setting a wait state was overtaken by its
            // successor in the same drain, and raced the other thread's
            // concurrent script pops.
            if (&queue == &m_scriptQueue && !m_commandQueue.empty()) {
                break;
            }
            // Peek the front. Only pop if affinity matches — otherwise the
            // other thread will handle it. Previously we popped into a
            // `skipped` vector and re-fronted at end of loop, but that
            // raced with the other thread's concurrent pops: editor could
            // grab a later command (e.g. WaitSeconds) while show was busy
            // draining earlier Editor-affinity commands into `skipped`,
            // then show's requeue would put the earlier ones back ahead of
            // the WaitSeconds — visible reordering at execution. Test
            // failure path: oa_section_freeze with WaitSeconds 2.0 hoisted
            // ahead of Play, so AssertPlaybackState ran without giving
            // Timeline+SectionScheduler time to park.
            const Affinity cmdAffinity = queue.front()->getAffinity();
            if (cmdAffinity != affinity && cmdAffinity != Affinity::Either
                    && affinity != Affinity::Either) {
                break;
            }
            command = std::move(queue.front());
            queue.pop_front();
        }

        const char* typeName = command->getTypeName();
        std::string description = command->getDescription();

        std::cout << "[Command] Executing: " << description << std::endl;

        // A wait that was there already belongs to the script, and must not slow
        // the user's commands down to one per frame.
        const bool waiting = affinity != Affinity::Show &&
            (m_waitFramesRemaining > 0 || m_waitUntilActive || m_waitPredicateActive);
        bool success = false;
        try {
            // The show thread's commands have no timeline of their own, and what
            // runOnItsTimeline keeps track of belongs to the editor thread.
            success = affinity == Affinity::Show
                ? command->execute(engine)
                : runOnItsTimeline(engine, *command, [&] { return command->execute(engine); });
        } catch (const std::exception& e) {
            std::cerr << "[Command] Exception in " << typeName << ": " << e.what() << std::endl;
            addErrorToResults(std::string("Exception in ") + typeName + ": " + e.what());
        }

        if (!success) {
            std::cerr << "[Command] Failed: " << typeName << std::endl;
            addErrorToResults(std::string("Command failed: ") + description);
        }

        if (m_recording) {
            m_recordedCommands.push_back(command->toJson());
            if (!command->precomp().empty()) {
                m_recordedCommands.back()["precomp"] = command->precomp();
            }
        }

        if (success && dynamic_cast<UndoableCommand*>(command.get())) {
            auto* raw = static_cast<UndoableCommand*>(command.release());
            m_undoStack.emplace_back(raw);
            remember(m_undoStack.back(), true);
            if (m_undoStack.size() > MAX_UNDO_DEPTH) {
                m_undoStack.pop_front();
            }
            m_redoStack.clear();
        }

        executed++;
        if (countAsScript) {
            m_scriptCommandsExecuted++;
        }

        if (affinity != Affinity::Show && !waiting
                && (m_waitFramesRemaining > 0 || m_waitUntilActive || m_waitPredicateActive)) {
            break;
        }
    }

    return executed;
}

bool CommandDispatcher::refuseWaitOverwrite(const char* what) {
    if (m_waitFramesRemaining == 0 && !m_waitUntilActive && !m_waitPredicateActive) {
        return false;
    }
    std::cerr << "[Dispatcher] Refusing wait-state overwrite by \"" << what
              << "\": a wait is already active (runtime-enqueued wait during "
              << "a script wait?). It runs, but nothing waits for it." << std::endl;
    return true;
}

bool CommandDispatcher::scriptReadyToFinish() const {
    std::lock_guard<std::mutex> lock(m_queueMutex);
    return m_scriptRunning && m_commandQueue.empty() && m_scriptQueue.empty()
        && m_waitFramesRemaining == 0 && !m_waitUntilActive
        && !m_waitPredicateActive;
}

void CommandDispatcher::registerFactory(const std::string& typeName, CommandFactory factory) {
    m_factories[typeName] = std::move(factory);
}

void CommandDispatcher::registerBuiltinFactories() {
    // Transport commands
    registerFactory("Play", PlayCommand::fromJson);
    registerFactory("Pause", PauseCommand::fromJson);
    registerFactory("TogglePlayPause", TogglePlayPauseCommand::fromJson);
    registerFactory("Seek", SeekCommand::fromJson);
    registerFactory("SeekToFrame", SeekToFrameCommand::fromJson);

    // Navigation commands
    registerFactory("SeekToStart", SeekToStartCommand::fromJson);
    registerFactory("SeekToEnd", SeekToEndCommand::fromJson);
    registerFactory("StepForward", StepForwardCommand::fromJson);
    registerFactory("StepBackward", StepBackwardCommand::fromJson);

    // Clip commands
    registerFactory("SelectClip", SelectClipCommand::fromJson);
    registerFactory("DeselectAll", DeselectAllCommand::fromJson);
    registerFactory("SplitClip", SplitClipCommand::fromJson);
    registerFactory("DuplicateClip", DuplicateClipCommand::fromJson);
    registerFactory("DeleteClip", DeleteClipCommand::fromJson);
    registerFactory("DeleteClips", DeleteClipsCommand::fromJson);
    registerFactory("CopyClip", CopyClipCommand::fromJson);
    registerFactory("CutClip", CutClipCommand::fromJson);
    registerFactory("PasteClip", PasteClipCommand::fromJson);
    registerFactory("SetClipMedia", SetClipMediaCommand::fromJson);
    registerFactory("SetClipsMedia", SetClipsMediaCommand::fromJson);

    // Media commands
    registerFactory("ImportVideo", ImportVideoCommand::fromJson);

    // Project commands
    registerFactory("SaveProject", SaveProjectCommand::fromJson);
    registerFactory("LoadProject", LoadProjectCommand::fromJson);
    registerFactory("AssertNotice", AssertNoticeCommand::fromJson);
    registerFactory("AssertMediaLibraryCount", AssertMediaLibraryCountCommand::fromJson);
    registerFactory("AssertProjectPath", AssertProjectPathCommand::fromJson);
    registerFactory("ImportFiles", ImportFilesCommand::fromJson);
    registerFactory("AssertUnsavedChanges", AssertUnsavedChangesCommand::fromJson);
    registerFactory("TranscodeMedia", MediaActionCommand::fromJson);
    registerFactory("CancelTranscodeMedia", MediaActionCommand::fromJson);
    registerFactory("RestoreOriginalMedia", MediaActionCommand::fromJson);
    registerFactory("FindMissingMedia", MediaActionCommand::fromJson);
    registerFactory("WriteDeviceLostAutosave", WriteDeviceLostAutosaveCommand::fromJson);

    // Script control commands
    registerFactory("WaitFrames", WaitFramesCommand::fromJson);
    registerFactory("WaitSeconds", WaitSecondsCommand::fromJson);
    registerFactory("WaitUntilPlaybackState", WaitUntilCommand::fromJson);
    registerFactory("WaitUntilPlayheadAtLeast", WaitUntilCommand::fromJson);
    registerFactory("WaitUntilShowFrameCountAtLeast", WaitUntilCommand::fromJson);
    registerFactory("WaitUntilClipMediaFrame", WaitUntilCommand::fromJson);
    registerFactory("WaitUntilClipPresentedFrame", WaitUntilCommand::fromJson);
    registerFactory("WaitUntilOutputPixels", WaitUntilCommand::fromJson);

    // UI test harness commands (ImGui Test Engine; ENTITY_ENABLE_UI_TESTS
    // builds — on other builds they fail with a clear error at execute()).
    registerFactory("UiSetRef", UiActionCommand::fromJson);
    registerFactory("UiClick", UiActionCommand::fromJson);
    registerFactory("UiCheck", UiActionCommand::fromJson);
    registerFactory("UiInputValue", UiActionCommand::fromJson);
    registerFactory("UiMenuClick", UiActionCommand::fromJson);
    registerFactory("UiFocusWindow", UiActionCommand::fromJson);
    registerFactory("UiAssertItemExists", UiActionCommand::fromJson);
    registerFactory("UiDrag", UiActionCommand::fromJson);
    registerFactory("UiType", UiActionCommand::fromJson);

    registerFactory("CaptureScreenshot", CaptureScreenshotCommand::fromJson);
    registerFactory("CaptureHash", CaptureHashCommand::fromJson);

    // Application commands
    registerFactory("Exit", ExitCommand::fromJson);

    // Property commands (for debugging and scripting)
    registerFactory("SetClipBlendMode", SetClipBlendModeCommand::fromJson);
    registerFactory("SetClipOpacity", SetClipOpacityCommand::fromJson);

    // Remote-control patching commands (ADR-0028)
    registerFactory("SetRemoteParam", SetRemoteParamCommand::fromJson);
    registerFactory("PatchLayerRemote",    PatchLayerRemoteCommand::fromJson);
    registerFactory("UnpatchLayerRemote",  UnpatchLayerRemoteCommand::fromJson);
    registerFactory("RenameRemotePatch",   RenameRemotePatchCommand::fromJson);
    registerFactory("SetRemotePatchArmed", SetRemotePatchArmedCommand::fromJson);
    registerFactory("RenameTrack",         RenameTrackCommand::fromJson);
    registerFactory("LogClipState", LogClipStateCommand::fromJson);
    registerFactory("SetClipRotation", SetClipRotationCommand::fromJson);
    registerFactory("SetClipPlaybackMode", SetClipPlaybackModeCommand::fromJson);
    registerFactory("SetClipFramerate", SetClipFramerateCommand::fromJson);
    registerFactory("SetClipDuration", SetClipDurationCommand::fromJson);
    registerFactory("SetLayerStartFrame", SetLayerStartFrameCommand::fromJson);
    registerFactory("SetLayerDuration", SetLayerDurationCommand::fromJson);
    registerFactory("SetClipMediaStartFrame", SetClipMediaStartFrameCommand::fromJson);
    registerFactory("SetClipMediaOutFrame", SetClipMediaOutFrameCommand::fromJson);
    registerFactory("SetClipLeadFrames", SetClipLeadFramesCommand::fromJson);
    registerFactory("RippleInsertTime", RippleInsertTimeCommand::fromJson);
    registerFactory("RippleDeleteTime", RippleDeleteTimeCommand::fromJson);

    // Section commands (Phase B refactor — break-points + Locked playback)
    registerFactory("AddSectionBreak", AddSectionBreakCommand::fromJson);
    registerFactory("RemoveSectionBreak", RemoveSectionBreakCommand::fromJson);
    registerFactory("EditSectionBreak", EditSectionBreakCommand::fromJson);
    registerFactory("SectionGo", SectionGoCommand::fromJson);
    registerFactory("SetClipSectionBehavior", SetClipSectionBehaviorCommand::fromJson);
    registerFactory("AddSection", AddSectionCommand::fromJson);  // legacy alias (emits 2 breaks)
    registerFactory("AssertSectionCount", AssertSectionCountCommand::fromJson);
    registerFactory("AssertPlayheadAtFrame", AssertPlayheadAtFrameCommand::fromJson);
    registerFactory("AssertPlaybackState", AssertPlaybackStateCommand::fromJson);
    registerFactory("AssertKeyframeInterpolation", AssertKeyframeInterpolationCommand::fromJson);
    registerFactory("AssertClipMediaFrame", AssertClipMediaFrameCommand::fromJson);
    registerFactory("AssertClipPresentedFrame", AssertClipPresentedFrameCommand::fromJson);
    registerFactory("LogClipPlayback", LogClipPlaybackCommand::fromJson);
    registerFactory("AssertClipFadeMultiplier", AssertClipFadeMultiplierCommand::fromJson);
    registerFactory("AssertRemoteRenderOpacity", AssertRemoteRenderOpacityCommand::fromJson);

    // Cue tag commands (Phase A — numbered timeline markers)
    registerFactory("FireCue", FireCueCommand::fromJson);
    registerFactory("ArmCue", ArmCueCommand::fromJson);

    // DMX commands (#13)
    registerFactory("SetDmxOut", SetDmxOutCommand::fromJson);
    registerFactory("SetDmxMappingsJson", SetDmxMappingsJsonCommand::fromJson);
    registerFactory("SetOscMappingsJson", SetOscMappingsJsonCommand::fromJson);
    registerFactory("AddCueAt", AddCueAtCommand::fromJson);
    registerFactory("RemoveCue", RemoveCueCommand::fromJson);
    registerFactory("EditCue", EditCueCommand::fromJson);
    registerFactory("AssertCueCount", AssertCueCountCommand::fromJson);
    registerFactory("AssertCueExists", AssertCueExistsCommand::fromJson);

    // Keyframe animation commands
    registerFactory("AddKeyframe", AddKeyframeCommand::fromJson);
    registerFactory("ClearKeyframes", ClearKeyframesCommand::fromJson);
    registerFactory("UpsertKeyframe", UpsertKeyframeCommand::fromJson);
    registerFactory("SetKeyframeInterpolation", SetKeyframeInterpolationCommand::fromJson);
    registerFactory("ClearPropertyKeyframes", ClearPropertyKeyframesCommand::fromJson);
    registerFactory("ClearEffectParamKeyframes", ClearEffectParamKeyframesCommand::fromJson);
    registerFactory("MoveKeyframes", MoveKeyframesCommand::fromJson);
    registerFactory("SetKeyframesInterpolation", SetKeyframesInterpolationCommand::fromJson);
    registerFactory("SetKeyframesValue", SetKeyframesValueCommand::fromJson);
    registerFactory("RemoveKeyframes", RemoveKeyframesCommand::fromJson);
    registerFactory("MoveKeyframe", MoveKeyframeCommand::fromJson);
    registerFactory("RemoveKeyframe", RemoveKeyframeCommand::fromJson);
    registerFactory("UpsertEffectKeyframe", UpsertEffectKeyframeCommand::fromJson);
    registerFactory("RemoveEffectKeyframe", RemoveEffectKeyframeCommand::fromJson);

    // Timeline structure commands
    registerFactory("AddTrack", AddTrackCommand::fromJson);
    registerFactory("DeleteTrack", DeleteTrackCommand::fromJson);
    registerFactory("MoveLayers", MoveLayersCommand::fromJson);

    // Screen commands
    registerFactory("AddScreen", AddScreenCommand::fromJson);
    registerFactory("SetClipTargetScreen", SetClipTargetScreenCommand::fromJson);
    registerFactory("SetContentRouting", SetContentRoutingCommand::fromJson);
    registerFactory("AssertScreenExists", AssertScreenExistsCommand::fromJson);
    registerFactory("AssertScreenCount", AssertScreenCountCommand::fromJson);
    registerFactory("AssertVideoTextureSlotsAllocated", AssertVideoTextureSlotsAllocatedCommand::fromJson);
    registerFactory("AssertVideoTextureRebuilds", AssertVideoTextureRebuildsCommand::fromJson);
    registerFactory("HoldProgram", HoldProgramCommand::holdFromJson);
    registerFactory("TakeProgram", HoldProgramCommand::takeFromJson);
    registerFactory("DropProgram", DropProgramCommand::fromJson);
    registerFactory("ShowPreview", ShowPreviewCommand::fromJson);
    registerFactory("AssertProgramHeld", AssertProgramHeldCommand::fromJson);
    registerFactory("AssertPipelinesBuiltWhileDrawing", AssertPipelinesBuiltWhileDrawingCommand::fromJson);
    registerFactory("SetInputColorSpace", SetInputColorSpaceCommand::fromJson);
    registerFactory("AssertVideoTextureStaleGenerationSkips", AssertVideoTextureStaleGenerationSkipsCommand::fromJson);
    registerFactory("AssertFrameCached", AssertFrameCachedCommand::fromJson);
    registerFactory("SetFrameCacheBudget", SetFrameCacheBudgetCommand::fromJson);
    registerFactory("AssertFrameCacheBudgetOK", AssertFrameCacheBudgetOKCommand::fromJson);

    // Output / display assignment commands (B2 — multi-display stress test)
    registerFactory("EnumerateDisplays",     EnumerateDisplaysCommand::fromJson);
    registerFactory("AssignScreenToDisplay", AssignScreenToDisplayCommand::fromJson);
    registerFactory("SetOutputEnabled",      SetOutputEnabledCommand::fromJson);

    // UI commands
    registerFactory("SelectTab", SelectTabCommand::fromJson);
    registerFactory("SelectClip", SelectClipCommand::fromJson);

    // Stage 3c: show-thread health gate
    registerFactory("StallEditor", StallEditorCommand::fromJson);
    registerFactory("HoldTitleBar", TitleBarCommand::fromJson);
    registerFactory("AssertFramesWhileTitleBarHeld", TitleBarCommand::fromJson);
    registerFactory("StallShow", StallShowCommand::fromJson);
    registerFactory("AssertSignalsSent", AssertSignalsSentCommand::fromJson);
    registerFactory("AssertOutputIndices", AssertOutputIndicesCommand::fromJson);
    registerFactory("AssertShowFrameCountAtLeast", AssertShowFrameCountAtLeastCommand::fromJson);
    registerFactory("MarkShowFrameCount", MarkShowFrameCountCommand::fromJson);
    registerFactory("AssertShowFrameCountAdvancedBy", AssertShowFrameCountAdvancedByCommand::fromJson);

    // Mesh upload pacing gate
    registerFactory("AddSyntheticModel", AddSyntheticModelCommand::fromJson);
    registerFactory("AssertMeshUploadCount", AssertMeshUploadCountCommand::fromJson);
    // Projector mesh path / show-thread mesh store (ADR-0014)
    registerFactory("AddProjectorOutput", AddProjectorOutputCommand::fromJson);
    registerFactory("ReloadModelMesh", ReloadModelMeshCommand::fromJson);
    registerFactory("ReopenProjectViaLauncher", ReopenProjectViaLauncherCommand::fromJson);
    registerFactory("DeleteModel", DeleteModelCommand::fromJson);
    registerFactory("AssertShowMeshState", AssertShowMeshStateCommand::fromJson);

    // Per-layer effects (issue #54)
    registerFactory("AddEffect", AddEffectCommand::fromJson);
    registerFactory("RemoveEffect", RemoveEffectCommand::fromJson);
    registerFactory("SetScaleLock", SetScaleLockCommand::fromJson);
    registerFactory("SetClipScale", SetClipScaleCommand::fromJson);
    registerFactory("SetEffectEnabled", SetEffectEnabledCommand::fromJson);
    registerFactory("SetEffectFloatParam", SetEffectFloatParamCommand::fromJson);
    registerFactory("SetEffectParam", SetEffectParamCommand::fromJson);
    registerFactory("AssertEffectKeyframeCount", AssertEffectKeyframeCountCommand::fromJson);
    registerFactory("ConnectEffect", ConnectEffectCommand::fromJson);
    registerFactory("DisconnectEffect", DisconnectEffectCommand::fromJson);
    registerFactory("SetEffectGraphTopology", SetEffectGraphTopologyCommand::fromJson);
    registerFactory("ReorderEffect", ReorderEffectCommand::fromJson);

    // Object Animation Layer commands (Phase 3.3 + 3.4)
    registerFactory("CreateObjectAnimationLayer", CreateObjectAnimationLayerCommand::fromJson);
    registerFactory("AssertObjectAnimationOutput", AssertObjectAnimationOutputCommand::fromJson);
    registerFactory("AssertScreenSnapshot", AssertScreenSnapshotCommand::fromJson);

    // Generative layer commands
    registerFactory("CreateMuncherLayer", CreateMuncherLayerCommand::fromJson);
    registerFactory("CreateTextLayer", CreateTextLayerCommand::fromJson);
    registerFactory("AssertLayerProperties", AssertLayerPropertiesCommand::fromJson);
    registerFactory("CreateClipLayer", CreateClipLayerCommand::fromJson);
    registerFactory("SetTimelineDuration", SetTimelineDurationCommand::fromJson);
    registerFactory("CreateSolidLayer", CreateSolidLayerCommand::fromJson);
    registerFactory("SetSolidColor", SetSolidColorCommand::fromJson);

    // Generative layer property commands
    registerFactory("SetGenerativeRenderSize", SetGenerativeRenderSizeCommand::fromJson);

    // Text layer property commands
    registerFactory("SetTextContent",   SetTextContentCommand::fromJson);
    registerFactory("SetTextFont",      SetTextFontCommand::fromJson);
    registerFactory("SetTextFontSize",  SetTextFontSizeCommand::fromJson);
    registerFactory("SetTextColor",     SetTextColorCommand::fromJson);
    registerFactory("SetTextAlignment", SetTextAlignmentCommand::fromJson);
    registerFactory("SetTextBold",      SetTextBoldCommand::fromJson);
    registerFactory("SetTextItalic",    SetTextItalicCommand::fromJson);

    // Audio commands
    registerFactory("SetAudioSourceGain", SetAudioSourceGainCommand::fromJson);
    registerFactory("SetAudioSourceMute", SetAudioSourceMuteCommand::fromJson);
    registerFactory("SetAudioSourceSolo", SetAudioSourceSoloCommand::fromJson);
    registerFactory("SetMasterGain",      SetMasterGainCommand::fromJson);
    registerFactory("SetMasterMute",      SetMasterMuteCommand::fromJson);

    // Audio capture commands (integration tests)
    registerFactory("SetAudioDevicePresent",       SetAudioDevicePresentCommand::fromJson);
    registerFactory("ClearAudioCapture",           ClearAudioCaptureCommand::fromJson);
    registerFactory("AssertAudioCaptureRms",       AssertAudioCaptureRmsCommand::fromJson);
    registerFactory("AssertAudioCaptureGoertzel",  AssertAudioCaptureGoertzelCommand::fromJson);
    registerFactory("AssertAudioWorkerSeekFrame",  AssertAudioWorkerSeekFrameCommand::fromJson);
    registerFactory("AssertAudioWorkerSeekCountAtMost", AssertAudioWorkerSeekCountAtMostCommand::fromJson);

    // Input bus commands
    registerFactory("SetInputChannel", SetInputChannelCommand::fromJson);

    // Script utility commands
    registerFactory("Undo", UndoCommand::fromJson);
    registerFactory("Redo", RedoCommand::fromJson);
    registerFactory("AssertLayerPlacement", AssertLayerPlacementCommand::fromJson);
    registerFactory("AssertTrackLayerCount", AssertTrackLayerCountCommand::fromJson);
    registerFactory("AssertKeyframeCount", AssertKeyframeCountCommand::fromJson);
    registerFactory("AssertTextLayerState", AssertTextLayerStateCommand::fromJson);
    registerFactory("SetTextLayerProperties", SetTextLayerPropertiesCommand::fromJson);

    // Signal Output Layer commands (Phase 3 + Phase 8).
    registerFactory("CreateSignalLayer",      CreateSignalLayerCommand::fromJson);
    registerFactory("SetSignalMode",          SetSignalModeCommand::fromJson);
    registerFactory("SetSignalAddress",       SetSignalAddressCommand::fromJson);
    registerFactory("SetSignalArgs",          SetSignalArgsCommand::fromJson);
    registerFactory("SetSignalValueSource",   SetSignalValueSourceCommand::fromJson);
    registerFactory("SetSignalMapping",       SetSignalMappingCommand::fromJson);

    // Signal output diagnostic (Phase 2 transport prover).
    // Posts a hard-coded SignalEmit through Engine::postSignalEmit so the
    // osc-sender loopback can be exercised from a headless script.
    registerFactory("TestSignalEmit", TestSignalEmitCommand::fromJson);

    // Precomp commands (ADR-0029).
    registerFactory("CreatePrecompDefinition",      CreatePrecompDefinitionCommand::fromJson);
    registerFactory("DeletePrecompDefinition",      DeletePrecompDefinitionCommand::fromJson);
    registerFactory("SetPrecompDefinition",         SetPrecompDefinitionCommand::fromJson);
    registerFactory("CreatePrecompInstance",        CreatePrecompInstanceCommand::fromJson);
    registerFactory("SetPrecompInstance",           SetPrecompInstanceCommand::fromJson);
    registerFactory("OpenPrecompTab",               OpenPrecompTabCommand::fromJson);
    registerFactory("AssertPrecompTabs",            AssertPrecompTabsCommand::fromJson);
    registerFactory("AssertPrecompDefinitionCount", AssertPrecompDefinitionCountCommand::fromJson);
    registerFactory("AssertPrecompInstance",        AssertPrecompInstanceCommand::fromJson);
}

CommandPtr CommandDispatcher::createFromJson(const nlohmann::json& json) {
    if (!json.contains("type") || !json["type"].is_string()) {
        std::cerr << "Command JSON missing 'type' field" << std::endl;
        return nullptr;
    }

    std::string typeName = json["type"].get<std::string>();
    auto it = m_factories.find(typeName);
    if (it == m_factories.end()) {
        std::cerr << "Unknown command type: " << typeName << std::endl;
        return nullptr;
    }

    auto command = it->second(json);
    if (command && json.contains("precomp")) command->setPrecomp(json.value("precomp", ""));
    return command;
}

bool CommandDispatcher::loadScript(const std::string& filepath) {
    std::cout << "[Script] Loading: " << filepath << std::endl;

    // Read file
    std::ifstream file(filepath);
    if (!file.is_open()) {
        std::cerr << "[Script] Failed to open: " << filepath << std::endl;
        return false;
    }

    nlohmann::json scriptJson;
    try {
        file >> scriptJson;
    } catch (const nlohmann::json::parse_error& e) {
        std::cerr << "[Script] JSON parse error: " << e.what() << std::endl;
        return false;
    }

    if (!scriptJson.is_object()) {
        std::cerr << "[Script] Script is not a JSON object" << std::endl;
        return false;
    }

    // Check version
    int version = scriptJson.value("version", 1);
    if (version > 1) {
        std::cerr << "[Script] Unsupported script version: " << version << std::endl;
        return false;
    }

    // Get commands array
    if (!scriptJson.contains("commands") || !scriptJson["commands"].is_array()) {
        std::cerr << "[Script] Script missing 'commands' array" << std::endl;
        return false;
    }

    const auto& commands = scriptJson["commands"];

    // Reset script tracking
    m_scriptRunning = true;
    m_scriptCommandsTotal = commands.size();
    m_scriptCommandsExecuted = 0;
    m_scriptResults = {
        {"success", true},
        {"commandsExecuted", 0},
        {"errors", nlohmann::json::array()},
        {"screenshots", nlohmann::json::array()},
        {"scriptPath", filepath}
    };

    // Parse and enqueue commands
    size_t loaded = 0;
    for (const auto& cmdJson : commands) {
        CommandPtr command;
        try {
            command = createFromJson(cmdJson);
        } catch (const nlohmann::json::exception& e) {  // a value of the wrong type
            std::cerr << "[Script] " << e.what() << std::endl;
        }
        if (command) {
            {
                std::lock_guard<std::mutex> lock(m_queueMutex);
                m_scriptQueue.push_back(std::move(command));
            }
            loaded++;
        } else {
            std::cerr << "[Script] Failed to parse command: " << cmdJson.dump() << std::endl;
            addErrorToResults("Failed to parse command: " + cmdJson.dump());
        }
    }

    std::cout << "[Script] Loaded " << loaded << "/" << commands.size() << " commands" << std::endl;
    return loaded > 0;
}

nlohmann::json CommandDispatcher::getRecordedCommands() const {
    nlohmann::json result = {
        {"version", 1},
        {"commands", nlohmann::json::array()}
    };

    for (const auto& cmd : m_recordedCommands) {
        result["commands"].push_back(cmd);
    }

    return result;
}

void CommandDispatcher::clearRecording() {
    m_recordedCommands.clear();
}

size_t CommandDispatcher::getPendingCount() const {
    std::lock_guard<std::mutex> lock(m_queueMutex);
    return m_commandQueue.size() + m_scriptQueue.size();
}

void CommandDispatcher::finishScript() {
    m_scriptRunning = false;
    std::lock_guard<std::mutex> lock(m_resultsMutex);
    m_scriptResults["commandsExecuted"] = m_scriptCommandsExecuted.load();

    // Check if there were any errors
    if (!m_scriptResults["errors"].empty()) {
        m_scriptResults["success"] = false;
    }

    std::cout << "[Script] Finished. Executed " << m_scriptCommandsExecuted
              << "/" << m_scriptCommandsTotal << " commands" << std::endl;

    writeScriptResults();
}

void CommandDispatcher::addScreenshotToResults(const std::string& path) {
    std::lock_guard<std::mutex> lock(m_resultsMutex);
    m_scriptResults["screenshots"].push_back(path);
}

void CommandDispatcher::addErrorToResults(const std::string& error) {
    std::lock_guard<std::mutex> lock(m_resultsMutex);
    m_scriptResults["errors"].push_back(error);
    m_scriptResults["success"] = false;
}

bool CommandDispatcher::undo(Engine& engine) {
    while (!m_undoStack.empty() && m_undoStack.back()->targetGone(engine)) m_undoStack.pop_back();
    if (m_undoStack.empty()) {
        std::cout << "[Undo] Nothing to undo" << std::endl;
        return false;
    }

    auto cmd = std::move(m_undoStack.back());
    m_undoStack.pop_back();

    std::cout << "[Undo] " << cmd->getDescription() << std::endl;
    const bool ok = apply(engine, *cmd, /*redo=*/false);
    if (ok) {
        remember(cmd, false);
        m_redoStack.push_back(std::move(cmd));
    }
    // On failure drop the command — pushing a failed undo back onto the
    // undo stack invites an infinite Ctrl+Z loop with no progress.
    return ok;
}

bool CommandDispatcher::redo(Engine& engine) {
    while (!m_redoStack.empty() && m_redoStack.back()->targetGone(engine)) m_redoStack.pop_back();
    if (m_redoStack.empty()) {
        std::cout << "[Redo] Nothing to redo" << std::endl;
        return false;
    }

    auto cmd = std::move(m_redoStack.back());
    m_redoStack.pop_back();

    std::cout << "[Redo] " << cmd->getDescription() << std::endl;
    const bool ok = apply(engine, *cmd, /*redo=*/true);
    if (ok) {
        remember(cmd, true);
        m_undoStack.push_back(std::move(cmd));
    }
    return ok;
}

bool CommandDispatcher::canUndo(Engine& engine) const {
    return std::any_of(m_undoStack.begin(), m_undoStack.end(),
                       [&](const auto& step) { return !step->targetGone(engine); });
}

bool CommandDispatcher::canRedo(Engine& engine) const {
    return std::any_of(m_redoStack.begin(), m_redoStack.end(),
                       [&](const auto& step) { return !step->targetGone(engine); });
}

void CommandDispatcher::clearHistory() {
    m_undoStack.clear();
    m_redoStack.clear();
    m_hold.reset();
}

bool CommandDispatcher::apply(Engine& engine, UndoableCommand& step, bool redo) {
    try {
        return runOnItsTimeline(engine, step,
                                [&] { return redo ? step.redo(engine) : step.undo(engine); });
    } catch (const std::exception& e) {
        std::cerr << (redo ? "[Redo]" : "[Undo]") << " Exception: " << e.what() << std::endl;
        return false;
    }
}

namespace {

// Not held: these act on the outputs at once, also during a hold.
bool isLive(Engine& engine, const Command& command) {
    if (const auto* edit = dynamic_cast<const EditPropertiesCommand*>(&command)) {
        return edit->editsStage(engine);
    }
    static const std::unordered_set<std::string_view> kLive{
        "EditStage", "AssignScreenToDisplay", "SetOutputEnabled", "DeleteModel",
        "SetMasterGain", "SetMasterMute", "SetDmxMappingsJson", "SetOscMappingsJson"};
    return kLive.contains(command.getTypeName());
}

} // namespace

/** What dropHeldChanges() took back. Undo does it all again, in a hold like then. */
class CommandDispatcher::DroppedChanges : public UndoableCommand {
public:
    DroppedChanges(CommandDispatcher& dispatcher, std::vector<Change> changes,
                   std::deque<Step> undoStack)
        : m_dispatcher(dispatcher), m_changes(std::move(changes)),
          m_otherStack(std::move(undoStack)) {}

    // It has happened, see dropHeldChanges().
    bool execute(Engine&) override { return true; }

    bool undo(Engine& engine) override {
        std::deque<Step> stack = m_dispatcher.m_undoStack;
        // Itself, when a later drop undoes it: it would never be freed.
        std::erase_if(stack, [this](const Step& s) { return s.get() == this; });
        const bool held = m_dispatcher.m_hold.has_value() || m_dispatcher.m_dropping;
        if (!m_dispatcher.m_dropping) engine.holdProgram();
        m_holdId = held || !m_dispatcher.m_hold ? 0 : m_dispatcher.m_hold->id;
        for (const Change& c : m_changes) run(engine, c.step, c.done);
        m_dispatcher.m_undoStack = std::exchange(m_otherStack, std::move(stack));
        return true;
    }

    bool redo(Engine& engine) override {
        std::deque<Step> stack = m_dispatcher.m_undoStack;
        std::erase_if(stack, [this](const Step& s) { return s.get() == this; });
        const bool ownHold = isOwnHold();
        for (auto c = m_changes.rbegin(); c != m_changes.rend(); ++c) {
            run(engine, c->step, !c->done);
        }
        m_dispatcher.m_undoStack = std::exchange(m_otherStack, std::move(stack));
        if (ownHold) {
            m_dispatcher.endHold();
            engine.takeProgram();
        }
        return true;
    }

    /** It is in the hold that undoing it began: that hold remembers the changes one by one. */
    bool isOwnHold() const {
        return m_dispatcher.m_hold && m_dispatcher.m_hold->id == m_holdId;
    }

    const char* getTypeName() const override { return "DropChanges"; }
    nlohmann::json toJson() const override { return {{"type", "DropProgram"}}; }
    std::string getDescription() const override { return "Drop held changes"; }

private:
    void run(Engine& engine, const Step& step, bool redo) {
        if (step->targetGone(engine)) return;
        if (!m_dispatcher.apply(engine, *step, redo)) {
            std::cerr << "[Drop] failed: " << step->getDescription() << std::endl;
        }
        if (isOwnHold()) m_dispatcher.remember(step, redo);
    }

    CommandDispatcher&  m_dispatcher;
    std::vector<Change> m_changes;
    std::deque<Step>    m_otherStack;  // the undo stack on the other side of this step
    int                 m_holdId{0};   // the hold that undo() began
};

void CommandDispatcher::beginHold() {
    if (!m_hold) m_hold = Hold{++m_lastHoldId, m_undoStack, {}};
}

void CommandDispatcher::remember(const Step& step, bool done) {
    if (!m_hold) return;
    const auto* drop = dynamic_cast<const DroppedChanges*>(step.get());
    if (drop && drop->isOwnHold()) return;
    auto& changes = m_hold->changes;
    if (!changes.empty() && changes.back().step == step && changes.back().done != done) {
        changes.pop_back();
    } else {
        changes.push_back({step, done});
    }
}

void CommandDispatcher::dropHeldChanges(Engine& engine) {
    if (!m_hold) return;
    Hold hold = std::move(*m_hold);
    m_hold.reset();

    std::vector<Change> held;
    for (const Change& c : hold.changes) {
        if (!isLive(engine, *c.step)) {
            held.push_back(c);
        } else if (c.done) {
            hold.undoStack.push_back(c.step);
        } else {
            std::erase(hold.undoStack, c.step);
        }
    }
    if (!held.empty()) {
        // As if it had been done and undone: "redo" takes the changes back.
        const auto dropped =
            std::make_shared<DroppedChanges>(*this, std::move(held), std::move(hold.undoStack));
        m_dropping = true;
        dropped->redo(engine);
        m_dropping = false;
        m_undoStack.push_back(dropped);
        while (m_undoStack.size() > MAX_UNDO_DEPTH) m_undoStack.pop_front();
        m_redoStack.clear();
    }
    engine.takeProgram();
}

void CommandDispatcher::writeScriptResults() {
    const std::string resultPath = "script_result.json";

    try {
        std::ofstream file(resultPath);
        if (file.is_open()) {
            file << m_scriptResults.dump(2) << std::endl;
            std::cout << "[Script] Results written to: " << resultPath << std::endl;
        } else {
            std::cerr << "[Script] Failed to write results to: " << resultPath << std::endl;
        }
    } catch (const std::exception& e) {
        std::cerr << "[Script] Error writing results: " << e.what() << std::endl;
    }
}

} // namespace entity
