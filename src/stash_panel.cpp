#include "stash_panel.h"
#include "notes_panel.h"
#include "shopping.h"
#include "stash_index.h"
#include "imgui_internal.h"
#include <cmath>
#include <chrono>
#include <cstdio>

namespace stash {
namespace {
constexpr const char* categories[] = {"All types","Weapons","Ammo","Grenades","Outfits",
    "Addons","Medicine","Artifacts","Parts","Other"};
constexpr ImU32 amber = IM_COL32(246,184,63,255), ink = IM_COL32(222,224,205,255);
constexpr ImU32 muted = IM_COL32(161,177,163,255), green = IM_COL32(172,201,125,255);
constexpr ImU32 rule = IM_COL32(72,73,68,255), selected = IM_COL32(67,63,45,255);
constexpr ImU32 paper = IM_COL32(34,34,35,255), rail = IM_COL32(23,23,24,255);
constexpr ImU32 hover = IM_COL32(51,52,49,255);
constexpr auto plain = ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoMove |
                       ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoScrollWithMouse;
void text(ImU32 color, const std::string& str) {
    ImGui::PushStyleColor(ImGuiCol_Text,color);
    ImGui::TextUnformatted(str.c_str());
    ImGui::PopStyleColor();
}
void textWrapped(ImU32 color, const std::string& str) {
    ImGui::PushStyleColor(ImGuiCol_Text,color);
    ImGui::TextWrapped("%s",str.c_str());
    ImGui::PopStyleColor();
}
void title(ImFont* font, float s, const std::string& str) {
    ImGui::PushFont(font,std::round(s*1.25f));
    text(amber,str);
    ImGui::PopFont();
}
std::string number(int n) { return std::to_string(n); }
std::string code(const View& v, int id) {
    auto it = std::find(v.bags.begin(),v.bags.end(),id);
    if (it==v.bags.end()) return "-";
    int index = int(it-v.bags.begin())+1;
    return (index<10 ? "0" : "")+number(index);
}
const Group* find(const std::vector<Group>& groups, const std::string& key) {
    for (auto& g : groups) if (g.section==key) return &g;
    return nullptr;
}
float thumbnail(const Icons& icons, const Item& item, ImVec2 p, float start, float s, float h) {
    if (!icons.texture() || !item.width || !item.height) return start;
    const float scale = std::min(1.7f*s/item.width,(h-1)/item.height);
    const float dx = item.width*scale*.5f, dy = item.height*scale*.5f;
    const float cx = p.x+start+.85f*s, cy = p.y+.5f*h;
    ImGui::GetWindowDrawList()->AddImage(reinterpret_cast<ImTextureID>(icons.texture()),{cx-dx,cy-dy},{cx+dx,cy+dy},
        {(item.x*50+2)/8192.f,(item.y*50+2)/4096.f},
        {((item.x+item.width)*50-2)/8192.f,((item.y+item.height)*50-2)/4096.f});
    return start+1.95f*s;
}
void inline_icon(const Icons& icons,const Item& item) {
    const auto s=ImGui::GetFontSize();
    if (thumbnail(icons,item,ImGui::GetCursorScreenPos(),0,s,1.15f*s)) {
        ImGui::Dummy({1.7f*s,1.15f*s});
        ImGui::SameLine(0,.25f*s);
    }
}
void cell(ImVec2 pos, float l, float r, ImU32 col, const std::string& label, bool right = false) {
    auto* d = ImGui::GetWindowDrawList();
    d->PushClipRect({pos.x+l,pos.y},{pos.x+r,pos.y+ImGui::GetFontSize()*1.25f},true);
    d->AddText({pos.x+(right ? r-ImGui::CalcTextSize(label.c_str()).x : l),pos.y},col,label.c_str());
    d->PopClipRect();
}
} // namespace

void Panel::close() {
    menuPending_=jump_=false;
    inspect_.clear();
    notice_.clear();
    if (indexVisible_ || openIndex_) index::cancel();
    indexVisible_=openIndex_=false;
    indexMatches_.clear();
    openTrackedPlan_=false;
    locks_.clear();
    avoid_.clear();
    openList_=listVisible_=false;
    browser_.close();
    search_.cancel();
    showItem_=false;
    plan_ = {};
    review_.reset();
    overrides_.clear();
    extras_ = skip_ = false;
    clear_marks();
    hovered_ = {};
    alt_ = false;
    icons.close();
    request(0);
    data_.reset();
    view_ = {};
    selected_ = {};
    batch_ = target_ = false;
    keep_.clear();
    bag_ = 0;
    name_[0] = 0;
    dirty_ = true;
}

std::string Panel::label(int id) const {
    const auto it = names_.labels.find(data_->identity(id));
    return code(view_,id)+"  "+(it==names_.labels.end() ? "Unnamed" : it->second);
}

void Panel::select_bag(int id) {
    clear_marks();
    bag_ = id;
    dirty_ = true;
    if (selected_.take) selected_ = {};
    const auto it = id ? names_.labels.find(data_->identity(id)) : names_.labels.end();
    std::snprintf(name_,sizeof name_,"%s",it==names_.labels.end() ? "" : it->second.c_str());
}

void Panel::mark(const Selection& row, bool range, bool add) {
    allMarked_ = false;
    if (anchor_.take!=row.take) clear_marks();
    if (!add) marked_.clear();
    auto include = [&](const Selection& next) {
        // A whole stack and its individual lots must never both be charged.
        marked_.erase(std::remove_if(marked_.begin(),marked_.end(),[&](const Selection& old) {
            return old.section==next.section && (old.source<0 || next.source<0 || old==next);
        }),marked_.end());
        marked_.push_back(next);
    };
    if (range && !anchor_.section.empty()) {
        const auto& pane = row.take ? right_ : left_;
        std::vector<Selection> visible;
        for (auto& g : row.take ? view_.stored : view_.carried) {
            visible.push_back({g.section,row.take});
            if (g.lots.size()>1 && pane.expanded.count(g.section))
                for (auto lot : g.lots) visible.push_back({g.section,row.take,lot.bag,lot.condition});
        }
        auto a = std::find(visible.begin(),visible.end(),anchor_);
        auto b = std::find(visible.begin(),visible.end(),row);
        if (a!=visible.end() && b!=visible.end()) {
            if (b<a) std::swap(a,b);
            // A range starting or ending inside an expanded stack includes
            // only the covered lots. Interior groups use the parent once.
            for (auto it=a;it<=b;++it) {
                bool partial = (it->section==a->section && a->source>=0) ||
                               (it->section==b->section && b->source>=0 && a->section!=b->section);
                if (partial!=(it->source>=0)) continue;
                include(*it);
            }
            return;
        }
    }
    anchor_ = row;
    include(row);
}

int Panel::resolve_drop() const {
    if (bag_) return bag_;
    int id = -1;
    for (auto& row : marked_) {
        auto it = view_.destinations.find(row.section);
        if (it==view_.destinations.end()) return -1;
        id = id==-1 || id==it->second ? it->second : automatic;
    }
    return id;
}

std::string Panel::destination() const {
    if (drag_.target==automatic) return "Automatic   /   multiple bags";
    if (drag_.sameBag) return "Destination in selection. Choose a separate source.";
    if (drag_.target==-1) return selected_.take ? "Drop on inventory or another bag" : "Choose a bag or map marker";
    if (selected_.take && drag_.target>0) return "Move to "+label(drag_.target);
    return drag_.target ? label(drag_.target) : "On you";
}

std::string Panel::weight() const {
    double grams = 0;
    auto add = [&](const std::string& section, int count) {
        const auto& item = data_->items.at(section);
        if (item.grams<0) return false;
        grams += double(item.grams)*count/(item.category==2 ? item.unit : 1);
        return true;
    };
    if (marked_.size()>1) {
        for (const auto& row : marked_) {
            const auto* group = find(row.take ? view_.stored : view_.carried,row.section);
            if (!group) return "Weight unknown";
            int count = 0;
            for (auto lot : group->lots)
                if (row.source<0 || (lot.bag==row.source && lot.condition==row.condition)) count += lot.count;
            if (!count || !add(row.section,count)) return "Weight unknown";
        }
    } else if (!add(selected_.section,drag_.count)) return "Weight unknown";
    char label[48];
    std::snprintf(label,sizeof label,"Est. %.2f kg",grams/1000);
    return label;
}

void Panel::alt(bool down) {
    if (down==alt_) return;
    alt_ = down;
    if (down) dial_ = {};
    else if (!dial_.row.section.empty()) dial_.release = true;
}

bool Panel::wheel(long delta) {
    if (indexVisible_ || openIndex_) return false;
    if (alt_ && !drag_.limit && data_ && !hovered_.section.empty()) {
        if (dirty_ || ImGui::IsAnyItemActive() || ImGui::GetIO().WantTextInput) return true;
        auto& d = dial_;
        if (d.row.section.empty()) {
            d.row = hovered_;
            const auto& key = d.row.section;
            d.unit = data_->items.at(key).unit;
            // Text search hides rows, not their routes. Keep category and condition filters.
            auto left = left_.filter, right = right_.filter;
            left.query[0] = right.query[0] = 0;
            // Only group the hovered section, even for a very large stash.
            Snapshot subset;
            subset.positions = data_->positions;
            subset.items.emplace(key,data_->items.at(key));
            for (const auto& row : data_->rows)
                if (row.section==key) subset.rows.push_back(row);
            d.routes = filter(subset,radius_,bag_,left,right);
            d.bag = d.row.source>0 ? d.row.source : bag_;
            if (!d.bag && d.routes.destinations.count(key)) d.bag = d.routes.destinations.at(key);
            if (d.bag) {
                auto limit = [&](bool take) {
                    int n = route(*data_,d.routes,key,take,1000000000,d.bag,-1,d.row.condition).total;
                    return (n+d.unit-1)/d.unit;
                };
                d.low = -limit(false);
                d.high = limit(true);
            }
        }
        const int64_t ticks = int64_t(d.remainder)+delta;
        d.remainder = long(ticks%120);
        d.steps = int(std::clamp<int64_t>(d.steps+ticks/120,d.low,d.high));
        return true;
    }
    if (!drag_.limit) return false;
    if (marked_.size()>1) return true;
    const auto ticks = int64_t(drag_.remainder)+delta;
    drag_.remainder = long(ticks%120);
    const auto steps = (int64_t(drag_.count)+drag_.unit-1)/drag_.unit+ticks/120;
    drag_.count = int(std::clamp<int64_t>(steps*drag_.unit,drag_.unit,drag_.limit));
    drag_.moving = true;
    return true;
}

void Panel::finish_dial(uint64_t now) {
    auto& d = dial_;
    if (d.row.section.empty()) return;
    if (!data_ || dirty_ || !(hovered_==d.row) || ImGui::IsAnyItemActive() ||
        ImGui::IsMouseClicked(0) || ImGui::GetIO().WantTextInput) {
        d = {};
        return;
    }
    const auto& key = d.row.section;
    const bool take = d.steps>0;
    const auto plan = route(*data_,d.routes,key,take,std::abs(d.steps)*d.unit,d.bag,-1,d.row.condition);
    if (d.release) {
        const auto* group = find(take ? d.routes.stored : d.routes.carried,key);
        if (group && plan.total && submit(data_,moves(*group,plan,take,d.row.condition),radius_,now)) {
            selected_ = {};
            clear_marks();
        }
        d = {};
        return;
    }
    ImGui::BeginTooltip();
    inline_icon(icons,data_->items.at(key));
    text(amber,data_->items.at(key).name+(d.row.condition<0 ? "" : "   "+number(d.row.condition)+"%"));
    if (!d.bag) text(muted,"Select a rucksack first");
    else {
        text(green,label(d.bag));
        const int carried = view_.carriedTotals.count(key) ? view_.carriedTotals.at(key) : 0;
        const auto action = d.steps ? (take ? "Take " : "Store ")+number(plan.total) : "No change";
        text(ink,action+"   /   On you: "+number(carried)+
            " > "+number(carried+(take ? plan.total : -plan.total)));
        text(muted,"Up: take   /   Down: store   /   Release Alt: apply   /   Esc: cancel");
    }
    ImGui::EndTooltip();
}

void Panel::send(int destination, int quantity) {
    if (selected_.take && drag_.moving && destination>0) {
        if (dirty_ || marked_.empty()) return;
        Order order;
        for (const auto& row : marked_) {
            const auto* g = find(view_.stored,row.section);
            if (!g || !row.take) return;
            auto plan = route(*data_,view_,row.section,true,marked_.size()>1 ? g->total : quantity,
                              bag_,row.source,row.condition);
            auto part = moves(*g,plan,true,row.condition);
            if (part.empty() || (marked_.size()==1 && plan.total!=quantity)) return;
            for (auto& m : part) m.destination = destination;
            order.insert(order.end(),part.begin(),part.end());
        }
        if (submit(data_,order,radius_,GetTickCount64())) {
            clear_marks();
            selected_ = {};
        }
        return;
    }
    if (marked_.size()>1) {
        if (dirty_) return;
        Order order;
        for (auto& row : marked_) {
            auto* g = find(row.take ? view_.stored : view_.carried,row.section);
            if (!g) return;
            auto plan = route(*data_,view_,row.section,row.take,g->total,
                              destination==automatic ? 0 : destination,row.source,row.condition);
            auto part = moves(*g,plan,row.take,row.condition);
            if (part.empty()) return;
            order.insert(order.end(),part.begin(),part.end());
        }
        if (submit(data_,order,radius_,GetTickCount64())) {
            clear_marks();
            selected_ = {};
        }
        return;
    }
    const auto& sel = selected_;
    auto* g = find(sel.take ? view_.stored : view_.carried,sel.section);
    if (!g || dirty_) return;
    const auto plan = route(*data_,view_,sel.section,sel.take,quantity,destination,sel.source,sel.condition);
    if (plan.total) submit(data_,moves(*g,plan,sel.take,sel.condition),radius_,GetTickCount64());
}

void Panel::drop_target(int id, float x, float y, float width, float height) {
    if (!drag_.moving || id==-1 || (!selected_.take && !id)) return;
    ImVec2 a{x,y}, b{x+width,y+height};
    if (!ImGui::IsMouseHoveringRect(a,b)) return;
    if (selected_.take && id>0) {
        for (const auto& row : marked_) {
            const auto* g = find(view_.stored,row.section);
            if (!g || (row.source>=0 ? row.source==id :
                std::any_of(g->lots.begin(),g->lots.end(),[&](auto lot){return lot.bag==id;}))) {
                drag_.sameBag = true;
                ImGui::GetWindowDrawList()->AddRect(a,b,amber,2.f,2.f);
                return;
            }
        }
    }
    drag_.target = id;
    ImGui::GetWindowDrawList()->AddRect(a,b,green,2.f,2.f);
}

void Panel::finish_drag() {
    if (!drag_.limit) return;
    if (drag_.moving) {
        ImGui::BeginTooltip();
        const bool multi = marked_.size()>1;
        text(amber,multi ? number(int(marked_.size()))+" full stacks" :
             data_->items.at(selected_.section).name+"   x "+number(drag_.count));
        text(ink,weight());
        text(drag_.target==-1 ? muted : green,destination());
        text(muted,multi ? "Esc: cancel" : "Wheel: quantity   /   Esc: cancel");
        ImGui::EndTooltip();
    }
    if (ImGui::IsMouseReleased(0)) {
        if (!drag_.moving && drag_.releasedHere && !drag_.twice) {
            lastClick_ = selected_;
            lastClickCount_ = drag_.clicks;
        }
        if (drag_.moving && drag_.target!=-1) {
            send(drag_.target,drag_.count);
            if (marked_.size()==1) allMarked_ = false;
        }
        else if (!drag_.moving && drag_.twice && drag_.releasedHere) send(bag_,amount_);
        else if (!drag_.moving && drag_.releasedHere && drag_.remove) {
            allMarked_ = false;
            marked_.erase(std::remove(marked_.begin(),marked_.end(),selected_),marked_.end());
            selected_ = marked_.empty() ? Selection{} : marked_.back();
            anchor_ = selected_;
            amount_ = 1;
        } else if (!drag_.moving && drag_.releasedHere && drag_.single) mark(selected_,false,false);
    }
    if (!ImGui::IsMouseDown(0)) drag_ = {};
}

void Panel::sort_rows(bool stored) {
    const auto& pane = stored ? right_ : left_;
    auto& rows = stored ? view_.stored : view_.carried;
    // filter() supplies name order as a stable tiebreaker. Never rearrange
    // the lots or bag rankings used by transfer planning.
    if (pane.sort==Column::Item) {
        if (pane.reverse) std::reverse(rows.begin(),rows.end());
        return;
    }
    auto value = [](const auto& map, const Group& g, int fallback = 0) {
        const auto it = map.find(g.section);
        return it==map.end() ? fallback : it->second;
    };
    auto key = [&](const Group& g) {
        switch (pane.sort) {
        case Column::Condition: return pane.reverse ? g.high*101+g.low : g.low*101+g.high;
        case Column::Pack: return stored ? value(view_.carriedTotals,g) : g.total;
        case Column::Stash: return stored ? g.total : value(view_.storedTotals,g);
        case Column::Bag: return stored ? g.ranked.front().first : bag_ ? bag_ : value(view_.destinations,g);
        case Column::Keep: return value(keep_,g,g.total);
        default: return 0;
        }
    };
    std::stable_sort(rows.begin(),rows.end(),[&](const Group& a,const Group& b) {
        return pane.reverse ? key(a)>key(b) : key(a)<key(b);
    });
}

void Panel::inventory(bool stored, float s, ImFont* heading) {
    auto& pane = stored ? right_ : left_;
    auto& f = pane.filter;
    const auto& rows = stored ? view_.stored : view_.carried;
    const float w = ImGui::GetContentRegionAvail().x, gap = ImGui::GetStyle().ItemSpacing.x;
    const float x = ImGui::GetCursorPosX();
    title(heading,s,stored ? "Stored" : "On you");
    ImGui::SameLine(x+w*.54f);
    std::string count = number(int(rows.size()))+(rows.size()==1 ? " type" : " types");
    if (!stored && data_->weightTenths>=0)
        count += "   /   "+number(data_->weightTenths/10)+"."+number(data_->weightTenths%10)+" kg";
    text(muted,count);
    ImGui::SetNextItemWidth(w*.60f-gap);
    bool changed = ImGui::InputTextWithHint("##find",stored ? "Search rucksacks" : "Search inventory",f.query,sizeof f.query);
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayNormal))
        ImGui::SetTooltip("Search names or IDs:  |  means OR,  &  means AND (first).\nExample: bandage | light & suit");
    ImGui::SameLine();
    ImGui::SetNextItemWidth(-1);
    changed |= ImGui::Combo("##type",&f.category,
        categories,IM_ARRAYSIZE(categories));
    ImGui::SetNextItemWidth(w*.31f-gap);
    changed |= ImGui::Combo("##condition",&f.mode,"Any %\0Below\0At least\0Exactly\0Above\0");
    ImGui::SameLine();
    ImGui::SetNextItemWidth(w*.19f-gap);
    ImGui::BeginDisabled(!f.mode);
    changed |= ImGui::InputInt("##cut",&f.threshold,0,0);
    ImGui::EndDisabled();
    f.threshold = std::clamp(f.threshold,0,100);
    ImGui::SameLine();
    if (ImGui::Button(f.descending ? "High first" : "Low first",{w*.25f-gap,0})) {
        f.descending = !f.descending;
        changed = true;
    }
    ImGui::SameLine();
    if (stored) changed |= ImGui::Checkbox("On you",&f.carried);
    else if (ImGui::Button("Reset",{-1,0})) { f = {}; changed = true; }
    if (changed) {
        clear_marks();
        dirty_ = true;
        selected_ = {};
        if (!stored) keep_.clear();
    }
    const auto& keys = ImGui::GetIO();
    if (!dirty_ && !drag_.limit && !ImGui::IsAnyItemActive() && !keys.WantTextInput &&
        keys.KeyMods==ImGuiMod_Ctrl && ImGui::IsKeyPressed(ImGuiKey_A,false) &&
        ImGui::IsWindowHovered(ImGuiHoveredFlags_ChildWindows)) {
        clear_marks();
        selected_ = {};
        batch_ = target_ = false;
        // Include each filtered group once, regardless of expansion and scroll.
        for (const auto& g : rows) marked_.push_back({g.section,stored});
        if (!rows.empty()) {
            selected_ = anchor_ = marked_.front();
            amount_ = rows.front().total;
            allMarked_ = true;
        }
    }
    ImGui::Separator();
    auto header = ImGui::GetCursorScreenPos();
    const float width = w-ImGui::GetStyle().ScrollbarSize;
    auto headingCell = [&](Column column,float l,float r,const char* name) {
        ImGui::SetCursorScreenPos({header.x+l,header.y});
        if (ImGui::InvisibleButton(name,{r-l,s})) {
            pane.reverse = pane.sort==column ? !pane.reverse : column==Column::Pack || column==Column::Stash;
            pane.sort = column;
            dirty_ = pane.scrollTop = true;
            lastClick_ = anchor_ = {};
        }
        const bool active = pane.sort==column, hover = ImGui::IsItemHovered();
        const auto color = active ? amber : hover ? ink : muted;
        const float cx = header.x+(column==Column::Item ? ImGui::CalcTextSize(name).x+s*.5f : r-s*.32f);
        const float cy = header.y+s*.52f;
        auto arrow = [&](float y,float h) {
            ImGui::GetWindowDrawList()->AddTriangleFilled({cx-s*.21f,y+h},{cx+s*.21f,y+h},{cx,y-h},color);
        };
        if (active) arrow(cy,pane.reverse ? -s*.16f : s*.16f);
        else { arrow(cy-s*.14f,s*.1f); arrow(cy+s*.14f,-s*.1f); }
        cell(header,l,r-s*.7f,color,name,column!=Column::Item);
    };
    headingCell(Column::Item,0,width*.42f,"ITEM");
    headingCell(Column::Condition,width*.42f,width*.62f,"COND.");
    headingCell(Column::Pack,width*.62f,width*.75f,"PACK");
    headingCell(Column::Stash,width*.75f,width*.89f,"STASH");
    if (!stored && batch_) headingCell(Column::Keep,width*.89f,width,"KEEP");
    else headingCell(Column::Bag,width*.89f,width,"BAG");
    if (pane.scrollTop) { ImGui::SetNextWindowScroll({-1,0}); pane.scrollTop = false; }
    ImGui::BeginChild("rows",{0,-1.65f*s},0,ImGuiWindowFlags_AlwaysVerticalScrollbar);
    const float h = std::floor(s*1.39f);
    int line = 0;
    ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing,ImVec2(0,0));
    int category = 0;
    for (const auto& g : rows) {
        const auto& item = data_->items.at(g.section);
        if (pane.grouped && category!=item.category) {
            category = item.category;
            const auto p = ImGui::GetCursorScreenPos();
            const auto name = categories[category];
            const float length = ImGui::CalcTextSize(name).x;
            const float mid = p.x+width*.5f, y = p.y+h*.5f;
            auto d = ImGui::GetWindowDrawList();
            d->AddLine({p.x,y},{mid-length*.5f-s,y},rule);
            d->AddText({mid-length*.5f,y-s*.5f},green,name);
            d->AddLine({mid+length*.5f+s,y},{p.x+width,y},rule);
            ImGui::Dummy({width,h});
        }
        const auto& totals = stored ? view_.carriedTotals : view_.storedTotals;
        const auto other = totals.find(g.section);
        const bool multiple = g.lots.size()>1;
        const bool expanded = pane.expanded.count(g.section)!=0;
        auto row = [&](int index, int source, int low, int high, int qty) {
            const auto p = ImGui::GetCursorScreenPos();
            const bool child = index>=0, edit = !stored && batch_ && !child;
            ++line;
            if (!ImGui::IsRectVisible({width,h})) { ImGui::Dummy({width,h}); return; }
            ImGui::PushID(g.section.c_str());
            ImGui::PushID(index);
            Selection key{g.section,stored,source,child ? low : -1};
            const bool chosen = allMarked_ ? stored==selected_.take && !child :
                                std::find(marked_.begin(),marked_.end(),key)!=marked_.end();
            const float edge = edit ? width*.90f : width;
            const auto end = ImVec2(p.x+edge,p.y+h);
            ImGui::InvisibleButton("row",{edge,h});
            right_click(g.section,item.name);
            const bool over = ImGui::IsItemHovered();
            if (over) hovered_ = key;
            const bool toggle = multiple && !child && ImGui::GetIO().MousePos.x<p.x+1.5f*s;
            if (ImGui::IsItemClicked()) {
                if (toggle) {
                    clear_marks();
                    selected_ = {};
                    if (expanded) pane.expanded.erase(g.section);
                    else pane.expanded.insert(g.section);
                } else {
                    // ImGui reports a double-click only on press 2. Consume disjoint
                    // pairs in a longer burst, using its same time/distance limits.
                    const int clicks = ImGui::GetMouseClickedCount(0);
                    const bool twice = clicks>1 && clicks==lastClickCount_+1 &&
                        lastClick_==key && marked_.size()<=1;
                    const auto& io = ImGui::GetIO();
                    if (twice || !chosen || io.KeyShift) mark(key,!twice && io.KeyShift,!twice && io.KeyCtrl);
                    selected_ = key;
                    lastClick_ = {};
                    amount_ = shortcut(item.unit,qty,twice && io.KeyShift,twice && io.KeyCtrl);
                    drag_ = {};
                    drag_.row = ImGui::GetItemID();
                    drag_.clicks = clicks;
                    drag_.limit = qty;
                    drag_.unit = drag_.count = std::min(item.unit,qty);
                    if (allMarked_) drag_.count = qty;
                    drag_.twice = twice;
                    drag_.remove = !twice && chosen && io.KeyCtrl && !io.KeyShift;
                    drag_.single = chosen && !io.KeyCtrl && !io.KeyShift;
                    target_ = batch_ = false;
                }
            }
            if (drag_.row==ImGui::GetItemID()) drag_.releasedHere = over;
            if (!drag_.limit && dial_.row.section.empty() && over && ImGui::IsItemHovered(ImGuiHoveredFlags_DelayNormal)) {
                ImGui::BeginTooltip();
                ImGui::PushTextWrapPos(ImGui::GetCursorPosX()+std::min(s*24,ImGui::GetIO().DisplaySize.x*.42f));
                text(amber,item.name);
                text(green,std::string(categories[item.category])+"   /   "+number(qty)+"   /   "+
                    (low==high ? number(low) : number(low)+"-"+number(high))+"%");
                if (!item.description.empty() && item.description!=item.name) text(ink,item.description);
                else text(muted,"No description available.");
                if (item.grams>=0) {
                    char weight[64];
                    std::snprintf(weight,sizeof weight,"%.2f kg per %s",item.grams*.001,item.unit>1 ? "full box" : "item");
                    text(green,weight);
                }
                text(muted,g.section);
                if (toggle) text(amber,"Click to expand or collapse");
                ImGui::PopTextWrapPos();
                ImGui::EndTooltip();
            }
            auto* d = ImGui::GetWindowDrawList();
            d->AddRectFilled(p,end,chosen ? selected : over ? hover :
                (line&1) ? IM_COL32(70,69,67,26) : IM_COL32(8,8,10,42));
            const ImVec2 base{p.x,p.y+(h-s)*.5f};
            if (multiple && !child) cell(base,s*.3f,s*1.5f,amber,expanded ? "-" : "+");
            const float start = thumbnail(icons,item,p,child ? 2*s : 1.45f*s,s,h);
            const auto condition = (low==high ? number(low) : number(low)+"-"+number(high))+"%";
            const float edgeName = width*.62f-ImGui::CalcTextSize(condition.c_str()).x-.5f*s;
            cell(base,start,edgeName,chosen ? amber : child ? muted : ink,item.name);
            cell(base,edgeName,width*.62f,low<10 ? amber : muted,condition,true);
            const auto across = child || other==totals.end() ? "-" : number(other->second);
            cell(base,width*.62f,width*.75f,stored ? muted : ink,stored ? across : number(qty),true);
            cell(base,width*.75f,width*.89f,stored ? ink : muted,stored ? number(qty) : across,true);
            if (edit) {
                ImGui::SameLine(0,0);
                int keep = keep_.count(g.section) ? keep_.at(g.section) : qty;
                ImGui::SetNextItemWidth(width-edge);
                if (ImGui::InputInt("##keep",&keep,0,0)) keep_[g.section] = std::clamp(keep,0,qty);
                if (ImGui::IsItemDeactivatedAfterEdit() && pane.sort==Column::Keep) dirty_ = true;
            } else {
                int id = source;
                if (!stored) {
                    auto dest = view_.destinations.find(g.section);
                    id = bag_ ? bag_ : dest!=view_.destinations.end() ? dest->second : 0;
                } else if (!child) id = g.ranked.front().first;
                cell(base,width*.89f,width-.2f*s,green,code(view_,id)+
                     (stored && !child && g.ranked.size()>1 ? "+" : ""),true);
            }
            ImGui::PopID();
            ImGui::PopID();
        };
        row(-1,-1,g.low,g.high,g.total);
        if (multiple && expanded) {
            int i = 0;
            for (auto lot : g.lots) row(i++,lot.bag,lot.condition,lot.condition,lot.count);
        }
    }
    if (stored && view_.bags.empty()) {
        text(amber,"No rucksacks within "+number(radius_)+" m.");
        text(muted,radius_<150 ? "Move closer or increase the radius." : "Move closer to your stash.");
    } else if (rows.empty()) text(muted,"No matching items");
    ImGui::PopStyleVar();
    ImGui::EndChild();
    if (stored) {
        if (ImGui::SmallButton("Reset filters")) { f = {}; dirty_ = true; selected_ = {}; clear_marks(); }
        ImGui::SameLine();
    } else if (batch_) {
        if (ImGui::SmallButton("Reset quantities")) { keep_.clear(); dirty_ = true; }
        ImGui::SameLine();
    }
    bool any = false, all = true;
    for (auto& g : rows) if (g.lots.size()>1) {
        any = true;
        if (!pane.expanded.count(g.section)) all = false;
    }
    ImGui::BeginDisabled(!any);
    if (ImGui::SmallButton(any && all ? "Collapse all" : "Expand all")) {
        clear_marks();
        selected_ = {};
        pane.expanded.clear();
        if (!all) for (auto& g : rows) if (g.lots.size()>1) pane.expanded.insert(g.section);
    }
    ImGui::EndDisabled();
    ImGui::SameLine();
    if (ImGui::Checkbox("Group",&pane.grouped)) {
        clear_marks();
        pane.scrollTop = dirty_ = true;
    }
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("Sort within categories\nCtrl: toggle  /  Shift: range  /  Ctrl+A: all");
}

