#pragma once

#include <atomic>
#include <cstdint>
#include <cstring>
#include <string>

namespace notes {
constexpr size_t capacity = 256 * 1024;
enum class Result : uint32_t { Waiting, Ready, Invalid, Failed, Conflict };

// Single writer per mapping. Copy only occupied words, never put a notebook
// on the game's stack. A stopped writer cannot strand a reader in a spin loop.
struct Snapshot {
    std::atomic<uint32_t> revision{0}, length{0};
    std::atomic<uint32_t> words[capacity / 4]{};

    uint32_t publish(const std::string& data) {
        if (data.empty() || data.size() > capacity) return 0;
        const auto old = revision.load();
        const auto next = old == 0xfffffffeu ? 2u : old + 2;
        revision.store(old + 1);
        length.store(uint32_t(data.size()), std::memory_order_relaxed);
        for (size_t i = 0; i < data.size(); i += 4) {
            uint32_t word = 0;
            std::memcpy(&word, data.data()+i, data.size()-i < 4 ? data.size()-i : 4);
            words[i/4].store(word, std::memory_order_relaxed);
        }
        revision.store(next);
        return next;
    }

    bool read(std::string& data, uint32_t& ticket) const {
        const auto before = revision.load();
        if (!before || (before & 1)) return false;
        const size_t n = length.load(std::memory_order_relaxed);
        if (!n || n > capacity) return false;
        data.resize(n);
        for (size_t i = 0; i < n; i += 4) {
            const auto word = words[i/4].load(std::memory_order_relaxed);
            std::memcpy(data.data()+i, &word, n-i < 4 ? n-i : 4);
        }
        std::atomic_thread_fence(std::memory_order_acquire);
        if (revision.load() != before) return false;
        ticket = before;
        return true;
    }
};

struct Status {
    Snapshot initial;
    std::atomic<Result> result{Result::Waiting};
    std::atomic<uint32_t> saved{0};
};
struct Changes {
    Snapshot latest;
    std::atomic<uint32_t> flush{0};
};
} // namespace notes
