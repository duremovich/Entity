#pragma once

#include <algorithm>
#include <cstdint>
#include <filesystem>
#include <string>
#include <thread>

namespace entity {

/**
 * Settings — machine-global Entity preferences (not per-project).
 *
 * These are values whose "right answer" is hardware- or user-dependent, not
 * show-dependent: how much RAM to dedicate to the frame cache, where to put
 * the autosave directory, the user's preferred default transcode policy.
 * Per-project values (timeline FPS, screen layout, clip choices) live in the
 * .entity file and are owned by ProjectSerializer; this is the other side of
 * that line.
 *
 * Storage location:
 *   - Windows:  %APPDATA%/Entity/settings.json
 *   - macOS:    ~/Library/Application Support/Entity/settings.json (TODO)
 *   - Linux:    ~/.config/Entity/settings.json (TODO)
 *
 * On first run the file doesn't exist; loadSettings() returns the default-
 * constructed Settings. saveSettings() creates the parent directory if needed.
 *
 * Adding a new setting:
 *   1. Add a field with a default initializer below.
 *   2. Add a key in Settings.cpp's serialize/deserialize blocks (preserve
 *      existing values — older config files must still load cleanly).
 *   3. Surface it in the Preferences dialog (src/ui/SettingsWindow.cpp).
 */
struct Settings {
    // Total RAM budget for the FrameCache, in bytes.
    // 3 GiB eliminates the Fix 4 cache-miss-recovery pattern observed
    // at stress_16screen_progressive at the 2 GiB default: the force-seek
    // thrash loop (Cache-miss recoveries p95 = 3 at 2 GiB) drops to 0 at
    // 3 GiB. Decode throughput, not cache size, is the dominant bottleneck
    // on 1080p multi-clip loads -- see Phase 3a sweep in docs/perf/
    // (stress_16screen_progressive-{2,3,4,6}GiB.summary.json): hit rate
    // stays flat at 50% from 3 GiB through 6 GiB because workers are
    // 80+ frames behind the playhead, not because frames are evicted.
    // Hardware-dependent: drop on a laptop with < 16 GB RAM via
    // settings.json. Raise for 4K projects.
    uint64_t frameCacheBytes{3072ull * 1024ull * 1024ull};

    // -----------------------------------------------------------------
    // Decode worker warm-set budget (2026-07 — IIWY_fromQlab OOM fix).
    // A clip gets a live decode/audio worker only when it overlaps
    // [playhead - 2 s, playhead + decodeLookaheadSeconds], overlaps the
    // armed cue's window, or left the warm set < 5 s ago (grace).
    // decodeWorkerCap bounds video and audio worker counts separately
    // (nearest-to-playhead wins). decoderThreadCount is the FFmpeg
    // slice-threading thread_count per ProRes decoder — NOT frame
    // threading, which multiplies per-decoder memory by thread count.
    // Pixel conversion of >8-bit video of any codec uses it too.
    // -----------------------------------------------------------------
    double decodeLookaheadSeconds{20.0};
    int    decodeWorkerCap{32};
    // Default: a third of the machine, 4 to 8. Two 4K clips got 40-80% more frames
    // with 8 than with 4; with more clips than the CPU can decode it gains nothing (#67).
    int    decoderThreadCount{std::clamp(static_cast<int>(std::thread::hardware_concurrency() / 3), 4, 8)};

    // -----------------------------------------------------------------
    // Phase C.12 #7 — OCIO color management.
    //
    // Empty `ocioConfigPath` = use the bundled ACES Studio Config 1.3 (OCIO
    // 2.4+ ships it as a built-in resource — no on-disk file needed). A
    // non-empty path loads the user's custom .ocio config via
    // CreateFromFile. C.12 ships restart-required hot-swap; the editor
    // notices the new path on next launch.
    //
    // The default-* fields are *fallback* values consulted when a decoder
    // can't determine the source color space from the codec. Always
    // overridden by explicit metadata: ProRes' AVCOL_SPC_*, HAP variant
    // tags, etc. PNG always consults defaultPngInputCs because the PNG
    // spec doesn't carry an OCIO color-space name — only an EOTF.
    //
    // The two "default*" output fields are *initial* values for the next
    // OutputDisplay the user creates; per-output overrides land in C.12 #8
    // (project-persistent display+view per OutputDisplay). Empty = OCIO
    // config's own default display/view.
    // -----------------------------------------------------------------
    std::string ocioConfigPath;
    std::string defaultVideoInputCs{"Linear Rec.709 (sRGB)"};
    std::string defaultPngInputCs{"sRGB - Display"};
    std::string defaultDisplay;
    std::string defaultView;

