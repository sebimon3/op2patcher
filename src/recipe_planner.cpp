#include "item_browser.h"
#include <Highs.h>
#include <atomic>
#include <cmath>
#include <stdexcept>
#include <thread>
#include "diagnostics.h"

namespace stash {
extern std::atomic<bool> solverOccupied;
namespace browser {
namespace {
void require(bool ok) {
    if (!ok) throw std::runtime_error("Invalid recipe plan");
}
void check(HighsStatus s) { require(s!=HighsStatus::kError); }
int units(double n) {
    require(std::isfinite(n) && n>=-.0001 && n<=1000000000.0001 && std::abs(n-std::round(n))<.0001);
    return int(std::round(n));
}
std::string signature(const Record& item,const Recipe& r) {
    std::string key=item.id+"|";
    for (size_t i=0;i<r.inputs.size();++i) {
        if (i) key+=",";
        key+=r.inputs[i];
    }
    return key+"|"+r.info.substr(0,r.info.find(" / "));
}
}

struct RecipePlanner::Job {
    std::shared_ptr<const Catalog> data;
    std::shared_ptr<const Snapshot> stock;
    int root, radius;
    PlanOptions opt;
    std::atomic<bool> stopped{false}, done{false};
    bool started=false;
    CraftPlan plan;
    std::vector<CraftPlan::Step> routes;
    std::set<int> path, producers, visited;

    // Visit every eligible alternative, including routes hidden by the manual chart.
    // Postorder also gives a safe ordering for replaying the solution.
    void visit(int id) {
        if (visited.count(id)) return;
        require(path.size()<32 && path.insert(id).second);
        const auto& item=data->rows.at(id);
        for (int i=0;i<int(item.recipes.size());++i) {
            const auto& r=item.recipes[i];
            if (opt.unlocked && !stock->unlockedRoutes.count(signature(item,r))) continue;
            require(!r.inputs.empty() && r.inputs.size()<=64);
            CraftPlan::Step step{id,i,0,{}};
            for (auto& key:r.inputs) {
                int child=data->ids.at(key);
                visit(child);
                step.inputs.push_back(child);
            }
            require(routes.size()<1024);
            producers.insert(id);
            routes.push_back(std::move(step));
        }
        path.erase(id);
        visited.insert(id);
    }