void Panel::preview(float s) {
    const float w = ImGui::GetContentRegionAvail().x;
    if (marked_.size()>1 || (allMarked_ && !drag_.moving)) {
        text(amber,number(int(marked_.size()))+(marked_.size()==1 ? " stack selected" : " stacks selected"));
        text(ink,drag_.moving ? weight() : "Drag any selected row to move full stacks.");
        if (drag_.moving) text(drag_.target==-1 ? muted : green,destination());
        else text(muted,"Ctrl: toggle   /   Shift: range   /   Esc: clear");
        ImGui::BeginChild("selected rows");
        for (auto& row : marked_) {
            inline_icon(icons,data_->items.at(row.section));
            std::string name = data_->items.at(row.section).name;
            if (row.condition>=0) name += "   "+number(row.condition)+"%";
            if (!row.take) {
                auto it = view_.destinations.find(row.section);
                int id = drag_.target>0 ? drag_.target : bag_ ? bag_ :
                         it==view_.destinations.end() ? 0 : it->second;
                text(id ? ink : amber,(id ? code(view_,id) : "Choose bag")+"   "+name);
            } else text(ink,name);
        }
        ImGui::EndChild();
        return;
    }
    if (drag_.moving) {
        const auto& sel = selected_;
        inline_icon(icons,data_->items.at(sel.section));
        text(amber,data_->items.at(sel.section).name);
        text(ink,(sel.take ? (drag_.target>0 ? "Move " : "Take ") : "Store ")+number(drag_.count)+" of "+number(drag_.limit)+"   /   "+weight());
        text(drag_.target==-1 ? muted : green,destination());
        if (drag_.target!=-1) text(ink,"Release to transfer");
        text(muted,"Wheel: quantity   /   Esc: cancel");
        return;
    }
    ImGui::PushStyleColor(ImGuiCol_Text,batch_ ? muted : amber);
    if (ImGui::Button("Transfer",{w*.47f,0})) batch_ = false;
    ImGui::PopStyleColor();
    ImGui::SameLine();
    ImGui::PushStyleColor(ImGuiCol_Text,batch_ ? amber : muted);
    if (ImGui::Button("Filtered deposit",{-1,0})) batch_ = true;
    ImGui::PopStyleColor();
    if (batch_) {
        text(amber,"One-time Keep amounts for visible stacks");
        ImGui::BeginChild("plans",{0,-3.3f*s});
        Order order;
        int total = 0, pending = 0;
        for (auto& g : view_.carried) {
            const auto it = keep_.find(g.section);
            if (it==keep_.end() || it->second>=g.total) continue;
            auto plan = route(*data_,view_,g.section,false,g.total-it->second,bag_);
            if (!plan.total) ++pending;
            total += plan.total;
            auto part = moves(g,plan,false,-1);
            order.insert(order.end(),part.begin(),part.end());
            inline_icon(icons,data_->items.at(g.section));
            text(plan.total ? ink : amber,(plan.total ? number(plan.total)+" to "+code(view_,plan.steps.front().first)
                                                       : "Choose bag")+"   "+data_->items.at(g.section).name);
        }
        ImGui::EndChild();
        text(pending ? amber : green,number(total)+" to store   /   "+number(pending)+" unrouted");
        ImGui::BeginDisabled(!total || pending || dirty_);
        if (ImGui::Button("Store listed items",{-1,0}) && submit(data_,order,radius_,GetTickCount64())) keep_.clear();
        ImGui::EndDisabled();
        return;
    }
    const auto& sel = selected_;
    const auto* g = find(sel.take ? view_.stored : view_.carried,sel.section);
    if (!g || dirty_) {
        text(muted,"Select an item on either side.");
        text(muted,"Drag to inventory, Stored, bag name or marker.");
        text(muted,"Scroll while dragging to change quantity.");
        text(muted,"Double-click: 1    Shift: 3    Ctrl: 10    Both: all");
        text(muted,"Alt + wheel: up to take, down to store. Release Alt to apply.");
        text(muted,"Quick Stash: save pack targets and restock.");
        return;
    }
    const auto& item = data_->items.at(sel.section);
    int available = 0, have = 0;
    for (auto lot : g->lots)
        if (sel.source<0 || (lot.bag==sel.source && lot.condition==sel.condition)) available += lot.count;
    for (auto& r : data_->rows) if (!r.bag && r.section==sel.section) have += r.count;
    if (!available) { selected_ = {}; return; }
    inline_icon(icons,item);
    text(amber,item.name);
    text(muted,number(available)+" available    /    "+number(have)+" on you");
    if (item.unit>1) text(muted,"Buttons count boxes of "+number(item.unit)+". Enter units.");
    ImGui::PushStyleColor(ImGuiCol_Text,target_ ? muted : amber);
    if (ImGui::Button(sel.take ? "Take quantity" : "Store quantity",{w*.47f,0})) target_ = false;
    ImGui::PopStyleColor();
    ImGui::SameLine();
    ImGui::PushStyleColor(ImGuiCol_Text,target_ ? amber : muted);
    if (ImGui::Button(sel.take ? "Carry total" : "Keep total",{-1,0})) target_ = true;
    ImGui::PopStyleColor();
    for (int n : {1,3,10,0}) {
        if (ImGui::Button(n ? number(n).c_str() : "All",{w*.11f,0})) {
            target_ = false;
            amount_ = n ? std::min(available,n*item.unit) : available;
        }
        ImGui::SameLine();
    }
    ImGui::SetNextItemWidth(-1);
    ImGui::InputInt("##quantity",&amount_,0,0);
    amount_ = std::clamp(amount_,0,1000000000);
    const int requested = target_ ? std::max(0,sel.take ? amount_-have : have-amount_) : amount_;
    const auto plan = route(*data_,view_,sel.section,sel.take,requested,bag_,sel.source,sel.condition);
    if (!requested) text(muted,"Nothing to move");
    else if (!plan.total) text(amber,"Select a destination rucksack.");
    else {
        text(plan.total<requested ? amber : green,(sel.take ? "Take " : "Store ")+number(plan.total)+
             (plan.total<requested ? " (limited)" : "")+"    /    "+
             number(have+(sel.take ? plan.total : -plan.total))+" after");
        if (ImGui::Button(sel.take ? "Take now" : "Store now",{-1,0})) send(bag_,plan.total);
        ImGui::BeginChild("route");
        for (auto [id,n] : plan.steps) text(ink,number(n)+(sel.take ? " from " : " to ")+label(id));
        ImGui::EndChild();
    }
}

void Panel::draw_history(float s, ImFont* heading) {
    const auto entries = history();
    ImGui::Separator();
    title(heading,s,"History");
    ImGui::SameLine();
    if (!entries.empty()) {
        text(muted,number(int(entries.size())));
        ImGui::SameLine();
    }
    const auto& io = ImGui::GetIO();
    const bool shortcut = io.KeyCtrl && !io.KeyAlt && !io.KeyShift && !io.KeySuper &&
        !io.WantTextInput && !ImGui::IsAnyItemActive() && ImGui::IsKeyPressed(ImGuiKey_Z,false);
    const bool enabled = !entries.empty() && !dirty_ && !drag_.limit && !review_ &&
                         !indexVisible_ && !openIndex_ && !listVisible_ && !openList_;
    ImGui::BeginDisabled(!enabled);
    const bool clicked = ImGui::Button("Undo last   /   Ctrl+Z",{-1,0});
    ImGui::EndDisabled();
    if (enabled && (clicked || shortcut) && undo(data_,entries.front(),radius_,GetTickCount64())) {
        clear_marks();
        selected_ = {};
    }
    ImGui::BeginChild("history",{0,-1.6f*s});
    if (entries.empty()) text(muted,"Transfers appear here until you close the PDA.");
    else if (newest_.lock()!=entries.front()) {
        newest_ = entries.front();
        ImGui::SetScrollY(0);
    }
    auto place = [&](const Entry& entry,int id) -> std::string {
        if (!id) return "You";
        if (!data_->positions.count(id) || data_->identity(id)!=entry.identities.at(id)) return "?";
        return code(view_,id);
    };
    for (auto& entry : entries) {
        const auto& first = entry->order.front();
        const auto routeText = [&](const Move& m) {
            return place(*entry,m.take ? m.bag : 0)+" > "+place(*entry,m.take ? m.destination : m.bag);
        };
        auto route = routeText(first);
        int count = 0;
        for (auto& m : entry->order) {
            count += m.count;
            if (m.bag!=first.bag) route = m.take ? "Bags > "+place(*entry,m.destination) : "You > Bags";
        }
        if (std::any_of(entry->order.begin(),entry->order.end(),
            [&](const Move& m){return m.take!=first.take;})) route = "Balance";
        auto item = [&](const Move& m) {
            return entry->names.at(m.section)+(m.condition<100 ? "   "+number(m.condition)+"%" : "");
        };
        auto p = ImGui::GetCursorScreenPos();
        float w = ImGui::GetContentRegionAvail().x;
        ImGui::Dummy({w,s*1.06f});
        if (!ImGui::IsItemVisible()) continue;
        cell(p,0,w*.26f,green,route);
        const auto icon=data_->items.find(first.section);
        const float left=icon==data_->items.end()?w*.26f:thumbnail(icons,icon->second,p,w*.26f,s,1.06f*s);
        cell(p,left,w*.82f,ink,entry->order.size()==1 ? item(first) :
             number(int(entry->order.size()))+" lots   /   "+entry->names.at(first.section)+" ...");
        cell(p,w*.82f,w,amber,"x"+number(count),true);
        if (ImGui::IsItemHovered()) {
            ImGui::BeginTooltip();
            for (auto& m : entry->order) {
                if (data_->items.count(m.section)) inline_icon(icons,data_->items.at(m.section));
                text(ink,routeText(m)+"    "+item(m)+"    x"+number(m.count));
            }
            ImGui::EndTooltip();
        }
    }
    ImGui::EndChild();
}

bool Panel::save_settings(notes::StashNames next, notes::Changes& changes) {
    auto ticket = changes.latest.publish(next.encode());
    full_ = !ticket;
    if (!ticket) return false;
    ticket_ = ticket;
    names_ = std::move(next);
    changes.flush.store(ticket_);
    dirty_ = true;
    return true;
}

void Panel::track(const std::map<std::string,int>& goals,notes::Changes& changes) {
    auto next=names_;
    for (auto& [id,count]:goals) next.tracked[id]=std::max(next.tracked[id],count);
    if (next.tracked!=names_.tracked) save_settings(std::move(next),changes);
    outstanding_=false;
    listQuery_[0]=0;
    openList_=true;
}

void Panel::connect(notes::Panel* book,const notes::Status& status,notes::Changes& notes,
                    const notes::Status& prefs,notes::Changes& settings,bool items) {
    notebook_=book;
    noteStatus_=&status;
    noteChanges_=&notes;
    canBrowse_=items;
    if (!loaded_ && prefs.result.load()==notes::Result::Ready) {
        std::string bytes;
        uint32_t ticket=0;
        loaded_=prefs.initial.read(bytes,ticket) && names_.load(bytes);
        if (loaded_) dirty_=true;
    }
    settings_=loaded_ && prefs.result.load()==notes::Result::Ready ? &settings : nullptr;
}

void Panel::context(const std::string& id,const std::string& name) {
    if (drag_.limit || !dial_.row.section.empty() || reorder_ || id.empty()) return;
    menuId_=id;
    menuName_=name;
    menuPending_=true;
}

void Panel::right_click(const std::string& id,const std::string& name) {
    if (ImGui::IsItemClicked(ImGuiMouseButton_Right)) context(id,name);
}

// Draw after the list, outside its clipper and ID stack. A refresh or a
// scroll must never retarget an open menu to another row.
void Panel::menu(bool fromNotes) {
    constexpr auto popup="##itemActions";
    if (menuPending_) {
        ImGui::OpenPopup(popup);
        menuPending_=false;
    }
    auto notify=[&](std::string message) {
        notice_=std::move(message);
        noticeUntil_=ImGui::GetTime()+2.5;
    };
    if (ImGui::BeginPopup(popup)) {
        const auto s=ImGui::GetFontSize();
        const auto catalog=browser::catalog();
        if (catalog && catalog->ids.count(menuId_)) inline_icon(icons,catalog->rows[catalog->ids.at(menuId_)].item);
        else if (data_ && data_->items.count(menuId_)) inline_icon(icons,data_->items.at(menuId_));
        ImGui::PushTextWrapPos(22*s);
        text(amber,menuName_);
        ImGui::PopTextWrapPos();
        ImGui::Separator();
        if (canBrowse_ && ImGui::MenuItem("View in Item viewer")) jump_=true;
        if (canBrowse_ && settings_) {
            const bool fav=names_.favoriteItems.count(menuId_)!=0;
            if (ImGui::MenuItem(fav?"Remove from favorites":"Add to favorites")) {
                auto next=names_;
                if (fav) next.favoriteItems.erase(menuId_);
                else next.favoriteItems.insert(menuId_);
                if (save_settings(std::move(next),*settings_)) {
                    browser_.dirty=true;
                    notify(fav?"Removed from favorites":"Added to favorites");
                } else notify("Could not save favorites");
            }
        }
        if (settings_ && observing) {
            const bool tracked=names_.tracked.count(menuId_)!=0;
            if (ImGui::MenuItem(tracked?"Increase shopping goal by 1":"Add to shopping list")) {
                auto next=names_;
                auto& n=next.tracked[menuId_];
                if (n>=1000000) notify("Shopping goal is at its limit");
                else {
                    const auto message="Shopping goal: "+number(++n);
                    notify(save_settings(std::move(next),*settings_)?message:"Could not save shopping goal");
                }
            }
        }
        if (!fromNotes && notebook_ && ImGui::BeginMenu("Add to notes")) {
            notebook_->ensure_loaded(*noteStatus_);
            const auto titles=notebook_->note_titles();
            if (titles.empty()) ImGui::TextDisabled("No notes available");
            for (const auto& note:titles) {
                ImGui::PushID(note.id);
                const auto label=note.title.empty()?std::string("Untitled"):note.title;
                const auto pos=ImGui::GetCursorScreenPos();
                if (ImGui::Selectable("##note",false,0,{20*s,s}))
                    notify(notebook_->append_embed(note.id,menuId_,menuName_,*noteChanges_)?
                           "Item added to note":"Could not add item to note");
                cell(pos,0,20*s,ink,label);
                ImGui::PopID();
            }
            ImGui::EndMenu();
        }
        if (ImGui::MenuItem("Copy item name")) ImGui::SetClipboardText(menuName_.c_str());
        ImGui::EndPopup();
    }
    if (!notice_.empty() && ImGui::GetTime()<noticeUntil_) {
        auto display=ImGui::GetIO().DisplaySize;
        auto p=ImVec2(display.x*.5f,display.y*.83f);
        auto size=ImGui::CalcTextSize(notice_.c_str());
        p.x-=size.x*.5f;
        auto d=ImGui::GetForegroundDrawList();
        d->AddRectFilled({p.x-10,p.y-6},{p.x+size.x+10,p.y+size.y+6},rail,4);
        d->AddText(p,green,notice_.c_str());
    }
}

