#pragma once
#include <d3d9.h>
#include <memory>

namespace stash {
// Optional thumbnails from the local stock equipment sheet. The loader
// prepares one small image before rendering starts. No I/O during PDA draws.
class Icons {
public:
    void prepare(const wchar_t* executable) noexcept;
    void upload(IDirect3DDevice9& device);
    void close();
    IDirect3DTexture9* texture() const { return texture_; }
private:
    std::unique_ptr<DWORD[]> pixels_;
    IDirect3DTexture9* texture_ = nullptr;
    bool tried_ = false;
};
}
