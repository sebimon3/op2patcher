#pragma once

#include <cstddef>
#include <cstdint>
#include <cstring>

namespace restriction_merge {

constexpr std::size_t kBufferBytes = 4096;

struct Bytes {
    const char* data;
    std::size_t size;
};

struct InternStep {
    uint16_t tokenOffset;
    uint16_t tokenSize;
    uint16_t prefixSize;
};

struct Output {
    char data[kBufferBytes];
    std::size_t size;
    InternStep steps[kBufferBytes / 2];
    std::size_t stepCount;
};

enum class Result { Merged, Unsupported, TooLong, ProbeLimit };

// Keep this first prototype on plain restriction identifiers. Native _GetItem
// has other behavior for whitespace, empty items and repeated separators.
inline bool IdentifierByte(unsigned char ch) {
    return (ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z')
        || (ch >= '0' && ch <= '9') || ch == '_' || ch == '.' || ch == '-';
}

// The output is also the token store. Table entries contain a one-based byte
// position in it. The caller must ignore the output on any fallback result.
inline Result Merge(Bytes base, Bytes defaults, Output& output) {
    if (!base.data || (!defaults.data && defaults.size != 0)) return Result::Unsupported;
    if (base.size >= kBufferBytes || defaults.size >= kBufferBytes) return Result::TooLong;

    constexpr std::size_t kMaxSlots = kBufferBytes;
    uint16_t table[kMaxSlots];
    std::size_t slots = 16;
    const std::size_t maxItems = (base.size + defaults.size + 2) / 2;
    while (slots < maxItems * 2 && slots < kMaxSlots) slots *= 2;
    std::memset(table, 0, slots * sizeof(*table));

    output.size = base.size;
    output.stepCount = 0;
    std::memcpy(output.data, base.data, base.size);
    output.data[output.size] = '\0';

    const Bytes inputs[] = {base, defaults};
    for (unsigned source = 0; source < 2; ++source) {
        const Bytes list = inputs[source];
        std::size_t begin = 0;
        while (begin < list.size) {
            std::size_t end = begin;
            uint32_t hash = 2166136261u;
            while (end < list.size && list.data[end] != ',') {
                const auto ch = static_cast<unsigned char>(list.data[end]);
                if (!IdentifierByte(ch)) return Result::Unsupported;
                hash = (hash ^ ch) * 16777619u;
                ++end;
            }
            if (end == begin || (end < list.size && end + 1 == list.size)) return Result::Unsupported;

            const std::size_t length = end - begin;
            if (source != 0) {
                // Every nonempty token except the last occupies at least two bytes.
                output.steps[output.stepCount++] = {
                    static_cast<uint16_t>(begin),
                    static_cast<uint16_t>(length),
                    static_cast<uint16_t>(output.size),
                };
            }
            std::size_t slot = hash & (slots - 1);
            unsigned probes = 0;
            while (table[slot]) {
                const std::size_t offset = table[slot] - 1u;
                if (offset + length <= output.size
                    && (output.data[offset + length] == ',' || output.data[offset + length] == '\0')
                    && std::memcmp(output.data + offset, list.data + begin, length) == 0) {
                    break;
                }
                if (++probes == 64) return Result::ProbeLimit;
                slot = (slot + 1) & (slots - 1);
            }

            if (!table[slot]) {
                std::size_t offset = begin;
                if (source != 0) {
                    const std::size_t separator = output.size != 0 ? 1 : 0;
                    if (output.size + separator + length >= kBufferBytes) return Result::TooLong;
                    if (separator) output.data[output.size++] = ',';
                    offset = output.size;
                    std::memcpy(output.data + offset, list.data + begin, length);
                    output.size += length;
                    output.data[output.size] = '\0';
                }
                table[slot] = static_cast<uint16_t>(offset + 1);
            }
            begin = end + 1;
        }
    }
    return Result::Merged;
}

}  // namespace restriction_merge