void Panel::show_index(const std::string& section) {
    openIndex_=true;
    exactItem_=section;
    indexLevel_.clear();
    indexQuery_[0]=0;
    indexBag_=0;
}

void Panel::draw_index(float s,ImFont* heading,uint64_t now) {
    constexpr auto popup="Global stashes###globalStashes";
    if (openIndex_) {
        ImGui::OpenPopup(popup);
        openIndex_=false;
        index::start();
    }
    if (!ImGui::IsPopupOpen(popup)) {
        if (indexVisible_) index::cancel();
        indexVisible_=false;
        return;
    }
    const auto display=ImGui::GetIO().DisplaySize;
    ImGui::SetNextWindowSize({std::min(display.x*.91f,74*s),display.y*.71f});
    ImGui::SetNextWindowPos({display.x*.5f,display.y*.52f},ImGuiCond_Always,{.5f,.5f});
    if (!ImGui::BeginPopupModal(popup,nullptr,plain)) return;
    indexVisible_=true;
    auto state=index::read();
    title(heading,s,"Global stashes");
    ImGui::SameLine(15*s);
    ImGui::SetNextItemWidth(21*s);
    bool changed=ImGui::InputTextWithHint("##globalFind","Item, ID, bag or level",indexQuery_,sizeof indexQuery_);
    ImGui::SameLine();
    if (ImGui::SmallButton("Clear")) {
        indexQuery_[0]=0;
        exactItem_.clear();
        indexLevel_.clear();
        changed=true;
    }
    const auto width=ImGui::GetWindowWidth();
    ImGui::SameLine(width-17*s);
    if (ImGui::Button("Refresh",{8*s,0})) {
        index::start();
        state=index::read();
        indexLevel_.clear();
        indexBag_=0;
    }
    ImGui::SameLine(width-8*s);
    if (ImGui::Button("Close",{7*s,0}) || ImGui::IsKeyPressed(ImGuiKey_F24,false)) {
        index::cancel();
        indexVisible_=false;
        ImGui::CloseCurrentPopup();
        ImGui::EndPopup();
        return;
    }
    text(muted,"Read only   /   Loaded game, all levels   /   No transfers   /   Refresh to check for changes");
    if (!state.result) {
        indexMatches_.clear();
        indexTotal_=0;
        if (!observing || state.percent<0) text(amber,"Could not verify the storage records. Try Refresh.");
        else ImGui::ProgressBar(state.percent*.01f,{-1,1.3f*s},"Scanning rucksacks...");
        ImGui::EndPopup();
        return;
    }
    const auto& world=*state.result;
    browser::request(observing);
    auto catalog=browser::catalog();
    auto labelFor=[&](int id) {
        auto it=names_.labels.find(world.bags.at(id).identity);
        return it==names_.labels.end() ? "Bag #"+number(id) : it->second;
    };
    ImGui::SetNextItemWidth(15*s);
    const char* levelName="All levels";
    for (const auto& [id,bag]:world.bags)
        if (indexLevel_==bag.level) { levelName=bag.caption.c_str(); break; }
    if (ImGui::BeginCombo("##places",levelName)) {
        auto choose=[&](const std::string& level,const std::string& caption) {
            ImGui::PushID(level.c_str());
            if (ImGui::Selectable(caption.c_str(),level==indexLevel_)) {
                indexLevel_=level;
                changed=true;
            }
            if (!level.empty() && ImGui::IsItemHovered()) ImGui::SetTooltip("%s",level.c_str());
            ImGui::PopID();
        };
        choose("","All levels");
        std::set<std::string> seen;
        for (auto& [id,bag]:world.bags) if (seen.insert(bag.level).second) choose(bag.level,bag.caption);
        ImGui::EndCombo();
    }
    if (!exactItem_.empty()) {
        ImGui::SameLine();
        if (ImGui::SmallButton("All items")) { exactItem_.clear(); changed=true; }
        ImGui::SameLine();
        auto it=std::find_if(world.rows.begin(),world.rows.end(),[&](const auto& r){return r.section==exactItem_;});
        text(amber,it==world.rows.end()?exactItem_:it->name);
    }
    if (changed || state.ticket!=filteredTicket_) {
        filteredTicket_=state.ticket;
        changed=true;
        indexMatches_.clear();
        indexTotal_=0;
        for (int i=0;i<int(world.rows.size());++i) {
            const auto& r=world.rows[i];
            const auto& bag=world.bags.at(r.bag);
            if ((!exactItem_.empty() && exactItem_!=r.section) ||
                (!indexLevel_.empty() && indexLevel_!=bag.level)) continue;
            if (*indexQuery_ && !item_matches(indexQuery_,r.name+" "+bag.caption+" "+labelFor(r.bag),
                                              r.section+" "+bag.level+" "+number(r.bag))) continue;
            indexMatches_.push_back(i);
            indexTotal_+=r.count;
        }
        indexBag_=indexMatches_.empty()?0:world.rows[indexMatches_.front()].bag;
    }
    text(world.skipped?amber:green,"Bags: "+number(int(world.bags.size()))+"   /   Matches: "+number(int(indexMatches_.size()))+
         "   /   Units: "+number(indexTotal_)+"   /   "+number(int(now>=state.finished?(now-state.finished)/1000:0))+
         " s ago"+(world.skipped?"   /   "+number(world.skipped)+" unavailable":""));
    ImGui::Separator();
    auto columns=[&](ImVec2 p,float w,const std::string& item,const std::string& level,
                     const std::string& bag,const std::string& distance,const std::string& count,bool header) {
        cell(p,2.4f*s,w*.38f-s,header?amber:ink,item);
        cell(p,w*.38f,w*.56f-s,header?amber:muted,level);
        cell(p,w*.56f,w*.79f-s,header?amber:ink,bag);
        cell(p,w*.79f,w*.89f,header?amber:muted,distance,true);
        cell(p,w*.89f,w-.4f*s,header?amber:green,count,true);
    };
    columns(ImGui::GetCursorScreenPos(),ImGui::GetContentRegionAvail().x-.56f*s,
            "Item","Level","Rucksack","Distance","Units",true);
    ImGui::Dummy({0,s});
    ImGui::BeginChild("indexRows",{0,-2.3f*s});
    if (changed) ImGui::SetScrollY(0);
    if (indexMatches_.empty()) text(muted,"No stored items match.");
    ImGuiListClipper clip;
    clip.Begin(int(indexMatches_.size()));
    while (clip.Step()) for (int j=clip.DisplayStart;j<clip.DisplayEnd;++j) {
        const auto& r=world.rows[indexMatches_[j]];
        const auto& bag=world.bags.at(r.bag);
        const auto pos=ImGui::GetCursorScreenPos();
        const float w=ImGui::GetContentRegionAvail().x;
        const auto name=labelFor(r.bag);
        ImGui::PushID(j);
        if (j%2) ImGui::GetWindowDrawList()->AddRectFilled(pos,{pos.x+w,pos.y+1.65f*s},IM_COL32(90,100,92,32));
        if (ImGui::Selectable("##location",indexBag_==r.bag,ImGuiSelectableFlags_NoAutoClosePopups,{w,1.65f*s})) indexBag_=r.bag;
        right_click(r.section,r.name);
        const Item* item=nullptr;
        if (catalog && catalog->ids.count(r.section)) item=&catalog->rows[catalog->ids.at(r.section)].item;
        else if (data_ && data_->items.count(r.section)) item=&data_->items.at(r.section);
        if (item) thumbnail(icons,*item,pos,.2f*s,s,1.65f*s);
        if (ImGui::IsItemHovered())
            ImGui::SetTooltip("%s\n%s\n%s  /  %s  (#%d)",r.name.c_str(),r.section.c_str(),bag.caption.c_str(),name.c_str(),r.bag);
        columns({pos.x,pos.y+.28f*s},w,r.name,bag.caption,name,world.here==bag.level ?
                number(int(std::round(bag.position.distance(world.actor))))+" m":"-",number(r.count),false);
        ImGui::PopID();
    }
    ImGui::EndChild();
    menu();
    if (indexBag_) {
        const auto& b=world.bags.at(indexBag_);
        const auto& p=b.position;
        ImGui::Text("Bag #%d   /   %s   /   X %.1f   Y %.1f   Z %.1f",indexBag_,b.caption.c_str(),p.x*.01,p.y*.01,p.z*.01);
    }
    ImGui::EndPopup();
}

std::string Panel::update_goals(uint64_t now,bool gameplay) {
    if (!observing || !settings_ || now-checkedAt_<200) return {};
    checkedAt_=now;
    using namespace notes;
    bool local=false, global=false;
    const bool book=notebook_ && noteStatus_->result.load()==Result::Ready && notebook_->ensure_loaded(*noteStatus_);
    std::set<std::string> ids;
    if (book) std::tie(local,global)=notebook_->demand(names_,ids);
    if (listVisible_) for (auto& [id,goal]:names_.tracked) {
        if (names_.source(id)==Source::Global) global=true;
        else local=true;
    }
    if (listVisible_) for (auto& [id,goal]:names_.tracked) ids.insert(id);
    std::string localIds,globalIds;
    bool nearbyNeeded=false;
    for (const auto& id:ids) {
        const auto source=names_.source(id);
        nearbyNeeded|=source==Source::Nearby;
        (source==Source::Global?globalIds:localIds)+=id+"\n";
    }
    // The game uses a legacy code page. Fall back to an unfiltered
    // scan when section IDs cannot be compared directly as ASCII.
    for (auto* filter:{&localIds,&globalIds})
        if (filter->size()>8192 || std::any_of(filter->begin(),filter->end(),
            [](unsigned char c){ return c>=128; })) filter->clear();
    index::watch(now,local,global,nearbyNeeded,localIds,globalIds,listVisible_ || !gameplay);
    const auto nearby=index::sample(index::Scan::Local,now), all=index::sample(index::Scan::Global,now);
    const bool freshLocal=nearby.ticket!=localTicket_,freshGlobal=all.ticket!=globalTicket_;
    localTicket_=nearby.ticket;
    globalTicket_=all.ticket;
    goals_.clear();
    auto add=[&](const std::string& id) -> Progress& {
        auto& p=goals_[id];
        p.source=names_.source(id);
        if (names_.tracked.count(id)) p.goal=names_.tracked.at(id);
        return p;
    };
    for (auto& id:ids) add(id);
    auto aggregate=[&](const index::State& state,bool world) {
        if (!state.result) return;
        auto& data=*state.result;
        for (auto& [id,n]:data.carried) {
            if (!goals_.count(id)) continue;
            auto& p=add(id);
            if ((p.source==Source::Global)==world) p.carried=n;
        }
        for (auto& row:data.rows) {
            if (!goals_.count(row.section)) continue;
            auto& p=add(row.section);
            if (world ? p.source==Source::Global :
                p.source==Source::Nearby && data.actor.distance(data.bags.at(row.bag).position)<=radius_)
                p.stored+=row.count;
        }
    };
    aggregate(nearby,false);
    aggregate(all,true);
    if (book) notebook_->progress.clear();
    for (auto& [id,p]:goals_) {
        bool world=p.source==Source::Global;
        p.known=bool(world?all.result:nearby.result);
        if (book && (!gameplay || (world?freshGlobal:freshLocal))) notebook_->progress.emplace(id,p);
    }
    return book && gameplay && (freshLocal || freshGlobal)?notebook_->complete(*noteChanges_):std::string{};
}

void Panel::shopping(float s,ImFont* heading,const notes::Status& status,notes::Changes& changes,
                     uint64_t now,bool inItems) {
    constexpr auto popup="Shopping list###trackedItems";
    if (openList_) {
        ImGui::OpenPopup(popup);
        confirmClear_.clear();
        openList_=false;
    }
    listVisible_=false;
    if (!ImGui::IsPopupOpen(popup)) return;
    const auto display=ImGui::GetIO().DisplaySize;
    ImGui::SetNextWindowSize({std::min(display.x*.94f,70*s),std::min(display.y*.72f,
        std::max(12.f,7.f+1.65f*float(names_.tracked.size()))*s)});
    ImGui::SetNextWindowPos({display.x*.5f,display.y*.52f},ImGuiCond_Always,{.5f,.5f});
    if (!ImGui::BeginPopupModal(popup,nullptr,plain)) return;
    const auto size=ImGui::GetWindowSize();
    icons.background(size.x,size.y);
    icons.pane(0,size.x,size.y,s);
    const bool ready=loaded_ && status.result.load()==notes::Result::Ready;
    listVisible_=true;
    if (observing) browser::request(true);
    if (inItems && observing) request(now);
    auto snap=observing ? read(now) : nullptr;
    auto catalog=browser::catalog();
    auto counts=snap ? holdings(*snap,radius_) : std::map<std::string,Holdings>{};
    title(heading,s,"Shopping list");
    ImGui::SameLine(14*s);
    ImGui::SetNextItemWidth(16*s);
    ImGui::InputTextWithHint("##trackedSearch","Filter name or ID",listQuery_,sizeof listQuery_);
    ImGui::SameLine();
    ImGui::Checkbox("Still needed",&outstanding_);
    bool known=true;
    int done=0;
    for (auto& [id,goal]:names_.tracked) {
        auto& p=goals_[id];
        if (!p.known || p.source!=names_.source(id)) { known=false; continue; }
        if (p.carried+p.stored>=goal) ++done;
        // Only local stock can be reserved by the craft solver.
        auto& stock=counts[id];
        stock.owned=p.carried+p.stored;
        if (p.source==notes::Source::Inventory) stock.stored=0;
    }
    if (inItems && snap && catalog) {
        auto plan=trackedCrafts(*catalog,names_.tracked,counts);
        ImGui::SameLine(45*s);
        ImGui::BeginDisabled(!known || plan.targets.empty());
        if (ImGui::Button("Plan tracked crafts",{13*s,0})) {
            auto& b=browser_;
            b.planner.cancel();
            b.chainRoot=plan.targets.begin()->first;
            b.planner.options=std::move(plan);
            openTrackedPlan_=true;
            ImGui::CloseCurrentPopup();
            listVisible_=false;
        }
        ImGui::EndDisabled();
        if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
            ImGui::SetTooltip("Replace the current plan with all missing recipe outputs (up to 9999 each).\nReserves tracked stock. Starts with unlocked recipes, pack and nearby bags.");
    }
    ImGui::SameLine(ImGui::GetWindowWidth()-8*s);
    if (ImGui::Button("Close",{7*s,0}) || ImGui::IsKeyPressed(ImGuiKey_F24,false)) {
        ImGui::CloseCurrentPopup();
        listVisible_=false;
        if (inItems) request(0);
    }
    text(muted,"Nearby: "+number(radius_)+" m   /   Global: all indexed stashes   /   Both include inventory");
    if (!ready || full_) text(amber,"Settings unavailable or not saved. Check stashes.json.");
    else if (!known) text(amber,"Waiting for fresh inventory or stash counts...");
    else {
        text(green,number(done)+" / "+number(int(names_.tracked.size()))+" goals met"+
             (ticket_ && status.saved.load()!=ticket_?"     Saving...":""));
    }
    auto next=names_;
    std::set<std::string> completed;
    const bool linksReady=!notebook_ || (noteStatus_ && notebook_->ensure_loaded(*noteStatus_));
    if (ready && !full_ && linksReady && done) {
        for (const auto& [id,goal]:names_.tracked) {
            const auto& p=goals_.at(id);
            if (p.known && p.source==names_.source(id) && p.carried+p.stored>=goal &&
                (!notebook_ || !notebook_->pending_link(id))) completed.insert(id);
        }
    }
    if (confirmClear_!=completed) confirmClear_.clear();
    ImGui::SameLine(ImGui::GetWindowWidth()-22*s);
    if (confirmClear_.empty()) {
        ImGui::BeginDisabled(completed.empty());
        if (ImGui::SmallButton("Clear completed")) confirmClear_=completed;
        ImGui::EndDisabled();
        if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
            ImGui::SetTooltip("Applies to the whole list. Keeps Notes and goals with pending linked tasks.");
    } else {
        if (ImGui::SmallButton(("Clear "+number(int(completed.size()))+" goals?").c_str())) {
            for (const auto& id:completed) { next.tracked.erase(id); next.sources.erase(id); }
            confirmClear_.clear();
        }
        ImGui::SameLine();
        if (ImGui::SmallButton("Cancel")) confirmClear_.clear();
    }
    auto header=ImGui::GetCursorScreenPos();
    cell(header,0,21*s,amber,"Item");
    for (auto [x,label]:{std::pair{21,"Scope"},{32,"Carry"},{38,"Stored"},{45,"Goal"},{55,"Need"}})
        cell(header,x*s,(x+6)*s,amber,label);
    ImGui::Dummy({0,1.3f*s});
    ImGui::Separator();
    ImGui::BeginChild("trackedRows");
    ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing,{.25f*s,.15f*s});
    ImGui::PushStyleVar(ImGuiStyleVar_FramePadding,{.25f*s,.15f*s});
    int shown=0;
    for (auto& [id,goal]:names_.tracked) {
        const auto have=goals_[id];
        const bool valid=have.known && have.source==names_.source(id);
        const auto need=std::max<int64_t>(0,goal-have.carried-have.stored);
        const Item* item=nullptr;
        if (catalog && catalog->ids.count(id)) item=&catalog->rows[catalog->ids.at(id)].item;
        else if (snap && snap->items.count(id)) item=&snap->items.at(id);
        auto& name=item?item->name:id;
        if ((valid && outstanding_ && !need) || !item_matches(listQuery_,name,id)) continue;
        ImGui::PushID(id.c_str());
        auto pos=ImGui::GetCursorScreenPos();
        if (shown%2==0) ImGui::GetWindowDrawList()->AddRectFilled(pos,{pos.x+ImGui::GetContentRegionAvail().x,pos.y+1.45f*s},hover);
        if (item) thumbnail(icons,*item,pos,.15f*s,s,1.45f*s);
        pos.y+=.16f*s;
        cell(pos,2.2f*s,20.7f*s,ink,name);
        auto value=[&](int64_t n){return valid?std::to_string(n):std::string("-");};
        cell(pos,32*s,37.8f*s,ink,value(have.carried));
        cell(pos,38*s,44.7f*s,muted,names_.source(id)==notes::Source::Inventory?"-":value(have.stored));
        cell(pos,55*s,60.5f*s,!valid?muted:need?amber:green,valid && !need?"Done":value(need));
        ImGui::Dummy({20.7f*s,1.45f*s});
        right_click(id,name);
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s\n%s",name.c_str(),id.c_str());
        ImGui::SameLine(21*s);
        ImGui::BeginDisabled(!ready);
        ImGui::SetNextItemWidth(10.3f*s);
        int source=int(names_.source(id));
        if (ImGui::Combo("##source",&source,"Nearby\0Inventory\0Global\0")) {
            if (source) next.sources[id]=source;
            else next.sources.erase(id);
        }
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("Inventory includes equipped items and belt.\nNearby and Global add stashes. Linked tasks follow this goal.");
        ImGui::SameLine(45*s);
        ImGui::SetNextItemWidth(9*s);
        int n=goal;
        if (ImGui::InputInt("##goal",&n,1,10)) next.tracked[id]=std::clamp(n,1,1000000);
        ImGui::SameLine(61*s);
        if (ImGui::Button("Remove")) { next.tracked.erase(id); next.sources.erase(id); }
        ImGui::EndDisabled();
        ImGui::PopID();
        ++shown;
    }
    ImGui::PopStyleVar(2);
    if (!shown) text(muted,names_.tracked.empty()?"No tracked items yet.":"No items match this filter.");
    if (next.tracked!=names_.tracked || next.sources!=names_.sources) save_settings(std::move(next),changes);
    ImGui::EndChild();
    menu();
    ImGui::EndPopup();
}

