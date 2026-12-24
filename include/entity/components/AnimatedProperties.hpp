#pragma once

#include "../core/Types.hpp"
#include <vector>
#include <string>
#include <algorithm>
#include <cmath>
#include <optional>

namespace entity {

/**
 * Interpolation type for keyframes
 * Visual shapes in timeline:
 * - Linear: Diamond
 * - Step (Hold): Square
 * - EaseIn: Left hourglass, right diamond
 * - EaseOut: Left diamond, right hourglass
 * - EaseInOut: Full hourglass
 */
enum class InterpolationType {
    Linear,     // Linear interpolation between keyframes (diamond shape)
    Step,       // Instant change at keyframe - hold previous value (square shape)
    EaseIn,     // Ease in only - starts slow, ends linear (half hourglass left)
    EaseOut,    // Ease out only - starts linear, ends slow (half hourglass right)
    EaseInOut   // Smooth ease in/out - cubic bezier (full hourglass shape)
};

/**
 * Animatable property identifiers
 */
enum class AnimatableProperty {
    PositionX,
    PositionY,
    Rotation,      // Z rotation for 2D clips. Legacy: on OA layers this enum
                   // historically maps to Y-axis rotation. New OA work uses
                   // RotationZ explicitly. Don't reorder — wire-stable index.
    ScaleX,
    ScaleY,
    Opacity,
    // 3D axes for ObjectAnimationLayer. Appended in order — wire-stable indices.
    PositionZ,
    RotationX,
    RotationY,
    ScaleZ,
    RotationZ,     // Z-axis (roll) for OA layers. No-op on Clip's 2D branch.
    // Signal Output Layer. Appended last — wire-stable index (do not reorder).
    SignalValue,   // Scalar value keyframed on a SignalLayer arg track.
};

/**
 * Convert property enum to display string
 */
inline const char* getPropertyName(AnimatableProperty prop) {
    switch (prop) {
        case AnimatableProperty::PositionX: return "Position X";
        case AnimatableProperty::PositionY: return "Position Y";
        case AnimatableProperty::Rotation:  return "Rotation";
        case AnimatableProperty::ScaleX:    return "Scale X";
        case AnimatableProperty::ScaleY:    return "Scale Y";
        case AnimatableProperty::Opacity:   return "Opacity";
        case AnimatableProperty::PositionZ: return "Position Z";
        case AnimatableProperty::RotationX: return "Rotation X";
        case AnimatableProperty::RotationY: return "Rotation Y";
        case AnimatableProperty::ScaleZ:    return "Scale Z";
        case AnimatableProperty::RotationZ:    return "Rotation Z";
        case AnimatableProperty::SignalValue:  return "Signal Value";
        default: return "Unknown";
    }
}

/**
 * A single keyframe storing a value at a specific frame
 */
struct Keyframe {
    FrameNumber frame{0};           // Frame number (relative to clip start)
    float value{0.0f};              // Property value at this frame
    InterpolationType interpolation{InterpolationType::Linear};

    // Bezier control points for EaseInOut (normalized 0-1)
    float easeIn{0.42f};            // Control point for ease-in
    float easeOut{0.58f};           // Control point for ease-out

    bool operator<(const Keyframe& other) const {
        return frame < other.frame;
    }
    bool operator==(const Keyframe&) const = default;
};

/**
 * A track of keyframes for a single property
 */
struct KeyframeTrack {
    AnimatableProperty property{AnimatableProperty::PositionX};
    std::vector<Keyframe> keyframes;
    bool enabled{true};             // Track can be muted

    bool operator==(const KeyframeTrack&) const = default;

