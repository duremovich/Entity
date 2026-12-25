#include "entity/renderer/PlaybackPresenter.hpp"
#include "entity/profile/Tracy.hpp"

#include "entity/components/Clip.hpp"
#include "entity/components/ClipDecodeState.hpp"
#include "entity/components/VideoTexture.hpp"
#include "entity/director/PlaybackTimeAuthority.hpp"
#include "entity/media/DecodedFrame.hpp"
#include "entity/render/UploadHeapBufferPool.hpp"
#include "entity/media/Decoder.hpp"
#include "entity/media/FrameCache.hpp"
#include "entity/render/IRenderer.hpp"
#include "entity/systems/DecodeSystem.hpp"
#include "entity/timeline/Timeline.hpp"

#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <iostream>
#include <unordered_map>

namespace entity {

PlaybackPresenter::PlaybackPresenter(entt::registry& registry, IRenderer* renderer, FrameCache* cache)
    : m_registry(registry)
    , m_renderer(renderer)
    , m_frameCache(cache)
{}

PlaybackPresenter::~PlaybackPresenter() = default;

void PlaybackPresenter::refreshFadeMultiplierCache(const bus::RenderFrame& rf) {
    // Phase D — refresh the per-tick fade-multiplier cache from the bus
    // payload. CompositorSystem queries `fadeMultiplier(entity)` at
    // draw time and multiplies it into MediaLayer.opacity for its draw
    // call, so the envelope is applied without ever mutating the
    // registry. Direct registry mutation would compound across ticks
    // for any clip without an enabled Opacity keyframe track (nothing
    // rewrites the multiplied value back), producing exponential decay
    // instead of an envelope. Extracted from present() so unit tests
    // can verify the cache without a live renderer backend.
    m_fadeMultipliers.clear();
    for (const bus::ClipRenderState& ac : rf.activeClips) {
        if (ac.sectionFadeMultiplier < 1.0f) {
            m_fadeMultipliers.emplace(static_cast<entt::entity>(ac.entity),
                                      ac.sectionFadeMultiplier);
        }
    }
}

FrameNumber PlaybackPresenter::presentedFrame(entt::entity entity) const {
    std::lock_guard<std::mutex> lock(m_presentedMutex);
    auto it = m_presentedFrames.find(entity);
    return it != m_presentedFrames.end() ? it->second : INVALID_FRAME;
}

void PlaybackPresenter::present(const bus::RenderFrame& rf) {
    ZoneScopedN("PlaybackPresenter::present");
    // Refresh fade cache before the renderer-null short-circuit so the
    // cache is consistent with the most recent bus payload even if the
    // GPU upload pass is gated off (headless / pre-init paths).
    refreshFadeMultiplierCache(rf);
    upload(rf);
}

void PlaybackPresenter::exchangeFrames(entt::entity clip, entt::entity other, uint32_t oldSlot,
                                       uint32_t oldGeneration,
                                       const std::function<void()>& exchange) {
    const std::lock_guard<LockableBase(std::mutex)> lock(m_uploadMutex);
    std::erase_if(m_exchanged, [&](const Exchange& x) { return x.clip == clip; });
    m_exchanged.push_back({clip, other, oldSlot, oldGeneration});
    exchange();
}

bool PlaybackPresenter::mayUpload(const bus::ClipRenderState& clip) {
    const auto entity = static_cast<entt::entity>(clip.entity);
    const auto it = std::find_if(m_exchanged.begin(), m_exchanged.end(), [&](const Exchange& x) {
        return x.clip == entity || x.other == entity;
    });
    if (it == m_exchanged.end()) return true;
    if (it->other == entity || (clip.slot == static_cast<int>(it->oldSlot) &&
                                clip.slotGeneration == it->oldGeneration)) {
        return false;
    }
    m_exchanged.erase(it);
    return true;
}

void PlaybackPresenter::upload(const bus::RenderFrame& rf) {
    if (!m_renderer || !m_frameCache) return;
    const std::lock_guard<LockableBase(std::mutex)> uploading(m_uploadMutex);

    auto funcStart = std::chrono::high_resolution_clock::now();
    int cacheHits = 0;
    int cacheMisses = 0;
    int nearestFallbacks = 0;
    [[maybe_unused]] int uploadCount = 0;

    // playState arrives stamped on the message by the Director-side
    // PlaybackTimeAuthority. Subtask 8 closed the prior HIGH-02 read
    // pattern by making this a const field on the immutable per-tick
    // payload -- there's no "re-read mid-tick" path to even reach for.
    const TransportState playState = rf.playState;

    for (const bus::ClipRenderState& ac : rf.activeClips) {
        const auto entity = static_cast<entt::entity>(ac.entity);

        // Slot is baked from the editor thread into ClipRenderState.
        // No registry read needed (and none allowed — see ADR-0014).
        if (ac.slot < 0) continue;
        const uint32_t slot = static_cast<uint32_t>(ac.slot);
        if (!mayUpload(ac)) continue;

        ClipDisplayState& display = m_clipDisplayState[entity];
        if (display.slot != ac.slot || display.slotGeneration != ac.slotGeneration) {
            display.slot              = ac.slot;
            display.slotGeneration    = ac.slotGeneration;
            display.lastDecodedFrame  = UINT32_MAX;
            display.lastUploadedFrame = INVALID_FRAME;
        }

        // Also without a new frame: a still, or a clip that is paused.
        display.ocioColorSpace =
            ac.ocioOverride.empty() ? display.fileColorSpace : ac.ocioOverride;

        // getWorker copies the shared_ptr under DecodeSystem's worker-map mutex
        // (issue #74), so this show-thread read can't race an editor-thread
        // retire/reap.
        const std::shared_ptr<const DecodeWorker> worker =
            m_decodeSystem ? m_decodeSystem->getWorker(entity) : nullptr;
        if (worker && worker != display.worker.lock()) {
            display.worker           = worker;
            display.lastDecodedFrame = UINT32_MAX;
        }

        // Skip if the frame number hasn't changed since last upload --
        // the GPU texture is rendered every tick but only needs re-upload
        // on change.
        if (ac.mediaFrame == display.lastDecodedFrame) continue;

        // Decoder is mid-seek -- its in-flight frames are stale. Hold
        // the current texture until the seek completes.
        if (worker && worker->seekPending.load()) continue;

        // Exact cache hit -- the common path on steady-state playback
        // and on click-to-recently-viewed-frame.
        {
            ZoneScopedN("PP::cache_lookup");
            if (auto lease = m_frameCache->get(entity, ac.mediaFrame)) {
                const DecodedFrame& f = *lease;
                bool ok = [&] {
                    ZoneScopedN("PP::upload_record");
                    // Phase 5: UploadHeap frames go through the GPU-direct path
                    // (CopyTextureRegion from the persistently-mapped buffer),
                    // bypassing the CPU memcpy in uploadVideoFrameToSlot.
                    // CpuHeap frames use the existing memcpy path.
                    if (f.storage == DecodedFrame::Storage::UploadHeap && f.uploadBuf) {
                        // Returns false if the call was skipped (e.g. called
                        // outside a show frame so tl_activeCmdList is null) —
                        // propagate honestly so we don't bump lastDecodedFrame
                        // on a no-op and freeze the clip's display until the
                        // playhead moves elsewhere.
                        // #90: ac.slotGeneration lets the renderer reject this
                        // upload if the slot index was reused since the snapshot
                        // was baked (stale-cached-snapshot cross-tick case).
                        return m_renderer->copyUploadBufferToVideoTextureSlot(
                            slot, f.uploadBuf.get(), f.width, f.height, f.format,
                            ac.slotGeneration);
                    }
                    return m_renderer->uploadVideoFrameToSlot(
                        slot, f.data(), f.width, f.height, f.format,
                        ac.slotGeneration);
                }();
                if (ok) {
                    display.colorSpace = f.colorSpace;
                    display.premultiplied = f.premultiplied;
                    // Per-clip MediaBin OCIO override wins over the decoder
                    // tag when set (Phase C.12 #9). Director side already
                    // resolved the override string in the message body.
                    display.fileColorSpace = f.ocioColorSpace;
                    display.ocioColorSpace =
                        ac.ocioOverride.empty() ? f.ocioColorSpace : ac.ocioOverride;
                    display.lastDecodedFrame  = ac.mediaFrame;
                    display.lastUploadedFrame = ac.mediaFrame;
                    uploadCount++;
                }
                cacheHits++;
                continue;
            }
        }
        cacheMisses++;

        // Closest-available-frame fallback for clips that are ADVANCING. The
        // fallback exists so playback keeps progressing when the decoder is a
        // frame or two behind but moving in the right direction -- showing
        // N-1 instead of N for one tick is fine and avoids visible stutter.
        //
        // For a clip parked under a scrub it's actively wrong: the decoder may
        // be mid-seek with stale frames in flight, and showing the "closest"
        // would mean visibly bouncing through the decoder's prior progress
        // while the user waits for the actually-clicked frame. Leave the
        // texture as-is and let the next tick try again.
        //
        // `playState` alone does NOT separate those two cases. A clip cycling
        // through a section-break park is advancing in wall-clock while the
        // transport reads Paused, so gating on Playing alone froze it: every
        // tick where the decoder hadn't landed exactly on the (continuously
        // moving) mapped frame skipped the upload entirely, and the clip's
        // texture held its last frame for the whole park while mediaFrame ran
        // away from it. Under load an exact hit essentially never lands, so
        // the picture never updated again. `inContinuation` is the per-clip
        // "this one is genuinely moving" signal.
        if (playState != TransportState::Playing && !ac.inContinuation) continue;

        {
            ZoneScopedN("PP::cache_lookup");
            if (auto nearestN = m_frameCache->nearestTo(entity, ac.mediaFrame)) {
                if (auto nearestLease = m_frameCache->getStandIn(entity, *nearestN)) {
                    const DecodedFrame& f = *nearestLease;
                    bool ok = [&] {
                        ZoneScopedN("PP::upload_record");
                        // Phase 5: same UploadHeap branch as the exact-hit path.
                        // Propagate the bool return honestly (see the exact-hit
                        // comment above for why hardcoding true is wrong).
                        if (f.storage == DecodedFrame::Storage::UploadHeap && f.uploadBuf) {
                            return m_renderer->copyUploadBufferToVideoTextureSlot(
                                slot, f.uploadBuf.get(), f.width, f.height, f.format,
                                ac.slotGeneration);  // #90
                        }
                        return m_renderer->uploadVideoFrameToSlot(
                            slot, f.data(), f.width, f.height, f.format,
                            ac.slotGeneration);  // #90
                    }();
                    if (ok) {
                        display.colorSpace = f.colorSpace;
                    display.premultiplied = f.premultiplied;
                        display.fileColorSpace = f.ocioColorSpace;
                        display.ocioColorSpace =
                            ac.ocioOverride.empty() ? f.ocioColorSpace : ac.ocioOverride;
                        // Don't bump lastDecodedFrame -- we want to re-try
                        // the exact frame next tick now that decoder has
                        // more time. lastUploadedFrame DOES move: this
                        // frame is on the texture now, and a diagnostic
                        // that missed it would report a moving picture as
                        // frozen.
                        display.lastUploadedFrame = *nearestN;
                        uploadCount++;
                    }
                    nearestFallbacks++;
                }
            } else {
                // 2026-05-23 diagnostic — clip is in activeClips, slot is
                // valid, but the cache has ZERO frames for this entity
                // (nearestTo returned null). That means the decoder hasn't
                // produced anything yet, OR the worker doesn't exist /
                // isn't being steered. Texture stays at whatever was
                // there before (black if never uploaded since slot create).
                // Rate-limit to 1 line/sec/entity. Gated on
                // ENTITY_DECODE_VERBOSE.
                if (const char* v = std::getenv("ENTITY_DECODE_VERBOSE");
                    v && v[0] == '1') {
                    static thread_local std::unordered_map<entt::entity, int64_t> lastLogNs;
                    const int64_t nowNs = std::chrono::duration_cast<std::chrono::nanoseconds>(
                        std::chrono::steady_clock::now().time_since_epoch()).count();
                    auto& last = lastLogNs[entity];
                    if (nowNs - last > 1'000'000'000LL) {
                        last = nowNs;
                        std::cout << "[PRESENT EMPTY] entity="
                                  << static_cast<uint32_t>(entity)
                                  << " slot=" << slot
                                  << " mediaFrame=" << ac.mediaFrame
                                  << " (cache has 0 frames for this entity)"
                                  << std::endl;
                    }
                }
            }
        }
    }

    // Republish the editor-readable mirror of what actually reached the GPU.
    // Covers every active clip, including the ones that took the `continue`
    // paths above without uploading — a clip whose presented frame stops
    // tracking its mapped frame is precisely the case worth seeing.
    //
    // Entries are updated in place and never erased. A clip that drops out of
    // activeClips still has its last-uploaded frame sitting on its texture, so
    // dropping it would report "never uploaded" for a clip that plainly has a
    // picture. Entries for destroyed entities leak, exactly as m_clipDisplayState
    // already does (bounded by clips-ever-active in the session). In-place also
    // keeps this off the per-frame allocator: this runs on the show thread's
    // render path, and rebuilding a fresh map every frame would malloc per clip
    // per frame purely to service a usually-collapsed diagnostic panel.
    {
        std::lock_guard<std::mutex> lock(m_presentedMutex);
        for (const bus::ClipRenderState& ac : rf.activeClips) {
            const auto entity = static_cast<entt::entity>(ac.entity);
            auto it = m_clipDisplayState.find(entity);
            if (it != m_clipDisplayState.end()) {
                m_presentedFrames[entity] = it->second.lastUploadedFrame;
            }
        }
    }

    TracyPlot("Uploads / show frame", static_cast<int64_t>(uploadCount));

    auto funcMs = std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::high_resolution_clock::now() - funcStart).count();
    if (funcMs > 100) {
        std::cout << "[CLIP UPDATE] Total=" << funcMs << "ms"
                  << " active=" << rf.activeClips.size()
                  << " hits=" << cacheHits
                  << " misses=" << cacheMisses
                  << " nearest=" << nearestFallbacks
                  << " state=" << static_cast<int>(playState) << std::endl;
    }
}

// getCurrentVideoFrame was removed in issue #74: zero callers, and it was
// one of the last registry-view reads reachable from show-side code.

} // namespace entity
