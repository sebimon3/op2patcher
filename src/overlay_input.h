#pragma once

#include <cstddef>
#include <cstdint>
#include <array>

namespace overlay_input {

// Layout of Win64 DIDEVICEOBJECTDATA. Keep this layer independent of
// DirectInput headers so its state machine can be tested offline.
struct Event {
    std::uint32_t offset;
    std::uint32_t data;
    std::uint32_t timestamp;
    std::uint32_t sequence;
    std::uint64_t app_data;
};
static_assert(sizeof(Event) == 24, "Event must match Win64 DIDEVICEOBJECTDATA");

enum class Device : std::uint8_t { Keyboard, Mouse };
enum class Phase : std::uint8_t { Closed, Open, Closing };

constexpr std::uint32_t kMouseXOffset = 0;
constexpr std::uint32_t kMouseYOffset = 4;

class QuietDrain {
public:
    // A completed click may already be physically up but still buffered on
    // the other device. Drain both devices, but don't let ordinary motion
    // keep the gate closed. The gate still discards that motion until rearm.
    bool ready(Device device, std::uint64_t now, bool all_up, const Event* batch, std::size_t count) {
        if (!all_up || !quiet_batch(device, batch, count)) {
            reset();
            return false;
        }
        if (!first_quiet_) first_quiet_ = now;
        seen_ |= 1u << static_cast<unsigned>(device);
        return seen_ == 3 && now >= first_quiet_ && now - first_quiet_ >= 50;
    }

    void reset() { first_quiet_ = 0; seen_ = 0; }

private:
    static bool quiet_batch(Device device, const Event* batch, std::size_t count) {
        if (device == Device::Keyboard) return count == 0;
        for (std::size_t i = 0; i < count; ++i) {
            const auto offset = batch[i].offset;
            if (offset != kMouseXOffset && offset != kMouseYOffset) return false;
        }
        return true;
    }

    std::uint64_t first_quiet_ = 0;
    unsigned seen_ = 0;
};

struct RoutedEvent {
    Device device;
    Event event;
};

constexpr std::size_t kMaxInputEvents = 64;
constexpr std::size_t kKeyboardControls = 256;
constexpr std::size_t kMouseButtons = 8;
constexpr std::size_t kMaxControls = kKeyboardControls + kMouseButtons;
constexpr std::size_t kMaxOutputEvents = kMaxInputEvents + kMaxControls;
constexpr std::uint32_t kPressed = 0x80;
constexpr std::size_t kMaxHotkeyKeys = 8;
using Hotkey = std::array<std::uint8_t, kMaxHotkeyKeys>;
using ScanToVk = std::array<std::uint8_t, kKeyboardControls>;
constexpr std::uint32_t kMouseButton0Offset = 12; // DIMOFS_BUTTON0
constexpr std::uint32_t kMouseButton7Offset = 19; // DIMOFS_BUTTON7

struct Result {
    std::size_t count = 0;
    std::size_t required_capacity = 0;
    Phase phase = Phase::Closed;
    bool overflow = false;
};

class Gate {
public:
    explicit Gate(const Hotkey& hotkey = {}, const ScanToVk& scan_to_vk = {})
        : hotkey_(hotkey), scan_to_vk_(scan_to_vk), hotkey_valid_(valid_hotkey(hotkey)) {}

    Phase phase() const { return phase_; }
    bool toggle_valid() const { return hotkey_valid_; }
    void request_close() {
        // All forwarded controls were released on opening. The caller still
        // owes any queued deliveries and must gate rearming on that drain.
        if (phase_ == Phase::Open) phase_ = Phase::Closing;
    }
    void set_scan_to_vk(const ScanToVk& mapping) {
        if (mapping == scan_to_vk_) return;
        scan_to_vk_ = mapping;
        // Keep stock dispatch while closed. A scan that changed meaning
        // cannot become a new chord edge or arm while a bound key is held.
        key_down_.fill(false);
        for (std::size_t scan = 0; scan < scan_down_.size(); ++scan)
            if (scan_down_[scan]) key_down_[normalize_vk(scan_to_vk_[scan])] = true;
        hotkey_armed_ = false;
        request_close();
    }

