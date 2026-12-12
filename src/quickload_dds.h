#pragma once
#include <windows.h>
#include <bcrypt.h>
#include <psapi.h>
#include <cstring>
#include <cwchar>

namespace quickload::dds {
inline constexpr DWORD length = 33177728;
inline constexpr unsigned width = 3840, height = 2160, stride = width * 4;
static_assert(length == 128 + height * stride);

// Only qualify the actual input of the renderer's decoder. A matching name
// in the loose tree alone says nothing about archive or mod precedence.
class Sequence {
    HANDLE locks[15]{};
    void* first = nullptr;
    unsigned next = 1;
    bool failed = false;

    static bool stock(const void* data) {
        constexpr unsigned char expected[] = {
            0xda,0x85,0x68,0x86,0x5e,0x9d,0xbb,0xfb,0x4f,0xe8,0x9f,0xe3,0x53,0x71,0x49,0x77,
            0xa5,0x43,0xe7,0xce,0xb8,0xc2,0x1f,0x2f,0x53,0x91,0x57,0xee,0xe9,0xf8,0xed,0x14
        };
        BCRYPT_ALG_HANDLE algorithm{};
        if (BCryptOpenAlgorithmProvider(&algorithm, BCRYPT_SHA256_ALGORITHM, nullptr, 0) < 0) return false;
        unsigned char digest[32]{};
        const auto status = BCryptHash(algorithm, nullptr, 0, static_cast<PUCHAR>(const_cast<void*>(data)),
                                       length, digest, sizeof(digest));
        BCryptCloseAlgorithmProvider(algorithm, 0);
        return status >= 0 && !std::memcmp(digest, expected, sizeof(expected));
    }

    bool qualify(const wchar_t* root, unsigned frame, const void* input, unsigned bytes) {
        MEMORY_BASIC_INFORMATION region{};
        if (!root || !*root || !input || bytes != length || !VirtualQuery(input, &region, sizeof(region)) ||
            region.Type != MEM_MAPPED || region.State != MEM_COMMIT || region.AllocationBase != input ||
            region.Protect != PAGE_READONLY || region.RegionSize < length) return false;
        wchar_t path[1024], resolved[1024], actual[1024];
        if (_snwprintf_s(path, _TRUNCATE, L"%s\\gamedata\\textures\\ui\\ui_load%u.dds", root, frame) < 0)
            return false;
        auto& handle = locks[frame - 1];
        handle = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING,
                             FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
        BY_HANDLE_FILE_INFORMATION info{};
        if (handle == INVALID_HANDLE_VALUE || !GetFileInformationByHandle(handle, &info) ||
            info.dwFileAttributes & (FILE_ATTRIBUTE_REPARSE_POINT | FILE_ATTRIBUTE_DIRECTORY) ||
            info.nFileSizeHigh || info.nFileSizeLow != length) return false;
        const DWORD n = GetFinalPathNameByHandleW(handle, resolved, _countof(resolved), VOLUME_NAME_NT);
        if (!n || n >= _countof(resolved) ||
            GetMappedFileNameW(GetCurrentProcess(), const_cast<void*>(input), actual, _countof(actual)) != n ||
            CompareStringOrdinal(resolved, n, actual, n, TRUE) != CSTR_EQUAL) return false;
        if (frame == 1) {
            // Compare against a private snapshot, never a later view of a
            // potentially changed file or a pointer owned by the VFS.
            first = VirtualAlloc(nullptr, length, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
            if (!first) return false;
            std::memcpy(first, input, length);
            return stock(first);
        }
        return first && !std::memcmp(input, first, length);
    }

public:
    Sequence() = default;
    Sequence(const Sequence&) = delete;
    Sequence& operator=(const Sequence&) = delete;
    const void* pixels() const { return first; }
    ~Sequence() {
        if (first) VirtualFree(first, 0, MEM_RELEASE);
        for (auto h : locks) if (h && h != INVALID_HANDLE_VALUE) CloseHandle(h);
    }
    bool accept(const wchar_t* root, unsigned frame, const void* input, unsigned bytes) {
        if (failed || frame != next || frame > 15) {
            failed = true;
            return false;
        }
        ++next;
        if (frame == 6) return false;
        failed = !qualify(root, frame, input, bytes);
        return !failed;
    }
};
}
