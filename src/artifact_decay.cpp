#include "artifact_decay.h"
#include "diagnostics.h"
#include "artifact_decay_script.h"
#include "settings_channel.h"
#include "stash.h"
#include "stash_script.h"
#include "stash_index.h"
#include "item_browser.h"
#include "item_catalog.h"

#include <windows.h>

#include <cmath>
#include <cstring>

namespace artifactdecay {
namespace {

struct Lua;

// Lua 5.1 x64 ABI used by the pinned xrLua.dll. Only `source` is read.
struct DebugInfo {
    int event;
    const char* name;
    const char* nameWhat;
    const char* what;
    const char* source;
    int currentLine, upvalueCount, firstLine, lastLine;
    char shortSource[60];
    int callInfo;
};
static_assert(sizeof(DebugInfo) == 120 && offsetof(DebugInfo, source) == 32);

constexpr int functionType = 6;
constexpr int numberType = 3;
constexpr int booleanType = 1;
constexpr int stringType = 4;
constexpr int registryIndex = -10000;
constexpr uint64_t sampleInterval = 200;
constexpr uint64_t boundaryInterval = 50;
constexpr uint64_t sampleTimeout = 1500;

using BinderCall = int (*)(Lua*, int, int);
struct LuaApi {
    int (*getTop)(Lua*);
    void (*setTop)(Lua*, int);
    int (*checkStack)(Lua*, int);
    int (*type)(Lua*, int);
    int (*getInfo)(Lua*, const char*, DebugInfo*);
    void (*pushValue)(Lua*, int);
    void (*pushBoolean)(Lua*, int);
    void (*pushLight)(Lua*, void*);
    void (*pushBytes)(Lua*, const char*, size_t);
    void (*rawGet)(Lua*, int);
    int (*loadBuffer)(Lua*, const char*, size_t, const char*);
    int (*protectedCall)(Lua*, int, int, int);
    double (*toNumber)(Lua*, int);
    int (*toBoolean)(Lua*, int);
    const char* (*toString)(Lua*, int, size_t*);
    const void* (*toPointer)(Lua*, int);
};

LuaApi lua{};
BinderCall original = nullptr;
const std::atomic<uint64_t>* hostHeartbeat = nullptr;
ipc::Channel<Sample> samples;
std::atomic<bool> enabled{false};
std::atomic<bool> boundaryPolling{false};
std::atomic<uint64_t> boundaryEngine{0};
std::atomic<uint64_t> boundaryGame{0};
std::atomic_flag sampling = ATOMIC_FLAG_INIT;
DWORD actorThread = 0;
Lua* lastState = nullptr;
const void* lastTimer = nullptr;
uint64_t lastPoll = 0;
uint64_t lastDeadline = 0;
Sample lastSample{};
char registryKey;
char stashKey;
bool stashEnabled = false;

template<typename T>
bool bind(T& target, HMODULE module, const char* name) {
    target = reinterpret_cast<T>(GetProcAddress(module, name));
    return target != nullptr;
}

bool resolve_lua(HMODULE module) {
    return bind(original, module, "?pcall@detail@luabind@@YAHPEAUlua_State@@HH@Z") &&
        bind(lua.getTop, module, "lua_gettop") && bind(lua.setTop, module, "lua_settop") &&
        bind(lua.checkStack, module, "lua_checkstack") && bind(lua.type, module, "lua_type") &&
        bind(lua.getInfo, module, "lua_getinfo") && bind(lua.pushValue, module, "lua_pushvalue") &&
        bind(lua.pushBoolean, module, "lua_pushboolean") && bind(lua.toString, module, "lua_tolstring") &&
        bind(lua.pushLight, module, "lua_pushlightuserdata") && bind(lua.rawGet, module, "lua_rawget") &&
        bind(lua.pushBytes, module, "lua_pushlstring") &&
        bind(lua.loadBuffer, module, "luaL_loadbuffer") && bind(lua.protectedCall, module, "lua_pcall") &&
        bind(lua.toNumber, module, "lua_tonumber") && bind(lua.toBoolean, module, "lua_toboolean") &&
        bind(lua.toPointer, module, "lua_topointer");
}

bool recent(uint64_t now, uint64_t then, uint64_t limit) {
    return then && now >= then && now - then <= limit;
}

bool is_actor_script(const char* source) {
    if (!source || *source++ != '@') return false;
    const auto* name = source;
    for (auto* cursor = source; *cursor; ++cursor)
        if (*cursor == '/' || *cursor == '\\') name = cursor + 1;
    return _stricmp(name, "bind_actor.script") == 0;
}

bool game_time(double value) {
    // Both clock and deadline are absolute game milliseconds represented as
    // Lua numbers. Leave room for an exact, non-overflowing subtraction.
    return std::isfinite(value) && value >= 0.0 && value <= 9007199254740991.0;
}

void sample_boundary(Lua* state, Sample& result) {
    if (lua.type(state, -4) != stringType || lua.type(state, -3) != numberType ||
        lua.type(state, -2) != numberType || lua.type(state, -1) != numberType) return;
    size_t length = 0;
    const char* level = lua.toString(state, -4, &length);
    if (!level) return;
    const double x = lua.toNumber(state, -3), y = lua.toNumber(state, -2), z = lua.toNumber(state, -1);
    if (!(std::abs(x) < 100000.0 && std::abs(y) < 100000.0 && std::abs(z) < 100000.0)) return;
    for (uint32_t i = 0; i < std::size(boundary::zones); ++i) {
        if (boundary::zones[i].level != std::string_view(level, length)) continue;
        result.actor = {static_cast<float>(x), static_cast<float>(y), static_cast<float>(z)};
        result.zone = i;
        return;
    }
}

Sample poll(Lua* state, int top, uint64_t now, bool wantBoundary,
            uint64_t& nextDeadline, const void*& timer) {
    Sample result{State::Unavailable, Cause::Unknown, 0, now, 0};
    lua.pushLight(state, &registryKey);
    lua.rawGet(state, registryIndex);
    if (lua.type(state, -1) != functionType) {
        lua.setTop(state, top);
        if (lua.loadBuffer(state, observer, sizeof(observer) - 1, "=OP2Patcher artifact decay") != 0)
            return result;
        lua.pushLight(state, &registryKey);
        if (lua.protectedCall(state, 1, 1, 0) != 0 || lua.type(state, -1) != functionType)
            return result;
    }

    lua.pushValue(state, top - 1); // active binder is the first argument of the stock call
    constexpr int returned = 10;
    lua.pushBoolean(state, wantBoundary);
    if (lua.protectedCall(state, 2, returned, 0) != 0 || lua.type(state, -returned) != numberType)
        return result;
    if (wantBoundary) sample_boundary(state, result);
    if (lua.type(state, -6) == booleanType)
        result.region = lua.toBoolean(state, -6) ? Region::Inside : Region::Outside;
    timer = lua.toPointer(state, -5);
    const auto kind = lua.toNumber(state, -10);
    if (kind == 1) result.state = State::Idle;
    if (kind != 2 || lua.type(state, -9) != numberType || lua.type(state, -8) != numberType ||
        lua.type(state, -7) != numberType) return result;

    const auto deadline = lua.toNumber(state, -9);
    const auto clock = lua.toNumber(state, -8);
    if (!game_time(deadline) || !game_time(clock)) return result;
    const auto cause = lua.toNumber(state, -7);
    result.state = State::Pending;
    if (cause == 1) result.cause = Cause::Restrictor;
    if (cause == 2) result.cause = Cause::Retry;
    if (deadline > clock) result.remainingMs = static_cast<uint64_t>(std::ceil(deadline - clock));
    nextDeadline = static_cast<uint64_t>(deadline);
    return result;
}

void catalog_step(Lua* state,int top) {
    static char key;
    lua.pushLight(state,&key);
    lua.rawGet(state,registryIndex);
    if (lua.type(state,-1)!=functionType) {
        lua.setTop(state,top);
        stash::browser::restart();
        if (lua.loadBuffer(state,items::catalogScript,sizeof(items::catalogScript)-1,"=PDA Items")!=0)
            return stash::browser::fail();
        lua.pushLight(state,&key);
        if (lua.protectedCall(state,1,1,0)!=0 || lua.type(state,-1)!=functionType)
            return stash::browser::fail();
    }
    if (lua.protectedCall(state,0,1,0)!=0 || lua.type(state,-1)!=stringType)
        return stash::browser::fail();
    size_t length=0;
    auto bytes=lua.toString(state,-1,&length);
    stash::browser::append(bytes,length);
}

void index_step(Lua* state,int top,uint64_t ticket,uint64_t now,
                stash::index::Scan scan=stash::index::Scan::Popup) {
    using stash::index::Scan;
    static char keys[3];
    auto& key=keys[int(scan)];
    auto finish=[&](const char* bytes,size_t length) {
        if (scan==Scan::Popup) stash::index::accept(ticket,bytes,length,now);
        else stash::index::observe(scan,ticket,bytes,length,now);
    };
    auto fail=[&]{ finish(nullptr,0); };
    lua.pushLight(state,&key);
    lua.rawGet(state,registryIndex);
    if (lua.type(state,-1)!=functionType) {
        lua.setTop(state,top);
        const auto& src=stash::index::script;
        if (lua.loadBuffer(state,src,sizeof(src)-1,"=PDA Stash index")!=0) return fail();
        lua.pushLight(state,&key);
        if (lua.protectedCall(state,1,1,0)!=0 || lua.type(state,-1)!=functionType) return fail();
    }
    lua.pushValue(state,top-1);
    lua.pushBytes(state,reinterpret_cast<const char*>(&ticket),sizeof(ticket));
    lua.pushBoolean(state,scan!=Scan::Popup);
    lua.pushBoolean(state,scan==Scan::Local);
    lua.pushBoolean(state,scan==Scan::Local && !stash::index::include_nearby(ticket));
    const auto filter=scan==Scan::Popup?std::string{}:stash::index::filter(scan,ticket);
    lua.pushBytes(state,filter.data(),filter.size());
    if (lua.protectedCall(state,6,1,0)!=0 || lua.type(state,-1)!=stringType) return fail();
    size_t length=0;
    auto bytes=lua.toString(state,-1,&length);
    finish(bytes,length);
}

void snapshot_stashes(Lua* state, int top, uint64_t now) {
    lua.pushLight(state,&stashKey);
    lua.rawGet(state,registryIndex);
    if (lua.type(state,-1)!=functionType) {
        lua.setTop(state,top);
        if (lua.loadBuffer(state,stash::observer,sizeof(stash::observer)-1,"=PDA Stashes")!=0)
            return stash::publish(nullptr,0,now);
        lua.pushLight(state,&stashKey);
        if (lua.protectedCall(state,1,1,0)!=0 || lua.type(state,-1)!=functionType)
            return stash::publish(nullptr,0,now);
    }
    lua.pushValue(state,top-1);
    const auto command = stash::claim(now);
    if (!command.empty()) lua.pushBytes(state,command.data(),command.size());
    else lua.pushBoolean(state,0);
    lua.pushBoolean(state,stash::want_artifacts());
    lua.pushBoolean(state,stash::want_recipes());
    if (lua.protectedCall(state,4,1,0)!=0 || lua.type(state,-1)!=stringType) {
        stash::completed("",now);
        return stash::publish(nullptr,0,now);
    }
    size_t length = 0;
    auto bytes = lua.toString(state,-1,&length);
    if (!command.empty()) {
        stash::completed(std::string(bytes,length),now);
        return;
    }
    stash::publish(bytes,length,now);
}

void observe(Lua* state, int arguments, int results) {
    if (!state || arguments != 2 || results != 0) return;
    const auto now = GetTickCount64();
    if (!recent(now, hostHeartbeat->load(std::memory_order_acquire), sampleTimeout)) return;
    if (sampling.test_and_set(std::memory_order_acquire)) return;
    struct Release {
        ~Release() { sampling.clear(std::memory_order_release); }
    } release;
    const auto thread = GetCurrentThreadId();
    const bool wantStashes = stashEnabled && stash::due(now);
    const bool wantItems=stashEnabled && stash::browser::due();
    const auto indexTicket=stashEnabled ? stash::index::pending() : 0;
    using stash::index::Scan;
    const auto local=stashEnabled ? stash::index::due(Scan::Local,now) : 0;
    const auto global=stashEnabled ? stash::index::due(Scan::Global,now) : 0;
    const bool idle=!indexTicket && !local && !global && !wantItems && !wantStashes;
    if (idle && !enabled.load(std::memory_order_acquire)) return;
    const bool wantBoundary = boundaryPolling.load(std::memory_order_acquire);
    const auto interval = wantBoundary ? boundaryInterval : sampleInterval;
    const bool pollDecay = enabled.load(std::memory_order_acquire) && !recent(now, lastPoll, interval - 1);
    if ((actorThread && thread != actorThread) || (idle && !pollDecay)) return;
    const auto top = lua.getTop(state);
    // The other caller of the stock template passes an integer to
    // on_state_change. Only the local actor binder's script may publish.
    if (top < 3 || lua.type(state, top - 2) != functionType || !lua.checkStack(state, 12)) return;
    DebugInfo debug{};
    lua.pushValue(state, top - 2);
    const bool actorScript = lua.getInfo(state, ">S", &debug) && is_actor_script(debug.source);
    lua.setTop(state, top);
    if (!actorScript) return;
    actorThread = thread;
    if (pollDecay) lastPoll = now;
    for (auto scan:{Scan::Local,Scan::Global}) {
        auto ticket=scan==Scan::Local?local:global;
        if (!ticket) continue;
        diagnostics::Timer timer(diagnostics::Inventory);
        try { index_step(state,top,ticket,now,scan); }
        catch (...) { stash::index::observe(scan,ticket,nullptr,0,now); }
        lua.setTop(state,top);
    }
    if (indexTicket) {
        diagnostics::Timer timer(diagnostics::Inventory);
        try { index_step(state,top,indexTicket,now); }
        catch (...) { stash::index::accept(indexTicket,nullptr,0,now); }
        lua.setTop(state,top);
    }
    if (wantItems) {
        diagnostics::Timer timer(diagnostics::Catalog);
        try { catalog_step(state,top); }
        catch (...) { stash::browser::fail(); }
        lua.setTop(state,top);
    }
    if (wantStashes) {
        diagnostics::Timer timer(diagnostics::Inventory);
        try { snapshot_stashes(state,top,now); }
        catch (...) { stash::publish(nullptr,0,now); }
        lua.setTop(state,top);
    }
    if (!pollDecay || !enabled.load(std::memory_order_acquire)) return;
    uint64_t nextDeadline = 0;
    const void* timer = nullptr;
    const auto scene = wantBoundary ? boundary::gameplay_scene(boundaryEngine.load(std::memory_order_relaxed),
        boundaryGame.load(std::memory_order_relaxed), thread) : boundary::Scene{};
    auto sample = poll(state, top, now, bool(scene), nextDeadline, timer);
    if (sample.zone != UINT32_MAX) sample.scene = scene;
    lua.setTop(state, top);
    const bool continuous = state == lastState && timer && timer == lastTimer &&
        recent(now, lastSample.sampledAt, sampleTimeout);
    if (continuous && sample.region == Region::Outside) {
        if (lastSample.region == Region::Inside) sample.leftAt = now;
        if (lastSample.region == Region::Outside) sample.leftAt = lastSample.leftAt;
    }
    if (sample.cause == Cause::Restrictor) {
        const bool same = state == lastState && timer == lastTimer && lastSample.cause == Cause::Restrictor &&
            lastDeadline == nextDeadline;
        sample.noticeAt = same ? lastSample.noticeAt : now;
    }
    lastState = state;
    lastTimer = timer;
    lastDeadline = nextDeadline;
    lastSample = sample;
    samples.publish(sample);
}

int binder_call(Lua* state, int arguments, int results) {
    observe(state, arguments, results);
    return original(state, arguments, results);
}

} // namespace

bool initialize(uint64_t game, uint64_t vm, uint64_t slot,
                const std::atomic<uint64_t>& heartbeat, bool decay, bool stashes) noexcept {
    const auto module = GetModuleHandleW(L"xrLua.dll");
    if (!module || vm != reinterpret_cast<uint64_t>(module) ||
        game != reinterpret_cast<uint64_t>(GetModuleHandleW(L"xrGame.dll")) ||
        !resolve_lua(module) || original != *reinterpret_cast<const BinderCall*>(game + binderImport)) return false;
    hostHeartbeat = &heartbeat;
    stashEnabled = stashes;
    if (InterlockedCompareExchangePointer(reinterpret_cast<void* volatile*>(slot),
                                          reinterpret_cast<void*>(&binder_call), nullptr)) return false;
    enabled.store(decay, std::memory_order_release);
    return true;
}

Sample read(uint64_t now) noexcept {
    if (!enabled.load(std::memory_order_acquire)) return {};
    Sample result;
    uint32_t ticket = 0;
    if (samples.read(result, ticket) && recent(now, result.sampledAt, sampleTimeout)) return result;
    return {State::Unavailable};
}

void set_boundary_polling(uint64_t engine, uint64_t game, bool active) noexcept {
    if (active && !boundaryPolling.load(std::memory_order_relaxed)) {
        boundaryEngine.store(engine, std::memory_order_relaxed);
        boundaryGame.store(game, std::memory_order_relaxed);
    }
    boundaryPolling.store(active, std::memory_order_release);
}

} // namespace artifactdecay
