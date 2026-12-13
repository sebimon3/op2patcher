#include "crosshair_fallback_loader.h"
#include "fallback_payload_hash.h"

#include <algorithm>
#include <cstring>

namespace crosshairfallback {
namespace {

constexpr const auto& kPayloadName = crosshairarmed::payloadName;
constexpr const char* kRendererLabel = "Armed reticle: ";

void set_error(std::string& error, const char* text) {
    error = std::string(kRendererLabel) + text;
}

std::string utf8(const std::wstring& text) {
    if (text.empty()) return {};
    const int count = WideCharToMultiByte(CP_UTF8, 0, text.data(), static_cast<int>(text.size()),
                                         nullptr, 0, nullptr, nullptr);
    if (count <= 0) return {};
    std::string result(static_cast<size_t>(count), '\0');
    return WideCharToMultiByte(CP_UTF8, 0, text.data(), static_cast<int>(text.size()),
                               result.data(), count, nullptr, nullptr) == count ? result : std::string{};
}

bool executable_in(HANDLE child, uintptr_t base, uintptr_t address) {
    MEMORY_BASIC_INFORMATION memory{};
    return VirtualQueryEx(child, reinterpret_cast<void*>(address), &memory, sizeof(memory)) == sizeof(memory) &&
        memory.AllocationBase == reinterpret_cast<void*>(base) && memory.Type == MEM_IMAGE &&
        memory.State == MEM_COMMIT && memory.Protect == PAGE_EXECUTE_READ;
}

uintptr_t resolve_load_library(HANDLE child, const wchar_t* apiModule, std::string& error) {
    HMODULE kernel = GetModuleHandleW(apiModule), owner = nullptr;
    const auto proc = kernel ? GetProcAddress(kernel, "LoadLibraryW") : nullptr;
    if (!proc || !GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS |
                                    GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                                    reinterpret_cast<LPCWSTR>(proc), &owner)) {
        error = "cannot identify the local LoadLibraryW owner (Win32 " + std::to_string(GetLastError()) + ").";
        return 0;
    }
    const auto path = rendererimage::canonical_path(rendererimage::module_path(owner));
    rendererimage::LockedFile local;
    rendererimage::RemoteModule remote;
    rendererimage::PeInfo image;
    std::wstring ignored;
    const auto localBase = reinterpret_cast<uintptr_t>(owner);
    const auto localProc = reinterpret_cast<uintptr_t>(proc);
    if (path.empty() || !rendererimage::open_locked_file(path, local, ignored) ||
        !rendererimage::read_pe_file(path, image, ignored) || image.machine != IMAGE_FILE_MACHINE_AMD64 ||
        !rendererimage::is_checked_range(localBase, image.size_of_image, localProc, 1)) {
        error = "cannot verify the local LoadLibraryW owner: " + utf8(ignored);
        return 0;
    }
    // The DLL load debug event can occur while the game loader is publishing
    // its image list. A live PSAPI snapshot during detach is not always ready.
    bool found = false;
    for (unsigned attempt = 0; attempt < 20; ++attempt) {
        if (rendererimage::find_remote_module(child, path, remote, ignored)) { found = true; break; }
        if (WaitForSingleObject(child, 50) != WAIT_TIMEOUT) break;
    }
    if (!found) {
        error = "cannot identify the child's LoadLibraryW owner: " + utf8(ignored);
        return 0;
    }
    if (image.size_of_image != remote.size_of_image ||
        !rendererimage::same_file_identity(local.info().identity, remote.file.identity) ||
        !rendererimage::same_file_content(local.info(), remote.file)) {
        error = "child's LoadLibraryW owner identity or image size differs.";
        return 0;
    }
    const auto remoteBase = reinterpret_cast<uintptr_t>(remote.base);
    const auto remoteProc = remoteBase + (localProc - localBase);
    if (!executable_in(child, remoteBase, remoteProc)) {
        MEMORY_BASIC_INFORMATION memory{};
        VirtualQueryEx(child, reinterpret_cast<void*>(remoteProc), &memory, sizeof(memory));
        error = utf8(rendererimage::module_path(owner)) + " child's LoadLibraryW entry did not have expected image protection (Protect " +
            std::to_string(memory.Protect) + ", Type " + std::to_string(memory.Type) + ").";
        return 0;
    }
    return remoteProc;
}

// A signalled thread no longer holds the argument. On an uncertain wait
// retain its buffer until whole-child termination.
bool call_in_child(HANDLE child, uintptr_t entry, const void* input, size_t length,
                   DWORD& exitCode, std::string& error) {
    std::vector<uint8_t> readback(length);
    auto* arg = VirtualAllocEx(child, nullptr, length, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
    if (!arg) {
        error = "cannot allocate child argument (Win32 " + std::to_string(GetLastError()) + ").";
        return false;
    }
    SIZE_T count = 0;
    const bool ready = WriteProcessMemory(child, arg, input, length, &count) && count == length &&
        ReadProcessMemory(child, arg, readback.data(), length, &count) && count == length &&
        std::memcmp(readback.data(), input, length) == 0;
    HANDLE thread = ready ? CreateRemoteThread(child, nullptr, 0,
        reinterpret_cast<LPTHREAD_START_ROUTINE>(entry), arg, 0, nullptr) : nullptr;
    if (!ready) error = "child argument write/readback failed (Win32 " + std::to_string(GetLastError()) + ").";
    else if (!thread) error = "cannot start the child thread (Win32 " + std::to_string(GetLastError()) + ").";
    const DWORD wait = thread ? WaitForSingleObject(thread, 10000) : WAIT_FAILED;
    if (thread && wait != WAIT_OBJECT_0)
        error = "child thread wait failed or timed out (result " + std::to_string(wait) + ").";
    const bool done = wait == WAIT_OBJECT_0;
    const bool success = done && GetExitCodeThread(thread, &exitCode);
    if (done && !success) error = "cannot read the child thread exit code.";
    if (thread) CloseHandle(thread);
    if (!thread || done) VirtualFreeEx(child, arg, 0, MEM_RELEASE);
    return success;
}

} // namespace

bool Payload::verify(std::string& error, const char* exportName) {
    const auto path = rendererimage::join_path(rendererimage::directory_of(rendererimage::module_path()), kPayloadName);
    std::array<unsigned char,32> expected{};
    rendererimage::PeInfo image;
    std::wstring ignored;
    if (!rendererimage::parse_hex_digest(kExpectedFallbackPayloadHash, expected) ||
        !rendererimage::open_locked_file(path, file_, ignored) || file_.info().sha256 != expected ||
        !rendererimage::read_pe_file(path, image, ignored) || image.machine != IMAGE_FILE_MACHINE_AMD64) {
        set_error(error, "renderer DLL missing or its SHA-256 does not match this launcher.");
        return false;
    }
    // Map locally without executing any initializer to resolve the pinned export.
    const auto module = LoadLibraryExW(path.c_str(), nullptr, DONT_RESOLVE_DLL_REFERENCES);
    const auto entry = reinterpret_cast<uintptr_t>(module ? GetProcAddress(module, exportName) : nullptr);
    const auto base = reinterpret_cast<uintptr_t>(module);
    if (module) FreeLibrary(module);
    if (!module || !rendererimage::is_checked_range(base, image.size_of_image, entry, 1)) {
        set_error(error, "renderer initialization export could not be verified.");
        return false;
    }
    initRva_ = entry - base;
    return true;
}

bool Payload::start_verified(HANDLE child, const void* request, size_t requestSize, DWORD expectedResult,
                             const uint64_t* slots, size_t slotCount, std::string& error, bool sharedHooks) const {
    if (!file_ || !initRva_ ||
        std::find(slots, slots + slotCount, uint64_t{0}) != slots + slotCount) {
        set_error(error, "the install did not return a verified renderer relay.");
        return false;
    }
    std::string failure;
    // The title can leave the public Kernel32 thunk page writable. Prefer the
    // matching KernelBase entry and require an executable, non-writable page
    // in the same verified OS image; never use a writable thunk.
    auto loader = resolve_load_library(child, L"KernelBase.dll", failure);
    if (!loader) {
        std::string publicFailure;
        loader = resolve_load_library(child, L"kernel32.dll", publicFailure);
        if (!loader) failure += " Public API fallback: " + publicFailure;
        else failure.clear();
    }
    DWORD result = 0;
    const auto& path = file_.info().final_path;
    if (!loader || !call_in_child(child, loader, path.c_str(), (path.size() + 1) * sizeof(wchar_t), result, failure)) {
        error = std::string(kRendererLabel) + "DLL load failed: " + failure;
        return false;
    }
    rendererimage::RemoteModule loaded;
    std::wstring ignored;
    if (!rendererimage::find_remote_module(child, path, loaded, ignored) ||
        !rendererimage::same_file_identity(file_.info().identity, loaded.file.identity) ||
        !rendererimage::same_file_content(file_.info(), loaded.file)) {
        error = std::string(kRendererLabel) + "renderer DLL not verified after load (thread returned " +
            std::to_string(result) + "): " + utf8(ignored);
        return false;
    }

    const auto base = reinterpret_cast<uintptr_t>(loaded.base);
    if (initRva_ >= loaded.size_of_image || !executable_in(child, base, base + initRva_) ||
        !call_in_child(child, base + initRva_, request, requestSize, result, failure) || result != expectedResult) {
        error = std::string(kRendererLabel) + "renderer initialization failed: " +
            (failure.empty() ? std::string("invalid initializer entry or result ") + std::to_string(result) : failure);
        return false;
    }
    uintptr_t previousHook = 0;
    for (size_t i = 0; i < slotCount; ++i) {
        uintptr_t hook = 0;
        SIZE_T read = 0;
        if (!ReadProcessMemory(child, reinterpret_cast<const void*>(slots[i]), &hook, sizeof(hook), &read) ||
            read != sizeof(hook) || (!sharedHooks && hook == previousHook) ||
            !rendererimage::is_checked_range(base, loaded.size_of_image, hook, 1) || !executable_in(child, base, hook)) {
            set_error(error, "renderer relay readback did not match the mapped DLL.");
            return false;
        }
        previousHook = hook;
    }
    return true;
}

bool Payload::start_overlay(HANDLE child, const overlay::InitRequest& request, std::string& error) const {
    return start_verified(child, &request, sizeof(request), overlay::initialized,
                          request.slots.data(), request.slots.size(), error, true);
}

bool Payload::start_third_person(HANDLE child, const thirdperson::InitRequest& request, std::string& error) const {
    return start_verified(child, &request, sizeof(request), thirdperson::initialized,
                          request.slots.data(), request.slots.size(), error, true);
}

bool Payload::start_loading(HANDLE child, const loading::Request& request, std::string& error) const {
    if (request.features == loading::NotesFont)
        return start_verified(child, &request, sizeof(request), loading::initialized,
                              &request.slots[loading::Font], 1, error, true);
    return start_verified(child, &request, sizeof(request), loading::initialized,
                          request.slots.data(), request.slots.size(), error, true);
}

bool Payload::start_quickload(HANDLE child, const quickload::InitRequest& request, std::string& error) const {
    return start_verified(child, &request, sizeof(request), quickload::initialized,
                          request.slots.data(), request.renderer ? quickload::Count : quickload::LoadBegin,
                          error, true);
}

bool Payload::start_head_bob(HANDLE child, const headbob::InitRequest& request, std::string& error) const {
    return start_verified(child, &request, sizeof(request), headbob::initialized, &request.slot, 1, error);
}

bool Payload::start_source_movement(HANDLE child, const sourcemovement::InitRequest& request,
                                    std::string& error) const {
    if (!sourcemovement::valid_features(request.features)) {
        set_error(error, "invalid Source movement feature selection.");
        return false;
    }
    sourcemovement::Slots selected{};
    size_t count = 0;
    for (unsigned i = 0; i < request.slots.size(); ++i)
        if (sourcemovement::uses_slot(request.features, i)) selected[count++] = request.slots[i];
    return start_verified(child, &request, sizeof(request), sourcemovement::initialized,
                          selected.data(), count, error, true);
}

bool Payload::start(HANDLE child, const crosshairarmed::InitRequest& request, std::string& error,
                    const crosshair::TexturePixels* texture) const {
    if (static_cast<bool>(request.unarmedSlot) != (texture != nullptr)) {
        set_error(error, "exported texture and its draw relay are both required.");
        return false;
    }
    std::array<uint64_t, 3> slots{};
    size_t count = 0;
    if (request.slots[0] || request.slots[1]) {
        slots[count++] = request.slots[0];
        slots[count++] = request.slots[1];
    }
    if (!texture) {
        if (!count) {
            set_error(error, "no draw relay was selected.");
            return false;
        }
        return start_verified(child, &request, sizeof(request), crosshairarmed::initialized,
                              slots.data(), count, error);
    }
    slots[count++] = request.unarmedSlot;
    std::vector<uint8_t> packet(sizeof(request) + sizeof(*texture));
    std::memcpy(packet.data(), &request, sizeof(request));
    std::memcpy(packet.data() + sizeof(request), texture->data(), sizeof(*texture));
    return start_verified(child, packet.data(), packet.size(), crosshairarmed::initialized,
                          slots.data(), count, error);
}

} // namespace crosshairfallback