void Panel::quick(float s, const notes::Status& status, notes::Changes& changes) {
    const bool ready = loaded_ && status.result.load()==notes::Result::Ready;
    ImGui::BeginDisabled(!ready || dirty_ || drag_.limit);
    if (ImGui::SmallButton("Quick Stash   /   Restock")) {
        clear_marks();
        selected_ = {};
        review_ = data_;
        quickSearch_[0] = 0;
        overrides_.clear();
        extras_ = skip_ = false;
        changesOnly_ = !names_.targets.empty();
        skipped_.clear();
        action_ = 0;
        ImGui::OpenPopup("Quick Stash###planner");
    }
    ImGui::EndDisabled();
    auto display = ImGui::GetIO().DisplaySize;
    ImGui::SetNextWindowSize({std::min(display.x*.9f,72*s),display.y*.73f});
    ImGui::SetNextWindowPos({display.x*.5f,display.y*.53f},ImGuiCond_Always,{.5f,.5f});
    if (!ImGui::BeginPopupModal("Quick Stash###planner",nullptr,plain)) return;
    if (!review_ || !ready || review_!=data_) {
        review_.reset();
        ImGui::CloseCurrentPopup();
        ImGui::EndPopup();
        return;
    }
    text(amber,"QUICK STASH");
    ImGui::SameLine();
    text(muted,bag_ ? label(bag_) : "All nearby rucksacks   /   "+number(radius_)+" m");
    ImGui::SameLine(ImGui::GetWindowWidth()-6*s);
    bool close = ImGui::Button("Close");
    ImGui::PushStyleColor(ImGuiCol_FrameBg,rule);
    ImGui::RadioButton("Balance",&action_,0);
    ImGui::SameLine();
    ImGui::RadioButton("Deposit excess",&action_,1);
    ImGui::SameLine();
    ImGui::RadioButton("Restock",&action_,2);
    ImGui::SameLine();
    ImGui::Checkbox("Changes only",&changesOnly_);
    ImGui::SameLine();
    ImGui::Checkbox("Use tags",&useTags_);
    ImGui::SameLine();
    ImGui::BeginDisabled(action_==2);
    ImGui::Checkbox("Store unlisted",&extras_);
    ImGui::EndDisabled();
    ImGui::SameLine();
    ImGui::Checkbox("Skip unrouted",&skip_);
    text(extras_ && action_!=2 ? amber : muted,extras_ && action_!=2 ?
        "All unchecked pack items will be offered for deposit. Skip rows to leave them in your pack." :
        "Check items to save Keep amounts. Skip affects this transfer only. Inventory filters do not apply.");
    auto next = names_;
    bool edit = false;
    if (ImGui::Button("Remember current pack")) {
        // A consumed supply can still have a target. Only update items in the pack.
        for (auto& [key,count] : view_.carriedTotals) next.targets[key] = count;
        changesOnly_ = false;
        edit = true;
    }
    ImGui::SameLine();
    if (ImGui::Button("Clear targets")) ImGui::OpenPopup("Reset targets");
    if (ImGui::BeginPopup("Reset targets")) {
        if (ImGui::Button("Forget all quantities")) {
            next.targets.clear();
            changesOnly_ = extras_ = false;
            edit = true;
            ImGui::CloseCurrentPopup();
        }
        ImGui::EndPopup();
    }
    ImGui::SameLine();
    if (ImGui::Button("Rucksack tags")) ImGui::OpenPopup("tags");
    if (ImGui::BeginPopup("tags")) {
        text(muted,"Fallback destinations for new items");
        for (int id : view_.bags) {
            ImGui::PushID(id);
            if (ImGui::TreeNode("##tag","%s",label(id).c_str())) {
                auto key = data_->identity(id);
                int mask = next.tags.count(key) ? next.tags.at(key) : 0;
                for (int i=1;i<=9;++i) {
                    bool on = (mask & (1<<(i-1)))!=0;
                    if (ImGui::Checkbox(categories[i],&on)) {
                        mask ^= 1<<(i-1);
                        if (mask) next.tags[key] = mask;
                        else next.tags.erase(key);
                        edit = true;
                    }
                }
                ImGui::TreePop();
            }
            ImGui::PopID();
        }
        ImGui::EndPopup();
    }
    ImGui::SameLine();
    if (ImGui::Button("Reset plan")) {
        overrides_.clear();
        skipped_.clear();
        skip_ = extras_ = false;
        quickSearch_[0] = 0;
    }
    ImGui::SameLine();
    ImGui::SetNextItemWidth(-1);
    ImGui::InputTextWithHint("##find","Find item",quickSearch_,sizeof quickSearch_);
    Filter left, right;
    left.descending = left_.filter.descending;
    right.descending = right_.filter.descending;
    const auto all = filter(*data_,radius_,bag_,left,right);
    std::vector<std::string> keys;
    for (auto& g : all.carried) keys.push_back(g.section);
    for (auto& g : all.stored) if (!all.carriedTotals.count(g.section)) keys.push_back(g.section);
    for (auto& [key,n] : names_.targets)
        if (!all.carriedTotals.count(key) && !all.storedTotals.count(key)) keys.push_back(key);
    auto get = [](const auto& map,const auto& section) {
        auto it = map.find(section);
        return it==map.end() ? 0 : it->second;
    };
    Order order;
    int takeTotal = 0, storeTotal = 0, missing = 0, unresolved = 0, omitted = 0, shown = 0;
    const float w = ImGui::GetContentRegionAvail().x-s;
    auto heading = ImGui::GetCursorScreenPos();
    cell(heading,0,w*.35f,green,"REMEMBER  /  ITEM");
    cell(heading,w*.35f,w*.43f,green,"PACK");
    cell(heading,w*.43f,w*.53f,green,"KEEP");
    cell(heading,w*.54f,w*.68f,green,"MOVE / END");
    cell(heading,w*.68f,w*.92f,green,"ROUTE");
    cell(heading,w*.92f,w,green,"ONCE");
    ImGui::Dummy({w,s});
    ImGui::BeginChild("balance",{0,-3.6f*s},0,ImGuiWindowFlags_AlwaysVerticalScrollbar);
    std::string search = quickSearch_;
    auto lower = [](std::string value) {
        for (auto& ch : value) if (ch>='A' && ch<='Z') ch += 'a'-'A';
        return value;
    };
    search = lower(search);
    auto active = [&](int have,int goal) {
        return goal!=have && action_!=(goal>have ? 1 : 2);
    };
    for (const auto& key : keys) {
        int have = get(all.carriedTotals,key);
        bool configured = next.targets.count(key)!=0;
        auto item = data_->items.find(key);
        const auto& name = item==data_->items.end() ? key : item->second.name;
        int goal = configured ? next.targets.at(key) : extras_ ? 0 : have;
        ImGui::PushID(key.c_str());
        // Intermediate digits may equal the pack count while typing a larger target.
        const bool editing = configured && ImGui::GetActiveID()==ImGui::GetID("##target");
        bool visible = (!changesOnly_ || active(have,goal) || editing) &&
            (search.empty() || lower(name).find(search)!=std::string::npos || lower(key).find(search)!=std::string::npos);
        auto pos = ImGui::GetCursorScreenPos();
        if (visible) {
            ++shown;
            bool changed = ImGui::Checkbox("##track",&configured);
            ImGui::SameLine(0,0);
            const float width = pos.x+w*.34f-ImGui::GetCursorScreenPos().x;
            if (width>0 && ImGui::InvisibleButton("##itemName",{width,ImGui::GetFrameHeight()})) {
                configured = !configured;
                changed = true;
            }
            if (width>0) right_click(key,name);
            if (changed) {
                if (configured) next.targets[key] = goal = have;
                else { next.targets.erase(key); goal = extras_ ? 0 : have; }
                edit = true;
            }
            float start = 1.7f*s;
            if (item!=data_->items.end())
                start = thumbnail(icons,item->second,pos,start,s,ImGui::GetFrameHeight());
            pos.y += ImGui::GetStyle().FramePadding.y;
            cell(pos,start,w*.34f,configured ? ink : muted,name);
            cell(pos,w*.35f,w*.43f,ink,number(have));
        }
        if (configured && visible) {
            ImGui::SameLine(w*.43f);
            ImGui::SetNextItemWidth(w*.09f);
            if (ImGui::InputInt("##target",&goal,0,0)) {
                next.targets[key] = goal = std::clamp(goal,0,1000000);
                edit = true;
            }
        }
        bool take = goal>have;
        if (active(have,goal)) {
            bool skipped = skipped_.count(key)!=0;
            if (visible) {
                ImGui::SameLine(w*.92f);
                if (ImGui::SmallButton(skipped ? "Add" : "Skip")) {
                    if (skipped) skipped_.erase(key);
                    else skipped_.insert(key);
                    skipped = !skipped;
                }
            }
            if (skipped) {
                if (visible) cell(pos,w*.54f,w*.92f,muted,"Skipped this time");
                ++omitted;
                ImGui::PopID();
                continue;
            }
            const auto group = find(take ? all.stored : all.carried,key);
            int dest = bag_;
            if (!take) {
                if (!dest) dest = get(all.destinations,key);
                const bool byTag = !dest;
                if (!dest && useTags_ && item!=data_->items.end()) {
                    for (int id : view_.bags)
                        if ((get(next.tags,data_->identity(id)) & (1<<(item->second.category-1))) &&
                            (!dest || data_->distance(id)<data_->distance(dest) ||
                             (data_->distance(id)==data_->distance(dest) && id<dest))) dest = id;
                }
                const int automatic = dest;
                if (overrides_.count(key)) dest = overrides_.at(key);
                if (visible) {
                    ImGui::SameLine(w*.68f);
                    ImGui::SetNextItemWidth(w*.23f);
                }
                const std::string prefix = overrides_.count(key) ? "Set: " : byTag ? "Tag: " : "";
                if (visible && ImGui::BeginCombo("##route",dest ? (prefix+label(dest)).c_str() : "Choose bag")) {
                    if (ImGui::Selectable("Automatic")) { overrides_.erase(key); dest = automatic; }
                    for (int id : view_.bags) {
                        ImGui::PushID(id);
                        if (ImGui::Selectable("##dest",id==dest,0,{w*.28f,s})) overrides_[key] = dest = id;
                        cell(ImGui::GetItemRectMin(),0,w*.28f,ink,label(id));
                        ImGui::PopID();
                    }
                    ImGui::EndCombo();
                }
                if (!dest) ++unresolved;
            }
            const int wanted = std::abs(goal-have);
            int n = wanted;
            // Match the actor's descending whole-box traversal, per condition.
            if (!take && group && item->second.unit>1) {
                n = 0;
                for (auto lot : group->lots) {
                    const int before = n;
                    std::vector<int> sizes;
                    for (auto& row : data_->rows)
                        if (!row.bag && row.section==key && row.condition==lot.condition) sizes.push_back(row.count);
                    std::sort(sizes.rbegin(),sizes.rend());
                    for (int count : sizes) {
                        if (count>wanted-n) break;
                        n += count;
                    }
                    if (n-before<lot.count) break;
                }
            }
            auto plan = route(*data_,all,key,take,n,dest);
            auto part = group ? moves(*group,plan,take,-1) : Order{};
            if (take && visible) {
                std::string source;
                for (auto [id,count] : plan.steps) source += code(view_,id)+" x"+number(count)+"  ";
                cell(pos,w*.68f,w*.92f,muted,source.empty() ? "Unavailable" : source);
            }
            if (plan.total<wanted && (take || dest)) ++missing;
            const int end = have+(take ? plan.total : -plan.total);
            if (visible) cell(pos,w*.54f,w*.68f,plan.total<wanted ? amber : green,
                 std::string(take ? "+" : "-")+number(plan.total)+" / "+number(end)+(plan.total<wanted ? "*" : ""));
            (take ? takeTotal : storeTotal) += plan.total;
            order.insert(order.end(),part.begin(),part.end());
        }
        ImGui::PopID();
    }
    if (!shown) text(muted,search.empty() ? "No changes. Turn off Changes only to edit targets." : "No matching items.");
    ImGui::EndChild();
    ImGui::PopStyleColor();
    if (edit) save_settings(std::move(next),changes);
    menu();
    text(missing || unresolved || full_ ? amber : green,full_ ? "Settings full. Changes not saved." :
        number(storeTotal)+" to store   /   "+number(takeTotal)+" to take   /   "+number(unresolved)+
        " unrouted   /   "+number(omitted)+" skipped   /   "+number(missing)+" short (* stock or whole boxes)");
    ImGui::BeginDisabled(full_ || dirty_ || order.empty() || (unresolved && !skip_) || !search.empty());
    if (ImGui::Button("Apply transfers") && submit(review_,order,radius_,GetTickCount64())) close = true;
    ImGui::EndDisabled();
    ImGui::SameLine();
    if (!search.empty()) {
        if (ImGui::Button("Clear search")) quickSearch_[0] = 0;
        ImGui::SameLine();
        text(muted,"Show the full plan before applying.");
    } else if (unresolved && !skip_) text(amber,"Choose a bag for each unrouted item or enable Skip unrouted.");
    else text(muted,stash::status());
    if (close) { review_.reset(); ImGui::CloseCurrentPopup(); }
    ImGui::EndPopup();
}

void Panel::center(float s, ImFont* heading, const notes::Status& status, notes::Changes& changes) {
    const float w = ImGui::GetContentRegionAvail().x;
    title(heading,s,data_->level=="l05_bar" ? "Bar" : data_->level);
    ImGui::SameLine(ImGui::GetCursorPosX()+w*.52f);
    ImGui::SetNextItemWidth(-1);
    if (ImGui::SliderInt("##radius",&radius_,5,150,"Radius  %d m",ImGuiSliderFlags_AlwaysClamp)) select_bag(0);
    if (ImGui::Selectable(("All rucksacks    /    "+number(int(view_.bags.size()))).c_str(),!bag_,0,{w*.52f,0})) select_bag(0);
    ImGui::SameLine();
    ImGui::BeginDisabled(bool(review_) || drag_.limit || !observing);
    if (ImGui::SmallButton("Global stashes")) show_index();
    ImGui::EndDisabled();
    const float height = std::floor(ImGui::GetContentRegionAvail().y*.40f);
    ImGui::BeginChild("bags",{w*.52f,height});
    int dropped = 0;
    for (int id : view_.bags) {
        ImGui::PushID(id);
        auto p = ImGui::GetCursorScreenPos();
        float width = ImGui::GetContentRegionAvail().x;
        if (ImGui::Selectable("##bag",id==bag_,0,{width,s*1.15f})) select_bag(id);
        if (ImGui::IsItemActive() && ImGui::IsMouseDragging(0) && !drag_.limit && loaded_ &&
            status.result.load()==notes::Result::Ready) reorder_ = id;
        if (reorder_ && ImGui::IsMouseHoveringRect(p,{p.x+width,p.y+s*1.15f})) {
            ImGui::GetWindowDrawList()->AddLine(p,{p.x+width,p.y},amber,2);
            if (ImGui::IsMouseReleased(0)) dropped = id;
        }
        cell(p,0,width-3.1f*s,bag_==id ? amber : ink,label(id));
        cell(p,width-3.1f*s,width,muted,number(int(std::round(data_->distance(id))))+" m",true);
        drop_target(id,p.x,p.y,width,s*1.15f);
        ImGui::PopID();
    }
    ImGui::EndChild();
    if (reorder_) {
        if (ImGui::IsMouseDown(0)) ImGui::SetTooltip("Move %s",label(reorder_).c_str());
        else {
            if (dropped && dropped!=reorder_ && status.result.load()==notes::Result::Ready) {
                auto list = view_.bags;
                auto index = std::find(list.begin(),list.end(),dropped)-list.begin();
                list.erase(std::find(list.begin(),list.end(),reorder_));
                list.insert(list.begin()+index,reorder_);
                auto next = names_;
                // Retain the slots of absent rucksacks, even on a different level.
                std::vector<int> slots;
                for (int id : view_.bags)
                    slots.push_back(next.order.try_emplace(data_->identity(id),int(next.order.size())).first->second);
                for (size_t i=0;i<list.size();++i)
                    next.order[data_->identity(list[i])] = slots[i];
                save_settings(std::move(next),changes);
            }
            reorder_ = 0;
        }
    }
    ImGui::SameLine();
    const auto p = ImGui::GetCursorScreenPos();
    const float width = ImGui::GetContentRegionAvail().x;
    ImGui::InvisibleButton("map",{width,height});
    auto* d = ImGui::GetWindowDrawList();
    d->AddRectFilled(p,{p.x+width,p.y+height},rail);
    for (int i=1;i<6;++i) {
        const float x = p.x+width*i/6, y = p.y+height*i/6;
        d->AddLine({x,p.y},{x,p.y+height},paper);
        d->AddLine({p.x,y},{p.x+width,y},paper);
    }
    const auto origin = data_->positions.at(0);
    int l = origin.x, r = l, t = origin.z, b = t;
    for (int id : view_.bags) {
        auto pos = data_->positions.at(id);
        l = std::min(l,pos.x); r = std::max(r,pos.x);
        t = std::max(t,pos.z); b = std::min(b,pos.z);
    }
    float scale = std::min((width-2*s)/std::max(100,r-l),(height-2*s)/std::max(100,t-b));
    auto project = [&](Point pt) {
        return ImVec2{p.x+width*.5f+(pt.x-(l+r)*.5f)*scale,p.y+height*.5f+((t+b)*.5f-pt.z)*scale};
    };
    auto actor = project(origin);
    float best = s;
    int hit = 0;
    for (int id : view_.bags) {
        auto pt = project(data_->positions.at(id));
        const auto tag = code(view_,id);
        d->AddRectFilled({pt.x-.8f*s,pt.y-.55f*s},{pt.x+.8f*s,pt.y+.55f*s},id==bag_ ? amber : hover);
        d->AddText({pt.x-ImGui::CalcTextSize(tag.c_str()).x*.5f,pt.y-.5f*s},id==bag_ ? rail : green,tag.c_str());
        const auto mouse = ImGui::GetIO().MousePos;
        const float delta = std::hypot(mouse.x-pt.x,mouse.y-pt.y);
        if (delta<best) { best = delta; hit = id; }
    }
    d->AddCircleFilled(actor,.24f*s,amber);
    if (hit && drag_.moving) {
        const auto pt = project(data_->positions.at(hit));
        drop_target(hit,pt.x-.8f*s,pt.y-.55f*s,1.6f*s,1.1f*s);
    } else if (hit && ImGui::IsItemHovered()) {
        ImGui::SetTooltip("%s",label(hit).c_str());
        if (ImGui::IsItemClicked()) select_bag(hit);
    }
    const auto result = status.result.load();
    ImGui::BeginDisabled(!bag_ || !loaded_ || result!=notes::Result::Ready);
    ImGui::SetNextItemWidth(w*.70f);
    ImGui::PushID(bag_);
    bool save = ImGui::InputTextWithHint("##name",bag_ ? "Rucksack name" : "Select a bag to name it",
                                         name_,sizeof name_,ImGuiInputTextFlags_EnterReturnsTrue);
    ImGui::PopID();
    ImGui::SameLine();
    if ((ImGui::Button("Rename",{-1,0}) || save) && bag_ && loaded_) {
        auto next = names_;
        auto key = data_->identity(bag_);
        if (*name_) next.labels[key] = name_;
        else next.labels.erase(key);
        save_settings(std::move(next),changes);
    }
    ImGui::EndDisabled();
    quick(s,status,changes);
    ImGui::BeginDisabled(bool(review_) || drag_.limit);
    if (ImGui::SmallButton("Shopping list")) openList_=true;
    if (!selected_.section.empty() && loaded_ && status.result.load()==notes::Result::Ready) {
        ImGui::SameLine();
        if (ImGui::SmallButton("Track selected")) track({{selected_.section,1}},changes);
    }
    ImGui::EndDisabled();
    ImGui::SameLine();
    if (full_ || result==notes::Result::Invalid) text(amber,"Check stashes.json");
    else if (result==notes::Result::Conflict) text(amber,"Unsaved: stashes.json changed externally");
    else if (result==notes::Result::Failed) text(amber,"Save failed. Retrying...");
    else if (ticket_ && status.saved.load()!=ticket_) text(muted,"Saving settings...");
    else text(muted,"Drag bags to reorder");
    ImGui::Separator();
    ImGui::BeginChild("preview",{0,-10.0f*s});
    preview(s);
    ImGui::EndChild();
    draw_history(s,heading);
    const auto resultText = stash::status();
    text(amber,resultText.empty() ? "Double-click or drop to transfer" : resultText);
}

void Panel::reset_artifacts() {
    search_.cancel();
    plan_.reset(*data_,radius_,pool_,names_.excludedArtifacts);
    plan_.acquisition=acquisition_;
    for (auto& a:plan_.available)
        if (a.bag==-2 && avoid_.count(a.section)) a.usable=false;
    for (int i:locks_)
        if (i<int(plan_.available.size()) && plan_.available[i].bag==-1 && plan_.available[i].usable)
            plan_.locked.insert(i);
    locks_=plan_.locked;
}

