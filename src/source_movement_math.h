#pragma once

#include <algorithm>
#include <cmath>

namespace sourcemovement {

struct Planar {
    float x = 0, z = 0;
};

inline constexpr float airCap = 0.762f; // 30 Source units/s at 0.0254 metres/unit.
inline constexpr float airAcceleration = 10.0f;
inline constexpr float airAccelerationMin = 0.0f;
inline constexpr float airAccelerationMax = 100.0f;
inline constexpr float airKeyboardWishSpeed = 2.5f;

constexpr bool valid_air_acceleration(double value) {
    return value >= airAccelerationMin && value <= airAccelerationMax;
}

inline Planar air_wish(Planar input, bool nativeAirborne) {
    if (nativeAirborne) {
        const auto length = std::hypot(input.x, input.z);
        // The airborne actor skips its speed scaling. Rotating a single
        // key or a diagonal preserves the original length (1 or sqrt(2)).
        constexpr float diagonal = 1.41421356f, tolerance = 0.001f;
        if (std::abs(length - 1.0f) <= tolerance || std::abs(length - diagonal) <= tolerance) {
            const auto scale = airKeyboardWishSpeed / length;
            return {input.x * scale, input.z * scale};
        }
    }
    return {input.x * 0.1f, input.z * 0.1f};
}

inline Planar air_delta(Planar velocity, Planar wish, float step,
                        float cap = airCap, float acceleration = airAcceleration) {
    const float speed = std::hypot(wish.x, wish.z);
    if (!std::isfinite(speed) || !(speed > 0) || !std::isfinite(velocity.x) ||
        !std::isfinite(velocity.z) || !(step > 0) || !std::isfinite(step) ||
        !(cap > 0) || !std::isfinite(cap) || !(acceleration > 0) || !std::isfinite(acceleration))
        return {};
    const Planar direction{wish.x / speed, wish.z / speed};
    const float headroom = std::min(speed, cap) -
        (velocity.x * direction.x + velocity.z * direction.z);
    if (!(headroom > 0)) return {};
    const float added = std::min(headroom, acceleration * speed * step);
    return {added * direction.x, added * direction.z};
}

} // namespace sourcemovement
