#pragma once

#include <chrono>
#include <filesystem>
#include <memory>
#include <string>
#include <vector>

namespace entity {

/**
 * Tells one thread that something under a folder may have changed (#30). Only a
 * wake-up call: what changed is for the caller to find out, so a missed or merged
 * notification costs time, not a file.
 */
class DirectoryWatcher {
public:
    DirectoryWatcher();
    ~DirectoryWatcher();
    DirectoryWatcher(const DirectoryWatcher&)            = delete;
    DirectoryWatcher& operator=(const DirectoryWatcher&) = delete;

    /**
     * Watch the given direct subfolders of `root`, which don't have to exist yet.
     * False if that isn't possible or can't be trusted (a network drive, not
     * Windows): wait() then only waits.
     */
    bool open(const std::filesystem::path& root, std::vector<std::wstring> subfolders);
    void close();
    /** False after the folder went away (a drive unplugged): open() it again. */
    bool isOpen() const;

    /** Returns early after a change (true) or interrupt(). */
    bool wait(std::chrono::milliseconds timeout);

    /** Any thread. Ends the current wait(), or the next one. */
    void interrupt();

    static bool isOnNetworkDrive(const std::filesystem::path& path);

private:
    struct Impl;
    std::unique_ptr<Impl> m_impl;
};

}  // namespace entity
