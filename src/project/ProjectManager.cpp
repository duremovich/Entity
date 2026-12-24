/**
 * ProjectManager implementation. See header for the rationale.
 */

#include "entity/project/ProjectManager.hpp"
#include "entity/precomp/PrecompLibrary.hpp"
#include "entity/core/PathUtf8.hpp"
#include "entity/project/MediaVersioning.hpp"
#include "entity/project/ProjectSerializer.hpp"
#include "entity/timeline/Timeline.hpp"
#include "entity/render/IRenderer.hpp"
#include "entity/components/Clip.hpp"
#include "entity/components/ClipDecodeState.hpp"
#include "entity/components/VideoTexture.hpp"
#include "entity/components/FrameBuffer.hpp"
#include "entity/components/AudioSource.hpp"
#include "entity/media/Decoder.hpp"
#include "entity/media/TranscodeManager.hpp"  // isHapMediaType
#include "entity/media/DecodedFrame.hpp"
#include <cstring>
#include <cctype>
#include <algorithm>
#include <set>
#include <iostream>
#include <unordered_map>
#include <unordered_set>

#ifdef _WIN32
#include <Windows.h>
#endif

namespace entity {

void ProjectManager::initialize(Timeline* timeline, entt::registry* registry, IRenderer* renderer) {
    m_timeline = timeline;
    m_registry = registry;
    m_renderer = renderer;
}

std::optional<std::string> ProjectManager::projectNameError(const std::string& name) {
    if (name.empty()) return "Project name is empty.";
    for (const char c : name) {
        // A path separator would quietly create nested folders.
        if (static_cast<unsigned char>(c) < 0x20 || std::strchr("<>:\"/\\|?*", c)) {
            return "Project name can't contain any of  < > : \" / \\ | ? *";
        }
    }
    if (name.back() == '.' || name.back() == ' ') {
        return "Project name can't end with a dot or a space.";
    }
    // Windows device names, also with an extension: "nul.show" is NUL.
    std::string stem = name.substr(0, name.find('.'));
    while (!stem.empty() && stem.back() == ' ') stem.pop_back();
    for (char& c : stem) c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
    const bool numbered = stem.size() == 4 && stem[3] >= '1' && stem[3] <= '9' &&
                          (stem.starts_with("COM") || stem.starts_with("LPT"));
    if (numbered || stem == "CON" || stem == "PRN" || stem == "AUX" || stem == "NUL") {
        return "\"" + stem + "\" is reserved by Windows. Pick another name.";
    }
    return std::nullopt;
}

bool ProjectManager::createNew(const std::filesystem::path& parentDir,
                                const std::string& projectName,
                                std::string* errorOut) {
    auto fail = [errorOut](std::string msg) -> bool {
        std::cerr << "[ProjectManager] createNew: " << msg << std::endl;
        if (errorOut) *errorOut = std::move(msg);
        return false;
    };

    if (auto error = projectNameError(projectName)) return fail(std::move(*error));

    const std::filesystem::path projectRoot = parentDir / projectName;

    std::error_code existsEc;
    if (std::filesystem::exists(projectRoot, existsEc)) {
        return fail("A folder named '" + projectName +
                    "' already exists at this location. "
                    "Pick a different name or delete the existing one.");
    }

    auto mkdir = [&fail](const std::filesystem::path& dir) -> bool {
        std::error_code ec;
        std::filesystem::create_directories(dir, ec);
        if (!ec) return true;
        // permission_denied wraps Win32 ERROR_ACCESS_DENIED; surface a
        // hint so the user knows it's not a name/path problem.
        if (ec == std::errc::permission_denied) {
            return fail("This location requires administrator rights to "
                        "write to (cannot create '" + entity::pathToUtf8(dir) +
                        "'). Pick a different folder, or relaunch Entity "
                        "as administrator.");
        }
        return fail("Failed to create '" + entity::pathToUtf8(dir) + "': " + ec.message());
    };

    std::cerr << "[ProjectManager] createNew: making folders in "
              << entity::pathToUtf8(projectRoot) << std::endl;
    // Build the subdirectory tree. create_directories cascades, so
    // .cache/thumbnails creates .cache/ on the way. The legacy
    // content/unsorted/ subdir is no longer created (#32) — imports
    // land in content/ root unless the user picks a subfolder.
    if (!mkdir(projectRoot / kContentDir))                return false;
    if (!mkdir(projectRoot / kPresetsDir))                return false;
    if (!mkdir(projectRoot / kObjectsDir))                return false;
    if (!mkdir(projectRoot / kExportsDir))                return false;
    if (!mkdir(projectRoot / kSnapshotsDir))              return false;
    if (!mkdir(projectRoot / kCacheDir / kThumbnailsDir)) return false;

    // Write a minimal v7 .entity at the root by routing through
    // ProjectSerializer with a temporary Timeline+registry. This keeps the
    // schema version in lockstep with PROJECT_VERSION automatically rather
    // than hand-rolling JSON that would silently rot when v8 lands.
    const std::filesystem::path projectFile =
        projectRoot / (projectName + ProjectSerializer::FILE_EXTENSION);

    // New project starts with no media. Clear any leftover library state
    // from a prior project so the empty save reflects "new project."
    m_loadedMediaFiles.clear();
    m_projectPath.clear();
    clearProjectSettings();

    if (m_precompLibrary) m_precompLibrary->clear();

    entt::registry tmpRegistry;
    Timeline tmpTimeline(tmpRegistry);
    std::cerr << "[ProjectManager] createNew: writing " << entity::pathToUtf8(projectFile)
              << std::endl;
    if (!ProjectSerializer::save(tmpTimeline, projectFile, this)) {
        std::string serializerErr = ProjectSerializer::getLastError();
        // Best-effort cleanup of the half-built tree so the next attempt at
        // the same name doesn't trip the "already exists" guard.
        std::error_code rmEc;
        std::filesystem::remove_all(projectRoot, rmEc);
        return fail("Failed to write project file '" + entity::pathToUtf8(projectFile) +
                    "': " +
                    (serializerErr.empty() ? std::string("unknown error")
                                           : serializerErr));
    }

    { std::unique_lock lk(m_stateMutex); m_projectPath = projectFile; }
    std::cout << "[ProjectManager] Created new project at "
              << entity::pathToUtf8(projectFile) << std::endl;
    return true;
}

bool ProjectManager::saveAsBundle(const std::filesystem::path& parentDir,
                                   const std::string& projectName) {
    namespace fs = std::filesystem;
    m_lastSaveError.clear();  // only the final save() below sets it

    if (const auto error = projectNameError(projectName)) {
        std::cerr << "[ProjectManager] saveAsBundle: " << *error << std::endl;
        return false;
    }
    if (projectName.find('/')  != std::string::npos ||
        projectName.find('\\') != std::string::npos) {
        std::cerr << "[ProjectManager] saveAsBundle: projectName must not contain "
                  << "path separators ('" << projectName << "')" << std::endl;
        return false;
    }
    if (m_projectPath.empty()) {
        // No source root to copy from. The caller can use createNew() +
        // save() instead if they want a fresh structured project.
        std::cerr << "[ProjectManager] saveAsBundle: no current project to bundle from "
                     "(save the project once at its current location first)" << std::endl;
        return false;
    }

    const fs::path srcRoot     = m_projectPath.parent_path();
    const fs::path newRoot     = parentDir / projectName;
    const fs::path newFile     = newRoot / (projectName + ProjectSerializer::FILE_EXTENSION);

    std::error_code ec;
    if (fs::exists(newRoot, ec)) {
        std::cerr << "[ProjectManager] saveAsBundle: target already exists: "
                  << entity::pathToUtf8(newRoot) << std::endl;
        return false;
    }

    // Build the destination subdirectory tree. create_directories cascades
    // so missing intermediate parents on the parentDir side are created.
    fs::create_directories(newRoot, ec);
    if (ec) {
        std::cerr << "[ProjectManager] saveAsBundle: failed to create root "
                  << entity::pathToUtf8(newRoot) << ": " << ec.message() << std::endl;
        return false;
    }

    // Sub-directories that participate in the bundle. .cache/ is excluded;
    // it's machine-local and regenerable. Each entry is copied recursively
    // when it exists in the source; absent ones are silently skipped.
    const std::array<const char*, 5> bundleDirs = {
        kContentDir, kPresetsDir, kObjectsDir, kExportsDir, kSnapshotsDir,
    };

    auto copyOptions = fs::copy_options::recursive
                     | fs::copy_options::skip_symlinks
                     | fs::copy_options::overwrite_existing;

    for (const char* dirName : bundleDirs) {
        const fs::path srcDir = srcRoot / dirName;
        if (!fs::exists(srcDir, ec)) continue;

        const fs::path dstDir = newRoot / dirName;
        fs::create_directories(dstDir, ec);
        fs::copy(srcDir, dstDir, copyOptions, ec);
        if (ec) {
            std::cerr << "[ProjectManager] saveAsBundle: failed to copy "
                      << entity::pathToUtf8(srcDir) << " -> " << entity::pathToUtf8(dstDir)
                      << ": " << ec.message() << std::endl;
            // Best-effort cleanup of the half-written destination so a
            // retry isn't blocked by the "target exists" guard.
            std::error_code rmEc;
            fs::remove_all(newRoot, rmEc);
            return false;
        }
    }

    // Write the .entity at the new root. We reuse the existing save() path
    // by temporarily pointing m_projectPath at the new file; on failure
    // restore the old path + tear down the partial bundle.
    const fs::path oldProjectPath = m_projectPath;
    { std::unique_lock lk(m_stateMutex); m_projectPath = newFile; }
    if (!save(newFile)) {
        { std::unique_lock lk(m_stateMutex); m_projectPath = oldProjectPath; }
        std::error_code rmEc;
        fs::remove_all(newRoot, rmEc);
        std::cerr << "[ProjectManager] saveAsBundle: project file write failed; "
                     "rolled back partial bundle" << std::endl;
        return false;
    }

    std::cout << "[ProjectManager] Saved bundle to " << entity::pathToUtf8(newFile) << std::endl;
    return true;
}

std::filesystem::path ProjectManager::deviceLostAutosavePathFor(
        const std::filesystem::path& projectPath) {
    if (projectPath.empty()) return {};
    std::filesystem::path name = projectPath.stem();
    name += ".autosave.entity";
    return projectPath.parent_path() / name;
}

std::filesystem::path ProjectManager::projectPathForDeviceLostAutosave(
        const std::filesystem::path& autosavePath) {
    // "<stem>.autosave.entity": extension ".entity", stem ends ".autosave".
    if (autosavePath.extension() != ".entity") return {};
    const std::filesystem::path inner = autosavePath.stem();   // "<stem>.autosave"
    if (inner.extension() != ".autosave") return {};
    std::filesystem::path name = inner.stem();                 // "<stem>"
    if (name.empty()) return {};
    name += ".entity";
    return autosavePath.parent_path() / name;
}

bool ProjectManager::save(const std::filesystem::path& filepath) {
    m_lastSaveError.clear();
    if (!m_timeline) {
        m_lastSaveError = "Project subsystem not initialized (no timeline).";
        std::cerr << "[ProjectManager] Cannot save: timeline not set" << std::endl;
        return false;
    }

    std::filesystem::path savePath = filepath;
    if (savePath.empty()) {
        savePath = m_projectPath.empty() ? std::filesystem::path("project.entity")
                                         : m_projectPath;
    }

    std::cout << "[ProjectManager] Saving project to " << entity::pathToUtf8(savePath) << "..." << std::endl;

    // Create the parent directory if needed — without this, scripted Save
    // commands writing to fresh test_output/ subdirs hit ofstream::open
    // failure in ProjectSerializer.
    if (savePath.has_parent_path()) {
        std::error_code ec;
        std::filesystem::create_directories(savePath.parent_path(), ec);
        if (ec) {
            m_lastSaveError = "Could not create folder \"" +
                              entity::pathToUtf8(savePath.parent_path()) + "\": " + ec.message();
            std::cerr << "[ProjectManager] Failed to create parent directory '"
                      << entity::pathToUtf8(savePath.parent_path()) << "': " << ec.message() << std::endl;
            return false;
        }
    }

    if (!ProjectSerializer::save(*m_timeline, savePath, this)) {
        m_lastSaveError = ProjectSerializer::getLastError();
        if (m_lastSaveError.empty()) m_lastSaveError = "unknown error";
        std::cerr << "[ProjectManager] Save failed: " << m_lastSaveError << std::endl;
        return false;
    }

    { std::unique_lock lk(m_stateMutex); m_projectPath = savePath; }
    std::cout << "[ProjectManager] Project saved successfully" << std::endl;
    return true;
}

void ProjectManager::clearProjectSettings() {
    setDmxMappingsJson({});
    setOscInboundMappingsJson({});
    setOscOutboundMappingsJson({});
    setAudioMasterGain(1.0f);
    setAudioMasterMute(false);
    setEditorLayoutJson({});
}

void ProjectManager::closeProject() {
    clearProjectSettings();
    m_loadedMediaFiles.clear();
    m_loadedObjectFiles.clear();
    { std::unique_lock lk(m_stateMutex); m_projectPath.clear(); }
    m_nonHapImportPolicy = NonHapImportPolicy::Ask;
    m_autosaveAccumulator = 0.0;
}

bool ProjectManager::load(const std::filesystem::path& filepath,
                          const std::function<void()>& replacing) {
    if (!m_timeline || !m_registry || !m_renderer) {
        std::cerr << "[ProjectManager] Cannot load: dependencies not initialized" << std::endl;
        return false;
    }

    std::cout << "[ProjectManager] Loading project from " << entity::pathToUtf8(filepath) << "..." << std::endl;

    m_lastLoadError.clear();
    m_lastLoadLeftPartialState = false;

    // Phase 1 — validate before touching anything. A full dry-run parse into
    // scratch state catches a missing file, bad JSON, a non-Entity file, a
    // newer schema version, and malformed values that would throw halfway
    // through the real load. On failure the open project (timeline, media
    // and object libraries, decoders, path) is exactly as it was.
    std::cout << "[ProjectManager] Validating " << entity::pathToUtf8(filepath)
              << " (dry run)..." << std::endl;
    if (!ProjectSerializer::validate(filepath, m_effectKindRegistry)) {
        m_lastLoadError = ProjectSerializer::getLastError();
        std::cerr << "[ProjectManager] Load rejected, open project left unchanged: "
                  << m_lastLoadError << std::endl;
        return false;
    }

    // Phase 2 — destructive load.
    if (replacing) replacing();
    // #34 — m_projectPath must be set BEFORE the serializer fires the
    // per-clip media-load callback. The callback resolves clip.filepath
    // through decoderPathFor → resolveMediaPath, which joins Managed
    // (project-relative) paths against m_projectPath.parent_path(). With
    // m_projectPath empty during the callback, every Managed clip would
    // get a relative path back, fail the existence check, and never get
    // a ClipDecodeState — symptom: black screen on reload. If the load
    // fails past this point the path is cleared (see below), never left
    // pointing at either file.
    { std::unique_lock lk(m_stateMutex); m_projectPath = filepath; }

    // Clear existing clip decode state (destructors release decoders + frames).
    m_registry->clear<ClipDecodeState>();
    m_loadedMediaFiles.clear();
    m_loadedObjectFiles.clear();

    // Per-clip callback: detect media type, open a decoder, attach the
    // ECS components a fully-loaded clip needs (VideoTexture, FrameBuffer,
    // ClipDecodeState).
    // A throw from here (filesystem error on an odd path, decoder open) is
    // contained to the one clip: it stays unloaded like a missing file,
    // instead of failing the whole load after the open project was cleared.
    ProjectSerializer::MediaLoadCallback loadCallback =
        [this](entt::entity clipEntity, const std::string& mediaPath) {
      try {
        // clip.filepath is the canonical original path; if the library
        // has a transcoded HAP file for it, open that instead. Falls
        // through to the original when no transcode exists (yet).
        const std::string openPath = decoderPathFor(mediaPath);

        if (!std::filesystem::exists(entity::utf8ToPath(openPath))) {
            std::cerr << "[ProjectManager] Media file not found: " << openPath << std::endl;
            return;
        }

        MediaType mediaType = detectMediaType(openPath);
        if (mediaType == MediaType::Unknown) {
            std::cerr << "[ProjectManager] Unsupported media type: " << openPath << std::endl;
            return;
        }

        auto decoder = createDecoder(mediaType);
        if (!decoder) {
            std::cerr << "[ProjectManager] Failed to create decoder for: " << openPath << std::endl;
            return;
        }

        Result result = decoder->open(openPath);
        if (result != Result::Success) {
            std::cerr << "[ProjectManager] Failed to open media: " << openPath << std::endl;
            return;
        }

        // Attach VideoTexture if not already present
        if (!m_registry->all_of<VideoTexture>(clipEntity)) {
            auto& videoTex = m_registry->emplace<VideoTexture>(clipEntity);
            videoTex.descriptorSlot = m_renderer->allocateVideoTextureSlot();
            videoTex.width = decoder->getWidth();
            videoTex.height = decoder->getHeight();

            // 2026-05-23 — proactively create the GPU texture + upload buffer
            // for this slot now (on the editor thread, with the GPU idle for
            // this slot) so the first show-thread uploadVideoFrameToSlot
            // doesn't pay two ~33MB CreateCommittedResource calls on the hot
            // path. That lazy allocation was the cause of the section-break
            // stutter (a queued-at-break clip whose first-frame upload
            // landed on the show thread blocked ~30-100ms at the break).
            // Default to RGBA8_UNORM — ensureTexture handles format-change
            // recreation if the decoder later produces something different.
            if (videoTex.descriptorSlot != UINT32_MAX) {
                // #90: stamp the slot's reuse generation so the bake threads it
                // through the snapshot (same as the ResourcesProvisioned path).
                videoTex.generation =
                    m_renderer->videoTextureSlotGeneration(videoTex.descriptorSlot);
                m_renderer->prepareVideoTextureSlot(
                    videoTex.descriptorSlot,
                    videoTex.width,
                    videoTex.height,
                    TextureFormat::RGBA8_UNORM);
            }
        }

        // Marker tag for DecodeSystem (decoded frames live in the engine cache).
        if (!m_registry->all_of<FrameBuffer>(clipEntity)) {
            m_registry->emplace<FrameBuffer>(clipEntity);
        }

        // Keep the decoder: it says which file this clip opened.
        auto& state = m_registry->emplace_or_replace<ClipDecodeState>(clipEntity);
        state.decoder = std::move(decoder);

        auto& clip = m_registry->get<Clip>(clipEntity);
        // Mark the clip as loaded so DecodeSystem actually picks it up.
        // ProjectSerializer sets loaded=false during deserialization; without
        // flipping it back here the decode worker skips the clip and the
        // compose target stays empty (user-visible as cyan bleed-through on
        // the stage preview after a project reload).
        clip.loaded = true;

        // Attach AudioSource so AudioSystem creates an audio decode worker
        // for this clip. This is the project-load equivalent of the
        // drag-drop / provision sites — without it, a clip loaded from a
        // project never plays audio. ProjectSerializer only emplaces
        // AudioSource when the saved JSON carried an "audio" block, so
        // pre-v23 projects (or clips saved before they had an AudioSource)
        // would otherwise be permanently silent. get_or_emplace preserves
        // any gain/mute/solo the serializer already restored. The decode
        // worker's AudioDecoder is the source of truth for whether the
        // media actually has an audio stream; a clip whose media has none
        // simply gets a worker that fails to open and stays silent.
        m_registry->get_or_emplace<AudioSource>(clipEntity);

        // Original path is the identity — library already has it from the
        // serializer loading mediaLibrary above, but this is idempotent.
        // "tone.mov" that stands for the latest of tone_v1, tone_v2... is no file
        // of its own: as an entry it would hide the versions from the clip.
        if (!versionTagOf(mediaPath).empty() || !findLatestInGroup(mediaPath)) {
            addMediaFile(mediaPath);
        }

        std::cout << "[ProjectManager] Loaded media: " << openPath << std::endl;
      } catch (const std::exception& e) {
        std::cerr << "[ProjectManager] Skipping media " << mediaPath
                  << " after error: " << e.what() << std::endl;
      }
    };

    if (!ProjectSerializer::load(*m_timeline, filepath, loadCallback, this)) {
        // Validation passed but the live load still failed (e.g. the file
        // changed on disk in between). The registry now holds a mix of the
        // old and new project, so it must not be saved over either file:
        // leave the project untitled. Engine::loadProject closes it.
        m_lastLoadError = ProjectSerializer::getLastError();
        m_lastLoadLeftPartialState = true;
        std::cerr << "[ProjectManager] Load failed after clearing the open project: "
                  << m_lastLoadError << std::endl;
        { std::unique_lock lk(m_stateMutex); m_projectPath.clear(); }
        return false;
    }

    std::cout << "[ProjectManager] Project loaded successfully" << std::endl;
    return true;
}

ProjectManager::AutosaveResult ProjectManager::tickAutosave(double deltaTime) {
    if (!m_timeline) return AutosaveResult::NotDue;
    m_autosaveAccumulator += deltaTime;
    if (m_autosaveAccumulator < m_autosaveInterval) return AutosaveResult::NotDue;
    m_autosaveAccumulator = 0.0;

    std::filesystem::path autosavePath =
        m_projectPath.empty() ? std::filesystem::path("autosave.entity")
                              : m_projectPath;
    // The suffix must end in ".entity": ProjectSerializer::save appends
    // FILE_EXTENSION to any path whose extension differs, so a bare
    // ".autosave" suffix would make the serializer write
    // "<name>.autosave.entity" while we track (and rotate) "<name>.autosave"
    // — a file that never exists.
    autosavePath += ".autosave.entity";

    // Keep one prior generation (.autosave.entity.1): the serializer's
    // atomic rename already protects against a crash mid-write, but if an
    // autosave captures bad state, the previous good capture must still
    // exist.
    {
        std::error_code ec;
        if (std::filesystem::exists(autosavePath, ec)) {
            std::filesystem::path prevGen = autosavePath;
            prevGen += ".1";
            std::filesystem::rename(autosavePath, prevGen, ec);  // replaces prevGen
        }
    }

    // Write directly via the serializer — autosave is a side channel, don't
    // touch m_projectPath. Operator still expects "Save" to write the real file.
    if (ProjectSerializer::save(*m_timeline, autosavePath, this)) {
        std::cout << "[Autosave] " << entity::pathToUtf8(autosavePath) << std::endl;
        return AutosaveResult::Saved;
    }
    m_lastSaveError = ProjectSerializer::getLastError();
    if (m_lastSaveError.empty()) m_lastSaveError = "unknown error";
    std::cerr << "[Autosave] Failed: " << m_lastSaveError << std::endl;
    return AutosaveResult::Failed;
}

ProjectManager::MediaLibraryEntry&
ProjectManager::addMediaFile(const std::string& originalPath, PathKind kind) {
    if (auto* existing = findEntry(originalPath)) return *existing;
    MediaLibraryEntry entry;
    entry.originalPath = originalPath;
    entry.pathKind = kind;
    m_loadedMediaFiles.push_back(std::move(entry));
    return m_loadedMediaFiles.back();
}

void ProjectManager::setTranscodedPath(const std::string& originalPath,
                                       const std::string& transcodedPath,
                                       const std::string& variant) {
    auto& entry = addMediaFile(originalPath);  // create-or-get
    entry.transcodedPath = transcodedPath;
    entry.variant = variant;
}

const ProjectManager::MediaLibraryEntry*
ProjectManager::findEntry(const std::string& originalPath) const {
    auto it = std::find_if(m_loadedMediaFiles.begin(), m_loadedMediaFiles.end(),
        [&](const MediaLibraryEntry& e) { return e.originalPath == originalPath; });
    return (it != m_loadedMediaFiles.end()) ? &(*it) : nullptr;
}

ProjectManager::MediaLibraryEntry*
ProjectManager::findEntry(const std::string& originalPath) {
    auto it = std::find_if(m_loadedMediaFiles.begin(), m_loadedMediaFiles.end(),
        [&](const MediaLibraryEntry& e) { return e.originalPath == originalPath; });
    return (it != m_loadedMediaFiles.end()) ? &(*it) : nullptr;
}

const ProjectManager::MediaLibraryEntry*
ProjectManager::findLatestInGroup(const std::string& storedPath) const {
    if (storedPath.empty()) return nullptr;

    const std::string targetGroup = groupKeyOf(storedPath);
    // Determine the pathKind we're scoping to: prefer the kind of an
    // exact-match entry if one exists; else fall back to any entry in
    // the group (which all share kind by construction — Linked and
    // Managed paths would have different group keys).
    PathKind scopeKind = PathKind::Linked;
    bool kindKnown = false;
    if (auto* exact = findEntry(storedPath); exact) {
        scopeKind = exact->pathKind;
        kindKnown = true;
    }

    const MediaLibraryEntry* best = nullptr;
    std::string bestTag;
    for (const auto& e : m_loadedMediaFiles) {
        if (groupKeyOf(e.originalPath) != targetGroup) continue;
        if (kindKnown && e.pathKind != scopeKind) continue;
        // Skip entries whose file isn't on disk — pin to a present file
        // when one exists; only fall back to missing if the entire group
        // is missing.
        if (e.missingOnDisk) continue;

        // Re-derive tag (cheap; group is small).
        const std::string stem = entity::pathToUtf8(entity::utf8ToPath(e.originalPath).stem());
        const std::string tag  = parseVersion(stem).tag;
        if (best == nullptr || compareVersionTags(bestTag, tag) < 0) {
            best    = &e;
            bestTag = tag;
        }
    }

    if (best) return best;

    // If everything is missing, fall back to highest-tag regardless of
    // missingOnDisk so the decoder still gets *some* path to surface as
    // "missing" downstream rather than nullptr.
    for (const auto& e : m_loadedMediaFiles) {
        if (groupKeyOf(e.originalPath) != targetGroup) continue;
        if (kindKnown && e.pathKind != scopeKind) continue;
        const std::string stem = entity::pathToUtf8(entity::utf8ToPath(e.originalPath).stem());
        const std::string tag  = parseVersion(stem).tag;
        if (best == nullptr || compareVersionTags(bestTag, tag) < 0) {
            best    = &e;
            bestTag = tag;
        }
    }
    return best;
}

std::vector<const ProjectManager::MediaLibraryEntry*>
ProjectManager::versionsOf(const std::string& storedPath) const {
    std::vector<const MediaLibraryEntry*> out;
    const std::string group = groupKeyOf(storedPath);
    for (const auto& e : m_loadedMediaFiles) {
        if (!e.missingOnDisk && groupKeyOf(e.originalPath) == group) out.push_back(&e);
    }
    std::stable_sort(out.begin(), out.end(), [](const auto* a, const auto* b) {
        return compareVersionTags(versionTagOf(a->originalPath), versionTagOf(b->originalPath)) > 0;
    });
    return out;
}

void ProjectManager::dropEntriesOfLogicalPaths() {
    std::set<std::string> managed;
    for (const auto& e : m_loadedMediaFiles) {
        if (e.pathKind == PathKind::Managed) managed.insert(groupKeyOf(e.originalPath));
    }
    // Linked media has absolute paths, so it never shares a folder with these.
    std::erase_if(m_loadedMediaFiles, [&](const MediaLibraryEntry& e) {
        return e.pathKind == PathKind::Linked && versionTagOf(e.originalPath).empty() &&
               managed.contains(groupKeyOf(e.originalPath));
    });
}

void ProjectManager::markMissingMedia() {
    for (auto& e : m_loadedMediaFiles) {
        if (e.pathKind != PathKind::Managed) continue;
        const auto path = entity::utf8ToPath(resolveMediaPath(e.originalPath));
        std::error_code ec;
        e.missingOnDisk = !m_projectPath.empty() && !std::filesystem::exists(path, ec);
        if (e.missingOnDisk) std::cout << "[ProjectManager] missing " << e.originalPath << std::endl;
    }
}

void ProjectManager::removeMediaFile(const std::string& originalPath) {
    m_loadedMediaFiles.erase(
        std::remove_if(m_loadedMediaFiles.begin(), m_loadedMediaFiles.end(),
            [&](const MediaLibraryEntry& e) { return e.originalPath == originalPath; }),
        m_loadedMediaFiles.end());
}

std::string ProjectManager::resolveMediaPath(const std::string& storedPath) const {
    if (storedPath.empty()) return storedPath;

    const auto* entry = findEntry(storedPath);
    if (!entry) {
        // Not in the library — return as-is. Callers that hit this path
        // are typically pre-registration (importMedia copying a fresh
        // file in) and already have an absolute path.
        return storedPath;
    }
    if (entry->pathKind == PathKind::Linked) {
        return storedPath;
    }
    // Managed: resolve against project root. If no project is loaded yet
    // (m_projectPath empty), there's no root to resolve against — fall
    // back to the relative string. Caller must treat that as "can't
    // open until a project is loaded."
    if (m_projectPath.empty()) return storedPath;
    return entity::pathToUtf8(m_projectPath.parent_path() / entity::utf8ToPath(storedPath));
}

namespace {

// `.archive/<name>` always holds the latest original of `content/<name>`.
// Earlier ones become `<name> (1)`, `<name> (2)` and so on.
std::filesystem::path olderArchiveName(const std::filesystem::path& root, const std::filesystem::path& canonicalRel) {
    const std::filesystem::path dir = canonicalRel.parent_path() / ProjectManager::kArchiveDir;
    std::error_code ec;
    for (int i = 1;; ++i) {
        std::filesystem::path name = canonicalRel.stem();
        name += " (" + std::to_string(i) + ")";
        name += canonicalRel.extension();
        if (!std::filesystem::exists(root / dir / name, ec)) return dir / name;
    }
}

}  // namespace

bool ProjectManager::shelveArchive(const std::string& canonicalPath) {
    namespace fs = std::filesystem;
    const fs::path root = m_projectPath.parent_path();
    const fs::path rel  = entity::utf8ToPath(canonicalPath);
    const fs::path current = root / rel.parent_path() / kArchiveDir / rel.filename();
    std::error_code ec;
    if (fs::exists(current, ec)) {
        fs::rename(current, root / olderArchiveName(root, rel), ec);
        if (ec) return false;
    }
    if (auto* entry = findEntry(canonicalPath)) {
        entry->archivedOriginal.clear();
        entry->originalCodec.clear();
    }
    return true;
}

bool ProjectManager::restoreOriginal(const std::string& canonicalPath) {
    namespace fs = std::filesystem;

    if (m_projectPath.empty()) {
        std::cerr << "[ProjectManager] restoreOriginal: no project loaded." << std::endl;
        return false;
    }
    auto* entry = findEntry(canonicalPath);
    if (!entry) {
        std::cerr << "[ProjectManager] restoreOriginal: entry not found: "
                  << canonicalPath << std::endl;
        return false;
    }
    if (entry->pathKind != PathKind::Managed) {
        std::cerr << "[ProjectManager] restoreOriginal: entry is not Managed: "
                  << canonicalPath << std::endl;
        return false;
    }
    if (entry->archivedOriginal.empty()) {
        std::cerr << "[ProjectManager] restoreOriginal: no archive recorded for "
                  << canonicalPath << std::endl;
        return false;
    }

    // Both come from the project file, and files get moved and deleted below.
    if (!entity::staysInside(entity::utf8ToPath(entry->archivedOriginal)) ||
        !entity::staysInside(entity::utf8ToPath(canonicalPath))) {
        std::cerr << "[ProjectManager] restoreOriginal: outside the project: " << canonicalPath
                  << std::endl;
        return false;
    }
    const fs::path projectRoot = m_projectPath.parent_path();
    const fs::path archiveAbs  = projectRoot / entity::utf8ToPath(entry->archivedOriginal);
    const fs::path canonicalAbs = projectRoot / entity::utf8ToPath(canonicalPath);

    std::error_code ec;
    if (!fs::exists(archiveAbs, ec)) {
        std::cerr << "[ProjectManager] restoreOriginal: archive file missing on disk: "
                  << entity::pathToUtf8(archiveAbs) << std::endl;
        return false;
    }

    // Move the HAP aside, put the original in its place, then delete the HAP.
    // Any step that fails (a file still open, usually) leaves both files.
    // Anything else at that path was put there since the transcode, and is kept.
    const bool disposable = isHapMediaType(detectMediaType(entity::pathToUtf8(canonicalAbs)));
    fs::path asideAbs = canonicalAbs;
    asideAbs += ".tmp";
    const bool hadHap = fs::exists(canonicalAbs, ec);
    if (hadHap) {
        fs::rename(canonicalAbs, asideAbs, ec);
        if (ec) {
            std::cerr << "[ProjectManager] restoreOriginal: failed to move "
                      << entity::pathToUtf8(canonicalAbs) << ": " << ec.message() << std::endl;
            return false;
        }
    }
    fs::rename(archiveAbs, canonicalAbs, ec);
    if (ec) {
        std::cerr << "[ProjectManager] restoreOriginal: failed to move archive "
                  << entity::pathToUtf8(archiveAbs) << " -> " << entity::pathToUtf8(canonicalAbs)
                  << ": " << ec.message() << std::endl;
        if (hadHap) fs::rename(asideAbs, canonicalAbs, ec);
        return false;
    }
    if (hadHap && disposable) {
        fs::remove(asideAbs, ec);
    } else if (hadHap) {
        const fs::path rel = entity::utf8ToPath(canonicalPath);
        fs::create_directories(projectRoot / rel.parent_path() / kArchiveDir, ec);
        fs::rename(asideAbs, projectRoot / olderArchiveName(projectRoot, rel), ec);
    }

    // Reset the entry. transcodedPath / variant are Linked-side fields but
    // clearing them is harmless if we ever come through this path twice.
    entry->archivedOriginal.clear();
    entry->originalCodec.clear();
    entry->transcodedPath.clear();
    entry->variant.clear();

    std::cout << "[ProjectManager] Restored original at " << canonicalPath
              << " from archive" << std::endl;
    return true;
}

bool ProjectManager::installTranscode(const std::string& canonicalPath,
                                      const std::filesystem::path& transcoded) {
    namespace fs = std::filesystem;
    auto* entry = findEntry(canonicalPath);
    if (!entry || entry->pathKind != PathKind::Managed || m_projectPath.empty()) return false;

    const fs::path root         = m_projectPath.parent_path();
    const fs::path canonicalRel = entity::utf8ToPath(canonicalPath);
    const fs::path canonicalAbs = root / canonicalRel;
    const fs::path archiveDir   = canonicalRel.parent_path() / kArchiveDir;
    const std::string codec = MediaTypeToString(detectMediaType(entity::pathToUtf8(canonicalAbs)));

    std::error_code ec;
    fs::create_directories(root / archiveDir, ec);
    const fs::path archiveRel = archiveDir / canonicalRel.filename();
    if (!shelveArchive(canonicalPath)) return false;

    fs::rename(canonicalAbs, root / archiveRel, ec);
    if (ec) {
        std::cerr << "[ProjectManager] installTranscode: could not archive " << canonicalPath
                  << ": " << ec.message() << std::endl;
        return false;
    }
    fs::rename(transcoded, canonicalAbs, ec);
    if (ec) {
        std::cerr << "[ProjectManager] installTranscode: could not move the transcode to "
                  << canonicalPath << ": " << ec.message() << std::endl;
        fs::rename(root / archiveRel, canonicalAbs, ec);
        return false;
    }
    entry->archivedOriginal = entity::pathToUtf8Generic(archiveRel);
    entry->originalCodec    = codec;
    return true;
}

void ProjectManager::reconcileArchives() {
    namespace fs = std::filesystem;
    if (m_projectPath.empty()) return;
    const fs::path root = m_projectPath.parent_path();
    std::error_code ec;
    for (auto& entry : m_loadedMediaFiles) {
        if (entry.pathKind != PathKind::Managed) continue;
        const fs::path canonicalRel = entity::utf8ToPath(entry.originalPath);
        if (!fs::exists(root / canonicalRel, ec)) continue;

        if (!entry.archivedOriginal.empty()) {
            if (!fs::exists(root / entity::utf8ToPath(entry.archivedOriginal), ec)) {
                entry.archivedOriginal.clear();
                entry.originalCodec.clear();
            }
            continue;
        }
        const fs::path archiveRel =
            canonicalRel.parent_path() / kArchiveDir / canonicalRel.filename();
        if (!fs::exists(root / archiveRel, ec)) continue;
        if (!isHapMediaType(detectMediaType(entity::pathToUtf8(root / canonicalRel)))) continue;
        entry.archivedOriginal = entity::pathToUtf8Generic(archiveRel);
        entry.originalCodec =
            MediaTypeToString(detectMediaType(entity::pathToUtf8(root / archiveRel)));
    }
}

int ProjectManager::rebuildStructure() {
    namespace fs = std::filesystem;
    if (m_projectPath.empty()) {
        std::cerr << "[ProjectManager] rebuildStructure: no project loaded." << std::endl;
        return 0;
    }
    const fs::path root = m_projectPath.parent_path();

    // Same set createNew() builds. Order-independent — each call just
    // creates its own missing parents via create_directories. The
    // legacy content/unsorted/ subdir is no longer auto-created (#32);
    // imports default to content/ root.
    const std::vector<fs::path> targets = {
        root / kContentDir,
        root / kPresetsDir,
        root / kObjectsDir,
        root / kExportsDir,
        root / kSnapshotsDir,
        root / kCacheDir / kThumbnailsDir,
    };

    int created = 0;
    for (const auto& p : targets) {
        std::error_code ec;
        if (fs::exists(p, ec)) continue;
        fs::create_directories(p, ec);
        if (ec) {
            std::cerr << "[ProjectManager] rebuildStructure: failed to create "
                      << entity::pathToUtf8(p) << ": " << ec.message() << std::endl;
            continue;
        }
        ++created;
    }

    std::cout << "[ProjectManager] rebuildStructure: created "
              << created << " directories under " << entity::pathToUtf8(root) << std::endl;
    return created;
}

ProjectManager::FindMediaResult
ProjectManager::findMissingManagedMedia(const std::filesystem::path& searchDir) {
    namespace fs = std::filesystem;
    FindMediaResult result;

    if (m_projectPath.empty()) {
        std::cerr << "[ProjectManager] findMissingMedia: no project loaded." << std::endl;
        return result;
    }
    std::error_code ec;
    if (!fs::exists(searchDir, ec) || !fs::is_directory(searchDir, ec)) {
        std::cerr << "[ProjectManager] findMissingMedia: search dir not found: "
                  << entity::pathToUtf8(searchDir) << std::endl;
        return result;
    }

    const fs::path projectRoot = m_projectPath.parent_path();

    // 1. Identify Managed entries whose canonical paths are missing.
    struct Missing {
        std::string canonical;   // project-relative path
        std::string filename;    // basename for lookup
    };
    std::vector<Missing> missing;
    for (const auto& e : m_loadedMediaFiles) {
        if (e.pathKind != PathKind::Managed) continue;
        const fs::path canonicalAbs = projectRoot / entity::utf8ToPath(e.originalPath);
        if (fs::exists(canonicalAbs, ec)) continue;
        Missing m;
        m.canonical = e.originalPath;
        m.filename  = entity::pathToUtf8(entity::utf8ToPath(e.originalPath).filename());
        missing.push_back(std::move(m));
    }
    result.missingBefore = static_cast<int>(missing.size());
    if (missing.empty()) {
        std::cout << "[ProjectManager] findMissingMedia: nothing missing."
                  << std::endl;
        return result;
    }

    // 2. Build a filename → first-found-path index over `searchDir`.
    //    We accept any extension that appears in the missing set so the
    //    walk doesn't bother indexing unrelated files. Filenames with the
    //    same basename are deduped by first-encounter (stable across
    //    invocations isn't guaranteed, but matches typical "I have a
    //    backup folder" recovery flows).
    std::unordered_set<std::string> wantedFilenames;
    for (const auto& m : missing) wantedFilenames.insert(m.filename);

    std::unordered_map<std::string, fs::path> found;
    fs::recursive_directory_iterator it(searchDir,
                                         fs::directory_options::skip_permission_denied,
                                         ec);
    if (ec) {
        std::cerr << "[ProjectManager] findMissingMedia: failed to iterate "
                  << entity::pathToUtf8(searchDir) << ": " << ec.message() << std::endl;
        return result;
    }
    for (; it != fs::recursive_directory_iterator{}; it.increment(ec)) {
        if (ec) { ec.clear(); continue; }
        if (!it->is_regular_file(ec)) continue;
        const std::string fname = entity::pathToUtf8(it->path().filename());
        if (wantedFilenames.find(fname) == wantedFilenames.end()) continue;
        // First-encounter wins.
        found.emplace(fname, it->path());
    }

    // 3. Copy each match into its canonical location.
    for (const auto& m : missing) {
        auto hit = found.find(m.filename);
        if (hit == found.end() || !entity::staysInside(entity::utf8ToPath(m.canonical))) {
            ++result.stillMissing;
            continue;
        }
        ++result.matched;

        const fs::path target = projectRoot / entity::utf8ToPath(m.canonical);
        if (target.has_parent_path()) {
            fs::create_directories(target.parent_path(), ec);
            if (ec) {
                std::cerr << "[ProjectManager] findMissingMedia: failed to create "
                          << entity::pathToUtf8(target.parent_path()) << ": " << ec.message()
                          << std::endl;
                ++result.stillMissing;
                continue;
            }
        }
        fs::copy_file(hit->second, target,
                      fs::copy_options::overwrite_existing, ec);
        if (ec) {
            std::cerr << "[ProjectManager] findMissingMedia: copy failed "
                      << entity::pathToUtf8(hit->second) << " -> " << entity::pathToUtf8(target)
                      << ": " << ec.message() << std::endl;
            fs::remove(target, ec);  // a partial copy would pass for the real file
            ++result.stillMissing;
            continue;
        }
        result.restored.push_back(m.canonical);
        std::cout << "[ProjectManager] findMissingMedia: restored "
                  << m.canonical << " from "
                  << entity::pathToUtf8(hit->second) << std::endl;
        ++result.copied;
    }

    std::cout << "[ProjectManager] findMissingMedia: "
              << "missing=" << result.missingBefore
              << " matched=" << result.matched
              << " copied="  << result.copied
              << " stillMissing=" << result.stillMissing
              << std::endl;
    return result;
}

ProjectManager::CollectResult
ProjectManager::collectLinkedIntoProject(const std::string& subfolder) {
    namespace fs = std::filesystem;

    CollectResult result;
    if (m_projectPath.empty()) {
        std::cerr << "[ProjectManager] collect: no project loaded." << std::endl;
        return result;
    }

    const fs::path projectRoot = m_projectPath.parent_path();
    const std::string sub = subfolder.empty()
                                ? std::string(kUnsortedDir)
                                : subfolder;
    const fs::path targetDirAbs = entity::folderInside(projectRoot / kContentDir, sub);
    const fs::path archiveDirAbs = targetDirAbs / kArchiveDir;

    std::error_code ec;
    fs::create_directories(targetDirAbs, ec);
    if (ec) {
        std::cerr << "[ProjectManager] collect: failed to create target dir "
                  << entity::pathToUtf8(targetDirAbs) << ": " << ec.message() << std::endl;
        return result;
    }

    // Snapshot the canonical paths to process — the loop below mutates
    // entries (remove + re-add) which would invalidate iterators.
    struct Pending {
        std::string oldOriginalPath;
        std::string transcodedPath;
        std::string variant;
        std::string inputColorSpaceOverride;
        MediaType   detectedMediaType{MediaType::Unknown};
    };
    std::vector<Pending> pending;
    for (const auto& e : m_loadedMediaFiles) {
        if (e.pathKind != PathKind::Linked) {
            ++result.alreadyManaged;
            continue;
        }
        Pending p;
        p.oldOriginalPath         = e.originalPath;
        p.transcodedPath          = e.transcodedPath;
        p.variant                 = e.variant;
        p.inputColorSpaceOverride = e.inputColorSpaceOverride;
        p.detectedMediaType       = detectMediaType(e.originalPath);
        pending.push_back(std::move(p));
    }

    for (const auto& p : pending) {
        const fs::path src(p.oldOriginalPath);
        if (!fs::exists(src, ec)) {
            std::cerr << "[ProjectManager] collect: source missing, "
                         "leaving Linked: " << p.oldOriginalPath << std::endl;
            ++result.missing;
            continue;
        }

        // Choose target filename, collision-suffixed.
        fs::path target = targetDirAbs / src.filename();
        if (fs::exists(target, ec)) {
            const std::string stem = entity::pathToUtf8(src.stem());
            const std::string ext  = entity::pathToUtf8(src.extension());
            for (int i = 1; i < 1000; ++i) {
                fs::path candidate = targetDirAbs /
                    (stem + " (" + std::to_string(i) + ")" + ext);
                if (!fs::exists(candidate, ec)) {
                    target = candidate;
                    break;
                }
            }
        }

        const bool hasTranscode = !p.transcodedPath.empty()
                                  && fs::exists(entity::utf8ToPath(p.transcodedPath), ec);

        std::string newArchivedOriginalRel;
        std::string newOriginalCodec;

        if (hasTranscode) {
            fs::create_directories(archiveDirAbs, ec);
            if (ec) {
                std::cerr << "[ProjectManager] collect: failed to create archive dir "
                          << entity::pathToUtf8(archiveDirAbs) << ": " << ec.message() << std::endl;
                continue;
            }
            const fs::path archiveTarget = archiveDirAbs / target.filename();
            fs::copy_file(src, archiveTarget,
                          fs::copy_options::overwrite_existing, ec);
            if (ec) {
                std::cerr << "[ProjectManager] collect: failed to archive "
                          << entity::pathToUtf8(src) << " -> " << entity::pathToUtf8(archiveTarget)
                          << ": " << ec.message() << std::endl;
                continue;
            }
            // Move cache-dir transcode → canonical path. rename() is atomic
            // when same volume; cross-volume falls back to copy + remove.
            const fs::path transSrc(p.transcodedPath);
            std::error_code renameEc;
            fs::rename(transSrc, target, renameEc);
            if (renameEc) {
                fs::copy_file(transSrc, target,
                              fs::copy_options::overwrite_existing, ec);
                if (ec) {
                    std::cerr << "[ProjectManager] collect: failed to relocate transcode "
                              << entity::pathToUtf8(transSrc) << " -> " << entity::pathToUtf8(target)
                              << ": " << ec.message() << std::endl;
                    continue;
                }
                fs::remove(transSrc, ec);  // best-effort cleanup
            }
            fs::path archiveRel = fs::relative(archiveTarget, projectRoot, ec);
            newArchivedOriginalRel =
                ec ? entity::pathToUtf8Generic(archiveTarget) : entity::pathToUtf8Generic(archiveRel);
            newOriginalCodec = MediaTypeToString(p.detectedMediaType);
        } else {
            fs::copy_file(src, target,
                          fs::copy_options::overwrite_existing, ec);
            if (ec) {
                std::cerr << "[ProjectManager] collect: failed to copy "
                          << entity::pathToUtf8(src) << " -> " << entity::pathToUtf8(target)
                          << ": " << ec.message() << std::endl;
                continue;
            }
        }

        const fs::path canonicalRelPath = fs::relative(target, projectRoot, ec);
        const std::string canonical =
            ec ? entity::pathToUtf8Generic(target) : entity::pathToUtf8Generic(canonicalRelPath);

        // Rebuild the entry as Managed. removeMediaFile + addMediaFile
        // is the cleanest way given the library is keyed by originalPath.
        removeMediaFile(p.oldOriginalPath);
        auto& fresh = addMediaFile(canonical, PathKind::Managed);
        fresh.transcodedPath          = "";
        fresh.variant                 = "";
        fresh.archivedOriginal        = newArchivedOriginalRel;
        fresh.originalCodec           = newOriginalCodec;
        fresh.inputColorSpaceOverride = p.inputColorSpaceOverride;

        result.rewrites.emplace_back(p.oldOriginalPath, canonical);
        ++result.collected;
    }

    if (result.collected > 0) {
        std::cout << "[ProjectManager] Collect: " << result.collected
                  << " entries moved into content/" << sub << "/";
        if (result.missing > 0) {
            std::cout << " (" << result.missing << " missing, left as Linked)";
        }
        std::cout << std::endl;
    }
    return result;
}

// --- Object library (3D models) --------------------------------------------

ProjectManager::ObjectLibraryEntry&
ProjectManager::addObjectFile(const std::string& originalPath, PathKind kind) {
    if (auto* existing = findObjectEntry(originalPath)) return *existing;
    ObjectLibraryEntry entry;
    entry.originalPath = originalPath;
    entry.pathKind = kind;
    m_loadedObjectFiles.push_back(std::move(entry));
    return m_loadedObjectFiles.back();
}

const ProjectManager::ObjectLibraryEntry*
ProjectManager::findObjectEntry(const std::string& originalPath) const {
    auto it = std::find_if(m_loadedObjectFiles.begin(), m_loadedObjectFiles.end(),
        [&](const ObjectLibraryEntry& e) { return e.originalPath == originalPath; });
    return (it != m_loadedObjectFiles.end()) ? &(*it) : nullptr;
}

ProjectManager::ObjectLibraryEntry*
ProjectManager::findObjectEntry(const std::string& originalPath) {
    auto it = std::find_if(m_loadedObjectFiles.begin(), m_loadedObjectFiles.end(),
        [&](const ObjectLibraryEntry& e) { return e.originalPath == originalPath; });
    return (it != m_loadedObjectFiles.end()) ? &(*it) : nullptr;
}

const ProjectManager::ObjectLibraryEntry*
ProjectManager::findLatestObjectInGroup(const std::string& storedPath) const {
    if (storedPath.empty()) return nullptr;

    const std::string targetGroup = groupKeyOf(storedPath);
    PathKind scopeKind = PathKind::Linked;
    bool kindKnown = false;
    if (auto* exact = findObjectEntry(storedPath); exact) {
        scopeKind = exact->pathKind;
        kindKnown = true;
    }

    const ObjectLibraryEntry* best = nullptr;
    std::string bestTag;
    for (const auto& e : m_loadedObjectFiles) {
        if (groupKeyOf(e.originalPath) != targetGroup) continue;
        if (kindKnown && e.pathKind != scopeKind) continue;
        if (e.missingOnDisk) continue;
        const std::string stem = entity::pathToUtf8(entity::utf8ToPath(e.originalPath).stem());
        const std::string tag  = parseVersion(stem).tag;
        if (best == nullptr || compareVersionTags(bestTag, tag) < 0) {
            best    = &e;
            bestTag = tag;
        }
    }

    if (best) return best;

    // Fall back to highest-tag regardless of missingOnDisk so callers
    // get *some* path to surface as "missing" downstream.
    for (const auto& e : m_loadedObjectFiles) {
        if (groupKeyOf(e.originalPath) != targetGroup) continue;
        if (kindKnown && e.pathKind != scopeKind) continue;
        const std::string stem = entity::pathToUtf8(entity::utf8ToPath(e.originalPath).stem());
        const std::string tag  = parseVersion(stem).tag;
        if (best == nullptr || compareVersionTags(bestTag, tag) < 0) {
            best    = &e;
            bestTag = tag;
        }
    }
    return best;
}

void ProjectManager::removeObjectFile(const std::string& originalPath) {
    m_loadedObjectFiles.erase(
        std::remove_if(m_loadedObjectFiles.begin(), m_loadedObjectFiles.end(),
            [&](const ObjectLibraryEntry& e) { return e.originalPath == originalPath; }),
        m_loadedObjectFiles.end());
}

std::string ProjectManager::resolveObjectPath(const std::string& storedPath) const {
    if (storedPath.empty()) return storedPath;

    const auto* entry = findObjectEntry(storedPath);
    if (!entry) return storedPath;
    if (entry->pathKind == PathKind::Linked) return storedPath;
    if (m_projectPath.empty()) return storedPath;
    return entity::pathToUtf8(m_projectPath.parent_path() / entity::utf8ToPath(storedPath));
}

std::string ProjectManager::meshPathFor(const std::string& originalPath) const {
    if (originalPath.empty()) return originalPath;

    const std::string stem = entity::pathToUtf8(entity::utf8ToPath(originalPath).stem());
    const ParsedVersion pv = parseVersion(stem);

    if (pv.tag.empty()) {
        // Auto-roll: latest version in group.
        if (auto* latest = findLatestObjectInGroup(originalPath); latest) {
            return resolveObjectPath(latest->originalPath);
        }
        return resolveObjectPath(originalPath);
    }
    // Pinned mode — exact match.
    if (auto* e = findObjectEntry(originalPath); e) {
        return resolveObjectPath(e->originalPath);
    }
    return resolveObjectPath(originalPath);
}

std::string ProjectManager::decoderPathFor(const std::string& originalPath) const {
    if (originalPath.empty()) return originalPath;

    // Issue #27: clip.filepath is a logical reference. If it carries no
    // `_v<tag>` suffix the resolver auto-rolls to the latest version in
    // the group. If it does carry a tag, we treat the path as pinned and
    // require an exact-match library entry.
    const std::string stem = entity::pathToUtf8(entity::utf8ToPath(originalPath).stem());
    const ParsedVersion pv = parseVersion(stem);

    auto resolveEntry = [this](const MediaLibraryEntry& e) -> std::string {
        if (!e.transcodedPath.empty()) {
            std::string transcodeAbs = e.transcodedPath;
            if (e.pathKind == PathKind::Managed && !m_projectPath.empty()) {
                transcodeAbs = entity::pathToUtf8(m_projectPath.parent_path() / entity::utf8ToPath(e.transcodedPath));
            }
            if (std::filesystem::exists(entity::utf8ToPath(transcodeAbs))) {
                return transcodeAbs;
            }
        }
        return resolveMediaPath(e.originalPath);
    };

    if (pv.tag.empty()) {
        // Auto-roll mode. Pick the latest member of the group; fall back
        // to the path as-given if the group is empty (file may exist on
        // disk but not yet in the library — pre-scanner code paths hit
        // this).
        if (auto* latest = findLatestInGroup(originalPath); latest) {
            return resolveEntry(*latest);
        }
        return resolveMediaPath(originalPath);
    }

    // Pinned mode — exact match required.
    if (auto* e = findEntry(originalPath); e) {
        return resolveEntry(*e);
    }
    // Pinned-but-missing: return the resolved path so downstream sees
    // "this file should exist here but doesn't" rather than silently
    // rolling to a different version.
    return resolveMediaPath(originalPath);
}

// ---------------------------------------------------------------------------
// Thread-safe plugin-facing accessors (shared lock for reads, exclusive for
// writes). The OSC sender and DMX plugins call these from worker threads.

std::string ProjectManager::getProjectName() const {
    std::shared_lock lock(m_stateMutex);
    return entity::pathToUtf8(m_projectPath.stem());
}

void ProjectManager::setDmxMappingsJson(std::string json) {
    std::unique_lock lock(m_stateMutex);
    m_dmxMappingsJson = std::move(json);
}

std::string ProjectManager::getDmxMappingsJson() const {
    std::shared_lock lock(m_stateMutex);
    return m_dmxMappingsJson;
}

void ProjectManager::setOscInboundMappingsJson(std::string json) {
    std::unique_lock lock(m_stateMutex);
    m_oscInboundMappingsJson = std::move(json);
}

std::string ProjectManager::getOscInboundMappingsJson() const {
    std::shared_lock lock(m_stateMutex);
    return m_oscInboundMappingsJson;
}

void ProjectManager::setOscOutboundMappingsJson(std::string json) {
    std::unique_lock lock(m_stateMutex);
    m_oscOutboundMappingsJson = std::move(json);
}

std::string ProjectManager::getOscOutboundMappingsJson() const {
    std::shared_lock lock(m_stateMutex);
    return m_oscOutboundMappingsJson;
}

void ProjectManager::setAudioMasterGain(float gain) {
    std::unique_lock lock(m_stateMutex);
    m_audioMasterGain = gain;
}

float ProjectManager::getAudioMasterGain() const {
    std::shared_lock lock(m_stateMutex);
    return m_audioMasterGain;
}

void ProjectManager::setAudioMasterMute(bool mute) {
    std::unique_lock lock(m_stateMutex);
    m_audioMasterMute = mute;
}

bool ProjectManager::getAudioMasterMute() const {
    std::shared_lock lock(m_stateMutex);
    return m_audioMasterMute;
}

} // namespace entity
