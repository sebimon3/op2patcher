#pragma once

#include "wiki_channel.h"
#include <d3d9.h>
#include <algorithm>
#include <cmath>

namespace wiki {
struct Tab {
    float left = 0, top = 0, right = 0, bottom = 0;
    bool contains(float x, float y) const {
        return x >= left && x < right && y >= top && y < bottom;
    }
};

struct Cursor {
    float x = 0, y = 0;
    bool visible = false;
    static constexpr int count = 7;
    Tab tabs[count]{}, wiki{}, notes{}, stashes{}, artifacts{}, items{};
    int current = -1;
    bool over_tab() const { return visible && (wiki.contains(x,y) || notes.contains(x,y) || stashes.contains(x,y) || artifacts.contains(x,y) || items.contains(x,y)); }
    bool over_items() const { return visible && items.contains(x,y); }
    bool over_artifacts() const { return visible && artifacts.contains(x,y); }
    bool over_stashes() const { return visible && stashes.contains(x,y); }
    bool over_notes() const { return visible && notes.contains(x,y); }
    int native_tab() const {
        if (visible) for (int i=0; i<count; ++i)
            if (tabs[i].contains(x,y)) return i;
        return -1;
    }
};

struct Layout {
    float w, h, left, top, scale;
    Layout(float w, float h) : w(w), h(h) {
        scale = std::min((w - 2*(inset()+pad())) / viewWidth, (bottom() - header() - bar()-pad()) / viewHeight);
        left = (w - scale * viewWidth) / 2;
        top = header() + bar();
    }
    float inset() const { return w * 32 / 1024; }
    float header() const { return h * 85 / 768; }
    float bottom() const { return h * 722 / 768; }
    float pad() const { return h / 80; }
    float bar() const { return h * 32 / 768; }
    float button() const { return std::min(w * .083f, h * .099f); }
    float span(int i) const { return i == 6 ? 2*button() : button(); }
    float control(int i) const {
        if (i == 6) return w/2 - button();
        return i < 4 ? left + i*button() : w - left - (6-i)*button();
    }
    int hit(float x, float y) const {
        if (y >= header() && y < top)
            for (int i=0;i<7;++i) if (x >= control(i) && x < control(i)+span(i)) return i;
        return -1;
    }
};

// All operations run on the game's serialized render/input thread. Only the
// launcher starts CEF. A single shared BGRA frame is acknowledged after upload.
class Panel {
public:
    bool active = false;
    bool showingNotes = false;
    bool showingStashes = false;
    bool showingArtifacts = false;
    bool showingItems = false;
    bool editing() const { return showingNotes || showingStashes || showingArtifacts || showingItems; }
    bool pressing = false;
    Cursor cursor{};
    int selection = -1;
    void open(float w, float h, bool notes = false, bool stashes = false, bool artifacts = false, bool items = false) {
        layout_ = Layout(w,h);
        showingNotes = notes;
        showingStashes = stashes;
        showingArtifacts = artifacts;
        showingItems = items;
        active = true;
    }
    void close() {
        disconnect();
        active = false;
        showingNotes = false;
        showingStashes = false;
        showingArtifacts = false;
        showingItems = false;
        pressing = false;
        selection = -1;
        down_ = false;
        cursor = {};
        std::memset(keys_, 0, sizeof(keys_));
    }
    void display(IDirect3DDevice9& device, float w, float h, const Offer& offer);
    bool mouse(unsigned offset, int data);
    bool key(unsigned scan, bool down, HKL layout);
private:
    void disconnect() {
        if (texture_) texture_->Release();
        texture_ = nullptr;
        if (page_) {
            page_->session.fetch_add(1);
            UnmapViewOfFile(page_);
        }
        page_ = nullptr;
        name_[0] = 0;
    }
    bool connect(const Offer& offer);
    bool upload(IDirect3DDevice9& device);
    bool send(Event ev) { return !page_ || page_->push(ev); }
    Layout layout_{1,1};
    bool down_ = false;
    BYTE keys_[256]{};
    wchar_t name_[64]{};
    Page* page_ = nullptr;
    IDirect3DTexture9* texture_ = nullptr;
};
} // namespace wiki
