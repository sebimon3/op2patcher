#pragma once

#include <string>

struct JsonValue;

namespace crosshair {

enum class Shape { Cross, Dot, CrossDot };
enum class Target { Armed, Unarmed };

inline constexpr float minSpreadSpeed = 0.02f;
inline constexpr float defaultSpreadSpeed = 0.08f;
inline constexpr float fastSpreadSpeed = 256.0f;

inline bool valid_spread_speed(double value) noexcept {
    return value == 0.0 || (value >= minSpreadSpeed && value <= fastSpreadSpeed);
}

struct Color {
    float r = 1.0f;
    float g = 1.0f;
    float b = 1.0f;
    float a = 0.9f;
};

struct Appearance {
    Shape shape = Shape::Cross;
    int length = 12;
    int gap = 5;
    int thickness = 2;
    int dotSize = 2;
    bool outline = true;
    Color color{};
    Color outlineColor{0.0f, 0.0f, 0.0f, 1.0f};
    int outlineWidth = 1;
    int inwardReach = 0;
};

// Profile colors are stored appearance values only; target-relation coloring
// and any precedence between those concepts are intentionally not modeled here.
struct Settings {
    bool enabled = false;
    bool customizeArmed = false;
    bool liveEditing = false;
    bool useExportedTexture = false;
    int unarmedScaleExponent = 0; // 2^exponent times the native quad size
    bool armedEnabled = true;
    bool unarmedEnabled = true;
    bool shareAppearance = true;
    Appearance shared{};
    Appearance armed{};
    Appearance unarmed{};
    float spreadSpeed = 0.0f; // Zero delegates to the game's configured speed.
};

const char* shape_name(Shape shape);
bool parse_shape(const std::string& text, Shape& shape);

Appearance& appearance_for(Settings& settings, Target target);
const Appearance& appearance_for(const Settings& settings, Target target);

// Unlinking clones the shared profile into both target profiles. Relinking
// copies the armed profile into both the shared and unarmed profiles.
void unlink_profiles(Settings& settings);
void link_from_armed(Settings& settings);

bool valid_appearance(const Appearance& appearance, std::string& error);
bool valid_settings(const Settings& settings, std::string& error);

// `object` is the crosshair section itself, not the JSON document root. A null
// pointer represents a missing section and loads defaults without a warning.
// Invalid sections are rejected atomically and leave disabled defaults; warning
// receives a diagnostic for the caller to surface.
bool load_settings(const JsonValue* object, Settings& settings, std::string& warning);

// Returns one JSON object representing the crosshair section (without a
// "crosshair" wrapper), suitable for insertion into the application's config.
// Invalid in-memory settings serialize as the safe, disabled defaults.
std::string settings_json(const Settings& settings);

} // namespace crosshair
