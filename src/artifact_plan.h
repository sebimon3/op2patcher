#pragma once
#include "stash.h"
#include <tuple>
#include <set>

namespace stash {
enum class Pool { Owned, Unlocked, All };
enum class Acquisition { Standard, One, Fewest };
struct ModifierScale {
    const char* name;
    const char* unit;
    int step, normal, maximum; // hundredths
    // Reserve most of the track for ordinary items, then use decade steps.
    int value(int tick) const {
        const int base=normal/step;
        if (tick<=base) return tick*step;
        int64_t v=normal;
        for (int64_t delta=normal/10; tick>base && v<maximum; delta*=10) {
            const int n=std::min(tick-base,90);
            v+=n*delta;
            tick-=n;
        }
        return int(std::min<int64_t>(v,maximum));
    }
    int ticks() const {
        int n=0;
        while (value(n)<maximum) ++n;
        return n;
    }
};
inline constexpr ModifierScale scales[]={
    {"Health regen","%",2500,500000,1500000000},
    {"Psy regen","%",500,100000,500000},
    {"Stamina","",500,100000,30000000},
    {"Bleed recovery","%",500,200000,35000000},
    {"Satiety","%",2500,150000,1700000},
    {"Carry weight"," kg",50,10000,70000},
    {"Jump"," m",1,300,2200},
    {"Exposure"," Ci",100,10000,1300000},
    {"Rad removal","",100,20000,140000000}
};
// A plan refers only to the immutable sample that produced it. Never retain
// an engine object, and never run a full combinatorial search on a frame.
struct ArtifactPlan {
    struct Choice {
        Resistances effects{};
        Modifiers mods{};
        std::array<int,64> picks{};
        int used = 0, slots = 0, fetch = 0, carried = 0, hypothetical = 0;
        int64_t deficit = 0, penalty = 0, excess = 0;
        int additions = 0;
        auto rank() const {
            return std::make_tuple(deficit+excess,additions,penalty,hypothetical,fetch,slots,used,carried);
        }
        bool operator<(const Choice& other) const {
            if (rank()!=other.rank()) return rank()<other.rank();
            return picks<other.picks;
        }
    };
    std::vector<Artifact> available;
    std::vector<Choice> frontier, next;
    Choice best{};
    Acquisition acquisition=Acquisition::Standard;
    std::set<int> locked; // exact equipped rows in this snapshot only
    int multiplier() const { return acquisition==Acquisition::Standard ? 1 : capacity+1; }
    int64_t objective(const Choice& c) const { return c.deficit*multiplier()+c.additions; }
    bool allows(const Choice& c,const Artifact& a) const {
        return a.usable && c.slots+a.slots<=capacity &&
            !(acquisition==Acquisition::One && c.hypothetical && a.bag==-2);
    }
    int capacity = 0, limit = 0;
    size_t parent = 0, cursor = 0;
    bool started = false, truncated = false, preview = false;
    std::string problem;
    Resistances goals{};
    Modifiers wanted{};
    using Active = std::array<bool,20>;
    Active active{};
    // Local search keeps a fixed anchor for each pass so that a better
    // result cannot invalidate the indices currently being enumerated.
    Choice anchor{}, base{};
    std::vector<Choice> singles;
    int pass=0, drop=0, second=0, first=-1;
    bool refining=false;
    bool running() const { return !frontier.empty() || refining; }
    float progress() const {
        if (!running()) return started ? 1.f : 0.f;
        const float row=float(cursor)/std::max<size_t>(1,available.size());
        if (!refining)
            return .8f*(frontier[parent].used+(parent+row)/frontier.size())/capacity;
        const int n=anchor.used;
        const float pairs=1+n*(n+1)/2;
        const int done=drop*n-drop*(drop-1)/2+second-drop;
        return .8f+.1f*(pass+(done+(first+1+row)/13.f)/pairs);
    }

