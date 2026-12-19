#include "overlay_panel.h"

#include "crosshair_appearance_ui.h"
#include "crosshair_live.h"
#include "artifact_decay_ui.h"
#include "hotkeys.h"
#include "imgui_internal.h"
#include "source_movement_math.h"
#include "style.h"
#include "third_person_ui.h"

#include <algorithm>
#include <cfloat>
#include <cmath>

namespace overlay {
namespace {

constexpr char panelTitle[] = "OP2.2 Patch Manager";
constexpr ImVec4 muted(0.55f, 0.50f, 0.50f, 1.0f);
constexpr ImVec4 warning(1.0f, 0.65f, 0.3f, 1.0f);
constexpr ImVec4 error(1.0f, 0.55f, 0.35f, 1.0f);
constexpr char const* scaleNames[] = {"0.5x", "1x", "2x", "4x"};
constexpr char degreesFormat[] = u8"%.1f\u00b0";

const char* result_text(Result result, Action action) {
    switch (result) {
    case Result::Ok:
        switch (action) {
        case Action::SetPatch:
        case Action::SetAirAcceleration: return "Saved for next launch.";
        case Action::SetArtifactDecayOptions: return "HUD settings saved.";
        case Action::ApplyFov:
        case Action::RestoreFov: return "FOV updated in this game.";
        case Action::ExportReticle: return "DDS saved beside the launcher.";
        default: return "Change saved.";
        }
    case Result::Invalid: return "The requested value was rejected.";
    case Result::FovUnavailable: return "Dynamic FOV is unavailable for this game.";
    case Result::SaveFailed: return "Could not save the requested setting.";
    case Result::ExportFailed: return "Could not export the reticle DDS.";
    }
    return "";
}

void text_wrapped(const char* text, const ImVec4& color = muted) {
    ImGui::PushStyleColor(ImGuiCol_Text, color);
    ImGui::TextWrapped("%s", text);
    ImGui::PopStyleColor();
}

template <typename Draw>
void draw_tab_page(const char* label, float footerHeight, Draw draw) {
    if (!ImGui::BeginTabItem(label)) return;
    ImGui::SetCursorPosY(ImGui::GetCursorPosY() + 5.0f);
    if (ImGui::BeginChild("page", ImVec2(0.0f, -footerHeight), ImGuiChildFlags_None,
            ImGuiWindowFlags_NoBackground))
        draw();
    ImGui::EndChild();
    ImGui::EndTabItem();
}

void draw_footer(const Hotkey& shortcut, const char* message, bool failed, bool& open) {
    ImGui::Separator();
    const auto& style = ImGui::GetStyle();
    const float buttonWidth = ImGui::CalcTextSize("Resume game").x + 2.0f * style.FramePadding.x;
    const float textWidth = ImGui::GetContentRegionAvail().x - buttonWidth - style.ItemSpacing.x;
    const float textHeight = 3.0f * ImGui::GetTextLineHeightWithSpacing();
    ImGui::BeginChild("feedback", ImVec2(textWidth, textHeight), ImGuiChildFlags_None,
        ImGuiWindowFlags_NoBackground | ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse);
    text_wrapped(message, failed ? error : style.Colors[ImGuiCol_Text]);

    hotkeys::Binding closeBinding;
    for (uint8_t key : shortcut) if (key) closeBinding.keys.push_back(key);
    const std::string hint = closeBinding.keys.empty() ? "Esc to resume"
        : "Esc or " + hotkeys::describe(closeBinding);
    const bool hintFits = ImGui::CalcTextSize(hint.c_str()).x <= textWidth;
    ImGui::TextColored(muted, "%s", hintFits ? hint.c_str() : "Esc or overlay shortcut");
    if (!hintFits) ImGui::SetItemTooltip("%s", hint.c_str());
    ImGui::EndChild();
    ImGui::SameLine();
    if (ImGui::Button("Resume game", ImVec2(buttonWidth, 0.0f))) open = false;
}

} // namespace

bool Panel::send(const Edit& edit) {
    if (!requests_ || pendingTicket_ || !haveView_ || !(latest_.flags & InputReady))
        return false;
    pendingTicket_ = requests_->edit.publish(edit);
    if (pendingTicket_) submittedAction_ = edit.action;
    return pendingTicket_ != 0;
}

void Panel::preview(const Edit& edit) {
    if (requests_ && !pendingTicket_ && haveView_ && (latest_.flags & InputReady))
        requests_->edit.publish(edit);
}

void Panel::edit_fov_slider(bool changed, float degrees) {
    const bool live = (latest_.flags & FovReady) != 0;
    const float previewDegrees = std::min(degrees, fov::kTargetMax);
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

bool Panel::save_reticle() {
    reticleDirty_ = true;
    Edit edit{Action::SetReticle};
    edit.reticle = reticleDraft_;
    return send(edit);
}

void Panel::close() noexcept {
    overwriteConfirm_ = false;
    appearanceDirty_ = false;
    airAccelerationEditing_ = false;
    if (!pendingTicket_) {
        observedAckWord_ = 0;
        fovDirty_ = false;
        reticleDirty_ = false;
        cameraDirty_ = false;
        patchesDirty_ = false;
        decayDirty_ = false;
    }
}

void Panel::draw_patches(bool busy) {
    ImGui::SeparatorText("Startup patches");
    text_wrapped("Next-launch settings take effect after a restart.");
    draw_patch_states(busy, false);
}

void Panel::draw_patch_states(bool busy, bool movement) {
    if (!haveView_) return;

    const struct { const char* name; const char* id; uint32_t bit; } patches[] = {
        {"Keep game running when unfocused", "##focus_pause", FocusPause},
        {"Confine cursor to game window", "##cursor_clip", CursorClip},
        {"Use Windows keyboard layout", "##windows_layout", WindowsLayout},
        {"Fix zero head bob", "##zero_head_bob", ZeroHeadBob},
        {"Accelerated quickload (experimental)", "##quickload", Quickload},
        {"Source air strafing", "##source_air_strafing", SourceAirStrafing},
        {"Source bunny hopping", "##source_bunny_hopping", SourceBunnyHopping},
        {"Source hold-to-hop", "##source_hold_to_hop", SourceHoldToHop},
    };
    if (!ImGui::BeginTable("Patch states", 3, ImGuiTableFlags_RowBg | ImGuiTableFlags_BordersInnerH))
        return;
    ImGui::TableSetupColumn("Patch", ImGuiTableColumnFlags_WidthStretch);
    ImGui::TableSetupColumn("This game", ImGuiTableColumnFlags_WidthFixed, ImGui::CalcTextSize("This game").x);
    ImGui::TableSetupColumn("Next launch", ImGuiTableColumnFlags_WidthFixed, ImGui::CalcTextSize("Next launch").x);
    ImGui::TableHeadersRow();
    constexpr uint32_t movementPatches = SourceAirStrafing | SourceBunnyHopping | SourceHoldToHop;
    for (const auto& patch : patches) {
        if (((patch.bit & movementPatches) != 0) != movement) continue;
        const bool available = (latest_.availablePatches & patch.bit) != 0;
        const bool running = (latest_.runningPatches & patch.bit) != 0;
        ImGui::TableNextRow();
        ImGui::TableSetColumnIndex(0);
        ImGui::AlignTextToFramePadding();
        text_wrapped(patch.name, available ? ImGui::GetStyleColorVec4(ImGuiCol_Text) : muted);
        ImGui::TableSetColumnIndex(1);
        ImGui::AlignTextToFramePadding();
        if (running) ImGui::TextUnformatted("On");
        else ImGui::TextColored(muted, "%s", available ? "Off" : "-");
        ImGui::TableSetColumnIndex(2);
        if (!available) {
            ImGui::AlignTextToFramePadding();
            ImGui::TextColored(muted, "Unavailable");
            continue;
        }
        const bool requiresBunny = patch.bit == SourceHoldToHop &&
            !(latest_.availablePatches & savedPatchesDraft_ & SourceBunnyHopping);
        bool enabled = (savedPatchesDraft_ & patch.bit) != 0;
        ImGui::BeginDisabled(busy || requiresBunny);
        if (ImGui::Checkbox(patch.id, &enabled)) {
            savedPatchesDraft_ = enabled ? savedPatchesDraft_ | patch.bit : savedPatchesDraft_ & ~patch.bit;
            patchesDirty_ = true;
            send({Action::SetPatch, (patch.bit << 1) | (enabled ? 1u : 0u)});
        }
        ImGui::EndDisabled();
        ImGui::SameLine();
        const bool nextLaunch = enabled && !requiresBunny;
        ImGui::TextColored(nextLaunch == running ? muted : warning, "%s", nextLaunch ? "On" : "Off");
    }
    ImGui::EndTable();
}

void Panel::draw_startup_checkbox(bool busy, Patch patch, const char* label) {
    const bool available = haveView_ && (latest_.availablePatches & patch);
    const bool running = haveView_ && (latest_.runningPatches & patch);
    bool enabled = available && (savedPatchesDraft_ & patch) != 0;
    ImGui::BeginDisabled(busy || !available);
    if (ImGui::Checkbox(label, &enabled) &&
        send({Action::SetPatch, (patch << 1) | (enabled ? 1u : 0u)})) {
        savedPatchesDraft_ = enabled ? savedPatchesDraft_ | patch : savedPatchesDraft_ & ~patch;
        patchesDirty_ = true;
    }
    ImGui::EndDisabled();
    if (!available) {
        text_wrapped(patch == PdaWiki ? "Requires the optional Wiki package and PDA Wiki definition." :
                     "Unavailable in patches.json.");
    } else {
        ImGui::TextColored(enabled != running ? warning : muted, "This game: %s    Next launch: %s",
                           running ? "On" : "Off", enabled ? "On" : "Off");
    }
}

void Panel::draw_pda(bool busy) {
    ImGui::SeparatorText("PDA tabs");
    draw_startup_checkbox(busy, PdaWiki, "PDA Wiki (experimental)");
    if (haveView_ && (latest_.availablePatches & PdaWiki))
        text_wrapped("Preloads Fandom at game launch. Closes after 30 minutes outside Wiki.");
    draw_startup_checkbox(busy, PdaNotes, "PDA Notes");
    text_wrapped("Notes and checklists are shared across saves in notes.json beside the launcher.");
    draw_startup_checkbox(busy, PdaStashes, "PDA Stashes (experimental)");
    text_wrapped("Search nearby rucksacks. Quick Stash deposits excess items and restocks from list-mode bags. Names, order, tags and pack targets are saved in stashes.json.");
    draw_startup_checkbox(busy, PdaArtifacts, "PDA Artifacts (experimental)");
    text_wrapped("Inspect belt resistances, plan combinations and retrieve missing artifacts from nearby list-mode bags.");
    draw_startup_checkbox(busy, PdaItems, "PDA Items (experimental)");
    text_wrapped("Browse item descriptions, compare stats and bookmark favorites. Read-only; may contain spoilers.");
}

void Panel::draw_others(bool busy, const artifactdecay::Sample& decay) {
    using artifactdecay::Cause;
    using artifactdecay::Region;
    using artifactdecay::State;

    if (latest_.flags & Recording) {
        ImGui::SeparatorText("Diagnostics");
        text_wrapped(latest_.flags & ExportingReport ? "Recording. Exporting report..." :
                     latest_.flags & ReportSaved ? "Recording. Last report saved." :
                     latest_.flags & ReportFailed ? "Recording. Last export failed." :
                     "Recording up to 60 seconds in memory. Export from the launcher or use your report shortcut.");
    }
    ImGui::SeparatorText("Interface");
    draw_startup_checkbox(busy, RoundedCursor, "Fix clipped cursor");
    draw_startup_checkbox(busy, LoadingScreen, "Enhanced loading screen");

    ImGui::SeparatorText("Artifact decay");
    draw_startup_checkbox(busy, ArtifactDecay, "Enable artifact decay readout##artifact_decay_master");
    const bool running = haveView_ && (latest_.runningPatches & ArtifactDecay);

    ImGui::SeparatorText("HUD");
    const bool optionsChanged = artifactdecay::ui::draw_options(decayDraft_, busy);
    if (!busy && optionsChanged) {
        decayDirty_ = true;
        if (!send({Action::SetArtifactDecayOptions, artifactdecay::encode_options(decayDraft_)}))
            decayDirty_ = false;
    }

    ImGui::SeparatorText("Current game");
    if (decay.region == Region::Inside) ImGui::TextUnformatted("Inside decay restrictor");
    else if (decay.region == Region::Outside) ImGui::TextUnformatted("Outside decay restrictor");
    else text_wrapped("Region unknown.");
    switch (decay.state) {
    case State::Off:
        text_wrapped(running ? "Readout unavailable for this game." : "Readout is off this game.");
        break;
    case State::Unavailable: text_wrapped("Waiting for the game timer."); break;
    case State::Idle: text_wrapped("No decay check scheduled."); break;
    case State::Pending:
        if (decay.remainingMs) {
            const auto seconds = static_cast<unsigned long long>((decay.remainingMs + 999) / 1000);
            ImGui::Text("Next check in %llu:%02llu (game time)", seconds / 60, seconds % 60);
        } else {
            ImGui::TextUnformatted("Decay check due.");
        }
        text_wrapped(decay.cause == Cause::Restrictor ? "Scheduled by a decay restrictor."
            : decay.cause == Cause::Retry ? "Retry after an earlier check." : "Origin unknown.");
        break;
    }
}

void Panel::draw_fov(bool busy) {
    const bool live = (latest_.flags & FovReady) != 0;
    ImGui::SeparatorText("Live FOV");
    if (live) {
        ImGui::AlignTextToFramePadding();
        ImGui::Text(u8"Current: %.1f\u00b0    Initial: %.1f\u00b0", latest_.currentFov, latest_.initialFov);
        const auto& style = ImGui::GetStyle();
        const float rowWidth = ImGui::GetItemRectSize().x + style.ItemSpacing.x
            + ImGui::CalcTextSize("Restore initial").x + 2.0f * style.FramePadding.x;
        if (ImGui::GetContentRegionAvail().x >= rowWidth) ImGui::SameLine();
        ImGui::BeginDisabled(busy);
        if (ImGui::Button("Restore initial")) send({Action::RestoreFov});
        ImGui::EndDisabled();
    } else if (latest_.flags & FovStarting) {
        text_wrapped("Waiting for Dynamic FOV to initialize.");
    } else if (latest_.flags & FovFailed) {
        text_wrapped("Dynamic FOV is unavailable. See the launcher's FOV tab.", warning);
    } else if (haveView_) {
        text_wrapped("Dynamic FOV was off at launch.");
    }

    ImGui::Spacing();
    ImGui::SeparatorText("Target and presets");
    ImGui::BeginDisabled(busy);
    bool enabled = fovDraft_.enabled != 0;
    if (ImGui::Checkbox("Enable Dynamic FOV next launch", &enabled)) {
        fovDraft_.enabled = enabled ? 1u : 0u;
        Edit edit{Action::SetFov};
        edit.fov = fovDraft_;
        fovDirty_ = send(edit);
    }
    if (ImGui::BeginTable("FOV values", 3)) {
        const float buttonWidth = ImGui::CalcTextSize("Apply target").x + 2.0f * ImGui::GetStyle().FramePadding.x;
        ImGui::TableSetupColumn("Value", ImGuiTableColumnFlags_WidthFixed, ImGui::CalcTextSize("Target FOV").x);
        ImGui::TableSetupColumn("Degrees", ImGuiTableColumnFlags_WidthStretch);
        ImGui::TableSetupColumn("Apply", ImGuiTableColumnFlags_WidthFixed, buttonWidth);
        for (int i = 0; i <= static_cast<int>(fovDraft_.presets.size()); ++i) {
            const bool target = i == 0;
            float& degrees = target ? fovDraft_.target : fovDraft_.presets[i - 1];
            ImGui::PushID(i);
            ImGui::TableNextRow();
            ImGui::TableSetColumnIndex(0);
            ImGui::AlignTextToFramePadding();
            if (target) ImGui::TextUnformatted("Target FOV");
            else ImGui::Text("Preset %d", i);
            ImGui::TableSetColumnIndex(1);
            ImGui::SetNextItemWidth(-FLT_MIN);
            const bool changed = ImGui::SliderFloat(target ? "##Target FOV" : "##preset",
                &degrees, fov::kMin, target ? fov::kTargetMax : fov::kMax,
                degreesFormat, ImGuiSliderFlags_NoInput);
            edit_fov_slider(changed, degrees);
            ImGui::TableSetColumnIndex(2);
            ImGui::BeginDisabled(!live);
            if (ImGui::Button(target ? "Apply target" : "Apply", ImVec2(buttonWidth, 0.0f)))
                send({Action::ApplyFov, 0, degrees});
            ImGui::EndDisabled();
            ImGui::PopID();
        }
        ImGui::EndTable();
    }
    ImGui::EndDisabled();
    text_wrapped(live ? "Drag to preview; release to save." : "Edits save for the next launch.");
    text_wrapped("120+ degrees may flicker. 180 can break rendering.", warning);

    ImGui::Spacing();
    ImGui::SeparatorText("FOV hotkeys");
    ImGui::BeginDisabled(busy);
    bool suspend = fovDraft_.hotkeys == 0;
    if (ImGui::Checkbox("Suspend FOV hotkeys", &suspend)) {
        fovDraft_.hotkeys = suspend ? 0u : 1u;
        Edit edit{Action::SetFov};
        edit.fov = fovDraft_;
        fovDirty_ = send(edit);
    }
    if (ImGui::GetContentRegionAvail().x >= 390.0f) ImGui::SameLine();
    ImGui::SetNextItemWidth(108.0f);
    if (ImGui::SliderFloat("Step", &fovDraft_.step, 0.01f, 10.0f,
            u8"%.2f\u00b0", ImGuiSliderFlags_NoInput))
        fovDirty_ = true;
    if (ImGui::IsItemDeactivatedAfterEdit()) {
        Edit edit{Action::SetFov};
        edit.fov = fovDraft_;
        fovDirty_ = send(edit);
    }
    ImGui::EndDisabled();
    ImGui::SetItemTooltip("Amount added or removed by the FOV hotkeys.");
}

void Panel::draw_armed(bool busy) {
    const bool live = (latest_.flags & ReticleLive) != 0;
    ImGui::SeparatorText("Armed appearance");
    bool armedEnabled = reticleDraft_.armed[0] != 0;
    if (ImGui::Checkbox("Customize Armed reticle", &armedEnabled)) {
        reticleDraft_.armed[0] = armedEnabled ? 1u : 0u;
        save_reticle();
    }
    if (!live) text_wrapped("Armed edits take effect on the next launch.");
    else text_wrapped(armedEnabled ? "Armed edits preview in this game." : "Enable customization to see the design in this game.");
    crosshair::Appearance appearance = crosshair::decode_armed(reticleDraft_.armed);
    if (crosshair::render_appearance_controls(appearance, true)) {
        reticleDraft_.armed = crosshair::encode_armed(armedEnabled, appearance);
        reticleDirty_ = true;
        appearanceDirty_ = true;
        if (live && ImGui::IsAnyItemActive()) {
            Edit edit{Action::PreviewReticle};
            edit.reticle = reticleDraft_;
            preview(edit);
        }
    }
    if (appearanceDirty_ && !busy && !ImGui::IsAnyItemActive() && save_reticle())
        appearanceDirty_ = false;
}

void Panel::draw_spread() {
    const bool live = (latest_.flags & ReticleLive) != 0;
    ImGui::SeparatorText("Spread response");
    text_wrapped(live ? "Drag to preview spread response in this game."
                     : "Spread changes take effect on the next launch.");
    const auto spread = crosshair::render_spread_controls(reticleDraft_.spreadSpeed);
    if (spread.preview) {
        reticleDirty_ = true;
        if (live) {
            Edit edit{Action::PreviewReticle};
            edit.reticle = reticleDraft_;
            preview(edit);
        }
    }
    if (spread.commit) save_reticle();
}

void Panel::draw_unarmed() {
    const bool live = (latest_.flags & ReticleLive) != 0;
    const bool exported = (latest_.flags & ExportExists) != 0;
    ImGui::SeparatorText("This game");
    const int runningScale = std::clamp(latest_.runningUnarmedScale + 1, 0, 3);
    ImGui::Text("%s scale  |  %s texture", scaleNames[runningScale],
        (latest_.flags & ReticleTextureInstalled) ? "Exported DDS" : "Game");

    ImGui::Spacing();
    ImGui::SeparatorText("Scale");
    int scale = reticleDraft_.scale + 1;
    ImGui::AlignTextToFramePadding();
    ImGui::TextUnformatted("Unarmed scale");
    ImGui::SameLine();
    ImGui::SetNextItemWidth(-FLT_MIN);
    if (ImGui::SliderInt("##Unarmed scale", &scale, 0, 3,
            scaleNames[std::clamp(scale, 0, 3)], ImGuiSliderFlags_NoInput)) {
        reticleDraft_.scale = scale - 1;
        reticleDirty_ = true;
        if (live) {
            Edit edit{Action::PreviewReticle};
            edit.reticle = reticleDraft_;
            preview(edit);
        }
    }
    if (reticleDirty_ && ImGui::IsItemDeactivatedAfterEdit()) save_reticle();
    text_wrapped(live ? "Scale changes preview in this game." : "Scale changes take effect on the next launch.");

    ImGui::Spacing();
    ImGui::SeparatorText("Texture for next launch");
    bool useTexture = reticleDraft_.useTexture != 0;
    if (ImGui::Checkbox("Use exported DDS for next launch", &useTexture)) {
        reticleDraft_.useTexture = useTexture ? 1u : 0u;
        save_reticle();
    }
    if (!exported) {
        text_wrapped(useTexture ? "No DDS found. Export the Armed design before restarting."
                               : "Export the Armed design to use it as an Unarmed texture.",
            useTexture ? warning : muted);
        if (ImGui::Button("Export DDS")) send({Action::ExportReticle, 0});
    } else if (!overwriteConfirm_) {
        text_wrapped("The exported DDS is available beside the launcher.");
        if (ImGui::Button("Export DDS (file exists)...")) overwriteConfirm_ = true;
    } else {
        text_wrapped("Replace the DDS with the current Armed design?", warning);
        if (ImGui::Button("Confirm overwrite")) {
            send({Action::ExportReticle, 1});
            overwriteConfirm_ = false;
        }
        ImGui::SameLine();
        if (ImGui::Button("Cancel")) overwriteConfirm_ = false;
    }
}

void Panel::draw_crosshair(bool busy) {
    if (ImGui::BeginTabBar("Reticle targets")) {
        draw_tab_page("Armed", 0.0f, [&] {
            ImGui::BeginDisabled(busy);
            draw_armed(busy);
            ImGui::EndDisabled();
            overwriteConfirm_ = false;
        });
        draw_tab_page("Unarmed", 0.0f, [&] {
            ImGui::BeginDisabled(busy);
            draw_unarmed();
            ImGui::EndDisabled();
        });
        draw_tab_page("Spread", 0.0f, [&] {
            ImGui::BeginDisabled(busy);
            draw_spread();
            ImGui::EndDisabled();
            overwriteConfirm_ = false;
        });
        ImGui::EndTabBar();
    }
}

bool Panel::draw_view(bool busy) {
    ImGui::SeparatorText("Better third person");
    const bool available = (latest_.availablePatches & BetterThirdPerson) != 0;
    if (!available) {
        if (haveView_) text_wrapped("Better third person is unavailable for this game.");
        return false;
    }
    const bool live = (latest_.flags & ViewLive) != 0;
    const bool savedEnabled = (savedPatchesDraft_ & BetterThirdPerson) != 0;
    bool enabled = savedEnabled;
    ImGui::BeginDisabled(busy);
    const auto changes = thirdperson::render_view_controls(cameraDraft_, enabled, available, live);
    ImGui::EndDisabled();
    cameraDirty_ |= changes.changed;
    if (changes.commit && (enabled != savedEnabled || !thirdperson::same_settings(cameraDraft_, latest_.camera))) {
        Edit edit{Action::SetView};
        edit.camera = cameraDraft_;
        edit.argument = enabled ? 1u : 0u;
        cameraDirty_ = send(edit);
    } else if (cameraDirty_ && changes.active && live &&
               (cameraDraft_.horizontal != latest_.camera.horizontal ||
                cameraDraft_.vertical != latest_.camera.vertical || changes.changed)) {
        Edit edit{Action::PreviewView};
        edit.camera = cameraDraft_;
        preview(edit);
    }
    return changes.active;
}

bool Panel::draw_movement(bool busy) {
    ImGui::SeparatorText("Autowalk");
    bool enabled = (latest_.flags & AutowalkEnabled) != 0;
    ImGui::BeginDisabled(busy);
    if (ImGui::Checkbox("Enable Autowalk", &enabled)) send({Action::SetAutowalk, enabled ? 1u : 0u});
    ImGui::EndDisabled();
    text_wrapped("Use your shortcut to start or stop walking in this game.");
    text_wrapped("Set the shortcut on the launcher's Movement tab.");

    ImGui::Spacing();
    ImGui::SeparatorText("Source movement (experimental)");
    text_wrapped("Source movement changes take effect after a restart.");
    draw_patch_states(busy, true);
    text_wrapped("Hold-to-hop requires Bunny hopping; its saved choice is kept.");

    ImGui::Spacing();
    const bool airAvailable = (latest_.availablePatches & SourceAirStrafing) != 0;
    if (!airAccelerationEditing_ && !(pendingTicket_ && submittedAction_ == Action::SetAirAcceleration))
        airAccelerationDraft_ = latest_.airAcceleration;
    ImGui::BeginDisabled(busy || !airAvailable);
    ImGui::AlignTextToFramePadding();
    ImGui::TextUnformatted("Air acceleration");
    ImGui::SameLine();
    const float resetWidth = ImGui::CalcTextSize("Reset").x + 2.0f * ImGui::GetStyle().FramePadding.x;
    ImGui::SetNextItemWidth(-resetWidth - ImGui::GetStyle().ItemSpacing.x);
    ImGui::SliderFloat("##Air acceleration", &airAccelerationDraft_, sourcemovement::airAccelerationMin,
        sourcemovement::airAccelerationMax, "%.2f", ImGuiSliderFlags_NoInput);
    const bool active = ImGui::IsItemActive();
    bool commit = ImGui::IsItemDeactivatedAfterEdit();
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
        ImGui::SetTooltip("0 suppresses Source steering without turning off the patch.");
    ImGui::SameLine();
    if (ImGui::Button("Reset")) {
        airAccelerationDraft_ = sourcemovement::airAcceleration;
        commit = true;
    }
    ImGui::EndDisabled();
    if (!busy && airAvailable && commit && airAccelerationDraft_ != latest_.airAcceleration)
        send({Action::SetAirAcceleration, 0, airAccelerationDraft_});
    text_wrapped("Air strafing only. Next launch; direction cap unchanged.");
    return active;
}

bool Panel::draw(const Status& status, Requests& requests, const artifactdecay::Sample& decay) {
    requests_ = &requests;
    // Read the acknowledgment before sampling settings, so a successful
    // edit cannot be overwritten by a view from before the acknowledgment.
    const uint64_t ackWord = status.ack.load();
    const uint32_t ackTicket = ticket(ackWord);
    if (ackTicket && ackTicket == pendingTicket_) {
        observedAckWord_ = ackWord;
        pendingTicket_ = 0;
        fovDirty_ = false;
        reticleDirty_ = false;
        cameraDirty_ = false;
        patchesDirty_ = false;
        decayDirty_ = false;
        appearanceDirty_ = false;
    }
    View sampled{};
    uint32_t sampledTicket = 0;
    if (status.view.read(sampled, sampledTicket)) {
        latest_ = sampled;
        haveView_ = true;
        if (!fovDirty_) fovDraft_ = sampled.fov;
        if (!reticleDirty_) reticleDraft_ = sampled.reticle;
        if (!cameraDirty_) cameraDraft_ = sampled.camera;
        if (!patchesDirty_) savedPatchesDraft_ = sampled.savedPatches;
        if (!decayDirty_) decayDraft_ = artifactdecay::decode_options(sampled.decayOptions);
    }
    const bool ready = haveView_ && (latest_.flags & InputReady) != 0;
    const bool busy = pendingTicket_ != 0 || !ready;

    const ImVec2 display = ImGui::GetIO().DisplaySize;
    constexpr float margin = 8.0f;
    const ImVec2 maxSize(std::max(1.0f, display.x - 2.0f * margin),
                         std::max(1.0f, display.y - 2.0f * margin));
    const ImVec2 minSize(std::min(340.0f, maxSize.x), std::min(260.0f, maxSize.y));
    const ImVec2 initialSize(std::min(500.0f, maxSize.x), std::min(422.0f, maxSize.y));
    ImGui::SetNextWindowPos(ImVec2(display.x - margin - initialSize.x, margin), ImGuiCond_Once);
    ImGui::SetNextWindowSize(initialSize, ImGuiCond_Once);
    ImGui::SetNextWindowSizeConstraints(minSize, maxSize);
    if (display.x != displayWidth_ || display.y != displayHeight_) {
        if (const auto* window = ImGui::FindWindowByName(panelTitle)) {
            const float width = std::clamp(window->SizeFull.x, minSize.x, maxSize.x);
            const float height = std::clamp(window->SizeFull.y, minSize.y, maxSize.y);
            const float right = std::max(margin, display.x - margin - width);
            const float bottom = std::max(margin, display.y - margin - height);
            const bool rightAligned = std::abs(window->Pos.x + window->SizeFull.x + margin - displayWidth_) < 2.0f;
            ImGui::SetNextWindowPos(ImVec2(rightAligned ? right : std::clamp(window->Pos.x, margin, right),
                                         std::clamp(window->Pos.y, margin, bottom)));
        }
        displayWidth_ = display.x;
        displayHeight_ = display.y;
    }

    bool open = true;
    bool cameraActive = false;
    bool airAccelerationActive = false;
    if (ImGui::Begin(panelTitle, &open, ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoCollapse |
            ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse)) {
        const float footerHeight = 3.0f * ImGui::GetTextLineHeightWithSpacing() + 6.0f;
        if (ImGui::BeginTabBar("Overlay tabs", ImGuiTabBarFlags_FittingPolicyScroll)) {
            draw_tab_page("Patches", footerHeight, [&] { draw_patches(busy); });
            draw_tab_page("Crosshair", footerHeight, [&] { draw_crosshair(busy); });
            draw_tab_page("FOV", footerHeight, [&] { draw_fov(busy); });
            draw_tab_page("View", footerHeight, [&] { cameraActive = draw_view(busy); });
            draw_tab_page("Movement", footerHeight, [&] { airAccelerationActive = draw_movement(busy); });
            draw_tab_page("PDA", footerHeight, [&] { draw_pda(busy); });
            draw_tab_page("Others", footerHeight, [&] { draw_others(busy, decay); });
            ImGui::EndTabBar();
        }
        const Result ackResult = static_cast<Result>(value(observedAckWord_));
        const bool failed = ready && !pendingTicket_ && observedAckWord_ && ackResult != Result::Ok;
        const char* message = !ready ? "Waiting for launcher input..."
            : pendingTicket_ ? "Applying change..."
            : observedAckWord_ ? result_text(ackResult, submittedAction_)
            : "Settings save automatically.";
        draw_footer(status.hotkey, message, failed, open);
    }
    ImGui::End();
    airAccelerationEditing_ = airAccelerationActive;
    if (!cameraActive && cameraDirty_ && !pendingTicket_) {
        cameraDirty_ = false;
        preview(Edit{Action::CancelViewPreview});
    }
    requests_ = nullptr;
    return !open;
}

} // namespace overlay
