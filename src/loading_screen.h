#pragma once

#include <windows.h>
#include <array>
#include <cstdint>
#include <string>

namespace loading {
inline constexpr char patchId[] = "loading_screen";
inline constexpr char initExport[] = "InitializeLoadingScreen";
inline constexpr DWORD initialized = 0x4c530001;
enum Slot {
    Title, Save, Variables, Spawns, SpawnCount, Vertex, Objects, ObjectCount, Add,
    Link, Slots, Queues, Registered, Background, Logo, Strip, Font, Begin, Destroy, Count
};
struct Site { uint32_t call, target; };
inline constexpr Site sites[Count] = {
    {0x6d7d7,0xeda00}, {0x6611e1,0x662360}, {0x661703,0x5c6300},
    {0x661750,0x65bb60}, {0x11b91f,0xb890c0}, {0x11ba51,0x11c7d0},
    {0x6617a1,0x659f50}, {0x65a029,0xb890c0}, {0x65a0b8,0x119060},
    {0x6618b7,0x1d7f0}, {0x661a0c,0x5d51f0}, {0x661a20,0x5d43a0},
    {0x661af7,0x1d7f0}, {0x6bbf7,0x290}, {0x6c142,0x290}, {0x6c986,0x288},
    {0x6cc47,0}, {0x6da52,0x6e1f0}, {0x6d8e7,0x1cff0}
};
enum Feature : DWORD { Enhanced = 1, NotesFont = 2 };
struct Request {
    uint32_t size = sizeof(Request), version = 2;
    uint64_t engine = 0, game = 0, core = 0;
    DWORD thread = 0, features = Enhanced;
    std::array<uint64_t, Count> slots{};
    bool needs(size_t slot) const { return (features & Enhanced) || (slot == Font && (features & NotesFont)); }
};
bool install(HANDLE child, HANDLE gameFile, HANDLE engineFile, Request& request, std::string& error);
} // namespace loading
