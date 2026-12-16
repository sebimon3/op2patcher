#pragma once

#include "wiki_panel.h"

namespace wiki {
// Borrowed only for one CUIPdaWnd::Draw, before the game's child traversal.
// The game owns the tab array, text, indicator, cursor and font throughout.
struct Pda {
    uintptr_t game, engine;
    using Rect = void(*)(BYTE*,Tab*);
    using Instance = BYTE*(*)();
    using Measure = float(*)(BYTE*,const char*);
    using Update = void(*)(BYTE*);
    using Activate = void(*)(BYTE*,int);
    using Sign = void(*)(BYTE*,const float*);
    using Indent = float(*)(BYTE*);
    using Print = void(*)(BYTE*,float,float,const char*,...);
    Rect bounds = reinterpret_cast<Rect>(game+0x54a820);
    Instance cursor = reinterpret_cast<Instance>(game+0xaa49d0);
    Instance uiRoot = reinterpret_cast<Instance>(game+0xaa4a00);
    Measure measure = reinterpret_cast<Measure>(engine+0xaac00);
    Update update = reinterpret_cast<Update>(game+0xb6abc0);
    Activate activate = reinterpret_cast<Activate>(game+0xb2adc0);
    Sign drawSign = reinterpret_cast<Sign>(game+0xaba6b0);
    Indent indent = reinterpret_cast<Indent>(game+0xb3fd00);
    Print out = reinterpret_cast<Print>(engine+0xaadc0);
    Update flush = reinterpret_cast<Update>(engine+0xac340);
    BYTE* control = nullptr;
    BYTE* indicator = nullptr;
    BYTE* buttons[Cursor::count]{};
    BYTE* text[Cursor::count]{};
    BYTE* font = nullptr;
    BYTE* pointer = nullptr;
    Cursor strip{};
    float sx = 0, sy = 0, gap = 0;
    bool showWiki = false, showNotes = false, showStashes = false;
    bool showArtifacts = false;
    bool showItems = false;

    template<class T> static T get(const BYTE* obj, size_t offset) {
        T value;
        std::memcpy(&value,obj+offset,sizeof(value));
        return value;
    }

    template<class T> static void put(BYTE* obj, size_t offset, T value) {
        std::memcpy(obj+offset,&value,sizeof(value));
    }

    bool inspect(BYTE* window) {
        control = get<BYTE*>(window,0xa8);
        indicator = get<BYTE*>(window,0xc0);
        if (!control || !indicator || get<uintptr_t>(control,0) != game+0xc4b120 ||
            !control[8] || !control[0x82]) return false;
        const auto first = get<uintptr_t>(control,0xb0);
        const auto last = get<uintptr_t>(control,0xb8);
        strip.current = get<int>(control,0xc8);
        if (!first || last <= first || last-first != sizeof(buttons) ||
            strip.current < 0 || strip.current >= Cursor::count ||
            get<int>(control,0xcc) != strip.current) return false;
        std::memcpy(buttons,reinterpret_cast<void*>(first),sizeof(buttons));
        float right = 0;
        for (int i=0;i<Cursor::count;++i) {
            const auto button = buttons[i];
            if (!button || get<uintptr_t>(button,0) != game+0xc4ae90 ||
                get<BYTE*>(button,0x40) != control || !button[8]) return false;
            text[i] = get<BYTE*>(button,0x108);
            if (!text[i] || get<uintptr_t>(text[i],0) != game+0xc4d958 ||
                (text[i][0x98] & 6)) return false;
            auto& r = strip.tabs[i];
            bounds(button,&r);
            if (!(r.left >= right && r.right > r.left && r.right < 834 &&
                  r.top >= 28 && r.top <= 56 && r.bottom > r.top && r.bottom <= 84)) return false;
            right = r.right;
        }
        pointer = cursor();
        const auto ui = uiRoot();
        auto scale = ui ? get<BYTE*>(ui,0x178) : nullptr;
        font = get<BYTE*>(text[Cursor::count-1],0x90);
        if (!pointer || !pointer[8] || !scale || !font ||
            get<uintptr_t>(font,0) != engine+0xef010 ||
            get<Update>(reinterpret_cast<BYTE*>(engine),0xef010) != flush ||
            get<Measure>(reinterpret_cast<BYTE*>(game),0xb88668) != measure ||
            get<Print>(reinterpret_cast<BYTE*>(game),0xb87a90) != out) return false;
        sx = get<float>(scale,0);
        sy = get<float>(scale,4);
        if (!(sx > 0 && sy > 0)) return false;
        const auto& end = strip.tabs[Cursor::count-1];
        gap = measure(font,"//") / sx;
        auto append = [&](Tab& tab, const char* label) {
            const float left = right + 3 + gap;
            right = left + 15 + measure(font,label)/sx;
            tab = {left,end.top,right,end.bottom};
            return right > left+15 && right < 834;
        };
        if (!(gap > 0) || (showWiki && !append(strip.wiki,"Wiki")) ||
            (showNotes && !append(strip.notes,"Notes"))) return false;
        // A wide translation must not displace previously fitting tabs.
        if (showStashes && !append(strip.stashes,"Stashes")) {
            strip.stashes = {};
            showStashes = false;
        }
        if (showArtifacts && !append(strip.artifacts,"Artifacts")) {
            strip.artifacts = {};
            showArtifacts = false;
        }
        if (showItems && !append(strip.items,"Items")) {
            strip.items = {};
            showItems = false;
        }
        return showWiki || showNotes || showStashes || showArtifacts || showItems;
    }

