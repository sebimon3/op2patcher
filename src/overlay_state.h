#pragma once

#include "fov_settings.h"
#include "crosshair_live.h"

#include <atomic>
#include <cstdint>
#include <cstring>
#include <type_traits>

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
    ReticleArmedInstalled   = 1u << 3,
    ReticleTextureInstalled = 1u << 4,
    AutowalkEnabled         = 1u << 5,
    ExportExists           = 1u << 6,
};

enum Patch : uint32_t {
    FocusPause = 1u,
    CursorClip = 2u,
    WindowsLayout = 4u,
};

struct FovOptions {
    uint32_t enabled = 0, hotkeys = 0;
    float target = fov::kDefault, step = 2.5f;
    std::array<float, 3> presets{67.5f, 80.0f, 90.0f};
};

struct ReticleOptions {
    uint32_t liveEditing = 0, useTexture = 0;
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
};

enum class Action : uint32_t {
    None, SetPatch, SetFov, ApplyFov, RestoreFov, SetReticle, ExportReticle, SetAutowalk,
    PreviewFov, PreviewReticle,
};

enum class Result : uint32_t { Ok, Invalid, FovUnavailable, SaveFailed, ExportFailed };

struct Edit {
    Action action = Action::None;
    uint32_t argument = 0;
    float degrees = 0;
    FovOptions fov;
    ReticleOptions reticle;
};

// One writer per page. Readers never block or observe mixed settings, even if
// the other process exits while publishing. Atomic reads can use read-only views.
template<class T>
class Channel {
    static_assert(std::is_trivially_copyable_v<T> && sizeof(T) % sizeof(uint32_t) == 0);
    using Words = std::array<uint32_t, sizeof(T) / sizeof(uint32_t)>;
public:
    uint32_t publish(const T& value) noexcept {
        Words words{};
        std::memcpy(words.data(), &value, sizeof(value));
        const uint32_t current = sequence_.load();
        const uint32_t next = current == 0xfffffffeu ? 2 : current + 2;
        sequence_.store(current + 1);
        for (size_t i = 0; i < words.size(); ++i) words_[i].store(words[i]);
        sequence_.store(next);
        return next;
    }

    bool read(T& value, uint32_t& ticket) const noexcept {
        const auto before = sequence_.load();
        if (!before || (before & 1u)) return false;
        Words words{};
        for (size_t i = 0; i < words.size(); ++i) words[i] = words_[i].load();
        if (before != sequence_.load()) return false;
        std::memcpy(&value, words.data(), sizeof(value));
        ticket = before;
        return true;
    }
private:
    std::atomic<uint32_t> sequence_{0};
    std::array<std::atomic<uint32_t>, std::tuple_size_v<Words>> words_{};
};

struct Status {
    const Hotkey hotkey{};
    std::atomic<uint64_t> heartbeat{0};
    Channel<View> view;
    std::atomic<uint64_t> ack{0};
};

struct Requests {
    std::atomic<uint64_t> interactiveFrame{0};
    std::atomic<uint64_t> panelFrame{0};
    // Drag previews may be overwritten by a newer sample or by the final edit.
    // Once the panel publishes a final edit, it waits for its acknowledgment.
    Channel<Edit> edit;
};

static_assert(sizeof(std::atomic<uint64_t>) == 8 && std::atomic<uint64_t>::is_always_lock_free);
static_assert(sizeof(std::atomic<uint32_t>) == 4 && std::atomic<uint32_t>::is_always_lock_free);
static_assert(sizeof(View) == 140 && sizeof(Edit) == 124);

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
