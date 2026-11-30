#include "crosshair_appearance_ui.h"

#include "imgui.h"
#include <algorithm>
#include <cmath>

namespace crosshair {

SpreadEdit render_spread_controls(float& speed) {
    SpreadEdit edit;
    bool overrideSpeed = speed != 0.0f;
    if (ImGui::Checkbox("Override spread response", &overrideSpeed)) {
        speed = overrideSpeed ? defaultSpreadSpeed : 0.0f;
        edit.commit = true;
    }
    if (!overrideSpeed) {
        ImGui::TextDisabled("Using the game's configured speed.");
        return edit;
    }

    // Reserve most of the travel for changes that remain visible at normal
    // frame rates. Speeds are logarithmic on both sides of the break.
    constexpr float breakPosition = 0.85f;
    constexpr float breakSpeed = 4.0f;
    const bool slow = speed <= breakSpeed;
    const float lower = slow ? minSpreadSpeed : breakSpeed;
    const float upper = slow ? breakSpeed : fastSpreadSpeed;
    const float first = slow ? 0.0f : breakPosition;
    const float last = slow ? breakPosition : 1.0f;
    float position = first + (last - first) * (std::log(speed / lower) / std::log(upper / lower));
    ImGui::AlignTextToFramePadding();
    ImGui::TextUnformatted("Slow");
    ImGui::SameLine();
    const float fastLabel = ImGui::CalcTextSize("Fast").x + ImGui::GetStyle().ItemSpacing.x;
    ImGui::SetNextItemWidth((std::min)(ImGui::GetContentRegionAvail().x - fastLabel, 280.0f));
    if (ImGui::SliderFloat("##SpreadResponse", &position, 0.0f, 1.0f, "",
                           ImGuiSliderFlags_NoInput | ImGuiSliderFlags_NoRoundToFormat)) {
        speed = position <= breakPosition ?
            minSpreadSpeed * std::pow(breakSpeed / minSpreadSpeed, position / breakPosition) :
            breakSpeed * std::pow(fastSpreadSpeed / breakSpeed, (position - breakPosition) / (1.0f - breakPosition));
        speed = (std::clamp)(speed, minSpreadSpeed, fastSpreadSpeed);
        edit.preview = true;
    }
    edit.commit |= ImGui::IsItemDeactivatedAfterEdit();
    ImGui::SameLine();
    ImGui::TextUnformatted("Fast");
    return edit;
}

bool render_appearance_controls(Appearance& appearance, bool mouseOnly) {
    bool changed = false;
    static const char* shapeItems[] = {"Cross", "Dot", "Cross + dot"};
    int shapeIndex = appearance.shape == Shape::Cross ? 0 :
        appearance.shape == Shape::Dot ? 1 : 2;
    ImGui::TextUnformatted("Shape");
    ImGui::SetNextItemWidth(-1.0f);
    if (ImGui::Combo("##CrosshairShape", &shapeIndex, shapeItems, IM_ARRAYSIZE(shapeItems))) {
        appearance.shape = shapeIndex == 0 ? Shape::Cross :
            shapeIndex == 1 ? Shape::Dot : Shape::CrossDot;
        changed = true;
    }

    auto labeledSlider = [mouseOnly](const char* label, const char* id, int* value,
                                     int low, int high) {
        ImGui::AlignTextToFramePadding();
        ImGui::TextUnformatted(label);
        ImGui::SameLine();
        ImGui::SetNextItemWidth(-1.0f);
        return ImGui::SliderInt(id, value, low, high, "%d",
            mouseOnly ? ImGuiSliderFlags_NoInput : ImGuiSliderFlags_None);
    };
    if (appearance.shape != Shape::Dot) {
        changed |= labeledSlider("Arm length (1080p ref px)", "##ArmLength",
                                 &appearance.length, 1, 40);
        changed |= labeledSlider("Center gap", "##CenterGap", &appearance.gap, 0, 30);
        changed |= labeledSlider("Inward reach", "##InwardReach",
                                 &appearance.inwardReach, 0, 96);
        if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort))
            ImGui::SetTooltip("Extends arms into the spread-created gap, up to the configured Center gap.\n"
                              "Outer tips still follow spread. No effect in depth-scaled modes.");
        changed |= labeledSlider("Line thickness", "##LineThickness",
                                 &appearance.thickness, 1, 8);
    }
    if (appearance.shape != Shape::Cross)
        changed |= labeledSlider("Dot size", "##DotSize", &appearance.dotSize, 1, 12);

    changed |= ImGui::Checkbox("Outline", &appearance.outline);
    if (appearance.outline) {
        ImGui::SameLine();
        ImGui::AlignTextToFramePadding();
        ImGui::TextUnformatted("Width");
        ImGui::SameLine();
        ImGui::SetNextItemWidth(-1.0f);
        changed |= ImGui::SliderInt("##OutlineWidth", &appearance.outlineWidth, 1, 4,
            "%d", mouseOnly ? ImGuiSliderFlags_NoInput : ImGuiSliderFlags_None);
    }

    float mainColor[4] = {appearance.color.r, appearance.color.g,
                          appearance.color.b, appearance.color.a};
    if (ImGui::ColorEdit4("Reticle color / opacity", mainColor,
            ImGuiColorEditFlags_AlphaBar | ImGuiColorEditFlags_NoInputs)) {
        appearance.color = {mainColor[0], mainColor[1], mainColor[2], mainColor[3]};
        changed = true;
    }
    float outlineColor[4] = {appearance.outlineColor.r, appearance.outlineColor.g,
                             appearance.outlineColor.b, appearance.outlineColor.a};
    if (appearance.outline && ImGui::ColorEdit4("Outline color", outlineColor,
            ImGuiColorEditFlags_AlphaBar | ImGuiColorEditFlags_NoInputs)) {
        appearance.outlineColor = {outlineColor[0], outlineColor[1],
                                   outlineColor[2], outlineColor[3]};
        changed = true;
    }
    if (ImGui::Button("Reset selected appearance")) {
        appearance = Appearance{};
        changed = true;
    }
    return changed;
}

} // namespace crosshair
