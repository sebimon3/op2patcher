#pragma once

#include <array>
#include <cstdint>
#include "third_person_settings.h"

namespace thirdperson {

inline constexpr char initExport[] = "InitializeThirdPerson";
inline constexpr uint32_t version = 4;
inline constexpr uint32_t initialized = 0x4f503254; // OP2T
inline constexpr uint32_t actorFovRva = 0x7f23e0;
inline constexpr uint32_t setCameraRva = 0x827010;
inline constexpr uint32_t managerUpdateImport = 0xb88070;
inline constexpr uint32_t managerUpdateRva = 0x89140;

enum Slot { CameraUpdate, ActorFov, SelectFirstEye, SelectChase, SelectFreelook, ViewUpdate, SlotCount };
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
static_assert(sizeof(InitRequest) == 96);

} // namespace thirdperson
