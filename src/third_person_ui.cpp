#include "third_person_ui.h"
#include "style.h"

#include <algorithm>
#include <cmath>
#include <cfloat>
#include "imgui.h"

namespace thirdperson {

ViewEdit render_view_controls(Settings& settings, bool& enabled, bool available, bool live) {
    ViewEdit edit;
    ImGui::BeginDisabled(!available);
    edit.commit = ImGui::Checkbox("Enable Better third person", &enabled);
    ImGui::EndDisabled();
    ImGui::SameLine();
    style::help_marker("Enable this before starting the game. Camera adjustments are live while it is active. "
                       "Hip fire and Use follow the crosshair in third person.");
    ImGui::TextWrapped("%s", live ? "X/Y preview in third person. Timing applies to the next camera move."
                                   : "Camera adjustments are live when Better third person is active.");

    ImGui::Spacing();
    ImGui::SeparatorText("Camera transitions");
    const auto row = [](const char* label) {
        ImGui::AlignTextToFramePadding();
        ImGui::TextUnformatted(label);
        if (ImGui::GetWindowWidth() >= 410.0f) ImGui::SameLine(220.0f);
        ImGui::SetNextItemWidth(-FLT_MIN);
    };
    const auto finish = [&](bool changed) {
        const bool active = ImGui::IsItemActive();
        edit.changed |= changed;
        edit.active |= active;
        edit.commit |= ImGui::IsItemDeactivatedAfterEdit() || (changed && !active);
    };
    const auto transition = [&](const char* label, const char* id, int32_t& milliseconds) {
        row(label);
        finish(ImGui::SliderInt(id, &milliseconds, 0, maxTransitionMs, "%d ms",
                                ImGuiSliderFlags_AlwaysClamp));
    };
    transition("First person to third person", "##first_to_third", settings.firstToThirdMs);
    transition("Third person to first person", "##third_to_first", settings.thirdToFirstMs);
    ImGui::TextWrapped("0 ms makes the switch instant. Near cover, the camera can reach the sights sooner.");

    ImGui::Spacing();
    ImGui::SeparatorText("Third-person camera offset");
    const auto offset = [&](const char* label, const char* id, int32_t& units, int min, int max) {
        row(label);
        float value = static_cast<float>(units) / 100.0f;
        const bool changed = ImGui::SliderFloat(id, &value, min / 100.0f, max / 100.0f,
                                               "%+.2f", ImGuiSliderFlags_AlwaysClamp);
        if (changed && std::isfinite(value))
            units = std::clamp(static_cast<int32_t>(std::lround(value * 100.0f)), min, max);
        finish(changed);
    };
    offset("X: left / right shoulder", "##camera_x", settings.horizontal, -maxHorizontal, maxHorizontal);
    offset("Y: down / up", "##camera_y", settings.vertical, minVertical, maxVertical);
    if (ImGui::Button("Reset view adjustments")) {
        settings = {};
        edit.commit = true;
    }
    return edit;
}

} // namespace thirdperson
