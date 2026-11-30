#include "crosshair_armed_frame.h"
#include "crosshair_armed_protocol.h"
#include "crosshair_fallback_protocol.h"
#include "crosshair_live.h"

#include <atomic>
#include <climits>
#include <limits>

extern "C" void ArmedLinesEntry();
extern "C" void ArmedTextureEntry();
extern "C" void UnarmedExportEntry();

namespace {
using namespace crosshairarmed;

std::atomic<uintptr_t> gameBase{0};
std::atomic_flag initializing = ATOMIC_FLAG_INIT;
std::atomic<bool> restoreFailed{false};
crosshair::Appearance profile;
const crosshair::LiveState* liveState = nullptr;
crosshair::TextureMipmaps unarmedMips;

IDirect3DTexture9* upload_texture(IDirect3DDevice9& device) {
    constexpr auto side = crosshair::textureSide;
    IDirect3DTexture9* uploaded = nullptr;
    if (FAILED(device.CreateTexture(side, side, crosshair::textureMipLevels, 0, D3DFMT_A8R8G8B8,
                                    D3DPOOL_MANAGED, &uploaded, nullptr))) return nullptr;
    size_t offset = 0;
    for (UINT level = 0; level < crosshair::textureMipLevels; ++level) {
        D3DLOCKED_RECT mapped{};
        if (FAILED(uploaded->LockRect(level, &mapped, nullptr, 0))) {
            uploaded->Release();
            return nullptr;
        }
        const UINT extent = side >> level;
        const size_t rowBytes = extent * sizeof(uint32_t);
        const bool valid = mapped.pBits && mapped.Pitch >= static_cast<INT>(rowBytes);
        if (valid) {
            for (UINT y = 0; y < extent; ++y)
                std::memcpy(static_cast<std::byte*>(mapped.pBits) + y * mapped.Pitch,
                            unarmedMips.data() + offset + y * extent, rowBytes);
        }
        if (FAILED(uploaded->UnlockRect(level)) || !valid) {
            uploaded->Release();
            return nullptr;
        }
        offset += extent * extent;
    }
    return uploaded;
}

bool draw_custom(IDirect3DDevice9& device, DrawPath path, uintptr_t returnPc,
                 const std::byte* frame, HRESULT& status) noexcept {
    DrawInput input{};
    if (restoreFailed.load(std::memory_order_relaxed) ||
        !read_draw(path, gameBase.load(std::memory_order_acquire), returnPc, frame, input)) return false;
    try {
        auto appearance = profile;
        if (liveState) {
            thread_local crosshair::ArmedWords last{};
            crosshair::ArmedWords fresh{};
            if (liveState->read_armed(fresh)) last = fresh;
            if (last[0] != 1) return false;
            appearance = crosshair::decode_armed(last);
        }
        appearance = apply_target_rgb(appearance, input.targetRgb);
        const auto vertices = crosshairfallback::build_vertices(appearance, input.frame,
                                                                input.pixelScale, input.additionalGap);
        const auto result = crosshairfallback::draw(device, input.frame, vertices);
        if (!result.restored) {
            if (!restoreFailed.exchange(true, std::memory_order_relaxed))
                OutputDebugStringA("OP2 armed reticle: Direct3D state restore failed; custom draws disabled.\n");
            status = E_FAIL;
            return true;
        }
        status = result.status;
        return result.submitted;
    } catch (...) {
        // Geometry allocations occur before any device state changes.
        return false;
    }
}

bool valid_slot(uint64_t slot) {
    MEMORY_BASIC_INFORMATION memory{};
    return slot && slot % alignof(void*) == 0 &&
        VirtualQuery(reinterpret_cast<const void*>(slot), &memory, sizeof(memory)) == sizeof(memory) &&
        memory.State == MEM_COMMIT && memory.Type == MEM_PRIVATE && memory.Protect == PAGE_READWRITE;
}

bool valid_live_state(uint64_t address) {
    if (!address) return true;
    MEMORY_BASIC_INFORMATION memory{};
    const auto* state = reinterpret_cast<const crosshair::LiveState*>(address);
    return address % alignof(crosshair::LiveState) == 0 &&
        VirtualQuery(state, &memory, sizeof(memory)) == sizeof(memory) &&
        memory.State == MEM_COMMIT && memory.Type == MEM_MAPPED && memory.Protect == PAGE_READONLY &&
        memory.RegionSize >= sizeof(*state) &&
        address - reinterpret_cast<uint64_t>(memory.BaseAddress) <= memory.RegionSize - sizeof(*state);
}

bool is_unarmed_hud_draw(uintptr_t base, uintptr_t pc, const std::byte* frame) {
    if (!base || pc != base + crosshairfallback::kNativeContinueRva) return false;
    // The verified unarmed function reserves 0x328 bytes and pushes RSI,
    // RDI. Require the exact false-branch dispatcher and the HUD caller.
    constexpr size_t unarmedStack = 0x338;
    uintptr_t parent = 0, hud = 0;
    std::memcpy(&parent, frame + unarmedStack, sizeof(parent));
    if (parent != base + 0x5ce163) return false;
    std::memcpy(&hud, frame + unarmedStack + sizeof(parent) + dispatcherStack, sizeof(hud));
    return hud == base + hudReturnRva;
}
} // namespace

extern "C" HRESULT WINAPI DrawArmedLines(IDirect3DDevice9* device, D3DPRIMITIVETYPE primitive,
    UINT startVertex, UINT count, uintptr_t returnPc, const std::byte* frame) noexcept {
    HRESULT status = S_OK;
    if (primitive == D3DPT_LINELIST && count == 5 &&
        draw_custom(*device, DrawPath::Lines, returnPc, frame, status)) return status;
    return device->DrawPrimitive(primitive, startVertex, count);
}

