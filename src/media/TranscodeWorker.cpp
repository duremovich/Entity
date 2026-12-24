#include "entity/media/TranscodeWorker.hpp"
#include "entity/media/HapTranscoder.hpp"
#include "entity/core/PathUtf8.hpp"
#include "entity/profile/Tracy.hpp"

#include <chrono>
#include <semaphore>
#include <filesystem>
#include <iostream>
#include <system_error>
#include <utility>

namespace entity {

const char* TranscodeStateToString(TranscodeState s) {
    switch (s) {
        case TranscodeState::Queued:  return "Queued";
        case TranscodeState::Running: return "Running";
        case TranscodeState::Done:    return "Done";
        case TranscodeState::Failed:  return "Failed";
    }
    return "Unknown";
}

TranscodeWorker::TranscodeWorker(std::string srcPath,
                                 std::string dstPath,
                                 std::string variant,
                                 double srcFps)
    : m_srcPath(std::move(srcPath))
    , m_dstPath(std::move(dstPath))
    , m_variant(std::move(variant))
    , m_srcFps(srcFps)
{
    m_thread = std::thread([this]() { this->threadFunc(); });
}

TranscodeWorker::~TranscodeWorker() {
    requestCancel();
    if (m_thread.joinable()) m_thread.join();
}

TranscodeState TranscodeWorker::waitUntilFinished() {
    if (m_thread.joinable()) m_thread.join();
    return m_state.load(std::memory_order_acquire);
}

void TranscodeWorker::threadFunc() {
    tracy::SetThreadName("Transcode");
    // The rest of a big import waits: each one holds many decoded frames, and
    // the show may be running.
    static std::counting_semaphore<kMaxRunning> places(kMaxRunning);
    while (!places.try_acquire_for(std::chrono::milliseconds(100))) {
        if (m_cancelRequested.load(std::memory_order_relaxed)) {
            m_result.store(Result::Failure, std::memory_order_release);
            m_state.store(TranscodeState::Failed, std::memory_order_release);
            return;
        }
    }
    struct Leave { ~Leave() { places.release(); } } leave;
    m_state.store(TranscodeState::Running, std::memory_order_release);

    auto progressCb = [this](int64_t done, int64_t total) -> bool {
        m_framesDone.store(done, std::memory_order_relaxed);
        m_framesTotal.store(total, std::memory_order_relaxed);
        const float p = (total > 0)
            ? static_cast<float>(done) / static_cast<float>(total)
            : 0.0f;
        m_progress01.store(p, std::memory_order_relaxed);
        return !m_cancelRequested.load(std::memory_order_relaxed);
    };

    // The real name only ever holds a finished file: a cancelled or failed
    // transcode must not be mistaken for a short clip.
    const std::string partial = m_dstPath + ".partial";
    Result r = Result::Failure;
    try {
        r = transcodeToHap(m_srcPath, partial, m_variant, progressCb, m_srcFps);
        if (m_cancelRequested.load(std::memory_order_relaxed)) r = Result::Failure;
        std::error_code ec;
        if (r == Result::Success) {
            std::filesystem::rename(utf8ToPath(partial), utf8ToPath(m_dstPath), ec);
            if (ec) {
                std::cerr << "TranscodeWorker: could not move the result to " << m_dstPath
                          << ": " << ec.message() << std::endl;
                r = Result::Failure;
            }
        }
    } catch (const std::exception& e) {
        std::cerr << "TranscodeWorker: exception: " << e.what() << std::endl;
        r = Result::Failure;
    } catch (...) {
        std::cerr << "TranscodeWorker: unknown exception" << std::endl;
        r = Result::Failure;
    }

    if (r != Result::Success) {
        std::error_code ec;
        std::filesystem::remove(utf8ToPath(partial), ec);
    }

    m_result.store(r, std::memory_order_release);
    m_state.store(r == Result::Success ? TranscodeState::Done : TranscodeState::Failed,
                  std::memory_order_release);
}

} // namespace entity
