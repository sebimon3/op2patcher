#pragma once

#include "notes_channel.h"
#include <filesystem>
#include <memory>

namespace notes {
class Store {
public:
    void start(const std::filesystem::path& directory, Status& status, bool stashes = false);
    // The launcher alone touches the mappings. Only a final tick may wait for I/O.
    bool tick(Status& status, const Changes& changes, uint64_t now, bool final = false,
              uint64_t deadline = 0);
    bool busy() const;
private:
    struct Writer;
    std::shared_ptr<Writer> writer_;
    uint32_t observed_ = 0;
    uint64_t changed_ = 0, retry_ = 0;
};
} // namespace notes
