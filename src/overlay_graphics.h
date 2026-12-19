#pragma once

#include "overlay_panel.h"
#include "wiki_panel.h"
#include "notes_panel.h"
#include "stash_panel.h"
#include "rolling_picker.h"
#include <d3d9.h>
#include <chrono>
#include <deque>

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
    stash::Panel stashes;
    rolling::Picker picker;
    int choice=-1;
    uint32_t pdaTabs=0;
    std::string completion;
    uint64_t completionUntil=0;
    std::deque<std::string> pendingCompletions;
    void notify(std::string message,uint64_t now,bool visible) {
        if (!message.empty()) pendingCompletions.push_back(std::move(message));
        if (visible && now>=completionUntil && !pendingCompletions.empty()) {
            completion=std::move(pendingCompletions.front());
            pendingCompletions.pop_front();
            completionUntil=now+5500;
        }
    }
    bool draw_notes(IDirect3DDevice9& device, const Frame& frame, uint64_t now,
                    const wiki::Cursor& cursor, const Status& status, Requests& requests, bool showStashes = false, bool artifacts = false, bool items = false);
    void notes_key(unsigned scan, bool down, HKL layout, uint64_t now);
    void notes_layout();
    void notes_mouse(float x, float y, unsigned offset, LONG data, bool forwardRight);
    void cancel_editor_mouse();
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
    void prepare_frame(const Frame& frame);
    Panel panel_;
    ImGuiContext* context_ = nullptr;
    IDirect3DDevice9* device_ = nullptr;
    bool resetting_ = false;
    bool active_ = false;
    bool editing_ = false;
    std::chrono::steady_clock::time_point lastFrame_{};
    float x_ = 0, y_ = 0;
};

} // namespace overlay
