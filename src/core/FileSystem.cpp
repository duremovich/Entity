#include "entity/core/AtomicFile.hpp"
#include "entity/core/ExecutableDir.hpp"
#include "entity/core/FileLock.hpp"

#include <iostream>

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <fcntl.h>
#include <unistd.h>
#endif

namespace entity {

bool flushToDisk(const std::filesystem::path& path) {
#ifdef _WIN32
    const HANDLE file = CreateFileW(path.c_str(), GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE,
                                    nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) return true;  // written all the same
    // Network and sync drives may refuse to flush. Only what says that the data
    // isn't there may stop a save.
    const DWORD error = FlushFileBuffers(file) ? ERROR_SUCCESS : GetLastError();
    CloseHandle(file);
    switch (error) {
        case ERROR_DISK_FULL:
        case ERROR_HANDLE_DISK_FULL:
        case ERROR_DISK_QUOTA_EXCEEDED:
        case ERROR_WRITE_FAULT:
        case ERROR_IO_DEVICE:
        case ERROR_CRC: return false;
        default:        return true;
    }
#else
    const int file = open(path.c_str(), O_WRONLY);
    if (file < 0) return false;
    const bool ok = fsync(file) == 0;
    close(file);
    return ok;
#endif
}

FileLock::FileLock(const std::filesystem::path& path) {
#ifdef _WIN32
    const HANDLE file = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr,
                                    OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file != INVALID_HANDLE_VALUE) m_file = file;
#else
    (void)path;
#endif
}

void FileLock::release() {
#ifdef _WIN32
    if (m_file) CloseHandle(m_file);
#endif
    m_file = nullptr;
}

FileLockSet::FileLockSet(std::vector<std::string> files) {
    if (files.size() <= 32) {
        take(files, {});
    } else {
        m_worker = std::jthread([this, files = std::move(files)](std::stop_token stop) {
            take(files, stop);
        });
    }
}

void FileLockSet::take(const std::vector<std::string>& files, std::stop_token stop) {
    m_locks.reserve(files.size());
    std::string failed;
    for (const auto& file : files) {
        if (stop.stop_requested()) return;
        FileLock lock(utf8ToPath(file));
        if (lock.held()) {
            m_locks.push_back(std::move(lock));
        } else {
            failed = file;
        }
    }
    if (!failed.empty()) {
        std::cerr << "[Media] could not lock " << files.size() - m_locks.size() << " of "
                  << files.size() << " files, e.g. " << failed << std::endl;
    }
}

std::filesystem::path executableDir() {
#ifdef _WIN32
    wchar_t exe[32768];
    const DWORD n = GetModuleFileNameW(nullptr, exe, static_cast<DWORD>(std::size(exe)));
    if (n > 0 && n < std::size(exe)) return std::filesystem::path(exe).parent_path();
#endif
    return std::filesystem::current_path();
}

} // namespace entity