    /**
     * Add a keyframe, maintaining sorted order
     * Uses binary search for O(log n) insertion instead of O(n log n) sort
     *
     * `interp` is optional because this doubles as the update path for an
     * existing keyframe. A caller that only means to change the VALUE (every
     * value-drag in the UI) passes nullopt, and the keyframe's easing —
     * interpolation type plus both bezier handles — is left alone. Passing an
     * explicit type is the only way to overwrite the easing of a keyframe that
     * already exists; a brand-new keyframe defaults to Linear.
     */
    void addKeyframe(FrameNumber frame, float value,
                     std::optional<InterpolationType> interp = std::nullopt) {
        // Find insertion point using binary search
        auto it = std::lower_bound(keyframes.begin(), keyframes.end(), frame,
            [](const Keyframe& k, FrameNumber f) { return k.frame < f; });

        // Check if keyframe already exists at this frame
        if (it != keyframes.end() && it->frame == frame) {
            // Update existing keyframe. Easing survives a value-only edit.
            it->value = value;
            if (interp.has_value()) {
                it->interpolation = *interp;
            }
            return;
        }

        // Insert at correct position (maintains sorted order)
        keyframes.insert(it, Keyframe{frame, value,
                                      interp.value_or(InterpolationType::Linear)});
    }

    /**
     * Remove keyframe at frame
     * Uses binary search for O(log n) lookup
     */
    bool removeKeyframe(FrameNumber frame) {
        auto it = std::lower_bound(keyframes.begin(), keyframes.end(), frame,
            [](const Keyframe& k, FrameNumber f) { return k.frame < f; });

        if (it != keyframes.end() && it->frame == frame) {
            keyframes.erase(it);
            return true;
        }
        return false;
    }

    /**
     * Get keyframe at exact frame (or nullptr) - const version
     * Uses binary search for O(log n) lookup
     */
    const Keyframe* getKeyframeAt(FrameNumber frame) const {
        auto it = std::lower_bound(keyframes.begin(), keyframes.end(), frame,
            [](const Keyframe& k, FrameNumber f) { return k.frame < f; });

        if (it != keyframes.end() && it->frame == frame) {
            return &(*it);
        }
        return nullptr;
    }

    /**
     * Get keyframe at exact frame (or nullptr) - mutable version
     * Uses binary search for O(log n) lookup
     */
    Keyframe* getKeyframeAt(FrameNumber frame) {
        auto it = std::lower_bound(keyframes.begin(), keyframes.end(), frame,
            [](const Keyframe& k, FrameNumber f) { return k.frame < f; });

        if (it != keyframes.end() && it->frame == frame) {
            return &(*it);
        }
        return nullptr;
    }

    /**
     * Evaluate track at given frame with interpolation
     * Uses binary search for O(log n) keyframe lookup
     */
    float evaluate(FrameNumber frame) const {
        if (keyframes.empty()) {
            return getDefaultValue(property);
        }

        // Before first keyframe
        if (frame <= keyframes.front().frame) {
            return keyframes.front().value;
        }

        // After last keyframe
        if (frame >= keyframes.back().frame) {
            return keyframes.back().value;
        }

        // Find first keyframe >= frame using binary search
        auto it = std::lower_bound(keyframes.begin(), keyframes.end(), frame,
            [](const Keyframe& k, FrameNumber f) { return k.frame < f; });

        // If exact match, return value
        if (it != keyframes.end() && it->frame == frame) {
            return it->value;
        }

        // it points to first keyframe after frame, so interpolate between (it-1) and it
        if (it != keyframes.begin() && it != keyframes.end()) {
            const Keyframe& kf1 = *(it - 1);
            const Keyframe& kf2 = *it;

            // Calculate interpolation factor (0-1)
            float t = static_cast<float>(frame - kf1.frame) /
                      static_cast<float>(kf2.frame - kf1.frame);

            return interpolate(kf1, kf2, t);
        }

        return keyframes.back().value;
    }

