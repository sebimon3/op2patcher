#pragma once

#include <cstdint>
#include <string>
#include <windows.h>

namespace headbob {

inline constexpr char patchId[] = "fix_zero_head_bob";
inline constexpr char initExport[] = "InitializeHeadBob";
inline constexpr uint32_t version = 1;
inline constexpr DWORD initialized = 0x48424f42;

struct InitRequest {
    uint32_t size = sizeof(InitRequest);
    uint32_t protocolVersion = version;
    uint64_t engine = 0;
    uint64_t game = 0;
    uint64_t slot = 0;
};
static_assert(sizeof(InitRequest) == 32);

bool install(HANDLE child, HANDLE verifiedEngine, uint64_t engine, uint64_t& slot, std::string& error);

} // namespace headbob
