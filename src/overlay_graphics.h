#pragma once

#include "overlay_panel.h"
#include "wiki_panel.h"
#include "notes_panel.h"
#include <d3d9.h>

struct ImGuiContext;

namespace overlay {

class Graphics {
public:
    struct Frame {
        HWND window = nullptr;
        UINT width = 0;
        UINT height = 0;
    };

    Graphics() = default;
    Graphics(const Graphics&) = delete;
    Graphics& operator=(const Graphics&) = delete;
    // Only the engine's frame thread may call these functions.
    bool inspect(IDirect3DDevice9& device, Frame& frame);
    bool draw_wiki(IDirect3DDevice9& device, const Frame& frame, uint64_t now,
                   wiki::Panel& reader, const wiki::Offer& offer);
    notes::Panel notebook;
    bool draw_notes(IDirect3DDevice9& device, const Frame& frame, uint64_t now,
                    const wiki::Cursor& cursor, const Status& status, Requests& requests);
    void notes_key(unsigned scan, bool down, HKL layout, uint64_t now);
    void notes_layout();
    void notes_mouse(float x, float y, unsigned offset, LONG data);
    bool draw(IDirect3DDevice9& device, const Frame& frame, uint64_t now,
              const Status& status, Requests& requests, const artifactdecay::Sample& decay = {});
    void draw_decay_hud(IDirect3DDevice9& device, const Frame& frame, uint64_t now,
                        const artifactdecay::Hud& hud);
    void motion(float dx, float dy, const Frame& frame);
    void button(unsigned index, bool down);
    void wheel(float delta);
    void close();
    void invalidate_before_reset(IDirect3DDevice9& device);
    void reset_result(IDirect3DDevice9& device, HRESULT result);
    void shutdown();

private:
    bool init(IDirect3DDevice9& device);
    void prepare_frame(const Frame& frame, uint64_t now);
    Panel panel_;
    ImGuiContext* context_ = nullptr;
    IDirect3DDevice9* device_ = nullptr;
    bool resetting_ = false;
    bool active_ = false;
    bool editing_ = false;
    uint64_t lastFrame_ = 0;
    float x_ = 0, y_ = 0;
};

} // namespace overlay
