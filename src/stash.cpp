#include "stash.h"
#include "stash_index.h"
#include "item_browser.h"
#include <windows.h>
#include <atomic>
#include <charconv>
#include <cmath>
#include <set>
#include <sstream>
#include <mutex>
#include <tuple>
#include <string_view>

namespace stash {
namespace {
std::atomic<uint64_t> demand{0}, sampled{0}, opened{0};
std::atomic<bool> inspectBelt{false};
std::atomic<bool> inspectRecipes{false};
std::shared_ptr<const Snapshot> latest;
std::string previous;
std::mutex guard;
enum class Phase { Idle, Queued, Applying, Review, Checking, Blocked };
Phase phase = Phase::Idle;
bool firstCheck = false;
std::string message, command;
std::string review;
bool irreversible = false;
uint64_t since = 0;
std::shared_ptr<const Snapshot> basis;
using Key = std::tuple<int,std::string,int>;
std::map<Key,int> expected;
int units = 0;
using Counts = std::map<Key,int>;
using Boxes = std::map<Key,std::vector<int>>;
struct Record : Entry {
Counts after;
    Boxes beforeBoxes, afterBoxes;
};
std::vector<std::shared_ptr<Record>> journal;
std::shared_ptr<Record> pending;
Counts withdrawals;
bool reversing = false;

Boxes boxes(const Snapshot& data, const Counts& keys) {
    Boxes result;
    for (auto& row : data.rows) {
        if (row.bag || data.items.at(row.section).unit==1) continue;
        Key key{0,row.section,row.condition};
        if (keys.count(key)) result[key].push_back(row.count);
    }
    for (auto& [key,v] : result) std::sort(v.begin(),v.end(),std::greater<int>());
    return result;
}

bool matches(const Snapshot& data, Counts counts, const Entry& entry) {
    for (const auto& [id,identity] : entry.identities)
        if (!data.positions.count(id) || data.identity(id)!=identity) return false;
    for (auto& row : data.rows) {
        auto it = counts.find({row.bag,row.section,row.condition});
        if (it!=counts.end()) it->second -= row.count;
    }
    for (auto& [key,count] : counts) if (count) return false;
    return true;
}

void check_result(const std::shared_ptr<const Snapshot>& current, uint64_t now) {
    std::lock_guard lock(guard);
    if (phase!=Phase::Checking) return;
    firstCheck = false;
    if (current && current->level==basis->level) {
        auto remaining = expected;
        for (auto& row : current->rows) {
            auto it = remaining.find({row.bag,row.section,row.condition});
            if (it!=remaining.end()) it->second -= row.count;
        }
        bool match = true, equipped = false, belted = false;
        auto allowance = withdrawals;
        for (const auto& [id,item] : current->belted) {
            Key key{0,item.first,item.second};
            auto limit = allowance.find(key);
            if (limit==allowance.end() || basis->belted.count(id)) continue;
            if (--limit->second<0) match = false;
            --remaining.at(key);
            belted = true;
        }
        for (const auto& [id,item] : basis->belted) {
            if (!allowance.count({0,item.first,item.second})) continue;
            auto found = current->belted.find(id);
            if (found==current->belted.end() || found->second!=item) match = false;
        }
        for (const auto& [id,item] : current->equipped) {
            Key key{0,item.first,item.second};
            auto limit = allowance.find(key);
            if (limit==allowance.end() || basis->equipped.count(id)) continue;
            if (--limit->second<0) match = false;
            --remaining.at(key);
            equipped = true;
        }
        for (const auto& [id,item] : basis->equipped) {
            if (!allowance.count({0,item.first,item.second})) continue;
            auto found = current->equipped.find(id);
            if (found==current->equipped.end() || found->second!=item) match = false;
        }
        for (auto& [key,count] : remaining) {
            auto id = std::get<0>(key);
            if (count || !current->positions.count(id) ||
                (id && current->identity(id)!=basis->identity(id))) match = false;
        }
        if (match && pending && reversing && boxes(*current,expected)!=pending->beforeBoxes)
            match = false; // Item callbacks can settle after their aggregate counts.
        if (match) {
            phase = Phase::Idle;
            if (irreversible) {
                journal.clear();
            } else if (pending && reversing) {
                journal.pop_back();
            } else if (pending) {
                pending->afterBoxes = boxes(*current,expected);
                journal.push_back(pending);
                if (journal.size()>50) journal.erase(journal.begin());
            }
            message = pending ? (reversing ? "Undone " : "Moved ")+std::to_string(units)+"   /   Verified" : "";
            if (pending && equipped) message += " (equipped)";
            if (pending && belted) message += " (on belt)";
            if (pending && irreversible) message += " (no undo)";
            pending.reset();
            basis.reset();
            return;
        }
    }
    if (now-since>4000) {
        phase = Phase::Blocked;
        message = "Counts uncertain. Transfers stopped.";
    }
}

std::wstring wide(std::string_view text, unsigned code) {
    std::wstring out(text.size(),0);
    out.resize(MultiByteToWideChar(code,0,text.data(),int(text.size()),out.data(),int(out.size())));
    return out;
}
std::string translated(std::string_view text) {
    auto w = wide(text,1251);
    std::string out(w.size()*3,0);
    out.resize(WideCharToMultiByte(CP_UTF8,0,w.data(),int(w.size()),out.data(),int(out.size()),nullptr,nullptr));
    return out;
}
// OR of AND clauses. An incomplete expression must not broaden a bulk selection.
struct Search {
    std::vector<std::vector<std::wstring>> clauses;
    explicit Search(const char* query) {
        const auto text = wide(query,CP_UTF8);
        if (text.find_first_not_of(L" \t")==text.npos) return;
        clauses.emplace_back();
        for (size_t pos=0;;) {
            const auto end = text.find_first_of(L"|&",pos);
            auto term = text.substr(pos,end-pos);
            const auto first = term.find_first_not_of(L" \t");
            if (first==term.npos) { clauses = {{}}; return; }
            clauses.back().push_back(term.substr(first,term.find_last_not_of(L" \t")-first+1));
            if (end==text.npos) break;
            if (text[end]=='|') clauses.emplace_back();
            pos = end+1;
        }
    }
    bool matches(const std::string& name, const std::string& section) const {
        if (clauses.empty()) return true;
        const auto label = wide(name,CP_UTF8), key = wide(section,CP_UTF8);
        auto contains = [](const auto& text, const auto& term) {
            return FindNLSStringEx(LOCALE_NAME_INVARIANT,FIND_FROMSTART | NORM_IGNORECASE,
                text.data(),int(text.size()),term.data(),int(term.size()),nullptr,nullptr,nullptr,0)>=0;
        };
        for (const auto& clause : clauses)
            if (!clause.empty() && std::all_of(clause.begin(),clause.end(),[&](const auto& term) {
                return contains(label,term) || contains(key,term);
            })) return true;
        return false;
    }
};
bool identifier(std::string_view text) {
    return !text.empty() && text.size()<=128 && text.find_first_not_of(
        "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_-." )==text.npos;
}
bool number(std::string_view text, int& value, int lo, int hi) {
    const auto end = text.data()+text.size();
    const auto r = std::from_chars(text.data(),end,value);
    return r.ec==std::errc{} && r.ptr==end && value>=lo && value<=hi;
}
bool effects(std::string_view text, Resistances& values) {
    for (auto& v : values) {
        auto split = text.find(' ');
        if (!number(text.substr(0,split),v,-30000000,30000000)) return false;
        if (split==text.npos) return &v==&values.back();
        text.remove_prefix(split+1);
    }
    return false;
}
} // namespace

namespace index {
namespace {
std::mutex latch;
State state;
uint64_t generation=0;
std::atomic<uint64_t> active{};

std::shared_ptr<const Index> parse(std::string_view bytes,bool goals=false) {
    if (bytes.size()>4194304 || bytes.find('\0')!=bytes.npos) return {};
    auto out=std::make_shared<Index>();
    int bag=0;
    int64_t total=0;
    std::set<std::string> seen;
    while (!bytes.empty()) {
        const auto end=bytes.find('\n');
        if (end>1024) return {};
        auto line=bytes.substr(0,end);
        bytes.remove_prefix(end+1);
        std::string_view f[7];
        int n=0;
        for (;;) {
            if (n==7) return {};
            auto at=line.find('\t');
            f[n++]=line.substr(0,at);
            if (at==line.npos) break;
            line.remove_prefix(at+1);
        }
        auto point=[&](Point& p) {
            return number(f[n-3],p.x,-10000000,10000000) && number(f[n-2],p.y,-10000000,10000000) &&
                   number(f[n-1],p.z,-10000000,10000000);
        };
        if (out->here.empty()) {
            if (n!=5 || f[0]!="L" || !identifier(f[1]) || !point(out->actor)) return {};
            out->here=f[1];
        } else if (goals && !bag && f[0]=="C" && n==3) {
            int count;
            if (f[1].empty() || f[1].size()>128 || !number(f[2],count,1,1000000000) ||
                (total+=count)>1000000000 || !out->carried.emplace(translated(f[1]),count).second) return {};
        } else if (f[0]=="B" && n==7) {
            if (!number(f[1],bag,1,65534) || !identifier(f[2]) || f[3].empty() ||
                out->bags.size()>=1024 || out->bags.count(bag)) return {};
            auto& b=out->bags[bag];
            if (!point(b.position)) return {};
            b.level=f[2];
            b.caption=translated(f[3]);
            b.identity=b.level+":"+std::to_string(bag)+":"+std::to_string(b.position.x)+":"+
                       std::to_string(b.position.y)+":"+std::to_string(b.position.z);
            seen.clear();
        } else if (f[0]=="I" && n==4 && bag) {
            int count;
            if (f[1].empty() || f[1].size()>128 || f[2].empty() || !seen.emplace(f[1]).second ||
                !number(f[3],count,1,1000000000) || (total+=count)>1000000000 || out->rows.size()>=33000) return {};
            out->rows.push_back({translated(f[1]),translated(f[2]),bag,count});
        } else if (f[0]=="Z" && n==3 && bytes.empty()) {
            int expected;
            if (!number(f[1],expected,0,1024) || !number(f[2],out->skipped,0,expected) ||
                int(out->bags.size())!=expected-out->skipped) return {};
            std::sort(out->rows.begin(),out->rows.end(),[](auto& a,auto& b) {
                return std::tie(a.name,a.section,a.bag)<std::tie(b.name,b.section,b.bag);
            });
            return out;
        } else return {};
    }
    return {};
}
}
void start() {
    std::lock_guard lock(latch);
    state={++generation};
    active.store(state.ticket);
}
void cancel() {
    std::lock_guard lock(latch);
    active.store(0);
    state={};
}
State read() { std::lock_guard lock(latch); return state; }
uint64_t pending() { return active.load(); }
void accept(uint64_t ticket,const char* bytes,size_t length,uint64_t now) {
    const std::string_view data(bytes ? bytes : "",bytes ? length : 0);
    int percent;
    const bool more=data.size()<=2 && number(data,percent,0,99);
    auto result=more ? nullptr : parse(data);
    std::lock_guard lock(latch);
    if (!ticket || ticket!=active.load()) return;
    if (more) { state.percent=percent; return; }
    state.result=std::move(result);
    state.percent=state.result ? 100 : -1;
    state.finished=now;
    active.store(0);
}
namespace {
struct Watch {
    State last;
    uint64_t asked=0, pending=0;
    std::string ids;
};
Watch localWatch,globalWatch;
bool nearbyEnabled=false;
std::atomic<bool> watching{};
Watch& watcher(Scan scan) { return scan==Scan::Global?globalWatch:localWatch; }
}
bool include_nearby(uint64_t ticket) {
    std::lock_guard lock(latch);
    return localWatch.pending==ticket && nearbyEnabled;
}
std::string filter(Scan scan,uint64_t ticket) {
    std::lock_guard lock(latch);
    auto& w=watcher(scan);
    return w.pending==ticket?w.ids:std::string{};
}
void watch(uint64_t now,bool local,bool global,bool includeNearby,
           const std::string& localIds,const std::string& globalIds,bool interactive) {
    std::lock_guard lock(latch);
    if (includeNearby!=nearbyEnabled) localWatch={};
    nearbyEnabled=includeNearby;
    auto update=[&](Watch& w,bool enabled,uint64_t interval,const std::string& ids) {
        if (!enabled || now-w.asked>1500 || ids!=w.ids) w={};
        if (!enabled) return;
        w.ids=ids;
        w.asked=now;
        if (!w.pending && (!w.last.ticket || now-w.last.finished>=interval)) w.pending=++generation;
    };
    update(localWatch,local,interactive?1000:1500,localIds);
    update(globalWatch,global,interactive?5000:7500,globalIds);
    watching.store(local || global);
}
uint64_t due(Scan scan,uint64_t now) {
    if (!watching.load()) return 0;
    std::lock_guard lock(latch);
    auto& w=watcher(scan);
    return now-w.asked<1500?w.pending:0;
}
void observe(Scan scan,uint64_t ticket,const char* bytes,size_t length,uint64_t now) {
    std::string_view data(bytes?bytes:"",bytes?length:0);
    int progress;
    if (scan==Scan::Global && data.size()<=2 && number(data,progress,0,99)) return;
    auto result=parse(data,true);
    std::lock_guard lock(latch);
    auto& w=watcher(scan);
    if (!ticket || ticket!=w.pending) return;
    w.last={ticket,now,result?100:-1,std::move(result)};
    w.pending=0;
}
State sample(Scan scan,uint64_t now) {
    std::lock_guard lock(latch);
    auto& w=watcher(scan);
    if (now-w.asked>=1500 || now-w.last.finished>(scan==Scan::Global?10000u:2500u)) return {};
    return w.last;
}
} // namespace index

namespace browser {
std::string weightText(double kg, bool difference) {
    char buf[64];
    const auto result=std::to_chars(buf,buf+sizeof buf,kg,std::chars_format::fixed,2);
    if (result.ec!=std::errc{}) return {};
    auto end=result.ptr;
    while (end>buf && end[-1]=='0') --end;
    if (end>buf && end[-1]=='.') --end;
    std::string value(buf,end);
    if (value=="-0") value="0";
    if (difference && value=="0") return {};
    if (difference && kg>0) value.insert(0,"+");
    return value+" kg";
}
namespace {
std::atomic<bool> requested{false};
std::atomic<int> indexed{0};
std::shared_ptr<Catalog> building;
std::shared_ptr<const Catalog> complete;
size_t totalBytes=0;

bool numeric(std::string_view input,double& value,std::string& unit) {
    if (!input.empty() && input.front()=='+') input.remove_prefix(1);
    const auto end=input.data()+input.size();
    const auto result=std::from_chars(input.data(),end,value);
    if (result.ec!=std::errc{} || !std::isfinite(value)) return false;
    unit.assign(result.ptr,end);
    return true;
}
void decode_row(std::string_view line) {
    std::vector<std::string_view> f;
    for (;;) {
        auto pos=line.find('\t');
        f.push_back(line.substr(0,pos));
        if (pos==line.npos) break;
        line.remove_prefix(pos+1);
    }
    // Display-only section keys can contain Cyrillic. Keep transfer IDs ASCII-only.
    const auto id=translated(f[0]);
    if (f.size()<11 || f.size()>512 || id.empty() || id.size()>128 || building->rows.size()>=32768 ||
        !building->ids.emplace(id,int(building->rows.size())).second)
        throw std::invalid_argument("Invalid item catalog row");
    auto& r=building->rows.emplace_back();
    auto& item=r.item;
    r.id=id;
    item.name=f[1].empty() ? r.id : translated(f[1]);
    item.description=translated(f[2]);
    r.category=translated(f[3]);
    building->categories.insert(r.category);
    if (!number(f[4],item.x,0,162) || !number(f[5],item.y,0,80) ||
        !number(f[6],item.width,1,163-item.x) || !number(f[7],item.height,1,81-item.y))
        item.width=item.height=0;
    r.technical=f[10]=="1" || !item.width;
    std::string unit;
    if (numeric(f[8],r.kg,unit)) r.weight=weightText(r.kg);
    if (numeric(f[9],r.price,unit)) r.cost=std::string(f[9]);
    for (size_t i=11;i<f.size();++i) {
        auto field=f[i];
        if (field.size()<3 || field[1]!=':') continue;
        auto content=field.substr(2);
        if (field=="G:inventory") r.inventoryStart=int(r.stats.size());
        if (field[0]=='E') r.effectTime=translated(content);
        if (field[0]=='U') {
            const auto eq=content.rfind('=');
            if (eq!=content.npos && eq && eq+1<content.size())
                r.useTimes.emplace_back(translated(content.substr(0,eq)),translated(content.substr(eq+1)));
        }
        if (field[0]=='T') r.details.push_back(translated(content));
        if (field[0]=='C') {
            const auto bar=content.find('|');
            if (!bar || bar==content.npos) continue;
            auto& recipe=r.recipes.emplace_back();
            const auto last=content.rfind('|');
            recipe.info=translated(content.substr(bar+1,last-bar-1));
            // Catalog format: localized zone name / duration / nominal chance.
            if (const auto end=recipe.info.find(" / ");end!=std::string::npos) {
                recipe.anomaly=recipe.info.substr(0,end);
                auto& name=recipe.anomaly;
                if (name.size()>=2 && name.front()=='"' && name.back()=='"')
                    name=name.substr(1,name.size()-2);
            }
            int chance;
            if (last>bar && number(content.substr(last+1),chance,0,100)) recipe.chance=chance;
            auto ids=content.substr(0,bar);
            while (!ids.empty()) {
                const auto comma=ids.find(',');
                recipe.inputs.push_back(translated(ids.substr(0,comma)));
                if (comma==ids.npos) break;
                ids.remove_prefix(comma+1);
            }
        }
        if (field[0]=='L') {
            const auto eq=content.rfind('=');
            if (eq!=content.npos && eq && eq+1<content.size())
                r.lists.emplace_back(translated(content.substr(0,eq)),translated(content.substr(eq+1)));
        }
        if (field[0]!='S') continue;
        const bool lower=content.front()=='-';
        if (lower) content.remove_prefix(1);
        auto equal=content.find('=');
        if (!equal || equal==content.npos) continue;
        auto& stat=r.stats.emplace_back();
        stat.lower=lower;
        stat.label=translated(content.substr(0,equal));
        stat.display=translated(content.substr(equal+1));
        stat.numeric=numeric(stat.display,stat.value,stat.unit);
        if (stat.numeric && stat.unit==" kg") stat.display=weightText(stat.value);
        building->fields.insert(stat.label);
    }
}
}
void request(bool active) { requested.store(active); }
int progress() { return indexed.load(); }
std::shared_ptr<const Catalog> catalog() { return std::atomic_load(&complete); }
bool due() { return requested.load() && progress()>=0 && !catalog(); }
void restart() {
    building=std::make_shared<Catalog>();
    indexed.store(0);
    totalBytes=0;
}
void fail() { building.reset(); indexed.store(-1); }
static void preferredRecipes(Catalog& data) {
    // Offline minimum base-unit count, then fewest steps, then catalog order.
    // Only use the precomputed route indexes for the matching ordered input graph.
    uint64_t hash=14695981039346656037ull;
    auto add=[&](std::string_view s) {
        for (unsigned char c:s) hash=(hash^c)*1099511628211ull;
    };
    for (const auto& [key,id]:data.ids) for (const auto& recipe:data.rows[id].recipes) {
        add(key); add(":");
        for (size_t i=0;i<recipe.inputs.size();++i) {
            if (i) add(",");
            add(recipe.inputs[i]);
        }
        add(";");
    }
    if (hash!=0xc4ac032d410dc046ull) return;
    for (auto key:{"af_ameba_slime","af_ameba_slug","af_gold_fish","af_night_star",
                   "af_rusty_kristall","af_soul"})
        data.defaults.emplace(data.ids.at(key),1);
}
void append(const char* bytes,size_t length) {
    if (!bytes || !building || length>4*1024*1024 || (totalBytes+=length)>32*1024*1024)
        return fail();
    if (!length) {
        if (building->rows.empty()) return fail();
        preferredRecipes(*building);
        std::atomic_store(&complete,std::shared_ptr<const Catalog>(std::move(building)));
        return;
    }
    std::string_view chunk(bytes,length);
    while (!chunk.empty()) {
        auto end=chunk.find('\n');
        if (end) decode_row(chunk.substr(0,end));
        if (end==chunk.npos) break;
        chunk.remove_prefix(end+1);
    }
    indexed.store(int(building->rows.size()));
}
bool Chain::resolve(const Catalog& data,int root,const std::map<int,int>& routes,bool expected) {
    *this={};
    std::set<int> path;
    auto expand=[&](auto&& self,int index,int depth,double demand)->bool {
        if (depth>32 || nodes.size()>=8192 || index<0 || index>=int(data.rows.size()) ||
            !path.insert(index).second) return false;
        const auto& recipes=data.rows[index].recipes;
        const auto choice=routes.find(index);
        const int route=choice==routes.end()?0:choice->second;
        nodes.push_back({index,depth,route});
        if (recipes.empty()) materials[index]+=demand;
        else {
            if (route<0 || route>=int(recipes.size())) return false;
            ++steps;
            const auto& recipe=recipes[route];
            known=known && recipe.chance>=0;
            // af_select_result succeeds on 0..chance inclusive. A failed
            // parent consumes a fresh set of inputs, including subrecipes.
            const double n=expected && recipe.chance>=0 ? demand*101.0/(recipe.chance+1) : demand;
            attempts+=n;
            failures+=n-demand;
            auto& card=cards[index];
            card.route=route;
            card.depth=std::max(card.depth,depth);
            card.demand+=demand;
            card.attempts+=n;
            if (card.inputs.empty()) for (const auto& id:recipe.inputs) {
                auto it=data.ids.find(id);
                if (it==data.ids.end()) return false;
                card.inputs.push_back(it->second);
            }
            for (int id:card.inputs) if (!self(self,id,depth+1,n)) return false;
        }
        path.erase(index);
        return true;
    };
    return expand(expand,root,0,1.0);
}

void Supplies::update(std::shared_ptr<const Snapshot> stock,int range,const Catalog& catalog,const Chain& chain) {
    if (!stock || chain.nodes.empty()) { *this={}; return; }
    const int goal=chain.nodes.front().index;
    std::map<int,int> selected;
    for (const auto& [id,c]:chain.cards) selected.emplace(id,c.route);
    if (stock==snapshot && range==radius && goal==root && selected==routes) return;
    *this={};
    if (!chain.cards.count(goal)) return;
    std::vector<int> order;
    for (const auto& [id,c]:chain.cards) {
        if (c.inputs.empty()) return;
        order.push_back(id);
    }
    std::sort(order.begin(),order.end(),[&](int a,int b) {
        return chain.cards.at(a).depth<chain.cards.at(b).depth;
    });
    snapshot=std::move(stock);
    radius=range;
    root=goal;
    routes=std::move(selected);
    std::set<int> nearby;
    for (auto& [bag,p]:snapshot->positions)
        if (bag>0 && snapshot->distance(bag)<=radius) nearby.insert(bag);
    bags=int(nearby.size());
    std::map<int,int64_t> have;
    int limit=0;
    for (const auto& row:snapshot->rows) {
        if (!nearby.count(row.bag)) continue;
        auto it=catalog.ids.find(row.section);
        if (it==catalog.ids.end() || it->second==root) continue;
        if (chain.cards.count(it->second) || chain.materials.count(it->second)) {
            have[it->second]+=row.count;
            limit+=row.count;
        }
    }
    // Visit each producer after ALL its consumers. Pool their needs before
    // spending existing copies; only the shortfall needs crafting. Both
    // stock (1e9) and the expanded graph (8192 nodes) are bounded.
    auto shortage=[&](int n) {
        std::map<int,int64_t> need{{root,n}};
        for (int id:order) {
            const auto make=need[id]-have[id];
            if (make>0) for (int input:chain.cards.at(id).inputs) need[input]+=make;
        }
        std::map<int,int64_t> result;
        for (auto [id,count]:need)
            if (!chain.cards.count(id) && count>have[id]) result.emplace(id,count-have[id]);
        return result;
    };
    while (capacity<limit) {
        int n=(capacity+limit+1)/2;
        if (shortage(n).empty()) capacity=n;
        else limit=n-1;
    }
    missing=shortage(capacity+1);
}
void Browser::visit(const Location& next) {
    if (back.size()>=64) back.erase(back.begin());
    back.push_back(view);
    forward.clear();
    view=next;
    hovered=-1;
    dirty=restore=true;
}
void Browser::navigate(bool previous) {
    auto& from=previous ? back : forward;
    if (from.empty()) return;
    (previous ? forward : back).push_back(view);
    view=from.back();
    from.pop_back();
    hovered=-1;
    dirty=restore=true;
}
const Stat* Location::matchingStat(const Record& r) const {
    for (const auto& s:r.stats)
        if (s.label==field && (!sign || (s.numeric && (sign==1 ? s.value>0 : s.value<0)))) return &s;
    return nullptr;
}

void Browser::filter(const Catalog& data,const std::set<std::string>& favorites) {
    matches.clear();
    if (view.field.empty() && view.sort==Location::selectedStat) view.sort=0;
    const bool byStat=view.sort==Location::selectedStat;
    std::vector<const Stat*> keys(byStat?data.rows.size():0);
    Search search(view.query);
    for (int i=0;i<int(data.rows.size());++i) {
        const auto& r=data.rows[i];
        if ((!view.category.empty() && r.category!=view.category) ||
            (view.favorites && !favorites.count(r.id)) ||
            (view.technical && (view.technical==2)!=r.technical)) continue;
        if (!view.field.empty()) {
            const auto* stat=view.matchingStat(r);
            if (!stat) continue;
            if (byStat) keys[i]=stat;
        }
        if (view.query[0] && !search.matches(view.descriptions ? r.item.name+" "+r.item.description : r.item.name,r.id)) continue;
        matches.push_back(i);
    }
    std::sort(matches.begin(),matches.end(),[&](int i,int j) {
        if (byStat) {
            const auto& x=*keys[view.reverse?j:i];
            const auto& y=*keys[view.reverse?i:j];
            if (x.numeric!=y.numeric) return x.numeric;
            if (x.numeric && x.value!=y.value) return x.value<y.value;
            if (!x.numeric && x.display!=y.display) return x.display<y.display;
        }
        const auto& a=data.rows[view.reverse?j:i];
        const auto& b=data.rows[view.reverse?i:j];
        if (view.sort==1 && a.category!=b.category) return a.category<b.category;
        if (view.sort==2 && a.kg!=b.kg) return a.kg<b.kg;
        if (view.sort==3 && a.price!=b.price) return a.price<b.price;
        if (view.sort==4) return a.id<b.id;
        return std::tie(a.item.name,a.id)<std::tie(b.item.name,b.id);
    });
    dirty=false;
}
} // namespace browser

double Point::distance(const Point& p) const {
    return std::hypot(double(x-p.x),double(y-p.y),double(z-p.z))*.01;
}
std::string Snapshot::identity(int id) const {
    const auto& p = positions.at(id);
    return level+":"+std::to_string(id)+":"+std::to_string(p.x)+":"+
           std::to_string(p.y)+":"+std::to_string(p.z);
}

std::shared_ptr<const Snapshot> decode(const char* bytes, size_t length) {
    if (!bytes || !length || length>4*1024*1024) return {};
    std::string_view data(bytes,length);
    if (data.find('\0')!=data.npos) return {};
    auto result = std::make_shared<Snapshot>();
    auto& s = *result;
    int lines = 0;
    while (!data.empty()) {
        auto end = data.find('\n');
        if (end==data.npos || end>1024 || ++lines>33000) return {};
        auto line = data.substr(0,end);
        data.remove_prefix(end+1);
        std::string_view f[6];
        size_t n = 0;
        for (;;) {
            if (n==6) return {};
            auto sep = line.find('\t');
            f[n++] = line.substr(0,sep);
            if (sep==line.npos) break;
            line.remove_prefix(sep+1);
        }
        int id, cat, unit;
        if (lines==1) {
            if (n!=2 || f[0]!="L" || !identifier(f[1])) return {};
            s.level = f[1];
        } else if (f[0]=="W" && n==2) {
            if (s.weightTenths!=-1 || !number(f[1],s.weightTenths,0,10000000)) return {};
        } else if (f[0]=="P" && n==5) {
            Point p;
            if (!number(f[1],id,0,65534) || !number(f[2],p.x,-10000000,10000000) ||
                !number(f[3],p.y,-10000000,10000000) || !number(f[4],p.z,-10000000,10000000) ||
                s.positions.size()>256 || !s.positions.emplace(id,p).second) return {};
        } else if (f[0]=="S" && n==5) {
            if (!identifier(f[1]) || !number(f[2],cat,1,9) || !number(f[3],unit,1,100000) ||
                f[4].empty() || !s.items.emplace(std::string(f[1]),Item{translated(f[4]),cat,unit}).second) return {};
        } else if (f[0]=="D" && n==3) {
            auto it = s.items.find(std::string(f[1]));
            if (it==s.items.end() || !it->second.description.empty() || f[2].empty() || f[2].size()>480) return {};
            it->second.description = translated(f[2]);
        } else if (f[0]=="M" && n==3) {
            auto it = s.items.find(std::string(f[1]));
            if (it==s.items.end() || it->second.grams!=-1 || !number(f[2],it->second.grams,0,100000000)) return {};
        } else if (f[0]=="G" && n==6) {
            auto it = s.items.find(std::string(f[1]));
            if (it==s.items.end()) return {};
            auto& item = it->second;
            if (item.width || !number(f[2],item.x,0,162) || !number(f[3],item.y,0,80) ||
                !number(f[4],item.width,1,163-item.x) || !number(f[5],item.height,1,81-item.y)) return {};
        } else if (f[0]=="B" && n==6) {
            auto& b = s.belt;
            if (b.capacity || !number(f[1],b.capacity,1,64) || !number(f[2],b.occupied,0,b.capacity) ||
                !number(f[3],b.limit,1,200) || !number(f[4],id,0,1) || !effects(f[5],b.totals)) return {};
            b.exception = id!=0;
        } else if (f[0]=="C" && n==5) {
            Artifact a{};
            if (!number(f[4],a.slots,1,2)) return {};
            a.section=f[1];
            const auto item=s.items.find(a.section);
            if (!s.belt.capacity || item==s.items.end() || item->second.category!=7 ||
                !effects(f[2],a.values) || s.belt.catalog.size()>=1024) return {};
            auto fields=f[3];
            for (auto& v:a.mods) {
                auto end=fields.data()+fields.size();
                auto r=std::from_chars(fields.data(),end,v);
                if (r.ec!=std::errc{} || v < -10000000000LL || v > 10000000000LL) return {};
                if (&v==&a.mods.back()) { if (r.ptr!=end) return {}; }
                else {
                    if (r.ptr==end || *r.ptr!=' ') return {};
                    fields.remove_prefix(r.ptr-fields.data()+1);
                }
            }
            a.bag=-2;
            a.count=s.belt.capacity;
            a.condition=100;
            a.usable=a.section!="af_invul";
            if (!s.belt.catalog.emplace(a.section,a).second) return {};
        } else if (f[0]=="U" && n==1 && !s.unlocksKnown) {
            s.unlocksKnown=true;
        } else if (f[0]=="U" && n==2 && s.unlocksKnown && !f[1].empty()) {
            s.unlockedRoutes.insert(translated(f[1]));
        } else if (f[0]=="R" && n==3) {
            if (!s.belt.catalog.count(std::string(f[1])) || f[2].empty()) return {};
            s.belt.recipes[std::string(f[1])].push_back(translated(f[2]));
        } else if (f[0]=="K" && n==1) {
            s.belt.recipesKnown=true;
        } else if (f[0]=="A" && n==6) {
            Artifact a;
            a.section = f[2];
            auto it = s.items.find(a.section);
            if (!s.belt.capacity || !number(f[1],a.bag,-1,65534) || (a.bag>0 && !s.positions.count(a.bag)) ||
                it==s.items.end() || it->second.category!=7 || !number(f[3],a.condition,0,100) ||
                !number(f[4],a.count,1,a.bag>0 ? 1000000 : 1) || f[5].size()<3 || f[5][1]!=' ' ||
                !number(f[5].substr(0,1),id,0,1) || !effects(f[5].substr(2),a.values)) return {};
            a.usable = id!=0;
            if (auto c=s.belt.catalog.find(a.section); c!=s.belt.catalog.end()) {
                a.mods=c->second.mods;
                a.slots=c->second.slots;
                if (a.bag<0) for (int j=0;j<int(a.mods.size());++j) s.belt.mods[j]+=a.mods[j];
            }
            s.belt.items.push_back(std::move(a));
        } else if ((f[0]=="E" || f[0]=="T") && n==4) {
            int condition;
            if (!number(f[1],id,1,65534) || !identifier(f[2]) || !number(f[3],condition,0,100) ||
                s.equipped.count(id) || s.belted.count(id)) return {};
            (f[0]=="E" ? s.equipped : s.belted).emplace(id,std::make_pair(std::string(f[2]),condition));
        } else if (f[0]=="I" && n==6) {
            Row r;
            r.section = f[2];
            const auto it = s.items.find(r.section);
            if (!number(f[1],r.bag,0,65534) || !s.positions.count(r.bag) ||
                it==s.items.end() || !number(f[3],cat,1,9) || it->second.category!=cat ||
                !number(f[4],r.condition,0,100) || !number(f[5],r.count,1,1000000)) return {};
            s.rows.push_back(std::move(r));
        } else return {};
    }
    if (!s.positions.count(0)) return {};
    int64_t total = 0;
    for (auto& r : s.rows) total += r.count;
    if (total>1000000000) return {};
    return result;
}

bool want_artifacts() { return inspectBelt.load(); }
bool want_recipes() { return inspectRecipes.load(); }
bool item_matches(const char* query,const std::string& name,const std::string& section) {
    return !query[0] || Search(query).matches(name,section);
}
void request(uint64_t now, bool artifacts, bool recipes) {
    inspectBelt.store(now && artifacts);
    inspectRecipes.store(now && recipes);
    if (!now) {
        std::lock_guard lock(guard);
        if (phase==Phase::Queued || phase==Phase::Review || phase==Phase::Idle) {
            phase = Phase::Idle;
            pending.reset();
            basis.reset();
            message.clear();
        }
    }
    if (!demand.load()) opened.store(now);
    demand.store(now);
}
bool due(uint64_t now) {
    auto last = sampled.load(), asked = demand.load();
    std::lock_guard lock(guard);
    return asked && now>=asked && now-asked<500 && (last<=opened.load() || now-last>=1000 ||
        phase==Phase::Queued || (phase==Phase::Checking && (firstCheck || now-last>=150)));
}
void publish(const char* bytes, size_t length, uint64_t now) {
    // One writer, on the actor thread. Never publish partial inventories.
    if (!bytes || length>4*1024*1024) length = 0;
    if (!length || std::string_view(bytes,length)!=previous) {
        auto snapshot = decode(bytes,length);
        previous.assign(snapshot ? bytes : "",snapshot ? length : 0);
        std::atomic_store(&latest,std::move(snapshot));
    }
    sampled.store(now);
    check_result(std::atomic_load(&latest),now);
}
std::shared_ptr<const Snapshot> read(uint64_t now) {
    auto last = sampled.load();
    if (!demand.load() || !last || last<=opened.load() || now<last || now-last>2500) return {};
    return std::atomic_load(&latest);
}

View filter(const Snapshot& s, int radius, int bag, const Filter& left, const Filter& right) {
    View v;
    std::set<std::string> carried;
    for (auto& r : s.rows) if (!r.bag) carried.insert(r.section);
    for (auto& [id,p] : s.positions) if (id && s.distance(id)<=radius) v.bags.push_back(id);
    auto collect = [&](const Filter& f, bool stored, std::vector<Group>& out) {
        const Search query(f.query);
        std::map<std::string,Group> groups;
        for (auto& r : s.rows) {
            if (bool(r.bag)!=stored || !f.accepts(r.condition) ||
                (stored && ((bag && bag!=r.bag) || s.distance(r.bag)>radius ||
                            (f.carried && !carried.count(r.section))))) continue;
            const auto& item = s.items.at(r.section);
            if (f.category && item.category!=f.category) continue;
            auto& g = groups[r.section];
            g.total += r.count;
            g.low = std::min(g.low,r.condition);
            g.high = std::max(g.high,r.condition);
            g.lots.push_back({r.bag,r.condition,r.count});
        }
        for (auto& [section,g] : groups) {
            g.section = section;
            std::map<int,int> counts;
            std::map<std::pair<int,int>,int> combined;
            for (auto lot : g.lots) {
                counts[lot.bag] += lot.count;
                combined[{lot.condition,lot.bag}] += lot.count;
            }
            g.lots.clear();
            for (const auto& [key,count] : combined) g.lots.push_back({key.second,key.first,count});
            g.ranked.assign(counts.begin(),counts.end());
            std::stable_sort(g.ranked.begin(),g.ranked.end(),[&](auto a,auto b) {
                return a.second!=b.second ? a.second>b.second : s.distance(a.first)<s.distance(b.first);
            });
            // Text search only changes what is displayed in this pane.
            // Keep the opposite pane's totals and automatic routes consistent.
            if (stored) {
                v.storedTotals[section] = g.total;
                v.destinations[section] = g.ranked.front().first;
            }
            if (!query.matches(s.items.at(section).name,section)) continue;
            std::stable_sort(g.lots.begin(),g.lots.end(),[&](auto a,auto b) {
                return f.descending ? a.condition>b.condition : a.condition<b.condition;
            });
            out.push_back(std::move(g));
        }
        std::stable_sort(out.begin(),out.end(),[&](auto& a,auto& b) {
            return s.items.at(a.section).name<s.items.at(b.section).name;
        });
    };
    collect(left,false,v.carried);
    collect(right,true,v.stored);
    for (auto& row : s.rows) if (!row.bag) v.carriedTotals[row.section] += row.count;
    return v;
}
Route route(const Snapshot& s, const View& view, const std::string& section, bool take, int quantity,
            int bag, int source, int condition) {
    Route plan;
    if (quantity<=0 || (bag && std::find(view.bags.begin(),view.bags.end(),bag)==view.bags.end())) return plan;
    const auto& groups = take ? view.stored : view.carried;
    auto group = std::find_if(groups.begin(),groups.end(),[&](auto& g){return g.section==section;});
    if (group==groups.end()) return plan;
    std::map<int,int> available;
    for (auto lot : group->lots)
        if ((source<0 || lot.bag==source) && (condition<0 || lot.condition==condition))
            available[lot.bag] += lot.count;
    if (!take) {
        if (!bag) {
            auto dest = view.destinations.find(section);
            if (dest!=view.destinations.end()) bag = dest->second;
        }
        if (bag && available[0]) {
            plan.total = std::min(quantity,available[0]);
            plan.steps.emplace_back(bag,plan.total);
        }
        return plan;
    }
    std::vector<std::pair<int,int>> order(available.begin(),available.end());
    std::stable_sort(order.begin(),order.end(),[&](auto a,auto b) {
        return a.second!=b.second ? a.second>b.second : s.distance(a.first)<s.distance(b.first);
    });
    for (auto [id,count] : order) {
        if (bag && id!=bag) continue;
        const auto move = std::min(count,quantity-plan.total);
        plan.steps.emplace_back(id,move);
        plan.total += move;
        if (quantity==plan.total) break;
    }
    return plan;
}
Order moves(const Group& group, const Route& plan, bool take, int condition) {
    Order order;
    for (auto [bag,left] : plan.steps) {
        for (auto lot : group.lots) {
            if (lot.bag!=(take ? bag : 0) || (condition>=0 && condition!=lot.condition)) continue;
            int n = std::min(left,lot.count);
            order.push_back({group.section,bag,lot.condition,n,take});
            if (!(left-=n)) break;
        }
        if (left) return {};
    }
    return order;
}

static bool queue(const std::shared_ptr<const Snapshot>& data, const Order& order, int radius,
                  uint64_t now, std::shared_ptr<Record> undoing = {}) {
    if (phase!=Phase::Idle) return false;
    message = "Inventory changed or invalid amount";
    if (!data || data!=read(now) || order.empty() || radius<5 || radius>150) return false;
    expected.clear();
    irreversible = false;
    withdrawals.clear();
    command = std::to_string(radius)+"\n";
    const int destination = order.front().destination;
    if (destination) {
        if (!order.front().take || !data->positions.count(destination) ||
            data->distance(destination)>radius || order.size()>256) {
            message = "Check destination and move at most 256 lots";
            return false;
        }
        command += (undoing ? "back " : "to ")+std::to_string(destination)+"\n";
    }
    units = 0;
    std::map<std::string,bool> directions;
    for (auto& m : order) {
        if (!m.bag || m.bag==destination || m.destination!=destination ||
            !data->positions.count(m.bag) || data->distance(m.bag)>radius ||
            !data->items.count(m.section) || !identifier(m.section) || m.count<=0 ||
            m.count>1000000-units || (destination && !m.take)) return false;
        // A combined restock/deposit may never use newly received stock as a source.
        if (directions.emplace(m.section,m.take).first->second!=m.take) return false;
        units += m.count;
        int delta = (m.take && !(destination && undoing)) ? m.count : -m.count;
        expected[{destination,m.section,m.condition}] += delta;
        if (!destination && m.take && data->items.at(m.section).unit==1)
            withdrawals[{0,m.section,m.condition}] += m.count;
        if (destination) expected.try_emplace({0,m.section,m.condition},0);
        expected[{m.bag,m.section,m.condition}] -= delta;
        command += std::to_string(m.bag)+" "+m.section+" "+std::to_string(m.condition)+" "+
                   std::to_string(destination ? m.count : delta)+"\n";
    }
    for (auto& row : data->rows) {
        auto it = expected.find({row.bag,row.section,row.condition});
        if (it!=expected.end()) it->second += row.count;
    }
    for (auto& [key,count] : expected) if (count<0 || count>1000000) return false;
    reversing = bool(undoing);
    if (undoing) {
        // Specify whole box sizes, including partial boxes. Totals alone
        // cannot distinguish two half boxes from a single full one.
        if (!destination) {
            std::string sizes;
            auto old = undoing->beforeBoxes, current = undoing->afterBoxes;
            for (auto& m : order) {
                if (data->items.at(m.section).unit==1) continue;
                Key key{0,m.section,m.condition};
                auto& from = m.take ? old[key] : current[key];
                auto& keep = m.take ? current[key] : old[key];
                for (int n : keep) {
                    auto it = std::find(from.begin(),from.end(),n);
                    if (it==from.end()) return false;
                    from.erase(it);
                }
                keep.clear();
                int left = m.count;
                while (left>0) {
                    auto it = std::find_if(from.begin(),from.end(),[&](int n){return n<=left;});
                    if (it==from.end()) { message = "Cannot restore whole boxes"; return false; }
                    sizes += std::to_string(*it)+",";
                    left -= *it;
                    from.erase(it);
                }
            }
            if (!sizes.empty()) command += "boxes "+sizes+"\n";
        }
        pending = undoing;
    } else {
        pending = std::make_shared<Record>();
        pending->order = order;
        pending->after = expected;
        pending->beforeBoxes = boxes(*data,expected);
        for (auto& m : order) {
            pending->names.emplace(m.section,data->items.at(m.section).name);
            pending->identities.emplace(m.bag,data->identity(m.bag));
        }
        if (destination) pending->identities.emplace(destination,data->identity(destination));
    }
    basis = data;
    since = now;
    phase = Phase::Queued;
    message = "Checking transfer...";
    return true;
}

bool submit(const std::shared_ptr<const Snapshot>& data, const Order& order, int radius, uint64_t now) {
    std::lock_guard lock(guard);
    return queue(data,order,radius,now);
}

History history() {
    std::lock_guard lock(guard);
    return {journal.rbegin(),journal.rend()};
}

void end_visit() {
    std::lock_guard lock(guard);
    journal.clear();
    pending.reset(); // Late readback must never repopulate the next visit.
    if (phase==Phase::Queued || phase==Phase::Review) {
        phase = Phase::Idle;
        basis.reset();
    }
}

bool undo(const std::shared_ptr<const Snapshot>& data, const std::shared_ptr<const Entry>& entry,
          int radius, uint64_t now) {
    std::lock_guard lock(guard);
    if (phase!=Phase::Idle || journal.empty() || journal.back()!=entry || !data) return false;
    auto last = journal.back();
    if (!matches(*data,last->after,*last) || boxes(*data,last->after)!=last->afterBoxes) {
        message = "Cannot undo: items or bags changed";
        return false;
    }
    auto order = last->order;
    for (auto& m : order) {
        if (data->distance(m.bag)>radius || (m.destination && data->distance(m.destination)>radius)) {
            message = "Cannot undo: bag outside radius";
            return false;
        }
        if (!m.destination) m.take = !m.take;
    }
    return queue(data,order,radius,now,last);
}

std::string claim(uint64_t now) {
    std::lock_guard lock(guard);
    if (phase!=Phase::Queued) return {};
    if (now<since || now-since>750 || read(now)!=basis) {
        phase = Phase::Idle;
        pending.reset();
        basis.reset();
        message = "Request expired. Try again.";
        return {};
    }
    phase = Phase::Applying;
    return command;
}

static bool prepare_review(const std::string& token) {
    if (!pending || reversing || irreversible || token.empty() || token.size()>180000) return false;
    std::istringstream input(token);
    std::string line;
    review.clear();
    auto label = [](const std::string& key) {
        auto it = basis->items.find(key);
        return it==basis->items.end() ? key : it->second.name;
    };
    auto after = expected;
    while (std::getline(input,line)) {
        std::istringstream fields(line);
        int id, bag, condition;
        std::string kind, source, extra, state, tail;
        if (!(fields>>kind>>id>>source>>bag>>extra>>condition>>state) || fields>>tail ||
            !identifier(source) || condition<0 || condition>100 ||
            !basis->items.count(source)) return false;
        if (std::none_of(pending->order.begin(),pending->order.end(),[&](const Move& m) {
            return !m.take && m.bag==bag && m.section==source;
        })) return false;
        if (kind=="Stop" && extra=="-") review += "Stop playback: "+label(source)+"\n";
        else {
            if ((kind!="Discharge" && kind!="Empty") || !identifier(extra)) return false;
            Key key{bag,extra,condition};
            if (!after.count(key)) {
                int count = 0;
                for (auto& row : basis->rows)
                    if (row.bag==bag && row.section==extra && row.condition==condition) count+=row.count;
                after[key] = count;
            }
            if (++after[key]>1000000) return false;
            review += kind+" "+label(source)+"  /  Store "+label(extra)+" ("+std::to_string(condition)+"%)\n";
        }
    }
    if (review.empty()) return false;
    expected = std::move(after);
    command += "confirm\n"+token;
    return true;
}

std::string confirmation() {
    std::lock_guard lock(guard);
    return phase==Phase::Review ? review : std::string{};
}

void confirm(bool accept, uint64_t now) {
    std::lock_guard lock(guard);
    if (phase!=Phase::Review) return;
    if (accept && basis==read(now)) {
        irreversible = true;
        phase = Phase::Queued;
        since = now;
        message = "Rechecking transfer...";
    } else {
        phase = Phase::Idle;
        pending.reset();
        basis.reset();
        message = accept ? "Inventory changed. Try again." : "Transfer cancelled";
    }
}

void completed(const std::string& result, uint64_t now) {
    std::lock_guard lock(guard);
    if (phase!=Phase::Applying) return;
    since = now;
    if (result=="ok") {
        phase = Phase::Checking;
        firstCheck = true; // Read back on the next actor update; throttle only retries.
        message = "Verifying inventory...";
    } else if (result.compare(0,4,"ask:")==0) {
        if (prepare_review(result.substr(4))) {
            phase = Phase::Review;
            message = "Confirm special storage";
        } else {
            phase = Phase::Idle;
            pending.reset();
            basis.reset();
            message = "Cannot undo or verify special storage";
        }
    } else if (result.compare(0,3,"no:")==0) {
        phase = Phase::Idle;
        pending.reset();
        basis.reset();
        message = result.substr(3);
    } else {
        phase = Phase::Blocked;
        message = "Transfer error. Check both inventories.";
    }
}
std::string status() {
    std::lock_guard lock(guard);
    return message;
}
} // namespace stash
