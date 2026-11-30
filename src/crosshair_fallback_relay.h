#pragma once

#include <array>
#include <cstdint>
#include <cstring>

namespace crosshairfallback {

inline std::array<std::uint8_t,21> relay_code(unsigned slotOffset, uint32_t vtableOffset = 0x290) {
    std::array<std::uint8_t,21> code{
        0x4c,0x8b,0x1d,0,0,0,0,   // mov r11,[rip+slot]
        0x4d,0x85,0xdb,           // test r11,r11
        0x74,0x03,                // jz stock
        0x41,0xff,0xe3,           // jmp r11
        0xff,0xa0,0x90,0x02,0,0   // stock: jmp [rax+290h]
    };
    const auto displacement = static_cast<std::int32_t>(slotOffset) - 7;
    std::memcpy(code.data() + 3, &displacement, sizeof(displacement));
    std::memcpy(code.data() + 17, &vtableOffset, sizeof(vtableOffset));
    return code;
}

} // namespace crosshairfallback