    /**
     * Check if track has any keyframes
     */
    bool hasKeyframes() const {
        return !keyframes.empty();
    }

private:
    /**
     * Get default value for a property
     */
    static float getDefaultValue(AnimatableProperty prop) {
        switch (prop) {
            case AnimatableProperty::PositionX:
            case AnimatableProperty::PositionY:
            case AnimatableProperty::PositionZ:
            case AnimatableProperty::Rotation:
            case AnimatableProperty::RotationX:
            case AnimatableProperty::RotationY:
            case AnimatableProperty::RotationZ:
                return 0.0f;
            case AnimatableProperty::ScaleX:
            case AnimatableProperty::ScaleY:
            case AnimatableProperty::ScaleZ:
            case AnimatableProperty::Opacity:
                return 1.0f;
            default:
                return 0.0f;
        }
    }

public:
    /**
     * Interpolate between two keyframes
     * Note: Uses kf2's interpolation type (incoming behavior) - setting ease
     * on a keyframe affects how motion arrives at that keyframe.
     *
     * Public so the free-function evaluator at the bottom of this header —
     * used for hash-keyed effect-param tracks where the AnimatableProperty
     * enum doesn't apply — can share this math. AnimationSystem +
     * PlaybackTimeAuthority both go through that free function.
     */
    static float interpolate(const Keyframe& kf1, const Keyframe& kf2, float t) {
        // Step is special - check kf1 for hold behavior (hold until next keyframe)
        if (kf1.interpolation == InterpolationType::Step) {
            return kf1.value;
        }

        // Use kf2's interpolation type (incoming behavior)
        switch (kf2.interpolation) {
            case InterpolationType::Step:
                // If destination is step, use linear to arrive then hold
                return kf1.value + (kf2.value - kf1.value) * t;

            case InterpolationType::EaseIn: {
                // Ease in - starts slow, ends at full speed
                float easedT = t * t;
                return kf1.value + (kf2.value - kf1.value) * easedT;
            }

            case InterpolationType::EaseOut: {
                // Ease out - starts at full speed, ends slow
                float easedT = 1.0f - (1.0f - t) * (1.0f - t);
                return kf1.value + (kf2.value - kf1.value) * easedT;
            }

            case InterpolationType::EaseInOut: {
                // Cubic bezier easing (smooth ease in/out)
                t = cubicBezier(t, kf2.easeIn, kf2.easeOut);
                return kf1.value + (kf2.value - kf1.value) * t;
            }

            case InterpolationType::Linear:
            default:
                // Linear interpolation
                return kf1.value + (kf2.value - kf1.value) * t;
        }
    }

    /**
     * Cubic bezier easing function. Maps normalized time x -> eased progress y
     * along the curve with control points (0,0), (easeIn, 0), (easeOut, 1), (1,1)
     * — the same parameterization CSS cubic-bezier() and After Effects use.
     *
     * The handles only move the control points along X, so the curve is a
     * function of x and has to be inverted: solve x(u) = x for the bezier
     * parameter u, then evaluate y(u). Newton-Raphson converges in a handful of
     * iterations here because x(u) is monotonic for handles in [0,1].
     */
    static float cubicBezier(float x, float easeIn, float easeOut) {
        const float x1 = std::clamp(easeIn, 0.0f, 1.0f);
        const float x2 = std::clamp(easeOut, 0.0f, 1.0f);
        x = std::clamp(x, 0.0f, 1.0f);

        // x(u) and y(u) for P0=(0,0) P1=(x1,0) P2=(x2,1) P3=(1,1).
        auto bezierX = [x1, x2](float u) {
            const float mu = 1.0f - u;
            return 3.0f * mu * mu * u * x1
                 + 3.0f * mu * u  * u * x2
                 + u * u * u;
        };
        auto bezierY = [](float u) {
            const float mu = 1.0f - u;
            return 3.0f * mu * u * u + u * u * u;  // P1.y = 0, P2.y = P3.y = 1
        };
        auto bezierDx = [x1, x2](float u) {
            const float mu = 1.0f - u;
            return 3.0f * mu * mu * x1
                 + 6.0f * mu * u * (x2 - x1)
                 + 3.0f * u * u * (1.0f - x2);
        };

        // Newton-Raphson from u = x (a good seed for near-diagonal curves).
        float u = x;
        for (int i = 0; i < 8; ++i) {
            const float err = bezierX(u) - x;
            if (std::fabs(err) < 1e-5f) return bezierY(u);
            const float dx = bezierDx(u);
            if (std::fabs(dx) < 1e-6f) break;  // flat spot — fall through to bisection
            u = std::clamp(u - err / dx, 0.0f, 1.0f);
        }

        // Bisection fallback for the degenerate handles Newton can't crack
        // (e.g. easeIn = easeOut = 0, which makes dx vanish at u = 0).
        float lo = 0.0f, hi = 1.0f;
        u = x;
        for (int i = 0; i < 24; ++i) {
            const float xu = bezierX(u);
            if (std::fabs(xu - x) < 1e-5f) break;
            if (xu < x) lo = u; else hi = u;
            u = 0.5f * (lo + hi);
        }
        return bezierY(u);
    }
};

/**
 * Component that holds all animation tracks for an entity
 */
struct AnimatedProperties {
    std::vector<KeyframeTrack> tracks;

