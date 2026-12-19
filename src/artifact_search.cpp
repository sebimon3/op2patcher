#include "artifact_search.h"
#include <Highs.h>
#include <atomic>
#include <cmath>
#include <mutex>
#include <numeric>
#include <thread>
#include "diagnostics.h"

namespace stash {
// The payload is pinned for the process. A cancelled solve may still be
// unwinding in HiGHS; never wait for it in the renderer or start a second one.
std::atomic<bool> solverOccupied{false};
namespace {
using Choice = ArtifactPlan::Choice;
using I = int64_t;
void checked(HighsStatus status) {
    if (status==HighsStatus::kError) throw std::runtime_error("HiGHS");
}
}

struct ArtifactSearch::Job {
    ArtifactPlan plan;
    std::atomic<bool> stop{false};
    std::mutex lock;
    State phase = State::Solving;
    Choice published;
    float fraction = 0;
    double bound = 0;
    const double initial;
    const int seconds;

    Job(const ArtifactPlan& p,int limit) : published(p.best), initial(double(p.objective(p.best))), seconds(limit) {
        plan.available=p.available;
        plan.locked=p.locked;
        plan.acquisition=p.acquisition;
        plan.capacity=p.capacity;
        plan.limit=p.limit;
        plan.goals=p.goals;
        plan.wanted=p.wanted;
        plan.active=p.active;
        plan.best=p.best;
    }

    void publish(State s) {
        std::lock_guard<std::mutex> guard(lock);
        published=plan.best;
        phase=s;
        // Gap closed from the warm start, not time remaining. Reserve the
        // final increment until the solver confirms its terminal status.
        const double gap=double(plan.objective(plan.best))-bound;
        if (s==State::Optimal) fraction=1;
        else if (gap>=0 && initial>0)
            fraction=std::max(fraction,float(std::min(.99,1-gap/initial)));
    }

    void accept(const std::vector<double>& x) {
        if (x.size()<plan.available.size()) return;
        Choice c;
        for (int i=0;i<int(plan.available.size());++i) {
            const auto& a=plan.available[i];
            if (!std::isfinite(x[i]) || x[i]<-.001 || x[i]>64.001) return;
            int n=int(std::round(x[i]));
            if (std::abs(n-x[i])>.0001 || n>a.count || (n && !a.usable) ||
                (plan.locked.count(i) && n!=1) || c.slots+n*a.slots>plan.capacity) return;
            while (n--) plan.add(c,i);
        }
        if (plan.acquisition==Acquisition::One && c.hypothetical>1) return;
        plan.consider(c); // Recheck caps and score in the original integer units.
    }

