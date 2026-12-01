#pragma once

#include "third_person_settings.h"

namespace thirdperson {
struct ViewEdit {
    bool changed = false;
    bool active = false;
    bool commit = false;
};
ViewEdit render_view_controls(Settings& settings, bool& enabled, bool available, bool live);
}
