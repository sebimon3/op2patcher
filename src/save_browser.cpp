#include "save_browser.h"
#include "save_state.h"
#include "save_level.h"
#include "save_history.h"
#include <windows.h>
#include <d3d9.h>
#include <imgui.h>
#include <imgui_internal.h>
#include <cstdio>
#include <algorithm>
#include <future>
#include <optional>

namespace saves {
namespace {
namespace fs=std::filesystem;
IDirect3DTexture9* image=nullptr;

void upload(IDirect3DDevice9* device,const Bytes& data) {
    if (data.size()!=128+640*480/2 || memcmp(data.data(),"DDS ",4) ||
        memcmp(data.data()+84,"DXT1",4)) return;
    DWORD h,w;
    memcpy(&h,data.data()+12,4); memcpy(&w,data.data()+16,4);
    if (h!=480 || w!=640 || FAILED(device->CreateTexture(w,h,1,0,D3DFMT_DXT1,
                                                         D3DPOOL_MANAGED,&image,nullptr))) return;
    D3DLOCKED_RECT lock{};
    if (FAILED(image->LockRect(0,&lock,nullptr,0))) { release_preview(); return; }
    for (int i=0;i<120;++i)
        memcpy(static_cast<unsigned char*>(lock.pBits)+i*lock.Pitch,data.data()+128+i*1280,1280);
    if (FAILED(image->UnlockRect(0))) release_preview();
}

struct Detail {
    State state;
    std::string name, reason;
    Bytes screenshot;
    std::map<std::string,std::string> itemNames;
    std::map<std::string,std::string> titles;
};
Detail inspect(const game_paths::SaveList& list,size_t index) {
    Detail detail;
    const auto& file=list.files.at(index);
    auto path=fs::path(list.folder)/file.name;
    detail.name=path.filename().u8string();
    detail.reason=list.preview(index).reason;
    uint64_t stamp=0;
    auto bytes=observe(path,limit,stamp);
    if (stamp!=file.modified) bytes.clear();
    detail.state=decode(bytes,true);
    if (bytes.empty()) detail.reason="Unavailable, being written or changed. Refresh to try again.";
    else if (detail.state.digest.empty()) detail.reason="Incomplete or unsupported save. Cannot inspect or launch.";
    else {
        std::set<std::string> sections;
        for (const auto& [section,count]:detail.state.inventory) sections.insert(section);
        const auto gameRoot=fs::path(list.folder).parent_path().parent_path();
        detail.itemNames=localized_items(gameRoot,sections);
        std::set<std::string> keys;
        for (auto& q:detail.state.quests) keys.insert(q.title);
        detail.titles=localized_titles(gameRoot,keys);
        detail.screenshot=observe(path.replace_extension(L".dds"),153728,stamp);
    }
    return detail;
}

struct Row { std::string id,name; int before,after; };
void archive(const std::string& folder) {
    static std::vector<history::Entry> versions;
    struct Listing { std::vector<history::Entry> entries; bool skipped=false; };
    static std::future<Listing> request;
    static std::future<std::string> exporting;
    static std::string destination;
    static std::string message;
    static int selected=-1;
    auto refresh=[&] {
        versions.clear(); selected=-1; message.clear(); destination.clear();
        request=std::async(std::launch::async,[folder] {
            Listing result;
            result.entries=history::list(folder,&result.skipped);
            return result;
        });
    };
    ImGui::SameLine();
    ImGui::BeginDisabled(request.valid() || exporting.valid());
    bool open=ImGui::Button("Quicksave slots");
    ImGui::EndDisabled();
    try {
        if (request.valid() && request.wait_for(std::chrono::seconds(0))==std::future_status::ready) {
            auto result=request.get();
            versions=std::move(result.entries);
            if (result.skipped) message="Damaged quicksaves were skipped and kept on disk.";
        }
        if (exporting.valid() && exporting.wait_for(std::chrono::seconds(0))==std::future_status::ready)
            destination=exporting.get(),message="Verified recovery copy: "+destination;
        if (open) { ImGui::OpenPopup("Quicksave slots"); refresh(); }
    } catch (...) { message="Unable to read or export history. Check archive integrity and disk space."; }
    auto screen=ImGui::GetIO().DisplaySize;
    ImGui::SetNextWindowSize({std::min(850.f,screen.x-30),std::min(600.f,screen.y-30)});
    if (!ImGui::BeginPopupModal("Quicksave slots",nullptr,ImGuiWindowFlags_NoResize)) return;
    ImGui::TextWrapped("Enable in Others. Use Shift + Quickload in play to load older quicksave slots. Export makes a separate copy outside the game.");
    float line=ImGui::GetFrameHeightWithSpacing();
    ImGui::BeginChild("versions",{0,std::max(64.f,ImGui::GetContentRegionAvail().y-4*line)},ImGuiChildFlags_Borders);
    if (request.valid()) ImGui::TextUnformatted("Reading history...");
    else if (versions.empty() && message.empty()) ImGui::TextDisabled("No archived versions for this installation.");
    for (int i=0;i<int(versions.size());++i) {
        const auto& v=versions[i];
        FILETIME utc{DWORD(v.modified),DWORD(v.modified>>32)},local{};
        SYSTEMTIME date{};
        FileTimeToLocalFileTime(&utc,&local);
        FileTimeToSystemTime(&local,&date);
        char prefix[64];
        std::snprintf(prefix,sizeof prefix,"%04d-%02d-%02d %02d:%02d:%02d  %5.1f MiB  %s  ",
            date.wYear,date.wMonth,date.wDay,date.wHour,date.wMinute,date.wSecond,v.size/1048576.,
            v.screenshot?"DDS":"   ");
        ImGui::PushID(i);
        auto pos=ImGui::GetCursorScreenPos();
        if (ImGui::Selectable("##version",i==selected)) selected=i;
        auto text=prefix+fs::path(v.name).u8string();
        ImGui::GetWindowDrawList()->AddText(pos,ImGui::GetColorU32(ImGuiCol_Text),text.c_str());
        ImGui::SetItemTooltip("%s\nSHA-256: %s",text.c_str(),v.digest.c_str());
        ImGui::PopID();
    }
    ImGui::EndChild();
    ImGui::BeginDisabled(exporting.valid() || request.valid());
    if (ImGui::Button("Close")) ImGui::CloseCurrentPopup();
    ImGui::SameLine();
    ImGui::BeginDisabled(selected<0);
    if (ImGui::Button("Verify and export copy")) {
        try {
            destination.clear(); message="Verifying...";
            exporting=std::async(std::launch::async,history::recover,versions.at(selected));
        } catch (...) { message="Could not start export."; }
    }
    ImGui::EndDisabled();
    ImGui::EndDisabled();
    if (!destination.empty()) {
        ImGui::SameLine();
        if (ImGui::Button("Copy folder path")) ImGui::SetClipboardText(destination.c_str());
    }
    if (!message.empty()) ImGui::TextWrapped("%s",message.c_str());
    ImGui::EndPopup();
}

struct Browser {
    std::string folder,error;
    game_paths::SaveList list;
    size_t index=0;
    uint64_t generation=0,started=0;
    bool reload=false,pending=false;
    std::future<game_paths::SaveList> listing;
    std::future<Detail> worker;
    std::optional<Detail> current,base;
    std::vector<Row> inventory;
    std::vector<Row> tasks;
    bool showTasks=false;
    char search[128]{},filter[128]{};

