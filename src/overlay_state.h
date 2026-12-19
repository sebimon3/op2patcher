#pragma once

#include "artifact_decay.h"
#include "fov_settings.h"
#include "crosshair_live.h"
#include "settings_channel.h"
#include "rolling_channel.h"
#include "wiki_channel.h"
#include "notes_channel.h"
#include "third_person_settings.h"
#include "source_movement_math.h"

#include <atomic>
#include <cstdint>

namespace overlay {

using Hotkey = std::array<uint8_t, hotkeys::kMaxKeys>;

inline bool valid_hotkey(const Hotkey& keys) noexcept {
    uint8_t previous = 0;
    for (const auto key : keys) {
        if (!key) { previous = 255; continue; }
        if (key <= previous || !hotkeys::bindable(key)) return false;
        previous = key;
    }
    return keys.front() != 0;
}

enum Flag : uint32_t {
    FovReady                = 1u << 0,
    InputReady              = 1u << 1,
    ReticleLive             = 1u << 2,
    ReticleTextureInstalled = 1u << 4,
    AutowalkEnabled         = 1u << 5,
    ExportExists           = 1u << 6,
    FovStarting            = 1u << 7,
    FovFailed              = 1u << 8,
    ViewLive               = 1u << 9,
    Recording              = 1u << 10,
    ExportingReport        = 1u << 11,
    ReportSaved            = 1u << 12,
    ReportFailed           = 1u << 13,
};

enum Patch : uint32_t {
    FocusPause = 1u,
    CursorClip = 2u,
    WindowsLayout = 4u,
    BetterThirdPerson = 8u,
    ZeroHeadBob = 16u,
    SourceAirStrafing = 32u,
    SourceBunnyHopping = 64u,
    SourceHoldToHop = 128u,
    ArtifactDecay = 256u,
    LoadingScreen = 512u,
    PdaWiki = 1024u,
    PdaNotes = 2048u,
    PdaStashes = 4096u,
    RoundedCursor = 8192u,
    Quickload = 16384u,
    PdaArtifacts = 32768u,
    PdaItems = 65536u,
};

struct FovOptions {
    uint32_t enabled = 0, hotkeys = 0;
    float target = fov::kDefault, step = 2.5f;
    std::array<float, 3> presets{67.5f, 80.0f, 90.0f};
};

struct ReticleOptions {
    uint32_t useTexture = 0;
    int32_t scale = 0;
    crosshair::ArmedWords armed{};
    float spreadSpeed = 0.0f;
};

struct View {
    uint32_t flags = 0, availablePatches = 0, runningPatches = 0, savedPatches = 0;
    float currentFov = 0, initialFov = 0;
    FovOptions fov;
    ReticleOptions reticle;
    int32_t runningUnarmedScale = 0;
    thirdperson::Settings camera;
    float airAcceleration = sourcemovement::airAcceleration;
    uint32_t decayOptions = artifactdecay::encode_options({});
};

enum class Action : uint32_t {
    None, SetPatch, SetFov, ApplyFov, RestoreFov, SetReticle, ExportReticle, SetAutowalk,
    PreviewFov, PreviewReticle, SetView, PreviewView, CancelViewPreview, SetAirAcceleration,
    SetArtifactDecayOptions,
};

enum class Result : uint32_t { Ok, Invalid, FovUnavailable, SaveFailed, ExportFailed };

struct Edit {
    Action action = Action::None;
    uint32_t argument = 0;
    float degrees = 0;
    FovOptions fov;
    ReticleOptions reticle;
    thirdperson::Settings camera;
};

using ipc::Channel;

struct Status {
    const Hotkey hotkey{};
    std::atomic<uint64_t> heartbeat{0};
    Channel<View> view;
    std::atomic<uint64_t> ack{0};
    Channel<wiki::Offer> wikiOffer;
    notes::Status notebook;
    notes::Status stashNames;
    rolling::Status saves;
};

struct Requests {
    std::atomic<uint64_t> interactiveFrame{0};
    std::atomic<uint64_t> panelFrame{0};
    // Drag previews may be overwritten by a newer sample or by the final edit.
    // Once the panel publishes a final edit, it waits for its acknowledgment.
    Channel<Edit> edit;
    std::atomic<uint64_t> wikiFrame{0};
    notes::Changes notebook;
    notes::Changes stashNames;
    rolling::Requests saves;
};

static_assert(sizeof(std::atomic<uint64_t>) == 8 && std::atomic<uint64_t>::is_always_lock_free);
static_assert(sizeof(std::atomic<uint32_t>) == 4 && std::atomic<uint32_t>::is_always_lock_free);
static_assert(sizeof(View) == 160 && sizeof(Edit) == 136);

inline constexpr uint64_t hostTimeout = 1500;
inline constexpr uint64_t inputTimeout = 500;

inline bool fresh(uint64_t now, uint64_t previous, uint64_t timeout) {
    return previous && now >= previous && now - previous <= timeout;
}

inline bool valid_fov(float value) { return value >= fov::kMin && value <= fov::kMax; }

inline uint32_t ticket(uint64_t word) {
    return static_cast<uint32_t>(word >> 32);
}

inline uint32_t value(uint64_t word) {
    return static_cast<uint32_t>(word);
}

inline uint64_t reply(uint32_t ticket, Result result) {
    return (uint64_t{ticket} << 32) | static_cast<uint32_t>(result);
}

} // namespace overlay
