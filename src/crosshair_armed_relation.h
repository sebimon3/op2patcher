#pragma once

#include <array>
#include <cstdint>
#include <cstring>

namespace crosshairarmed {

enum class NativeTint : uint32_t { Default, Green, Yellow, Red, SpecialRed };

inline constexpr uint32_t parentRva = 0xb68a60;
inline constexpr uint32_t parentFileOffset = 0xb67e60;
inline constexpr uint32_t parentEnd = 0xb690ff;

struct TintWrite {
    uint32_t rva;
    NativeTint source;
    uint32_t stockArgb;
};

inline constexpr TintWrite tintWrites[]{
    {0xb68a94, NativeTint::Default,    0xffffffff},
    {0xb68c34, NativeTint::SpecialRed, 0xffff0000},
    {0xb68da3, NativeTint::Red,        0xffff0000},
    {0xb68db4, NativeTint::Yellow,     0xffffff80},
    {0xb68dc5, NativeTint::Green,      0xff00ff00},
};

inline bool known_tint(NativeTint source, uint32_t& rgb) {
    for (const auto& branch : tintWrites) {
        if (branch.source != source) continue;
        // Zero sentinel means retain the user's neutral RGB. Do not mix in
        // native alpha: these branches are opaque and are not a fade input.
        rgb = source == NativeTint::Default ? 0 : branch.stockArgb & 0x00ffffff;
        return true;
    }
    return false;
}

// The armed renderer saves its two arguments in slots 1 and 2, using its
// 0x128-byte native stack frame. The unused third incoming home slot belongs
// to this invocation and is above all call-out frames; no TLS is required.
inline constexpr uint32_t tintLocalOffset = 0x140;

inline std::array<uint8_t,7> tint_preimage(const TintWrite& branch) {
    std::array<uint8_t,7> stock{0xc7,0x40,0x30,0,0,0,0}; // mov dword ptr [rax+30h],imm32
    std::memcpy(stock.data() + 3, &branch.stockArgb, sizeof(branch.stockArgb));
    return stock;
}

inline std::array<uint8_t,19> tint_leaf(const TintWrite& branch) {
    std::array<uint8_t,19> code{
        0xc7,0x84,0x24,0,0,0,0,0,0,0,0, // mov dword ptr [rsp + tintLocalOffset + 8],source
        0xc7,0x40,0x30,0,0,0,0,          // replay stock store exactly
        0xc3,
    };
    const uint32_t offset = tintLocalOffset + 8, source = static_cast<uint32_t>(branch.source);
    std::memcpy(code.data() + 3, &offset, sizeof(offset));
    std::memcpy(code.data() + 7, &source, sizeof(source));
    std::memcpy(code.data() + 14, &branch.stockArgb, sizeof(branch.stockArgb));
    return code;
}

} // namespace crosshairarmed
