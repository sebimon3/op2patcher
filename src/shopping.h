#pragma once
#include "item_browser.h"

namespace stash {
struct Holdings {
    int64_t pack=0, stored=0, belt=0;
    int64_t owned=-1; // Scoped shopping count; remote items are never crafting inputs.
    int64_t total() const { return owned>=0?owned:pack+stored+belt; }
};

inline std::map<std::string,Holdings> holdings(const Snapshot& snapshot,int radius) {
    std::map<std::string,Holdings> result;
    std::set<int> nearby;
    for (const auto& [id,pos]:snapshot.positions)
        if (id && snapshot.distance(id)<=radius) nearby.insert(id);
    for (const auto& row:snapshot.rows) {
        if (!row.bag) result[row.section].pack+=row.count;
        else if (nearby.count(row.bag)) result[row.section].stored+=row.count;
    }
    for (const auto& [id,item]:snapshot.belted) ++result[item.first].belt;
    return result;
}

// Use absolute goals only once. The planner already excludes belt items
// and existing copies of the requested outputs from consumable stock.
inline browser::PlanOptions trackedCrafts(const browser::Catalog& data,
        const std::map<std::string,int>& tracked,const std::map<std::string,Holdings>& counts) {
    browser::PlanOptions plan;
    plan.pack=plan.unlocked=true;
    for (auto& [key,goal]:tracked) {
        auto it=data.ids.find(key);
        if (it==data.ids.end()) continue;
        const auto id=it->second;
        const auto have=counts.count(key)?counts.at(key):Holdings{};
        const auto need=goal-have.total();
        if (need>0 && !data.rows.at(id).recipes.empty()) {
            if (need>9999) return {};
            plan.targets[id]=int(need);
        } else if (have.belt<goal && have.pack+have.stored)
            plan.reserve[id]=int(std::min<int64_t>(goal-have.belt,have.pack+have.stored));
    }
    return plan;
}

// Shortages already subtract eligible stock. Preserve reserves, excluded
// sources and items worn on the belt when turning them into absolute goals.
template<class T>
std::map<std::string,int> shortageGoals(const Snapshot& snapshot,int radius,
                                      const std::map<int,T>& missing,const browser::Catalog& data) {
    auto counts=holdings(snapshot,radius);
    std::map<std::string,int> result;
    for (auto [id,n]:missing) {
        const auto& key=data.rows.at(id).id;
        const auto have=counts[key].total();
        if (n<=0 || n>1000000-have) return {};
        result[key]=int(have+n);
    }
    return result;
}
}
