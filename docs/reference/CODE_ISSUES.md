# Known Code Issues

Re-verified against the codebase on 2026-04-19; HIGH-02 line refs updated 2026-04-28 after the PlaybackController -> PlaybackTimeAuthority + PlaybackPresenter split (Phase D entry, subtask 6). HIGH-02 follow-up (#10) closed and MED-13 fixed 2026-05-08 by Phase A of issue #42; NEW-06 partially addressed (detection only). HIGH-02 fully closed and NEW-06 robust-recovery status updated 2026-05-08 by Phase B of issue #42 (editor/show thread split). NEW-07/08/09 added 2026-05-08 evening after the output-freeze-during-editor-drag debug session — same root cause as `a9bcd8b` (DecodeSystem fallback) but for AnimationSystem, SectionScheduler, and missing test coverage. Full original details in `docs/archive/CODE_REVIEW_2025-11-27.md`.

**Current state**: 0 Critical, 0 High, ~20 Medium (unverified), ~14 Low — down from 7 / 18 / 27 / 15. (HIGH-13/NEW-01 re-verified fixed 2026-07-11: the HAP decoder shipped in Phase C.9 — see the High table below.)
NEW-07 closed 2026-05-11 (AnimationSystem snapshot-bake).
Phase 3.8 (2026-05-11): OA freeze hook landed — `SectionScheduler::seedContinuationAt`
freezes Locked OA layers at section breaks; `clearAllContinuation` unfreezes on GO/Stop.
NEW-08 closed 2026-05-20 (SectionScheduler show-thread detection): break-crossing
detection moved to the show thread; the editor applies it via
`SectionScheduler::handleBreakAt` from an R2D `SectionBreakDetected` drain, and
continuation phase is re-derived show-side from the wall-clock anchor.

Most issues have been fixed. This document was previously stale; the version before this rewrite listed all original issues as open even though commits had closed most of them. Always verify against current code before acting on an ID.

---

## Verification Method

Every ID below was cross-checked against:
1. `git log --grep="Fix <ID>"` — explicit fix commits
2. Direct file inspection at the flagged location
3. Recent refactors that may have incidentally addressed the issue

---

## Critical Issues

### Still Open

_(none)_

### Fixed (7)

| ID | Fixed In | Verified |
|----|----------|----------|
| CRIT-01 | 525b700 | FrameRingBuffer race fix with count validation + wraparound safety checks |
| CRIT-02 | d854aec | DecodeWorker use-after-free fixed via `std::shared_ptr<DecodeWorker>` |
| CRIT-03 | e102aca | Static `firstUpload` replaced with per-instance member |
| CRIT-04 | (Phase A, 2026-04-19) | Replaced single mapped constant buffer with per-frame ring of 64 slot × FRAME_COUNT. `beginFrame()` resets the cursor; each `drawOutputSurface()` call (formerly `drawMappingSurface()`, renamed in ADR-0021 M4) gets a unique 256-byte slot. Fence sync in `moveToNextFrame()` guarantees no CPU/GPU overlap. Also fixes the prior multi-surface-per-frame overwrite (all draws saw the last memcpy). D3D12Renderer.cpp:2023-2135. |
| CRIT-05 | 92456b1 | `m_currentFrame` now reuses buffer when dimensions match |
| CRIT-06 | 9c4df69 | `Clip` destructor + move semantics + deleted copy operators (Clip.hpp:70-152) |
| CRIT-07 | c1311d9 | `FFmpegDecoder::convertToRGBA()` buffer overflow protection added |

---

## High Priority Issues

### Still Open (0)

None.

### Recently fixed

| ID | Fixed In | Details |
|----|----------|---------|
| HIGH-13 / NEW-01 | Phase C.9 (ADR-0002), re-verified 2026-07-11 | **Fixed.** HAPDecoder is substantially implemented: BCn variant dispatch for HAP / HAP Q / HAP Alpha / HAP HDR, factory constructs it, and `hap_roundtrip` / `hap_q_roundtrip` / `hap_hdr_smoke` golden tests cover it. The only remaining `Result::NotImplemented` returns are the `#else` branches for FFmpeg-unavailable builds (HAPDecoder.cpp:200,257,342) and the never-called software BC-decompress fallback stub (:361). Known gaps are tracked as feature issues, not decoder bugs: HapM second/alpha plane (#6), HapH user-facing import enable (#9). |
| HIGH-02 | 31b928b (Phase A1), Phase B of #42 (2026-05-08) | **Fully closed.** Phase A1 moved all per-clip data onto `bus::RenderFrame::activeClips` (transform / opacity / blend / target screen / section fade / z-order / mediaFrame / slot). Phase B landed the show thread (ADR-0014): editor thread is now the sole registry writer; `m_registryMutex` wrapper removed; `CompositorSystem::update` has zero registry writes. The `videoTex->descriptorSlot` data race (show thread reading a plain `uint32_t` written by the editor) was fixed by gating on `crs->slot >= 0` (baked from editor thread via `ClipCatalogEntry::descriptorSlot`) instead of reading `VideoTexture::descriptorSlot` on the show thread. Issue #10 closed. |

### Re-evaluated (Not Actually Bugs)

| ID | Re-evaluated | Reason |
|----|--------------|--------|
| HIGH-01 | 2026-04-19 | `shared_ptr<FrameRingBuffer>` is assigned once per clip (Timeline.cpp:295,443; DecodeSystem.cpp:378; Engine.cpp:1182,1419,1808) during main-thread clip setup, never reassigned. No concurrent writes to the shared_ptr itself occur. Atomic state fields handle cross-thread reads of the pointed-to buffer. Invariant should be documented but no code fix needed. |
| HIGH-16 | 2026-04-19 | Raw pointers `DecodeSystem*` / `AnimationSystem*` into `std::vector<std::unique_ptr<System>>` are actually stable. Vector reallocation moves unique_ptr wrappers but the managed System objects stay at their original heap addresses. No dangling pointer risk as long as systems aren't removed mid-run (they aren't). Fragile as a pattern — Phase B Engine decomposition will replace with explicit typed accessors — but not a live bug. |

### Fixed (13)

### Fixed (13)

| ID | Fixed In |
|----|----------|
| HIGH-03 | 9d83dfc — Seek error handling now preserves buffer on failure |
| HIGH-04 | 934407c — Compose target released in `shutdown()` |
| HIGH-05 | 934407c — Viewport/scissor set in `beginFrame()` |
| HIGH-06 | 934407c — Descriptor heap bounds check with logging |
| HIGH-07 | 934407c — Legacy `m_videoUploadBuffer` released in shutdown |
| HIGH-08 | 5d886a0 — AnimatedProperties copied on split/duplicate |
| HIGH-10 | 555db42 — MediaBinWindow O(n²) → O(n) |
| HIGH-11 | dba164a — Keyframe insertion O(n) binary-search-based |
| HIGH-12 | f5357e2 — PNG file size validation |
| HIGH-14 | (verified in code) — FFmpegDecoder now validates and clamps frame number (FFmpegDecoder.cpp:223-226, 261-268) |
| HIGH-15 | (superseded by CRIT-01 fix) — `isFull()` still racy to `push()` at FrameRingBuffer.cpp:16 but impact is a dropped frame, not corruption; acceptable per push contract |
| HIGH-17 | 519218f — PropertyWindow static widget state leak fixed |
| HIGH-18 | 5b8789f — `m_engine{nullptr}` initialized in MediaBinWindow |

---

## Medium Priority Issues

### Confirmed Fixed (7)

| ID | Fixed In |
|----|----------|
| MED-01 | e54c650 — Transform `mutable` removed |
| MED-04 | 354744b — TimelineTrack clips kept sorted |
| MED-08 | ad80ce1 — Frame duration uses integer arithmetic |
| MED-09 | 6c22ba9 — Premultiply alpha rounding corrected |
| MED-19 | dba164a — Keyframe lookup uses binary search |
| MED-20 | 78732ae — Timeline `m_playbackState` atomic |
| MED-22 | 5ef66e4 — MappingWindow dynamic surface naming |

### Still Open / Unverified (~20)

Not individually re-verified since **2026-04-19** — treat these as leads to
re-check against current code, not ground truth. The original list (MED-02, MED-03, MED-05, MED-06, MED-07, MED-10–18, MED-21, MED-23–27) is largely still applicable. Highlights of what matters most for Phase B:

- **MED-05** (Engine.cpp) — Three separate maps for per-clip data. Fragmentation; consolidate into a single per-clip struct. Touches Phase B Engine decomposition.
- ~~**MED-13** (D3D12Renderer.cpp:561-577) — `moveToNextFrame()` has INFINITE GPU wait. Real hang risk on device loss; pair with Phase A crash-recovery work.~~ **Fixed 2026-05-08 (commit d92fd13, Phase A2 of #42)** — replaced `WaitForSingleObject(INFINITE)` with a 2-second timeout that delegates to `handleDeviceLost` on timeout/failure. The three INFINITE waits in `D3D12Renderer::waitForGpu()` (copy/show/editor drains) were bounded the same way in commit `2e003d3` (2026-06-03) — the last app-level unbounded GPU wait in the renderer.
- **MED-23** (OutputsWindow.cpp:112-127, renamed from MappingWindow in ADR-0021 M4) — UI selection state mixed with domain. Phase B UI/domain split should address.
- **MED-03** (VideoTexture.hpp:30-32) — Dangling `currentFrame` pointer risk. Audit ownership before Phase C output work.

---

## Low Priority Issues

### Confirmed Fixed (3)

| ID | Fixed In |
|----|----------|
| LOW-07 | 7e2e011 — FrameNumber sentinel uses proper max |
| LOW-09 | 8e3c748 — Expansion state cleared for invalid entities |
| LOW-14 | 5835577 (incidentally) — `MAX_COMPOSE_TARGETS` constant added, heap layout documented |

### Still Open

Remaining LOW-* items (LOW-01–06, LOW-08, LOW-10–13, LOW-15) largely still apply. Low impact; address opportunistically during Phase B refactors.

---

## New Issues Found During Verification

Not in the original review, surfaced while writing this update:

| ID | File:Line | Severity | Details |
|----|-----------|----------|---------|
| NEW-01 | HAPDecoder.cpp:20,46,67,90,109,127 | ~~High~~ **Fixed (Phase C.9, ADR-0002; re-verified 2026-07-11)** | ~~6 `TODO` blocks spanning every method. The entire decoder is a scaffolded stub.~~ Decoder fully implemented — see HIGH-13 entry above for the current state and residual stubs. |
| NEW-02 | Engine.cpp:91-92 | Low | Commented-out `Transport` class — dead code. Either implement or delete. |
| NEW-03 | Engine.cpp | Low | 4 `TODO` comments for unfinished integration points. |
| NEW-04 | OutputManager.cpp | ~~Medium~~ **Fixed (Phase C #1, 2026-04-20)** | OutputManager now drives physical displays. Per-output swap chains on `IRenderer`; `renderOutputs()` fans the selected Screen's compose target to each enabled Physical output with InputRegion UV cropping. Mapping-surface warping + soft edges deferred to Phase C #2. |
| NEW-05 | TestSystem.hpp | Medium | Pure skeleton. Phase A plan calls for replacing with a real integration test harness. |
| NEW-06 | D3D12Renderer device-removed handling | High | **Partially fixed — detection complete, recovery pending.** Phase A2 (#42, commit d92fd13): `handleDeviceLost` calls `GetDeviceRemovedReason()`, stores HRESULT in `m_deviceLostReason`, Engine posts `bus::DeviceLost` on R2D once and exits. Phase B (#42, 2026-05-08, ADR-0014): `handleDeviceLost` now always runs on the show thread (show thread owns all D3D12 Present calls); `m_deviceLostPosted` plain-bool is safe on the show thread (single writer). The three INFINITE waits in `D3D12Renderer::waitForGpu()` were bounded in commit `2e003d3` (2026-06-03) — the last app-level unbounded GPU wait. **This did NOT fix the integration-suite shutdown hang**: investigation (2026-06-03) showed that hang is dominated by driver-level COM release (`D3D12Device::shutdown` → command-queue/device `Reset`) on a GPU wedged by sustained back-to-back test stress (4× `DXGI_ERROR_DEVICE_REMOVED` in one `-j1` run), which application-level timeouts cannot bound. **Now split into two tracked cards**: #69 (test-isolation — stop wedging the GPU in CI) and #70 (device-loss recovery — release/recreate device, re-provision GPU resources, resync threads; survive a wedge). |
| NEW-07 | AnimationSystem.cpp / PlaybackTimeAuthority.cpp | ~~High~~ **Fixed (2026-05-11)** | **AnimationSystem editor-stall freeze.** Animated clip properties (opacity, transform, rotation, scale) used to freeze on the projector output during editor stalls because `AnimationSystem::update` only ticked from `Engine::update`. **Resolution**: per [`docs/design/animation-snapshot-bake.md`](../design/animation-snapshot-bake.md), `bus::ClipCatalogEntry` now carries `position`/`rotation`/`scale` plus a `tracks` vector (snapshot of `AnimatedProperties.tracks`). `PlaybackTimeAuthority::buildSceneSnapshot` bakes them on the editor thread; the show-side `buildRenderFrame` re-evaluates tracks at the current Timeline frame (already show-safe) via `applyBakedAnimation`, overriding `ClipRenderState::transformMatrix` / `opacity` for animated clips. Editor-side `AnimationSystem::update` still runs as belt-and-suspenders for the PropertyWindow / TimelineWidget UI surfaces that read `Transform` / `MediaLayer` directly. Evaluator math lives in `src/director/PlaybackTimeAuthority.cpp` anon namespace and must stay in sync with `KeyframeTrack::evaluate` in `include/entity/components/AnimatedProperties.hpp`. |
| NEW-08 | SectionScheduler.cpp / Engine.cpp | ~~Medium~~ **Fixed (2026-05-20); Phase G refinement (2026-05-21)** | **SectionScheduler editor-stall freeze.** `SectionScheduler::tick` used to be the sole break-crossing detector and only fired from `Engine::update`, so during editor stalls breaks fired late and continuation phase froze. **Resolution** (per [`docs/design/section-scheduler-snapshot-bake.md`](../design/section-scheduler-snapshot-bake.md), with two divergences noted there): break-crossing *detection* moved to the show thread (`Engine::showThreadMain`, the `SectionDetect` zone) — it runs every show frame regardless of editor health, snaps + pauses the playhead, raises `Timeline::sectionAtBreak()`, and posts an R2D `bus::SectionBreakDetected`. The editor *applies* the crossing via the new `SectionScheduler::handleBreakAt` from `Engine::drainRendererToDirector` (seeds `ClipPlaybackPhase`, raises the scheduler latch). Crossing detection was removed from `tick()` entirely (single detector, no dual-detector race). Continuation phase is re-derived show-side from the wall-clock anchor (`ClipPlaybackPhase::continuationStartTimeNs/SeedFrames`, baked into `bus::ClipCatalogEntry`) in `mapToMediaFrameFromCatalog`, so Loop/PingPong clips keep cycling at a parked break during a stall. `go()` recomputes the phase from the anchor before snapshotting tail-hold frames. **Phase G (2026-05-21)**: continuation anchor now set via `PlaybackTimeAuthority::rateNow()` instead of raw `steady_clock`, so editor-side seeding and show-side re-derivation share the same clock domain (audio crystal when `AudioRateSource` is active). `mapToMediaFrameFromCatalog` receives `nowNs` from `buildRenderFrame`, which snapshots `rateNow()*1e9` once per render frame. |
| NEW-09 | tests/integration/ | ~~Low~~ **Fixed (2026-07-03, issue #74)** | **No regression test for editor-stall fallback.** Closed by issue #74 alongside the fallback's registry-free rewrite (ADR-0014 amendment): `integration_decode_stall_fallback` stalls the editor 1.5 s mid-playback and asserts decode targets kept advancing (`AssertFrameCached` at a frame only reachable via the fallback) and audio didn't seek-storm on the handoff (`AssertAudioWorkerSeekCountAtMost`); `integration_load_during_playback` is the crash-class repro (LoadProject mid-playback — pre-#74 the show-thread fallback iterated registry views while load destroyed them). **Tracy note (2026-05-10):** A baseline .tracy capture can serve as a secondary reference: if the fallback breaks, `FrameMarkNamed("Show")` intervals stop advancing during a simulated stall. |
| NEW-11 | PlaybackPresenter.cpp / DecodeSystem.cpp / AudioSystem.cpp | ~~High~~ **Fixed (2026-07-03, issue #74)** | **Worker-map races.** `PlaybackPresenter::present` called `DecodeSystem::getWorker()` on the show thread every frame against an `unordered_map` the editor thread mutated (create/retire/reap) with zero synchronization — UB on rehash/erase, independent of stalls. Same pattern inside both systems' show-thread fallback re-entry. Fixed by a `TracyLockable` worker-map mutex in both systems (`getWorker` returns a `shared_ptr` copied under the lock; joins/mixer-unregister happen outside it — leaf-lock rules documented in the headers), plus deletion of dead cross-thread fields (`DecodeWorker::playbackMode`/`totalMediaFrames` write-only; `AudioDecodeWorker::playbackMode` → atomic; `AudioSystem::m_lastExpectedSample` map → per-worker atomics). |
| NEW-10 | D3D12Renderer.cpp / Engine.cpp | ~~Medium~~ **Fixed (2026-05-23)** | **Video texture slot leak.** `freeVideoTextureSlot` existed but was only ever called by `TextSystem::onTextLayerDestroyed`. Clip-allocated `VideoTexture` slots were never freed on clip deletion, so the pool leaked until process exit. Surfaced when `stress_16screen_progressive` required bumping `MAX_VIDEO_TEXTURE_SLOTS` from 16 → 256 to avoid exhausting the pool. **Fix**: added `Engine::onVideoTextureDestroyed` (mirrors `onModelDestroyed` shape) — connected in `Engine::initialize` via `m_registry.on_destroy<VideoTexture>()`, disconnected in `Engine::shutdown` before `m_rendererService.reset()`. The handler calls `IRenderer::scheduleVideoTextureSlotFree(slot)`, which on D3D12Renderer pushes the slot into `m_deferredVideoTextureFrees` (under a mutex). The show thread drains the queue at the top of `beginShowFrame` after the show fence wait, calling `TextureUploader::freeSlot` — non-blocking on the editor thread, GPU-safe on drain. Integration test: `scripts/integration/video_texture_slot_leak.json`. |
| NEW-12 | TextureUploader.cpp / D3D12Renderer.cpp / PlaybackTimeAuthority.cpp | ~~High~~ **Fixed (2026-07-09, issue #90)** | **Video-texture slot reuse against a stale cached snapshot.** The show thread caches a `SceneSnapshot` across ticks; the editor deletes clip A (`scheduleVideoTextureSlotFree(S)`) and a replacement clip B first-fits the same slot index while the cached snapshot still maps A→S. A show tick in that window uploaded A's cached frames into B's slot (and could draw B's texture as A's). #89's retiring flags + `m_slotsFreedThisTick` defend only the *same-tick* case; this is the *cross-tick* stale-snapshot case. Also closed a genuine data race the header admitted: editor-side `prepareTexture`→`ensureTexture` recreated a slot's ComPtrs while show-thread `upload`/`recordDirectCopy` read them with no lock. **Fix**: `TextureUploader::Slot` carries an `std::atomic<uint32_t> generation` bumped once per free→realloc cycle in `freeSlot`; `upload`/`recordDirectCopy` take `m_slotMutex` around their whole body and reject (returning false, bumping `m_staleGenerationSkips`) any call whose captured `expectedGeneration` no longer matches. The generation is stamped on `VideoTexture` at allocation, threaded through `ResourcesProvisioned` → `ClipCatalogEntry` → `ClipRenderState` → `ContentLayerSnapshot`, and enforced at both the upload path (`PlaybackPresenter`) and the draw path (`resolveTextureHandle` / `TextureRef::video(slot, gen)`). Integration test: `scripts/integration/video_texture_slot_reuse_stale_snapshot.json` (+ `AssertVideoTextureStaleGenerationSkips`). |
| NEW-13 | D3D12Renderer.cpp / Engine.cpp / OutputManager.cpp | ~~High~~ **Fixed (2026-07-10, issue #91)** | **waitForGpu idle contract ignored at 13 destroy-after-drain sites + shutdown's discarded drain.** `waitForGpu()` returns false on an abandoned drain (healthy device starved past the watchdog — the loaded-WARP CI regime), but 13 pre-existing callers discarded the return and `Reset()` resources potentially still referenced by in-flight command lists (resize, shutdown, output windows, capture paths, stage/OCIO recreates). shutdown()'s promised spurious-latch drain also never ran: `waitForGpu`'s bare-flag early-out returned before draining. **Fix**: drain body extracted to `drainGpuQueues(drainOnSpuriousLatch)` (shutdown drains past a spurious latch; confirmed removal aborts); `[[nodiscard]] waitForGpu` + `gpuIdleForDestroy()` helper enforce triage at every site — defer-and-retry where a loop exists (Engine deferred-resize retry ≤120 frames; OutputManager `m_pendingWindowDestroys` retried each show tick; `destroyOutputWindow` returns bool), `return false` on capture paths. **Deliberately NOT shipped**: #91 also flagged a show-fence pacing window after floored drain signals (per-ring-slot values duplicated across slots; `GetCompletedValue()` sits above them post-drain so `beginShowFrame`'s gate can pass early). A strictly-monotonic signal migration was implemented and then REVERTED during validation: real-hardware A/B runs (`stress_8screen_progressive`, GUI) revealed a PRE-EXISTING probabilistic DEVICE_HUNG on this scenario — hang rates 3/4 at pre-#91 `a746ab0`, 2/5 at #91 Phases 1-3, 5/5 with the monotonic migration (samples too small to attribute rate differences; the migration is withheld out of conservatism, preserved on branch `p91-phase4-monotonic` with its upload-recycle stamp lift). Fence-breadcrumb forensics localize the wedge to ~2 frames after the editor thread's post-load drain pair (deferred `resize` + `ensureStageTarget`, both of which drained identically pre-#91) and the first post-resize ImGui frames — consistent with the device-hung-2026-06 ImGui reuse-gate UAF class via drain-inflated editor-fence completed values bypassing `moveToNextFrame`'s stale per-slot wait targets. The pre-existing hang + pacing-window rework are tracked as a follow-up issue (see #91 close-out); DRED masks the hang (serialization heisenbug), headless/WARP never reproduces it. **Update 2026-12-23 (#131, #81):** the fence defects are fixed; the hang itself is not proven fixed. Each frame fence is now signaled only by its own loop (`FrameFenceRing`) and drains use `m_drainFence`. The July monotonic branch did not rule fences out: it never wrote the drain-raised signal value back to the slot, so the slot's next wait was already met. Checked with a temporary independent witness fence and the GPU held 100 ms after each drain (headless WARP, 8-screen scenario): the old code reused a slot the GPU was still using on 3/162 editor and 80/196 show frames, the first two frames after a drain; the new code on 0/403. On the RTX 5090 (driver 32.0.16.2101) the old build no longer hangs either: 0/6 old, 0/6 new, so the hardware A/B says nothing about the July hang (driver 32.0.15.9595). |

---

## Recommended Next Actions (Phase A)

1. Gate `HAPDecoder` in the factory (return `NotImplemented` instead of constructing stub) — addresses HIGH-13 / NEW-01.
2. Add D3D12 device-removed recovery path — addresses NEW-06 and MED-13.
3. Audit remaining MED-03 / MED-05 before Phase B decomposition touches those files.
4. Delete `TestSystem.hpp` skeleton; replace with integration test harness — addresses NEW-05.
5. Either delete dormant mapped constant buffer or keep it documented — CRIT-04 stays latent either way, but the code is cleaner if deleted.

---

## Maintenance Notes

- When adding a new issue, use the next available number in its severity tier (don't renumber existing).
- When fixing an issue, include the ID in the commit message (`Fix HIGH-XX: ...`) so future audits can grep the log.
- Re-verify this doc whenever the last re-verification date is >3 months old. Stale bug lists are worse than no bug lists — they mislead both humans and AI assistants.
