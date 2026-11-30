#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <utility>
#include <vector>

namespace crosshairresize {

inline constexpr uint32_t siteRva = 0xb6a28f;
inline constexpr std::array<uint8_t,6> preimage{0xf3,0x0f,0x10,0x44,0x24,0x7c};

// The generalized envelope rejects nonfinite and out-of-range values before
// any FP arithmetic. All FP operations for admitted values are exact (see the
// independent geometry fixture). Declined tuples keep both original extents.
inline void append_resize_body(std::vector<uint8_t>& bytes, uint32_t stackDelta,
                               int scaleExponent = 1, uint64_t scaleWord = 0) {
    std::vector<size_t> rejects;
    auto append32 = [&](uint32_t value) {
        for (unsigned shift = 0; shift < 32; shift += 8)
            bytes.push_back(static_cast<uint8_t>(value >> shift));
    };
    auto reject = [&](uint8_t branch) {
        bytes.insert(bytes.end(), {0x0f,branch});
        rejects.push_back(bytes.size());
        append32(0);
    };
    auto require_range = [&](uint32_t offset, uint32_t low, uint32_t high) {
        for (const auto& [bound,branch] : std::array<std::pair<uint32_t,uint8_t>,2>{
                 {{low,0x82},{high,0x87}}}) { // JB, JA
            bytes.insert(bytes.end(), {0x81,0xbc,0x24}); // cmp [rsp+disp32], imm32
            append32(offset + stackDelta);
            append32(bound);
            reject(branch);
        }
    };
    require_range(0x78, 0x3d000000, 0x45800000); // half extent [1/32, 4096]
    require_range(0x7c, 0x3d800000, 0x46800000); // center [1/16, 16384]
    require_range(0x80, 0x3d800000, 0x46800000);
    require_range(0xf8, 0x3f800000, 0x46800000); // viewport [1, 16384]
    require_range(0xfc, 0x3f800000, 0x46800000);
    bytes.insert(bytes.end(), {0x8b,0x84,0x24}); // mov eax, [rsp+halfX]
    append32(0x78 + stackDelta);
    bytes.insert(bytes.end(), {0x3b,0x84,0x24}); // cmp eax, [rsp+halfY]
    append32(0x84 + stackDelta);
    reject(0x85); // JNE
    if (scaleWord) {
        bytes.insert(bytes.end(), {0x48,0xb8}); // mov rax, absolute immutable address
        append32(static_cast<uint32_t>(scaleWord));
        append32(static_cast<uint32_t>(scaleWord >> 32));
        bytes.insert(bytes.end(), {0x8b,0x00,0x85,0xc0}); // mov eax,[rax]; test eax,eax
        reject(0x84); // 1x: replay without touching the extents
        std::array<size_t, 2> accepted{};
        size_t index = 0;
        for (const uint32_t addend : {0xff800000u, 0x00800000u}) {
            bytes.push_back(0x3d); // cmp eax, imm32
            append32(addend);
            bytes.insert(bytes.end(), {0x74, 0}); // JE to ADD
            accepted[index++] = bytes.size() - 1;
        }
        bytes.push_back(0x3d);
        append32(0x01000000u);
        reject(0x85); // Unknown scale stays stock
        for (const size_t jump : accepted)
            bytes[jump] = static_cast<uint8_t>(bytes.size() - jump - 1);
        bytes.insert(bytes.end(), {0x03,0x84,0x24}); // add eax,[rsp+halfX]
        append32(0x78 + stackDelta);
    } else {
        bytes.push_back(0x05); // add eax,imm32
        append32(static_cast<uint32_t>(scaleExponent) << 23);
    }
    auto check_axis = [&](uint32_t center, uint32_t viewport) {
        bytes.insert(bytes.end(), {
            0x66,0x0f,0x6e,0xc8,       // movd xmm1,eax
            0xf3,0x0f,0x5a,0xc9,       // cvtss2sd xmm1,xmm1
            0xf3,0x0f,0x5a,0x84,0x24  // cvtss2sd xmm0,[rsp+center]
        });
        append32(center + stackDelta);
        bytes.insert(bytes.end(), {0x66,0x0f,0x2e,0xc1}); // ucomisd xmm0,xmm1
        reject(0x82); // center < scaled half extent
        bytes.insert(bytes.end(), {
            0xf2,0x0f,0x58,0xc1,       // addsd xmm0,xmm1
            0xf3,0x0f,0x5a,0x8c,0x24  // cvtss2sd xmm1,[rsp+viewport]
        });
        append32(viewport + stackDelta);
        bytes.insert(bytes.end(), {0x66,0x0f,0x2e,0xc1});
        reject(0x87); // center + scaled > viewport
    };
    check_axis(0x7c, 0xf8);
    check_axis(0x80, 0xfc);
    for (uint32_t offset : {0x78u,0x84u}) {
        bytes.insert(bytes.end(), {0x89,0x84,0x24}); // mov [rsp+half], eax
        append32(offset + stackDelta);
    }
    for (size_t branch : rejects) {
        const auto distance = static_cast<uint32_t>(bytes.size() - (branch + 4));
        std::memcpy(bytes.data() + branch, &distance, sizeof(distance));
    }
}

inline std::vector<uint8_t> make_leaf(int scaleExponent = 1) {
    std::vector<uint8_t> code;
    append_resize_body(code, 8, scaleExponent); // CALL pushed the original-frame return PC
    // RAX, XMM1 and arithmetic flags are dead at the exact native continuation.
    // Replay MOVSS xmm0,[native rsp+0x7c], then unwind the leaf via ordinary RET.
    code.insert(code.end(), {0xf3,0x0f,0x10,0x84,0x24,0x84,0,0,0,0xc3});
    return code;
}

inline std::vector<uint8_t> make_live_leaf(uint64_t scaleWord) {
    std::vector<uint8_t> code;
    append_resize_body(code, 8, 0, scaleWord);
    code.insert(code.end(), {0xf3,0x0f,0x10,0x84,0x24,0x84,0,0,0,0xc3});
    return code;
}

} // namespace crosshairresize
