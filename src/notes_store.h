#pragma once

#include "notes_channel.h"
#include <filesystem>

namespace notes {
class Store {
public:
    void start(const std::filesystem::path& directory, Status& status, bool stashes = false);
    bool tick(Status& status, const Changes& changes, uint64_t now, bool final = false);
private:
    Result save(const std::string& data);
    std::filesystem::path file_;
    std::string original_;
    bool stashes_ = false;
    uint32_t observed_ = 0;
    uint64_t changed_ = 0, retry_ = 0;
};
} // namespace notes
