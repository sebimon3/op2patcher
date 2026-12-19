#include "notes_panel.h"
#include "stash_icons.h"
#include "imgui_internal.h"
#include <algorithm>
#include <cfloat>
#include <cctype>
#include <cmath>
#include <cstring>
#include <optional>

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
    for (const auto& task : n.tasks) if (contains(task.text) || contains(task.name)) return true;
    for (const auto& embed : n.embeds) if (contains(embed.name)) return true;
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

bool valid_embed_text(const char* text, size_t limit) {
    const auto size = std::strlen(text);
    if (!size || size>limit) return false;
    for (size_t i=0;i<size;++i) if (static_cast<unsigned char>(text[i])<32) return false;
    return MultiByteToWideChar(CP_UTF8,MB_ERR_INVALID_CHARS,text,int(size),nullptr,0)>0;
}

bool read_embed_payload(const ImGuiPayload* payload, EmbedPayload& value) {
    if (!payload || payload->DataSize!=sizeof(value)) return false;
    std::memcpy(&value,payload->Data,sizeof(value));
    if (!std::memchr(value.section,0,sizeof(value.section)) ||
        !std::memchr(value.name,0,sizeof(value.name))) return false;
    if (!valid_embed_text(value.section,Book::embedSectionBytes) ||
        !valid_embed_text(value.name,Book::embedNameBytes) || value.sourceNote<0 ||
        (value.sourceNote==0 && value.sourceIndex!=-1) ||
        (value.sourceNote>0 && value.sourceIndex<0)) return false;
    return true;
}

bool same_embeds(const std::vector<Embed>& a, const std::vector<Embed>& b) {
    if (a.size()!=b.size()) return false;
    for (size_t i=0;i<a.size();++i)
        if (a[i].offset!=b[i].offset || a[i].section!=b[i].section || a[i].name!=b[i].name) return false;
    return true;
}

size_t next_utf8(const std::string& text, size_t at) {
    const auto first = static_cast<unsigned char>(text[at]);
    const size_t count = first<0x80 ? 1 : (first&0xe0)==0xc0 ? 2 :
                         (first&0xf0)==0xe0 ? 3 : (first&0xf8)==0xf0 ? 4 : 1;
    return std::min(text.size(),at+count);
}

