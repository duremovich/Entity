#pragma once

#include <filesystem>
#include <stop_token>
#include <string>
#include <thread>
#include <utility>
#include <vector>

namespace entity {

// While it lives, other programs can read the file but not write, replace, rename or
// delete it: whoever copies over it gets "file in use" (#143). Holds nothing when the
// file is missing or already open for writing. Windows only.
class FileLock {
public:
    FileLock() = default;
    explicit FileLock(const std::filesystem::path& path);
    ~FileLock() { release(); }

    FileLock(FileLock&& other) noexcept : m_file(std::exchange(other.m_file, nullptr)) {}
    FileLock& operator=(FileLock&& other) noexcept {
        std::swap(m_file, other.m_file);
        return *this;
    }

    bool held() const { return m_file != nullptr; }
    void release();

private:
    void* m_file{nullptr};  // HANDLE
};

// Locks on all files of one clip. Many files (a picture sequence) are locked in the
// background: ten thousand took four seconds the first time.
class FileLockSet {
public:
    explicit FileLockSet(std::vector<std::string> files);
    FileLockSet(const FileLockSet&)            = delete;  // the worker has `this`
    FileLockSet& operator=(const FileLockSet&) = delete;

private:
    void take(const std::vector<std::string>& files, std::stop_token stop);

    std::vector<FileLock> m_locks;
    std::jthread          m_worker;  // last: joined before the locks go
};

} // namespace entity
