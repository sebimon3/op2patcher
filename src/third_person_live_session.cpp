#include "third_person_live_session.h"
#include <new>

namespace thirdperson {

bool LiveSession::map(HANDLE child, const Settings& initial, uint64_t& remote) {
    reset();
    remote = 0;
    using Mapper = PVOID (WINAPI*)(HANDLE, HANDLE, PVOID, ULONG64, SIZE_T, ULONG, ULONG, void*, ULONG);
    const HMODULE kernel = GetModuleHandleW(L"KernelBase.dll");
    const auto mapper = kernel ? reinterpret_cast<Mapper>(GetProcAddress(kernel, "MapViewOfFile3")) : nullptr;
    if (!mapper) return false;

    const HANDLE section = CreateFileMappingW(INVALID_HANDLE_VALUE, nullptr, PAGE_READWRITE, 0,
                                             sizeof(LiveChannel), nullptr);
    if (!section) return false;
    void* local = MapViewOfFile(section, FILE_MAP_WRITE, 0, 0, sizeof(LiveChannel));
    if (local) {
        local_ = new (local) LiveChannel{};
        publish(initial);
        remote = reinterpret_cast<uint64_t>(mapper(section, child, nullptr, 0, 0, 0,
                                                   PAGE_READONLY, nullptr, 0));
    }
    CloseHandle(section);
    if (!remote) reset();
    return remote != 0;
}

void LiveSession::publish(const Settings& committed, const Settings* preview) noexcept {
    if (!local_) return;
    LiveView snapshot{committed};
    if (preview) {
        snapshot.previewX = preview->horizontal;
        snapshot.previewY = preview->vertical;
        snapshot.previewUntil = GetTickCount64() + previewLifetime;
    }
    local_->publish(snapshot);
}

void LiveSession::reset() noexcept {
    if (local_) UnmapViewOfFile(local_);
    local_ = nullptr;
}

} // namespace thirdperson
