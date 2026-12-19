#include "patcher.h"
#include "game_paths.h"
#include "quickload_environment.h"
#include "artifact_decay.h"
#include "game_module_snapshot.h"
#include "wide_fov_patch.h"
#include "keyboard_layout_patch.h"
#include "crosshair_resize_patch.h"
#include "crosshair_fallback_loader.h"
#include "crosshair_live_session.h"
#include "startup_debugger.h"
#include "overlay_install.h"
#include "third_person_install.h"
#include "third_person_live_session.h"
#include "overlay_session.h"
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <cwctype>
#include <algorithm>
#include <windows.h>
#include <tlhelp32.h>
#include <wincrypt.h>

namespace {
    void log_line(std::vector<LogLine>& log, const std::string& text, bool error = false) {
        log.push_back({text, error});
    }

    struct HeldFile {
        HANDLE value = INVALID_HANDLE_VALUE;
        ~HeldFile() { if (value != INVALID_HANDLE_VALUE) CloseHandle(value); }
        HeldFile() = default;
        HeldFile(const HeldFile&) = delete;
        HeldFile& operator=(const HeldFile&) = delete;
    };

    // Hold a read-only lock so the exact verified file cannot be replaced or
    // modified between hashing and installing the process-only patch.
    bool verify_file(const std::wstring& path, const char* expected, HeldFile& held, std::string& error) {
        HANDLE file = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING,
                                  FILE_ATTRIBUTE_NORMAL | FILE_FLAG_SEQUENTIAL_SCAN, nullptr);
        if (file == INVALID_HANDLE_VALUE) {
            error = "Cannot lock/read game image (Win32 " + std::to_string(GetLastError()) + ")."; return false;
        }
        HCRYPTPROV provider = 0; HCRYPTHASH hash = 0;
        bool ok = CryptAcquireContextA(&provider, nullptr, nullptr, PROV_RSA_AES, CRYPT_VERIFYCONTEXT) &&
                  CryptCreateHash(provider, CALG_SHA_256, 0, 0, &hash);
        unsigned char buffer[65536];
        while (ok) {
            DWORD got = 0;
            if (!ReadFile(file, buffer, sizeof(buffer), &got, nullptr)) { ok = false; break; }
            if (!got) break;
            if (!CryptHashData(hash, buffer, got, 0)) { ok = false; break; }
        }
        unsigned char digest[32]{}; DWORD length = sizeof(digest);
        if (ok) ok = CryptGetHashParam(hash, HP_HASHVAL, digest, &length, 0) && length == sizeof(digest);
        if (hash) CryptDestroyHash(hash);
        if (provider) CryptReleaseContext(provider, 0);
        if (!ok) { error = "Could not compute game image SHA-256."; CloseHandle(file); return false; }
        char actual[65]{};
        for (size_t i = 0; i < sizeof(digest); ++i) std::snprintf(actual + i * 2, 3, "%02X", digest[i]);
        if (std::strcmp(actual, expected) != 0) {
            error = "Unsupported game image build (SHA-256 " + std::string(actual) + ").";
            CloseHandle(file); return false;
        }
        held.value = file;
        return true;
    }
    bool verify_file(const std::string& path, const char* expected, HeldFile& held, std::string& error) {
        const int count = MultiByteToWideChar(CP_ACP, MB_ERR_INVALID_CHARS, path.c_str(), -1, nullptr, 0);
        if (count <= 0) { error = "Cannot decode game executable path."; return false; }
        std::wstring wide(static_cast<size_t>(count), L'\0');
        if (!MultiByteToWideChar(CP_ACP, MB_ERR_INVALID_CHARS, path.c_str(), -1, &wide[0], count)) {
            error = "Cannot decode game executable path."; return false;
        }
        wide.pop_back();
        return verify_file(wide, expected, held, error);
    }

    std::vector<uint8_t> hex_bytes(const std::string& hex) {
        std::vector<uint8_t> out;
        auto nibble = [](char c) -> int {
            if (c >= '0' && c <= '9') return c - '0';
            if (c >= 'a' && c <= 'f') return c - 'a' + 10;
            if (c >= 'A' && c <= 'F') return c - 'A' + 10;
            return -1;
        };
        for (size_t i = 0; i + 1 < hex.size(); i += 2) {
            int hi = nibble(hex[i]), lo = nibble(hex[i + 1]);
            if (hi < 0 || lo < 0) return {};
            out.push_back((uint8_t)((hi << 4) | lo));
        }
        return out;
    }

    uint64_t parse_rva(const JsonValue& v) {
        if (v.type == JsonValue::String) return std::strtoull(v.text.c_str(), nullptr, 0);
        if (v.type == JsonValue::Number) return (uint64_t)v.number;
        return 0;
    }

    // Toolhelp's SNAPMODULE fails with ERROR_PARTIAL_COPY while the initial
    // thread is suspended, so walk the child's PEB loader list instead.
    struct PROCESS_BASIC_INFORMATION {
        LONG ExitStatus;
        uint64_t PebBaseAddress;
        uint64_t AffinityMask;
        LONG BasePriority;
        uint64_t UniqueProcessId;
        uint64_t InheritedFromUniqueProcessId;
    };
    using NtQueryInformationProcessFn = LONG (NTAPI *)(HANDLE, ULONG, PVOID, ULONG, PULONG);

    bool read_mem(HANDLE process, uint64_t address, void* buffer, size_t length);

    bool image_base(HANDLE process, uint64_t& base) {
        HMODULE ntdll = GetModuleHandleA("ntdll.dll");
        if (!ntdll) return false;
        using Fn = LONG (NTAPI *)(HANDLE, ULONG, PVOID, ULONG, PULONG);
        auto query = reinterpret_cast<Fn>(GetProcAddress(ntdll, "NtQueryInformationProcess"));
        if (!query) return false;
        char pbi[48]{}; ULONG length = 0;
        if (query(process, 0, pbi, sizeof(pbi), &length) < 0) return false;
        uint64_t peb = 0;
        std::memcpy(&peb, pbi + 8, 8);
        if (!peb) return false;
        uint64_t result = 0;
        if (!read_mem(process, peb + 0x10, &result, 8) || !result) return false;
        base = result;
        return true;
    }

    // The loader list becomes available after the child resumes.
    bool module_base_toolhelp(DWORD pid, const std::string& wanted,
                              uint64_t& base, size_t& size, std::wstring& imagePath) {
        HANDLE snap = game_module::snapshot(pid);
        if (snap == INVALID_HANDLE_VALUE) return false;
        MODULEENTRY32W me{};
        me.dwSize = sizeof(me);
        bool found = false;
        if (Module32FirstW(snap, &me)) {
            do {
                std::wstring name(me.szModule);
                std::transform(name.begin(), name.end(), name.begin(), [](wchar_t c) {
                    return static_cast<wchar_t>(std::towlower(c));
                });
                std::wstring target(wanted.begin(), wanted.end());
                std::transform(target.begin(), target.end(), target.begin(), [](wchar_t c) {
                    return static_cast<wchar_t>(std::towlower(c));
                });
                if (name == target) {
                    base = (uint64_t)me.modBaseAddr;
                    size = me.modBaseSize;
                    imagePath = me.szExePath;
                    found = true;
                    break;
                }
            } while (Module32NextW(snap, &me));
        }
        CloseHandle(snap);
        return found;
    }

    bool module_base(HANDLE process, DWORD pid, const std::string& wanted,
                     uint64_t& base, size_t& size) {
        (void)pid;
        HMODULE ntdll = GetModuleHandleA("ntdll.dll");
        if (!ntdll) return false;
        auto query = reinterpret_cast<NtQueryInformationProcessFn>(
            GetProcAddress(ntdll, "NtQueryInformationProcess"));
        if (!query) return false;

        PROCESS_BASIC_INFORMATION pbi{};
        ULONG length = 0;
        if (query(process, 0, &pbi, sizeof(pbi), &length) < 0) return false;
        if (!pbi.PebBaseAddress) return false;

        uint64_t ldr = 0;
        if (!read_mem(process, pbi.PebBaseAddress + 0x18, &ldr, sizeof(ldr)) || !ldr) return false;
        uint64_t head = ldr + 0x10;  // InLoadOrderModuleList.Flink
        uint64_t link = 0;
        if (!read_mem(process, head, &link, sizeof(link))) return false;

        std::string target = wanted;
        std::transform(target.begin(), target.end(), target.begin(), [](unsigned char c) {
            return (char)std::tolower(c);
        });

        for (int guard = 0; guard < 512 && link && link != head; ++guard) {
            uint64_t entry = link;
            uint64_t dllBase = 0;
            uint32_t imageSize = 0;
            uint16_t nameLength = 0;
            uint64_t nameBuffer = 0;
            if (!read_mem(process, entry + 0x30, &dllBase, sizeof(dllBase))) break;
            if (!read_mem(process, entry + 0x40, &imageSize, sizeof(imageSize))) break;
            if (!read_mem(process, entry + 0x58, &nameLength, sizeof(nameLength))) break;
            if (!read_mem(process, entry + 0x60, &nameBuffer, sizeof(nameBuffer))) break;

            std::wstring wide;
            if (nameLength && nameLength < 512 && nameBuffer) {
                wide.resize(nameLength / 2);
                if (read_mem(process, nameBuffer, wide.data(), nameLength)) {
                    std::string narrow;
                    for (wchar_t wc : wide) {
                        if (wc == 0) break;
                        narrow.push_back((char)(std::tolower((unsigned char)(wc & 0xFF))));
                    }
                    if (narrow == target) {
                        base = dllBase;
                        size = imageSize;
                        return true;
                    }
                }
            }
            if (!read_mem(process, entry, &link, sizeof(link))) break;
        }
        return false;
    }

    bool read_mem(HANDLE process, uint64_t address, void* buffer, size_t length) {
        SIZE_T got = 0;
        return ReadProcessMemory(process, (LPCVOID)address, buffer, length, &got) && got == length;
    }

    bool write_mem(HANDLE process, uint64_t address, const void* buffer, size_t length) {
        DWORD old = 0;
        if (!VirtualProtectEx(process, (LPVOID)address, length, PAGE_READWRITE, &old)) return false;
        BOOL ok = WriteProcessMemory(process, (LPVOID)address, buffer, length, nullptr);
        DWORD ignored = 0;
        VirtualProtectEx(process, (LPVOID)address, length, old, &ignored);
        return ok != FALSE;
    }

    bool stock_cursor(const std::string& root, HeldFile& archive) {
        WIN32_FIND_DATAA entry{};
        HANDLE loose = FindFirstFileA((root+"\\gamedata\\textures\\ui\\ui_ani_cursor*").c_str(), &entry);
        if (loose != INVALID_HANDLE_VALUE) { FindClose(loose); return false; }
        const auto err = GetLastError();
        if (err != ERROR_FILE_NOT_FOUND && err != ERROR_PATH_NOT_FOUND) return false;
        archive.value = CreateFileA((root+"\\gamedata.db_textures_6").c_str(), GENERIC_READ, FILE_SHARE_READ,
                                    nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
        // The stock sequence and four active DXT5 frames are contiguous.
        BYTE data[90 + 4*4224];
        DWORD got = 0;
        LARGE_INTEGER offset{};
        offset.QuadPart = 1103061218;
        if (archive.value == INVALID_HANDLE_VALUE || !SetFilePointerEx(archive.value,offset,nullptr,FILE_BEGIN) ||
            !ReadFile(archive.value,data,sizeof data,&got,nullptr) || got != sizeof data) return false;
        HCRYPTPROV provider = 0;
        HCRYPTHASH hash = 0;
        std::vector<uint8_t> digest(32);
        DWORD length = 32;
        const bool ok = CryptAcquireContextA(&provider,nullptr,nullptr,PROV_RSA_AES,CRYPT_VERIFYCONTEXT) &&
            CryptCreateHash(provider,CALG_SHA_256,0,0,&hash) && CryptHashData(hash,data,sizeof data,0) &&
            CryptGetHashParam(hash,HP_HASHVAL,digest.data(),&length,0);
        if (hash) CryptDestroyHash(hash);
        if (provider) CryptReleaseContext(provider,0);
        return ok && digest == hex_bytes("871d0480443b5535b2668da75cee39887f0a311d60696096a449a2a1763a6888");
    }

    bool install_cursor_rect(HANDLE process, uint64_t game) {
        // Only redirect CUICursor's width/height reads, never edit shared floats.
        // The same rectangle drives UVs and window size, preserving texel density.
        const auto address = game + 0xb6aa7e;
        auto code = hex_bytes("488d154b7a0e00ff50280f57c0f30f114424280f57c0f30f1144242c"
                              "f30f10058a830e00f30f11442430f30f10057c830e00f30f11442434");
        std::vector<uint8_t> actual(code.size());
        float sizes[2]{};
        if (!read_mem(process,game+0xc52e2c,sizes,sizeof sizes) || sizes[0]!=40.f || sizes[1]!=45.f ||
            !read_mem(process,address,actual.data(),actual.size()) || actual!=code) return false;
        for (size_t offset : {0xb6aa9e,0xb6aaac}) {
            auto& byte = code[offset-0xb6aa7e];
            byte += sizeof(float);
            if (!write_mem(process,game+offset,&byte,1)) return false;
        }
        MEMORY_BASIC_INFORMATION region{};
        return VirtualQueryEx(process,reinterpret_cast<void*>(address),&region,sizeof region) &&
               region.Protect==PAGE_EXECUTE_READ &&
               FlushInstructionCache(process,reinterpret_cast<void*>(address),code.size()) &&
               read_mem(process,address,actual.data(),actual.size()) && actual==code;
    }

    bool equals(const std::vector<uint8_t>& a, const std::vector<uint8_t>& b) {
        return a == b;
    }

    bool apply_memory_patch(HANDLE process, const JsonValue& def, uint64_t xrGameBase,
                            std::vector<LogLine>& log) {
        const JsonValue* sites = def.find("patches");
        if (!sites || sites->type != JsonValue::Array) return false;
        for (const JsonValue& site : sites->array) {
            const JsonValue* rvaV = site.find("rva");
            if (!rvaV) return false;
            std::string dll = site.str("dllName", "xrGame.dll");
            uint64_t base = 0, size = 0;
            if (dll == "xrGame.dll") {
                base = xrGameBase;
            } else {
                // resolve other modules lazily if a definition ever needs them
                return false;
            }
            if (!base) return false;
            uint64_t address = base + parse_rva(*rvaV);
            std::vector<uint8_t> expected = hex_bytes(site.str("expected"));
            std::vector<uint8_t> enabled = hex_bytes(site.str("enabled"));
            if (expected.empty() || enabled.empty() || expected.size() != enabled.size()) {
                log_line(log, "  invalid byte definition at RVA " + site.str("rva"), true);
                return false;
            }
            std::vector<uint8_t> current(expected.size());
            if (!read_mem(process, address, current.data(), current.size())) {
                log_line(log, "  cannot read xrGame.dll at RVA " + site.str("rva"), true);
                return false;
            }
            if (!equals(current, expected)) {
                log_line(log, "  byte mismatch at xrGame.dll RVA " + site.str("rva") +
                    " (expected " + site.str("expected") + ", found " + "different bytes)", true);
                return false;
            }
            if (!write_mem(process, address, enabled.data(), enabled.size())) {
                log_line(log, "  cannot write xrGame.dll at RVA " + site.str("rva"), true);
                return false;
            }
            log_line(log, "  xrGame.dll RVA " + site.str("rva") + ": " +
                site.str("expected") + " -> " + site.str("enabled"));
        }
        return true;
    }

    bool apply_cursor_stub(HANDLE process, const JsonValue& def, uint64_t engineBase,
                           std::vector<LogLine>& log) {
        uint64_t hookRva = parse_rva(*def.find("hookRva"));
        uint64_t hookAddress = engineBase + hookRva;
        std::vector<uint8_t> expected = hex_bytes(def.str("expected"));
        if (expected.size() != 6) { log_line(log, "  invalid MouseUpdate prologue definition", true); return false; }
        std::vector<uint8_t> current(6);
        if (!read_mem(process, hookAddress, current.data(), 6) || !equals(current, expected)) {
            log_line(log, "  byte mismatch at XR_3DA.exe RVA " + def.str("hookRva"), true);
            return false;
        }

        std::vector<uint8_t> stub = hex_bytes(def.str("stub"));
        if (stub.size() < 200) { log_line(log, "  invalid stub template", true); return false; }

        const JsonValue* imms = def.find("immOffsets");
        const JsonValue* strings = def.find("stringOffsets");
        const JsonValue* iats = def.find("iatRvas");
        if (!imms || imms->type != JsonValue::Array || imms->array.size() != 8 ||
            !strings || strings->type != JsonValue::Array || strings->array.size() != 2 ||
            !iats || iats->type != JsonValue::Object) {
            log_line(log, "  invalid stub metadata", true);
            return false;
        }

        // E8 rel32 can only reach +/-2 GB. Allocate the stub near the game
        // image instead of letting the system pick an arbitrary far address.
        void* alloc = nullptr;
        const uint64_t offsets[] = {0x10000000, 0x20000000, 0x30000000, 0x40000000,
                                    0x50000000, 0x60000000, 0x70000000};
        for (uint64_t off : offsets) {
            alloc = VirtualAllocEx(process, (LPVOID)(engineBase + off), 512,
                                   MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE);
            if (alloc) break;
        }
        if (!alloc) { log_line(log, "  VirtualAllocEx near game image failed", true); return false; }
        uint64_t stubBase = (uint64_t)alloc;

        auto write_u64 = [&](size_t offset, uint64_t value) {
            for (int k = 0; k < 8; ++k) stub[offset + k] = (uint8_t)(value >> (k * 8));
        };

        uint64_t values[8] = {
            engineBase + parse_rva(*def.find("hwndRva")),
            engineBase + parse_rva(*iats->find("GetWindowRect")),
            engineBase + parse_rva(*def.find("activeRva")),
            stubBase + (uint64_t)parse_rva(strings->array[0]),
            engineBase + parse_rva(*iats->find("GetModuleHandleA")),
            stubBase + (uint64_t)parse_rva(strings->array[1]),
            engineBase + parse_rva(*iats->find("GetProcAddress")),
            hookAddress + 6,
        };
        for (size_t k = 0; k < 8; ++k) {
            uint64_t offset = parse_rva(imms->array[k]);
            if (offset + 8 > stub.size()) { log_line(log, "  stub imm offset out of range", true); return false; }
            write_u64((size_t)offset, values[k]);
        }

        // strings live at fixed offsets and are already in the template.
        if (!write_mem(process, stubBase, stub.data(), stub.size())) {
            log_line(log, "  cannot write cursor stub", true);
            return false;
        }

        int64_t relative = (int64_t)stubBase - (int64_t)(hookAddress + 5);
        if (relative < INT32_MIN || relative > INT32_MAX) {
            log_line(log, "  stub is outside rel32 reach", true);
            return false;
        }
        uint8_t hook[6] = {
            0xE8,
            (uint8_t)(relative), (uint8_t)(relative >> 8),
            (uint8_t)(relative >> 16), (uint8_t)(relative >> 24),
            0x90,
        };
        if (!write_mem(process, hookAddress, hook, sizeof(hook))) {
            log_line(log, "  cannot hook MouseUpdate", true);
            return false;
        }
        log_line(log, "  XR_3DA.exe RVA " + def.str("hookRva") + ": hooked -> stub at " +
            [&]() { char b[32]; std::snprintf(b, sizeof(b), "0x%llx", (unsigned long long)stubBase); return std::string(b); }());
        return true;
    }

    enum class FovInstall { Installed, Unavailable, Unsafe };

    FovInstall install_dynamic_fov(HANDLE process, uint64_t engineBase,
                                   uint64_t gameBase, size_t imageSize,
                                   const std::wstring& path, std::string& error) {
        if (imageSize != 0xE04000 || path.empty()) {
            error = "Cannot identify a supported loaded xrGame.dll image."; return FovInstall::Unavailable;
        }
        HeldFile gameFile;
        if (!verify_file(path, widefov::kGameHash, gameFile, error)) {
            return FovInstall::Unavailable;
        }
        using Suspend = LONG (NTAPI*)(HANDLE);
        HMODULE ntdll = GetModuleHandleA("ntdll.dll");
        auto suspend = ntdll ? reinterpret_cast<Suspend>(GetProcAddress(ntdll, "NtSuspendProcess")) : nullptr;
        auto resume = ntdll ? reinterpret_cast<Suspend>(GetProcAddress(ntdll, "NtResumeProcess")) : nullptr;
        if (!suspend || !resume || suspend(process) < 0) {
            error = "Could not suspend the child for Dynamic FOV installation."; return FovInstall::Unavailable;
        }
        // Both changes are made while every game thread is suspended. On a
        // recoverable failure, restore bytes AND page protections before
        // resuming, so an unavailable optional feature does not kill the game.
        bool skyAttempted = false, hookAttempted = false;
        bool ok = widefov::apply_sky(process, engineBase, error, &skyAttempted);
        if (ok) ok = widefov::install_near(process, gameBase, engineBase, error, nullptr, &hookAttempted);
        if (ok && (!widefov::verify_sky(process, engineBase) || !widefov::verify_near(process, gameBase, engineBase))) {
            error = "Dynamic FOV post-installation verification failed."; ok = false;
        }
        if (!ok) {
            const bool nearRestored = !hookAttempted || widefov::restore_near(process, gameBase);
            const bool skyRestored = !skyAttempted || widefov::restore_sky(process, engineBase);
            if (!nearRestored || !skyRestored) {
                error += " Could not safely roll back the incomplete process-memory changes.";
                // Do not resume potentially corrupted code; the caller terminates this child.
                return FovInstall::Unsafe;
            }
        }
        if (resume(process) < 0) {
            error = "Could not resume the child after Dynamic FOV installation."; return FovInstall::Unsafe;
        }
        return ok ? FovInstall::Installed : FovInstall::Unavailable;
    }
}

