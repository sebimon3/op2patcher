#pragma once

#include <windows.h>
#include <cstdint>
#include <string>

namespace crosshairresize {
// Called only for a hash-verified, locked xrGame.dll at its LOAD_DLL debug
// stop. A false result is fatal for the stopped child; never resume it.
bool install_options(HANDLE process, HANDLE verifiedFile, uint64_t gameBase, int exponent,
                     uint64_t liveScale, bool texture, uint64_t& textureSlot, std::string& error);
}

namespace crosshairarmed {
// Called only at the verified DLL load stop. On failure, do not resume.
bool install_tint_capture(HANDLE process, HANDLE verifiedFile, uint64_t gameBase, std::string& error);
bool install_spread(HANDLE process, HANDLE verifiedFile, uint64_t gameBase,
                    float fixedSpeed, uint64_t liveWord, std::string& error);
}

#include "crosshair_armed_protocol.h"
namespace crosshairarmed {
bool install_relays(HANDLE process, HANDLE verifiedFile, uint64_t gameBase,
                    RelaySlots& slots, std::string& error);
}
