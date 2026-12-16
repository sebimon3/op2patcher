#include "stash_panel.h"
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
void cell(ImVec2 pos, float l, float r, ImU32 col, const std::string& label, bool right = false) {
    auto* d = ImGui::GetWindowDrawList();
    d->PushClipRect({pos.x+l,pos.y},{pos.x+r,pos.y+ImGui::GetFontSize()*1.25f},true);
    d->AddText({pos.x+(right ? r-ImGui::CalcTextSize(label.c_str()).x : l),pos.y},col,label.c_str());
    d->PopClipRect();
}
} // namespace

void Panel::close() {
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
                    std::snprintf(weight,sizeof weight,"%.3f kg per %s",item.grams*.001,item.unit>1 ? "full box" : "item");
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
    const bool enabled = !entries.empty() && !dirty_ && !drag_.limit && !review_;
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
        cell(p,w*.26f,w*.82f,ink,entry->order.size()==1 ? item(first) :
             number(int(entry->order.size()))+" lots   /   "+entry->names.at(first.section)+" ...");
        cell(p,w*.82f,w,amber,"x"+number(count),true);
        if (ImGui::IsItemHovered()) {
            ImGui::BeginTooltip();
            for (auto& m : entry->order)
                text(ink,routeText(m)+"    "+item(m)+"    x"+number(m.count));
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
    if (ImGui::Selectable(("All rucksacks    /    "+number(int(view_.bags.size()))).c_str(),!bag_)) select_bag(0);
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
    auto reset=[&]{search_.cancel(); p.reset(*data_,radius_,pool_,excluded);};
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
        const auto left=thumbnail(icons,item,pos,start,s,1.35f*s);
        cell(pos,left,width-4*s,a.usable ? ink : muted,item.name);
        cell(pos,width-4*s,width,a.bag==-2 ? amber : green,
            a.bag==-2 ? (belt.recipes.count(a.section) ? "Craft" : "Find") :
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
                pool_=mode; reset(); inspected_=-1;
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
            for (int i=0;i<p.best.used;i++) {
                ImGui::PushID(i);
                row(p.best.picks[i]);
                ImGui::PopID();
            }
            const auto order=p.missing();
            ImGui::BeginDisabled(busy || order.empty());
            if (ImGui::Button(("Retrieve missing ("+number(p.best.fetch)+")").c_str()))
                submit(data_,order,radius_,now);
            ImGui::EndDisabled();
            ImGui::TextWrapped("Retrieves only real bag items. Craft and Find are estimates. Arrange your belt manually.");
        }
        ImGui::TextWrapped("%s",stash::status().c_str());
        if (inspected_>=0) {
            const auto& key=p.available[inspected_].section;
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

bool Panel::draw(uint64_t now, ImFont* face, ImFont* heading, const notes::Status& status, notes::Changes& changes, bool showArtifacts) {
    if (observing) request(now,showArtifacts);
    auto next = read(now);
    if (!loaded_ && status.result.load()==notes::Result::Ready) {
        std::string bytes;
        uint32_t ticket = 0;
        loaded_ = status.initial.read(bytes,ticket) && names_.load(bytes);
        if (loaded_) dirty_=true;
    }
    if (next!=data_) {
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
            search_.cancel();
            plan_.reset(*data_,radius_,pool_,names_.excludedArtifacts);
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
    if (ImGui::IsKeyPressed(ImGuiKey_F24,false)) {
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
    ImGui::Begin("##Stashes",nullptr,plain);
    ImGui::PopStyleVar();
    icons.background(w,h);
    ImGui::PushStyleColor(ImGuiCol_ChildBg,IM_COL32(0,0,0,0));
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
