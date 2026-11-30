#include "overlay_panel.h"

#include "crosshair_appearance_ui.h"
#include "crosshair_live.h"
#include "hotkeys.h"
#include "imgui.h"
#include "style.h"

#include <algorithm>

namespace overlay {
namespace {

const char* result_text(Result result) {
    switch (result) {
    case Result::Ok: return "Change applied.";
    case Result::Invalid: return "The requested value was rejected.";
    case Result::FovUnavailable: return "Dynamic FOV is unavailable for this game.";
    case Result::SaveFailed: return "Could not save the requested setting.";
    case Result::ExportFailed: return "Could not export the reticle DDS.";
    }
    return "";
}

} // namespace

bool Panel::send(const Edit& edit) {
    if (!requests_ || pendingTicket_ || !haveView_ || !(latest_.flags & InputReady))
        return false;
    pendingTicket_ = requests_->edit.publish(edit);
    return pendingTicket_ != 0;
}

void Panel::preview(const Edit& edit) {
    if (requests_ && !pendingTicket_ && haveView_ && (latest_.flags & InputReady))
        requests_->edit.publish(edit);
}

void Panel::edit_fov_slider(bool changed, float degrees) {
    const bool live = (latest_.flags & FovReady) != 0;
    const float previewDegrees = (std::min)(degrees, fov::kTargetMax);
    if (changed) {
        fovDirty_ = true;
        if (live) preview({Action::PreviewFov, 0, previewDegrees});
    }
    if (fovDirty_ && ImGui::IsItemDeactivatedAfterEdit()) {
        Edit edit{Action::SetFov, live ? 1u : 0u, previewDegrees};
        edit.fov = fovDraft_;
        send(edit);
    }
}

void Panel::close() noexcept {
    overwriteConfirm_ = false;
    appearanceDirty_ = false;
    if (!pendingTicket_) {
        fovDirty_ = false;
        reticleDirty_ = false;
        patchesDirty_ = false;
    }
}

bool Panel::draw(const Status& status, Requests& requests) {
    requests_ = &requests;

    // Process acknowledgments first: successful edits must not be overwritten by
    // an older view sampled in the same frame.
    const uint64_t ackWord = status.ack.load();
    const uint32_t ackTicket = ticket(ackWord);
    if (ackTicket && ackTicket == pendingTicket_) {
        observedAckWord_ = ackWord;
        pendingTicket_ = 0;
        fovDirty_ = false;
        reticleDirty_ = false;
        patchesDirty_ = false;
        appearanceDirty_ = false;
    }
    const Result ackResult = static_cast<Result>(value(observedAckWord_));

    View sampled{};
    uint32_t sampledTicket = 0;
    if (status.view.read(sampled, sampledTicket)) {
        latest_ = sampled;
        haveView_ = true;
        if (!fovDirty_) fovDraft_ = sampled.fov;
        if (!reticleDirty_) reticleDraft_ = sampled.reticle;
        if (!patchesDirty_) savedPatchesDraft_ = sampled.savedPatches;
    }
    (void)sampledTicket;
    const bool ready = haveView_ && (latest_.flags & InputReady) != 0;
    const bool busy = pendingTicket_ != 0 || !ready;

    bool open = true;
    const ImVec2 display = ImGui::GetIO().DisplaySize;
    const float maxWidth = (std::max)(1.0f, display.x - 16.0f);
    const float maxHeight = (std::max)(1.0f, display.y - 16.0f);
    ImGui::SetNextWindowPos(ImVec2(8.0f, 8.0f), ImGuiCond_Once);
    ImGui::SetNextWindowSize(ImVec2((std::min)(600.0f, maxWidth),
                                    (std::min)(440.0f, maxHeight)), ImGuiCond_Once);
    ImGui::SetNextWindowSizeConstraints(
        ImVec2((std::min)(340.0f, maxWidth), (std::min)(260.0f, maxHeight)),
        ImVec2(maxWidth, maxHeight));
    if (ImGui::Begin("OP2.2 Patch Manager", &open, ImGuiWindowFlags_NoSavedSettings)) {
        if (!ready) ImGui::TextDisabled("Waiting for launcher input...");
        if (style::begin_padded_tab_bar("OverlayTabs")) {
            if (style::begin_padded_tab_item("Patches")) {
                ImGui::TextDisabled("Next launch settings and current game state");
                const struct { const char* name; uint32_t bit; } patches[] = {
                    {"Keep game running when unfocused", FocusPause},
                    {"Confine cursor to game window", CursorClip},
                    {"Use Windows keyboard layout", WindowsLayout},
                };
                for (const auto& patch : patches) {
                    if (!(latest_.availablePatches & patch.bit)) {
                        ImGui::TextDisabled("%s — unavailable", patch.name);
                        continue;
                    }
                    bool enabled = (savedPatchesDraft_ & patch.bit) != 0;
                    ImGui::BeginDisabled(busy);
                    const bool changed = ImGui::Checkbox(patch.name, &enabled);
                    ImGui::EndDisabled();
                    if (changed) {
                        savedPatchesDraft_ = enabled
                            ? savedPatchesDraft_ | patch.bit
                            : savedPatchesDraft_ & ~patch.bit;
                        patchesDirty_ = true;
                        Edit edit{};
                        edit.action = Action::SetPatch;
                        edit.argument = (patch.bit << 1) | (enabled ? 1u : 0u);
                        send(edit);
                    }
                    ImGui::SameLine();
                    ImGui::TextDisabled("%s",
                        (latest_.runningPatches & patch.bit) ? "running" : "not running");
                }
                style::end_padded_tab_item();
            }

            if (style::begin_padded_tab_item("FOV")) {
                if (latest_.flags & FovReady)
                    ImGui::Text("Current: %.1f°    Initial: %.1f°",
                                latest_.currentFov, latest_.initialFov);
                else
                    ImGui::TextDisabled("Current FOV: unavailable");
                bool enabled = fovDraft_.enabled != 0;
                ImGui::BeginDisabled(busy);
                if (ImGui::Checkbox("Enable Dynamic FOV next launch", &enabled)) {
                    fovDraft_.enabled = enabled ? 1u : 0u;
                    fovDirty_ = true;
                    Edit edit{}; edit.action = Action::SetFov; edit.fov = fovDraft_;
                    send(edit);
                }
                ImGui::TextDisabled("When enabled, the saved target is applied at launch.");
                bool suspend = fovDraft_.hotkeys == 0;
                if (ImGui::Checkbox("Suspend FOV hotkeys", &suspend)) {
                    fovDraft_.hotkeys = suspend ? 0u : 1u;
                    fovDirty_ = true;
                    Edit edit{}; edit.action = Action::SetFov; edit.fov = fovDraft_;
                    send(edit);
                }

                constexpr char targetLabel[] = "Target FOV";
                const float labelWidth = ImGui::CalcTextSize(targetLabel).x + ImGui::GetStyle().ItemInnerSpacing.x;
                ImGui::SetNextItemWidth(-labelWidth - 1.0f);
                const bool targetChanged = ImGui::SliderFloat(
                    targetLabel, &fovDraft_.target, fov::kMin, fov::kTargetMax,
                    "%.1f°", ImGuiSliderFlags_NoInput);
                edit_fov_slider(targetChanged, fovDraft_.target);
                if (fovDraft_.target >= 120.0f)
                {
                    ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.0f, .65f, .3f, 1.0f));
                    ImGui::TextWrapped("From 120 degrees, reduced depth precision may cause z-fighting. "
                                       "Applying a 180-degree preset can break rendering.");
                    ImGui::PopStyleColor();
                }
                ImGui::BeginDisabled((latest_.flags & FovReady) == 0);
                if (ImGui::Button("Apply target")) {
                    Edit edit{}; edit.action = Action::ApplyFov;
                    edit.degrees = fovDraft_.target;
                    send(edit);
                }
                ImGui::SameLine();
                if (ImGui::Button("Restore initial")) {
                    Edit edit{}; edit.action = Action::RestoreFov;
                    send(edit);
                }
                ImGui::EndDisabled();

                ImGui::SeparatorText("Presets");
                for (int i = 0; i < 3; ++i) {
                    ImGui::PushID(i);
                    ImGui::SetNextItemWidth(150.0f);
                    const bool presetChanged = ImGui::SliderFloat("##preset", &fovDraft_.presets[i],
                                       fov::kMin, fov::kMax, "%.1f°",
                                       ImGuiSliderFlags_NoInput);
                    edit_fov_slider(presetChanged, fovDraft_.presets[i]);
                    ImGui::SameLine();
                    ImGui::BeginDisabled((latest_.flags & FovReady) == 0);
                    if (ImGui::Button("Apply")) {
                        Edit edit{}; edit.action = Action::ApplyFov;
                        edit.degrees = fovDraft_.presets[i];
                        send(edit);
                    }
                    ImGui::EndDisabled();
                    ImGui::SameLine();
                    ImGui::Text("Preset %d", i + 1);
                    ImGui::PopID();
                }
                ImGui::SetNextItemWidth(150.0f);
                const bool stepChanged = ImGui::SliderFloat(
                    "Step", &fovDraft_.step, 0.01f, 10.0f, "%.2f°",
                    ImGuiSliderFlags_NoInput);
                if (stepChanged) fovDirty_ = true;
                if (ImGui::IsItemDeactivatedAfterEdit()) {
                    fovDirty_ = true;
                    Edit edit{}; edit.action = Action::SetFov; edit.fov = fovDraft_;
                    send(edit);
                }
                ImGui::EndDisabled();
                if (!(latest_.flags & FovReady))
                    ImGui::TextWrapped("Dynamic FOV is not active in this game.");
                style::end_padded_tab_item();
            }

            if (style::begin_padded_tab_item("Crosshair")) {
                bool live = reticleDraft_.liveEditing != 0;
                ImGui::BeginDisabled(busy);
                if (ImGui::Checkbox("Enable live editing", &live)) {
                    reticleDraft_.liveEditing = live ? 1u : 0u;
                    reticleDirty_ = true;
                    Edit edit{}; edit.action = Action::SetReticle; edit.reticle = reticleDraft_;
                    send(edit);
                }
                ImGui::EndDisabled();
                ImGui::TextDisabled("Live editing: %s",
                    (latest_.flags & ReticleLive) ? "active" : "inactive");
                ImGui::TextDisabled("Armed installation: %s",
                    (latest_.flags & ReticleArmedInstalled) ? "installed" : "not installed");
                ImGui::TextDisabled("Texture installation: %s",
                    (latest_.flags & ReticleTextureInstalled) ? "installed" : "not installed");
                static const char* scaleNames[] = {"0.5x", "1x", "2x", "4x"};
                const int runningScale = (std::clamp)(latest_.runningUnarmedScale + 1, 0, 3);
                ImGui::TextDisabled("Unarmed scale while running: %s", scaleNames[runningScale]);

                if (style::begin_padded_tab_bar("ReticleTargets")) {
                    if (style::begin_padded_tab_item("Armed")) {
                        bool armedEnabled = reticleDraft_.armed[0] != 0;
                        ImGui::BeginDisabled(busy);
                        if (ImGui::Checkbox("Customize Armed reticle", &armedEnabled)) {
                            reticleDraft_.armed[0] = armedEnabled ? 1u : 0u;
                            reticleDirty_ = true;
                            Edit edit{}; edit.action = Action::SetReticle;
                            edit.reticle = reticleDraft_;
                            send(edit);
                        }
                        const auto spread = crosshair::render_spread_controls(reticleDraft_.spreadSpeed);
                        if (spread.preview) {
                            reticleDirty_ = true;
                            if (latest_.flags & ReticleLive) {
                                Edit edit{Action::PreviewReticle};
                                edit.reticle = reticleDraft_;
                                preview(edit);
                            }
                        }
                        if (spread.commit) {
                            reticleDirty_ = true;
                            Edit edit{Action::SetReticle};
                            edit.reticle = reticleDraft_;
                            send(edit);
                        }
                        if (!(latest_.flags & ReticleLive))
                            ImGui::TextWrapped("Spread response changes apply on the next launch.");
                        crosshair::Appearance appearance =
                            crosshair::decode_armed(reticleDraft_.armed);
                        if (crosshair::render_appearance_controls(appearance, true)) {
                            reticleDraft_.armed =
                                crosshair::encode_armed(armedEnabled, appearance);
                            reticleDirty_ = true;
                            appearanceDirty_ = true;
                            if ((latest_.flags & ReticleLive) && ImGui::IsAnyItemActive()) {
                                Edit edit{Action::PreviewReticle};
                                edit.reticle = reticleDraft_;
                                preview(edit);
                            }
                        }
                        if (appearanceDirty_ && !ImGui::IsAnyItemActive() && !busy) {
                            Edit edit{}; edit.action = Action::SetReticle;
                            edit.reticle = reticleDraft_;
                            if (send(edit)) appearanceDirty_ = false;
                        }
                        ImGui::EndDisabled();
                        style::end_padded_tab_item();
                    }
                    if (style::begin_padded_tab_item("Unarmed")) {
                        bool useTexture = reticleDraft_.useTexture != 0;
                        ImGui::BeginDisabled(busy);
                        if (ImGui::Checkbox("Use exported DDS for next launch", &useTexture)) {
                            reticleDraft_.useTexture = useTexture ? 1u : 0u;
                            reticleDirty_ = true;
                            Edit edit{}; edit.action = Action::SetReticle;
                            edit.reticle = reticleDraft_;
                            send(edit);
                        }
                        ImGui::TextWrapped("Unarmed uses one texture. Changes to the selected DDS apply on next launch.");
                        static const char* scaleNames[] = {"0.5x", "1x", "2x", "4x"};
                        int scale = reticleDraft_.scale + 1;
                        if (ImGui::SliderInt("Unarmed scale", &scale, 0, 3,
                                scaleNames[(std::clamp)(scale, 0, 3)],
                                ImGuiSliderFlags_NoInput)) {
                            reticleDraft_.scale = scale - 1;
                            reticleDirty_ = true;
                            if (latest_.flags & ReticleLive) {
                                Edit edit{Action::PreviewReticle};
                                edit.reticle = reticleDraft_;
                                preview(edit);
                            }
                        }
                        if (reticleDirty_ && ImGui::IsItemDeactivatedAfterEdit()) {
                            Edit edit{}; edit.action = Action::SetReticle;
                            edit.reticle = reticleDraft_;
                            send(edit);
                        }
                        if (!(latest_.flags & ExportExists)) {
                            if (ImGui::Button("Export DDS")) {
                                Edit edit{}; edit.action = Action::ExportReticle;
                                edit.argument = 0;
                                send(edit);
                            }
                        } else if (!overwriteConfirm_) {
                            if (ImGui::Button("Export DDS (file exists)..."))
                                overwriteConfirm_ = true;
                        } else {
                            ImGui::TextWrapped("An exported DDS already exists. Replace it?");
                            if (ImGui::Button("Confirm overwrite")) {
                                Edit edit{}; edit.action = Action::ExportReticle;
                                edit.argument = 1;
                                send(edit);
                                overwriteConfirm_ = false;
                            }
                            ImGui::SameLine();
                            if (ImGui::Button("Cancel")) overwriteConfirm_ = false;
                        }
                        ImGui::EndDisabled();
                        style::end_padded_tab_item();
                    }
                    style::end_padded_tab_bar();
                }
                style::end_padded_tab_item();
            }

            if (style::begin_padded_tab_item("Others")) {
                bool autowalk = (latest_.flags & AutowalkEnabled) != 0;
                ImGui::BeginDisabled(busy);
                if (ImGui::Checkbox("Enable Autowalk", &autowalk)) {
                    Edit edit{}; edit.action = Action::SetAutowalk;
                    edit.argument = autowalk ? 1u : 0u;
                    send(edit);
                }
                ImGui::EndDisabled();
                ImGui::TextWrapped("Autowalk shortcuts are managed in the launcher settings.");
                style::end_padded_tab_item();
            }
            style::end_padded_tab_bar();
        }
        ImGui::Separator();
        if (pendingTicket_) ImGui::TextDisabled("Applying change...");
        else if (observedAckWord_ && ackResult != Result::Ok)
            ImGui::TextColored(ImVec4(1.0f, .55f, .35f, 1.0f), "%s", result_text(ackResult));
        else if (observedAckWord_ && ackResult == Result::Ok)
            ImGui::TextDisabled("%s", result_text(ackResult));
        hotkeys::Binding closeBinding;
        for (uint8_t key : status.hotkey) if (key) closeBinding.keys.push_back(key);
        ImGui::TextDisabled("Esc or %s closes this panel",
            closeBinding.keys.empty() ? "the overlay binding" :
                                        hotkeys::describe(closeBinding).c_str());
    }
    ImGui::End();
    requests_ = nullptr;
    return !open;
}

} // namespace overlay
