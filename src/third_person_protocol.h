#pragma once

#include <array>
#include <cstdint>
#include "third_person_settings.h"

namespace thirdperson {

inline constexpr char initExport[] = "InitializeThirdPerson";
inline constexpr uint32_t version = 8;
inline constexpr uint32_t initialized = 0x4f503254; // OP2T
inline constexpr uint32_t actorFovRva = 0x7f23e0;
inline constexpr uint32_t setCameraRva = 0x827010;
inline constexpr uint32_t managerUpdateImport = 0xb88070;
inline constexpr uint32_t managerUpdateRva = 0x89140;
inline constexpr uint32_t fireParamsRva = 0x818150;
inline constexpr uint32_t fireParamsEntry = 0xbd80a8;
inline constexpr uint32_t hudRayQueryImport = 0xb88370;
inline constexpr uint32_t hudRayQueryRva = 0x8c570;
inline constexpr uint32_t hudHitRva = 0xb62ed0;
inline constexpr uint32_t actorUseRva = 0x82bc80;
inline constexpr uint32_t headlampYawCameraSite = 0x8fcbe2;
inline constexpr uint32_t headlampPitchCameraSite = 0x8fcc72;
inline constexpr uint32_t pickupCameraSite = 0x808226;
inline constexpr uint32_t pickupReachSite = 0x808aee;
inline constexpr uint32_t canPickItemRva = 0x807a30;
inline constexpr uint32_t pickupModeOnRva = 0x807d90;

enum Slot {
    CameraUpdate, ActorFov, SelectFirstEye, SelectChase, SelectFreelook, ViewUpdate,
    HudRayQuery, ScheduledHit, UseHit, ActorUse, FireParams, HeadlampYawCamera, HeadlampPitchCamera,
    PickupCamera, PickupReach, SlotCount
};
using Slots = std::array<uint64_t, SlotCount>;

struct InitRequest {
    uint32_t size = sizeof(InitRequest);
    uint32_t protocolVersion = version;
    uint64_t game = 0;
    uint64_t engine = 0;
    Slots slots{};
    Settings settings{};
    uint64_t live = 0;
};
static_assert(sizeof(InitRequest) == 168);

} // namespace thirdperson
