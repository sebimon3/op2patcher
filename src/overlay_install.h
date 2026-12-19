#pragma once

#include "overlay_protocol.h"

#include <windows.h>
#include <string>

namespace overlay {
enum class WorldInstall { Unsupported, Installed, Unsafe };
WorldInstall install_decay_world(HANDLE child, HANDLE file, uint64_t renderer,
                                 uint64_t& slot, std::string& error);

// Only before resuming the verified child. On failure, terminate that child
// without resuming it; some sites may already reference installed relays.
bool install(HANDLE child, HANDLE verifiedEngine, uint64_t engine, Slots& slots, std::string& error);
bool install_slots(HANDLE child,HANDLE file,HANDLE engineFile,InitRequest& request,std::string& error);
bool verify_slot_readers(HANDLE child,HANDLE file,uint64_t core);
bool install_decay(HANDLE child, HANDLE verifiedGame, uint64_t game, uint64_t& slot, std::string& error);
bool install_wiki(HANDLE child, HANDLE verifiedGame, uint64_t game, HANDLE verifiedEngine,
                  uint64_t engine, uint64_t& slot, uint64_t& cursorSlot, std::string& error);

} // namespace overlay
