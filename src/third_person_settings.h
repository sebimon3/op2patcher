#pragma once

#include <cstdint>

namespace thirdperson {

inline constexpr char patchId[] = "better_third_person";
inline constexpr int maxTransitionMs = 500;
inline constexpr int maxHorizontal = 80;
inline constexpr int minVertical = -30, maxVertical = 55;

struct Settings {
    int32_t firstToThirdMs = 250;
    int32_t thirdToFirstMs = 130;
    int32_t horizontal = 35; // Hundredths of a world unit.
    int32_t vertical = 12;

    float x() const { return static_cast<float>(horizontal) / 100.0f; }
    float y() const { return static_cast<float>(vertical) / 100.0f; }
};

inline bool same_settings(const Settings& a, const Settings& b) noexcept {
    return a.firstToThirdMs == b.firstToThirdMs && a.thirdToFirstMs == b.thirdToFirstMs &&
           a.horizontal == b.horizontal && a.vertical == b.vertical;
}

inline bool valid_settings(const Settings& s) {
    return s.firstToThirdMs >= 0 && s.firstToThirdMs <= maxTransitionMs &&
           s.thirdToFirstMs >= 0 && s.thirdToFirstMs <= maxTransitionMs &&
           s.horizontal >= -maxHorizontal && s.horizontal <= maxHorizontal &&
           s.vertical >= minVertical && s.vertical <= maxVertical;
}

} // namespace thirdperson