namespace patcher {
    bool launch_game(const std::string& exePath, const std::string& workingDir,
                     const std::vector<std::string>& enabledIds,
                     const std::vector<JsonValue>& definitions,
                     std::vector<LogLine>& log, std::string& fatalError,
                     HANDLE* childProcess, DWORD* childPid, bool enableDynamicFov,
                         bool* dynamicFovInstalled, std::string* dynamicFovWarning,
                          int unarmedScaleExponent,
                          const crosshair::Appearance* armedProfile,
                           const crosshair::LaunchOptions* crosshairOptions,
                             const overlay::LaunchOptions* overlayOptions,
                             const thirdperson::Settings* viewSettings,
                             thirdperson::LiveSession* viewLive, float sourceAirAcceleration,
                             std::string* quickloadStatus, const game_paths::SaveFile* startupSave,
                             bool* quickloadInstalled) {
        if (quickloadInstalled) *quickloadInstalled = false;
        if (quickloadStatus) quickloadStatus->clear();
        if (childProcess) *childProcess = nullptr;
        if (childPid) *childPid = 0;
        if (dynamicFovInstalled) *dynamicFovInstalled = false;
        if (dynamicFovWarning) dynamicFovWarning->clear();
        if (exePath.empty()) { fatalError = "Game executable path is empty."; return false; }

        bool fovCandidate = enableDynamicFov;
        const auto selected_type = [&](const char* type) {
            return std::any_of(definitions.begin(), definitions.end(), [&](const JsonValue& def) {
                return def.str("type") == type &&
                       std::find(enabledIds.begin(), enabledIds.end(), def.str("id")) != enabledIds.end();
            });
        };
        const bool keyboardCandidate = selected_type("keyboard_layout");
        const bool roundedCursor = selected_type("fix_clipped_cursor");
        HeldFile cursorArchive;
        if (roundedCursor && !stock_cursor(workingDir,cursorArchive)) {
            fatalError = "Fix clipped cursor: stock cursor assets unavailable or overridden. Disable this option to launch.";
            return false;
        }
        const bool thirdPersonCandidate = selected_type("third_person");
        const bool headBobCandidate = selected_type("zero_head_bob");
        const bool loadingCandidate = selected_type(loading::patchId);
        const bool notesCandidate = selected_type("pda_notes") || selected_type("pda_stashes") ||
                                    selected_type("pda_artifacts") || selected_type("pda_items");
        const bool stashCandidate = notesCandidate; // Notes may have linked collection goals.
        const bool pdaCandidate = selected_type("pda_wiki") || notesCandidate;
        const bool rollingCandidate = overlayOptions && overlayOptions->rolling;
        const bool loadingHooks = loadingCandidate || notesCandidate;
        const char* loadingLabel = loadingCandidate ? "Enhanced loading screen" : "PDA text font";
        if ((pdaCandidate && !overlayOptions) || (overlayOptions &&
            (!overlayOptions->session || !childProcess || !childPid ||
             (!overlay::valid_hotkey(overlayOptions->hotkey) &&
              !((pdaCandidate || rollingCandidate || overlayOptions->record) && overlayOptions->hotkey == overlay::Hotkey{}))))) {
            fatalError = "Invalid overlay launch settings.";
            return false;
        }
        loading::Request loadingRequest;
        loadingRequest.features = (loadingCandidate ? loading::Enhanced : 0u) |
                                  (notesCandidate ? loading::NotesFont : 0u);
        crosshairfallback::Payload loadingPayload;
        bool quickCandidate = selected_type(quickload::patchId);
        quickload::InitRequest quickRequest;
        crosshairfallback::Payload quickPayload;
        const auto disableQuickload = [&](const std::string& reason) {
            quickCandidate = false;
            const auto message = "Quickload unavailable: " + reason;
            log_line(log, message, true);
            if (quickloadStatus) *quickloadStatus = message;
        };
        if (quickCandidate) {
            std::string reason;
            if (!quickPayload.verify(reason, quickload::initExport)) disableQuickload(reason);
        }
        const bool decayRequested = selected_type(artifactdecay::patchId);
        bool decayCandidate = decayRequested && overlayOptions && overlay::valid_hotkey(overlayOptions->hotkey);
        if (decayRequested && !decayCandidate)
            log_line(log, "Artifact decay: assign an in-game overlay hotkey to use the readout.", true);
        sourcemovement::InitRequest sourceMovementRequest;
        sourceMovementRequest.features = 0;
        if (selected_type("source_air_strafing")) sourceMovementRequest.features |= sourcemovement::AirStrafing;
        if (selected_type("source_bunny_hopping")) {
            sourceMovementRequest.features |= sourcemovement::BunnyHopping;
            if (selected_type("source_hold_to_hop")) sourceMovementRequest.features |= sourcemovement::HoldToHop;
        }
        const bool sourceMovementCandidate = sourceMovementRequest.features != 0;
        if (!sourcemovement::valid_air_acceleration(sourceAirAcceleration)) {
            fatalError = "Invalid Source air acceleration.";
            return false;
        }
        sourceMovementRequest.airAcceleration = sourceAirAcceleration;
        if (unarmedScaleExponent < -1 || unarmedScaleExponent > 2) {
            fatalError = "Invalid Unarmed reticle scale.";
            return false;
        }
        if (armedProfile && !crosshair::valid_appearance(*armedProfile, fatalError)) return false;
        const bool live = crosshairOptions && crosshairOptions->live;
        const float spreadSpeed = crosshairOptions ? crosshairOptions->spreadSpeed : 0.0f;
        if (!crosshair::valid_spread_speed(spreadSpeed)) {
            fatalError = "Invalid spread response speed.";
            return false;
        }
        const auto* texture = crosshairOptions ? crosshairOptions->texture : nullptr;
        const bool installArmed = live || armedProfile;
        const bool loadRenderer = installArmed || texture;
        if (live && (!crosshairOptions->initial || !childProcess ||
                     !crosshair::valid_settings(*crosshairOptions->initial, fatalError))) {
            fatalError = "Invalid live crosshair options.";
            return false;
        }
        const bool reticleCandidate = loadRenderer || unarmedScaleExponent != 0 || spreadSpeed != 0.0f;
        uint64_t liveAddress = 0, unarmedTextureSlot = 0;
        crosshair::LiveSession liveSession;
        const int requiredLoadPatchCount = keyboardCandidate + roundedCursor + reticleCandidate + thirdPersonCandidate +
            headBobCandidate + sourceMovementCandidate + loadingCandidate + pdaCandidate + rollingCandidate;
        const int loadPatchCount = requiredLoadPatchCount + decayCandidate + quickCandidate;
        const std::string loadPatch = loadPatchCount > 1 ? "Game patches" :
            keyboardCandidate ? "Keyboard layout patch" : roundedCursor ? "Fix clipped cursor" : thirdPersonCandidate ? "Better third person" :
            headBobCandidate ? "Fix zero head bob" : sourceMovementCandidate ? "Source movement" :
            decayCandidate ? "Artifact decay" : quickCandidate ? "Quickload" :
            loadingCandidate ? "Enhanced loading screen" : pdaCandidate ? "PDA tabs" :
            rollingCandidate ? "Quicksave slots" : "Crosshair";
        crosshairfallback::Payload reticlePayload;
        crosshairfallback::Payload overlayPayload;
        crosshairfallback::Payload thirdPersonPayload;
        crosshairfallback::Payload headBobPayload;
        crosshairfallback::Payload sourceMovementPayload;
        thirdperson::InitRequest thirdPersonRequest;
        headbob::InitRequest headBobRequest;
#ifdef OP2_SOURCE_HOP_DIAGNOSTICS
        if (sourceMovementCandidate) {
            wchar_t traceOnly[2]{};
            sourceMovementRequest.observeOnly =
                GetEnvironmentVariableW(L"OP2_SOURCE_MOVEMENT_TRACE_ONLY", traceOnly, 2) == 1 &&
                traceOnly[0] == L'1';
        }
#endif
        thirdperson::LiveSession viewSession;
        if (thirdPersonCandidate && viewSettings) {
            if (!thirdperson::valid_settings(*viewSettings)) {
                fatalError = "Better third person: invalid View settings.";
                return false;
            }
            thirdPersonRequest.settings = *viewSettings;
        }
        overlay::Session overlaySession;
        overlay::InitRequest overlayRequest;
        uint64_t reticleGameBase = 0;
        crosshairarmed::RelaySlots armedSlots{};
        auto disableFov = [&](const std::string& why) {
            fovCandidate = false;
            if (dynamicFovWarning) *dynamicFovWarning = why;
            log_line(log, "Dynamic FOV unavailable: " + why, true);
        };
        HeldFile engineFile, startupGameFile; std::string verificationError;
        if (loadPatchCount && !verify_file(exePath, widefov::kEngineHash, engineFile, verificationError)) {
            if (requiredLoadPatchCount || decayCandidate) {
                fatalError = loadPatch + ": " + verificationError; return false;
            }
            disableQuickload(verificationError);
        }
        if (requiredLoadPatchCount || decayCandidate || quickCandidate) {
            // Use the same Win32 ANSI path semantics as CreateProcessA and
            // verify_file(string), rather than mixing in filesystem UTF-8.
            DWORD length = GetFullPathNameA(exePath.c_str(), 0, nullptr, nullptr);
            std::vector<char> absolute(static_cast<size_t>(length) + 1);
            char* name = nullptr;
            const DWORD copied = length ? GetFullPathNameA(exePath.c_str(),
                static_cast<DWORD>(absolute.size()), absolute.data(), &name) : 0;
            if (!copied || copied >= absolute.size() || !name) {
                fatalError = loadPatch + ": cannot resolve the sibling game DLL."; return false;
            }
            const std::string dll = std::string(absolute.data(), name) + "xrGame.dll";
            if (!verify_file(dll, widefov::kGameHash, startupGameFile, verificationError)) {
                if (requiredLoadPatchCount) {
                    fatalError = loadPatch + ": " + verificationError;
                    return false;
                }
                if (quickCandidate) disableQuickload(verificationError);
                if (decayCandidate) log_line(log, "Artifact decay unavailable: " + verificationError, true);
                decayCandidate = false;
            }
        }
        std::vector<wchar_t> quickEnvironment;
        if ((quickCandidate || loadingCandidate || pdaCandidate) && !quickload::child_environment(quickEnvironment)) {
            if (loadingCandidate || pdaCandidate) {
                fatalError = loadPatch + ": cannot prepare the game launch environment.";
                return false;
            }
            disableQuickload("Cannot prepare the game launch environment.");
        }
        const bool preparedEnvironment = quickCandidate || loadingCandidate || pdaCandidate;
        const bool installAtLoad = requiredLoadPatchCount || decayCandidate || quickCandidate;
        if (fovCandidate && !installAtLoad && !verify_file(exePath, widefov::kEngineHash, engineFile, verificationError))
            disableFov(verificationError);
        if (loadRenderer && !reticlePayload.verify(fatalError)) return false;
        if (loadingHooks && !loadingPayload.verify(fatalError, loading::initExport)) {
            fatalError = std::string(loadingLabel) + ": " + fatalError;
            return false;
        }
        if (thirdPersonCandidate && !thirdPersonPayload.verify(fatalError, thirdperson::initExport)) {
            fatalError = "Better third person: " + fatalError;
            return false;
        }
        if (headBobCandidate && !headBobPayload.verify(fatalError, headbob::initExport)) {
            fatalError = "Fix zero head bob: " + fatalError;
            return false;
        }
        if (sourceMovementCandidate && !sourceMovementPayload.verify(fatalError, sourcemovement::initExport)) {
            fatalError = "Source movement: " + fatalError;
            return false;
        }
        if (overlayOptions) {
            if (engineFile.value == INVALID_HANDLE_VALUE &&
                !verify_file(exePath, widefov::kEngineHash, engineFile, fatalError)) return false;
            if (!overlayPayload.verify(fatalError, overlay::initExport)) return false;
        }

        STARTUPINFOA si{};
        si.cb = sizeof(si);
        PROCESS_INFORMATION pi{};
        std::string cmdline = exePath;
        if (startupSave) {
            const auto save = game_paths::recheck_save(workingDir, *startupSave);
            if (save.filename.empty()) {
                fatalError = save.reason;
                return false;
            }
            // xrCore reads the entire raw line into 512 bytes. Spaces inside
            // server(...) are literal; quoting the save would change its name.
            cmdline = "\"" + exePath + "\" -start server(" + save.stem + "/single/alife/load)";
            if (cmdline.size() >= 512) {
                fatalError = "The game path and save name are too long for automatic loading.";
                return false;
            }
        }
        const char* cwd = workingDir.empty() ? nullptr : workingDir.c_str();
        const DWORD flags = CREATE_SUSPENDED | (installAtLoad ? DEBUG_ONLY_THIS_PROCESS : 0)
                            | (preparedEnvironment ? CREATE_UNICODE_ENVIRONMENT : 0);
        if (!CreateProcessA(exePath.c_str(), cmdline.data(), nullptr, nullptr, FALSE,
                            flags, preparedEnvironment ? quickEnvironment.data() : nullptr, cwd, &si, &pi)) {
            fatalError = "CreateProcess failed (Win32 error " + std::to_string(GetLastError()) + ").";
            return false;
        }

        uint64_t gameBase = 0;
        if (!image_base(pi.hProcess, gameBase)) {
            log_line(log, "Cannot read the child's PEB image base", true);
            TerminateProcess(pi.hProcess, 1);
            if (installAtLoad) DebugActiveProcessStop(pi.dwProcessId);
            CloseHandle(pi.hThread); CloseHandle(pi.hProcess);
            fatalError = "Could not read the suspended process image base.";
            return false;
        }
        log_line(log, "Game process created suspended (pid " + std::to_string(pi.dwProcessId) +
            ", base " + [&]() { char b[32]; std::snprintf(b, sizeof(b), "0x%llx", (unsigned long long)gameBase); return std::string(b); }() + ")");

        bool ok = true;
        std::vector<const JsonValue*> deferred;

        if (thirdPersonCandidate && viewLive &&
            !viewSession.map(pi.hProcess, thirdPersonRequest.settings, thirdPersonRequest.live))
            log_line(log, "View: live settings mapping unavailable; launch settings will still apply.", true);

        if (overlayOptions) {
            overlay::RemotePages pages;
            ok = overlaySession.map(pi.hProcess, overlayOptions->hotkey, pages, fatalError, overlayOptions->record) &&
                overlay::install(pi.hProcess, engineFile.value, gameBase, overlayRequest.slots, fatalError);
            overlayRequest.recorder = pages.recorder;
            overlayRequest.engine = gameBase;
            overlayRequest.status = pages.status;
            overlayRequest.requests = pages.requests;
        }
        if (ok && headBobCandidate) {
            headBobRequest.engine = gameBase;
            ok = headbob::install(pi.hProcess, engineFile.value, gameBase, headBobRequest.slot, fatalError);
        }

        if (ok && live && !liveSession.map(pi.hProcess, *crosshairOptions->initial, liveAddress, fatalError)) {
            log_line(log, fatalError, true);
            TerminateProcess(pi.hProcess, 1);
            DebugActiveProcessStop(pi.dwProcessId);
            CloseHandle(pi.hThread);
            CloseHandle(pi.hProcess);
            return false;
        }

        // The cursor hook must be installed before the game loop starts.
        for (const JsonValue& def : definitions) {
            if (!ok) break;
            std::string id = def.str("id");
            // Old patch lists may still contain these IDs. Only the explicit
            // next-launch FOV setting can enable the combined feature.
            if (id == "dynamic_fov" || id == "wide_fov_render") continue;
            if (std::find(enabledIds.begin(), enabledIds.end(), id) == enabledIds.end()) continue;
            std::string type = def.str("type");
            if (type == "code_stub") {
                log_line(log, "Applying: " + def.str("name", id));
                if (!apply_cursor_stub(pi.hProcess, def, gameBase, log)) { ok = false; break; }
            } else if (type == "memory") {
                deferred.push_back(&def);
            } else if (type == "keyboard_layout" || type == "third_person" || type == "zero_head_bob" ||
                       type == quickload::patchId || type == loading::patchId || type == "pda_wiki" || type == "pda_notes" ||
                       type == "pda_stashes" || type == "pda_artifacts" || type == "pda_items" || type == "fix_clipped_cursor" ||
                       type == "source_air_strafing" || type == "source_bunny_hopping" ||
                       type == "source_hold_to_hop" || type == artifactdecay::patchId) {
                // Verified startup patches are installed outside this loop.
            } else {
                log_line(log, "Unknown patch type: " + type, true);
                ok = false;
                break;
            }
        }

        if (ok && keyboardCandidate) {
            log_line(log, "Keyboard layout: installing console guards before startup.");
            if (!keyboardlayout::install_engine(pi.hProcess, gameBase, fatalError)) ok = false;
        }

        if (!ok) {
            log_line(log, "Patch failed - terminating the game process.", true);
            TerminateProcess(pi.hProcess, 1);
            if (installAtLoad) DebugActiveProcessStop(pi.dwProcessId);
            CloseHandle(pi.hThread); CloseHandle(pi.hProcess);
            if (fatalError.empty()) fatalError = "One or more patches failed verification. See the log for details.";
            return false;
        }

        if (installAtLoad) {
            log_line(log, loadPatch + ": waiting for xrGame.dll's pre-initialization load event.");
            HeldFile rendererFile;
            const auto installWorld = [&](HANDLE file, uint64_t base, std::string& error) {
                if (quickRequest.renderer || overlayRequest.decayWorldSlot) {
                    error = "Repeated R2 renderer load during startup.";
                    return false;
                }
                wchar_t path[32768]{};
                const auto length = GetFinalPathNameByHandleW(file, path, std::size(path), FILE_NAME_NORMALIZED);
                std::string reason;
                BY_HANDLE_FILE_INFORMATION loaded{}, verified{};
                if (!length || length >= std::size(path) ||
                    !verify_file(std::wstring(path, length), artifactdecay::boundary::rendererHash, rendererFile, reason) ||
                    !GetFileInformationByHandle(file, &loaded) ||
                    !GetFileInformationByHandle(rendererFile.value, &verified) ||
                    loaded.dwVolumeSerialNumber != verified.dwVolumeSerialNumber ||
                    loaded.nFileIndexHigh != verified.nFileIndexHigh || loaded.nFileIndexLow != verified.nFileIndexLow) {
                    log_line(log, "R2 image could not be verified; renderer features unavailable.", true);
                    return true;
                }
                if (quickCandidate) quickRequest.renderer = base;
                if (!decayCandidate) return true;
                const auto result = overlay::install_decay_world(pi.hProcess, rendererFile.value, base,
                                                                 overlayRequest.decayWorldSlot, reason);
                if (result == overlay::WorldInstall::Unsafe) {
                    error = "Artifact decay boundary: " + reason;
                    return false;
                }
                if (result == overlay::WorldInstall::Installed) overlayRequest.decayRenderer = base;
                else log_line(log, "Artifact decay boundary: " + reason, true);
                return true;
            };
            const auto install = [&](HANDLE file, uint64_t xrBase, std::string& error) {
                BY_HANDLE_FILE_INFORMATION expected{}, actual{};
                if (!GetFileInformationByHandle(startupGameFile.value, &expected) ||
                    !GetFileInformationByHandle(file, &actual) ||
                    expected.dwVolumeSerialNumber != actual.dwVolumeSerialNumber ||
                    expected.nFileIndexHigh != actual.nFileIndexHigh || expected.nFileIndexLow != actual.nFileIndexLow) {
                    error = loadPatch + ": the loader selected a different game DLL than the verified, locked file.";
                    return false;
                }
                reticleGameBase = xrBase;
                if (roundedCursor && !install_cursor_rect(pi.hProcess,xrBase)) {
                    error = "Fix clipped cursor: could not verify the native cursor rectangle.";
                    return false;
                }
                if (quickCandidate) {
                    quickRequest.game = xrBase;
                    quickRequest.engine = gameBase;
                    quickRequest.thread = pi.dwThreadId;
                    std::string reason;
                    const auto result = quickload::install(pi.hProcess, startupGameFile.value, engineFile.value,
                                                           rendererFile.value, quickRequest, reason);
                    if (result == quickload::Install::Unsafe) {
                        error = "Quickload: " + reason;
                        return false;
                    }
                    if (result == quickload::Install::Unavailable) disableQuickload(reason);
                }
                // Quickload verifies the stock registration loop before these
                // separate observers are installed on its iterator increments.
                if (loadingHooks) {
                    loadingRequest.game = xrBase;
                    loadingRequest.engine = gameBase;
                    loadingRequest.thread = pi.dwThreadId;
                    if (!loading::install(pi.hProcess, startupGameFile.value, engineFile.value,
                                          loadingRequest, error)) {
                        error = std::string(loadingLabel) + ": " + error;
                        return false;
                    }
                }
                headBobRequest.game = xrBase;
                if (!crosshairresize::install_options(pi.hProcess, startupGameFile.value, xrBase,
                        unarmedScaleExponent, liveAddress, texture != nullptr, unarmedTextureSlot, error))
                    return false;
                if (installArmed) {
                    if (!crosshairarmed::install_relays(pi.hProcess, startupGameFile.value, xrBase,
                                                        armedSlots, error)) return false;
                }
                const uint64_t spreadWord = liveAddress ? liveAddress + offsetof(crosshair::LiveState, spreadSpeedBits) : 0;
                if (!crosshairarmed::install_spread(pi.hProcess, startupGameFile.value, xrBase,
                                                   spreadSpeed, spreadWord, error)) return false;
                if (rollingCandidate) {
                    overlayRequest.rollingGame=xrBase;
                    overlayRequest.rollingThread=pi.dwThreadId;
                    overlayRequest.engine=gameBase;
                    if (!overlay::install_slots(pi.hProcess,startupGameFile.value,engineFile.value,overlayRequest,error))
                        return false;
                }
                if (thirdPersonCandidate) {
                    thirdPersonRequest.game = xrBase;
                    thirdPersonRequest.engine = gameBase;
                    if (!thirdperson::install(pi.hProcess, startupGameFile.value, xrBase,
                                              thirdPersonRequest.slots, error)) return false;
                }
                if (sourceMovementCandidate) {
                    sourceMovementRequest.engine = gameBase;
                    sourceMovementRequest.game = xrBase;
                    if (!sourcemovement::install(pi.hProcess, startupGameFile.value, xrBase,
                            sourceMovementRequest.features, sourceMovementRequest.slots, error)) return false;
                }
                if (pdaCandidate) {
                    if (!overlay::install_wiki(pi.hProcess, startupGameFile.value, xrBase,
                                               engineFile.value, gameBase, overlayRequest.wikiSlot,
                                               overlayRequest.wikiCursorSlot, error)) return false;
                    overlayRequest.wikiGame = xrBase;
                }
                if ((decayCandidate || stashCandidate) && !overlay::install_decay(pi.hProcess, startupGameFile.value, xrBase,
                                                              overlayRequest.decaySlot, error))
                    return false;
                return !keyboardCandidate || keyboardlayout::install_game(pi.hProcess, gameBase, xrBase, error);
            };
            if (!startup::install_at_load(pi, L"xrGame.dll", install, fatalError, 20000,
                                          (decayCandidate || quickCandidate) ? L"xrRender_R2.dll" : nullptr, installWorld)) {
                log_line(log, loadPatch + " failed: " + fatalError, true);
                CloseHandle(pi.hThread); CloseHandle(pi.hProcess); return false;
            }
            if (keyboardCandidate)
                log_line(log, "Keyboard layout: Windows controls text layout; OS label installed.");
            if (unarmedScaleExponent != 0)
                log_line(log, "Unarmed reticle: native quad scale installed.");
            if (live || spreadSpeed != 0.0f)
                log_line(log, "Armed reticle: spread response override available.");
            if (loadRenderer) {
                const auto initial = armedProfile ? *armedProfile : crosshair::Appearance{};
                const auto request = crosshairarmed::make_request(reticleGameBase, armedSlots, initial,
                                                                  liveAddress, unarmedTextureSlot);
                if (!reticlePayload.start(pi.hProcess, request, fatalError, texture)) {
                    log_line(log, fatalError, true);
                    TerminateProcess(pi.hProcess, 1);
                    WaitForSingleObject(pi.hProcess, 5000);
                    CloseHandle(pi.hThread);
                    CloseHandle(pi.hProcess);
                    return false;
                }
                if (installArmed) log_line(log, "Armed reticle: custom renderer and both draw relays verified.");
                if (live) log_line(log, "Crosshair: live Armed profile and Unarmed scale enabled.");
                if (texture) log_line(log, "Unarmed reticle: exported DDS loaded for the native quad.");
            }
            HeldFile quickCore;
            HeldFile quickLua;
            if (quickCandidate) {
                std::wstring path;
                size_t size = 0;
                if (!module_base_toolhelp(pi.dwProcessId, "xrLua.dll", quickRequest.lua, size, path) ||
                    !verify_file(path, "F47CA5E91B5FBFD859A271E28FCE35D337DE0D19035F7BF70C44790270F8D6AC",
                                 quickLua, verificationError))
                    disableQuickload("unverified script runtime");
            }
            if (quickCandidate || loadingHooks || rollingCandidate) {
                constexpr char coreHash[] = "F2F92E1771960B2BAD083A0DF338CF2D5E6C45A68C25045A3BFF2879F6D071CC";
                std::wstring path;
                size_t size = 0;
                LARGE_INTEGER offset{};
                offset.QuadPart = 0x22800;
                unsigned char disk[0xdf], liveDecoder[sizeof(disk)];
                DWORD read = 0;
                SIZE_T copied = 0;
                const bool coreVerified = module_base_toolhelp(pi.dwProcessId, "xrCore.dll", quickRequest.core, size, path)
                    && verify_file(path, coreHash, quickCore, verificationError);
                if (loadingHooks && coreVerified) loadingRequest.core = quickRequest.core;
                if (rollingCandidate && coreVerified &&
                    overlay::verify_slot_readers(pi.hProcess,quickCore.value,quickRequest.core)) {
                    overlayRequest.rollingGame = reticleGameBase;
                    overlayRequest.rollingCore = quickRequest.core;
                }
                if (quickCandidate && (!coreVerified || !SetFilePointerEx(quickCore.value, offset, nullptr, FILE_BEGIN) ||
                    !ReadFile(quickCore.value, disk, sizeof(disk), &read, nullptr) || read != sizeof(disk) ||
                    !ReadProcessMemory(pi.hProcess, reinterpret_cast<void*>(quickRequest.core + 0x23400),
                                       liveDecoder, sizeof(disk), &copied) || copied != sizeof(disk) ||
                    std::memcmp(disk, liveDecoder, sizeof(disk))))
                    disableQuickload("could not verify the loaded xrCore normal decoder");
            }
            const char* failedPayload = nullptr;
            if (rollingCandidate && !overlayRequest.rollingCore) {
                fatalError = "cannot verify xrCore.dll";
                failedPayload = "Quicksave slots";
            } else if (loadingHooks && !loadingRequest.core) {
                fatalError = "cannot verify xrCore.dll";
                failedPayload = loadingLabel;
            } else if (thirdPersonCandidate && !thirdPersonPayload.start_third_person(pi.hProcess, thirdPersonRequest, fatalError))
                failedPayload = "Better third person";
            else if (headBobCandidate && !headBobPayload.start_head_bob(pi.hProcess, headBobRequest, fatalError))
                failedPayload = "Fix zero head bob";
            else if (sourceMovementCandidate &&
                     !sourceMovementPayload.start_source_movement(pi.hProcess, sourceMovementRequest, fatalError))
                failedPayload = "Source movement";
            else if (quickCandidate && !quickPayload.start_quickload(pi.hProcess, quickRequest, fatalError))
                failedPayload = "Quickload";
            else if (loadingHooks && !loadingPayload.start_loading(pi.hProcess, loadingRequest, fatalError))
                failedPayload = loadingLabel;
            if (failedPayload) {
                fatalError = std::string(failedPayload) + ": " + fatalError;
                log_line(log, fatalError, true);
                TerminateProcess(pi.hProcess, 1);
                WaitForSingleObject(pi.hProcess, 5000);
                CloseHandle(pi.hThread);
                CloseHandle(pi.hProcess);
                return false;
            }
            if (thirdPersonCandidate)
                log_line(log, "Better third person: shoulder camera and native ADS relays verified.");
            if (headBobCandidate)
                log_line(log, "Fix zero head bob: verified first-person camera relay.");
            if (sourceMovementCandidate) {
                log_line(log, sourceMovementRequest.observeOnly ? "Source movement: native trace only." :
                         "Source movement: verified local movement relays.");
                if (sourceMovementRequest.features & sourcemovement::BunnyHopping)
                    log_line(log, sourceMovementRequest.features & sourcemovement::HoldToHop ?
                             "Source movement: hold-to-hop selected." : "Source movement: timed hops selected.");
            }
            if (quickCandidate) {
#if defined(OP2_QUICKLOAD_SHADOW) && !defined(OP2_QUICKLOAD_SCRIPT_TRIAL)
                const std::string message = "Quickload: native hooks verified. Script comparison armed; stock results only.";
#else
                const std::string message = quickRequest.renderer ?
                    "Quickload: native hooks active. Only matching scripts and R2 textures are accelerated." :
                    "Quickload: native hooks active. Only matching scripts are accelerated. Stock textures (verified R2 unavailable).";
#endif
                log_line(log, message);
                if (quickloadInstalled) *quickloadInstalled = true;
                if (quickloadStatus) *quickloadStatus = message;
            }
            if (loadingCandidate) log_line(log, "Enhanced loading screen: activity and display hooks verified.");
            log_line(log, "Startup debugger detached.");
        } else if (ResumeThread(pi.hThread) == (DWORD)-1) {
            DWORD error = GetLastError();
            TerminateProcess(pi.hProcess, 1);
            CloseHandle(pi.hThread); CloseHandle(pi.hProcess);
            fatalError = "Could not resume the game thread (Win32 error " + std::to_string(error) + ").";
            return false;
        }

        // xrGame.dll is loaded dynamically during engine startup. Keyboard
        // hooks have already been installed at its LOAD_DLL debug stop; the
        // older pause/FOV features retain their existing deferred path.
        if (!deferred.empty() || fovCandidate) {
            uint64_t xrBase = 0, xrSize = 0;
            std::wstring xrPath;
            bool found = false;
            const auto deadline = GetTickCount64() + 5000;
            do {
                if (module_base_toolhelp(pi.dwProcessId, "xrGame.dll", xrBase, xrSize, xrPath)) {
                    found = true;
                    break;
                }
                // A PEB lookup alone doesn't supply the file path FOV must verify.
                if (!deferred.empty() && !found)
                    found = module_base(pi.hProcess, pi.dwProcessId, "xrGame.dll", xrBase, xrSize);
                if (found && !fovCandidate) break;
                if (WaitForSingleObject(pi.hProcess, 0) != WAIT_TIMEOUT) break;
                Sleep(50);
            } while (GetTickCount64() < deadline);
            if (fovCandidate && xrPath.empty())
                disableFov("Could not identify the loaded xrGame.dll within 5 seconds.");
            if (!found) {
                if (!deferred.empty()) {
                    log_line(log, "xrGame.dll did not load within 5 seconds", true);
                    ok = false;
                }
            } else {
                for (const JsonValue* def : deferred) {
                    log_line(log, "Applying: " + def->str("name", def->str("id")));
                    if (!apply_memory_patch(pi.hProcess, *def, xrBase, log)) { ok = false; break; }
                }
                if (ok && fovCandidate) {
                    std::string error;
                    const FovInstall result = install_dynamic_fov(pi.hProcess, gameBase, xrBase, xrSize, xrPath, error);
                    if (result == FovInstall::Installed) {
                        if (dynamicFovInstalled) *dynamicFovInstalled = true;
                        log_line(log, "Dynamic FOV: verified both images; sky and conditional near-plane corrections installed.");
                    } else {
                        disableFov(error);
                        if (result == FovInstall::Unsafe) ok = false;
                    }
                }
            }
        }

        if (!ok) {
            log_line(log, "Patch failed - terminating the game process.", true);
            TerminateProcess(pi.hProcess, 1);
            CloseHandle(pi.hThread); CloseHandle(pi.hProcess);
            fatalError = "One or more patches failed verification. See the log for details.";
            return false;
        }

        if (overlayOptions) {
            HeldFile luaFile;
            if (overlayRequest.decaySlot) {
                constexpr char luaHash[] = "F47CA5E91B5FBFD859A271E28FCE35D337DE0D19035F7BF70C44790270F8D6AC";
                std::wstring path;
                size_t size = 0;
                uint64_t lua = 0;
                if (module_base_toolhelp(pi.dwProcessId, "xrLua.dll", lua, size, path) &&
                    verify_file(path, luaHash, luaFile, verificationError)) {
                    overlayRequest.decayGame = reticleGameBase;
                    overlayRequest.decayLua = lua;
                    overlayRequest.observeStashes = stashCandidate;
                    overlayRequest.observeDecay = decayCandidate;
                } else {
                    overlayRequest.decaySlot = 0; // the relay continues to call the untouched Lua import
                    log_line(log, "PDA/decay observer unavailable: could not verify the loaded xrLua.dll.", true);
                }
            }
            if (!overlayRequest.decaySlot) {
                overlayRequest.decayWorldSlot = 0;
                overlayRequest.decayRenderer = 0;
            }
            if (decayCandidate)
                log_line(log, overlayRequest.decayWorldSlot
                    ? "Artifact decay boundary: verified R2 world pass."
                    : "Artifact decay boundary unavailable: verified R2 world pass required.",
                    !overlayRequest.decayWorldSlot);
            if (!overlayPayload.start_overlay(pi.hProcess, overlayRequest, fatalError)) {
                log_line(log, "Overlay initialization failed: " + fatalError, true);
                TerminateProcess(pi.hProcess, 1);
                WaitForSingleObject(pi.hProcess, 5000);
                CloseHandle(pi.hThread);
                CloseHandle(pi.hProcess);
                return false;
            }
            *overlayOptions->session = std::move(overlaySession);
            log_line(log, "Overlay: native frame and input relays verified.");
        }
        CloseHandle(pi.hThread);
        if (live) *crosshairOptions->live = std::move(liveSession);
        if (viewLive) *viewLive = std::move(viewSession);
        if (childProcess) {
            *childProcess = pi.hProcess;
            if (childPid) *childPid = pi.dwProcessId;
        } else {
            CloseHandle(pi.hProcess);
        }
        return true;
    }
}
