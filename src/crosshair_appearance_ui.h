#pragma once

#include "crosshair_settings.h"

namespace crosshair {

bool render_appearance_controls(Appearance& appearance, bool mouseOnly = false);

struct SpreadEdit {
    bool preview = false;
    bool commit = false;
};
SpreadEdit render_spread_controls(float& speed);

} // namespace crosshair
