#pragma once

#include "entity/core/PathUtf8.hpp"
#include <filesystem>
#include <fstream>
#include <string>
#include <string_view>
#include <system_error>

namespace entity {

// Durable file write: write to "<path>.tmp", flush it to the disk, verify,
// then rename into place (atomic on NTFS and POSIX — MSVC's
// std::filesystem::rename replaces an existing destination). The
// destination always holds either its previous content or the complete
// new content, never a truncated mix, so a crash / power loss / full
// disk mid-save cannot destroy the prior good file.
//
// On failure: returns false, best-effort removes the temp file, leaves
// the destination untouched, and (if err is non-null) writes a
// human-readable reason into *err.
//
// Single point of truth for this pattern — used by ProjectSerializer,
// RecentProjects, Settings, and WorkspaceStore.

// Has the disk what was written to the file, and not only the OS's cache?
bool flushToDisk(const std::filesystem::path& path);

inline bool writeFileAtomic(const std::filesystem::path& path,
                            std::string_view contents,
                            std::string* err = nullptr) {
    namespace fs = std::filesystem;
    fs::path tmp = path;
    tmp += ".tmp";
    {
        std::ofstream out(tmp, std::ios::binary | std::ios::trunc);
        if (!out.is_open()) {
            if (err) *err = "Failed to open file for writing: " + entity::pathToUtf8(tmp);
            return false;
        }
        out.write(contents.data(),
                  static_cast<std::streamsize>(contents.size()));
        out.flush();
        if (!out.good()) {
            if (err) *err = "Write failed (disk full?): " + entity::pathToUtf8(tmp);
            out.close();
            std::error_code removeEc;
            fs::remove(tmp, removeEc);
            return false;
        }
    }
    if (!flushToDisk(tmp)) {
        if (err) *err = "Failed to write to disk: " + entity::pathToUtf8(tmp);
        std::error_code removeEc;
        fs::remove(tmp, removeEc);
        return false;
    }
    std::error_code renameEc;
    fs::rename(tmp, path, renameEc);
    if (renameEc) {
        if (err) {
            *err = "Failed to move " + entity::pathToUtf8(tmp) + " into place: "
                 + renameEc.message();
        }
        std::error_code removeEc;
        fs::remove(tmp, removeEc);
        return false;
    }
    return true;
}

} // namespace entity
