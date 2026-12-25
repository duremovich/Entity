#pragma once

#include "entity/profile/Tracy.hpp"

#include "System.hpp"
#include "entity/bus/IMessageTransport.hpp"
#include "entity/bus/Message.hpp"
#include "entity/core/Types.hpp"
#include "entity/render/ComposeTargetPool.hpp"
#include "entity/render/IRenderer.hpp"
#include <entt/entt.hpp>
#include <glm/glm.hpp>
#include <cstdint>
#include <atomic>
#include <mutex>
#include <span>
#include <unordered_map>
#include <vector>

namespace entity {

// Forward declarations
class Timeline;
class PlaybackPresenter;

/**
 * CompositorSystem - Renders visible layers to screen
 *
 * Queries entities with Transform and MediaLayer components,
 * sorts by z-order, and issues draw calls through the IRenderer interface.
 *
 * Timeline-aware: Only renders clips that are active at the current frame.
 * Supports multi-layer compositing with alpha blending.
 */
class CompositorSystem : public System {
public:
    explicit CompositorSystem(IRenderer* renderer, bus::IMessageTransport* transport = nullptr);

    void setTransport(bus::IMessageTransport* transport) { m_transport = transport; }
    void setDebugLogging(bool enabled) { m_debugLogging = enabled; }
    void setPlaybackPresenter(PlaybackPresenter* p) { m_playbackPresenter = p; }

    void initialize(entt::registry& registry) override;
    // Base-class override — satisfies System interface; Engine calls the
    // RenderFrame overload below directly.
    void update(entt::registry& registry, float deltaTime) override {}
    // Primary render path: walks rf.activeClips instead of the registry.
    // Registry is touched only for VideoTexture colorSpace reads and
    // OutputSurface calibration data — both read-only. Screen enumeration
    // uses rf.screens (the snapshot); ensureScreenRenderTarget writes are
    // replaced by ScreenRenderTargetAllocated R2D replies (Stage 4).
    //
    // rf is non-const: the compose-target slots of screens and layers are
    // replaced by the pool's (OutputManager reads them afterwards), and PASS 1.5
    // sets each ContentLayerSnapshot's `postEffectsSlot` before PASS 2 reads it.
    void update(bus::RenderFrame& rf, entt::registry& registry, float deltaTime);
    /** Draws the screens of `rf` once more, for the editor only (ADR-0031): into targets
     *  of their own, smaller, after update(). It gets what the show leaves. */
    void updatePreview(bus::RenderFrame& rf);
    void clearPreview();
    // Any thread, before the first frame of what was taken.
    void expectTake() { m_takeExpected = true; }
    /** False: the show needs so many targets that parts of it are missing. Any thread. */
    bool previewHasRoom() const { return m_previewHasRoom.load(); }
    /** Its target for a screen, UINT32_MAX = none yet. Any thread. */
    std::uint32_t previewSlot(std::uint64_t screen) const;

    void shutdown(entt::registry& registry) override;
    const char* getName() const override { return "CompositorSystem"; }

    // Allocate or resize a compose target for a screen. When a new slot is
    // allocated, posts a ScreenRenderTargetAllocated R2D reply so the editor
    // thread can write the slot back into the Screen component for the next
    // SceneSnapshot. Returns the slot ID (UINT32_MAX on failure).
    std::uint32_t ensureScreenRenderTarget(const bus::ScreenSnapshot& screenSnap);

    // Allocate or resize a compose target for a generative layer. Same R2D
    // ack pattern as ensureScreenRenderTarget — posts
    // GenerativeLayerRenderTargetAllocated when allocating. Returns the slot
    // ID (UINT32_MAX on failure). Called from PASS 1 of update().
    std::uint32_t ensureGenerativeRenderTarget(const bus::GenerativeLayerSnapshot& gl);

    // V1 Muncher render: dim playfield + walls + pellets + ghosts + Muncher.
    // Draws in LAYER-LOCAL NDC into the active compose target — caller is
    // expected to have called beginComposeTarget on the layer's own RT
    // already. PASS 2 applies the UV-space transform via drawTexturedQuad.
    void drawMuncherPlayfield(const bus::GenerativeLayerSnapshot& gl,
                              float drawOpacity);

    // Text layer render: blits the pre-rasterized video-pool texture
    // (uploaded by TextSystem on the editor thread) into the active
    // compose target. No-op if textTextureSlot < 0.
    void drawTextLayer(const bus::GenerativeLayerSnapshot& gl,
                       float drawOpacity);

private:
    void compose(bus::RenderFrame& rf);
    // Making a target takes about a millisecond, so the preview gets one per tick.
    bool mayMake(std::uint64_t entity) {
        return !m_previewing || m_targets.keep(owner(entity)) != UINT32_MAX || m_previewMade++ == 0;
    }
    // Who owns a target: the entity, or the preview of it.
    std::uint64_t owner(std::uint64_t entity) const {
        return m_previewing ? entity | (std::uint64_t{1} << 62) : entity;
    }

    void runEffectChain(bus::ContentLayerSnapshot& cl);
    void drawPrecomps(bus::RenderFrame& rf);
    bool awaitsFirstFrame(const bus::ContentLayerSnapshot& cl) const;
    void drawLayer(const bus::ContentLayerSnapshot& cl, std::span<const glm::vec4> crops,
                   QuadSource::Target target);

    // Should the editor be told about this slot now? Also reports an empty pool.
    bool needsAck(std::uint64_t entity, std::uint32_t slot);

    bus::IMessageTransport* m_transport{nullptr};
    IRenderer* m_renderer{nullptr};
    PlaybackPresenter* m_playbackPresenter{nullptr};
    bool m_debugLogging{false};

    struct PoolBackend final : ComposeTargetPool::Backend {
        IRenderer* renderer{nullptr};
        std::uint32_t create(std::uint32_t w, std::uint32_t h) override {
            return renderer->createComposeTarget(w, h);
        }
        bool resize(std::uint32_t slot, std::uint32_t w, std::uint32_t h) override {
            return renderer->resizeComposeTarget(slot, w, h);
        }
        void discard(std::uint32_t slot) override { renderer->discardComposeTarget(slot); }
    };

    // All show thread only (ADR-0014).
    PoolBackend       m_poolBackend;
    ComposeTargetPool m_targets{m_poolBackend, IRenderer::MAX_COMPOSE_TARGETS};
    bool              m_poolExhaustedLogged{false};
    std::unordered_map<std::uint64_t, std::uint32_t> m_editorSlots;  // slots the editor knows
    std::unordered_map<std::uint64_t, std::uint32_t> m_lastAck;      // ticks since the first ack

    bool               m_previewing{false};
    int                m_previewMade{0};  // targets made for it this tick
    std::atomic<bool>  m_previewHasRoom{true};
    std::atomic<bool>  m_takeExpected{false};
    mutable TracyLockable(std::mutex, m_previewMutex);
    std::unordered_map<std::uint64_t, std::uint32_t> m_previewSlots;  // guarded by it
};

} // namespace entity
