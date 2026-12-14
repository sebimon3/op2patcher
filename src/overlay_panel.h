#pragma once

#include "overlay_state.h"
#include "artifact_decay.h"

#include <cstdint>

namespace overlay {

class Panel {
public:
    // Called after ImGui::NewFrame; returns true if the player requests close.
    bool draw(const Status& status, Requests& requests, const artifactdecay::Sample& decay = {});
    void close() noexcept;

private:
    bool send(const Edit& edit);
    void preview(const Edit& edit);
    void edit_fov_slider(bool changed, float degrees);
    void draw_patches(bool busy);
    void draw_pda(bool busy);
    void draw_startup_checkbox(bool busy, Patch patch, const char* label);
    void draw_others(bool busy, const artifactdecay::Sample& decay);
    void draw_patch_states(bool busy, bool movement);
    void draw_fov(bool busy);
    void draw_crosshair(bool busy);
    void draw_armed(bool busy);
    void draw_unarmed();
    void draw_spread();
    bool draw_view(bool busy);
    bool draw_movement(bool busy);
    bool save_reticle();
    float displayWidth_ = 0.0f;
    float displayHeight_ = 0.0f;
    uint32_t pendingTicket_ = 0;
    Action submittedAction_ = Action::None;
    uint64_t observedAckWord_ = 0;
    View latest_{};
    FovOptions fovDraft_{};
    ReticleOptions reticleDraft_{};
    thirdperson::Settings cameraDraft_{};
    artifactdecay::Options decayDraft_{};
    float airAccelerationDraft_ = sourcemovement::airAcceleration;
    uint32_t savedPatchesDraft_ = 0;
    bool haveView_ = false;
    bool fovDirty_ = false;
    bool reticleDirty_ = false;
    bool cameraDirty_ = false;
    bool patchesDirty_ = false;
    bool decayDirty_ = false;
    bool airAccelerationEditing_ = false;
    bool appearanceDirty_ = false;
    bool overwriteConfirm_ = false;
    Requests* requests_ = nullptr;
};

} // namespace overlay