void Panel::artifacts(int column,float s,ImFont* heading,uint64_t now,const notes::Status& status,notes::Changes& changes) {
    auto& p=plan_;
    auto& belt=data_->belt;
    if (!belt.capacity) {
        if (!column) text(amber,"Belt data unavailable");
        return;
    }
    constexpr const char* names[]={"Burn","Electric shock","Impact","Wound","Radiation resist","Telepathy",
        "Chem. burn","Explosion","Bullet-proof"};
    using Phase=ArtifactSearch::State;
    const auto& excluded=names_.excludedArtifacts;
    auto reset=[&]{reset_artifacts();};
    const bool ready=loaded_ && status.result.load()==notes::Result::Ready;
    auto include=[&](const std::vector<int>& rows,bool use) {
        auto next=names_;
        for (int i:rows) {
            const auto& key=p.available[i].section;
            if (use) next.excludedArtifacts.erase(key);
            else next.excludedArtifacts.insert(key);
        }
        if (next.excludedArtifacts!=excluded) save_settings(std::move(next),changes);
    };
    auto modifier=[](int k,int64_t v) {
        char buf[64];
        std::snprintf(buf,sizeof buf,v%100 ? "%+.2f%s" : "%+.0f%s",v/100.,scales[k].unit);
        return std::string(buf);
    };
    auto percent=[](int v) {
        char buf[32];
        std::snprintf(buf,sizeof buf,"%+.2f%%",v/10000.);
        return std::string(buf);
    };
    auto row=[&](int i,bool choose=false) {
        const auto& a=p.available[i];
        const auto& item=data_->items.at(a.section);
        auto pos=ImGui::GetCursorScreenPos();
        const float width=ImGui::GetContentRegionAvail().x;
        ImGui::PushID(i);
        float start=0;
        if (choose) {
            bool use=!excluded.count(a.section);
            ImGui::BeginDisabled(!ready);
            if (ImGui::Checkbox("##include",&use)) include({i},use);
            ImGui::EndDisabled();
            ImGui::SameLine();
            start=ImGui::GetCursorScreenPos().x-pos.x;
        }
        if (ImGui::Selectable("##inspect",inspected_==i,0,{width-start,1.35f*s})) inspected_=i;
        right_click(a.section,item.name);
        const auto left=thumbnail(icons,item,pos,start,s,1.35f*s);
        cell(pos,left,width-4*s,a.usable ? ink : muted,item.name);
        cell(pos,width-4*s,width,a.bag==-2 ? amber : green,
            a.bag==-2 ? (avoid_.count(a.section)?"Skip":belt.recipes.count(a.section) ? "Craft" : "Find") :
            locks_.count(i) ? "Lock" :
            a.bag<0 ? "Belt" : a.bag==0 ? "Pack" : "#"+code(view_,a.bag),true);
        if (ImGui::IsItemHovered()) {
            ImGui::BeginTooltip();
            text(amber,item.name);
            if (a.bag>0) text(ink,label(a.bag)+"   x"+number(a.count)+" (estimated)");
            if (!a.usable) text(muted,"Excluded from planning");
            for (int k=0;k<9;k++) if (a.values[k]) text(a.values[k]>0 ? green : amber,
                std::string(names[k])+"  "+percent(a.values[k]));
            for (int k=0;k<9;k++) if (a.mods[k]) text((a.mods[k]>0)!=(k==exposure) ? green : amber,
                std::string(scales[k].name)+"  "+modifier(k,a.mods[k]));
            if (auto it=belt.recipes.find(a.section);it!=belt.recipes.end()) {
                ImGui::PushTextWrapPos(22*s);
                for (auto& tip:it->second) text(ink,tip);
                ImGui::PopTextWrapPos();
            }
            ImGui::EndTooltip();
        }
        ImGui::PopID();
    };
    if (column==0) {
        title(heading,s,"Artifacts");
        text(muted,"Belt "+number(belt.occupied)+"/"+number(belt.capacity)+"   /   Nearby "+number(radius_)+" m");
        for (auto mode:{Pool::Owned,Pool::Unlocked,Pool::All}) {
            if (mode!=Pool::Owned) ImGui::SameLine();
            if (ImGui::RadioButton(mode==Pool::Owned?"Owned":mode==Pool::Unlocked?"Unlocked":"All",pool_==mode)) {
                pool_=mode;
                if (pool_==Pool::Owned) { acquisition_=Acquisition::Standard; avoid_.clear(); }
                reset(); inspected_=-1;
            }
        }
        ImGui::SetNextItemWidth(-1);
        ImGui::InputTextWithHint("##artfind","Find artifact",artSearch_,sizeof artSearch_);
        ImGui::BeginDisabled(!ready);
        const bool enable=ImGui::SmallButton("Enable all");
        ImGui::SameLine();
        const bool disable=ImGui::SmallButton("Disable all");
        ImGui::EndDisabled();
        if (enable || disable) {
            std::vector<int> rows;
            for (int i=0;i<int(p.available.size());++i) rows.push_back(i);
            include(rows,enable);
        }
        if (!ready || full_) {
            ImGui::SameLine();
            text(amber,"Check stashes.json");
        }
        auto lower=[](std::string str) {
            for (auto& c:str) if (c>='A' && c<='Z') c+='a'-'A';
            return str;
        };
        const auto query=lower(artSearch_);
        ImGui::BeginChild("available");
        // Keep solver indices intact, including distinct rolls and physical copies.
        std::map<std::string,std::vector<int>> groups;
        std::vector<const std::vector<int>*> order;
        for (int i=0;i<int(p.available.size());++i) {
            const auto& a=p.available[i];
            const auto& name=data_->items.at(a.section).name;
            if (!query.empty() && lower(name).find(query)==std::string::npos &&
                a.section.find(query)==std::string::npos) continue;
            auto& indices=groups[name];
            if (indices.empty()) order.push_back(&indices);
            indices.push_back(i);
        }
        auto source=[&](int i){return std::min(1,p.available[i].bag);};
        int last=-4;
        for (const auto* group:order) {
            const auto& indices=*group;
            const int first=indices.front();
            const bool mixed=std::any_of(indices.begin(),indices.end(),[&](int i){return source(i)!=source(first);});
            const int location=mixed ? -3 : source(first);
            if (location!=last) {
                last=location;
                text(amber,last==-3 ? "Multiple sources" : last==-2 ? "Hypothetical   /   unlimited" :
                    last<0 ? "On belt" : last==0 ? "In pack" : "Stored   /   estimated");
            }
            if (indices.size()==1) { row(first,true); continue; }
            const auto& item=data_->items.at(p.available[first].section);
            const auto& name=item.name;
            ImGui::PushID(first);
            const int checked=int(std::count_if(indices.begin(),indices.end(),[&](int i){
                return !excluded.count(p.available[i].section);
            }));
            bool all=checked==int(indices.size());
            const auto pos=ImGui::GetCursorScreenPos();
            const float width=ImGui::GetContentRegionAvail().x;
            ImGui::BeginDisabled(!ready);
            ImGui::PushItemFlag(ImGuiItemFlags_MixedValue,checked && !all);
            if (ImGui::Checkbox("##group",&all)) include(indices,all);
            ImGui::PopItemFlag();
            ImGui::EndDisabled();
            ImGui::SameLine();
            const float start=ImGui::GetCursorScreenPos().x-pos.x;
            bool open=expandedArtifacts_.count(name)!=0;
            if (ImGui::Selectable("##expand",false,0,{width-start,1.35f*s})) {
                if (open) expandedArtifacts_.erase(name); else expandedArtifacts_.insert(name);
                open=!open;
            }
            cell(pos,start,start+s,amber,open?"-":"+");
            const auto left=thumbnail(icons,item,pos,start+s,s,1.35f*s);
            cell(pos,left,width-4*s,checked ? ink : muted,name);
            cell(pos,width-4*s,width,muted,number(checked)+"/"+number(int(indices.size())),true);
            if (ImGui::IsItemHovered()) ImGui::SetTooltip("Included entries / total. Click to view individual stats and sources.");
            ImGui::PopID();
            if (open) {
                ImGui::Indent(1.5f*s);
                for (int i:indices) row(i,true);
                ImGui::Unindent(1.5f*s);
            }
        }
        ImGui::EndChild();
        if (dirty_) reset();
    } else if (column==1) {
        if (ImGui::RadioButton("Resistances",!combined_ && !modifiers_)) combined_=modifiers_=false;
        ImGui::SameLine();
        if (ImGui::RadioButton("Modifiers",!combined_ && modifiers_)) { combined_=false; modifiers_=true; }
        ImGui::SameLine();
        ImGui::Checkbox("Both",&combined_);
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("Show all stats instead of the guide.");
        auto preview=[&] {
            if (!instant_ || std::none_of(touched_.begin(),touched_.end(),[](bool v){return v;})) {
                reset();
                return;
            }
            search_.cancel();
            showItem_=false;
            p.begin(targets_,wanted_,touched_,true);
        };
        ImGui::SameLine();
        if (ImGui::Checkbox("Instant updates",&instant_)) {
            if (instant_ && !p.started) preview();
            else if (!instant_ && p.preview) reset();
        }
        if (ImGui::IsItemHovered())
            ImGui::SetTooltip("Preview a belt as you adjust targets. Turn off to wait for Calculate.");
        text(muted,combined_ || modifiers_ ? "Exposure: maximum   /   Others: minimum" :
            "Belt only   /   Limit "+number(belt.limit)+"%");
        const float w=ImGui::GetContentRegionAvail().x;
        const bool compare=p.started && (inspected_<0 || !showItem_);
        if (!combined_ && modifiers_ && belt.catalog.empty()) {
            text(amber,"Modifier data unavailable");
            return;
        }
        // Header plus two lines each for nine resistances and nine modifiers.
        const float rowSize=combined_ ? std::clamp(std::floor((ImGui::GetContentRegionAvail().y-5*s)/37)-1,8.f,s) : s;
        if (combined_) {
            ImGui::PushFont(nullptr,rowSize);
            ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing,ImVec2(.3f*s,1));
            ImGui::PushStyleVar(ImGuiStyleVar_FramePadding,ImVec2(.24f*s,0));
        }
        auto line=[&](int index,const std::string& label,const std::string& current,const std::string& after,
                      const std::string& item,ImU32 color=amber){
            auto pos=ImGui::GetCursorScreenPos();
            // Stock ui_inventory2.xml, relative to the 128px cutout.
            constexpr int xy[][2]={{46,26},{46,6},{46,46},{46,66},{46,86},{66,6},{66,26},{66,46},{66,66},
                {},{},{26,6},{86,46},{26,86},{26,66},{26,46},{86,6},{86,86},{26,26},{26,26}};
            bool icon=index>=0 && xy[index][0] && icons.stats();
            if (icon) {
                auto [x,y]=xy[index];
                ImGui::GetWindowDrawList()->AddImage(reinterpret_cast<ImTextureID>(icons.stats()),pos,
                    {pos.x+rowSize,pos.y+rowSize},{x/128.f,y/128.f},{(x+18)/128.f,(y+18)/128.f});
            }
            cell(pos,icon ? 1.15f*s : 0,w*.36f,ink,label);
            cell(pos,w*.36f,w*.57f,muted,current,true);
            const bool harmful=after!="-" && (index==11+exposure ? after[0]=='+' : after[0]=='-');
            cell(pos,w*.57f,w*.79f,compare ? ink : harmful ? amber : green,after,true);
            cell(pos,w*.79f,w,color,item,true);
            ImGui::Dummy({w,combined_ ? rowSize : 1.2f*s});
        };
        line(-1,"Type","Belt","Plan",compare ? "Change" : "Item");
        const int end=combined_ || modifiers_ ? 20 : 9;
        for (int index=combined_ || !modifiers_ ? 0 : 11;index<end;index++) {
            // Preserve native vector indices; the catalog defines only 0..8.
            if (index==9 || index==10) continue;
            const bool mod=index>=11;
            if (mod && belt.catalog.empty()) { text(amber,"Modifier data unavailable"); break; }
            const int k=mod ? index-11 : index;
            auto get=[&](const Resistances& r,const Modifiers& m)->int64_t{return mod?m[k]:r[k];};
            auto format=[&](int64_t v){return mod?modifier(k,v):percent(int(v));};
            const auto item=inspected_<0 ? 0 : get(p.available[inspected_].values,p.available[inspected_].mods);
            const auto current=get(belt.totals,belt.mods), achieved=get(p.best.effects,p.best.mods);
            const auto change=achieved-current;
            const bool better=index==11+exposure ? change<0 : change>0;
            const ImU32 tint=!change ? muted : better ? green : IM_COL32(232,137,112,255);
            auto compact=[&](int64_t v) {
                auto value=format(v);
                if (auto i=value.find(".00");i!=std::string::npos) value.erase(i,3);
                if (ImGui::CalcTextSize(value.c_str()).x>w*.20f) {
                    char buf[40];
                    const double units=double(v)/(mod?100.:10000.);
                    const bool large=std::abs(units)>=1000000;
                    std::snprintf(buf,sizeof buf,"%+.1f%s%s",units/(large?1000000:1000),large?"M":"k",
                        mod?scales[k].unit:"%");
                    value=buf;
                }
                return value;
            };
            const auto difference=change ? compact(change) : "-";
            line(index,mod?scales[k].name:names[k],compact(current),p.started ? compact(achieved) : "-",
                compare ? difference : item ? compact(item) : "-",compare ? tint : amber);
            if (p.started && ImGui::IsItemHovered()) {
                ImGui::BeginTooltip();
                text(ink,std::string("Belt: ")+format(current)+"    Plan: "+format(achieved));
                text(tint,change ? std::string("Change: ")+format(change)+(better?"  (better)":"  (worse)") : "No change");
                if (inspected_>=0) text(amber,"Item: "+format(item));
                ImGui::EndTooltip();
            }
            ImGui::PushID(index);
            const int maxTick=mod?scales[k].ticks():belt.limit;
            const int minTick=mod?0:std::min({-30,int(std::floor(current/10000.)),
                int(std::floor(targets_[k]/10000.))});
            auto tick=[&](int64_t v) {
                if (!mod) return std::clamp(int(std::round(v/10000.)),minTick,maxTick);
                int lo=0,hi=maxTick;
                while (lo<hi) {
                    int mid=(lo+hi)/2;
                    if (scales[k].value(mid)<v) lo=mid+1; else hi=mid;
                }
                return lo;
            };
            const int64_t goal=mod?wanted_[k]:targets_[k];
            auto fraction=[&](int n){return float(n-minTick)/(maxTick-minTick);};
            int t=tick(goal);
            auto pos=ImGui::GetCursorScreenPos();
            auto* draw=ImGui::GetWindowDrawList();
            float h=ImGui::GetFrameHeight();
            draw->AddRectFilled(pos,{pos.x+w,pos.y+h},rail,2);
            ImU32 fill=IM_COL32(229,226,209,116);
            if (p.started && touched_[index]) {
                const float delta=float(achieved-goal)*(index==11+exposure?-1:1);
                const float range=std::max(std::abs(float(goal)),mod?float(scales[k].step):10000.f);
                const float amount=std::clamp(.78f+delta*1.6f/range,0.f,1.f);
                fill=ImGui::GetColorU32(ImLerp(ImVec4(.73f,.32f,.23f,.85f),ImVec4(.41f,.68f,.40f,.85f),amount));
            }
            const float zero=fraction(0), result=fraction(tick(p.started ? achieved : current));
            const bool showChange=p.started && !touched_[index] && change;
            if (showChange)
                fill=better ? IM_COL32(105,158,96,128) : IM_COL32(181,88,68,128);
            if (p.started && (touched_[index] || change))
                draw->AddRectFilled(pos,{pos.x+w,pos.y+h},(fill & 0xffffff) | (std::abs(result-zero)<.05f?0x60000000:0x26000000),2);
            draw->AddRectFilled({pos.x+w*std::min(zero,result),pos.y},{pos.x+w*std::max(zero,result),pos.y+h},fill,2);
            if (showChange) {
                const float before=fraction(tick(current));
                const auto band=better ? IM_COL32(133,181,101,255) : IM_COL32(205,105,79,255);
                draw->AddRectFilled({pos.x+w*std::min(before,result),pos.y},
                    {pos.x+w*std::max(before,result),pos.y+h},band);
                const float mark=std::round(pos.x+2+(w-4)*before);
                draw->AddRectFilled({mark-2,pos.y},{mark+2,pos.y+h},rail);
                draw->AddRectFilled({mark-1,pos.y},{mark+1,pos.y+h},ink);
            }
            if (minTick<0 && !(showChange && tick(current)==0))
                draw->AddLine({pos.x+w*zero,pos.y},{pos.x+w*zero,pos.y+h},muted);
            for (auto color:{ImGuiCol_FrameBg,ImGuiCol_FrameBgHovered,ImGuiCol_FrameBgActive})
                ImGui::PushStyleColor(color,IM_COL32(0,0,0,0));
            ImGui::PushStyleColor(ImGuiCol_SliderGrab,IM_COL32(0,0,0,0));
            ImGui::PushStyleColor(ImGuiCol_SliderGrabActive,IM_COL32(0,0,0,0));
            ImGui::SetNextItemWidth(-1);
            bool changed=ImGui::SliderInt("##target",&t,minTick,maxTick,"",ImGuiSliderFlags_NoInput);
            if (ImGui::IsItemHovered() && ImGui::GetIO().MouseWheel!=0) {
                t=std::clamp(t+(ImGui::GetIO().MouseWheel>0?1:-1),minTick,maxTick);
                changed=true;
            }
            ImGui::PopStyleColor(5);
            const float marker=pos.x+1+(w-2)*fraction(t);
            if (ImGui::IsItemClicked(ImGuiMouseButton_Right)) {
                touched_[index]=false;
                if (mod) wanted_[k]=0; else targets_[k]=0;
                preview();
            }
            if (changed || (ImGui::IsItemActivated() && !touched_[index])) {
                touched_[index]=true;
                if (mod) wanted_[k]=scales[k].value(t);
                else targets_[k]=t*10000;
                preview();
            }
            if (touched_[index]) draw->AddLine({marker,pos.y},{marker,pos.y+h},ImGui::IsItemActive()?ink:amber,2);
            const auto caption=touched_[index]?format(mod?wanted_[k]:targets_[k]):
                p.started && change ? "Change "+format(change) : "-";
            auto size=ImGui::CalcTextSize(caption.c_str());
            ImVec2 at{pos.x+(w-size.x)*.5f,pos.y+(h-size.y)*.5f};
            draw->AddText({at.x+1,at.y+1},rail,caption.c_str());
            draw->AddText(at,ink,caption.c_str());
            if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s: %s    Belt: %s    Plan: %s\nWheel to fine-tune. Right-click to clear.",
                mod?scales[k].name:names[k],caption.c_str(),format(current).c_str(),p.started?format(achieved).c_str():"-");
            ImGui::PopID();
        }
        if (combined_) { ImGui::PopStyleVar(2); ImGui::PopFont(); }
        if (ImGui::Button("Reset")) { targets_={}; wanted_={}; touched_={}; reset(); }
        ImGui::SameLine();
        ImGui::BeginDisabled(!p.problem.empty() || !p.capacity ||
            std::none_of(touched_.begin(),touched_.end(),[](bool v){return v;}));
        if (ImGui::Button("Calculate")) {
            search_.cancel();
            showItem_=false;
            if (p.preview) p.preview=false;
            else p.begin(targets_,wanted_,touched_);
        }
        ImGui::EndDisabled();
        ImGui::SameLine();
        ImGui::BeginDisabled(!p.problem.empty() || !p.capacity);
        if (ImGui::Button("Match current belt")) {
            targets_=belt.totals;
            wanted_=belt.mods;
            touched_.fill(true);
            touched_[9]=touched_[10]=false;
            reset();
        }
        ImGui::EndDisabled();
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("Copy resistances and modifiers. Exposure is a maximum.");
        ImGui::SetNextItemWidth(-1);
        if (ImGui::Combo("##searchQuality",&quality_,
            "Quick / estimate only\0Thorough / 5 s\0Deep / 30 s\0Unlimited / until solved\0")) reset();
        if (ImGui::IsItemHovered())
            ImGui::SetTooltip("Time limit for refining unmet targets after the quick estimate.\nStop keeps the best belt found.");
        if (inspected_>=0) {
            if (p.started) {
                if (ImGui::SmallButton(compare ? "Show item" : "Show change")) showItem_=compare;
                ImGui::SameLine();
            }
            text(amber,data_->items.at(p.available[inspected_].section).name);
        }
        if (combined_) return;
        if (ImGui::GetContentRegionAvail().y<16*s) {
            text(amber,"Defaults: Owned, all types on, no targets, Thorough (5 s)");
            ImGui::TextWrapped("Drag or scroll to set targets. Right-click to clear. Calculate uses the selected mode. Exposure is a maximum; others are minimums.");
            ImGui::TextWrapped("Change = Plan minus Belt. Green is better, red is worse.");
            ImGui::TextWrapped("Gold line: goal. Green meets it, red misses it. No goal: bright band shows the change from your belt (white line).");
            return;
        }
        ImGui::Spacing();
        text(amber,"Getting started");
        ImGui::TextWrapped("Defaults: Owned, all types enabled, no targets. Thorough spends up to 5 seconds refining a plan that misses a target.");
        ImGui::TextWrapped("Drag or scroll to set targets (Exposure: maximum, others: minimum). Right-click to clear. Instant updates previews a belt. Calculate uses the selected mode.");
        ImGui::Spacing();
        text(amber,"Reading the results");
        ImGui::TextWrapped("Change = Plan (suggested) minus Belt (equipped). Green is better, red is worse. Lower Exposure is better.");
        ImGui::TextWrapped("Gold line: target. The fill shows the plan. Green meets the target, red misses it.");
        ImGui::TextWrapped("No target: the bright band shows the gain or loss from your belt (white line).");
    } else {
        title(heading,s,"Suggested belt");
        ImGui::SameLine();
        if (ImGui::SmallButton(tools_?"Hide options":"Acquisition & profiles")) tools_=!tools_;
        const bool hasTargets=std::any_of(touched_.begin(),touched_.end(),[](bool v){return v;});
        auto calculate=[&] {
            reset();
            showItem_=false;
            if (hasTargets) p.begin(targets_,wanted_,touched_);
        };
        if (tools_) {
            auto mode=[&](const char* label,Acquisition value) {
                if (ImGui::RadioButton(label,acquisition_==value)) {
                    acquisition_=value;
                    if (value==Acquisition::Standard) avoid_.clear();
                    else if (pool_==Pool::Owned) pool_=Pool::All;
                    calculate();
                }
            };
            mode("Standard",Acquisition::Standard);
            ImGui::SameLine();
            mode("+1 max",Acquisition::One);
            ImGui::SameLine();
            mode("Fewest new",Acquisition::Fewest);
            ImGui::TextWrapped("Minimize shortfall first, then new copies. Choose Unlocked or All on the left. +1 allows at most one addition.");
            ImGui::SetNextItemWidth(8*s);
            ImGui::Combo("##profiles",&profile_,"Profile 1\0Profile 2\0Profile 3\0");
            ImGui::SameLine();
            const auto& saved=names_.artifactTargets[profile_];
            ImGui::BeginDisabled(!ready || !hasTargets);
            if (ImGui::Button(saved.empty()?"Save targets":"Overwrite")) {
                auto next=names_;
                auto& slot=next.artifactTargets[profile_];
                slot.clear();
                for (int i=0;i<20;++i) if (touched_[i] && i!=9 && i!=10)
                    slot[i]=i<9 ? targets_[i] : wanted_[i-11];
                save_settings(std::move(next),changes);
            }
            ImGui::EndDisabled();
            ImGui::SameLine();
            ImGui::BeginDisabled(!ready || saved.empty());
            if (ImGui::Button("Load")) {
                targets_={}; wanted_={}; touched_={};
                for (auto [i,v]:saved) {
                    touched_[i]=true;
                    if (i<9) targets_[i]=std::min(int(v),belt.limit*10000);
                    else wanted_[i-11]=v;
                }
                reset();
                showItem_=false;
                p.begin(targets_,wanted_,touched_);
            }
            ImGui::EndDisabled();
            if (ImGui::IsItemHovered()) ImGui::SetTooltip("Restore target values only. Resistances are limited by current difficulty.");
            const bool canLock=inspected_>=0 && p.available[inspected_].bag==-1 && p.available[inspected_].usable;
            ImGui::BeginDisabled(!canLock);
            if (ImGui::SmallButton(locks_.count(inspected_)?"Unlock piece":"Lock piece")) {
                if (!locks_.erase(inspected_)) locks_.insert(inspected_);
                calculate();
            }
            ImGui::EndDisabled();
            if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
                ImGui::SetTooltip("Select an equipped piece on the left to require it.\nLocks clear on a new inventory sample, exclusion or closing this tab.");
            ImGui::SameLine();
            if (ImGui::SmallButton(("Clear locks ("+number(int(locks_.size()))+")").c_str())) {
                locks_.clear(); calculate();
            }
            if (!avoid_.empty() && ImGui::SmallButton(("Restore skipped additions ("+number(int(avoid_.size()))+")").c_str())) {
                avoid_.clear(); calculate();
            }
            ImGui::Separator();
        } else if (acquisition_!=Acquisition::Standard || !locks_.empty()) {
            text(amber,std::string(acquisition_==Acquisition::One?"+1 max":acquisition_==Acquisition::Fewest?"Fewest new":"Standard")+
                "   /   Locked: "+number(int(locks_.size()))+"   /   Skipped: "+number(int(avoid_.size())));
        }
        if (!p.problem.empty()) { ImGui::TextWrapped("%s",p.problem.c_str()); return; }
        if (!p.started) {
            ImGui::TextWrapped("Choose targets and calculate a combination. Select an artifact to inspect it. Excluding a type affects every copy.");
        } else {
            const bool busy=p.running() || search_.busy();
            if (busy) {
                char caption[80]{};
                const bool solving=search_.state==Phase::Solving;
                if (solving) std::snprintf(caption,sizeof caption,"%d%% gap closed / %.1fs",
                    int(search_.progress*100),(now-search_.since)/1000.);
                const char* label=p.running() ? "Quick estimate" : solving ? caption :
                    search_.state==Phase::Queued ? "Waiting for solver" : "Comparing ties";
                ImGui::PushStyleColor(ImGuiCol_PlotHistogram,IM_COL32(92,119,72,225));
                ImGui::ProgressBar(p.running()?p.progress():search_.progress,{-5*s,0},"");
                ImGui::PopStyleColor();
                const auto top=ImGui::GetItemRectMin(), size=ImGui::GetItemRectSize();
                const auto extent=ImGui::CalcTextSize(label);
                ImGui::GetWindowDrawList()->AddText({top.x+(size.x-extent.x)*.5f,top.y+(size.y-extent.y)*.5f},ink,label);
                if (solving && ImGui::IsItemHovered())
                    ImGui::SetTooltip("Gap between the best belt and the solver's lower bound,\nrelative to the initial shortfall. Not a time estimate.");
                ImGui::SameLine();
                if (ImGui::Button("Stop")) {
                    search_.cancel();
                    search_.state=Phase::Stopped;
                    p.preview=false;
                    p.frontier.clear();
                    p.refining=false;
                }
            } else {
                // Reserve the same row height as the progress bar and Stop.
                ImGui::AlignTextToFramePadding();
                text(p.best.deficit ? amber : green,p.best.deficit ? "Targets not reached" : "Targets reached");
            }
            const char* note=search_.state==Phase::Stopped ? "Stopped" : p.preview ? "Quick preview" : busy ? "Searching" :
                search_.state==Phase::Failed ? "Solver unavailable" :
                search_.state==Phase::Limited ? "Time limit" :
                p.best.deficit && search_.state==Phase::Optimal ? "Minimum shortfall" :
                p.best.deficit && p.truncated ? "Estimate" : "";
            text(muted,number(p.best.slots)+" / "+number(p.capacity)+" slots"+(*note ? std::string("   /   ")+note : ""));
            if (acquisition_!=Acquisition::Standard) {
                const bool proven=!busy && search_.state==Phase::Optimal;
                text(proven?green:amber,number(p.best.hypothetical)+" new"+
                    (proven?(p.best.deficit?"   /   Minimum for best fit":"   /   Minimum needed"):"   /   Best found"));
                std::map<std::string,int> need;
                for (int i=0;i<p.best.used;++i) {
                    const auto& a=p.available[p.best.picks[i]];
                    if (a.bag==-2) ++need[a.section];
                }
                if (!need.empty()) {
                    ImGui::BeginChild("additions",{0,std::min(5.f,1.8f*float(need.size()))*s});
                    bool changed=false;
                    for (auto& [key,count]:need) {
                        ImGui::PushID(key.c_str());
                        ImGui::BeginDisabled(busy);
                        const bool skip=ImGui::SmallButton("Skip");
                        ImGui::EndDisabled();
                        if (ImGui::IsItemHovered()) ImGui::SetTooltip("Find an alternative without acquiring this type. Owned copies still count.");
                        ImGui::SameLine();
                        inline_icon(icons,data_->items.at(key));
                        textWrapped(amber,number(count)+"x "+data_->items.at(key).name);
                        ImGui::PopID();
                        if (skip) { avoid_.insert(key); changed=true; break; }
                    }
                    ImGui::EndChild();
                    if (changed) { calculate(); return; }
                }
            }
            const bool scroll=tools_ || acquisition_!=Acquisition::Standard || p.best.used>14;
            if (scroll) ImGui::BeginChild("plannedPieces",{0,std::clamp(ImGui::GetContentRegionAvail().y-10*s,3*s,1.65f*s*std::max(2,p.best.used))});
            for (int i=0;i<p.best.used;i++) {
                ImGui::PushID(i);
                row(p.best.picks[i]);
                ImGui::PopID();
            }
            if (scroll) ImGui::EndChild();
            const auto order=p.missing();
            ImGui::BeginDisabled(busy || order.empty());
            if (ImGui::Button(("Retrieve missing ("+number(p.best.fetch)+")").c_str()))
                submit(data_,order,radius_,now);
            ImGui::EndDisabled();
            ImGui::BeginDisabled(!ready || busy || !p.best.used);
            if (ImGui::Button("Track suggested belt")) {
                std::map<std::string,int> goals;
                for (int i=0;i<p.best.used;i++) ++goals[p.available[p.best.picks[i]].section];
                if (p.best.hypothetical) {
                    const auto have=holdings(*data_,radius_);
                    std::map<std::string,int> need;
                    for (int i=0;i<p.best.used;++i) {
                        const auto& a=p.available[p.best.picks[i]];
                        if (a.bag==-2) ++need[a.section];
                    }
                    for (auto& [key,n]:need) if (have.count(key))
                        goals[key]=std::max(goals[key],int(std::min<int64_t>(1000000,have.at(key).total()+n)));
                }
                track(goals,changes);
            }
            ImGui::EndDisabled();
            ImGui::TextWrapped(p.best.hypothetical?"Craft and Find are estimates. For recipes: Items > Shopping list > Plan tracked crafts.":
                "Retrieves only real bag items. Craft and Find are estimates. Arrange your belt manually.");
        }
        ImGui::TextWrapped("%s",stash::status().c_str());
        if (inspected_>=0) {
            const auto& key=p.available[inspected_].section;
            inline_icon(icons,data_->items.at(key));
            text(amber,data_->items.at(key).name+(p.available[inspected_].slots==2 ? "  /  2 slots" : ""));
            ImGui::BeginChild("recipes");
            if (auto it=belt.recipes.find(key);it!=belt.recipes.end()) {
                ImGui::TextWrapped("Transmutator: add one of each ingredient at the indicated anomaly.");
                for (auto& tip:it->second) ImGui::TextWrapped("%s",tip.c_str());
            } else text(muted,belt.recipesKnown?"No unlocked transmutator recipe":"Recipe list unavailable");
            ImGui::EndChild();
        }
    }
}

