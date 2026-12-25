#include "entity/systems/AudioSystem.hpp"
#include "entity/audio/AudioReposition.hpp"
#include "entity/audio/AudioSpanReader.hpp"
#include "entity/audio/AudioEngine.hpp"
#include "entity/audio/AudioMixer.hpp"
#include "entity/bus/Message.hpp"
#include "entity/director/CatalogClipMath.hpp"
#include "entity/components/AudioSource.hpp"
#include "entity/components/Clip.hpp"
#include "entity/components/HeldMedia.hpp"
#include "entity/components/ClipDecodeState.hpp"
#include "entity/components/ClipPlaybackPhase.hpp"
#include "entity/media/Decoder.hpp"
#include "entity/timeline/PlaybackWrap.hpp"
#include "entity/timeline/SectionFade.hpp"
#include "entity/timeline/Timeline.hpp"
#include "entity/systems/WarmSet.hpp"
#include "entity/core/Settings.hpp"
#include "entity/profile/Tracy.hpp"

#include <iostream>
#include <algorithm>
#include <cassert>
#include <chrono>
#include <cmath>
#include <unordered_set>

namespace entity {

AudioSystem::AudioSystem() = default;

AudioSystem::~AudioSystem() {
    for (auto& [entity, worker] : m_workers) {
        if (worker) {
            worker->running.store(false);
            if (worker->thread.joinable())
                worker->thread.join();
        }
    }
    m_workers.clear();

    // Drain retired-but-unreaped workers — a joinable std::thread left in the
    // vector would call std::terminate on destruction. Stop already signaled
    // at retire time; join unconditionally.
    for (auto& [entity, worker] : m_retiredWorkers) {
        if (worker && worker->thread.joinable())
            worker->thread.join();
    }
    m_retiredWorkers.clear();
}

void AudioSystem::initialize(entt::registry& registry) {
    (void)registry;
    m_editorThreadId = std::this_thread::get_id();
}

namespace {

// clip->filepath is only a logical/relative reference (e.g. "content/foo.mp4");
// a project-loaded clip's decoder was opened by ProjectManager's load callback
// through decoderPathFor() and has the resolved absolute path.
std::string audioPath(entt::entity e, const Clip& clip, const entt::registry& registry) {
    if (const auto* held = registry.try_get<HeldMedia>(e)) return held->path;
    if (const auto* st = registry.try_get<ClipDecodeState>(e)) {
        if (st->decoder && st->decoder->isOpen()) return st->decoder->getFilePath();
    }
    return clip.filepath;
}

struct AudioSpan {
    int64_t in, out;  // output-rate samples, `out` exclusive
};

AudioSpan audioSpan(const Clip& clip, int rate) {
    const double fps = clip.framerate > 0.0 ? clip.framerate : 30.0;
    const auto toSample = [&](FrameNumber frame) {
        return static_cast<int64_t>(std::round(frame / fps * rate));
    };
    return {toSample(clip.mediaStartFrame),
            toSample(clip.mediaStartFrame + effectivePlaybackLength(clip))};
}

// Not the last frame when the source is over: Play would sound it once more.
WrapResult audioPosition(const MappedMediaFrame& m, const Clip& clip) {
    if (m.sourceEnded) return {effectivePlaybackLength(clip), false};
    return {m.mediaFrame - clip.mediaStartFrame, m.pingPongReverse};
}

} // namespace

void AudioSystem::createWorker(entt::entity e, entt::registry& registry) {
    if (!m_audioEngine) return;
    const Clip* clip = registry.try_get<Clip>(e);
    const AudioSource* as = registry.try_get<AudioSource>(e);
    if (!clip || !as) return;

    const int rate = m_audioEngine->sampleRate();
    auto worker = std::make_shared<AudioDecodeWorker>(rate);

    worker->filepath = audioPath(e, *clip, registry);
    worker->playbackMode.store(clip->playbackMode, std::memory_order_relaxed);

    const AudioSpan span = audioSpan(*clip, rate);
    worker->inPointSample  = span.in;
    worker->outPointSample = span.out;

    worker->mixSource.gain.store(as->gain);
    worker->mixSource.mute.store(as->mute);
    worker->mixSource.solo.store(as->solo);
    worker->mixSource.ring = &worker->ring;

    if (m_audioEngine)
        m_audioEngine->mixer().registerSource(&worker->mixSource);

    std::cout << "[Audio] worker started for " << worker->filepath << std::endl;
    worker->running.store(true);
    worker->thread = std::thread(&audioDecodeThreadFunc, worker);
    {
        std::lock_guard<LockableBase(std::mutex)> lock(m_workersMutex);
        m_workers.emplace(e, std::move(worker));
    }
}

void AudioSystem::destroyWorker(entt::entity e) {
    // Extract under the lock; join + unregister outside it (leaf-lock rule —
    // the join can block on an in-flight decode and must not stall
    // show-thread lookups).
    std::shared_ptr<AudioDecodeWorker> worker;
    {
        std::lock_guard<LockableBase(std::mutex)> lock(m_workersMutex);
        auto it = m_workers.find(e);
        if (it == m_workers.end()) return;
        worker = std::move(it->second);
        m_workers.erase(it);
    }
    if (worker) {
        worker->running.store(false);
        if (worker->thread.joinable())
            worker->thread.join();
        if (m_audioEngine)
            m_audioEngine->mixer().unregisterSource(&worker->mixSource);
    }
}

void AudioSystem::destroyClipWorker(entt::entity e) {
    destroyWorker(e);
    std::erase_if(m_retiredWorkers, [e](auto& retired) {
        if (retired.first != e) return false;
        if (retired.second && retired.second->thread.joinable()) retired.second->thread.join();
        return true;
    });
}

void AudioSystem::exchangeClips(entt::entity a, entt::entity b) {
    std::lock_guard<LockableBase(std::mutex)> lock(m_workersMutex);
    if (!m_workers.contains(b)) return;  // then a's own is better than none
    auto wa = m_workers.extract(a);
    auto wb = m_workers.extract(b);
    if (wa) {
        wa.key() = b;
        m_workers.insert(std::move(wa));
    }
    if (wb) {
        wb.key() = a;
        m_workers.insert(std::move(wb));
    }
}

void AudioSystem::retireWorker(entt::entity e) {
    std::shared_ptr<AudioDecodeWorker> worker;
    {
        std::lock_guard<LockableBase(std::mutex)> lock(m_workersMutex);
        auto it = m_workers.find(e);
        if (it == m_workers.end()) return;
        worker = std::move(it->second);
        m_workers.erase(it);
    }
    if (worker) {
        // Unregister the mix source NOW so the audio callback stops pulling
        // from this worker's ring immediately (the decode thread may still be
        // writing the ring until it observes running=false, but nothing reads
        // it once unregistered). Then signal stop and defer the join to
        // reapRetiredWorkers() — joining live here could block the editor tick
        // on an in-flight decode.
        if (m_audioEngine)
            m_audioEngine->mixer().unregisterSource(&worker->mixSource);
        worker->running.store(false);
    }
    m_retiredWorkers.emplace_back(e, std::move(worker));
}

void AudioSystem::reapRetiredWorkers() {
    for (auto it = m_retiredWorkers.begin(); it != m_retiredWorkers.end();) {
        auto& worker = it->second;
        if (!worker) {
            it = m_retiredWorkers.erase(it);
        } else if (worker->finished.load(std::memory_order_acquire)) {
            if (worker->thread.joinable())
                worker->thread.join();  // thread already exited; immediate
            it = m_retiredWorkers.erase(it);
        } else {
            ++it;
        }
    }
}

// The playhead is elsewhere: seek when it comes back, wherever it lands.
static void forgetSteerPoint(AudioDecodeWorker& w) {
    const std::lock_guard lock(w.steerMutex);
    w.lastExpectedSample.store(AudioDecodeWorker::kNoExpectedSample, std::memory_order_relaxed);
}

void AudioSystem::update(entt::registry& registry, float /*deltaTime*/) {
    ZoneScopedN("AudioSystem");
    if (!m_timeline || !m_audioEngine) return;

    // update() is editor-only since issue #74 — the show thread's stall
    // path is tickFromSnapshot (registry-free). Assert for dev builds;
    // early-return keeps the invariant enforced in Release (NDEBUG).
    assert(std::this_thread::get_id() == m_editorThreadId &&
           "AudioSystem::update is editor-only (#74); show thread uses tickFromSnapshot");
    if (std::this_thread::get_id() != m_editorThreadId) return;

    // Reap audio workers retired on a prior editor tick whose threads have
    // now exited (join returns immediately).
    reapRetiredWorkers();

    const auto [currentTime, playedUs] = m_timeline->getPlayhead();
    const FrameNumber currentTLFrame = m_timeline->timeToFrame(currentTime);
    const double tlFPS = m_timeline->getFrameRate() > 0.0
        ? m_timeline->getFrameRate() : 30.0;
    const int rate = m_audioEngine->sampleRate();
    // Stamped into each steered worker's lastExpectedSampleNs so the
    // discontinuity threshold can scale with the real inter-tick gap.
    const int64_t steeringNowNs =
        std::chrono::duration_cast<std::chrono::nanoseconds>(
            std::chrono::steady_clock::now().time_since_epoch()).count();

    // The clips that play, and those a waiting take will bring (setDocument).
    const auto inShow = [&registry](entt::entity e) {
        return registry.valid(e) && registry.all_of<Clip, AudioSource>(e);
    };
    const auto forEachClip = [&](auto&& fn) {
        for (auto [entity, clip, as] : registry.view<Clip, AudioSource>().each()) {
            fn(registry, entity, clip, as);
        }
        if (!m_document || !m_takeWaits) return;
        for (auto [entity, clip, as] : m_document->view<Clip, AudioSource>().each()) {
            if (!inShow(entity)) fn(*m_document, entity, clip, as);
        }
    };

    // Warm-set budget (spec: entity-decode-worker-budget). Same gate as
    // DecodeSystem but over audio-bearing clips only — audio workers get
    // their own decodeWorkerCap budget, separate from video.
    // NOTE: this block must stay in sync with DecodeSystem::update's copy —
    // the two systems' Params must agree or SeekSyncController can see a
    // video-warm/audio-cold clip and hold the gate.
    std::unordered_set<entt::entity> warm;
    {
        const Settings settings = activeSettings();
        warmset::Params wp;
        wp.playheadFrame    = currentTLFrame;
        wp.timelineFps      = tlFPS;
        wp.lookaheadSeconds = settings.decodeLookaheadSeconds;
        wp.cap              = settings.decodeWorkerCap;
        wp.nowNs            = std::chrono::duration_cast<std::chrono::nanoseconds>(
                                  std::chrono::steady_clock::now().time_since_epoch()).count();
        if (auto sel = m_timeline->getSelectedCueNumber()) {
            if (const CueTag* cue = m_timeline->findPlaybackCue(*sel)) {
                wp.armedCueFrame = cue->frame;
            }
        }
        std::vector<warmset::ClipSpan> spans;
        forEachClip([&](entt::registry& reg, entt::entity entity, const Clip& clip, AudioSource&) {
            if (clip.loaded) {
                spans.push_back({entity, clip.startFrame, clip.duration, &reg == m_document});
            }
        });
        warm = warmset::compute(spans, wp, m_lastWarmNs);
        TracyPlot("Warm audio workers", static_cast<int64_t>(warm.size()));
    }

    // Clips whose workers are steered this tick (authored window, fade tail,
    // extension, or section-break continuation). The warm window only knows
    // authored spans; retiring a steered audio worker unregisters its mixer
    // source — an audible hard cut mid-fade. The cold-retire sweep skips them.
    std::unordered_set<entt::entity> steered;

    forEachClip([&](entt::registry& reg, entt::entity entity, const Clip& clip, AudioSource& as) {
        if (!clip.loaded) return;

        std::shared_ptr<AudioDecodeWorker> worker = findWorker(entity);
        if (worker && worker->filepath != audioPath(entity, clip, reg)) {
            retireWorker(entity);  // the media was replaced (#130)
            worker = nullptr;
        }
        if (!worker) {
            if (!warm.contains(entity)) return;   // budget: no worker for cold clips
            createWorker(entity, reg);
            worker = findWorker(entity);
            if (!worker) return;
        }

        // Mirror gain/mute/solo each tick.
        const bool waits = &reg == m_document;
        worker->mixSource.gain.store(as.gain);
        worker->mixSource.mute.store(as.mute || waits);
        worker->mixSource.solo.store(as.solo && !waits);  // or it would mute the show

        // Reflect the worker's decoder result back onto the component: the
        // AudioDecoder is the source of truth for whether the media really
        // has an audio stream. Registry write — fine here since update() is
        // editor-only (#74). Keeps hasAudioStream correct regardless of how
        // the clip was created, so the PropertyWindow audio panel appears
        // and ProjectSerializer persists gain/mute/solo on the next save.
        if (!as.hasAudioStream
                && worker->initialized.load(std::memory_order_relaxed)) {
            as.hasAudioStream = true;
        }

        // Keep playback mode in sync (atomic — the decode thread reads it
        // for wrap decisions).
        worker->playbackMode.store(clip.playbackMode, std::memory_order_relaxed);

        // Determine whether this clip should be steering its worker.
        // A clip steers (seeks/prerolls) whenever the playhead is inside the
        // clip window — playing OR paused — OR while the clip is in
        // section-break continuation. Steering is decoupled from transport
        // state so the worker repositions and prerolls its ring at the parked
        // playhead while paused, exactly as the video DecodeSystem does. That
        // way a seek-then-Play does not stall on a cold audio seek + preroll
        // under the seek-sync gate (the user-visible "several-second pause").
        // Audible *output* stays gated on `playing` below (mixSource.active).
        // This is independent of the seek-sync gate so the worker seeks and
        // prerolls its ring even while the gate holds the timeline still.
        const bool playing =
            (m_timeline->getPlaybackState() == PlaybackState::Playing);
        const timeline::ClipWindow window = timeline::clipWindow(*m_timeline, clip);
        const ClipPlaybackPhase* phase = reg.try_get<ClipPlaybackPhase>(entity);
        const bool inWindow = currentTLFrame >= clip.startFrame &&
                              currentTLFrame < window.activeEnd;
        const bool inContinuation = isInContinuation(clip, phase);
        // Steering: position/preroll the worker whenever the playhead is in
        // the clip window (playing OR paused) or in continuation.
        const bool shouldSteer = inWindow || inContinuation;
        if (shouldSteer) steered.insert(entity);

        // mixSource.active gates the mixer: the clip is *audible* only when it
        // would be playing audio (in-window AND transport Playing, or in
        // continuation) AND the seek-sync gate is not holding the timeline.
        // This stays gated on transport state exactly as before — steering
        // above is now decoupled, but audible output is not: no sound while
        // paused. When the gate is set, the worker still seeks/prerolls but
        // the mixer outputs silence until SeekSyncController releases.
        const bool shouldOutput = (inWindow && playing) || inContinuation;
        worker->mixSource.active.store(
            shouldOutput && !m_timeline->isSeekSyncGated());

        if (!shouldSteer) {
            forgetSteerPoint(*worker);
            return;
        }

        if (effectivePlaybackLength(clip) <= 0) return;
        const MappedMediaFrame m = mapClipToMediaFrame(clip, phase, window.realEnd,
                                                       currentTLFrame, tlFPS);
        const WrapResult wrapped = audioPosition(m, clip);

        steerAudioWorker(*worker, clip, wrapped, steeringNowNs, rate, tlFPS, shouldOutput,
                         m_audioEngine->deviceReopens(), playedUs);
    });

    // Tear down workers for entities that are gone. retireWorker signals
    // stop + unregisters the mixer source but defers the thread join to
    // reapRetiredWorkers() (called at the top of update()), so a group
    // delete of N audio-bearing clips doesn't serialize N blocking joins on
    // one editor tick — the delete-freeze fix.
    {
        // One retire path covers both deleted entities and live-but-cold
        // clips (warm-set distance-retires) — unlike DecodeSystem there is
        // no cache-eviction split; audio rings die with the worker either
        // way. Steered clips (fade tail / extension / continuation) are
        // never cold-retired even when outside the warm window.
        std::vector<entt::entity> toRetire;
        {
            std::lock_guard<LockableBase(std::mutex)> lock(m_workersMutex);
            for (auto& [ent, w] : m_workers) {
                const bool deleted =
                    !inShow(ent) && !(m_document && m_document->valid(ent) &&
                                      m_document->all_of<Clip, AudioSource>(ent));
                if (deleted || (!warm.contains(ent) && !steered.contains(ent))) {
                    toRetire.push_back(ent);
                }
            }
        }
        for (entt::entity ent : toRetire) {
            retireWorker(ent);
        }
    }
}

void AudioSystem::steerAudioWorker(AudioDecodeWorker& w, const Clip& clip,
                                   const WrapResult& at, int64_t nowNs, int rate,
                                   double tlFPS, bool running, uint32_t deviceReopens,
                                   int64_t playedUs) {
    const FrameNumber loopFrame = loopPosition(at, effectivePlaybackLength(clip));
    const double fps = clip.framerate > 0.0 ? clip.framerate : 30.0;
    const int64_t expectedSample =
        std::max<int64_t>(static_cast<int64_t>(std::round(loopFrame / fps * rate)), 0);

    // The other thread is at it: it does the same, now.
    const std::unique_lock lock(w.steerMutex, std::try_to_lock);
    if (!lock) return;
    const AudioSpan span = audioSpan(clip, rate);
    const bool inMoved  = w.inPointSample.exchange(span.in) != span.in;
    const bool outMoved = w.outPointSample.exchange(span.out) != span.out;
    const bool trimmed  = inMoved || outMoved;

    // Compared with the previous steer, not with the decode cursor, so the
    // ring's fill level doesn't matter.
    const int64_t last  = w.lastExpectedSample.load(std::memory_order_relaxed);
    const bool    first = (last == AudioDecodeWorker::kNoExpectedSample);
    const AudioSteerPoint from{last,
                               w.lastExpectedSampleNs.load(std::memory_order_relaxed),
                               w.lastMovedNs.load(std::memory_order_relaxed),
                               w.lastPlayedUs.load(std::memory_order_relaxed)};
    // While nothing plays, any move is the user's, however small, and a run of
    // small ones must not add up to an offset (#130).
    const bool stepped = !running && !w.lastRunning.load(std::memory_order_relaxed) &&
                         expectedSample != last;
    const bool reopened = w.deviceReopens.exchange(deviceReopens) != deviceReopens;
    if (first || trimmed || stepped || reopened ||
        isAudioReposition(from, expectedSample, nowNs, rate, tlFPS,
                          audioLoopPeriod(clip.playbackMode, span.out - span.in), playedUs)) {
        if (running && !first && !trimmed && !reopened) {
            // Heard as a dropout, so worth a line if nobody moved the playhead.
            std::cout << "[Audio] Playhead jumped " << (expectedSample - last) * 1000 / rate
                      << " ms in " << (nowNs - from.steeredNs) / 1000000 << " ms" << std::endl;
        }
        // Even if the previous seek is still pending: this one replaces it.
        w.seekTarget.store(expectedSample);
        w.seekPending.store(true);
        w.seekCount.fetch_add(1, std::memory_order_relaxed);
    }
    if (first || !running || expectedSample != last) {
        w.lastMovedNs.store(nowNs, std::memory_order_relaxed);
    }
    w.lastPlayedUs.store(playedUs, std::memory_order_relaxed);
    w.lastRunning.store(running, std::memory_order_relaxed);
    w.lastExpectedSample.store(expectedSample, std::memory_order_relaxed);
    w.lastExpectedSampleNs.store(nowNs, std::memory_order_relaxed);
}

void AudioSystem::tickFromSnapshot(const bus::SceneSnapshot& scene,
                                   std::int64_t rateNowNs) {
    ZoneScopedN("AudioSystem::tickFromSnapshot");
    if (!m_timeline || !m_audioEngine) return;

    const auto [currentTime, playedUs] = m_timeline->getPlayhead();
    const FrameNumber currentTLFrame = m_timeline->timeToFrame(currentTime);
    const double tlFPS = m_timeline->getFrameRate() > 0.0
        ? m_timeline->getFrameRate() : 30.0;
    const int rate = m_audioEngine->sampleRate();
    const int64_t nowNs =
        std::chrono::duration_cast<std::chrono::nanoseconds>(
            std::chrono::steady_clock::now().time_since_epoch()).count();
    const bool playing =
        (m_timeline->getPlaybackState() == PlaybackState::Playing);
    const bool seekSyncGated = m_timeline->isSeekSyncGated();

    // Coverage note (issue #74): the catalog is baked from
    // view<Clip, VideoTexture> with an allocated slot, so an audio-bearing
    // clip whose slot isn't provisioned yet (~a frame after placement) is
    // invisible here. Accepted — slot provisioning completes within a frame
    // and the editor path covers it outside stalls. See ADR-0014.
    for (const bus::ClipCatalogEntry& ce : scene.clipCatalog) {
        const entt::entity entity = static_cast<entt::entity>(
            static_cast<std::uint32_t>(ce.entity));

        const std::shared_ptr<AudioDecodeWorker> worker = findWorker(entity);
        if (!worker) continue;
        if (!worker->running.load(std::memory_order_relaxed)) continue;

        const Clip clip = clipFromCatalog(ce);

        const bool inWindow = currentTLFrame >= clip.startFrame &&
                              currentTLFrame < ce.activeEndFrame;
        const bool inContinuation = ce.hasPhase && ce.phase_inContinuation
            && clip.sectionBehavior == SectionBehavior::Normal;

        // Drive audibility through the stall — same formula as update().
        // NOT optional: a Loop clip that ends mid-stall would otherwise keep
        // filling its ring and stay audible for the whole stall; a clip that
        // starts mid-stall would stay silent. Gain/mute/solo mirroring and
        // the hasAudioStream registry write stay editor-only (the mixSource
        // atomics hold their last-mirrored values through a stall).
        const bool shouldOutput = (inWindow && playing) || inContinuation;
        worker->mixSource.active.store(shouldOutput && !seekSyncGated);

        if (!inWindow && !inContinuation) {
            forgetSteerPoint(*worker);
            continue;
        }

        // Media-frame mapping via the shared catalog math (identical to what
        // buildRenderFrame displays).
        const MappedMediaFrame m = mapToMediaFrameFromCatalogEx(
            ce, currentTLFrame, tlFPS, rateNowNs);
        const WrapResult wrapped = audioPosition(m, clip);
        steerAudioWorker(*worker, clip, wrapped, nowNs, rate, tlFPS, shouldOutput,
                         m_audioEngine->deviceReopens(), playedUs);
    }
}

std::shared_ptr<AudioDecodeWorker> AudioSystem::findWorker(entt::entity e) const {
    std::lock_guard<LockableBase(std::mutex)> lock(m_workersMutex);
    auto it = m_workers.find(e);
    return it != m_workers.end() ? it->second : nullptr;
}

int64_t AudioSystem::getWorkerSeekTargetFrame(entt::entity clipEntity,
                                               double clipFps) const {
    const std::shared_ptr<AudioDecodeWorker> worker = findWorker(clipEntity);
    if (!worker) return -1;
    const AudioDecodeWorker& w = *worker;
    if (w.initFailed.load(std::memory_order_relaxed)) return 0;
    if (!w.initialized.load(std::memory_order_acquire)) return -1;
    const double fps = (clipFps > 0.0) ? clipFps : 30.0;
    const int64_t sampleTarget = w.seekTarget.load(std::memory_order_relaxed);
    return static_cast<int64_t>(
        std::round(static_cast<double>(sampleTarget) / w.targetSampleRate * fps));
}

int64_t AudioSystem::getWorkerSeekCount(entt::entity clipEntity) const {
    const std::shared_ptr<AudioDecodeWorker> worker = findWorker(clipEntity);
    if (!worker) return -1;
    return static_cast<int64_t>(
        worker->seekCount.load(std::memory_order_relaxed));
}

bool AudioSystem::isWorkerSeekReady(entt::entity clipEntity) const {
    const std::shared_ptr<AudioDecodeWorker> worker = findWorker(clipEntity);
    if (!worker) return false;
    const AudioDecodeWorker& w = *worker;
    if (w.initFailed.load(std::memory_order_relaxed)) return true;
    return w.initialized.load(std::memory_order_acquire)
        && !w.seekPending.load(std::memory_order_acquire)
        && w.ring.availableFrames() >= kAudioPrerollFrames;
}

std::size_t AudioSystem::workerCount() const {
    std::lock_guard<LockableBase(std::mutex)> lk(m_workersMutex);
    return m_workers.size();
}

void AudioSystem::shutdown(entt::registry& registry) {
    (void)registry;
    // Swap the map into a local under the lock; signal/join/unregister
    // outside it (leaf-lock rule).
    std::unordered_map<entt::entity, std::shared_ptr<AudioDecodeWorker>> workers;
    {
        std::lock_guard<LockableBase(std::mutex)> lock(m_workersMutex);
        workers.swap(m_workers);
    }
    for (auto& [entity, worker] : workers) {
        if (worker) {
            worker->running.store(false);
        }
    }
    for (auto& [entity, worker] : workers) {
        if (worker && worker->thread.joinable()) {
            worker->thread.join();
        }
    }
    if (m_audioEngine) {
        for (auto& [entity, worker] : workers) {
            if (worker)
                m_audioEngine->mixer().unregisterSource(&worker->mixSource);
        }
    }
    m_lastWarmNs.clear();

    // Drain retired-but-unreaped workers. Their mix source was already
    // unregistered + stop signaled at retire time; just join (unconditionally,
    // shutdown blocking is fine) and clear.
    for (auto& [entity, worker] : m_retiredWorkers) {
        if (worker && worker->thread.joinable())
            worker->thread.join();
    }
    m_retiredWorkers.clear();
}

} // namespace entity