    bool locate(bool active) {
        // While captured, refresh the same OS-backed cursor without dispatching
        // mouse movement, clicks or zoom to the covered native page.
        if (active) update(pointer);
        strip.x = get<float>(pointer,9);
        strip.y = get<float>(pointer,13);
        strip.visible = strip.x >= 0 && strip.x <= 1024 && strip.y >= 0 && strip.y <= 768;
        return strip.visible;
    }

    bool accepts(const Cursor& previous, int index) const {
        return index >= 0 && index < Cursor::count && previous.visible &&
            previous.current == strip.current && previous.native_tab() == index &&
            strip.tabs[index].contains(previous.x,previous.y) && buttons[index][0x82];
    }

    void select(int index) const {
        // SetNewActiveTab calls OnTabChange and updates both stock indices.
        // Returning to the already active tab needs no new notifications.
        if (index != strip.current) activate(control,index);
    }

    void draw(void* window, void(*children)(void*), bool active, bool editing, bool stashes = false, bool artifacts = false, bool items = false) const {
        constexpr int last = Cursor::count-1;
        const auto caption = [&](int i, bool hovered) {
            return get<uint32_t>(buttons[i],hovered && buttons[i][0x12b] ? 0x124 : 0x118);
        };
        const auto pushed = get<uint32_t>(text[strip.current],0x88);
        // Input to the underlying page is captured, so native hover flags
        // can be stale. Queue only caption colors, never change button state.
        uint32_t colors[Cursor::count]{};
        const int hovered = strip.native_tab();
        if (active) for (int i=0; i<Cursor::count; ++i) {
            colors[i] = get<uint32_t>(text[i],0x88);
            if (buttons[i][0x82]) put(text[i],0x88,caption(i,i == hovered));
        }
        children(window);
        if (active) for (int i=0; i<Cursor::count; ++i)
            if (buttons[i][0x82]) put(text[i],0x88,colors[i]);

        const auto position = get<uint64_t>(indicator,9);
        for (const auto& r : {strip.wiki,strip.notes,strip.stashes,strip.artifacts,strip.items}) if (r.right > r.left) {
            const float sign[2]{r.left,r.top + std::floor((r.bottom-r.top-11)*.5f)};
            drawSign(indicator,sign);
        }
        put(indicator,9,position);

        // CGameFont::MasterOut snapshots alignment followed by ARGB. Submit
        // both strings here, as CUILines::Draw does before leaving the UI pass.
        constexpr size_t alignment = 0x18, color = 0x1c;
        const auto style = get<uint64_t>(font,alignment);
        const auto offset = indent(text[last]);
        put(font,alignment,0u);
        auto label = [&](const Tab& r, const char* name, bool selected) {
            const float y = (r.top+get<float>(buttons[last],0x1ac)+offset)*sy;
            put(font,color,0xff5a5a5au);
            out(font,(r.left-gap)*sx,r.top*sy,"%s","//");
            put(font,color,selected ? pushed : caption(last,r.contains(strip.x,strip.y)));
            out(font,(r.left+12+get<float>(buttons[last],0x1a8))*sx,y,"%s",name);
        };
        if (showWiki) label(strip.wiki,"Wiki",active && !editing);
        if (showNotes) label(strip.notes,"Notes",active && editing && !stashes && !artifacts && !items);
        if (showStashes) label(strip.stashes,"Stashes",active && stashes);
        if (showArtifacts) label(strip.artifacts,"Artifacts",active && artifacts);
        if (showItems) label(strip.items,"Items",active && items);
        flush(font);
        put(font,alignment,style);
    }
};
} // namespace wiki
