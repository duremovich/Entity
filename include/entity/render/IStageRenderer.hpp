#pragma once

#include <glm/glm.hpp>

#include <cstdint>
#include <vector>

namespace entity {

struct MeshVertex;

/**
 * What the editor's 3D stage view needs from the GPU backend: model meshes and one
 * offscreen target to draw them into (IRenderer::stageRenderer). Editor thread only
 * (ADR-0014).
 */
class IStageRenderer {
public:
    virtual ~IStageRenderer() = default;

    // -- Meshes. A slot stands for a vertex and an index buffer. --

    /** UINT32_MAX on failure. */
    virtual uint32_t uploadMeshImmediate(const std::vector<MeshVertex>& vertices,
                                         const std::vector<uint32_t>&   indices) = 0;
    /** The slot is freed once nothing in flight can use it. */
    virtual void     scheduleMeshSlotFree(uint32_t slot) = 0;
    /** The 16:9 quad of screens without a model. UINT32_MAX before the first
     *  ensureStageTarget(). */
    virtual uint32_t getDefaultScreenMeshSlot() const = 0;
    /** Successful uploads so far. */
    virtual uint64_t getMeshUploadCount() const = 0;

    // -- One pass per frame: ensure, begin, camera, draws, end, de-premultiply. --

    /** Makes or resizes the target. Returns an ImTextureID, null on failure. */
    virtual void* ensureStageTarget(uint32_t width, uint32_t height) = 0;
    virtual void  beginStageTarget() = 0;
    virtual void  setStageCamera(const glm::mat4& viewProj) = 0;
    /**
     * @param renderMode     0 = textured, 1 = matte
     * @param textureSrvSlot from getComposeTargetStableSrvSlot()
     * @param transparent    doesn't write depth; draw those last, back to front
     */
    virtual void  drawStageMesh(uint32_t meshSlot, const glm::mat4& model, const glm::vec4& tint,
                                uint32_t renderMode, uint32_t textureSrvSlot,
                                bool transparent = false) = 0;
    virtual void  endStageTarget() = 0;
    /** ImGui blends straight alpha; the target is premultiplied. */
    virtual void  applyStageDePremul() = 0;

    /** The last finished picture of a screen, to use in drawStageMesh(). The show
     *  thread may be drawing the next one. UINT32_MAX if there is none yet. */
    virtual uint32_t getComposeTargetStableSrvSlot(uint32_t composeSlot) const = 0;
};

}  // namespace entity
