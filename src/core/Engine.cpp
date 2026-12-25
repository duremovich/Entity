#include "entity/core/Engine.hpp"
#include "entity/core/ScopeExit.hpp"
#include "entity/components/ContentRoutingAssetOps.hpp"
#include "entity/components/EffectParameters.hpp"
#include "entity/components/Effect.hpp"
#include "entity/core/FramePacer.hpp"
#include "entity/core/EnginePluginContext.hpp"
#include "entity/core/ExecutableDir.hpp"
#include "entity/core/PathUtf8.hpp"
#include "entity/uitest/UiTestHarness.hpp"
#include "entity/profile/Tracy.hpp"
#include "entity/bus/InMemoryMessageTransport.hpp"
#include "entity/bus/Message.hpp"
#include "entity/bus/Serialization.hpp"
#include "entity/director/CaptureBroker.hpp"
#include "entity/director/Director.hpp"
#include "entity/effects/EffectKindRegistry.hpp"
#include "entity/components/Precomp.hpp"
#include "entity/precomp/PrecompInstancer.hpp"
#include "entity/precomp/PrecompLibrary.hpp"
#include "entity/remote/RemoteControlStore.hpp"
#include "entity/components/RemotePatch.hpp"
#include "entity/remote/RemotePatchUtil.hpp"
#include "entity/renderer/Renderer.hpp"
#include "entity/director/PlaybackTimeAuthority.hpp"
#include "entity/director/HeldProgram.hpp"
#include "entity/director/SectionScheduler.hpp"
#include "entity/director/ShowMeshProvisioning.hpp"
#include "entity/renderer/PlaybackPresenter.hpp"
#include "entity/render/IRenderer.hpp"
#include "entity/render/IStageRenderer.hpp"
#include "entity/timeline/Timeline.hpp"
#include "entity/ui/WindowManager.hpp"
#include "entity/ui/ProjectLauncher.hpp"
#include "entity/project/RecentProjects.hpp"
#include "entity/ui/TimelineWindow.hpp"
#include "entity/ui/StageWindow.hpp"
#include "entity/ui/MediaBinWindow.hpp"
#include "entity/ui/EffectGraphWindow.hpp"
#include "entity/ui/PropertyWindow.hpp"
#include "entity/ui/ContentRoutingWindow.hpp"
#include "entity/ui/FeedMapEditorWindow.hpp"
#include "entity/ui/OutputsWindow.hpp"
#include "entity/ui/ModelBinWindow.hpp"
#include "entity/ui/ScreensWindow.hpp"
#include "entity/ui/PropsWindow.hpp"
#include "entity/ui/CueListWindow.hpp"
#include "entity/ui/PreviewWindow.hpp"
#include "entity/ui/ShowControlWindow.hpp"
#include "entity/ui/LayersWindow.hpp"
#include "entity/systems/TimelineSystem.hpp"
#include "entity/systems/CompositorSystem.hpp"
#include "entity/systems/AnimationSystem.hpp"
#include "entity/systems/RoutingLibrarySystem.hpp"
#include "entity/systems/TextSystem.hpp"
#include "entity/systems/GenerativeSystem.hpp"
#include "entity/systems/DecodeSystem.hpp"
#include "entity/input/InputBus.hpp"
#include "entity/media/Decoder.hpp"
#include "entity/media/DecodedFrame.hpp"
#include "entity/color/OcioManager.hpp"
#include "entity/media/FrameCache.hpp"
#include "entity/project/ProjectSerializer.hpp"
#include "entity/project/ProjectManager.hpp"
#include "entity/project/ContentScanner.hpp"
#include "entity/media/MediaProbeWorker.hpp"
#include "entity/command/CommandDispatcher.hpp"
#include "entity/command/Commands.hpp"
#include "entity/command/PrecompCommands.hpp"
#include "entity/render/OutputManager.hpp"
#include <imgui.h>
#include "entity/components/Transform.hpp"
#include "entity/components/MediaLayer.hpp"
#include "entity/components/Clip.hpp"
#include "entity/components/ClipDecodeState.hpp"
#include "entity/components/VideoTexture.hpp"
#include "entity/components/FrameBuffer.hpp"
#include "entity/components/Layer.hpp"
#include "entity/components/ObjectAnimationLayer.hpp"
#include "entity/components/SignalLayer.hpp"
#include "entity/components/EffectChainRenderTargets.hpp"
#include "entity/components/GenerativeLayer.hpp"
#include "entity/components/MunchersGameState.hpp"
#include "entity/components/SolidLayerState.hpp"
#include "entity/components/TextLayerState.hpp"
#include "entity/components/AudioSource.hpp"
#include "entity/systems/AudioSystem.hpp"
#include "entity/core/SeekSyncController.hpp"
#include "entity/director/CatalogClipMath.hpp"
#include "entity/components/AnimatedProperties.hpp"
#include "entity/components/TimelineTrack.hpp"
#include "entity/components/Screen.hpp"
#include "entity/components/Model.hpp"
#include "entity/media/ObjLoader.hpp"
#include "entity/ui/ModalLoopTicker.hpp"
#include "entity/project/MediaVersioning.hpp"
#include "entity/core/CrashLogger.hpp"
#include <GLFW/glfw3.h>
#include <cmath>

#include <iostream>
#include <limits>
#include <fstream>
#include <filesystem>
#include <cassert>
#include <algorithm>
#include <map>
#include <chrono>
#include <cstdio>
#include <thread>
#include <unordered_map>
#include <utility>
#include <nlohmann/json.hpp>

