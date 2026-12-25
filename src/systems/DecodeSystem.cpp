/**
 * DecodeSystem Implementation
 *
 * Manages background decode threads. Each clip with a FrameBuffer marker
 * gets a worker that pumps decoded frames into the engine-global FrameCache.
 */

#include "entity/systems/DecodeSystem.hpp"
#include "entity/bus/Message.hpp"
#include "entity/director/CatalogClipMath.hpp"
#include "entity/profile/Tracy.hpp"
#include "entity/timeline/PlaybackWrap.hpp"
#include "entity/timeline/SectionFade.hpp"
#include "entity/timeline/Timeline.hpp"
#include "entity/components/Clip.hpp"
#include "entity/components/Precomp.hpp"
#include "entity/precomp/PrecompClock.hpp"
#include "entity/components/ClipDecodeState.hpp"
#include "entity/components/ClipPlaybackPhase.hpp"
#include "entity/components/FrameBuffer.hpp"
#include "entity/components/HeldMedia.hpp"
#include "entity/components/VideoTexture.hpp"
#include "entity/media/Decoder.hpp"
#include "entity/media/DecodeBufferPool.hpp"
#include "entity/media/FrameCache.hpp"
#include "entity/systems/WarmSet.hpp"
#include "entity/core/Settings.hpp"
#include <cassert>
#include <cmath>
#include <cstdlib>
#include <iostream>
#include <chrono>
#include <unordered_map>
#include <unordered_set>

