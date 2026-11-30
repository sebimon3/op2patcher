#include "crosshair_armed_frame.h"

#include <cmath>
#include <cstring>

namespace crosshairarmed {
namespace {

template<typename T>
T read_local(const std::byte* frame, size_t offset) noexcept {
    T value;
    std::memcpy(&value, frame + offset, sizeof(value));
    return value;
}

} // namespace

bool read_draw(DrawPath path, uintptr_t base, uintptr_t returnPc, const std::byte* frame,
               DrawInput& result) noexcept {
    if (!base || !frame) return false;
    if (path != DrawPath::Lines && path != DrawPath::Textured) return false;
    const bool lines = path == DrawPath::Lines;
    const auto& draw = lines ? lineDraw : texturedDraw;
    if (returnPc != base + draw.drawRva + 6 ||
        read_local<uintptr_t>(frame, draw.rendererStack) != base + draw.parentReturnRva) return false;
    const auto* parent = frame + draw.rendererStack + sizeof(uintptr_t);
    if (read_local<uintptr_t>(parent, parentStack) != base + dispatcherReturnRva) return false;
    const auto* dispatcher = parent + parentStack + sizeof(uintptr_t);
    if (read_local<uintptr_t>(dispatcher, dispatcherStack) != base + hudReturnRva) return false;

    DrawInput input{
        {read_local<float>(parent, 0xe0), read_local<float>(parent, 0xe4),
         read_local<float>(parent, 0x40), read_local<float>(parent, 0x44)},
        1.0f, 0.0f, 0,
    };
    const auto tint = read_local<NativeTint>(parent, tintLocalOffset);
    if (!known_tint(tint, input.targetRgb) ||
        !(input.frame.width >= 1 && input.frame.width <= 16384 &&
          input.frame.height >= 1 && input.frame.height <= 16384) ||
        input.frame.x != input.frame.width * 0.5f ||
        input.frame.y != input.frame.height * 0.5f) return false;

    const auto scaleType = lines ? 0u : read_local<uint32_t>(frame, 0x58);
    if (scaleType == 0) {
        input.pixelScale = input.frame.height / 1080.0f;
        // The helper already computed min-radius*width + *current* spread
        // and clamped the pending target. Subtract the saved min contribution.
        const float gap = read_local<float>(frame, lines ? 0x40 : 0x6c);
        const float min = read_local<float>(frame, lines ? 0x44 : 0x5c);
        if (!(gap >= 0 && gap <= 16384 && min >= 0 && min <= gap)) return false;
        input.additionalGap = gap - min;
    } else if (scaleType == 1 || scaleType == 2) {
        // Depth-based or configured quad sizing already ran in the engine.
        // Scale the profile around the editor's default 17px arm reach so
        // its stock-sized reference follows the native half-extent.
        constexpr float defaultReach = 17.0f;
        input.pixelScale = read_local<float>(frame, 0x48) / defaultReach;
        if (!(input.pixelScale > 0 && input.pixelScale <= 8)) return false;
    } else {
        return false;
    }

    // Keep the frame-local raster workload bounded; an implausibly wide
    // native spread uses the original draw rather than scanning the screen.
    if (!(input.additionalGap <= 256 && input.pixelScale <= 8)) return false;
    result = input;
    return true;
}

crosshair::Appearance apply_target_rgb(crosshair::Appearance appearance, uint32_t rgb) noexcept {
    if (rgb) {
        appearance.color.r = static_cast<float>((rgb >> 16) & 0xff) / 255.0f;
        appearance.color.g = static_cast<float>((rgb >> 8) & 0xff) / 255.0f;
        appearance.color.b = static_cast<float>(rgb & 0xff) / 255.0f;
    }
    return appearance;
}

} // namespace crosshairarmed
