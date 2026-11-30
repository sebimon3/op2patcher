#include "crosshair_live_session.h"

#include <new>

namespace crosshair {

bool LiveSession::map(HANDLE child, const Settings& initial, uint64_t& remote, std::string& error) {
    reset();
    remote = 0;
    using Mapper = PVOID (WINAPI*)(HANDLE, HANDLE, PVOID, ULONG64, SIZE_T, ULONG, ULONG, void*, ULONG);
    const HMODULE kernel = GetModuleHandleW(L"KernelBase.dll");
    const auto mapper = kernel ? reinterpret_cast<Mapper>(GetProcAddress(kernel, "MapViewOfFile3")) : nullptr;
    if (!mapper) {
        error = "Live crosshair editing requires Windows 10 version 1803 or later.";
        return false;
    }
    const HANDLE section = CreateFileMappingW(INVALID_HANDLE_VALUE, nullptr, PAGE_READWRITE, 0,
                                              sizeof(LiveState), nullptr);
    if (!section) {
        error = "Could not create the live crosshair settings mapping.";
        return false;
    }
    void* local = MapViewOfFile(section, FILE_MAP_WRITE, 0, 0, sizeof(LiveState));
    if (local) {
        local_ = new (local) LiveState{};
        publish(initial);
        remote = reinterpret_cast<uint64_t>(mapper(section, child, nullptr, 0, 0, 0, PAGE_READONLY, nullptr, 0));
    }
    CloseHandle(section);
    if (!remote) {
        reset();
        error = "Could not map live crosshair settings into the launched game.";
        return false;
    }
    return true;
}

void LiveSession::publish(const Settings& settings) noexcept {
    if (!local_) return;
    local_->set_armed(encode_armed(settings.customizeArmed, appearance_for(settings, Target::Armed)));
    local_->set_scale(settings.unarmedScaleExponent);
    local_->set_spread_speed(settings.spreadSpeed);
}

void LiveSession::publish_spread(float speed) noexcept {
    if (local_) local_->set_spread_speed(speed);
}

void LiveSession::reset() noexcept {
    if (local_) UnmapViewOfFile(local_);
    local_ = nullptr;
    // The child's read-only view belongs to the child and retains the last
    // published values until it exits, even when the launcher closes.
}

} // namespace crosshair
