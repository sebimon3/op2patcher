#include "artifact_decay_world_draw.h"

#include <cmath>

namespace artifactdecay::boundary {
namespace {

constexpr auto triangles = indices();
static_assert(sizeof(Vertex) == 16);

bool compatible_depth(IDirect3DDevice9& device) {
    IDirect3DSurface9* depth = nullptr;
    if (FAILED(device.GetDepthStencilSurface(&depth)) || !depth) return false;
    D3DSURFACE_DESC z{};
    const bool readDepth = SUCCEEDED(depth->GetDesc(&z));
    depth->Release();
    if (!readDepth || !(z.Usage & D3DUSAGE_DEPTHSTENCIL)) return false;

    IDirect3DSurface9* target = nullptr;
    if (FAILED(device.GetRenderTarget(0, &target)) || !target) return false;
    D3DSURFACE_DESC color{};
    const bool readColor = SUCCEEDED(target->GetDesc(&color));
    target->Release();
    if (!readColor || color.Width != z.Width || color.Height != z.Height ||
        color.MultiSampleType != D3DMULTISAMPLE_NONE || z.MultiSampleType != D3DMULTISAMPLE_NONE)
        return false;
    D3DVIEWPORT9 viewport{};
    return SUCCEEDED(device.GetViewport(&viewport)) && viewport.X == 0 && viewport.Y == 0 &&
        viewport.Width == color.Width && viewport.Height == color.Height &&
        viewport.MinZ == 0.0f && viewport.MaxZ == 1.0f;
}

bool set_draw_state(IDirect3DDevice9& device, const D3DMATRIX& matrix) {
    D3DMATRIX identity{};
    identity._11 = identity._22 = identity._33 = identity._44 = 1.0f;
    if (FAILED(device.SetVertexShader(nullptr)) || FAILED(device.SetPixelShader(nullptr)) ||
        FAILED(device.SetFVF(D3DFVF_XYZ | D3DFVF_DIFFUSE)) ||
        FAILED(device.SetTransform(D3DTS_WORLD, &identity)) ||
        FAILED(device.SetTransform(D3DTS_VIEW, &identity)) ||
        FAILED(device.SetTransform(D3DTS_PROJECTION, &matrix)) ||
        FAILED(device.SetTexture(0, nullptr))) return false;

    const struct { DWORD stage; D3DTEXTURESTAGESTATETYPE type; DWORD value; } stages[] = {
        {0, D3DTSS_COLOROP, D3DTOP_SELECTARG1}, {0, D3DTSS_COLORARG1, D3DTA_DIFFUSE},
        {0, D3DTSS_ALPHAOP, D3DTOP_SELECTARG1}, {0, D3DTSS_ALPHAARG1, D3DTA_DIFFUSE},
        {0, D3DTSS_RESULTARG, D3DTA_CURRENT}, {1, D3DTSS_COLOROP, D3DTOP_DISABLE},
        {1, D3DTSS_ALPHAOP, D3DTOP_DISABLE},
    };
    for (const auto& stage : stages)
        if (FAILED(device.SetTextureStageState(stage.stage, stage.type, stage.value))) return false;

    const struct { D3DRENDERSTATETYPE type; DWORD value; } states[] = {
        {D3DRS_ZENABLE, D3DZB_TRUE}, {D3DRS_ZFUNC, D3DCMP_LESSEQUAL}, {D3DRS_ZWRITEENABLE, FALSE},
        {D3DRS_DEPTHBIAS, 0}, {D3DRS_SLOPESCALEDEPTHBIAS, 0}, {D3DRS_STENCILENABLE, FALSE},
        {D3DRS_ALPHATESTENABLE, FALSE}, {D3DRS_ALPHABLENDENABLE, TRUE},
        {D3DRS_SRCBLEND, D3DBLEND_SRCALPHA}, {D3DRS_DESTBLEND, D3DBLEND_INVSRCALPHA},
        {D3DRS_BLENDOP, D3DBLENDOP_ADD}, {D3DRS_SEPARATEALPHABLENDENABLE, FALSE},
        {D3DRS_COLORWRITEENABLE, D3DCOLORWRITEENABLE_RED | D3DCOLORWRITEENABLE_GREEN |
                                D3DCOLORWRITEENABLE_BLUE},
        {D3DRS_LIGHTING, FALSE}, {D3DRS_SPECULARENABLE, FALSE}, {D3DRS_FOGENABLE, FALSE},
        {D3DRS_CULLMODE, D3DCULL_NONE}, {D3DRS_FILLMODE, D3DFILL_SOLID},
        {D3DRS_SHADEMODE, D3DSHADE_GOURAUD}, {D3DRS_CLIPPING, TRUE},
        {D3DRS_CLIPPLANEENABLE, 0}, {D3DRS_SCISSORTESTENABLE, FALSE},
        {D3DRS_MULTISAMPLEANTIALIAS, TRUE}, {D3DRS_MULTISAMPLEMASK, ~0u},
        {D3DRS_VERTEXBLEND, D3DVBF_DISABLE}, {D3DRS_INDEXEDVERTEXBLENDENABLE, FALSE},
    };
    for (const auto& state : states)
        if (FAILED(device.SetRenderState(state.type, state.value))) return false;
    return true;
}

} // namespace

DrawResult draw(IDirect3DDevice9& device, const D3DMATRIX& worldViewProjection,
                const Mesh& mesh) noexcept {
    for (const auto& row : worldViewProjection.m)
        for (float value : row)
            if (!std::isfinite(value)) return DrawResult::Skipped;
    if (!compatible_depth(device)) return DrawResult::Skipped;

    IDirect3DStateBlock9* state = nullptr;
    if (FAILED(device.CreateStateBlock(D3DSBT_ALL, &state)) || !state) return DrawResult::Skipped;
    const bool submitted = set_draw_state(device, worldViewProjection) &&
        SUCCEEDED(device.DrawIndexedPrimitiveUP(D3DPT_TRIANGLELIST, 0,
            static_cast<UINT>(mesh.vertices.size()), static_cast<UINT>(triangles.size() / 3),
            triangles.data(), D3DFMT_INDEX16, mesh.vertices.data(), sizeof(Vertex)));
    const bool restored = SUCCEEDED(state->Apply()) || SUCCEEDED(state->Apply());
    state->Release();
    if (!restored) return DrawResult::RestoreFailed;
    return submitted ? DrawResult::Drawn : DrawResult::Skipped;
}

} // namespace artifactdecay::boundary
