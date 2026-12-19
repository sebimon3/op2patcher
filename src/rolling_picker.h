#pragma once
#include "rolling_channel.h"
#include "rolling_receive.h"
#include <d3d9.h>
#include <imgui.h>
#include <algorithm>

namespace rolling {
class Picker {
    List list_{};
    IDirect3DTexture9* images_[capacity]{};
    uint32_t request_=0;
    int selected_=0;
    bool enter_=false;
    uint32_t serial_=0;
    uint64_t waiting_=0;
    Profile profile_{};
    const char* message_=nullptr;
    void upload(IDirect3DDevice9& device) {
        for (unsigned i=0;i<list_.count;++i) {
            if (!list_.rows[i].image) continue;
            auto& p=images_[i];
            if (FAILED(device.CreateTexture(160,120,1,D3DUSAGE_DYNAMIC,D3DFMT_DXT1,
                                            D3DPOOL_DEFAULT,&p,nullptr))) continue;
            D3DLOCKED_RECT lock{};
            if (SUCCEEDED(p->LockRect(0,&lock,nullptr,D3DLOCK_DISCARD))) {
                for (int j=0;j<30;++j)
                    memcpy(static_cast<unsigned char*>(lock.pBits)+j*lock.Pitch,
                           list_.rows[i].blocks+j*320,320);
                if (SUCCEEDED(p->UnlockRect(0))) continue;
            }
            p->Release(); p=nullptr;
        }
    }
public:
    bool active=false;
    Bytes queued;
    bool same_profile(const Profile& profile) const {
        return !strncmp(profile.name,profile_.name,sizeof profile.name);
    }
    void failed() {
        waiting_=0;
        message_="Load unavailable. Check the current game and try again.";
    }
    void transfer(int choice,const Status& status,Requests& requests,uint64_t now) {
        if (choice>=0 && unsigned(choice)<list_.count && !waiting_) {
            if (!++serial_) ++serial_;
            selected_=choice;
            waiting_=now;
            requests.select.publish({request_,unsigned(choice),serial_});
            message_="Verifying selected quicksave...";
        }
        if (!waiting_ || !queued.empty()) return;
        Offer offer;
        uint32_t ticket=0;
        if (now-waiting_>15000) { failed(); return; }
        if (!status.offer.read(offer,ticket) || offer.selection.request!=request_ ||
            offer.selection.index!=unsigned(selected_) || offer.selection.serial!=serial_) return;
        queued=receive(offer,list_.rows[selected_]);
        if (queued.empty()) failed();
    }
    void close() {
        if (!active) return;
        for (auto& p:images_) if (p) { p->Release(); p=nullptr; }
        active=enter_=false;
        waiting_=0;
        message_=nullptr;
        Bytes{}.swap(queued);
        selected_=0;
        list_={};
    }
    void open(Requests& requests,Profile profile) {
        close();
        if (!++request_) ++request_;
        active=true;
        profile.request=request_;
        profile_=profile;
        requests.refresh.publish(profile);
    }
    void key(unsigned scan) {
        if (!list_.count || waiting_) return;
        if (scan==0xc8) selected_=std::max(0,selected_-1);
        if (scan==0xd0) selected_=std::min(int(list_.count)-1,selected_+1);
        if (scan>=2 && scan<2+list_.count) selected_=int(scan)-2;
        if (scan==0x1c || scan==0x9c) enter_=true;
    }
    bool draw(IDirect3DDevice9& device,const Status& status,int& choice) {
        if (!list_.request) {
            uint32_t ticket=0;
            List next;
            if (status.list.read(next,ticket) && next.request==request_ && next.count<=capacity) {
                list_=next;
                upload(device);
            }
        }
        const auto display=ImGui::GetIO().DisplaySize;
        const auto s=std::min(display.y/46.f,display.x/62.f);
        ImGui::SetNextWindowPos({display.x*.5f,display.y*.5f},ImGuiCond_Always,{.5f,.5f});
        ImGui::SetNextWindowSize({41*s,39*s});
        ImGui::PushFont(nullptr,s);
        ImGui::Begin("##quicksaves",nullptr,ImGuiWindowFlags_NoDecoration|ImGuiWindowFlags_NoSavedSettings|ImGuiWindowFlags_NoMove);
        ImGui::TextUnformatted("Quicksaves");
        ImGui::TextColored({.85f,.78f,.72f,1},"Select with Up / Down or 1-5. Enter loads, Esc cancels.");
        ImGui::Separator();
        if (!list_.request) ImGui::TextDisabled("Reading quicksaves...");
        else if (list_.failed) ImGui::TextWrapped(list_.count ?
            "Some quicksaves could not be verified and were skipped." :
            "Could not verify the quicksaves for this profile.");
        else if (!list_.count) ImGui::TextDisabled("No quicksaves captured for this profile yet.");
        FILETIME ft; GetSystemTimeAsFileTime(&ft);
        const uint64_t now=(uint64_t(ft.dwHighDateTime)<<32)|ft.dwLowDateTime;
        ImGui::BeginDisabled(waiting_!=0);
        for (unsigned i=0;i<list_.count;++i) {
            auto& r=list_.rows[i];
            auto p=ImGui::GetCursorScreenPos();
            ImGui::PushID(int(i));
            if (ImGui::Selectable("##slot",selected_==int(i),ImGuiSelectableFlags_AllowDoubleClick,{0,6*s})) {
                selected_=int(i);
                if (ImGui::IsMouseDoubleClicked(0)) enter_=true;
            }
            auto d=ImGui::GetWindowDrawList();
            if (images_[i]) d->AddImage(reinterpret_cast<ImTextureID>(images_[i]),p,{p.x+8*s,p.y+6*s});
            char text[192];
            snprintf(text,sizeof text,"%u   %s%s",i+1,r.level,i?"":"   /   Latest");
            d->AddText({p.x+9*s,p.y+s},ImGui::GetColorU32(ImGuiCol_Text),text);
            auto age=(now-std::min(now,r.modified))/10000000;
            snprintf(text,sizeof text,"%s   /   %llu %s ago",r.time,
                age>=86400?age/86400:age>=3600?age/3600:age>=60?age/60:age,
                age>=86400?"d":age>=3600?"h":age>=60?"min":"sec");
            d->AddText({p.x+9*s,p.y+3.3f*s},IM_COL32(234,216,197,255),text);
            ImGui::PopID();
        }
        ImGui::EndDisabled();
        ImGui::Separator();
        bool cancel=ImGui::Button("Cancel");
        ImGui::SameLine();
        ImGui::BeginDisabled(!list_.count || waiting_);
        if ((ImGui::Button("Load selected") || enter_) && list_.count) choice=selected_;
        enter_=false;
        ImGui::EndDisabled();
        if (message_) ImGui::TextUnformatted(message_);
        ImGui::End();
        ImGui::PopFont();
        return !cancel;
    }
};
}
