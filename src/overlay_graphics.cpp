#include "overlay_graphics.h"
#include "imgui.h"
#include "backends/imgui_impl_dx9.h"
#include "style.h"

#include <algorithm>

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

bool Graphics::draw(IDirect3DDevice9& device, const Frame& frame, uint64_t now,
                    const Status& status, Requests& requests) {
    if (!init(device)) return false;
    ContextScope scope(context_);
    auto& io = ImGui::GetIO();
    io.DisplaySize = ImVec2(static_cast<float>(frame.width), static_cast<float>(frame.height));
    io.DeltaTime = lastFrame_ && now > lastFrame_
        ? std::min(static_cast<float>(now - lastFrame_) / 1000.0f, 0.1f) : 1.0f / 60.0f;
    lastFrame_ = now;
    if (!active_) {
        active_ = true;
        x_ = io.DisplaySize.x * .5f;
        y_ = io.DisplaySize.y * .5f;
    }
    io.AddMousePosEvent(x_, y_);
    ImGui_ImplDX9_NewFrame();
    ImGui::NewFrame();
    const bool stayOpen = !panel_.draw(status, requests);
    ImGui::Render();
    ImGui_ImplDX9_RenderDrawData(ImGui::GetDrawData());
    if (!stayOpen) close();
    return stayOpen;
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
    panel_.close();
    if (!active_) return;
    ContextScope scope(context_);
    ImGui::GetIO().ClearEventsQueue();
    ImGui::GetIO().ClearInputKeys();
    ImGui::GetIO().ClearInputMouse();
    active_ = false;
    lastFrame_ = 0;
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
    if (previous != context_) ImGui::SetCurrentContext(previous);
    context_ = nullptr;
    device_ = nullptr;
    resetting_ = false;
}

} // namespace overlay