namespace entity {

namespace {
// Verbose per-tick / per-decode diagnostic logging.
// OFF by default — these lines (Seek: jump, [DECODE PACE]) fire dozens
// of times per second under cache pressure, both spamming the terminal
// and adding measurable cost (stdout serialization is ~0.5-2ms per line
// on Windows when sustained). Re-enable for diagnostic sessions with
// the env var `ENTITY_DECODE_VERBOSE=1`. Tracy zones / plots remain the
// canonical observation surface (FrameCache hit rate %, Decode frames
// behind playhead, per-system zones).
bool decodeLogsEnabled() {
    static const bool enabled = []() {
        const char* v = std::getenv("ENTITY_DECODE_VERBOSE");
        return v && *v && v[0] != '0';
    }();
    return enabled;
}
} // namespace

DecodeSystem::DecodeSystem() = default;

DecodeSystem::~DecodeSystem() {
    // Ensure all workers are stopped
    for (auto& [entity, worker] : m_workers) {
        if (worker && worker->running.load()) {
            worker->running.store(false);
            worker->cv.notify_all();
            if (worker->thread.joinable()) {
                worker->thread.join();
            }
        }
    }
    m_workers.clear();

    // Drain retired-but-unreaped workers — their stop signal was already sent
    // at retire time. A joinable std::thread left in the vector would call
    // std::terminate on destruction, so join each unconditionally here.
    for (auto& r : m_retiredWorkers) {
        if (r.worker && r.worker->thread.joinable()) {
            r.worker->thread.join();
        }
    }
    m_retiredWorkers.clear();
}

void DecodeSystem::initialize(entt::registry& registry) {
    (void)registry;
    m_editorThreadId = std::this_thread::get_id();
    std::cout << "DecodeSystem initialized" << std::endl;
}

namespace {
// The media frame a clip starts with the next time it comes on.
FrameNumber entryMediaFrame(const entt::registry& registry, const Timeline& timeline,
                            entt::entity entity, const Clip& clip, double fps) {
    const auto* shadow = registry.try_get<PrecompShadow>(entity);
    const auto  params = shadow ? precompParams(registry, timeline, shadow->instance) : std::nullopt;
    if (!params) return firstMediaFrame(clip, fps);
    return mapClipToMediaFrame(clip, nullptr, clip.startFrame + clip.duration,
                               precompEntryFrame(*params, timeline.getFrameRate(), clip.startFrame), fps).mediaFrame;
}
} // namespace

void DecodeSystem::update(entt::registry& registry, float deltaTime) {
    ZoneScopedN("DecodeSystem::update");
    (void)deltaTime;
    if (!m_timeline) return;
    // Per-tick counter of how often Fix 4 cache-miss recovery force-seeks
    // fire across all clips. Plotted at the end of this tick so the .tracy
    // file shows the thrash rate. Steady >0 == LRU eviction is undoing
    // useful decode work; targeted fix is a per-clip cache share or HW
    // decode. Pre-amendment baseline expected 0/tick on a healthy single
    // clip; ≥1/tick under multi-clip cache pressure (crossfade with 4K H.264).
    [[maybe_unused]] int64_t cacheMissRecoveryCount = 0;

    // update() is editor-only since issue #74 — the show thread's stall
    // path is tickFromSnapshot (registry-free). The old design re-entered
    // this function from the show thread, which raced project load's
    // registry mutation (EnTT view iteration during clear/destroy = UB).
    // The assert catches misuse in dev builds; the early-return keeps the
    // invariant enforced in Release (NDEBUG) too, where a rogue off-thread
    // caller would otherwise run the full lifecycle path and reintroduce
    // the #74 crash class.
    assert(std::this_thread::get_id() == m_editorThreadId &&
           "DecodeSystem::update is editor-only (#74); show thread uses tickFromSnapshot");
    if (std::this_thread::get_id() != m_editorThreadId) return;

    // Reap workers retired on a prior editor tick whose threads have now
    // exited (join returns immediately).
    reapRetiredWorkers();

    // Detect scrubbing end - when scrubbing stops, force seeks for all active clips
    bool currentlyScrubbing = m_timeline->isScrubbing();
    bool scrubbingJustEnded = m_wasScrubbing && !currentlyScrubbing;
    m_wasScrubbing = currentlyScrubbing;

    // ALWAYS-WARM BUFFERING — workers don't pause on timeline state, only on
    // explicit globalPaused (off by default). Frames sit hot at the playhead
    // so Play starts with zero buffering latency.
    if (m_globalPaused.load()) {
        resumeAll();
    }

    FrameNumber currentTimelineFrame = m_timeline->getCurrentFrame();

    // The clips that play, and those a waiting take will bring (setDocument).
    const auto inShow = [&registry](entt::entity e) {
        return registry.valid(e) && registry.all_of<Clip, FrameBuffer>(e);
    };
    const auto forEachClip = [&](auto&& fn) {
        // FrameBuffer is an empty marker type; entt elides empty components from
        // view::each's tuple, so the binding here is (entity, clip) only.
        for (auto [entity, clip] : registry.view<Clip, FrameBuffer>().each()) {
            fn(registry, entity, clip);
        }
        if (!m_document) return;
        for (auto [entity, clip] : m_document->view<Clip, FrameBuffer>().each()) {
            if (inShow(entity)) continue;
            // The precomp editor's preview isn't held, so it goes on by itself.
            const auto* shadow = m_document->try_get<PrecompShadow>(entity);
            const bool preview = shadow && m_document->all_of<PrecompPreview>(shadow->instance);
            if (preview || m_mostWaiting > 0) fn(*m_document, entity, clip);
        }
    };

    // Warm-set budget (spec: entity-decode-worker-budget).
    // NOTE: this block must stay in sync with AudioSystem::update's copy —
    // the two systems' Params must agree or SeekSyncController can see a
    // video-warm/audio-cold clip and hold the gate.
    std::unordered_set<entt::entity> warm;
    FrameNumber armedCueFrame = -1;
    {
        const Settings settings = activeSettings();
        warmset::Params wp;
        wp.playheadFrame    = currentTimelineFrame;
        wp.timelineFps      = m_timeline->getFrameRate();
        wp.lookaheadSeconds = settings.decodeLookaheadSeconds;
        wp.cap              = settings.decodeWorkerCap;
        wp.nowNs            = std::chrono::duration_cast<std::chrono::nanoseconds>(
                                  std::chrono::steady_clock::now().time_since_epoch()).count();
        if (auto sel = m_timeline->getSelectedCueNumber()) {
            if (const CueTag* cue = m_timeline->findPlaybackCue(*sel)) {
                wp.armedCueFrame = cue->frame;
                armedCueFrame    = cue->frame;
            }
        }
        // The precomp editor's preview is one of them, and may be all there is.
        if (m_document && m_mostWaiting > 0) wp.mostWaiting = m_mostWaiting;
        std::vector<warmset::ClipSpan> spans;
        forEachClip([&](entt::registry& reg, entt::entity entity, const Clip& clip) {
            if (!clip.loaded) return;
            const bool waiting = &reg == m_document;
            // A clip in a precomp instance may be needed anywhere in it.
            if (const auto* shadow = reg.try_get<PrecompShadow>(entity)) {
                if (reg.all_of<PrecompPreview>(shadow->instance)) {
                    // As if it came up last: the show gets the decoders first.
                    spans.push_back({entity, currentTimelineFrame + static_cast<FrameNumber>(
                                                 wp.lookaheadSeconds * wp.timelineFps), 1, waiting});
                    return;
                }
                if (const auto p = precompParams(reg, *m_timeline, shadow->instance)) {
                    spans.push_back({entity, p->instanceStartFrame, p->instanceDuration, waiting});
                }
                return;
            }
            spans.push_back({entity, clip.startFrame, clip.duration, waiting});
        });
        warm = warmset::compute(spans, wp, m_lastWarmNs);
        TracyPlot("Warm decode workers", static_cast<int64_t>(warm.size()));
    }

    // Clips whose workers are actively steered this tick (authored window,
    // section-fade tail, or Fix-8 extension). The warm window only knows
    // authored spans, so a clip in a long tail/extension can fall out of
    // warm+grace while still producing output — the cold-retire sweep must
    // never take a steered worker (audio would hard-cut and video freeze
    // mid-fade).
    std::unordered_set<entt::entity> steered;

    forEachClip([&](entt::registry& reg, entt::entity entity, Clip& clip) {
        if (!clip.loaded) return;

        std::shared_ptr<DecodeWorker> workerPtr = findWorker(entity);
        if (!workerPtr) {
            if (!warm.contains(entity)) return;   // budget: no worker for cold clips

            // Bootstrap a worker at the current playhead-mapped media frame.
            // A clip warmed by the armed-cue window (playhead elsewhere)
            // bootstraps at the CUE's mapped frame instead — prewarming a
            // mid-clip cue at the clip's first frame would open the decoder
            // but cache the wrong frames, so the fire still paid the full
            // seek + first-decode under the gate.
            const LayerClock now = layerClock(reg, *m_timeline, entity, currentTimelineFrame);
            FrameNumber initialMediaFrame = entryMediaFrame(reg, *m_timeline, entity, clip, now.fps);
            for (FrameNumber main : {currentTimelineFrame, armedCueFrame}) {
                if (main < 0) continue;
                const LayerClock at = layerClock(reg, *m_timeline, entity, main);
                if (!at.active || at.frame < clip.startFrame ||
                    at.frame >= clip.startFrame + clip.duration) {
                    continue;
                }
                initialMediaFrame = clip.mediaStartFrame +
                    wrapLocalFrame(clip.playbackMode, effectivePlaybackLength(clip),
                                   sourceFramesAt(clip, at.frame - clip.startFrame, at.fps)).frame;
                break;
            }
            createWorker(entity, reg, initialMediaFrame);
            workerPtr = findWorker(entity);
            if (!workerPtr) return;
        }

        DecodeWorker* worker = workerPtr.get();

        // Steer for as long as the clip shows, so that a held frame stays cached.
        const LayerClock clock = layerClock(reg, *m_timeline, entity, currentTimelineFrame);
        const timeline::ClipWindow window = layerWindow(reg, *m_timeline, entity, clip);
        const ClipPlaybackPhase* phase = reg.try_get<ClipPlaybackPhase>(entity);
        if (isInContinuation(clip, phase) ||
            (clock.active && clock.frame >= clip.startFrame && clock.frame < window.activeEnd)) {
            steered.insert(entity);
            const MappedMediaFrame m = mapClipToMediaFrame(
                clip, phase, window.realEnd, clock.frame, clock.fps);
            // Rate-limited (1 line/sec/entity). Pairs with PlaybackPresenter's
            // [PRESENT EMPTY]: a line here means the worker is slow or idle, no
            // line means DecodeSystem isn't steering the clip.
            if (decodeLogsEnabled()) {
                static thread_local std::unordered_map<entt::entity, int64_t> lastDecodeStateLogNs;
                const int64_t nowNs = std::chrono::duration_cast<std::chrono::nanoseconds>(
                    std::chrono::steady_clock::now().time_since_epoch()).count();
                auto& last = lastDecodeStateLogNs[entity];
                if (nowNs - last > 1'000'000'000LL) {
                    last = nowNs;
                    std::cout << "[DECODE STATE] entity="
                              << static_cast<uint32_t>(entity)
                              << " tl=" << currentTimelineFrame
                              << " media=" << m.mediaFrame
                              << " realEnd=" << window.realEnd
                              << " activeEnd=" << window.activeEnd
                              << " held=" << (m.inTailHold ? 1 : 0)
                              << " workerCurrent=" << worker->currentFrame.load()
                              << " seekPending=" << (worker->seekPending.load() ? 1 : 0)
                              << std::endl;
                }
            }
            if (steerWorker(entity, *worker, m.mediaFrame, m.pingPongReverse != clock.reverse,
                            m.inTailHold, effectivePlaybackLength(clip), clip.mediaStartFrame,
                            clock.reverse ? PlaybackMode::PingPong : clip.playbackMode,
                            scrubbingJustEnded)) {
                ++cacheMissRecoveryCount;
            }
        } else if (clock.frame < clip.startFrame || reg.all_of<PrecompShadow>(entity)) {
            // Timeline before clip start - prep for re-entry to avoid stale-frame flash.
            // In a precomp the next entry can also come after its end, when it loops.
            FrameNumber lastRequested = worker->lastRequestedFrame.load();
            const FrameNumber first =
                entryMediaFrame(reg, *m_timeline, entity, clip, clock.fps);
            if (lastRequested != DecodeWorker::INVALID_FRAME &&
                lastRequested != first &&
                !worker->seekPending.load()) {
                seekClip(entity, first);
                worker->lastRequestedFrame.store(DecodeWorker::INVALID_FRAME);
            }
        }
    });

    // How far the workers are behind the playhead, all clips together. The target
    // itself is DECODE_AHEAD_FRAMES further on: up to there a worker is early. (Held
    // and reversed clips have no lead in their target, so they read too low.)
#ifdef TRACY_ENABLE
    // Guarded: in OFF builds TracyPlot expands to nothing, and the value
    // isn't worth a whole-map lock sweep (a contention window against the
    // show thread's per-clip getWorker) to compute and discard.
    {
        int64_t behind = 0;
        std::lock_guard<LockableBase(std::mutex)> lock(m_workersMutex);
        for (auto& [ent, w] : m_workers) {
            if (!w || !w->initialized.load(std::memory_order_relaxed)) continue;
            const FrameNumber target  = w->targetFrame.load(std::memory_order_relaxed);
            const FrameNumber current = w->currentFrame.load(std::memory_order_relaxed);
            behind += std::max<int64_t>(0, static_cast<int64_t>(target) - DECODE_AHEAD_FRAMES -
                                                static_cast<int64_t>(current));
        }
        TracyPlot("Decode frames behind playhead", behind);
    }
#endif
    // Steady non-zero values indicate LRU eviction is force-re-decoding
    // frames the worker just produced — the canonical multi-clip 4K H.264
    // thrash pattern. Goal under healthy load: <1/tick. Spike at section
    // break crossings or during crossfade hints at the cache budget vs
    // active-clip working set imbalance.
    TracyPlot("Cache-miss recoveries / tick", cacheMissRecoveryCount);

    // Tear down workers for entities that were destroyed. Joining a worker
    // on the editor tick blocks for the duration of any in-flight decode
    // (4K ProRes can take 50+ ms; a group delete of N clips = N serial
    // joins → visible UI freeze). retireWorker signals stop and defers the
    // join to reapRetiredWorkers() (called at the top of update()) once the
    // thread has actually exited, so the editor tick never blocks.
    {
        std::vector<entt::entity> toRemove;      // deleted entities: retire + evict cache
        std::vector<entt::entity> toCool;        // live but cold clips: retire, KEEP cache
        {
            std::lock_guard<LockableBase(std::mutex)> lock(m_workersMutex);
            for (auto& [entity, worker] : m_workers) {
                const bool waiting = m_document && m_document->valid(entity) &&
                                     m_document->all_of<Clip, FrameBuffer>(entity);
                if (!inShow(entity) && !waiting) {
                    toRemove.push_back(entity);
                } else if (!warm.contains(entity) && !steered.contains(entity)) {
                    toCool.push_back(entity);
                }
            }
        }
        for (entt::entity entity : toRemove) {
            // Drop this clip's frames from the cache so they don't squat budget.
            // reapRetiredWorkers does a second evict once the thread exits, to
            // catch frames an in-flight decode lands after this point.
            if (m_frameCache) m_frameCache->evictClip(entity);
            retireWorker(entity, /*evictCacheOnReap=*/true);
        }
        for (entt::entity entity : toCool) {
            // Distance-retire: close the decoder (frees FFmpeg buffers) but
            // leave decoded frames in the LRU so re-entry hits the seek
            // fast-path (cache->has) instead of a cold first-decode.
            retireWorker(entity, /*evictCacheOnReap=*/false);
        }
    }
}

bool DecodeSystem::steerWorker(entt::entity entity, DecodeWorker& worker,
                               FrameNumber mediaFrame, bool pingPongReverse,
                               bool inTailHold, FrameNumber sourceLength,
                               FrameNumber mediaStartFrame, PlaybackMode mode,
                               bool forceSeek) {
    // Shared steering core (issue #74): everything here touches only the
    // worker's atomics and the (internally locked) FrameCache — safe from
    // both the editor tick and the show-thread stall fallback, including
    // the wake-overlap window where both run concurrently. Both callers
    // compute mediaFrame from the same timeline-frame atomic and clip
    // values, so concurrent steers differ by at most one tick — last-writer-
    // wins on the target atomics, and a duplicate requestSeek is idempotent
    // (seekPending gates pile-up; the decode thread's cache fast-path makes
    // a redundant seek nearly free).
    worker.pingPongReverse.store(pingPongReverse);

    // Decode-ahead target: in ping-pong reverse, target the current
    // mediaFrame (we need frames at and below this one); otherwise
    // run ahead by DECODE_AHEAD_FRAMES.
    //
    // Fix 6 (2026-05-23 follow-up to Fix 5) — held tail clips target
    // exactly mediaFrame, no decode-ahead. Past clipEnd there is no
    // "ahead" to decode; eight extra frames per seek would just
    // pressure the global FrameCache LRU and evict other active
    // clips' working sets — which is what caused the visible chug
    // through the fade after Fix 5 closed the freeze (~50 force-
    // seeks per 5s tail, decoder thrashing).
    //
    // 2026-05-23 follow-up — `inTailHold` instead of `inTail` so the
    // Normal-mode extension window keeps decode-ahead engaged for natural
    // realtime playback through the fade. Only the pure-held-tail case
    // (Locked clips, or Normal clips with no extension) gets the
    // no-decode-ahead clamp.
    if ((mode == PlaybackMode::PingPong && pingPongReverse) || inTailHold) {
        worker.targetFrame.store(mediaFrame);
    } else {
        worker.targetFrame.store(mediaFrame + DECODE_AHEAD_FRAMES);
    }

    // Seek-on-discontinuity. Same thresholds during scrubbing as
    // outside it — seekPending already prevents piling up seeks, so
    // running this path during a drag doesn't thrash. The previous
    // "skip seeks while scrubbing" rule produced multi-second display
    // freezes when scrubbing across big gaps because the worker had
    // to packet-skip every frame in between (ProRes ~10ms each →
    // scrub from 0 to 1000 = ~10 s of frozen display). Small forward
    // jumps still hit the packet-skip path below the threshold.
    const FrameNumber lastRequested = worker.lastRequestedFrame.load();
    bool needsSeek = false;
    bool cacheMissRecovery = false;

    // Cache-miss recovery. The worker can be ahead of mediaFrame
    // (worker.currentFrame >= mediaFrame) but the global FrameCache
    // no longer has it — LRU evicted the worker's previously-decoded
    // frames while another clip was playing. The worker won't re-
    // decode on its own because nextFrame > targetFrame from its
    // perspective; it just idles. Force a seek so it re-decodes.
    // The decode-thread fast path skips the actual seek when
    // cache.has(seekTarget) is true, so this is cheap when the
    // cache happens to be hot.
    //
    // Guard on worker.currentFrame >= mediaFrame to avoid spurious
    // seeks during normal play, when the worker is decoding TOWARD
    // mediaFrame and the cache transiently misses because the decode
    // hasn't landed yet. In that case currentFrame < mediaFrame and
    // we let the worker work.
    //
    // Fix 6 (2026-05-23) — skip cache-miss recovery for held tail
    // clips (inTailHold): the held frame's GPU texture stays resident
    // across cache misses, so re-decoding buys nothing visually and
    // creates a thrash loop under cache pressure. The extension window
    // (not held) keeps normal recovery.
    if (!inTailHold && !worker.seekPending.load() && m_frameCache &&
            !m_frameCache->has(entity, mediaFrame) &&
            worker.currentFrame.load() >= mediaFrame) {
        needsSeek = true;
        cacheMissRecovery = true;
    }

    if (!worker.seekPending.load() && lastRequested != DecodeWorker::INVALID_FRAME) {
        int64_t frameDelta = static_cast<int64_t>(mediaFrame) - static_cast<int64_t>(lastRequested);

        if (mode == PlaybackMode::PingPong) {
            // Ping-pong: only seek on huge jumps (the cache holds the
            // working set; small back-and-forth motion is hits, not
            // seeks). The "jump > full source length" heuristic
            // catches user-initiated mid-cycle scrubs.
            if (std::abs(frameDelta) > static_cast<int64_t>(sourceLength)) {
                needsSeek = true;
            }
        } else if (mode == PlaybackMode::Loop &&
                   sourceLength > 1 &&
                   frameDelta == -static_cast<int64_t>(sourceLength - 1)) {
            // Phase 1 fix — Loop continuation wrap. The phase-driven
            // mediaFrame just stepped from (end - 1) back to
            // mediaStartFrame; that's not a scrub, it's a planned
            // wrap. Issue a single one-shot seek to the start so the
            // decoder is positioned for the next cycle's keyframe-1
            // (~10 ms for ProRes), instead of the backward-scrub
            // path that would clear/refill the buffer.
            requestSeek(worker, mediaStartFrame);
            worker.lastRequestedFrame.store(mediaFrame);
            return cacheMissRecovery;
        } else {
            constexpr int SEEK_HYSTERESIS = 8;
            if (frameDelta < -SEEK_HYSTERESIS) {
                needsSeek = true;  // backward scrub
            } else if (frameDelta > DECODE_AHEAD_FRAMES + SEEK_HYSTERESIS) {
                needsSeek = true;  // user-driven big forward jump
            }
            // CPU-bound lag: NO force-seek. The worker self-paces by
            // jumping `nextFrame` to the current playhead each
            // iteration (see decodeThreadFunc); FFmpegDecoder's
            // decodeFrame uses cheap packet-skipping for those
            // small forward jumps. User preference: smooth realtime
            // > getting all source frames. Force-seek with
            // avcodec_flush_buffers produced 76 ms freezes every
            // ~300 ms; adaptive pacing produces a steady frame-drop
            // pattern instead.
        }
    }

    worker.lastRequestedFrame.store(mediaFrame);

    if (forceSeek) {
        needsSeek = true;
    }

    if (needsSeek) {
        if (decodeLogsEnabled()) {
            std::cout << "Seek: jump from " << lastRequested
                      << " to " << mediaFrame << std::endl;
        }
        requestSeek(worker, mediaFrame);
    }
    return cacheMissRecovery;
}

void DecodeSystem::tickFromSnapshot(const bus::SceneSnapshot& scene,
                                    std::int64_t rateNowNs) {
    ZoneScopedN("DecodeSystem::tickFromSnapshot");
    if (!m_timeline) return;

    const FrameNumber currentTimelineFrame = m_timeline->getCurrentFrame();
    const double timelineFps = m_timeline->getFrameRate() > 0.0
        ? m_timeline->getFrameRate() : 30.0;

    for (const bus::ClipCatalogEntry& ce : scene.clipCatalog) {
        const entt::entity entity = static_cast<entt::entity>(
            static_cast<std::uint32_t>(ce.entity));

        // Steer only pre-existing workers; lifecycle stays editor-only.
        // A worker absent from the map (not yet bootstrapped, or already
        // retired) is simply skipped — the editor catches up on its next
        // tick. `running == false` means retire was signaled between the
        // map lookup and here; skipping avoids pointless steers on a
        // winding-down decoder (a stale steer would be harmless anyway —
        // the decode loop exits on !running regardless of seekPending).
        const std::shared_ptr<DecodeWorker> worker = findWorker(entity);
        if (!worker) continue;
        if (!worker->running.load(std::memory_order_relaxed)) continue;

        const Clip clip = clipFromCatalog(ce);
        const LayerClock clock = catalogClock(ce.precomp, currentTimelineFrame, timelineFps);

        // Continuation steering is included explicitly (a parked-at-break
        // Loop/PingPong clip must keep cycling through the stall, NEW-08);
        // mapToMediaFrameFromCatalogEx re-derives the live phase from the
        // baked wall-clock anchor + rateNowNs.
        const bool inContinuation = ce.hasPhase && ce.phase_inContinuation
            && clip.sectionBehavior == SectionBehavior::Normal;

        if (inContinuation || (clock.active && clock.frame >= clip.startFrame &&
                               clock.frame < ce.activeEndFrame)) {
            const MappedMediaFrame m = mapToMediaFrameFromCatalogEx(
                ce, clock.frame, clock.fps, rateNowNs);
            const FrameNumber sourceLength = effectivePlaybackLength(clip);
            steerWorker(entity, *worker, m.mediaFrame, m.pingPongReverse != clock.reverse,
                        m.inTailHold, sourceLength, clip.mediaStartFrame,
                        clock.reverse ? PlaybackMode::PingPong : clip.playbackMode,
                        /*forceSeek*/ false);
        } else if (clock.frame < clip.startFrame && !ce.precomp.inUse()) {
            // Timeline before clip start — prep for re-entry to avoid a
            // stale-frame flash (mirror of update()'s pre-start re-arm;
            // atomics only).
            const FrameNumber lastRequested = worker->lastRequestedFrame.load();
            const FrameNumber first = firstMediaFrame(clip, timelineFps);
            if (lastRequested != DecodeWorker::INVALID_FRAME &&
                lastRequested != first &&
                !worker->seekPending.load()) {
                requestSeek(*worker, first);
                worker->lastRequestedFrame.store(DecodeWorker::INVALID_FRAME);
            }
        }
    }
}

std::size_t DecodeSystem::workerCount() const {
    std::lock_guard<LockableBase(std::mutex)> lk(m_workersMutex);
    return m_workers.size();
}

void DecodeSystem::shutdown(entt::registry& registry) {
    (void)registry;
    std::cout << "DecodeSystem shutting down..." << std::endl;

    // Swap the map into a local under the lock, then signal + join outside
    // it (leaf-lock rule: never hold m_workersMutex across join).
    std::unordered_map<entt::entity, std::shared_ptr<DecodeWorker>> workers;
    {
        std::lock_guard<LockableBase(std::mutex)> lock(m_workersMutex);
        workers.swap(m_workers);
    }
    for (auto& [entity, worker] : workers) {
        if (worker && worker->running.load()) {
            worker->running.store(false);
            worker->cv.notify_all();
        }
    }
    for (auto& [entity, worker] : workers) {
        if (worker && worker->thread.joinable()) {
            worker->thread.join();
        }
    }

    // Drain any retired-but-unreaped workers unconditionally. Their stop
    // signal was already sent at retire time; join regardless of `finished`
    // (shutdown blocking is fine — the UI is going away) and evict.
    for (auto& r : m_retiredWorkers) {
        if (r.worker && r.worker->thread.joinable()) {
            r.worker->thread.join();
        }
        if (m_frameCache && r.evictOnReap) m_frameCache->evictClip(r.entity);
    }
    m_retiredWorkers.clear();
    m_lastWarmNs.clear();

    std::cout << "DecodeSystem shutdown complete" << std::endl;
}

void DecodeSystem::requestSeek(DecodeWorker& worker, FrameNumber frame) {
    if (worker.initFailed.load()) return;

    // Update target BEFORE signaling seek so the decode thread sees a valid
    // target the moment it processes the seek (no stall on stale target).
    worker.targetFrame.store(frame + DECODE_AHEAD_FRAMES);

    worker.seekTarget.store(frame);
    worker.seekPending.store(true);
    worker.cv.notify_all();
}

void DecodeSystem::seekClip(entt::entity clipEntity, FrameNumber frame) {
    std::shared_ptr<DecodeWorker> worker = findWorker(clipEntity);
    if (!worker) return;
    requestSeek(*worker, frame);
}

void DecodeSystem::pauseAll() {
    m_globalPaused.store(true);
    std::vector<std::shared_ptr<DecodeWorker>> workers;
    {
        std::lock_guard<LockableBase(std::mutex)> lock(m_workersMutex);
        workers.reserve(m_workers.size());
        for (auto& [entity, worker] : m_workers) {
            if (worker) workers.push_back(worker);
        }
    }
    for (auto& worker : workers) worker->paused.store(true);
}

void DecodeSystem::resumeAll() {
    m_globalPaused.store(false);
    std::vector<std::shared_ptr<DecodeWorker>> workers;
    {
        std::lock_guard<LockableBase(std::mutex)> lock(m_workersMutex);
        workers.reserve(m_workers.size());
        for (auto& [entity, worker] : m_workers) {
            if (worker) workers.push_back(worker);
        }
    }
    for (auto& worker : workers) {
        worker->paused.store(false);
        worker->cv.notify_all();
    }
}

std::shared_ptr<DecodeWorker> DecodeSystem::findWorker(entt::entity entity) const {
    std::lock_guard<LockableBase(std::mutex)> lock(m_workersMutex);
    auto it = m_workers.find(entity);
    return it != m_workers.end() ? it->second : nullptr;
}

std::shared_ptr<const DecodeWorker> DecodeSystem::getWorker(entt::entity clipEntity) const {
    return findWorker(clipEntity);
}

bool DecodeSystem::isClipReadyAt(entt::entity clipEntity, FrameNumber mediaFrame) const {
    const std::shared_ptr<const DecodeWorker> w = getWorker(clipEntity);
    if (!w) return false;
    if (w->initFailed.load(std::memory_order_relaxed)) return true;
    return w->initialized.load(std::memory_order_acquire)
        && !w->seekPending.load(std::memory_order_acquire)
        && m_frameCache && m_frameCache->has(clipEntity, mediaFrame);
}

void DecodeSystem::createWorker(entt::entity entity, entt::registry& registry, FrameNumber initialFrame) {
    // Undoing a delete brings the clip back on the same entity (ADR-0030). Its
    // old worker must not evict the cache this one is about to fill.
    for (auto& r : m_retiredWorkers) {
        if (r.entity == entity) r.evictOnReap = false;
    }

    auto totalStart = std::chrono::high_resolution_clock::now();

    auto* clip = registry.try_get<Clip>(entity);
    if (!clip) {
        std::cerr << "Cannot create decode worker: missing Clip component" << std::endl;
        return;
    }
    if (!m_frameCache) {
        std::cerr << "Cannot create decode worker: FrameCache not injected (Engine::initialize wiring bug)" << std::endl;
        return;
    }

    auto workerCreateStart = std::chrono::high_resolution_clock::now();
    auto worker = std::make_shared<DecodeWorker>();
    worker->cache     = m_frameCache;
    worker->allocator = m_bufferAllocator; // may be nullptr; worker falls back to per-frame malloc
    worker->entity   = entity;
    worker->prepareColorSpace = m_prepareColorSpace;
    worker->running.store(true);
    worker->currentFrame.store(initialFrame);
    worker->targetFrame.store(initialFrame + DECODE_AHEAD_FRAMES);

    // If the main thread already opened a decoder on this entity (via
    // Engine::onMediaDroppedOnTimeline or ProjectManager::load's callback),
    // prefer the path + media type from THAT decoder — those values went
    // through ProjectManager::decoderPathFor and reflect whatever transcoded
    // HAP file the library entry points at. Falling back to clip->filepath/
    // mediaType would open the ORIGINAL (e.g. ProRes) path with a HAPDecoder,
    // which fails at the codec_id check.
    const ClipDecodeState* state = registry.try_get<ClipDecodeState>(entity);
    if (const auto* held = registry.try_get<HeldMedia>(entity)) {
        worker->filepath  = held->path;
        worker->mediaType = held->type;
    } else if (state && state->decoder && state->decoder->isOpen()) {
        worker->filepath  = state->decoder->getFilePath();
        worker->mediaType = state->decoder->getMediaType();
    } else {
        worker->filepath  = clip->filepath;
        worker->mediaType = clip->mediaType;
    }
    worker->initialized.store(false);
    worker->initFailed.store(false);

    worker->seekTarget.store(initialFrame);
    worker->seekPending.store(true);
    auto workerCreateElapsed = std::chrono::duration_cast<std::chrono::microseconds>(
        std::chrono::high_resolution_clock::now() - workerCreateStart).count();

    auto threadStart = std::chrono::high_resolution_clock::now();
    worker->thread = std::thread(&DecodeSystem::decodeThreadFunc, worker);
    auto threadElapsed = std::chrono::duration_cast<std::chrono::microseconds>(
        std::chrono::high_resolution_clock::now() - threadStart).count();

    {
        std::lock_guard<LockableBase(std::mutex)> lock(m_workersMutex);
        m_workers[entity] = worker;
    }

    auto totalElapsed = std::chrono::duration_cast<std::chrono::microseconds>(
        std::chrono::high_resolution_clock::now() - totalStart).count();

    std::cout << "[TIMING] createWorker total=" << totalElapsed << "us"
              << " (workerCreate=" << workerCreateElapsed << "us"
              << ", thread=" << threadElapsed << "us)"
              << " for " << clip->filepath << std::endl;
}

void DecodeSystem::destroyWorker(entt::entity entity) {
    // Extract under the lock; signal + join outside it (leaf-lock rule —
    // the join can block 50+ ms on 4K ProRes and must not stall show-thread
    // getWorker lookups).
    std::shared_ptr<DecodeWorker> worker;
    {
        std::lock_guard<LockableBase(std::mutex)> lock(m_workersMutex);
        auto it = m_workers.find(entity);
        if (it == m_workers.end()) return;
        worker = std::move(it->second);
        m_workers.erase(it);
    }
    if (worker) {
        worker->running.store(false);
        worker->cv.notify_all();
        if (worker->thread.joinable()) {
            worker->thread.join();
        }
    }
    std::cout << "Destroyed decode worker for entity" << std::endl;
}

void DecodeSystem::retireWorker(entt::entity entity, bool evictCacheOnReap) {
    std::shared_ptr<DecodeWorker> worker;
    {
        std::lock_guard<LockableBase(std::mutex)> lock(m_workersMutex);
        auto it = m_workers.find(entity);
        if (it == m_workers.end()) return;
        worker = std::move(it->second);
        m_workers.erase(it);
    }
    if (worker) {
        // Signal stop but DO NOT join here — the thread may be mid-decode
        // (50+ ms on 4K ProRes). reapRetiredWorkers() joins on a later tick
        // once `finished` is set, so the join returns immediately.
        worker->running.store(false);
        worker->cv.notify_all();
    }
    m_retiredWorkers.push_back({entity, std::move(worker), evictCacheOnReap});
}

void DecodeSystem::reapRetiredWorkers() {
    for (auto it = m_retiredWorkers.begin(); it != m_retiredWorkers.end();) {
        auto& worker = it->worker;
        if (worker && worker->finished.load(std::memory_order_acquire)) {
            if (worker->thread.joinable()) {
                worker->thread.join();  // thread already exited; immediate
            }
            // Second evict (delete-retires only): an in-flight decode may have
            // landed frames in the cache AFTER the evict that ran at retire
            // time. Safe to fire after the entity is destroyed — FrameCache
            // keys by the full entt::entity handle (index + version), so a
            // recycled clip can't be evicted by a stale handle (see
            // FrameCache::Key), and createWorker clears the flag when an undo
            // brings the same clip back. Distance-retires (evictOnReap=false) keep
            // their frames: the clip is alive, re-entry rides the seek
            // fast-path, and a re-warmed clip's NEW worker may already be
            // refilling the cache this reap must not clobber.
            if (m_frameCache && it->evictOnReap) m_frameCache->evictClip(it->entity);
            it = m_retiredWorkers.erase(it);
        } else if (!worker) {
            // Defensive: a null slot (shouldn't happen) — drop it.
            it = m_retiredWorkers.erase(it);
        } else {
            ++it;
        }
    }
}

void DecodeSystem::destroyClipWorker(entt::entity entity) {
    // Evict cached frames keyed by this entity — otherwise a media swap
    // (SetClipMediaCommand) would serve stale frames from the old source.
    // Only once its workers are gone: they may still be landing one.
    // A worker retired by a delete that was then undone may still be landing
    // frames of the old source; wait for it before evicting.
    std::erase_if(m_retiredWorkers, [entity](RetiredWorker& r) {
        if (r.entity != entity) return false;
        if (r.worker && r.worker->thread.joinable()) r.worker->thread.join();
        return true;
    });
    destroyWorker(entity);
    if (m_frameCache) {
        m_frameCache->evictClip(entity);
    }
}

void DecodeSystem::exchangeClips(entt::entity a, entt::entity b) {
    const auto other = [&](entt::entity e) { return e == a ? b : a; };
    std::vector<std::shared_ptr<DecodeWorker>> workers;
    {
        std::lock_guard<LockableBase(std::mutex)> lock(m_workersMutex);
        auto wa = m_workers.extract(a);
        auto wb = m_workers.extract(b);
        for (auto* node : {&wa, &wb}) {
            if (!*node) continue;
            workers.push_back(node->mapped());
            node->key() = other(node->key());
            m_workers.insert(std::move(*node));
        }
    }
    for (RetiredWorker& r : m_retiredWorkers) {
        if (r.entity != a && r.entity != b) continue;
        r.entity = other(r.entity);
        if (r.worker) workers.push_back(r.worker);  // it may still land a frame
    }
    // None of them may put a frame in between.
    std::vector<std::unique_lock<LockableBase(std::mutex)>> locks;
    for (const auto& w : workers) locks.emplace_back(w->keyMutex);
    for (const auto& w : workers) w->entity = other(w->entity);
    if (m_frameCache) m_frameCache->exchange(a, b);
}

void DecodeSystem::decodeThreadFunc(std::shared_ptr<DecodeWorker> worker) {
    if (!worker || !worker->cache) {
        std::cerr << "Decode thread started with invalid worker state" << std::endl;
        return;
    }

    // Mark `finished` as the thread's very last act on EVERY exit path
    // (early-return decoder-open failures, normal loop exit, and the
    // try/catch below). reapRetiredWorkers() gates join() on this flag so
    // the editor tick never blocks on an in-flight decode. The guard sits
    // after the worker null-check above so it can safely touch worker->.
    struct FinishedGuard {
        DecodeWorker* w;
        ~FinishedGuard() { w->finished.store(true, std::memory_order_release); }
    } finishedGuard{worker.get()};

    tracy::SetThreadName(("Decode #" + std::to_string(
        static_cast<uint32_t>(worker->entity.load()))).c_str());

    // Wrap the body in try/catch so a decoder bug (bad file, corrupted stream,
    // bad_alloc, unexpected FFmpeg return) doesn't tear down the whole process.
    // The clip is marked failed and playback continues without it.
    try {

    std::cout << "Decode thread started for entity (initializing decoder...)" << std::endl;

    // Deferred decoder open in the worker thread (not main) so the main loop
    // never blocks on FFmpeg's open path when a clip becomes active.
    auto decoder = createDecoder(worker->mediaType);
    if (!decoder) {
        std::cerr << "Decode thread: Failed to create decoder for media type: "
                  << static_cast<int>(worker->mediaType) << std::endl;
        worker->initFailed.store(true);
        return;
    }

    // Wire the allocator before open() so the decoder uses the correct backing
    // store (CPU heap or D3D12 UPLOAD heap) from the very first decodeFrame call.
    decoder->setAllocator(worker->allocator);

    Result openResult = decoder->open(worker->filepath);
    if (openResult != Result::Success) {
        std::cerr << "Decode thread: Failed to open media file: " << worker->filepath << std::endl;
        worker->initFailed.store(true);
        return;
    }

    worker->decoder = std::move(decoder);
    worker->initialized.store(true);
    std::cout << "Decode thread: Decoder initialized for " << worker->filepath << std::endl;

    DecodedFrame frame;
    FrameNumber nextFrame = 0;

    std::string preparedColorSpace;
    while (worker->running.load()) {
        if (worker->paused.load()) {
            std::unique_lock<std::mutex> lock(worker->mutex);
            worker->cv.wait(lock, [worker]() {
                return !worker->paused.load() || !worker->running.load();
            });
            if (!worker->running.load()) break;
        }

        if (worker->seekPending.load()) {
            FrameNumber seekFrame = worker->seekTarget.load();

            // If the cache already has the seek target, no decoder seek is
            // needed — we just resume decode-ahead from after that frame.
            // This is the click-to-recently-viewed-frame fast path: zero
            // decode work, zero re-seek cost.
            if (worker->cache->has(worker->entity, seekFrame)) {
                nextFrame = seekFrame + 1;
                worker->currentFrame.store(seekFrame);
            } else {
                Result result = worker->decoder->seek(seekFrame);
                if (result == Result::Success) {
                    nextFrame = seekFrame;
                    worker->currentFrame.store(seekFrame);
                } else {
                    std::cerr << "Decode seek failed for frame " << seekFrame << std::endl;
                }
            }

            // Belt-and-braces: if the main thread hasn't bumped target past
            // nextFrame yet, do it ourselves so the decode loop has work.
            FrameNumber currentTarget = worker->targetFrame.load();
            if (nextFrame > currentTarget) {
                worker->targetFrame.store(nextFrame + DECODE_AHEAD_FRAMES);
            }
            worker->seekPending.store(false);
        }

        FrameNumber target = worker->targetFrame.load();

        if (nextFrame > target) {
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
            continue;
        }

        // Adaptive realtime pacing. `target` = playhead + DECODE_AHEAD_FRAMES;
        // recover the playhead. If we've fallen behind it, jump nextFrame
        // forward so the next decoded frame matches "now," not a stale
        // sequential position. FFmpegDecoder::decodeFrame uses cheap
        // packet-skipping for these small forward jumps, so this stride
        // cost is bounded.
        //
        // User preference: smooth realtime > getting all source frames. At
        // 4K ProRes 4444 60fps, decoder caps at ~30fps; this pattern
        // produces evenly-spaced 30fps output instead of bursty 76 ms
        // freeze + 5-frame jump every ~300 ms.
        //
        // When decoder keeps up (HAP, smaller content), nextFrame is
        // already >= playhead and this is a no-op.
        const FrameNumber playhead =
            (target > DECODE_AHEAD_FRAMES) ? (target - DECODE_AHEAD_FRAMES) : 0;
        FrameNumber skipped = 0;
        if (nextFrame < playhead) {
            skipped = playhead - nextFrame;
            nextFrame = playhead;
        }

        // Don't decode past media duration. Loop / ping-pong wrap-around is
        // driven by DecodeSystem::update issuing seeks; the worker just
        // parks until that arrives.
        if (nextFrame >= worker->decoder->getDuration()) {
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
            continue;
        }

        // Skip if cache already has the frame — saves one decode + memcpy.
        // Common during ping-pong cycle when the working set is fully hot.
        if (worker->cache->has(worker->entity, nextFrame)) {
            worker->currentFrame.store(nextFrame);
            nextFrame++;
            continue;
        }

        // The last frame's buffer went into the cache. The decoder gets itself a
        // new one from the allocator, of the kind and size it needs; buffers go
        // back to their pool when the cache evicts the frame.
        //
        // [DECODE PACE] only fires when adaptive pacing kicked in (nextFrame
        // jumped forward to match the playhead, dropping `skipped` source
        // frames). Gated behind ENTITY_DECODE_VERBOSE — Tracy zones are
        // the canonical observation surface for this; the stdout line was
        // diagnostic-only.
        auto decodeStart = std::chrono::high_resolution_clock::now();
        ZoneScopedN("Decode");
        ZoneValue(static_cast<uint64_t>(nextFrame));
        Result result = worker->decoder->decodeFrame(nextFrame, frame);
        if (skipped > 0 && decodeLogsEnabled()) {
            auto decodeMs = std::chrono::duration_cast<std::chrono::milliseconds>(
                std::chrono::high_resolution_clock::now() - decodeStart).count();
            std::cout << "[DECODE PACE] entity=" << static_cast<uint32_t>(worker->entity.load())
                      << " frame=" << nextFrame
                      << " skipped=" << skipped
                      << " ms=" << decodeMs << std::endl;
        }

        if (result == Result::Success && frame.valid.load(std::memory_order_acquire)) {
            frame.frameNumber = nextFrame;
            if (worker->prepareColorSpace && frame.ocioColorSpace != preparedColorSpace) {
                ZoneScopedN("Prepare colour space");
                preparedColorSpace = frame.ocioColorSpace;
                worker->prepareColorSpace(preparedColorSpace);
            }

            {
                const std::lock_guard<LockableBase(std::mutex)> key(worker->keyMutex);
                worker->cache->put(worker->entity, nextFrame, std::move(frame));
            }
            // After move, frame.data is empty — top of loop re-allocates.
            worker->currentFrame.store(nextFrame);
            nextFrame++;
        } else if (result == Result::EndOfStream) {
            // FFmpeg-encoded HAP fixtures over-report nb_frames by 1 (encoder
            // buffering quirk). Park nextFrame at the duration so the guard
            // above sleeps until a seek arrives. Not an error.
            nextFrame = worker->decoder->getDuration();
        } else {
            std::cerr << "Failed to decode frame " << nextFrame << std::endl;
            nextFrame++;
        }
    }

    std::cout << "Decode thread exiting" << std::endl;

    } catch (const std::exception& e) {
        std::cerr << "[DecodeThread] Unhandled exception for " << worker->filepath
                  << ": " << e.what() << " — marking clip failed, playback continues" << std::endl;
        worker->initFailed.store(true);
        worker->running.store(false);
    } catch (...) {
        std::cerr << "[DecodeThread] Unknown exception for " << worker->filepath
                  << " — marking clip failed, playback continues" << std::endl;
        worker->initFailed.store(true);
        worker->running.store(false);
    }
}

} // namespace entity