    // -----------------------------------------------------------------
    // #32 — per-import storage decision (Copy into project vs. Link to
    // original). Default Ask: the unified import modal pops on every
    // import and offers "Don't ask again" toggles that flip this to
    // AlwaysCopy / AlwaysLink. Per-machine, not per-project — different
    // workstations may want different defaults (touring rig vs. authoring
    // box).
    // -----------------------------------------------------------------
    enum class ImportStoragePolicy : uint8_t {
        Ask         = 0,
        AlwaysCopy  = 1,
        AlwaysLink  = 2,
    };
    ImportStoragePolicy importStoragePolicy{ImportStoragePolicy::Ask};

    // Put new file versions and finished transcodes under clips while the show
    // plays. Off: they wait until playback stops (ADR-0010).
    bool swapMediaWhilePlaying{false};

    // -----------------------------------------------------------------
    // OSC receiver plugin. Read once at plugin register time
    // (Engine::initialize loads + publishes settings before
    // registerStaticPlugins runs). Restart-to-apply, mirroring
    // ocioConfigPath's lifecycle. ENV var ENTITY_OSC_PORT still wins
    // when set, as a developer escape hatch.
    // -----------------------------------------------------------------
    bool     oscReceiverEnabled{true};
    uint16_t oscReceiverPort{53000};

    // -----------------------------------------------------------------
    // OSC sender plugin. Opt-in (default off — outbound is noisier and
    // unexpected if fired without user intent). Restart-to-apply.
    //
    // oscSenderDestinationsJson: JSON array of {host, port, enabled}
    // objects. Empty = no destinations; plugin logs once and skips all
    // sendto calls (worker still runs). Phase 7 (Settings UI) surfaces
    // both fields in the Preferences dialog.
    // -----------------------------------------------------------------
    bool        oscSenderEnabled{false};
    std::string oscSenderDestinationsJson;

    // -----------------------------------------------------------------
    // DMX / Art-Net / sACN / Enttec plugin (Phase D, #13).
    //
    // Every surface is opt-in -- new I/O surfaces default off so
    // installing the build doesn't unexpectedly bind ports. Editing
    // any of these requires an editor restart; the plugin reads them
    // once at register time.
    //
    // Per-project DMX channel mappings live in the .entity file
    // (schema v22+, Phase 5), NOT in Settings. The plugin's baked
    // default mapping table covers transport + cues 1-4 on universe 0
    // out-of-box.
    // -----------------------------------------------------------------
    bool        dmxArtnetEnabled{false};
    uint16_t    dmxArtnetListenPort{6454};
    bool        dmxSacnEnabled{false};
    bool        dmxOutEnabled{false};
    std::string dmxOutArtnetTargets;        // comma-separated dotted-quad IPs; empty -> broadcast
    bool        dmxOutSacnEnabled{false};
    bool        dmxEnttecEnabled{false};
    std::string dmxEnttecPort;              // e.g. "COM5"; empty -> auto-pick first FTDI device
    uint16_t    dmxEnttecUniverse{0};

    // -----------------------------------------------------------------
    // Audio output. When false, the audio engine is not started and
    // all audio playback is silenced. Useful for headless / loopback
    // environments where no audio device is available or desired.
    // -----------------------------------------------------------------
    bool audioOutputEnabled{true};

    // -----------------------------------------------------------------
    // Active named workspace (UI dock layout). The workspaces themselves
    // live in `%APPDATA%/Entity/workspaces.json` (see WorkspaceStore);
    // this field is just the "currently selected" pointer. Survives app
    // restarts so the user reopens into whichever workspace they last
    // had active.
    // -----------------------------------------------------------------
    std::string activeWorkspace{"Default"};
};

/**
 * Process-wide Settings snapshot accessor.
 *
 * Decoders consult this from worker threads to read user defaults like
 * `defaultPngInputCs` without having a live Settings reference plumbed
 * through every constructor / factory call. Thread-safe; returns a copy
 * (the strings are short and the call is rare — once per decoded frame at
 * worst).
 *
 * Engine calls `publishActiveSettings()` once at startup after loadSettings()
 * and again whenever the Preferences modal applies a change.
 */
Settings activeSettings();
void publishActiveSettings(const Settings& s);

/**
 * Resolve the absolute path to `settings.json` for the current platform/user.
 * The directory may not exist yet; saveSettings() creates it on demand.
 */
std::filesystem::path settingsPath();

/**
 * Load settings from disk, or return defaults if the file doesn't exist or
 * is unreadable. Never throws — corrupt JSON is logged and treated as
 * "use defaults" so a busted settings.json can't brick the editor.
 */
Settings loadSettings();

/** Same, but reads from a specific path (used by tests). */
Settings loadSettings(const std::filesystem::path& path);

/**
 * Persist settings to disk. Creates the parent directory if needed. Returns
 * false on I/O failure (and leaves any pre-existing file intact — writes via
 * a temp-file + rename to avoid half-written state on crash).
 */
bool saveSettings(const Settings& settings);

/** Same, but writes to a specific path (used by tests). */
bool saveSettings(const Settings& settings, const std::filesystem::path& path);

} // namespace entity
