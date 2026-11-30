#include "crosshair_texture.h"
#include "crosshair_geometry.h"

#include <windows.h>
#include <algorithm>
#include <cmath>
#include <fstream>

namespace crosshair {
namespace {

constexpr std::array<uint32_t, 32> ddsHeader{
    0x20534444, 124, 0x100f, textureSide, textureSide, textureSide * 4, 0, 0,
    0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
    32, 0x41, 0, 32, 0x00ff0000, 0x0000ff00, 0x000000ff, 0xff000000,
    0x1000, 0, 0, 0, 0,
};

} // namespace

bool bake_texture(const Appearance& appearance, TexturePixels& pixels, std::string& error) {
    if (!valid_appearance(appearance, error)) return false;
    // At the reference 80px game quad, 1.6 texels per editor pixel gives
    // nearly 1:1 size. Large designs scale uniformly to leave transparent
    // padding instead of clipping the outer tips.
    const float outline = appearance.outline ? static_cast<float>(appearance.outlineWidth) : 0.0f;
    const float arms = appearance.shape == Shape::Dot ? 0.0f : static_cast<float>(appearance.length + appearance.gap);
    const float dot = appearance.shape == Shape::Cross ? 0.0f : appearance.dotSize * 0.5f;
    const float reach = (std::max)(arms, dot) + outline;
    const float density = (std::min)(1.6f, (textureSide * 0.5f - 4.0f) / reach);
    constexpr float center = textureSide * 0.5f + 0.5f;
    const auto runs = make_scaled_pixel_geometry(appearance, textureSide, textureSide, center, center, density, 0);
    pixels.fill(0);
    auto byte = [](float channel) { return static_cast<uint32_t>(std::lround(channel * 255.0f)); };
    for (const auto& run : runs) {
        const auto color = byte(run.color.a) << 24 | byte(run.color.r) << 16 |
                           byte(run.color.g) << 8 | byte(run.color.b);
        for (auto x = static_cast<uint32_t>(run.x0); x < static_cast<uint32_t>(run.x1); ++x)
            pixels[static_cast<uint32_t>(run.y0) * textureSide + x] = color;
    }
    return true;
}

void premultiply_and_filter(const TexturePixels& straight, TextureMipmaps& output) noexcept {
    for (size_t i = 0; i < straight.size(); ++i) {
        const uint32_t source = straight[i], alpha = source >> 24;
        auto channel = [&](unsigned shift) { return (((source >> shift) & 255) * alpha + 127) / 255; };
        output[i] = alpha << 24 | channel(16) << 16 | channel(8) << 8 | channel(0);
    }

    size_t input = 0, dest = straight.size();
    for (uint32_t side = textureSide; side > 1; side /= 2) {
        for (uint32_t y = 0; y < side; y += 2) {
            for (uint32_t x = 0; x < side; x += 2) {
                const auto top = input + y * side + x;
                uint32_t pixel = 0;
                for (unsigned shift : {0, 8, 16, 24}) {
                    uint32_t sum = 0;
                    for (auto index : {top, top + 1, top + side, top + side + 1})
                        sum += (output[index] >> shift) & 255;
                    pixel |= ((sum + 2) / 4) << shift;
                }
                output[dest++] = pixel;
            }
        }
        input += side * side;
    }
}

bool save_texture(const std::filesystem::path& path, const TexturePixels& pixels,
                  bool replace, std::string& error) {
    wchar_t temporary[MAX_PATH]{};
    if (!GetTempFileNameW(path.parent_path().c_str(), L"op2", 0, temporary)) {
        error = "Could not create an export file beside the launcher.";
        return false;
    }
    std::ofstream out(std::filesystem::path(temporary), std::ios::binary | std::ios::trunc);
    out.write(reinterpret_cast<const char*>(ddsHeader.data()), sizeof(ddsHeader));
    out.write(reinterpret_cast<const char*>(pixels.data()), sizeof(pixels));
    out.close();
    if (out && MoveFileExW(temporary, path.c_str(), replace ? MOVEFILE_REPLACE_EXISTING : 0)) return true;
    DeleteFileW(temporary);
    error = "Could not save unarmed-reticle.dds. Check whether it already exists or is locked.";
    return false;
}

bool load_texture(const std::filesystem::path& path, TexturePixels& pixels, std::string& error) {
    std::ifstream in(path, std::ios::binary);
    decltype(ddsHeader)::value_type header[ddsHeader.size()]{};
    if (!in.read(reinterpret_cast<char*>(header), sizeof(header)) ||
        !std::equal(ddsHeader.begin(), ddsHeader.end(), header) ||
        !in.read(reinterpret_cast<char*>(pixels.data()), sizeof(pixels)) ||
        in.peek() != std::char_traits<char>::eof() || in.bad()) {
        error = "unarmed-reticle.dds is missing or is not in the launcher's export format.";
        return false;
    }
    return true;
}

} // namespace crosshair
