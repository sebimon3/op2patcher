#pragma once

#include "overlay_protocol.h"

#include <windows.h>
#include <string>

namespace overlay {

// Only before resuming the verified child. On failure, terminate that child
// without resuming it; some sites may already reference installed relays.
bool install(HANDLE child, HANDLE verifiedEngine, uint64_t engine, Slots& slots, std::string& error);
bool install_decay(HANDLE child, HANDLE verifiedGame, uint64_t game, uint64_t& slot, std::string& error);

} // namespace overlay
