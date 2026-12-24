#pragma once

#include <glm/glm.hpp>
#include <glm/gtc/matrix_transform.hpp>

#include <algorithm>
#include <cmath>
#include <optional>
#include <vector>

/**
 * From a world point to a pixel of a projector's framebuffer (ADR-0011).
 *
 * The solver fits this, the output draws with it and the calibration window
 * previews it. They must agree, or calibration points don't land; so none of it
 * is written anywhere else.
 */
namespace entity::calibration {

/** Pitch (X), yaw (Y), roll (Z) in degrees, applied as Ry * Rx * Rz like every
 *  other object on the stage. The projector looks along -Z, +Y is up. */
inline glm::mat4 projectorRotation(const glm::vec3& eulerDeg) {
    glm::mat4 r(1.0f);
    r = glm::rotate(r, glm::radians(eulerDeg.y), glm::vec3(0.0f, 1.0f, 0.0f));
    r = glm::rotate(r, glm::radians(eulerDeg.x), glm::vec3(1.0f, 0.0f, 0.0f));
    r = glm::rotate(r, glm::radians(eulerDeg.z), glm::vec3(0.0f, 0.0f, 1.0f));
    return r;
}

inline glm::mat4 projectorViewProjection(const glm::vec3& position, const glm::vec3& eulerDeg,
                                         float fovDeg, float aspect, float nearClip,
                                         float farClip) {
    // The inverse of a rotation is its transpose.
    const glm::mat4 view = glm::translate(glm::transpose(projectorRotation(eulerDeg)), -position);
    return glm::perspective(glm::radians(fovDeg), aspect, nearClip, farClip) * view;
}

/**
 * Project files before v32 stored a roll that the output and the solver turned the
 * other way round, and by an amount that depended on the pitch. This is the roll
 * that puts the same picture on the wall.
 */
inline float rollFromBeforeV32(float pitchDeg, float rollDeg) {
    const float roll = glm::radians(rollDeg);
    const float c    = std::cos(glm::radians(pitchDeg));
    // Tilted past the vertical, the old one's right-hand side changed over.
    return glm::degrees(-std::atan2(std::copysign(1.0f, c) * std::sin(roll), std::cos(roll) * c));
}

/** Radial lens distortion (Brown-Conrady, two terms). T: the solver fits in double. */
template <class T>
struct Lens {
    using Vec2 = glm::vec<2, T>;

    // Half size of the image at distance 1. The lens is round there; NDC is not,
    // unless the output is square.
    Vec2 halfSize{T(1)};
    T    k1{0};
    T    k2{0};

    Lens() = default;
    Lens(T fovDeg, T aspect, T k1_, T k2_)
        : halfSize(aspect * std::tan(glm::radians(fovDeg) * T(0.5)),
                   std::tan(glm::radians(fovDeg) * T(0.5))),
          k1(k1_), k2(k2_) {}

    Vec2 distort(const Vec2& ndc) const {
        const Vec2 p  = ndc * halfSize;
        const T    r2 = glm::dot(p, p);
        return ndc * (T(1) + k1 * r2 + k2 * r2 * r2);
    }
};

/** Framebuffer UV: [0,1], origin top left. */
template <class T>
glm::vec<2, T> ndcToUv(const glm::vec<2, T>& ndc) {
    return {(ndc.x + T(1)) * T(0.5), (T(1) - ndc.y) * T(0.5)};
}
template <class T>
glm::vec<2, T> uvToNdc(const glm::vec<2, T>& uv) {
    return {uv.x * T(2) - T(1), T(1) - uv.y * T(2)};
}

/** Nothing if the point is behind the projector. */
template <class T>
std::optional<glm::vec<2, T>> projectToUv(const glm::mat4& viewProjection, const glm::vec3& world,
                                          const Lens<T>& lens) {
    const glm::vec4 clip = viewProjection * glm::vec4(world, 1.0f);
    if (clip.w < 1e-5f) return std::nullopt;
    return ndcToUv(lens.distort({T(clip.x) / T(clip.w), T(clip.y) / T(clip.w)}));
}

/**
 * "Warp to Points": moves the picture so that every calibration point lands where
 * the operator put it, whatever the solver left over. Between points a thin-plate
 * spline carries the shifts on smoothly (#38). It takes six points to say something
 * sensible; with fewer, or if they give no spline (two in one place), the shifts are
 * blended by inverse square distance.
 */
class ResidualWarp {
public:
    ResidualWarp() = default;

    /** Points with a `worldPos[3]` and a measured `projectorUV[2]`. */
    template <class Points>
    ResidualWarp(const glm::mat4& viewProjection, const Lens<float>& lens, const Points& points) {
        m_samples.reserve(points.size());
        for (const auto& p : points) {
            const auto uv = projectToUv(
                viewProjection, glm::vec3(p.worldPos[0], p.worldPos[1], p.worldPos[2]), lens);
            if (uv) {
                m_samples.push_back({*uv, glm::vec2(p.projectorUV[0], p.projectorUV[1]) - *uv});
            }
        }
        if (lens.halfSize.y > 0.0f) m_aspect = lens.halfSize.x / lens.halfSize.y;
        for (const Sample& s : m_samples) m_most = std::max(m_most, 1.5f * glm::length(s.shift));
        if (m_samples.size() >= 6) solveSpline();
    }

    bool empty() const { return m_samples.empty(); }
    bool isSpline() const { return !m_spline.empty(); }

    glm::vec2 apply(const glm::vec2& uv) const {
        if (isSpline()) {
            // Away from the points it goes on in a straight line, and points close
            // together say little about the direction.
            const glm::vec2 shift = spline(uv);
            const float     size  = glm::length(shift);
            return uv + (size > m_most ? shift * (m_most / size) : shift);
        }
        glm::vec2 shift(0.0f);
        float     weights = 0.0f;
        for (const Sample& s : m_samples) {
            const glm::vec2 d     = uv - s.predicted;
            const float     dist2 = glm::dot(d, d);
            if (dist2 < 1e-8f) return uv + s.shift;  // on the point: exactly
            const float w = 1.0f / (dist2 + 1e-6f);
            shift += s.shift * w;
            weights += w;
        }
        return weights < 1e-6f ? uv : uv + shift / weights;
    }

private:
    struct Sample {
        glm::vec2 predicted;
        glm::vec2 shift;
    };
    std::vector<Sample> m_samples;

    static float kernel(float dist2) { return dist2 > 0.0f ? dist2 * std::log(dist2) : 0.0f; }
    float dist2(const glm::vec2& a, const glm::vec2& b) const {
        const glm::vec2 d((a.x - b.x) * m_aspect, a.y - b.y);
        return glm::dot(d, d);
    }
    glm::vec2 spline(const glm::vec2& uv) const {
        const std::size_t n = m_samples.size();
        glm::vec2 shift = m_spline[n] + m_spline[n + 1] * uv.x + m_spline[n + 2] * uv.y;
        for (std::size_t i = 0; i < n; ++i) {
            shift += m_spline[i] * kernel(dist2(uv, m_samples[i].predicted));
        }
        return shift;
    }
    void solveSpline();  // CalibrationSolver.cpp

    std::vector<glm::vec2> m_spline;  // a weight per sample, then 1, x and y
    float                  m_most{0.0f};  // the furthest it moves anything
    float                  m_aspect{1.0f};
};

}  // namespace entity::calibration