static std::string quantity(double value) {
    char buf[64];
    std::snprintf(buf,sizeof(buf),"%.2f",value);
    std::string result(buf);
    while (result.back()=='0') result.pop_back();
    if (result.back()=='.') result.pop_back();
    return result;
}

static void recipeChart(browser::Browser& b,const browser::Catalog& data,const browser::Chain& chain,
                        const Icons& icons,float s) {
    auto& view=b.chart;
    const auto& cards=chain.cards;
    constexpr float width=16, pitch=19, header=2.65f, row=1.65f;
    // Longest distance from the goal puts every shared producer strictly
    // to the left of its consumers. Preserve traversal order within a layer.
    std::map<int,std::vector<int>> columns;
    std::map<int,ImVec2> pos;
    float height=0;
    for (auto node:chain.nodes) {
        auto it=cards.find(node.index);
        if (it!=cards.end() && pos.emplace(node.index,ImVec2{}).second)
            columns[it->second.depth].push_back(node.index);
    }
    if (columns.empty()) return;
    const int last=columns.rbegin()->first;
    for (auto& [depth,ids]:columns) {
        float y=0;
        for (int id:ids) {
            pos[id]={(last-depth)*pitch,y};
            y+=header+row*cards.at(id).inputs.size()+1;
        }
        height=std::max(height,y-1);
        for (int id:ids) pos[id].y-=(y-1)*.5f;
    }
    const auto start=ImGui::GetCursorScreenPos();
    const auto size=ImGui::GetContentRegionAvail();
    if (size.x<1 || size.y<1) return;
    const float span=last*pitch+width;
    const float fit=std::min({1.f,size.x/((span+1)*s),size.y/((height+4)*s)});
    if (view.zoom<=0) {
        // Fit compact chains, but start wide graphs at their result rather
        // than shrinking all the labels to overview size.
        view.zoom=view.zoom<0?fit:std::max(fit,.75f);
        view.x=std::min(0.f,(size.x/(view.zoom*s)-span-1)*.5f);
        view.y=0;
    }
    ImGui::InvisibleButton("chart",size);
    const bool over=ImGui::IsItemHovered();
    const auto& io=ImGui::GetIO();
    const ImVec2 center{start.x+size.x*.5f,start.y+size.y*.5f};
    if (over && io.MouseWheel) {
        const float old=view.zoom;
        view.zoom=std::clamp(old*std::pow(1.2f,io.MouseWheel),std::min(fit,.4f),2.f);
        view.x+=(io.MousePos.x-center.x)*(1/view.zoom-1/old)/s;
        view.y+=(io.MousePos.y-center.y)*(1/view.zoom-1/old)/s;
    }
    const float u=s*view.zoom;
    if (ImGui::IsItemActive() && ImGui::IsMouseDragging(0)) {
        view.x+=io.MouseDelta.x/u;
        view.y+=io.MouseDelta.y/u;
    }
    view.x=std::clamp(view.x,-span*.5f,span*.5f);
    view.y=std::clamp(view.y,-height*.5f,height*.5f);
    auto screen=[&](float x,float y) {
        return ImVec2{center.x+(x-span*.5f+view.x)*u,center.y+(y+view.y)*u};
    };
    auto* d=ImGui::GetWindowDrawList();
    d->PushClipRect(start,{start.x+size.x,start.y+size.y},true);
    d->AddRectFilled(start,{start.x+size.x,start.y+size.y},rail);
    int trace=view.trace;
    view.trace=-1;
    if (ImGui::IsMouseClicked(0)) view.pressed=-1;
    bool routeHover=false;
    for (auto [id,p]:pos) {
        const auto& card=cards.at(id);
        const auto a=screen(p.x,p.y);
        const float x=(io.MousePos.x-a.x)/u,y=(io.MousePos.y-a.y)/u;
        if (!over || x<0 || x>=width || y<0 || y>=header+row*card.inputs.size()) continue;
        const auto& r=data.rows[id];
        const int ingredient=y<header?-1:int((y-header)/row);
        trace=ingredient<0?id:card.inputs.at(std::min(ingredient,int(card.inputs.size())-1));
        routeHover=ingredient<0 && r.recipes.size()>1 && x>=width-3;
        if (routeHover && ImGui::IsMouseClicked(0)) view.pressed=id;
        if (routeHover && view.pressed==id && ImGui::IsMouseReleased(0) && io.MouseDragMaxDistanceSqr[0]<16) {
            b.routes[id]=(card.route+1)%int(r.recipes.size());
            b.folded.clear();
            view.pressed=-1;
        } else if (!routeHover && ImGui::IsMouseDoubleClicked(0)) {
            view.x=span*.5f-p.x-width*.5f;
            view.y=-p.y-(header+row*card.inputs.size())*.5f;
        }
        if (!ImGui::IsMouseDown(0)) {
            ImGui::BeginTooltip();
            text(amber,data.rows[trace].item.name);
            if (auto it=cards.find(trace);it!=cards.end()) {
                const auto& c=it->second;
                text(ink,data.rows[trace].recipes[c.route].info);
                text(green,"Needed: "+quantity(c.demand)+"   /   Attempts: "+quantity(c.attempts));
                if (routeHover) text(muted,"Click to switch this recipe everywhere.");
            } else text(green,"Base ingredient   /   Needed: "+quantity(chain.materials.at(trace)));
            ImGui::EndTooltip();
        }
        break;
    }
    // Highlight the selected item's inputs and every recipe using it.
    std::set<int> lit;
    if (trace>=0) {
        lit.insert(trace);
        for (const auto& [id,c]:cards) {
            if (id==trace) lit.insert(c.inputs.begin(),c.inputs.end());
            if (std::find(c.inputs.begin(),c.inputs.end(),trace)!=c.inputs.end()) lit.insert(id);
        }
    }
    // Long links run outside the card stack; draw traced links last.
    for (int pass=0;pass<2;++pass) for (auto [id,p]:pos) {
        const auto& inputs=cards.at(id).inputs;
        for (int i=0;i<int(inputs.size());++i) {
            const int src=inputs[i];
            const bool hot=src==trace || id==trace;
            if (hot!=bool(pass) || !pos.count(src)) continue;
            auto q=pos.at(src);
            const float x=q.x+width,y=q.y+header*.5f,to=p.y+header+(i+.5f)*row;
            const auto color=hot?amber:trace>=0?rule:IM_COL32(178,157,101,255);
            const float lane=.48f+.46f*(i%5);
            const auto end=screen(p.x,to);
            if (p.x-q.x>pitch+.1f) {
                const float bus=(y+to<0?-1:1)*(height*.5f+.45f+.21f*(src%6));
                ImVec2 path[]={screen(x,y),screen(x+lane,y),screen(x+lane,bus),
                               screen(p.x-lane,bus),screen(p.x-lane,to),end};
                d->AddPolyline(path,6,color,hot?2.f:1.f,ImDrawFlags_None);
            } else {
                ImVec2 path[]={screen(x,y),screen(p.x-lane,y),screen(p.x-lane,to),end};
                d->AddPolyline(path,4,color,hot?2.f:1.f,ImDrawFlags_None);
            }
            d->AddTriangleFilled(end,screen(p.x-.4f,to-.23f),screen(p.x-.4f,to+.23f),color);
        }
    }
    const float font=std::max(5.f,std::round(u));
    for (auto [id,p]:pos) {
        const auto& card=cards.at(id);
        const auto& rec=data.rows[id];
        const auto a=screen(p.x,p.y),z=screen(p.x+width,p.y+header+row*card.inputs.size());
        if (!ImGui::IsRectVisible(a,z)) continue;
        auto label=[&](float x,float y,float end,ImU32 color,const std::string& str) {
            auto at=screen(p.x+x,p.y+y);
            ImVec4 clip{at.x,at.y-u,a.x+end*u,at.y+u};
            d->AddText(ImGui::GetFont(),font,{at.x,at.y-font*.5f},color,str.c_str(),nullptr,0,&clip);
        };
        d->AddRectFilled(a,z,paper);
        d->AddRectFilled(a,screen(p.x+width,p.y+header),selected);
        thumbnail(icons,rec.item,a,.1f*u,u,header*u);
        const bool alt=rec.recipes.size()>1;
        const float right=width-(alt?3.f:0.f);
        const auto count="x"+quantity(card.demand);
        const float left=right-ImGui::CalcTextSize(count.c_str()).x/ImGui::GetFontSize()-.45f;
        label(2,.76f,left-.1f,amber,rec.item.name);
        label(left,.76f,right,green,count);
        const auto& anomaly=rec.recipes[card.route].anomaly;
        std::string zone=anomaly.empty()?"Anomaly unknown":"Anomaly: "+anomaly;
        if (!anomaly.empty() && ImGui::GetFont()->CalcTextSizeA(font,FLT_MAX,0,zone.c_str()).x>(right-2.1f)*u)
            zone="In: "+anomaly;
        label(2,1.93f,right-.1f,IM_COL32(143,211,217,255),zone);
        if (alt) {
            d->AddRectFilled(screen(p.x+right,p.y+.18f),screen(p.x+width-.18f,p.y+header-.18f),
                routeHover && trace==id?hover:rail);
            label(right+.3f,header*.5f,width,ink,number(card.route+1)+"/"+number(int(rec.recipes.size())));
        }
        for (int i=0;i<int(card.inputs.size());++i) {
            const int input=card.inputs[i];
            const float y=header+row*i;
            auto at=screen(p.x,p.y+y);
            if (input==trace || !(i%2))
                d->AddRectFilled(at,screen(p.x+width,p.y+y+row),input==trace?selected:IM_COL32(42,44,41,255));
            thumbnail(icons,data.rows[input].item,at,.1f*u,u,row*u);
            label(2,y+row*.5f,width-.15f,cards.count(input)?ink:muted,data.rows[input].item.name);
        }
        d->AddRect(a,z,id==trace || id==b.chainRoot?amber:rule);
        if (trace>=0 && !lit.count(id)) d->AddRectFilled(a,z,IM_COL32(15,15,16,145));
    }
    d->PopClipRect();
}

static void recipeTree(browser::Browser&,const browser::Catalog&,const browser::Chain&,
                       const Icons&,float,float,bool);
static void recipeTotals(browser::ChartView&,const browser::Catalog&,const browser::Chain&,
                         const Icons&,float,bool);