extern "C" HRESULT WINAPI DrawArmedTexture(IDirect3DDevice9* device, D3DPRIMITIVETYPE primitive,
    INT baseVertex, UINT minVertex, UINT vertexCount, UINT startIndex, UINT count,
    uintptr_t returnPc, const std::byte* frame) noexcept {
    HRESULT status = S_OK;
    if (primitive == D3DPT_TRIANGLELIST && minVertex == 0 && vertexCount == 4 &&
        startIndex == 0 && count == 2 &&
        draw_custom(*device, DrawPath::Textured, returnPc, frame, status)) return status;
    return device->DrawIndexedPrimitive(primitive, baseVertex, minVertex, vertexCount, startIndex, count);
}

extern "C" HRESULT WINAPI DrawUnarmedExport(IDirect3DDevice9* device, D3DPRIMITIVETYPE primitive,
    INT baseVertex, UINT minVertex, UINT vertexCount, UINT startIndex, UINT count,
    uintptr_t returnPc, const std::byte* frame) noexcept {
    if (primitive == D3DPT_TRIANGLELIST && minVertex == 0 && vertexCount == 4 &&
        startIndex == 0 && count == 2 && !restoreFailed.load(std::memory_order_relaxed) &&
        is_unarmed_hud_draw(gameBase.load(std::memory_order_acquire), returnPc, frame)) {
        if (auto* texture = upload_texture(*device)) {
            const auto result = crosshairfallback::draw_native_quad(*device, *texture, baseVertex);
            texture->Release();
            if (!result.restored) {
                if (!restoreFailed.exchange(true, std::memory_order_relaxed))
                    OutputDebugStringA("OP2 unarmed reticle: Direct3D state restore failed; custom draws disabled.\n");
                return E_FAIL;
            }
            if (result.submitted) return result.status;
        }
    }
    return device->DrawIndexedPrimitive(primitive, baseVertex, minVertex, vertexCount, startIndex, count);
}

extern "C" __declspec(dllexport) DWORD WINAPI InitializeArmedReticle(const InitRequest* request) noexcept {
    if (!request || request->protocolVersion != version ||
        request->size != sizeof(InitRequest) + (request->unarmedSlot ? sizeof(crosshair::TexturePixels) : 0) ||
        !request->gameBase ||
        request->gameBase > (std::numeric_limits<uintptr_t>::max)() - crosshairfallback::kNativeContinueRva ||
        request->shape > static_cast<uint32_t>(crosshair::Shape::CrossDot) || request->outline > 1 ||
        request->length > INT_MAX || request->gap > INT_MAX || request->thickness > INT_MAX ||
        request->dotSize > INT_MAX || request->outlineWidth > INT_MAX || request->inwardReach > 96 ||
        !valid_live_state(request->liveState)) return 0;
    const bool armed = request->slots[0] || request->slots[1];
    if ((!armed && !request->unarmedSlot) || (request->liveState && !armed) ||
        (armed && (request->slots[0] == request->slots[1] ||
                   !valid_slot(request->slots[0]) || !valid_slot(request->slots[1]))) ||
        (request->unarmedSlot && (request->unarmedSlot == request->slots[0] ||
                                 request->unarmedSlot == request->slots[1] ||
                                 !valid_slot(request->unarmedSlot)))) return 0;
    const crosshair::Appearance appearance{
        static_cast<crosshair::Shape>(request->shape), static_cast<int>(request->length),
        static_cast<int>(request->gap), static_cast<int>(request->thickness),
        static_cast<int>(request->dotSize), request->outline != 0, request->color,
        request->outlineColor, static_cast<int>(request->outlineWidth), static_cast<int>(request->inwardReach)
    };
    try {
        std::string error;
        if (!crosshair::valid_appearance(appearance, error)) return 0;
    } catch (...) {
        return 0;
    }
    if (initializing.test_and_set(std::memory_order_acquire)) return 0;

    auto* lines = reinterpret_cast<void* volatile*>(request->slots[0]);
    auto* texture = reinterpret_cast<void* volatile*>(request->slots[1]);
    auto* unarmed = reinterpret_cast<void* volatile*>(request->unarmedSlot);
    if ((armed && (InterlockedCompareExchangePointer(lines, nullptr, nullptr) ||
                   InterlockedCompareExchangePointer(texture, nullptr, nullptr))) ||
        (unarmed && InterlockedCompareExchangePointer(unarmed, nullptr, nullptr))) return 0;
    HMODULE self = nullptr;
    if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_PIN,
                            reinterpret_cast<LPCWSTR>(&InitializeArmedReticle), &self)) return 0;

    profile = appearance;
    liveState = reinterpret_cast<const crosshair::LiveState*>(request->liveState);
    if (unarmed) {
        crosshair::TexturePixels straight;
        std::memcpy(straight.data(), reinterpret_cast<const std::byte*>(request) + sizeof(*request), sizeof(straight));
        crosshair::premultiply_and_filter(straight, unarmedMips);
    }
    gameBase.store(request->gameBase, std::memory_order_release);
    if ((armed && (InterlockedCompareExchangePointer(lines, reinterpret_cast<void*>(&ArmedLinesEntry), nullptr) ||
                   InterlockedCompareExchangePointer(texture, reinterpret_cast<void*>(&ArmedTextureEntry), nullptr))) ||
        (unarmed && InterlockedCompareExchangePointer(unarmed, reinterpret_cast<void*>(&UnarmedExportEntry), nullptr)))
        return 0;
    return initialized;
}
