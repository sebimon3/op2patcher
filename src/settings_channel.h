#pragma once

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <type_traits>

namespace ipc {

// One writer per page. Readers never block or observe mixed settings, even if
// the other process exits while publishing. Atomic reads can use read-only views.
template<class T>
class Channel {
    static_assert(std::is_trivially_copyable_v<T> && sizeof(T) % sizeof(uint32_t) == 0);
    static_assert(std::atomic<uint32_t>::is_always_lock_free);
    using Words = std::array<uint32_t, sizeof(T) / sizeof(uint32_t)>;
public:
    uint32_t publish(const T& value) noexcept {
        Words words{};
        std::memcpy(words.data(), &value, sizeof(value));
        const uint32_t current = sequence_.load();
        const uint32_t next = current == 0xfffffffeu ? 2 : current + 2;
        sequence_.store(current + 1);
        for (size_t i = 0; i < words.size(); ++i) words_[i].store(words[i]);
        sequence_.store(next);
        return next;
    }

    bool read(T& value, uint32_t& ticket) const noexcept {
        const auto before = sequence_.load();
        if (!before || (before & 1u)) return false;
        Words words{};
        for (size_t i = 0; i < words.size(); ++i) words[i] = words_[i].load();
        if (before != sequence_.load()) return false;
        std::memcpy(&value, words.data(), sizeof(value));
        ticket = before;
        return true;
    }
private:
    std::atomic<uint32_t> sequence_{0};
    std::array<std::atomic<uint32_t>, std::tuple_size_v<Words>> words_{};
};

} // namespace ipc