static void recipePlan(browser::Browser& b,std::shared_ptr<const browser::Catalog> data,
                       const Icons& icons,float s,int radius,uint64_t now,bool writable,
                       std::map<std::string,int>& shopping) {
    auto& p=b.planner;
    auto& o=p.options;
    const auto& rows=data->rows;
    const int root=b.chainRoot;
    auto stock=now?read(now):nullptr;
    auto hint=[](const char* str) { if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s",str); };
    inline_icon(icons,rows[root].item);
    textWrapped(amber,rows[root].item.name);
    text(muted,"Make (0 = max)");
    ImGui::SameLine();
    ImGui::SetNextItemWidth(8*s);
    if (ImGui::InputInt("##make",&o.quantity,1,10))
        o.quantity=std::clamp(o.quantity,0,9999);
    hint("Additional copies. Zero selects the maximum available.");
    ImGui::SameLine();
    ImGui::PushStyleColor(ImGuiCol_Button,o.quantity?hover:selected);
    if (ImGui::Button("Maximum")) o.quantity=0;
    ImGui::PopStyleColor();
    ImGui::SameLine();
    if (!o.quantity) o.targets.erase(root);
    const bool pinned=o.targets.count(root)!=0;
    if (ImGui::Button(pinned?"Remove goal":"Add goal")) {
        if (pinned) o.targets.erase(root);
        else o.targets[root]=o.quantity=std::max(1,o.quantity);
    }
    hint("Keep this quantity when opening another recipe during this PDA visit.\nAll goals share the same supplies.");
    if (o.targets.count(root)) {
        o.quantity=std::max(1,o.quantity);
        o.targets[root]=o.quantity;
    }
    if (!o.targets.empty()) {
        ImGui::SameLine();
        if (ImGui::Button(("Clear goals ("+number(int(o.targets.size()))+")").c_str())) o.targets.clear();
    }
    ImGui::SameLine();
    if (ImGui::Button(p.reserves?"Back to plan":"Reserve items")) p.reserves=!p.reserves;
    ImGui::Checkbox("Nearby stashes",&o.stashes);
    ImGui::SameLine();
    ImGui::Checkbox("Use intermediates",&o.intermediates);
    hint("Use existing ingredients that could otherwise be crafted.");
    ImGui::SameLine();
    ImGui::Checkbox("Include pack",&o.pack);
    hint("Includes eligible backpack items. Equipped and belted items are excluded.");
    ImGui::SameLine();
    ImGui::Checkbox("Unlocked only",&o.unlocked);
    hint("Uses each known recipe separately. Locked intermediates can still be supplied directly.");
    textWrapped(muted,(o.stashes?"Stashes within "+number(radius)+" m":std::string(o.pack?"Backpack only":"No stock selected"))+
        "   /   "+(o.unlocked?"Known recipes":"All recipes")+
        "   /   Optimizes for 100% success. Does not check anomaly access.");
    ImGui::Separator();
    // Keep the reserve editor alive while typing. Its rows depend only on
    // available stock, not on how many units have been set aside.
    if (!p.reserves || !p.result || !stock || !p.sameSupplies(data,stock,root,radius))
        p.update(data,stock,root,radius);
    if (!stock) { text(amber,"Waiting for a current inventory..."); return; }
    auto plan=p.result;
    if (!plan) { text(muted,"Comparing recipe combinations..."); return; }
    if (!plan->error.empty()) { textWrapped(amber,plan->error); return; }
    if (p.reserves) {
        textWrapped(muted,"Keep these quantities out of the plan. Click All to protect an ingredient.");
        if (ImGui::Button("Clear reserves")) o.reserve.clear();
        ImGui::BeginChild("recipeReserves",{0,0},ImGuiChildFlags_Borders);
        for (auto [id,n]:plan->available) {
            ImGui::PushID(id);
            int keep=o.reserve.count(id)?o.reserve.at(id):0;
            ImGui::SetNextItemWidth(8*s);
            bool change=ImGui::InputInt("##leave",&keep,1,10);
            ImGui::SameLine();
            if (ImGui::Button("All")) { keep=n; change=true; }
            if (change) {
                if (keep>0) o.reserve[id]=std::min(n,keep);
                else o.reserve.erase(id);
            }
            ImGui::SameLine();
            inline_icon(icons,rows[id].item);
            textWrapped(keep?amber:ink,number(n)+" available   /   "+rows[id].item.name);
            ImGui::PopID();
        }
        if (plan->available.empty()) text(muted,"No relevant supplies found.");
        ImGui::EndChild();
        return;
    }
    const bool expected=b.chart.expected && plan->chances;
    const bool ready=plan->missing.empty();
    std::string summary=(ready?(o.quantity?"Can make: ":"Maximum: "):"Short of supplies for: ")+
        number(plan->copies)+"x "+rows[root].item.name;
    for (auto [id,n]:o.targets) if (id!=root) summary+="  +  "+number(n)+"x "+rows[id].item.name;
    summary+="   /   "+std::to_string(plan->attempts)+" attempts";
    if (!o.reserve.empty()) summary+="   /   Reserves applied";
    textWrapped(ready?green:amber,summary);
    if (expected) textWrapped(amber,"Same mix with failures: ~"+quantity(plan->average)+
        " attempts. Average costs only; failure drops not reused.");
    else if (b.chart.expected) text(amber,"Unknown chances. Showing successful attempts only.");
    if (!o.quantity && ready && plan->copies<9999) {
        if (ImGui::Button("What do I need for one more?")) o.quantity=plan->copies+1;
    }
    const float left=std::floor(ImGui::GetContentRegionAvail().x*.62f);
    text(amber,"Craft in this order");
    ImGui::SameLine(left+s);
    text(amber,expected?"Average inputs":"Supplies");
    ImGui::BeginChild("recipeOrder",{left,0},ImGuiChildFlags_Borders);
    int step=0;
    for (const auto& task:plan->order) {
        const auto& item=rows[task.id];
        const auto& recipe=item.recipes[task.route];
        const auto pos=ImGui::GetCursorScreenPos();
        const float gap=thumbnail(icons,item.item,pos,0,s,1.8f*s);
        ImGui::Indent(gap);
        textWrapped(ink,number(++step)+".   "+number(task.count)+"x "+item.item.name+
            (item.recipes.size()>1?"   /   Route "+number(task.route+1):""));
        textWrapped(IM_COL32(133,201,216,255),recipe.info+
            (expected?"   /   ~"+quantity(task.attempts)+" attempts":""));
        std::string inputs;
        for (int id:task.inputs) {
            if (!inputs.empty()) inputs+="  +  ";
            inputs+=rows[id].item.name;
        }
        textWrapped(muted,"Per attempt: "+inputs);
        ImGui::Unindent(gap);
        ImGui::Separator();
    }
    ImGui::EndChild();
    ImGui::SameLine();
    ImGui::BeginChild("recipeSupplies",{0,0},ImGuiChildFlags_Borders);
    auto line=[&](int id,const std::string& n,ImU32 color) {
        const auto& item=rows[id].item;
        const float gap=thumbnail(icons,item,ImGui::GetCursorScreenPos(),0,s,1.35f*s);
        ImGui::Indent(gap);
        textWrapped(color,n+"x "+item.name);
        ImGui::Unindent(gap);
    };
    if (expected) {
        for (auto [id,n]:plan->expectedInputs) {
            int have=plan->available.count(id)?plan->available.at(id):0;
            if (o.reserve.count(id)) have=std::max(0,have-o.reserve.at(id));
            line(id,"~"+quantity(n),n>have+.00001?amber:green);
        }
        textWrapped(muted,"Amber: average exceeds stock.");
    } else {
        if (!ready) {
            text(amber,"Still needed");
            for (auto [id,n]:plan->missing) line(id,number(n),amber);
            ImGui::BeginDisabled(!writable);
            if (ImGui::Button("Track shortages")) shopping=shortageGoals(*stock,radius,plan->missing,*data);
            ImGui::EndDisabled();
            hint("Set goals to current holdings plus the missing quantities. Existing higher goals are kept.");
            ImGui::Separator();
        }
        text(green,o.pack?(o.stashes?"From pack and stashes":"From pack"):"From stashes");
        for (auto [id,n]:plan->used) line(id,number(n),ink);
        if (plan->used.empty()) text(muted,"None");
    }
    ImGui::EndChild();
}

static void recipeWindow(browser::Browser& b,std::shared_ptr<const browser::Catalog> catalog,const Icons& icons,
                         float s,ImFont* heading,bool open,int radius,uint64_t now,bool writable,
                         std::map<std::string,int>& shopping,bool tracked=false) {
    const auto& data=*catalog;
    auto& planner=b.planner;
    constexpr auto popup="Full recipe chain###recipeChain";
    if (open) ImGui::OpenPopup(popup);
    if (!ImGui::IsPopupOpen(popup)) { b.chainRoot=-1; planner.cancel(); return; }
    const auto display=ImGui::GetIO().DisplaySize;
    auto& view=b.chart;
    if (open) {
        view={};
        planner.active=tracked;
        planner.reserves=false;
        auto& o=planner.options;
        o.quantity=o.targets.count(b.chainRoot)?o.targets.at(b.chainRoot):0;
    }
    ImGui::SetNextWindowSize({display.x*.91f,display.y*.83f});
    ImGui::SetNextWindowPos({display.x*.5f,display.y*.5f},ImGuiCond_Always,{.5f,.5f});
    if (!ImGui::BeginPopupModal(popup,nullptr,plain)) return;
    title(heading,s,"TRANSMUTATION");
    ImGui::SameLine();
    ImGui::PushStyleColor(ImGuiCol_Button,view.tree || planner.active?hover:selected);
    if (ImGui::Button("Flowchart",{8*s,0})) view.tree=planner.active=false;
    ImGui::PopStyleColor();
    ImGui::SameLine();
    ImGui::PushStyleColor(ImGuiCol_Button,view.tree && !planner.active?selected:hover);
    if (ImGui::Button("Tree",{5*s,0})) { view.tree=true; planner.active=false; }
    ImGui::PopStyleColor();
    ImGui::SameLine();
    ImGui::Checkbox("Account for failed attempts",&view.expected);
    ImGui::SameLine();
    ImGui::PushStyleColor(ImGuiCol_Button,planner.active?selected:hover);
    if (ImGui::Button("Planner",{7*s,0})) planner.active=true;
    ImGui::PopStyleColor();
    ImGui::SameLine(ImGui::GetWindowWidth()-7*s);
    if (ImGui::Button("Close",{6*s,0}) || ImGui::IsKeyPressed(ImGuiKey_F24,false) ||
        b.chainRoot<0 || b.chainRoot>=int(data.rows.size())) {
        b.chainRoot=-1;
        planner.cancel();
        ImGui::CloseCurrentPopup();
        ImGui::EndPopup();
        return;
    }
    ImGui::Separator();
    if (planner.active) {
        recipePlan(b,catalog,icons,s,radius,now,writable,shopping);
        if (!shopping.empty()) { ImGui::CloseCurrentPopup(); planner.cancel(); b.chainRoot=-1; }
        ImGui::EndPopup();
        return;
    }
    planner.cancel();
    browser::Chain chain;
    if (!chain.resolve(data,b.chainRoot,b.routes,view.expected) || (view.expected && !chain.known)) {
        textWrapped(amber,"Incomplete chain or unknown outcome. Totals unavailable.");
        ImGui::EndPopup();
        return;
    }
    auto& stock=view.supplies;
    stock.update(now?read(now):nullptr,radius,data,chain);
    const auto& rows=data.rows;
    double total=0;
    for (auto [id,n]:chain.materials) total+=n;
    inline_icon(icons,rows[b.chainRoot].item);
    textWrapped(green,rows[b.chainRoot].item.name+"   /   "+quantity(chain.attempts)+
        (chain.attempts==1?" attempt":" attempts")+"   /   "+quantity(total)+(total==1?" base item":" base items")+
        (view.expected?"   /   "+quantity(chain.failures)+" Cobblestone produced":""));
    textWrapped(muted,view.expected?"Averages. Failure drops are not deducted from ingredients.":"Assumes every attempt succeeds.");
    ImGui::SameLine();
    if (ImGui::Button("Reset routes")) { b.routes=data.defaults; b.folded.clear(); view.zoom=0; }
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s",data.defaults.empty()?"Restore catalog order.":
        "Fewest base ingredients from scratch, assuming success.");
    if (!view.tree) {
        ImGui::SameLine();
        if (ImGui::Button("Fit all")) view.zoom=-1;
        ImGui::SameLine();
        if (ImGui::Button("Reset zoom")) { view.zoom=1; view.x=view.y=0; }
        ImGui::SameLine();
        if (ImGui::Button(view.list?"Hide ingredients":"Show ingredients")) {
            view.list=!view.list; view.zoom=0;
            if (!view.list) view.shortages=false;
        }
        textWrapped(muted,"Drag to pan  /  Wheel to zoom  /  Double-click to center  /  Hover to trace  /  Click 1/2 to switch route");
    } else {
        if (ImGui::Button("Expand all")) b.folded.clear();
        ImGui::SameLine();
        if (ImGui::Button("Collapse branches"))
            for (int i=1;i<int(chain.nodes.size());++i) b.folded.insert(i);
        ImGui::SameLine();
        text(muted,"Click a branch to fold it. Route choices apply to all copies.");
    }
    ImGui::Separator();
    if (stock.snapshot) {
        text(stock.capacity?green:amber,"Stash: "+number(stock.capacity)+" craftable");
        ImGui::SameLine();
        text(muted,"  /  "+number(stock.bags)+(stock.bags==1?" bag":" bags")+" within "+number(radius)+
            " m   |   Selected routes, 100% success, supplies only");
        ImGui::SameLine();
        if (ImGui::Button(view.shortages?"Base totals":"Show missing")) {
            view.shortages=!view.shortages;
            if (!view.list) { view.list=true; view.zoom=0; }
        }
        if (ImGui::IsItemHovered()) ImGui::SetTooltip(
            "Uses stored intermediates first. Excludes pack, belt and existing results.\n"
            "Does not check unlocks or anomaly access. No items are moved.");
        if (view.shortages && !stock.missing.empty()) {
            ImGui::SameLine();
            ImGui::BeginDisabled(!writable);
            bool pressed=ImGui::Button("Track shortages");
            ImGui::EndDisabled();
            if (pressed) {
                shopping=shortageGoals(*stock.snapshot,radius,stock.missing,data);
                if (!shopping.empty()) {
                    ImGui::CloseCurrentPopup();
                    b.chainRoot=-1;
                    ImGui::EndPopup();
                    return;
                }
            }
        }
    } else {
        text(muted,"Stash: no current inventory available");
    }
    const bool list=view.tree || view.list;
    const float left=list?std::floor(ImGui::GetContentRegionAvail().x*(view.tree?.68f:.78f)):0;
    text(amber,view.tree?"Recipe steps":"Ingredients  >  Transmutations  >  Result");
    if (!view.tree && view.zoom>0) {
        ImGui::SameLine();
        text(muted,"  /  Zoom "+number(int(std::round(view.zoom*100)))+"%");
    }
    if (list) {
        ImGui::SameLine(left+s);
        text(amber,view.shortages && stock.snapshot?
            "Missing for "+number(stock.capacity+1):"Base ingredients");
    }
    if (!view.tree) {
        ImGui::BeginChild("chainChart",{left,0},ImGuiChildFlags_Borders,plain);
        recipeChart(b,data,chain,icons,s);
        ImGui::EndChild();
    } else recipeTree(b,data,chain,icons,s,left,open);
    if (list) recipeTotals(view,data,chain,icons,s,open);
    ImGui::EndPopup();
}

static void recipeTree(browser::Browser& b,const browser::Catalog& data,const browser::Chain& chain,
                       const Icons& icons,float s,float left,bool open) {
    const auto& rows=data.rows;
    ImGui::BeginChild("chainTree",{left,0},ImGuiChildFlags_Borders);
    if (open) ImGui::SetScrollY(0);
    const float width=ImGui::GetContentRegionAvail().x;
    int hiddenBelow=99;
    for (int i=0;i<int(chain.nodes.size());++i) {
        const auto node=chain.nodes[i];
        if (node.depth>hiddenBelow) continue;
        const auto& item=rows[node.index];
        const bool branch=!item.recipes.empty(), folded=branch && b.folded.count(i);
        hiddenBelow=folded?node.depth:99;
        const float indent=std::min(width*.35f,node.depth*1.12f*s);
        const float height=branch?2.8f*s:1.55f*s;
        const auto p=ImGui::GetCursorScreenPos();
        if (!ImGui::IsRectVisible({width,height})) { ImGui::Dummy({width,height}); continue; }
        ImGui::PushID(i);
        const bool alternate=item.recipes.size()>1;
        const float end=width-(alternate?8*s:0);
        if (branch) {
            if (ImGui::InvisibleButton("fold",{end,height})) {
                if (folded) b.folded.erase(i); else b.folded.insert(i);
            }
        } else ImGui::Dummy({end,height});
        auto* d=ImGui::GetWindowDrawList();
        if (branch || i%2==0) d->AddRectFilled(p,{p.x+end,p.y+height},
            branch?(ImGui::IsItemHovered()?hover:selected):IM_COL32(70,80,74,45));
        for (float x=.5f*s;x<indent;x+=1.12f*s)
            d->AddLine({p.x+x,p.y},{p.x+x,p.y+height},rule);
        const ImVec2 label{p.x,p.y+.2f*s};
        if (branch) cell(label,indent,indent+s,amber,folded?"+":"-");
        const float x=thumbnail(icons,item.item,p,indent+1.1f*s,s,height);
        cell(label,x,end,branch?amber:ink,item.item.name);
        if (branch) cell({p.x,p.y+1.48f*s},x,end,ink,item.recipes[node.route].info);
        if (alternate) {
            ImGui::SameLine(0,0);
            const auto caption="Route "+number(node.route+1)+"/"+number(int(item.recipes.size()));
            if (ImGui::Button(caption.c_str(),{8*s,height})) {
                b.routes[node.index]=(node.route+1)%int(item.recipes.size());
                b.chart.zoom=0;
                b.folded.clear();
            }
        }
        ImGui::PopID();
    }
    ImGui::EndChild();
}

static void recipeTotals(browser::ChartView& view,const browser::Catalog& data,const browser::Chain& chain,
                         const Icons& icons,float s,bool open) {
    const auto& rows=data.rows;
    ImGui::SameLine();
    const bool missing=view.shortages && view.supplies.snapshot;
    ImGui::BeginChild(missing?"chainMissing":"chainTotals",{0,0},ImGuiChildFlags_Borders);
    if (open) ImGui::SetScrollY(0);
    auto line=[&](int id,double count) {
        const auto p=ImGui::GetCursorScreenPos();
        const auto& item=rows[id].item;
        const float x=thumbnail(icons,item,p,0,s,1.7f*s);
        const auto label=quantity(count)+"x";
        const float space=std::max((view.expected?5.f:3.2f)*s,ImGui::CalcTextSize(label.c_str()).x+.25f*s);
        cell({p.x,p.y+.22f*s},x,x+space,missing?amber:green,label);
        ImGui::SetCursorPosX(ImGui::GetCursorPosX()+x+space);
        textWrapped(ink,item.name);
        if (ImGui::IsMouseHoveringRect(p,{p.x+ImGui::GetWindowWidth(),ImGui::GetCursorScreenPos().y}) &&
            ImGui::IsWindowHovered()) view.trace=id;
        if (ImGui::GetCursorScreenPos().y<p.y+1.7f*s) ImGui::Dummy({0,.35f*s});
    };
    if (missing) {
        for (auto [id,count]:view.supplies.missing) line(id,double(count));
    } else for (auto [id,count]:chain.materials) line(id,count);
    ImGui::EndChild();
}