    State solve() {
        Highs h;
        checked(h.setOptionValue("output_flag",false));
        checked(h.setOptionValue("threads",1));
        checked(h.setOptionValue("random_seed",16));
        if (seconds) checked(h.setOptionValue("time_limit",double(seconds)));
        checked(h.setOptionValue("mip_abs_gap",0.0));
        checked(h.setOptionValue("mip_rel_gap",0.0));
        checked(h.setCallback([this](int kind,const std::string&,const HighsCallbackOutput* out,
                                     HighsCallbackInput* in,void*) {
            if (kind!=kCallbackMipImprovingSolution && in && stop.load()) in->user_interrupt=true;
            if (!out || stop || (kind!=kCallbackMipInterrupt && kind!=kCallbackMipImprovingSolution)) return;
            if (kind==kCallbackMipImprovingSolution) accept(out->mip_solution);
            if (std::isfinite(out->mip_dual_bound) && out->mip_dual_bound<=double(plan.objective(plan.best)))
                bound=std::max(bound,out->mip_dual_bound);
            publish(State::Solving);
        },nullptr));
        for (auto k:{kCallbackMipInterrupt,kCallbackSimplexInterrupt,kCallbackIpmInterrupt,kCallbackMipImprovingSolution})
            checked(h.startCallback(k));

        auto column=[&](double cost,double upper) {
            int i=h.getNumCol();
            checked(h.addCol(cost,0,upper,0,nullptr,nullptr));
            checked(h.changeColIntegrality(i,HighsVarType::kInteger));
            return i;
        };
        std::vector<int> indices;
        std::vector<double> values;
        auto term=[&](int i,I coefficient) {
            if (coefficient) { indices.push_back(i); values.push_back(double(coefficient)); }
        };
        auto atMost=[&](I rhs) {
            checked(h.addRow(-kHighsInf,double(rhs),int(indices.size()),indices.data(),values.data()));
            indices.clear();
            values.clear();
        };
        const auto& items=plan.available;
        const int n=int(items.size());
        // All shortfalls are integer units. One unit outweighs every possible
        // addition, including on belts with multi-slot artifacts.
        const int weight=plan.multiplier();
        const double maxGap=double(plan.best.deficit);
        // A partial start makes HiGHS solve a restricted completion model.
        // Its callbacks can report a zero gap for the fixed belt, not for
        // the actual search. Supply every auxiliary column explicitly.
        HighsSolution seed;
        auto& start=seed.col_value;
        start.resize(n);
        for (int i=0;i<plan.best.used;++i) ++start[plan.best.picks[i]];
        for (int i=0;i<n;++i) {
            const auto& a=items[i];
            column(weight>1 && a.bag==-2 ? 1 : 0,a.usable ? std::min(a.count,plan.capacity/a.slots) : 0);
            if (plan.locked.count(i)) checked(h.changeColBounds(i,1,1));
            term(i,a.slots);
        }
        atMost(plan.capacity);
        if (plan.acquisition==Acquisition::One) {
            for (int i=0;i<n;++i) if (items[i].bag==-2) term(i,1);
            atMost(1);
        }
        for (int k=0;k<11;++k) {
            for (int i=0;i<n;++i) term(i,items[i].values[k]);
            atMost(plan.limit*10000+4999);
            if (!plan.active[k]) continue;
            for (int i=0;i<n;++i) term(i,-items[i].values[k]);
            term(column(weight,maxGap),-1);
            start.push_back(std::max(0,plan.goals[k]-plan.best.effects[k]));
            atMost(-I(plan.goals[k]));
        }
        for (int k=0;k<9;++k) {
            if (!plan.active[11+k]) continue;
            const I sign=k==exposure ? 1 : -1;
            const I rhs=sign*plan.wanted[k];
            const I divisor=std::max<I>(plan.wanted[k],scales[k].normal);
            const I gcd=std::gcd(divisor,I(1000000));
            const I scale=1000000/gcd, denominator=divisor/gcd;
            // For a positive shortfall d, score() charges 1+floor(d*scale/denominator).
            // The binary flag enforces the strict inequality only when d>0.
            I maxEffect=0;
            for (int i=0;i<n;++i) {
                term(i,sign*items[i].mods[k]);
                if (items[i].usable) maxEffect=std::max(maxEffect,sign*items[i].mods[k]);
            }
            int flag=column(0,1);
            const I shortfall=sign*plan.best.mods[k]-rhs;
            start.push_back(shortfall>0 ? 1 : 0);
            start.push_back(shortfall>0 ? double(1+shortfall*scale/denominator) : 0);
            term(flag,-std::max<I>(0,plan.capacity*maxEffect-rhs));
            atMost(rhs);
            term(flag,1);
            for (int i=0;i<n;++i) term(i,sign*scale*items[i].mods[k]);
            term(column(weight,maxGap),-denominator);
            atMost(rhs*scale);
        }
        seed.value_valid=true;
        checked(h.setSolution(seed));
        if (stop) return State::Stopped;
        checked(h.run());
        if (stop) return State::Stopped;
        if (h.getSolution().value_valid) accept(h.getSolution().col_value);
        if (!plan.objective(plan.best)) return State::Optimal;
        if (h.getModelStatus()==HighsModelStatus::kTimeLimit) return State::Limited;
        if (h.getModelStatus()!=HighsModelStatus::kOptimal ||
            std::abs(h.getObjectiveValue()-double(plan.objective(plan.best)))>.01) return State::Failed;
        return State::Optimal;
    }

    void run() noexcept {
        diagnostics::Timer timer(diagnostics::ArtifactSolver);
        try {
            State result=solve();
            // Preserve the planner's tie-breaks (penalties, hypothetical
            // items, withdrawals and slots) without weakening the objective.
            if (!stop && result==State::Optimal) {
                publish(State::Polishing);
                const auto objective=plan.objective(plan.best);
                plan.start_pass();
                while (!stop && plan.running()) plan.advance(256);
                if (plan.objective(plan.best)<objective && plan.objective(plan.best)) result=State::Failed;
            }
            publish(result);
        } catch (...) { publish(State::Failed); }
        solverOccupied=false;
    }
};

void ArtifactSearch::cancel() {
    if (job_) job_->stop=true;
    job_.reset();
    state=State::Idle;
    progress=0;
}

void ArtifactSearch::update(ArtifactPlan& plan,uint64_t now) {
    if (!plan.started || plan.running()) return;
    if (state==State::Idle) {
        if (!plan.objective(plan.best)) { state=State::Optimal; return; }
        if (plan.available.empty()) { state=State::Optimal; return; }
        state=State::Queued;
    }
    if (state==State::Queued && !solverOccupied.exchange(true)) {
        try {
            job_=std::make_shared<Job>(plan,seconds);
            std::thread([job=job_]{ job->run(); }).detach();
            since=now;
            state=State::Solving;
        } catch (...) {
            job_.reset();
            solverOccupied=false;
            state=State::Failed;
        }
    }
    if (!job_) return;
    auto job=job_;
    std::unique_lock<std::mutex> guard(job->lock,std::try_to_lock);
    if (!guard) return;
    state=job->phase;
    progress=job->fraction;
    if (job->published<plan.best) plan.best=job->published;
    if (!busy()) job_.reset();
}
} // namespace stash
