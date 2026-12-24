#include "entity/project/DirectoryWatcher.hpp"

#ifdef _WIN32
#include <Windows.h>
#include <algorithm>
#else
#include <condition_variable>
#include <mutex>
#endif

namespace entity {

#ifdef _WIN32

struct DirectoryWatcher::Impl {
    HANDLE     interrupted{CreateEventW(nullptr, FALSE, FALSE, nullptr)};
    HANDLE     changed{CreateEventW(nullptr, TRUE, FALSE, nullptr)};
    HANDLE     folder{INVALID_HANDLE_VALUE};
    OVERLAPPED overlapped{};
    bool       reading{false};
    std::vector<std::wstring> subfolders;
    alignas(DWORD) BYTE buffer[32 * 1024];

    bool read() {
        ResetEvent(changed);
        overlapped        = {};
        overlapped.hEvent = changed;
        reading = ReadDirectoryChangesW(
            folder, buffer, sizeof(buffer), TRUE,
            FILE_NOTIFY_CHANGE_FILE_NAME | FILE_NOTIFY_CHANGE_DIR_NAME |
                FILE_NOTIFY_CHANGE_SIZE | FILE_NOTIFY_CHANGE_LAST_WRITE,
            nullptr, &overlapped, nullptr) != 0;
        return reading;
    }

    /** Autosaves and the cache are in the same project folder. */
    bool isRelevant(DWORD bytes) const {
        if (bytes == 0) return true;  // more changes than the buffer holds
        for (const BYTE* at = buffer;;) {
            const auto* info = reinterpret_cast<const FILE_NOTIFY_INFORMATION*>(at);
            const std::wstring name(info->FileName, info->FileNameLength / sizeof(wchar_t));
            const std::wstring first = name.substr(0, name.find(L'\\'));
            for (const std::wstring& s : subfolders) {
                if (CompareStringOrdinal(first.c_str(), -1, s.c_str(), -1, TRUE) == CSTR_EQUAL) {
                    return true;
                }
            }
            if (info->NextEntryOffset == 0) return false;
            at += info->NextEntryOffset;
        }
    }
};

DirectoryWatcher::DirectoryWatcher() : m_impl(std::make_unique<Impl>()) {}

DirectoryWatcher::~DirectoryWatcher() {
    close();
    CloseHandle(m_impl->interrupted);
    CloseHandle(m_impl->changed);
}

bool DirectoryWatcher::open(const std::filesystem::path& root,
                            std::vector<std::wstring> subfolders) {
    close();
    if (isOnNetworkDrive(root)) return false;
    for (const std::wstring& s : subfolders) {
        // Changes behind a link aren't reported.
        const DWORD attributes = GetFileAttributesW((root / s).c_str());
        if (attributes != INVALID_FILE_ATTRIBUTES && (attributes & FILE_ATTRIBUTE_REPARSE_POINT)) {
            return false;
        }
    }
    m_impl->subfolders = std::move(subfolders);
    m_impl->folder     = CreateFileW(root.c_str(), FILE_LIST_DIRECTORY,
                                     FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
                                     OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OVERLAPPED,
                                     nullptr);
    if (m_impl->folder == INVALID_HANDLE_VALUE) return false;
    if (m_impl->read()) return true;
    close();
    return false;
}

void DirectoryWatcher::close() {
    if (m_impl->folder == INVALID_HANDLE_VALUE) return;
    if (m_impl->reading) {
        // The system writes to the buffer until the cancelled read is over.
        CancelIoEx(m_impl->folder, &m_impl->overlapped);
        DWORD bytes = 0;
        GetOverlappedResult(m_impl->folder, &m_impl->overlapped, &bytes, TRUE);
        m_impl->reading = false;
    }
    CloseHandle(m_impl->folder);
    m_impl->folder = INVALID_HANDLE_VALUE;
}

bool DirectoryWatcher::isOpen() const {
    return m_impl->folder != INVALID_HANDLE_VALUE;
}

bool DirectoryWatcher::wait(std::chrono::milliseconds timeout) {
    using Clock      = std::chrono::steady_clock;
    const auto until = Clock::now() + timeout;
    for (;;) {
        const auto left = std::chrono::ceil<std::chrono::milliseconds>(until - Clock::now());
        const DWORD ms  = static_cast<DWORD>(std::max<long long>(0, left.count()));
        const HANDLE handles[] = {m_impl->interrupted, m_impl->changed};
        const DWORD  signalled =
            WaitForMultipleObjects(m_impl->reading ? 2 : 1, handles, FALSE, ms);
        if (signalled != WAIT_OBJECT_0 + 1) return false;

        DWORD      bytes = 0;
        const bool ok = GetOverlappedResult(m_impl->folder, &m_impl->overlapped, &bytes, FALSE) != 0;
        m_impl->reading     = false;
        const bool relevant = !ok || m_impl->isRelevant(bytes);
        if (!ok || !m_impl->read()) close();  // the folder is gone
        if (relevant) return true;
    }
}

void DirectoryWatcher::interrupt() {
    SetEvent(m_impl->interrupted);
}

bool DirectoryWatcher::isOnNetworkDrive(const std::filesystem::path& path) {
    std::error_code   ec;
    const auto        absolute = std::filesystem::absolute(path, ec);
    std::wstring      volume(absolute.native().size() + MAX_PATH, L'\0');
    if (ec || !GetVolumePathNameW(absolute.c_str(), volume.data(),
                                  static_cast<DWORD>(volume.size()))) {
        return true;  // don't trust what can't be looked up
    }
    return GetDriveTypeW(volume.c_str()) == DRIVE_REMOTE;
}

#else

struct DirectoryWatcher::Impl {
    std::mutex              mutex;
    std::condition_variable cv;
    bool                    interrupted{false};
};

DirectoryWatcher::DirectoryWatcher() : m_impl(std::make_unique<Impl>()) {}
DirectoryWatcher::~DirectoryWatcher() = default;

bool DirectoryWatcher::open(const std::filesystem::path&, std::vector<std::wstring>) {
    return false;
}
void DirectoryWatcher::close() {}
bool DirectoryWatcher::isOpen() const {
    return false;
}

bool DirectoryWatcher::wait(std::chrono::milliseconds timeout) {
    std::unique_lock lock(m_impl->mutex);
    m_impl->cv.wait_for(lock, timeout, [this] { return m_impl->interrupted; });
    m_impl->interrupted = false;
    return false;
}

void DirectoryWatcher::interrupt() {
    {
        std::lock_guard lock(m_impl->mutex);
        m_impl->interrupted = true;
    }
    m_impl->cv.notify_one();
}

bool DirectoryWatcher::isOnNetworkDrive(const std::filesystem::path&) {
    return true;
}

#endif

}  // namespace entity
