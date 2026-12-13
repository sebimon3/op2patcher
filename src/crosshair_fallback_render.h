#pragma once

#include "crosshair_settings.h"

#include <d3d9.h>
#include <vector>

namespace crosshairfallback {

struct Vertex {
    float x, y, z, rhw;
    D3DCOLOR diffuse;
};

// Native XYZRHW coordinate convention: D3D9 pixel centres at integers.
struct Frame {
    float x, y, width, height;
};

struct DrawResult {
    HRESULT status;
    bool submitted;
    bool restored;
};

// Fixed-function XYZRHW setup. Caller owns the surrounding state block.
bool set_draw_state(IDirect3DDevice9& device, IDirect3DTexture9* texture);

std::vector<Vertex> build_vertices(const crosshair::Appearance& appearance, const Frame& frame,
                                   float pixelScale = 1.0f, float additionalGap = 0.0f);

// No persistent GPU resources. A successful draw replaces the native quad.
// A stock fallback is permitted only if nothing was submitted and state was restored.
DrawResult draw(IDirect3DDevice9& device, const Frame& frame, const std::vector<Vertex>& vertices);
DrawResult draw_native_quad(IDirect3DDevice9& device, IDirect3DTexture9& texture, INT baseVertex);

} // namespace crosshairfallback
