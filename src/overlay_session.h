#pragma once

#include "overlay_state.h"
#include "diagnostics.h"

#include <windows.h>
#include <string>

namespace overlay {

struct RemotePages {
    uint64_t status = 0;
    uint64_t requests = 0;
    uint64_t recorder = 0;
};

class Session {
public:
    Session() = default;
    ~Session() { reset(); }
    Session(const Session&) = delete;
    Session& operator=(const Session&) = delete;
    Session(Session&& other) noexcept;
    Session& operator=(Session&& other) noexcept;
    bool map(HANDLE child, const Hotkey& hotkey, RemotePages& pages, std::string& error, bool record = false);
    diagnostics::Ring* take_recorder() noexcept;
    void reset() noexcept;
    Status* status() noexcept { return status_; }
    const Requests* requests() const noexcept { return requests_; }

private:
    Status* status_ = nullptr;
    const Requests* requests_ = nullptr;
    diagnostics::Ring* recorder_ = nullptr;
};

struct LaunchOptions {
    Session* session = nullptr;
    Hotkey hotkey{};
    bool record = false;
    bool rolling = false;
};

} // namespace overlay
