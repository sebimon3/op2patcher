#pragma once

#include "crosshair_settings.h"

#include <string>

struct JsonValue;

namespace crosshair {

// Loads the crosshair section from the full application config document.
// Duplicate top-level crosshair members are rejected before selecting a value.
bool load_settings_from_document(const JsonValue* document, Settings& settings,
                                 std::string& warning);

} // namespace crosshair
