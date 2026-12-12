#pragma once
#include <windows.h>
#include <array>
#include <cstdint>
#include <string>

namespace quickload {
inline constexpr char patchId[] = "quickload";
inline constexpr char initExport[] = "InitializeQuickload";
inline constexpr DWORD initialized = 0x514c3031;
#ifdef OP2_QUICKLOAD_SCRIPT_TRIAL
inline constexpr uint32_t version = 10;
#elif defined(OP2_QUICKLOAD_SHADOW)
inline constexpr uint32_t version = 9;
#else
inline constexpr uint32_t version = 11;
#endif
enum Slot { Remove, Update, Unregister, JoinOut, JoinIn, Wait, Restart, Reconstruct,
            Lower, Resource, Specific, Maximum, CharacterId, Events, Disconnect, Partial, Full,
            LoadEnd, CrtHeap, ProcessHeap, VmReport, HeapReport,
            RegisterObject, CompileScript, ReadScript,
            PhaseUsage, PhaseMsg, EndUsage, EndMsg, FinalUsage, FinalMsg,
            LoadBegin, Texture, Decode, Copy, Count };
inline constexpr bool engine_site(size_t i) {
    return (i >= PhaseUsage && i <= FinalMsg) || i == Texture;
}
struct Site { uint32_t call, target; bool imported = false; };
inline constexpr Site sites[Count] = {
    {0x7ca36e, 0x7d5240}, {0x7d53d1, 0xb88468, true},
    {0x930c0c, 0x62b230}, {0x628c5e, 0xb7e00}, {0x628cca, 0xb7e00},
    {0x7d53dc, 0xb87110, true}, {0x7ca431, 0x99f8c0}, {0x6629be, 0x6615a0},
    {0x1cfe6, 0x1ea70}, {0x346213, 0x3463a0}, {0x9d3fcd, 0x886a90},
    {0x9d3f01, 0x7b4d40}, {0x9d3f4b, 0x47fe50},
    {0x7ce9ec, 0x7cf310}, {0x7d4c38, 0x7d5240},
    {0xc3d27, 0x62d2d0}, {0xc3db0, 0x62d2d0},
    {0x99fb3d, 0xb88018, true}, {0x3811ec, 0xb88af0, true}, {0x381205, 0xb88af0, true},
    {0x3812d5, 0xb88b08, true}, {0x381389, 0xb89118, true},
    {0x661b63, 0x1c0}, {0x7a88bd, 0xb89318, true}, {0x7a82b6, 0x7a8690},
    {0x6d7b2,0xedd08,true}, {0x6d7cc,0xedd78,true},
    {0x6d997,0xedd08,true}, {0x6d9b1,0xedd78,true},
    {0xae531,0xedd08,true}, {0xae545,0xedd78,true},
    {0x99fa92, 0xb88028, true}, {0xcd2f0, 0x38}, {0x35ece, 0x7aad0, true}, {0x3607c, 0x34ce0}
};
struct InitRequest {
    uint32_t size = sizeof(InitRequest);
    uint32_t protocolVersion = version;
    uint64_t engine = 0, game = 0, core = 0, renderer = 0;
    DWORD thread = 0, reserved = 0;
    uint64_t lua = 0;
    std::array<uint64_t, Count> slots{};
};
enum class Install { Unavailable, Installed, Unsafe };
Install install(HANDLE child, HANDLE file, HANDLE engineFile, HANDLE rendererFile,
                InitRequest& request, std::string& error);
}
