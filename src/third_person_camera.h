#pragma once

#include <algorithm>
#include <cmath>
#include "third_person_settings.h"

namespace thirdperson {

struct Vec {
    float x, y, z;
};

inline Vec operator+(Vec a, Vec b) { return {a.x + b.x, a.y + b.y, a.z + b.z}; }
inline Vec operator-(Vec a, Vec b) { return {a.x - b.x, a.y - b.y, a.z - b.z}; }
inline Vec operator*(Vec v, float scale) { return {v.x * scale, v.y * scale, v.z * scale}; }
inline float dot(Vec a, Vec b) { return a.x*b.x + a.y*b.y + a.z*b.z; }
inline float length(Vec v) { return std::sqrt(dot(v, v)); }
inline Vec cross(Vec a, Vec b) {
    return {a.y*b.z - a.z*b.y, a.z*b.x - a.x*b.z, a.x*b.y - a.y*b.x};
}

struct Boom {
    float extension = 0.0f;
};

inline constexpr float cameraSkin = 0.045f;
inline constexpr float clearanceNearPlane = 0.2f; // Use stock clearance even with Dynamic FOV.

inline float shoulder_depth(float requested) {
    return std::clamp(requested * (1.4f / 3.0f), 0.8f, 2.4f);
}

inline float ease(float fraction) {
    const float t = std::clamp(fraction, 0.0f, 1.0f);
    return t * t * (3.0f - 2.0f * t);
}

struct AdsGlide {
    Vec start{};
    float duration = 0.0f;
    float elapsed = 0.0f;

    static AdsGlide from_offset(Vec offset, int milliseconds = Settings{}.thirdToFirstMs) {
        const float distance = length(offset);
        if (milliseconds <= 0 || !std::isfinite(distance) || distance < 0.22f || distance > 2.8f) return {};
        const float fraction = std::clamp(distance / (13.0f / 9.0f), 45.0f / 130.0f, 1.0f);
        return {offset, fraction * (milliseconds / 1000.0f), 0.0f};
    }
    Vec offset() const {
        if (duration <= 0.0f) return {};
        return start * (1.0f - ease(elapsed / duration));
    }
    bool ready() const {
        // Hand off the last few centimetres before the exterior player
        // model could fill the view as the camera reaches eye level.
        return elapsed >= duration || length(offset()) <= 0.12f;
    }
};

struct Footprint {
    Vec ahead, horizontal, vertical;
};

inline bool near_footprint(Vec forward, Vec up, float fov, float widthOverHeight, Footprint& out) {
    const Vec transverse = cross(up, forward);
    const float sidewaysLength = length(transverse);
    if (!std::isfinite(sidewaysLength) || sidewaysLength < 0.9f ||
        !std::isfinite(fov) || fov < 10.0f || fov >= 180.0f ||
        !std::isfinite(widthOverHeight) || widthOverHeight < 0.4f || widthOverHeight > 5.0f)
        return false;
    const float halfHeight = clearanceNearPlane * std::tan(fov * 0.00872664626f);
    const float halfWidth = halfHeight * widthOverHeight;
    if (std::max(halfWidth, halfHeight) > 1.2f) return false;
    out = {forward * clearanceNearPlane, transverse * ((halfWidth + cameraSkin) / sidewaysLength),
           up * (halfHeight + cameraSkin)};
    return true;
}

template <typename Trace>
bool footprint_clear(Vec pivot, Vec eye, const Footprint& footprint, Trace trace) {
    const Vec plane = eye + footprint.ahead;
    for (int y = -1; y <= 1; ++y) {
        for (int x = -1; x <= 1; ++x) {
            const Vec end = plane + footprint.horizontal * static_cast<float>(x) +
                                    footprint.vertical * static_cast<float>(y);
            if (!(trace(pivot, end) >= 1.0f)) return false;
        }
    }
    return true;
}

// trace returns the unobstructed fraction of a segment, or 1 for a clear ray.
// The pivot is the engine's actor camera anchor (with native lean/stance).
// Sample both the eye and the near-plane footprint of every accepted pose.
template <typename Trace>
bool shoulder_position(Boom& state, Vec pivot, Vec forward, Vec up, float requested,
                       float fov, float widthOverHeight, float dt, Trace trace, Vec& eye,
                       const Settings& settings = {}, float transitionStep = -1.0f) {
    const Vec transverse = cross(up, forward);
    const float sidewaysLength = length(transverse);
    if (!std::isfinite(length(pivot)) || !std::isfinite(length(forward)) ||
        !std::isfinite(length(up)) || !std::isfinite(sidewaysLength) || sidewaysLength < 0.9f ||
        !std::isfinite(requested) || !std::isfinite(fov) || !std::isfinite(widthOverHeight) ||
        !std::isfinite(dt) || widthOverHeight < 0.4f || widthOverHeight > 5.0f ||
        fov < 10.0f || fov >= 180.0f) return false;

    const Vec right = transverse * (1.0f / sidewaysLength);
    const Vec boom = forward * -shoulder_depth(requested) + right * settings.x() + up * settings.y();
    const float distance = length(boom);

    auto clear_fraction = [&](Vec end) {
        const float fraction = trace(pivot, end);
        return std::isfinite(fraction) ? std::clamp(fraction, 0.0f, 1.0f) : 0.0f;
    };
    const float center = clear_fraction(pivot + boom);
    const float maxExtension = center < 1.0f ? std::max(0.0f, center - cameraSkin / distance) : 1.0f;
    const bool transitioning = transitionStep >= 0.0f;
    const float step = transitioning ? transitionStep : std::clamp(dt, 0.0f, 0.05f) * 4.0f;
    const float extension = std::min(maxExtension, state.extension + step);
    const float minExtension = transitioning ? 0.001f : (clearanceNearPlane + cameraSkin) / distance;
    Footprint footprint{};
    auto clear = [&](float scale) { return footprint_clear(pivot, pivot + boom * scale, footprint, trace); };

    // At very wide angles the stock near plane can be wider than the whole
    // boom. Use the anchor rather than tracing far across adjacent rooms.
    float allowed = 0.0f;
    if (extension >= minExtension && near_footprint(forward, up, fov, widthOverHeight, footprint)) {
        if (clear(extension)) {
            allowed = extension;
        } else if (state.extension >= minExtension && state.extension < extension &&
                   clear(state.extension)) {
            allowed = state.extension;
        } else {
            // Re-test the full near plane at each shortened pose. Scaling a
            // corner ray's hit distance would also shrink its footprint.
            float blocked = extension;
            for (int attempt = 0; attempt < 5; ++attempt) {
                const float midpoint = (allowed + blocked) * 0.5f;
                if (midpoint < minExtension) break;
                if (clear(midpoint)) allowed = midpoint;
                else blocked = midpoint;
            }
        }
    }

    // No sampled shoulder pose is clear; do not keep the prior eye behind
    // the obstruction. Keep extension progress only while starting from rest.
    state.extension = extension < minExtension && maxExtension == 1.0f ? extension : allowed;
    eye = pivot + boom * allowed;
    return true;
}

} // namespace thirdperson
