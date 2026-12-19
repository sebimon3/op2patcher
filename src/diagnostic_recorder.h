#pragma once

#include "diagnostics.h"
#include "hotkeys.h"
#include <windows.h>
#include <future>
#include <string>
#include <vector>

namespace diagnostics {

struct Snapshot {
    std::vector<Row> rows;
    uint64_t end = 0;
    unsigned gaps = 0;
    bool capped = false;
    Snapshot(const Ring& ring, uint64_t until);
    std::string csv() const;
};

class Recorder {
public:
    ~Recorder() { clear(); }
    void start(Ring* mapping, HANDLE child);
    void tick(bool running, bool foreground, uint32_t features, uint32_t flags, float fov);
    void save();
    void clear();
    bool available() const { return ring_ != nullptr; }
    bool writing() const { return writer_.valid(); }
    bool saved() const { return saved_; }
    const std::string& message() const { return message_; }
    hotkeys::Binding& shortcut() { return bindings_[0]; }
    bool enabled = false;
private:
    hotkeys::Bindings bindings_;
    hotkeys::Matcher matcher_;
    Ring* ring_ = nullptr;
    HANDLE process_ = nullptr;
    uint64_t lastTick_ = 0, sampled_ = 0, stopped_ = 0;
    bool foreground_ = false, saved_ = false;
    std::future<std::string> writer_;
    std::string message_;
};

} // namespace diagnostics
