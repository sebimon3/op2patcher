#pragma once

#include <array>
#include <cstdint>

namespace overlay {

inline constexpr char initExport[] = "InitializeOverlayPrototype";
inline constexpr uint32_t version = 18;
inline constexpr uint32_t initialized = 0x4f50324f; // OP2O

enum Slot { EndScene, Reset, ResetRetry, Keyboard, KeyboardRetry, Mouse, MouseRetry, SlotCount };
using Slots = std::array<uint64_t, SlotCount>;

struct InitRequest {
    uint32_t size = sizeof(InitRequest);
    uint32_t protocolVersion = version;
    uint64_t engine = 0;
    uint64_t status = 0;
    uint64_t requests = 0;
    Slots slots{};
    uint64_t decayGame = 0;
    uint64_t decayLua = 0;
    uint64_t decaySlot = 0;
    uint64_t decayRenderer = 0;
    uint64_t decayWorldSlot = 0;
    uint64_t wikiGame = 0;
    uint64_t wikiSlot = 0;
    uint64_t wikiCursorSlot = 0;
    uint32_t observeStashes = 0;
    uint32_t observeDecay = 0;
    uint64_t recorder = 0;
    uint64_t rollingGame = 0, rollingCore = 0;
    uint64_t rollingThread = 0;
    std::array<uint64_t,9> rollingSlots{};
};
static_assert(sizeof(InitRequest) == 264);

} // namespace overlay
