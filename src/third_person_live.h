#pragma once

#include "settings_channel.h"
#include "third_person_settings.h"

namespace thirdperson {

inline constexpr uint64_t previewLifetime = 1500;

struct LiveView {
    Settings committed;
    int32_t previewX = 0, previewY = 0;
    uint64_t previewUntil = 0;

    Settings effective(uint64_t now) const noexcept {
        Settings result = committed;
        if (now < previewUntil && previewUntil - now <= previewLifetime) {
            result.horizontal = previewX;
            result.vertical = previewY;
            if (!valid_settings(result)) return committed;
        }
        return result;
    }
};
static_assert(sizeof(LiveView) == 32);
using LiveChannel = ipc::Channel<LiveView>;

} // namespace thirdperson
