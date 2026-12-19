#pragma once

#include <atomic>
#include <chrono>
#include <cstdint>

namespace diagnostics {

// Fixed numeric vocabulary only. No strings, identifiers, pointers, input
// events, script arguments or save data cross this boundary.
enum Kind : uint32_t {
    Frame, Focus, Input, Heartbeat, Reset, ResetResult, EndSceneFailure,
    Loading, RestoreSave, QuickRestart, Reconstruct, ClientFirst, ClientSecond,
    PrecacheDone, Inventory, Catalog, ArtifactSolver, RecipeSolver, Camera,
    Foreground, Service, WorkingSet, PrivateBytes, Fov, Features, Controllers, Count
};

inline uint64_t now() noexcept {
    // Both MSVC processes use the same monotonic performance counter.
    using namespace std::chrono;
    return duration_cast<microseconds>(steady_clock::now().time_since_epoch()).count();
}

struct Row { uint64_t time; Kind kind; uint32_t value; };

struct Ring {
    static constexpr uint64_t capacity = 65536;
    static constexpr uint64_t window = 60'000'000;
    struct Slot {
        std::atomic<uint64_t> stamp{}, time{}, data{};
    };
    std::atomic<uint64_t> next{};
    Slot slots[capacity]{};

    // Each producer reserves a sequence. Never wait for another thread or
    // the launcher. An unfinished slot is observable as a gap, even on exit.
    void add(uint64_t at, Kind kind, uint64_t value) noexcept {
        const auto id = next.fetch_add(1) + 1;
        auto& slot = slots[id % capacity];
        auto old = slot.stamp.load();
        if ((old & 1) || old / 2 >= id || !slot.stamp.compare_exchange_strong(old, id * 2 - 1)) return;
        slot.time.store(at);
        slot.data.store((uint64_t(kind) << 32) | (value > UINT32_MAX ? UINT32_MAX : value));
        slot.stamp.store(id * 2);
    }

    bool read(uint64_t id, Row& row) const noexcept {
        const auto& slot = slots[id % capacity];
        if (slot.stamp.load() != id * 2) return false;
        const auto data = slot.data.load();
        row = {slot.time.load(), Kind(data >> 32), uint32_t(data)};
        return row.kind < Count && slot.stamp.load() == id * 2;
    }
};
static_assert(std::atomic<uint64_t>::is_always_lock_free);

// Set once during verified overlay initialization; the child owns the
// mapping for its entire lifetime, including detached solver jobs.
inline std::atomic<Ring*> active{};
inline void mark(Kind kind, uint32_t value = 0) noexcept {
    if (auto* ring = active.load(std::memory_order_acquire)) ring->add(now(), kind, value);
}
struct Timer {
    Ring* ring;
    Kind kind;
    uint64_t start;
    explicit Timer(Kind k, bool enabled = true) noexcept :
        ring(enabled ? active.load(std::memory_order_acquire) : nullptr), kind(k), start(ring ? now() : 0) {}
    ~Timer() {
        if (ring) {
            const auto end = now();
            ring->add(end, kind, end - start);
        }
    }
};

} // namespace diagnostics
