#pragma once

#include "artifact_decay.h"
#include "imgui.h"

namespace artifactdecay::ui {

inline bool draw_options(Options& options, bool disabled = false) {
    bool changed = false;
    ImGui::BeginDisabled(disabled);
    changed |= ImGui::Checkbox("Entry/exit indicator##artifact_decay_show_region", &options.showRegion);
    changed |= ImGui::Checkbox("Scheduling alert##artifact_decay_show_scheduled", &options.showScheduled);
    changed |= ImGui::Checkbox("Show nearby zone boundary##artifact_decay_boundary", &options.showBoundary);

    const char* countdown = "Off";
    switch (options.countdown) {
    case Countdown::LastFiveMinutes: countdown = "Last 5 game minutes"; break;
    case Countdown::WhilePending: countdown = "Whenever pending"; break;
    case Countdown::Off: break;
    }
    ImGui::AlignTextToFramePadding();
    ImGui::TextUnformatted("Pending countdown");
    ImGui::SameLine();
    ImGui::SetNextItemWidth(-1.0f);
    if (ImGui::BeginCombo("##artifact_decay_countdown", countdown)) {
        const struct { const char* label; Countdown value; } choices[] = {
            {"Off", Countdown::Off},
            {"Last 5 game minutes", Countdown::LastFiveMinutes},
            {"Whenever pending", Countdown::WhilePending},
        };
        for (const auto& choice : choices) {
            const bool selected = options.countdown == choice.value;
            if (ImGui::Selectable(choice.label, selected)) {
                options.countdown = choice.value;
                changed = true;
            }
            if (selected) ImGui::SetItemDefaultFocus();
        }
        ImGui::EndCombo();
    }
    ImGui::EndDisabled();
    return changed;
}

} // namespace artifactdecay::ui
