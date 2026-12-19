#include "overlay_graphics.h"
#include "imgui.h"
#include "imgui_internal.h"
#include "backends/imgui_impl_dx9.h"
#include "style.h"

#include <algorithm>
#include <cstdio>

namespace overlay {
namespace {

class ContextScope {
public:
    explicit ContextScope(ImGuiContext* current) : previous_(ImGui::GetCurrentContext()) {
        ImGui::SetCurrentContext(current);
    }
    ~ContextScope() { ImGui::SetCurrentContext(previous_); }
private:
    ImGuiContext* previous_;
};

} // namespace

bool Graphics::inspect(IDirect3DDevice9& device, Frame& frame) {
    frame = {};
    if ((resetting_ && device_ == &device) || device.TestCooperativeLevel() != D3D_OK) return false;
    D3DDEVICE_CREATION_PARAMETERS parameters{};
    if (FAILED(device.GetCreationParameters(&parameters)) || !parameters.hFocusWindow ||
        IsIconic(parameters.hFocusWindow)) return false;
    IDirect3DSurface9* target = nullptr;
    IDirect3DSurface9* backbuffer = nullptr;
    D3DSURFACE_DESC info{};
    const bool match = SUCCEEDED(device.GetRenderTarget(0, &target)) && target &&
        SUCCEEDED(device.GetBackBuffer(0, 0, D3DBACKBUFFER_TYPE_MONO, &backbuffer)) &&
        target == backbuffer && SUCCEEDED(backbuffer->GetDesc(&info)) &&
        info.Width && info.Height;
    if (backbuffer) backbuffer->Release();
    if (target) target->Release();
    if (match) frame = {parameters.hFocusWindow, info.Width, info.Height};
    return match;
}

bool Graphics::init(IDirect3DDevice9& device) {
    if (device_ && device_ != &device) shutdown();
    if (context_) return true;
    const auto previous = ImGui::GetCurrentContext();
    context_ = ImGui::CreateContext();
    ImGui::SetCurrentContext(context_);
    ImGui::GetIO().IniFilename = nullptr;
    ImGui::GetIO().LogFilename = nullptr;
    ImGui::GetIO().MouseDrawCursor = true;
    style::apply();
    const bool ok = ImGui_ImplDX9_Init(&device);
    ImGui::SetCurrentContext(previous);
    // CreateContext only selects the new context if there was no current one.
    // Restore explicitly after the temporary override.
    if (!ok) {
        ImGui::DestroyContext(context_);
        context_ = nullptr;
        return false;
    }
    device_ = &device;
    return true;
}

void Graphics::prepare_frame(const Frame& frame) {
    auto& io = ImGui::GetIO();
    io.DisplaySize = ImVec2(static_cast<float>(frame.width), static_cast<float>(frame.height));
    // Multiple frames may share a GetTickCount64 tick. Never charge each
    // of them a full 60 Hz frame of key repeat or double-click time.
    const auto now = std::chrono::steady_clock::now();
    io.DeltaTime = lastFrame_ == decltype(lastFrame_){} ? 1.0f/60.0f :
        std::clamp(std::chrono::duration<float>(now-lastFrame_).count(), .000001f, .1f);
    lastFrame_ = now;
    ImGui_ImplDX9_NewFrame();
}

bool Graphics::draw(IDirect3DDevice9& device, const Frame& frame, uint64_t now,
                    const Status& status, Requests& requests, const artifactdecay::Sample& decay) {
    if (!init(device)) return false;
    ContextScope scope(context_);
    prepare_frame(frame);
    auto& io = ImGui::GetIO();
    io.MouseDrawCursor = true;
    if (!active_) {
        active_ = true;
        x_ = io.DisplaySize.x * .5f;
        y_ = io.DisplaySize.y * .5f;
    }
    io.AddMousePosEvent(x_, y_);
    ImGui::NewFrame();
    const bool stayOpen = picker.active ? picker.draw(device,status.saves,choice)
                                        : !panel_.draw(status, requests, decay);
    ImGui::Render();
    ImGui_ImplDX9_RenderDrawData(ImGui::GetDrawData());
    if (!stayOpen) close();
    return stayOpen;
}

bool Graphics::draw_wiki(IDirect3DDevice9& device, const Frame& frame, uint64_t now,
                         wiki::Panel& reader, const wiki::Offer& offer) {
    if (!init(device)) return false;
    ContextScope scope(context_);
    prepare_frame(frame);
    ImGui::GetIO().MouseDrawCursor = false;
    ImGui::NewFrame();
    auto& skin = stashes.icons;
    skin.upload(device,false);
    const wiki::Layout l(float(frame.width),float(frame.height));
    const float w = l.w-2*l.inset(), h = l.bottom()-l.header();
    ImGui::SetNextWindowPos({l.inset(),l.header()});
    ImGui::SetNextWindowSize({w,h});
    ImGui::PushStyleColor(ImGuiCol_WindowBg,IM_COL32(23,23,24,255));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding,0.f);
    ImGui::Begin("##WikiGlass",nullptr,ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoInputs |
        ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoFocusOnAppearing);
    skin.background(w,h);
    skin.pane(0,w,h,l.pad()*1.5f);
    ImGui::End();
    ImGui::PopStyleVar();
    ImGui::PopStyleColor();
    reader.display(device, float(frame.width), float(frame.height), offer);
    ImGui::Render();
    ImGui_ImplDX9_RenderDrawData(ImGui::GetDrawData());
    return true;
}

