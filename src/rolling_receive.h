#pragma once
#include "rolling_channel.h"
#include <windows.h>
#include <bcrypt.h>
#include <vector>

namespace rolling {
using Bytes=std::vector<unsigned char>;

// Make a private copy before hashing: the host may exit at any point, and
// engine readers advance independently but must all see the same bytes.
inline Bytes receive(const Offer& offer,const Slot& slot) {
    if (offer.bytes<12 || offer.bytes>(128u<<20) || offer.mapping[79] ||
        wcsncmp(offer.mapping,L"Local\\OP2Slot-",14)) return {};
    Bytes bytes(offer.bytes);
    auto handle=OpenFileMappingW(FILE_MAP_READ,FALSE,offer.mapping);
    if (!handle) return {};
    auto src=MapViewOfFile(handle,FILE_MAP_READ,0,0,bytes.size());
    CloseHandle(handle);
    if (!src) return {};
    memcpy(bytes.data(),src,bytes.size());
    UnmapViewOfFile(src);
    unsigned char hash[32];
    if (BCryptHash(BCRYPT_SHA256_ALG_HANDLE,nullptr,0,bytes.data(),offer.bytes,hash,sizeof hash)<0) return {};
    constexpr char digits[]="0123456789abcdef";
    for (unsigned i=0;i<32;++i)
        if (slot.digest[i*2]!=digits[hash[i]>>4] || slot.digest[i*2+1]!=digits[hash[i]&15]) return {};
    return bytes;
}
}
