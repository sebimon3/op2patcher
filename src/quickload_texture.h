#pragma once
#include "quickload_dds.h"
#include <d3d9.h>
#include <cstdio>

namespace quickload::texture {
using Tex = IDirect3DTexture9;
struct Info { UINT width, height, depth, levels, format, resource, file; };
using DecodeFn = HRESULT(WINAPI*)(IDirect3DDevice9*, const void*, UINT, UINT, UINT, UINT, DWORD,
    D3DFORMAT, D3DPOOL, DWORD, DWORD, D3DCOLOR, Info*, PALETTEENTRY*, Tex**);
using CopyFn = Tex*(*)(Tex*, D3DFORMAT*, int, unsigned*, unsigned*);
using LoadFn = IDirect3DBaseTexture9*(*)(void*, const char*, unsigned*);
inline DecodeFn nativeDecode;
inline CopyFn nativeCopy;
inline LoadFn nativeLoad;
inline wchar_t root[1024]{};

struct Batch {
    dds::Sequence files;
    Tex* system = nullptr;
    Tex* managed = nullptr;
    Info info{};
    unsigned frame = 0, size = 0;
    unsigned checks = 0, reuses = 0;
    unsigned long long checkTicks = 0;
    bool qualify(const void* input, unsigned bytes) {
#ifdef OP2_QUICKLOAD_SHADOW
        LARGE_INTEGER start, end;
        QueryPerformanceCounter(&start);
#endif
        const bool ok = files.accept(root, frame, input, bytes);
#ifdef OP2_QUICKLOAD_SHADOW
        QueryPerformanceCounter(&end);
        checkTicks += end.QuadPart - start.QuadPart;
        ++checks;
#endif
        return ok;
    }
    bool failed = false, decoded = false, copied = false;
    ~Batch() {
        if (managed) managed->Release();
        if (system) system->Release();
    }
};
inline thread_local Batch* batch;
inline thread_local Batch* active;
struct Scope {
    Batch*& ref;
    Batch* old;
    Scope(Batch*& target, Batch* value) : ref(target), old(target) { ref = value; }
    ~Scope() { ref = old; }
};

inline bool full(Tex* texture, D3DPOOL pool, IDirect3DDevice9* device) {
    D3DSURFACE_DESC d{};
    IDirect3DDevice9* owner = nullptr;
    if (!device || !texture || texture->GetType() != D3DRTYPE_TEXTURE || texture->GetLevelCount() != 1 ||
        FAILED(texture->GetLevelDesc(0, &d)) || d.Width != dds::width || d.Height != dds::height ||
        d.Format != D3DFMT_A8R8G8B8 || d.Pool != pool || d.Usage ||
        FAILED(texture->GetDevice(&owner)) || !owner) return false;
    const bool match = owner == device;
    owner->Release();
    return match;
}

inline bool matches(Tex* texture, const void* input) {
    D3DLOCKED_RECT lock{};
    if (FAILED(texture->LockRect(0, &lock, nullptr, D3DLOCK_READONLY))) return false;
    bool ok = lock.pBits && lock.Pitch >= int(dds::stride);
    for (unsigned y = 0; ok && y < dds::height; ++y)
        ok = !std::memcmp(static_cast<const char*>(lock.pBits) + size_t(y) * lock.Pitch,
                          static_cast<const char*>(input) + 128 + y * dds::stride, dds::stride);
    return SUCCEEDED(texture->UnlockRect(0)) && ok;
}

inline HRESULT WINAPI decode(IDirect3DDevice9* device, const void* input, UINT bytes, UINT w, UINT h,
    UINT levels, DWORD usage, D3DFORMAT format, D3DPOOL pool, DWORD filter, DWORD mip, D3DCOLOR key,
    Info* info, PALETTEENTRY* palette, Tex** result) {
    auto* b = active;
    Scope suspend(active, nullptr);
    const auto stock = [&]() {
        return nativeDecode(device,input,bytes,w,h,levels,usage,format,pool,filter,mip,key,info,palette,result);
    };
    if (!b || b->failed) return stock();
    if (b->decoded || !device || w != 0xfffffffeu || h != w || levels != 1 || usage ||
        format != D3DFMT_A8R8G8B8 || pool != D3DPOOL_SYSTEMMEM || filter != 0xffffffffu ||
        mip != filter || key || !info || palette || !result ||
        !b->qualify(input, bytes)) {
        b->failed = true;
        return stock();
    }
    b->decoded = true;
    if (b->frame == 1) {
        const auto hr = stock();
        if (hr == D3D_OK && full(*result, pool, device) && matches(*result, b->files.pixels())) {
            b->info = *info;
            b->system = *result;
            b->system->AddRef();
        } else b->failed = true;
        return hr;
    }
    if (!full(b->system, pool, device) || !full(b->managed, D3DPOOL_MANAGED, device) ||
        device->TestCooperativeLevel() != D3D_OK) {
        b->failed = true;
        return stock();
    }
    b->system->AddRef();
    *info = b->info;
    *result = b->system;
    return D3D_OK;
}

inline Tex* copy(Tex* src, D3DFORMAT* fmt, int skip, unsigned* w, unsigned* h) {
    auto* b = active;
    Scope suspend(active, nullptr);
    const auto stock = [&]() { return nativeCopy(src, fmt, skip, w, h); };
    if (!b || b->failed) return stock();
    if (!b->decoded || b->copied || !src || src != b->system || !fmt ||
        *fmt != D3DFMT_A8R8G8B8 || skip || !w || !h) {
        b->failed = true;
        return stock();
    }
    b->copied = true;
    if (b->frame == 1) {
        auto* result = stock();
        IDirect3DDevice9* owner = nullptr;
        if (*fmt == D3DFMT_A8R8G8B8 && *w == dds::width && *h == dds::height &&
            SUCCEEDED(src->GetDevice(&owner)) && full(result, D3DPOOL_MANAGED, owner) &&
            matches(result, b->files.pixels())) {
            b->managed = result;
            result->AddRef();
        } else b->failed = true;
        if (owner) owner->Release();
        return result;
    }
    *w = dds::width;
    *h = dds::height;
    b->managed->AddRef();
    return b->managed;
}

inline IDirect3DBaseTexture9* load(void* self, const char* name, unsigned* size) {
    auto fn = (*reinterpret_cast<LoadFn**>(self))[7];
    auto* b = batch;
    Scope suspend(batch, nullptr);
    Scope frame(active, nullptr);
    if (!b || b->failed || b->frame >= 15) return fn(self, name, size);
    char expected[32];
    sprintf_s(expected, "ui\\ui_load%u", ++b->frame);
    if (fn != nativeLoad || !name || !size || std::strcmp(name, expected)) {
        b->failed = true;
        return fn(self, name, size);
    }
    if (b->frame == 6) {
        b->files.accept(root, 6, nullptr, 0);
        return fn(self, name, size);
    }
    b->decoded = b->copied = false;
    active = b;
    auto* result = fn(self, name, size);
    if (b->frame == 1 && result) b->size = *size;
    if (!result || !b->copied || result != b->managed || !b->size || *size != b->size) b->failed = true;
    else if (b->frame != 1 && !b->failed) ++b->reuses;
    return result;
}
}
