#pragma once

#include "crosshair_armed_relation.h"
#include "crosshair_fallback_render.h"

#include <cstddef>
#include <cstdint>

namespace crosshairarmed {

enum class DrawPath { Lines, Textured };

struct NativeDraw {
    uint32_t drawRva;
    uint32_t rendererRva, rendererFileOffset, rendererEnd;
    size_t rendererStack;
    uint32_t parentReturnRva;
    uint32_t vtableOffset;
};

inline constexpr NativeDraw lineDraw{
    0xb680a7, 0xb674a0, 0xb668a0, 0xb680b5, 0x228, 0xb68eff, 0x288
};
inline constexpr NativeDraw texturedDraw{
    0xb67483, 0xb66ab0, 0xb65eb0, 0xb67493, 0x1d8, 0xb68f28, 0x290
};

inline constexpr uint32_t dispatcherRva = 0x5ce0e0;
inline constexpr uint32_t dispatcherEnd = 0x5ce19c;
inline constexpr uint32_t dispatcherReturnRva = 0x5ce195;
inline constexpr uint32_t hudReturnRva = 0xb621cc;
inline constexpr size_t parentStack = 0x128;
inline constexpr size_t dispatcherStack = 0x78;

struct DrawInput {
    crosshairfallback::Frame frame;
    float pixelScale;
    float additionalGap;
    uint32_t targetRgb;
};

// Reads only the live native call chain, never the dynamic write-only
// vertex stream, an inventory pointer, or a previous frame's result.
bool read_draw(DrawPath path, uintptr_t base, uintptr_t returnPc, const std::byte* frame,
               DrawInput& result) noexcept;
crosshair::Appearance apply_target_rgb(crosshair::Appearance appearance, uint32_t rgb) noexcept;

} // namespace crosshairarmed
