#include "crosshair_resize_patch.h"
#include "crosshair_armed_relation.h"
#include "crosshair_armed_frame.h"
#include "crosshair_fallback_protocol.h"
#include "crosshair_fallback_relay.h"
#include "crosshair_resize_code.h"

#include <array>


namespace {
constexpr uint32_t bodyRva = 0xb693c0;
constexpr uint32_t bodyFileOffset = 0xb687c0;
constexpr size_t bodySize = 0xb6a847 - bodyRva;

bool has_image_protection(HANDLE process, uint64_t base, uint64_t location,
                          size_t size, DWORD protection) {
    MEMORY_BASIC_INFORMATION info{};
    if (VirtualQueryEx(process, reinterpret_cast<void*>(location), &info, sizeof(info)) != sizeof(info))
        return false;
    const auto start = reinterpret_cast<uint64_t>(info.BaseAddress);
    return info.AllocationBase == reinterpret_cast<void*>(base) && info.Type == MEM_IMAGE &&
           info.State == MEM_COMMIT && info.Protect == protection && location >= start &&
           size <= info.RegionSize && location - start <= info.RegionSize - size;
}

bool read_matches(HANDLE process, uint64_t location, const void* expected, size_t size) {
    std::vector<uint8_t> actual(size);
    SIZE_T read = 0;
    return ReadProcessMemory(process, reinterpret_cast<const void*>(location), actual.data(), size, &read) &&
           read == size && std::memcmp(actual.data(), expected, size) == 0;
}

bool write_verified(HANDLE process, uint64_t location, const void* bytes, size_t size) {
    SIZE_T written = 0;
    return WriteProcessMemory(process, reinterpret_cast<void*>(location), bytes, size, &written) &&
           written == size && read_matches(process, location, bytes, size);
}
bool verify_renderer(HANDLE process, HANDLE verifiedFile, uint64_t gameBase,
                     uint32_t rva, uint32_t fileOffset, size_t size) {
    std::vector<uint8_t> stock(size);
    LARGE_INTEGER offset{};
    offset.QuadPart = fileOffset;
    DWORD read = 0;
    return SetFilePointerEx(verifiedFile, offset, nullptr, FILE_BEGIN) &&
        ReadFile(verifiedFile, stock.data(), static_cast<DWORD>(stock.size()), &read, nullptr) &&
        read == stock.size() &&
        has_image_protection(process, gameBase, gameBase + rva, size, PAGE_EXECUTE_READ) &&
        read_matches(process, gameBase + rva, stock.data(), stock.size());
}

bool replace_code(HANDLE process, uint64_t gameBase, uint64_t site, const uint8_t* before,
                  const uint8_t* after, size_t size) {
    auto* destination = reinterpret_cast<void*>(site);
    DWORD previous = 0;
    if (!VirtualProtectEx(process, destination, size, PAGE_READWRITE, &previous)) return false;
    const bool writable = previous == PAGE_EXECUTE_READ &&
        (has_image_protection(process, gameBase, site, size, PAGE_READWRITE) ||
         has_image_protection(process, gameBase, site, size, PAGE_WRITECOPY));
    const bool published = writable && read_matches(process, site, before, size) &&
        write_verified(process, site, after, size);
    DWORD ignored = 0;
    const bool restored = VirtualProtectEx(process, destination, size, PAGE_EXECUTE_READ, &ignored) &&
        has_image_protection(process, gameBase, site, size, PAGE_EXECUTE_READ);
    return published && restored && FlushInstructionCache(process, destination, size);
}

template<size_t Size>
bool install_code(HANDLE process, uint64_t gameBase, uint32_t siteRva,
                  const std::array<uint8_t,Size>& preimage, const uint8_t* code, size_t codeSize,
                  size_t slotOffset, uint64_t& slot, std::string& error) {
    static_assert(Size >= 6);
    const uint64_t site = gameBase + siteRva;
    if (!read_matches(process, site, preimage.data(), preimage.size())) {
        error = "Crosshair: renderer site does not match its verified instruction.";
        return false;
    }

    const size_t allocationSize = slotOffset ? slotOffset + sizeof(uint64_t) : codeSize;
    void* allocation = nullptr;
    for (const uint64_t distance : {0x04000000ULL, 0x08000000ULL, 0x10000000ULL, 0x20000000ULL,
                                    0x30000000ULL, 0x40000000ULL, 0x50000000ULL, 0x60000000ULL,
                                    0x70000000ULL}) {
        for (const auto address : {gameBase + distance, gameBase > distance ? gameBase - distance : 0}) {
            if (!address) continue;
            allocation = VirtualAllocEx(process, reinterpret_cast<void*>(address), allocationSize,
                                        MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
            if (allocation) break;
        }
        if (allocation) break;
    }
    if (!allocation) {
        error = "Crosshair: no code page is available near the verified DLL.";
        return false;
    }
    const auto address = reinterpret_cast<uint64_t>(allocation);
    const unsigned callOffset = slotOffset ? 1 : 0;
    const auto displacement = static_cast<int64_t>(address) - static_cast<int64_t>(site + callOffset + 5);
    DWORD previous = 0;
    MEMORY_BASIC_INFORMATION codePage{};
    if (displacement < INT32_MIN || displacement > INT32_MAX ||
        !write_verified(process, address, code, codeSize) ||
        !VirtualProtectEx(process, allocation, codeSize, PAGE_EXECUTE_READ, &previous) ||
        previous != PAGE_READWRITE ||
        VirtualQueryEx(process, allocation, &codePage, sizeof(codePage)) != sizeof(codePage) ||
        codePage.AllocationBase != allocation || codePage.Type != MEM_PRIVATE ||
        codePage.Protect != PAGE_EXECUTE_READ || !FlushInstructionCache(process, allocation, codeSize)) {
        VirtualFreeEx(process, allocation, 0, MEM_RELEASE); // no image instruction references it yet
        error = "Crosshair: cannot prepare and verify the executable renderer adapter.";
        return false;
    }
    if (slotOffset) {
        const uint64_t zero = 0;
        MEMORY_BASIC_INFORMATION slotPage{};
        const auto* slotAddress = reinterpret_cast<const void*>(address + slotOffset);
        if (VirtualQueryEx(process, slotAddress, &slotPage, sizeof(slotPage)) != sizeof(slotPage) ||
            slotPage.AllocationBase != allocation || slotPage.Protect != PAGE_READWRITE ||
            !read_matches(process, address + slotOffset, &zero, sizeof(zero))) {
            VirtualFreeEx(process, allocation, 0, MEM_RELEASE);
            error = "Crosshair: cannot verify the initially inactive renderer relay.";
            return false;
        }
    }

    std::array<uint8_t,Size> patch{};
    patch.fill(0x90);
    patch[callOffset] = 0xe8;
    const auto relative = static_cast<int32_t>(displacement);
    std::memcpy(patch.data() + callOffset + 1, &relative, sizeof(relative));
    if (!replace_code(process, gameBase, site, preimage.data(), patch.data(), patch.size())) {
        // A partial write may already reference the leaf. The loader callback
        // must terminate the stopped process without releasing this allocation.
        error = "Crosshair: site publication or protection verification failed.";
        return false;
    }
    if (slotOffset) slot = address + slotOffset;
    return true;
}
} // namespace

namespace crosshairarmed {
bool install_tint_capture(HANDLE process, HANDLE verifiedFile, uint64_t gameBase, std::string& error) {
    if (!verify_renderer(process, verifiedFile, gameBase, parentRva, parentFileOffset, parentEnd - parentRva)) {
        error = "Armed reticle: loaded HUD parent does not match the verified stock DLL.";
        return false;
    }
    for (const auto& branch : tintWrites) {
        const auto stock = tint_preimage(branch);
        if (!read_matches(process, gameBase + branch.rva, stock.data(), stock.size())) {
            error = "Armed reticle: native tint write did not match.";
            return false;
        }
    }
    for (const auto& branch : tintWrites) {
        const auto stock = tint_preimage(branch);
        const auto code = tint_leaf(branch);
        uint64_t unusedSlot = 0;
        if (!install_code(process, gameBase, branch.rva, stock, code.data(), code.size(), 0, unusedSlot, error))
            return false;
    }
    return true;
}
} // namespace crosshairarmed

namespace crosshairresize {
bool install_options(HANDLE process, HANDLE file, uint64_t base, int exponent,
                     uint64_t liveScale, bool texture, uint64_t& textureSlot, std::string& error) {
    textureSlot = 0;
    if (exponent < -1 || exponent > 2) {
        error = "Crosshair resize: unsupported scale.";
        return false;
    }
    if (!texture && !liveScale && !exponent) return true;
    if (!verify_renderer(process, file, base, bodyRva, bodyFileOffset, bodySize)) {
        error = "Crosshair: loaded unarmed renderer does not match the verified stock DLL.";
        return false;
    }
    if (texture &&
        (!verify_renderer(process, file, base, crosshairarmed::dispatcherRva, 0x5cd4e0,
                          crosshairarmed::dispatcherEnd - crosshairarmed::dispatcherRva) ||
         !verify_renderer(process, file, base, crosshairarmed::hudReturnRva - 5, 0xb615c7, 5))) {
        error = "Crosshair: loaded unarmed dispatcher does not match the verified stock DLL.";
        return false;
    }
    if (exponent || liveScale) {
        const auto code = liveScale ? make_live_leaf(liveScale) : make_leaf(exponent);
        uint64_t unusedSlot = 0;
        if (!install_code(process, base, siteRva, preimage, code.data(), code.size(), 0, unusedSlot, error))
            return false;
    }
    if (!texture) return true;
    SYSTEM_INFO system{};
    GetSystemInfo(&system);
    constexpr std::array<uint8_t,6> original{0xff,0x90,0x90,0x02,0,0};
    const auto code = crosshairfallback::relay_code(system.dwPageSize);
    return install_code(process, base, crosshairfallback::kDrawRva, original,
                        code.data(), code.size(), system.dwPageSize, textureSlot, error);
}
} // namespace crosshairresize

namespace crosshairarmed {
bool install_relays(HANDLE process, HANDLE file, uint64_t base,
                    RelaySlots& slots, std::string& error) {
    slots.fill(0);
    constexpr std::array<NativeDraw, 2> draws{lineDraw, texturedDraw};
    constexpr std::array<std::array<uint8_t, 6>, 2> preimages{{
        {0xff,0x90,0x88,0x02,0,0}, {0xff,0x90,0x90,0x02,0,0}
    }};
    if (!verify_renderer(process, file, base, dispatcherRva, 0x5cd4e0, dispatcherEnd - dispatcherRva) ||
        !verify_renderer(process, file, base, hudReturnRva - 5, 0xb615c7, 5)) {
        error = "Armed reticle: loaded HUD dispatcher or its caller does not match.";
        return false;
    }
    for (size_t i = 0; i < draws.size(); ++i) {
        const auto& draw = draws[i];
        if (!verify_renderer(process, file, base, draw.rendererRva, draw.rendererFileOffset,
                             draw.rendererEnd - draw.rendererRva) ||
            !read_matches(process, base + draw.drawRva, preimages[i].data(), preimages[i].size())) {
            error = "Armed reticle: loaded geometry helper or final native draw does not match.";
            return false;
        }
    }
    if (!install_tint_capture(process, file, base, error)) return false;
    SYSTEM_INFO system{};
    GetSystemInfo(&system);
    for (size_t i = 0; i < draws.size(); ++i) {
        const auto& draw = draws[i];
        const auto code = crosshairfallback::relay_code(system.dwPageSize, draw.vtableOffset);
        if (!install_code(process, base, draw.drawRva, preimages[i], code.data(), code.size(),
                          system.dwPageSize, slots[i], error)) return false;
    }
    return true;
}
} // namespace crosshairarmed
