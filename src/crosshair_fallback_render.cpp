#include "crosshair_fallback_render.h"
#include "crosshair_geometry.h"

#include <algorithm>
#include <cmath>

namespace crosshairfallback {
namespace {

D3DCOLOR pack(const crosshair::Color& color) {
    auto byte = [](float value) { return static_cast<DWORD>(std::lround(value * 255.0f)); };
    return D3DCOLOR_ARGB(byte(color.a), byte(color.r), byte(color.g), byte(color.b));
}

} // namespace

bool set_draw_state(IDirect3DDevice9& device, IDirect3DTexture9* texture) {
    const DWORD format = D3DFVF_XYZRHW | D3DFVF_DIFFUSE | (texture ? D3DFVF_TEX1 : 0);
    if (FAILED(device.SetVertexShader(nullptr)) || FAILED(device.SetPixelShader(nullptr)) ||
        FAILED(device.SetFVF(format)) || FAILED(device.SetTexture(0, texture))) return false;

    struct StageState { DWORD stage; D3DTEXTURESTAGESTATETYPE state; DWORD value; };
    const DWORD operation = texture ? D3DTOP_MODULATE : D3DTOP_SELECTARG1;
    const StageState stages[] = {
        {0, D3DTSS_COLOROP, operation}, {0, D3DTSS_COLORARG1, D3DTA_DIFFUSE},
        {0, D3DTSS_ALPHAOP, operation}, {0, D3DTSS_ALPHAARG1, D3DTA_DIFFUSE},
        {0, D3DTSS_COLORARG2, D3DTA_TEXTURE}, {0, D3DTSS_ALPHAARG2, D3DTA_TEXTURE},
        {0, D3DTSS_RESULTARG, D3DTA_CURRENT}, {0, D3DTSS_TEXCOORDINDEX, 0},
        {0, D3DTSS_TEXTURETRANSFORMFLAGS, D3DTTFF_DISABLE},
        {1, D3DTSS_COLOROP, D3DTOP_DISABLE}, {1, D3DTSS_ALPHAOP, D3DTOP_DISABLE},
    };
    for (const auto& state : stages) {
        if (FAILED(device.SetTextureStageState(state.stage, state.state, state.value))) return false;
    }
    if (texture) {
        struct SamplerState { D3DSAMPLERSTATETYPE state; DWORD value; };
        constexpr SamplerState sampler[] = {
            {D3DSAMP_ADDRESSU, D3DTADDRESS_CLAMP}, {D3DSAMP_ADDRESSV, D3DTADDRESS_CLAMP},
            {D3DSAMP_MINFILTER, D3DTEXF_LINEAR}, {D3DSAMP_MAGFILTER, D3DTEXF_LINEAR},
            {D3DSAMP_MIPFILTER, D3DTEXF_LINEAR}, {D3DSAMP_MIPMAPLODBIAS, 0},
            {D3DSAMP_MAXMIPLEVEL, 0}, {D3DSAMP_SRGBTEXTURE, FALSE},
        };
        for (const auto& state : sampler)
            if (FAILED(device.SetSamplerState(0, state.state, state.value))) return false;
    }

    struct RenderState { D3DRENDERSTATETYPE state; DWORD value; };
    const auto sourceBlend = static_cast<DWORD>(texture ? D3DBLEND_ONE : D3DBLEND_SRCALPHA);
    const RenderState states[] = {
        {D3DRS_ZENABLE, D3DZB_FALSE}, {D3DRS_ZWRITEENABLE, FALSE},
        {D3DRS_STENCILENABLE, FALSE}, {D3DRS_ALPHATESTENABLE, FALSE},
        {D3DRS_ALPHABLENDENABLE, TRUE}, {D3DRS_SRCBLEND, sourceBlend},
        {D3DRS_DESTBLEND, D3DBLEND_INVSRCALPHA}, {D3DRS_BLENDOP, D3DBLENDOP_ADD},
        {D3DRS_SEPARATEALPHABLENDENABLE, FALSE}, {D3DRS_SRGBWRITEENABLE, FALSE},
        {D3DRS_CULLMODE, D3DCULL_NONE}, {D3DRS_FILLMODE, D3DFILL_SOLID},
        {D3DRS_FOGENABLE, FALSE}, {D3DRS_CLIPPLANEENABLE, 0},
        {D3DRS_SCISSORTESTENABLE, FALSE}, {D3DRS_MULTISAMPLEANTIALIAS, FALSE},
        {D3DRS_MULTISAMPLEMASK, ~0u},
        {D3DRS_COLORWRITEENABLE, D3DCOLORWRITEENABLE_RED | D3DCOLORWRITEENABLE_GREEN |
                                 D3DCOLORWRITEENABLE_BLUE},
    };
    for (const auto& state : states) {
        if (FAILED(device.SetRenderState(state.state, state.value))) return false;
    }
    return true;
}

namespace {
template<typename Submit>
DrawResult draw_scoped(IDirect3DDevice9& device, IDirect3DTexture9* texture, const Submit& submit) {
    IDirect3DStateBlock9* state = nullptr;
    const HRESULT captured = device.CreateStateBlock(D3DSBT_ALL, &state);
    if (FAILED(captured) || !state) return {D3DERR_INVALIDCALL, false, true};
    const bool submitted = set_draw_state(device, texture);
    const HRESULT status = submitted ? submit() : D3DERR_INVALIDCALL;
    const bool restored = SUCCEEDED(state->Apply()) || SUCCEEDED(state->Apply());
    state->Release();
    return {status, submitted, restored};
}

} // namespace

std::vector<Vertex> build_vertices(const crosshair::Appearance& appearance, const Frame& frame,
                                   float pixelScale, float additionalGap) {
    std::string error;
    if (!crosshair::valid_appearance(appearance, error) ||
        !(frame.width >= 1 && frame.width <= 16384 && frame.height >= 1 && frame.height <= 16384) ||
        std::floor(frame.width) != frame.width || std::floor(frame.height) != frame.height ||
        !(frame.x >= 0 && frame.x < frame.width && frame.y >= 0 && frame.y < frame.height) ||
        !(pixelScale > 0 && pixelScale <= 16) ||
        !(additionalGap >= 0 && additionalGap <= 16384)) return {};

    const float dotRadius = appearance.shape == crosshair::Shape::Cross ? 0.0f :
        (std::max)(1.0f, appearance.dotSize * pixelScale) * 0.5f;
    const float armRadius = appearance.shape == crosshair::Shape::Dot ? 0.0f :
        (std::max)((std::max)(1.0f, appearance.length * pixelScale) +
                       appearance.gap * pixelScale + additionalGap,
                   (std::max)(1.0f, appearance.thickness * pixelScale) * 0.5f);
    const float outline = appearance.outline ? (std::max)(1.0f, appearance.outlineWidth * pixelScale) : 0.0f;
    const int radius = static_cast<int>(std::ceil((std::max)(armRadius, dotRadius) + outline)) + 2;
    // The native projection of the camera ray can land on either side of
    // the viewport midpoint as hit distance changes. Keep that tiny error
    // from flipping a hard raster edge while respecting off-center aim.
    const auto pixel_center = [](float projected, float extent) {
        constexpr float centerTolerance = 1.0f / 16.0f;
        const float midpoint = extent * 0.5f;
        return std::abs(projected - midpoint) <= centerTolerance ? midpoint : projected;
    };
    // The preview samples at x+0.5. D3D9 XYZRHW samples at x, so move the
    // model centre into preview coordinates and undo it on output edges.
    const float cx = pixel_center(frame.x, frame.width) + 0.5f;
    const float cy = pixel_center(frame.y, frame.height) + 0.5f;
    const int x = (std::max)(0, static_cast<int>(cx) - radius);
    const int y = (std::max)(0, static_cast<int>(cy) - radius);
    const int right = (std::min)(static_cast<int>(frame.width), static_cast<int>(cx) + radius);
    const int bottom = (std::min)(static_cast<int>(frame.height), static_cast<int>(cy) + radius);
    const auto geometry = crosshair::make_scaled_pixel_geometry(appearance,
        right - x, bottom - y, cx - x, cy - y, pixelScale, additionalGap);

    std::vector<Vertex> vertices;
    vertices.reserve(geometry.size() * 6);
    for (const auto& rect : geometry) {
        const auto color = pack(rect.color);
        const float left = rect.x0 + x - 0.5f, top = rect.y0 + y - 0.5f;
        const float endX = rect.x1 + x - 0.5f, endY = rect.y1 + y - 0.5f;
        const Vertex tl{left, top, 0.0f, 1.0f, color};
        const Vertex tr{endX, top, 0.0f, 1.0f, color};
        const Vertex bl{left, endY, 0.0f, 1.0f, color};
        const Vertex br{endX, endY, 0.0f, 1.0f, color};
        vertices.insert(vertices.end(), {tl, tr, bl, tr, br, bl});
    }
    return vertices;
}

DrawResult draw(IDirect3DDevice9& device, const Frame& frame, const std::vector<Vertex>& vertices) {
    D3DVIEWPORT9 viewport{};
    if (vertices.empty() || FAILED(device.GetViewport(&viewport)) ||
        viewport.X || viewport.Y || viewport.Width != frame.width || viewport.Height != frame.height)
        return {D3DERR_INVALIDCALL, false, true};

    return draw_scoped(device, nullptr, [&] {
        return device.DrawPrimitiveUP(D3DPT_TRIANGLELIST, static_cast<UINT>(vertices.size() / 3),
                                       vertices.data(), sizeof(Vertex));
    });
}

DrawResult draw_native_quad(IDirect3DDevice9& device, IDirect3DTexture9& texture, INT baseVertex) {
    // Keep the vertex/index streams already bound by the native renderer.
    // Only the texture and its draw state change for this one submission.
    // The texture is premultiplied; the game's packed vertex tints all
    // have opaque alpha, including when a target overrides the RGB.
    return draw_scoped(device, &texture, [&] {
        return device.DrawIndexedPrimitive(D3DPT_TRIANGLELIST, baseVertex, 0, 4, 0, 2);
    });
}

} // namespace crosshairfallback
