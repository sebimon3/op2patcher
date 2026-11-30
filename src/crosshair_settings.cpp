#include "crosshair_settings.h"

#include "mini_json.h"

#include <cmath>
#include <iomanip>
#include <limits>
#include <locale>
#include <set>
#include <sstream>

namespace crosshair {
namespace {

bool fail(std::string& warning, const std::string& message) {
    warning = "warning: invalid crosshair settings: " + message;
    return false;
}

bool valid_shape(Shape shape) {
    return shape == Shape::Cross || shape == Shape::Dot || shape == Shape::CrossDot;
}

bool find_duplicate_key(const JsonValue& value, std::string& duplicate) {
    if (value.type == JsonValue::Object) {
        std::set<std::string> keys;
        for (const auto& entry : value.object) {
            if (!keys.insert(entry.first).second) {
                duplicate = entry.first;
                return true;
            }
            if (find_duplicate_key(entry.second, duplicate)) return true;
        }
    } else if (value.type == JsonValue::Array) {
        for (const JsonValue& item : value.array) {
            if (find_duplicate_key(item, duplicate)) return true;
        }
    }
    return false;
}

bool read_bool(const JsonValue& object, const char* key, bool& value,
               std::string& warning) {
    const JsonValue* field = object.find(key);
    if (!field) return true;
    if (field->type != JsonValue::Bool) {
        return fail(warning, std::string("'") + key + "' must be boolean");
    }
    value = field->boolean;
    return true;
}

bool read_int(const JsonValue& object, const char* key, int low, int high,
              int& value, std::string& warning) {
    const JsonValue* field = object.find(key);
    if (!field) return true;
    if (field->type != JsonValue::Number || !std::isfinite(field->number) ||
        std::floor(field->number) != field->number ||
        field->number < static_cast<double>(low) ||
        field->number > static_cast<double>(high)) {
        return fail(warning, std::string("'") + key + "' must be an integer from " +
                    std::to_string(low) + " to " + std::to_string(high));
    }
    value = static_cast<int>(field->number);
    return true;
}

bool read_color(const JsonValue& object, const char* key, Color& color,
                std::string& warning) {
    const JsonValue* field = object.find(key);
    if (!field) return true;
    if (field->type != JsonValue::Array || field->array.size() != 4) {
        return fail(warning, std::string("'") + key + "' must be an RGBA array");
    }

    float channels[4]{};
    for (size_t i = 0; i < 4; ++i) {
        const JsonValue& channel = field->array[i];
        if (channel.type != JsonValue::Number || !std::isfinite(channel.number) ||
            channel.number < 0.0 || channel.number > 1.0) {
            return fail(warning, std::string("'") + key +
                        "' channels must be finite values from 0 to 1");
        }
        channels[i] = static_cast<float>(channel.number);
    }
    color = Color{channels[0], channels[1], channels[2], channels[3]};
    return true;
}

bool read_unarmed_scale(const JsonValue& object, int& exponent, std::string& warning) {
    const JsonValue* field = object.find("unarmedScale");
    if (!field) {
        const JsonValue* legacy = object.find("fallbackResize2x");
        if (legacy && legacy->type == JsonValue::Bool && legacy->boolean) exponent = 1;
        return true;
    }
    if (field->type == JsonValue::Number) {
        const double choices[] = {0.5, 1, 2, 4};
        for (int i = 0; i < 4; ++i) {
            if (field->number == choices[i]) {
                exponent = i - 1;
                return true;
            }
        }
    }
    return fail(warning, "'unarmedScale' must be 0.5, 1, 2, or 4");
}

bool read_appearance(const JsonValue* value, Appearance& appearance,
                     std::string& warning) {
    if (!value) return true;
    if (value->type != JsonValue::Object) {
        return fail(warning, "appearance profile must be an object");
    }

    const JsonValue* shape = value->find("shape");
    if (shape) {
        if (shape->type != JsonValue::String || !parse_shape(shape->text, appearance.shape)) {
            return fail(warning, "'shape' must be cross, dot, or cross_dot");
        }
    }
    if (!read_int(*value, "length", 1, 40, appearance.length, warning) ||
        !read_int(*value, "gap", 0, 30, appearance.gap, warning) ||
        !read_int(*value, "thickness", 1, 8, appearance.thickness, warning) ||
        !read_int(*value, "dotSize", 1, 12, appearance.dotSize, warning) ||
        !read_bool(*value, "outline", appearance.outline, warning) ||
        !read_color(*value, "color", appearance.color, warning) ||
        !read_color(*value, "outlineColor", appearance.outlineColor, warning) ||
        !read_int(*value, "outlineWidth", 1, 4, appearance.outlineWidth, warning) ||
        !read_int(*value, "inwardReach", 0, 96, appearance.inwardReach, warning)) {
        return false;
    }
    std::string error;
    if (!valid_appearance(appearance, error)) return fail(warning, error);
    return true;
}

bool read_preserve_stock_enum(const JsonValue& object, const char* key,
                              std::string& warning) {
    const JsonValue* field = object.find(key);
    if (!field) return true;
    if (field->type != JsonValue::String || field->text != "preserve_stock") {
        return fail(warning, std::string("'") + key + "' must be preserve_stock");
    }
    // Compatibility-only declaration: this renderer-independent model does not
    // assign target-color behavior or a color-precedence rule.
    return true;
}

void write_color(std::ostringstream& out, const Color& color) {
    out << '[' << color.r << ", " << color.g << ", " << color.b << ", " << color.a << ']';
}

void write_appearance(std::ostringstream& out, const Appearance& appearance, int indent) {
    const std::string pad(static_cast<size_t>(indent), ' ');
    out << "{\n";
    out << pad << "  \"shape\": " << json_quote(shape_name(appearance.shape)) << ",\n";
    out << pad << "  \"length\": " << appearance.length << ",\n";
    out << pad << "  \"gap\": " << appearance.gap << ",\n";
    out << pad << "  \"thickness\": " << appearance.thickness << ",\n";
    out << pad << "  \"dotSize\": " << appearance.dotSize << ",\n";
    out << pad << "  \"color\": ";
    write_color(out, appearance.color);
    out << ",\n";
    out << pad << "  \"outline\": " << (appearance.outline ? "true" : "false") << ",\n";
    out << pad << "  \"outlineColor\": ";
    write_color(out, appearance.outlineColor);
    out << ",\n";
    out << pad << "  \"outlineWidth\": " << appearance.outlineWidth << ",\n";
    out << pad << "  \"inwardReach\": " << appearance.inwardReach << '\n';
    out << pad << '}';
}

std::string serialize_valid_settings(const Settings& settings) {
    std::ostringstream out;
    out.imbue(std::locale::classic());
    out << std::setprecision(std::numeric_limits<float>::max_digits10);
    out << "{\n";
    out << "  \"enabled\": " << (settings.enabled ? "true" : "false") << ",\n";
    out << "  \"customizeArmed\": " << (settings.customizeArmed ? "true" : "false") << ",\n";
    out << "  \"liveEditing\": " << (settings.liveEditing ? "true" : "false") << ",\n";
    out << "  \"spreadSpeed\": " << settings.spreadSpeed << ",\n";
    out << "  \"useExportedTexture\": " << (settings.useExportedTexture ? "true" : "false") << ",\n";
    out << "  \"unarmedScale\": " << std::ldexp(1.0, settings.unarmedScaleExponent) << ",\n";
    out << "  \"armedEnabled\": " << (settings.armedEnabled ? "true" : "false") << ",\n";
    out << "  \"unarmedEnabled\": " << (settings.unarmedEnabled ? "true" : "false") << ",\n";
    out << "  \"shareAppearance\": " << (settings.shareAppearance ? "true" : "false") << ",\n";
    out << "  \"shared\": ";
    write_appearance(out, settings.shared, 4);
    if (!settings.shareAppearance) {
        out << ",\n  \"armed\": ";
        write_appearance(out, settings.armed, 4);
        out << ",\n  \"unarmed\": ";
        write_appearance(out, settings.unarmed, 4);
    }
    out << ",\n  \"dynamicBehavior\": \"preserve_stock\",\n";
    out << "  \"targetColorBehavior\": \"preserve_stock\"\n";
    out << "}\n";
    return out.str();
}

} // namespace

const char* shape_name(Shape shape) {
    switch (shape) {
        case Shape::Cross: return "cross";
        case Shape::Dot: return "dot";
        case Shape::CrossDot: return "cross_dot";
    }
    return nullptr;
}

bool parse_shape(const std::string& text, Shape& shape) {
    if (text == "cross") shape = Shape::Cross;
    else if (text == "dot") shape = Shape::Dot;
    else if (text == "cross_dot") shape = Shape::CrossDot;
    else return false;
    return true;
}

Appearance& appearance_for(Settings& settings, Target target) {
    if (settings.shareAppearance) return settings.shared;
    return target == Target::Armed ? settings.armed : settings.unarmed;
}

const Appearance& appearance_for(const Settings& settings, Target target) {
    if (settings.shareAppearance) return settings.shared;
    return target == Target::Armed ? settings.armed : settings.unarmed;
}

void unlink_profiles(Settings& settings) {
    if (!settings.shareAppearance) return;
    settings.armed = settings.shared;
    settings.unarmed = settings.shared;
    settings.shareAppearance = false;
}

void link_from_armed(Settings& settings) {
    settings.shared = settings.armed;
    settings.unarmed = settings.armed;
    settings.shareAppearance = true;
}

bool valid_appearance(const Appearance& appearance, std::string& error) {
    if (!valid_shape(appearance.shape)) return fail(error, "shape is not a supported value");
    if (appearance.length < 1 || appearance.length > 40) return fail(error, "length must be 1..40");
    if (appearance.gap < 0 || appearance.gap > 30) return fail(error, "gap must be 0..30");
    if (appearance.thickness < 1 || appearance.thickness > 8) return fail(error, "thickness must be 1..8");
    if (appearance.dotSize < 1 || appearance.dotSize > 12) return fail(error, "dotSize must be 1..12");
    if (appearance.outlineWidth < 1 || appearance.outlineWidth > 4) return fail(error, "outlineWidth must be 1..4");
    if (appearance.inwardReach < 0 || appearance.inwardReach > 96) return fail(error, "inwardReach must be 0..96");

    const Color colors[] = {appearance.color, appearance.outlineColor};
    for (const Color& color : colors) {
        const float channels[] = {color.r, color.g, color.b, color.a};
        for (float channel : channels) {
            if (!std::isfinite(channel) || channel < 0.0f || channel > 1.0f) {
                return fail(error, "color channels must be finite values from 0 to 1");
            }
        }
    }
    error.clear();
    return true;
}

bool valid_settings(const Settings& settings, std::string& error) {
    if (!valid_spread_speed(settings.spreadSpeed))
        return fail(error, "spread response speed is out of range");
    if (settings.unarmedScaleExponent < -1 || settings.unarmedScaleExponent > 2)
        return fail(error, "unarmed scale is not a supported value");
    return valid_appearance(settings.shared, error) &&
           valid_appearance(settings.armed, error) &&
           valid_appearance(settings.unarmed, error);
}

bool load_settings(const JsonValue* object, Settings& settings, std::string& warning) {
    settings = Settings{};
    warning.clear();
    if (!object) return true;
    if (object->type != JsonValue::Object) {
        return fail(warning, "crosshair section must be an object");
    }

    std::string duplicate;
    if (find_duplicate_key(*object, duplicate)) {
        return fail(warning, std::string("duplicate key '") + duplicate + "'");
    }

    Settings parsed;
    if (const auto* speed = object->find("spreadSpeed")) {
        if (speed->type != JsonValue::Number || !valid_spread_speed(speed->number))
            return fail(warning, "spread response speed must be 0 (game setting) or 0.02..256");
        parsed.spreadSpeed = speed->number == 0.0 ? 0.0f : static_cast<float>(speed->number);
    }
    if (!read_bool(*object, "enabled", parsed.enabled, warning) ||
        !read_bool(*object, "customizeArmed", parsed.customizeArmed, warning) ||
        !read_bool(*object, "liveEditing", parsed.liveEditing, warning) ||
        !read_bool(*object, "useExportedTexture", parsed.useExportedTexture, warning) ||
        !read_unarmed_scale(*object, parsed.unarmedScaleExponent, warning) ||
        !read_bool(*object, "armedEnabled", parsed.armedEnabled, warning) ||
        !read_bool(*object, "unarmedEnabled", parsed.unarmedEnabled, warning) ||
        !read_bool(*object, "shareAppearance", parsed.shareAppearance, warning)) {
        settings = Settings{};
        return false;
    }

    const JsonValue* shared = object->find("shared");
    const JsonValue* armed = object->find("armed");
    const JsonValue* unarmed = object->find("unarmed");
    if (!read_appearance(shared, parsed.shared, warning) ||
        !read_appearance(armed, parsed.armed, warning) ||
        !read_appearance(unarmed, parsed.unarmed, warning) ||
        !read_preserve_stock_enum(*object, "dynamicBehavior", warning) ||
        !read_preserve_stock_enum(*object, "targetColorBehavior", warning)) {
        settings = Settings{};
        return false;
    }

    if (parsed.shareAppearance) {
        parsed.armed = parsed.shared;
        parsed.unarmed = parsed.shared;
    } else {
        if (!armed) parsed.armed = parsed.shared;
        if (!unarmed) parsed.unarmed = parsed.shared;
    }
    settings = parsed;
    warning.clear();
    return true;
}

std::string settings_json(const Settings& settings) {
    std::string error;
    if (!valid_settings(settings, error)) return serialize_valid_settings(Settings{});
    return serialize_valid_settings(settings);
}

} // namespace crosshair
