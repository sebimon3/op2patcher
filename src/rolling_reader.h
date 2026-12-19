#pragma once
#include "rolling_receive.h"

namespace rolling {
// xrCore's ordinary IReader owns its cursor, but not its data. Keep the
// buffer in the same xrMemory allocation so native r_close owns both.
inline void* reader(uintptr_t core,const Bytes& bytes) {
    if (bytes.empty() || bytes.size()>(128u<<20)) return nullptr;
    constexpr size_t header=0x70;
    using Allocate=unsigned char*(*)(void*,size_t);
    using Construct=void*(*)(void*,void*,int,int);
    auto memory=reinterpret_cast<void*>(core+0x69270);
    auto p=reinterpret_cast<Allocate>(core+0x3b000)(memory,header+bytes.size());
    if (!p) return nullptr;
    memcpy(p+header,bytes.data(),bytes.size());
    return reinterpret_cast<Construct>(core+0x29dd0)(p,p+header,int(bytes.size()),0);
}
}
