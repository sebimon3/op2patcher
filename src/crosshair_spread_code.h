#pragma once

#include <array>
#include <cstdint>
#include <vector>

namespace crosshairarmed {

inline constexpr uint32_t spreadSite = 0xb68f9b;
inline constexpr std::array<uint8_t, 13> spreadPreimage{
    0x48,0x8b,0x84,0x24,0x30,0x01,0,0, // mov rax,[rsp+130h]
    0xf3,0x0f,0x10,0x40,0x14           // movss xmm0,[rax+14h]
};

inline std::vector<uint8_t> make_spread_leaf(float fixedSpeed, uint64_t liveWord) {
    std::vector<uint8_t> code;
    if (liveWord) {
        code = {0x48,0xb8}; // mov rax, liveWord
        const auto* address = reinterpret_cast<const uint8_t*>(&liveWord);
        code.insert(code.end(), address, address + sizeof(liveWord));
        code.insert(code.end(), {0x8b,0x00,0x85,0xc0}); // mov eax,[rax]; test eax,eax
    } else {
        code = {0xb8}; // mov eax, fixedSpeed bits
        const auto* speed = reinterpret_cast<const uint8_t*>(&fixedSpeed);
        code.insert(code.end(), speed, speed + sizeof(fixedSpeed));
    }
    code.insert(code.end(), {0x66,0x0f,0x6e,0xc0}); // movd xmm0,eax
    const auto object = code.size();
    code.insert(code.end(), spreadPreimage.begin(), spreadPreimage.begin() + 8);
    code[object + 4] += 8; // Return slot of this stack-neutral leaf.
    if (liveWord) {
        // Zero delegates to the original object field. The next consumer of
        // flags in the verified parent is preceded by its own COMISS.
        code.insert(code.end(), {0x75, 5});
        code.insert(code.end(), spreadPreimage.begin() + 8, spreadPreimage.end());
    }
    code.push_back(0xc3);
    return code;
}

} // namespace crosshairarmed
