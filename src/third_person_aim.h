#pragma once

#include <cstdint>

namespace thirdperson {

enum CameraMode { FirstEye, Chase, Freelook };
enum class AimChange { None, EnterFirstEye, ReturnToChase };

struct AimTransition {
    uintptr_t owner = 0;
    bool waitForAimRelease = false;

    void manual_camera(bool aiming) {
        owner = 0;
        waitForAimRelease = aiming;
    }

    bool requests_first_eye(int mode, uintptr_t item, bool aiming) const {
        return mode == Chase && item && aiming && !waitForAimRelease;
    }

    AimChange update(int mode, uintptr_t item, bool aiming, bool canSwitch, bool canEnter = true) {
        if (!aiming) waitForAimRelease = false;
        if (owner && mode != FirstEye) manual_camera(aiming);
        if (!canSwitch) return AimChange::None;

        if (owner && (!aiming || owner != item)) {
            manual_camera(aiming);
            return AimChange::ReturnToChase;
        }
        if (canEnter && requests_first_eye(mode, item, aiming)) {
            owner = item;
            return AimChange::EnterFirstEye;
        }
        return AimChange::None;
    }
};

} // namespace thirdperson
