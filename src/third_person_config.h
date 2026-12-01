#pragma once

#include "mini_json.h"
#include "third_person_settings.h"
#include <cmath>

namespace thirdperson {

inline Settings load_settings(const JsonValue* view) {
    Settings settings;
    if (!view) return settings;
    const auto load = [&](const char* key, int32_t& field, int min, int max) {
        const auto* value = view->find(key);
        if (value && value->type == JsonValue::Number && value->number >= min && value->number <= max &&
            std::trunc(value->number) == value->number)
            field = static_cast<int32_t>(value->number);
    };
    load("firstToThirdMs", settings.firstToThirdMs, 0, maxTransitionMs);
    load("thirdToFirstMs", settings.thirdToFirstMs, 0, maxTransitionMs);
    load("horizontal", settings.horizontal, -maxHorizontal, maxHorizontal);
    load("vertical", settings.vertical, minVertical, maxVertical);
    return settings;
}

inline std::string settings_json(const Settings& s) {
    return "{\"firstToThirdMs\": " + std::to_string(s.firstToThirdMs) +
           ", \"thirdToFirstMs\": " + std::to_string(s.thirdToFirstMs) +
           ", \"horizontal\": " + std::to_string(s.horizontal) +
           ", \"vertical\": " + std::to_string(s.vertical) + "}";
}

} // namespace thirdperson