namespace entity {

namespace {

// Compute the next collision-free auto-suffix candidate under `dir` for
// a file named like `source.filename()`. Returns the original target if
// no file exists there. Caps the suffix loop at 1000 to bound the worst
// case if the dir is wildly full. Shared by media + object import flows
// and by their respective resolvePending* collision-detection paths.
std::filesystem::path nextNonCollidingPath(const std::filesystem::path& dir,
                                           const std::filesystem::path& source) {
    namespace fs = std::filesystem;
    fs::path target = dir / source.filename();
    std::error_code ec;
    if (!fs::exists(target, ec)) return target;

    const std::string stem = entity::pathToUtf8(source.stem());
    const std::string ext  = entity::pathToUtf8(source.extension());
    for (int i = 1; i < 1000; ++i) {
        fs::path candidate = dir / (stem + " (" + std::to_string(i) + ")" + ext);
        if (!fs::exists(candidate, ec)) return candidate;
    }
    return target;  // give up — caller's copy will overwrite
}

}  // namespace

// Static callback for GLFW framebuffer resize events
static void framebufferResizeCallback(GLFWwindow* window, int width, int height) {
    // Get Engine instance from GLFW window user pointer
    Engine* engine = static_cast<Engine*>(glfwGetWindowUserPointer(window));
    if (engine) {
        engine->onWindowResize(static_cast<uint32_t>(width), static_cast<uint32_t>(height));
    }
}

// Static callback for GLFW key events
static void keyCallback(GLFWwindow* window, int key, int scancode, int action, int mods) {
    // Get Engine instance from GLFW window user pointer
    Engine* engine = static_cast<Engine*>(glfwGetWindowUserPointer(window));
    if (engine) {
        engine->onKeyEvent(key, scancode, action, mods);
    }
}

Engine::Engine() {
    // Constructor
}

Engine::~Engine() {
    shutdown();
}

Result Engine::initialize(uint32_t windowWidth, uint32_t windowHeight, const char* windowTitle, bool headless) {
    if (m_initialized) {
        std::cerr << "Engine already initialized!" << std::endl;
        return Result::Failure;
    }

    std::cout << "Initializing Entity Media Server Engine..." << std::endl;

    m_windowWidth = windowWidth;
    m_windowHeight = windowHeight;

    // Initialize GLFW
    if (!glfwInit()) {
        std::cerr << "Failed to initialize GLFW!" << std::endl;
        return Result::Failure;
    }

    // Create window (no OpenGL context)
    glfwWindowHint(GLFW_CLIENT_API, GLFW_NO_API);
    glfwWindowHint(GLFW_RESIZABLE, GLFW_TRUE);
    if (headless) {
        glfwWindowHint(GLFW_VISIBLE, GLFW_FALSE);
        // Windows limits a window with a border to the size of the desktop. UI tests
        // must get the same layout on a CI runner with a 1024x768 display.
        glfwWindowHint(GLFW_DECORATED, GLFW_FALSE);
        std::cout << "  Headless mode: window hidden" << std::endl;
    }

    m_window = glfwCreateWindow(
        static_cast<int>(windowWidth),
        static_cast<int>(windowHeight),
        windowTitle,
        nullptr,
        nullptr
    );

    if (!m_window) {
        std::cerr << "Failed to create GLFW window!" << std::endl;
        glfwTerminate();
        return Result::Failure;
    }

    int createdWidth = 0, createdHeight = 0;
    glfwGetWindowSize(m_window, &createdWidth, &createdHeight);
    std::cout << "  Window created: " << createdWidth << "x" << createdHeight << std::endl;

    // Set window user pointer to this Engine instance for callbacks
    glfwSetWindowUserPointer(m_window, this);

    // Set framebuffer resize callback
    glfwSetFramebufferSizeCallback(m_window, framebufferResizeCallback);

    // Set keyboard input callback
    glfwSetKeyCallback(m_window, keyCallback);

    // Nudge the window size to force GLFW to fire its size/framebuffer
    // callbacks once before ImGui starts rendering. On Windows with display
    // scaling != 100%, the very first frame after window creation can land
    // with stale sizes — ImGui's DisplaySize hasn't yet caught up to the
    // DPI-scaled framebuffer, so mouse coords and rendering disagree until
    // the user manually resizes the window. The nudge below fires the
    // necessary callbacks immediately.
    if (!headless) {
        int nw, nh;
        glfwGetWindowSize(m_window, &nw, &nh);
        glfwSetWindowSize(m_window, nw + 1, nh);
        glfwSetWindowSize(m_window, nw, nh);
    }

    // Load machine-global settings up front -- the Renderer service sizes
    // its FrameCache from m_settings.frameCacheBytes, and the Preferences
    // dialog (wired below) reads the loaded values to populate its initial
    // state.
    m_settings = loadSettings();
    publishActiveSettings(m_settings);
    std::cout << "  Settings loaded: frameCacheBytes="
              << (m_settings.frameCacheBytes / (1024ull * 1024ull)) << " MiB"
              << " from " << reinterpret_cast<const char*>(settingsPath().u8string().c_str())
              << std::endl;

    // Phase D entry: Renderer service owns the GPU stack -- D3D12Renderer,
    // OutputManager, FrameCache, OcioManager, CompositorSystem,
    // DecodeSystem, TestSystem. Construction order inside mirrors what
    // Engine used to do step-by-step.
    m_rendererService = std::make_unique<Renderer>(m_registry, m_sceneState);
    if (Result r = m_rendererService->initialize(m_window, windowWidth, windowHeight,
                                                 static_cast<size_t>(m_settings.frameCacheBytes));
        r != Result::Success) {
        std::cerr << "Failed to initialize Renderer service!" << std::endl;
        return r;
    }
    m_renderer       = m_rendererService->getRenderer();
    m_outputManager  = m_rendererService->getOutputManager();
    m_frameCache     = m_rendererService->getFrameCache();
    m_ocioManager    = m_rendererService->getOcioManager();
    m_decodeSystem   = m_rendererService->getDecodeSystem();
    std::cout << "  Renderer service initialized (D3D12 + OutputManager + "
                 "FrameCache + OcioManager + Compositor + Decode)" << std::endl;

#if defined(ENTITY_ENABLE_UI_TESTS)
    // UI test harness binds the ImGui Test Engine to the context the
    // renderer just created. Editor thread; before any ImGui frame runs.
    m_uiTestHarness = std::make_unique<UiTestHarness>();
    m_uiTestHarness->initialize(*this);
#endif

    // Headless runs (integration tests / CI) fast-exit the process the moment
    // device-loss is detected, right after the crash record is written —
    // shutting down against a removed device blocks in the driver, eats the
    // ctest timeout, and cascades the wedge into the next test (issue #69).
    // Interactive runs keep the normal path: autosave + recovery relaunch.
    if (headless) {
        m_renderer->setExitProcessOnDeviceLost(true);
    }

    // GPU mesh lifecycle: deferred-free on model destruction.
    m_registry.on_destroy<Model>().connect<&Engine::onModelDestroyed>(this);

    // GPU video texture lifecycle: deferred-free on clip/VideoTexture destruction.
    // The observer fires on the editor thread before the component is erased;
    // the slot is placed onto D3D12Renderer's deferred-free queue and released
    // by the show thread at the next beginShowFrame (after its fence wait).
    m_registry.on_destroy<VideoTexture>().connect<&Engine::onVideoTextureDestroyed>(this);

    // A deleted layer gives its remote-control slot (and id) back.
    m_registry.on_destroy<RemotePatch>().connect<&Engine::onRemotePatchDestroyed>(this);

    // Phase D entry: Director owns Timeline, ProjectManager,
    // TranscodeManager, CommandDispatcher, AnimationSystem,
    // PlaybackTimeAuthority. Constructed here -- after the renderer (so
    // ProjectManager::initialize can route through it for Screen
    // render-target allocation). The raw shortcuts below let existing
    // Engine code continue to use m_timeline / m_projectManager /
    // m_transcodeManager / m_commandDispatcher / m_animationSystem /
    // m_timeAuthority unchanged.
    m_director = std::make_unique<Director>(m_registry, m_sceneState, m_renderer);
    m_timeline          = m_director->getTimeline();
    m_projectManager    = m_director->getProjectManager();
    m_transcodeManager  = m_director->getTranscodeManager();
    m_commandDispatcher = m_director->getCommandDispatcher();
    m_animationSystem   = m_director->getAnimationSystem();
    m_generativeSystem  = m_director->getGenerativeSystem();
    m_routingLibrarySystem = m_director->getRoutingLibrarySystem();
    m_textSystem           = m_director->getTextSystem();
    m_timeAuthority     = m_director->getTimeAuthority();
    m_sectionScheduler  = m_director->getSectionScheduler();

    // Live remote-control value plane (ADR-0028). Any-thread writes via
    // plugin-api seam; show-thread reads are indexed atomics, no locks.
    m_remoteControlStore = std::make_unique<remote::RemoteControlStore>();

    // Precomp definition library (ADR-0029). Definition Timelines share
    // m_registry and are never handed to playback systems.
    m_precompLibrary = std::make_unique<PrecompLibrary>(m_registry);
    m_precompLibrary->setRemovingCallback([this](const std::string& id) {
        if (id == m_openPrecomp && m_propertyWindow) m_propertyWindow->discardEdit();
        closePrecompTab(id);
    });
    m_commandDispatcher->setNotInPrecompCallback([this] {
        m_notices.post(NoticeCenter::Severity::Info, NoticeCenter::Presentation::Toast,
                       "Not in a precomp",
                       "A precomp holds clips, text and solids. Section breaks, cues and other "
                       "kinds of layers go on the main timeline.",
                       "precomp-main-only");
    });
    m_precompInstancer = std::make_unique<PrecompInstancer>(
        m_registry, *m_precompLibrary,
        [this](entt::entity copy, const std::string& filepath) { onClipCreated(copy, filepath); });

    // Per-layer effects registry (issue #54). Built once at startup with
    // the engine-shipped effect catalog; pointers propagated to both the
    // editor-side bake (PlaybackTimeAuthority) and the show-side renderer
    // (D3D12Renderer PSO cache).
    m_effectKindRegistry = std::make_unique<effects::EffectKindRegistry>();
    m_effectKindRegistry->registerBuiltins();
    if (m_timeAuthority) {
        m_timeAuthority->setEffectKindRegistry(m_effectKindRegistry.get());
        m_timeAuthority->setRemoteControlStore(m_remoteControlStore.get());
    }
    if (m_textSystem) {
        m_textSystem->setRemoteControlStore(m_remoteControlStore.get());
    }
    if (m_animationSystem) {
        m_animationSystem->setEffectKindRegistry(m_effectKindRegistry.get());
    }
    if (m_renderer) {
        m_renderer->setEffectKindRegistry(m_effectKindRegistry.get());
    }
    if (m_projectManager) {
        // v29 serialization writes stable kind IDs + param names through
        // the registry (ProjectSerializer reads it off ProjectManager).
        m_projectManager->setEffectKindRegistry(m_effectKindRegistry.get());
        m_projectManager->setPrecompLibrary(m_precompLibrary.get());
    }

    // Cross-system input channel bus. Constructed here (before any plugin
    // worker spins up that might write to it) and handed to systems +
    // plugins that need it. Plugins access it via EnginePluginContext
    // (future hook); the editor keyboard handler and SetInputChannel
    // command write to it directly.
    m_inputBus = std::make_unique<InputBus>();
    if (m_generativeSystem) {
        m_generativeSystem->setInputBus(m_inputBus.get());
    }
    std::cout << "  Director initialized (Timeline + ProjectManager + "
                 "TranscodeManager + CommandDispatcher + AnimationSystem + "
                 "PlaybackTimeAuthority)" << std::endl;

    if (auto* compositor = m_rendererService->getCompositorSystem()) {
        compositor->setDebugLogging(false);
    }
    if (m_decodeSystem) {
        m_decodeSystem->setTimeline(m_timeline);
    }

    // PlaybackPresenter (Renderer side, owned by Renderer service)
    // consumes a `bus::RenderFrame` per tick -- playState arrives on the
    // message body, so no Timeline pointer is wired here.
    m_playbackPresenter = m_rendererService->getPlaybackPresenter();

    // Phase D entry, subtask 8: Director->Renderer per-tick state-snapshot
    // travels through this transport. In-process today; Phase E swaps the
    // implementation without touching the wire format.
    m_transport = std::make_unique<bus::InMemoryMessageTransport>();

    // Wire transport into CompositorSystem so it can post ScreenRenderTargetAllocated
    // R2D replies from the show thread instead of writing the registry directly.
    if (auto* compositor = m_rendererService->getCompositorSystem()) {
        compositor->setTransport(m_transport.get());
    }

    // Wire transport into OutputManager so assignDisplay routes swap-chain
    // teardown/rebuild through the show thread (SetOutputEnabled D2R), avoiding
    // TDR from calling destroyOutputWindow on the editor thread mid-frame.
    if (m_outputManager) {
        m_outputManager->setTransport(m_transport.get());
    }

    // Phase D entry, subtask 7: capture-command request/reply broker on
    // the Director side needs both the transport (to publish requests)
    // and the dispatcher (to resolve script-results). Dispatcher is wired
    // inside Director's ctor; transport is wired here, after the
    // transport instance exists.
    if (auto* broker = m_director->getCaptureBroker()) {
        broker->setTransport(m_transport.get());
    }

    // Background HAP transcoder cache dir gets set lazily via
    // updateTranscodeCacheDir() when a project path is established.
    updateTranscodeCacheDir();

    // Runtime resources for layers that appear by split / duplicate / paste /
    // undo / redo.
    m_timeline->setClipCreatedCallback([this](entt::entity layer, const std::string& filepath) {
        m_registry.remove<PrecompMember>(layer);  // copied out of a precomp
        if (!filepath.empty()) onClipCreated(layer, filepath);
        if (m_registry.all_of<RemotePatch>(layer)) {
            bindRemotePatch(layer);
            // The copy exists either way; it just can't be patched.
            if (m_registry.get<RemotePatch>(layer).storeSlot < 0) {
                m_registry.remove<RemotePatch>(layer);
            }
        }
    });

    // Initialize window manager
    m_windowManager = std::make_unique<WindowManager>();
    m_windowManager->initialize();

    // Load named workspaces from disk and take over ImGui ini handling
    // before any window registration. ImGui auto-loads ini on the first
    // frame; loadWorkspaces() disables that and points us at workspaces.json
    // instead. Active-workspace activation runs further down once windows
    // are registered.
    m_windowManager->loadWorkspaces(/*takeOverOldLayout=*/!headless);
    m_windowManager->setActiveWorkspaceChangedCallback(
        [this](const std::string& name) {
            if (m_settings.activeWorkspace == name) return;
            m_settings.activeWorkspace = name;
            if (!saveSettings(m_settings)) {
                std::cerr << "[Engine] Could not persist activeWorkspace to settings.json"
                          << std::endl;
            }
        });

    // Lend OcioManager to the Preferences dialog so its Color section can
    // populate color-space / display / view dropdowns from the active OCIO
    // config. Renderer service owns OcioManager -- it outlives the
    // WindowManager.
    if (m_ocioManager) {
        m_windowManager->setOcioManager(m_ocioManager);
    }

    // Set up video file callback
    m_windowManager->setVideoFileCallback([this](const std::string& filePath) {
        this->onVideoFileSelected(filePath);
    });

    // Set up project save/load callbacks
    m_windowManager->setSaveProjectCallback([this]() {
        this->saveProjectInteractive();
    });
    m_windowManager->setSaveProjectAsCallback([this]() {
        this->saveProjectAsInteractive();
    });
    m_windowManager->setOpenProjectCallback([this](const std::string& filePath) {
        this->confirmUnsavedChanges([this, filePath] { loadProject(filePath); });
    });

    m_windowManager->setStageEditing(&m_registry, [this](StageEdit edit) {
        m_commandDispatcher->enqueue(std::make_unique<EditStageCommand>(std::move(edit)));
    });

    // ADR-0009 — File > Close Project. Disabled when no project is open
    // (PM has no path) so the menu item is honest about what it does.
    m_windowManager->setCanCloseProjectCallback([this]() {
        return m_projectManager && !m_projectManager->projectPath().empty();
    });
    m_windowManager->setCloseProjectCallback([this]() {
        this->confirmUnsavedChanges([this] { closeProject(); });
    });

    // Set up exit callback
    m_windowManager->setExitCallback([this]() {
        this->confirmUnsavedChanges([this] { requestExit(); });
    });

    // Set up run script callback
    m_windowManager->setRunScriptCallback([this](const std::string& filePath) {
        this->runScript(filePath);
    });

    // ADR-0009 — File > Collect Linked Media...
    m_windowManager->setCanCollectMediaCallback([this]() {
        return countLinkedEntries() > 0;
    });
    m_windowManager->setCollectMediaCallback([this]() {
        const int n = collectLinkedIntoProject();
        std::cout << "[Engine] Collect ran: " << n << " entries collected." << std::endl;
    });

    // ADR-0009 — File > Save Project As Bundle... (modal in WindowManager).
    m_windowManager->setCurrentProjectInfoCallback([this]() {
        std::string parent, name;
        if (m_projectManager && !m_projectManager->projectPath().empty()) {
            const auto& p = m_projectManager->projectPath();
            parent = entity::pathToUtf8(p.parent_path().parent_path());  // grandparent (the bundle's typical parentDir)
            name   = entity::pathToUtf8(p.parent_path().filename());     // current root dir name
        }
        return std::make_pair(parent, name);
    });
    m_windowManager->setSaveBundleCallback(
        [this](const std::string& parentDir, const std::string& name,
               std::string* errorOut) -> bool {
            if (!m_projectManager) {
                if (errorOut) *errorOut = "Project subsystem not initialized.";
                return false;
            }
            syncAudioMasterForSave();
            if (!m_projectManager->saveAsBundle(parentDir, name)) {
                if (errorOut) {
                    const std::string& why = m_projectManager->lastSaveError();
                    *errorOut = why.empty()
                        ? "Bundle save failed (see console for details)."
                        : "Bundle save failed: " + why;
                }
                return false;
            }
            markProjectSaved();
            onProjectMoved();
            // Touch Recent so the bundled copy shows up in the launcher's
            // Recent panel — it's the new "current project" the editor is
            // working in.
            if (m_recentProjects) {
                m_recentProjects->touch(entity::pathToUtf8(m_projectManager->projectPath()));
                m_recentProjects->save();
            }
            return true;
        });

    // ADR-0009 — File > Rebuild Project Structure / Find Missing Media...
    m_windowManager->setRebuildStructureCallback([this]() {
        return rebuildProjectStructure();
    });
    m_windowManager->setFindMissingMediaCallback([this](const std::string& dir) {
        return findMissingMedia(dir);
    });

    // Register windows with window manager
    auto mediaBin = std::make_unique<MediaBinWindow>(this);
    mediaBin->setFindMissingMediaCallback([wm = m_windowManager.get()] { wm->pickFolderAndFindMissingMedia(); });
    m_windowManager->registerWindow(std::move(mediaBin));

    // Create and configure TimelineWindow
    auto timelineWindow = std::make_unique<TimelineWindow>(m_timeline);
    m_timelineWindow = timelineWindow.get();
    m_timelineWindow->setEngine(this);
    // For the main timeline and for every precomp tab.
    m_setUpTimelineWidget = [this](TimelineWidget& widget) {
        TimelineWidget* timelineWidget = &widget;
        // Set up callback for media dropped onto timeline tracks
        // Drops are commands, so that undo takes the new layer off again.
        const auto create = [this]<class C>(std::unique_ptr<C> command) {
            command->selectCreated();
            m_commandDispatcher->enqueue(std::move(command));
        };
        timelineWidget->setMediaDropCallback([this](const std::string& filepath, int trackIndex, Timecode position) {
            m_commandDispatcher->enqueue(
                std::make_unique<ImportVideoCommand>(filepath, trackIndex, position));
        });
        timelineWidget->setOALayerDropCallback([this, create](int trackIndex, FrameNumber startFrame, FrameNumber duration) {
            // Drive what is selected on the Stage: "select the thing I want to
            // animate, then drop an OA layer for it."
            entt::entity target = m_timeline->getSelectedScreen();
            if (!m_registry.valid(target) || !m_registry.all_of<Screen>(target)) {
                target = m_timeline->getSelectedProp();
            }
            auto command = std::make_unique<CreateObjectAnimationLayerCommand>(trackIndex, startFrame, duration);
            command->setTarget(target);
            create(std::move(command));
        });
        timelineWidget->setClipLayerDropCallback([create](int trackIndex, FrameNumber startFrame, FrameNumber duration) {
            create(std::make_unique<CreateClipLayerCommand>(trackIndex, startFrame, duration));
        });
        timelineWidget->setGenerativeLayerDropCallback([create](int trackIndex, FrameNumber startFrame, FrameNumber duration) {
            create(std::make_unique<CreateMuncherLayerCommand>(trackIndex, startFrame, duration));
        });
        timelineWidget->setTextLayerDropCallback([create](int trackIndex, FrameNumber startFrame, FrameNumber duration) {
            create(std::make_unique<CreateTextLayerCommand>(trackIndex, startFrame, duration));
        });
        timelineWidget->setSolidLayerDropCallback([create](int trackIndex, FrameNumber startFrame, FrameNumber duration) {
            create(std::make_unique<CreateSolidLayerCommand>(trackIndex, startFrame, duration));
        });
        timelineWidget->setPrecompDropCallback([create](const std::string& id, int trackIndex, FrameNumber startFrame) {
            create(std::make_unique<CreatePrecompInstanceCommand>(id, trackIndex, startFrame));
        });
        timelineWidget->setSignalLayerDropCallback([create](int trackIndex, FrameNumber startFrame, FrameNumber duration) {
            create(std::make_unique<CreateSignalLayerCommand>(trackIndex, startFrame, duration));
        });
        // Phase A — ruler-menu cue ops route through the dispatcher.
        timelineWidget->setCommandDispatcher(m_commandDispatcher);
        // Clip context menu needs Engine for clipboard state + media library.
        timelineWidget->setEngine(this);
        // Effect-param rows in the expanded-track view need schema lookups.
        if (m_effectKindRegistry) {
            timelineWidget->setEffectKindRegistry(m_effectKindRegistry.get());
        }
        // Drop-ghost media-duration lookup — drag payload carries the logical
        // path; the probe cache may have been seeded under either the logical
        // or the absolute path depending on the enqueue site. Try both; return
        // 0 on miss so the widget falls back to its placeholder default.
        timelineWidget->setMediaDurationLookup([this](const std::string& path) -> double {
            if (!m_probeWorker) return 0.0;
            auto probeFromPath = [this](const std::string& key) -> std::optional<ProbeInfo> {
                return m_probeWorker->tryGet(key);
            };

            std::optional<ProbeInfo> probe = probeFromPath(path);
            if (!probe && m_projectManager) {
                // Walk the library to find an entry whose logical path matches
                // the drag payload, then look up the cache under originalPath.
                for (const auto& entry : m_projectManager->loadedMediaFiles()) {
                    if (toLogicalPath(entry.originalPath) == path) {
                        probe = probeFromPath(entry.originalPath);
                        break;
                    }
                }
            }

            if (!probe || !probe->valid) return 0.0;
            if (probe->framerate <= 0.0 || probe->totalFrames <= 0) return 0.0;
            return static_cast<double>(probe->totalFrames) / probe->framerate;
        });
        // Asked for every clip in every frame: remember the answers for a while.
        timelineWidget->setMediaMissingLookup([this, known = std::unordered_map<std::string, bool>{},
                                               since = -1](const std::string& path) mutable {
            if (!m_projectManager) return false;
            if (const int now = ImGui::GetFrameCount(); since < 0 || now - since >= 15) {
                known.clear();
                since = now;
            }
            // Almost always none; the lookup below walks the library.
            const auto& files = m_projectManager->loadedMediaFiles();
            if (std::none_of(files.begin(), files.end(),
                             [](const auto& e) { return e.missingOnDisk; })) return false;
            const auto [it, asked] = known.try_emplace(path, false);
            if (asked) {
                const auto* entry = m_projectManager->findLatestInGroup(path);
                it->second = entry && entry->missingOnDisk;
            }
            return it->second;
        });
    };
    m_timelineWidget = timelineWindow->getWidget();
    m_setUpTimelineWidget(*m_timelineWidget);
    m_windowManager->registerWindow(std::move(timelineWindow));

    // Edit menu wiring — undo/redo + ripple ops bridged through CommandDispatcher.
    // TimelineWidget owns the range selection; CommandDispatcher owns the undo
    // stack. Engine just routes between them.
    m_windowManager->setHasRangeSelectionCallback([this]() {
        return m_timelineWidget && m_timelineWidget->hasRangeSelection();
    });
    m_windowManager->setRippleInsertCallback([this]() {
        if (!m_timelineWidget || !m_timelineWidget->hasRangeSelection()) return;
        FrameNumber startF = openTimeline()->timeToFrame(m_timelineWidget->getRangeStart());
        FrameNumber endF   = openTimeline()->timeToFrame(m_timelineWidget->getRangeEnd());
        FrameNumber dur = endF - startF;
        if (dur <= 0) return;
        m_commandDispatcher->enqueue(std::make_unique<RippleInsertTimeCommand>(startF, dur));
        m_timelineWidget->clearRangeSelection();
    });
    m_windowManager->setRippleDeleteCallback([this]() {
        if (!m_timelineWidget || !m_timelineWidget->hasRangeSelection()) return;
        FrameNumber startF = openTimeline()->timeToFrame(m_timelineWidget->getRangeStart());
        FrameNumber endF   = openTimeline()->timeToFrame(m_timelineWidget->getRangeEnd());
        if (endF <= startF) return;
        m_commandDispatcher->enqueue(std::make_unique<RippleDeleteTimeCommand>(startF, endF));
        m_timelineWidget->clearRangeSelection();
    });
    m_windowManager->setUndoCallback([this]() { m_commandDispatcher->undo(*this); });
    m_windowManager->setRedoCallback([this]() { m_commandDispatcher->redo(*this); });
    m_windowManager->setCanUndoCallback([this]() { return m_commandDispatcher->canUndo(*this); });
    m_windowManager->setCanRedoCallback([this]() { return m_commandDispatcher->canRedo(*this); });

    // Preferences dialog — reads from m_settings on open; OK persists +
    // re-budgets the live FrameCache so the user gets the new limit
    // without a restart (shrinks evict LRU immediately, grows take effect
    // on the next put).
    m_windowManager->setCurrentSettingsCallback([this]() { return m_settings; });
    m_windowManager->setSettingsAppliedCallback([this](const Settings& updated) {
        m_settings = updated;
        publishActiveSettings(m_settings);
        // Renderer-side state (FrameCache budget, OCIO config path) flows
        // through the bus -- Engine no longer reaches into m_frameCache
        // from the UI callback.
        publishApplySettings(bus::ApplySettings{
            m_settings.frameCacheBytes,
            m_settings.ocioConfigPath});
        if (!saveSettings(m_settings)) {
            std::cerr << "[Engine] Could not persist settings to disk; "
                         "in-memory values are still updated." << std::endl;
        } else {
            std::cout << "[Engine] Settings saved (frameCacheBytes="
                      << (m_settings.frameCacheBytes / (1024ull * 1024ull)) << " MiB)"
                      << std::endl;
        }
    });

    m_windowManager->registerWindow(std::make_unique<StageWindow>(this));
    {
        auto propertyWindow = std::make_unique<PropertyWindow>(m_timeline);
        propertyWindow->setCommandDispatcher(m_commandDispatcher);
        propertyWindow->setEngine(this);
        if (m_effectKindRegistry) {
            propertyWindow->setEffectKindRegistry(m_effectKindRegistry.get());
        }
        if (m_remoteControlStore) {
            propertyWindow->setRemoteControlStore(m_remoteControlStore.get());
        }
        m_propertyWindow = propertyWindow.get();
        m_windowManager->registerWindow(std::move(propertyWindow));
    }
    {
        // Phase 4 of issue #54 — node graph view of the selected layer's
        // effect chain. v1: passive visualisation + node-position
        // persistence; drag-connect lands in a follow-up.
        auto graphWindow = std::make_unique<EffectGraphWindow>(m_timeline);
        graphWindow->setCommandDispatcher(m_commandDispatcher);
        if (m_effectKindRegistry) {
            graphWindow->setEffectKindRegistry(m_effectKindRegistry.get());
        }
        m_effectGraphWindow = graphWindow.get();
        m_windowManager->registerWindow(std::move(graphWindow));
    }
    m_windowManager->registerWindow(std::make_unique<OutputsWindow>(this));
    {
        // Feed Map Editor — dedicated dockable canvas for FeedMap
        // assets. Registered before Content Routing so the routing
        // window can hold a raw pointer to it for the "Edit in Feed
        // Map Editor..." button. Defaults to hidden; user opens via
        // the Windows menu or that button.
        auto feedMapEditor = std::make_unique<FeedMapEditorWindow>(m_timeline);
        feedMapEditor->setCommandDispatcher(m_commandDispatcher);
        feedMapEditor->setRenderer(m_renderer);
        auto* feedMapEditorPtr = feedMapEditor.get();
        m_windowManager->registerWindow(std::move(feedMapEditor));

        auto routingWindow = std::make_unique<ContentRoutingWindow>(m_timeline);
        routingWindow->setCommandDispatcher(m_commandDispatcher);
        routingWindow->setRenderer(m_renderer);
        routingWindow->setFeedMapEditor(feedMapEditorPtr);
        m_windowManager->registerWindow(std::move(routingWindow));
    }
    m_windowManager->registerWindow(std::make_unique<ModelBinWindow>(this, m_windowManager.get()));
    m_windowManager->registerWindow(std::make_unique<ScreensWindow>(this));
    m_windowManager->registerWindow(std::make_unique<PropsWindow>(this));
    m_windowManager->registerWindow(std::make_unique<CueListWindow>(this));
    m_windowManager->registerWindow(std::make_unique<PreviewWindow>(this));
    m_windowManager->registerWindow(std::make_unique<ShowControlWindow>(this));
    m_windowManager->registerWindow(std::make_unique<LayersWindow>(this));

    // Apply the user's last-active workspace now that all windows are
    // registered. activateWorkspace() restores the saved ImGui ini, the
    // layout-lock state, and which windows were toggled off via the
    // Windows menu. Falls back to "Default" if the named workspace was
    // since deleted (WorkspaceStore guarantees Default always exists).
    m_windowManager->activateWorkspace(m_settings.activeWorkspace);

    // Create 5 empty tracks as default
    for (int i = 1; i <= 5; ++i) {
        m_timeline->createTrack("Video Track " + std::to_string(i));
    }
    std::cout << "Created 5 initial empty tracks" << std::endl;

    // Create default screen model and screen
    createDefaultScreen();

    // TODO: Initialize transport
    // m_transport = std::make_unique<Transport>();

    // Audio engine (Phase B). Loopback device in headless mode (tests / CI);
    // WASAPI in interactive mode. setAudioRateSource must be called before
    // startTiming so the selector sees the audio clock from frame 0.
    m_audioEngine = std::make_unique<AudioEngine>();
    const bool audioEnabled = headless || m_settings.audioOutputEnabled;
    if (audioEnabled && m_audioEngine->start(/*useLoopback=*/headless)) {
        if (m_timeAuthority)
            m_timeAuthority->setAudioRateSource(m_audioEngine->rateSource());
    } else {
        std::cerr << "  Audio engine failed to open device; "
                     "falling back to system clock." << std::endl;
    }

    // Wire AudioSystem (Director-side) to the audio engine + time authority.
    m_audioSystem = m_director->getAudioSystem();
    if (m_audioSystem) {
        m_audioSystem->setAudioEngine(m_audioEngine.get());
        m_audioSystem->setTimeAuthority(m_timeAuthority);
        m_audioSystem->initialize(m_registry);
    }

    // Phase C (seek-sync): build readiness predicates and construct the
    // controller.  Both closures capture raw pointers that are valid for the
    // engine's lifetime; the controller is destroyed in ~Engine before those
    // objects are torn down.
    {
        // Capturing pointers, and `this` for playingRegistry(), is fine: the
        // lambdas' lifetime is bounded by m_seekSyncController, which is
        // destroyed before the systems it references.
        PlaybackTimeAuthority* timeAuthority = m_timeAuthority;
        DecodeSystem*          decodeSystem  = m_decodeSystem;
        AudioSystem*           audioSystem   = m_audioSystem;
        Timeline*              timeline      = m_timeline;

        // videoReady: every Clip that is active at the current (parked) frame
        // must have its target media frame in the cache.
        SeekSyncController::ReadinessFn videoReady = [=]() -> bool {
            if (!decodeSystem || !timeAuthority || !timeline) return true;
            const entt::registry* reg = &playingRegistry();
            const FrameNumber currentFrame = timeline->getCurrentFrame();
            // The gate must only wait on clips DecodeSystem will actually
            // service, or it hangs until the 3s preroll failsafe on a clip
            // no worker exists for. DecodeSystem iterates view<Clip,
            // FrameBuffer> and skips !clip.loaded; mirror both here. A clip
            // whose media failed to open (missing file, bad codec) never
            // gets FrameBuffer / loaded=true (ProjectManager's open path
            // returns before either), so without this filter its permanent
            // absence of a worker reads as "not ready yet" forever.
            auto view = reg->view<Clip, FrameBuffer>();
            for (auto [entity, clip] : view.each()) {
                if (!clip.loaded) continue;
                if (const auto* shadow = reg->try_get<PrecompShadow>(entity);
                    shadow && reg->all_of<PrecompPreview>(shadow->instance)) {
                    continue;  // the show doesn't wait for it
                }
                const auto showing = timeAuthority->mediaFrameAt(entity, clip, currentFrame);
                if (!showing) continue;
                const FrameNumber mediaFrame = *showing;
                if (!decodeSystem->isClipReadyAt(entity, mediaFrame)) {
                    // Diagnostic: rate-limited (one line per second per entity)
                    // so we can see WHICH clip is holding the gate without
                    // spamming. State breakdown: worker existence, init flag,
                    // seekPending flag, cache hit. Removable once the cause
                    // is understood.
                    static thread_local std::unordered_map<entt::entity, int64_t> lastLogNs;
                    const int64_t nowNs = std::chrono::duration_cast<std::chrono::nanoseconds>(
                        std::chrono::steady_clock::now().time_since_epoch()).count();
                    auto& last = lastLogNs[entity];
                    if (nowNs - last > 1'000'000'000LL) {
                        last = nowNs;
                        const auto w = decodeSystem->getWorker(entity);
                        std::cerr << "[Gate] videoReady=false entity="
                                  << static_cast<uint32_t>(entity)
                                  << " mediaFrame=" << mediaFrame
                                  << " worker=" << (w ? "yes" : "no")
                                  << " init=" << (w && w->initialized.load() ? 1 : 0)
                                  << " seekPending=" << (w && w->seekPending.load() ? 1 : 0)
                                  << " workerCurrent=" << (w ? w->currentFrame.load() : -1)
                                  << " target=" << (w ? w->targetFrame.load() : -1)
                                  << " lastReq=" << (w ? w->lastRequestedFrame.load() : -1)
                                  << std::endl;
                    }
                    return false;
                }
            }
            return true;
        };

        // audioReady: every Clip+AudioSource that is active at the parked
        // frame must have its ring buffer prerolled.
        SeekSyncController::ReadinessFn audioReady;
        if (audioSystem) {
            audioReady = [=]() -> bool {
                if (!timeAuthority || !timeline) return true;
                const entt::registry* reg = &playingRegistry();
                const FrameNumber currentFrame = timeline->getCurrentFrame();
                auto view = reg->view<Clip, AudioSource>();
                for (auto [entity, clip, audio] : view.each()) {
                    (void)audio;
                    // Mirror AudioSystem's servicing skip: it iterates
                    // view<Clip, AudioSource> and skips !clip.loaded, so a
                    // clip with a serialized AudioSource but unopened media
                    // (loaded=false) never gets an audio worker. Skipping it
                    // here keeps the gate from waiting on a worker that will
                    // never exist. See the videoReady note above.
                    if (!clip.loaded) continue;
                    if (!timeAuthority->isClipActiveAtFrame(clip, currentFrame)) continue;
                    if (!audioSystem->isWorkerSeekReady(entity)) {
                        // Same rate-limited diagnostic as videoReady.
                        static thread_local std::unordered_map<entt::entity, int64_t> lastLogNs;
                        const int64_t nowNs = std::chrono::duration_cast<std::chrono::nanoseconds>(
                            std::chrono::steady_clock::now().time_since_epoch()).count();
                        auto& last = lastLogNs[entity];
                        if (nowNs - last > 1'000'000'000LL) {
                            last = nowNs;
                            std::cerr << "[Gate] audioReady=false entity="
                                      << static_cast<uint32_t>(entity)
                                      << std::endl;
                        }
                        return false;
                    }
                }
                return true;
            };
        }

        m_seekSyncController = std::make_unique<SeekSyncController>(
            std::move(videoReady), std::move(audioReady));

        // Clips without a worker are skipped: only the editor creates workers,
        // so waiting for one here would just run into the timeout.
        const auto allActiveClips = [this](auto ready) {
            const FrameNumber frame = m_timeline->getCurrentFrame();
            const double fps = m_timeline->getFrameRate();
            const auto nowNs = static_cast<std::int64_t>(m_timeAuthority->rateNow() * 1e9);
            for (const auto& ce : m_cachedSceneSnapshot.clipCatalog) {
                if (ce.precomp.preview) continue;
                const LayerClock clock = catalogClock(ce.precomp, frame, fps);
                if (!isShowing(ce, clock)) continue;
                const auto e = static_cast<entt::entity>(static_cast<std::uint32_t>(ce.entity));
                if (!ready(e, mapToMediaFrameFromCatalog(ce, clock.frame, clock.fps, nowNs))) return false;
            }
            return true;
        };
        m_showSeekSyncController = std::make_unique<SeekSyncController>(
            [this, allActiveClips] {
                return !m_decodeSystem || allActiveClips([this](entt::entity e, FrameNumber f) {
                    return !m_decodeSystem->getWorker(e) || m_decodeSystem->isClipReadyAt(e, f);
                });
            },
            [this, allActiveClips] {
                return !m_audioSystem || allActiveClips([this](entt::entity e, FrameNumber) {
                    return !m_audioSystem->hasWorker(e) || m_audioSystem->isWorkerSeekReady(e);
                });
            });
    }

    // Initialize timing -- authority is Director-side; Engine just
    // forwards startTiming + the per-tick updateTiming/incrementFrameCount.
    m_timeAuthority->startTiming();

    // ADR-0009 — Project Launcher subsystem. Constructed unconditionally so
    // both the no-arg launch (which calls showLauncher()) and the legacy
    // script path (which doesn't) share the same wiring. The recent-
    // projects file is loaded eagerly so the launcher's first render has
    // populated content; missing/corrupt files load as empty (see
    // RecentProjects).
    m_recentProjects = std::make_unique<RecentProjects>();
    m_recentProjects->load();
    m_launcher = std::make_unique<ProjectLauncher>();
    m_launcher->initialize(m_projectManager, m_recentProjects.get(), m_window);

    // #27 — content scanner is constructed once and reused across projects.
    // Started in loadProject(), stopped in closeProject(). The launcher
    // path doesn't need it.
    m_contentScanner = std::make_unique<ContentScanner>();

    // Off-thread FFmpeg metadata probe. Resolver runs on the calling
    // thread (always main thread by contract), so the worker thread
    // never touches ProjectManager state. resolveMediaPath is a const
    // pass-through to ProjectManager::decoderPathFor.
    m_probeWorker = std::make_unique<MediaProbeWorker>(
        [this](const std::string& storedPath) -> std::string {
            return resolveMediaPath(storedPath);
        });

    m_initialized = true;

    // Run component tests (Phase 3)
    testComponents();

    // Create test entities for rendering (Phase 4.1)
    // NOTE: Disabled - test entities obscure video content
    // createTestEntities();

    std::cout << "Engine initialized successfully!" << std::endl;

    return Result::Success;
}

void Engine::shutdown() {
    if (!m_initialized) {
        return;
    }

    std::cout << "Shutting down engine..." << std::endl;

    // Stop running if still active
    m_running = false;

    // Join the show thread BEFORE any subsystem teardown. The show thread
    // holds raw pointers into m_renderer, m_outputManager, etc.; tearing
    // those down while the thread is still running causes use-after-free.
    m_showStopRequested.store(true, std::memory_order_release);
    if (m_showThread.joinable()) {
        m_showThread.join();
    }

    // Fire plugin shutdown hooks first, before any subsystem teardown. Plugins
    // that spawned worker threads use this to join them while the dispatcher
    // and bus are still alive (a worker that races a torn-down engine would
    // crash on use-after-free).
    for (auto* hook : m_pluginShutdownHooks) {
        if (hook) {
            try { hook(); }
            catch (...) { /* hooks are noexcept by contract; swallow anyway */ }
        }
    }
    m_pluginShutdownHooks.clear();

    // Cancel + join any in-flight transcode workers before we tear down
    // FFmpeg state or systems they might be touching.
    if (m_transcodeManager) {
        m_transcodeManager->joinAll();
    }

    // Join the metadata probe worker before any project state goes
    // away. The worker thread itself doesn't touch ProjectManager (the
    // resolver runs on main), but reset() blocks until the in-flight
    // probe finishes, so doing it early keeps shutdown ordered.
    m_probeWorker.reset();

    // Flush workspace state to disk while ImGui is still alive — the
    // Renderer service teardown below destroys the ImGui context, and
    // WindowManager::shutdown() captures the current dock layout via
    // ImGui::SaveIniSettingsToMemory. The destructor's repeat call later
    // is a no-op (saveActiveWorkspace clears the active-name guard).
    if (m_windowManager) {
        m_windowManager->shutdown();
    }

    // Disconnect the VideoTexture destroy observer before the renderer goes
    // down. After this point the renderer pointer is dangling; any on_destroy
    // signal that fires during registry teardown (component mass-erasure in
    // Project::clear or registry destruction) must not reach scheduleVideoTextureSlotFree.
    m_registry.on_destroy<VideoTexture>().disconnect<&Engine::onVideoTextureDestroyed>(this);
    m_registry.on_destroy<RemotePatch>().disconnect<&Engine::onRemotePatchDestroyed>(this);

    // Stop the UI test harness (aborts any in-flight coroutine, fails
    // pending actions) strictly before the renderer teardown below reaches
    // shutdownImGui; the harness object itself is destroyed after, once
    // ImGui::DestroyContext has run.
    if (m_uiTestHarness) m_uiTestHarness->stop();

    // Tear down Renderer-service-owned subsystems explicitly. Order inside
    // Renderer::shutdown(): PlaybackPresenter -> DecodeSystem (joins
    // worker threads) -> TestSystem -> CompositorSystem -> OutputManager
    // (releases swap-chain slots) -> OcioManager -> FrameCache ->
    // D3D12Renderer.
    m_playbackPresenter = nullptr;
    m_decodeSystem  = nullptr;
    m_ocioManager   = nullptr;
    m_frameCache    = nullptr;
    m_outputManager = nullptr;
    m_renderer      = nullptr;
    m_rendererService.reset();

    // ImGui context is gone; safe to destroy the test-engine context.
    m_uiTestHarness.reset();

    // ADR-0009 — Launcher reads ProjectManager + RecentProjects, so it
    // must be torn down before the Director (which owns ProjectManager).
    m_launcher.reset();
    m_recentProjects.reset();
    m_showLauncher = false;

    // Audio teardown ordering (crash-logs 2026-07-04T14-02-*):
    //  1. stop() the engine's device FIRST — the realtime mix callback reads
    //     MixSource slots lock-free with no quiescence, so unregistering and
    //     freeing workers while it runs would just trade the old freed-mixer
    //     AV for a freed-ring AV. stop() tears down only the device/callback;
    //     the engine object (and its mixer) stays alive.
    //  2. Run the REAL AudioSystem teardown while that engine object is
    //     alive. THIS ORDERING is the fix for the unregisterSource-on-freed-
    //     mixer AV — Engine used to destroy the AudioEngine here and let
    //     ~Director run AudioSystem::shutdown against the dangling pointer.
    //     ~Director's second shutdown() call no-ops on the emptied worker
    //     map; the pointer-nulling is only insurance against reordering.
    //  3. Destroy the engine before the director tears down
    //     PlaybackTimeAuthority (which holds the rate-source pointer).
    if (m_audioEngine) {
        m_audioEngine->stop();
    }
    if (m_audioSystem) {
        m_audioSystem->shutdown(m_registry);
        m_audioSystem->setAudioEngine(nullptr);
        m_audioSystem = nullptr;
    }
    if (m_audioEngine) {
        m_audioEngine.reset();
    }

    // Tear down Director-owned subsystems (Timeline, ProjectManager,
    // TranscodeManager, CommandDispatcher, AnimationSystem,
    // PlaybackTimeAuthority) explicitly so the raw shortcut pointers
    // stop being live before m_initialized is cleared. (Member
    // destruction order would also do this; doing it here surfaces
    // order bugs early instead of at process exit.)
    m_timeAuthority      = nullptr;
    m_animationSystem    = nullptr;
    m_generativeSystem   = nullptr;
    m_textSystem         = nullptr;
    m_commandDispatcher  = nullptr;
    m_inputBus.reset();
    m_transcodeManager   = nullptr;
    m_projectManager     = nullptr;
    m_timeline           = nullptr;
    m_director.reset();

    // Destroy window
    if (m_window) {
        glfwDestroyWindow(m_window);
        m_window = nullptr;
    }

    // Terminate GLFW
    glfwTerminate();

    m_initialized = false;
    std::cout << "Engine shutdown complete." << std::endl;
}

void Engine::showLauncher() {
    if (!m_initialized) {
        std::cerr << "[Engine] showLauncher() before initialize() - ignored." << std::endl;
        return;
    }
    if (!m_launcher) return;  // Should never happen; defensive.
    m_launcher->reset();
    // Play, GO and cues from OSC or DMX have nothing to work on here, and must not
    // be waiting for the next project.
    if (!m_showLauncher && m_commandDispatcher) m_commandDispatcher->blockTransport(true);
    m_showLauncher = true;
}

void Engine::leaveLauncher() {
    if (m_showLauncher.exchange(false) && m_commandDispatcher) {
        m_commandDispatcher->blockTransport(false);
    }
}

void Engine::paintLauncherLoadingOverlay(const std::filesystem::path& path) {
    const std::string projectName = entity::pathToUtf8(path.filename());
    ImGuiViewport* vp = ImGui::GetMainViewport();
    ImGui::SetNextWindowPos(vp->GetCenter(),
        ImGuiCond_Always, ImVec2(0.5f, 0.5f));
    ImGui::SetNextWindowFocus();
    ImGui::SetNextWindowBgAlpha(0.95f);
    ImGui::Begin("##launcher_loading", nullptr,
        ImGuiWindowFlags_NoTitleBar |
        ImGuiWindowFlags_NoResize |
        ImGuiWindowFlags_NoMove |
        ImGuiWindowFlags_AlwaysAutoResize |
        ImGuiWindowFlags_NoSavedSettings |
        ImGuiWindowFlags_NoNav);
    ImGui::TextUnformatted("Loading project...");
    ImGui::Spacing();
    ImGui::TextDisabled("%s", projectName.c_str());
    ImGui::End();
}

void Engine::requestProjectLoad(const std::filesystem::path& filepath) {
    // Stage the path; render() runs the two-frame handshake.
    m_pendingFileAssociationLoad = filepath;
    m_pendingRecoveryOriginalPath.clear();
    m_fileAssocPhase = FileAssocPhase::Idle;
}

void Engine::requestRecoveryProjectLoad(const std::filesystem::path& autosavePath,
                                        const std::filesystem::path& originalPath) {
    m_pendingFileAssociationLoad = autosavePath;
    m_pendingRecoveryOriginalPath = originalPath;
    m_fileAssocPhase = FileAssocPhase::Idle;
}

bool Engine::loadRecoveredProject(const std::filesystem::path& autosavePath,
                                  const std::filesystem::path& originalPath) {
    m_isRecoveryRelaunch = true;  // one relaunch per crash chain; autosave still runs
    std::filesystem::path adopt = originalPath;
    if (adopt.empty()) adopt = ProjectManager::projectPathForDeviceLostAutosave(autosavePath);
    if (adopt.empty()) adopt = autosavePath;  // unknown shape: old behavior
    m_loadAdoptPath = adopt;
    const bool ok = loadProject(autosavePath);
    m_loadAdoptPath.clear();
    if (ok) {
        m_savedFingerprint = "";  // the show file doesn't have this state yet
        m_notices.post(NoticeCenter::Severity::Info,
                       NoticeCenter::Presentation::Toast,
                       "Recovered after a graphics device loss",
                       "Loaded the state saved at the moment of the device loss (" +
                       entity::pathToUtf8(autosavePath.filename()) + "). Saving writes to " +
                       entity::pathToUtf8(adopt.filename()) + ".",
                       "device-lost-recovery");
    }
    return ok;
}

void Engine::renderProjectLoadModal() {
    if (!m_showProjectLoadModal) return;
    if (!m_probeWorker) {
        m_showProjectLoadModal = false;
        return;
    }
    // Done — close on the same frame as we'd otherwise have opened.
    if (m_probeWorker->pendingCount() == 0) {
        m_showProjectLoadModal = false;
        if (ImGui::IsPopupOpen("Loading project")) {
            ImGui::CloseCurrentPopup();
        }
        return;
    }

    if (!ImGui::IsPopupOpen("Loading project")) {
        ImGui::OpenPopup("Loading project");
    }

    ImGuiViewport* vp = ImGui::GetMainViewport();
    ImGui::SetNextWindowPos(vp->GetCenter(), ImGuiCond_Appearing, ImVec2(0.5f, 0.5f));
    if (ImGui::BeginPopupModal("Loading project", nullptr,
            ImGuiWindowFlags_AlwaysAutoResize |
            ImGuiWindowFlags_NoSavedSettings)) {
        const std::filesystem::path& projPath = getProjectPath();
        const std::string projName = entity::pathToUtf8(projPath.filename());
        if (!projName.empty()) {
            ImGui::TextDisabled("%s", projName.c_str());
            ImGui::Spacing();
        }
        ImGui::TextUnformatted("Indexing media...");
        ImGui::Spacing();

        const std::size_t total = m_probeWorker->totalEnqueuedSinceReset();
        const std::size_t done  = m_probeWorker->doneCount();
        const float frac = total > 0
            ? static_cast<float>(done) / static_cast<float>(total)
            : 0.0f;
        char label[64];
        std::snprintf(label, sizeof(label), "%zu / %zu", done, total);
        ImGui::ProgressBar(frac, ImVec2(300.0f, 0.0f), label);

        ImGui::EndPopup();
    }
}

void Engine::renderIndexingToast() {
    // Modal owns the screen during initial load; don't double up.
    if (m_showProjectLoadModal) return;
    if (!m_probeWorker) return;
    if (m_probeWorker->pendingCount() == 0) return;

    ImGuiViewport* vp = ImGui::GetMainViewport();
    const ImVec2 padding(12.0f, 12.0f);
    const ImVec2 anchor(vp->WorkPos.x + vp->WorkSize.x - padding.x,
                        vp->WorkPos.y + vp->WorkSize.y - padding.y);
    ImGui::SetNextWindowPos(anchor, ImGuiCond_Always, ImVec2(1.0f, 1.0f));
    ImGui::SetNextWindowBgAlpha(0.85f);
    ImGui::Begin("##indexing_toast", nullptr,
        ImGuiWindowFlags_NoDecoration |
        ImGuiWindowFlags_NoInputs |
        ImGuiWindowFlags_NoMove |
        ImGuiWindowFlags_NoSavedSettings |
        ImGuiWindowFlags_AlwaysAutoResize |
        ImGuiWindowFlags_NoFocusOnAppearing |
        ImGuiWindowFlags_NoNav);

    const std::size_t total = m_probeWorker->totalEnqueuedSinceReset();
    const std::size_t done  = m_probeWorker->doneCount();
    char text[96];
    std::snprintf(text, sizeof(text), "Indexing %zu / %zu media files...", done, total);
    ImGui::TextUnformatted(text);
    const float frac = total > 0
        ? static_cast<float>(done) / static_cast<float>(total)
        : 0.0f;
    ImGui::ProgressBar(frac, ImVec2(220.0f, 4.0f), "");

    ImGui::End();
}

void Engine::onLauncherOpenProject(const std::filesystem::path& path) {
    if (path.empty()) return;

    if (loadProject(path)) {
        // loadProject() already bumped the Recent list — see the touch at
        // the bottom of that method. Just leave launcher mode.
        leaveLauncher();
    } else {
        std::cerr << "[Engine] Project failed to load from launcher: "
                  << entity::pathToUtf8(path) << std::endl;
        // Treat a failed load as a stale Recent entry: drop it so the user
        // doesn't keep clicking a broken row. They can re-open via "Open
        // Project..." if the file recovers. Stay in launcher mode.
        if (m_recentProjects) {
            m_recentProjects->remove(entity::pathToUtf8(path));
            m_recentProjects->save();
        }
    }
}

bool Engine::reopenProjectViaLauncherForTesting(const std::filesystem::path& path,
                                                double timeoutSeconds) {
    using Clock = std::chrono::steady_clock;
    closeProject();
    const auto deadline = Clock::now() + std::chrono::duration<double>(timeoutSeconds);
    while (m_renderer && m_renderer->slotFreesPending() && Clock::now() < deadline) {
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    const bool freed = !m_renderer || !m_renderer->slotFreesPending();
    const bool silent = (!m_decodeSystem || m_decodeSystem->workerCount() == 0) &&
                        (!m_audioSystem || m_audioSystem->workerCount() == 0);
    if (!silent) std::cerr << "[Engine] The closed project still decodes" << std::endl;
    onLauncherOpenProject(path);
    return freed && silent && !m_showLauncher;
}

void Engine::run() {
    if (!m_initialized) {
        std::cerr << "Cannot run: Engine not initialized!" << std::endl;
        return;
    }

    std::cout << "Starting main loop (show thread spawned)..." << std::endl;
    m_running = true;
    m_showStopRequested.store(false, std::memory_order_relaxed);
    m_showThread = std::thread([this]() {
        showThreadMain();
    });

    TracySetProgramName("Entity Media Server");
    tracy::SetThreadName("Editor");

    // Editor-side wall clock. Independent from PlaybackTimeAuthority's clock
    // (which the show thread owns) so the editor can compute its own
    // deltaTime — used by the FPS counter and SectionScheduler::tick — even
    // when the show thread is busy. The two clocks read the same QPC source
    // so they don't drift.
    using EditorClock = std::chrono::steady_clock;
    auto lastEditorTick = EditorClock::now();
    m_editorDeltaTime = 0.0;
    double sinceLastTick = 0.0;  // not clamped

    // While the user drags or resizes the window, or has its menu open, Windows
    // keeps glfwPollEvents() busy; ModalLoopTicker runs the frames from in there.
    bool busy = false;
    const auto frame = [&](bool insidePoll) {
        ZoneScopedN("Engine::run iter");

        // The window's close button. Exits right away unless there is
        // something to save, in which case the prompt decides.
        if (glfwWindowShouldClose(m_window)) {
            glfwSetWindowShouldClose(m_window, GLFW_FALSE);
            confirmUnsavedChanges([this] { m_running = false; });
            if (!m_running) return;
        }

        // Per-iteration editor delta. Clamped to 50ms so waking up from a hang
        // doesn't dump multiple seconds of
        // delta into Timeline::update at once — the show thread covered the
        // stall via its fallback tick.
        {
            const auto now = EditorClock::now();
            const std::chrono::duration<double> delta = now - lastEditorTick;
            sinceLastTick     = delta.count();
            m_editorDeltaTime = std::min(sinceLastTick, 0.050);
            lastEditorTick = now;
            stampEditorHeartbeat();
        }

        // FPS tracking (editor-side; measures editor frame rate).
        {
            m_fpsAccumulator += m_editorDeltaTime;
            m_fpsFrameCount++;
            if (m_fpsAccumulator >= 0.5) {
                m_currentFPS = static_cast<uint32_t>(m_fpsFrameCount / m_fpsAccumulator);
                m_fpsAccumulator = 0.0;
                m_fpsFrameCount  = 0;
                const std::string title =
                    "Entity Media Server - Editor | " + std::to_string(m_currentFPS) + " FPS";
                glfwSetWindowTitle(m_window, title.c_str());
                TracyPlot("FPS", static_cast<int64_t>(m_currentFPS));
            }
        }

        // Editor-only work: GLFW events, Editor-affinity commands, ImGui.
        if (!insidePoll) processEvents();
        if (!m_running) return;
        // From here on a message loop must not start another frame. Should something
        // in a frame run one, the editor stands still, as in any other hang.
        busy = true;
        struct Done {
            bool& busy;
            ~Done() { busy = false; }
        } done{busy};

        // Synthetic crash injection for testing CrashLogger.
        // Set ENTITY_FORCE_CRASH_AT_FRAME=N to AV on editor loop iteration N.
        // Runs before the launcher check so it fires in all modes (launcher + normal).
        {
            static int s_forceCrashFrame = -1;
            static bool s_forceCrashChecked = false;
            static uint64_t s_editorLoopIter = 0;
            if (!s_forceCrashChecked) {
                s_forceCrashChecked = true;
                if (const char* v = std::getenv("ENTITY_FORCE_CRASH_AT_FRAME")) {
                    s_forceCrashFrame = std::atoi(v);
                }
            }
            if (s_forceCrashFrame >= 0) {
                if (s_editorLoopIter++ == static_cast<uint64_t>(s_forceCrashFrame)) {
                    volatile int* p = nullptr;
                    *p = 0; // intentional AV — triggers SEH filter
                }
            }
        }

        // Synthetic device-lost injection for testing the relaunch path.
        // Set ENTITY_FORCE_DEVICE_LOST_AT_FRAME=N to simulate device removal
        // on show-thread frame N. Use N >= 10 so the show thread has presented
        // at least one frame (required for the cold-start gate to have passed).
        // ENTITY_FORCE_DEVICE_LOST_SITE selects where the loss surfaces:
        //   (unset)         latched here on the editor thread (reason HUNG)
        //   beginShowFrame  the show thread's next beginShowFrame reports it,
        //                   as if its fence wait gave up (reason S_OK): the
        //                   mid-tick path that must skip the show frame
        {
            static int s_forceDeviceLostFrame = -1;
            static bool s_forceDeviceLostChecked = false;
            static bool s_forceDeviceLostAtShowFrame = false;
            if (!s_forceDeviceLostChecked) {
                s_forceDeviceLostChecked = true;
                if (const char* v = std::getenv("ENTITY_FORCE_DEVICE_LOST_AT_FRAME")) {
                    s_forceDeviceLostFrame = std::atoi(v);
                }
                if (const char* site = std::getenv("ENTITY_FORCE_DEVICE_LOST_SITE")) {
                    s_forceDeviceLostAtShowFrame = std::string(site) == "beginShowFrame";
                }
            }
            if (s_forceDeviceLostFrame >= 0 && m_renderer) {
                uint64_t sf = m_showFrameCount.load(std::memory_order_relaxed);
                if (sf >= static_cast<uint64_t>(s_forceDeviceLostFrame)) {
                    s_forceDeviceLostFrame = -1; // fire once
                    if (m_renderer) {
                        m_renderer->loseDeviceForTesting(s_forceDeviceLostAtShowFrame);
                        std::cerr << "[Engine] ENTITY_FORCE_DEVICE_LOST_AT_FRAME: "
                                  << "synthetic device-lost "
                                  << (s_forceDeviceLostAtShowFrame
                                          ? "armed for the next beginShowFrame"
                                          : "set")
                                  << " at show frame " << sf << std::endl;
                    }
                }
            }
        }

        // Stage 3c: condvar gate removed. Show thread paces itself via Present(1,0)
        // or QPC sleep_until; editor and show run at their own rates.

        // ADR-0009 — Launcher mode: editor renders the launcher only.
        if (m_showLauncher) {
            render();
            FrameMarkNamed("Editor");
            return;
        }

        // Editor-affinity commands (undo/redo, UI mutations).
        // Editor thread is sole registry writer; no lock needed.
        if (m_commandDispatcher) {
            m_commandDispatcher->processQueue(*this, Affinity::Editor);
        }
        updatePrecompTabs();
        updatePrecompPreview();
        if (m_precompInstancer) m_precompInstancer->update(m_openPrecomp);
        // Re-stamp the heartbeat right before the editor's own system tick.
        // The iteration-top stamp ages through processEvents + processQueue,
        // so on a slow-but-healthy iteration (>50 ms of events/commands) the
        // show thread would otherwise classify the tail as a stall and run
        // tickFromSnapshot concurrently with the editor's DecodeSystem/
        // AudioSystem steering. The overlap is benign by design (atomics
        // only) but pointless — this keeps it confined to update() calls
        // that themselves exceed 50 ms. Genuine stalls (modal loops in
        // processEvents, long commands like LoadProject in processQueue)
        // still trip the fallback via the aged iteration-top stamp.
        stampEditorHeartbeat();
        // Section breaks and GOs the show thread handled during a stall must
        // reach the scheduler before its tick() sees the moved playhead;
        // otherwise it reads as a scrub and the clips' resume points are lost.
        drainRendererToDirector();
        // Editor-side simulation work: timeline, section scheduler, decode.
        update();

        // Drain R2D replies BEFORE baking the snapshot. Slot-provisioning
        // replies (ResourcesProvisioned / ScreenRenderTargetAllocated /
        // Generative / EffectChain) are answered on the show thread one or
        // more frames after the editor publishes the request, then land in
        // the R2D queue. buildSceneSnapshot's active-set + clip-catalog skip
        // any VideoTexture whose slot is still UINT32_MAX (isAllocated() ==
        // false), so a freshly-placed clip stays out of the rendered
        // snapshot — and therefore off its routed screen — until the slot
        // is written back. Draining here (instead of only after render())
        // writes the reply into the registry before the snapshot reads it,
        // cutting a full editor tick off the "placed clip doesn't show up
        // until I press Play / nudge the playhead" latency for a clip
        // dropped onto a parked playhead. The drain is idempotent and is
        // still called again after render() below for same-frame capture
        // replies; calling it twice is safe (see the note there).
        drainRendererToDirector();

        // Editor-half of scene snapshot: snapshot Screen/Surface/Projector/
        // Output registry views and publish latest-wins on D2R.
        if (m_transport && m_timeAuthority) {
            ZoneScopedN("buildSceneSnapshot");
            // Provision new/changed screen-model geometry to the show
            // thread's mesh store BEFORE baking: the snapshot below names
            // the revisions assigned here, and the show thread applies
            // every FIFO message sent before a snapshot by the end of the
            // drain that delivers it — i.e. before it renders it.
            {
                std::vector<bus::ProvisionMesh> meshes;
                collectShowMeshProvisions(m_registry, m_nextShowMeshRevision, meshes);
                for (auto& pm : meshes) {
                    m_transport->send(bus::Direction::D2R,
                                      bus::serialize(bus::Message{std::move(pm)}));
                }
            }
            bus::SceneSnapshot snap;
            m_timeAuthority->buildSceneSnapshot(snap);
            m_transport->send(bus::Direction::D2R, bus::serialize(bus::Message{snap}));
            publishPreview();
        }

        // Editor-side render: back buffer, ImGui, editor swap chain.
        render();

        // Second R2D drain (the first runs before buildSceneSnapshot above
        // to surface slot-provisioning replies a tick earlier). This one
        // picks up same-frame replies produced by the show frame that the
        // snapshot we just published kicked off — most importantly
        // CaptureCompleted, which the scriptReadyToFinish gate below waits
        // on. drainRendererToDirector() is idempotent, so the double call
        // is safe.
        drainRendererToDirector();

        if (m_commandDispatcher && m_commandDispatcher->scriptReadyToFinish()) {
            auto* broker = m_director ? m_director->getCaptureBroker() : nullptr;
            if (!broker || !broker->hasPending()) {
                m_commandDispatcher->finishScript();
            }
        }

        // Deferred script Exit: leave once captures drain, or fail on timeout.
        if (m_exitDeferred) {
            auto* broker = m_director ? m_director->getCaptureBroker() : nullptr;
            if (!broker || !broker->hasPending()) {
                m_running = false;
            } else if (std::chrono::steady_clock::now() >= m_exitDeferDeadline) {
                if (m_commandDispatcher) {
                    m_commandDispatcher->addErrorToResults(
                        "Exit timed out waiting for pending capture(s) to complete");
                }
                m_running = false;
            }
        }

        // Bail on GPU device-lost.
        // Send bus::DeviceLost, then drain immediately so the autosave +
        // relaunch-flag fire before we leave the loop. A second drain here is
        // safe — drainRendererToDirector() is idempotent and was already called
        // above for the show-thread's normal R2D replies.
        if (m_renderer && m_renderer->isDeviceLost()) {
            std::cerr << "[Engine] D3D12 device lost - exiting main loop." << std::endl;
            if (m_transport && !m_deviceLostPosted) {
                m_deviceLostPosted = true;
                bus::DeviceLost msg{};
                msg.hresult = static_cast<int>(m_renderer->getDeviceLostReason());
                msg.reason  = "D3D12 device removed or hung - see stderr for details";
                m_transport->send(bus::Direction::R2D,
                                  bus::serialize(bus::Message{msg}));
                drainRendererToDirector(); // process DeviceLost → autosave + relaunch flag
            }
            m_running = false;
        }

        autoSaveTick(sinceLastTick);
        pollTranscodes();
        pollProbeCompletions();
        if (m_afterFrame) std::exchange(m_afterFrame, nullptr)();

        FrameMarkNamed("Editor");
    };

    {
        std::exception_ptr error;  // must not pass through Windows' code
        const ModalLoopTicker ticker(m_window, [&] {
            if (!m_running || busy) return;
            ++m_framesInsidePoll;
            try {
                frame(true);
            } catch (...) {
                error     = std::current_exception();
                m_running = false;  // the frame that waits in glfwPollEvents() ends too
            }
        });
        while (m_running) frame(false);
        if (error) std::rethrow_exception(error);
    }

    // Stop the show thread.
    m_showStopRequested.store(true, std::memory_order_release);
    if (m_showThread.joinable()) {
        m_showThread.join();
    }

    std::cout << "Main loop exited." << std::endl;
}

void Engine::runTransportDuringStall() {
    if (m_commandDispatcher) m_commandDispatcher->processTransportDuringStall(*this);

    // What SectionScheduler::tick does on the editor: Play at a break ends the
    // park, and once the playhead has left the break nothing keeps cycling.
    if (m_timeline->sectionAtBreak() &&
        m_timeline->getPlaybackState() == PlaybackState::Playing) {
        m_timeline->setSectionAtBreak(false);
    }
    if (!m_timeline->sectionAtBreak()) {
        clearCatalogContinuation(m_cachedSceneSnapshot.clipCatalog);
    }
}

bool Engine::sectionGoOnShow() {
    // Same as SectionScheduler::go(): a GO away from a break does nothing.
    if (!m_timeline->sectionAtBreak()) return true;

    // While the at-break flag is up the playhead is parked exactly on the
    // break; any seek clears the flag.
    const FrameNumber breakFrame = m_timeline->getCurrentFrame();
    const auto nowNs = static_cast<std::int64_t>(m_timeAuthority->rateNow() * 1e9);
    applySectionGoToCatalog(m_cachedSceneSnapshot.clipCatalog, breakFrame,
                            m_timeline->getFrameRate(), nowNs);
    if (m_transport) {
        // Before the playhead moves, so a waking editor hears about the GO no
        // later than it sees the result.
        m_transport->send(bus::Direction::R2D, bus::serialize(bus::Message{
            bus::SectionGoApplied{breakFrame, nowNs}}));
    }
    m_timeline->seekToFrame(breakFrame + 1);  // also clears the at-break flag
    m_timeline->play();
    std::cout << "[SectionGo] OK from break " << breakFrame << " (show thread)" << std::endl;
    return true;
}

bool Engine::fireCueOnShow(double cueNumber) {
    for (const auto& cue : m_cachedSceneSnapshot.cues) {
        if (cue.number != cueNumber) continue;
        m_timeline->seekToFrame(cue.frame);
        m_timeline->play();
        std::cout << "[FireCue] OK number=" << cueNumber << " frame=" << cue.frame
                  << " (show thread)" << std::endl;
        return true;
    }
    std::cerr << "[FireCue] WARN: no cue with number " << cueNumber << std::endl;
    return false;
}

void Engine::showThreadMain() {
    tracy::SetThreadName("Show");
#ifdef _WIN32
    // The projectors wait for this thread. The decoders can fill every core, and it
    // sleeps between frames, so it must not queue behind them.
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_HIGHEST);
#endif

    // ShowClock: QPC-based 60 Hz pacing used when no physical output provides
    // vsync via Present(1,0). Keeps the show loop from spinning flat-out when
    // idling in editor-preview-only mode.
    using Clock = std::chrono::steady_clock;
    constexpr auto kShowPeriod = std::chrono::nanoseconds(16'666'667); // ~60 Hz
    FramePacer pacer(Clock::now(), kShowPeriod);

    // NEW-08 — show-thread section-break detector state. Show-thread-private
    // (like CompositorSystem::m_targets) — never a registry
    // component, never touched by the editor thread.
    Timecode showSectionLastSeen     = 0;
    bool     showSectionHaveLastSeen = false;

    // Signal Output System — show-thread-local prev-frame tracking.
    // Initialized to curFrame on the first tick so there is never a spurious
    // crossing on startup. Owned here (not in the member) because the member
    // tracks armed/rate-limit state; prevFrame is purely a tick-to-tick delta.
    FrameNumber signalPrevFrame     = 0;
    bool        signalPrevFrameInit = false;

    while (!m_showStopRequested.load(std::memory_order_acquire)) {
        ZoneScopedN("Show iter");
        const auto showIterStart = Clock::now();
        if (const uint32_t ms = m_stallShowMs.exchange(0)) {
            std::this_thread::sleep_for(std::chrono::milliseconds(ms));
        }
        // Stop spinning on a dead device. The editor thread owns the autosave +
        // relaunch wiring; let it proceed without interference from the show thread
        // issuing more D3D12 calls on a lost device.
        if (m_renderer && m_renderer->isDeviceLost()) {
            break;
        }

        // Stage 3c: show thread paces itself. No condvar gate with the editor.
        // Show-side timing update.
        if (m_timeAuthority) {
            m_timeAuthority->updateTiming();
        }

        // Timeline now ticks on the show thread under all conditions
        // (Phase D move, May 2026). Show thread owns Timeline.m_currentTime
        // advancement so playback pace stays decoupled from editor health —
        // Win32 modal drag, slow ImGui frame, heavy project load all leave
        // playback advancing at a stable 60 Hz. Editor still owns scrub /
        // seek / play / pause / project load via Timeline's setters and the
        // Director command path. Timeline::update no-ops when not Playing,
        // so it's safe to call unconditionally.
        if (m_timeline && m_timeAuthority) {
            m_timeline->update(m_timeAuthority->getDeltaTime());
            if (m_timeline->getPlaybackState() == PlaybackState::Playing ||
                m_timeline->sectionAtBreak()) {
                m_lastPlayingNs.store(
                    std::chrono::nanoseconds(std::chrono::steady_clock::now().time_since_epoch())
                        .count());
            }
        }

        // NEW-08 — section-break crossing detection. Runs here, on the show
        // thread, so a break is caught on time even when the editor thread
        // is stalled (Win32 modal drag, slow project load). Editor-side
        // SectionScheduler::tick no longer detects crossings; the editor
        // applies them via handleBreakAt from the R2D drain. Detector state
        // is the two show-thread-local vars declared above the loop.
        if (m_timeline && m_transport) {
            ZoneScopedN("SectionDetect");
            const Timecode      cur = m_timeline->getCurrentTime();
            const PlaybackState st  = m_timeline->getPlaybackState();
            // Only detect during continuous playback, and never while the
            // editor already has the playhead parked at a break.
            if (st == PlaybackState::Playing && !m_timeline->sectionAtBreak()) {
                if (!showSectionHaveLastSeen) {
                    showSectionLastSeen     = cur;
                    showSectionHaveLastSeen = true;
                } else if (cur > showSectionLastSeen) {
                    auto secAndRate = m_timeline->copySectionsAndRate();
                    const std::vector<Timeline::Section>& sections = secAndRate.first;
                    double rate = secAndRate.second > 0.0 ? secAndRate.second : 30.0;
                    const Timecode oneFrame = static_cast<Timecode>(1000000.0 / rate);
                    // A jump larger than a few frames is a command-seek, not
                    // continuous playback — resync and skip detection.
                    const double showDtSec =
                        m_timeAuthority ? m_timeAuthority->getDeltaTime() : 0.0;
                    const Timecode tickAdvance = showDtSec > 0.0
                        ? static_cast<Timecode>(showDtSec * 1000000.0)
                        : static_cast<Timecode>(0);
                    const Timecode threshold = std::max(oneFrame * 2, tickAdvance * 5);
                    if (cur - showSectionLastSeen <= threshold) {
                        // First break in (showSectionLastSeen, cur]. Sections
                        // store an integer timeline frame; compare against the
                        // microsecond playhead via frameToTime so the crossing
                        // fires exactly when the playhead reaches the break.
                        FrameNumber hitFrame = -1;
                        for (const auto& s : sections) {
                            const Timecode bUS = m_timeline->frameToTime(s.breakFrame);
                            if (bUS > showSectionLastSeen &&
                                bUS <= cur &&
                                (hitFrame < 0 || s.breakFrame < hitFrame)) {
                                hitFrame = s.breakFrame;
                            }
                        }
                        if (hitFrame >= 0) {
                            // Snap + pause + raise the at-break flag so the
                            // projector parks this very frame and the spacebar
                            // gate dispatches SectionGo during the window
                            // before the editor drains the message.
                            m_timeline->parkAtBreak(hitFrame);
                            m_transport->send(bus::Direction::R2D,
                                bus::serialize(bus::Message{
                                    bus::SectionBreakDetected{hitFrame}}));
                            showSectionLastSeen = m_timeline->frameToTime(hitFrame);
                            std::cout << "[SectionDetect] break crossing at frame="
                                      << hitFrame << " (show thread)" << std::endl;
                        } else {
                            showSectionLastSeen = cur;
                        }
                    } else {
                        showSectionLastSeen = cur;  // discontinuity (seek)
                    }
                } else if (cur < showSectionLastSeen) {
                    showSectionLastSeen = cur;  // backward jump (seek)
                }
            } else {
                // Paused / Stopped / already at-break — keep last-seen fresh
                // so the next Playing run doesn't read a crossing across the
                // paused gap.
                showSectionLastSeen     = cur;
                showSectionHaveLastSeen = true;
            }
        }

        // Signal Output System — evaluate active signal layers from the
        // cached SceneSnapshot and post any resulting emits. Runs
        // unconditionally on the show thread (ADR-0014 compliant: no
        // registry reads/writes) so signals fire through editor stalls.
        if (m_timeline) {
            ZoneScopedN("SignalOutputSystem");
            const FrameNumber sigCur     = m_timeline->getCurrentFrame();
            const PlaybackState sigSt    = m_timeline->getPlaybackState();
            const bool sigPlaying        = (sigSt == PlaybackState::Playing);
            const bool sigAtBreak        = m_timeline->sectionAtBreak();

            if (!signalPrevFrameInit) {
                // First tick: init prevFrame = curFrame so no spurious crossing.
                signalPrevFrame     = sigCur;
                signalPrevFrameInit = true;
            }

            // Reset edge state when a discontinuity (seek/load/stop) was
            // flagged by the editor thread. Happens show-thread-side so the
            // maps are only ever mutated from one thread.
            bool landed = false;  // here by a jump, not by playing
            if (m_signalResetPending.exchange(false, std::memory_order_acq_rel)) {
                m_signalOutputSystem.reset();
                signalPrevFrame     = sigCur;
                signalPrevFrameInit = true;
                landed              = true;
            }

            // A seek the editor hasn't flagged yet: don't fire what it skipped.
            if (m_timeAuthority &&
                SignalOutputSystem::isSeek(signalPrevFrame, sigCur,
                                           m_timeAuthority->getDeltaTime(),
                                           m_timeline->getFrameRate())) {
                signalPrevFrame = sigCur;
                landed          = true;
            }

            // Also without layers: it has to see playback start.
            {
                m_signalEmitsBuffer.clear();
                m_signalOutputSystem.evaluate(
                    m_cachedSceneSnapshot.signalLayers,
                    signalPrevFrame,
                    sigCur,
                    sigPlaying,
                    sigAtBreak,
                    m_signalEmitsBuffer,
                    landed);

                for (const auto& e : m_signalEmitsBuffer) {
                    m_timelineSignalsSent.fetch_add(1);
                    postSignalEmit(e);
                }
            }

            signalPrevFrame = sigCur;
        }

        // Consume any SceneSnapshot published by the editor half. Other D2R
        // messages (SetOutputEnabled, ApplySettings, ProvisionClipResources, ...)
        // are deferred and re-published so the post-beginShowFrame drain picks
        // them up — drain() empties the queue, so anything we don't requeue here
        // is silently dropped.
        if (m_transport) {
            ZoneScopedN("D2R drain (pre-frame)");
            std::vector<std::vector<std::uint8_t>> deferred;
            m_transport->drain(bus::Direction::D2R, [this, &deferred](std::vector<std::uint8_t>&& bytes) {
                auto msg = bus::deserialize(bytes);
                if (!msg) {
                    // Malformed payload — push back as-is rather than dropping.
                    deferred.push_back(std::move(bytes));
                    return;
                }
                bool consumed = false;
                std::visit([this, &consumed](auto& body) {
                    using T = std::decay_t<decltype(body)>;
                    if constexpr (std::is_same_v<T, bus::SceneSnapshot>) {
                        m_cachedSceneSnapshot = std::move(body);
                        consumed = true;
                    } else if constexpr (std::is_same_v<T, bus::ProvisionMesh>) {
                        // Mesh store updates are CPU-only (no command list),
                        // so apply them here: this drain also runs in
                        // launcher mode, where the post-beginShowFrame drain
                        // never does.
                        if (m_outputManager) m_outputManager->provisionMeshOnShow(std::move(body));
                        consumed = true;
                    } else if constexpr (std::is_same_v<T, bus::ReleaseMesh>) {
                        if (m_outputManager) m_outputManager->releaseMeshOnShow(body.meshId);
                        consumed = true;
                    }
                }, *msg);
                if (!consumed) deferred.push_back(std::move(bytes));
            });
            for (auto& bytes : deferred) {
                m_transport->send(bus::Direction::D2R, std::move(bytes));
            }
        }

        // Launcher mode: show thread idles at 60 Hz with an empty RenderFrame.
        if (m_showLauncher) {
            // Project closed → any output windows must come down. Normally
            // renderOutputs' reconciliation sweep handles teardown, but the
            // launcher branch never reaches it (issue #76). No-op when no
            // windows exist.
            if (m_outputManager) m_outputManager->destroyAllOutputWindowsOnShow();
            // The closed project's textures and meshes still have to be freed.
            if (m_renderer) m_renderer->idleShowTick();
            // Or the next project would start with a picture of this one.
            m_cachedSceneSnapshot = {};
            m_showFrameCount.fetch_add(1, std::memory_order_release);
            FrameMarkNamed("Show");
            std::this_thread::sleep_until(pacer.next(Clock::now()));
            continue;
        }

        // ADR-0014 editor-stall fallback, registry-free since issue #74.
        // When the editor heartbeat is stale (modal resize loops, hard ImGui
        // block, synchronous project load), steer existing decode/audio
        // workers' atomics from the cached SceneSnapshot so projector output
        // keeps producing fresh frames — video workers don't self-advance
        // (they decode to targetFrame and park), so without this the display
        // freezes ~270 ms into any stall.
        //
        // Placement: after the D2R drain (reads this iteration's freshest
        // snapshot) and after the launcher continue (launcher mode has no
        // content to steer — and a launcher-driven load must not steer the
        // pre-project snapshot at all).
        //
        // The 50 ms staleness gate stays even though a false-positive fire
        // is now harmless (snapshot + worker atomics only, idempotent
        // steers): it avoids double-steering and worker-map lock traffic at
        // 60 Hz during healthy operation.
        //
        // m_bulkRegistryMutation suppresses the fallback during loadProject/
        // closeProject. Not for safety — tickFromSnapshot never touches the
        // registry — but the cached catalog still describes the OLD project
        // during a load; steering soon-to-be-retired workers toward it just
        // burns decode I/O against the load and (theoretically, after 4096
        // destroys of one entity index) could alias a recycled entity id
        // onto the new project's workers.
        if (m_timeAuthority &&
            m_bulkRegistryMutation.load(std::memory_order_acquire) == 0) {
            const int64_t lastEditor = m_lastEditorTickNs.load(std::memory_order_relaxed);
            const int64_t nowNs = std::chrono::duration_cast<std::chrono::nanoseconds>(
                std::chrono::steady_clock::now().time_since_epoch()).count();
            constexpr int64_t kEditorStaleNs = 50'000'000; // 50 ms
            if (lastEditor != 0 && (nowNs - lastEditor) > kEditorStaleNs) {
                ZoneScopedN("StallFallback");
                // Before steering, so workers follow this tick's transport.
                if (m_timeline) runTransportDuringStall();
                // Same clock-domain derivation as buildRenderFrame: one
                // rate-source read shared across both systems' catalogs so
                // continuation re-derivation matches what the presenter
                // displays this frame.
                const std::int64_t rateNowNs =
                    static_cast<std::int64_t>(m_timeAuthority->rateNow() * 1e9);
                if (m_decodeSystem)
                    m_decodeSystem->tickFromSnapshot(m_cachedSceneSnapshot, rateNowNs);
                if (m_audioSystem)
                    m_audioSystem->tickFromSnapshot(m_cachedSceneSnapshot, rateNowNs);
                // Play holds the playhead until the decoders are ready, and
                // the editor that normally releases it is asleep.
                if (m_showSeekSyncController) m_showSeekSyncController->tick(m_timeline);
            }
        }

        // Drain Either-affinity commands. Transport commands normally run on
        // the editor; the stall fallback above takes them when it is asleep.
        if (m_commandDispatcher) {
            m_commandDispatcher->processQueue(*this, Affinity::Show);
        }

        // Build per-tick RenderFrame. No registry lock needed here — all clip/
        // layer/phase data comes from m_cachedSceneSnapshot::clipCatalog, populated
        // by buildSceneSnapshot on the editor thread. Zero registry reads.
        bus::RenderFrame lastRF;
        if (m_transport && m_timeAuthority && m_playbackPresenter) {
            ZoneScopedN("buildRenderFrame");
            m_timeAuthority->buildRenderFrame(lastRF, m_cachedSceneSnapshot);
            m_transport->send(bus::Direction::D2R, bus::serialize(bus::Message{lastRF}));
        }

        // Show frame: copy uploads + compositor + output draws + output Present.
        if (m_renderer) {
            drainCaptureRequestsPreFrame();
            // It waits for the GPU and for vsync.
            const auto beforeBegin = Clock::now();
            const bool begun       = m_renderer->beginShowFrame();
            const auto afterBegin  = Clock::now();
            if (!begun) {
                // Device lost (latched before or during beginShowFrame's
                // fence wait): no show command list is active, so the
                // compositor / output draws / D2R uploads below would
                // dereference a null list and crash before the editor's
                // device-lost recovery (DeviceLost -> autosave -> relaunch)
                // can run. Skip the rest of the tick; endShowFrame only runs
                // its bookkeeping on a lost device. Leave the loop the way
                // the top-of-loop isDeviceLost() check would next iteration.
                m_renderer->endShowFrame();
                std::cerr << "[Engine] Show frame skipped: device lost, "
                             "stopping show thread." << std::endl;
                break;
            }

            // Drain D2R *after* beginShowFrame: PlaybackPresenter::present records
            // CopyTextureRegion onto m_copyCommandList, which beginShowFrame just
            // Reset() and reopened. Draining before beginShowFrame would record
            // into a closed command list and the Reset would wipe the recordings.
            if (m_transport) {
                m_transport->drain(bus::Direction::D2R, [this, &lastRF](std::vector<std::uint8_t>&& bytes) {
                    auto msg = bus::deserialize(bytes);
                    if (!msg) return;
                    std::visit([this, &lastRF](auto& body) {
                        using T = std::decay_t<decltype(body)>;
                        if constexpr (std::is_same_v<T, bus::RenderFrame>) {
                            if (m_playbackPresenter) m_playbackPresenter->present(body);
                            lastRF = body;
                        } else if constexpr (std::is_same_v<T, bus::SceneSnapshot>) {
                            m_cachedSceneSnapshot = std::move(body);
                        } else if constexpr (std::is_same_v<T, bus::ProvisionMesh>) {
                            if (m_outputManager) m_outputManager->provisionMeshOnShow(std::move(body));
                        } else if constexpr (std::is_same_v<T, bus::ReleaseMesh>) {
                            if (m_outputManager) m_outputManager->releaseMeshOnShow(body.meshId);
                        } else if constexpr (std::is_same_v<T, bus::SetOutputEnabled>) {
                            if (m_outputManager) {
                                // Show-thread half: window lifecycle only —
                                // registry `enabled` was already written by
                                // the editor before publishing (issue #76).
                                m_outputManager->handleSetOutputEnabledOnShow(
                                    static_cast<entt::entity>(body.entity), body.enabled);
                            }
                        } else if constexpr (std::is_same_v<T, bus::ApplySettings>) {
                            if (m_rendererService) {
                                m_rendererService->setFrameCacheBytes(static_cast<size_t>(body.frameCacheBytes));
                            }
                        } else if constexpr (std::is_same_v<T, bus::InvalidateEffectPso>) {
                            // Hot reload: evict the stale PSO (parks
                            // frame-aged; rebuilt from fresh bytecode on
                            // next drawEffectPass).
                            if (m_renderer) {
                                m_renderer->invalidateEffectPso(body.kindIdHash);
                            }
                        } else if constexpr (std::is_same_v<T, bus::RequestComposeCapture>) {
                            // Capture requests are serviced by the pre-frame
                            // drain (drainCaptureRequestsPreFrame), not here —
                            // beginShowFrame has already run. A request that
                            // lands in this drain's window used to be silently
                            // DROPPED (visitor fell through), which is why
                            // golden captures queued late in a show frame
                            // never completed. Park it back on the queue for
                            // the next frame's pre-frame drain. Safe from
                            // requeue loops: drain() swaps the queue into a
                            // local batch before invoking the sink.
                            if (m_transport) {
                                m_transport->send(bus::Direction::D2R,
                                                  bus::serialize(bus::Message{body}));
                            }
                        } else if constexpr (std::is_same_v<T, bus::ProvisionClipResources>) {
                            bus::ResourcesProvisioned reply{};
                            reply.entity = body.entity;
                            if (m_renderer) {
                                const uint32_t slot = m_renderer->allocateVideoTextureSlot();
                                if (slot == UINT32_MAX) {
                                    reply.descriptorSlot = -1;
                                    reply.ok = false;
                                    reply.errorMessage = "no available video texture slots";
                                } else {
                                    reply.descriptorSlot = static_cast<int>(slot);
                                    // #90: capture the slot's reuse generation so
                                    // the editor stamps it on VideoTexture and the
                                    // bake threads it through the snapshot.
                                    reply.generation = m_renderer->videoTextureSlotGeneration(slot);
                                    reply.ok = true;
                                }
                            } else {
                                reply.descriptorSlot = -1;
                                reply.ok = false;
                                reply.errorMessage = "renderer not initialized";
                            }
                            if (m_transport) {
                                m_transport->send(bus::Direction::R2D,
                                                  bus::serialize(bus::Message{reply}));
                            }
                        }
                    }, *msg);
                });
            }

            // Stage 4: compositor->update no longer writes registry.
            // ensureScreenRenderTarget posts ScreenRenderTargetAllocated R2D
            // so the editor drains and writes Screen::renderTargetSlot itself.
            // No registry lock needed here.
            if (auto* compositor = m_rendererService ? m_rendererService->getCompositorSystem() : nullptr) {
                double deltaTime = m_timeAuthority ? m_timeAuthority->getDeltaTime() : 0.0;
                compositor->update(lastRF, m_registry, static_cast<float>(deltaTime));
            }
            if (m_outputManager) {
                m_outputManager->renderOutputs(lastRF);
            }
            drawPreview((beforeBegin - showIterStart) + (Clock::now() - afterBegin));

            m_renderer->endShowFrame();
        }

        if (m_timeAuthority) {
            m_timeAuthority->incrementFrameCount();
        }

        m_showFrameCount.fetch_add(1, std::memory_order_release);

        {
            const auto showIterEnd = Clock::now();
            [[maybe_unused]] const double showMs = std::chrono::duration<double, std::milli>(
                showIterEnd - showIterStart).count();
            TracyPlot("Show frame ms", showMs);
        }

        if (m_frameCache) {
            auto [hits, misses] = m_frameCache->consumeAccessCounters();
            TracyPlot("FrameCache bytes used", static_cast<int64_t>(m_frameCache->bytesUsed()));
            // Nothing looked up (paused, or no new frame due) is not 0%.
            if (hits + misses > 0) {
                TracyPlot("FrameCache hit rate %", 100.0 * hits / (hits + misses));
            }
            TracyPlot("FrameCache entries", static_cast<int64_t>(m_frameCache->entryCount()));
        }

        FrameMarkNamed("Show");

        // QPC pacing: when the show frame finished before the next 60 Hz tick
        // (i.e. no physical output's Present(1,0) consumed the time), sleep
        // until the next boundary so we don't spin. If the frame took longer
        // than one period we skip the sleep and let the next tick run immediately.
        std::this_thread::sleep_until(pacer.next(Clock::now()));
    }
}

void Engine::requestExit() {
    // Script-driven runs: a CaptureHash/CaptureScreenshot queued just before
    // Exit is serviced by the show thread a frame or more later. Defer the
    // loop exit until the broker drains (bounded; see the main-loop check).
    auto* broker = m_director ? m_director->getCaptureBroker() : nullptr;
    if (m_commandDispatcher && m_commandDispatcher->isScriptRunning()
        && broker && broker->hasPending()) {
        if (!m_exitDeferred) {
            m_exitDeferred = true;
            m_exitDeferDeadline = std::chrono::steady_clock::now()
                                + std::chrono::seconds(10);
        }
        return;
    }
    m_running = false;
}

IRenderer* Engine::getRenderer() {
    // Raw shortcut into m_rendererService->getRenderer(); external callers
    // see only the interface.
    return m_renderer;
}

void Engine::autoSaveTick(double deltaTime) {
    if (!m_projectManager) return;
    // Autosave runs during shows: report failure as a non-blocking toast
    // (one, replaced on each failed attempt), and clear it as soon as an
    // autosave succeeds again.
    static constexpr const char* kAutosaveNoticeKey = "autosave";
    switch (m_projectManager->tickAutosave(deltaTime)) {
        case ProjectManager::AutosaveResult::Saved:
            m_notices.dismissKey(kAutosaveNoticeKey);
            break;
        case ProjectManager::AutosaveResult::Failed:
            m_notices.post(NoticeCenter::Severity::Warning,
                           NoticeCenter::Presentation::Toast,
                           "Autosave failed",
                           m_projectManager->lastSaveError() +
                           "\nRecent changes are not being autosaved. Save with "
                           "Ctrl+S to keep them.",
                           kAutosaveNoticeKey);
            break;
        case ProjectManager::AutosaveResult::NotDue:
            break;
    }
}

void Engine::pollProbeCompletions() {
    if (!m_probeWorker || !m_projectManager) return;
    auto fresh = m_probeWorker->drainCompletedFreshProbes();
    if (fresh.empty()) return;
    for (auto& cp : fresh) {
        auto* entry = m_projectManager->findEntry(cp.storedPath);
        if (!entry) continue;
        // Worker captures size+mtime at probe time. Treat (0, 0) as
        // "stat failed" — skip the writeback so we re-probe next
        // session rather than persist a useless sentinel.
        if (cp.sizeBytes <= 0) continue;
        entry->lastProbeSizeBytes = cp.sizeBytes;
        entry->lastProbeMtimeUnix = cp.mtimeUnix;
        entry->cachedProbe        = std::move(cp.info);
    }
}

void Engine::updateTranscodeCacheDir() {
    if (!m_transcodeManager) return;
    std::filesystem::path cacheDir;
    if (m_projectManager && !m_projectManager->projectPath().empty()) {
        cacheDir = m_projectManager->projectPath().parent_path() / ".cache" / "hap";
    } else {
        cacheDir = std::filesystem::temp_directory_path() / "entity_hap_cache";
    }
    m_transcodeManager->setCacheDir(cacheDir);
}

void Engine::pollTranscodes() {
    if (!m_transcodeManager || !m_projectManager) return;

    std::vector<std::string> paths;
    for (const auto& e : m_projectManager->loadedMediaFiles()) paths.push_back(e.originalPath);

    // Failed jobs stay listed: the MediaBin shows them in red with Retry.
    for (const auto& path : paths) {
        const auto st = m_transcodeManager->statusOf(path);
        if (!st || st->state != TranscodeState::Done) continue;

        if (m_projectManager->findEntry(path)->pathKind == ProjectManager::PathKind::Managed) {
            auto& install  = m_transcodeInstalls[path];
            const auto now = std::chrono::steady_clock::now();
            if (now < install.nextTry) continue;
            if (keepMediaAsItIs() && fileIsOpenInClip(path)) {
                install.nextTry = now + std::chrono::seconds(1);
                continue;
            }
            if (!installManagedTranscode(path, st->outputPath)) continue;  // try again later
        } else {
            m_projectManager->setTranscodedPath(path, st->outputPath, st->variant);
            std::cout << "[Engine] Transcode done (Linked): " << path
                      << " -> " << st->outputPath << std::endl;
        }
        m_transcodeManager->remove(path);
    }
}

bool Engine::installManagedTranscode(const std::string& canonicalPath,
                                     const std::string& transcodedPath) {
    // Something else may have the file open for a moment: the metadata probe, a
    // virus scanner, a sync client. Each try interrupts the clips that play it,
    // so the wait doubles: about four minutes in all.
    static constexpr int  kMaxTries   = 9;
    static constexpr auto kFirstRetry = std::chrono::seconds(1);

    auto& install = m_transcodeInstalls[canonicalPath];
    const auto now = std::chrono::steady_clock::now();
    if (now < install.nextTry) return false;

    const auto clips = closeMediaFile(
        entity::utf8ToPath(m_projectManager->resolveMediaPath(canonicalPath)));
    const std::filesystem::path transcoded = entity::utf8ToPath(transcodedPath);
    const bool ok = m_projectManager->installTranscode(canonicalPath, transcoded);
    reopenClips(clips);

    if (ok) {
        reprobeMedia(canonicalPath);
        std::cout << "[Engine] Transcode done (Managed): " << canonicalPath
                  << "  archive=" << m_projectManager->findEntry(canonicalPath)->archivedOriginal
                  << std::endl;
    } else if (++install.tries < kMaxTries) {
        install.nextTry = now + kFirstRetry * (1 << (install.tries - 1));
        return false;
    } else {
        std::error_code ec;
        std::filesystem::remove(transcoded, ec);
        m_notices.post(NoticeCenter::Severity::Warning, NoticeCenter::Presentation::Toast,
                       "Transcode not used",
                       "\"" + canonicalPath + "\" could not be replaced by its HAP version. "
                       "Another program may have it open. The original is unchanged.",
                       "transcode-install");
    }
    m_transcodeInstalls.erase(canonicalPath);
    return true;
}

const std::vector<ProjectManager::MediaLibraryEntry>& Engine::getLoadedMediaFiles() const {
    static const std::vector<ProjectManager::MediaLibraryEntry> kEmpty;
    return m_projectManager ? m_projectManager->loadedMediaFiles() : kEmpty;
}

std::string Engine::resolveMediaPath(const std::string& storedPath) const {
    if (!m_projectManager) return storedPath;
    return m_projectManager->decoderPathFor(storedPath);
}

void Engine::removeMediaFromLibrary(const std::string& originalPath) {
    if (!m_projectManager) return;

    // Capture transcoded path before removing the entry.
    std::string transcoded;
    if (auto* e = m_projectManager->findEntry(originalPath)) {
        transcoded = e->transcodedPath;
    }

    // Cancel + reap any in-flight worker. Safe in any state — remove()
    // requests cancel + joins the thread.
    if (m_transcodeManager) m_transcodeManager->remove(originalPath);

    // Delete cached HAP file from disk. error_code variant so a missing
    // file (already cleaned up by hand, never finished transcoding, etc)
    // doesn't throw.
    if (!transcoded.empty()) {
        std::error_code ec;
        std::filesystem::remove(entity::utf8ToPath(transcoded), ec);
        if (ec) {
            std::cerr << "[Engine] Failed to delete cached HAP " << transcoded
                      << ": " << ec.message() << std::endl;
        }
    }

    m_projectManager->removeMediaFile(originalPath);
    std::cout << "[Engine] Removed from library: " << originalPath << std::endl;
}

ProjectManager::NonHapImportPolicy Engine::nonHapImportPolicy() const {
    return m_projectManager ? m_projectManager->nonHapImportPolicy()
                            : ProjectManager::NonHapImportPolicy::Ask;
}
void Engine::setNonHapImportPolicy(ProjectManager::NonHapImportPolicy policy) {
    if (m_projectManager) m_projectManager->setNonHapImportPolicy(policy);
}

void Engine::setInputColorSpaceOverride(const std::string& originalPath,
                                        const std::string& override) {
    if (!m_projectManager) return;
    auto* entry = m_projectManager->findEntry(originalPath);
    if (!entry) return;
    // First, so that no frame has to wait for it.
    if (auto* renderer = getRenderer()) renderer->prepareInputColorSpace(override);
    entry->inputColorSpaceOverride = override;
}

std::string Engine::inputColorSpaceOverride(const std::string& originalPath) const {
    if (!m_projectManager) return {};
    if (const auto* entry = m_projectManager->findEntry(originalPath)) {
        return entry->inputColorSpaceOverride;
    }
    return {};
}

const Engine::PendingImport* Engine::pendingImport() const {
    // One question at a time.
    if (m_pendingMediaDuplicate || m_pendingImports.empty()) return nullptr;
    return &m_pendingImports.front();
}

void Engine::resolvePendingImport(ImportMode mode,
                                   const std::string& subfolder,
                                   bool transcode,
                                   bool rememberStorage,
                                   bool rememberTranscode) {
    namespace fs = std::filesystem;

    if (m_pendingImports.empty()) return;
    const PendingImport p = std::move(m_pendingImports.front());
    m_pendingImports.pop_front();
    // "Don't ask again" also goes for the files already waiting.
    const ScopeExit askAgain([&] {
        if (!rememberStorage && !rememberTranscode) return;
        for (const PendingImport& next : std::exchange(m_pendingImports, {})) {
            // Asked about together, so they go to the same folder.
            onVideoFileSelected(next.sourceFilePath, rememberStorage ? subfolder : next.subfolder);
        }
    });

    // Persist user preferences before doing the work — even if the
    // import itself fails, the "don't ask again" choice should stick.
    if (rememberStorage) {
        m_settings.importStoragePolicy =
            (mode == ImportMode::Copy)
                ? Settings::ImportStoragePolicy::AlwaysCopy
                : Settings::ImportStoragePolicy::AlwaysLink;
        publishActiveSettings(m_settings);
        saveSettings(m_settings);  // best-effort; failure already logs
    }
    if (rememberTranscode && p.transcodeEligible && m_projectManager) {
        m_projectManager->setNonHapImportPolicy(
            transcode ? ProjectManager::NonHapImportPolicy::AlwaysTranscode
                      : ProjectManager::NonHapImportPolicy::NeverTranscode);
    }

    // Collision detection — Copy mode only, and only when a project is
    // loaded. Without one, applyImportMode falls back to Link and
    // there's no target to collide with.
    if (mode == ImportMode::Copy
        && m_projectManager
        && !m_projectManager->projectPath().empty()) {
        const fs::path projectRoot =
            m_projectManager->projectPath().parent_path();
        const fs::path contentDir =
            projectRoot / ProjectManager::kContentDir;
        const fs::path targetDir = entity::folderInside(contentDir, subfolder);
        const fs::path source = entity::utf8ToPath(p.sourceFilePath);
        const fs::path target = targetDir / source.filename();

        std::error_code ec;
        if (fs::exists(target, ec)) {
            // Stash the duplicate prompt and surface the second modal.
            // Carry the transcode decision so resolvePendingMediaDuplicate
            // can re-route through scheduleTranscode / ingestVideoClip
            // without re-asking the user.
            const fs::path suggested = nextNonCollidingPath(targetDir, source);
            PendingMediaDuplicate dup;
            dup.sourceFilePath    = p.sourceFilePath;
            dup.subfolder         = subfolder;
            dup.targetFilename    = entity::pathToUtf8(source.filename());
            dup.suggestedRenamed  = entity::pathToUtf8(suggested.filename());
            dup.mediaType         = p.mediaType;
            dup.transcodeEligible = p.transcodeEligible;
            dup.transcode         = transcode;
            m_pendingMediaDuplicate = std::move(dup);
            std::cout << "[Engine] Media import collision at "
                      << entity::pathToUtf8(target) << "; awaiting user decision."
                      << std::endl;
            return;
        }
    }

    // No collision (or Link mode) — proceed straight through.
    ProjectManager::PathKind importedKind = ProjectManager::PathKind::Linked;
    const std::string canonicalPath =
        applyImportMode(p.sourceFilePath, mode, subfolder, &importedKind,
                        DuplicateResolution::KeepBoth);
    if (canonicalPath.empty()) {
        std::cerr << "[Engine] resolvePendingImport: import failed for "
                  << p.sourceFilePath << std::endl;
        return;
    }

    finishImport(canonicalPath, importedKind, p.mediaType, p.transcodeEligible && transcode);
}

void Engine::cancelPendingImport() {
    if (m_pendingImports.empty()) return;
    std::cout << "[Engine] Media import cancelled: " << m_pendingImports.front().sourceFilePath
              << std::endl;
    m_pendingImports.pop_front();
}

void Engine::clearPendingImports() {
    m_pendingImports.clear();
    m_pendingMediaDuplicate.reset();
    m_pendingObjectImports.clear();
    m_pendingObjectDuplicate.reset();
}

const Engine::PendingMediaDuplicate* Engine::pendingMediaDuplicate() const {
    return m_pendingMediaDuplicate ? &*m_pendingMediaDuplicate : nullptr;
}

void Engine::resolvePendingMediaDuplicate(DuplicateResolution resolution) {
    if (!m_pendingMediaDuplicate) return;
    PendingMediaDuplicate p = *m_pendingMediaDuplicate;
    m_pendingMediaDuplicate.reset();

    ProjectManager::PathKind importedKind = ProjectManager::PathKind::Linked;
    const std::string canonicalPath = applyImportMode(
        p.sourceFilePath, ImportMode::Copy, p.subfolder, &importedKind,
        resolution);
    if (canonicalPath.empty()) {
        std::cerr << "[Engine] resolvePendingMediaDuplicate: import failed for "
                  << p.sourceFilePath << std::endl;
        return;
    }

    finishImport(canonicalPath, importedKind, p.mediaType, p.transcodeEligible && p.transcode);
}

void Engine::cancelPendingMediaDuplicate() {
    if (!m_pendingMediaDuplicate) return;
    std::cout << "[Engine] Media import cancelled: "
              << m_pendingMediaDuplicate->sourceFilePath << std::endl;
    m_pendingMediaDuplicate.reset();
}

const std::filesystem::path& Engine::getProjectPath() const {
    static const std::filesystem::path kEmpty;
    return m_projectManager ? m_projectManager->projectPath() : kEmpty;
}

void Engine::holdTitleBarForTesting(uint32_t ms) {
    ModalLoopTicker::holdTitleBarForTesting(m_window, ms);
}

void Engine::processEvents() {
    ZoneScopedN("processEvents");
    glfwPollEvents();

    // TODO: Handle input events
}

void Engine::update() {
    ZoneScopedN("Engine::update");
    auto t0 = std::chrono::high_resolution_clock::now();
    // Timeline.m_currentTime advancement moved to the show thread (see
    // Engine::showThreadMain). The editor used to advance Timeline by
    // m_timeAuthority->getDeltaTime() per editor tick, which coupled
    // playback pace to editor health and produced half-speed playback
    // during Win32 modal drags. Phase D move: show thread owns the per-
    // tick advance under all conditions.
    //
    // The editor still uses deltaTime to drive systems whose state lives
    // in the registry (SectionScheduler, AnimationSystem, DecodeSystem).
    // Those tick on the editor thread so registry writes stay on the sole
    // writer. They read Timeline's atomic m_currentTime fresh each tick.
    //
    // Use the editor-thread wall-clock delta, NOT m_timeAuthority->getDeltaTime()
    // (which is the show-thread's per-show-frame delta, refreshed only ~60Hz).
    // SectionScheduler::advanceContinuation integrates dt over editor ticks,
    // so feeding it the show-thread's cached dt makes phase advance at
    // editorTicksPerSecond × ~16.67ms × clip.fps instead of wallSeconds ×
    // clip.fps — section-break continuation runs at editor-loop speed.
    double deltaTime = m_editorDeltaTime;

    // Section break detection runs against the (show-thread-advanced)
    // timeline frame so AnimationSystem and DecodeSystem (below) see the
    // snapped frame when the playhead just crossed a break.
    if (m_sectionScheduler) {
        m_sectionScheduler->tick(deltaTime);
    }
    auto t1 = std::chrono::high_resolution_clock::now();

    // NOTE: updateClipVideos() moved to render() - must be called AFTER beginShowFrame()
    // because beginShowFrame() resets the show command list

    // Legacy single-clip decode (for backwards compatibility)
    if (m_decoder && m_decoder->isOpen() && m_currentFrame) {
        FrameNumber currentFrame = m_timeline->getCurrentFrame();
        if (currentFrame != m_currentFrame->frameNumber) {
            Result result = m_decoder->decodeFrame(currentFrame, *m_currentFrame);
            m_currentFrame->valid = (result == Result::Success);
        }
    }
    auto t2 = std::chrono::high_resolution_clock::now();

    // Update Director + Renderer-side systems by hand. CompositorSystem
    // stays out of this list -- it must run inside render() between
    // beginShowFrame/endShowFrame so its draw calls land on a recording command
    // list. Order: Animation (Director) -> Decode (Renderer). DecodeSystem
    // doesn't depend on Animation; the order is "Director-side first,
    // Renderer-side second" to match the eventual director.tick() ->
    // renderer.tick() split (subtask 8).
    if (m_animationSystem) {
        m_animationSystem->setOpenPrecomp(m_openPrecomp, openTimeline()->getCurrentFrame());
        m_animationSystem->update(m_registry, static_cast<float>(deltaTime));
        if (m_held) m_animationSystem->update(m_held->registry(), static_cast<float>(deltaTime));
    }
    // Reconcile the ContentRouting library (auto-direct per-Screen,
    // cascade-delete on Screen destroy, name autosync). Runs before any
    // snapshot bake so ContentRoutingRef -> asset resolution sees a
    // consistent library state (ADR-0022).
    if (m_routingLibrarySystem) {
        m_routingLibrarySystem->update(m_registry, static_cast<float>(deltaTime));
    }
    // Local input sources → Muncher input bus. Joystick takes priority
    // over keyboard; both share the same "only WRITE while active"
    // guard so scripts / OSC plugins can drive the channels when no
    // local input source is engaged. Single namespace (muncher.input.x/.y)
    // means a gameplay system never cares which source produced the
    // value.
    if (m_inputBus) {
        // 1) Joystick. Polled every tick on slot 1 only (every-slot scans
        //    every tick triggered enough per-tick overhead to destabilize
        //    the screenshot pipeline under heavy compositor load). GLFW's
        //    stick-Y is -1=up / +1=down, matching the image-coord
        //    convention used by the show-side render — no flip needed.
        //    Small deadzone on top of the gameplay-side deadzone so
        //    noisy sticks don't dribble input.
        float jx = 0.0f, jy = 0.0f;
        bool  joystickActive = false;
        if (glfwJoystickPresent(GLFW_JOYSTICK_1)) {
            int axesCount = 0;
            const float* axes = glfwGetJoystickAxes(GLFW_JOYSTICK_1, &axesCount);
            if (axes && axesCount >= 2) {
                constexpr float kJoyDeadzone = 0.15f;
                jx = (std::fabs(axes[0]) > kJoyDeadzone) ? axes[0] : 0.0f;
                jy = (std::fabs(axes[1]) > kJoyDeadzone) ? axes[1] : 0.0f;
                joystickActive = (jx != 0.0f || jy != 0.0f);
            }
        }

        // 2) Keyboard. Gated on ImGui WantTextInput so typing in fields
        //    doesn't smear into movement.
        float kx = 0.0f, ky = 0.0f;
        bool  keyboardActive = false;
        if (m_window && !ImGui::GetIO().WantTextInput) {
            const bool w     = glfwGetKey(m_window, GLFW_KEY_W)     == GLFW_PRESS;
            const bool s     = glfwGetKey(m_window, GLFW_KEY_S)     == GLFW_PRESS;
            const bool a     = glfwGetKey(m_window, GLFW_KEY_A)     == GLFW_PRESS;
            const bool d     = glfwGetKey(m_window, GLFW_KEY_D)     == GLFW_PRESS;
            const bool up    = glfwGetKey(m_window, GLFW_KEY_UP)    == GLFW_PRESS;
            const bool down  = glfwGetKey(m_window, GLFW_KEY_DOWN)  == GLFW_PRESS;
            const bool left  = glfwGetKey(m_window, GLFW_KEY_LEFT)  == GLFW_PRESS;
            const bool right = glfwGetKey(m_window, GLFW_KEY_RIGHT) == GLFW_PRESS;
            kx = ((d || right) ? 1.0f : 0.0f) - ((a || left) ? 1.0f : 0.0f);
            ky = ((s || down)  ? 1.0f : 0.0f) - ((w || up)   ? 1.0f : 0.0f);
            keyboardActive = (kx != 0.0f) || (ky != 0.0f);
        }

        // 3) Merge + write. Joystick > keyboard. While neither is active,
        //    issue one trailing zero-write (so the player stops cleanly
        //    when the local source releases) and then stop writing — leaves
        //    the channel free for scripts / OSC to drive.
        if (joystickActive) {
            m_inputBus->setFloat("muncher.input.x", jx);
            m_inputBus->setFloat("muncher.input.y", jy);
            m_muncherKeyboardActive = true;  // re-used to track "any local source active"
        } else if (keyboardActive) {
            m_inputBus->setFloat("muncher.input.x", kx);
            m_inputBus->setFloat("muncher.input.y", ky);
            m_muncherKeyboardActive = true;
        } else if (m_muncherKeyboardActive) {
            m_inputBus->setFloat("muncher.input.x", 0.0f);
            m_inputBus->setFloat("muncher.input.y", 0.0f);
            m_muncherKeyboardActive = false;
        }
    }
    // TextSystem rasterizes dirty TextLayerState components into video-pool
    // slots. Runs before GenerativeSystem so the textureSlot is settled
    // before the generative snapshot bake reads it. Editor-thread only.
    if (m_textSystem) {
        m_textSystem->setHeldSlots(m_held ? &m_held->textSlots() : nullptr);
        m_textSystem->update(m_registry, static_cast<float>(deltaTime));
        // Only text that came in over OSC. The held program draws into its own textures.
        m_textSystem->setHeldSlots(nullptr);
        if (m_held) m_textSystem->update(m_held->registry(), static_cast<float>(deltaTime));
    }
    // GenerativeSystem ticks after AnimationSystem so any animated parameter
    // on a generative layer (e.g. a future opacity track) is settled before
    // the sim reads it. Same threading constraint as AnimationSystem — editor
    // thread only; show thread reads the baked snapshot (Phase 2 wiring).
    if (m_generativeSystem) {
        m_generativeSystem->update(m_registry, static_cast<float>(deltaTime));
        if (m_held) m_generativeSystem->update(m_held->registry(), static_cast<float>(deltaTime));
    }
    // #27 — drain ContentScanner deltas just before DecodeSystem so any
    // freshly-discovered file is decoder-ready this same frame.
    drainContentScannerDeltas();
    updateModelLocks();
    if (m_decodeSystem) {
        m_decodeSystem->update(playingRegistry(), static_cast<float>(deltaTime));
    }
    if (m_audioSystem) {
        m_audioSystem->update(playingRegistry(), static_cast<float>(deltaTime));
    }
    updateTake();
    // Seek-sync gate: poll readiness and release when all active decoders
    // (video + audio) have prerolled to the parked frame.  No-ops when the
    // gate is not engaged.  Ticked after AudioSystem so worker readiness
    // reflects this tick's steering decisions.
    if (m_seekSyncController) {
        m_seekSyncController->tick(m_timeline);
    }

    // Upload any Model meshes that don't yet have GPU resources.
    // Pacing rules:
    //   1. Cold-start gate: skip until the show thread has presented at least
    //      one frame. This prevents the first-frame TDR where a large mesh
    //      upload races the show thread's first compositor present.
    //   2. Steady-state cap: at most one successful upload per editor tick,
    //      spreading N dirty Models across N ticks instead of one burst.
    //      Failed-upload marker writes still complete this tick.
    if (m_showFrameCount.load(std::memory_order_acquire) < 1) {
        // Show thread hasn't presented yet; defer all mesh uploads.
    } else if (auto* stage = m_renderer ? m_renderer->stageRenderer() : nullptr) {
        auto modelView = m_registry.view<Model>();
        for (auto [e, m] : modelView.each()) {
            if (!m.gpuResourcesValid && !m.gpuUploadFailed && m.mesh.isValid()) {
                // Sampled first: a free finishing during a failed upload must
                // still count as "try again".
                const bool slotsFreeing = m_renderer->slotFreesPending();
                uint32_t slot = stage->uploadMeshImmediate(m.mesh.vertices, m.mesh.indices);
                if (slot != UINT32_MAX) {
                    m.vertexBufferSlot = slot;
                    m.indexBufferSlot  = slot;
                    m.gpuResourcesValid = true;
                    break;  // one successful upload per tick — pace the GPU
                } else if (slotsFreeing) {
                    break;  // the last project's slots are on their way: retry
                } else {
                    std::cerr << "[Engine] MeshUploader slot pool exhausted for model '"
                              << m.name << "' - mesh will not render" << std::endl;
                    m.gpuUploadFailed = true;
                    // Don't break on failure — just a marker write.
                }
            }
        }
    }

    auto t3 = std::chrono::high_resolution_clock::now();

    // Log timing if any stage took > 50ms
    auto timelineMs = std::chrono::duration_cast<std::chrono::milliseconds>(t1 - t0).count();
    auto legacyDecodeMs = std::chrono::duration_cast<std::chrono::milliseconds>(t2 - t1).count();
    auto systemsMs = std::chrono::duration_cast<std::chrono::milliseconds>(t3 - t2).count();
    auto totalMs = std::chrono::duration_cast<std::chrono::milliseconds>(t3 - t0).count();
    const double totalMsD = std::chrono::duration<double, std::milli>(t3 - t0).count();
    TracyPlot("Editor frame ms", totalMsD);

    if (totalMs > 50) {
        std::cout << "[UPDATE TIMING] Total=" << totalMs << "ms"
                  << " (timeline=" << timelineMs
                  << ", legacyDecode=" << legacyDecodeMs
                  << ", systems=" << systemsMs << ")" << std::endl;
    }
}

double Engine::getDeltaTime() const {
    return m_timeAuthority ? m_timeAuthority->getDeltaTime() : 0.0;
}

double Engine::getElapsedTime() const {
    return m_timeAuthority ? m_timeAuthority->getElapsedTime() : 0.0;
}

uint64_t Engine::getFrameCount() const {
    return m_timeAuthority ? m_timeAuthority->getFrameCount() : 0;
}

uint64_t Engine::getMeshUploadCount() const {
    if (auto* stage = m_renderer ? m_renderer->stageRenderer() : nullptr) {
        return stage->getMeshUploadCount();
    }
    return 0;
}

std::size_t Engine::getShowMeshCount() const {
    return m_outputManager ? m_outputManager->showMeshCount() : 0;
}

std::uint64_t Engine::getProjectorMeshDraws() const {
    return m_outputManager ? m_outputManager->projectorMeshDraws() : 0;
}

void Engine::render() {
    ZoneScopedN("Engine::render");
    // Handle pending resize before starting a new frame
    if (m_resizePending && m_renderer && m_renderer->isInitialized()) {
        const Result result = m_renderer->resize(m_pendingWidth, m_pendingHeight);
        if (result == Result::Success) {
            std::cout << "Applied deferred resize to " << m_pendingWidth
                      << "x" << m_pendingHeight << std::endl;
            m_windowWidth  = m_pendingWidth;
            m_windowHeight = m_pendingHeight;
            m_resizePending = false;
        } else if (result == Result::NotReady && !m_renderer->isDeviceLost()
                   && std::chrono::steady_clock::now() < m_resizeRetryDeadline) {
            // #91: resize() deferred — waitForGpu abandoned its drain on a
            // live device; back buffers untouched. This frame renders at the
            // old size; retry next frame until the deadline armed in
            // onWindowResize passes.
            std::cerr << "[Engine] resize deferred (GPU drain abandoned) - retrying" << std::endl;
        } else {
            // Hard failure (Result::Failure — back buffers already torn down),
            // device lost (recovery path owns the swap chain from here), or the
            // retry deadline elapsed. No retry: a hard failure returns with the
            // render targets Reset, so retrying re-renders into null targets.
            std::cerr << "Failed to resize D3D12 renderer!" << std::endl;
            m_resizePending = false;
        }
    }

    if (m_renderer && m_renderer->isInitialized()) {
        // File-association entry point (apps/editor/main.cpp -> opens
        // .entity directly via OS double-click): same two-frame
        // handshake as the launcher's Open action, but with no
        // launcher behind it. Frame N: paint the "Loading..." overlay
        // alone and present so the user sees something instead of a
        // blank window during the deserialize freeze. Frame N+1: run
        // the blocking load with that overlay still on the front
        // buffer. On failure, fall back to the launcher (recoverable).
        if (!m_pendingFileAssociationLoad.empty() && !m_showLauncher) {
            if (!m_renderer->beginEditorFrame()) {
                m_renderer->endEditorFrame();  // device lost: skip the frame
                return;
            }
            m_renderer->clear(0.05f, 0.06f, 0.08f, 1.0f);
            m_renderer->beginImGuiFrame();
            paintLauncherLoadingOverlay(m_pendingFileAssociationLoad);
            m_renderer->endImGuiFrame();
            m_renderer->endEditorFrame();

            if (m_fileAssocPhase == FileAssocPhase::Idle) {
                // Frame N — overlay presented, defer the load to N+1
                // so the user gets a dedicated frame of feedback.
                m_fileAssocPhase = FileAssocPhase::OverlayStaged;
                return;
            }
            // Frame N+1 — overlay is on the front buffer. Run the load.
            auto path = std::move(m_pendingFileAssociationLoad);
            m_pendingFileAssociationLoad.clear();
            auto recoveryOriginal = std::move(m_pendingRecoveryOriginalPath);
            m_pendingRecoveryOriginalPath.clear();
            m_fileAssocPhase = FileAssocPhase::Idle;
            const bool loaded = recoveryOriginal.empty()
                ? loadProject(path)
                : loadRecoveredProject(path, recoveryOriginal);
            if (!loaded) {
                std::cerr << "[Engine] file-association load failed for "
                          << path << " - falling back to launcher." << std::endl;
                showLauncher();
            }
            return;
        }

        // ADR-0009 — Launcher mode: skip the compositor + outputs pass
        // entirely; just clear, run an ImGui frame containing the
        // launcher, and present. Avoids touching scene-state-dependent
        // systems (CompositorSystem, OutputManager) before a project
        // exists.
        if (m_showLauncher) {
            if (!m_renderer->beginEditorFrame()) {
                m_renderer->endEditorFrame();  // device lost: skip the frame
                return;
            }
            m_renderer->clear(0.05f, 0.06f, 0.08f, 1.0f);
            m_renderer->beginImGuiFrame();

            // Frame N+1 of the open handshake: a pending load was
            // staged last frame. Paint the overlay alone (no launcher
            // UI — the user already chose), present, *then* run the
            // blocking load. The just-presented frame stays on the
            // swap chain's front buffer for the entire freeze, so the
            // user keeps seeing "Loading..." while the main thread is
            // stalled in loadProject().
            if (!m_pendingLauncherLoad.empty()) {
                paintLauncherLoadingOverlay(m_pendingLauncherLoad);
                m_renderer->endImGuiFrame();
                m_renderer->endEditorFrame();
                auto path = std::move(m_pendingLauncherLoad);
                m_pendingLauncherLoad.clear();
                onLauncherOpenProject(path);
                return;
            }

            if (m_launcher) {
                auto result = m_launcher->render();
                switch (result.action) {
                    case ProjectLauncher::Action::Open:
                        // Frame N: stage the load and paint the overlay
                        // on top of the launcher. The actual load runs
                        // on frame N+1 (above) so the user gets a full
                        // dedicated frame of "Loading..." before the
                        // freeze begins.
                        m_pendingLauncherLoad = result.path;
                        paintLauncherLoadingOverlay(result.path);
                        m_renderer->endImGuiFrame();
                        m_renderer->endEditorFrame();
                        return;
                    case ProjectLauncher::Action::Quit:
                        requestExit();
                        break;
                    case ProjectLauncher::Action::None:
                        break;
                }
            }
            // A failed open lands here (launcher Open, file association,
            // or a partial load that closed the project): say why.
            m_notices.render();
            m_renderer->endImGuiFrame();
            m_renderer->endEditorFrame();
            return;
        }

        // Editor frame: back-buffer clear, ImGui, editor Present.
        // Show-side work (copy uploads, compositor, output draws, endShowFrame)
        // now runs in showThreadMain().
        //
        // On a lost device (latched by either thread) there is no editor
        // command list: skip the whole frame (ImGui windows such as the
        // Stage view would otherwise record into a null list) and let the
        // device-lost check at the end of this loop iteration post
        // DeviceLost and run the autosave.
        if (!m_renderer->beginEditorFrame()) {
            m_renderer->endEditorFrame();
            return;
        }

        // Clear back buffer to the editor background color.
        m_renderer->clear(0.0f, 0.5f, 0.6f, 1.0f);

        // Phase 11: apply any pending ImGui ini blob (workspace switch /
        // showfile layout) at this frame boundary — BEFORE beginImGuiFrame()'s
        // ImGui::NewFrame(). Applying mid-frame rebuilds the dock tree under
        // already-submitted windows and loses the restored tab selection.
        if (m_windowManager) {
            m_windowManager->flushPendingIniApply();
        }

        // Begin ImGui frame for UI rendering
        m_renderer->beginImGuiFrame();

        // Render window manager (DockSpace and all windows)
        if (m_windowManager) {
            m_windowManager->render();
        }

        // Indexing UI: modal during the post-load probe sweep, toast for
        // live drops once the editor is interactive. The two are mutually
        // exclusive (renderIndexingToast bails if the modal is active).
        renderProjectLoadModal();
        renderIndexingToast();

        // Open/save/autosave failure notices (modal or toast).
        m_notices.render();
        renderUnsavedChangesPrompt();

        // End ImGui frame and render UI
        m_renderer->endImGuiFrame();

        m_renderer->endEditorFrame();
    }
}

void Engine::onWindowResize(uint32_t width, uint32_t height) {
    // Handle minimized window (width/height = 0)
    if (width == 0 || height == 0) {
        std::cout << "Window minimized, skipping resize..." << std::endl;
        return;
    }

    // Enforce minimum window size
    constexpr uint32_t MIN_WIDTH = 640;
    constexpr uint32_t MIN_HEIGHT = 480;

    uint32_t newWidth = width;
    uint32_t newHeight = height;

    if (newWidth < MIN_WIDTH) newWidth = MIN_WIDTH;
    if (newHeight < MIN_HEIGHT) newHeight = MIN_HEIGHT;

    // Store pending resize - will be applied at the start of next frame
    // This prevents deadlock when resize happens mid-frame
    m_resizePending = true;
    // #91: arm the retry window for a deferred (NotReady) resize — bounds
    // ATTEMPTS, see m_resizeRetryDeadline. Only (re)armed here.
    m_resizeRetryDeadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
    m_pendingWidth = newWidth;
    m_pendingHeight = newHeight;

    std::cout << "Window resize requested to " << newWidth << "x" << newHeight << " (deferred)" << std::endl;
}

void Engine::onKeyEvent(int key, int scancode, int action, int mods) {
    // Mark unused parameters to avoid warnings
    (void)scancode;

    // Allow REPEAT events only for a small allowlist of keys where holding
    // makes sense (frame-step arrows). Everything else stays press-only so
    // accidental hold-Ctrl+Z doesn't undo a hundred edits.
    const bool isRepeatableKey = (key == GLFW_KEY_LEFT) || (key == GLFW_KEY_RIGHT);
    if (action == GLFW_PRESS) {
        // ok — fall through
    } else if (action == GLFW_REPEAT && isRepeatableKey) {
        // ok — fall through
    } else {
        return;
    }

    // Don't handle shortcuts if user is actively typing in a text field
    // WantTextInput is more specific than WantCaptureKeyboard - it's only true
    // when a text input widget is active and accepting input
    ImGuiIO& io = ImGui::GetIO();
    if (io.WantTextInput) {
        return;
    }

    // Check for Ctrl modifier
    bool ctrlPressed = (mods & GLFW_MOD_CONTROL) != 0;
    bool shiftPressed = (mods & GLFW_MOD_SHIFT) != 0;
    const bool mouseHeld = ImGui::IsMouseDown(ImGuiMouseButton_Left);

    // ESC = panic stop for live performances. If any Physical output is
    // currently driving a display, ESC disables them all so the editor
    // becomes visible again. Otherwise ESC is a no-op — closing the app
    // is reserved for the OS close button / File menu / Alt+F4 so an
    // accidental ESC mid-show can't kill the whole program.
    if (key == GLFW_KEY_ESCAPE) {
        bool killedAny = false;
        if (m_outputManager) {
            auto view = m_registry.view<OutputDisplay>();
            for (auto [entity, output] : view.each()) {
                // Disable every enabled physical output, window or not —
                // don't gate on outputWindowSlot: it's a display mirror
                // that lags the show thread's window map (issue #76), and
                // a panic stop that skips a just-created window is worse
                // than a redundant disable message (which is a no-op).
                // publishSetOutputEnabled writes enabled=false into the
                // registry (single chokepoint) and the show side's disable
                // tombstone stops lazy creation from resurrecting the
                // window off a stale RenderFrame mid-panic.
                if (output.isPhysical() && output.enabled) {
                    publishSetOutputEnabled(bus::SetOutputEnabled{
                        static_cast<std::uint64_t>(entity), false});
                    killedAny = true;
                }
            }
        }
        if (killedAny) {
            std::cout << "ESC pressed: disabled active physical outputs." << std::endl;
        }
        return;
    }

    // Timeline keyboard shortcuts (only if timeline exists)
    if (m_timeline) {
        switch (key) {
            case GLFW_KEY_SPACE:
                // Hybrid GO / play-pause. When the SectionScheduler has parked
                // the playhead at a break, spacebar is GO (advance one frame
                // past the break and resume play). Otherwise it's the standard
                // toggle. Both paths route through CommandDispatcher for
                // recording / scriptability.
                if (m_commandDispatcher) {
                    if (m_timeline && m_timeline->isParkedAtBreak()) {
                        m_commandDispatcher->enqueue(std::make_unique<SectionGoCommand>());
                    } else {
                        m_commandDispatcher->enqueue(std::make_unique<TogglePlayPauseCommand>());
                    }
                }
                break;

            case GLFW_KEY_K:
                // K = Pause (industry standard)
                if (m_commandDispatcher) {
                    m_commandDispatcher->enqueue(std::make_unique<PauseCommand>());
                }
                break;

            case GLFW_KEY_J:
                // J = Step backward one frame at the timeline's frame rate.
                // StepBackwardCommand handles the pause-then-step semantics.
                if (!m_openPrecomp.empty()) {
                    Timeline* inner = openTimeline();
                    inner->seekToFrame(std::max<FrameNumber>(inner->getCurrentFrame() - 1, 0));
                } else if (m_commandDispatcher) {
                    m_commandDispatcher->enqueue(std::make_unique<StepBackwardCommand>(1));
                }
                if (m_timelineWidget) m_timelineWidget->ensurePlayheadVisible();
                break;

            case GLFW_KEY_L:
                // L = Step forward one frame at the timeline's frame rate.
                if (ctrlPressed) break;  // the layout lock, below
                if (!m_openPrecomp.empty()) {
                    openTimeline()->seekToFrame(openTimeline()->getCurrentFrame() + 1);
                } else if (m_commandDispatcher) {
                    m_commandDispatcher->enqueue(std::make_unique<StepForwardCommand>(1));
                }
                if (m_timelineWidget) m_timelineWidget->ensurePlayheadVisible();
                break;

            case GLFW_KEY_LEFT:
                // Left arrow = step back by one zoom-tick increment.
                // Standard timeline convention. GLFW_REPEAT is allowed for this key
                // (allowlisted at the top of the handler) so holding the
                // arrow scrubs continuously by tick increments.
                {
                    FrameNumber step = m_timelineWidget ? m_timelineWidget->framesPerTick() : 1;
                    FrameNumber cur = openTimeline()->getCurrentFrame();
                    FrameNumber target = cur > step ? cur - step : 0;
                    // Snap target to the tick grid so repeated presses don't
                    // drift off-grid when the playhead started between ticks
                    // (e.g. landed mid-tick from playback then user hit Left).
                    target = (target / step) * step;
                    openTimeline()->seekToFrame(target);
                }
                if (m_timelineWidget) m_timelineWidget->ensurePlayheadVisible();
                break;

            case GLFW_KEY_RIGHT:
                // Right arrow = step forward by one zoom-tick increment.
                // Holding repeats (allowlisted for REPEAT events).
                {
                    FrameNumber step = m_timelineWidget ? m_timelineWidget->framesPerTick() : 1;
                    FrameNumber cur = openTimeline()->getCurrentFrame();
                    // Snap cur up to the next tick boundary, then add step.
                    // Without the snap, repeated presses from a mid-tick start
                    // would forever-step from a non-aligned position.
                    FrameNumber aligned = ((cur + step - 1) / step) * step;
                    FrameNumber target = (aligned == cur) ? cur + step : aligned;
                    Timecode targetTime = openTimeline()->frameToTime(target);
                    if (targetTime < openTimeline()->getDuration()) {
                        openTimeline()->seekToFrame(target);
                    }
                }
                if (m_timelineWidget) m_timelineWidget->ensurePlayheadVisible();
                break;

            case GLFW_KEY_HOME:
                // Home = Go to start
                openTimeline()->seek(0);
                if (m_timelineWidget) m_timelineWidget->ensurePlayheadVisible();
                break;

            case GLFW_KEY_END:
                // End = Go to end of timeline duration
                openTimeline()->seek(openTimeline()->getDuration());
                if (m_timelineWidget) m_timelineWidget->ensurePlayheadVisible();
                break;

            case GLFW_KEY_S:
                // S = Split clip at playhead. Guard modifiers so Ctrl+S
                // / Ctrl+Shift+S fall through to the global Save shortcut
                // instead of splitting AND saving on the same keypress.
                if (!ctrlPressed && !shiftPressed) {
                    const entt::entity selectedClip = openTimeline()->getSelectedClip();
                    if (selectedClip != entt::null && m_commandDispatcher) {
                        m_commandDispatcher->enqueue(std::make_unique<SplitClipCommand>(
                            static_cast<uint32_t>(selectedClip), openTimeline()->getCurrentFrame()));
                    }
                }
                break;

            case GLFW_KEY_D:
                // Ctrl+D = Duplicate selected clip (undoable via DuplicateClipCommand)
                if (ctrlPressed && !shiftPressed) {
                    entt::entity selectedClip = openTimeline()->getSelectedClip();
                    if (selectedClip != entt::null && m_commandDispatcher) {
                        m_commandDispatcher->enqueue(std::make_unique<DuplicateClipCommand>(
                            static_cast<uint32_t>(selectedClip)));
                    }
                }
                break;

            case GLFW_KEY_C:
                // Ctrl+C = Copy the selection to the in-process clipboard.
                // Phase 13: a multi-selection (>1) copies as a group — use the
                // default ctor so CopyClipCommand reads getSelectedClips();
                // a single clip keeps the explicit-entity path.
                if (ctrlPressed && !shiftPressed && m_commandDispatcher) {
                    if (openTimeline()->getSelectedClips().size() > 1) {
                        m_commandDispatcher->enqueue(std::make_unique<CopyClipCommand>());
                    } else {
                        entt::entity selectedClip = openTimeline()->getSelectedClip();
                        if (selectedClip != entt::null) {
                            m_commandDispatcher->enqueue(std::make_unique<CopyClipCommand>(
                                static_cast<uint32_t>(selectedClip)));
                        }
                    }
                }
                break;

            case GLFW_KEY_V:
                // Ctrl+V = Paste clipboard at playhead on selected track.
                if (ctrlPressed && !shiftPressed && m_commandDispatcher) {
                    m_commandDispatcher->enqueue(std::make_unique<PasteClipCommand>());
                }
                break;

            case GLFW_KEY_X:
                // Ctrl+X = Cut selected clip (Copy + Delete).
                if (ctrlPressed && !shiftPressed) {
                    entt::entity selectedClip = openTimeline()->getSelectedClip();
                    if (selectedClip != entt::null && m_commandDispatcher) {
                        m_commandDispatcher->enqueue(
                            openTimeline()->getSelectedClips().size() > 1
                                ? std::make_unique<CutClipCommand>()
                                : std::make_unique<CutClipCommand>(
                                      static_cast<uint32_t>(selectedClip)));
                    }
                }
                break;

            case GLFW_KEY_DELETE:
                // Delete = delete the selection. Routed through the command
                // dispatcher so it lands on the undo stack (Ctrl+Z restores).
                // Phase 12: a multi-selection (>1) goes through the group
                // DeleteClipsCommand (single undo step); a single clip keeps
                // the original DeleteClipCommand path.
                // Ctrl+Shift+Delete removes the selected time, below.
                if (!(ctrlPressed && shiftPressed)) {
                    // A keyframe selection wins over the clip selection: the
                    // keyframes live *inside* the selected clip, so deleting the
                    // clip out from under them is never what Delete meant.
                    if (!ctrlPressed && !shiftPressed &&
                        m_timelineWidget && m_timelineWidget->hasKeyframeSelection()) {
                        m_timelineWidget->deleteSelectedKeyframes();
                        break;
                    }
                    const auto& sel = openTimeline()->getSelectedClips();
                    if (m_commandDispatcher && sel.size() > 1) {
                        // Fix A: capture the (track,layer) targets NOW, at
                        // enqueue, instead of letting the command read the live
                        // selection at execute time. A SelectClip queued ahead
                        // of an empty-target DeleteClips would otherwise delete
                        // the post-select set (script-interleaving data loss).
                        std::vector<DeleteClipsCommand::TrackClip> targets;
                        for (entt::entity e : sel) {
                            auto tc = openTimeline()->clipIndices(e);
                            if (tc.first >= 0) targets.emplace_back(tc.first, tc.second);
                        }
                        m_commandDispatcher->enqueue(
                            std::make_unique<DeleteClipsCommand>(std::move(targets)));
                    } else {
                        entt::entity selectedClip = openTimeline()->getSelectedClip();
                        if (selectedClip != entt::null && m_commandDispatcher) {
                            m_commandDispatcher->enqueue(std::make_unique<DeleteClipCommand>(
                                static_cast<uint32_t>(selectedClip)));
                        }
                    }
                }
                break;

            default:
                break;
        }
    }

    // Global shortcuts (work even without timeline focus)
    switch (key) {
        case GLFW_KEY_S:
            // Ctrl+Shift+S = Save As; Ctrl+S = Save (prompts if no path yet)
            if (ctrlPressed && shiftPressed) {
                saveProjectAsInteractive();
            } else if (ctrlPressed) {
                saveProjectInteractive();
            }
            break;

        case GLFW_KEY_O:
            // Ctrl+O = Open project via native dialog
            if (ctrlPressed) {
                openProjectInteractive();
            }
            break;

        case GLFW_KEY_L:
            // Ctrl+L = Toggle layout lock
            if (ctrlPressed && m_windowManager) {
                bool newState = !m_windowManager->isLayoutLocked();
                m_windowManager->setLayoutLocked(newState);
                std::cout << "[Engine] Layout " << (newState ? "locked" : "unlocked") << std::endl;
            }
            break;

        case GLFW_KEY_Z:
            // Ctrl+Z = Undo, Ctrl+Shift+Z = Redo. Not while the mouse is held: a
            // drag records where it started, and undo would move that.
            if (ctrlPressed && m_commandDispatcher && !mouseHeld) {
                if (shiftPressed) {
                    m_commandDispatcher->redo(*this);
                } else {
                    m_commandDispatcher->undo(*this);
                }
            }
            break;

        case GLFW_KEY_Y:
            // Ctrl+Y = Redo (Windows convention; Ctrl+Shift+Z also works).
            if (ctrlPressed && m_commandDispatcher && !mouseHeld) {
                m_commandDispatcher->redo(*this);
            }
            break;

        case GLFW_KEY_I:
            // Ctrl+Shift+I = Insert time at the active range selection.
            // Same path as the Edit menu item — go through CommandDispatcher
            // so it's undoable + recordable.
            if (ctrlPressed && shiftPressed && m_timelineWidget && m_commandDispatcher
                && m_timelineWidget->hasRangeSelection()) {
                FrameNumber startF = openTimeline()->timeToFrame(m_timelineWidget->getRangeStart());
                FrameNumber endF   = openTimeline()->timeToFrame(m_timelineWidget->getRangeEnd());
                FrameNumber dur = endF - startF;
                if (dur > 0) {
                    m_commandDispatcher->enqueue(std::make_unique<RippleInsertTimeCommand>(startF, dur));
                    m_timelineWidget->clearRangeSelection();
                }
            }
            break;

        case GLFW_KEY_DELETE:
            // Ctrl+Shift+Delete = Remove selected time. (Plain Delete is left
            // alone — that's the existing clip-delete shortcut.)
            if (ctrlPressed && shiftPressed && m_timelineWidget && m_commandDispatcher
                && m_timelineWidget->hasRangeSelection()) {
                FrameNumber startF = openTimeline()->timeToFrame(m_timelineWidget->getRangeStart());
                FrameNumber endF   = openTimeline()->timeToFrame(m_timelineWidget->getRangeEnd());
                if (endF > startF) {
                    m_commandDispatcher->enqueue(std::make_unique<RippleDeleteTimeCommand>(startF, endF));
                    m_timelineWidget->clearRangeSelection();
                }
            }
            break;

        default:
            break;
    }
}

void Engine::testComponents() {
    std::cout << "\n========================================" << std::endl;
    std::cout << "Phase 3: Testing ECS Components" << std::endl;
    std::cout << "========================================\n" << std::endl;

    // Track all test entities for cleanup
    std::vector<entt::entity> testEntities;

    // Test 1: Transform Component
    std::cout << "Test 1: Transform Component" << std::endl;
    {
        auto entity = m_registry.create();
        testEntities.push_back(entity);
        auto& transform = m_registry.emplace<Transform>(entity);

        transform.setPosition(glm::vec3(100.0f, 200.0f, 0.0f));
        transform.setRotation(glm::vec3(0.0f, 0.0f, 45.0f));
        transform.setScale(glm::vec3(2.0f, 2.0f, 1.0f));

        const glm::mat4& matrix = transform.getMatrix();

        assert(transform.dirty == false); // Matrix should be updated
        assert(matrix[3][0] == 100.0f);   // Translation X
        assert(matrix[3][1] == 200.0f);   // Translation Y

        std::cout << "  ✓ Transform matrix calculation works" << std::endl;
        std::cout << "  ✓ Position: (" << transform.position.x << ", "
                  << transform.position.y << ", " << transform.position.z << ")" << std::endl;
    }

    // Test 2: MediaLayer Component
    std::cout << "\nTest 2: MediaLayer Component" << std::endl;
    {
        auto entity = m_registry.create();
        testEntities.push_back(entity);
        auto& layer = m_registry.emplace<MediaLayer>(entity);

        layer.zOrder = 5;
        layer.opacity = 0.75f;
        layer.blendMode = BlendMode::Add;
        layer.visible = true;

        assert(layer.shouldRender() == true);
        assert(layer.getOpacity() == 0.75f);

        layer.opacity = -0.5f;
        assert(layer.getOpacity() == 0.0f); // Should clamp to 0

        layer.opacity = 1.5f;
        assert(layer.getOpacity() == 1.0f); // Should clamp to 1

        layer.visible = false;
        assert(layer.shouldRender() == false);

        std::cout << "  ✓ MediaLayer opacity clamping works" << std::endl;
        std::cout << "  ✓ MediaLayer visibility check works" << std::endl;
    }

    // Test 3: Clip Component
    std::cout << "\nTest 3: Clip Component" << std::endl;
    {
        // Create TimelineSystem for testing clip logic
        TimelineSystem timelineSystem;

        auto entity = m_registry.create();
        testEntities.push_back(entity);
        auto& clip = m_registry.emplace<Clip>(entity);

        clip.filepath = "test_video.mov";
        clip.mediaType = MediaType::VideoProRes4444;
        clip.startFrame = 100;
        clip.duration = 150;
        clip.mediaStartFrame = 0;
        clip.framerate = 30.0;
        clip.width = 1920;
        clip.height = 1080;
        clip.hasAlpha = true;

        // Use TimelineSystem instead of component methods
        assert(timelineSystem.containsFrame(clip, 100) == true);
        assert(timelineSystem.containsFrame(clip, 150) == true);
        assert(timelineSystem.containsFrame(clip, 249) == true);
        assert(timelineSystem.containsFrame(clip, 250) == false); // Beyond duration
        assert(timelineSystem.containsFrame(clip, 99) == false);  // Before start

        assert(timelineSystem.mapToMediaFrame(clip, 100) == 0);   // Timeline 100 -> Media 0
        assert(timelineSystem.mapToMediaFrame(clip, 150) == 50);  // Timeline 150 -> Media 50

        std::cout << "  ✓ Clip timing calculations work (via TimelineSystem)" << std::endl;
        std::cout << "  ✓ Clip frame mapping works (via TimelineSystem)" << std::endl;
        std::cout << "  ✓ Media type: " << MediaTypeToString(clip.mediaType) << std::endl;
    }

    // Test 4: VideoTexture Component
    std::cout << "\nTest 4: VideoTexture Component" << std::endl;
    {
        auto entity = m_registry.create();
        testEntities.push_back(entity);
        auto& texture = m_registry.emplace<VideoTexture>(entity);

        texture.width = 1920;
        texture.height = 1080;
        texture.format = PixelFormat::RGBA8;
        texture.needsUpload = false;

        // Note: texture.isValid() will return false because we haven't created the D3D12 resource
        // This is expected - full texture creation happens during media loading
        assert(texture.isValid() == false); // No GPU resource yet

        std::cout << "  ✓ VideoTexture component created" << std::endl;
        std::cout << "  ✓ Resolution: " << texture.width << "x" << texture.height << std::endl;
    }

    // Test 5 (FrameBuffer atomic-state probe + BufferSystem) removed in
    // Phase C.10: FrameBuffer is now an empty marker, BufferSystem is gone,
    // and buffer state lives in the engine-global FrameCache instead.

    // Test 6: TimelineTrack Component
    std::cout << "\nTest 6: TimelineTrack Component" << std::endl;
    {
        auto trackEntity = m_registry.create();
        testEntities.push_back(trackEntity);
        auto& track = m_registry.emplace<TimelineTrack>(trackEntity);

        track.trackIndex = 0;

        // Create some clip entities and add them to track
        auto clip1 = m_registry.create();
        testEntities.push_back(clip1);
        auto clip2 = m_registry.create();
        testEntities.push_back(clip2);
        auto clip3 = m_registry.create();
        testEntities.push_back(clip3);

        track.addLayer(clip1);
        track.addLayer(clip2);
        track.addLayer(clip3);

        assert(track.getLayerCount() == 3);
        assert(track.isEmpty() == false);

        track.removeLayer(clip2);
        assert(track.getLayerCount() == 2);

        std::cout << "  ✓ TimelineTrack layer management works" << std::endl;
        std::cout << "  ✓ Layers in track: " << track.getLayerCount() << std::endl;
    }

    // Test 8: EnTT View Iteration
    std::cout << "\nTest 8: EnTT View Iteration" << std::endl;
    {
        // Create multiple entities with different component combinations
        for (int i = 0; i < 5; i++) {
            auto entity = m_registry.create();
            testEntities.push_back(entity);
            m_registry.emplace<Transform>(entity);
            m_registry.emplace<MediaLayer>(entity);

            if (i % 2 == 0) {
                m_registry.emplace<Clip>(entity);
            }
        }

        // Test view with Transform + MediaLayer
        auto view = m_registry.view<Transform, MediaLayer>();
        int count = 0;
        for (auto [entity, transform, layer] : view.each()) {
            (void)entity;
            (void)transform;
            (void)layer;
            count++;
        }
        assert(count == 5);
        std::cout << "  ✓ Found " << count << " entities with Transform + MediaLayer" << std::endl;

        // Test view with all three components
        auto clipView = m_registry.view<Transform, MediaLayer, Clip>();
        int clipCount = 0;
        for (auto [entity, transform, layer, clip] : clipView.each()) {
            (void)entity;
            (void)transform;
            (void)layer;
            (void)clip;
            clipCount++;
        }
        assert(clipCount == 3); // Only entities with i % 2 == 0
        std::cout << "  ✓ Found " << clipCount << " entities with Transform + MediaLayer + Clip" << std::endl;
    }

    // Test 9: Component Removal
    std::cout << "\nTest 9: Component Removal" << std::endl;
    {
        auto entity = m_registry.create();
        testEntities.push_back(entity);
        m_registry.emplace<Transform>(entity);
        m_registry.emplace<MediaLayer>(entity);

        assert(m_registry.all_of<Transform>(entity) == true);
        assert(m_registry.all_of<MediaLayer>(entity) == true);

        m_registry.remove<MediaLayer>(entity);
        assert(m_registry.all_of<Transform>(entity) == true);
        assert(m_registry.all_of<MediaLayer>(entity) == false);

        std::cout << "  ✓ Component removal works" << std::endl;
    }

    // Test 10: Entity Destruction
    std::cout << "\nTest 10: Entity Destruction" << std::endl;
    {
        auto entity = m_registry.create();
        m_registry.emplace<Transform>(entity);

        assert(m_registry.valid(entity) == true);

        m_registry.destroy(entity);
        assert(m_registry.valid(entity) == false);

        std::cout << "  ✓ Entity destruction works" << std::endl;
    }

    // Clean up all test entities
    std::cout << "\nCleaning up " << testEntities.size() << " test entities..." << std::endl;
    for (auto entity : testEntities) {
        if (m_registry.valid(entity)) {
            m_registry.destroy(entity);
        }
    }

    std::cout << "\n========================================" << std::endl;
    std::cout << "All Component Tests Passed! ✓" << std::endl;
    std::cout << "========================================\n" << std::endl;
}

void Engine::createTestEntities() {
    std::cout << "\n========================================" << std::endl;
    std::cout << "Phase 4.1: Creating Test Render Entities" << std::endl;
    std::cout << "========================================\n" << std::endl;

    // Create 3 test entities at different positions with different layers

    // Entity 1: Red quad at top-left
    {
        auto entity = m_registry.create();
        auto& transform = m_registry.emplace<Transform>(entity);
        auto& layer = m_registry.emplace<MediaLayer>(entity);

        // Position in normalized device coordinates (-1 to 1)
        // Scale down to 0.3 so we can see multiple quads
        transform.setPosition(glm::vec3(-0.5f, 0.5f, 0.0f));
        transform.setScale(glm::vec3(0.3f, 0.3f, 1.0f));

        layer.zOrder = 1;
        layer.opacity = 1.0f;
        layer.visible = true;
        layer.blendMode = BlendMode::Normal;

        std::cout << "  Created Entity 1: Red quad at top-left (z=1)" << std::endl;
    }

    // Entity 2: Green quad at center (overlapping)
    {
        auto entity = m_registry.create();
        auto& transform = m_registry.emplace<Transform>(entity);
        auto& layer = m_registry.emplace<MediaLayer>(entity);

        transform.setPosition(glm::vec3(0.0f, 0.0f, 0.0f));
        transform.setScale(glm::vec3(0.4f, 0.4f, 1.0f));

        layer.zOrder = 2; // Higher z-order, renders on top
        layer.opacity = 0.8f; // Semi-transparent
        layer.visible = true;
        layer.blendMode = BlendMode::Normal;

        std::cout << "  Created Entity 2: Green quad at center (z=2, opacity=0.8)" << std::endl;
    }

    // Entity 3: Blue quad at bottom-right with rotation
    {
        auto entity = m_registry.create();
        auto& transform = m_registry.emplace<Transform>(entity);
        auto& layer = m_registry.emplace<MediaLayer>(entity);

        transform.setPosition(glm::vec3(0.5f, -0.5f, 0.0f));
        transform.setRotation(glm::vec3(0.0f, 0.0f, 45.0f)); // 45 degree rotation
        transform.setScale(glm::vec3(0.3f, 0.3f, 1.0f));

        layer.zOrder = 0; // Lowest z-order, renders first (behind others)
        layer.opacity = 1.0f;
        layer.visible = true;
        layer.blendMode = BlendMode::Normal;

        std::cout << "  Created Entity 3: Blue quad at bottom-right, rotated (z=0)" << std::endl;
    }

    std::cout << "\n========================================" << std::endl;
    std::cout << "Test Entities Created! ✓" << std::endl;
    std::cout << "========================================\n" << std::endl;
}

int Engine::rebuildProjectStructure() {
    if (!m_projectManager) return 0;
    return m_projectManager->rebuildStructure();
}

bool Engine::restoreOriginalMedia(const std::string& canonicalPath) {
    if (!m_projectManager) return false;

    // Wipe any TranscodeManager bookkeeping for this canonical path —
    // a Done worker still in the map would otherwise have its outputPath
    // (the now-deleted HAP) treated as fresh on the next pollTranscodes.
    if (m_transcodeManager) {
        m_transcodeManager->remove(canonicalPath);
    }

    m_transcodeInstalls.erase(canonicalPath);

    // Swap the file under the clips that use it. The rest of the project, and
    // any unsaved edits, stay as they are.
    const auto clips = closeMediaFile(
        entity::utf8ToPath(m_projectManager->resolveMediaPath(canonicalPath)));
    const bool ok = m_projectManager->restoreOriginal(canonicalPath);
    reopenClips(clips);
    if (ok) {
        reprobeMedia(canonicalPath);
    } else {
        m_notices.post(NoticeCenter::Severity::Error, NoticeCenter::Presentation::Modal,
                       "Could not restore the original",
                       "\"" + canonicalPath + "\" was not changed. " +
                           (m_held ? "The held show may be playing it: press Take first."
                                   : "The archived original is missing, or another program "
                                     "has one of the files open."));
    }
    return ok;
}

int Engine::findMissingMedia(const std::filesystem::path& searchDir) {
    if (!m_projectManager) return 0;
    const auto result = m_projectManager->findMissingManagedMedia(searchDir);
    if (result.copied == 0) return 0;

    openRestoredClips(result.restored);
    return result.copied;
}

void Engine::openRestoredClips(const std::vector<std::string>& storedPaths) {
    // A clip whose file was missing never got a decoder. Open the ones that
    // can be opened now; the rest of the project stays as it is.
    for (const auto& path : storedPaths) reprobeMedia(path);
    std::vector<entt::entity> clips;
    for (auto [e, clip] : m_registry.view<Clip>(entt::exclude<ClipDecodeState, PreviewDouble>).each()) {
        std::error_code ec;
        if (std::filesystem::exists(entity::utf8ToPath(resolveMediaPath(clip.filepath)), ec)) {
            clips.push_back(e);
        }
    }
    reopenClips(clips);
}

int Engine::countLinkedEntries() const {
    if (!m_projectManager) return 0;
    int n = 0;
    for (const auto& e : m_projectManager->loadedMediaFiles()) {
        if (e.pathKind == ProjectManager::PathKind::Linked) ++n;
    }
    return n;
}

int Engine::collectLinkedIntoProject(const std::string& subfolder) {
    if (!m_projectManager) return 0;

    auto result = m_projectManager->collectLinkedIntoProject(subfolder);

    // Walk the clip registry once to rewrite every reference that the
    // collect step displaced. Doing this here (Engine-side) keeps
    // ProjectManager free of EnTT coupling — it sticks to project state.
    if (!result.rewrites.empty()) {
        auto view = m_registry.view<Clip>();
        for (auto [entity, clip] : view.each()) {
            for (const auto& [oldPath, newPath] : result.rewrites) {
                if (clip.filepath == oldPath) {
                    clip.filepath = newPath;
                    break;
                }
            }
        }
    }

    if (result.collected == 0 && result.missing == 0) {
        std::cout << "[Engine] Collect: nothing to do." << std::endl;
    }
    return result.collected;
}

bool Engine::scheduleTranscode(const std::string& canonicalPath, const std::string& variant) {
    if (!m_projectManager || !m_transcodeManager) return false;
    const auto* entry = m_projectManager->findEntry(canonicalPath);
    if (!entry) {
        std::cerr << "[Engine] scheduleTranscode: " << canonicalPath
                  << " is not in the media library" << std::endl;
        return false;
    }
    if (entry->pathKind == ProjectManager::PathKind::Linked && !entry->transcodedPath.empty()) {
        return false;  // already has one
    }
    const std::string srcAbs = m_projectManager->resolveMediaPath(canonicalPath);
    std::error_code ec;
    if (!std::filesystem::exists(entity::utf8ToPath(srcAbs), ec) ||
        !isTranscodable(detectMediaType(srcAbs))) {
        return false;
    }

    // A failed job stays listed so the MediaBin can show it; this is a retry.
    if (const auto st = m_transcodeManager->statusOf(canonicalPath);
        st && st->state == TranscodeState::Failed) {
        m_transcodeManager->remove(canonicalPath);
    }

    // The source is only read, for both kinds of media. pollTranscodes puts a
    // Managed file's transcode in its place once it is complete.
    m_transcodeManager->enqueue(srcAbs, variant, /*srcFps=*/0.0, /*explicitKey=*/canonicalPath);
    std::cout << "[Engine] Queued transcode for " << canonicalPath << std::endl;
    return true;
}

std::string Engine::applyImportMode(const std::string& sourceAbsolutePath,
                                     ImportMode mode,
                                     const std::string& subfolder,
                                     ProjectManager::PathKind* outKind,
                                     DuplicateResolution resolution) {
    namespace fs = std::filesystem;

    auto setKind = [&](ProjectManager::PathKind k) {
        if (outKind) *outKind = k;
    };

    // Link mode (and the no-project / no-content-dir fallbacks) preserve
    // pre-v7 behavior exactly: absolute path stored as-is, pathKind = Linked.
    if (mode == ImportMode::Link) {
        setKind(ProjectManager::PathKind::Linked);
        return sourceAbsolutePath;
    }

    // Copy mode but no project loaded -> fall back to Link. We could refuse
    // the import instead, but that would break script-driven flows that
    // never call OpenProject. A console line keeps the choice visible.
    if (!m_projectManager || m_projectManager->projectPath().empty()) {
        std::cerr << "[Engine] Copy import requested but no project is "
                     "loaded; falling back to Link." << std::endl;
        setKind(ProjectManager::PathKind::Linked);
        return sourceAbsolutePath;
    }

    const fs::path projectRoot = m_projectManager->projectPath().parent_path();
    const fs::path contentDir  = projectRoot / ProjectManager::kContentDir;

    std::error_code ec;
    if (!fs::exists(contentDir, ec)) {
        // Legacy v6 project: no content/ tree on disk. Falling back to
        // Link is safe; the user can run "Collect into project folder"
        // later to upgrade.
        std::cerr << "[Engine] Project has no content/ directory (legacy v6?); "
                     "falling back to Link import for " << sourceAbsolutePath
                  << std::endl;
        setKind(ProjectManager::PathKind::Linked);
        return sourceAbsolutePath;
    }

    // #32 — empty subfolder means "drop into content/ root". The legacy
    // unsorted/ default is gone; users organize via the modal's subfolder
    // field (or after-the-fact via Explorer / drag — both pick up via
    // ContentScanner).
    const fs::path targetDir = entity::folderInside(contentDir, subfolder);
    fs::create_directories(targetDir, ec);
    if (ec) {
        std::cerr << "[Engine] Failed to create import subfolder "
                  << entity::pathToUtf8(targetDir) << ": " << ec.message()
                  << "; falling back to Link." << std::endl;
        setKind(ProjectManager::PathKind::Linked);
        return sourceAbsolutePath;
    }

    const fs::path source = entity::utf8ToPath(sourceAbsolutePath);
    fs::path target = targetDir / source.filename();

    // Collision handling per resolution. The modal path checks for the
    // collision upfront and routes through PendingMediaDuplicate, so
    // by the time we reach here the resolution is the user's choice.
    // Silent paths (pinned policy + auto-discovery) pass KeepBoth.
    if (fs::exists(target, ec)) {
        if (resolution == DuplicateResolution::KeepBoth) {
            target = nextNonCollidingPath(targetDir, source);
        }
    }

    // Copied under another name first: a copy that fails halfway must not cost
    // the file that is there now.
    fs::path incoming = target;
    incoming += ".tmp";
    fs::copy_file(source, incoming, fs::copy_options::overwrite_existing, ec);
    if (!ec && fs::exists(target)) {
        // Replace. A job for the old file would later overwrite the new one,
        // and the old archive is not this file's original.
        const std::string key = entity::pathToUtf8Generic(fs::relative(target, projectRoot));
        if (m_transcodeManager) m_transcodeManager->remove(key);
        m_transcodeInstalls.erase(key);
        const auto clips = closeMediaFile(target);
        fs::rename(incoming, target, ec);
        if (!ec) m_projectManager->shelveArchive(key);
        reopenClips(clips);
    } else if (!ec) {
        fs::rename(incoming, target, ec);
    }
    if (ec) {
        std::error_code ignored;
        fs::remove(incoming, ignored);
        std::cerr << "[Engine] Failed to copy " << entity::pathToUtf8(source) << " -> "
                  << entity::pathToUtf8(target) << ": " << ec.message()
                  << "; falling back to Link." << std::endl;
        setKind(ProjectManager::PathKind::Linked);
        return sourceAbsolutePath;
    }

    // Stored path is project-relative (forward slashes for portability —
    // Windows native filesystem APIs accept either, JSON readers see a
    // stable representation).
    fs::path relative = fs::relative(target, projectRoot, ec);
    std::string canonical = ec ? entity::pathToUtf8(target) : entity::pathToUtf8Generic(relative);

    std::cout << "[Engine] Imported (Copy"
              << (resolution == DuplicateResolution::Replace ? ", Replace" : "")
              << ") " << entity::pathToUtf8(source.filename())
              << " -> " << canonical << std::endl;
    setKind(ProjectManager::PathKind::Managed);
    return canonical;
}

std::string Engine::applyObjectImportMode(const std::string& sourceAbsolutePath,
                                          ImportMode mode,
                                          const std::string& subfolder,
                                          ProjectManager::PathKind* outKind,
                                          DuplicateResolution resolution) {
    namespace fs = std::filesystem;

    auto setKind = [&](ProjectManager::PathKind k) {
        if (outKind) *outKind = k;
    };

    if (mode == ImportMode::Link) {
        setKind(ProjectManager::PathKind::Linked);
        return sourceAbsolutePath;
    }

    if (!m_projectManager || m_projectManager->projectPath().empty()) {
        std::cerr << "[Engine] Object copy requested but no project loaded; "
                     "falling back to Link." << std::endl;
        setKind(ProjectManager::PathKind::Linked);
        return sourceAbsolutePath;
    }

    const fs::path projectRoot = m_projectManager->projectPath().parent_path();
    const fs::path objectsDir  = projectRoot / ProjectManager::kObjectsDir;

    std::error_code ec;
    if (!fs::exists(objectsDir, ec)) {
        // Legacy project missing the objects/ tree. Idempotent mkdir
        // brings it up to spec; if that fails fall back to Link.
        fs::create_directories(objectsDir, ec);
        if (ec) {
            std::cerr << "[Engine] Project has no objects/ directory and "
                         "create failed (" << ec.message() << "); falling "
                         "back to Link for " << sourceAbsolutePath << std::endl;
            setKind(ProjectManager::PathKind::Linked);
            return sourceAbsolutePath;
        }
    }

    const fs::path targetDir = entity::folderInside(objectsDir, subfolder);
    fs::create_directories(targetDir, ec);
    if (ec) {
        std::cerr << "[Engine] Failed to create object subfolder "
                  << entity::pathToUtf8(targetDir) << ": " << ec.message()
                  << "; falling back to Link." << std::endl;
        setKind(ProjectManager::PathKind::Linked);
        return sourceAbsolutePath;
    }

    const fs::path source = entity::utf8ToPath(sourceAbsolutePath);
    fs::path target = targetDir / source.filename();

    // Collision handling per resolution. The modal path checks for the
    // collision upfront and routes through PendingObjectDuplicate, so
    // by the time we reach here the resolution is the user's choice.
    // Silent paths (pinned policy + auto-discovery) pass KeepBoth.
    if (fs::exists(target, ec)) {
        if (resolution == DuplicateResolution::KeepBoth) {
            target = nextNonCollidingPath(targetDir, source);
        }
        // Replace: leave `target` pointing at the existing file; the
        // copy below uses overwrite_existing.
    }

    m_modelLocks.clear();  // updateModelLocks() takes them again
    fs::copy_file(source, target, fs::copy_options::overwrite_existing, ec);
    if (ec) {
        std::cerr << "[Engine] Failed to copy object " << entity::pathToUtf8(source)
                  << " -> " << entity::pathToUtf8(target) << ": " << ec.message()
                  << "; falling back to Link." << std::endl;
        setKind(ProjectManager::PathKind::Linked);
        return sourceAbsolutePath;
    }

    fs::path relative = fs::relative(target, projectRoot, ec);
    std::string canonical = ec ? entity::pathToUtf8(target) : entity::pathToUtf8Generic(relative);

    std::cout << "[Engine] Imported object (Copy"
              << (resolution == DuplicateResolution::Replace ? ", Replace" : "")
              << ") " << entity::pathToUtf8(source.filename())
              << " -> " << canonical << std::endl;
    setKind(ProjectManager::PathKind::Managed);
    return canonical;
}

const Engine::PendingObjectImport* Engine::pendingObjectImport() const {
    if (m_pendingObjectDuplicate || m_pendingObjectImports.empty()) return nullptr;
    return &m_pendingObjectImports.front();
}

const Engine::PendingObjectDuplicate* Engine::pendingObjectDuplicate() const {
    return m_pendingObjectDuplicate ? &*m_pendingObjectDuplicate : nullptr;
}

void Engine::resolvePendingObjectImport(ImportMode mode,
                                        const std::string& subfolder,
                                        bool rememberStorage) {
    namespace fs = std::filesystem;

    if (m_pendingObjectImports.empty()) return;
    const PendingObjectImport p = std::move(m_pendingObjectImports.front());
    m_pendingObjectImports.pop_front();
    const ScopeExit askAgain([&] {
        if (!rememberStorage) return;
        for (const PendingObjectImport& next : std::exchange(m_pendingObjectImports, {})) {
            onModelFileSelected(next.sourceFilePath, subfolder);
        }
    });

    if (rememberStorage) {
        m_settings.importStoragePolicy =
            (mode == ImportMode::Copy)
                ? Settings::ImportStoragePolicy::AlwaysCopy
                : Settings::ImportStoragePolicy::AlwaysLink;
        publishActiveSettings(m_settings);
        saveSettings(m_settings);  // shared with media imports
    }

    // Collision detection — Copy mode only, and only when a project is
    // loaded (without one, applyObjectImportMode falls back to Link
    // and there's no target to collide with).
    if (mode == ImportMode::Copy
        && m_projectManager
        && !m_projectManager->projectPath().empty()) {
        const fs::path projectRoot =
            m_projectManager->projectPath().parent_path();
        const fs::path objectsDir =
            projectRoot / ProjectManager::kObjectsDir;
        const fs::path targetDir = entity::folderInside(objectsDir, subfolder);
        const fs::path source = entity::utf8ToPath(p.sourceFilePath);
        const fs::path target = targetDir / source.filename();

        std::error_code ec;
        if (fs::exists(target, ec)) {
            // Stash the duplicate decision and let the second modal
            // ask the user what to do. ModelBinWindow renders it on
            // the next frame.
            const fs::path suggested = nextNonCollidingPath(targetDir, source);
            PendingObjectDuplicate dup;
            dup.sourceFilePath   = p.sourceFilePath;
            dup.subfolder        = subfolder;
            dup.targetFilename   = entity::pathToUtf8(source.filename());
            dup.suggestedRenamed = entity::pathToUtf8(suggested.filename());
            m_pendingObjectDuplicate = std::move(dup);
            std::cout << "[Engine] Object import collision at "
                      << entity::pathToUtf8(target) << "; awaiting user decision."
                      << std::endl;
            return;
        }
    }

    // No collision (or Link mode) — proceed straight through.
    ProjectManager::PathKind importedKind = ProjectManager::PathKind::Linked;
    const std::string canonicalPath =
        applyObjectImportMode(p.sourceFilePath, mode, subfolder, &importedKind,
                              DuplicateResolution::KeepBoth);
    if (canonicalPath.empty()) {
        std::cerr << "[Engine] resolvePendingObjectImport: import failed for "
                  << p.sourceFilePath << std::endl;
        return;
    }
    ingestObjectFile(canonicalPath, importedKind);
}

void Engine::cancelPendingObjectImport() {
    if (m_pendingObjectImports.empty()) return;
    std::cout << "[Engine] Object import cancelled: "
              << m_pendingObjectImports.front().sourceFilePath << std::endl;
    m_pendingObjectImports.pop_front();
}

void Engine::resolvePendingObjectDuplicate(DuplicateResolution resolution) {
    if (!m_pendingObjectDuplicate) return;
    PendingObjectDuplicate p = *m_pendingObjectDuplicate;
    m_pendingObjectDuplicate.reset();

    ProjectManager::PathKind importedKind = ProjectManager::PathKind::Linked;
    const std::string canonicalPath = applyObjectImportMode(
        p.sourceFilePath, ImportMode::Copy, p.subfolder, &importedKind,
        resolution);
    if (canonicalPath.empty()) {
        std::cerr << "[Engine] resolvePendingObjectDuplicate: import failed for "
                  << p.sourceFilePath << std::endl;
        return;
    }
    ingestObjectFile(canonicalPath, importedKind);
}

void Engine::cancelPendingObjectDuplicate() {
    if (!m_pendingObjectDuplicate) return;
    std::cout << "[Engine] Object import cancelled: "
              << m_pendingObjectDuplicate->sourceFilePath << std::endl;
    m_pendingObjectDuplicate.reset();
}

void Engine::onModelFileSelected(const std::string& filePath, const std::string& subfolder) {
    std::cout << "[Engine] Model file selected: " << filePath << std::endl;

    // Only OBJ today. The scanner's extension whitelist matches.
    const std::string ext = entity::pathToUtf8(entity::utf8ToPath(filePath).extension());
    std::string extLower = ext;
    std::transform(extLower.begin(), extLower.end(), extLower.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    if (extLower != ".obj") {
        std::cerr << "[Engine] Unsupported model format: " << filePath
                  << " (only .obj for now)" << std::endl;
        return;
    }

    const auto storagePolicy = m_settings.importStoragePolicy;
    bool storageDecided = (storagePolicy != Settings::ImportStoragePolicy::Ask);
    ImportMode resolvedMode = ImportMode::Link;
    if (storagePolicy == Settings::ImportStoragePolicy::AlwaysCopy) {
        resolvedMode = ImportMode::Copy;
    }

    if (!storageDecided) {
        PendingObjectImport p;
        p.sourceFilePath = filePath;
        p.storageDecided = false;
        p.resolvedMode   = resolvedMode;
        m_pendingObjectImports.push_back(std::move(p));
        std::cout << "[Engine] Awaiting user storage decision for object: "
                  << filePath << std::endl;
        return;
    }

    // Storage policy pinned — apply silently.
    ProjectManager::PathKind importedKind = ProjectManager::PathKind::Linked;
    const std::string canonicalPath =
        applyObjectImportMode(filePath, resolvedMode, subfolder, &importedKind);
    if (canonicalPath.empty()) {
        std::cerr << "[Engine] Object import failed for " << filePath << std::endl;
        return;
    }
    ingestObjectFile(canonicalPath, importedKind);
}

void Engine::ingestObjectFile(const std::string& canonicalPath,
                              ProjectManager::PathKind kind) {
    namespace fs = std::filesystem;
    if (!m_projectManager) return;
    if (canonicalPath.empty()) return;

    auto& libEntry = m_projectManager->addObjectFile(canonicalPath, kind);
    libEntry.missingOnDisk = false;

    // Resolve to an absolute path the loader can read. For Managed
    // entries we just registered, the resolver joins against project
    // root; for Linked, returns canonicalPath as-is.
    const std::string resolved = m_projectManager->resolveObjectPath(canonicalPath);
    if (resolved.empty()) {
        std::cerr << "[Engine] ingestObjectFile: cannot resolve "
                  << canonicalPath << std::endl;
        return;
    }

    std::error_code ec;
    if (!fs::exists(resolved, ec)) {
        std::cerr << "[Engine] ingestObjectFile: file missing on disk: "
                  << resolved << std::endl;
        return;
    }

    // Record size for the hot-reload validity gate (size, not mtime —
    // see project memory feedback_media_cache_size_not_mtime.md).
    libEntry.lastProbeSizeBytes =
        static_cast<std::int64_t>(fs::file_size(resolved, ec));
    {
        auto ftt = fs::last_write_time(resolved, ec);
        if (!ec) {
            using namespace std::chrono;
            auto sys = time_point_cast<system_clock::duration>(
                ftt - fs::file_time_type::clock::now() + system_clock::now());
            libEntry.lastProbeMtimeUnix =
                duration_cast<seconds>(sys.time_since_epoch()).count();
        }
    }

    // Compute the logical path (strip `_v<tag>`). The Model entity is
    // keyed by this — one Model per logical group, auto-rolling to the
    // latest version member at parse time.
    const std::string logicalPath = toLogicalPath(canonicalPath);
    const std::string logicalStem =
        entity::pathToUtf8(entity::utf8ToPath(logicalPath).stem());

    // Find or create the Model entity for this group.
    entt::entity modelEntity = entt::null;
    auto view = m_registry.view<Model>();
    for (auto [e, m] : view.each()) {
        if (m.filepath == logicalPath) {
            modelEntity = e;
            break;
        }
    }

    // The latest version, which need not be the file that just came.
    std::string meshFile = m_projectManager->meshPathFor(logicalPath);
    MeshData mesh = ObjLoader::load(meshFile);
    if (!mesh.isValid() && meshFile != resolved) {
        meshFile = resolved;
        mesh     = ObjLoader::load(meshFile);
    }

    if (modelEntity == entt::null) {
        modelEntity = m_registry.create();
        auto& model = m_registry.emplace<Model>(modelEntity);
        model.name     = logicalStem;
        model.filepath = logicalPath;
        model.mesh     = std::move(mesh);
        model.gpuResourcesValid = false;  // editor tick uploads next frame
        std::cout << "[Engine] Created Model '" << model.name
                  << "' (filepath=" << model.filepath << ", source="
                  << meshFile << ")" << std::endl;
    } else {
        // Existing Model for this group — hot-reload the mesh.
        replaceModelMesh(modelEntity, std::move(mesh));
        std::cout << "[Engine] Reloaded Model '"
                  << m_registry.get<Model>(modelEntity).name
                  << "' from " << meshFile << std::endl;
    }
}

bool Engine::replaceModelMesh(entt::entity modelEntity, MeshData&& mesh) {
    if (!m_registry.valid(modelEntity)) return false;
    auto* model = m_registry.try_get<Model>(modelEntity);
    if (!model) return false;
    // Schedule the old GPU slot for deferred free (fence-gated so in-flight
    // editor stage draws keep working) and invalidate so the editor-tick
    // uploader allocates a fresh slot next frame.
    if (model->gpuResourcesValid && model->vertexBufferSlot != UINT32_MAX) {
        if (auto* stage = m_renderer ? m_renderer->stageRenderer() : nullptr) {
            stage->scheduleMeshSlotFree(model->vertexBufferSlot);
        }
        model->vertexBufferSlot = UINT32_MAX;
        model->indexBufferSlot  = UINT32_MAX;
    }
    // Frees the old vertex/index vectors. Safe: the show thread draws
    // projector meshes from its own ShowMeshStore copy, never Model::mesh.
    model->mesh              = std::move(mesh);
    model->gpuResourcesValid = false;
    model->gpuUploadFailed   = false;
    // Re-provision to the show thread under a fresh revision before the
    // next SceneSnapshot; until then snapshots keep naming the old revision
    // the show-side store still holds.
    model->showMeshRevision  = 0;
    return true;
}

void Engine::onVideoFileSelected(const std::string& filePath, const std::string& subfolder) {
    std::cout << "\n========================================" << std::endl;
    std::cout << "Video File Selected" << std::endl;
    std::cout << "========================================" << std::endl;
    std::cout << "File: " << filePath << std::endl;

    MediaType mediaType = detectMediaType(filePath);
    if (mediaType == MediaType::Unknown) {
        std::cerr << "ERROR: Unsupported media type: " << filePath << std::endl;
        std::cerr << "========================================\n" << std::endl;
        return;
    }
    std::cout << "Detected media type: " << MediaTypeToString(mediaType) << std::endl;

    // #32 — collect both policies and decide whether to ask the user.
    // Storage policy lives on Settings (per-machine). Transcode policy
    // lives on ProjectManager (per-project). The unified modal asks
    // whichever decisions aren't already pinned.

    // Storage decision.
    const auto storagePolicy = m_settings.importStoragePolicy;
    bool storageDecided = (storagePolicy != Settings::ImportStoragePolicy::Ask);
    ImportMode resolvedMode = ImportMode::Link;
    if (storagePolicy == Settings::ImportStoragePolicy::AlwaysCopy) {
        resolvedMode = ImportMode::Copy;
    }

    // Transcode decision (only meaningful for non-HAP video that we have
    // a transcoder for; PNG sequences stay on the CPU path).
    const bool transcodeEligible =
        isTranscodable(mediaType) &&
        m_projectManager && m_transcodeManager;
    bool transcodeDecided = !transcodeEligible;
    bool resolvedTranscode = false;
    if (transcodeEligible && m_projectManager) {
        const auto txPolicy = m_projectManager->nonHapImportPolicy();
        if (txPolicy == ProjectManager::NonHapImportPolicy::AlwaysTranscode) {
            transcodeDecided = true;
            resolvedTranscode = true;
        } else if (txPolicy == ProjectManager::NonHapImportPolicy::NeverTranscode) {
            transcodeDecided = true;
            resolvedTranscode = false;
        }
    }

    // If anything is undecided, defer to the unified modal.
    if (!storageDecided || !transcodeDecided) {
        PendingImport p;
        p.sourceFilePath    = filePath;
        p.subfolder         = subfolder;
        p.mediaType         = mediaType;
        p.transcodeEligible = transcodeEligible;
        p.storageDecided    = storageDecided;
        p.resolvedMode      = resolvedMode;
        p.transcodeDecided  = transcodeDecided;
        p.resolvedTranscode = resolvedTranscode;
        m_pendingImports.push_back(std::move(p));
        std::cout << "[Engine] Awaiting user decision on import: " << filePath << std::endl;
        std::cout << "========================================\n" << std::endl;
        return;
    }

    // Both decisions are pinned — apply silently.
    ProjectManager::PathKind importedKind = ProjectManager::PathKind::Linked;
    // Only the modal can name a subfolder; AlwaysCopy without one lands at root
    // by design (user organizes via Explorer / drag, scanner picks up).
    const std::string canonicalPath = applyImportMode(
        filePath, resolvedMode, subfolder, &importedKind);
    if (canonicalPath.empty()) {
        std::cerr << "ERROR: Import failed for " << filePath << std::endl;
        std::cerr << "========================================\n" << std::endl;
        return;
    }
    finishImport(canonicalPath, importedKind, mediaType, transcodeEligible && resolvedTranscode);
}

void Engine::finishImport(const std::string& canonicalPath, ProjectManager::PathKind kind,
                          MediaType mediaType, bool transcode) {
    if (!m_projectManager) return;
    // It may be a new version of a file that clips use, as when it is copied into
    // the folder. Once in the library, anything that opens a clip gets it.
    if (keepMediaAsItIs() && wouldReplacePlayingFile(canonicalPath)) {
        m_heldImports.push_back({canonicalPath, kind, mediaType, transcode});
        holdVersion(canonicalPath);
        return;
    }
    m_projectManager->addMediaFile(canonicalPath, kind);
    reprobeMedia(canonicalPath);
    if (transcode) {
        scheduleTranscode(canonicalPath);
    } else {
        ingestVideoClip(canonicalPath, mediaType);
    }
    rollToLatest({canonicalPath});
}

void Engine::ingestVideoClip(const std::string& canonicalPath, MediaType mediaType) {
    // Create decoder for the media type
    m_decoder = createDecoder(mediaType);
    if (!m_decoder) {
        std::cerr << "ERROR: Failed to create decoder for media type: "
                  << MediaTypeToString(mediaType) << std::endl;
        std::cerr << "========================================\n" << std::endl;
        return;
    }

    std::cout << "Created decoder: " << MediaTypeToString(mediaType) << std::endl;

    // Resolve canonicalPath to an absolute filesystem path for the decoder.
    // Managed entries are project-relative; Linked entries pass through
    // unchanged. Caller is expected to have already registered the entry
    // with addMediaFile so the lookup succeeds.
    const std::string openPath = m_projectManager
        ? m_projectManager->resolveMediaPath(canonicalPath)
        : canonicalPath;

    // Open the media file
    Result result = m_decoder->open(openPath);
    if (result != Result::Success) {
        std::cerr << "ERROR: Failed to open media file: " << openPath << std::endl;
        m_decoder.reset();
        std::cerr << "========================================\n" << std::endl;
        return;
    }

    std::cout << "Media opened successfully:" << std::endl;
    std::cout << "  Resolution: " << m_decoder->getWidth() << "x" << m_decoder->getHeight() << std::endl;
    std::cout << "  Duration: " << m_decoder->getDuration() << " frames" << std::endl;
    std::cout << "  Frame rate: " << m_decoder->getFrameRate() << " fps" << std::endl;
    std::cout << "  Has alpha: " << (m_decoder->hasAlpha() ? "yes" : "no") << std::endl;

    // Create clip entity with all required components for rendering
    entt::entity clipEntity = m_registry.create();

    // Add Clip component with metadata. clip.filepath is the canonical
    // identity (matches mediaLibrary entry's originalPath) — relative
    // for Managed, absolute for Linked.
    auto& clip = m_registry.emplace<Clip>(clipEntity);
    clip.filepath = canonicalPath;
    clip.mediaType = mediaType;
    clip.width = m_decoder->getWidth();
    clip.height = m_decoder->getHeight();
    clip.framerate = m_decoder->getFrameRate();
    clip.totalMediaFrames = m_decoder->getDuration();  // Store original source length (in source frames)
    clip.mediaOutFrame = clip.totalMediaFrames > 0     // Default out-point: last frame of source (inclusive)
        ? clip.totalMediaFrames - 1 : -1;
    // Convert source frames to timeline frames for duration.
    // E.g., 100 frames at 24fps on 30fps timeline = 100 * (30/24) = 125 timeline frames.
    // Stills (single source frame) get a 5-second default — the naive
    // formula gives 1 timeline frame, which is unusable on the timeline.
    // PlaybackMode::Freeze (the Clip default) holds the single source
    // frame for the rest of the duration.
    double timelineFrameRate = m_timeline ? m_timeline->getFrameRate() : 30.0;
    if (clip.totalMediaFrames <= 1) {
        constexpr double DEFAULT_STILL_SECONDS = 5.0;
        clip.duration = static_cast<FrameNumber>(std::ceil(
            DEFAULT_STILL_SECONDS * timelineFrameRate));
    } else {
        clip.duration = static_cast<FrameNumber>(std::ceil(
            clip.totalMediaFrames * (timelineFrameRate / clip.framerate)));
    }
    clip.hasAlpha = m_decoder->hasAlpha();
    clip.startFrame = 0;  // Place at timeline start
    clip.mediaStartFrame = 0;
    clip.loaded = true;

    // Add Transform component (identity transform = fullscreen)
    auto& transform = m_registry.emplace<Transform>(clipEntity);
    transform.setPosition(glm::vec3(0.0f, 0.0f, 0.0f));
    transform.setScale(glm::vec3(1.0f, 1.0f, 1.0f));
    transform.setRotation(glm::vec3(0.0f, 0.0f, 0.0f));

    // Add MediaLayer component for rendering
    auto& layer = m_registry.emplace<MediaLayer>(clipEntity);
    layer.opacity = 1.0f;
    layer.visible = true;
    layer.blendMode = BlendMode::Normal;
    // zOrder will be set based on track (done below)

    // Add VideoTexture component; the GPU descriptor slot is allocated
    // Renderer-side via the bus (subtask 7). The slot stays UINT32_MAX
    // for one tick after publish; CompositorSystem's isAllocated() guard
    // skips the clip during that window.
    auto& videoTex = m_registry.emplace<VideoTexture>(clipEntity);
    publishProvisionClipResources(bus::ProvisionClipResources{
        static_cast<std::uint64_t>(clipEntity),
        AssetId{canonicalPath},
        mediaType,
        clip.framerate,
        clip.totalMediaFrames});

    // Marker tag for DecodeSystem's view query — frames go through the
    // engine-global FrameCache now, not a per-clip ring buffer.
    m_registry.emplace<FrameBuffer>(clipEntity);

    // Attach AudioSource from probe cache (probe was enqueued above).
    {
        bool hasAudio = false;
        int  audioRate = 0, audioCh = 0;
        if (m_probeWorker) {
            if (auto probe = m_probeWorker->tryGet(canonicalPath)) {
                hasAudio  = probe->hasAudio;
                audioRate = probe->audioSampleRate;
                audioCh   = probe->audioChannels;
            }
        }
        auto& as = m_registry.emplace<AudioSource>(clipEntity);
        as.hasAudioStream   = hasAudio;
        as.sourceSampleRate = audioRate;
        as.sourceChannels   = audioCh;
    }

    // Keep the decoder: it says which file this clip opened.
    auto& state = m_registry.emplace_or_replace<ClipDecodeState>(clipEntity);
    state.open(std::move(m_decoder));

    // Re-create m_decoder as nullptr (no longer used for this clip)
    m_decoder = nullptr;

    // Get or create track and add clip (with overlap detection)
    if (m_timeline->getTrackCount() == 0) {
        m_timeline->createTrack("Video Track 1");
    }

    // Find a track where the new clip won't overlap with existing clips
    const auto& tracks = m_timeline->getTracks();
    int finalTrackIndex = -1;
    FrameNumber newClipStart = clip.startFrame;
    FrameNumber newClipEnd = clip.startFrame + clip.duration;

    // Helper lambda to check if new clip overlaps with existing clips on a track
    auto wouldOverlap = [&](int checkTrackIndex) -> bool {
        if (checkTrackIndex < 0 || checkTrackIndex >= static_cast<int>(tracks.size())) {
            return true;  // Invalid track
        }
        auto& checkTrack = m_registry.get<TimelineTrack>(tracks[checkTrackIndex]);
        for (entt::entity existingClipEntity : checkTrack.layers) {
            auto* existingClip = m_registry.try_get<Clip>(existingClipEntity);
            if (!existingClip) continue;

            FrameNumber existingStart = existingClip->startFrame;
            FrameNumber existingEnd = existingClip->startFrame + existingClip->duration;

            // Check for overlap
            if (!(newClipEnd <= existingStart || newClipStart >= existingEnd)) {
                return true;  // Overlaps
            }
        }
        return false;  // No overlap
    };

    // Search from track 0 (top of timeline) downward for non-overlapping track
    for (int i = 0; i < static_cast<int>(tracks.size()); i++) {
        if (!wouldOverlap(i)) {
            finalTrackIndex = i;
            break;
        }
    }

    // If all existing tracks have overlap, create a new track
    if (finalTrackIndex < 0) {
        std::string newTrackName = "Video Track " + std::to_string(m_timeline->getTracks().size() + 1);
        m_timeline->createTrack(newTrackName);
        finalTrackIndex = static_cast<int>(m_timeline->getTracks().size()) - 1;
        std::cout << "Created new track " << (finalTrackIndex + 1) << " to avoid overlap" << std::endl;
    }

    // Add clip to selected track
    {
        auto& lay = m_registry.emplace<Layer>(clipEntity);
        lay.kind       = Layer::Kind::Clip;
        lay.startFrame = clip.startFrame;
        lay.duration   = clip.duration;
        lay.trackIndex = static_cast<uint32_t>(finalTrackIndex);
    }
    auto& finalTrack = m_registry.get<TimelineTrack>(m_timeline->getTracks()[finalTrackIndex]);
    finalTrack.addLayer(clipEntity);
    finalTrack.sortLayers(m_registry); // Maintain sorted order by start frame
    std::cout << "Added clip to track " << (finalTrackIndex + 1) << std::endl;

    // Set z-order based on track index
    // Track 0 (top of timeline UI) should render on top = highest z-order
    layer.zOrder = Timeline::zOrderForTrack(static_cast<uint32_t>(finalTrackIndex));

    // Note: Timeline frame rate is NOT changed to match clip frame rate.
    // This allows mixed frame rate content on a fixed timeline (e.g., 24fps video on 30fps timeline).
    // Frame rate conversion is handled by mapToMediaFrame() and DecodeSystem.

    // Legacy: Reuse m_currentFrame for backwards compatibility with StageWindow
    // Only reallocate if dimensions changed, otherwise reuse existing buffer
    if (!m_currentFrame ||
        m_currentFrame->width != clip.width ||
        m_currentFrame->height != clip.height) {
        m_currentFrame = std::make_unique<DecodedFrame>();
        m_currentFrame->allocate(clip.width, clip.height);
    }

    std::cout << "Clip created with VideoTexture, Transform, MediaLayer components" << std::endl;
    std::cout << "Clip duration: " << clip.duration << " frames at " << clip.framerate << " fps" << std::endl;
    std::cout << "Ready for multi-layer compositing!" << std::endl;
    std::cout << "========================================\n" << std::endl;
}

entt::entity Engine::createObjectAnimationLayer(entt::entity targetScreen,
                                                int trackIndex,
                                                FrameNumber startFrame,
                                                FrameNumber duration) {
    if (!m_timeline) return entt::null;
    const auto& tracks = m_timeline->getTracks();
    if (trackIndex < 0 || static_cast<size_t>(trackIndex) >= tracks.size()) {
        std::cerr << "[Engine::createObjectAnimationLayer] trackIndex "
                  << trackIndex << " out of range" << std::endl;
        return entt::null;
    }

    auto* track = m_registry.try_get<TimelineTrack>(tracks[trackIndex]);
    if (!track) return entt::null;

    entt::entity layerEntity = m_registry.create();

    auto& lay = m_registry.emplace<Layer>(layerEntity);
    lay.kind       = Layer::Kind::ObjectAnimation;
    lay.startFrame = startFrame;
    lay.duration   = duration;
    lay.trackIndex = static_cast<uint32_t>(trackIndex);
    lay.color      = {0.55f, 0.35f, 0.70f, 1.0f};

    auto& oal = m_registry.emplace<ObjectAnimationLayer>(layerEntity);
    oal.target          = targetScreen;
    oal.sectionBehavior = SectionBehavior::Normal;

    m_registry.emplace<AnimatedProperties>(layerEntity);

    track->addLayer(layerEntity);
    track->sortLayers(m_registry);

    std::cout << "[Engine] Created OA layer entity="
              << static_cast<uint32_t>(layerEntity)
              << " track=" << trackIndex
              << " start=" << startFrame
              << " duration=" << duration << std::endl;
    return layerEntity;
}

entt::entity Engine::createSignalLayer(int trackIndex,
                                       FrameNumber startFrame,
                                       FrameNumber duration) {
    if (!m_timeline) return entt::null;
    const auto& tracks = m_timeline->getTracks();
    if (trackIndex < 0 || static_cast<size_t>(trackIndex) >= tracks.size()) {
        std::cerr << "[Engine::createSignalLayer] trackIndex "
                  << trackIndex << " out of range" << std::endl;
        return entt::null;
    }

    auto* track = m_registry.try_get<TimelineTrack>(tracks[trackIndex]);
    if (!track) return entt::null;

    entt::entity layerEntity = m_registry.create();

    auto& lay = m_registry.emplace<Layer>(layerEntity);
    lay.kind       = Layer::Kind::Signal;
    lay.startFrame = startFrame;
    lay.duration   = duration;
    lay.trackIndex = static_cast<uint32_t>(trackIndex);
    lay.color      = {0.90f, 0.60f, 0.20f, 1.0f}; // amber — distinct from OA purple

    m_registry.emplace<SignalLayer>(layerEntity);
    m_registry.emplace<AnimatedProperties>(layerEntity);

    track->addLayer(layerEntity);
    track->sortLayers(m_registry);

    std::cout << "[Engine] Created Signal layer entity="
              << static_cast<uint32_t>(layerEntity)
              << " track=" << trackIndex
              << " start=" << startFrame
              << " duration=" << duration << std::endl;
    return layerEntity;
}

entt::entity Engine::createEmptyClipLayer(int trackIndex,
                                          FrameNumber startFrame,
                                          FrameNumber duration) {
    if (!m_timeline) return entt::null;
    const auto& tracks = m_timeline->getTracks();
    if (trackIndex < 0 || static_cast<size_t>(trackIndex) >= tracks.size()) {
        std::cerr << "[Engine::createEmptyClipLayer] trackIndex "
                  << trackIndex << " out of range" << std::endl;
        return entt::null;
    }

    auto* track = m_registry.try_get<TimelineTrack>(tracks[trackIndex]);
    if (!track) return entt::null;

    entt::entity layerEntity = m_registry.create();

    auto& clip = m_registry.emplace<Clip>(layerEntity);
    clip.startFrame = startFrame;
    clip.duration   = duration;
    // All other Clip fields left at defaults (filepath empty, mediaType Unknown,
    // etc.). User assigns media via the Properties panel or drag-and-drop.

    auto& lay = m_registry.emplace<Layer>(layerEntity);
    lay.kind       = Layer::Kind::Clip;
    lay.startFrame = startFrame;
    lay.duration   = duration;
    lay.trackIndex = static_cast<uint32_t>(trackIndex);
    lay.color      = {0.35f, 0.55f, 0.85f, 1.0f};
    lay.name       = "Empty Clip";

    m_registry.emplace<Transform>(layerEntity);
    m_registry.emplace<MediaLayer>(layerEntity).zOrder =
        Timeline::zOrderForTrack(static_cast<uint32_t>(trackIndex));

    track->addLayer(layerEntity);
    track->sortLayers(m_registry);

    std::cout << "[Engine] Created empty clip layer entity="
              << static_cast<uint32_t>(layerEntity)
              << " track=" << trackIndex
              << " start=" << startFrame
              << " duration=" << duration << std::endl;
    return layerEntity;
}

entt::entity Engine::createMuncherLayer(entt::entity targetScreen,
                                        int trackIndex,
                                        FrameNumber startFrame,
                                        FrameNumber duration) {
    if (!m_timeline) return entt::null;
    const auto& tracks = m_timeline->getTracks();
    if (trackIndex < 0 || static_cast<size_t>(trackIndex) >= tracks.size()) {
        std::cerr << "[Engine::createMuncherLayer] trackIndex "
                  << trackIndex << " out of range" << std::endl;
        return entt::null;
    }

    auto* track = m_registry.try_get<TimelineTrack>(tracks[trackIndex]);
    if (!track) return entt::null;

    entt::entity layerEntity = m_registry.create();

    auto& lay = m_registry.emplace<Layer>(layerEntity);
    lay.kind       = Layer::Kind::Generative;
    lay.startFrame = startFrame;
    lay.duration   = duration;
    lay.trackIndex = static_cast<uint32_t>(trackIndex);
    // Yellow-green: nods to the lower-case-"e" Muncher mascot and reads
    // distinctly against the Clip (blue) and OA (purple) timeline colors.
    lay.color      = {0.85f, 0.78f, 0.20f, 1.0f};
    lay.name       = "Muncher";

    auto& gl = m_registry.emplace<GenerativeLayer>(layerEntity);
    gl.targetScreen = targetScreen;
    // A real routing, not just the old link: undoing the first pick goes back to it.
    if (targetScreen != entt::null) routing::setLayerTargetScreen(m_registry, layerEntity, targetScreen);
    // renderWidth / renderHeight default 1920x1080; show thread will allocate
    // the matching render target on first use.

    m_registry.emplace<MunchersGameState>(layerEntity);
    m_registry.emplace<MediaLayer>(layerEntity).zOrder =
        Timeline::zOrderForTrack(static_cast<uint32_t>(trackIndex));

    // UV-space transform — same semantics as Clip. Position in compose-target
    // NDC, scale=1 fills the screen. Default identity = playfield fills the
    // target screen, matching pre-Transform Muncher behavior. CompositorSystem
    // pre-multiplies this onto every procedural cell-quad in drawMuncherPlayfield.
    m_registry.emplace<Transform>(layerEntity);

    track->addLayer(layerEntity);
    track->sortLayers(m_registry);

    std::cout << "[Engine] Created Muncher generative layer entity="
              << static_cast<uint32_t>(layerEntity)
              << " track=" << trackIndex
              << " start=" << startFrame
              << " duration=" << duration << std::endl;
    return layerEntity;
}

entt::entity Engine::createTextLayer(entt::entity targetScreen,
                                     int trackIndex,
                                     FrameNumber startFrame,
                                     FrameNumber duration) {
    Timeline* const timeline = editTimeline();
    if (!timeline) return entt::null;
    const auto& tracks = timeline->getTracks();
    if (trackIndex < 0 || static_cast<size_t>(trackIndex) >= tracks.size()) {
        std::cerr << "[Engine::createTextLayer] trackIndex "
                  << trackIndex << " out of range" << std::endl;
        return entt::null;
    }

    auto* track = m_registry.try_get<TimelineTrack>(tracks[trackIndex]);
    if (!track) return entt::null;

    entt::entity layerEntity = m_registry.create();

    auto& lay = m_registry.emplace<Layer>(layerEntity);
    lay.kind       = Layer::Kind::Generative;
    lay.startFrame = startFrame;
    lay.duration   = duration;
    lay.trackIndex = static_cast<uint32_t>(trackIndex);
    // Cyan-blue: distinct from Clip (blue), Muncher (yellow-green), OA (purple).
    lay.color      = {0.20f, 0.72f, 0.85f, 1.0f};
    lay.name       = "Text";

    auto& gl = m_registry.emplace<GenerativeLayer>(layerEntity);
    gl.targetScreen = targetScreen;
    // Default to 1280x720 for Text — keeps per-bake CPU+upload cost low so
    // property edits feel real-time. Users can bump it up via Render Target
    // for sharper text on a high-res screen.
    gl.renderWidth  = 1280;
    gl.renderHeight = 720;
    if (m_editedPrecomp) {  // fills the precomp's canvas, without being stretched
        gl.targetScreen = entt::null;
        gl.renderWidth  = m_editedPrecomp->canvasWidth;
        gl.renderHeight = m_editedPrecomp->canvasHeight;
    } else if (targetScreen != entt::null) {
        routing::setLayerTargetScreen(m_registry, layerEntity, targetScreen);
    }

    m_registry.emplace<TextLayerState>(layerEntity);
    m_registry.emplace<MediaLayer>(layerEntity).zOrder =
        Timeline::zOrderForTrack(static_cast<uint32_t>(trackIndex));
    m_registry.emplace<Transform>(layerEntity);

    if (m_editedPrecomp) adoptPrecompMember(m_registry, layerEntity, m_editedPrecomp->id);

    track->addLayer(layerEntity);
    track->sortLayers(m_registry);

    std::cout << "[Engine] Created Text generative layer entity="
              << static_cast<uint32_t>(layerEntity)
              << " track=" << trackIndex
              << " start=" << startFrame
              << " duration=" << duration << std::endl;
    return layerEntity;
}

entt::entity Engine::createSolidLayer(entt::entity targetScreen,
                                      int trackIndex,
                                      FrameNumber startFrame,
                                      FrameNumber duration) {
    Timeline* const timeline = editTimeline();
    if (!timeline) return entt::null;
    const auto& tracks = timeline->getTracks();
    if (trackIndex < 0 || static_cast<size_t>(trackIndex) >= tracks.size()) {
        std::cerr << "[Engine::createSolidLayer] trackIndex "
                  << trackIndex << " out of range" << std::endl;
        return entt::null;
    }

    auto* track = m_registry.try_get<TimelineTrack>(tracks[trackIndex]);
    if (!track) return entt::null;

    entt::entity layerEntity = m_registry.create();

    auto& lay = m_registry.emplace<Layer>(layerEntity);
    lay.kind       = Layer::Kind::Generative;
    lay.startFrame = startFrame;
    lay.duration   = duration;
    lay.trackIndex = static_cast<uint32_t>(trackIndex);
    // Neutral gray: distinct from Clip (blue), Muncher (yellow), Text (cyan).
    lay.color      = {0.62f, 0.62f, 0.62f, 1.0f};
    lay.name       = "Solid";

    auto& gl = m_registry.emplace<GenerativeLayer>(layerEntity);
    gl.targetScreen = targetScreen;
    gl.renderWidth  = 1920;
    gl.renderHeight = 1080;
    if (m_editedPrecomp) {  // fills the precomp's canvas, without being stretched
        gl.targetScreen = entt::null;
        gl.renderWidth  = m_editedPrecomp->canvasWidth;
        gl.renderHeight = m_editedPrecomp->canvasHeight;
    } else if (targetScreen != entt::null) {
        routing::setLayerTargetScreen(m_registry, layerEntity, targetScreen);
    }

    m_registry.emplace<SolidLayerState>(layerEntity);
    m_registry.emplace<MediaLayer>(layerEntity).zOrder =
        Timeline::zOrderForTrack(static_cast<uint32_t>(trackIndex));
    m_registry.emplace<Transform>(layerEntity);

    if (m_editedPrecomp) adoptPrecompMember(m_registry, layerEntity, m_editedPrecomp->id);

    track->addLayer(layerEntity);
    track->sortLayers(m_registry);

    std::cout << "[Engine] Created Solid generative layer entity="
              << static_cast<uint32_t>(layerEntity)
              << " track=" << trackIndex
              << " start=" << startFrame
              << " duration=" << duration << std::endl;
    return layerEntity;
}

Timeline* Engine::editTimeline() {
    return m_editedPrecomp ? m_editedPrecomp->timeline.get() : m_timeline;
}

Timeline* Engine::openTimeline() {
    auto* def = m_openPrecomp.empty() ? nullptr : m_precompLibrary->findDefinition(m_openPrecomp);
    return def ? def->timeline.get() : m_timeline;
}

void Engine::openPrecompTab(const std::string& id) {
    if (id == m_openPrecomp) return;
    auto* def = id.empty() ? nullptr : m_precompLibrary->findDefinition(id);
    if (!id.empty() && !def) return;
    if (!m_timelineWindow) return;

    // A pending edit is enqueued for the timeline it was made on.
    Timeline* const timeline = def ? def->timeline.get() : m_timeline;
    if (m_propertyWindow) m_propertyWindow->setTimeline(timeline);
    if (m_effectGraphWindow) m_effectGraphWindow->setTimeline(timeline);
    m_openPrecomp = id;
    m_commandDispatcher->setOpenPrecomp(id);
    if (def) {
        const bool isNew = std::find(m_precompTabs.begin(), m_precompTabs.end(), id) ==
                           m_precompTabs.end();
        m_timelineWidget = m_timelineWindow->precompWidget(id, timeline);
        if (isNew) {
            m_precompTabs.push_back(id);
            m_setUpTimelineWidget(*m_timelineWidget);
        }
        // The Properties window prefers what is selected on the stage.
        m_timeline->setSelectedScreen(entt::null);
    } else {
        m_timelineWidget = m_timelineWindow->getWidget();
    }
}

void Engine::closePrecompTab(std::string id) {
    if (id == m_openPrecomp) openPrecompTab({});
    std::erase(m_precompTabs, id);
    if (m_timelineWindow) m_timelineWindow->dropPrecompWidget(id);
}

void Engine::closePrecompTabs() {
    while (!m_precompTabs.empty()) closePrecompTab(m_precompTabs.back());
}

void Engine::updatePrecompPreview() {
    // Loading a project clears the registry.
    if (!m_registry.valid(m_precompPreview) || !m_registry.all_of<PrecompPreview>(m_precompPreview)) {
        m_precompPreview = entt::null;
    }
    const std::string wanted = m_precompPreviewOpen ? m_openPrecomp : std::string{};
    if (m_precompPreview != entt::null &&
        m_registry.get<PrecompInstance>(m_precompPreview).definitionId != wanted) {
        destroyLayerEntities(m_registry, m_precompPreview);  // its copies follow
        m_precompPreview = entt::null;
    }
    if (wanted.empty()) return;
    if (m_precompPreview == entt::null) {
        m_precompPreview = m_registry.create();
        auto& lay = m_registry.emplace<Layer>(m_precompPreview);
        lay.kind     = Layer::Kind::Precomp;
        lay.duration = std::numeric_limits<std::int32_t>::max();
        m_registry.emplace<GenerativeLayer>(m_precompPreview);
        m_registry.emplace<PrecompInstance>(m_precompPreview).definitionId = wanted;
        m_registry.emplace<PrecompPreview>(m_precompPreview);
    }
    m_registry.get<PrecompPreview>(m_precompPreview).frame = openTimeline()->getCurrentFrame();
}

void Engine::updatePrecompTabs() {
    for (const std::string& id : std::vector<std::string>(m_precompTabs)) {
        const auto* def = m_precompLibrary->findDefinition(id);
        if (!def) closePrecompTab(id);  // deleted, or creating it was undone
    }
    if (m_openPrecomp.empty() || !m_propertyWindow) return;
    // Screens, props and projectors are selected on the main timeline.
    Timeline* const inner = openTimeline();
    if (inner->getSelectedClip() != m_precompSelection) {
        m_precompSelection = inner->getSelectedClip();
        if (m_precompSelection != entt::null) m_timeline->setSelectedScreen(entt::null);
    }
    const auto valid = [this](entt::entity e) {
        return m_registry.valid(e) && m_registry.any_of<Screen, Prop, Projector>(e);
    };
    const bool stage = valid(m_timeline->getSelectedScreen()) ||
                       valid(m_timeline->getSelectedProp()) ||
                       valid(m_timeline->getSelectedProjector());
    m_propertyWindow->setTimeline(stage ? m_timeline : inner);
}

entt::entity Engine::createPrecompInstance(const std::string& definitionId, int trackIndex,
                                           FrameNumber startFrame, FrameNumber duration) {
    const auto* def = m_precompLibrary ? m_precompLibrary->findDefinition(definitionId) : nullptr;
    if (!def || !m_timeline || trackIndex < 0 || startFrame < 0 || duration <= 0 ||
        static_cast<size_t>(trackIndex) >= m_timeline->getTracks().size()) {
        return entt::null;
    }
    auto* track = m_registry.try_get<TimelineTrack>(m_timeline->getTracks()[trackIndex]);
    if (!track) return entt::null;

    const entt::entity e = m_registry.create();
    auto& lay = m_registry.emplace<Layer>(e);
    lay.kind       = Layer::Kind::Precomp;
    lay.startFrame = startFrame;
    lay.duration   = duration;
    lay.trackIndex = static_cast<uint32_t>(trackIndex);
    lay.color      = {0.85f, 0.45f, 0.25f, 1.0f};
    lay.name       = def->name;

    m_registry.emplace<GenerativeLayer>(e);  // PrecompInstancer sets the size
    m_registry.emplace<PrecompInstance>(e).definitionId = def->id;
    m_registry.emplace<MediaLayer>(e).zOrder =
        Timeline::zOrderForTrack(static_cast<uint32_t>(trackIndex));
    m_registry.emplace<Transform>(e);

    track->addLayer(e);
    track->sortLayers(m_registry);
    std::cout << "[Engine] Created precomp instance entity=" << static_cast<uint32_t>(e)
              << " of '" << def->name << "' track=" << trackIndex << " start=" << startFrame
              << " duration=" << duration << std::endl;

    // Every screen and generative layer can need a render target of its own.
    // What sits in a precomp has none, its copies do.
    std::size_t members = 0;
    for ([[maybe_unused]] auto m : m_registry.view<GenerativeLayer, PrecompMember>()) ++members;
    const std::size_t targets =
        m_registry.view<Screen>().size() + m_registry.view<GenerativeLayer>().size() -
        members;
    if (targets >= IRenderer::MAX_COMPOSE_TARGETS * 3 / 4) {
        m_notices.post(NoticeCenter::Severity::Warning, NoticeCenter::Presentation::Toast,
                       "Many render targets in use",
                       "This project can need " + std::to_string(targets) + " of the " +
                           std::to_string(IRenderer::MAX_COMPOSE_TARGETS) +
                           " there are. Layers beyond that stay black.",
                       "compose-target-budget");
    }
    return e;
}

entt::entity Engine::onMediaDroppedOnTimeline(const std::string& filePath, int trackIndex, Timecode position) {
    Timeline* timeline = editTimeline();
    if (!timeline) return entt::null;

    std::cout << "\n========================================" << std::endl;
    std::cout << "Media Dropped on Timeline" << std::endl;
    std::cout << "========================================" << std::endl;
    std::cout << "File: " << filePath << std::endl;
    std::cout << "Track: " << (trackIndex + 1) << std::endl;
    std::cout << "Position: " << (position / 1000000.0) << " seconds" << std::endl;

    // If the source has a transcoded HAP sibling in the library, open that
    // instead — clip.filepath stays as the original-path identity the
    // MediaBin drag payload carries.
    const std::string openPath = m_projectManager
        ? m_projectManager->decoderPathFor(filePath)
        : filePath;
    if (openPath != filePath) {
        std::cout << "  Resolving to transcoded: " << openPath << std::endl;
    }

    // Detect media type from the path we're actually going to open.
    MediaType mediaType = detectMediaType(openPath);
    if (mediaType == MediaType::Unknown) {
        std::cerr << "ERROR: Unsupported media type: " << openPath << std::endl;
        std::cerr << "========================================\n" << std::endl;
        return entt::null;
    }

    // Create a new decoder for this clip
    auto decoder = createDecoder(mediaType);
    if (!decoder) {
        std::cerr << "ERROR: Failed to create decoder for media type: "
                  << MediaTypeToString(mediaType) << std::endl;
        std::cerr << "========================================\n" << std::endl;
        return entt::null;
    }

    // Open the media file (transcoded if available, else original).
    Result result = decoder->open(openPath);
    if (result != Result::Success) {
        std::cerr << "ERROR: Failed to open media file: " << filePath << std::endl;
        std::cerr << "========================================\n" << std::endl;
        return entt::null;
    }

    std::cout << "Media info:" << std::endl;
    std::cout << "  Resolution: " << decoder->getWidth() << "x" << decoder->getHeight() << std::endl;
    std::cout << "  Duration: " << decoder->getDuration() << " frames" << std::endl;
    std::cout << "  Frame rate: " << decoder->getFrameRate() << " fps" << std::endl;

    // Add to loaded media files list (idempotent — no kind change if entry
    // already exists). Path-shape inference handles the unusual case where
    // a drop fires for a path that wasn't registered via the import flow.
    if (m_projectManager) {
        const ProjectManager::PathKind kind =
            entity::utf8ToPath(filePath).is_absolute()
                ? ProjectManager::PathKind::Linked
                : ProjectManager::PathKind::Managed;
        m_projectManager->addMediaFile(filePath, kind);
    }
    if (m_probeWorker) m_probeWorker->enqueue(filePath);

    // Create clip entity with all required components
    entt::entity clipEntity = m_registry.create();

    // Calculate start frame from drop position using TIMELINE frame rate
    double sourceFrameRate = decoder->getFrameRate();
    double timelineFrameRate = timeline->getFrameRate();
    float positionSeconds = position / 1000000.0f;
    FrameNumber startFrame = static_cast<FrameNumber>(positionSeconds * timelineFrameRate);

    // Add Clip component with metadata
    auto& clip = m_registry.emplace<Clip>(clipEntity);
    clip.filepath = filePath;
    clip.mediaType = mediaType;
    clip.width = decoder->getWidth();
    clip.height = decoder->getHeight();
    clip.framerate = sourceFrameRate;
    clip.totalMediaFrames = decoder->getDuration();  // Store original source length (in source frames)
    clip.mediaOutFrame = clip.totalMediaFrames > 0   // Default out-point: last frame of source (inclusive)
        ? clip.totalMediaFrames - 1 : -1;
    // Convert source frames to timeline frames for duration.
    // E.g., 100 frames at 24fps on 30fps timeline = 100 * (30/24) = 125 timeline frames.
    // Stills (single source frame) get a 5-second default — the naive
    // formula gives 1 timeline frame, which is unusable on the timeline.
    // PlaybackMode::Freeze (the Clip default) holds the single source
    // frame for the rest of the duration.
    if (clip.totalMediaFrames <= 1) {
        constexpr double DEFAULT_STILL_SECONDS = 5.0;
        clip.duration = static_cast<FrameNumber>(std::ceil(
            DEFAULT_STILL_SECONDS * timelineFrameRate));
    } else {
        clip.duration = static_cast<FrameNumber>(std::ceil(
            clip.totalMediaFrames * (timelineFrameRate / sourceFrameRate)));
    }
    clip.hasAlpha = decoder->hasAlpha();
    clip.startFrame = startFrame;
    clip.mediaStartFrame = 0;
    clip.loaded = true;

    // Add Transform component (identity transform = fullscreen)
    auto& transform = m_registry.emplace<Transform>(clipEntity);
    transform.setPosition(glm::vec3(0.0f, 0.0f, 0.0f));
    transform.setScale(glm::vec3(1.0f, 1.0f, 1.0f));
    transform.setRotation(glm::vec3(0.0f, 0.0f, 0.0f));

    // Find a track where the new clip won't overlap with existing clips
    // Start from the requested track and search for a non-overlapping track
    const auto& tracks = timeline->getTracks();
    int finalTrackIndex = -1;
    FrameNumber newClipStart = startFrame;
    FrameNumber newClipEnd = startFrame + clip.duration;

    // Helper lambda to check if new clip overlaps with existing clips on a track
    auto wouldOverlap = [&](int checkTrackIndex) -> bool {
        if (checkTrackIndex < 0 || checkTrackIndex >= static_cast<int>(tracks.size())) {
            return true;  // Invalid track
        }
        auto& checkTrack = m_registry.get<TimelineTrack>(tracks[checkTrackIndex]);
        for (entt::entity existing : checkTrack.layers) {
            const auto* layer = m_registry.try_get<Layer>(existing);  // of any kind
            if (!layer) continue;

            FrameNumber existingStart = layer->startFrame;
            FrameNumber existingEnd = layer->startFrame + layer->duration;

            // Check for overlap: NOT (newEnd <= existingStart OR newStart >= existingEnd)
            if (!(newClipEnd <= existingStart || newClipStart >= existingEnd)) {
                return true;  // Overlaps
            }
        }
        return false;  // No overlap
    };

    // First, check the requested track
    if (trackIndex >= 0 && trackIndex < static_cast<int>(tracks.size())) {
        if (!wouldOverlap(trackIndex)) {
            finalTrackIndex = trackIndex;
        }
    }

    // If requested track has overlap, search other tracks (starting from highest index)
    if (finalTrackIndex < 0) {
        for (int i = static_cast<int>(tracks.size()) - 1; i >= 0; i--) {
            if (!wouldOverlap(i)) {
                finalTrackIndex = i;
                break;
            }
        }
    }

    // If all existing tracks have overlap, create a new track
    if (finalTrackIndex < 0) {
        std::string newTrackName = "Video Track " + std::to_string(timeline->getTracks().size() + 1);
        timeline->createTrack(newTrackName);
        finalTrackIndex = static_cast<int>(timeline->getTracks().size()) - 1;
        std::cout << "Created new track " << (finalTrackIndex + 1) << " to avoid overlap" << std::endl;
    }

    // Add MediaLayer component for rendering
    auto& layer = m_registry.emplace<MediaLayer>(clipEntity);
    layer.opacity = 1.0f;
    layer.visible = true;
    layer.blendMode = BlendMode::Normal;
    // Track 0 (top of timeline UI) should render on top = highest z-order
    layer.zOrder = Timeline::zOrderForTrack(static_cast<uint32_t>(finalTrackIndex));

    if (m_editedPrecomp) {
        adoptPrecompMember(m_registry, clipEntity, m_editedPrecomp->id);  // its copies play
    } else {
        // Add VideoTexture component; slot allocation flows through the bus
        // (subtask 7). UINT32_MAX for one tick is fine -- isAllocated()
        // guards downstream.
        auto& videoTex = m_registry.emplace<VideoTexture>(clipEntity);
        (void)videoTex;
        publishProvisionClipResources(bus::ProvisionClipResources{
            static_cast<std::uint64_t>(clipEntity),
            AssetId{filePath},
            mediaType,
            clip.framerate,
            clip.totalMediaFrames});

        // Marker tag for DecodeSystem (decoded frames live in the engine cache).
        m_registry.emplace<FrameBuffer>(clipEntity);

        // Attach AudioSource if the probe (which may already be done for MediaBin
        // files) reported an audio stream. If not yet probed, emplace with defaults;
        // AudioSystem's worker will confirm hasAudioStream on open.
        {
            bool hasAudio = false;
            int  audioRate = 0, audioCh = 0;
            if (m_probeWorker) {
                if (auto probe = m_probeWorker->tryGet(filePath)) {
                    hasAudio  = probe->hasAudio;
                    audioRate = probe->audioSampleRate;
                    audioCh   = probe->audioChannels;
                }
            }
            auto& as = m_registry.emplace<AudioSource>(clipEntity);
            as.hasAudioStream   = hasAudio;
            as.sourceSampleRate = audioRate;
            as.sourceChannels   = audioCh;
        }

        // Keep the decoder: it says which file this clip opened.
        auto& state = m_registry.emplace_or_replace<ClipDecodeState>(clipEntity);
        state.open(std::move(decoder));
    }

    // Add clip to the selected track
    {
        auto& lay = m_registry.emplace<Layer>(clipEntity);
        lay.kind       = Layer::Kind::Clip;
        lay.startFrame = clip.startFrame;
        lay.duration   = clip.duration;
        lay.trackIndex = static_cast<uint32_t>(finalTrackIndex);
    }
    auto& finalTrack = m_registry.get<TimelineTrack>(timeline->getTracks()[finalTrackIndex]);
    finalTrack.addLayer(clipEntity);
    finalTrack.sortLayers(m_registry); // Maintain sorted order by start frame
    std::cout << "Added clip to track " << (finalTrackIndex + 1) << " at frame " << startFrame << std::endl;

    // Extend timeline duration if needed
    const Timecode clipEndTimecode = timeline->frameToTime(startFrame + clip.duration);
    if (!m_editedPrecomp && clipEndTimecode > timeline->getDuration()) {
        timeline->setDuration(clipEndTimecode);
        std::cout << "Extended timeline duration to " << clipEndTimecode / 1000000.0 << " seconds"
                  << std::endl;
    }

    std::cout << "Clip created and added to timeline" << std::endl;
    std::cout << "========================================\n" << std::endl;
    return clipEntity;
}

void Engine::syncAudioMasterForSave() {
    // ProjectSerializer writes these without an Engine* parameter.
    if (!m_audioEngine || !m_projectManager) return;
    m_projectManager->setAudioMasterGain(m_audioEngine->masterGain());
    m_projectManager->setAudioMasterMute(m_audioEngine->masterMute());
}

std::string Engine::projectFingerprint() {
    if (!m_timeline || !m_projectManager) return {};
    syncAudioMasterForSave();
    return ProjectSerializer::contentFingerprint(*m_timeline, m_projectManager);
}

void Engine::onProjectMoved() {
    if (!m_projectManager) return;
    const std::filesystem::path root = m_projectManager->projectPath().parent_path();
    // Also the first save of a new project, which has no folder until then.
    if (m_contentScanner && !m_contentScanner->isStartedFor(root)) {
        m_heldVersions.clear();  // of the old folder
        m_contentScanner->start(root);
    }
    if (!m_transcodeManager) return;
    if (m_transcodeManager->cacheDir().parent_path().parent_path() == root) return;

    // Jobs write to the old project's cache, for the old project's files.
    std::vector<std::string> unfinished;
    for (const auto& e : m_projectManager->loadedMediaFiles()) {
        const auto st = m_transcodeManager->statusOf(e.originalPath);
        if (st && st->state != TranscodeState::Failed) unfinished.push_back(e.originalPath);
    }
    m_transcodeManager->joinAll();
    m_transcodeInstalls.clear();
    updateTranscodeCacheDir();
    for (const auto& path : unfinished) scheduleTranscode(path);
}

void Engine::markProjectSaved() {
    m_savedFingerprint = projectFingerprint();
}

bool Engine::hasUnsavedChanges() {
    if (m_showLauncher || !m_timeline || !m_projectManager) return false;
    if (m_savedFingerprint) {
        const std::string now = projectFingerprint();
        return now.empty() || now != *m_savedFingerprint;  // empty: could not be compared
    }
    // Never loaded or saved: worth asking about once there is a layer.
    for (entt::entity track : m_timeline->getTracks()) {
        const auto* tt = m_registry.try_get<TimelineTrack>(track);
        if (tt && !tt->isEmpty()) return true;
    }
    return false;
}

void Engine::confirmUnsavedChanges(std::function<void()> proceed) {
    if (!hasUnsavedChanges()) {
        proceed();
        return;
    }
    m_unsavedPromptProceed = std::move(proceed);
}

void Engine::renderUnsavedChangesPrompt() {
    if (!m_unsavedPromptProceed) return;
    // Two modals at the same level keep closing each other; these come first.
    if (m_notices.hasModal() || m_showProjectLoadModal) return;
    static constexpr const char* kTitle = "Unsaved changes";
    if (!ImGui::IsPopupOpen(kTitle)) ImGui::OpenPopup(kTitle);

    ImGui::SetNextWindowPos(ImGui::GetMainViewport()->GetCenter(), ImGuiCond_Appearing,
                            ImVec2(0.5f, 0.5f));
    if (!ImGui::BeginPopupModal(kTitle, nullptr,
                                ImGuiWindowFlags_AlwaysAutoResize |
                                    ImGuiWindowFlags_NoSavedSettings)) {
        return;
    }
    const std::string name = entity::pathToUtf8(getProjectPath().filename());
    ImGui::Text("Save the changes to %s?", name.empty() ? "this project" : name.c_str());
    ImGui::TextDisabled("They will be lost otherwise.");
    ImGui::Spacing();

    const ImVec2 size(110.0f, 0.0f);
    const bool save = ImGui::Button("Save", size);
    ImGui::SameLine();
    const bool discard = ImGui::Button("Don't Save", size);
    ImGui::SameLine();
    const bool cancel = ImGui::Button("Cancel", size);
    if (save || discard || cancel) ImGui::CloseCurrentPopup();
    ImGui::EndPopup();
    if (!save && !discard && !cancel) return;

    // Runs after this frame: closing or loading a project mid-frame would pull
    // entities out from under the windows still to be drawn.
    auto proceed = std::exchange(m_unsavedPromptProceed, nullptr);
    if (save) {
        saveProjectInteractive([this, proceed = std::move(proceed)] {
            m_afterFrame = proceed;
        });
    } else if (discard) {
        m_afterFrame = std::move(proceed);
    }
}

bool Engine::saveProject(const std::filesystem::path& filepath) {
    if (!m_projectManager) return false;
    syncAudioMasterForSave();

    // Phase 11: capture the editor layout (ImGui dock ini + visibility + lock +
    // focused tabs) into ProjectManager as an opaque JSON blob so the showfile
    // restores the exact arrangement on reopen. WindowManager is absent in pure
    // headless (no editor windows) — skip so headless saves omit the key.
    captureEditorLayoutForSave();

    bool ok = m_projectManager->save(filepath);
    if (ok) {
        markProjectSaved();
        onProjectMoved();
    } else {
        // Every save entry point (Ctrl+S, Save As, scripts) lands here, and
        // most of them drop the return value, so tell the user directly.
        // The file on disk was not touched (the serializer writes to a temp
        // file and renames only on success).
        const std::filesystem::path target =
            filepath.empty() ? m_projectManager->projectPath() : filepath;
        std::string reason = m_projectManager->lastSaveError();
        if (reason.empty()) reason = "unknown error";
        m_notices.post(NoticeCenter::Severity::Error,
                       NoticeCenter::Presentation::Modal,
                       "Could not save project",
                       "Saving to \"" + entity::pathToUtf8(target) + "\" failed:\n" +
                       reason +
                       "\n\nThe file on disk was not changed, and your work is still "
                       "open. Fix the problem or use File > Save As to save "
                       "somewhere else.");
    }
    return ok;
}

void Engine::stampEditorHeartbeat() {
    m_lastEditorTickNs.store(
        std::chrono::duration_cast<std::chrono::nanoseconds>(
            std::chrono::steady_clock::now().time_since_epoch()).count(),
        std::memory_order_relaxed);
}

bool Engine::loadProject(const std::filesystem::path& filepath) {
    if (!m_projectManager) return false;

    // Issue #74 — mark the whole load as a bulk registry mutation so the
    // show thread's stall fallback stands down (the load stalls the
    // heartbeat by construction; see the fallback comment in
    // showThreadMain). Fresh steering resumes with the post-load snapshot
    // published later this editor iteration.
    RegistryMutationScope mutationScope(*this);

    // Reset signal arm/rate-limit state on load so cues don't mis-fire.
    requestSignalReset();

    // Output windows: no pre-load teardown needed since issue #76 — window
    // slots live in OutputManager's show-owned map (not the registry), so
    // clearing OutputDisplay entities can't leak them. The old entities
    // vanish from the post-load snapshot and renderOutputs' reconciliation
    // sweep destroys their windows on the show thread a frame later.

    bool ok = m_projectManager->load(filepath, [this] {
        endHold();
        releaseHeldSlots();
        closePrecompTabs();
        clearPendingImports();
        m_heldVersions.clear();  // files of the project that was open
        m_heldImports.clear();
        m_modelLocks.clear();
    });
    if (!ok) {
        const std::string fileName = entity::pathToUtf8(filepath.filename());
        std::string reason = m_projectManager->lastLoadError();
        if (reason.empty()) reason = "unknown error";
        if (m_projectManager->lastLoadLeftPartialState()) {
            // The live load failed after the open project was cleared, so
            // the registry is a half-loaded mix. Close it (back to the
            // launcher) rather than leave something Ctrl+S could write
            // over a good show file. ProjectManager already cleared the path.
            closeProject();
            m_notices.post(NoticeCenter::Severity::Error,
                           NoticeCenter::Presentation::Modal,
                           "Could not open project",
                           "\"" + fileName + "\" could not be opened:\n" + reason +
                           "\n\nThe file failed partway through loading, so the project "
                           "that was open has been closed. No file on disk was changed; "
                           "reopen your project from the Recent list.");
        } else {
            m_notices.post(NoticeCenter::Severity::Error,
                           NoticeCenter::Presentation::Modal,
                           "Could not open project",
                           "\"" + fileName + "\" could not be opened:\n" + reason +
                           "\n\nThe project that was open has not been changed.");
        }
        return false;
    }

    // Device-lost recovery: the content came from the autosave, but the
    // project is the real show file. Adopt it before anything below reads
    // the path (crash context, Recent, effects dir, content scanner) so the
    // next save goes to the show file instead of the autosave.
    if (!m_loadAdoptPath.empty()) {
        m_projectManager->setProjectPath(m_loadAdoptPath);
    }
    const std::filesystem::path projectFile = m_projectManager->projectPath();

    // Before the new clips reach the show thread.
    if (auto* renderer = getRenderer()) {
        for (const auto& entry : m_projectManager->loadedMediaFiles()) {
            renderer->prepareInputColorSpace(entry.inputColorSpaceOverride);
        }
    }

    // Jobs are keyed by library path, which can name another file in this
    // project. The policy below queues again what is still wanted.
    if (m_transcodeManager) m_transcodeManager->joinAll();
    m_transcodeInstalls.clear();
    m_projectManager->reconcileArchives();

    // ADR-0028: rebind RemotePatch components to RemoteControlStore slots.
    // storeSlot is runtime-only and not persisted; the serializer leaves it
    // at -1 on load. This call resets the store and allocates fresh slots.
    bindRemotePatchesAfterLoad();

    CrashLogger::setProjectPath(m_projectManager->projectPath());

    // Phase 6 (issue #54): scan the project's effects/ directory for
    // user-authored HLSL effect kinds and compile them in-process. The
    // engine effect catalog stays unchanged; user kinds appear in the
    // PropertyWindow "Add Effect" menu under their declared category.
    // Compile failures log + skip — the kind doesn't appear, no crash.
    if (m_effectKindRegistry) {
        if (auto* compiler = m_renderer ? m_renderer->runtimeShaderCompiler() : nullptr) {
            const std::filesystem::path projDir =
                m_projectManager->projectPath().parent_path();
            const std::filesystem::path effectsDir = projDir / "effects";
            // shaderIncludeDir points at the exe-adjacent shaders/ dir so
            // user HLSL can `#include "_effect_common.hlsli"` directly.
            const std::filesystem::path exeShadersDir = executableDir() / "shaders";
            m_effectKindRegistry->scanUserEffects(
                effectsDir, *compiler, exeShadersDir);
            // Cross-project hygiene: the PSO cache is process-lifetime,
            // so a user kind loaded for the previous project (same hash,
            // different bytecode) must be evicted now.
            broadcastEffectPsoInvalidations();
        }
    }

    // Drop undo/redo history — the previous project's commands point at
    // entities that the load just replaced. Without this, a Ctrl+Z
    // post-load would replay against a stale entity ID.
    if (m_commandDispatcher) {
        m_commandDispatcher->clearHistory();
    }
    if (m_windowManager) m_windowManager->discardStageEdit();
    destroyParkedEntities(m_registry);  // only the undo history needed them

    // Drop the clip clipboard — same reasoning as undo history.
    m_clipClipboard.clear();

    // Point the transcode cache at <projectDir>/.cache/hap so subsequent
    // enqueue() writes land next to the project, not in %TEMP%.
    updateTranscodeCacheDir();

    // Re-queue library entries whose transcoded side is missing, IFF the
    // project's policy is AlwaysTranscode. Ask/NeverTranscode projects
    // don't get silent re-transcode kicks on load — respect the user's
    // earlier decision.
    if (m_transcodeManager &&
        m_projectManager->nonHapImportPolicy() ==
            ProjectManager::NonHapImportPolicy::AlwaysTranscode) {
        // Iterate by canonical path; scheduleTranscode does the rest of
        // the policy work (skips images, HAP and what is already transcoded).
        std::vector<std::string> candidates;
        for (const auto& entry : m_projectManager->loadedMediaFiles()) {
            candidates.push_back(entry.originalPath);
        }
        for (const auto& canonical : candidates) {
            if (scheduleTranscode(canonical)) {
                std::cout << "[Engine] Re-enqueued transcode for " << canonical << std::endl;
            }
        }
    }

    // Post-load: sync the output-index counter so new outputs the user
    // creates don't collide with loaded indices, and re-anchor saved output
    // geometry to this machine's actual display layout (the serializer
    // restores windowX/Y verbatim; monitors may have moved since the save).
    // Windows for outputs saved as enabled come up automatically: the first
    // post-load snapshot carries them enabled with the re-resolved geometry,
    // and renderOutputs' lazy creation brings them up on the show thread
    // (issue #76 — no enable messages needed; the show thread owns all
    // window lifecycle per ADR-0014).
    if (m_outputManager) {
        m_outputManager->syncCounterFromRegistry();
        m_outputManager->reresolveDisplayGeometry();
    }

    // ADR-0009 — bump Recent on every successful project load, not just
    // launcher-driven ones. File > Open inside the editor and script
    // OpenProject commands flow through here too, so this is the right
    // place to centralize the touch.
    if (m_recentProjects) {
        m_recentProjects->touch(entity::pathToUtf8(projectFile));
        m_recentProjects->save();
    }

    // Async metadata probe: every library entry feeds the
    // MediaProbeWorker so MediaBin can render rows immediately and
    // fill in codec/resolution/framerate as the worker drains. Results
    // from the previous project go first: the same relative path is
    // another file here.
    if (m_probeWorker) {
        m_probeWorker->clear();
        for (const auto& entry : m_projectManager->loadedMediaFiles()) {
            // v12 — seed from cache when the on-disk file matches the
            // last-saved size+mtime; otherwise enqueue a fresh probe.
            // Cache misses (modified files, fresh entries) fall through
            // and re-probe silently.
            m_probeWorker->enqueueOrSeed(entry.originalPath,
                                         entry.lastProbeSizeBytes,
                                         entry.lastProbeMtimeUnix,
                                         entry.cachedProbe);
        }
    }

    // Initial sync scan of <projectDir>/content/ and <projectDir>/objects/
    // — picks up files the user dropped in while the app was closed.
    // Bypasses the polling scanner's 2-tick stability gate (those files
    // have been on disk for a while; they're not mid-write) so the bins
    // are fully populated by the time the editor renders. ContentScanner
    // still starts below and handles drops that happen later.
    if (!projectFile.empty() && m_projectManager) {
        const std::filesystem::path projectRoot = projectFile.parent_path();
        const std::filesystem::path contentDir = projectRoot / "content";
        std::error_code ec;
        if (std::filesystem::exists(contentDir, ec) &&
            std::filesystem::is_directory(contentDir, ec)) {
            std::filesystem::recursive_directory_iterator it(
                contentDir,
                std::filesystem::directory_options::skip_permission_denied,
                ec);
            for (; !ec && it != std::filesystem::recursive_directory_iterator{};
                 it.increment(ec)) {
                try {
                    const auto& entry = *it;
                    if (entry.is_directory(ec)) {
                        if (ContentScanner::shouldSkipDirStatic(entry.path())) {
                            it.disable_recursion_pending();
                        }
                        continue;
                    }
                    if (!entry.is_regular_file(ec)) continue;
                    if (ContentScanner::shouldSkipFileStatic(entry.path())) continue;
                    if (!ContentScanner::isMediaExtensionStatic(entry.path().extension())) continue;

                    std::error_code relEc;
                    std::filesystem::path rel =
                        std::filesystem::relative(entry.path(), projectRoot, relEc);
                    if (relEc) continue;
                    const std::string relStr = entity::pathToUtf8Generic(rel);  // forward slashes

                    if (m_projectManager->findEntry(relStr) != nullptr) continue;
                    auto& libEntry = m_projectManager->addMediaFile(
                        relStr, ProjectManager::PathKind::Managed);
                    libEntry.missingOnDisk = false;
                    // Brand-new entry (no probe yet) — enqueueOrSeed falls
                    // through to the enqueue branch since lastProbeSizeBytes
                    // is 0. Using the same call site here keeps the gating
                    // logic in one place.
                    if (m_probeWorker) {
                        m_probeWorker->enqueueOrSeed(relStr,
                                                     libEntry.lastProbeSizeBytes,
                                                     libEntry.lastProbeMtimeUnix,
                                                     libEntry.cachedProbe);
                    }
                    std::cout << "[Engine] initial scan discovered " << relStr << std::endl;

                } catch (const std::exception& ex) {
                    std::cerr << "[Engine] initial scan: skipping entry: " << ex.what() << std::endl;
                }
            }
        }

        // Same pass for the objects/ tree. ingestObjectFile is idempotent
        // — repeat visits during a project that's already been loaded
        // hit the "library entry already exists" branch and only
        // hot-reload on size change.
        const std::filesystem::path objectsDir = projectRoot / "objects";
        std::error_code oec;
        if (std::filesystem::exists(objectsDir, oec) &&
            std::filesystem::is_directory(objectsDir, oec)) {
            std::filesystem::recursive_directory_iterator it(
                objectsDir,
                std::filesystem::directory_options::skip_permission_denied,
                oec);
            for (; !oec && it != std::filesystem::recursive_directory_iterator{};
                 it.increment(oec)) {
                try {
                    const auto& entry = *it;
                    if (entry.is_directory(oec)) {
                        if (ContentScanner::shouldSkipDirStatic(entry.path())) {
                            it.disable_recursion_pending();
                        }
                        continue;
                    }
                    if (!entry.is_regular_file(oec)) continue;
                    if (ContentScanner::shouldSkipFileStatic(entry.path())) continue;
                    if (!ContentScanner::isObjectExtensionStatic(entry.path().extension())) continue;

                    std::error_code relEc;
                    std::filesystem::path rel =
                        std::filesystem::relative(entry.path(), projectRoot, relEc);
                    if (relEc) continue;
                    const std::string relStr = entity::pathToUtf8Generic(rel);

                    // ProjectSerializer may have populated the library from
                    // the saved `objectLibrary` — skip if so, but hot-reload
                    // when disk size diverges from the cached probe.
                    if (auto* e = m_projectManager->findObjectEntry(relStr)) {
                        std::error_code sec;
                        const auto diskSize = static_cast<std::int64_t>(
                            std::filesystem::file_size(entry.path(), sec));
                        if (!sec && diskSize != e->lastProbeSizeBytes) {
                            ingestObjectFile(relStr, ProjectManager::PathKind::Managed);
                        }
                        e->missingOnDisk = false;
                        continue;
                    }
                    ingestObjectFile(relStr, ProjectManager::PathKind::Managed);
                    std::cout << "[Engine] initial scan discovered object "
                              << relStr << std::endl;

                } catch (const std::exception& ex) {
                    std::cerr << "[Engine] initial scan: skipping object: " << ex.what() << std::endl;
                }
            }
        }
    }

    // Show the project-load modal while probes drain. When the user
    // opened a tiny project (or one whose entries are all already
    // cached) pendingCount() will be 0 by the time render() polls
    // this and the modal will skip the open. Larger projects keep
    // the modal until the worker finishes.
    m_showProjectLoadModal = m_probeWorker && m_probeWorker->pendingCount() > 0;

    // Apply persisted audio master state (v23+). No-op on older files because
    // ProjectManager's fields stay at their defaults (gain=1.0, mute=false).
    if (m_audioEngine && m_projectManager) {
        m_audioEngine->setMasterGain(m_projectManager->getAudioMasterGain());
        m_audioEngine->setMasterMute(m_projectManager->getAudioMasterMute());
    }

    // Phase 11: apply the showfile's embedded editor layout (v28 additive), if any.
    // Queues an ini apply on WindowManager (deferred to the next frame
    // boundary) + restores window visibility, lock, and focused tabs. No-op
    // for legacy files (empty blob) so they keep the current workspace layout.
    applyEditorLayoutAfterLoad();

    // #27 — kick off the content/ poller now that we know the project
    // root. Files that already exist in content/ but aren't in the
    // library (because the user copied them in via Explorer / sync
    // tools while the app was closed) will appear within a few ticks.
    if (m_contentScanner && !projectFile.empty()) {
        m_contentScanner->start(projectFile.parent_path());
    }
    markProjectSaved();
    return true;
}

Engine::RegistryMutationScope::RegistryMutationScope(Engine& e) : m_engine(e) {
    if (m_engine.m_commandDispatcher) m_engine.m_commandDispatcher->blockTransport(true);
    m_engine.m_bulkRegistryMutation.fetch_add(1, std::memory_order_acq_rel);
}

Engine::RegistryMutationScope::~RegistryMutationScope() {
    m_engine.stampEditorHeartbeat();
    m_engine.m_bulkRegistryMutation.fetch_sub(1, std::memory_order_acq_rel);
    if (m_engine.m_commandDispatcher) m_engine.m_commandDispatcher->blockTransport(false);
}

void Engine::closeProject() {
    // Idempotent: each step below tolerates an already-clear state, so
    // calling closeProject() with nothing open just lands the user in
    // the launcher.

    // Issue #74 — bulk registry mutation; see loadProject.
    RegistryMutationScope mutationScope(*this);
    ++m_projectsClosed;
    endHold();
    releaseHeldSlots();

    // Reset signal arm/rate-limit state on close.
    requestSignalReset();
    clearPendingImports();

    // 1. Output windows: no explicit teardown needed since issue #76 —
    //    window slots live in OutputManager's show-owned map, so destroying
    //    OutputDisplay entities can't leak them; renderOutputs' show-thread
    //    reconciliation sweep destroys the windows once the entities vanish
    //    from the snapshot.

    // 2. Cancel and join any in-flight transcode workers. They delete
    //    their unfinished output.
    if (m_transcodeManager) {
        m_transcodeManager->joinAll();
    }
    m_transcodeInstalls.clear();
    if (m_probeWorker) m_probeWorker->clear();
    m_savedFingerprint.reset();

    // 3. Wipe the timeline (clips + tracks + sections + selection +
    //    play/stop state).
    if (m_timeline) {
        m_timeline->clear();
    }
    if (m_precompLibrary) {
        closePrecompTabs();
        m_precompLibrary->clear();
        m_precompInstancer->update();  // the instances' copies are on no track
    }

    // 3b. Reset the remote-control store (ADR-0028). All slot allocations
    //     and live values belong to the closed project's RemotePatch set.
    if (m_remoteControlStore) {
        m_remoteControlStore->reset();
    }

    // 4. Destroy the project-scoped entity types ProjectSerializer::load
    //    would otherwise wipe on its way to loading new state.
    {
        std::vector<entt::entity> toDestroy;
        auto mappingView = m_registry.view<OutputSurface>();
        for (auto e : mappingView) toDestroy.push_back(e);
        auto outputView  = m_registry.view<OutputDisplay>();
        for (auto e : outputView)  toDestroy.push_back(e);
        auto modelView   = m_registry.view<Model>();
        for (auto [e, m] : modelView.each()) toDestroy.push_back(e);
        for (auto e : toDestroy) {
            if (m_registry.valid(e)) m_registry.destroy(e);
        }
    }
    m_registry.clear<ClipDecodeState>();
    // Their clips are gone. No tick comes to stop them while the launcher is up,
    // and the sound would play on.
    if (m_audioSystem) m_audioSystem->update(m_registry, 0.0f);
    if (m_decodeSystem) m_decodeSystem->update(m_registry, 0.0f);

    // 5. Drop undo/redo history — the entities those commands reference
    //    are gone. Without this, a Ctrl+Z after re-opening a different
    //    project would replay an op against a stale entity ID.
    if (m_commandDispatcher) {
        m_commandDispatcher->clearHistory();
    }
    if (m_windowManager) m_windowManager->discardStageEdit();
    destroyParkedEntities(m_registry);  // only the undo history needed them

    // Drop the clip clipboard — the routing-asset entity ref it holds
    // belongs to the project we're about to leave.
    m_clipClipboard.clear();

    // 6. Stop the content scanner BEFORE clearing PM state — its worker
    //    thread reads m_contentDir which won't be valid post-close.
    if (m_contentScanner) {
        m_contentScanner->stop();
    }
    m_heldVersions.clear();
    m_heldImports.clear();
    m_modelLocks.clear();

    // 7. Clear PM state (m_projectPath, mediaLibrary, policy).
    if (m_projectManager) {
        m_projectManager->closeProject();
    }

    // 8. Re-show the launcher. The run loop already gates editor render
    //    + simulation work on m_showLauncher (see Engine::run /
    //    Engine::render), so this is the only flag flip required.
    showLauncher();

    std::cout << "[Engine] Project closed; launcher re-shown." << std::endl;
}

void Engine::bindRemotePatchesAfterLoad() {
    if (!m_remoteControlStore) return;
    m_remoteControlStore->reset();
    for (entt::entity e : m_registry.view<RemotePatch>()) bindRemotePatch(e);
}

void Engine::bindRemotePatch(entt::entity layer) {
    auto* rp = m_registry.try_get<RemotePatch>(layer);
    if (!rp || !m_remoteControlStore) return;
    rp->storeSlot   = -1;
    rp->lastTextGen = 0;
    if (!remote::isValidPatchId(rp->patchId)) {
        std::cerr << "[RemotePatch] invalid id '" << rp->patchId << "' - not patched\n";
        return;
    }
    int slot = m_remoteControlStore->allocateSlot(rp->patchId);
    // Duplicate id (a copied layer, a hand-edited file) or table full.
    for (int n = 2; n < 100 && slot < 0; ++n) {
        const std::string alt = rp->patchId + "_" + std::to_string(n);
        slot = m_remoteControlStore->allocateSlot(alt);
        if (slot >= 0) {
            std::cerr << "[RemotePatch] duplicate id '" << rp->patchId
                      << "' - renamed to '" << alt << "'\n";
            rp->patchId = alt;
        }
    }
    if (slot < 0) {
        std::cerr << "[RemotePatch] no slot for '" << rp->patchId << "' - not patched\n";
        return;
    }
    rp->storeSlot = slot;
    if (rp->armedByDefault) m_remoteControlStore->setEngaged(slot, true);
}

void Engine::onRemotePatchDestroyed(entt::registry& reg, entt::entity e) {
    if (m_remoteControlStore) {
        m_remoteControlStore->freeSlot(reg.get<RemotePatch>(e).storeSlot);
    }
}

void Engine::captureEditorLayoutForSave() {
    // No WindowManager => pure headless (no editor windows). Skip so the
    // showfile omits the editorLayout key entirely.
    if (!m_windowManager || !m_projectManager) {
        if (m_projectManager) m_projectManager->setEditorLayoutJson("");
        return;
    }
    nlohmann::json layout;
    layout["imguiIni"]      = m_windowManager->currentImGuiIni();
    layout["hiddenWindows"] = m_windowManager->hiddenWindowNames();
    layout["layoutLocked"]  = m_windowManager->isLayoutLocked();
    layout["focusedTabs"]   = m_windowManager->captureFocusedTabs();
    m_projectManager->setEditorLayoutJson(layout.dump());
}

void Engine::applyEditorLayoutAfterLoad() {
    if (!m_windowManager || !m_projectManager) return;
    const std::string blob = m_projectManager->getEditorLayoutJson();
    if (blob.empty()) return;  // legacy file / no embed — keep current layout

    nlohmann::json layout;
    try {
        layout = nlohmann::json::parse(blob);
    } catch (const nlohmann::json::parse_error& e) {
        std::cerr << "[Engine] editorLayout blob unparseable; ignoring: "
                  << e.what() << std::endl;
        return;
    }

    const std::string imguiIni = layout.value("imguiIni", std::string{});
    const bool layoutLocked    = layout.value("layoutLocked", false);
    std::vector<std::string> hiddenWindows;
    std::vector<std::string> focusedTabs;
    if (layout.contains("hiddenWindows") && layout["hiddenWindows"].is_array()) {
        for (const auto& h : layout["hiddenWindows"]) {
            if (h.is_string()) hiddenWindows.push_back(h.get<std::string>());
        }
    }
    if (layout.contains("focusedTabs") && layout["focusedTabs"].is_array()) {
        for (const auto& f : layout["focusedTabs"]) {
            if (f.is_string()) focusedTabs.push_back(f.get<std::string>());
        }
    }

    // Deferred apply — WindowManager flushes this pre-NewFrame next frame.
    m_windowManager->requestIniApply(imguiIni, hiddenWindows, layoutLocked, focusedTabs);
}

void Engine::broadcastEffectPsoInvalidations() {
    // Evict stale PSOs for every user kind the last effect scan touched —
    // the show thread parks them frame-aged and rebuilds from the fresh
    // bytecode on next use. Shared by the project-load rescan and the
    // hot-reload rescan so the two eviction paths can never diverge.
    if (!m_transport || !m_effectKindRegistry) return;
    for (std::uint32_t hash : m_effectKindRegistry->lastScanTouchedKinds()) {
        bus::InvalidateEffectPso msg{};
        msg.kindIdHash = hash;
        m_transport->send(bus::Direction::D2R,
                          bus::serialize(bus::Message{msg}));
    }
}

entt::registry& Engine::playingRegistry() {
    return m_held ? m_held->registry() : m_registry;
}

// Everything that has to know which registry plays, in one place. The per-frame
// calls ask playingRegistry() or m_held.
void Engine::playFrom(HeldProgram* held) {
    entt::registry* document = held ? &m_registry : nullptr;
    const bool takeWaits     = m_takeDeadline.has_value();
    m_timeAuthority->setProgram(held ? &held->registry() : nullptr);
    if (m_sectionScheduler) m_sectionScheduler->setRegistry(held ? held->registry() : m_registry);
    // A few for the preview; the show must not notice.
    constexpr int kPreviewDecoders = 4;
    if (m_decodeSystem) {
        m_decodeSystem->setDocument(document, takeWaits ? INT_MAX
                                              : m_previewing ? kPreviewDecoders : 0);
    }
    if (m_audioSystem) m_audioSystem->setDocument(document, takeWaits);
}

static constexpr std::chrono::seconds kTakeWaits{2};  // at most

void Engine::holdProgram() {
    if (!m_timeline || !m_timeAuthority) return;
    if (m_commandDispatcher) m_commandDispatcher->beginHold();
    if (m_held) {
        m_takeDeadline.reset();  // Hold again: not yet
        playFrom(m_held.get());
        return;
    }
    m_held = std::make_unique<HeldProgram>(m_registry, [this](const Clip& clip) {
        return inputColorSpaceOverride(clip.filepath);
    });
    m_previewDoubles = std::make_unique<PreviewDoubles>(
        m_registry, [this](entt::entity e) { askForVideoSlot(e); });
    m_notPreviewed = 0;
    m_releaseHeldAt.reset();
    if (m_renderer) m_renderer->holdVideoTextureSlotFrees(true);
    if (m_remoteControlStore) m_remoteControlStore->holdFrees(true);
    m_timeline->holdForPlayback();
    playFrom(m_held.get());
    std::cout << "[Program] held" << std::endl;
}

void Engine::takeProgram() {
    if (m_held && !m_takeDeadline) {
        m_takeDeadline = std::chrono::steady_clock::now() + kTakeWaits;
        m_takePrepared = false;
        playFrom(m_held.get());
    }
}

bool Engine::routingInUse(entt::entity asset) const {
    const auto usedIn = [asset](const entt::registry& layers) {
        for (auto [e, ref] : layers.view<const ContentRoutingRef>().each()) {
            if (ref.asset == asset) return true;
        }
        return false;
    };
    return usedIn(m_registry) || (m_held && usedIn(m_held->registry()));
}

bool Engine::hasPictureAndSound(entt::entity e, FrameNumber mediaFrame) const {
    if (!m_registry.get<VideoTexture>(e).isAllocated()) return false;
    // The decoder must have been sent there already, or it still seeks after the take. While
    // the clip runs, a frame close by will do: the presenter takes that as well.
    constexpr FrameNumber kNoSeek = 8, kCloseBy = 15;
    const auto worker = m_decodeSystem ? m_decodeSystem->getWorker(e) : nullptr;
    if (!worker || worker->seekPending.load()) return false;
    const FrameNumber sent = worker->lastRequestedFrame.load();
    if (sent == DecodeWorker::INVALID_FRAME || std::abs(sent - mediaFrame) > kNoSeek) return false;
    const bool playing = m_timeline->getPlaybackState() == PlaybackState::Playing;
    if (m_frameCache && playing) {
        const auto closest = m_frameCache->nearestTo(e, mediaFrame);
        if (!closest || std::abs(*closest - mediaFrame) > kCloseBy) return false;
    } else if (m_frameCache && !m_frameCache->has(e, mediaFrame)) {
        return false;
    }
    // No worker: no sound, or no device to play it on.
    return !m_audioSystem || !m_audioSystem->hasWorker(e) || m_audioSystem->isWorkerSeekReady(e);
}

bool Engine::documentReady() const {
    const FrameNumber now = m_timeline->getCurrentFrame();
    for (auto [e, clip, texture] : m_registry.view<Clip, VideoTexture, FrameBuffer>().each()) {
        if (!clip.loaded || m_registry.any_of<PrecompMember, PreviewDouble>(e)) continue;
        if (const auto* shadow = m_registry.try_get<PrecompShadow>(e);
            shadow && m_registry.all_of<PrecompPreview>(shadow->instance)) {
            continue;
        }
        const auto frame = m_timeAuthority->mediaFrameAt(e, clip, now, &m_registry);
        if (!frame) continue;
        if (!texture.isAllocated()) return false;
        // The rest has a picture, or a double if it is the wrong one.
        if (!m_held->plays(e) && !hasPictureAndSound(e, *frame)) return false;
    }
    for (const auto& d : m_previewDoubles->all()) {
        if (d.idle > 0) continue;
        const auto frame = m_timeAuthority->mediaFrameAt(d.entity, m_registry.get<Clip>(d.entity),
                                                         now, &m_registry);
        if (!frame || hasPictureAndSound(d.entity, *frame)) continue;
        if (!m_registry.get<VideoTexture>(d.entity).isAllocated()) return false;
        // Not for one that never will: the show needs all decoders, or the file is broken.
        const auto worker = m_decodeSystem ? m_decodeSystem->getWorker(d.entity) : nullptr;
        if (worker && !worker->initFailed.load()) return false;
    }
    return true;
}

std::uint32_t Engine::previewSlot(entt::entity screen) {
    m_previewAskedAt = std::chrono::steady_clock::now();
    auto* compositor = m_rendererService ? m_rendererService->getCompositorSystem() : nullptr;
    if (!m_previewing || !compositor) return UINT32_MAX;
    return compositor->previewSlot(static_cast<std::uint64_t>(screen));
}

bool Engine::previewHasRoom() const {
    auto* compositor = m_rendererService ? m_rendererService->getCompositorSystem() : nullptr;
    return !compositor || compositor->previewHasRoom();
}

std::vector<entt::entity> Engine::clipsWithOtherPicture() const {
    std::vector<entt::entity> out;
    const FrameNumber now = m_timeline->getCurrentFrame();
    for (auto [e, clip] : m_registry.view<Clip>(entt::exclude<PrecompMember, PreviewDouble>).each()) {
        if (!m_held->plays(e)) continue;
        const auto frame = m_timeAuthority->mediaFrameAt(e, clip, now, &m_registry);
        if (!frame) continue;
        const Clip& held = m_held->registry().get<Clip>(e);
        // Another slot: it was deleted and brought back.
        const auto* document = m_registry.try_get<VideoTexture>(e);
        const auto* program  = m_held->registry().try_get<VideoTexture>(e);
        // Neither has one: its file is missing, or it is empty.
        const bool sameSlot  = document && program
                                   ? document->descriptorSlot == program->descriptorSlot
                                   : !document && !program;
        if (!sameSlot || held.filepath != clip.filepath ||
            m_timeAuthority->mediaFrameAt(e, held, now, &m_held->registry()) != frame) {
            out.push_back(e);
        }
    }
    return out;
}

std::vector<entt::entity> Engine::updateDoubles() {
    // The breaks that the held show has passed, as at the take.
    m_held->handBack(m_registry);
    const std::vector<entt::entity> changed = clipsWithOtherPicture();
    m_previewDoubles->update(changed, m_takeDeadline.has_value());
    return changed;
}

std::unordered_set<entt::entity> Engine::takeDoubles() {
    std::unordered_set<entt::entity> taken;
    for (const auto& d : m_previewDoubles->all()) {
        auto* own = m_registry.valid(d.of) ? m_registry.try_get<VideoTexture>(d.of) : nullptr;
        // Not one that is no longer needed: the outputs show the right frame already.
        if (d.idle > 0 || !own || !m_decodeSystem || !m_audioSystem || !m_playbackPresenter) continue;
        const auto frame = m_timeAuthority->mediaFrameAt(
            d.entity, m_registry.get<Clip>(d.entity), m_timeline->getCurrentFrame(), &m_registry);
        if (!frame || !hasPictureAndSound(d.entity, *frame)) continue;  // it was late

        auto& other = m_registry.get<VideoTexture>(d.entity);
        std::swap(*own, other);
        // The scene that is on the outputs now is the held one.
        const auto* shown = m_held->registry().try_get<VideoTexture>(d.of);
        m_playbackPresenter->exchangeFrames(
            d.of, d.entity, shown ? shown->descriptorSlot : UINT32_MAX,
            shown ? shown->generation : 0,
            [&] { m_decodeSystem->exchangeClips(d.of, d.entity); });
        m_audioSystem->exchangeClips(d.of, d.entity);
        taken.insert(d.of);
    }
    return taken;
}

void Engine::showPreviewWindow(bool visible) {
    if (m_windowManager) m_windowManager->setWindowVisible("Preview", visible);
}

void Engine::publishPreview() {
    const bool asked = m_previewAskedAt && std::chrono::steady_clock::now() - *m_previewAskedAt <
                                               std::chrono::milliseconds(500);
    if (const bool on = m_held && asked; on != m_previewing) {
        m_previewing = on;
        if (m_held) playFrom(m_held.get());
        std::lock_guard<LockableBase(std::mutex)> lock(m_previewMutex);
        m_previewScene.reset();
    }
    m_previewSkip = !m_previewSkip;  // half the frames will do
    if (!m_previewing || m_previewSkip) return;

    ZoneScopedN("Engine::publishPreview");
    const std::vector<entt::entity> changed = updateDoubles();
    auto next = std::make_shared<PreviewScene>();
    m_timeAuthority->buildPreviewScene(next->scene);

    std::erase_if(next->scene.clipCatalog, [this](const auto& ce) {
        return m_registry.all_of<PreviewDouble>(static_cast<entt::entity>(ce.entity));
    });

    m_notPreviewed     = static_cast<int>(changed.size());
    const bool playing = m_timeline->getPlaybackState() == PlaybackState::Playing;
    for (entt::entity e : changed) {
        const entt::entity d = m_previewDoubles->of(e);
        if (d == entt::null) continue;
        const auto& texture = m_registry.get<VideoTexture>(d);
        const auto  frame   = m_timeAuthority->mediaFrameAt(e, m_registry.get<Clip>(e),
                                                            m_timeline->getCurrentFrame(), &m_registry);
        // Until it has a picture the program's is better than none. The presenter takes a
        // neighbour of the right frame only while the clip runs, and keeps what it has.
        auto& twin = m_registry.get<PreviewDouble>(d);
        if (!twin.shown && texture.isAllocated() && frame && m_frameCache) {
            twin.shown = playing ? m_frameCache->nearestTo(d, *frame).has_value()
                                 : m_frameCache->has(d, *frame);
        }
        if (!twin.shown) continue;
        for (auto& ce : next->scene.clipCatalog) {
            if (ce.entity != static_cast<std::uint64_t>(e)) continue;
            ce.entity               = static_cast<std::uint64_t>(d);
            ce.descriptorSlot       = static_cast<int>(texture.descriptorSlot);
            ce.descriptorGeneration = texture.generation;
            --m_notPreviewed;
        }
        for (auto& fx : next->scene.layerEffects) {
            if (fx.entity == static_cast<std::uint64_t>(e)) fx.entity = static_cast<std::uint64_t>(d);
        }
    }

    for (const auto& ce : next->scene.clipCatalog) {
        if (!m_held->plays(static_cast<entt::entity>(ce.entity))) next->newClips.insert(ce.entity);
    }
    std::lock_guard<LockableBase(std::mutex)> lock(m_previewMutex);
    m_previewScene = std::move(next);
}

void Engine::drawPreview(std::chrono::nanoseconds work) {
    const auto now = std::chrono::steady_clock::now();
    m_previewBrake.frame(now, work);

    std::shared_ptr<const PreviewScene> preview;
    {
        std::lock_guard<LockableBase(std::mutex)> lock(m_previewMutex);
        preview = m_previewScene;
    }
    auto* compositor = m_rendererService ? m_rendererService->getCompositorSystem() : nullptr;
    if (!compositor || !m_playbackPresenter || preview == m_previewDrawn) return;
    if (!preview) {
        m_previewDrawn.reset();
        compositor->clearPreview();
        return;
    }
    if (!m_previewBrake.mayDraw(now)) return;

    ZoneScopedN("Engine::drawPreview");
    bus::RenderFrame rf;
    m_timeAuthority->buildRenderFrame(rf, preview->scene);
    // The other clips' textures are the show's.
    bus::RenderFrame uploads;
    uploads.playState = rf.playState;
    for (const auto& clip : rf.activeClips) {
        if (preview->newClips.contains(clip.entity)) uploads.activeClips.push_back(clip);
    }
    m_playbackPresenter->upload(uploads);
    compositor->updatePreview(rf);
    m_previewDrawn = std::move(preview);
    m_previewBrake.drawn(now);
}

void Engine::updateTake() {
    if (m_releaseHeldAt && m_showFrameCount.load() >= *m_releaseHeldAt) releaseHeldSlots();
    if (!m_held || !m_takeDeadline) return;
    const bool late = std::chrono::steady_clock::now() >= *m_takeDeadline;
    updateDoubles();
    // What it needs must have been through the systems above once, or it looks finished.
    if (!std::exchange(m_takePrepared, true)) return;
    if (!late && !documentReady()) return;
    if (late) std::cerr << "[Program] taken before all its clips had a picture" << std::endl;

    const auto waited     = std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::steady_clock::now() - (*m_takeDeadline - kTakeWaits));
    auto* compositor = m_rendererService ? m_rendererService->getCompositorSystem() : nullptr;
    if (compositor) compositor->expectTake();
    const auto taken      = takeDoubles();
    const auto otherMedia = m_held->clipsWithOtherMedia(m_registry);
    endHold();
    for (entt::entity e : otherMedia) {
        if (taken.contains(e)) continue;
        // Those that are gone are cleaned up by the systems.
        if (!m_registry.valid(e) || !m_registry.all_of<Clip>(e)) continue;
        destroyClipWorker(e);
        if (m_audioSystem) m_audioSystem->destroyClipWorker(e);
    }
    // The show thread may still draw a frame or two of the old scene.
    m_releaseHeldAt = m_showFrameCount.load() + 3;
    std::cout << "[Program] taken after " << waited.count() << " ms" << std::endl;
}

void Engine::endHold() {
    m_takeDeadline.reset();
    if (!m_held) return;
    if (m_commandDispatcher) m_commandDispatcher->endHold();
    m_timeline->releasePlayback();
    m_previewing = false;
    {
        std::lock_guard<LockableBase(std::mutex)> lock(m_previewMutex);
        m_previewScene.reset();
    }
    showPreviewWindow(false);
    if (m_previewDoubles) m_previewDoubles->clear();
    m_previewDoubles.reset();
    playFrom(nullptr);
    for (const int slot : m_held->ownTextSlots()) {
        if (m_renderer) m_renderer->scheduleVideoTextureSlotFree(static_cast<uint32_t>(slot));
    }
    m_held.reset();
}

void Engine::releaseHeldSlots() {
    m_releaseHeldAt.reset();
    if (m_renderer) m_renderer->holdVideoTextureSlotFrees(false);
    if (m_remoteControlStore) m_remoteControlStore->holdFrees(false);
}

bool Engine::keepMediaAsItIs() const {
    if (m_held) return true;  // the held program plays the files that are there now
    if (m_settings.swapMediaWhilePlaying || !m_timeline) return false;
    if (m_timeline->getPlaybackState() == PlaybackState::Playing ||
        m_timeline->isParkedAtBreak()) {
        return true;
    }
    const auto now = std::chrono::steady_clock::now().time_since_epoch();
    return now - std::chrono::nanoseconds(m_lastPlayingNs.load()) < std::chrono::seconds(1);
}

bool Engine::fileIsOpenInClip(const std::string& storedPath) const {
    // By what the clip refers to, as closeMediaFile() does: after Save As the
    // decoder still has the path in the old folder.
    const std::string path = resolveMediaPath(storedPath);
    for (auto [e, clip, state] : m_registry.view<Clip, ClipDecodeState>().each()) {
        if (state.decoder && resolveMediaPath(clip.filepath) == path) return true;
    }
    return m_held && m_held->playsFile(path);
}

bool Engine::wouldReplacePlayingFile(const std::string& storedPath) const {
    const std::string group = groupKeyOf(storedPath);
    const std::string tag   = versionTagOf(storedPath);
    for (auto [e, clip, state] : m_registry.view<Clip, ClipDecodeState>().each()) {
        if (state.decoder && versionTagOf(clip.filepath).empty() &&
            groupKeyOf(clip.filepath) == group &&
            compareVersionTags(versionTagOf(state.decoder->getFilePath()), tag) != 0) {
            return true;
        }
    }
    return false;
}

bool Engine::wouldReplaceModel(const std::string& storedPath) const {
    const auto models = m_registry.view<Model>();
    const bool used = std::any_of(models.begin(), models.end(), [&](entt::entity e) {
        return models.get<Model>(e).filepath == toLogicalPath(storedPath);
    });
    if (!used) return false;
    const auto* known = m_projectManager->findObjectEntry(storedPath);
    if (!known) return true;
    std::error_code ec;
    const auto size = std::filesystem::file_size(
        entity::utf8ToPath(m_projectManager->resolveObjectPath(storedPath)), ec);
    return !ec && static_cast<std::int64_t>(size) != known->lastProbeSizeBytes;
}

void Engine::holdVersion(const std::string& storedPath) {
    if (std::find(m_heldVersions.begin(), m_heldVersions.end(), storedPath) ==
        m_heldVersions.end()) {
        m_heldVersions.push_back(storedPath);
    }
    std::cout << "[ContentScanner] " << storedPath << " waits until playback stops" << std::endl;
    m_notices.post(NoticeCenter::Severity::Info, NoticeCenter::Presentation::Toast,
                   "New version waiting", "\"" + storedPath + "\" is used once playback stops.",
                   "version-held");
}

void Engine::updateModelLocks() {
    // A clip's files are locked by its ClipDecodeState. A mesh is read once and
    // keeps nothing open, and models come and go in many places.
    const auto now = std::chrono::steady_clock::now();
    if (now < m_nextModelLockCheck || !m_projectManager) return;
    m_nextModelLockCheck = now + std::chrono::seconds(1);

    std::map<std::string, FileLock> locks;
    for (auto [e, model] : m_registry.view<Model>().each()) {
        const std::string path = m_projectManager->meshPathFor(model.filepath);
        if (path.empty() || locks.contains(path)) continue;
        const auto old = m_modelLocks.find(path);
        locks[path]    = old != m_modelLocks.end() && old->second.held()
                             ? std::move(old->second)
                             : FileLock(entity::utf8ToPath(path));
    }
    m_modelLocks = std::move(locks);
}

void Engine::drainContentScannerDeltas() {
    ZoneScopedN("ContentScanner::drainDeltas");
    if (!m_contentScanner || !m_projectManager) return;
    const bool hold = keepMediaAsItIs();
    std::vector<ContentScanner::ScanDelta> deltas;
    if (!hold) {
        for (const auto& import : std::exchange(m_heldImports, {})) {
            std::erase(m_heldVersions, import.path);
            finishImport(import.path, import.kind, import.mediaType, import.transcode);
        }
        for (auto& path : std::exchange(m_heldVersions, {})) {
            const bool object = ContentScanner::isObjectExtensionStatic(
                entity::utf8ToPath(path).extension());
            deltas.push_back({ContentScanner::DeltaKind::Added,
                              object ? ContentScanner::DeltaSource::Object
                                     : ContentScanner::DeltaSource::Media,
                              std::move(path)});
        }
    }
    // After the held ones: one of them may have been deleted again.
    for (auto& d : m_contentScanner->drain()) deltas.push_back(std::move(d));
    if (deltas.empty()) return;

    // User effect pack hot reload (issue #54 Phase 6): any Added delta
    // under <project>/effects triggers ONE full rescan per drain (the
    // scanner re-arms Added on file change for this root). Removed
    // deltas are ignored — keep the last-good kind through brief
    // unlink-then-rename sync windows, same policy as media.
    bool effectsChanged = false;
    for (const auto& d : deltas) {
        if (d.source == ContentScanner::DeltaSource::EffectSource &&
            d.kind == ContentScanner::DeltaKind::Added) {
            effectsChanged = true;
            std::cout << "[ContentScanner] effect file changed: "
                      << d.relativePath << std::endl;
        }
    }
    if (effectsChanged && m_effectKindRegistry) {
        const auto before = m_effectKindRegistry->all();
        m_effectKindRegistry->hotReload();
        for (auto&& [e, fx, params] : m_registry.view<Effect, EffectParameters>().each()) {
            const auto old = std::find_if(before.begin(), before.end(), [&](const auto& kind) {
                return kind.kindIdHash == fx.kindId;
            });
            const effects::EffectKind* now = m_effectKindRegistry->find(fx.kindId);
            if (old != before.end() && now) {
                params.values = effects::carryOver(params.values, old->params, now->params);
            }
        }
        broadcastEffectPsoInvalidations();
    }

    std::vector<std::string> restored, added;
    for (const auto& d : deltas) {
        if (d.source == ContentScanner::DeltaSource::EffectSource) continue;
        const bool isObject = (d.source == ContentScanner::DeltaSource::Object);

        switch (d.kind) {
            case ContentScanner::DeltaKind::Added: {
                if (isObject) {
                    if (hold && wouldReplaceModel(d.relativePath)) {
                        holdVersion(d.relativePath);
                        continue;
                    }
                    // 3D model auto-discovery. The library is the dedupe
                    // gate — if we already have an entry (manual import
                    // got here first), just clear missingOnDisk. Otherwise
                    // ingest the file: register it and create-or-update
                    // the Model entity for its logical group.
                    if (auto* e = m_projectManager->findObjectEntry(d.relativePath); e) {
                        e->missingOnDisk = false;
                        // Size-change → hot-reload mesh. Compare the disk
                        // file size against the cached value; mismatch
                        // means an external write replaced the file.
                        std::error_code ec;
                        const auto absPath = m_projectManager->resolveObjectPath(d.relativePath);
                        const auto diskSize = static_cast<std::int64_t>(
                            std::filesystem::file_size(absPath, ec));
                        if (!ec && diskSize != e->lastProbeSizeBytes) {
                            ingestObjectFile(d.relativePath,
                                             ProjectManager::PathKind::Managed);
                        }
                        continue;
                    }
                    ingestObjectFile(d.relativePath,
                                     ProjectManager::PathKind::Managed);
                    std::cout << "[ContentScanner] discovered object "
                              << d.relativePath << std::endl;
                    break;
                }
                const auto* known = m_projectManager->findEntry(d.relativePath);
                if (hold && (!known || known->missingOnDisk) &&
                    wouldReplacePlayingFile(d.relativePath)) {
                    holdVersion(d.relativePath);
                    continue;
                }
                // Discovered files are Managed by definition (they live
                // under the project's content/ tree). addMediaFile is
                // idempotent so it's safe even if a Linked entry happens
                // to point at the same file — the dedupe is via
                // findEntry by string equality of `originalPath`.
                if (auto* e = m_projectManager->findEntry(d.relativePath)) {
                    // Already known: imported by hand, loaded with the project,
                    // or a missing file that came back.
                    if (e->missingOnDisk) restored.push_back(d.relativePath);
                    e->missingOnDisk = false;
                    continue;
                }
                auto& entry = m_projectManager->addMediaFile(
                    d.relativePath, ProjectManager::PathKind::Managed);
                entry.missingOnDisk = false;
                if (m_probeWorker) m_probeWorker->enqueue(d.relativePath);
                std::cout << "[ContentScanner] discovered " << d.relativePath << std::endl;
                added.push_back(d.relativePath);
                break;
            }
            case ContentScanner::DeltaKind::Removed: {
                std::erase(m_heldVersions, d.relativePath);
                std::erase_if(m_heldImports,
                              [&](const HeldImport& i) { return i.path == d.relativePath; });
                // Soft-mark missing — never erase. Brief unlink-then-rename
                // windows during external sync would otherwise nuke user
                // state.
                if (isObject) {
                    if (auto* e = m_projectManager->findObjectEntry(d.relativePath); e) {
                        e->missingOnDisk = true;
                        std::cout << "[ContentScanner] missing object "
                                  << d.relativePath << std::endl;
                    }
                    break;
                }
                if (auto* e = m_projectManager->findEntry(d.relativePath); e) {
                    e->missingOnDisk = true;
                    std::cout << "[ContentScanner] missing " << d.relativePath << std::endl;
                }
                break;
            }
        }
    }
    if (!restored.empty()) openRestoredClips(restored);
    added.insert(added.end(), restored.begin(), restored.end());
    if (!added.empty()) rollToLatest(added);
}

void Engine::saveProjectInteractive(std::function<void()> onSaved) {
    if (!m_projectManager) return;
    const auto& currentPath = m_projectManager->projectPath();
    if (currentPath.empty()) {
        saveProjectAsInteractive(std::move(onSaved));
        return;
    }
    if (saveProject(currentPath) && onSaved) onSaved();
}

void Engine::saveProjectAsInteractive(std::function<void()> onSaved) {
    if (!m_windowManager || !m_projectManager) return;
    std::string suggested = m_projectManager->projectPath().empty()
                                ? std::string{}
                                : entity::pathToUtf8(m_projectManager->projectPath());
    m_windowManager->saveProjectFileDialog(
        suggested,
        [this, onSaved = std::move(onSaved)](const std::string& chosen) {
            if (chosen.empty()) return;  // Cancelled
            if (saveProject(chosen) && onSaved) onSaved();
        });
}

void Engine::openProjectInteractive() {
    if (!m_windowManager) return;
    m_windowManager->openProjectFileDialog(
        [this](const std::string& chosen) {
            if (chosen.empty()) return;  // Cancelled
            confirmUnsavedChanges([this, chosen] { loadProject(chosen); });
        });
}

void Engine::onClipCreated(entt::entity clipEntity, const std::string& filepath) {
    // `filepath` is what the project stores: relative for Managed media.
    const std::string openPath =
        m_projectManager ? m_projectManager->decoderPathFor(filepath) : filepath;
    std::cout << "[Engine] Setting up resources for new clip entity=" << static_cast<uint32_t>(clipEntity)
              << ", file=" << openPath << std::endl;

    const MediaType mediaType = detectMediaType(openPath);
    if (mediaType == MediaType::Unknown) {
        std::cerr << "[Engine] Unsupported media type for: " << openPath << std::endl;
        return;
    }
    auto decoder = createDecoder(mediaType);
    if (!decoder || decoder->open(openPath) != Result::Success) {
        std::cerr << "[Engine] Failed to open media: " << openPath << std::endl;
        return;
    }

    auto* clip = m_registry.try_get<Clip>(clipEntity);
    if (!clip) {
        std::cerr << "[Engine] Clip component not found for entity" << std::endl;
        return;
    }
    // Not always what the clip was made from: a transcode, a restored original
    // or a newer version may be in its place now.
    clip->loaded           = true;
    clip->mediaType        = mediaType;
    clip->width            = decoder->getWidth();
    clip->height           = decoder->getHeight();
    clip->hasAlpha         = decoder->hasAlpha();
    clip->totalMediaFrames = decoder->getDuration();
    if (clip->totalMediaFrames > 0 && clip->mediaOutFrame >= clip->totalMediaFrames) {
        clip->mediaOutFrame = clip->totalMediaFrames - 1;
    }
    if (clip->totalMediaFrames > 0 && clip->mediaStartFrame >= clip->totalMediaFrames) {
        clip->mediaStartFrame = 0;
    }

    if (m_registry.all_of<PrecompMember>(clipEntity)) return;  // its copies play

    // As on project load: always there, and AudioSystem finds out whether the
    // file has sound. The probe may have finished since the clip was made.
    // Precomps are silent (ADR-0029).
    AudioSource silent;
    const bool isCopy = m_registry.all_of<PrecompShadow>(clipEntity);
    auto& audio = isCopy ? silent : m_registry.get_or_emplace<AudioSource>(clipEntity);
    if (m_probeWorker) {
        if (auto probe = m_probeWorker->tryGet(filepath)) {
            audio.hasAudioStream   = probe->hasAudio;
            audio.sourceSampleRate = probe->audioSampleRate;
            audio.sourceChannels   = probe->audioChannels;
        }
    }

    // A source whose media was missing has neither of these.
    m_registry.get_or_emplace<FrameBuffer>(clipEntity);
    auto& videoTex = m_registry.get_or_emplace<VideoTexture>(clipEntity);
    videoTex.width  = clip->width;
    videoTex.height = clip->height;

    if (videoTex.isAllocated()) {
        renewPreviewTexture(clipEntity);
    } else {
        askForVideoSlot(clipEntity);
    }

    auto& state = m_registry.emplace_or_replace<ClipDecodeState>(clipEntity);
    state.open(std::move(decoder));

    std::cout << "[Engine] New clip resources created successfully" << std::endl;
}

void Engine::askForVideoSlot(entt::entity clip) {
    // Slot allocation flows through the bus; the ack fills descriptorSlot.
    const auto& c = m_registry.get<Clip>(clip);
    publishProvisionClipResources(bus::ProvisionClipResources{
        static_cast<std::uint64_t>(clip), AssetId{c.filepath}, c.mediaType, c.framerate,
        c.totalMediaFrames});
}

void Engine::renewPreviewTexture(entt::entity clip) {
    if (!m_held || m_held->plays(clip)) return;
    const auto* old = m_registry.try_get<VideoTexture>(clip);
    if (!old || !old->isAllocated()) return;
    VideoTexture fresh;
    fresh.width  = old->width;
    fresh.height = old->height;
    m_registry.remove<VideoTexture>(clip);
    m_registry.emplace<VideoTexture>(clip, fresh);
    askForVideoSlot(clip);
}

void Engine::freeVideoSlot(std::uint32_t slot) {
    if (!m_renderer) return;
    if (m_held && !m_held->usesSlot(slot)) {
        m_renderer->freeVideoTextureSlotDuringHold(slot);
    } else {
        m_renderer->scheduleVideoTextureSlotFree(slot);
    }
}

std::vector<entt::entity> Engine::closeMediaFile(const std::filesystem::path& absPath) {
    std::vector<entt::entity> clips;
    for (auto [e, clip] : m_registry.view<Clip>().each()) {
        bool uses = entity::utf8ToPath(resolveMediaPath(clip.filepath)) == absPath;
        // Any picture of a sequence, not only the one the clip is named after.
        const auto* state = m_registry.try_get<ClipDecodeState>(e);
        if (!uses && state && state->decoder) {
            const auto files = state->decoder->files();
            uses = files.size() > 1 && std::any_of(files.begin(), files.end(), [&](const std::string& file) {
                return entity::utf8ToPath(file) == absPath;
            });
        }
        if (uses) clips.push_back(e);
    }
    closeClips(clips);
    return clips;
}

void Engine::rollToLatest(const std::vector<std::string>& storedPaths) {
    std::vector<entt::entity>   clips;
    std::map<std::string, bool> plays;  // many clips may share a file
    for (auto [e, clip] : m_registry.view<Clip>(entt::exclude<PreviewDouble>).each()) {
        if (!versionTagOf(clip.filepath).empty()) continue;  // pinned
        const std::string group = groupKeyOf(clip.filepath);
        if (std::none_of(storedPaths.begin(), storedPaths.end(),
                         [&](const std::string& p) { return groupKeyOf(p) == group; })) {
            continue;
        }
        const std::string latest = resolveMediaPath(clip.filepath);
        // A clip whose file was missing has no state.
        const auto* state = m_registry.try_get<ClipDecodeState>(e);
        if (state && state->decoder && state->decoder->getFilePath() == latest) continue;
        // Never let go of a file that plays for one that doesn't.
        const auto [known, isNew] = plays.try_emplace(latest, false);
        if (isNew) {
            const auto probe = createDecoder(detectMediaType(latest));
            known->second    = probe && probe->open(latest) == Result::Success;
        }
        if (!known->second) continue;
        std::cout << "[Engine] " << clip.filepath << " now plays " << latest << std::endl;
        clips.push_back(e);
    }
    closeClips(clips);
    reopenClips(clips);
}

void Engine::closeClips(const std::vector<entt::entity>& clips) {
    for (entt::entity e : clips) {
        destroyClipWorker(e);
        if (m_audioSystem && !(m_held && m_held->plays(e))) m_audioSystem->destroyClipWorker(e);
        m_registry.remove<ClipDecodeState>(e);
        m_registry.get<Clip>(e).loaded = false;
        if (auto* vt = m_registry.try_get<VideoTexture>(e)) {
            vt->currentFrame = nullptr;
            vt->needsUpload  = false;
        }
    }
}

void Engine::reopenClips(const std::vector<entt::entity>& clips) {
    for (entt::entity e : clips) {
        if (m_registry.all_of<PreviewDouble>(e)) continue;  // looked after by publishPreview()
        // By value: onClipCreated adds components.
        const std::string filepath = m_registry.get<Clip>(e).filepath;
        onClipCreated(e, filepath);
    }
}

void Engine::reprobeMedia(const std::string& storedPath) {
    if (!m_probeWorker) return;
    if (auto* entry = m_projectManager ? m_projectManager->findEntry(storedPath) : nullptr) {
        entry->lastProbeSizeBytes = 0;
        entry->lastProbeMtimeUnix = 0;
        entry->cachedProbe        = {};
        entry->missingOnDisk      = false;
    }
    m_probeWorker->forget(storedPath);
    m_probeWorker->enqueue(storedPath);
}

void Engine::destroyClipWorker(entt::entity clipEntity) {
    if (m_held && m_held->plays(clipEntity)) return;  // the take does it
    if (m_decodeSystem) {
        m_decodeSystem->destroyClipWorker(clipEntity);
    }
}

void Engine::createDefaultScreen() {
    // Create a default 16:9 plane model
    entt::entity modelEntity = m_registry.create();
    Model& model = m_registry.emplace<Model>(modelEntity);
    model.name = "Default 16:9 Plane";
    model.filepath = "";  // Built-in, no file
    model.mesh = createDefaultScreenMesh();
    std::cout << "[Engine] Created default model: " << model.name
              << " (" << model.mesh.vertices.size() << " vertices, "
              << model.mesh.indices.size() << " indices)" << std::endl;

    // Create the default screen using that model
    entt::entity screenEntity = m_registry.create();
    Screen& screen = m_registry.emplace<Screen>(screenEntity);
    screen.name = "Main Screen";
    screen.modelEntity = modelEntity;
    screen.width = 1920;
    screen.height = 1080;
    // Default Main Screen renders as a 4m × 2.25m flat panel using the
    // default 16:9 plane mesh. Size in real-world meters per Phase 2 spec.
    screen.size = {4.0f, 2.25f, 0.0f};
    // Seat the screen on the floor by default: position.y = size.y/2 puts
    // the bottom edge at world Y=0. position.y is the center of the quad.
    screen.position = {0.0f, screen.size[1] * 0.5f, 0.0f};
    screen.rotation = {0.0f, 0.0f, 0.0f};
    screen.visible = true;
    screen.opacity = 1.0f;
    screen.zOrder = 0;
    std::cout << "[Engine] Created default screen: " << screen.name
              << " (entity=" << static_cast<uint32_t>(screenEntity) << ", "
              << screen.width << "x" << screen.height << ")" << std::endl;
}

entt::entity Engine::importVideo(const std::string& filepath, int trackIndex, Timecode position) {
    // This is a public wrapper around the internal onMediaDroppedOnTimeline
    // Check if file exists first
    std::error_code ec;
    if (!std::filesystem::exists(entity::utf8ToPath(filepath), ec) &&
        !std::filesystem::exists(entity::utf8ToPath(resolveMediaPath(filepath)), ec)) {
        std::cerr << "[Engine] Import failed: file not found: " << filepath << std::endl;
        return entt::null;
    }

    // Validate track index
    const auto& tracks = editTimeline()->getTracks();
    if (trackIndex < 0 || trackIndex >= static_cast<int>(tracks.size())) {
        std::cerr << "[Engine] Import failed: invalid track index: " << trackIndex << std::endl;
        return entt::null;
    }

    // Call the internal import method
    return onMediaDroppedOnTimeline(filepath, trackIndex, position);
}

bool Engine::runScript(const std::string& filepath) {
    if (!m_commandDispatcher) {
        std::cerr << "[Engine] Script failed: command dispatcher not initialized" << std::endl;
        return false;
    }

    return m_commandDispatcher->loadScript(filepath);
}

void Engine::publishSetOutputEnabled(const bus::SetOutputEnabled& msg) {
    // Single chokepoint for the "registry `enabled` is written editor-side
    // before the message ships" invariant (issue #76): the show-side handler
    // owns window lifecycle only and never writes the registry, so a caller
    // that published without writing would either never bring the window up
    // (enable — snapshot never carries enabled=true) or have lazy creation
    // resurrect it (disable). All callers are editor-thread (commands,
    // ImGui, GLFW key callback), so the write is legal here.
    const auto entity = static_cast<entt::entity>(msg.entity);
    if (m_registry.valid(entity)) {
        if (auto* od = m_registry.try_get<OutputDisplay>(entity)) {
            od->enabled = msg.enabled;
        }
    }
    if (!m_transport) return;
    m_transport->send(bus::Direction::D2R, bus::serialize(bus::Message{msg}));
}

void Engine::publishApplySettings(const bus::ApplySettings& msg) {
    if (!m_transport) return;
    m_transport->send(bus::Direction::D2R, bus::serialize(bus::Message{msg}));
}

void Engine::publishProvisionClipResources(const bus::ProvisionClipResources& msg) {
    if (!m_transport) return;
    m_transport->send(bus::Direction::D2R, bus::serialize(bus::Message{msg}));
}

void Engine::drainCaptureRequestsPreFrame() {
    if (!m_transport) return;
    // Skim D2R for capture requests; everything else gets re-published so
    // the post-beginShowFrame drain below picks it up in the original order.
    std::vector<std::vector<std::uint8_t>> deferred;
    m_transport->drain(bus::Direction::D2R, [&](std::vector<std::uint8_t>&& bytes) {
        auto msg = bus::deserialize(bytes);
        if (!msg) return;
        if (auto* req = std::get_if<bus::RequestComposeCapture>(&*msg)) {
            handleCaptureRequest(*req);
        } else {
            deferred.push_back(std::move(bytes));
        }
    });
    for (auto& bytes : deferred) {
        m_transport->send(bus::Direction::D2R, std::move(bytes));
    }
}

void Engine::handleCaptureRequest(const bus::RequestComposeCapture& req) {
    bus::CaptureCompleted reply{};
    reply.correlationId = req.correlationId;
    reply.ok = false;

    auto sendReply = [&]() {
        if (m_transport) {
            m_transport->send(bus::Direction::R2D,
                              bus::serialize(bus::Message{reply}));
        }
    };

    if (!m_renderer || !m_renderer->isInitialized()) {
        reply.errorMessage = "renderer not initialized";
        sendReply();
        return;
    }

    if (req.hashOnly) {
        uint32_t width = 0;
        uint32_t height = 0;
        std::vector<uint8_t> pixels;
        // #91: a false can be a transient deferral (drain abandoned on a live
        // device) — retry once before declaring the capture failed.
        bool ok = m_renderer->readComposeTargetPixels(
            static_cast<uint32_t>(req.slot), width, height, pixels);
        if (!ok) {
            ok = m_renderer->readComposeTargetPixels(
                static_cast<uint32_t>(req.slot), width, height, pixels);
        }
        if (!ok) {
            reply.errorMessage = "readComposeTargetPixels failed";
            sendReply();
            return;
        }

        // FNV-1a 64 -- deterministic, dependency-free, good enough for
        // exact-match pixel comparisons. Same constants and emit format as
        // the pre-bus path so existing goldens stay valid.
        constexpr std::uint64_t FNV_OFFSET = 0xcbf29ce484222325ULL;
        constexpr std::uint64_t FNV_PRIME  = 0x00000100000001b3ULL;
        std::uint64_t hash = FNV_OFFSET;
        for (uint8_t b : pixels) {
            hash ^= static_cast<std::uint64_t>(b);
            hash *= FNV_PRIME;
        }

        char buf[64];
        int n = std::snprintf(buf, sizeof(buf), "%016llx %ux%u\n",
                              static_cast<unsigned long long>(hash), width, height);
        if (n <= 0) {
            reply.errorMessage = "snprintf failed";
            sendReply();
            return;
        }
        reply.hexHash.assign(buf, static_cast<size_t>(n));
        reply.ok = true;
        sendReply();
        return;
    }

    // Screenshot path -- write a PNG from compose target or back buffer.
    // #91: a false can be a transient deferral (drain abandoned on a live
    // device) — retry once before declaring the capture failed.
    auto capture = [&]() {
        return req.fullWindow
            ? m_renderer->captureBackBufferToPNG(req.pngPath)
            : m_renderer->captureComposeTargetToPNG(
                  req.pngPath, static_cast<uint32_t>(req.slot));
    };
    bool ok = capture();
    if (!ok) ok = capture();
    if (!ok) {
        reply.errorMessage = req.fullWindow
            ? "captureBackBufferToPNG failed"
            : "captureComposeTargetToPNG failed";
    } else {
        reply.ok = true;
    }
    sendReply();
}

void Engine::drainRendererToDirector() {
    ZoneScopedN("drainR2D");
    if (!m_transport) return;
    auto* broker = m_director ? m_director->getCaptureBroker() : nullptr;
    m_transport->drain(bus::Direction::R2D, [&](std::vector<std::uint8_t>&& bytes) {
        auto msg = bus::deserialize(bytes);
        if (!msg) return;
        std::visit([&](auto& body) {
            using T = std::decay_t<decltype(body)>;
            if constexpr (std::is_same_v<T, bus::CaptureCompleted>) {
                if (broker) broker->handleCaptureCompleted(body);
            } else if constexpr (std::is_same_v<T, bus::ResourcesProvisioned>) {
                // Director side: write the Renderer-allocated slot back
                // onto the VideoTexture component. The clip is stamped
                // with descriptorSlot=UINT32_MAX between
                // ProvisionClipResources publish and this reply -- the
                // compositor's isAllocated() guard skips the clip during
                // that window (one tick under sequential ticking).
                const auto entity = static_cast<entt::entity>(body.entity);
                auto* videoTex = m_registry.try_get<VideoTexture>(entity);
                if (m_held && body.ok && body.descriptorSlot >= 0) {
                    // Asked for just before the hold. If the document has no use for the
                    // slot any more, freeing it waits for the take.
                    m_held->giveSlot(entity, static_cast<uint32_t>(body.descriptorSlot),
                                     body.generation);
                }
                if (body.ok && body.descriptorSlot >= 0 &&
                    (!videoTex || videoTex->isAllocated())) {
                    // Nobody to take it: the clip was deleted while the request
                    // was in flight, or deleted and brought back (same entity,
                    // two requests) and already served.
                    freeVideoSlot(static_cast<uint32_t>(body.descriptorSlot));
                } else if (videoTex) {
                    if (body.ok && body.descriptorSlot >= 0) {
                        videoTex->descriptorSlot =
                            static_cast<uint32_t>(body.descriptorSlot);
                        // #90: stamp the slot's reuse generation alongside the
                        // slot index so the bake threads it through the snapshot.
                        videoTex->generation = body.generation;
                        // Pre-allocate the D3D12 texture for this slot so the
                        // show thread's first uploadVideoFrameToSlot does NOT
                        // hit uploadWouldResize — since #89 that path defers
                        // behind the slot's editor gate (frames of latency),
                        // and before that it was a show-thread waitForGpu
                        // stall; either way missed first frames. Mirrors the
                        // ProjectManager::loadMedia path (Fix 9) for clips
                        // created via ImportVideo / drag-drop (which bypass
                        // the project-load path). On a REUSED slot index this
                        // prepareTexture races a possible in-flight show upload
                        // of the prior occupant — made safe by the slot's mutex + the
                        // #90 generation guard (canonical rationale in
                        // TextureUploader::prepareTexture's threading contract).
                        if (m_renderer) {
                            if (auto* clip = m_registry.try_get<Clip>(entity);
                                clip && clip->width > 0 && clip->height > 0) {
                                const auto* twin  = m_registry.try_get<PreviewDouble>(entity);
                                const auto* state = m_registry.try_get<ClipDecodeState>(
                                    twin && m_registry.valid(twin->of) ? twin->of : entity);
                                m_renderer->prepareVideoTextureSlot(
                                    videoTex->descriptorSlot,
                                    clip->width,
                                    clip->height,
                                    state && state->decoder ? state->decoder->getTextureFormat()
                                                            : TextureFormat::RGBA8_UNORM);
                            }
                        }
                    } else {
                        std::cerr << "[Engine] ResourcesProvisioned failed for entity="
                                  << static_cast<uint32_t>(entity)
                                  << ": " << body.errorMessage << std::endl;
                    }
                }
            } else if constexpr (std::is_same_v<T, bus::ScreenRenderTargetAllocated>) {
                // Show thread allocated a compose-target slot for a Screen.
                // Write it back into the Screen component on the editor thread
                // so the next SceneSnapshot carries the valid slot.
                const auto entity = static_cast<entt::entity>(body.entity);
                if (auto* screen = m_registry.try_get<Screen>(entity)) {
                    screen->renderTargetSlot  = body.slot;
                    screen->renderTargetValid = (body.slot != UINT32_MAX);
                }
            } else if constexpr (std::is_same_v<T, bus::OutputWindowSlotUpdated>) {
                // Show thread created/destroyed an output window (issue
                // #76). Mirror the slot into OutputDisplay for the
                // OutputsWindow UI — display-only; the authoritative map is
                // show-thread-owned inside OutputManager. The entity may
                // already be gone (removeOutput races the reply) — validate.
                const auto entity = static_cast<entt::entity>(body.entity);
                if (m_registry.valid(entity)) {
                    if (auto* od = m_registry.try_get<OutputDisplay>(entity)) {
                        od->outputWindowSlot = body.slot;
                    }
                }
            } else if constexpr (std::is_same_v<T, bus::GenerativeLayerRenderTargetAllocated>) {
                // Mirror of ScreenRenderTargetAllocated for generative
                // layers. The PASS 1 compositor draws into this slot;
                // PASS 2 blits it onto the target screen via the unified
                // ContentLayerSnapshot path.
                const auto entity = static_cast<entt::entity>(body.entity);
                for (entt::registry* reg : {&m_registry, &playingRegistry()}) {
                    if (!reg->valid(entity)) continue;
                    if (auto* gen = reg->try_get<GenerativeLayer>(entity)) {
                        gen->renderTargetSlot = static_cast<int>(body.slot);
                    }
                }
            } else if constexpr (std::is_same_v<T, bus::EffectChainRenderTargetAllocated>) {
                // PASS 1.5 of the compositor allocated one of the two
                // ping-pong slots for a layer's effect chain (issue #54).
                // Write the slot back into EffectChainRenderTargets so the
                // next SceneSnapshot carries it; show-side PASS 1.5 reuses
                // the slot until the layer/chain goes away.
                const auto entity = static_cast<entt::entity>(body.entity);
                for (entt::registry* reg : {&m_registry, &playingRegistry()}) {
                    if (!reg->valid(entity)) continue;
                    auto& rts = reg->get_or_emplace<EffectChainRenderTargets>(entity);
                    if (body.side == 0) rts.slotA = static_cast<std::int32_t>(body.slot);
                    else                rts.slotB = static_cast<std::int32_t>(body.slot);
                    rts.width  = body.width;
                    rts.height = body.height;
                }
            } else if constexpr (std::is_same_v<T, bus::EffectCompileFailed>) {
                // Phase 6 — user-authored HLSL compile failure. Editor-side
                // surface (red badge on the affected node in the graph
                // editor) is wired up in Phase 6; Phase 2 just logs.
                std::cerr << "[Engine] EffectCompileFailed kind=0x"
                          << std::hex << body.kindIdHash << std::dec
                          << ": " << body.errorMessage << std::endl;
            } else if constexpr (std::is_same_v<T, bus::SectionBreakDetected>) {
                // NEW-08 — the show thread's detector found a section-break
                // crossing and already snapped + paused the playhead. Run
                // the registry-mutating catch-up (seed ClipPlaybackPhase,
                // raise the scheduler at-break latch) on the editor thread.
                if (m_sectionScheduler) {
                    m_sectionScheduler->handleBreakAt(body.breakFrame);
                }
            } else if constexpr (std::is_same_v<T, bus::SectionGoApplied>) {
                if (m_sectionScheduler) {
                    m_sectionScheduler->handleGoAt(body.breakFrame, body.rateTimeNs);
                }
            } else if constexpr (std::is_same_v<T, bus::DeviceLost>) {
                // Autosave-on-device-loss. The Engine already observed
                // isDeviceLost() in the main loop and set m_running=false.
                // Write a .autosave beside the project file, then set the
                // relaunch flag so main.cpp can spawn a recovery process.
                // Single-relaunch latch: skip if this process is already a
                // recovery launch (m_isRecoveryRelaunch) to prevent storms.
                std::cerr << "[Engine] bus::DeviceLost received on R2D drain "
                          << "(HRESULT=0x" << std::hex << body.hresult << std::dec
                          << "): " << body.reason << std::endl;
                // The autosave always runs (a recovery session must not
                // lose work on a second device loss); only the relaunch is
                // latched to once per crash chain.
                const std::filesystem::path autosavePath = writeDeviceLostAutosave();
                if (!autosavePath.empty() && !m_isRecoveryRelaunch) {
                    m_relaunchProjectPath         = autosavePath;
                    m_relaunchOriginalProjectPath = m_projectManager->projectPath();
                    m_relaunchRequested           = true;
                } else if (!autosavePath.empty()) {
                    std::cerr << "[Engine] Recovery session: autosave written, "
                                 "not relaunching again." << std::endl;
                }
            }
            // FrameDropped:
            // informational or deferred — no action needed in this path.
        }, *msg);
    });
}

std::filesystem::path Engine::writeDeviceLostAutosave() {
    if (!m_projectManager || !m_timeline) return {};
    const std::filesystem::path projectPath = m_projectManager->projectPath();
    if (projectPath.empty()) return {};
    // "<stem>.autosave.entity" so ProjectSerializer's extension check passes
    // without double-appending.
    const std::filesystem::path autosavePath =
        ProjectManager::deviceLostAutosavePathFor(projectPath);
    if (ProjectSerializer::save(*m_timeline, autosavePath, m_projectManager)) {
        std::cerr << "[Engine] Device-lost autosave: " << entity::pathToUtf8(autosavePath) << std::endl;
        return autosavePath;
    }
    std::cerr << "[Engine] Device-lost autosave failed: "
              << ProjectSerializer::getLastError() << std::endl;
    return {};
}

void Engine::postSignalEmit(const entity::plugin::SignalEmitPod& emit) noexcept {
    if (m_pluginCtx) m_pluginCtx->postSignalEmit(emit);
}

void Engine::postSignalEmit(const bus::SignalEmit& emit) noexcept {
    // Convert bus::SignalEmit -> SignalEmitPod so the show thread can call this
    // directly without touching plugin-api types explicitly.
    entity::plugin::SignalEmitPod pod;
    const std::size_t addrLen =
        std::min(emit.address.size(), entity::plugin::SignalEmitPod::kMaxAddressLen);
    std::memcpy(pod.address, emit.address.c_str(), addrLen);
    pod.address[addrLen] = '\0';
    const std::size_t argCount =
        std::min(emit.args.size(), entity::plugin::SignalEmitPod::kMaxArgs);
    for (std::size_t i = 0; i < argCount; ++i) {
        const auto& src = emit.args[i];
        auto& dst = pod.args[i];
        dst.type = static_cast<entity::plugin::SignalArgPod::Type>(
            static_cast<int>(src.type));
        dst.i = src.i;
        dst.f = src.f;
        const std::size_t sLen =
            std::min(src.s.size(), entity::plugin::SignalArgPod::kMaxStringLen);
        std::memcpy(dst.s, src.s.c_str(), sLen);
        dst.s[sLen] = '\0';
    }
    pod.argCount = argCount;
    postSignalEmit(pod);
}

void Engine::onModelDestroyed(entt::registry& reg, entt::entity e) {
    const Model& m = reg.get<Model>(e);
    // Show thread drops its copy of the geometry. Sent after every
    // SceneSnapshot that could name this model, so a stale snapshot finds
    // the id gone and skips the target (ShowMeshStore::find).
    if (m.showMeshRevision != 0 && m_transport) {
        bus::ReleaseMesh msg{};
        msg.meshId = static_cast<std::uint64_t>(e);
        m_transport->send(bus::Direction::D2R, bus::serialize(bus::Message{msg}));
    }
    if (!m.gpuResourcesValid) return;
    if (auto* stage = m_renderer ? m_renderer->stageRenderer() : nullptr)
        stage->scheduleMeshSlotFree(m.vertexBufferSlot);
}

void Engine::onVideoTextureDestroyed(entt::registry& reg, entt::entity e) {
    const VideoTexture& vt = reg.get<VideoTexture>(e);
    if (!vt.isAllocated()) return;
    freeVideoSlot(vt.descriptorSlot);
}

} // namespace entity