    // Each column consumes one of each listed input and produces one result.
    // First optimize the requested priority, then freeze it and minimize attempts.
    void solve() {
        if (opt.unlocked && !stock->unlocksKnown) {
            plan.error="Waiting for current recipe unlocks. Turn off Unlocked only to plan with all routes.";
            return;
        }
        auto targets=opt.targets;
        targets[root]=opt.quantity;
        for (auto [id,n]:targets) {
            visit(id);
            if (!producers.count(id)) {
                plan.error="No available recipe for "+data->rows.at(id).item.name+".";
                return;
            }
        }
        std::set<int> bags;
        for (auto& [id,p]:stock->positions)
            if (opt.stashes && id>0 && stock->distance(id)<=radius) bags.insert(id);
        if (opt.pack) bags.insert(0);
        for (const auto& row:stock->rows) {
            if (!bags.count(row.bag)) continue;
            auto it=data->ids.find(row.section);
            if (it==data->ids.end() || !visited.count(it->second) || targets.count(it->second)) continue;
            if (!opt.intermediates && !data->rows[it->second].recipes.empty()) continue;
            plan.available[it->second]+=row.count;
        }
        auto supply=plan.available;
        for (auto [id,n]:opt.reserve)
            if (supply.count(id)) supply[id]=std::max(0,supply[id]-n);

        Highs h;
        check(h.setOptionValue("output_flag",false));
        check(h.setOptionValue("threads",1));
        check(h.setOptionValue("time_limit",3.0));
        check(h.setOptionValue("mip_abs_gap",0.0));
        check(h.setOptionValue("mip_rel_gap",0.0));
        check(h.setCallback([this](int,const std::string&,const HighsCallbackOutput*,HighsCallbackInput* in,void*) {
            if (in && stopped) in->user_interrupt=true;
        },nullptr));
        for (int k:{kCallbackMipInterrupt,kCallbackSimplexInterrupt,kCallbackIpmInterrupt})
            check(h.startCallback(k));
        auto column=[&](double cost,double upper) {
            int i=h.getNumCol();
            check(h.addCol(cost,0,upper,0,nullptr,nullptr));
            check(h.changeColIntegrality(i,HighsVarType::kInteger));
            return i;
        };
        std::map<int,std::map<int,int>> balance;
        for (auto& step:routes) {
            int i=column(0,kHighsInf);
            --balance[step.id][i];
            for (int input:step.inputs) ++balance[input][i];
        }
        const int copies=column(-1,kHighsInf);
        ++balance[root][copies];
        std::map<int,int> extras;
        for (int id:visited) {
            if (!producers.count(id)) {
                extras[id]=column(0,0);
                --balance[id][extras[id]];
            }
            std::vector<int> columns;
            std::vector<double> values;
            for (auto [col,v]:balance[id]) {
                columns.push_back(col);
                values.push_back(v);
            }
            const int goal=id!=root && targets.count(id)?targets.at(id):0;
            check(h.addRow(-kHighsInf,supply[id]-goal,int(columns.size()),columns.data(),values.data()));
        }
        auto optimize=[&] {
            require(!stopped);
            check(h.run());
            require(!stopped);
            return h.getModelStatus();
        };
        int goal=opt.quantity;
        if (!goal) {
            auto status=optimize();
            if (status==HighsModelStatus::kOptimal) goal=units(-h.getObjectiveValue());
            else require(status==HighsModelStatus::kInfeasible);
        }
        // Even when nothing can be made, show the smallest shopping list for one.
        const bool shopping=opt.quantity || goal==0;
        goal=std::max(1,goal);
        targets[root]=goal;
        check(h.changeColBounds(copies,goal,goal));
        check(h.changeColCost(copies,0));
        int shortfall=0;
        if (shopping) {
            std::vector<int> cols;
            for (auto [id,col]:extras) {
                check(h.changeColBounds(col,0,kHighsInf));
                check(h.changeColCost(col,1));
                cols.push_back(col);
            }
            require(optimize()==HighsModelStatus::kOptimal);
            shortfall=units(h.getObjectiveValue());
            std::vector<double> ones(cols.size(),1);
            check(h.addRow(shortfall,shortfall,int(cols.size()),cols.data(),ones.data()));
            for (int col:cols) check(h.changeColCost(col,0));
        }
        for (int i=0;i<int(routes.size());++i) check(h.changeColCost(i,1));
        require(optimize()==HighsModelStatus::kOptimal && h.getSolution().value_valid);
        const auto& x=h.getSolution().col_value;
        std::map<int,int64_t> left;
        for (auto [id,n]:supply) left[id]=n;
        for (auto [id,col]:extras) if (int n=units(x.at(col))) {
            plan.missing[id]=n;
            left[id]+=n;
            shortfall-=n;
        }
        require(!shortfall && units(x.at(copies))==goal);
        std::map<int,int64_t> made;
        for (int i=0;i<int(routes.size());++i) {
            auto step=routes[i];
            if (!(step.count=units(x.at(i)))) continue;
            for (int input:step.inputs) {
                left[input]-=step.count;
                require(left[input]>=0);
            }
            made[step.id]+=step.count;
            left[step.id]+=step.count;
            plan.attempts+=step.count;
            plan.order.push_back(std::move(step));
        }
        require(std::abs(h.getObjectiveValue()-double(plan.attempts))<.001);
        for (auto [id,n]:targets) require(left[id]==n);
        for (auto [id,n]:supply)
            if (left[id]<n) plan.used[id]=n-int(left[id]);
        plan.copies=goal;

        // Estimate the cost of repeating this mix, not a guarantee of success.
        // Spend stored intermediates only once. Never credit failure drops.
        std::map<int,double> need(targets.begin(),targets.end());
        for (auto i=plan.order.rbegin();i!=plan.order.rend();++i) {
            const int chance=data->rows[i->id].recipes[i->route].chance;
            if (chance<0) { plan.chances=false; return; }
            const double extra=std::max(0.,need[i->id]-supply[i->id]);
            i->attempts=extra*i->count/made[i->id]*101./(chance+1);
            plan.average+=i->attempts;
            for (int input:i->inputs) need[input]+=i->attempts;
        }
        for (auto [id,n]:need) if (!targets.count(id)) {
            double used=made.count(id)?std::min(n,double(supply[id])):n;
            if (used>0) plan.expectedInputs[id]=used;
        }
    }
    void run() noexcept {
        diagnostics::Timer timer(diagnostics::RecipeSolver);
        try { solve(); }
        catch (...) {
            plan={};
            plan.error="Could not verify an optimal plan. Check the recipes or reduce the targets.";
        }
        done=true;
        solverOccupied=false;
    }
};

void RecipePlanner::cancel() {
    if (job) job->stopped=true;
    job.reset();
    result.reset();
}
bool RecipePlanner::sameSupplies(const std::shared_ptr<const Catalog>& data,
                                 const std::shared_ptr<const Snapshot>& stock,int root,int radius) const {
    if (!job || job->stock!=stock || job->data!=data || job->root!=root || job->radius!=radius) return false;
    const auto& opt=job->opt;
    return options.stashes==opt.stashes && options.pack==opt.pack && options.intermediates==opt.intermediates &&
           options.unlocked==opt.unlocked && options.quantity==opt.quantity && options.targets==opt.targets;
}
void RecipePlanner::update(std::shared_ptr<const Catalog> data,std::shared_ptr<const Snapshot> stock,
                           int root,int radius) {
    if (job && (!sameSupplies(data,stock,root,radius) || job->opt.reserve!=options.reserve)) cancel();
    if (!stock || !data || result) return;
    if (!job) {
        job=std::make_shared<Job>();
        job->root=root;
        job->radius=radius;
        job->opt=options;
        job->stock=std::move(stock);
        job->data=std::move(data);
    }
    if (!job->started && !solverOccupied.exchange(true)) {
        job->started=true;
        try { std::thread([j=job]{ j->run(); }).detach(); }
        catch (...) {
            solverOccupied=false;
            job->plan.error="Could not start the planner.";
            job->done=true;
        }
    }
    if (job->done) result=std::shared_ptr<const CraftPlan>(job,&job->plan);
}
}
}
