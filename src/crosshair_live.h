#pragma once

#include "crosshair_settings.h"

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cstring>

namespace crosshair {

// Fixed-width, same-machine x64 wire data. Atomic words keep even a discarded
// read well-defined; the sequence prevents combining two sets of settings.
using ArmedWords = std::array<uint32_t, 17>;

inline ArmedWords encode_armed(bool enabled, const Appearance& value) {
    ArmedWords words{enabled, static_cast<uint32_t>(value.shape), static_cast<uint32_t>(value.length),
        static_cast<uint32_t>(value.gap), static_cast<uint32_t>(value.thickness),
        static_cast<uint32_t>(value.dotSize), value.outline, static_cast<uint32_t>(value.outlineWidth)};
    static_assert(sizeof(Color) == 4 * sizeof(uint32_t));
    std::memcpy(words.data() + 8, &value.color, sizeof(Color));
    std::memcpy(words.data() + 12, &value.outlineColor, sizeof(Color));
    words[16] = static_cast<uint32_t>(value.inwardReach);
    return words;
}

inline Appearance decode_armed(const ArmedWords& words) {
    Appearance value{static_cast<Shape>(words[1]), static_cast<int>(words[2]),
        static_cast<int>(words[3]), static_cast<int>(words[4]), static_cast<int>(words[5]),
        words[6] != 0, {}, {}, static_cast<int>(words[7]), static_cast<int>(words[16])};
    std::memcpy(&value.color, words.data() + 8, sizeof(Color));
    std::memcpy(&value.outlineColor, words.data() + 12, sizeof(Color));
    return value;
}

struct LiveState {
    std::atomic<uint32_t> scaleAddend{0}; // exact IEEE-754 exponent-bit delta, read by native leaf
    std::atomic<uint32_t> sequence{0};
    std::array<std::atomic<uint32_t>, std::tuple_size_v<ArmedWords>> armed{};
    std::atomic<uint32_t> spreadSpeedBits{0};

    // Single writer: the launcher UI thread. Readers never wait on it.
    void set_armed(const ArmedWords& words) noexcept {
        sequence.fetch_add(1);
        for (size_t i = 0; i < words.size(); ++i) armed[i].store(words[i]);
        sequence.fetch_add(1);
    }

    bool read_armed(ArmedWords& words) const noexcept {
        const auto before = sequence.load();
        if (before & 1) return false;
        for (size_t i = 0; i < words.size(); ++i) words[i] = armed[i].load();
        return before == sequence.load();
    }

    void set_scale(int exponent) noexcept {
        if (exponent >= -1 && exponent <= 2)
            scaleAddend.store(static_cast<uint32_t>(exponent) << 23);
    }

    void set_spread_speed(float speed) noexcept {
        uint32_t bits = 0;
        if (speed > 0.0f && valid_spread_speed(speed)) std::memcpy(&bits, &speed, sizeof(bits));
        spreadSpeedBits.store(bits);
    }
};
static_assert(sizeof(std::atomic<uint32_t>) == 4 && std::atomic<uint32_t>::is_always_lock_free);
static_assert(offsetof(LiveState, scaleAddend) == 0);

} // namespace crosshair
