#pragma once
#include <windows.h>
#include <cwchar>
#include <memory>
#include <vector>

namespace quickload {
// The startup debugger would otherwise leave the child using the debug heap
// even after detach. Keep the launcher's own environment untouched.
inline bool child_environment(std::vector<wchar_t>& block) {
    std::unique_ptr<wchar_t, decltype(&FreeEnvironmentStringsW)> env(
        GetEnvironmentStringsW(), FreeEnvironmentStringsW);
    if (!env) return false;

    constexpr wchar_t name[] = L"_NO_DEBUG_HEAP";
    constexpr wchar_t setting[] = L"_NO_DEBUG_HEAP=1";
    block.clear();
    bool inserted = false;
    for (const wchar_t* entry = env.get(); *entry;) {
        const wchar_t* end = entry + std::wcslen(entry);
        // Preserve hidden drive entries such as "=C:=C:\work".
        const wchar_t* separator = std::wcschr(entry + 1, L'=');
        const int order = CompareStringOrdinal(entry, static_cast<int>((separator ? separator : end) - entry),
                                                name, -1, TRUE);
        if (!order) return false;
        if (!inserted && order != CSTR_LESS_THAN) {
            block.insert(block.end(), setting, setting + sizeof(setting) / sizeof(wchar_t));
            inserted = true;
        }
        if (order != CSTR_EQUAL) block.insert(block.end(), entry, end + 1);
        entry = end + 1;
    }
    if (!inserted) block.insert(block.end(), setting, setting + sizeof(setting) / sizeof(wchar_t));
    block.push_back(L'\0');
    return true;
}
}
