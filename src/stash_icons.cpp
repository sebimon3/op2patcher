#include "stash_icons.h"
#include <bcrypt.h>
#include <cstring>
#include <cwchar>

namespace stash {
namespace {
constexpr DWORD width = 2048, height = 1024, length = 128+width*height*16;
bool verified(BYTE* bytes) {
    constexpr BYTE expected[] = {
        0x17,0x5e,0x35,0x8b,0xa7,0x33,0xc1,0x3b,0x75,0xf8,0x06,0x07,0x2b,0x5d,0x5e,0x03,
        0x37,0xf4,0x3a,0xba,0x18,0x4f,0x30,0xb5,0x60,0xcb,0xf3,0xb6,0x01,0xdf,0x69,0x3c
    };
    BCRYPT_ALG_HANDLE alg{};
    if (BCryptOpenAlgorithmProvider(&alg,BCRYPT_SHA256_ALGORITHM,nullptr,0)<0) return false;
    BYTE digest[32]{};
    auto status = BCryptHash(alg,nullptr,0,bytes,length,digest,sizeof digest);
    BCryptCloseAlgorithmProvider(alg,0);
    return status>=0 && !std::memcmp(expected,digest,sizeof digest);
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

void Icons::prepare(const wchar_t* executable) noexcept {
    wchar_t file[1024];
    if (!executable || wcsnlen(executable,_countof(file))>=_countof(file)) return;
    wcscpy_s(file,executable);
    auto* name = std::wcsrchr(file,L'\\');
    if (!name) return;
    *name = 0;
    auto* bin = std::wcsrchr(file,L'\\');
    if (!bin || _wcsicmp(bin,L"\\bin") || bin-file>900) return;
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
    if (!ok || !verified(bytes.get())) return;
    pixels_.reset(new(std::nothrow) DWORD[width*height]);
    if (pixels_) for (unsigned i=0;i<width*height;++i)
        pixels_[i] = thumbnail(bytes.get()+128+i*16);
}

void Icons::upload(IDirect3DDevice9& device) {
    if (!pixels_ || tried_) return;
    tried_ = true;
    IDirect3DTexture9* texture{};
    if (FAILED(device.CreateTexture(width,height,1,D3DUSAGE_DYNAMIC,D3DFMT_A8R8G8B8,
                                    D3DPOOL_DEFAULT,&texture,nullptr))) return;
    D3DLOCKED_RECT bits{};
    if (SUCCEEDED(texture->LockRect(0,&bits,nullptr,D3DLOCK_DISCARD))) {
        const bool ok = bits.pBits && bits.Pitch>=int(width*sizeof(DWORD));
        if (ok) for (unsigned y=0;y<height;++y)
            std::memcpy(static_cast<BYTE*>(bits.pBits)+size_t(y)*bits.Pitch,pixels_.get()+y*width,width*sizeof(DWORD));
        if (SUCCEEDED(texture->UnlockRect(0)) && ok) {
            texture_ = texture;
            return;
        }
    }
    texture->Release();
}

void Icons::close() {
    if (texture_) texture_->Release();
    texture_ = nullptr;
    tried_ = false;
}
}
