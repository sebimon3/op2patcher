#include "stash_icons.h"
#include "imgui.h"
#include <bcrypt.h>
#include <cstring>
#include <cwchar>
#include <cmath>

namespace stash {
namespace {
constexpr DWORD atlasWidth = 8192, atlasHeight = 4096, length = 128+atlasWidth*atlasHeight;
constexpr DWORD width = atlasWidth/4, height = atlasHeight/4;
constexpr BYTE equipment[] = {
        0x17,0x5e,0x35,0x8b,0xa7,0x33,0xc1,0x3b,0x75,0xf8,0x06,0x07,0x2b,0x5d,0x5e,0x03,
        0x37,0xf4,0x3a,0xba,0x18,0x4f,0x30,0xb5,0x60,0xcb,0xf3,0xb6,0x01,0xdf,0x69,0x3c
};
bool verified(BYTE* bytes, DWORD size, const BYTE (&expected)[32]) {
    BCRYPT_ALG_HANDLE alg{};
    if (BCryptOpenAlgorithmProvider(&alg,BCRYPT_SHA256_ALGORITHM,nullptr,0)<0) return false;
    BYTE digest[32]{};
    auto status = BCryptHash(alg,nullptr,0,bytes,size,digest,sizeof digest);
    BCryptCloseAlgorithmProvider(alg,0);
    return status>=0 && !std::memcmp(expected,digest,sizeof digest);
}

// Read only the pinned stock DDS entries. Keep the glass sheet and a small
// block-aligned cutout of the PDA frame; no file access in the draw path.
void backing(wchar_t* file, wchar_t* suffix, size_t capacity,
             std::unique_ptr<BYTE[]>& glass, std::unique_ptr<BYTE[]>& frame,
             std::unique_ptr<BYTE[]>& stats, bool equipmentEnabled) {
    constexpr BYTE screenHash[] = {
        0x76,0x40,0x8b,0x0f,0x4e,0x7a,0x01,0x9a,0x59,0x4f,0xcc,0xbc,0xcc,0x21,0x3e,0x2b,
        0x35,0xf5,0x82,0x75,0x7b,0x36,0x55,0x1b,0x1f,0xe2,0xf2,0x2e,0x8b,0xff,0x37,0x83
    };
    constexpr BYTE frameHash[] = {
        0xc6,0xa9,0x15,0x0a,0xd8,0x65,0x70,0x3e,0xfd,0x82,0xe7,0x34,0xd9,0x3b,0x90,0x69,
        0x8e,0xc1,0x7a,0xec,0xe6,0x1f,0xa0,0x07,0x79,0xd3,0xb7,0xaf,0x8f,0x77,0x93,0x34
    };
    std::unique_ptr<BYTE[]> buf(new(std::nothrow) BYTE[2097280]);
    if (!buf) return;
    auto read = [&](DWORD offset,DWORD size,const BYTE (&hash)[32]) {
        HANDLE h = CreateFileW(file,GENERIC_READ,FILE_SHARE_READ,nullptr,OPEN_EXISTING,
                               FILE_FLAG_OPEN_REPARSE_POINT,nullptr);
        if (h==INVALID_HANDLE_VALUE) return false;
        BY_HANDLE_FILE_INFORMATION info{};
        DWORD got = 0;
        const bool ok = GetFileInformationByHandle(h,&info) &&
            !(info.dwFileAttributes & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT)) &&
            (offset || (!info.nFileSizeHigh && info.nFileSizeLow==size)) &&
            SetFilePointer(h,offset,nullptr,FILE_BEGIN)==offset &&
            ReadFile(h,buf.get(),size,&got,nullptr) && got==size && verified(buf.get(),size,hash);
        CloseHandle(h);
        return ok;
    };
    wcscpy_s(suffix,capacity,L"\\gamedata.db_textures_6");
    if (read(1019081437,1048704,screenHash)) {
        glass.reset(new(std::nothrow) BYTE[1024*1024]);
        if (glass) std::memcpy(glass.get(),buf.get()+128,1024*1024);
    }
    constexpr BYTE inventoryHash[] = {
        0xc6,0x24,0xd7,0xd7,0x24,0x35,0x9c,0xfd,0x78,0x83,0x9c,0xe0,0x81,0x61,0xf6,0xae,
        0x35,0x55,0x38,0xb5,0x21,0x65,0x68,0x09,0x19,0x06,0xd6,0x16,0x04,0xfa,0x7f,0xab
    };
    if (equipmentEnabled && read(1191362437,2097280,inventoryHash)) {
        stats.reset(new(std::nothrow) BYTE[128*128]);
        if (stats) for (int y=0;y<32;++y)
            std::memcpy(stats.get()+y*512,buf.get()+128+(16+y)*8192+1024*4,512);
    }
    wcscpy_s(suffix,capacity,L"\\gamedata\\textures\\ui\\ui_common.dds");
    if (read(0,2097280,frameHash)) {
        frame.reset(new(std::nothrow) BYTE[128*128]);
        if (frame) for (int y=0;y<32;++y)
            std::memcpy(frame.get()+y*512,buf.get()+128+(224+y)*8192+1668*4,512);
    }
}

IDirect3DTexture9* upload_blocks(IDirect3DDevice9& device, const BYTE* blocks, unsigned w, unsigned h) {
    IDirect3DTexture9* image{};
    if (!blocks || FAILED(device.CreateTexture(w,h,1,D3DUSAGE_DYNAMIC,D3DFMT_DXT5,
                                               D3DPOOL_DEFAULT,&image,nullptr))) return nullptr;
    D3DLOCKED_RECT bits{};
    if (SUCCEEDED(image->LockRect(0,&bits,nullptr,D3DLOCK_DISCARD))) {
        const unsigned rowBytes = (w/4)*16;
        const bool ok = bits.pBits && bits.Pitch>=int(rowBytes);
        if (ok) for (unsigned y=0;y<h/4;++y)
            std::memcpy(static_cast<BYTE*>(bits.pBits)+size_t(y)*bits.Pitch,blocks+y*rowBytes,rowBytes);
        if (SUCCEEDED(image->UnlockRect(0)) && ok) return image;
    }
    image->Release();
    return nullptr;
}

// Average a stock DXT5 block into one straight-alpha pixel. Weight colors
// by coverage so invisible padding doesn't leave a fringe on small icons.
DWORD thumbnail(const BYTE* block) {
    uint64_t indices;
    std::memcpy(&indices,block,8);
    if (!indices) return 0;
    indices >>= 16;
    unsigned alpha[8]{block[0],block[1],0,0,0,0,0,255};
    const unsigned n = alpha[0]>alpha[1] ? 7 : 5;
    for (unsigned i=1;i<n;++i) alpha[i+1] = ((n-i)*alpha[0]+i*alpha[1])/n;
    unsigned colors;
    std::memcpy(&colors,block+12,4);
    unsigned weights[4]{};
    for (int i=0;i<16;++i,indices>>=3,colors>>=2)
        weights[colors&3] += alpha[indices&7];
    const unsigned a = weights[0]+weights[1]+weights[2]+weights[3];
    if (!a) return 0;
    const unsigned first = block[8]+256*block[9], second = block[10]+256*block[11];
    const unsigned blend = 3*weights[0]+2*weights[2]+weights[3];
    auto channel = [&](unsigned shift,unsigned mask) {
        const auto sum = ((first>>shift)&mask)*blend+((second>>shift)&mask)*(3*a-blend);
        return sum*255/(3*a*mask);
    };
    return ((a+8)/16<<24) | (channel(11,31)<<16) | (channel(5,63)<<8) | channel(0,31);
}
}

