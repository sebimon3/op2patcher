#pragma once

#include <algorithm>
#include <cstdint>
#include <windows.h>

namespace patchmemory {

// Keep the entire allocation within signed rel32 reach of every reference
// between firstReference and lastReference, in either direction.
inline void* allocate_near_code(HANDLE process, size_t size,
                                uint64_t firstReference, uint64_t lastReference) {
    SYSTEM_INFO system{};
    GetSystemInfo(&system);
    const uint64_t page = system.dwPageSize;
    const uint64_t granularity = system.dwAllocationGranularity;
    constexpr uint64_t reach = INT32_MAX;
    const uint64_t userStart = reinterpret_cast<uint64_t>(system.lpMinimumApplicationAddress);
    const uint64_t userEnd = reinterpret_cast<uint64_t>(system.lpMaximumApplicationAddress) + 1;
    if (!size || firstReference > lastReference || lastReference >= userEnd || size > reach)
        return nullptr;

    const uint64_t roundedSize = (size + page - 1) & ~(page - 1);
    const uint64_t start = (std::max)(userStart, lastReference > reach ? lastReference - reach : 0);
    const uint64_t end = (std::min)(userEnd, firstReference + reach + 1);
    const auto align = [granularity](uint64_t address) {
        return (address + granularity - 1) & ~(granularity - 1);
    };

    for (uint64_t candidate = align(start); candidate < end && roundedSize <= end - candidate;) {
        auto* address = reinterpret_cast<void*>(candidate);
        MEMORY_BASIC_INFORMATION memory{};
        if (VirtualQueryEx(process, address, &memory, sizeof(memory)) != sizeof(memory)) return nullptr;
        const uint64_t regionEnd = reinterpret_cast<uint64_t>(memory.BaseAddress) + memory.RegionSize;
        if (regionEnd <= candidate) return nullptr;
        if (memory.State == MEM_FREE && roundedSize <= regionEnd - candidate) {
            if (void* allocation = VirtualAllocEx(process, address, size,
                                                  MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE))
                return allocation;
            // The target may have reserved this address since the query.
            if (GetLastError() != ERROR_INVALID_ADDRESS) return nullptr;
            candidate += granularity;
        } else {
            candidate = align(regionEnd);
        }
    }
    return nullptr;
}

} // namespace patchmemory