    void choose(size_t next) {
        ++generation;
        index=next;
        current.reset();
        error.clear();
        release_preview();
        pending=index<list.files.size();
    }
    void refresh(const std::string& path) {
        folder=path; list={}; base.reset(); choose(0);
        reload=true;
    }
    void compare() {
        inventory.clear();
        tasks.clear();
        if (!current) return;
        const auto& b=current->state;
        const State empty;
        const auto& a=base ? base->state : empty;
        auto name=[&](const std::string& id) {
            auto found=current->itemNames.find(id);
            if (found!=current->itemNames.end()) return found->second;
            if (base) {
                found=base->itemNames.find(id);
                if (found!=base->itemNames.end()) return found->second;
            }
            return id;
        };
        for (auto& [key,count]:b.inventory) {
            int old=a.inventory.count(key) ? a.inventory.at(key) : 0;
            if (old!=count) inventory.push_back({key,name(key),old,count});
        }
        for (auto& [key,count]:a.inventory)
            if (!b.inventory.count(key)) inventory.push_back({key,name(key),count,0});
        // Repeatable tasks can have multiple saved occurrences with one ID.
        std::map<std::string,std::vector<int>> prior;
        for (auto& q:a.quests) prior[q.id].push_back(int(q.status));
        std::map<std::string,size_t> occurrence;
        for (auto& q:b.quests) {
            auto& states=prior[q.id];
            size_t i=occurrence[q.id]++;
            int before=i<states.size()?states[i]:-1;
            auto title=current->titles.find(q.title);
            if (title!=current->titles.end() && before!=int(q.status))
                tasks.push_back({q.id,title->second,before,int(q.status)});
        }
        if (base) {
            occurrence.clear();
            std::map<std::string,size_t> counts;
            for (auto& q:b.quests) ++counts[q.id];
            for (auto& q:a.quests) {
                auto title=base->titles.find(q.title);
                if (occurrence[q.id]++>=counts[q.id] && title!=base->titles.end())
                    tasks.push_back({q.id,title->second,int(q.status),-1});
            }
        }
        std::stable_sort(tasks.begin(),tasks.end(),[](auto& x,auto& y){
            return (x.after==1)>(y.after==1);
        });
    }
    // At most one read in flight. Changing selection only replaces the pending request.
    void tick(IDirect3DDevice9* device) {
        try {
            if (listing.valid()) {
                if (listing.wait_for(std::chrono::seconds(0))!=std::future_status::ready) return;
                auto result=listing.get();
                if (generation==started) { list=std::move(result); choose(0); }
            }
            if (worker.valid()) {
                if (worker.wait_for(std::chrono::seconds(0))!=std::future_status::ready) return;
                auto detail=worker.get();
                if (generation==started) {
                    current=std::move(detail);
                    upload(device,current->screenshot);
                    current->screenshot.clear();
                    compare();
                }
            }
            started=generation;
            if (reload) {
                reload=false;
                listing=std::async(std::launch::async,game_paths::startup_saves,folder);
            } else if (pending) {
                pending=false;
                worker=std::async(std::launch::async,inspect,list,index);
            }
        } catch (...) { error="Could not read saves. Try Refresh."; current.reset(); }
    }
    void details() {
        if (!error.empty()) { ImGui::TextWrapped("%s",error.c_str()); return; }
        if (!current) {
            ImGui::TextWrapped("%s",list.reason.empty() ? "Reading..." : list.reason.c_str());
            return;
        }
        auto& s=current->state;
        ImGui::TextWrapped("%s",current->name.c_str());
        if (!current->reason.empty()) ImGui::TextWrapped("%s",current->reason.c_str());
        if (s.digest.empty()) return;
        ImGui::Text("%s   %s",level(s.graph),s.time.c_str());
        ImGui::SetItemTooltip("Game time and stock map (graph %u)\nSHA-256: %s",s.graph,s.digest.c_str());
        if (base) {
            ImGui::TextWrapped("From: %s  /  %s  %s",base->name.c_str(),
                               level(base->state.graph),base->state.time.c_str());
        } else {
            if (image) {
                float w=std::min(ImGui::GetContentRegionAvail().x,ImGui::GetWindowHeight()*.49f);
                ImGui::Image(reinterpret_cast<ImTextureID>(image),{w,.75f*w});
                ImGui::SetItemTooltip("Matching filename only. The screenshot may be older than the save.");
            } else ImGui::TextDisabled("No supported screenshot");
            ImGui::Text("%u world objects",s.objects);
        }
        if (ImGui::RadioButton("Inventory",!showTasks)) { showTasks=false; filter[0]=0; }
        ImGui::SameLine();
        if (ImGui::RadioButton("Quests",showTasks)) { showTasks=true; filter[0]=0; }
        if (showTasks) {
            ImGui::TextWrapped("Saved quests with available in-game titles. Active quests first.");
            ImGui::SetNextItemWidth(-1);
            ImGui::InputTextWithHint("##quests","Filter quest names",filter,sizeof filter);
            ImGui::BeginChild("quests",{0,std::max(100.f,ImGui::GetContentRegionAvail().y)});
            if (s.quests.empty() || (base && base->state.quests.empty()))
                ImGui::TextDisabled("Quest records unavailable");
            else if (tasks.empty()) ImGui::TextDisabled("%s",base?"No named changes":"No titles available");
            else for (auto& row:tasks) {
                if (*filter && !ImStristr(row.name.c_str(),nullptr,filter,nullptr)) continue;
                auto label=[](int v){return v<0?"Absent":v==1?"Active":v==2?"Completed":"Failed";};
                if (base) ImGui::TextDisabled("%s -> %s",label(row.before),label(row.after));
                else ImGui::TextDisabled("%s",label(row.after));
                ImGui::TextWrapped("%s",row.name.c_str());
                ImGui::Separator();
            }
            ImGui::EndChild();
            return;
        }
        ImGui::TextWrapped("Directly owned objects, including equipped items. Boxes count as one.");
        ImGui::SetNextItemWidth(-1);
        ImGui::InputTextWithHint("##filter","Filter item names",filter,sizeof filter);
        const auto& rows=inventory;
        if (rows.empty()) ImGui::TextDisabled("%s",base ? "No changes" : "No entries");
        ImGui::BeginChild("rows",{0,std::max(100.f,ImGui::GetContentRegionAvail().y)});
        for (auto& row:rows) {
            if (*filter && !ImStristr(row.name.c_str(),nullptr,filter,nullptr)) continue;
            ImGui::PushID(row.id.c_str());
            if (base) {
                int diff=row.after-row.before;
                auto color=diff>0 ? ImVec4(.6f,.87f,.52f,1) : ImVec4(1,.6f,.48f,1);
                ImGui::TextColored(color,"%+d",diff);
                ImGui::SetItemTooltip("%d -> %d",row.before,row.after);
                ImGui::SameLine(92);
            } else { ImGui::Text("%d",row.after); ImGui::SameLine(72); }
            ImGui::TextUnformatted(row.name.c_str());
            ImGui::PopID();
        }
        ImGui::EndChild();
    }
};
}

void release_preview() {
    if (image) image->Release();
    image=nullptr;
}

void browser(IDirect3DDevice9* device,const std::string& workingDir,bool attached,Launch launch) {
    static Browser ui;
    if (!ImGui::IsPopupOpen("Saved games")) { release_preview(); return; }
    const auto size=ImGui::GetIO().DisplaySize;
    ImGui::SetNextWindowSize({std::min(1240.f,size.x-20),std::min(850.f,size.y-20)});
    if (!ImGui::BeginPopupModal("Saved games",nullptr,ImGuiWindowFlags_NoResize|ImGuiWindowFlags_NoMove)) return;
    if (ImGui::IsWindowAppearing() || workingDir!=ui.folder) ui.refresh(workingDir);
    ui.tick(device);
    float width=ImGui::GetContentRegionAvail().x;
    float height=ImGui::GetContentRegionAvail().y-ImGui::GetFrameHeightWithSpacing();
    ImGui::BeginChild("files",{width*.39f,height},ImGuiChildFlags_Borders);
    if (ImGui::Button("Refresh")) ui.refresh(workingDir);
    ImGui::SameLine(); ImGui::Text("%zu saves",ui.list.files.size());
    ImGui::SetNextItemWidth(-1);
    ImGui::InputTextWithHint("##search","Search saves",ui.search,sizeof ui.search);
    ImGui::BeginChild("names");
    for (size_t i=0;i<ui.list.files.size();++i) {
        const auto& file=ui.list.files[i];
        auto name=fs::path(file.name).stem().u8string();
        if (*ui.search && !ImStristr(name.c_str(),nullptr,ui.search,nullptr)) continue;
        FILETIME utc{DWORD(file.modified),DWORD(file.modified>>32)},local{};
        SYSTEMTIME date{};
        FileTimeToLocalFileTime(&utc,&local);
        FileTimeToSystemTime(&local,&date);
        ImGui::PushID(int(i));
        auto pos=ImGui::GetCursorScreenPos();
        float line=ImGui::GetTextLineHeightWithSpacing();
        if (ImGui::Selectable("##save",i==ui.index,0,{0,line*2})) ui.choose(i);
        ImGui::SetItemTooltip("%s",name.c_str());
        auto draw=ImGui::GetWindowDrawList();
        draw->AddText(pos,ImGui::GetColorU32(ImGuiCol_Text),name.c_str());
        char stamp[48];
        std::snprintf(stamp,sizeof stamp,"%04d-%02d-%02d  %02d:%02d",date.wYear,date.wMonth,date.wDay,date.wHour,date.wMinute);
        draw->AddText({pos.x,pos.y+line},ImGui::GetColorU32(ImGuiCol_TextDisabled),stamp);
        ImGui::PopID();
    }
    ImGui::EndChild(); ImGui::EndChild();
    ImGui::SameLine();
    ImGui::BeginChild("inspection",{0,height},ImGuiChildFlags_Borders);
    ui.details();
    ImGui::EndChild();
    if (ImGui::Button("Close") || (!ImGui::IsPopupOpen("Quicksave slots") && ImGui::IsKeyPressed(ImGuiKey_Escape))) ImGui::CloseCurrentPopup();
    ImGui::SameLine();
    ImGui::BeginDisabled(!ui.base && (!ui.current || ui.current->state.digest.empty()));
    if (ImGui::Button(ui.base ? "End comparison" : "Compare from here")) {
        if (ui.base) ui.base.reset(); else ui.base=ui.current;
        ui.compare();
    }
    ImGui::SetItemTooltip("Pin this snapshot, then select another save to see changes.");
    ImGui::EndDisabled();
    ImGui::SameLine();
    ImGui::BeginDisabled(attached || !ui.current || !ui.current->reason.empty());
    if (ImGui::Button("Launch selected")) {
        auto file=ui.list.files[ui.index];
        file.newest=false;
        auto path=fs::path(ui.list.folder)/file.name;
        if (hash(read(path,limit,file.modified))!=ui.current->state.digest)
            ui.current->reason="Save changed or is in use. Refresh before launching.";
        else { ImGui::CloseCurrentPopup(); launch(file); }
    }
    ImGui::EndDisabled();
    archive(workingDir);
    ImGui::EndPopup();
}
}