    /**
     * Get or create track for a property
     */
    KeyframeTrack& getOrCreateTrack(AnimatableProperty property) {
        for (auto& track : tracks) {
            if (track.property == property) {
                return track;
            }
        }

        // Create new track
        tracks.push_back({});
        tracks.back().property = property;
        return tracks.back();
    }

    /**
     * Get track for property (or nullptr if none)
     */
    KeyframeTrack* getTrack(AnimatableProperty property) {
        for (auto& track : tracks) {
            if (track.property == property) {
                return &track;
            }
        }
        return nullptr;
    }

    const KeyframeTrack* getTrack(AnimatableProperty property) const {
        for (const auto& track : tracks) {
            if (track.property == property) {
                return &track;
            }
        }
        return nullptr;
    }

    /**
     * Add a keyframe to a property track
     */
    void addKeyframe(AnimatableProperty property, FrameNumber frame, float value,
                     std::optional<InterpolationType> interp = std::nullopt) {
        getOrCreateTrack(property).addKeyframe(frame, value, interp);
    }

    /**
     * Evaluate a property at given frame
     * Returns default value if no keyframes exist
     */
    float evaluate(AnimatableProperty property, FrameNumber frame) const {
        const KeyframeTrack* track = getTrack(property);
        if (track && track->enabled && track->hasKeyframes()) {
            return track->evaluate(frame);
        }

        // Return default values
        switch (property) {
            case AnimatableProperty::ScaleX:
            case AnimatableProperty::ScaleY:
            case AnimatableProperty::ScaleZ:
            case AnimatableProperty::Opacity:
                return 1.0f;
            default:
                return 0.0f;
        }
    }

    /**
     * Check if any property has keyframes
     */
    bool hasAnyKeyframes() const {
        for (const auto& track : tracks) {
            if (track.hasKeyframes()) return true;
        }
        return false;
    }

    /**
     * Get total number of keyframes across all tracks
     */
    size_t getTotalKeyframeCount() const {
        size_t count = 0;
        for (const auto& track : tracks) {
            count += track.keyframes.size();
        }
        return count;
    }

    /**
     * Clear all keyframes from all tracks
     */
    void clearAll() {
        tracks.clear();
    }
};

/**
 * Evaluate an unkeyed Keyframe vector at a given frame. Same math as
 * KeyframeTrack::evaluate but without an AnimatableProperty default
 * lookup — caller passes the fallback value to use when the vector is
 * empty.
 *
 * Used by hash-keyed tracks (EffectAnimatedParameters::NamedTrack)
 * which can't be ranged through the AnimatableProperty enum. Shared
 * by AnimationSystem (editor-thread per-tick eval) and
 * PlaybackTimeAuthority::buildSceneSnapshot (editor bake of show-side
 * effect params). Keeping it inline-in-header avoids a one-function .cpp.
 */
inline float evaluateKeyframes(const std::vector<Keyframe>& kfs,
                               FrameNumber frame,
                               float defaultIfEmpty) {
    if (kfs.empty()) return defaultIfEmpty;
    if (frame <= kfs.front().frame) return kfs.front().value;
    if (frame >= kfs.back().frame)  return kfs.back().value;
    auto it = std::lower_bound(kfs.begin(), kfs.end(), frame,
        [](const Keyframe& k, FrameNumber f) { return k.frame < f; });
    if (it != kfs.end() && it->frame == frame) return it->value;
    if (it == kfs.begin() || it == kfs.end()) return kfs.back().value;
    const Keyframe& prev = *(it - 1);
    const Keyframe& next = *it;
    const float t = static_cast<float>(frame - prev.frame)
                  / static_cast<float>(next.frame - prev.frame);
    return KeyframeTrack::interpolate(prev, next, t);
}

} // namespace entity