bool Graphics::draw_notes(IDirect3DDevice9& device, const Frame& frame, uint64_t now,
                          const wiki::Cursor& cursor, const Status& status, Requests& requests, bool showStashes, bool artifacts, bool items) {
    if (!init(device)) return false;
    ContextScope scope(context_);
    editing_ = true;
    notebook.prepare(now);
    prepare_frame(frame);
    auto& io = ImGui::GetIO();
    io.MouseDrawCursor = false;
    io.AddMousePosEvent(cursor.x*frame.width/1024, cursor.y*frame.height/768);
    ImGui::NewFrame();
    stashes.icons.upload(device,stashes.observing);
    stashes.connect((pdaTabs&PdaNotes)?&notebook:nullptr,status.notebook,requests.notebook,
                    status.stashNames,requests.stashNames,(pdaTabs&PdaItems)!=0);
    const notes::EmbedCallbacks embeds{
        [&](const std::string& id,const std::string&,ImVec2 pos,float size) {
            if (!stashes.observing) return;
            stash::browser::request(true);
            auto catalog=stash::browser::catalog();
            if (!catalog || !catalog->ids.count(id) || !stashes.icons.texture()) return;
            const auto& item=catalog->rows[catalog->ids.at(id)].item;
            if (!item.width || !item.height) return;
            const auto scale=size/std::max(item.width,item.height);
            const float dx=(size-scale*item.width)*.5f,dy=(size-scale*item.height)*.5f;
            ImGui::GetWindowDrawList()->AddImage(reinterpret_cast<ImTextureID>(stashes.icons.texture()),
                {pos.x+dx,pos.y+dy},{pos.x+size-dx,pos.y+size-dy},
                {(item.x*50+2)/8192.f,(item.y*50+2)/4096.f},
                {((item.x+item.width)*50-2)/8192.f,((item.y+item.height)*50-2)/4096.f});
        },
        [&](const std::string& id,const std::string& name){stashes.context(id,name);}
    };
    const bool keep = (showStashes || artifacts || items) ? stashes.draw(now,notebook.face,notebook.heading,status.stashNames,requests.stashNames,artifacts,items)
                                  : notebook.draw(status.notebook, requests.notebook,stashes.icons,embeds);
    if (!showStashes && !artifacts && !items) {
        ImGui::PushFont(notebook.face,std::max(9.f,std::round(std::min(frame.height/55.f,frame.width/105.f))));
        stashes.menu(true);
        ImGui::PopFont();
    }
    ImGui::Render();
    ImGui_ImplDX9_RenderDrawData(ImGui::GetDrawData());
    return keep;
}

