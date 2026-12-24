#include "entity/media/MediaProbeWorker.hpp"
#include "entity/profile/Tracy.hpp"

#include "entity/media/Decoder.hpp"
#include "entity/media/TranscodeManager.hpp"  // isHapMediaType

#ifdef HAVE_FFMPEG
extern "C" {
#include <libavformat/avformat.h>
#include <libavcodec/avcodec.h>
}
#endif

#include <chrono>
#include <filesystem>
#include <iostream>
#include <utility>

namespace entity {

namespace {

// Capture the on-disk file's size + mtime as the (size, mtime-unix-seconds)
// pair persisted alongside a probe result. Mirrors ContentScanner's
// pattern (`toUnix` + `last_write_time` + `file_size`); no shared header
// yet — duplicating the helper is cheaper than introducing one for two
// call sites that may diverge in error semantics later.
struct FileStat {
    std::int64_t sizeBytes;
    std::int64_t mtimeUnix;
};

std::optional<FileStat> statFile(const std::string& absolutePath) {
    namespace fs = std::filesystem;
    std::error_code ec;
    const std::uintmax_t sz = fs::file_size(absolutePath, ec);
    if (ec) return std::nullopt;
    const auto ftt = fs::last_write_time(absolutePath, ec);
    if (ec) return std::nullopt;
    using namespace std::chrono;
    auto sys = time_point_cast<system_clock::duration>(
        ftt - fs::file_time_type::clock::now() + system_clock::now());
    const auto mtime = duration_cast<seconds>(sys.time_since_epoch()).count();
    return FileStat{static_cast<std::int64_t>(sz), static_cast<std::int64_t>(mtime)};
}

}  // namespace

CodecTier classifyCodec(std::string_view ffmpegName) {
    if (ffmpegName.empty()) return CodecTier::Unknown;
    // HAP family — designed for realtime media servers.
    if (ffmpegName == "hap")    return CodecTier::Good;
    // Intra-frame / image sequences — heavy but predictable.
    if (ffmpegName == "prores") return CodecTier::OK;
    if (ffmpegName == "dnxhd")  return CodecTier::OK;
    if (ffmpegName == "cfhd")   return CodecTier::OK;  // CineForm
    if (ffmpegName == "png")    return CodecTier::OK;
    if (ffmpegName == "dpx")    return CodecTier::OK;
    if (ffmpegName == "tiff")   return CodecTier::OK;
    // Interframe / GOP codecs — seek-hostile, slow random-access.
    if (ffmpegName == "h264")   return CodecTier::Bad;
    if (ffmpegName == "hevc")   return CodecTier::Bad;
    if (ffmpegName == "vp9")    return CodecTier::Bad;
    if (ffmpegName == "av1")    return CodecTier::Bad;
    if (ffmpegName == "mpeg4")  return CodecTier::Bad;
    return CodecTier::OK;  // unknowns default to "playable but unverified"
}

std::string prettyCodec(std::string_view ffmpegName) {
    if (ffmpegName == "hap")    return "HAP";
    if (ffmpegName == "prores") return "ProRes";
    if (ffmpegName == "dnxhd")  return "DNxHD";
    if (ffmpegName == "cfhd")   return "CineForm";
    if (ffmpegName == "h264")   return "H.264";
    if (ffmpegName == "hevc")   return "H.265";
    if (ffmpegName == "vp9")    return "VP9";
    if (ffmpegName == "av1")    return "AV1";
    if (ffmpegName == "mpeg4")  return "MPEG-4";
    if (ffmpegName == "png")    return "PNG sequence";
    if (ffmpegName == "dpx")    return "DPX sequence";
    if (ffmpegName == "tiff")   return "TIFF sequence";
    if (ffmpegName.empty())     return "(unknown)";
    return std::string(ffmpegName);
}

MediaProbeWorker::MediaProbeWorker(
    std::function<std::string(const std::string&)> resolveAbsolutePath)
    : m_resolveAbsolutePath(std::move(resolveAbsolutePath)) {
    m_thread = std::thread([this]() { runLoop(); });
}

MediaProbeWorker::~MediaProbeWorker() {
    {
        std::lock_guard<std::mutex> lk(m_queueMutex);
        m_stop.store(true, std::memory_order_release);
    }
    m_cv.notify_all();
    if (m_thread.joinable()) m_thread.join();
}

std::uint64_t MediaProbeWorker::claim(const std::string& storedPath) {
    const auto [it, inserted] = m_known.try_emplace(storedPath, m_lastTicket + 1);
    if (!inserted) return 0;
    return ++m_lastTicket;
}

void MediaProbeWorker::enqueue(const std::string& storedPath) {
    if (storedPath.empty()) return;

    // Resolve on the caller's thread — keeps the worker out of
    // ProjectManager. Empty resolved path == we can't probe (Linked
    // file with no override yet, etc); skip silently.
    std::string abs = m_resolveAbsolutePath ? m_resolveAbsolutePath(storedPath)
                                            : storedPath;
    if (abs.empty()) return;

    {
        std::lock_guard<std::mutex> lk(m_queueMutex);
        const std::uint64_t ticket = claim(storedPath);
        if (ticket == 0) return;  // already queued / done
        m_queue.push_back({storedPath, std::move(abs), ticket});
    }
    m_pending.fetch_add(1, std::memory_order_relaxed);
    m_totalSinceReset.fetch_add(1, std::memory_order_relaxed);
    m_cv.notify_one();
}

bool MediaProbeWorker::enqueueOrSeed(const std::string& storedPath,
                                     std::int64_t lastSizeBytes,
                                     std::int64_t lastMtimeUnix,
                                     const ProbeInfo& cachedProbe) {
    if (storedPath.empty()) return false;

    std::string abs = m_resolveAbsolutePath ? m_resolveAbsolutePath(storedPath)
                                            : storedPath;
    if (abs.empty()) return false;

    // Cache-hit gate. The "is this the same file?" check is **size
    // alone**: file_size is set by the kernel on every content write
    // and cannot drift without a real rewrite. last_write_time, by
    // contrast, gets re-stamped by sync agents (OneDrive Files
    // On-Demand, Dropbox), antivirus quarantine/restore, and similar
    // background activity — observed in the field as files getting
    // re-probed every reopen even when nothing in the project changed.
    // For media-server use cases files are replaced wholesale (new
    // file → different size or different mtime), not edited in place,
    // so a same-size-different-content collision is vanishingly
    // unlikely. mtime is still persisted for diagnostics + as a
    // tiebreaker if we ever tighten this.
    //
    // `cachedProbe.valid == false` means the prior probe failed
    // (corrupt file, codec we couldn't open) — retry rather than seed
    // a sentinel.
    if (cachedProbe.valid && lastSizeBytes > 0) {
        const auto stat = statFile(abs);
        if (!stat) {
            std::cerr << "[probe] cache miss " << storedPath
                      << ": stat failed (file unreachable)" << std::endl;
        } else if (stat->sizeBytes == lastSizeBytes) {
            // Size match: seed. Log mtime drift (informational only)
            // so we can verify the relaxed gate is doing its job.
            if (stat->mtimeUnix != lastMtimeUnix) {
                std::cerr << "[probe] mtime drift tolerated " << storedPath
                          << " (saved=" << lastMtimeUnix
                          << ", on-disk=" << stat->mtimeUnix
                          << ", dT=" << (stat->mtimeUnix - lastMtimeUnix)
                          << "s)" << std::endl;
            }
            {
                std::lock_guard<std::mutex> lk(m_queueMutex);
                if (claim(storedPath) == 0) return true;  // already seeded / probed
            }
            {
                std::unique_lock<std::shared_mutex> wlk(m_resultsMutex);
                m_results.emplace(storedPath, cachedProbe);
            }
            // Don't touch counters — no work was queued, MediaBin's
            // "X / N indexed" UI shouldn't count seed-hits as items.
            // Don't touch m_freshlyCompleted — Engine already has this
            // data on the entry, no writeback needed.
            return true;
        } else {
            std::cerr << "[probe] cache miss " << storedPath
                      << ": size changed (saved=" << lastSizeBytes
                      << ", on-disk=" << stat->sizeBytes << ")" << std::endl;
        }
    } else if (!cachedProbe.valid && lastSizeBytes > 0) {
        std::cerr << "[probe] cache miss " << storedPath
                  << ": cachedProbe.valid=false (re-probing)" << std::endl;
    }
    // lastSizeBytes == 0 is the legitimate "never probed" case — first
    // run for this entry, no log line (it'd fire 179 times on a fresh
    // project and add no signal).

    // Re-probe path. Mirrors enqueue() but re-uses the abs we resolved.
    {
        std::lock_guard<std::mutex> lk(m_queueMutex);
        const std::uint64_t ticket = claim(storedPath);
        if (ticket == 0) return false;
        m_queue.push_back({storedPath, std::move(abs), ticket});
    }
    m_pending.fetch_add(1, std::memory_order_relaxed);
    m_totalSinceReset.fetch_add(1, std::memory_order_relaxed);
    m_cv.notify_one();
    return false;
}

std::optional<ProbeInfo> MediaProbeWorker::tryGet(
    const std::string& storedPath) const {
    std::shared_lock<std::shared_mutex> lk(m_resultsMutex);
    auto it = m_results.find(storedPath);
    if (it == m_results.end()) return std::nullopt;
    return it->second;
}

std::vector<CompletedProbe> MediaProbeWorker::drainCompletedFreshProbes() {
    std::vector<CompletedProbe> out;
    std::lock_guard<std::mutex> lk(m_freshMutex);
    out.swap(m_freshlyCompleted);
    return out;
}

std::size_t MediaProbeWorker::pendingCount() const noexcept {
    return m_pending.load(std::memory_order_relaxed);
}

std::size_t MediaProbeWorker::doneCount() const noexcept {
    return m_doneSinceReset.load(std::memory_order_relaxed);
}

std::size_t MediaProbeWorker::totalEnqueuedSinceReset() const noexcept {
    return m_totalSinceReset.load(std::memory_order_relaxed);
}

void MediaProbeWorker::clear() {
    std::lock_guard<std::mutex> lk(m_queueMutex);
    m_pending.fetch_sub(m_queue.size(), std::memory_order_relaxed);
    m_queue.clear();
    m_known.clear();
    {
        std::unique_lock<std::shared_mutex> wlk(m_resultsMutex);
        m_results.clear();
    }
    {
        std::lock_guard<std::mutex> flk(m_freshMutex);
        m_freshlyCompleted.clear();
    }
    m_doneSinceReset.store(0, std::memory_order_relaxed);
    m_totalSinceReset.store(0, std::memory_order_relaxed);
}

void MediaProbeWorker::forget(const std::string& storedPath) {
    std::lock_guard<std::mutex> lk(m_queueMutex);
    m_known.erase(storedPath);
    {
        std::unique_lock<std::shared_mutex> wlk(m_resultsMutex);
        m_results.erase(storedPath);
    }
    std::lock_guard<std::mutex> flk(m_freshMutex);
    std::erase_if(m_freshlyCompleted,
                  [&](const CompletedProbe& p) { return p.storedPath == storedPath; });
}

void MediaProbeWorker::runLoop() {
    tracy::SetThreadName("MediaProbe");
    while (true) {
        QueueEntry entry;
        {
            std::unique_lock<std::mutex> lk(m_queueMutex);
            m_cv.wait(lk, [this]() {
                return m_stop.load(std::memory_order_acquire) || !m_queue.empty();
            });
            if (m_stop.load(std::memory_order_acquire)) return;  // the rest can wait for next time
            entry = std::move(m_queue.front());
            m_queue.pop_front();
        }

        ProbeInfo info = doProbe(entry.absolutePath);

        // Stat AFTER the probe so the recorded size+mtime correspond
        // to the file as the probe saw it — close-in-time, but stat
        // failure (file deleted between open and now) doesn't drop
        // the result; we just persist sizeBytes/mtimeUnix = 0, which
        // forces a re-probe next session.
        const auto stat = statFile(entry.absolutePath);
        const std::int64_t sz = stat ? stat->sizeBytes : 0;
        const std::int64_t mt = stat ? stat->mtimeUnix : 0;

        {
            // Held across both writes so clear() / forget() can't fall between.
            std::lock_guard<std::mutex> lk(m_queueMutex);
            const auto known = m_known.find(entry.storedPath);
            if (known != m_known.end() && known->second == entry.ticket) {
                {
                    std::unique_lock<std::shared_mutex> wlk(m_resultsMutex);
                    m_results.insert_or_assign(entry.storedPath, info);
                }
                std::lock_guard<std::mutex> flk(m_freshMutex);
                m_freshlyCompleted.push_back(
                    {entry.storedPath, std::move(info), sz, mt});
                m_doneSinceReset.fetch_add(1, std::memory_order_relaxed);
            }
        }
        m_pending.fetch_sub(1, std::memory_order_relaxed);
    }
}

ProbeInfo MediaProbeWorker::doProbe(const std::string& absolutePath) const {
    // detectMediaType + decoder.open each touch FFmpeg's avformat layer;
    // total cost 30-60 ms on 4K ProRes, fine on a worker thread.
    // A single additional avformat_open_input below extracts both the
    // codec name and audio stream info in one pass.
    ProbeInfo info;
    const MediaType mt = detectMediaType(absolutePath);
    info.isHap = isHapMediaType(mt);

    if (mt != MediaType::Unknown) {
        if (auto dec = createDecoder(mt); dec) {
            if (dec->open(absolutePath) == Result::Success) {
                info.width       = dec->getWidth();
                info.height      = dec->getHeight();
                info.framerate   = dec->getFrameRate();
                info.totalFrames = dec->getDuration();
                info.hasAlpha    = dec->hasAlpha();
                info.valid       = true;
            }
        }
    }
    // Derive codec name AND audio info from a single container open for
    // formats that need FFmpeg. Image sequences use extension-only detection
    // (no FFmpeg open, no audio). This replaces what was previously two
    // separate avformat_open_input calls (one in probeSourceCodecName, one
    // for the audio scan).
    {
        namespace fs = std::filesystem;
        std::string ext = fs::path(absolutePath).extension().string();
        std::transform(ext.begin(), ext.end(), ext.begin(), ::tolower);

        if (ext == ".png") {
            info.sourceCodecName = "png";
        } else if (ext == ".dpx") {
            info.sourceCodecName = "dpx";
        }
#ifdef HAVE_FFMPEG
        else if (ext == ".mov" || ext == ".mp4" || ext == ".m4v" ||
                 ext == ".avi" || ext == ".mkv" || ext == ".webm" || ext == ".hap") {
            AVFormatContext* ctx = nullptr;
            if (avformat_open_input(&ctx, absolutePath.c_str(), nullptr, nullptr) == 0) {
                if (avformat_find_stream_info(ctx, nullptr) >= 0) {
                    for (unsigned i = 0; i < ctx->nb_streams; ++i) {
                        AVCodecParameters* cp = ctx->streams[i]->codecpar;
                        if (cp->codec_type == AVMEDIA_TYPE_VIDEO && info.sourceCodecName.empty()) {
                            const char* n = avcodec_get_name(cp->codec_id);
                            if (n) info.sourceCodecName = n;
                        }
                    }
                    const int audioIdx = av_find_best_stream(ctx, AVMEDIA_TYPE_AUDIO,
                                                              -1, -1, nullptr, 0);
                    if (audioIdx >= 0) {
                        const AVCodecParameters* ap = ctx->streams[audioIdx]->codecpar;
                        info.hasAudio        = true;
                        info.audioSampleRate = ap->sample_rate;
                        info.audioChannels   = ap->ch_layout.nb_channels;
                    }
                }
                avformat_close_input(&ctx);
            }
        }
#endif
    }
    info.tier             = classifyCodec(info.sourceCodecName);
    info.displayCodecName = prettyCodec(info.sourceCodecName);

    return info;
}

}  // namespace entity
