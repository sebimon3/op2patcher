#include "artifact_decay_boundary.h"

#include <algorithm>
#include <cmath>

namespace artifactdecay::boundary {
namespace {

constexpr float pi = 3.14159265358979323846f;

Position cross(Position a, Position b) {
    return {a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x};
}

float length(Position v) {
    return std::sqrt(v.x * v.x + v.y * v.y + v.z * v.z);
}

const auto azimuth = [] {
    std::array<std::array<float, 2>, slices> result{};
    for (unsigned i = 0; i < slices; ++i) {
        const auto angle = (2.0f * pi * i) / slices;
        result[i] = {std::cos(angle), std::sin(angle)};
    }
    return result;
}();

} // namespace

bool build(const Zone& zone, Position actor, Mesh& mesh) noexcept {
    const auto center = zone.center;
    const auto radius = zone.radius;
    const Position offset{actor.x - center.x, actor.y - center.y, actor.z - center.z};
    const float distance = length(offset);
    if (!(std::abs(distance - radius) < visibilityMeters) || !(radius > 0.0f)) return false;

    // Draw only the cap within ten metres of the actor. Setting its edge
    // from the sphere/sphere intersection keeps the 10 m cutoff independent
    // of tessellation and keeps the far side of large zones from showing.
    auto arc = pi;
    if (distance + radius > visibilityMeters) {
        const float dot = (distance * distance + radius * radius - visibilityMeters * visibilityMeters) /
            (2.0f * distance * radius);
        arc = std::acos(std::clamp(dot, -1.0f, 1.0f));
    }

    const Position axis = distance > 0.0001f
        ? Position{offset.x / distance, offset.y / distance, offset.z / distance}
        : Position{0.0f, 1.0f, 0.0f};
    const Position reference = std::abs(axis.y) > 0.9f ? Position{1, 0, 0} : Position{0, 1, 0};
    auto right = cross(reference, axis);
    const float span = length(right);
    right = {right.x / span, right.y / span, right.z / span};
    const Position up = cross(axis, right);

    for (unsigned row = 0; row <= rings; ++row) {
        const float angle = (arc * row) / rings;
        const float along = std::cos(angle);
        const float across = std::sin(angle);
        const float actorDistance = std::sqrt(std::max(0.0f, distance * distance +
            radius * radius - 2.0f * distance * radius * along));
        const float t = std::clamp((visibilityMeters - actorDistance) / 5.0f, 0.0f, 1.0f);
        const auto alpha = static_cast<uint32_t>(36.0f * t * t * (3.0f - 2.0f * t) + 0.5f);
        const uint32_t tint = (alpha << 24) | 0x86c3bc;
        for (unsigned i = 0; i < slices; ++i) {
            const float u = azimuth[i][0] * across;
            const float v = azimuth[i][1] * across;
            mesh.vertices[row * slices + i] = {{
                center.x + radius * (axis.x * along + right.x * u + up.x * v),
                center.y + radius * (axis.y * along + right.y * u + up.y * v),
                center.z + radius * (axis.z * along + right.z * u + up.z * v),
            }, tint};
        }
    }
    return true;
}

} // namespace artifactdecay::boundary