void Graphics::notes_key(unsigned scan, bool down, HKL layout, uint64_t now) {
    if (!editing_) return;
    ContextScope scope(context_);
    notebook.key(scan,down,layout,now);
    if (scan==0x38) stashes.alt(down); // Left Alt only; right Alt types AltGr characters.
}

void Graphics::notes_layout() {
    if (!editing_) return;
    stashes.cancel_drag();
    stashes.alt(false);
    ContextScope scope(context_);
    notebook.reset_keys();
}

void Graphics::cancel_editor_mouse() {
    if (!editing_) return;
    stashes.cancel_drag();
    ContextScope scope(context_);
    // A synthetic release over a button could commit a click. Cancel
    // mouse ownership and queued mouse events, preserving keyboard input.
    auto& queue = context_->InputEventsQueue;
    int kept = 0;
    for (int i = 0; i < queue.Size; ++i)
        if (queue[i].Source != ImGuiInputSource_Mouse) queue[kept++] = queue[i];
    queue.resize(kept);
    if (context_->ActiveIdSource == ImGuiInputSource_Mouse &&
        context_->ActiveId != context_->InputTextState.ID) ImGui::ClearActiveID();
    ImGui::GetIO().ClearInputMouse();
}

void Graphics::notes_mouse(float x, float y, unsigned offset, LONG data, bool forwardRight) {
    if (!editing_) return;
    ContextScope scope(context_);
    auto& io = ImGui::GetIO();
    io.AddMousePosEvent(x,y);
    if (offset==8 && !stashes.wheel(data)) io.AddMouseWheelEvent(0,float(data)/WHEEL_DELTA);
    if (offset==12) io.AddMouseButtonEvent(0,(data & 128)!=0);
    if (forwardRight && offset==13) io.AddMouseButtonEvent(ImGuiMouseButton_Right,(data & 128)!=0);
    if (offset==14) io.AddMouseButtonEvent(ImGuiMouseButton_Middle,(data & 128)!=0);
}

void Graphics::draw_decay_hud(IDirect3DDevice9& device, const Frame& frame, uint64_t now,
                              const artifactdecay::Hud& hud) {
    const bool notify=now<completionUntil && !completion.empty();
    if (!hud && !notify) return;
    if (!init(device)) return;
    ContextScope scope(context_);
    if (notify) notebook.prepare(now);
    prepare_frame(frame);
    ImGui::GetIO().MouseDrawCursor = false;
    ImGui::NewFrame();

    char countdown[80]{};
    if (hud.countdown && hud.remainingMs) {
        const auto seconds = static_cast<unsigned long long>((hud.remainingMs + 999) / 1000);
        std::snprintf(countdown, sizeof(countdown), "Decay check in %llu:%02llu (game time)",
                      seconds / 60, seconds % 60);
    } else if (hud.countdown) {
        std::snprintf(countdown, sizeof(countdown), "Decay check due");
    }

    const struct { const char* text; bool highlight; } rows[] = {
        {hud.scheduled ? "Artifact decay scheduled" : nullptr, true},
        {hud.countdown ? countdown : nullptr, hud.urgent},
        {hud.region, false},
    };
    constexpr float paddingX = 12.0f, paddingY = 7.0f;
    float top = 12.0f;
    auto* draw = ImGui::GetForegroundDrawList();
    const auto accent = ImGui::GetColorU32(ImVec4(1.0f, 0.65f, 0.3f, 1.0f));
    for (const auto& row : rows) {
        if (!row.text) continue;
        const auto text = ImGui::CalcTextSize(row.text);
        const auto bottom = top + text.y + 2.0f * paddingY;
        if (frame.width < text.x + 2.0f * paddingX || frame.height < bottom) continue;
        const auto left = (static_cast<float>(frame.width) - text.x) * .5f;
        const ImVec2 min{left - paddingX, top};
        const ImVec2 max{left + text.x + paddingX, bottom};
        const auto rounding = ImGui::GetStyle().WindowRounding;
        draw->AddRectFilled(min, max, ImGui::GetColorU32(ImGuiCol_WindowBg), rounding);
        if (row.highlight) draw->AddRect(min, max, accent, rounding);
        draw->AddText({left, top + paddingY}, row.highlight ? accent : ImGui::GetColorU32(ImGuiCol_Text), row.text);
        top = bottom + 4.0f;
    }
    if (notify) {
        ImGui::PushFont(notebook.face,std::max(14.f,frame.height/54.f));
        const float width=frame.width*.55f;
        const auto size=ImGui::CalcTextSize(completion.c_str(),nullptr,false,width);
        const float left=(frame.width-size.x)*.5f;
        draw->AddRectFilled({left-14,top},{left+size.x+14,top+size.y+16},IM_COL32(23,23,24,235),5);
        draw->AddText(ImGui::GetFont(),ImGui::GetFontSize(),{left,top+8},IM_COL32(183,218,139,255),
                      completion.c_str(),nullptr,width);
        ImGui::PopFont();
    }
    ImGui::Render();
    ImGui_ImplDX9_RenderDrawData(ImGui::GetDrawData());
}

