#pragma once
// SPDX-License-Identifier: GPL-3.0-or-later WITH Plugin-Linking-Exception
#include "entity/project/MediaVersioning.hpp"
#include "entity/project/ProjectManager.hpp"

#include <imgui.h>

#include <optional>
#include <string>

namespace entity {

/** "Latest (v08)" and the versions on disk, as items for an open menu or combo (#29).
 *  `filepath` is what the clip has now, or empty for no tick. Returns what to put on
 *  the clip: a path with a version stays there, one without follows the latest. */
inline std::optional<std::string> versionMenuItems(
    const std::vector<const ProjectManager::MediaLibraryEntry*>& versions,
    const std::string& filepath) {
    if (versions.empty()) return std::nullopt;
    const auto label = [](const std::string& path) {
        const std::string tag = versionTagOf(path);
        return tag.empty() ? std::string("no version") : "v" + tag;
    };
    std::optional<std::string> chosen;
    const std::string&         newest = versions.front()->originalPath;
    const bool follows = !filepath.empty() && versionTagOf(filepath).empty();
    if (ImGui::MenuItem(("Latest (" + label(newest) + ")").c_str(), nullptr, follows) && !follows) {
        chosen = toLogicalPath(newest);
    }
    ImGui::Separator();
    for (const auto* entry : versions) {
        const std::string& path = entry->originalPath;
        // A path without a version means "the latest", so that file can't be pinned.
        if (versionTagOf(path).empty()) continue;
        const bool current = path == filepath;
        if (ImGui::MenuItem((label(path) + "##" + path).c_str(), nullptr, current) && !current) {
            chosen = path;
        }
    }
    return chosen;
}

}  // namespace entity