    void reset(const Snapshot& data, int radius, Pool pool, const std::set<std::string>& excluded) {
        *this = {};
        const auto& b = data.belt;
        capacity = b.capacity-b.occupied;
        limit = b.limit;
        std::array<int64_t,11> sum{};
        for (auto& a : b.items) {
            if (a.bag>0 && data.distance(a.bag)>radius) continue;
            if (a.bag<0) {
                capacity+=a.slots;
                for (int k=0;k<11;++k) sum[k]+=a.values[k];
                if (!a.usable) problem = "Special belt item: inspection only";
            }
            available.push_back(a);
            if (excluded.count(a.section)) available.back().usable=false;
        }
        if (capacity>b.capacity || b.exception) problem = "Special belt rules: inspection only";
        for (int k=0;k<11;++k)
            if (std::abs(sum[k]-b.totals[k])>64) problem = "Belt totals differ from item values";
        std::stable_sort(available.begin(),available.end(),[&](const Artifact& a,const Artifact& b) {
            if (a.bag>0 && b.bag>0 && a.count!=b.count) return a.count>b.count;
            if (a.bag!=b.bag) {
                if (a.bag<=0 || b.bag<=0) return a.bag<b.bag;
                auto da=data.distance(a.bag), db=data.distance(b.bag);
                if (da!=db) return da<db;
                return a.bag<b.bag;
            }
            if (a.section!=b.section) return a.section<b.section;
            return a.condition>b.condition;
        });
        if (pool!=Pool::Owned) {
            if (b.catalog.empty()) problem="Artifact catalog unavailable";
            else if (pool==Pool::Unlocked && !b.recipesKnown) problem="Recipe list unavailable";
            for (const auto& [key,a]:b.catalog) {
                if (pool==Pool::Unlocked && !b.recipes.count(key)) continue;
                available.push_back(a);
                if (excluded.count(key)) available.back().usable=false;
            }
        }
    }