void Graphics::motion(float dx, float dy, const Frame& frame) {
    if (!active_ || !frame.width || !frame.height) return;
    x_ = std::clamp(x_ + dx, 0.0f, static_cast<float>(frame.width - 1));
    y_ = std::clamp(y_ + dy, 0.0f, static_cast<float>(frame.height - 1));
    ContextScope scope(context_);
    ImGui::GetIO().AddMousePosEvent(x_, y_);
}

void Graphics::button(unsigned index, bool down) {
    if (!active_ || index >= ImGuiMouseButton_COUNT) return;
    ContextScope scope(context_);
    ImGui::GetIO().AddMouseButtonEvent(static_cast<int>(index), down);
}

void Graphics::wheel(float delta) {
    if (!active_) return;
    ContextScope scope(context_);
    ImGui::GetIO().AddMouseWheelEvent(0, delta);
}

void Graphics::close() {
    picker.close();
    choice=-1;
    panel_.close();
    // Wiki also uploads the shared DEFAULT-pool PDA skin, but never
    // enters the editor cleanup below. Release it before D3D9 Reset.
    if (!editing_) stashes.icons.close();
    if (!active_ && !editing_) return;
    ContextScope scope(context_);
    if (editing_) {
        stashes.close();
        notebook.reset_keys();
        ImGui::ClearActiveID();
        editing_ = false;
    }
    ImGui::GetIO().ClearEventsQueue();
    ImGui::GetIO().ClearInputKeys();
    ImGui::GetIO().ClearInputMouse();
    active_ = false;
    lastFrame_ = {};
}

void Graphics::invalidate_before_reset(IDirect3DDevice9& device) {
    if (device_ != &device) return;
    close();
    resetting_ = true;
    ContextScope scope(context_);
    ImGui_ImplDX9_InvalidateDeviceObjects();
}

void Graphics::reset_result(IDirect3DDevice9& device, HRESULT result) {
    if (device_ == &device && SUCCEEDED(result)) resetting_ = false;
}

void Graphics::shutdown() {
    if (!context_) return;
    close();
    const auto previous = ImGui::GetCurrentContext();
    ImGui::SetCurrentContext(context_);
    ImGui_ImplDX9_Shutdown();
    ImGui::DestroyContext(context_);
    notebook.face = nullptr;
    notebook.heading = nullptr;
    if (previous != context_) ImGui::SetCurrentContext(previous);
    context_ = nullptr;
    device_ = nullptr;
    resetting_ = false;
}

} // namespace overlay
