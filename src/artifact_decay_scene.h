#pragma once

#include <cstdint>
#include <cstring>

namespace artifactdecay::boundary {

struct Scene {
    uint64_t level = 0;
    uint64_t actor = 0;
    uint64_t loadStamp = 0;
    uint32_t thread = 0;

    explicit operator bool() const noexcept { return level && actor && loadStamp && thread; }
    bool matches(const Scene& other) const noexcept {
        return *this && level == other.level && actor == other.actor &&
            loadStamp == other.loadStamp && thread == other.thread;
    }
};

inline constexpr uint32_t deviceRva = 0x14b4e0;
inline constexpr uint32_t hwRva = 0x14b8f0;

template<typename T>
T read_field(uint64_t address, uint32_t offset) noexcept {
    T value;
    std::memcpy(&value, reinterpret_cast<const void*>(address + offset), sizeof(value));
    return value;
}

// Call only from the supported engine's local actor update or R2 world
// render callback. The engine updates these objects on the game thread.
inline Scene gameplay_scene(uint64_t engine, uint64_t game, uint32_t thread) noexcept {
    if (!engine || !game || read_field<int>(engine, 0x14ad44) != 1 ||
        read_field<int>(engine + deviceRva, 0xfc) ||
        reinterpret_cast<bool (*)(uint64_t)>(engine + 0xad8a0)(engine + deviceRva)) return {};
    const auto level = read_field<uint64_t>(engine, 0x14b3b0);
    const auto actor = read_field<uint64_t>(game, 0xd453c0);
    if (!level || !actor || !read_field<uint8_t>(level, 0x1e8) ||
        read_field<uint64_t>(level, 0x30) != actor) return {};

    // Same gameplay input/HUD checks as the autowalk reader.
    const auto input = read_field<uint64_t>(engine, 0x14b388);
    if (!input) return {};
    const auto begin = read_field<uint64_t>(input, 0x468);
    const auto end = read_field<uint64_t>(input, 0x470);
    if (!begin || end <= begin || end - begin < 8 || end - begin > 1024 ||
        read_field<uint64_t>(end - 8, 0) != level + 0x10 ||
        read_field<uint64_t>(level, 0x10) != game + 0xbd4f70) return {};
    const auto hud = read_field<uint64_t>(level, 0x1f8);
    if (!hud || read_field<uint64_t>(hud, 0) != game + 0xc51ad0) return {};
    const auto ui = read_field<uint64_t>(hud, 0x18);
    if (!ui || read_field<uint64_t>(ui, 0x18) != read_field<uint64_t>(ui, 0x20)) return {};
    return {level, actor, read_field<uint64_t>(engine, 0x14b428), thread};
}

} // namespace artifactdecay::boundary
