#pragma once

#include "crosshair_settings.h"

#include <array>
#include <cstdint>
#include <filesystem>

namespace crosshair {

inline constexpr wchar_t exportedTextureName[] = L"unarmed-reticle.dds";
inline constexpr uint32_t textureSide = 128;
using TexturePixels = std::array<uint32_t, textureSide * textureSide>; // A8R8G8B8
inline constexpr uint32_t textureMipLevels = 8; // 128, 64, ... 1
using TextureMipmaps = std::array<uint32_t, (textureSide * textureSide * 4 - 1) / 3>;

bool bake_texture(const Appearance& appearance, TexturePixels& pixels, std::string& error);
void premultiply_and_filter(const TexturePixels& straight, TextureMipmaps& output) noexcept;
bool save_texture(const std::filesystem::path& path, const TexturePixels& pixels,
                  bool replace, std::string& error);
bool load_texture(const std::filesystem::path& path, TexturePixels& pixels, std::string& error);

} // namespace crosshair
