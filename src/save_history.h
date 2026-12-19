#pragma once
#include "mini_json.h"
#include <atomic>
#include <filesystem>
#include <future>
#include <mutex>

namespace history {
struct Options {
    bool enabled=false;
    void load(const JsonValue&);
    std::string json() const;
};
struct Entry {
    std::filesystem::path path;
    std::wstring name;
    std::string digest;
    uint64_t modified=0, size=0;
    bool screenshot=false;
};
std::vector<Entry> list(const std::string& folder,bool* skipped=nullptr,const std::wstring& profile={});
std::string recover(const Entry&);
std::vector<unsigned char> snapshot(const Entry&,std::vector<unsigned char>& dds);
class Monitor {
public:
    Options options;
    void start(const std::string& folder);
    void stop() { stopping_=true; }
    bool busy() const;
    std::string status() const;
    ~Monitor();
private:
    std::atomic<bool> stopping_{false};
    mutable std::mutex mutex_;
    std::string message_;
    std::future<void> worker_;
    void report(std::string text);
};
}
