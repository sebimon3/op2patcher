#pragma once

#include <d3d9.h>
#include <vector>

struct ImFont;
namespace notes {
// CPU copies only. No borrowed game pointers survive the font flush.
struct Font {
    struct Glyph { float x, y, width; };
    Glyph map[256]{};
    std::vector<unsigned char> alpha;
    int pitch = 0, line = 0;
    void capture(IDirect3DDevice9& device, const BYTE* font);
    ImFont* install();
};
void capture_body_font(IDirect3DDevice9& device, const BYTE* font) noexcept;
ImFont* install_body_font();
} // namespace notes
