#pragma once

#include "third_person_live.h"
#include <utility>
#include <windows.h>

namespace thirdperson {

class LiveSession {
public:
    LiveSession() = default;
    ~LiveSession() { reset(); }
    LiveSession(const LiveSession&) = delete;
    LiveSession& operator=(const LiveSession&) = delete;
    LiveSession& operator=(LiveSession&& other) noexcept {
        if (this != &other) {
            reset();
            local_ = std::exchange(other.local_, nullptr);
        }
        return *this;
    }
    bool map(HANDLE child, const Settings& initial, uint64_t& remote);
    void publish(const Settings& committed, const Settings* preview = nullptr) noexcept;
    void reset() noexcept;
    bool active() const noexcept { return local_ != nullptr; }
private:
    LiveChannel* local_ = nullptr;
};

} // namespace thirdperson
