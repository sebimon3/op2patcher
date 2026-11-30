#include "crosshair_config.h"

#include "mini_json.h"

namespace crosshair {

bool load_settings_from_document(const JsonValue* document, Settings& settings,
                                 std::string& warning) {
    settings = Settings{};
    warning.clear();
    if (!document) return load_settings(nullptr, settings, warning);
    if (document->type != JsonValue::Object) {
        warning = "warning: invalid crosshair settings: config root must be an object";
        return false;
    }

    const JsonValue* section = nullptr;
    size_t sectionCount = 0;
    for (const auto& member : document->object) {
        if (member.first == "crosshair") {
            section = &member.second;
            ++sectionCount;
        }
    }
    if (sectionCount > 1) {
        warning = "warning: invalid crosshair settings: duplicate top-level 'crosshair' key";
        return false;
    }
    return load_settings(section, settings, warning);
}

} // namespace crosshair
