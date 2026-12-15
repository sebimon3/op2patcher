#pragma once

#include <atomic>
#include <cstdint>
#include <cstring>

namespace wiki {
// CEF input and layout use DIPs; only the shared bitmap uses physical pixels.
inline constexpr int viewWidth = 1280, viewHeight = 640;
inline constexpr float pixelRatio = 1.5f;
inline constexpr int width = int(viewWidth * pixelRatio), height = int(viewHeight * pixelRatio);
inline constexpr uint32_t version = 3;
inline constexpr char home[] = "https://op-2.fandom.com/";
enum class Action : uint32_t { Move, Down, Up, Wheel, Back, Forward, Home, Reload, Zoom, Key, Text, Search };
struct Event {
    Action action;
    int x = 0, y = 0, value = 0, modifiers = 0;
    uint32_t session = 0;
};
struct Bookmark {
    char url[2048]{};
    int scroll = 0;
};
enum class State : uint32_t { Off, Starting, Ready, Failed };
struct Offer {
    State state = State::Off;
    wchar_t name[64]{};
};

// One writer per direction. Never wait for the other process on the game thread.
struct Page {
    uint32_t protocol = version;
    std::atomic<uint32_t> stop{0}, frame{0}, paints{0};
    std::atomic<int> response{0};
    Bookmark resume{}, current{}; // read by launcher only after process exit
    static constexpr uint32_t capacity = 256;
    Event queue[capacity]{};
    std::atomic<uint32_t> head{0}, tail{0};
    // The panel increments on connect and disconnect. Odd means visible.
    // A rapid close/reopen still invalidates input from the previous view.
    std::atomic<uint32_t> session{0};
    // CEF can refresh the last image even when no panel is consuming it.
    // Both sides skip a busy frame rather than blocking the render thread.
    std::atomic<uint32_t> copying{0};
    uint8_t pixels[width * height * 4];

    bool push(Event event) {
        const auto i = head.load(std::memory_order_relaxed);
        if (i - tail.load(std::memory_order_acquire) >= capacity) return false;
        event.session = session.load();
        queue[i % capacity] = event;
        head.store(i + 1, std::memory_order_release);
        return true;
    }
    bool pop(Event& event) {
        const auto i = tail.load(std::memory_order_relaxed);
        if (i == head.load(std::memory_order_acquire)) return false;
        event = queue[i % capacity];
        tail.store(i + 1, std::memory_order_release);
        return true;
    }
};
} // namespace wiki