void Icons::prepare(const wchar_t* executable, bool equipmentEnabled) noexcept {
    wchar_t file[1024];
    if (!executable || wcsnlen(executable,_countof(file))>=_countof(file)) return;
    wcscpy_s(file,executable);
    auto* name = std::wcsrchr(file,L'\\');
    if (!name) return;
    *name = 0;
    auto* bin = std::wcsrchr(file,L'\\');
    if (!bin || _wcsicmp(bin,L"\\bin") || bin-file>900) return;
    backing(file,bin,_countof(file)-(bin-file),glassBlocks_,frameBlocks_,statBlocks_,equipmentEnabled);
    if (!equipmentEnabled) return;
    wcscpy_s(bin,_countof(file)-(bin-file),L"\\gamedata\\textures\\ui\\ui_icon_equipment.dds");
    HANDLE handle = CreateFileW(file,GENERIC_READ,FILE_SHARE_READ,nullptr,OPEN_EXISTING,
                                FILE_FLAG_OPEN_REPARSE_POINT | FILE_FLAG_SEQUENTIAL_SCAN,nullptr);
    if (handle==INVALID_HANDLE_VALUE) return;
    BY_HANDLE_FILE_INFORMATION info{};
    DWORD got = 0;
    std::unique_ptr<BYTE[]> bytes(new(std::nothrow) BYTE[length]);
    bool ok = bytes && GetFileInformationByHandle(handle,&info) &&
              !(info.dwFileAttributes & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT)) &&
              !info.nFileSizeHigh && info.nFileSizeLow==length &&
              ReadFile(handle,bytes.get(),length,&got,nullptr) && got==length;
    CloseHandle(handle);
    if (!ok || !verified(bytes.get(),length,equipment)) return;
    equipmentDDS_ = std::move(bytes);
}

