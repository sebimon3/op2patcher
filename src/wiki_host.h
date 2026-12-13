#pragma once

#include "wiki_channel.h"
#include <windows.h>
#include <string>

namespace wiki {
class Host {
public:
    Host() = default;
    Host(const Host&) = delete;
    Host& operator=(const Host&) = delete;
    ~Host() { reset(); }
    void reset();
    Offer tick(bool requested);
    static std::wstring directory();
    static bool installed();
private:
    bool start();
    void dispose();
    HANDLE job_ = nullptr, process_ = nullptr, section_ = nullptr;
    Page* page_ = nullptr;
    Offer offer_{};
    Bookmark bookmark_{};
    uint64_t closing_ = 0, started_ = 0;
    static constexpr uint64_t idleLimit = 30 * 60 * 1000;
    uint64_t idleSince_ = 0;
    bool preload_ = true;
    std::wstring profile_;
};
} // namespace wiki
