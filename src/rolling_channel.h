#pragma once
#include "settings_channel.h"
#include <atomic>
#include <cstdint>

namespace rolling {
constexpr unsigned capacity=5;
struct Slot {
    char digest[64]{};
    uint64_t modified=0;
    char level[64]{}, time[48]{};
    bool image=false;
    // One representative DXT1 block per 4x4 blocks of the original preview.
    unsigned char blocks[160*120/2]{};
};
struct List {
    uint32_t request=0, count=0;
    bool failed=false;
    Slot rows[capacity]{};
};
struct Selection {
    uint32_t request=0, index=0, serial=0;
};
struct Offer {
    Selection selection;
    uint32_t bytes=0;
    wchar_t mapping[80]{};
};
struct Status {
    ipc::Channel<List> list;
    ipc::Channel<Offer> offer;
};
struct Profile {
    uint32_t request=0;
    char name[64]{};
};
struct Requests {
    ipc::Channel<Profile> refresh;
    ipc::Channel<Selection> select;
};
}
