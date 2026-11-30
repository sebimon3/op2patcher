#pragma once

#include "crosshair_texture.h"

#include <array>
#include <cstdint>

namespace crosshairarmed {

inline constexpr uint32_t version = 3;
inline constexpr uint32_t initialized = 0x41524f4b;
inline constexpr wchar_t payloadName[] = L"op2_armed_reticle.dll";
inline constexpr char initExport[] = "InitializeArmedReticle";

using RelaySlots = std::array<uint64_t, 2>; // lines, textured

struct InitRequest {
    uint32_t size;
    uint32_t protocolVersion;
    uint64_t gameBase;
    RelaySlots slots;
    uint64_t liveState;
    uint64_t unarmedSlot;
    uint32_t shape, length, gap, thickness, dotSize, outline, outlineWidth;
    crosshair::Color color, outlineColor;
    uint32_t inwardReach;
};
static_assert(sizeof(InitRequest) == 112);

inline InitRequest make_request(uint64_t gameBase, const RelaySlots& slots,
                                const crosshair::Appearance& profile,
                                uint64_t liveState = 0, uint64_t unarmedSlot = 0) {
    const auto size = sizeof(InitRequest) + (unarmedSlot ? sizeof(crosshair::TexturePixels) : 0);
    return {static_cast<uint32_t>(size), version, gameBase, slots, liveState, unarmedSlot,
            static_cast<uint32_t>(profile.shape), static_cast<uint32_t>(profile.length),
            static_cast<uint32_t>(profile.gap), static_cast<uint32_t>(profile.thickness),
            static_cast<uint32_t>(profile.dotSize), profile.outline ? 1u : 0u,
            static_cast<uint32_t>(profile.outlineWidth), profile.color, profile.outlineColor,
            static_cast<uint32_t>(profile.inwardReach)};
}

} // namespace crosshairarmed
