#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <windows.h>

namespace sourcemovement {

enum class HopEvent : uint32_t { Queue = 1, Takeoff, Physics };

enum class TakeoffResult : uint32_t {
    Carried, NoMatchingQueue, WorldChanged, PlayerGuard, BodyChanged,
    StaleQueue, NotOrdinary, InvalidLift, ObservationOnly, NoCurrentVelocity,
};

enum class PlayerGuard : uint32_t {
    None, GameModeOrDisabled, ActorIdentity, CharacterIdentity, ActorCondition,
    ActorState, ActorBlocked, OverlayOrPaused, Foreground, CameraEffector,
    InputReceiver, HudDialog,
};

inline constexpr uint32_t hopDiagCapacity = 4096;
inline constexpr uint32_t beforeVelocityValid = 1u << 31;
inline constexpr uint32_t nativeVelocityValid = 1u << 30;
inline constexpr uint32_t appliedVelocityValid = 1u << 29;
inline constexpr uint32_t restoredLandingVelocity = 1u << 28;
inline constexpr uint32_t groundContactValid = 1u << 27;
inline constexpr uint32_t opposingContactValid = 1u << 26;
inline constexpr uint32_t cooldownValid = 1u << 25;
inline constexpr uint32_t delayedGroundCarry = 1u << 24;
inline constexpr uint32_t supportScopeSeen = 1u << 15;
inline constexpr uint32_t supportProducerSeen = 1u << 16;
inline constexpr uint32_t supportGenerated = 1u << 17;
inline constexpr uint32_t supportSelectorSeen = 1u << 18;
inline constexpr uint32_t supportSelected = 1u << 19;
inline constexpr uint32_t supportJoined = 1u << 20;
inline constexpr uint32_t supportFloorFiltered = 1u << 21;
inline constexpr unsigned hopContactOffsets[]{
    0x414, 0x415, 0x417, 0x418, 0x41a, 0x41c, 0x41d, 0x41e,
    0x421, 0x428, 0x42a, 0x42e, 0x42f, 0x430, 0x431,
};

enum class MeshProbe : uint32_t { None, Clearance, StepUp };

struct MeshHit {
    MeshProbe probe = MeshProbe::None;
    int32_t triangle = -1;
    uint32_t surface = 0;
    std::array<float, 9> vertices{};
    std::array<float, 3> center{}, side{}, forward{}, halfExtents{};
};
static_assert(sizeof(MeshHit) == 96);

struct SupportTriangle {
    int32_t triangle = -1;
    uint32_t surface = 0;
    float generatedDepth = 0, selectedDepth = 0;
};
static_assert(sizeof(SupportTriangle) == 16);

struct HopDiagnosticRow {
    volatile LONG64 stamp = 0;
    uint64_t step = 0, queuedStep = 0, body = 0;
    HopEvent event{};
    TakeoffResult result{};
    uint32_t actorState = 0, flags = 0;
    int32_t elevatorMode = -1;
    PlayerGuard playerGuard{};
    float dt = 0;
    uint32_t reserved = 0;
    std::array<float, 3> before{}, native{}, applied{};
    uint32_t padding = 0;
    std::array<float, 3> groundNormal{}, groundPoint{}, opposingNormal{}, opposingPoint{};
    int32_t movementCategory = -1;
    uint32_t contactCount = 0, jumpLatch = 0;
    float jumpCooldown = 0;
    MeshHit mesh{};
    SupportTriangle support{};
};
static_assert(sizeof(HopDiagnosticRow) == 280 && offsetof(HopDiagnosticRow, before) == 64 &&
              offsetof(HopDiagnosticRow, groundNormal) == 104 && offsetof(HopDiagnosticRow, mesh) == 168 &&
              offsetof(HopDiagnosticRow, support) == 264);

struct HopDiagnostics {
    uint32_t protocolVersion = 4, capacity = hopDiagCapacity;
    volatile LONG64 cursor = 0;
    HopDiagnosticRow rows[hopDiagCapacity]{};
};
static_assert(offsetof(HopDiagnostics, rows) == 16);

} // namespace sourcemovement
