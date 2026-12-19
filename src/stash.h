#pragma once

#include <algorithm>
#include <array>
#include <map>
#include <memory>
#include <set>
#include <string>
#include <vector>
#include <cstdint>

namespace stash {
struct Point {
    int x, y, z; // centimetres
    double distance(const Point& other) const;
};
struct Item {
    std::string name;
    int category, unit;
    int x = 0, y = 0, width = 0, height = 0;
    int grams = -1; // Per item, or per full ammunition box.
    std::string description;
};
struct Row {
    int bag, condition, count;
    std::string section;
};
using Resistances = std::array<int,11>; // ten-thousandths of a percentage point
// Hundredths of the displayed unit. Large regeneration bonuses exceed
// 32 bits when stacked. Exposure is a maximum; other targets are minima.
using Modifiers = std::array<int64_t,9>;
constexpr int exposure = 7;
struct Artifact : Row {
    Resistances values{};
    bool usable = false;
    Modifiers mods{};
    int slots = 1;
};
struct Belt {
    int capacity = 0, occupied = 0, limit = 0;
    bool exception = false;
    Resistances totals{};
    std::vector<Artifact> items; // -1 belt, 0 pack, positive rucksack
    std::map<std::string,Artifact> catalog;
    std::map<std::string,std::vector<std::string>> recipes;
    Modifiers mods{};
    bool recipesKnown = false;
};
struct Snapshot {
    bool unlocksKnown = false;
    std::set<std::string> unlockedRoutes;
    std::string level;
    std::map<int,Point> positions; // zero = actor
    std::map<std::string,Item> items;
    std::vector<Row> rows;
    // Readback only. Slot contents must never enter the transferable rows.
    std::map<int,std::pair<std::string,int>> equipped;
    int weightTenths = -1;
    Belt belt;
    std::map<int,std::pair<std::string,int>> belted;
    std::string identity(int id) const;
    double distance(int id) const { return positions.at(0).distance(positions.at(id)); }
};
std::shared_ptr<const Snapshot> decode(const char* bytes, size_t length);
void request(uint64_t now, bool artifacts = false, bool recipes = false);
bool want_recipes();
bool want_artifacts();
bool due(uint64_t now);
bool item_matches(const char* query,const std::string& name,const std::string& section);
void publish(const char* bytes, size_t length, uint64_t now);
std::shared_ptr<const Snapshot> read(uint64_t now);

struct Filter {
    int category = 0, mode = 0, threshold = 10;
    bool carried = false, descending = false;
    char query[128]{};
    bool accepts(int condition) const {
        return mode==0 || (mode==1 && condition<threshold) ||
               (mode==2 && condition>=threshold) || (mode==3 && condition==threshold) ||
               (mode==4 && condition>threshold);
    }
};
struct Group {
    std::string section;
    int total = 0, low = 100, high = 0;
    struct Lot { int bag, condition, count; };
    std::vector<Lot> lots;
    std::vector<std::pair<int,int>> ranked;
};
struct View {
    std::vector<int> bags;
    std::vector<Group> carried, stored;
    std::map<std::string,int> carriedTotals, storedTotals, destinations;
};
View filter(const Snapshot& snapshot, int radius, int bag, const Filter& left, const Filter& right);
struct Route {
    int total = 0;
    std::vector<std::pair<int,int>> steps;
};
struct Move {
    std::string section;
    int bag, condition, count;
    bool take;
    int destination = 0; // For direct storage moves, bag is the source.
};
using Order = std::vector<Move>;
struct Entry {
    Order order;
    std::map<int,std::string> identities;
    std::map<std::string,std::string> names;
};
using History = std::vector<std::shared_ptr<const Entry>>;
History history();
void end_visit();
bool undo(const std::shared_ptr<const Snapshot>&, const std::shared_ptr<const Entry>&, int radius, uint64_t now);
Order moves(const Group&, const Route&, bool take, int condition);
bool submit(const std::shared_ptr<const Snapshot>&, const Order&, int radius, uint64_t now);
std::string claim(uint64_t now);
void completed(const std::string& result, uint64_t now);
std::string status();
std::string confirmation();
void confirm(bool accept, uint64_t now);
Route route(const Snapshot&, const View&, const std::string& section, bool take, int quantity,
            int bag, int source = -1, int condition = -1);
inline int shortcut(int unit, int available, bool shift, bool ctrl) {
    return shift && ctrl ? available : std::min(available,unit * (ctrl ? 10 : shift ? 3 : 1));
}
} // namespace stash
