#pragma once

#include <array>
#include <cstdint>

namespace rolling_input {

// The engine's quick_load action has two binding slots. The runtime translates
// those verified action-table entries into these physical DirectInput controls.
enum class BindingKind : std::uint8_t {
    None,
    KeyboardScan,
    MouseButtonOffset
};

struct Binding {
    BindingKind kind = BindingKind::None;
    std::uint8_t code = 0;

    static constexpr Binding keyboard_scan(std::uint8_t scan) {
        return {BindingKind::KeyboardScan, scan};
    }

    static constexpr Binding mouse_button(std::uint8_t offset) {
        return {BindingKind::MouseButtonOffset, offset};
    }

    constexpr bool valid() const {
        if (kind == BindingKind::KeyboardScan) return code != 0;
        if (kind == BindingKind::MouseButtonOffset) return code >= 12 && code <= 19;
        return false;
    }
};

struct ModalTrigger {
    std::array<Binding, 2> quick_load{};

    constexpr bool matches_keyboard_scan(std::uint32_t scan) const {
        for (const auto& binding : quick_load)
            if (binding.kind == BindingKind::KeyboardScan && binding.code == scan)
                return true;
        return false;
    }

    constexpr bool matches_mouse_button(std::uint32_t offset) const {
        for (const auto& binding : quick_load)
            if (binding.kind == BindingKind::MouseButtonOffset && binding.code == offset)
                return true;
        return false;
    }
};

} // namespace rolling_input