void Icons::upload(IDirect3DDevice9& device, bool showStashes) {
    if (!backingTried_) {
        backingTried_ = true;
        glass_ = upload_blocks(device,glassBlocks_.get(),1024,1024);
        frame_ = upload_blocks(device,frameBlocks_.get(),128,128);
    }
    if (!showStashes || tried_) return;
    tried_ = true;
    stats_ = upload_blocks(device,statBlocks_.get(),128,128);
    if (!equipmentDDS_) return;
    // Keep the original compressed texels across resets. All item views use
    // normalized UVs and the PDA's linear sampler scales each crop at draw time.
    const BYTE* blocks = equipmentDDS_.get()+128;
    texture_ = upload_blocks(device,blocks,atlasWidth,atlasHeight);
    if (texture_) return;

    // Older devices may not support an 8192-wide dynamic DXT5 texture.
    IDirect3DTexture9* texture{};
    if (FAILED(device.CreateTexture(width,height,1,D3DUSAGE_DYNAMIC,D3DFMT_A8R8G8B8,
                                    D3DPOOL_DEFAULT,&texture,nullptr))) return;
    D3DLOCKED_RECT bits{};
    if (SUCCEEDED(texture->LockRect(0,&bits,nullptr,D3DLOCK_DISCARD))) {
        const bool ok = bits.pBits && bits.Pitch>=int(width*sizeof(DWORD));
        if (ok) for (unsigned y=0;y<height;++y) {
            auto* row = reinterpret_cast<DWORD*>(static_cast<BYTE*>(bits.pBits)+size_t(y)*bits.Pitch);
            for (unsigned x=0;x<width;++x) row[x] = thumbnail(blocks+(y*width+x)*16);
        }
        if (SUCCEEDED(texture->UnlockRect(0)) && ok) {
            texture_ = texture;
            return;
        }
    }
    texture->Release();
}

void Icons::close() {
    if (stats_) stats_->Release();
    stats_ = nullptr;
    if (glass_) glass_->Release();
    if (frame_) frame_->Release();
    glass_ = frame_ = nullptr;
    if (texture_) texture_->Release();
    texture_ = nullptr;
    tried_ = backingTried_ = false;
}

void Icons::background(float w, float h) const {
    const auto origin = ImGui::GetWindowPos();
    if (glass_) ImGui::GetWindowDrawList()->AddImage(reinterpret_cast<ImTextureID>(glass_),origin,
        {origin.x+w,origin.y+h},{32.f/1024,85.f/1024},{992.f/1024,722.f/1024});
}

void Icons::pane(float x, float width, float height, float s) const {
    auto& draw = *ImGui::GetWindowDrawList();
    const auto origin = ImGui::GetWindowPos();
    const float inset = std::floor(.25f*s);
    const ImVec2 a{origin.x+x+inset,origin.y+inset}, b{origin.x+x+width-inset,origin.y+height-inset};
    draw.AddRectFilled(a,b,IM_COL32(48,46,48,70));
    if (frame_) {
        const float xs[]{a.x,a.x+s,b.x-s,b.x}, ys[]{a.y,a.y+s,b.y-s,b.y};
        // ui_pda_frame_sub starts at (1670,920) in ui_common. The DXT
        // crop starts at (1668,896). Inset half a texel to avoid edge bleed.
        for (int y=0;y<3;++y) for (int x=0;x<3;++x) {
            const float u = 2+x*32.f, v = 24+y*32.f;
            draw.AddImage(reinterpret_cast<ImTextureID>(frame_),{xs[x],ys[y]},{xs[x+1],ys[y+1]},
                {(u+.5f)/128,(v+.5f)/128},{(u+31.5f)/128,(v+31.5f)/128},IM_COL32(255,255,255,80));
        }
    }
    draw.AddRect(a,b,IM_COL32(8,8,9,220));
}
}
