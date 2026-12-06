#pragma once

#include <array>
#include <cstdint>
#include <string_view>

namespace artifactdecay::boundary {

struct Position {
    float x, y, z;
};

struct Zone {
    std::string_view level;
    Position center;
    float radius;
};

// Patched OP2.2 all.spawn (CRC32 3e5d199d) and its game.graph.
// Each named footprint is one sphere whose local center is zero.
inline constexpr Zone zones[] = {
    {"aver", {-301.51f, -9.27f, 34.19f}, 40.05f},
    {"generators", {-38.12f, 32.74f, -464.69f}, 40.05f},
    {"jupiter", {-341.32f, -4.39f, 208.47f}, 40.05f},
    {"l10_radar", {369.92f, -50.78f, -17.44f}, 45.05f},
    {"l11_pripyat", {-29.36f, -0.63f, 234.34f}, 40.05f},
    {"l12u_sarcofag", {71.30f, 0.06f, 6.89f}, 5.05f},
    {"marsh", {-43.563942f, 1.5005101f, 285.495422f}, 40.05f},
    {"pripyat", {230.56f, -0.51f, 122.01f}, 62.05f},
    {"red_forest", {-17.28f, 1.52f, -90.69f}, 40.05f},
    {"zaton", {379.62f, -7.00f, 364.64f}, 50.05f},
};

inline constexpr float visibilityMeters = 10.0f;
inline constexpr char rendererHash[] = "D2EB093D0F251DF4C6C8ADEF72197DE21F597DF8D1F6245E2AC20D5A810DDFD2";
inline constexpr uint32_t sortedHud = 0x31b50;
inline constexpr uint32_t worldCall = 0x252fa;
inline constexpr uint32_t rendererObject = 0x963d0;
inline constexpr unsigned rings = 24;
inline constexpr unsigned slices = 48;

struct Vertex {
    Position position;
    uint32_t color;
};

struct Mesh {
    std::array<Vertex, (rings + 1) * slices> vertices;
};

inline constexpr auto indices() {
    std::array<uint16_t, rings * slices * 6> result{};
    unsigned offset = 0;
    for (unsigned row = 0; row < rings; ++row) {
        for (unsigned i = 0; i < slices; ++i) {
            const auto a = static_cast<uint16_t>(row * slices + i);
            const auto b = static_cast<uint16_t>(row * slices + (i + 1) % slices);
            const auto c = static_cast<uint16_t>(a + slices);
            const auto d = static_cast<uint16_t>(b + slices);
            result[offset++] = a;
            result[offset++] = b;
            result[offset++] = c;
            result[offset++] = b;
            result[offset++] = d;
            result[offset++] = c;
        }
    }
    return result;
}

bool build(const Zone& zone, Position actor, Mesh& mesh) noexcept;

} // namespace artifactdecay::boundary