size_t line_boundary_offset(const std::string& text, float wrapWidth, float mouseY,
                            float fieldTop, float lineHeight) {
    std::vector<size_t> starts{0};
    size_t lineStart = 0, at = 0, lastBreak = 0;
    float lineWidth = 0;
    auto* font = ImGui::GetFont();
    const float fontSize = ImGui::GetFontSize();
    auto width = [&](size_t begin,size_t end) {
        return font->CalcTextSizeA(fontSize,FLT_MAX,0,text.data()+begin,text.data()+end).x;
    };
    while (at<text.size()) {
        if (text[at]=='\n') {
            ++at;
            starts.push_back(at);
            lineStart = at;
            lineWidth = 0;
            lastBreak = 0;
            continue;
        }
        const auto next = next_utf8(text,at);
        const float glyph = width(at,next);
        if (wrapWidth>0 && lineWidth+glyph>wrapWidth && at>lineStart) {
            const auto split = lastBreak>lineStart ? lastBreak : at;
            starts.push_back(split);
            lineStart = split;
            lineWidth = 0;
            lastBreak = 0;
            if (split<at) {
                for (size_t pos=split;pos<at;) {
                    const auto end = next_utf8(text,pos);
                    lineWidth += width(pos,end);
                    if (std::isspace(static_cast<unsigned char>(text[pos]))) lastBreak=end;
                    pos = end;
                }
                at = split;
                continue;
            }
        }
        if (std::isspace(static_cast<unsigned char>(text[at]))) lastBreak=next;
        lineWidth += glyph;
        at = next;
    }
    const auto row = size_t(std::max(0.f,std::floor((mouseY-fieldTop)/std::max(1.f,lineHeight))));
    return starts[std::min(row,starts.size()-1)];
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

bool Panel::ensure_loaded(const Status& status) {
    if (!snapshot_.empty()) return true;
    if (status.result.load()!=Result::Ready) return false;
    uint32_t ignored = 0;
    std::string initial;
    if (!status.initial.read(initial,ignored) || !book_.load(initial)) return false;
    snapshot_ = std::move(initial);
    archived_ = book_.current() && book_.current()->archived;
    return true;
}

bool Panel::pending_link(const std::string& id) const {
    for (const auto& note:book_.entries)
        for (const auto& task:note.tasks)
            if (!task.done && task.section==id) return true;
    return false;
}

std::pair<bool,bool> Panel::demand(const StashNames& settings,std::set<std::string>& ids) const {
    bool local=false, global=false;
    for (const auto& note:book_.entries) if (!note.archived)
        for (const auto& t:note.tasks) if (!t.done && !t.section.empty()) {
            ids.insert(t.section);
            if (settings.source(t.section)==Source::Global) global=true;
            else local=true;
        }
    return {local,global};
}

std::string Panel::complete(Changes& changes) {
    std::string first;
    int count=0;
    for (auto& note:book_.entries) if (!note.archived) {
        for (auto& t:note.tasks) {
            if (t.done || t.section.empty()) continue;
            auto it=progress.find(t.section);
            if (it==progress.end() || !it->second.met()) continue;
            t.done=true;
            t.achieved=it->second.carried+it->second.stored;
            t.target=it->second.goal;
            if (!count++) first=t.name+" x"+std::to_string(it->second.goal);
        }
    }
    if (!count) return {};
    if (!publish(changes,true)) { book_.load(snapshot_); return {}; }
    return "Checklist complete: "+first+(count>1?"  +"+std::to_string(count-1)+" more":"");
}

std::vector<NoteTitle> Panel::note_titles() const {
    std::vector<NoteTitle> titles;
    titles.reserve(book_.entries.size());
    for (const auto& note : book_.entries)
        titles.push_back({note.id,note.title.empty() ? "Untitled" : note.title});
    return titles;
}

bool Panel::publish(Changes& changes, bool immediate) {
    auto next = book_.encode();
    full_ = next.size()>capacity;
    if (full_) return false;
    snapshot_ = std::move(next);
    ticket_ = changes.latest.publish(snapshot_);
    if (immediate) changes.flush.store(ticket_);
    return true;
}

bool Panel::append_embed(int noteId, const std::string& section, const std::string& displayName,
                         Changes& changes) {
    if (snapshot_.empty() || section.empty() || displayName.empty() ||
        section.size()>Book::embedSectionBytes || displayName.size()>Book::embedNameBytes ||
        !valid_embed_text(section.c_str(),Book::embedSectionBytes) ||
        !valid_embed_text(displayName.c_str(),Book::embedNameBytes)) return false;
    auto found = std::find_if(book_.entries.begin(),book_.entries.end(),
                              [=](const Note& note) { return note.id==noteId; });
    if (found==book_.entries.end() || found->embeds.size()>=Book::maxEmbeds) return false;
    const auto index = size_t(found-book_.entries.begin());
    found->embeds.push_back({found->body.size(),section,displayName});
    if (book_.encode().size()>capacity) {
        found->embeds.pop_back();
        full_ = true;
        return false;
    }
    if (index) std::rotate(book_.entries.begin(),book_.entries.begin()+index,book_.entries.begin()+index+1);
    return publish(changes,true);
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

void Panel::body(Note& n, float w, float h, float s, const EmbedCallbacks& callbacks) {
    auto source_matches = [&](const EmbedPayload& payload) {
        if (!payload.sourceNote) return true;
        const auto source = std::find_if(book_.entries.begin(),book_.entries.end(),
            [&](const Note& note) { return note.id==payload.sourceNote; });
        if (source==book_.entries.end() || size_t(payload.sourceIndex)>=source->embeds.size()) return false;
        const auto& embed = source->embeds[size_t(payload.sourceIndex)];
        if (embed.section!=payload.section || embed.name!=payload.name) return false;
        const auto target = std::find_if(book_.entries.begin(),book_.entries.end(),
            [&](const Note& note) { return note.id==n.id; });
        return target!=book_.entries.end() &&
               (payload.sourceNote==n.id || target->embeds.size()<Book::maxEmbeds);
    };
    ImGui::PushStyleColor(ImGuiCol_FrameBg,paper);
    if (n.embeds.empty()) {
        const bool changed = field("##body",nullptr,n.body,Book::bodyBytes,h);
        std::optional<EmbedPayload> dropped;
        size_t dropOffset = n.body.size();
        const auto fieldMin = ImGui::GetItemRectMin();
        if (ImGui::BeginDragDropTarget()) {
            EmbedPayload value;
            if (read_embed_payload(ImGui::AcceptDragDropPayload(embedPayloadType),value) &&
                source_matches(value)) {
                dropped = value;
                const auto frame = ImGui::GetStyle().FramePadding;
                dropOffset = line_boundary_offset(n.body,
                    ImGui::GetItemRectSize().x-2*frame.x,
                    ImGui::GetMousePos().y,fieldMin.y+frame.y,ImGui::GetTextLineHeightWithSpacing());
            }
            ImGui::EndDragDropTarget();
        }
        if (dropped && n.embeds.size()<Book::maxEmbeds) {
            if (dropped->sourceNote && dropped->sourceNote!=n.id) {
                pendingMove_ = PendingMove{dropped->sourceNote,dropped->sourceIndex,n.id,dropOffset};
            } else {
                n.embeds.push_back({dropOffset,dropped->section,dropped->name});
                edited_ = immediate_ = true;
            }
        }
        edited_ |= changed;
        if (n.body.empty() && !ImGui::IsItemActive())
            ImGui::GetWindowDrawList()->AddText({ImGui::GetItemRectMin().x+.32f*s,
                ImGui::GetItemRectMin().y+.24f*s},muted,"Write a note...");
        ImGui::PopStyleColor();
        return;
    }

    const std::string originalBody = n.body;
    const std::vector<Embed> originalEmbeds = n.embeds;
    std::vector<std::string> parts;
    parts.reserve(originalEmbeds.size()+1);
    size_t previous = 0;
    for (const auto& embed : originalEmbeds) {
        parts.push_back(originalBody.substr(previous,embed.offset-previous));
        previous = embed.offset;
    }
    parts.push_back(originalBody.substr(previous));

    std::optional<EmbedPayload> dropped;
    size_t dropAfter = 0;
    size_t dropOffset = 0;
    std::optional<size_t> droppedAbsolute;
    std::optional<size_t> removeEmbed;
    bool textChanged = false;
    std::string nextBody;
    std::vector<Embed> nextEmbeds;
    nextBody.reserve(originalBody.size());
    nextEmbeds.reserve(originalEmbeds.size()+1);
    const auto childFlags = ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoMove |
                            ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize |
                            ImGuiWindowFlags_NoCollapse;
    ImGui::BeginChild("body-flow",{0,h},0,childFlags);
    for (size_t i=0;i<parts.size();++i) {
        ImGui::PushID(int(i));
        const auto oldSize = parts[i].size();
        const auto otherSize = originalBody.size()-oldSize;
        const auto limit = Book::bodyBytes-otherSize;
        const float width = std::max(1.f,std::min(w,ImGui::GetContentRegionAvail().x)-2*s);
        const float measured = ImGui::CalcTextSize(parts[i].c_str(),nullptr,false,width).y;
        const float maxHeight = std::max(1.8f*s,h*.58f);
        const float fieldHeight = std::clamp(std::max(1.8f*s,measured+.45f*s),1.8f*s,maxHeight);
        textChanged |= field("##body-segment",nullptr,parts[i],limit,fieldHeight);

        const auto fieldMin = ImGui::GetItemRectMin();
        if (ImGui::BeginDragDropTarget()) {
            EmbedPayload value;
            if (read_embed_payload(ImGui::AcceptDragDropPayload(embedPayloadType),value) &&
                (value.sourceNote==n.id || originalEmbeds.size()<Book::maxEmbeds) &&
                source_matches(value)) {
                dropped = value;
                dropAfter = i;
                const auto frame = ImGui::GetStyle().FramePadding;
                dropOffset = line_boundary_offset(parts[i],
                    ImGui::GetItemRectSize().x-2*frame.x,
                    ImGui::GetMousePos().y,fieldMin.y+frame.y,ImGui::GetTextLineHeightWithSpacing());
            }
            ImGui::EndDragDropTarget();
        }
        if (originalBody.empty() && i==0 && !ImGui::IsItemActive())
            ImGui::GetWindowDrawList()->AddText({ImGui::GetItemRectMin().x+.32f*s,
                ImGui::GetItemRectMin().y+.24f*s},muted,"Write a note...");

        nextBody += parts[i];
        if (dropped && dropAfter==i)
            nextEmbeds.push_back({nextBody.size(),dropped->section,dropped->name});
        if (i<originalEmbeds.size()) {
            const auto& embed = originalEmbeds[i];
            const float iconSize = 1.05f*s, pad = .3f*s;
            const float rowHeight = std::max(ImGui::GetFrameHeight(),1.45f*s);
            const float available = ImGui::GetContentRegionAvail().x;
            const float labelWidth = ImGui::CalcTextSize(embed.name.c_str()).x;
            const float chipWidth = std::min(available,std::max(rowHeight,iconSize+labelWidth+pad*2.7f));
            const ImVec2 pos = ImGui::GetCursorScreenPos();
            ImGui::InvisibleButton("##embed",{chipWidth,rowHeight});
            const bool hovered = ImGui::IsItemHovered();
            const bool clicked = ImGui::IsItemClicked(ImGuiMouseButton_Right);
            auto* draw = ImGui::GetWindowDrawList();
            const ImVec2 end{pos.x+chipWidth,pos.y+rowHeight};
            draw->AddRectFilled(pos,end,hovered ? selected : hover,std::round(.22f*s));
            if (callbacks.icon)
                callbacks.icon(embed.section,embed.name,{pos.x+pad,pos.y+(rowHeight-iconSize)*.5f},iconSize);
            else
                draw->AddRect({pos.x+pad,pos.y+(rowHeight-iconSize)*.5f},
                              {pos.x+pad+iconSize,pos.y+(rowHeight+iconSize)*.5f},amber,
                              std::round(.15f*s),0,std::max(1.f,.08f*s));
            const float textX = pos.x+pad+iconSize+pad*.65f;
            draw->PushClipRect(pos,end,true);
            draw->AddText({textX,pos.y+(rowHeight-ImGui::GetTextLineHeight())*.5f},ink,
                          embed.name.c_str());
            draw->PopClipRect();
            if (clicked && callbacks.rightClick) callbacks.rightClick(embed.section,embed.name);
            if (ImGui::BeginDragDropSource()) {
                EmbedPayload value;
                std::memcpy(value.section,embed.section.c_str(),embed.section.size()+1);
                std::memcpy(value.name,embed.name.c_str(),embed.name.size()+1);
                value.sourceNote = n.id;
                value.sourceIndex = int(i);
                ImGui::SetDragDropPayload(embedPayloadType,&value,sizeof(value));
                ImGui::TextUnformatted(embed.name.c_str());
                ImGui::EndDragDropSource();
            }
            ImGui::SameLine(0,.1f*s);
            if (button("x",1.35f*s)) removeEmbed = i;
        }
        ImGui::PopID();
    }
    ImGui::EndChild();
    ImGui::PopStyleColor();

    if (dropped) {
        // The dropped item is inserted at a visual line boundary. Rebuild every
        // offset from the edited text, omitting its old position when moved.
        nextBody.clear();
        nextEmbeds.clear();
        for (size_t i=0;i<parts.size();++i) {
            const auto partStart = nextBody.size();
            nextBody += parts[i];
            const bool crossMove = dropped->sourceNote && dropped->sourceNote!=n.id;
            if (i==dropAfter) {
                droppedAbsolute = partStart+std::min(dropOffset,parts[i].size());
                if (!crossMove)
                    nextEmbeds.push_back({*droppedAbsolute,dropped->section,dropped->name});
            }
            if (i<originalEmbeds.size() &&
                !(dropped->sourceNote==n.id && dropped->sourceIndex==int(i)) &&
                !(removeEmbed && *removeEmbed==i))
                nextEmbeds.push_back({nextBody.size(),originalEmbeds[i].section,originalEmbeds[i].name});
        }
    } else {
        nextBody.clear();
        nextEmbeds.clear();
        for (size_t i=0;i<parts.size();++i) {
            nextBody += parts[i];
            if (i<originalEmbeds.size() && !(removeEmbed && *removeEmbed==i))
                nextEmbeds.push_back({nextBody.size(),originalEmbeds[i].section,originalEmbeds[i].name});
        }
    }
    if (nextBody.size()<=Book::bodyBytes) {
        textChanged |= nextBody!=originalBody;
        const bool embedsChanged = !same_embeds(nextEmbeds,originalEmbeds);
        n.body = std::move(nextBody);
        n.embeds = std::move(nextEmbeds);
        edited_ |= textChanged || embedsChanged;
        if (dropped) {
            if (dropped->sourceNote && dropped->sourceNote!=n.id)
                pendingMove_ = PendingMove{dropped->sourceNote,dropped->sourceIndex,n.id,
                                           droppedAbsolute.value_or(0)};
            immediate_ = true;
        }
        if (removeEmbed) immediate_ = true;
    }
}

void Panel::editor(Note& n, float s, const EmbedCallbacks& callbacks) {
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
    auto drop=[&](Task& task) {
        if (ImGui::BeginDragDropTarget()) {
            EmbedPayload value;
            if (read_embed_payload(ImGui::AcceptDragDropPayload(embedPayloadType),value) &&
                value.sourceNote==n.id && size_t(value.sourceIndex)<n.embeds.size()) {
                const auto& item=n.embeds[value.sourceIndex];
                if (item.section==value.section && item.name==value.name) {
                    if (task.text.empty() || task.text==task.name) task.text=item.name;
                    task.section=item.section;
                    task.name=item.name;
                    task.done=false;
                    task.achieved=task.target=0;
                    edited_=immediate_=true;
                }
            }
            ImGui::EndDragDropTarget();
        }
    };
    ImGui::BeginDisabled(n.tasks.size()>=Book::maxTasks);
    const bool add = (button("+ Add item") || addKey) && n.tasks.size()<Book::maxTasks;
    Task linked;
    if (n.tasks.size()<Book::maxTasks) drop(linked);
    ImGui::EndDisabled();
    if (!linked.section.empty()) n.tasks.push_back(std::move(linked));
    if (!n.embeds.empty()) {
        ImGui::SameLine();
        text(muted,"Drop an item here or on a task to track it");
    }
    if (add) {
        n.tasks.emplace_back();
        edited_ = immediate_ = true;
    }
    ImGui::SetCursorScreenPos(bodyPos);
    const float lines = ImGui::CalcTextSize(n.body.c_str(),nullptr,false,w-2*s).y;
    const float height = n.tasks.empty() ? available-2.6f*s :
        std::clamp(lines+1.5f*s,available*.24f,available*.59f);
    body(n,w,height,s,callbacks);
    int remove = -1;
    if (!n.tasks.empty()) {
        ImGui::PushFont(heading,s);
        text(amber,"CHECKLIST");
        ImGui::PopFont();
        const auto summaryText = summary(n);
        ImGui::SameLine(ImGui::GetCursorPosX()+w-ImGui::CalcTextSize(summaryText.c_str()).x);
        text(muted,summaryText.c_str());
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
            if (ImGui::Checkbox("##check",&t.done)) {
                t.achieved=t.target=0;
                edited_ = immediate_ = true;
            }
            drop(t);
            ImGui::PopStyleVar();
            ImGui::SameLine();
            ImGui::PushStyleColor(ImGuiCol_Text,t.done ? muted : ink);
            ImGui::SetNextItemWidth(-2.2f*s);
            if (add && i+1==int(n.tasks.size())) {
                ImGui::SetKeyboardFocusHere();
                ImGui::SetScrollHereY(1);
            }
            edited_ |= field("##item","Checklist item",t.text,Book::taskBytes);
            drop(t);
            if (t.done && !ImGui::IsItemActive()) {
                const auto a = ImGui::GetItemRectMin(), b = ImGui::GetItemRectMax();
                const float x = a.x+ImGui::GetStyle().FramePadding.x, y = (a.y+b.y)*.5f;
                ImGui::GetWindowDrawList()->AddLine({x,y},{std::min(b.x,x+ImGui::CalcTextSize(t.text.c_str()).x),y},muted);
            }
            ImGui::PopStyleColor();
            ImGui::SameLine();
            if (button("x",1.7f*s)) remove = i;
            if (!t.section.empty()) {
                const auto pos=ImGui::GetCursorScreenPos();
                ImGui::Dummy({1.6f*s,1.35f*s});
                if (callbacks.icon) callbacks.icon(t.section,t.name,pos,1.35f*s);
                if (ImGui::IsItemClicked(ImGuiMouseButton_Right) && callbacks.rightClick)
                    callbacks.rightClick(t.section,t.name);
                ImGui::SameLine();
                const auto it=progress.find(t.section);
                const auto p=it==progress.end()?Progress{}:it->second;
                const auto source=p.source==Source::Inventory?"Inventory":p.source==Source::Global?"Global":"Nearby";
                std::string label=t.done?"Completed":it==progress.end()?"Waiting for inventory":
                    (p.known?std::to_string(p.carried+p.stored):"...")+"/"+std::to_string(p.goal)+"  "+source;
                if (t.done && t.target)
                    label+=" "+std::to_string(t.achieved)+"/"+std::to_string(t.target);
                label+="   /   "+t.name;
                const auto start=ImGui::GetCursorScreenPos();
                const auto width=std::max(s,ImGui::GetContentRegionAvail().x-6*s);
                ImGui::InvisibleButton("##link",{width,1.4f*s});
                auto* draw=ImGui::GetWindowDrawList();
                draw->PushClipRect(start,{start.x+width,start.y+1.4f*s},true);
                draw->AddText(start,t.done||p.met()?green:amber,label.c_str());
                draw->PopClipRect();
                if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s\nFollows the shopping goal. Completion stays checked until reset.",label.c_str());
                if (ImGui::IsItemClicked(ImGuiMouseButton_Right) && callbacks.rightClick)
                    callbacks.rightClick(t.section,t.name);
                drop(t);
                ImGui::SameLine();
                if (button("Unlink")) {
                    t.section.clear();
                    t.achieved=t.target=0;
                    t.name.clear();
                    edited_=immediate_=true;
                }
            }
            ImGui::PopID();
        }
        ImGui::EndChild();
    }
    if (remove>=0) {
        n.tasks.erase(n.tasks.begin()+remove);
        edited_ = immediate_ = true;
    }
    ImGui::PopID();
}

bool Panel::draw(const Status& status, Changes& changes, const stash::Icons& skin,
                 const EmbedCallbacks& callbacks) {
    PasteGuard paste;
    ensure_loaded(status);
    auto result = status.result.load();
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
        if (auto* note = book_.current()) editor(*note,s,callbacks);
        else text(muted,archived_ ? "No archived notes." : "Select a note or click + New note to begin.");
        ImGui::EndChild();
        if (pendingMove_) {
            if (book_.move_embed(pendingMove_->sourceNote,size_t(pendingMove_->sourceIndex),
                                 pendingMove_->targetNote,pendingMove_->targetOffset))
                edited_ = immediate_ = true;
            pendingMove_.reset();
        }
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
