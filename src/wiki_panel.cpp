#include "wiki_panel.h"
#include "imgui.h"
#include <cstdio>

namespace wiki {
namespace {
constexpr Action controls[] = {Action::Back, Action::Forward, Action::Home,
                               Action::Reload, Action::Zoom, Action::Zoom, Action::Search};
constexpr const char* labels[] = {"Back", "Forward", "Home", "Reload", "-", "+", "Search Wiki"};
constexpr auto amber = IM_COL32(239, 177, 42, 255);

void label(float x, float y, float w, float h, const char* text, ImU32 color) {
    const auto size = std::round(std::clamp(h * .46f, 12.f, 42.f));
    auto* font = ImGui::GetFont();
    const auto ext = font->CalcTextSizeA(size, FLT_MAX, 0, text);
    ImGui::GetForegroundDrawList()->AddText(font, size,
        {x + (w - ext.x) * .5f, y + (h - ext.y) * .5f}, color, text);
}
}

bool Panel::connect(const Offer& offer) {
    if (offer.state != State::Ready || offer.name[63] || wcsncmp(offer.name, L"Local\\OP2Wiki{", 14)) {
        disconnect();
        return false;
    }
    if (page_ && !wcscmp(name_, offer.name) && !page_->stop.load()) return true;
    disconnect();
    HANDLE mapping = OpenFileMappingW(FILE_MAP_WRITE, FALSE, offer.name);
    if (!mapping) return false;
    page_ = static_cast<Page*>(MapViewOfFile(mapping, FILE_MAP_WRITE, 0, 0, sizeof(Page)));
    CloseHandle(mapping);
    if (!page_ || page_->protocol != version || page_->stop.load()) {
        if (page_) UnmapViewOfFile(page_);
        page_ = nullptr;
        return false;
    }
    page_->session.fetch_add(1);
    wcscpy_s(name_, offer.name);
    return true;
}

bool Panel::upload(IDirect3DDevice9& device) {
    if (!page_->frame.load(std::memory_order_acquire) && texture_) return true;
    if (!page_->paints.load() || page_->copying.exchange(1)) return texture_ != nullptr;
    struct Unlock {
        Page* page;
        ~Unlock() { page->copying.store(0); }
    } unlock{page_};
    if (!texture_ && FAILED(device.CreateTexture(width, height, 1, D3DUSAGE_DYNAMIC,
        D3DFMT_A8R8G8B8, D3DPOOL_DEFAULT, &texture_, nullptr))) return false;
    D3DLOCKED_RECT lock{};
    if (FAILED(texture_->LockRect(0, &lock, nullptr, D3DLOCK_DISCARD))) return false;
    const bool valid = lock.pBits && lock.Pitch >= width * 4;
    if (valid) for (int row = 0; row < height; ++row)
        std::memcpy(static_cast<BYTE*>(lock.pBits) + row * size_t(lock.Pitch),
                    page_->pixels + row * width * 4, width * 4);
    if (FAILED(texture_->UnlockRect(0)) || !valid) return false;
    page_->frame.store(0, std::memory_order_release);
    return true;
}

void Panel::display(IDirect3DDevice9& device, float w, float h, const Offer& offer) {
    if (!active) return;
    auto* draw = ImGui::GetForegroundDrawList();
    layout_ = Layout(w,h);
    const auto& l = layout_;
    const auto bar = l.bar(), y = l.header();
    const float px = cursor.x*w/1024, py = cursor.y*h/768;
    draw->PushClipRect({l.inset(),y},{w-l.inset(),l.bottom()},true);
    const int hover = l.hit(px,py);
    for (int i=0; i<7; ++i) {
        const auto x = l.control(i);
        draw->AddRectFilled({x+2,y+bar*.18f},{x+l.span(i)-2,l.top-bar*.12f},
            i == hover ? IM_COL32(76,73,62,255) : IM_COL32(54,54,51,195),2);
        label(x,y+bar*.03f,l.span(i),bar,labels[i],i == hover ? IM_COL32_WHITE : amber);
    }
    const auto right = w - l.left;
    const bool mapped = connect(offer);
    const int code = mapped ? page_->response.load() : 0;
    const bool image = mapped && upload(device);
    if (image && code >= 0 && code < 400) {
        draw->AddImage(reinterpret_cast<ImTextureID>(texture_), {l.left,l.top}, {right,l.top+viewHeight*l.scale});
    } else {
        char message[100] = "Opening Wiki...";
        if (offer.state == State::Failed || (offer.state == State::Ready && !mapped))
            strcpy_s(message,"Browser unavailable. Check the matching Wiki add-on and reopen.");
        else if (code < 0 || code >= 400)
            sprintf_s(message,"Wiki unavailable (%d). Try Reload or Home.",code);
        else if (mapped && !image) strcpy_s(message,"Waiting for browser image...");
        label(0,h*.5f,w,bar,message,amber);
    }
    draw->PopClipRect();
}

bool Panel::mouse(unsigned offset, int data) {
    const auto& l = layout_;
    if (selection >= 0) return true;
    const float px = cursor.x*l.w/1024, py = cursor.y*l.h/768;
    const int x = int(std::floor((px-l.left)/l.scale));
    const int y = int(std::floor((py-l.top)/l.scale));
    const bool outside = x<0 || y<0 || x>=viewWidth || y>=viewHeight;
    if (offset == 0 || offset == 4) return send({Action::Move,x,y,outside,down_ ? 16 : 0});
    if (offset == 8 && !outside) return send({Action::Wheel,x,y,data});
    if (offset != 12) return true;
    if (data & 0x80) {
        if (down_) return true;
        selection = cursor.native_tab();
        if (selection >= 0) return true;
        const int i = l.hit(px,py);
        if (i >= 0) return send({controls[i],0,0,i == 4 ? -1 : 1});
        if (!outside && page_) {
            down_ = true;
            return send({Action::Down,x,y,0,16});
        }
    } else if (down_) {
        down_ = false;
        return send({Action::Up,x,y});
    }
    return true;
}

bool Panel::key(unsigned scan, bool down, HKL layout) {
    if (scan >= 256) return true;
    const unsigned sc = (scan & 127) | (scan & 128 ? 0xe000 : 0);
    const UINT vk = MapVirtualKeyExW(sc, MAPVK_VSC_TO_VK_EX, layout);
    if (!vk || vk >= 256) return true;
    keys_[vk] = down ? 128 : 0;
    keys_[VK_SHIFT] = keys_[VK_LSHIFT] | keys_[VK_RSHIFT];
    keys_[VK_CONTROL] = keys_[VK_LCONTROL] | keys_[VK_RCONTROL];
    keys_[VK_MENU] = keys_[VK_LMENU] | keys_[VK_RMENU];
    keys_[VK_CAPITAL] = GetKeyState(VK_CAPITAL) & 1;
    const int flags = keys_[VK_CAPITAL] | (keys_[VK_SHIFT] ? 2 : 0) |
                      (keys_[VK_CONTROL] ? 4 : 0) | (keys_[VK_MENU] ? 8 : 0);
    const int native = 1 | ((scan & 127)<<16) | ((scan & 128)<<17) | (down ? 0 : 0xc0000000u);
    if (!send({Action::Key,native,!down,int(vk),flags})) return false;
    if (down && !keys_[VK_CONTROL] && !keys_[VK_MENU]) {
        wchar_t text[8]{};
        const int count = ToUnicodeEx(vk,sc,keys_,text,8,4,layout);
        for (int i=0; i<count && i<8; ++i)
            if (!send({Action::Text,native,0,text[i],flags})) return false;
    }
    return true;
}
} // namespace wiki
