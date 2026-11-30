#pragma once

#include "overlay_state.h"

#include <cstdint>

namespace overlay {

class Panel {
public:
    // Called after ImGui::NewFrame; returns true if the player requests close.
    bool draw(const Status& status, Requests& requests);
    void close() noexcept;

private:
    bool send(const Edit& edit);
    void preview(const Edit& edit);
    void edit_fov_slider(bool changed, float degrees);
    uint32_t pendingTicket_ = 0;
    uint64_t observedAckWord_ = 0;
    View latest_{};
    FovOptions fovDraft_{};
    ReticleOptions reticleDraft_{};
    uint32_t savedPatchesDraft_ = 0;
    bool haveView_ = false;
    bool fovDirty_ = false;
    bool reticleDirty_ = false;
    bool patchesDirty_ = false;
    bool appearanceDirty_ = false;
    bool overwriteConfirm_ = false;
    Requests* requests_ = nullptr;
};

} // namespace overlay
