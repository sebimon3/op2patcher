#pragma once

#include "artifact_decay.h"
#include "mini_json.h"

namespace artifactdecay {

inline Options load_options(const JsonValue* value) {
    Options result;
    if (!value || value->type != JsonValue::Object) return result;
    if (const auto* region = value->find("showRegion"); region && region->type == JsonValue::Bool)
        result.showRegion = region->boolean;
    if (const auto* scheduled = value->find("showScheduled"); scheduled && scheduled->type == JsonValue::Bool)
        result.showScheduled = scheduled->boolean;
    if (const auto* boundary = value->find("showBoundary"); boundary && boundary->type == JsonValue::Bool)
        result.showBoundary = boundary->boolean;
    const auto countdown = value->str("countdown");
    if (countdown == "lastFiveMinutes") result.countdown = Countdown::LastFiveMinutes;
    else if (countdown == "whilePending") result.countdown = Countdown::WhilePending;
    return result;
}

inline std::string options_json(const Options& options) {
    std::string json = "{\"showRegion\": ";
    json += options.showRegion ? "true" : "false";
    json += ", \"showScheduled\": ";
    json += options.showScheduled ? "true" : "false";
    const char* countdown = "off";
    if (options.countdown == Countdown::LastFiveMinutes) countdown = "lastFiveMinutes";
    else if (options.countdown == Countdown::WhilePending) countdown = "whilePending";
    json += ", \"countdown\": ";
    json += json_quote(countdown);
    json += ", \"showBoundary\": ";
    json += options.showBoundary ? "true" : "false";
    json += "}";
    return json;
}

} // namespace artifactdecay
