#pragma once

#include "crosshair_live.h"
#include "crosshair_texture.h"

#include <windows.h>
#include <utility>

namespace crosshair {

class LiveSession {
public:
    LiveSession() = default;
    ~LiveSession() { reset(); }
    LiveSession(const LiveSession&) = delete;
    LiveSession& operator=(const LiveSession&) = delete;
    LiveSession(LiveSession&& other) noexcept : local_(std::exchange(other.local_, nullptr)) {}
    LiveSession& operator=(LiveSession&& other) noexcept {
        if (this != &other) {
            reset();
            local_ = std::exchange(other.local_, nullptr);
        }
        return *this;
    }

    bool map(HANDLE child, const Settings& initial, uint64_t& remote, std::string& error);
    void publish(const Settings& settings) noexcept;
    void publish_spread(float speed) noexcept;
    void reset() noexcept;
    bool active() const noexcept { return local_ != nullptr; }

private:
    LiveState* local_ = nullptr;
};

struct LaunchOptions {
    LiveSession* live = nullptr;
    const Settings* initial = nullptr;
    const TexturePixels* texture = nullptr;
    float spreadSpeed = 0.0f;
};

} // namespace crosshair
