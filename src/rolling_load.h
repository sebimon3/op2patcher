#pragma once
#include "rolling_reader.h"
#include "overlay_protocol.h"
#include <cstdio>

namespace rolling {
// The game may defer routing across frames and reopen after disconnect.
// Never identify a pending request by the actual quicksave filename: an
// unrelated F6 must be stock even if the previous request was abandoned.
struct Route {
    using Lookup=void*(*)(void*,const char*);
    uintptr_t game=0,core=0,engine=0;
    DWORD thread=0;
    char path[520]{};
    char token[64]{},quick[96]{};
    Bytes bytes;
    bool validated=false;
    bool spawnPending=false;

    // CALifeSpawnRegistry checks the original pathname after storage has
    // consumed the reader. This one null test never needs another reader.
    bool consume_spawn(void* fs,const char* name) {
        if (thread!=GetCurrentThreadId() || !spawnPending || !fs || !name ||
            fs!=*reinterpret_cast<void**>(core+0x720d8) || _stricmp(name,path)) return false;
        spawnPending=false;
        return true;
    }

    bool matches(void* fs,const char* name) const {
        return thread==GetCurrentThreadId() && !bytes.empty() && fs && name &&
            fs==*reinterpret_cast<void**>(core+0x720d8) && !_stricmp(name,path);
    }
    void* exists(void* fs,const char* name) {
        // All four call sites only test the returned pointer for null.
        if (matches(fs,name)) return bytes.data();
        return reinterpret_cast<Lookup>(core+0x2fe60)(fs,name);
    }
    void* open(void* fs,const char* name,unsigned phase) {
        if (!matches(fs,name)) return reinterpret_cast<Lookup>(core+0xbe20)(fs,name);
        auto* result=reader(core,bytes);
        if (phase==0) validated=result!=nullptr;
        if (phase==2) {
            spawnPending=validated && result;
            Bytes{}.swap(bytes);
        }
        return result;
    }
    // At storage load the engine has copied the argument into both its
    // persistent last-load name and its 520-byte manager filename. Resolve
    // the unique read first, then leave future engine commands the normal
    // profile quicksave name. Never modify the resolved read buffer.
    void remember(void* fs,const char* resolved,const char* root,char* filename) const {
        if (!matches(fs,resolved) || !validated || !token[0] || !quick[0] ||
            !root || strcmp(root,"$game_saves$") || !filename) return;
        char expected[80]{};
        sprintf_s(expected,"%s.sav",token);
        auto* last=reinterpret_cast<char*>(game+0xd45490);
        if (strcmp(filename,expected) || strcmp(last,token)) return;
        sprintf_s(filename,520,"%s.sav",quick);
        strcpy_s(last,520,quick);
    }
    bool dispatch(Bytes data,const char* profile) {
        if (!thread || thread!=GetCurrentThreadId() || !bytes.empty() || data.empty()) return false;
        if (!profile || !*profile || strnlen_s(profile,64)>=64 || strpbrk(profile,"\\/:*?\"<>|\r\n;")) return false;
        sprintf_s(quick,"%s_quicksave",profile);
        auto* fs=*reinterpret_cast<void**>(core+0x720d8);
        auto* console=*reinterpret_cast<void**>(engine+0x14b420);
        if (!fs || !console || (*reinterpret_cast<unsigned*>(uintptr_t(fs)+0x88)&0x200)) return false;
        unsigned nonce[2]{};
        if (BCryptGenRandom(nullptr,reinterpret_cast<PUCHAR>(nonce),sizeof nonce,BCRYPT_USE_SYSTEM_PREFERRED_RNG)<0)
            return false;
        char command[64]{};
        sprintf_s(command,"load op2slot%08x%08x",nonce[0],nonce[1]);
        strcpy_s(token,command+5);
        using Resolve=char*(*)(const char*,char*);
        auto* resolved=reinterpret_cast<Resolve>(game+0x663fb0)(command+5,path);
        if (resolved!=path || !path[0] || !memchr(path,0,sizeof path) ||
            reinterpret_cast<Lookup>(core+0x2fe60)(fs,path)) return false;
        spawnPending=validated=false;
        bytes=std::move(data);
        using Execute=void(*)(void*,const char*);
        reinterpret_cast<Execute>(engine+0xe2ca0)(console,command);
        if (!validated) Bytes{}.swap(bytes);
        return validated;
    }
};
inline Route route;
inline void* spawn_exists(void* fs,const char* name) {
    if (route.consume_spawn(fs,name)) return route.path;
    return reinterpret_cast<Route::Lookup>(route.core+0x2fe60)(fs,name);
}
inline void* exists(void* fs,const char* name) { return route.exists(fs,name); }
template<unsigned Phase> void* open(void* fs,const char* name) { return route.open(fs,name,Phase); }
inline char* storage_path(void* fs,char* out,const char* root,char* filename) {
    using Update=char*(*)(void*,char*,const char*,char*);
    auto result=reinterpret_cast<Update>(route.core+0x318c0)(fs,out,root,filename);
    if (result==out) route.remember(fs,out,root,filename);
    return result;
}

inline bool initialize(const overlay::InitRequest& r) {
    auto imported=[&](unsigned slot,uintptr_t expected) {
        return *reinterpret_cast<const uintptr_t*>(r.rollingGame+slot)==expected;
    };
    const auto core=r.rollingCore;
    if (!r.rollingThread || r.rollingThread>MAXDWORD || !imported(0xb88df0,core+0x2fe60) ||
        !imported(0xb88ff8,core+0xbe20) || !imported(0xb88ff0,core+0x2b9b0) ||
        !imported(0xb89028,core+0x720d8) || !imported(0xb89030,core+0x318c0) ||
        !imported(0xb88310,r.engine+0xe2ca0) || !imported(0xb88338,r.engine+0x14b420)) return false;
    route.game=r.rollingGame;
    route.core=core;
    route.engine=r.engine;
    route.thread=DWORD(r.rollingThread);
    void* callbacks[]={reinterpret_cast<void*>(exists),reinterpret_cast<void*>(exists),
        reinterpret_cast<void*>(exists),reinterpret_cast<void*>(exists),
        reinterpret_cast<void*>(open<0>),reinterpret_cast<void*>(open<1>),
        reinterpret_cast<void*>(open<2>),reinterpret_cast<void*>(storage_path),
        reinterpret_cast<void*>(spawn_exists)};
    static_assert(std::size(callbacks)==std::tuple_size_v<decltype(r.rollingSlots)>);
    for (size_t i=0;i<r.rollingSlots.size();++i)
        if (InterlockedCompareExchangePointer(reinterpret_cast<void* volatile*>(r.rollingSlots[i]),
                                             reinterpret_cast<void*>(callbacks[i]),nullptr)) return false;
    return true;
}
}
