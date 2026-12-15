#include "notes_panel.h"
#include "stash_icons.h"
#include "imgui_internal.h"
#include <algorithm>
#include <cmath>
#include <cstring>

namespace notes {
namespace {
constexpr ImU32 amber = IM_COL32(246,184,63,255), ink = IM_COL32(222,224,205,255);
constexpr ImU32 muted = IM_COL32(167,178,162,255), green = IM_COL32(172,201,125,255);
constexpr ImU32 rule = IM_COL32(72,73,68,255), selected = IM_COL32(67,63,45,255);
constexpr ImU32 paper = IM_COL32(12,12,14,54), rail = IM_COL32(23,23,24,255);
constexpr ImU32 hover = IM_COL32(51,52,49,255);
constexpr auto plain = ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoMove |
                       ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoScrollWithMouse;

ImGuiKey editor_key(unsigned vk) {
    if (vk>='A' && vk<='Z') return ImGuiKey(ImGuiKey_A+vk-'A');
    switch (vk) {
    case VK_LEFT: return ImGuiKey_LeftArrow;
    case VK_RIGHT: return ImGuiKey_RightArrow;
    case VK_UP: return ImGuiKey_UpArrow;
    case VK_DOWN: return ImGuiKey_DownArrow;
    case VK_HOME: return ImGuiKey_Home;
    case VK_END: return ImGuiKey_End;
    case VK_PRIOR: return ImGuiKey_PageUp;
    case VK_NEXT: return ImGuiKey_PageDown;
    case VK_INSERT: return ImGuiKey_Insert;
    case VK_DELETE: return ImGuiKey_Delete;
    case VK_BACK: return ImGuiKey_Backspace;
    case VK_RETURN: return ImGuiKey_Enter;
    case VK_TAB: return ImGuiKey_Tab;
    // Queue Escape in event order, but don't let InputText revert the draft.
    case VK_ESCAPE: return ImGuiKey_F24;
    default: return ImGuiKey_None;
    }
}

void text(ImU32 color, const char* value) {
    ImGui::PushStyleColor(ImGuiCol_Text,color);
    ImGui::TextUnformatted(value);
    ImGui::PopStyleColor();
}

bool button(const char* label, float width = 0) {
    ImGui::PushStyleColor(ImGuiCol_Text,amber);
    const bool hit = ImGui::Button(label,{width,0});
    ImGui::PopStyleColor();
    return hit;
}

std::wstring wide(const std::string& value) {
    std::wstring out(value.size(),0);
    out.resize(MultiByteToWideChar(CP_UTF8,0,value.data(),int(value.size()),out.data(),int(out.size())));
    return out;
}

bool matches(const Note& n, const std::wstring& query) {
    auto contains = [&](const std::string& value) {
        return FindNLSStringEx(LOCALE_NAME_INVARIANT,FIND_FROMSTART|NORM_IGNORECASE,wide(value).c_str(),-1,
                               query.c_str(),-1,nullptr,nullptr,nullptr,0)>=0;
    };
    if (query.empty() || contains(n.title) || contains(n.body)) return true;
    for (const auto& task : n.tasks) if (contains(task.text)) return true;
    return false;
}

int done(const Note& n) {
    return int(std::count_if(n.tasks.begin(),n.tasks.end(),[](const Task& t) { return t.done; }));
}

std::string summary(const Note& n) {
    return std::to_string(done(n))+" of "+std::to_string(n.tasks.size())+" done";
}

// InputText deletes the selection before attempting to insert clipboard text.
// Reject an oversized replacement before that deletion, even on Ctrl+V repeat.
struct PasteGuard {
    using Reader = decltype(ImGuiPlatformIO::Platform_GetClipboardTextFn);
    static inline thread_local Reader original = nullptr;
    static inline thread_local bool rejected = false;
    PasteGuard() {
        auto& get = ImGui::GetPlatformIO().Platform_GetClipboardTextFn;
        original = get;
        rejected = false;
        if (get) get = [](ImGuiContext* ctx) -> const char* {
            const auto* text = original(ctx);
            auto& field = ctx->InputTextState;
            const int remaining = field.BufCapacity - field.TextLen +
                                  std::abs(field.GetSelectionEnd()-field.GetSelectionStart());
            if (text && (remaining<=0 || std::strlen(text)>=size_t(remaining))) {
                rejected = true;
                return nullptr;
            }
            return text;
        };
    }
    ~PasteGuard() { ImGui::GetPlatformIO().Platform_GetClipboardTextFn = original; }
};

// Keep the full edit buffer off the engine stack. ImGui retains cursor,
// selection and undo state by widget ID, not by the address of this buffer.
bool field(const char* id, const char* hint, std::string& value, size_t limit, float height = 0) {
    static thread_local char buf[Book::bodyBytes+1];
    std::memcpy(buf,value.c_str(),value.size()+1);
    const bool edited = height ? ImGui::InputTextMultiline(id,buf,limit+1,{-1,height},ImGuiInputTextFlags_WordWrap)
                               : ImGui::InputTextWithHint(id,hint,buf,limit+1);
    if (edited) value = buf;
    return edited;
}
} // namespace

void Panel::reset_keys() {
    repeat_ = 0;
    std::memset(keys_,0,sizeof(keys_));
    ImGui::GetIO().ClearInputKeys();
}

void Panel::character(unsigned vk, unsigned sc, HKL layout) {
    wchar_t text[8]{};
    // DirectInput reports right Alt without Windows' synthetic Ctrl for AltGr.
    // Supply it only for translation, never for editor or selection shortcuts.
    BYTE state[256];
    std::copy_n(keys_,256,state);
    if (state[VK_RMENU]) state[VK_CONTROL] = 128;
    const int count = ToUnicodeEx(vk,sc,state,text,8,4,layout);
    for (int i=0;i<count && i<8;++i)
        if (text[i]>=32 && text[i]!=127) ImGui::GetIO().AddInputCharacterUTF16(text[i]);
}

void Panel::key(unsigned scan, bool down, HKL layout, uint64_t now) {
    if (!scan || scan>=256) return;
    const unsigned sc = (scan&127) | ((scan&128) ? 0xe000 : 0);
    const auto vk = MapVirtualKeyExW(sc,MAPVK_VSC_TO_VK_EX,layout);
    if (!vk || vk>=256 || bool(keys_[vk]&128)==down) return;
    keys_[vk] = down ? 128 : 0;
    keys_[VK_SHIFT] = keys_[VK_LSHIFT] | keys_[VK_RSHIFT];
    keys_[VK_CONTROL] = keys_[VK_LCONTROL] | keys_[VK_RCONTROL];
    keys_[VK_MENU] = keys_[VK_LMENU] | keys_[VK_RMENU];
    keys_[VK_CAPITAL] = GetKeyState(VK_CAPITAL)&1;
    keys_[VK_NUMLOCK] = GetKeyState(VK_NUMLOCK)&1;
    auto& io = ImGui::GetIO();
    io.AddKeyEvent(ImGuiMod_Ctrl,keys_[VK_CONTROL]!=0);
    io.AddKeyEvent(ImGuiMod_Shift,keys_[VK_SHIFT]!=0);
    io.AddKeyEvent(ImGuiMod_Alt,keys_[VK_MENU]!=0);
    const auto key = editor_key(vk);
    if (key!=ImGuiKey_None) io.AddKeyEvent(key,down);
    if (!down) {
        if (repeat_==vk) repeat_ = 0;
        return;
    }
    if (vk>=VK_LSHIFT && vk<=VK_RMENU) return;
    repeat_ = 0;
    if ((keys_[VK_CONTROL] || keys_[VK_MENU]) && !keys_[VK_RMENU]) return;
    if (key!=ImGuiKey_None && !(vk>='A' && vk<='Z')) return;
    character(vk,sc,layout);
    repeat_ = vk;
    scan_ = sc;
    layout_ = layout;
    nextRepeat_ = now+400;
}

void Panel::prepare(uint64_t now) {
    if (!face) face = install_body_font();
    if (!heading) heading = font.alpha.empty() ? face : font.install();
    if (repeat_ && now>=nextRepeat_) {
        if (!keys_[VK_CONTROL] && !keys_[VK_MENU]) character(repeat_,scan_,layout_);
        nextRepeat_ = now+38;
    }
}

void Panel::flush(Changes& changes) {
    changes.flush.store(ticket_);
    confirm_ = focusTitle_ = false;
}

void Panel::select(int id) {
    book_.selected = id;
    confirm_ = focusTitle_ = false;
    changed_ = immediate_ = true;
}

void Panel::choose_first() {
    for (bool pinned : {true,false})
        for (auto& n : book_.entries)
            if (n.archived==archived_ && n.pinned==pinned) return select(n.id);
    select(0);
}

void Panel::list(float s) {
    const float w = ImGui::GetContentRegionAvail().x;
    ImGui::AlignTextToFramePadding();
    ImGui::PushFont(heading,s);
    text(amber,"FIELD NOTES");
    ImGui::PopFont();
    ImGui::SameLine(ImGui::GetCursorPosX()+w-6*s);
    ImGui::BeginDisabled(book_.entries.size()>=Book::maxNotes);
    if (button("+ New note",6*s)) {
        archived_ = false;
        query_[0] = 0;
        select(book_.new_id());
        book_.entries.insert(book_.entries.begin(),Note{book_.selected});
        focusTitle_ = true;
    }
    ImGui::EndDisabled();
    ImGui::Spacing();
    ImGui::SetNextItemWidth(-1);
    ImGui::InputTextWithHint("##search","Search notes...",query_,sizeof(query_));
    const auto query = wide(query_);
    ImGui::Spacing();
    ImGui::BeginChild("entries",{0,-2.5f*s});
    bool any = false;
    for (bool pinned : {true,false}) {
        bool header = false;
        for (const auto& n : book_.entries) {
            if (n.archived!=archived_ || n.pinned!=pinned || !matches(n,query)) continue;
            if (!header) {
                if (any) ImGui::Separator();
                ImGui::PushFont(heading,s);
                text(muted,pinned ? "PINNED" : archived_ ? "ARCHIVED" : "RECENT");
                ImGui::PopFont();
                header = any = true;
            }
            ImGui::PushID(n.id);
            const auto pos = ImGui::GetCursorScreenPos();
            const float width = ImGui::GetContentRegionAvail().x;
            const float row = std::round(2.45f*s);
            if (ImGui::InvisibleButton("row",{width,row})) select(n.id);
            const bool active = n.id==book_.selected;
            auto* d = ImGui::GetWindowDrawList();
            const ImVec2 end{pos.x+width,pos.y+row};
            d->PushClipRect(pos,end,true);
            if (active || ImGui::IsItemHovered()) d->AddRectFilled(pos,end,active ? selected : hover);
            if (active) d->AddRectFilled(pos,{pos.x+3,end.y},amber);
            const auto preview = n.tasks.empty() ? n.body.substr(0,n.body.find('\n')) : summary(n);
            d->AddText({pos.x+.5f*s,pos.y+.14f*s},active ? amber : ink,n.title.empty() ? "Untitled" : n.title.c_str());
            d->AddText(nullptr,std::round(s*.9f),{pos.x+.5f*s,pos.y+1.32f*s},muted,preview.c_str());
            d->PopClipRect();
            ImGui::PopID();
        }
    }
    if (!any) text(muted,query.empty() ? "No notes yet." : "No matches.");
    ImGui::EndChild();
    ImGui::Separator();
    const auto count = std::count_if(book_.entries.begin(),book_.entries.end(),[](const Note& n){ return n.archived; });
    const std::string label = archived_ ? "Back to notes" : "Archive  ("+std::to_string(count)+")";
    if (button(label.c_str())) {
        archived_ = !archived_;
        query_[0] = 0;
        choose_first();
    }
}

void Panel::editor(Note& n, float s) {
    const float w = ImGui::GetContentRegionAvail().x;
    ImGui::PushID(n.id);
    ImGui::PushFont(heading,std::round(s*1.35f));
    ImGui::SetNextItemWidth(w-11*s);
    ImGui::PushStyleColor(ImGuiCol_FrameBg,paper);
    if (focusTitle_) { ImGui::SetKeyboardFocusHere(); focusTitle_ = false; }
    edited_ |= field("##title","Untitled",n.title,Book::titleBytes);
    ImGui::PopStyleColor();
    ImGui::PopFont();
    ImGui::SameLine();
    if (n.archived) {
        if (button(confirm_ ? "Confirm" : "Delete",5*s)) {
            if (confirm_) {
                book_.entries.erase(book_.entries.begin()+(&n-book_.entries.data()));
                choose_first();
                ImGui::PopID();
                return;
            }
            confirm_ = true;
        }
    } else if (button(n.pinned ? "Unpin" : "Pin",5*s)) {
        n.pinned = !n.pinned;
        edited_ = immediate_ = true;
    }
    ImGui::SameLine();
    if (button(confirm_ ? "Cancel" : n.archived ? "Restore" : "Archive",5*s)) {
        if (confirm_) confirm_ = false;
        else {
            n.archived = !n.archived;
            n.pinned = false;
            choose_first();
            ImGui::PopID();
            return;
        }
    }
    ImGui::Separator();
    const bool addKey = ImGui::GetIO().KeyCtrl && ImGui::IsKeyPressed(ImGuiKey_Enter,false);
    const float available = ImGui::GetContentRegionAvail().y;
    // Submit the bottom button first so the new row can request focus in
    // this frame, before the next batch of typed characters arrives.
    const auto bodyPos = ImGui::GetCursorScreenPos();
    ImGui::SetCursorScreenPos({bodyPos.x,bodyPos.y+available-1.8f*s});
    ImGui::BeginDisabled(n.tasks.size()>=Book::maxTasks);
    const bool add = (button("+ Add item") || addKey) && n.tasks.size()<Book::maxTasks;
    ImGui::EndDisabled();
    if (add) {
        n.tasks.emplace_back();
        edited_ = immediate_ = true;
    }
    ImGui::SetCursorScreenPos(bodyPos);
    const float lines = ImGui::CalcTextSize(n.body.c_str(),nullptr,false,w-2*s).y;
    const float height = n.tasks.empty() ? available-2.6f*s :
        std::clamp(lines+1.5f*s,available*.24f,available*.59f);
    ImGui::PushStyleColor(ImGuiCol_FrameBg,paper);
    edited_ |= field("##body",nullptr,n.body,Book::bodyBytes,height);
    if (n.body.empty() && !ImGui::IsItemActive())
        ImGui::GetWindowDrawList()->AddText({bodyPos.x+.32f*s,bodyPos.y+.24f*s},muted,"Write a note...");
    int remove = -1;
    if (!n.tasks.empty()) {
        ImGui::PushFont(heading,s);
        text(amber,"CHECKLIST");
        ImGui::PopFont();
        const auto progress = summary(n);
        ImGui::SameLine(ImGui::GetCursorPosX()+w-ImGui::CalcTextSize(progress.c_str()).x);
        text(muted,progress.c_str());
        const auto at = ImGui::GetCursorScreenPos();
        auto* d = ImGui::GetWindowDrawList();
        d->AddRectFilled(at,{at.x+w,at.y+2},rule);
        d->AddRectFilled(at,{at.x+w*done(n)/n.tasks.size(),at.y+2},amber);
        ImGui::Dummy({w,2});
        ImGui::BeginChild("tasks",{0,-2.1f*s});
        for (int i=0;i<int(n.tasks.size());++i) {
            auto& t = n.tasks[i];
            ImGui::PushID(i);
            if (i) ImGui::Separator();
            ImGui::PushStyleVar(ImGuiStyleVar_FrameBorderSize,1);
            if (ImGui::Checkbox("##check",&t.done)) edited_ = immediate_ = true;
            ImGui::PopStyleVar();
            ImGui::SameLine();
            ImGui::PushStyleColor(ImGuiCol_Text,t.done ? muted : ink);
            ImGui::SetNextItemWidth(-2.2f*s);
            if (add && i+1==int(n.tasks.size())) {
                ImGui::SetKeyboardFocusHere();
                ImGui::SetScrollHereY(1);
            }
            edited_ |= field("##item","Checklist item",t.text,Book::taskBytes);
            if (t.done && !ImGui::IsItemActive()) {
                const auto a = ImGui::GetItemRectMin(), b = ImGui::GetItemRectMax();
                const float x = a.x+ImGui::GetStyle().FramePadding.x, y = (a.y+b.y)*.5f;
                ImGui::GetWindowDrawList()->AddLine({x,y},{std::min(b.x,x+ImGui::CalcTextSize(t.text.c_str()).x),y},muted);
            }
            ImGui::PopStyleColor();
            ImGui::SameLine();
            if (button("x",1.7f*s)) remove = i;
            ImGui::PopID();
        }
        ImGui::EndChild();
    }
    ImGui::PopStyleColor();
    if (remove>=0) {
        n.tasks.erase(n.tasks.begin()+remove);
        edited_ = immediate_ = true;
    }
    ImGui::PopID();
}

bool Panel::draw(const Status& status, Changes& changes, const stash::Icons& skin) {
    PasteGuard paste;
    auto result = status.result.load();
    if (snapshot_.empty() && result==Result::Ready) {
        uint32_t ignored = 0;
        std::string initial;
        if (status.initial.read(initial,ignored) && book_.load(initial)) {
            snapshot_ = std::move(initial);
            archived_ = book_.current() && book_.current()->archived;
        }
    }
    changed_ = edited_ = immediate_ = false;
    const auto display = ImGui::GetIO().DisplaySize;
    const float s = std::max(12.f,std::round(std::min(display.y/47,display.x/72)));
    const float w = display.x*960/1024, h = display.y*637/768;
    const float left = std::round(std::max(w*.25f,15.5f*s));
    const auto saved = ImGui::GetStyle();
    auto& style = ImGui::GetStyle();
    for (auto [idx,color] : {std::pair{ImGuiCol_WindowBg,rail},{ImGuiCol_ChildBg,IM_COL32(0,0,0,0)},
         {ImGuiCol_Text,ink},{ImGuiCol_TextDisabled,muted},{ImGuiCol_CheckMark,green},
         {ImGuiCol_Separator,rule},{ImGuiCol_Border,rule},{ImGuiCol_FrameBg,IM_COL32(40,40,41,185)},
         {ImGuiCol_FrameBgHovered,hover},{ImGuiCol_FrameBgActive,hover},{ImGuiCol_Button,hover},
         {ImGuiCol_ButtonHovered,rule},{ImGuiCol_ButtonActive,selected},{ImGuiCol_TextSelectedBg,IM_COL32(133,105,47,230)},
         {ImGuiCol_ScrollbarBg,rail},{ImGuiCol_ScrollbarGrab,rule},{ImGuiCol_ScrollbarGrabHovered,muted},
         {ImGuiCol_ScrollbarGrabActive,amber}})
        style.Colors[idx] = ImGui::ColorConvertU32ToFloat4(color);
    style.WindowPadding = {std::round(.75f*s),std::round(.72f*s)};
    style.ItemSpacing = {std::round(.32f*s),std::round(.21f*s)};
    style.FramePadding = {std::round(.32f*s),std::round(.16f*s)};
    style.ScrollbarSize = .6f*s;
    style.WindowBorderSize = 0;
    ImGui::PushFont(face,s);
    ImGui::SetNextWindowPos({display.x*32/1024,display.y*85/768});
    ImGui::SetNextWindowSize({w,h});
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding,ImVec2(0,0));
    ImGui::Begin("##FieldNotes",nullptr,plain);
    ImGui::PopStyleVar();
    skin.background(w,h);
    bool keep = true;
    if (snapshot_.empty()) {
        text(amber,result==Result::Waiting ? "Opening notes..." :
             "Unable to read notes.json. Check the file and notes.json.bak beside the launcher.");
    } else {
        skin.pane(0,left,h,s);
        skin.pane(left,w-left,h,s);
        ImGui::BeginChild("rail",{left,0},ImGuiChildFlags_AlwaysUseWindowPadding,plain);
        list(s);
        ImGui::EndChild();
        ImGui::SameLine(0,0);
        ImGui::BeginChild("sheet",{0,0},ImGuiChildFlags_AlwaysUseWindowPadding,plain);
        ImGui::BeginChild("note",{0,-2*s},0,plain);
        if (auto* note = book_.current()) editor(*note,s);
        else text(muted,archived_ ? "No archived notes." : "Select a note or click + New note to begin.");
        ImGui::EndChild();
        if (edited_) {
            auto* n = book_.current();
            if (n) std::rotate(book_.entries.data(),n,n+1);
            changed_ = true;
        }
        if (changed_) {
            auto next = book_.encode();
            full_ = next.size()>capacity;
            if (!full_) {
                snapshot_ = std::move(next);
                ticket_ = changes.latest.publish(snapshot_);
                if (immediate_) changes.flush.store(ticket_);
            } else {
                book_.load(snapshot_);
                ImGui::ClearActiveID();
            }
        }
        ImGui::Separator();
        if (paste.rejected) pasteWarningUntil_ = ImGui::GetTime()+3;
        if (full_) text(amber,"Notebook full (256 KiB). Last edit rejected. Shorten or delete a note.");
        else if (result==Result::Conflict) text(amber,"Unsaved: notes.json changed externally. Restore it to retry.");
        else if (result==Result::Failed) text(amber,"Save failed. Check write access to notes.json. Retrying...");
        else if (ImGui::GetTime()<pasteWarningUntil_) text(amber,"Paste too long for this field. Selection kept.");
        else {
            text(muted,"Click text to edit   /   Ctrl + Enter to add a task");
            ImGui::SameLine(ImGui::GetWindowWidth()-5*s);
            if (status.saved.load()!=ticket_) text(amber,"Saving...");
            else text(green,"Saved");
        }
        ImGui::EndChild();
    }
    if (ImGui::IsKeyPressed(ImGuiKey_F24,false)) {
        if (ImGui::IsAnyItemActive() || confirm_) {
            ImGui::ClearActiveID();
            flush(changes);
        } else keep = false;
    }
    ImGui::End();
    ImGui::PopFont();
    style = saved;
    return keep;
}
} // namespace notes
