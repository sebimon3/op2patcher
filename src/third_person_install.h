#pragma once

#include "third_person_protocol.h"
#include <string>
#include <windows.h>

namespace thirdperson {
bool install(HANDLE process, HANDLE file, uint64_t base, Slots& slots, std::string& error);
}
