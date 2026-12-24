/**
 * RecentProjects implementation. See header for the rationale.
 */

#include "entity/core/PathUtf8.hpp"
#include "entity/project/RecentProjects.hpp"
#include "entity/core/AtomicFile.hpp"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <chrono>
#include <fstream>
#include <iostream>
#include <system_error>

#ifdef _WIN32
#include <Windows.h>
#include <ShlObj.h>
#endif

namespace fs = std::filesystem;

namespace entity {

namespace {

fs::path appDataRoot() {
#ifdef _WIN32
    // %APPDATA% first, like Settings and WorkspaceStore, so that all of Entity's
    // files follow it (the tests point it at a scratch profile).
    if (const wchar_t* appdata = _wgetenv(L"APPDATA"); appdata && *appdata) {
        return fs::path(appdata);
    }
    wchar_t buf[MAX_PATH] = {};
    if (SUCCEEDED(SHGetFolderPathW(nullptr, CSIDL_APPDATA, nullptr, 0, buf))) {
        return fs::path(buf);
    }
    return {};
#else
    // XDG Base Directory: $XDG_CONFIG_HOME if set, else $HOME/.config.
    if (const char* xdg = std::getenv("XDG_CONFIG_HOME"); xdg && *xdg) {
        return fs::path(xdg);
    }
    if (const char* home = std::getenv("HOME"); home && *home) {
        return fs::path(home) / ".config";
    }
    return {};
#endif
}

std::int64_t nowUnixSeconds() {
    using namespace std::chrono;
    return duration_cast<seconds>(system_clock::now().time_since_epoch()).count();
}

}  // namespace

fs::path RecentProjects::storagePath() {
    auto root = appDataRoot();
    if (root.empty()) return {};
    return root / "Entity" / "recent_projects.json";
}

void RecentProjects::load() {
    loadFrom(storagePath());
}

void RecentProjects::loadFrom(const fs::path& file) {
    m_entries.clear();
    if (file.empty()) return;

    std::error_code ec;
    if (!fs::exists(file, ec)) return;

    std::ifstream in(file);
    if (!in.is_open()) return;

    nlohmann::json doc;
    try {
        in >> doc;
    } catch (const nlohmann::json::exception&) {
        return;  // Corrupt file -> fresh start.
    }

    if (!doc.is_array()) return;

    m_entries.reserve(doc.size());
    for (const auto& item : doc) {
        if (!item.is_object()) continue;
        Entry e;
        if (auto p = item.find("path"); p != item.end() && p->is_string()) {
            e.path = p->get<std::string>();
        }
        if (auto t = item.find("lastOpenedUnixSeconds"); t != item.end() && t->is_number_integer()) {
            e.lastOpenedUnixSeconds = t->get<std::int64_t>();
        }
        if (e.path.empty()) continue;
        m_entries.push_back(std::move(e));
        if (m_entries.size() >= kMaxEntries) break;
    }
}

bool RecentProjects::save() const {
    return saveTo(storagePath());
}

bool RecentProjects::saveTo(const fs::path& file) const {
    if (file.empty()) return false;

    if (file.has_parent_path()) {
        std::error_code ec;
        fs::create_directories(file.parent_path(), ec);
        if (ec) {
            std::cerr << "[RecentProjects] Failed to create "
                      << entity::pathToUtf8(file.parent_path()) << ": " << ec.message() << std::endl;
            return false;
        }
    }

    nlohmann::json doc = nlohmann::json::array();
    for (const auto& e : m_entries) {
        doc.push_back({
            {"path",                  e.path},
            {"lastOpenedUnixSeconds", e.lastOpenedUnixSeconds},
        });
    }

    // Write-temp-then-rename so a crash mid-save can never destroy the
    // previous good file. See entity/core/AtomicFile.hpp.
    std::string err;
    if (!writeFileAtomic(file, doc.dump(2, ' ', false, nlohmann::json::error_handler_t::replace), &err)) {
        std::cerr << "[RecentProjects] " << err << std::endl;
        return false;
    }
    return true;
}

fs::path RecentProjects::lastParentDir() const {
    for (const auto& e : m_entries) {
        const fs::path file = entity::utf8ToPath(e.path);
        const fs::path root = file.parent_path();
        std::error_code ec;
        // Only <parent>/<name>/<name>.entity, which is what New Project makes.
        if (root.filename() == file.stem() && fs::is_directory(root.parent_path(), ec)) {
            return root.parent_path();
        }
    }
    return {};
}

void RecentProjects::touch(const std::string& path) {
    if (path.empty()) return;

    m_entries.erase(
        std::remove_if(m_entries.begin(), m_entries.end(),
            [&](const Entry& e) { return e.path == path; }),
        m_entries.end());

    Entry fresh;
    fresh.path = path;
    fresh.lastOpenedUnixSeconds = nowUnixSeconds();
    m_entries.insert(m_entries.begin(), std::move(fresh));

    if (m_entries.size() > kMaxEntries) {
        m_entries.resize(kMaxEntries);
    }
}

void RecentProjects::remove(const std::string& path) {
    m_entries.erase(
        std::remove_if(m_entries.begin(), m_entries.end(),
            [&](const Entry& e) { return e.path == path; }),
        m_entries.end());
}

}  // namespace entity
