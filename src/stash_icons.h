#pragma once
#include <d3d9.h>
#include <memory>

namespace stash {
// Local PDA backing shared by Notes and Stashes, plus optional thumbnails.
class Icons {
public:
    void prepare(const wchar_t* executable, bool equipmentEnabled) noexcept;
    void upload(IDirect3DDevice9& device, bool showStashes);
    void background(float w, float h) const;
    void pane(float x, float width, float height, float s) const;
    void close();
    IDirect3DTexture9* texture() const { return texture_; }
    IDirect3DTexture9* glass() const { return glass_; }
    IDirect3DTexture9* frame() const { return frame_; }
    IDirect3DTexture9* stats() const { return stats_; }
private:
    std::unique_ptr<BYTE[]> glassBlocks_, frameBlocks_, statBlocks_;
    IDirect3DTexture9* stats_ = nullptr;
    IDirect3DTexture9 *glass_ = nullptr, *frame_ = nullptr;
    std::unique_ptr<DWORD[]> pixels_;
    IDirect3DTexture9* texture_ = nullptr;
    bool tried_ = false, backingTried_ = false;
};
}