    void score(Choice& c) const {
        c.deficit=c.penalty=c.excess=0;
        for (int k=0;k<11;++k) {
            const int v=c.effects[k];
            if (active[k]) c.deficit+=std::max(0,goals[k]-v);
            c.penalty+=std::max(0,-v);
            c.excess+=std::max(0,v-(limit*10000+4999));
        }
        for (int k=0;k<int(wanted.size());++k) {
            // Normalize different units so regeneration cannot drown out
            // every other target. A full normal range weighs 100 points.
            const auto v=c.mods[k];
            const auto gap=k==exposure ? v-wanted[k] : wanted[k]-v;
            if (active[11+k] && gap>0)
                c.deficit+=1+gap*1000000/std::max<int64_t>(scales[k].normal,wanted[k]);
            c.penalty+=std::max<int64_t>(0,k==exposure?v:-v)*1000000/scales[k].normal;
        }
    }
    void add(Choice& c,int i) const {
        const auto& a=available[i];
        c.picks[c.used++]=i;
        c.slots+=a.slots;
        if (a.bag>0) ++c.fetch;
        if (a.bag==0) ++c.carried;
        if (a.bag==-2) {
            ++c.hypothetical;
            if (acquisition!=Acquisition::Standard) ++c.additions;
        }
        for (int k=0;k<11;++k) c.effects[k]+=a.values[k];
        for (int k=0;k<int(a.mods.size());++k) c.mods[k]+=a.mods[k];
    }
    void consider(Choice& c) {
        score(c);
        if (!c.excess && c<best) best=c;
    }
    void begin(const Resistances& targets,const Modifiers& mods,const Active& enabled,bool live=false) {
        if (!problem.empty() || !capacity) return;
        preview=live;
        goals=targets;
        wanted=mods;
        active=enabled;
        refining=false;
        pass=0;
        started=true;
        truncated=false;
        parent=cursor=0;
        best={};
        for (int i:locked) {
            if (i<0 || i>=int(available.size()) || available[i].bag!=-1 || !allows(best,available[i])) {
                problem="A locked piece is unavailable. Check your locks and exclusions.";
                started=false;
                return;
            }
            add(best,i);
        }
        score(best);
        frontier.assign(1,best);
        // Never lose an eligible current belt to beam pruning. Exclusions
        // apply here too; the remaining pieces are still a useful seed.
        Choice equipped;
        for (int i=0;i<int(available.size());++i)
            if (available[i].bag==-1 && available[i].usable) add(equipped,i);
        if (best.excess) {
            // A negative effect on another equipped piece can balance a lock.
            score(equipped);
            if (equipped.excess) {
                problem="No valid equipped starting belt. Check locks and exclusions.";
                frontier.clear();
                started=false;
                return;
            }
            best=equipped;
        } else consider(equipped);
        next.clear();
        next.reserve(192);
        if (live) seed_preview();
    }
    // Give each slider tick a usable belt before the incremental search
    // reaches deeper combinations. Bound work even for a large inventory.
    void seed_preview() {
        Choice current=frontier.front();
        int budget=6144;
        while (budget>0 && current.slots<capacity && current.deficit) {
            Choice step=current;
            for (int i=0;i<int(available.size()) && budget>0;++i,--budget) {
                const auto& a=available[i];
                if (!allows(current,a) ||
                    std::count(current.picks.begin(),current.picks.begin()+current.used,i)>=a.count) continue;
                Choice candidate=current;
                add(candidate,i);
                consider(candidate);
                if (candidate<step) step=candidate;
            }
            if (step.used==current.used) break;
            current=step;
        }
    }
    void prepare_swaps() {
        base={};
        for (int i=0;i<anchor.used;++i)
            if ((i!=drop && i!=second) || locked.count(anchor.picks[i])) add(base,anchor.picks[i]);
        consider(base);
        singles.clear();
        first=-1;
        cursor=0;
    }
    void start_pass() {
        refining=true;
        anchor=best;
        drop=second=0;
        prepare_swaps();
    }
    void swap_step() {
        // Drop one or two (or neither), try every single replacement,
        // then extend the twelve strongest partial repairs by one more.
        if (cursor==available.size()) {
            cursor=0;
            if (++first<int(singles.size())) return;
            if (++second>=anchor.used) second=++drop;
            if (drop<=anchor.used) { prepare_swaps(); return; }
            if (pass==0 && best<anchor) { ++pass; start_pass(); }
            else refining=false;
            return;
        }
        const int i=int(cursor++);
        const auto& a=available[i];
        const auto& from=first<0 ? base : singles[first];
        if (!allows(from,a) ||
            std::count(from.picks.begin(),from.picks.begin()+from.used,i)>=a.count) return;
        auto c=from;
        add(c,i);
        consider(c);
        if (first>=0 || c.slots==capacity) return;
        if (singles.size()==12) {
            if (!(c<singles.front())) return;
            std::pop_heap(singles.begin(),singles.end());
            singles.pop_back();
        }
        singles.push_back(c);
        std::push_heap(singles.begin(),singles.end());
    }
    void advance(int budget=1500) {
        while (budget-- > 0 && running()) {
            if (refining) { swap_step(); continue; }
            if (cursor>=available.size()) {
                if (++parent==frontier.size()) {
                    frontier.swap(next);
                    next.clear();
                    parent=0;
                    if (frontier.empty()) {
                        if (truncated) start_pass();
                        continue;
                    }
                }
                auto& p=frontier[parent];
                cursor=p.used>int(locked.size()) ? p.picks[p.used-1] : 0;
                continue;
            }
            const int index=int(cursor++);
            const auto& a=available[index];
            if (!a.usable || (a.values==Resistances{} && a.mods==Modifiers{})) continue;
            auto c=frontier[parent];
            if (!allows(c,a) || locked.count(index)) continue;
            if (c.used>=int(locked.size())+a.count && c.picks[c.used-a.count]==index) continue;
            // Identical individual copies otherwise crowd distinct plans
            // out of the beam. Consume interchangeable rows in order.
            if (index>0) {
                const auto& prev=available[index-1];
                if (prev.usable && a.bag==prev.bag && a.section==prev.section &&
                    a.condition==prev.condition && a.slots==prev.slots &&
                    a.values==prev.values && a.mods==prev.mods &&
                    std::count(c.picks.begin(),c.picks.begin()+c.used,index-1)<prev.count) continue;
            }
            add(c,index);
            consider(c);
            if (c.slots>=capacity) continue;
            if (next.size()==192) {
                truncated=true;
                if (!(c<next.front())) continue;
                std::pop_heap(next.begin(),next.end());
                next.pop_back();
            }
            next.push_back(c);
            std::push_heap(next.begin(),next.end());
        }
    }
    Order missing() const {
        Order out;
        if (!started || running()) return out;
        for (int i=0;i<best.used;++i) {
            const auto& a=available[best.picks[i]];
            if (a.bag<=0) continue;
            auto it=std::find_if(out.begin(),out.end(),[&](const Move& m) {
                return m.section==a.section && m.bag==a.bag && m.condition==a.condition;
            });
            if (it==out.end()) out.push_back({a.section,a.bag,a.condition,1,true});
            else ++it->count;
        }
        return out;
    }
};
} // namespace stash
