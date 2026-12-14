#pragma once

#include "artifact_decay_boundary.h"
#include "artifact_decay_scene.h"

#include <atomic>
#include <cstdint>

namespace artifactdecay {

inline constexpr char patchId[] = "artifact_decay_readout";

// xrGame's protected Lua call for the two-argument script binder callbacks.
inline constexpr uint32_t binderCall = 0x1ea809;
inline constexpr uint32_t binderImport = 0xb893f0;

enum class State : uint32_t { Off, Unavailable, Idle, Pending };
enum class Cause : uint32_t { Unknown, Restrictor, Retry };
enum class Region : uint32_t { Unknown, Outside, Inside };

enum class Countdown : uint32_t { Off, LastFiveMinutes, WhilePending };

struct Options {
    bool showRegion = true;
    bool showScheduled = true;
    Countdown countdown = Countdown::Off;
    bool showBoundary = false;
};

inline constexpr uint32_t encode_options(const Options& options) {
    return (options.showRegion ? 1u : 0u) | (options.showScheduled ? 2u : 0u) |
        (static_cast<uint32_t>(options.countdown) << 2) | (options.showBoundary ? 16u : 0u);
}

inline constexpr bool valid_options(uint32_t bits) {
    return bits < 32 && ((bits >> 2) & 3u) <= static_cast<uint32_t>(Countdown::WhilePending);
}

inline constexpr Options decode_options(uint32_t bits) {
    if (!valid_options(bits)) return {};
    return {(bits & 1u) != 0, (bits & 2u) != 0, static_cast<Countdown>((bits >> 2) & 3u), (bits & 16u) != 0};
}

struct Sample {
    State state = State::Off;
    Cause cause = Cause::Unknown;
    uint64_t remainingMs = 0;
    uint64_t sampledAt = 0;
    uint64_t noticeAt = 0;
    Region region = Region::Unknown;
    uint64_t leftAt = 0;
    boundary::Position actor{};
    uint32_t zone = UINT32_MAX;
    boundary::Scene scene{};
};

struct Hud {
    bool scheduled = false;
    bool countdown = false;
    bool urgent = false;
    uint64_t remainingMs = 0;
    const char* region = nullptr;

    explicit operator bool() const { return scheduled || countdown || region; }
};

inline Hud make_hud(const Sample& sample, const Options& options, uint64_t now) {
    if (sample.state == State::Off) return {};
    Hud hud;
    if (sample.state == State::Pending) {
        hud.scheduled = options.showScheduled && sample.cause == Cause::Restrictor &&
            sample.noticeAt && now >= sample.noticeAt && now - sample.noticeAt < 5000;
        hud.urgent = sample.remainingMs <= 5u * 60u * 1000u;
        hud.countdown = options.countdown == Countdown::WhilePending ||
            (options.countdown == Countdown::LastFiveMinutes && hud.urgent);
        hud.remainingMs = sample.remainingMs;
    }

    if (options.showRegion) {
        if (sample.region == Region::Inside) {
            if (sample.state == State::Idle) hud.region = "Inside decay restrictor - no check scheduled";
            else if (sample.state == State::Pending) hud.region = "Inside decay restrictor - check pending";
            else hud.region = "Inside decay restrictor - timer unavailable";
        } else if (sample.region == Region::Outside && sample.leftAt &&
                   now >= sample.leftAt && now - sample.leftAt < 3000) {
            hud.region = "Left decay restrictor";
        }
    }
    return hud;
}

bool initialize(uint64_t game, uint64_t lua, uint64_t slot,
                const std::atomic<uint64_t>& heartbeat, bool decay = true, bool stashes = false) noexcept;
Sample read(uint64_t now) noexcept;
void set_boundary_polling(uint64_t engine, uint64_t game, bool active) noexcept;

} // namespace artifactdecay
