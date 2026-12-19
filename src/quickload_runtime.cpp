#include "quickload.h"
#include "diagnostics.h"
#include "quickload_merge.h"
#include "quickload_texture.h"
#include "quickload_shadow.h"
#include <atomic>
#include <intrin.h>
#include <memory>
#include <cmath>

namespace {
using namespace quickload;
using String = void*;
uintptr_t game;
uintptr_t device, decoder;
uintptr_t engine;
DWORD owner;
std::atomic<bool> claimed{};

struct Load {
    bool client = false;
    bool updating = false, unregistering = false;
    unsigned updates = 0, waits = 0;
    size_t previousSize = 0;
    char previous[restriction_merge::kBufferBytes];
};
thread_local Load* current;

struct Scope {
    Load* previous = current;
    explicit Scope(Load* next) { current = next; }
    ~Scope() { current = previous; }
};

template<class T> T original(Slot slot) {
    const auto address = game + sites[slot].target;
    return sites[slot].imported ? *reinterpret_cast<T*>(address) : reinterpret_cast<T>(address);
}

template<class T> T field(const void* base, size_t offset = 0) {
    T value;
    std::memcpy(&value, static_cast<const unsigned char*>(base) + offset, sizeof(value));
    return value;
}

// Only row numbers survive iteration zero. Never retain a character object,
// a random result or a class decision across selection passes.
struct Selection {
    static constexpr int capacity = 32768;
    int rows[capacity];
    uint32_t paths[capacity]{};
    int count = 0;
    const void* frame = nullptr;
    void* store = nullptr;
};
thread_local bool restarting;
thread_local bool reconstructed;
struct ClientWindow { uint32_t frame = 0, remaining = 0; };
thread_local ClientWindow pending;
struct Completion {
    bool armed = false;
    uint32_t frame = 0;
#ifdef OP2_QUICKLOAD_SHADOW
    unsigned long long clientEnd = 0;
#endif
};
thread_local Completion completion;
thread_local unsigned keepSerial;
thread_local unsigned loadSerial;
thread_local Selection* selection;

template<class T> struct Restore {
    T& value;
    T previous;
    Restore(T& ref, T next) : value(ref), previous(ref) { value = next; }
    ~Restore() { value = previous; }
};

void restart(void* server, const char* save) {
    pending = {};
    completion = {};
    Restore<bool> active(restarting, !restarting && !selection && !current && server && save && *save &&
                         GetCurrentThreadId() == owner);
    Restore<bool> complete(reconstructed, false);
    Restore<Selection*> suspend(selection, nullptr);
#if defined(OP2_QUICKLOAD_SHADOW) && !defined(OP2_QUICKLOAD_SCRIPT_TRIAL)
    Restore<unsigned> keep(shadow::keepEpoch, restarting ? ++keepSerial : 0u);
#endif
    diagnostics::Timer timer(diagnostics::QuickRestart, restarting);
    original<decltype(&restart)>(Restart)(server, save);
    if (restarting && reconstructed && field<uint32_t>(reinterpret_cast<void*>(device), 0xfc) == 30)
        pending = {field<uint32_t>(reinterpret_cast<void*>(device), 0xf8), 2};
}

void register_object(void* object) {
    const auto table = field<void*>(object);
    auto callback = field<void(*)(void*)>(table, sites[RegisterObject].target);
    Restore<bool> scope(shadow::registering, selection && shadow::epoch && !shadow::registering &&
                        GetCurrentThreadId() == owner);
    if (shadow::registering) shadow::count(shadow::Registrations);
    callback(object);
}

bool read_script(void* storage, void* vm, const char* bytes, size_t size, const char* name, const char* ns) {
    using namespace shadow;
    Input resolved{};
    const Input* active = nullptr;
    if (GetCurrentThreadId() == owner && name && ns && bytes) {
        const bool packet = !strcmp(ns,"m_netpk");
        if (packet || !strcmp(ns,"protected_items")) {
            std::string_view path(name);
            path.remove_prefix(path.find_last_of("@/\\")+1);
            if (path == (packet ? "m_netpk.script" : "protected_items.script") &&
                size == (packet ? 115367u : 20227u) && pinned({bytes,size},packet ?
                    "ED5E94A28DFB6DD4D18F1D7A197A14EEAFD55EDAB15C061A406A01AE2E8348B5" :
                    "F159BD641C4AF173D8B860C2E9DA71B8988F8978BCBA0B7DB958891AF68A3862")) {
                resolved = {vm,name,{bytes,size},packet ? PacketScript : KeepScript};
                active = &resolved;
            } else count(Rejected);
        }
    }
    Restore<const Input*> scope(input,active);
    return original<decltype(&read_script)>(ReadScript)(storage,vm,bytes,size,name,ns);
}

void reconstruct(void* self, void* buffer, const uint32_t* size, const char* save) {
    std::unique_ptr<Selection> pass;
    if (restarting && !selection && buffer && size && *size)
        pass.reset(new (std::nothrow) Selection);
    Restore<bool> suspend(restarting, false);
    Restore<Selection*> active(selection, pass.get());
    Restore<unsigned> load(shadow::epoch, pass ? ++loadSerial : 0u);
    if (pass) shadow::count(shadow::Loads);
    diagnostics::Timer timer(diagnostics::Reconstruct, bool(pass));
    original<decltype(&reconstruct)>(Reconstruct)(self, buffer, size, save);
    if (pass) reconstructed = true;
}

// The pinned stat_memory routine consumes these two heap walk results
// exclusively in one Msg after dividing by 1024. Never print a sentinel.
struct Report {
    void* frame = nullptr;
    unsigned step = 0;
};
thread_local Report* report;

void load_begin(void* app) {
    texture::Batch frames;
    texture::Scope scope(texture::batch, restarting && !texture::batch && !texture::active ? &frames : nullptr);
    texture::Scope suspend(texture::active, nullptr);
#ifdef OP2_QUICKLOAD_SHADOW
    const auto start = shadow::ticks();
#endif
    original<decltype(&load_begin)>(LoadBegin)(app);
#ifdef OP2_QUICKLOAD_SHADOW
    if (texture::batch == &frames) {
        using namespace shadow;
        QuickloadShadow[BeginTicks] += ticks() - start;
        QuickloadShadow[TextureChecks] += frames.checks;
        QuickloadShadow[TextureCheckTicks] += frames.checkTicks;
        QuickloadShadow[TextureReuses] += frames.reuses;
        QuickloadShadow[TextureFailures] += frames.failed || frames.frame != 15;
    }
#endif
}

void load_end(void* app) {
    Report state;
    Restore<Report*> scope(report, restarting && reconstructed && !report ? &state : nullptr);
    original<decltype(&load_end)>(LoadEnd)(app);
}

template<Slot slot> uint64_t heap_usage(void* heap, unsigned* blocks, unsigned* bytes) {
    auto* frame = _AddressOfReturnAddress();
    if (report && heap && !blocks && !bytes &&
        (slot == CrtHeap ? report->step == 0 : report->step == 1 && report->frame == frame)) {
        report->frame = frame;
        ++report->step;
        return UINT64_MAX;
    }
    return original<uint64_t(*)(void*, unsigned*, unsigned*)>(slot)(heap, blocks, bytes);
}

void vm_report() {
    if (report && report->step == 2 && report->frame == _AddressOfReturnAddress()) {
        ++report->step;
        return;
    }
    original<void(*)()>(VmReport)();
}

void heap_report(const char* format, uint64_t crt, uint64_t process, unsigned lua,
                 unsigned engineLua, uint64_t render) {
    const auto msg = original<void(*)(const char*, ...)>(HeapReport);
    if (report && report->frame == _AddressOfReturnAddress() &&
        (crt == UINT64_MAX / 1024 || process == UINT64_MAX / 1024)) {
        const bool skippedVm = report->step == 3;
        msg("* [x-ray]: %s omitted, game lua[%u K], engine lua[%u K], render[%u K]",
            skippedVm ? "heap and VM diagnostics" : "heap diagnostics", lua, engineLua, unsigned(render));
    } else {
        msg(format, crt, process, lua, engineLua, render);
    }
}

// Each verified pair divides the result by 1024 and immediately prints it.
// The private marker is outside the addressable range and never reaches Msg.
template<Slot slot> uint64_t census(void* memory, unsigned* blocks, unsigned* bytes) {
    bool skip = false;
    if (GetCurrentThreadId() == owner) {
        if constexpr (slot == FinalUsage) {
            const auto done = completion;
            completion = {};
            auto* d = reinterpret_cast<void*>(device);
            skip = done.armed && !current && !restarting && !selection &&
                   field<uint32_t>(d,0xfc) == 0 && field<uint32_t>(d,0xf8) == done.frame;
            if (skip) diagnostics::mark(diagnostics::PrecacheDone);
#ifdef OP2_QUICKLOAD_SHADOW
            if (skip) shadow::QuickloadShadow[shadow::ClientToFinalTicks] += shadow::ticks()-done.clientEnd;
#endif
        } else if constexpr (slot == EndUsage) skip = restarting && report;
        else skip = restarting || selection;
    }
    if (skip && memory && !blocks && !bytes) {
#ifdef OP2_QUICKLOAD_SHADOW
        ++shadow::QuickloadShadow[slot == PhaseUsage ? shadow::PhaseSkips :
                                  slot == EndUsage ? shadow::EndSkips : shadow::FinalSkips];
#endif
        return UINT64_MAX;
    }
    return (*reinterpret_cast<decltype(&census<slot>)*>(engine + sites[slot].target))(memory,blocks,bytes);
}

void census_message(const char* format, uint64_t kb) {
    const auto msg = original<void(*)(const char*, ...)>(HeapReport);
    if (kb == UINT64_MAX / 1024) msg("* [quickload]: memory census omitted");
    else msg(format,kb);
}

void disconnect(void* level) {
    pending = {};
    completion = {};
    Restore<unsigned> keep(shadow::keepEpoch, 0u);
    Scope scope(nullptr);
    original<decltype(&disconnect)>(Disconnect)(level);
}

void events(void* level) {
    const auto native = original<decltype(&events)>(Events);
    if (!pending.remaining || current || GetCurrentThreadId() != owner) return native(level);
    const auto frame = field<uint32_t>(reinterpret_cast<void*>(device), 0xf8);
    const auto precache = field<uint32_t>(reinterpret_cast<void*>(device), 0xfc);
    if (frame - pending.frame > 2 || precache < 28 || precache > 30) {
        pending = {};
        return native(level);
    }
    const bool second = pending.remaining == 1;
    if (!--pending.remaining) pending = {};
    Load load;
    load.client = true;
    Scope scope(&load);
    Restore<unsigned> keep(shadow::keepEpoch, ++keepSerial);
#ifdef OP2_QUICKLOAD_SHADOW
    Restore<bool> clientPhase(shadow::clientKeep, true);
    const auto start = shadow::ticks();
    if (second && completion.clientEnd)
        shadow::QuickloadShadow[shadow::BetweenClientTicks] += start - completion.clientEnd;
#endif
    diagnostics::Timer timer(second ? diagnostics::ClientSecond : diagnostics::ClientFirst);
    native(level);
    if (second && precache == 29) completion = {true, frame + 28};
#ifdef OP2_QUICKLOAD_SHADOW
    const auto end = shadow::ticks();
    shadow::QuickloadShadow[second ? shadow::SecondClientTicks : shadow::FirstClientTicks] += end-start;
    completion.clientEnd = end;
#endif
}

struct Sphere { float x, y, z, radius; };

// Keep scalar operation order identical to the native graph path. The
// virtual shape predicate still runs for every corner visited by stock.
template<Slot slot> bool border(void* self, uint32_t id, bool partial) {
    const auto native = original<bool(*)(void*, uint32_t, bool)>(slot);
    if (!current || !current->client || partial != (slot == Partial)) return native(self, id, partial);
    const auto ai = field<void*>(reinterpret_cast<void*>(game + 0xd44a28));
    const auto graph = ai ? field<void*>(ai, 0x18) : nullptr;
    const auto header = graph ? field<void*>(graph, 0x10) : nullptr;
    const auto nodes = graph ? field<const unsigned char*>(graph, 0x18) : nullptr;
    const auto rows = graph ? field<uint32_t>(graph, 0x44) : 0;
    if (!header || !nodes || !rows || id >= field<uint32_t>(header, 4))
        return native(self, id, partial);
    const auto vertex = nodes + size_t(id) * 21;
    const auto packed = field<uint32_t>(vertex, 16) & 0xffffffu;
    const float cell = field<float>(header, 8);
    const Sphere center{
        float(packed / rows) * cell + field<float>(header, 16),
        (float(field<uint16_t>(vertex, 19)) / 65535.f) * field<float>(header, 12) + field<float>(header, 20),
        float(packed % rows) * cell + field<float>(header, 24), 0.001f};
    float n[3];
    reinterpret_cast<void(*)(float*, uint16_t)>(decoder)(n, field<uint16_t>(vertex, 14));
    const float length = n[0]*n[0] + n[1]*n[1] + n[2]*n[2];
    if (!(length > 0) || !std::isfinite(length)) return native(self, id, partial);
    const float scale = std::sqrt(1.f / length);
    const float x = n[0]*scale, y = n[1]*scale, z = n[2]*scale;
    if (std::abs(y) <= 1.e-7f) return native(self, id, partial);
    const float offset = -(x*center.x + y*center.y + z*center.z);
    const float delta = cell * 0.5f - center.radius;
    const auto contains = field<bool(*)(void*, const Sphere*)>(field<void*>(self), 0x18);
    const auto corner = [&](float px, float pz) {
        const float h = center.y + -((x*px + y*center.y + z*pz + offset) / y);
        const Sphere point{px, h, pz, center.radius};
        return contains(self, &point);
    };
    if (corner(center.x + delta, center.z + delta) == partial ||
        corner(center.x + delta, center.z - delta) == partial ||
        corner(center.x - delta, center.z + delta) == partial ||
        corner(center.x - delta, center.z - delta) == partial) return partial;
    return contains(self, &center);
}

void* lower(const void* tree, const void* key) {
    if (!selection) return original<decltype(&lower)>(Lower)(tree, key);
    const auto value = field<uintptr_t>(key);
    auto* best = field<void*>(tree);
    auto* node = field<void*>(best, 8);
    while (!field<unsigned char>(node, 0x19)) {
        const bool less = field<uintptr_t>(node, 0x20) < value;
        if (!less) best = node;
        node = field<void*>(node, less ? 0x10 : 0);
    }
    return best;
}

// A path encodes child directions followed by a stop bit, never pointers.
// Always start from the current root and verify the actual key. Rebalancing,
// insertion and registry reordering simply turn a hint into a normal lookup.
void* lookup(void* store, String key, uint32_t* hint = nullptr) {
    auto* head = field<void*>(store, 8);
    auto* node = field<void*>(head, 8);
    const auto value = reinterpret_cast<uintptr_t>(key);
    if (hint && *hint) {
        auto* candidate = node;
        auto path = *hint;
        while (path > 1 && !field<unsigned char>(candidate, 0x19)) {
            candidate = field<void*>(candidate, (path & 1) << 4);
            path >>= 1;
        }
        if (!field<unsigned char>(candidate, 0x19) && field<uintptr_t>(candidate, 0x20) == value) {
#ifdef OP2_QUICKLOAD_SHADOW
            ++shadow::QuickloadShadow[shadow::HintMatches];
#endif
            return field<void*>(candidate, 0x28);
        }
#ifdef OP2_QUICKLOAD_SHADOW
        ++shadow::QuickloadShadow[shadow::HintMisses];
#endif
        *hint = 0;
    }
    uint32_t path = 0, bit = 1;
    while (!field<unsigned char>(node, 0x19)) {
        const auto id = field<uintptr_t>(node, 0x20);
        if (id == value) {
            if (hint && bit) *hint = path | bit;
            return field<void*>(node, 0x28);
        }
        if (id < value) path |= bit;
        bit <<= 1;
        node = field<void*>(node, id < value ? 0x10 : 0);
    }
    return nullptr;
}

void* resource(void* store, String* key) {
    if (selection && store && key && *key) {
        if (auto* data = lookup(store, *key)) {
            reinterpret_cast<void(*)(String*)>(game + 0x88b0)(key);
            return data;
        }
    }
    return original<decltype(&resource)>(Resource)(store, key);
}

void specific(void* self, String* id) {
    auto native = original<decltype(&specific)>(Specific);
    if (!selection) return native(self, id);
    auto* store = field<void*>(self, 0x10);
    if (selection->frame && static_cast<const unsigned char*>(selection->frame) + 0x258 == self &&
        !selection->count) {
        native(self, id);
        selection->store = field<void*>(self, 0x10);
        return;
    }
    if (store && id && *id && field<unsigned>(*id, 4) &&
        !field<void*>(self, 8) && !field<void*>(self, 0x20)) {
        auto* data = lookup(store, *id);
        if (data && field<unsigned char>(data, 8)) {
            // The by-value argument's reference becomes the fresh holder's.
            auto* bytes = static_cast<unsigned char*>(self);
            std::memcpy(bytes + 0x20, id, sizeof(String));
            std::memcpy(bytes + 8, &data, sizeof(data));
            return;
        }
    }
    native(self, id);
}

bool retain(void* data, String profile) {
    if (!data || !field<unsigned char>(data, 8)) return true;
    if (field<unsigned char>(data, 0x148)) return false;
    if (!profile || !field<unsigned>(profile, 4)) return true;
    const auto first = field<uintptr_t>(data, 0x130);
    const auto end = field<uintptr_t>(data, 0x138);
    if (end < first || (end - first) % 8 || end - first > 8192 || (!first && end)) return true;
    for (auto p = first; p < end; p += 8)
        if (field<String>(reinterpret_cast<void*>(p)) == profile) return true;
    return false;
}

__declspec(noinline) int maximum(void* registry) {
    const int last = original<decltype(&maximum)>(Maximum)(registry);
    if (!selection) return last;
    auto& pass = *selection;
    const auto* frame = static_cast<unsigned char*>(_AddressOfReturnAddress()) + 8;
    const int i = field<int>(frame, 0x44);
    if (!i && !pass.frame && last > 0 && last < Selection::capacity) {
        pass.frame = frame;
        pass.store = nullptr;
        pass.count = 0;
    }
    if (pass.frame != frame || !i) return last;
    if (i == 1) {
        const auto* profile = field<void*>(frame, 0x288);
        auto* table = field<void*>(registry, 8);
        const auto* ids = table ? field<void*>(table) : nullptr;
        if (!pass.store || !profile || !ids || last < 1 || last >= Selection::capacity ||
            field<void*>(reinterpret_cast<void*>(game + 0xd4a818)) != pass.store ||
            field<unsigned char>(reinterpret_cast<void*>(game + 0xd178c8))) {
            pass.frame = nullptr;
            return last;
        }
        const auto key = field<String>(profile, 0x14);
#ifdef OP2_QUICKLOAD_SHADOW
        const auto start = shadow::ticks();
#endif
        pass.count = 1;
        for (int row = 1; row <= last; ++row) {
            const auto id = field<String>(ids, size_t(row) * 24);
            if (!id || retain(lookup(pass.store, id, &pass.paths[row]), key)) pass.rows[pass.count++] = row;
        }
#ifdef OP2_QUICKLOAD_SHADOW
        shadow::QuickloadShadow[shadow::ScanTicks] += shadow::ticks()-start;
#endif
        pass.store = nullptr;
    }
    if (i == pass.count) pass.frame = nullptr;
    return pass.count - 1;
}

__declspec(noinline) String* character_id(String* result, int i, String* fallback, unsigned char flag) {
    if (selection && i > 0 && i < selection->count &&
        selection->frame == static_cast<unsigned char*>(_AddressOfReturnAddress()) + 8)
        i = selection->rows[i];
    return original<decltype(&character_id)>(CharacterId)(result, i, fallback, flag);
}

// Only the same-level dispatcher calls this relay. Nothing owned by the
// outgoing simulation remains reachable when remove_objects returns.
void remove_objects(void* level) {
    pending = {};
    completion = {};
    Load load;
    Scope scope(!current && !restarting && !selection && GetCurrentThreadId() == owner ? &load : nullptr);
    original<void(*)(void*)>(Remove)(level);
}

void update(void* objects, bool force) {
    auto* load = current;
    const bool eligible = load && force && !load->updating &&
        load->updates == load->waits && load->updates < 6;
    Scope scope(eligible ? load : nullptr);
    if (eligible) load->updating = true;
    original<void(*)(void*, bool)>(Update)(objects, force);
    if (eligible) {
        load->updating = false;
        ++load->updates;
    }
}

void WINAPI wait_pass(DWORD ms) {
    auto* load = current;
    if (load && !load->updating && load->updates == load->waits + 1 && ms == 100) {
        ++load->waits;
        ms = 0;
    }
    original<decltype(&Sleep)>(Wait)(ms);
}

void unregister_restrictor(void* manager, void* object) {
    auto* load = current;
    const bool eligible = load && load->updating && !load->unregistering;
    Scope scope(eligible ? load : nullptr);
    if (eligible) load->unregistering = true;
    original<void(*)(void*, void*)>(Unregister)(manager, object);
    if (eligible) load->unregistering = false;
}

restriction_merge::Bytes bytes(String node) {
    if (!node) return {};
    const auto* data = static_cast<const char*>(node);
    uint32_t size;
    std::memcpy(&size, data + 4, sizeof(size));
    return {data + 12, size};
}

bool merge(Load& load, String* base, String* defaults, bool incoming) {
    using namespace restriction_merge;
    if (!base || !defaults || base == defaults) return false;
    const auto left = bytes(*base), right = bytes(*defaults);
    Output output;
    if (Merge(left, right, output) != Result::Merged ||
        left.data[left.size] || (right.data && right.data[right.size])) return false;

    bool repeated = false;
    if (incoming && !left.size && right.size && output.stepCount) {
        repeated = load.previousSize == right.size && !std::memcmp(load.previous, right.data, right.size);
        if (!repeated) {
            std::memcpy(load.previous, right.data, right.size);
            load.previousSize = right.size;
        }
    }
    const auto construct = reinterpret_cast<String*(*)(String*, const char*)>(game + 0x87f0);
    const auto assign = reinterpret_cast<String*(*)(String*, const String*)>(game + 0x3ca70);
    const auto release = reinterpret_cast<void(*)(String*)>(game + 0x88b0);
    char tokenText[kBufferBytes];
    for (size_t i = 0; !repeated && i < output.stepCount; ++i) {
        const auto step = output.steps[i];
        String token, prefix;
        std::memcpy(tokenText, right.data + step.tokenOffset, step.tokenSize);
        tokenText[step.tokenSize] = 0;
        construct(&token, tokenText);
        auto& end = output.data[step.prefixSize];
        const char saved = end;
        end = 0;
        construct(&prefix, output.data);
        end = saved;
        release(&prefix);
        release(&token);
    }
    // Keep a temporary reference across assignment even if the nodes alias.
    String joined;
    construct(&joined, output.data);
    assign(base, &joined);
    release(&joined);
    release(defaults);
    return true;
}

template<Slot slot> void join(void* self, String* base, String* defaults) {
    if (!current || (!current->unregistering && !current->client) ||
        !merge(*current, base, defaults, slot == JoinIn))
        original<void(*)(void*, String*, String*)>(slot)(self, base, defaults);
}

bool valid(const InitRequest& r) {
    if (r.size != sizeof(r) || r.protocolVersion != version || r.reserved || !r.thread ||
        !r.engine || !r.game || r.engine != reinterpret_cast<uintptr_t>(GetModuleHandleW(nullptr)) ||
        r.game != reinterpret_cast<uintptr_t>(GetModuleHandleW(L"xrGame.dll"))) return false;
    if (r.renderer) {
        const auto d3dx = GetModuleHandleW(L"d3dx9_43.dll");
        const auto decode = d3dx ? GetProcAddress(d3dx, "D3DXCreateTextureFromFileInMemoryEx") : nullptr;
        if (!decode || r.renderer != reinterpret_cast<uintptr_t>(GetModuleHandleW(L"xrRender_R2.dll")) ||
            *reinterpret_cast<FARPROC*>(r.renderer + sites[Decode].target) != decode ||
            *reinterpret_cast<uintptr_t*>(r.game + sites[LoadBegin].target) != r.engine + 0x6d9e0) return false;
    }
    for (size_t i = 0; i < (r.renderer ? Count : LoadBegin); ++i) {
        const auto address = r.slots[i];
        const auto* slot = reinterpret_cast<void**>(address);
        MEMORY_BASIC_INFORMATION m{};
        if (!address || address % alignof(void*) || !VirtualQuery(slot, &m, sizeof(m)) ||
            m.Type != MEM_PRIVATE || m.State != MEM_COMMIT || m.Protect != PAGE_READWRITE || *slot) return false;
        for (size_t j = 0; j < i; ++j) if (address == r.slots[j]) return false;
    }
    return r.core && r.core == reinterpret_cast<uintptr_t>(GetModuleHandleW(L"xrCore.dll")) &&
        *reinterpret_cast<uintptr_t*>(r.engine + sites[PhaseUsage].target) == r.core + 0x39a50 &&
        *reinterpret_cast<uintptr_t*>(r.engine + sites[PhaseMsg].target) == r.core + 0x35170 &&
        *reinterpret_cast<uintptr_t*>(r.game + 0xb88e78) == r.core + 0x23400 &&
        *reinterpret_cast<uintptr_t*>(r.game + 0xb887e8) == r.engine + 0x14b4e0 &&
        *reinterpret_cast<uintptr_t*>(r.game + 0xb87ff8) == r.engine + 0xad740 &&
        *reinterpret_cast<uintptr_t*>(r.game + sites[LoadEnd].target) == r.engine + 0x6d940 &&
        *reinterpret_cast<uintptr_t*>(r.game + sites[CrtHeap].target) == r.core + 0x394c0 &&
        *reinterpret_cast<uintptr_t*>(r.game + sites[VmReport].target) == r.core + 0x398e0 &&
        *reinterpret_cast<uintptr_t*>(r.game + sites[HeapReport].target) == r.core + 0x35170 &&
        *reinterpret_cast<uintptr_t*>(r.game + sites[Update].target) == r.engine + 0x78bc0 &&
        *reinterpret_cast<FARPROC*>(r.game + sites[Wait].target) ==
            GetProcAddress(GetModuleHandleW(L"kernel32.dll"), "Sleep");
}
} // namespace