bool Panel::items(float w,float h,float s,ImFont* heading,const notes::Status& status,notes::Changes& changes,uint64_t now) {
    auto& b=browser_;
    auto& v=b.view;
    const bool ready=loaded_ && status.result.load()==notes::Result::Ready;
    if (!indexVisible_ && !listVisible_ && b.chainRoot<0 && ImGui::IsKeyPressed(ImGuiKey_F24,false)) {
        if (ImGui::IsAnyItemActive()) ImGui::ClearActiveID();
        else return false;
    }
    if (!b.accepted && !names_.skipItemWarning) {
        const float width=std::min(w*.83f,36*s);
        ImGui::SetCursorPos({(w-width)/2,(h-11*s)/2});
        ImGui::PushStyleColor(ImGuiCol_ChildBg,paper);
        ImGui::BeginChild("spoilers",{width,11*s},ImGuiChildFlags_Borders,plain);
        title(heading,s,"Spoiler warning");
        ImGui::Separator();
        ImGui::TextWrapped("Depending on what you look at, this catalog may reveal quest details, secret items and late-game discoveries.");
        ImGui::Spacing();
        ImGui::BeginDisabled(!ready);
        ImGui::Checkbox("Do not show again",&b.remember);
        ImGui::EndDisabled();
        if (ImGui::Button("Continue",{8*s,1.65f*s})) {
            b.accepted=true;
            if (ready && b.remember) {
                auto next=names_;
                next.skipItemWarning=true;
                save_settings(std::move(next),changes);
            }
        }
        ImGui::SameLine();
        const bool cancel=ImGui::Button("Cancel",{7*s,1.65f*s});
        if (!ready) text(muted,"Preferences unavailable this session.");
        ImGui::EndChild();
        ImGui::PopStyleColor();
        return !cancel;
    }
    browser::request(observing);
    auto data=browser::catalog();
    if (!data) {
        ImGui::SetCursorPos({2*s,2*s});
        const int n=browser::progress();
        text(amber,!observing || n<0 ? "Item catalog unavailable. The game data could not be read." :
            "Indexing game items...  "+number(n));
        return true;
    }
    const auto& rows=data->rows;
    if (!inspect_.empty()) {
        browser::Location next{};
        next.mode=v.mode;
        auto it=data->ids.find(inspect_);
        if (it!=data->ids.end()) next.locked=it->second;
        std::snprintf(next.query,sizeof next.query,"%s",inspect_.c_str());
        b.visit(next);
        inspect_.clear();
    }
    const auto& favorites=names_.favoriteItems;
    const float left=std::max(14*s,std::floor(w*.18f)),right=std::floor(w*.335f);
    const float middle=w-left-right;
    auto pane=[&](const char* name,float x,float width) {
        icons.pane(x,width,h,s);
        ImGui::SetCursorPos({x,0});
        ImGui::BeginChild(name,{width,h},ImGuiChildFlags_AlwaysUseWindowPadding,ImGuiWindowFlags_NoSavedSettings);
    };
    auto reset=[&] {
        b.dirty=b.restore=true;
        b.hovered=v.locked=-1;
        v.scroll=0;
        b.forward.clear();
    };
    pane("categories",0,left);
    title(heading,s,"Items");
    ImGui::SameLine();
    if (ImGui::SmallButton("Shopping list")) openList_=true;
    ImGui::Separator();
    auto category=[&](const std::string& name) {
        if (ImGui::Selectable(name.empty()?"All items":name.c_str(),v.category==name) && v.category!=name) {
            auto next=v;
            next.category=name;
            next.locked=-1;
            next.scroll=0;
            b.visit(next);
        }
    };
    category("");
    for (const auto& name:data->categories) category(name);
    ImGui::Separator();
    if (ImGui::Checkbox("Favorites only",&v.favorites)) reset();
    if (ImGui::Checkbox("Search descriptions",&v.descriptions)) reset();
    ImGui::Spacing();
    text(muted,"Entries");
    ImGui::SetNextItemWidth(-1);
    if (ImGui::Combo("##technical",&v.technical,"All entries\0Standard only\0Technical only\0")) reset();
    text(muted,"Stat or effect");
    ImGui::SetNextItemWidth(-1);
    if (ImGui::BeginCombo("##effect",v.field.empty()?"Any stat":v.field.c_str())) {
        if (ImGui::Selectable("Any stat",v.field.empty())) { v.field.clear(); reset(); }
        for (const auto& field:data->fields)
            if (ImGui::Selectable(field.c_str(),field==v.field)) { v.field=field; reset(); }
        ImGui::EndCombo();
    }
    ImGui::BeginDisabled(v.field.empty());
    ImGui::SetNextItemWidth(-1);
    if (ImGui::Combo("##sign",&v.sign,"Any value\0Positive\0Negative\0")) reset();
    ImGui::EndDisabled();
    if (ImGui::Button("Clear filters",{-1,0})) {
        browser::Location next;
        next.mode=v.mode;
        b.visit(next);
    }
    ImGui::Spacing();
    ImGui::TextWrapped("Search by name or ID. Use & for both terms and | for either.");
    if (!ready || full_) text(amber,"Settings not saved");
    else if (ticket_ && status.saved.load()!=ticket_) text(muted,"Saving...");
    ImGui::EndChild();

    pane("catalog",left,middle);
    auto history=[&](bool previous) {
        ImGui::BeginDisabled((previous?b.back:b.forward).empty());
        if (ImGui::Button(previous?"< Back":"Forward >")) b.navigate(previous);
        ImGui::EndDisabled();
        ImGui::SameLine();
    };
    history(true);
    history(false);
    text(amber,v.category.empty()?"All items":"All items / "+v.category);
    if (!ImGui::IsPopupOpen(nullptr,ImGuiPopupFlags_AnyPopup) && v.query[0] && b.chainRoot<0 && ImGui::IsMouseClicked(ImGuiMouseButton_Middle)) {
        if (ImGui::GetActiveID()==ImGui::GetID("##findItem")) ImGui::ClearActiveID();
        v.query[0]='\0';
        reset();
    }
    ImGui::SetNextItemWidth(-1);
    if (ImGui::InputTextWithHint("##findItem","Find item (middle-click to clear)",v.query,sizeof v.query)) reset();
    const float full=ImGui::GetContentRegionAvail().x;
    ImGui::SetNextItemWidth(full*.30f);
    if (ImGui::Combo("##layout",&v.mode,"Compact\0Grid\0Details\0")) { v.scroll=0; b.restore=true; }
    ImGui::SameLine();
    ImGui::SetNextItemWidth(full*.42f);
    static constexpr const char* orders[]={"Name","Category","Weight","Base value","Internal ID","Selected Stat or Effect"};
    if (v.field.empty() && v.sort==browser::Location::selectedStat) v.sort=0;
    if (ImGui::Combo("##order",&v.sort,orders,IM_ARRAYSIZE(orders)-(v.field.empty()?1:0))) reset();
    ImGui::SameLine();
    if (ImGui::Button(v.reverse?"Descending":"Ascending",{-1,0})) { v.reverse=!v.reverse; reset(); }
    if (b.dirty) b.filter(*data,favorites);
    ImGui::Separator();
    const int count=int(b.matches.size());
    text(muted,number(count)+" / "+number(int(rows.size()))+" entries    |    Click to lock or unlock");
    if (v.mode==2) {
        auto p=ImGui::GetCursorScreenPos();
        cell(p,0,.4f*full,amber,"Name");
        cell(p,.40f*full,.65f*full-.5f*s,amber,v.sort==browser::Location::selectedStat?v.field:"Category");
        cell(p,.65f*full,.83f*full,amber,"Weight");
        cell(p,.83f*full,full,amber,"Value");
        ImGui::Dummy({1,s});
    }
    ImGui::BeginChild("results",{0,0},0,ImGuiWindowFlags_AlwaysVerticalScrollbar);
    if (b.restore) { ImGui::SetScrollY(v.scroll); b.restore=false; }
    else v.scroll=ImGui::GetScrollY();
    if (!count) text(muted,"No matches. Try clearing filters.");
    const float available=ImGui::GetContentRegionAvail().x;
    const int columns=v.mode==2 ? 1 : std::max(1,int(available/((v.mode==1?8.f:15.f)*s)));
    const float width=std::floor(available/columns),height=(v.mode==1?5.4f:1.75f)*s;
    auto image=[&](const Item& item,ImVec2 p,float dx,float dy) {
        if (!item.width || !icons.texture()) return;
        const auto scale=std::min(dx/item.width,dy/item.height);
        const auto a=.5f*scale*item.width,c=.5f*scale*item.height;
        ImGui::GetWindowDrawList()->AddImage(reinterpret_cast<ImTextureID>(icons.texture()),
            {p.x-a,p.y-c},{p.x+a,p.y+c},{(item.x*50+2)/8192.f,(item.y*50+2)/4096.f},
            {((item.x+item.width)*50-2)/8192.f,((item.y+item.height)*50-2)/4096.f});
    };
    ImGuiListClipper clip;
    clip.Begin((count+columns-1)/columns,height+ImGui::GetStyle().ItemSpacing.y);
    while (clip.Step()) for (int line=clip.DisplayStart;line<clip.DisplayEnd;++line) {
        for (int col=0;col<columns && line*columns+col<count;++col) {
            if (col) ImGui::SameLine(0,0);
            const auto idx=b.matches[line*columns+col];
            const auto& r=rows[idx];
            const auto p=ImGui::GetCursorScreenPos();
            ImGui::PushID(idx);
            if (ImGui::InvisibleButton("entry",{width,height})) {
                auto next=v;
                next.locked=v.locked==idx ? -1 : idx;
                b.visit(next);
            }
            right_click(r.id,r.item.name);
            const bool over=ImGui::IsItemHovered();
            if (over && v.locked<0) b.hovered=idx;
            if (over || v.locked==idx || line%2)
                ImGui::GetWindowDrawList()->AddRectFilled(p,{p.x+width-1,p.y+height},
                    v.locked==idx?selected:over?hover:IM_COL32(70,80,74,45));
            const auto color=favorites.count(r.id)?amber:r.technical?muted:ink;
            if (v.mode==1) {
                image(r.item,{p.x+width*.5f,p.y+2*s},width-s,3.7f*s);
                cell({p.x,p.y+4*s},.2f*s,width-.2f*s,color,r.item.name);
            } else {
                auto label=ImVec2(p.x,p.y+.32f*s);
                thumbnail(icons,r.item,p,0,s,height);
                cell(label,2*s,v.mode==2?.4f*full-.5f*s:width-.2f*s,color,r.item.name);
                if (v.mode==2) {
                    const auto* stat=v.sort==browser::Location::selectedStat?v.matchingStat(r):nullptr;
                    cell(label,.40f*full,.65f*full-.5f*s,stat?ink:muted,stat?stat->display:r.category);
                    cell(label,.65f*full,.83f*full,ink,r.weight);
                    cell(label,.83f*full,width,ink,r.cost);
                }
            }
            ImGui::PopID();
        }
    }
    ImGui::EndChild();
    ImGui::EndChild();
    pane("inspection",left+middle,right);
    bool openChain=false;
    const int index=v.locked>=0?v.locked:b.hovered;
    if (index!=b.lastDetail) { ImGui::SetScrollY(0); b.lastDetail=index; }
    if (index<0) {
        title(heading,s,"Item details");
        ImGui::TextWrapped("Hover over an item to inspect it. Click to lock its details, then pin it to compare with other items in the same category.");
        if (b.pinned>=0) {
            inline_icon(icons,rows[b.pinned].item);
            ImGui::TextWrapped("Pinned: %s",rows[b.pinned].item.name.c_str());
        }
    } else {
        const auto& r=rows[index];
        ImGui::PushFont(heading,std::round(s*1.25f));
        ImGui::PushStyleColor(ImGuiCol_Text,amber);
        ImGui::TextWrapped("%s",r.item.name.c_str());
        ImGui::PopStyleColor();
        ImGui::PopFont();
        ImGui::BeginDisabled(!observing);
        if (ImGui::SmallButton("Find in stashes")) show_index(r.id);
        ImGui::EndDisabled();
        ImGui::SameLine();
        textWrapped(muted,r.id);
        ImGui::Separator();
        auto p=ImGui::GetCursorScreenPos();
        auto* draw=ImGui::GetWindowDrawList();
        const ImVec2 corner{p.x+6.2f*s,p.y+4.5f*s};
        draw->AddRectFilled(p,corner,IM_COL32(12,15,14,100));
        draw->AddRect(p,corner,rule);
        image(r.item,{p.x+3.1f*s,p.y+2.25f*s},5.8f*s,4.1f*s);
        ImGui::Dummy({6.4f*s,4.6f*s});
        right_click(r.id,r.item.name);
        ImGui::SameLine();
        ImGui::BeginGroup();
        text(green,r.category+(r.technical?" / Technical":""));
        text(ink,"Weight: "+(r.weight.empty()?"-":r.weight));
        text(ink,"Base value: "+(r.cost.empty()?"-":r.cost));
        if (r.item.width) text(muted,"Size: "+number(r.item.width)+" x "+number(r.item.height));
        ImGui::EndGroup();
        ImGui::BeginDisabled(!ready);
        const bool fav=favorites.count(r.id)!=0;
        if (ImGui::Button(fav?"Unfavorite":"Favorite")) {
            auto next=names_;
            if (fav) next.favoriteItems.erase(r.id); else next.favoriteItems.insert(r.id);
            if (save_settings(std::move(next),changes) && v.favorites) reset();
        }
        ImGui::EndDisabled();
        ImGui::SameLine();
        if (ImGui::Button(b.pinned==index?"Unpin":"Pin to compare")) {
            b.pinned=b.pinned==index?-1:index;
            v.locked=-1;
            b.hovered=index;
        }
        if (v.locked>=0) {
            ImGui::SameLine();
            if (ImGui::Button("Unlock")) { v.locked=-1; b.hovered=index; }
        }
        ImGui::SameLine();
        ImGui::BeginDisabled(!ready);
        if (ImGui::Button(names_.tracked.count(r.id)?"Tracked":"Track")) track({{r.id,1}},changes);
        ImGui::EndDisabled();
        const auto* base=b.pinned>=0 && b.pinned!=index ? &rows[b.pinned] : nullptr;
        if (base) {
            inline_icon(icons,base->item);
            textWrapped(ink,"Pinned: "+base->item.name);
            if (base->category!=r.category) { text(muted,"Choose the same category to compare."); base=nullptr; }
        }
        ImGui::Separator();
        auto section=[&](const std::string& name) {
            const auto pos=ImGui::GetCursorScreenPos();
            const float width=ImGui::GetContentRegionAvail().x, height=std::round(1.38f*s);
            draw->AddRectFilled(pos,{pos.x+width,pos.y+height},IM_COL32(91,86,59,80));
            draw->AddRectFilled(pos,{pos.x+std::ceil(.12f*s),pos.y+height},amber);
            cell({pos.x,pos.y+std::floor((height-ImGui::GetFontSize())*.5f)},.48f*s,width,amber,name);
            ImGui::Dummy({width,height});
        };
        int stripe=0;
        auto stat=[&](const std::string& label,const std::string& value,double delta,const std::string& unit,bool lower) {
            std::string change;
            if (base && std::abs(delta)>.00001) {
                char buffer[64];
                std::snprintf(buffer,sizeof buffer,"%+.10g",delta);
                change=unit==" kg" ? browser::weightText(delta,true) : buffer+unit;
            }
            const auto tint=(delta<0)==lower?green:IM_COL32(223,135,112,255);
            const float width=ImGui::GetContentRegionAvail().x;
            const float split=width*.48f, end=base?width*.76f:width;
            if (ImGui::CalcTextSize(label.c_str()).x>split-.7f*s ||
                ImGui::CalcTextSize(value.c_str()).x>end-split-.6f*s ||
                (!change.empty() && ImGui::CalcTextSize(change.c_str()).x>width-end-.6f*s)) {
                textWrapped(ink,label+": "+value);
                if (!change.empty()) textWrapped(tint,change);
                return;
            }
            const auto pos=ImGui::GetCursorScreenPos();
            if (stripe++%2==0)
                draw->AddRectFilled(pos,{pos.x+width,pos.y+ImGui::GetTextLineHeightWithSpacing()},IM_COL32(70,80,74,45));
            cell(pos,.3f*s,split,muted,label);
            cell(pos,split,end-.3f*s,ink,value,true);
            if (!change.empty()) cell(pos,end,width-.3f*s,tint,change,true);
            ImGui::Dummy({width,ImGui::GetTextLineHeight()});
        };
        if (base) {
            const auto pos=ImGui::GetCursorScreenPos();
            const float width=ImGui::GetContentRegionAvail().x;
            cell(pos,.3f*s,width*.48f,amber,"Comparison");
            cell(pos,width*.48f,width*.76f-.3f*s,amber,"Item",true);
            cell(pos,width*.76f,width-.3f*s,amber,"Change",true);
            ImGui::Dummy({width,ImGui::GetTextLineHeight()});
        }
        if (base && r.kg>=0 && base->kg>=0) stat("Weight",r.weight,r.kg-base->kg," kg",true);
        if (base && r.price>=0 && base->price>=0) stat("Value",r.cost,r.price-base->price,"",false);
        if (!r.useTimes.empty()) {
            section("Use: equipment lockout");
            text(muted,"Stock estimate at normal speed");
            for (const auto& [difficulty,duration]:r.useTimes) {
                std::string line=difficulty+": "+duration;
                if (base) for (const auto& [key,other]:base->useTimes)
                    if (key==difficulty && duration!=other) line+=" (pinned: "+other+")";
                ImGui::TextWrapped("%s",line.c_str());
            }
            ImGui::Separator();
        }
        if (!r.effectTime.empty()) {
            section("Stock effect");
            ImGui::TextWrapped("%s",r.effectTime.c_str());
            ImGui::Separator();
        }
        std::set<std::string> shown, listed;
        const browser::Stat* usedBy=nullptr;
        auto renderList=[&](const std::string& kind,const std::string& title) {
            struct Entry { std::string name; int idx=-1; };
            std::vector<Entry> entries;
            if (kind=="Attachment") {
                size_t li=0;
                for (const auto& a:r.stats) if (a.label==kind) {
                    int idx=-1;
                    while (li<r.lists.size() && r.lists[li].first!=kind) ++li;
                    if (li<r.lists.size()) {
                        auto it=data->ids.find(r.lists[li].second);
                        if (it!=data->ids.end() && rows[it->second].item.name==a.display) { idx=it->second; ++li; }
                    }
                    entries.push_back({a.display,idx});
                }
            } else {
                for (const auto& [k,id]:r.lists) if (k==kind) {
                    auto it=data->ids.find(id);
                    entries.push_back({it!=data->ids.end()?rows[it->second].item.name:id,
                                       it!=data->ids.end()?it->second:-1});
                }
            }
            if (entries.empty()) return false;
            section(title+"  ("+number(int(entries.size()))+")");
            const float height=std::round(1.75f*s);
            const int visible=std::min<int>(int(entries.size()),6);
            const float pad=std::ceil(.2f*s);
            ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding,ImVec2(pad,pad));
            ImGui::BeginChild(title.c_str(),{0,float(visible)*height+2*pad},ImGuiChildFlags_Borders);
            ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing,ImVec2(0,0));
            const float width=ImGui::GetContentRegionAvail().x;
            for (int i=0;i<int(entries.size());++i) {
                const auto& e=entries[i];
                const auto p=ImGui::GetCursorScreenPos();
                ImGui::PushID(e.idx>=0?e.idx:-1-i);
                const bool clicked=e.idx>=0 && ImGui::InvisibleButton("entry",{width,height});
                if (e.idx<0) ImGui::Dummy({width,height});
                const bool over=e.idx>=0 && ImGui::IsItemHovered();
                if (over || i%2==0)
                    ImGui::GetWindowDrawList()->AddRectFilled(p,{p.x+width-1,p.y+height},
                        over?hover:IM_COL32(70,80,74,45));
                const auto label=ImVec2(p.x,p.y+std::floor((height-ImGui::GetFontSize())*.5f));
                if (e.idx>=0) thumbnail(icons,rows[e.idx].item,p,0,s,height);
                cell(label,e.idx>=0?2*s:.2f*s,width-.2f*s,e.idx>=0?ink:muted,e.name);
                if (clicked) {
                    browser::Location next;
                    next.mode=v.mode;
                    next.locked=e.idx;
                    std::snprintf(next.query,sizeof next.query,"%s",rows[e.idx].id.c_str());
                    b.visit(next);
                }
                ImGui::PopID();
            }
            ImGui::PopStyleVar();
            ImGui::EndChild();
            ImGui::PopStyleVar();
            return true;
        };
        // Missing configuration fields are not zero-valued effects.
        const bool inventoryStats=r.inventoryStart>=0;
        if (r.inventoryStart>0) section("Game stats");
        for (int i=0;i<int(r.stats.size());++i) {
            if (i==r.inventoryStart) {
                if (i) ImGui::Separator();
                section("Inventory and value");
            }
            const auto& a=r.stats[i];
            if (base && a.label=="Slot") {
                for (const auto& old:base->stats)
                    if (old.label==a.label && old.display!=a.display)
                        text(muted,"Pinned slot: "+old.display);
            }
            double diff=0;
            if (base && a.numeric) {
                diff=inventoryStats ? 0 : a.value;
                for (const auto& old:base->stats)
                    if (a.label==old.label) diff=old.numeric && a.unit==old.unit ? a.value-old.value : 0;
            }
            if (a.label=="Used by") { usedBy=&a; shown.insert(a.label); continue; }
            if (a.label=="Ammunition" || a.label=="Attachment") {
                if (!listed.count(a.label)) {
                    listed.insert(a.label);
                    if (renderList(a.label,a.label=="Ammunition"?"Ammunition types":"Attachments")) {
                        shown.insert(a.label);
                        continue;
                    }
                    listed.erase(a.label);
                } else { shown.insert(a.label); continue; }
            }
            stat(a.label,a.display,diff,a.unit,a.lower);
            shown.insert(a.label);
        }
        if (base && !inventoryStats) for (const auto& old:base->stats)
            if (old.numeric && !shown.count(old.label)) stat(old.label,"0"+old.unit,-old.value,old.unit,old.lower);
        if (base || !r.stats.empty()) ImGui::Separator();
        ImGui::TextWrapped("%s",r.item.description.empty()?"No description available.":r.item.description.c_str());
        for (const auto& note:r.details) { ImGui::Spacing(); ImGui::TextWrapped("%s",note.c_str()); }
        if (!r.recipes.empty() && ImGui::Button("View full recipe chain",{-1,1.65f*s})) {
            b.chainRoot=index;
            b.routes=data->defaults;
            b.folded.clear();
            openChain=true;
        }
        renderList("Ingredients","Needed for Transmutation");
        renderList("Products","Used in Transmutation For");
        if (usedBy) {
            ImGui::Separator();
            if (!renderList("Used by","Used by")) {
                text(amber,usedBy->label);
                textWrapped(muted,usedBy->display);
            }
        }
    }
    ImGui::EndChild();
    const bool inspecting=b.chainRoot>=0 && observing;
    if (inspecting) request(now,false,b.planner.active && b.planner.options.unlocked);
    std::map<std::string,int> goals;
    recipeWindow(b,data,icons,s,heading,openChain || openTrackedPlan_,radius_,inspecting?now:0,ready,goals,openTrackedPlan_);
    openTrackedPlan_=false;
    if (inspecting && b.chainRoot<0) {
        b.chart={};
        request(0);
    }
    if (!goals.empty()) track(goals,changes);
    shopping(s,heading,status,changes,now,true);
    draw_index(s,heading,now);
    return true;
}

bool Panel::draw(uint64_t now, ImFont* face, ImFont* heading, const notes::Status& status, notes::Changes& changes, bool showArtifacts, bool showItems) {
    if (observing && !showItems) request(now,showArtifacts);
    auto next = showItems ? nullptr : read(now);
    if (!loaded_ && status.result.load()==notes::Result::Ready) {
        std::string bytes;
        uint32_t ticket = 0;
        loaded_ = status.initial.read(bytes,ticket) && names_.load(bytes);
        if (loaded_) dirty_=true;
    }
    if (next!=data_) {
        locks_.clear();
        search_.cancel();
        if (!next) plan_={};
        reorder_ = 0;
        review_.reset();
        overrides_.clear();
        clear_marks();
        selected_ = {};
        if (!next || !data_ || next->level!=data_->level ||
            (bag_ && (!next->positions.count(bag_) || next->identity(bag_)!=data_->identity(bag_) ||
                      next->distance(bag_)>radius_))) {
            select_bag(0);
            selected_ = {};
            keep_.clear();
        }
        data_ = std::move(next);
        dirty_ = true;
    }
    if ((!batch_ && left_.sort==Column::Keep) || (batch_ && left_.sort==Column::Bag)) {
        left_.sort = Column::Item;
        left_.reverse = false;
        dirty_ = true;
    }
    if (dirty_ && data_) {
        if (showArtifacts) {
            const bool recalculate=plan_.started, preview=plan_.preview;
            reset_artifacts();
            inspected_=-1;
            for (auto& t : targets_) t=std::min(t,data_->belt.limit*10000);
            if (recalculate) plan_.begin(targets_,wanted_,touched_,preview);
        }
        view_ = filter(*data_,radius_,bag_,left_.filter,right_.filter);
        sort_rows(false);
        sort_rows(true);
        auto rank = [&](int id) {
            auto it = names_.order.find(data_->identity(id));
            return it==names_.order.end() ? 1000001 : it->second;
        };
        if (!names_.order.empty()) std::stable_sort(view_.bags.begin(),view_.bags.end(),
            [&](int a,int b){return rank(a)<rank(b);});
        auto group = [&](auto& rows) {
            std::stable_sort(rows.begin(),rows.end(),[&](const Group& a,const Group& b) {
                return data_->items.at(a.section).category<data_->items.at(b.section).category;
            });
        };
        if (left_.grouped) group(view_.carried);
        if (right_.grouped) group(view_.stored);
        dirty_ = false;
    }
    if (showArtifacts && data_ && plan_.running()) {
        using Clock=std::chrono::steady_clock;
        const auto until=Clock::now()+std::chrono::microseconds(900);
        do {
            plan_.advance(256);
        } while (plan_.running() && Clock::now()<until);
    }
    if (showArtifacts && data_ && quality_ && !plan_.preview) {
        search_.seconds=quality_==1 ? 5 : quality_==2 ? 30 : 0;
        search_.update(plan_,now);
    }
    if (!indexVisible_ && !listVisible_ && !showItems && ImGui::IsKeyPressed(ImGuiKey_F24,false)) {
        if (!confirmation().empty()) confirm(false,now);
        else if (review_) review_.reset();
        else if (reorder_ || drag_.limit || !dial_.row.section.empty()) { cancel_drag(); ImGui::ClearActiveID(); }
        else if (ImGui::IsAnyItemActive()) ImGui::ClearActiveID();
        else if (marked_.size()>1 || allMarked_) { clear_marks(); selected_ = {}; }
        else return false;
    }
    drag_.target = -1;
    hovered_ = {};
    drag_.sameBag = false;
    drag_.releasedHere = false;
    if (drag_.limit && ImGui::IsMouseDragging(0)) drag_.moving = true;
    const auto display = ImGui::GetIO().DisplaySize;
    const float s = std::max(9.f,std::round(std::min(display.y/55,display.x/105)));
    const float w = display.x*960/1024, h = display.y*637/768;
    auto& style = ImGui::GetStyle();
    const auto saved = style;
    // The native PDA cursor draws over the panel. Reserve 40 PDA units
    // instead of ImGui's 24 px exclusion box; keep its edge-aware placement.
    style.MouseCursorScale = (40.f/24.f)*std::max(display.x/1024,display.y/768);
    for (auto [idx,color] : {std::pair{ImGuiCol_WindowBg,paper},{ImGuiCol_ChildBg,paper},
         {ImGuiCol_Text,ink},{ImGuiCol_TextDisabled,muted},{ImGuiCol_CheckMark,green},
         {ImGuiCol_Separator,rule},{ImGuiCol_Border,rule},{ImGuiCol_FrameBg,rail},
         {ImGuiCol_FrameBgHovered,hover},{ImGuiCol_FrameBgActive,hover},{ImGuiCol_Button,hover},
         {ImGuiCol_ButtonHovered,rule},{ImGuiCol_ButtonActive,selected},{ImGuiCol_Header,selected},
         {ImGuiCol_HeaderHovered,hover},{ImGuiCol_HeaderActive,rule},{ImGuiCol_SliderGrab,rule},
         {ImGuiCol_SliderGrabActive,rule},{ImGuiCol_PopupBg,rail},
         {ImGuiCol_ScrollbarBg,rail},{ImGuiCol_ScrollbarGrab,rule},{ImGuiCol_ScrollbarGrabHovered,muted},
         {ImGuiCol_ScrollbarGrabActive,amber}})
        style.Colors[idx] = ImGui::ColorConvertU32ToFloat4(color);
    style.WindowPadding = {.65f*s,.48f*s};
    style.ItemSpacing = {.30f*s,.18f*s};
    style.FramePadding = {.24f*s,.15f*s};
    style.ScrollbarSize = .56f*s;
    style.WindowBorderSize = 0;
    ImGui::PushFont(face,s);
    // Keep filters and route previews in sync with the digits on screen.
    ImGui::PushItemFlag(ImGuiItemFlags_LiveEditOnInputScalar,true);
    ImGui::SetNextWindowPos({display.x*32/1024,display.y*85/768});
    ImGui::SetNextWindowSize({w,h});
    // Cover the previous native page, including its captions and map.
    ImGui::SetNextWindowBgAlpha(1.f);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding,ImVec2(0,0));
    ImGui::Begin(showItems ? "##Items" : "##Stashes",nullptr,plain);
    ImGui::PopStyleVar();
    icons.background(w,h);
    ImGui::PushStyleColor(ImGuiCol_ChildBg,IM_COL32(0,0,0,0));
    if (showItems) {
        const bool keep=items(w,h,s,heading,status,changes,now);
        menu();
        ImGui::PopStyleColor();
        ImGui::End();
        ImGui::PopItemFlag();
        ImGui::PopFont();
        style=saved;
        return keep;
    }
    if (!observing) {
        text(amber,"Stashes unavailable: the game inventory reader could not be verified.");
    } else if (!data_) {
        text(amber,"Waiting for a current inventory from the actor...");
        text(muted,"If unavailable, close the PDA and try again during normal gameplay.");
    }
    else for (int i : {0,2,1}) {
        // Resolve both drop columns before drawing the center's destination hint.
        const float column = std::floor(w/3);
        const float x = i*column, width = i==2 ? w-x : column;
        icons.pane(x,width,h,s);
        ImGui::SetCursorPos({x,0});
        ImGui::BeginChild(i==0 ? "pack" : i==1 ? "area" : "stored",{i==2 ? 0.f : column,0},
                          ImGuiChildFlags_AlwaysUseWindowPadding,plain);
        if (showArtifacts) artifacts(i,s,heading,now,status,changes);
        else if (i==1) center(s,heading,status,changes);
        else inventory(i==2,s,heading);
        if (i!=1 && drag_.moving && (i==0)==selected_.take) {
            const auto pos = ImGui::GetWindowPos(), size = ImGui::GetWindowSize();
            drop_target(i ? resolve_drop() : 0,pos.x,pos.y,size.x,size.y);
        }
        ImGui::EndChild();
    }
    shopping(s,heading,status,changes,now,false);
    draw_index(s,heading,now);
    menu();
    finish_drag();
    finish_dial(now);
    constexpr auto storagePopup = "Special storage###specialStorage";
    const auto changesText = confirmation();
    if (!changesText.empty() && !ImGui::IsPopupOpen(storagePopup)) ImGui::OpenPopup(storagePopup);
    ImGui::SetNextWindowSize({std::min(w*.94f,47*s),16*s});
    if (ImGui::BeginPopupModal(storagePopup,nullptr,plain)) {
        text(amber,"This entire transfer cannot be undone. It clears undo history.");
        ImGui::BeginChild("effects",{0,-2.1f*s});
        ImGui::TextWrapped("%s",changesText.c_str());
        ImGui::EndChild();
        const bool accept = ImGui::Button("Confirm transfer");
        ImGui::SameLine();
        if (ImGui::Button("Cancel") || accept || changesText.empty()) {
            confirm(accept,now);
            ImGui::CloseCurrentPopup();
        }
        ImGui::EndPopup();
    }
    ImGui::PopStyleColor();
    ImGui::End();
    ImGui::PopItemFlag();
    ImGui::PopFont();
    style = saved;
    return true;
}
} // namespace stash
