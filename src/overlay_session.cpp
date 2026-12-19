#include "overlay_session.h"

#include <new>
#include <utility>

namespace overlay {
namespace {

using MapView = void* (WINAPI*)(HANDLE, HANDLE, void*, ULONG64, SIZE_T, ULONG, ULONG, void*, ULONG);
using UnmapView = BOOL (WINAPI*)(HANDLE, void*, ULONG);

struct Section {
    HANDLE handle = nullptr;
    void* local = nullptr;
    ~Section() {
        if (local) UnmapViewOfFile(local);
        if (handle) CloseHandle(handle);
    }

    bool create(size_t size) {
        handle = CreateFileMappingW(INVALID_HANDLE_VALUE, nullptr, PAGE_READWRITE, 0,
                                    static_cast<DWORD>(size), nullptr);
        if (!handle) return false;
        local = MapViewOfFile(handle, FILE_MAP_WRITE, 0, 0, size);
        return local != nullptr;
    }
};

} // namespace

Session::Session(Session&& other) noexcept
    : status_(std::exchange(other.status_, nullptr)), requests_(std::exchange(other.requests_, nullptr)),
      recorder_(other.take_recorder()) {}

Session& Session::operator=(Session&& other) noexcept {
    if (this != &other) {
        reset();
        status_ = std::exchange(other.status_, nullptr);
        requests_ = std::exchange(other.requests_, nullptr);
        recorder_ = other.take_recorder();
    }
    return *this;
}

diagnostics::Ring* Session::take_recorder() noexcept { return std::exchange(recorder_, nullptr); }

bool Session::map(HANDLE child, const Hotkey& hotkey, RemotePages& pages, std::string& error, bool record) {
    reset();
    pages = {};
    const auto kernel = GetModuleHandleW(L"KernelBase.dll");
    const auto map = kernel ? reinterpret_cast<MapView>(GetProcAddress(kernel, "MapViewOfFile3")) : nullptr;
    const auto unmap = kernel ? reinterpret_cast<UnmapView>(GetProcAddress(kernel, "UnmapViewOfFile2")) : nullptr;
    if (!map || !unmap) {
        error = "Overlay requires Windows 10 version 1803 or later.";
        return false;
    }
    Section status, requests;
    if (!status.create(sizeof(Status)) || !requests.create(sizeof(Requests))) {
        error = "Cannot create overlay session sections.";
        return false;
    }
    auto* config = new (status.local) Status{hotkey};
    new (requests.local) Requests{};

    const auto* readRequests = static_cast<const Requests*>(
        MapViewOfFile(requests.handle, FILE_MAP_READ, 0, 0, sizeof(Requests)));
    if (!readRequests) {
        error = "Cannot map overlay requests for the launcher.";
        return false;
    }
    void* remoteStatus = map(status.handle, child, nullptr, 0, 0, 0, PAGE_READONLY, nullptr, 0);
    void* remoteRequests = remoteStatus
        ? map(requests.handle, child, nullptr, 0, 0, 0, PAGE_READWRITE, nullptr, 0) : nullptr;
    if (!remoteRequests) {
        if (remoteStatus) unmap(child, remoteStatus, 0);
        UnmapViewOfFile(readRequests);
        error = "Cannot map overlay session sections in the game.";
        return false;
    }
    if (record) {
        Section section;
        if (section.create(sizeof(diagnostics::Ring))) {
            auto* ring = new (section.local) diagnostics::Ring{};
            if (auto* remote = map(section.handle, child, nullptr, 0, 0, 0, PAGE_READWRITE, nullptr, 0)) {
                pages.recorder = reinterpret_cast<uint64_t>(remote);
                recorder_ = ring;
                section.local = nullptr;
            }
        }
        if (!recorder_) {
            unmap(child, remoteRequests, 0);
            unmap(child, remoteStatus, 0);
            UnmapViewOfFile(readRequests);
            error = "Cannot allocate the diagnostic recorder. Disable recording and retry.";
            return false;
        }
    }
    pages.status = reinterpret_cast<uint64_t>(remoteStatus);
    pages.requests = reinterpret_cast<uint64_t>(remoteRequests);
    requests_ = readRequests;
    status_ = config;
    status.local = nullptr;
    return true;
}

void Session::reset() noexcept {
    if (recorder_) UnmapViewOfFile(take_recorder());
    // Let the game give input back immediately on graceful shutdown. A killed
    // launcher cannot zero the heartbeat, so the game expires its lease.
    if (status_) {
        status_->heartbeat.store(0, std::memory_order_release);
        UnmapViewOfFile(status_);
    }
    if (requests_) UnmapViewOfFile(requests_);
    status_ = nullptr;
    requests_ = nullptr;
}

} // namespace overlay
