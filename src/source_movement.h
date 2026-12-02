#pragma once

#include "source_movement_math.h"

#include <array>
#include <cstdint>
#include <string>
#include <windows.h>

namespace sourcemovement {

inline constexpr char patchId[] = "source_air_strafing";
inline constexpr char hopPatchId[] = "source_bunny_hopping";
inline constexpr char holdPatchId[] = "source_hold_to_hop";
inline constexpr char initExport[] = "InitializeSourceMovement";
#ifdef OP2_SOURCE_HOP_DIAGNOSTICS
inline constexpr uint32_t version = 6;
inline constexpr DWORD initialized = 0x53524336;
#else
inline constexpr uint32_t version = 4;
inline constexpr DWORD initialized = 0x53524334;
#endif
inline constexpr unsigned applyAccelerationRva = 0x9fbca0;
inline constexpr unsigned canJumpRva = 0x809470;
inline constexpr unsigned actorJumpRva = 0x9ebca0;
inline constexpr unsigned setVelocityImport = 0xb87448;
inline constexpr unsigned addForceImport = 0xb87830;

enum Feature : uint32_t { AirStrafing = 1, BunnyHopping = 2, HoldToHop = 4 };
enum Slot {
    AirForce, JumpGate, QueueJump, Takeoff, EarlyForce, ReverseForce,
#ifdef OP2_SOURCE_HOP_DIAGNOSTICS
    MeshClearance,
#endif
    MeshStep,
    StaticContacts, SphereContact, SortedSphereContact, SortedSphereRetry, CharacterContact, SimpleContact,
    SlotCount
};
inline constexpr uint32_t meshQueryRva = 0x9fd650, meshTestRva = 0x9fea70, meshStepSite = 0x9fe3ad;
#if defined(OP2_SOURCE_HOP_DIAGNOSTICS) || defined(OP2_SOURCE_MOVEMENT_FIXTURE)
inline constexpr uint32_t meshClearanceSite = 0x9fdf75;
#endif
inline constexpr uint32_t collideSphereRva = 0x5094c0, staticContactsRva = 0x9e6050;
inline constexpr uint32_t sphereContactRva = 0xa6d5e0, sortedSphereContactRva = 0xa6de20;
inline constexpr uint32_t initContactRva = 0xa01b50;
inline constexpr uint32_t staticContactsSite = 0x9e5ed7, sphereContactSite = 0x50b6f5;
inline constexpr uint32_t sortedSphereContactSite = 0x50bbd3, sortedSphereRetrySite = 0x50bf65;
inline constexpr uint32_t characterContactSite = 0x9eb9e9, simpleContactSite = 0x9ede31;
using Slots = std::array<uint64_t, SlotCount>;

inline bool valid_features(uint32_t flags) {
    return flags && !(flags & ~(AirStrafing | BunnyHopping | HoldToHop)) &&
        (!(flags & HoldToHop) || (flags & BunnyHopping));
}

inline bool uses_slot(uint32_t flags, unsigned slot) {
    return (flags & (slot == AirForce ? (AirStrafing | BunnyHopping) : BunnyHopping)) != 0;
}

struct InitRequest {
    uint32_t size = sizeof(InitRequest);
    uint32_t protocolVersion = version;
    uint64_t engine = 0;
    uint64_t game = 0;
    Slots slots{};
    uint32_t features = AirStrafing;
    uint32_t observeOnly = 0;
    float airAcceleration = sourcemovement::airAcceleration;
};
static_assert(sizeof(InitRequest) == 40 + SlotCount * sizeof(uint64_t));

#if defined(OP2_SOURCE_HOP_DIAGNOSTICS) || defined(OP2_SOURCE_MOVEMENT_FIXTURE)
// Private diagnostic: committed rows can be read from an owned process
// without attaching a debugger or touching its console/configuration.
inline constexpr unsigned traceCapacity = 4096;
struct TraceRow {
    volatile LONG64 stamp;
    uint64_t stepNumber;
    uint64_t body;
    float step;
    float verticalVelocity;
    Planar position;
    Planar velocity;
    Planar wish;
    Planar nativeDelta;
    Planar computedDelta;
    uint32_t applied;
    uint32_t nativeJump;
};
static_assert(sizeof(TraceRow) == 80);

struct Trace {
    uint32_t protocolVersion = 1;
    uint32_t capacity = traceCapacity;
    volatile LONG64 cursor = 0;
    TraceRow rows[traceCapacity]{};
};

struct HopTrace {
    uint32_t protocolVersion = 1;
    uint32_t reserved = 0;
    volatile LONG64 nativeGateAllowed = 0;
    volatile LONG64 acceptedWithRearm = 0;
    volatile LONG64 queued = 0;
    volatile LONG64 takeoffs = 0;
    volatile LONG64 carryApplied = 0;
    volatile LONG64 stockForcesSkipped = 0;
};
#endif

bool install(HANDLE child, HANDLE verifiedGame, uint64_t game, uint32_t features, Slots& slots, std::string& error);
bool overlay_blocks_movement();

} // namespace sourcemovement