    // `host_available` must be a fresh caller-side conjunction of host,
    // renderer/viewport, and focus health. `physical_all_up` must be sampled
    // independently of these filtered DirectInput buffers.
    //
    // Input and output must not alias. Capacity errors leave the gate and
    // caller buffers unchanged. Synthetic releases carry their originating
    // device so a keyboard-triggered transition can also release mouse state.
    // Supply kMaxOutputEvents slots for the fixed-capacity integration path.
    Result process(Device device, const Event* input, std::size_t count,
                   bool host_available, bool physical_all_up,
                   RoutedEvent* output, std::size_t output_capacity) {
        Result result;
        result.phase = phase_;
        if (count > kMaxInputEvents || (count != 0 && (!input || !output))) {
            result.overflow = true;
            result.required_capacity = count;
            return result;
        }

        const std::size_t conservative_required =
            count + (active_count_ + count < kMaxControls
                         ? active_count_ + count
                         : kMaxControls);
        result.required_capacity = conservative_required;
        if (output_capacity < conservative_required || (!output && conservative_required)) {
            result.overflow = true;
            return result;
        }

        std::size_t out = 0;
        if (!host_available) {
            hotkey_armed_ = false;
            if (phase_ == Phase::Open) begin_closing(0, output, out);
        }

        for (std::size_t i = 0; i < count; ++i) {
            const Event& event = input[i];
            if (phase_ != Phase::Closing && host_available &&
                !hotkey_armed_ && hotkey_released())
                hotkey_armed_ = true;
            if (device == Device::Keyboard) {
                const auto offset = event.offset;
                const auto vk = offset < scan_to_vk_.size() ? scan_to_vk_[offset] : 0;
                const bool down = (event.data & kPressed) != 0;
                const bool was_down = offset < kKeyboardControls && scan_down_[offset];
                if (offset < kKeyboardControls) scan_down_[offset] = down;
                if (vk) {
                    const auto logical = normalize_vk(vk);
                    if (logical) {
                        if (down) key_down_[logical] = true;
                        else key_down_[logical] = any_scan_for_vk_down(logical);
                        const bool edge = down && !was_down;
                        const bool shortcut = edge && hotkey_valid_ && hotkey_armed_ &&
                            host_available && is_hotkey_key(logical) && matches_hotkey();
                        if (phase_ == Phase::Open && (shortcut || (edge && logical == 0x1b))) {
                            begin_closing(event.timestamp, output, out);
                        } else if (phase_ == Phase::Closed && shortcut) {
                            phase_ = Phase::Open;
                            hotkey_armed_ = false;
                            // Earlier chord-prefix events already reached the
                            // game. Stop their held state; past actions cannot
                            // be rolled back.
                            release_forwarded(event.timestamp, output, out);
                        }
                    }
                }
            }

            if (phase_ == Phase::Closed) {
                append(device, output, out, event);
                update_forwarded(device, event);
            }
        }

        if (phase_ == Phase::Closing && physical_all_up) {
            scan_down_.fill(false);
            key_down_.fill(false);
            hotkey_armed_ = false;
            phase_ = Phase::Closed;
        }

        result.count = out;
        result.phase = phase_;
        return result;
    }

private:
    struct Held {
        Event down_event{};
        std::uint64_t order = 0;
        bool down = false;
    };

    static std::uint8_t normalize_vk(std::uint8_t vk) {
        switch (vk) {
        case 0xa0: case 0xa1: return 0x10; // VK_SHIFT
        case 0xa2: case 0xa3: return 0x11; // VK_CONTROL
        case 0xa4: case 0xa5: return 0x12; // VK_MENU
        default: return vk;
        }
    }

    static bool valid_hotkey(const Hotkey& hotkey) {
        bool padding = false;
        std::uint8_t previous = 0;
        for (auto raw : hotkey) {
            if (!raw) { padding = true; continue; }
            const auto vk = normalize_vk(raw);
            if (padding || raw != vk || vk < 8 || vk > 254 || vk == 0xe5 || vk == 0xe7 ||
                (previous && vk <= previous)) return false;
            previous = vk;
        }
        return previous != 0;
    }

