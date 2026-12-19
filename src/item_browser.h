#pragma once
#include "stash.h"
#include "recipe_planner.h"
#include <set>

namespace stash::browser {
std::string weightText(double kg, bool difference=false);
struct Stat {
    std::string label, display, unit;
    double value = 0;
    bool numeric = false, lower = false;
};
struct Recipe {
    int chance=-1;
    std::string info, anomaly;
    std::vector<std::string> inputs;
};
struct Record {
    std::vector<Recipe> recipes;
    Item item{};
    std::string id, category, weight, cost;
    double kg = -1, price = -1;
    bool technical = false;
    int inventoryStart = -1;
    std::vector<Stat> stats;
    std::vector<std::string> details;
    std::vector<std::pair<std::string,std::string>> lists;
    std::vector<std::pair<std::string,std::string>> useTimes;
    std::string effectTime;
};
struct Catalog {
    std::vector<Record> rows;
    std::map<std::string,int> ids;
    std::set<std::string> categories, fields;
    std::map<int,int> defaults;
};
// A single actor-thread producer; renderers only see a complete catalog.
void request(bool active);
bool due();
void restart();
void fail();
void append(const char* bytes, size_t length);
int progress();
std::shared_ptr<const Catalog> catalog();

struct Location {
    static constexpr int selectedStat=5;
    const Stat* matchingStat(const Record&) const;
    char query[128]{};
    std::string category, field;
    bool favorites = false, descriptions = false, reverse = false;
    int technical = 0, mode = 0, sort = 0, sign = 0;
    int locked = -1;
    float scroll = 0;
};
struct Chain {
    struct Node { int index, depth, route; };
    std::vector<Node> nodes;
    struct Card {
        int depth=0, route=0;
        std::vector<int> inputs;
        double demand=0, attempts=0;
    };
    std::map<int,Card> cards;
    std::map<int,double> materials;
    double attempts=0, failures=0;
    bool known=true;
    int steps=0;
    bool resolve(const Catalog&,int root,const std::map<int,int>& routes,bool expected=false);
};
struct Supplies {
    std::shared_ptr<const Snapshot> snapshot;
    std::map<int,int> routes;
    int root=-1, radius=0, bags=0, capacity=0;
    std::map<int,int64_t> missing;
    void update(std::shared_ptr<const Snapshot>,int,const Catalog&,const Chain&);
};
struct ChartView {
    bool tree=false, expected=false, list=true, shortages=false;
    float zoom=0, x=0, y=0;
    int trace=-1, pressed=-1;
    Supplies supplies;
};
struct Browser {
    ChartView chart;
    RecipePlanner planner;
    int chainRoot=-1;
    std::map<int,int> routes;
    std::set<int> folded;
    bool accepted = false, remember = false, dirty = true, restore = true;
    Location view;
    std::vector<Location> back, forward;
    std::vector<int> matches;
    int hovered = -1, pinned = -1, lastDetail = -1;
    void filter(const Catalog&, const std::set<std::string>& favorites);
    void visit(const Location& next);
    void navigate(bool previous);
    void close() {
        planner.cancel();
        planner={};
        chainRoot=-1;
        chart={};
        routes.clear();
        folded.clear();
        accepted=remember=false;
        restore=true;
        request(false);
    }
};
}
