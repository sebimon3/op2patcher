#pragma once
#include <filesystem>
#include <map>
#include <set>
#include <string>
#include <vector>

namespace saves {
using Bytes = std::vector<unsigned char>;
struct Quest { std::string id,title; unsigned status; };
struct State {
    std::vector<Quest> quests;
    std::string digest, time;
    unsigned graph = 0, objects = 0;
    std::map<std::string,int> inventory;
    std::set<std::string> flags;
};
constexpr unsigned limit = 128u << 20;
Bytes read(const std::filesystem::path&, unsigned maximum, uint64_t modified = 0);
// A history scan must never deny the game write/delete access.
Bytes observe(const std::filesystem::path&, unsigned maximum, uint64_t& modified);
std::string hash(const Bytes&);
State decode(const Bytes&, bool includeQuests=false);
std::map<std::string,std::string> localized_items(const std::filesystem::path& gameRoot,
                                                  const std::set<std::string>& sections);
std::map<std::string,std::string> localized_titles(const std::filesystem::path& gameRoot,
                                                   const std::set<std::string>& keys);
}
