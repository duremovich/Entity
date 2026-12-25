#include "entity/systems/CompositorSystem.hpp"
#include "entity/profile/Tracy.hpp"
#include "entity/bus/Serialization.hpp"
#include "entity/render/IRenderer.hpp"
#include "entity/renderer/PlaybackPresenter.hpp"
#include "entity/components/OutputSurface.hpp"
#include "entity/components/Screen.hpp"

#include <glm/glm.hpp>
#include <glm/gtc/matrix_transform.hpp>
#include <glm/gtc/type_ptr.hpp>
#include <algorithm>
#include <cmath>
#include <vector>
#include <iostream>

namespace entity {

CompositorSystem::CompositorSystem(IRenderer* renderer, bus::IMessageTransport* transport)
    : m_transport(transport)
    , m_renderer(renderer)
{
    m_poolBackend.renderer = renderer;
}

void CompositorSystem::initialize(entt::registry& registry) {
    std::cout << "CompositorSystem initialized" << std::endl;
}

void CompositorSystem::update(bus::RenderFrame& rf,
                               entt::registry& registry,
                               float deltaTime) {
    ZoneScopedN("CompositorSystem::update");
    if (!m_renderer || !m_renderer->isInitialized()) {
        return;
    }
    (void)registry;  // Show thread: registry untouched (ADR-0014).
    (void)deltaTime;

    m_targets.beginTick();
    // The editor may need a while to publish the scene.
    if (m_takeExpected.exchange(false)) m_targets.allowJumps(300);
    compose(rf);
}

void CompositorSystem::updatePreview(bus::RenderFrame& rf) {
    ZoneScopedN("CompositorSystem::updatePreview");
    if (!m_renderer || !m_renderer->isInitialized()) return;

    for (auto& screen : rf.screens) {
        const std::uint32_t longest = std::max(screen.width, screen.height);
        const std::uint32_t by      = (longest + 959) / 960;
        if (by > 1) {
            screen.width  = std::max(16u, screen.width / by);
            screen.height = std::max(16u, screen.height / by);
        }
    }
    m_previewing  = true;
    m_previewMade = 0;
    // For layers and effects of the show that aren't up yet.
    constexpr std::uint32_t kLeaveFree = 12;
    m_targets.beginGuest(kLeaveFree);
    // The screens first: without one there is no picture, without a layer only a part is
    // missing. From the back, because the registry lists the newest first.
    for (auto screen = rf.screens.rbegin(); screen != rf.screens.rend(); ++screen) {
        if (screen->visible && mayMake(screen->entity)) ensureScreenRenderTarget(*screen);
    }
    compose(rf);
    m_previewHasRoom = m_targets.endGuest();
    m_previewing     = false;

    std::lock_guard<LockableBase(std::mutex)> lock(m_previewMutex);
    m_previewSlots.clear();
    for (const auto& screen : rf.screens) {
        if (screen.renderTargetValid) m_previewSlots[screen.entity] = screen.renderTargetSlot;
    }
}

void CompositorSystem::clearPreview() {
    std::lock_guard<LockableBase(std::mutex)> lock(m_previewMutex);
    m_previewSlots.clear();
    m_previewHasRoom = true;
}

std::uint32_t CompositorSystem::previewSlot(std::uint64_t screen) const {
    std::lock_guard<LockableBase(std::mutex)> lock(m_previewMutex);
    const auto it = m_previewSlots.find(screen);
    return it != m_previewSlots.end() ? it->second : UINT32_MAX;
}

void CompositorSystem::compose(bus::RenderFrame& rf) {
    // The slots in the snapshot are the editor's copies: not filled in yet for a
    // new layer, and possibly someone else's (see ComposeTargetPool). Replace them
    // with ours before anything here or in OutputManager uses them.
    m_editorSlots.clear();
    for (const auto& gl : rf.generativeLayers) {
        if (gl.renderTargetSlot >= 0) {
            m_editorSlots[gl.entity] = static_cast<std::uint32_t>(gl.renderTargetSlot);
        }
    }
    for (auto& screen : rf.screens) {
        if (screen.renderTargetValid) m_editorSlots[screen.entity] = screen.renderTargetSlot;
        screen.renderTargetSlot  = m_targets.keep(owner(screen.entity));
        screen.renderTargetValid = screen.renderTargetSlot != UINT32_MAX;
    }
    const auto setLayerSource = [&rf](std::uint64_t entity, std::uint32_t slot) {
        for (auto& cl : rf.contentLayers) {
            if (cl.entity == entity &&
                cl.sourceKind == bus::ContentLayerSnapshot::SourceKind::Compose) {
                cl.sourceSlot = (slot == UINT32_MAX) ? -1 : static_cast<std::int32_t>(slot);
            }
        }
    };

    // ------------------------------------------------------------------
    // PASS 1 — Render each active generative layer's procedural content
    // into its own compose target (allocated lazily). After this pass
    // every generative layer has a usable TextureRef::compose(slot) the
    // PASS 2 unified composite loop can blit onto a screen.
    //
    // ECS contract: kind dispatch by composition (the presence of
    // MunchersGameState on the snapshot's wire-side `Kind` enum is the
    // discriminator). Adding a new generative kind = new case here.
    // ------------------------------------------------------------------
    {
        ZoneScopedN("Compositor::pass1_generative");
        // The opacity it is drawn with in PASS 2. The one in the layer's own
        // snapshot is what is stored: keyframes and remote control replace it. One
        // that waits for GO at a break is drawn, so that its target is there.
        const auto isDrawn = [&rf](std::uint64_t entity) {
            return std::any_of(rf.contentLayers.begin(), rf.contentLayers.end(),
                               [&](const bus::ContentLayerSnapshot& cl) {
                                   return cl.entity == entity && cl.opacity > 0.0f;
                               });
        };
        for (const auto& gl : rf.generativeLayers) {
            if (!isDrawn(gl.entity) || !mayMake(gl.entity)) {
                m_targets.keep(owner(gl.entity));
                setLayerSource(gl.entity, UINT32_MAX);  // not drawn this tick
                continue;
            }
            const std::uint32_t slot = ensureGenerativeRenderTarget(gl);
            setLayerSource(gl.entity, slot);
            if (slot == UINT32_MAX) continue;
            if (gl.kind == bus::GenerativeLayerSnapshot::Kind::Precomp) continue;  // PASS 1.6

            m_renderer->beginComposeTarget(slot, /*transparent=*/true);
            // Caller draws into the layer's RT in layer-local NDC; the
            // UV-space transform travels separately on the matching
            // ContentLayerSnapshot and is applied in PASS 2.
            switch (gl.kind) {
                case bus::GenerativeLayerSnapshot::Kind::Muncher:
                    drawMuncherPlayfield(gl, 1.0f);
                    break;
                case bus::GenerativeLayerSnapshot::Kind::Text:
                    drawTextLayer(gl, 1.0f);
                    break;
                case bus::GenerativeLayerSnapshot::Kind::Precomp:
                    break;
                case bus::GenerativeLayerSnapshot::Kind::Solid:
                    // Flat fill: one fullscreen quad in the layer's own RT.
                    // Layer opacity/blend apply in PASS 2 like any layer.
                    m_renderer->drawColoredQuad(
                        glm::mat4(1.0f),
                        glm::vec4(gl.solidColor[0], gl.solidColor[1],
                                  gl.solidColor[2], gl.solidColor[3]),
                        1.0f);
                    break;
            }
            m_renderer->endComposeTarget();
        }
    }

    // ------------------------------------------------------------------
    // PASS 1.5 — Per-layer effect chains (DAG executor). The editor bake
    // ships each layer's effects pre-sorted in topological order with
    // per-node `inputs` resolved (index of producing effect, -1 = layer
    // source, -2 = unconnected), so this loop executes a straight-line
    // plan: acquire a scratch RT per node, draw, release intermediates at
    // their last use. The final node's RT is published to
    // `ContentLayerSnapshot::postEffectsSlot` (held until next update()'s
    // ComposeTargetPool::beginTick), which PASS 2 prefers over sourceSlot. Legacy
    // payloads with no `inputs` synthesize the linear prev-feeds-next
    // chain. Kind-blind: identical for Video and Compose sources.
    // ------------------------------------------------------------------
    {
        ZoneScopedN("Compositor::pass1_5_effects");

        // Layers inside precomps first: PASS 1.6 needs them for its picture.
        for (auto& cl : rf.contentLayers) {
            if (cl.precompTarget != UINT64_MAX) runEffectChain(cl);
        }

        // PASS 1.6 — draw each precomp instance from its layers.
        drawPrecomps(rf);

        for (auto& cl : rf.contentLayers) {
            if (cl.precompTarget == UINT64_MAX) runEffectChain(cl);
        }

        [[maybe_unused]] const auto poolSize =
            static_cast<std::int64_t>(m_targets.slotCount());
        TracyPlot("Compose target pool", poolSize);
    }

    // ------------------------------------------------------------------
    // PASS 2 — For each visible screen, composite every content layer
    // targeting it. One uniform draw path for every kind: bind the
    // layer's texture (Video slot for clips, Compose slot for
    // generatives), apply its UV-space transform, apply opacity ×
    // section-fade, submit via drawTexturedQuad. No kind dispatch in the
    // per-entry loop — that's the whole point of the unification.
    // ------------------------------------------------------------------
    {
        ZoneScopedN("Compositor::pass2_screens");
        for (auto& screenSnap : rf.screens) {
            if (!screenSnap.visible || !mayMake(screenSnap.entity)) continue;

            const std::uint32_t screenSlot = ensureScreenRenderTarget(screenSnap);
            screenSnap.renderTargetSlot  = screenSlot;
            screenSnap.renderTargetValid = screenSlot != UINT32_MAX;
            if (screenSlot == UINT32_MAX) continue;

            const std::uint64_t screenId = screenSnap.entity;
            m_renderer->beginComposeTarget(screenSlot, /*transparent=*/false);

            // rf.contentLayers is pre-sorted by zOrder ascending in
            // PlaybackTimeAuthority::buildRenderFrame.
            //
            // Route lookup per ADR-0021 M3. `routes` is the canonical
            // destination list (Plane A). For Tiled mode a layer can match
            // a single screen via multiple routes — each its own UV crop —
            // so we collect all matches and emit one drawTexturedQuad per
            // match below. `targetScreen` (the deprecated single-field
            // alias) is honored as a one-route fallback for any payload
            // that predates ADR-0021's route list.
            for (const auto& cl : rf.contentLayers) {
                if (cl.precompTarget != UINT64_MAX) continue;  // drawn in PASS 1.6
                static constexpr bus::ContentLayerRoute kAliasRoute{
                    UINT64_MAX, {0.0f, 0.0f, 1.0f, 1.0f}};
                std::array<const bus::ContentLayerRoute*, 8> matchedRoutes{};
                size_t matchedCount = 0;
                if (!cl.routes.empty()) {
                    for (const auto& r : cl.routes) {
                        if (r.screen == UINT64_MAX || r.screen == screenId) {
                            if (matchedCount < matchedRoutes.size()) {
                                matchedRoutes[matchedCount++] = &r;
                            }
                        }
                    }
                } else if (cl.targetScreen == UINT64_MAX || cl.targetScreen == screenId) {
                    matchedRoutes[matchedCount++] = &kAliasRoute;
                }
                if (matchedCount == 0) continue;

                std::array<glm::vec4, 8> crops{};
                for (size_t mi = 0; mi < matchedCount; ++mi) {
                    const auto& uv = matchedRoutes[mi]->uvRect;
                    crops[mi] = {uv[0], uv[1], uv[2], uv[3]};
                }
                drawLayer(cl, {crops.data(), matchedCount}, QuadSource::Target::Screen);
            }

            m_renderer->endComposeTarget();
        }
    }
}

// Runs a layer's effects and leaves the result in cl.postEffectsSlot.
void CompositorSystem::runEffectChain(bus::ContentLayerSnapshot& cl) {
    if (cl.effects.empty()) return;

    // Enabled steps in emitted order. New bakes emit enabled-only;
    // legacy payloads may interleave disabled entries — drop them
    // and remap effectsOutputIndex accordingly.
    std::vector<const bus::EffectSnapshot*> steps;
    std::vector<int> emittedToStep(cl.effects.size(), -1);
    for (std::size_t i = 0; i < cl.effects.size(); ++i) {
        if (!cl.effects[i].enabled) continue;
        emittedToStep[i] = static_cast<int>(steps.size());
        steps.push_back(&cl.effects[i]);
    }
    if (steps.empty()) return;

    // Input-not-ready gate: if ANY step consumes the layer source
    // (input -1 — not just the first; a DAG can route the source
    // into a later combiner socket) while the source texture
    // doesn't exist yet, skip the whole chain this frame. Running
    // it would substitute the black fallback for the source and
    // flash wrong content on clip start/seek; skipping lets PASS 2
    // fall back exactly like the no-effects path. Legacy payloads
    // (empty inputs) imply the first step reads the source.
    if (cl.sourceSlot < 0) {
        bool consumesSource = false;
        for (const auto* fx : steps) {
            if (fx->inputs.empty()) {
                if (fx->inputCount > 0 && fx == steps.front()) {
                    consumesSource = true;  // legacy linear head
                    break;
                }
                continue;
            }
            for (std::int32_t in : fx->inputs) {
                if (in == -1) { consumesSource = true; break; }
            }
            if (consumesSource) break;
        }
        if (consumesSource) return;
    }

    // Size effect RTs from the layer's source content dims (clip
    // media size / generative render size) so effects run in
    // content space before the UV transform. 0 = unknown →
    // 1920x1080 fallback; 4096 ceiling bounds pool pressure.
    std::uint32_t rtW =
        std::clamp(cl.sourceWidth  ? cl.sourceWidth  : 1920u, 16u, 4096u);
    std::uint32_t rtH =
        std::clamp(cl.sourceHeight ? cl.sourceHeight : 1080u, 16u, 4096u);
    if (m_previewing && cl.sourceSlot >= 0 &&
        cl.sourceKind == bus::ContentLayerSnapshot::SourceKind::Compose) {
        // Its target follows a new size late (ComposeTargetPool::guestResize), and a
        // scratch target for each size on the way would fill the pool.
        const auto slot = static_cast<std::uint32_t>(cl.sourceSlot);
        rtW = std::clamp(m_renderer->getComposeTargetWidth(slot), 16u, 4096u);
        rtH = std::clamp(m_renderer->getComposeTargetHeight(slot), 16u, 4096u);
    }

    const int stepCount = static_cast<int>(steps.size());

    // Output step: remap the emitted-index outputIndex; -1 or
    // unmapped (legacy / disabled output node) = last step.
    int outputStep = stepCount - 1;
    if (cl.effectsOutputIndex >= 0 &&
        cl.effectsOutputIndex < static_cast<int>(emittedToStep.size()) &&
        emittedToStep[static_cast<std::size_t>(cl.effectsOutputIndex)] >= 0) {
        outputStep = emittedToStep[static_cast<std::size_t>(cl.effectsOutputIndex)];
    }

    // Per-step resolved inputs (every texture socket, up to 4).
    // Legacy payloads (empty inputs) = linear prev-feeds-next.
    constexpr int kMaxEffectInputs = 4;
    auto inputsOf = [&](int stepIdx, int (&out)[kMaxEffectInputs]) -> int {
        const auto& fx = *steps[static_cast<std::size_t>(stepIdx)];
        const int nIn = std::min<int>(fx.inputCount, kMaxEffectInputs);
        for (int s = 0; s < nIn; ++s) {
            int resolved = -2;
            if (s < static_cast<int>(fx.inputs.size())) {
                // Wire indices address the emitted vector — remap.
                const std::int32_t in = fx.inputs[static_cast<std::size_t>(s)];
                if (in < 0) {
                    resolved = static_cast<int>(in);
                } else if (in < static_cast<std::int32_t>(emittedToStep.size())) {
                    resolved = emittedToStep[static_cast<std::size_t>(in)];
                }
            } else if (s == 0 && fx.inputs.empty()) {
                resolved = stepIdx == 0 ? -1 : stepIdx - 1;  // legacy linear
            }
            out[s] = resolved;
        }
        return nIn;
    };

    // Liveness: last step index that reads each step's output —
    // across every input socket, not just the first.
    std::vector<int> lastUse(static_cast<std::size_t>(stepCount), -1);
    for (int i = 0; i < stepCount; ++i) {
        int ins[kMaxEffectInputs];
        const int n = inputsOf(i, ins);
        for (int s = 0; s < n; ++s) {
            if (ins[s] >= 0) lastUse[static_cast<std::size_t>(ins[s])] = i;
        }
    }
    lastUse[static_cast<std::size_t>(outputStep)] = stepCount;  // held past the loop

    // Compose sources (generative/solid RTs) were written by PASS 1
    // THIS frame — sample the write sub, not the one-frame-old
    // stable sub.
    if (awaitsFirstFrame(cl)) return;
    TextureRef sourceRef =
        (cl.sourceSlot < 0) ? TextureRef::invalid()
        : (cl.sourceKind == bus::ContentLayerSnapshot::SourceKind::Video)
            ? TextureRef::video(static_cast<std::uint32_t>(cl.sourceSlot),
                                cl.sourceGeneration)  // #90 draw guard
            : TextureRef::composeWrite(static_cast<std::uint32_t>(cl.sourceSlot));

    // Effects expect premultiplied kLayerColorSpace input. Generative
    // targets already are; a video texture may be YCoCg (HAP Q),
    // display-encoded (PNG) or straight-alpha (HAP Alpha), so decode
    // it into a scratch target first. Plain video skips this pass.
    std::uint32_t decodedSource = UINT32_MAX;
    if (cl.sourceKind == bus::ContentLayerSnapshot::SourceKind::Video &&
        cl.sourceSlot >= 0 && m_playbackPresenter) {
        bool readsSource = false;
        for (int i = 0; i < stepCount && !readsSource; ++i) {
            int ins[kMaxEffectInputs];
            const int n = inputsOf(i, ins);
            for (int s = 0; s < n; ++s) readsSource |= (ins[s] == -1);
        }
        const auto& d = m_playbackPresenter->displayState(
            static_cast<entt::entity>(cl.entity));
        const bool needsDecode =
            d.colorSpace != TextureColorSpace::Linear || !d.premultiplied ||
            (!d.ocioColorSpace.empty() && d.ocioColorSpace != kLayerColorSpace);
        if (readsSource && needsDecode) {
            decodedSource = m_targets.acquireScratch(rtW, rtH);
            if (decodedSource == UINT32_MAX) return;  // PASS 2 draws the raw source
            QuadSource src;
            src.colorSpace     = d.colorSpace;
            src.ocioColorSpace = d.ocioColorSpace;
            src.premultiplied  = d.premultiplied;
            src.target         = QuadSource::Target::Layer;
            m_renderer->beginComposeTarget(decodedSource, /*transparent=*/true);
            const bool drew = m_renderer->drawTexturedQuad(
                sourceRef, glm::mat4(1.0f), 1.0f, BlendMode::Normal, src);
            m_renderer->endComposeTarget();
            if (!drew) {
                m_targets.releaseScratch(decodedSource);
                return;
            }
            sourceRef = TextureRef::composeWrite(decodedSource);
        }
    }

    std::vector<std::uint32_t> results(
        static_cast<std::size_t>(stepCount), UINT32_MAX);
    bool aborted = false;
    for (int i = 0; i < stepCount && !aborted; ++i) {
        const auto& fx = *steps[static_cast<std::size_t>(i)];

        int ins[kMaxEffectInputs];
        const int nIn = inputsOf(i, ins);
        TextureRef inputRefs[kMaxEffectInputs] = {
            TextureRef::invalid(), TextureRef::invalid(),
            TextureRef::invalid(), TextureRef::invalid()};
        for (int s = 0; s < nIn; ++s) {
            if (ins[s] == -1) {
                inputRefs[s] = sourceRef;
            } else if (ins[s] >= 0 &&
                       results[static_cast<std::size_t>(ins[s])] != UINT32_MAX) {
                // Intra-frame chain read — MUST be the write sub.
                // The stable sub is last frame's content, and a
                // scratch slot reused within this frame would hand
                // us a different node's output entirely.
                inputRefs[s] = TextureRef::composeWrite(
                    results[static_cast<std::size_t>(ins[s])]);
            }
            // -2 (generator / unconnected) stays invalid — the
            // renderer binds the black fallback.
        }

        const std::uint32_t out = m_targets.acquireScratch(rtW, rtH);
        if (out == UINT32_MAX) {
            // Pool exhausted — abandon this layer's chain; PASS 2
            // falls back to the raw source.
            aborted = true;
            break;
        }
        results[static_cast<std::size_t>(i)] = out;

        m_renderer->beginComposeTarget(out, /*transparent=*/true);
        const bool drew = m_renderer->drawEffectPass(
            inputRefs,
            static_cast<std::size_t>(std::max(nIn, 1)),
            fx.kindIdHash,
            fx.paramBlob.data(),
            fx.paramBlob.size(),
            rtW, rtH);
        m_renderer->endComposeTarget();
        if (!drew) {
            // The pass skipped (input mid-recreate under the #90
            // generation guard, PSO missing/failed) and the
            // scratch RT holds only its clear. Publishing it
            // would hard-cut the layer to black — abort instead
            // so PASS 2 falls back to the raw source this frame.
            aborted = true;
            break;
        }

        // Recycle intermediates whose last consumer just ran (the
        // output step's lastUse is past the loop, so it survives).
        for (int j = 0; j <= i; ++j) {
            if (lastUse[static_cast<std::size_t>(j)] == i &&
                results[static_cast<std::size_t>(j)] != UINT32_MAX) {
                m_targets.releaseScratch(results[static_cast<std::size_t>(j)]);
            }
        }
    }

    if (decodedSource != UINT32_MAX) m_targets.releaseScratch(decodedSource);

    if (!aborted &&
        results[static_cast<std::size_t>(outputStep)] != UINT32_MAX) {
        cl.postEffectsSlot = static_cast<std::int32_t>(
            results[static_cast<std::size_t>(outputStep)]);
    } else {
        // Free anything acquired before the abort.
        for (std::uint32_t slot : results) {
            if (slot != UINT32_MAX) m_targets.releaseScratch(slot);
        }
    }
}

void CompositorSystem::drawPrecomps(bus::RenderFrame& rf) {
    ZoneScopedN("Compositor::pass1_6_precomps");
    for (const auto& instance : rf.contentLayers) {
        if (instance.sourceSlot < 0 ||
            std::none_of(rf.generativeLayers.begin(), rf.generativeLayers.end(),
                         [&](const bus::GenerativeLayerSnapshot& gl) {
                             return gl.entity == instance.entity &&
                                    gl.kind == bus::GenerativeLayerSnapshot::Kind::Precomp;
                         })) {
            continue;
        }
        m_renderer->beginComposeTarget(static_cast<std::uint32_t>(instance.sourceSlot),
                                       /*transparent=*/true);
        for (const auto& cl : rf.contentLayers) {  // sorted by zOrder
            if (cl.precompTarget != instance.entity) continue;
            static constexpr glm::vec4 kWhole{0.0f, 0.0f, 1.0f, 1.0f};
            drawLayer(cl, {&kWhole, 1}, QuadSource::Target::Layer);
        }
        m_renderer->endComposeTarget();
    }
}

// The clip's texture exists before its first frame does, and an empty BC1 one is
// opaque black.
bool CompositorSystem::awaitsFirstFrame(const bus::ContentLayerSnapshot& cl) const {
    if (cl.sourceKind != bus::ContentLayerSnapshot::SourceKind::Video || !m_playbackPresenter) {
        return false;
    }
    const auto& d = m_playbackPresenter->displayState(static_cast<entt::entity>(cl.entity));
    return d.lastUploadedFrame == INVALID_FRAME || d.slot != cl.sourceSlot ||
           d.slotGeneration != cl.sourceGeneration;
}

// Draws a layer into the current target, once per crop of its picture.
void CompositorSystem::drawLayer(const bus::ContentLayerSnapshot& cl,
                                 std::span<const glm::vec4> crops, QuadSource::Target target) {
    const float drawOpacity = cl.opacity * cl.sectionFadeMultiplier;
    if (drawOpacity <= 0.0f || awaitsFirstFrame(cl)) return;

    glm::mat4 transformMatrix;
    std::memcpy(glm::value_ptr(transformMatrix),
                cl.transformMatrix.data(),
                sizeof(float) * 16);

    // Bind the right texture pool by source kind. Bad / unready
    // slots produce TextureRef::invalid() → drawTexturedQuad
    // drops the call silently.
    TextureRef tex = TextureRef::invalid();
    QuadSource source;  // defaults fit every compose-target source
    source.target = target;
    // If PASS 1.5 produced a post-effects RT, PASS 2 reads
    // from it (always Compose, linear) — via the write sub,
    // since the chain rendered it THIS frame and scratch slots
    // recycle across frames. Otherwise fall back to the
    // layer's source slot resolved by sourceKind.
    if (cl.postEffectsSlot >= 0) {
        tex = TextureRef::composeWrite(
            static_cast<uint32_t>(cl.postEffectsSlot));
    } else if (cl.sourceSlot >= 0) {
        switch (cl.sourceKind) {
            case bus::ContentLayerSnapshot::SourceKind::Video:
                tex = m_renderer->getVideoTexture(
                    static_cast<uint32_t>(cl.sourceSlot));
                // #90 F1: getVideoTexture returns a skip-generation
                // ref; stamp the snapshot's captured generation so
                // resolveTextureHandle rejects the draw if the slot
                // was freed + reassigned since the bake (the common
                // no-effects clip path — without this, only the
                // effect-chain input at PASS 1.5 was guarded).
                tex.generation = cl.sourceGeneration;
                if (m_playbackPresenter) {
                    const auto& d = m_playbackPresenter->displayState(
                        static_cast<entt::entity>(cl.entity));
                    source.colorSpace     = d.colorSpace;
                    source.ocioColorSpace = d.ocioColorSpace;
                    source.premultiplied  = d.premultiplied;
                }
                break;
            case bus::ContentLayerSnapshot::SourceKind::Compose:
                // Drawn in PASS 1 of this tick.
                if (cl.sourceSlot >= 0) {
                    tex = TextureRef::composeWrite(
                        static_cast<uint32_t>(cl.sourceSlot));
                }
                // Generative RT is written in linear-light, no OCIO.
                break;
        }
    }

    if (tex.valid()) {
        // ADR-0021 M3: emit one draw per matched route. The
        // texture, transform, opacity, blend, and OCIO are
        // layer-wide; only `uvRect` differs per route. For
        // Direct mode there's exactly one matched route with
        // identity uvRect — pixel-identical to pre-M3 behavior.
        // For Tiled, each route's uvRect crops the source to a
        // different sub-region of the same screen.
        for (const glm::vec4& uvRect : crops) {
            m_renderer->drawTexturedQuad(tex, transformMatrix, drawOpacity,
                                         static_cast<BlendMode>(cl.blendMode),
                                         source, uvRect);
        }
        return;
    }

    // Compose-source with no texture = PASS 1 hasn't rendered
    // this frame yet (RT allocation pending the R2D ack). Skip.
}

void CompositorSystem::drawMuncherPlayfield(const bus::GenerativeLayerSnapshot& gl,
                                             float drawOpacity) {
    // Draws in LAYER-LOCAL NDC into the generative layer's own compose
    // target (allocated in PASS 1). The layer's UV-space Transform is
    // applied in PASS 2 by drawTexturedQuad when this RT is blitted onto
    // the target screen — this function does not see the layer transform.

    // Helper: build a translate+scale matrix for a quad at normalized
    // image-coords (x, y) ∈ [0, 1] (origin top-left, Y-down) with NDC
    // half-extent `halfSize`. Converts to NDC (-1..1, Y-up). Unit quad is
    // 2 NDC units wide, so the resulting quad covers `2 * halfSize`
    // fraction of the layer's render target.
    auto quadXf = [](float x, float y, float halfSize) {
        const float ndcX = x * 2.0f - 1.0f;
        const float ndcY = 1.0f - y * 2.0f;
        return glm::translate(glm::mat4(1.0f), glm::vec3(ndcX, ndcY, 0.0f)) *
               glm::scale(glm::mat4(1.0f), glm::vec3(halfSize, halfSize, 1.0f));
    };

    // 1) Playfield background fills the entire layer RT.
    const glm::vec4 bgColor(0.05f, 0.05f, 0.09f, 1.0f);
    m_renderer->drawColoredQuad(glm::mat4(1.0f), bgColor, drawOpacity);

    // 2) Maze walls — dark blue quads on every wall cell. Drawn before
    //    pellets / actors so the corridors visually "carve out" the maze.
    constexpr int   kGrid       = 16;
    constexpr float kCellSize   = 1.0f / static_cast<float>(kGrid);
    constexpr float kWallHalf   = kCellSize * 0.5f;
    const glm::vec4 wallColor(0.18f, 0.22f, 0.55f, 1.0f);
    for (int cy = 0; cy < kGrid; ++cy) {
        for (int cx = 0; cx < kGrid; ++cx) {
            const int idx = cy * kGrid + cx;
            if ((gl.muncher_wallBits[idx / 64] >> (idx % 64)) & 1ull) {
                const float px = (static_cast<float>(cx) + 0.5f) * kCellSize;
                const float py = (static_cast<float>(cy) + 0.5f) * kCellSize;
                m_renderer->drawColoredQuad(quadXf(px, py, kWallHalf),
                                             wallColor, drawOpacity);
            }
        }
    }

    // 3) Pellets — tiny pale quads on walkable cells with bits set.
    constexpr float kPelletHalf = 0.006f;
    const glm::vec4 pelletColor(0.95f, 0.95f, 0.80f, 1.0f);
    for (int cy = 0; cy < kGrid; ++cy) {
        for (int cx = 0; cx < kGrid; ++cx) {
            const int idx = cy * kGrid + cx;
            if ((gl.muncher_pelletBits[idx / 64] >> (idx % 64)) & 1ull) {
                const float px = (static_cast<float>(cx) + 0.5f) * kCellSize;
                const float py = (static_cast<float>(cy) + 0.5f) * kCellSize;
                m_renderer->drawColoredQuad(quadXf(px, py, kPelletHalf),
                                             pelletColor, drawOpacity);
            }
        }
    }

    // 4) Ghosts — three colored quads. Sized to fit inside a cell so
    //    the wall collision in GenerativeSystem (kGhostHalfPlay) matches
    //    the visual.
    constexpr float kGhostHalf = 0.020f;
    constexpr glm::vec4 ghostPalette[3] = {
        glm::vec4(0.95f, 0.35f, 0.40f, 1.0f),  // crimson
        glm::vec4(0.35f, 0.85f, 0.95f, 1.0f),  // cyan
        glm::vec4(0.95f, 0.75f, 0.95f, 1.0f),  // pink
    };
    for (int gi = 0; gi < 3; ++gi) {
        const float gx = gl.muncher_ghosts[gi * 2 + 0];
        const float gy = gl.muncher_ghosts[gi * 2 + 1];
        m_renderer->drawColoredQuad(quadXf(gx, gy, kGhostHalf),
                                     ghostPalette[gi], drawOpacity);
    }

    // 5) Muncher. Yellow square with a chomp brightness pulse. Half-size
    //    matches kMuncherHalfPlay in GenerativeSystem so wall collision
    //    aligns with the visual hitbox.
    constexpr float kMuncherHalf = 0.022f;
    const float chomp = 0.85f + 0.15f *
        std::sin(static_cast<float>(gl.muncher_simFrame) * 0.20f);
    const glm::vec4 muncherColor(chomp, chomp * 0.85f, 0.10f, 1.0f);
    m_renderer->drawColoredQuad(quadXf(gl.muncher_x, gl.muncher_y, kMuncherHalf),
                                 muncherColor, drawOpacity);

    // 6) Lives HUD — N tiny yellow squares along the top edge. Reads
    //    1.0=outside-top so they sit above the maze on a 16×16 grid
    //    that uses [0, 1] for the maze interior. Render at y=0.015 so
    //    they hug the top edge inside the compose target.
    constexpr float kLifeHalf = 0.010f;
    const glm::vec4 lifeColor(0.95f, 0.85f, 0.20f, 1.0f);
    const int liveCount = static_cast<int>(gl.muncher_lives);
    for (int i = 0; i < liveCount; ++i) {
        const float lx = 0.03f + 0.025f * static_cast<float>(i);
        const float ly = 0.015f;
        m_renderer->drawColoredQuad(quadXf(lx, ly, kLifeHalf),
                                     lifeColor, drawOpacity);
    }
}


void CompositorSystem::shutdown(entt::registry& registry) {
    std::cout << "CompositorSystem shutdown" << std::endl;
}

std::uint32_t CompositorSystem::ensureGenerativeRenderTarget(
    const bus::GenerativeLayerSnapshot& gl) {
    // Size from the layer's authored render-target dims (mirrored onto the
    // snapshot from GenerativeLayer::renderWidth/Height). Clamp: 16 floor
    // guards degenerate authored values, 4096 ceiling bounds pool pressure.
    const uint32_t width  = std::clamp(gl.renderWidth,  16u, 4096u);
    const uint32_t height = std::clamp(gl.renderHeight, 16u, 4096u);
    const std::uint32_t slot = m_targets.acquire(owner(gl.entity), width, height);
    if (needsAck(gl.entity, slot)) {
        bus::GenerativeLayerRenderTargetAllocated reply{};
        reply.entity = gl.entity;
        reply.slot   = slot;
        reply.width  = width;
        reply.height = height;
        m_transport->send(bus::Direction::R2D, bus::serialize(bus::Message{reply}));
    }
    return slot;
}

std::uint32_t CompositorSystem::ensureScreenRenderTarget(const bus::ScreenSnapshot& screenSnap) {
    const std::uint32_t slot =
        m_targets.acquire(owner(screenSnap.entity), screenSnap.width, screenSnap.height);
    if (needsAck(screenSnap.entity, slot)) {
        bus::ScreenRenderTargetAllocated reply{};
        reply.entity = screenSnap.entity;
        reply.slot   = slot;
        reply.width  = screenSnap.width;
        reply.height = screenSnap.height;
        m_transport->send(bus::Direction::R2D, bus::serialize(bus::Message{reply}));
    }
    return slot;
}

bool CompositorSystem::needsAck(std::uint64_t entity, std::uint32_t slot) {
    if (m_previewing) return false;
    if (slot == UINT32_MAX) {
        if (!m_poolExhaustedLogged) {
            std::cerr << "[Compositor] No render target left for entity " << entity
                      << ": all " << IRenderer::MAX_COMPOSE_TARGETS
                      << " are in use (logged once)" << std::endl;
            m_poolExhaustedLogged = true;
        }
        return false;
    }
    if (!m_transport) return false;
    const auto it = m_editorSlots.find(entity);
    if (it != m_editorSlots.end() && it->second == slot) {
        m_lastAck.erase(entity);
        return false;
    }
    // The editor drops the ack if the layer was removed at that moment, and an
    // undo can bring it back before we notice. Repeat it now and then.
    return m_lastAck[entity]++ % 30 == 0;
}


// renderOutputSurfaces was removed in issue #74: zero callers, and it read
// OutputSurface registry views from show-side code (ADR-0014 violation).

void CompositorSystem::drawTextLayer(const bus::GenerativeLayerSnapshot& gl,
                                     float drawOpacity) {
    // Text has already been rasterized into a video-pool slot by TextSystem
    // on the editor thread. We just blit it into the active compose target.
    if (gl.textTextureSlot < 0) return;
    // #90 F2: carry the captured generation so resolveTextureHandle rejects the
    // draw if this text slot was freed + reassigned to a clip since the bake.
    const auto ref = TextureRef::video(static_cast<std::uint32_t>(gl.textTextureSlot),
                                       gl.textTextureGeneration);
    // TextRasterizer output is premultiplied (the QuadSource default).
    QuadSource source;
    source.target = QuadSource::Target::Layer;
    m_renderer->drawTexturedQuad(ref, glm::mat4(1.0f), drawOpacity,
                                 BlendMode::Normal, source);
}

} // namespace entity
