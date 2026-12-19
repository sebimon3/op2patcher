#pragma once
#include "stash.h"

namespace stash::browser {
struct Catalog;

struct PlanOptions {
    bool stashes=true, pack=false, intermediates=true, unlocked=false;
    int quantity=0; // zero maximizes additional copies
    std::map<int,int> targets, reserve;
};
struct CraftPlan {
    struct Step {
        int id, route, count;
        std::vector<int> inputs;
        double attempts=0;
    };
    std::vector<Step> order;
    std::map<int,int> available, used, missing;
    std::map<int,double> expectedInputs;
    int copies=0;
    int64_t attempts=0;
    double average=0;
    bool chances=true;
    std::string error;
};

class RecipePlanner {
    struct Job;
    std::shared_ptr<Job> job;
public:
    PlanOptions options;
    bool active=false, reserves=false;
    std::shared_ptr<const CraftPlan> result;
    void cancel();
    bool sameSupplies(const std::shared_ptr<const Catalog>&,const std::shared_ptr<const Snapshot>&,
                      int root,int radius) const;
    void update(std::shared_ptr<const Catalog>,std::shared_ptr<const Snapshot>,int root,int radius);
};
}
