#pragma once
// SPDX-License-Identifier: GPL-3.0-or-later WITH Plugin-Linking-Exception
#include "entity/calibration/ProjectorProjection.hpp"
#include "entity/render/IRenderer.hpp"

#include <algorithm>
#include <glm/glm.hpp>
#include <vector>

namespace entity {

// What a projector has to draw so that a screen's picture lands on the screen:
// triangles in the projector's framebuffer, for IRenderer::drawMeshTriangles.
//
// `w` goes along, so the texture is mapped with perspective. The lens and the
// warp bend straight edges, which a triangle can't: edges longer than 50 pixels
// are halved until they are shorter (#37). Whether an edge is halved depends on
// that edge only, so the triangles on both sides agree and no gap opens.
class ProjectorMesh {
public:
    ProjectorMesh(const calibration::Lens<float>& lens, const calibration::ResidualWarp& warp,
                  const glm::vec2& outputPixels)
        : m_lens(lens), m_warp(warp), m_pixels(outputPixels),
          m_bends(lens.k1 != 0.0f || lens.k2 != 0.0f || !warp.empty()) {}

    struct Corner {
        glm::vec4 clip;
        glm::vec2 uv;
        glm::vec2 ndc{0.0f};
    };
    /** `clip`: the view-projection times the world position. */
    Corner corner(const glm::vec4& clip, const glm::vec2& uv) const {
        Corner c{clip, uv};
        if (clip.w < kNearest) return c;
        c.ndc = m_lens.distort(glm::vec2(clip) / clip.w);
        if (!m_warp.empty()) {
            c.ndc = calibration::uvToNdc(m_warp.apply(calibration::ndcToUv(c.ndc)));
        }
        return c;
    }

    /** Counter-clockwise is the front; the back is only drawn if `bothSides`. */
    void add(std::vector<ProjectedVertex>& out, const Corner& a, const Corner& b, const Corner& c,
             bool bothSides = false, int depth = 0) const {
        if (a.clip.w < kNearest || b.clip.w < kNearest || c.clip.w < kNearest) return;
        const auto outside = [&](auto coordinate) {
            const float lo = std::min({coordinate(a), coordinate(b), coordinate(c)});
            const float hi = std::max({coordinate(a), coordinate(b), coordinate(c)});
            return lo > kMargin || hi < -kMargin;
        };
        if (outside([](const Corner& p) { return p.ndc.x; }) ||
            outside([](const Corner& p) { return p.ndc.y; })) {
            return;
        }
        if (m_bends && depth < 8) {
            const bool ab = isLong(a, b), bc = isLong(b, c), ca = isLong(c, a);
            const auto next = [&](const Corner& p, const Corner& q, const Corner& r) {
                add(out, p, q, r, bothSides, depth + 1);
            };
            if (ab && bc && ca) {
                const Corner d = middle(a, b), e = middle(b, c), f = middle(c, a);
                next(a, d, f); next(d, b, e); next(f, e, c); next(d, e, f);
                return;
            }
            // One long edge at a time; the rest follows in the next round.
            if (ab) { const Corner d = middle(a, b); next(a, d, c); next(d, b, c); return; }
            if (bc) { const Corner d = middle(b, c); next(b, d, a); next(d, c, a); return; }
            if (ca) { const Corner d = middle(c, a); next(c, d, b); next(d, a, b); return; }
        }
        const glm::vec2 u = b.ndc - a.ndc, v = c.ndc - a.ndc;
        if (!bothSides && u.x * v.y - u.y * v.x <= 0.0f) return;
        for (const Corner* p : {&a, &b, &c}) out.push_back({p->ndc, p->clip.w, p->uv});
    }

private:
    static constexpr float kNearest = 1e-4f;
    static constexpr float kMargin  = 1.2f;  // a bent edge can reach back in

    bool isLong(const Corner& a, const Corner& b) const {
        const glm::vec2 d = (b.ndc - a.ndc) * 0.5f * m_pixels;
        return glm::dot(d, d) > 50.0f * 50.0f;
    }
    Corner middle(const Corner& a, const Corner& b) const {
        return corner((a.clip + b.clip) * 0.5f, (a.uv + b.uv) * 0.5f);
    }

    const calibration::Lens<float>&  m_lens;
    const calibration::ResidualWarp& m_warp;
    glm::vec2                        m_pixels;
    bool                             m_bends;
};

}  // namespace entity