    bool is_hotkey_key(std::uint8_t vk) const {
        if (!vk) return false;
        for (auto key : hotkey_) if (key && normalize_vk(key) == vk) return true;
        return false;
    }

    bool matches_hotkey() const {
        bool has_extra_modifier = false;
        for (std::size_t i = 0; i < key_down_.size(); ++i) {
            if (!key_down_[i]) continue;
            if ((i == 0x10 || i == 0x11 || i == 0x12 || i == 0x5b || i == 0x5c) &&
                !is_hotkey_key(static_cast<std::uint8_t>(i)))
                has_extra_modifier = true;
        }
        if (has_extra_modifier) return false;
        for (auto key : hotkey_) {
            if (!key) break;
            if (!key_down_[normalize_vk(key)]) return false;
        }
        return true;
    }

    bool hotkey_released() const {
        for (auto key : hotkey_) {
            if (!key) break;
            if (key_down_[normalize_vk(key)]) return false;
        }
        return true;
    }

    bool any_scan_for_vk_down(std::uint8_t vk) const {
        for (std::size_t i = 0; i < scan_down_.size(); ++i)
            if (scan_down_[i] && normalize_vk(scan_to_vk_[i]) == vk) return true;
        return false;
    }

    static void append(Device device, RoutedEvent* output, std::size_t& out,
                       const Event& event) {
        output[out++] = RoutedEvent{device, event};
    }

    Held* held(Device device, std::uint32_t offset) {
        if (device == Device::Keyboard)
            return offset < kKeyboardControls ? &keys_[offset] : nullptr;
        if (offset >= kMouseButton0Offset && offset <= kMouseButton7Offset)
            return &buttons_[offset - kMouseButton0Offset];
        return nullptr;
    }

    void update_forwarded(Device device, const Event& event) {
        Held* state = held(device, event.offset);
        if (!state)
            return;
        if (event.data & kPressed) {
            if (!state->down) {
                state->down_event = event;
                state->order = ++next_order_;
                state->down = true;
                ++active_count_;
            } else {
                state->down_event = event;
            }
        } else if (state->down) {
            state->down = false;
            --active_count_;
        }
    }

    void release_forwarded(std::uint32_t timestamp, RoutedEvent* output,
                           std::size_t& out) {
        // Emit in original down order, across keyboard and mouse controls.
        std::uint64_t after = 0;
        for (std::size_t n = 0; n < active_count_; ++n) {
            Held* next = nullptr;
            Device next_device = Device::Keyboard;
            auto consider = [&](Held& candidate, Device candidate_device) {
                if (candidate.down && candidate.order > after &&
                    (!next || candidate.order < next->order)) {
                    next = &candidate;
                    next_device = candidate_device;
                }
            };
            for (Held& key : keys_)
                consider(key, Device::Keyboard);
            for (Held& button : buttons_)
                consider(button, Device::Mouse);
            if (!next)
                break;

            Event release = next->down_event;
            release.data = 0;
            release.timestamp = timestamp;
            release.sequence = 0;
            release.app_data = 0;
            append(next_device, output, out, release);
            next->down = false;
            after = next->order;
        }
        active_count_ = 0;
    }

    void begin_closing(std::uint32_t timestamp, RoutedEvent* output,
                       std::size_t& out) {
        if (phase_ != Phase::Closing) {
            phase_ = Phase::Closing;
            release_forwarded(timestamp, output, out);
        }
    }

    Hotkey hotkey_{};
    ScanToVk scan_to_vk_{};
    bool hotkey_valid_ = false;
    Phase phase_ = Phase::Closed;
    std::array<bool, 256> key_down_{};
    std::array<bool, kKeyboardControls> scan_down_{};
    bool hotkey_armed_ = false;
    std::uint64_t next_order_ = 0;
    std::size_t active_count_ = 0;
    Held keys_[kKeyboardControls]{};
    Held buttons_[kMouseButtons]{};
};

} // namespace overlay_input
