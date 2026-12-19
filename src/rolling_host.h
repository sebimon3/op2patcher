#pragma once
#include "rolling_channel.h"
#include "save_history.h"
#include "save_state.h"
#include "save_level.h"
#include <windows.h>
#include <bcrypt.h>
#include <algorithm>

namespace rolling {
struct Batch {
    List list;
    std::vector<history::Entry> entries;
};
inline Batch read_slots(const std::string& folder,Profile profile) {
    Batch batch;
    batch.list.request=profile.request;
    try {
        profile.name[63]=0;
        wchar_t name[64]{};
        if (!MultiByteToWideChar(CP_ACP,MB_ERR_INVALID_CHARS,profile.name,-1,name,64))
            throw std::runtime_error("Profile encoding");
        auto expected=std::wstring(name)+L"_quicksave.sav";
        auto entries=history::list(folder,&batch.list.failed,expected);
        for (auto& entry:entries) {
            if (_wcsicmp(entry.name.c_str(),expected.c_str())) continue;
            saves::Bytes dds;
            saves::Bytes bytes;
            try { bytes=history::snapshot(entry,dds); }
            catch (const std::runtime_error&) { batch.list.failed=true; continue; }
            auto state=saves::decode(bytes);
            if (state.digest.empty() || state.digest!=entry.digest) { batch.list.failed=true; continue; }
            auto& row=batch.list.rows[batch.list.count];
            memcpy(row.digest,entry.digest.data(),sizeof row.digest);
            row.modified=entry.modified;
            snprintf(row.level,sizeof row.level,"%s",saves::level(state.graph));
            snprintf(row.time,sizeof row.time,"%s",state.time.c_str());
            if (dds.size()==153728 && !memcmp(dds.data(),"DDS ",4) && !memcmp(dds.data()+84,"DXT1",4)) {
                for (int y=0;y<30;++y) for (int x=0;x<40;++x)
                    memcpy(row.blocks+8*(40*y+x),dds.data()+128+8*((4*y+2)*160+4*x+2),8);
                row.image=true;
            }
            batch.entries.push_back(entry);
            if (++batch.list.count==capacity) break;
        }
    } catch (...) {
        batch.entries.clear();
        batch.list.count=0;
        batch.list.failed=true;
    }
    return batch;
}

struct Transfer {
    Offer offer;
    std::shared_ptr<void> handle;
};

inline Transfer prepare(history::Entry entry,Selection selected) {
    Transfer result;
    auto& offer=result.offer;
    offer.selection=selected;
    try {
        saves::Bytes dds;
        auto bytes=history::snapshot(entry,dds);
        unsigned long nonce[4]{};
        if (bytes.empty() || bytes.size()>saves::limit ||
            BCryptGenRandom(nullptr,reinterpret_cast<PUCHAR>(nonce),sizeof nonce,BCRYPT_USE_SYSTEM_PREFERRED_RNG)<0)
            return result;
        swprintf_s(offer.mapping,L"Local\\OP2Slot-%08lx%08lx%08lx%08lx",nonce[0],nonce[1],nonce[2],nonce[3]);
        HANDLE h=CreateFileMappingW(INVALID_HANDLE_VALUE,nullptr,PAGE_READWRITE,0,DWORD(bytes.size()),offer.mapping);
        if (!h) return result;
        auto error=GetLastError();
        result.handle.reset(h,CloseHandle);
        if (error==ERROR_ALREADY_EXISTS) return result;
        if (auto* p=MapViewOfFile(h,FILE_MAP_WRITE,0,0,bytes.size())) {
            memcpy(p,bytes.data(),bytes.size());
            UnmapViewOfFile(p);
            offer.bytes=uint32_t(bytes.size());
        }
    } catch (...) {}
    return result;
}

class Host {
    std::future<Transfer> sending_;
    Transfer sent_;
    uint32_t served_=0;
    bool discard_=false;
    std::future<Batch> worker_;
    Batch current_;
    uint32_t last_=0;
    bool stale_=false;
public:
    void reset() {
        discard_=sending_.valid();
        sent_={};
        served_=0;
        stale_=worker_.valid();
        last_=0;
        current_={};
    }
    void tick(const std::string& folder,Status& status,const Requests& requests) {
        using namespace std::chrono_literals;
        Profile profile;
        uint32_t ticket=0;
        if (!requests.refresh.read(profile,ticket)) return;
        if (sending_.valid() && sending_.wait_for(0s)==std::future_status::ready) {
            auto next=sending_.get();
            if (!discard_ && next.offer.selection.request==profile.request) {
                sent_=std::move(next);
                status.offer.publish(sent_.offer);
            }
            discard_=false;
        }
        Selection selection;
        uint32_t seq=0;
        if (!sending_.valid() && requests.select.read(selection,seq) && seq!=served_ &&
            selection.request==profile.request && selection.request==current_.list.request &&
            selection.index<current_.entries.size()) {
            served_=seq;
            try { sending_=std::async(std::launch::async,prepare,current_.entries[selection.index],selection); }
            catch (...) { status.offer.publish(Offer{selection}); }
        }
        if (worker_.valid()) {
            if (worker_.wait_for(0s)!=std::future_status::ready) return;
            auto result=worker_.get();
            if (!stale_ && result.list.request==profile.request) {
                current_=std::move(result);
                status.list.publish(current_.list);
            }
            stale_=false;
        }
        if (ticket!=last_) {
            sent_={};
            last_=ticket;
            try { worker_=std::async(std::launch::async,read_slots,folder,profile); }
            catch (...) {
                List failed{};
                failed.request=profile.request;
                failed.failed=true;
                status.list.publish(failed);
            }
        }
    }
};
}
