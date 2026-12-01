#pragma once

#include <windows.h>
#include <tlhelp32.h>

namespace game_module {
inline HANDLE snapshot(DWORD pid) {
    // Toolhelp can return ERROR_BAD_LENGTH while the game's loader list is changing.
    const auto deadline = GetTickCount64() + 100;
    for (;;) {
        const HANDLE modules = CreateToolhelp32Snapshot(TH32CS_SNAPMODULE | TH32CS_SNAPMODULE32, pid);
        if (modules != INVALID_HANDLE_VALUE || GetLastError() != ERROR_BAD_LENGTH ||
            GetTickCount64() >= deadline)
            return modules;
        Sleep(1);
    }
}
}