extern "C" __declspec(dllexport) DWORD WINAPI InitializeQuickload(const quickload::InitRequest* request) {
    if (!request || !valid(*request) || claimed.exchange(true)) return 0;
    game = request->game;
    engine = request->engine;
    device = request->engine + 0x14b4e0;
    decoder = request->core + 0x23400;
    owner = request->thread;
    auto lua = GetModuleHandleW(L"xrLua.dll");
    if (request->lua != reinterpret_cast<uintptr_t>(lua) ||
        !shadow::api.init(lua,original<shadow::Compile>(CompileScript))) return 0;
    if (request->renderer) {
        texture::nativeLoad = reinterpret_cast<texture::LoadFn>(request->renderer + 0x35270);
        texture::nativeCopy = reinterpret_cast<texture::CopyFn>(request->renderer + sites[Copy].target);
        texture::nativeDecode = *reinterpret_cast<texture::DecodeFn*>(request->renderer + sites[Decode].target);
        const auto n = GetModuleFileNameW(nullptr, texture::root, _countof(texture::root));
        auto* bin = n && n < _countof(texture::root) ? std::wcsrchr(texture::root, L'\\') : nullptr;
        if (bin) *bin = 0;
        auto* parent = bin ? std::wcsrchr(texture::root, L'\\') : nullptr;
        if (parent && !_wcsicmp(parent, L"\\bin")) *parent = 0;
        else texture::root[0] = 0;
    }
    void* hooks[Count] = {
        reinterpret_cast<void*>(&remove_objects), reinterpret_cast<void*>(&update),
        reinterpret_cast<void*>(&unregister_restrictor), reinterpret_cast<void*>(&join<JoinOut>),
        reinterpret_cast<void*>(&join<JoinIn>), reinterpret_cast<void*>(&wait_pass),
        reinterpret_cast<void*>(&restart), reinterpret_cast<void*>(&reconstruct),
        reinterpret_cast<void*>(&lower), reinterpret_cast<void*>(&resource),
        reinterpret_cast<void*>(&specific), reinterpret_cast<void*>(&maximum),
        reinterpret_cast<void*>(&character_id), reinterpret_cast<void*>(&events),
        reinterpret_cast<void*>(&disconnect), reinterpret_cast<void*>(&border<Partial>),
        reinterpret_cast<void*>(&border<Full>), reinterpret_cast<void*>(&load_end),
        reinterpret_cast<void*>(&heap_usage<CrtHeap>), reinterpret_cast<void*>(&heap_usage<ProcessHeap>),
        reinterpret_cast<void*>(&vm_report), reinterpret_cast<void*>(&heap_report),
        reinterpret_cast<void*>(&register_object), reinterpret_cast<void*>(&shadow::compile),
        reinterpret_cast<void*>(&read_script),
        reinterpret_cast<void*>(&census<PhaseUsage>), reinterpret_cast<void*>(&census_message),
        reinterpret_cast<void*>(&census<EndUsage>), reinterpret_cast<void*>(&census_message),
        reinterpret_cast<void*>(&census<FinalUsage>), reinterpret_cast<void*>(&census_message),
        reinterpret_cast<void*>(&load_begin), reinterpret_cast<void*>(&texture::load),
        reinterpret_cast<void*>(&texture::decode), reinterpret_cast<void*>(&texture::copy)
    };
    // Both entry points stay inert until every downstream hook is ready.
    for (size_t i = request->renderer ? Count : LoadBegin; i-- > 0;)
        InterlockedExchangePointer(reinterpret_cast<void* volatile*>(request->slots[i]), hooks[i]);
    return initialized;
}
