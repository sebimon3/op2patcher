#include "source_movement.h"
#include "source_movement_diagnostics.h"

#include <algorithm>
#include <atomic>
#include <cstring>
#include <optional>
#include <utility>

namespace {
using namespace sourcemovement;

constexpr unsigned playerRva = 0xd453c0, worldRva = 0xd44a50;
constexpr unsigned actorTable = 0xbd7cc0, characterTable = 0xc389b8;
constexpr unsigned gameTypeRva = 0x14ad44, levelRva = 0x14b3b0, deviceRva = 0x14b4e0;
constexpr unsigned disabledRva = 0xd43a0f, inputRva = 0x14b388;

uintptr_t engineBase;
std::atomic<uintptr_t> gameBase{0};
#if defined(OP2_SOURCE_HOP_DIAGNOSTICS) || defined(OP2_SOURCE_MOVEMENT_FIXTURE)
constexpr bool tracing = true;
bool observationOnly;
#else
constexpr bool tracing = false;
constexpr bool observationOnly = false;
#endif
uint32_t activeFeatures;
float activeAirAcceleration = airAcceleration;
std::atomic_flag initializing = ATOMIC_FLAG_INIT;

struct Vector {
    float x, y, z;
};

struct OdeMass {
    float mass;
    float center[4];
    float inertia[12];
};
static_assert(sizeof(OdeMass) == 68);

template<typename T>
T read(uintptr_t base, unsigned offset) {
    T value;
    std::memcpy(&value, reinterpret_cast<const void*>(base + offset), sizeof(T));
    return value;
}

template<typename T>
void write(uintptr_t base, unsigned offset, const T& value) {
    std::memcpy(reinterpret_cast<void*>(base + offset), &value, sizeof(value));
}

template<typename Fn>
Fn function(uintptr_t base, unsigned offset) {
    return reinterpret_cast<Fn>(base + offset);
}

struct Player {
    uintptr_t actor = 0, movement = 0, character = 0, level = 0;
    explicit operator bool() const { return character != 0; }
};

enum ActorState : unsigned {
    Crouching = 0x10,
    Jumping = 0x80,
    SoftLanding = 0x200,
    HardLanding = 0x400,
    Climbing = 0x800,
};

Player local_player(uintptr_t game, uintptr_t expectedActor, uintptr_t expectedCharacter, PlayerGuard& guard) {
    if (read<int>(engineBase, gameTypeRva) != 1 || read<uint8_t>(game, disabledRva)) {
        guard = PlayerGuard::GameModeOrDisabled;
        return {};
    }
    const auto actor = read<uintptr_t>(game, playerRva);
    const auto level = read<uintptr_t>(engineBase, levelRva);
    if (!actor || (expectedActor && actor != expectedActor) || !level ||
        read<uintptr_t>(actor, 0) != game + actorTable || read<uintptr_t>(level, 0x30) != actor ||
        read<uintptr_t>(level, 0x38) != actor) {
        guard = PlayerGuard::ActorIdentity;
        return {};
    }
    const auto support = read<uintptr_t>(actor, 0x570);
    const auto movement = support ? read<uintptr_t>(support, 0x100) : 0;
    const auto character = movement ? read<uintptr_t>(movement, 0x28) : 0;
    if (!character || (expectedCharacter && character != expectedCharacter) ||
        read<uintptr_t>(character, 0) != game + characterTable) {
        guard = PlayerGuard::CharacterIdentity;
        return {};
    }
    return {actor, movement, character, level};
}

Player controlled_player(uintptr_t game, uintptr_t expectedActor = 0, uintptr_t expectedCharacter = 0,
                         PlayerGuard* failedGuard = nullptr) {
    PlayerGuard identityGuard{};
    const auto player = local_player(game, expectedActor, expectedCharacter, identityGuard);
    const auto reject = [failedGuard](PlayerGuard reason) {
        if (failedGuard) *failedGuard = reason;
        return Player{};
    };
    if (!player) return reject(identityGuard);
    const auto condition = read<uintptr_t>(player.actor, 0x278);
    const auto state = read<unsigned>(player.actor, 0x84c);
    if (!condition || !(read<float>(condition, 8) > 0)) return reject(PlayerGuard::ActorCondition);
    if (state & (Crouching | Climbing | HardLanding)) return reject(PlayerGuard::ActorState);
    if (read<uintptr_t>(player.actor, 0x720) || read<uintptr_t>(player.actor, 0xc18) ||
        read<uint8_t>(player.actor, 0x880)) return reject(PlayerGuard::ActorBlocked);

    using Paused = int(*)(uintptr_t);
    using Effector = uintptr_t(*)(uintptr_t, int);
    if (overlay_blocks_movement() || function<Paused>(engineBase, 0xad8a0)(engineBase + deviceRva))
        return reject(PlayerGuard::OverlayOrPaused);
    DWORD pid = 0;
    const auto foreground = GetForegroundWindow();
    if (!foreground || foreground != read<HWND>(engineBase, 0x14b5d0) ||
        !GetWindowThreadProcessId(foreground, &pid) || pid != GetCurrentProcessId())
        return reject(PlayerGuard::Foreground);
    const auto manager = read<uintptr_t>(player.level, 0x60);
    if (!manager || function<Effector>(engineBase, 0x89600)(manager, 0)) return reject(PlayerGuard::CameraEffector);
    const auto input = read<uintptr_t>(engineBase, inputRva);
    if (!input) return reject(PlayerGuard::InputReceiver);
    const auto begin = read<uintptr_t>(input, 0x468);
    const auto end = read<uintptr_t>(input, 0x470);
    if (!begin || end <= begin || end - begin > 1024 ||
        read<uintptr_t>(end - sizeof(uintptr_t), 0) != player.level + 0x10)
        return reject(PlayerGuard::InputReceiver);
    const auto hud = read<uintptr_t>(player.level, 0x1f8);
    const auto ui = hud && read<uintptr_t>(hud, 0) == game + 0xc51ad0 ? read<uintptr_t>(hud, 0x18) : 0;
    if (!ui || read<uintptr_t>(ui, 0x18) != read<uintptr_t>(ui, 0x20)) return reject(PlayerGuard::HudDialog);
    return player;
}

bool clear_air(uintptr_t character) {
    // ODE contacts have already been collected for this step. Leave both
    // wall/ground forces and terrain-specific climb/impulse logic alone.
    constexpr unsigned contactFlags[]{0x414, 0x418, 0x41a, 0x41c, 0x41d, 0x41e, 0x430, 0x431};
    for (const auto offset : contactFlags)
        if (read<uint8_t>(character, offset)) return false;
    return read<uint8_t>(character, 0x421) && read<uint8_t>(character, 0x428) &&
        read<uint8_t>(character, 0x42a) && read<int>(character, 0x1e8) == 6;
}

using GetVector = const Vector*(*)(uintptr_t);
using GetMass = void(*)(uintptr_t, OdeMass*);
using GetData = uintptr_t(*)(uintptr_t);

template<typename Fn>
Fn ode_import(uintptr_t game, HMODULE ode, unsigned rva, const char* name) {
    const auto resolved = read<uintptr_t>(game, rva);
    return resolved && resolved == reinterpret_cast<uintptr_t>(GetProcAddress(ode, name)) ?
        reinterpret_cast<Fn>(resolved) : nullptr;
}

struct OdeApi {
    GetVector velocity = nullptr, position = nullptr;
    GetMass mass = nullptr;
    GetData data = nullptr;

    bool resolve(uintptr_t game) {
        const auto ode = GetModuleHandleW(L"ODE.dll");
        if (!ode) return false;
        velocity = ode_import<GetVector>(game, ode, 0xb874c8, "dBodyGetLinearVel");
        position = ode_import<GetVector>(game, ode, 0xb87520, "dBodyGetPosition");
        mass = ode_import<GetMass>(game, ode, 0xb874d8, "dBodyGetMass");
        data = ode_import<GetData>(game, ode, 0xb87450, "dBodyGetData");
        return ready();
    }

    bool ready() const { return velocity && position && mass && data; }
};

void apply_acceleration(uintptr_t character, float step);
void sample_landing(uintptr_t game, uintptr_t character, float dt);

} // namespace

extern "C" {
#if defined(OP2_SOURCE_HOP_DIAGNOSTICS) || defined(OP2_SOURCE_MOVEMENT_FIXTURE)
__declspec(dllexport) sourcemovement::Trace SourceMovementTrace{};
__declspec(dllexport) sourcemovement::HopTrace SourceHopTrace{};
#define COUNT_HOP(counter) InterlockedIncrement64(&SourceHopTrace.counter)
#else
#define COUNT_HOP(counter) ((void)0)
#endif
#ifdef OP2_SOURCE_HOP_DIAGNOSTICS
__declspec(dllexport) sourcemovement::HopDiagnostics SourceHopDiagnostics{};
#endif
}

namespace {

GetVector ode_velocity(uintptr_t game) {
    const auto ode = GetModuleHandleW(L"ODE.dll");
    return ode ? ode_import<GetVector>(game, ode, 0xb874c8, "dBodyGetLinearVel") : nullptr;
}

struct MeshQueryResult {
    std::array<float, 9> vertices;
    uint32_t surface;
    int32_t triangle;
};
static_assert(sizeof(MeshQueryResult) == 44 && offsetof(MeshQueryResult, triangle) == 0x28);

#ifdef OP2_SOURCE_HOP_DIAGNOSTICS
struct MeshSample {
    uintptr_t actor = 0, character = 0, body = 0, world = 0;
    uint64_t step = 0;
    MeshHit hit{};
};
thread_local MeshSample meshSample;
#endif

bool finite_vector(const Vector& value) {
    return std::isfinite(value.x) && std::isfinite(value.y) && std::isfinite(value.z);
}

struct ContactPair {
    uintptr_t terrain, wheel, character;
    struct Candidate {
        uintptr_t geometry = 0;
        Vector point{}, normal{};
        SupportTriangle triangle{};
    };
    std::array<Candidate, 32> candidates{};
    size_t count = 0;
};
thread_local ContactPair* contactPair = nullptr;

struct SupportSample {
    uintptr_t actor = 0, character = 0, body = 0, world = 0;
    uint64_t step = 0;
    Vector point{}, normal{};
    SupportTriangle triangle{};
};
thread_local SupportSample supportSample;

struct SupportProgress {
    uintptr_t character = 0, world = 0;
    uint64_t step = 0;
    uint32_t flags = 0;
};
thread_local SupportProgress supportProgress;

void mark_support(uintptr_t game, uintptr_t character, uint32_t flag) {
    const auto world = read<uintptr_t>(game, worldRva);
    if (!world) return;
    const auto step = read<uint64_t>(world, 0xd0);
    if (supportProgress.character != character || supportProgress.world != world || supportProgress.step != step)
        supportProgress = {character, world, step, 0};
    supportProgress.flags |= flag;
}

bool same_vector(const Vector& a, const Vector& b) {
    return a.x == b.x && a.y == b.y && a.z == b.z;
}

bool selected_support_matches(const SupportSample& support, const Player& player,
                              uintptr_t body, uintptr_t world, uint64_t step) {
    const auto character = player.character;
    return support.actor == player.actor && support.character == character && support.body == body &&
        support.world == world && support.step == step && read<uint8_t>(character, 0x41c) &&
        same_vector(support.point, read<Vector>(character, 0x3c8)) &&
        same_vector(support.normal, read<Vector>(character, 0x388));
}

Vector reverse_normal(const Vector& value) {
    return {-value.x, -value.y, -value.z};
}

void record_sphere_contact(uintptr_t game, uintptr_t wheel, uintptr_t terrain, uintptr_t geometry,
                           uintptr_t triangle, int hits) {
    auto* pair = contactPair;
    if (!pair || wheel != pair->wheel || terrain != pair->terrain) return;
#ifdef OP2_SOURCE_HOP_DIAGNOSTICS
    mark_support(game, pair->character, supportProducerSeen);
#endif
    // Replace any prior entry for this output address, even when the new
    // result cannot be attributed. Failed native tests leave the slot unused.
    if (hits != 1 || !geometry) return;
    auto end = pair->candidates.begin() + pair->count;
    auto entry = std::find_if(pair->candidates.begin(), end,
                              [geometry](const auto& value) { return value.geometry == geometry; });
    if (entry == end) {
        if (pair->count == pair->candidates.size()) return;
        ++pair->count;
    }
    *entry = {};
    if (!triangle || read<uintptr_t>(geometry, 0x28) != terrain ||
        read<uintptr_t>(geometry, 0x30) != wheel) return;
    // Both the mesh probe and the sphere collider index this same CDB array.
    const auto levelGlobal = read<uintptr_t>(game, 0xb88418);
    const auto level = levelGlobal ? read<uintptr_t>(levelGlobal, 0) : 0;
    const auto triangles = level ? read<uintptr_t>(level, 0x158) : 0;
    if (!triangles || triangle < triangles || (triangle - triangles) % 16 ||
        (triangle - triangles) / 16 > INT32_MAX) return;
    const auto depth = read<float>(geometry, 0x20);
    const auto point = read<Vector>(geometry, 0);
    const auto normal = read<Vector>(geometry, 0x10);
    if (!std::isfinite(depth) || depth < 0 || !finite_vector(point) || !finite_vector(normal)) return;
    *entry = {geometry, point, normal,
              {static_cast<int32_t>((triangle - triangles) / 16), read<uint32_t>(triangle, 0xc), depth, depth}};
#ifdef OP2_SOURCE_HOP_DIAGNOSTICS
    mark_support(game, pair->character, supportGenerated);
#endif
}

void record_support_contact(const Player& player, uintptr_t game, uintptr_t contactRecord,
                            bool hadGround, const Vector& oldNormal, const Vector& oldPoint) {
    const auto character = player.character;
    if (!read<uint8_t>(character, 0x41c)) return;
    const auto point = read<Vector>(character, 0x3c8);
    const auto normal = read<Vector>(character, 0x388);
    // Native replacement requires a strictly better upward normal once a
    // candidate exists, so equal before/after means the previous source won.
    if (hadGround && same_vector(normal, oldNormal) && same_vector(point, oldPoint)) return;
    supportSample = {};
#ifdef OP2_SOURCE_HOP_DIAGNOSTICS
    mark_support(game, character, supportSelected);
#endif

    auto* pair = contactPair;
    if (!pair || pair->character != character) return;
    const auto first = read<uintptr_t>(contactRecord, 0x58), second = read<uintptr_t>(contactRecord, 0x60);
    const bool swapped = first == pair->wheel && second == pair->terrain;
    if (!swapped && (first != pair->terrain || second != pair->wheel)) return;
    const auto geometry = contactRecord + 0x30;
    const auto end = pair->candidates.begin() + pair->count;
    const auto entry = std::find_if(pair->candidates.begin(), end,
        [geometry](const auto& value) { return value.geometry == geometry; });
    if (entry == end) return;
    const auto source = std::exchange(*entry, {});
    const auto rawNormal = read<Vector>(geometry, 0x10);
    const auto depth = read<float>(geometry, 0x20);
    // ODE reverses the output normal when it swaps the geometry pair.
    // X-Ray then orients it towards the character for its ground cache.
    if (!same_vector(source.point, point) || !same_vector(source.point, read<Vector>(geometry, 0)) ||
        !same_vector(rawNormal, swapped ? reverse_normal(source.normal) : source.normal) ||
        !same_vector(normal, reverse_normal(source.normal)) || !std::isfinite(depth)) return;
    const auto world = read<uintptr_t>(game, worldRva);
    const auto body = read<uintptr_t>(character, 0x170);
    if (!world || !body) return;
    supportSample = {player.actor, character, body, world, read<uint64_t>(world, 0xd0),
                     point, normal, source.triangle};
    supportSample.triangle.selectedDepth = depth;
#ifdef OP2_SOURCE_HOP_DIAGNOSTICS
    mark_support(game, character, supportJoined);
#endif
}

#ifdef OP2_SOURCE_HOP_DIAGNOSTICS
void record_mesh_hit(uintptr_t game, uintptr_t character, MeshProbe probe, int32_t triangle,
                     const MeshQueryResult& result, const Vector& center, const Vector& side,
                     const Vector& forward, const Vector& halfExtents) {
    PlayerGuard guard{};
    const auto player = local_player(game, 0, character, guard);
    if (!player || triangle < 0 || result.triangle != triangle ||
        !finite_vector(center) || !finite_vector(side) ||
        !finite_vector(forward) || !finite_vector(halfExtents)) return;
    for (const float coordinate : result.vertices)
        if (!std::isfinite(coordinate)) return;
    const auto world = read<uintptr_t>(game, worldRva);
    const auto body = read<uintptr_t>(character, 0x170);
    if (!world || !body) return;
    meshSample = {player.actor, character, body, world, read<uint64_t>(world, 0xd0),
        {probe, triangle, result.surface, result.vertices, {center.x, center.y, center.z},
         {side.x, side.y, side.z}, {forward.x, forward.y, forward.z},
         {halfExtents.x, halfExtents.y, halfExtents.z}}};
}

void record_vector(HopDiagnosticRow& row, std::array<float, 3>& slot, const Vector* value, uint32_t bit) {
    if (!value || !finite_vector(*value)) return;
    slot = {value->x, value->y, value->z};
    row.flags |= bit;
}

void record_contact(HopDiagnosticRow& row, uintptr_t character, unsigned validOffset,
                    unsigned normalOffset, unsigned pointOffset, uint32_t bit,
                    std::array<float, 3>& normalSlot, std::array<float, 3>& pointSlot) {
    if (!read<uint8_t>(character, validOffset)) return;
    const auto normal = read<Vector>(character, normalOffset);
    const auto point = read<Vector>(character, pointOffset);
    if (!finite_vector(normal) || !finite_vector(point)) return;
    record_vector(row, normalSlot, &normal, bit);
    record_vector(row, pointSlot, &point, bit);
}

void record_hop(HopDiagnosticRow& event, const Player& player, const Vector* velocity) {
    if (player) {
        event.actorState = read<unsigned>(player.actor, 0x84c);
        event.elevatorMode = read<int>(player.character, 0x1e8);
        for (unsigned i = 0; i < std::size(hopContactOffsets); ++i)
            if (read<uint8_t>(player.character, hopContactOffsets[i])) event.flags |= 1u << i;
        if (event.event == HopEvent::Physics) {
            event.movementCategory = read<int32_t>(player.movement, 0x4c);
            event.contactCount = read<uint32_t>(player.character, 0x424);
            event.jumpLatch = read<uint32_t>(player.actor, 0x850);
            const auto cooldown = read<float>(player.actor, 0x6f4);
            if (std::isfinite(cooldown)) {
                event.jumpCooldown = cooldown;
                event.flags |= cooldownValid;
            }
            record_contact(event, player.character, 0x41c, 0x388, 0x3c8, groundContactValid,
                           event.groundNormal, event.groundPoint);
            record_contact(event, player.character, 0x41d, 0x378, 0x3b8, opposingContactValid,
                           event.opposingNormal, event.opposingPoint);
        }
    }
    record_vector(event, event.before, velocity, beforeVelocityValid);

    // Queueing runs in actor update; takeoff and motion run during physics.
    // Serialize the short publication only, never native calls or snapshots.
    static SRWLOCK lock = SRWLOCK_INIT;
    AcquireSRWLockExclusive(&lock);
    auto& trace = SourceHopDiagnostics;
    const auto ticket = InterlockedCompareExchange64(&trace.cursor, 0, 0) + 1;
    auto& row = trace.rows[(ticket - 1) % hopDiagCapacity];
    InterlockedExchange64(&row.stamp, 0);
    constexpr auto offset = offsetof(HopDiagnosticRow, step);
    std::memcpy(reinterpret_cast<char*>(&row) + offset,
                reinterpret_cast<const char*>(&event) + offset, sizeof(row) - offset);
    InterlockedExchange64(&row.stamp, ticket);
    InterlockedExchange64(&trace.cursor, ticket);
    ReleaseSRWLockExclusive(&lock);
}

void record_motion(uintptr_t game, uintptr_t character, float step) {
    if (!(activeFeatures & BunnyHopping) || !(step >= 0.001f && step <= 0.05f)) return;
    PlayerGuard guard{};
    const auto player = local_player(game, 0, character, guard);
    if (!player) return;
    const auto world = read<uintptr_t>(game, worldRva);
    const auto body = read<uintptr_t>(character, 0x170);
    if (!world || !body) return;
    // Sample at the existing physics call, including contact and no-input
    // steps that are deliberately absent from the air-steering trace.
    const auto velocity = ode_velocity(game);
    HopDiagnosticRow row{};
    row.step = read<uint64_t>(world, 0xd0);
    row.body = body;
    row.event = HopEvent::Physics;
    row.dt = step;
    const auto mesh = std::exchange(meshSample, {});
    if (mesh.actor == player.actor && mesh.character == character && mesh.body == body &&
        mesh.world == world && mesh.step == row.step)
        row.mesh = mesh.hit;
    const auto support = std::exchange(supportSample, {});
    if (supportProgress.character == character && supportProgress.world == world && supportProgress.step == row.step)
        row.flags |= supportProgress.flags;
    if (selected_support_matches(support, player, body, world, row.step)) row.support = support.triangle;
    record_hop(row, player, velocity ? velocity(body) : nullptr);
}

#endif

#if defined(OP2_SOURCE_HOP_DIAGNOSTICS) || defined(OP2_SOURCE_MOVEMENT_FIXTURE)
void record(uint64_t stepNumber, uintptr_t body, float step, const Vector& position,
            const Vector& velocity, Planar wish, Planar nativeDelta, Planar delta,
            bool applied, bool nativeJump) {
    auto& trace = SourceMovementTrace;
    const auto ticket = InterlockedCompareExchange64(&trace.cursor, 0, 0) + 1;
    auto& row = trace.rows[(ticket - 1) % traceCapacity];
    InterlockedExchange64(&row.stamp, 0);
    row.stepNumber = stepNumber;
    row.body = body;
    row.step = step;
    row.verticalVelocity = velocity.y;
    row.position = {position.x, position.z};
    row.velocity = {velocity.x, velocity.z};
    row.wish = wish;
    row.nativeDelta = nativeDelta;
    row.computedDelta = delta;
    row.applied = applied;
    row.nativeJump = nativeJump;
    InterlockedExchange64(&row.stamp, ticket);
    InterlockedExchange64(&trace.cursor, ticket);
}
#endif

void apply_acceleration(uintptr_t character, float step) {
    const auto game = gameBase.load(std::memory_order_acquire);
    function<void(*)(uintptr_t)>(game, applyAccelerationRva)(character);
#ifdef OP2_SOURCE_HOP_DIAGNOSTICS
    record_motion(game, character, step);
#else
    if (supportSample.character == character) supportSample = {};
#endif
    if (!(step >= 0.001f && step <= 0.05f)) return;
    if (!observationOnly && (activeFeatures & BunnyHopping)) sample_landing(game, character, step);
    if (!(activeFeatures & AirStrafing) || !clear_air(character)) return;
    const auto player = controlled_player(game, 0, character);
    if (!player) return;
    const auto actorState = read<unsigned>(player.actor, 0x84c);
    const bool takingOff = !observationOnly && (activeFeatures & BunnyHopping) && (actorState & Jumping);
    if (!(actorState & 0xf) || ((actorState & SoftLanding) && !takingOff)) return;
    const auto world = read<uintptr_t>(game, worldRva);
    const auto body = read<uintptr_t>(character, 0x170);
    if (!world || !body) return;

    // Only the simulation thread that first sees verified local player
    // movement may publish rows or change forces.
    static std::atomic<DWORD> simulationThread{0};
    const auto self = GetCurrentThreadId();
    DWORD expected = 0;
    if (!simulationThread.compare_exchange_strong(expected, self) && expected != self) return;

    static OdeApi ode;
    if ((!ode.ready() && !ode.resolve(game)) || ode.data(body)) return;
    const auto velocity = ode.velocity(body);
    const auto position = ode.position(body);
    if (!velocity || !position) return;
    OdeMass mass{};
    ode.mass(body, &mass);

    // Keep already scaled native wishes, including around takeoff. The
    // airborne actor branch instead supplies a direction with no speed.
    const auto input = read<Vector>(character, 0x360);
    if (input.y != 0.0f || !(mass.mass > 0.0f) || !std::isfinite(mass.mass)) return;
    constexpr int nativeAirborne = 2; // The actor controller skips ground scaling in this category.
    const auto wish = air_wish({input.x, input.z}, read<int>(player.movement, 0x4c) == nativeAirborne);
    const auto wishSpeed = std::hypot(wish.x, wish.z);
    const auto force = read<Vector>(character, 0x350);
    if (!(wishSpeed > 0.01f) || !std::isfinite(wishSpeed) ||
        !std::isfinite(force.x) || !std::isfinite(force.z) ||
        !std::isfinite(velocity->x) || !std::isfinite(velocity->z)) return;
    const auto delta = air_delta({velocity->x, velocity->z}, wish, step, airCap, activeAirAcceleration);
    const auto forcePerVelocity = mass.mass / step;
    const Planar replacement{delta.x * forcePerVelocity, delta.z * forcePerVelocity};
    if (!std::isfinite(replacement.x) || !std::isfinite(replacement.z)) return;
    if (!observationOnly) {
        // The native caller adds this force to ODE before solving. Keep Y
        // and any other accumulated forces, and never write position/velocity.
        write(character, 0x350, replacement.x);
        write(character, 0x358, replacement.z);
    }
#if defined(OP2_SOURCE_HOP_DIAGNOSTICS) || defined(OP2_SOURCE_MOVEMENT_FIXTURE)
    const Planar nativeDelta{force.x / forcePerVelocity, force.z / forcePerVelocity};
    record(read<uint64_t>(world, 0xd0), body, step, *position, *velocity, wish, nativeDelta, delta,
           !observationOnly, read<uint8_t>(character, 0x42f) != 0);
#endif
}

constexpr unsigned jumpTimer = 0x6f4, jumpLatch = 0x850, jumpPending = 0x42e;
constexpr unsigned contact = 0x414, previousContact = 0x415, newContact = 0x417;
constexpr unsigned groundCandidate = 0x41c, wallCandidate = 0x41d;
constexpr unsigned groundNormalY = 0x38c, wallNormalY = 0x37c;
constexpr unsigned rawAirborne = 0x42a, cachedEnvironment = 0x4c;
constexpr float minimumFloorNormalY = 0.70710677f;

bool ordinary_hop_body(uintptr_t character, bool priorFloorProbe = false) {
    return read<int>(character, 0x1e8) == 6 && (priorFloorProbe || !read<uint8_t>(character, 0x430)) &&
        !read<uint8_t>(character, 0x431) && !read<uint8_t>(character, 0x418) &&
        !read<uint8_t>(character, 0x419) && !read<uint8_t>(character, 0x41e) &&
        !read<uint8_t>(character, 0x41f) && !read<uint8_t>(character, 0x422);
}

bool walkable_normal(float y) {
    return y > minimumFloorNormalY && y <= 1.001f;
}

bool walkable_contact(uintptr_t character) {
    // Both native candidate flags can be set by the same floor. However,
    // a steep opposing candidate can coexist with a walkable ground normal.
    return read<uint8_t>(character, contact) && read<uint8_t>(character, groundCandidate) &&
        walkable_normal(read<float>(character, groundNormalY)) &&
        (!read<uint8_t>(character, wallCandidate) || walkable_normal(read<float>(character, wallNormalY)));
}

bool takeoff_surface(uintptr_t character) {
    return ordinary_hop_body(character) &&
        (read<uint8_t>(character, contact) ? walkable_contact(character) :
         !read<uint8_t>(character, groundCandidate) && !read<uint8_t>(character, wallCandidate));
}

bool grounded(const Player& player) {
    // The contact flags for the just-completed step have partly been cleared
    // by PhDataUpdate. Use its saved contact and the native ground category;
    // category 1 is the wall/ladder state, not a second kind of floor.
    const auto character = player.character;
    return read<int>(player.movement, cachedEnvironment) == 0 && read<uint8_t>(character, previousContact) &&
        !read<uint8_t>(character, 0x421) && !read<uint8_t>(character, rawAirborne) &&
        walkable_normal(read<float>(character, groundNormalY)) && takeoff_surface(character);
}

uint8_t can_jump(uintptr_t actor) {
    const auto game = gameBase.load(std::memory_order_acquire);
    const auto native = function<uint8_t(*)(uintptr_t)>(game, canJumpRva);
    const auto player = controlled_player(game, actor);
    if (!player || !grounded(player)) return native(actor);
    if (read<uint8_t>(player.character, jumpPending)) return observationOnly ? native(actor) : 0;
    const auto timer = read<float>(actor, jumpTimer);
    const auto latch = read<uint32_t>(actor, jumpLatch);
    const bool mayRearm = !observationOnly && std::isfinite(timer) && timer <= 0.30f &&
        (!latch || (activeFeatures & HoldToHop));
    if (!mayRearm || (timer <= 0 && !latch)) {
        const auto result = native(actor);
        if (result) COUNT_HOP(nativeGateAllowed);
        return result;
    }

    // This verified call site already requires the bound jump action. Leave
    // the actor's real button latch unchanged outside the native gate call.
    // The native branch after it still applies equipment and condition costs.
    write(actor, jumpTimer, 0.0f);
    write(actor, jumpLatch, uint32_t{0});
    const auto result = native(actor);
    write(actor, jumpTimer, timer);
    write(actor, jumpLatch, latch);
    if (result) COUNT_HOP(acceptedWithRearm);
    return result;
}

enum class JumpStage { None, Queued, Carrying };
struct Flight {
    uintptr_t actor = 0, character = 0, body = 0, world = 0;
    uint64_t step = 0;
    JumpStage stage = JumpStage::None;
    Planar landingVelocity{};
    bool delayedLanding = false;
    bool filteredSourceLanding = false;
};

struct LandingSample {
    uintptr_t actor = 0, character = 0, body = 0, world = 0;
    uint64_t step = 0, lastFloorStep = 0;
    Planar velocity{};
    double floorAge = 0;
    bool delayedGroundRefresh = false;
    std::optional<uint64_t> groundRefreshStep;
    bool filteredSourceLanding = false;
};

SRWLOCK flightLock = SRWLOCK_INIT;
Flight flight;
LandingSample landing;

Flight current_flight(uintptr_t body, bool consume = false) {
    AcquireSRWLockExclusive(&flightLock);
    const auto result = flight.body == body ? flight : Flight{};
    if (consume && result.stage != JumpStage::None) flight = {};
    ReleaseSRWLockExclusive(&flightLock);
    return result;
}

void publish_flight(const Flight& next) {
    AcquireSRWLockExclusive(&flightLock);
    flight = next;
    ReleaseSRWLockExclusive(&flightLock);
}

bool recent(uint64_t step, uint64_t oldStep, uint64_t maxSteps) {
    return step >= oldStep && step - oldStep <= maxSteps;
}

constexpr uint64_t landingGraceSteps = 3;
constexpr double landingGraceSeconds = 0.030;
constexpr uint64_t delayedGraceSteps = 8;
constexpr double delayedGraceSeconds = 0.080;
constexpr double landingTimeTolerance = 0.000000005; // Float step durations at the time boundaries.

bool ordinary_landing_window(const LandingSample& sample, uint64_t step, double age) {
    return recent(step, sample.step, landingGraceSteps) && age <= landingGraceSeconds + landingTimeTolerance;
}

bool landing_window_open(const LandingSample& sample, uint64_t step, double age) {
    if (ordinary_landing_window(sample, step, age)) return true;
    return sample.delayedGroundRefresh && recent(step, sample.step, delayedGraceSteps) &&
        age <= delayedGraceSeconds + landingTimeTolerance &&
        (!sample.groundRefreshStep || recent(step, *sample.groundRefreshStep, 1));
}

// Called with flightLock held. A later floor sample cannot bridge a step
// that was missing, blocked, or classified as an unsafe contact.
bool next_floor_step(uintptr_t character, uintptr_t body, uintptr_t world, uint64_t step, float dt) {
    return landing.character == character && landing.body == body && landing.world == world &&
        step > landing.lastFloorStep && step - landing.lastFloorStep == 1 &&
        landing_window_open(landing, step, landing.floorAge + dt);
}

bool body_without_contact_effector(uintptr_t game, uintptr_t body) {
    const auto ode = GetModuleHandleW(L"ODE.dll");
    const auto data = ode ? ode_import<GetData>(game, ode, 0xb87450, "dBodyGetData") : nullptr;
    return data && !data(body);
}

std::optional<Planar> descending_approach(uintptr_t game, uintptr_t body) {
    const auto getVelocity = ode_velocity(game);
    const auto velocity = getVelocity ? getVelocity(body) : nullptr;
    if (!velocity || !(velocity->y <= -0.5f) || !std::isfinite(velocity->y)) return {};
    const auto speed = std::hypot(velocity->x, velocity->z);
    // Bound the recovered sample to normal gameplay velocities.
    if (!(speed >= 0.5f && speed <= 24.0f)) return {};
    return Planar{velocity->x, velocity->z};
}

void sample_landing(uintptr_t game, uintptr_t character, float dt) {
    // This callback runs after contact classification and before the solver
    // can remove horizontal velocity.
    if (read<uint8_t>(character, jumpPending) || !walkable_contact(character) ||
        !ordinary_hop_body(character)) return;
    const auto world = read<uintptr_t>(game, worldRva);
    const auto body = read<uintptr_t>(character, 0x170);
    if (!world || !body) return;
    const auto step = read<uint64_t>(world, 0xd0);
    const bool hadContact = read<uint8_t>(character, previousContact) != 0;
    const bool arriving = !hadContact && read<uint8_t>(character, newContact);
    if (!arriving) {
        if (!hadContact) return;
        AcquireSRWLockShared(&flightLock);
        const bool nextFloorStep = next_floor_step(character, body, world, step, dt);
        ReleaseSRWLockShared(&flightLock);
        if (!nextFloorStep) return;
    }

    const auto player = controlled_player(game, 0, character);
    if (!player || !body_without_contact_effector(game, body)) return;
    if (!arriving) {
        // Keep the original approach velocity while verifying each floor step.
        AcquireSRWLockExclusive(&flightLock);
        if (landing.actor == player.actor && next_floor_step(character, body, world, step, dt)) {
            if (landing.delayedGroundRefresh) {
                const auto environment = read<int>(player.movement, cachedEnvironment);
                if (read<uint8_t>(character, rawAirborne) ||
                    (environment != 0 && (environment != 2 || landing.groundRefreshStep))) {
                    landing.delayedGroundRefresh = false;
                } else if (environment == 0 && !landing.groundRefreshStep) {
                    landing.groundRefreshStep = step;
                }
            }
            if (landing_window_open(landing, step, landing.floorAge + dt)) {
                landing.lastFloorStep = step;
                landing.floorAge += dt;
            }
        }
        ReleaseSRWLockExclusive(&flightLock);
        return;
    }

    const auto approach = descending_approach(game, body);
    if (!approach) return;

    AcquireSRWLockExclusive(&flightLock);
    if (landing.body != body || landing.world != world || landing.step != step) {
        // Physics can already report ground while the actor still sees
        // the airborne category from its previous scheduled update.
        const bool delayed = !read<uint8_t>(character, rawAirborne) &&
            read<int>(player.movement, cachedEnvironment) == 2;
        landing = {player.actor, character, body, world, step, step, *approach, 0, delayed, {}};
        const auto& progress = supportProgress;
        landing.filteredSourceLanding = progress.character == character && progress.world == world &&
            progress.step == step && (progress.flags & supportFloorFiltered);
    }
    ReleaseSRWLockExclusive(&flightLock);
}

void publish_queued(Flight next) {
    AcquireSRWLockExclusive(&flightLock);
    const auto sample = std::exchange(landing, {});
    if (sample.actor == next.actor && sample.character == next.character &&
        sample.body == next.body && sample.world == next.world && sample.lastFloorStep == next.step &&
        landing_window_open(sample, next.step, sample.floorAge)) {
        next.landingVelocity = sample.velocity;
        next.delayedLanding = !ordinary_landing_window(sample, next.step, sample.floorAge);
        next.filteredSourceLanding = sample.filteredSourceLanding;
    }
    flight = next;
    ReleaseSRWLockExclusive(&flightLock);
}

void queue_jump(uintptr_t character, const Vector* movementInput) {
    const auto game = gameBase.load(std::memory_order_acquire);
    const auto table = read<uintptr_t>(character, 0);
    const auto address = read<uintptr_t>(table, 0x1b0);
    using NativeJump = void(*)(uintptr_t, const Vector*);
    if (table != game + characterTable || address != game + actorJumpRva) {
        reinterpret_cast<NativeJump>(address)(character, movementInput);
        return;
    }
    const auto body = read<uintptr_t>(character, 0x170);
    const auto world = read<uintptr_t>(game, worldRva);
    const auto player = controlled_player(game, 0, character);
    const bool wasPending = read<uint8_t>(character, jumpPending) != 0;
    const bool eligible = !wasPending && body && world && player && grounded(player);
    reinterpret_cast<NativeJump>(address)(character, movementInput);
    if (eligible && read<uint8_t>(character, jumpPending)) {
        const auto step = read<uint64_t>(world, 0xd0);
        publish_queued({player.actor, character, body, world, step, JumpStage::Queued});
        COUNT_HOP(queued);
#ifdef OP2_SOURCE_HOP_DIAGNOSTICS
        const auto velocity = ode_velocity(game);
        HopDiagnosticRow row{};
        row.step = row.queuedStep = step;
        row.body = body;
        row.event = HopEvent::Queue;
        record_hop(row, player, velocity ? velocity(body) : nullptr);
#endif
    }
}

using Motion = void(*)(uintptr_t, float, float, float);

TakeoffResult check_takeoff(uintptr_t game, uintptr_t body, const Flight& candidate, uintptr_t world,
                            float lift, uint64_t& step, PlayerGuard& guard) {
    if (candidate.stage != JumpStage::Queued) return TakeoffResult::NoMatchingQueue;
    if (!world || world != candidate.world) return TakeoffResult::WorldChanged;
    step = read<uint64_t>(world, 0xd0);
    const auto player = controlled_player(game, candidate.actor, candidate.character, &guard);
    if (!player) return TakeoffResult::PlayerGuard;
    if (read<uintptr_t>(player.character, 0x170) != body) return TakeoffResult::BodyChanged;
    if (!recent(step, candidate.step, 2)) return TakeoffResult::StaleQueue;
    if (!takeoff_surface(player.character)) return TakeoffResult::NotOrdinary;
    if (!(lift > 0) || !std::isfinite(lift)) return TakeoffResult::InvalidLift;
    return TakeoffResult::Carried;
}

#ifdef OP2_SOURCE_HOP_DIAGNOSTICS
void record_takeoff(uintptr_t game, uintptr_t body, const Flight& candidate, uintptr_t world, uint64_t checkedStep,
                    TakeoffResult result, PlayerGuard guard, const Vector& native, const Vector& applied,
                    const Vector* before, bool restoredLanding) {
    PlayerGuard unused{};
    const auto local = local_player(game, 0, 0, unused);
    const auto player = local && read<uintptr_t>(local.character, 0x170) == body ? local : Player{};
    // A matched queue is already known to be ours. For unmatched calls only
    // record the currently identified local body, never another character.
    const bool queued = candidate.stage == JumpStage::Queued;
    if (!queued && !player) return;
    HopDiagnosticRow row{};
    if (world) row.step = queued && world == candidate.world ? checkedStep : read<uint64_t>(world, 0xd0);
    row.queuedStep = queued ? candidate.step : 0;
    row.body = body;
    row.event = HopEvent::Takeoff;
    row.result = result;
    row.playerGuard = guard;
    if (restoredLanding) {
        row.flags |= restoredLandingVelocity;
        if (candidate.delayedLanding) row.flags |= delayedGroundCarry;
    }
    record_vector(row, row.native, &native, nativeVelocityValid);
    record_vector(row, row.applied, &applied, appliedVelocityValid);
    const auto velocity = before || result == TakeoffResult::NoCurrentVelocity ? nullptr : ode_velocity(game);
    record_hop(row, player, velocity ? velocity(body) : before);
}
#endif

void apply_takeoff(uintptr_t body, float x, float y, float z) {
    const auto game = gameBase.load(std::memory_order_acquire);
    const auto setVelocity = read<Motion>(game, setVelocityImport);
    auto candidate = current_flight(body, true);
    const auto world = read<uintptr_t>(game, worldRva);
    PlayerGuard guard{};
    uint64_t step = 0;
    auto result = check_takeoff(game, body, candidate, world, y, step, guard);
    const Vector* before = nullptr;
    bool restoredLanding = false;
#ifdef OP2_SOURCE_HOP_DIAGNOSTICS
    const Vector native{x, y, z};
#endif
    if (result == TakeoffResult::Carried) {
        COUNT_HOP(takeoffs);
        const auto velocity = ode_velocity(game);
        before = velocity ? velocity(body) : nullptr;
        if (!observationOnly && before && std::isfinite(before->x) && std::isfinite(before->z)) {
            const auto saved = candidate.landingVelocity;
            restoredLanding = recent(step, candidate.step, 1) &&
                std::hypot(saved.x, saved.z) > std::hypot(before->x, before->z);
            x = restoredLanding ? saved.x : before->x;
            z = restoredLanding ? saved.z : before->z;
            auto carrying = candidate;
            carrying.step = step;
            carrying.stage = JumpStage::Carrying;
            carrying.landingVelocity = {};
            carrying.filteredSourceLanding = false;
            publish_flight(carrying);
            COUNT_HOP(carryApplied);
        } else {
            result = observationOnly ? TakeoffResult::ObservationOnly : TakeoffResult::NoCurrentVelocity;
        }
    }
#ifdef OP2_SOURCE_HOP_DIAGNOSTICS
    record_takeoff(game, body, candidate, world, step, result, guard, native, {x, y, z}, before, restoredLanding);
#endif
    setVelocity(body, x, y, z);
}

void apply_native_jump_force(uintptr_t body, float x, float y, float z) {
    const auto game = gameBase.load(std::memory_order_acquire);
    const auto candidate = current_flight(body);
    if (y == 0 && candidate.stage == JumpStage::Carrying && candidate.world == read<uintptr_t>(game, worldRva)) {
        const auto step = read<uint64_t>(candidate.world, 0xd0);
        const auto player = controlled_player(game, candidate.actor, candidate.character);
        const auto character = candidate.character;
        if (player && read<uintptr_t>(character, 0x170) == body && recent(step, candidate.step, 1024) &&
            read<uint8_t>(character, 0x42f) && (step == candidate.step ? takeoff_surface(character) :
            ordinary_hop_body(character) && !read<uint8_t>(character, contact) &&
            !read<uint8_t>(character, groundCandidate) && !read<uint8_t>(character, wallCandidate))) {
            // These are the two extra horizontal forces in native jump
            // carry. All other ground, contact and ODE forces still run.
            COUNT_HOP(stockForcesSkipped);
            return;
        }
        current_flight(body, true);
    }
    read<Motion>(game, addForceImport)(body, x, y, z);
}

} // namespace

#undef COUNT_HOP
#ifdef OP2_SOURCE_HOP_DIAGNOSTICS
extern "C" void SourceMeshClearanceEntry();
#endif
extern "C" void SourceMeshStepEntry();

namespace {
int observe_static_contacts(uintptr_t terrain, uintptr_t geometry, uintptr_t group, uintptr_t island, int* limit) {
    const auto game = gameBase.load(std::memory_order_acquire);
    const auto native = function<decltype(&observe_static_contacts)>(game, staticContactsRva);
    auto* previous = std::exchange(contactPair, nullptr);
    // A nested pass shares the engine's contact buffer. Invalidate the
    // outer candidates rather than attributing any overwritten slots.
    if (previous) previous->count = 0;
    const auto world = read<uintptr_t>(game, worldRva);
    PlayerGuard guard{};
    const auto player = local_player(game, 0, 0, guard);
    const auto wheel = player ? read<uintptr_t>(player.character, 0x2c0) : 0;
    const auto space = player ? read<uintptr_t>(player.character, 0x2f8) : 0;
    // The character's Geom() returns the containing ODE space. ODE recurses
    // into the wheel during this pass without changing the contact buffer.
    if (!world || !wheel || terrain != read<uintptr_t>(world, 0x28) ||
        !geometry || (geometry != space && geometry != wheel)) {
        const auto hits = native(terrain, geometry, group, island, limit);
        contactPair = previous;
        return hits;
    }
    ContactPair pair{terrain, wheel, player.character};
    contactPair = &pair;
#ifdef OP2_SOURCE_HOP_DIAGNOSTICS
    mark_support(game, player.character, supportScopeSeen);
#endif
    const auto hits = native(terrain, geometry, group, island, limit);
    contactPair = previous;
    return hits;
}

int observe_sphere_contact(uintptr_t collider, const Vector* a, const Vector* b, const Vector* c,
                           uintptr_t working, uintptr_t wheel, uintptr_t terrain, int flags,
                           uintptr_t geometry, int stride) {
    const auto game = gameBase.load(std::memory_order_acquire);
    const auto native = function<decltype(&observe_sphere_contact)>(game, sphereContactRva);
    const auto hits = native(collider, a, b, c, working, wheel, terrain, flags, geometry, stride);
    if (contactPair && wheel == contactPair->wheel && terrain == contactPair->terrain)
        record_sphere_contact(game, wheel, terrain, geometry, hits == 1 ? read<uintptr_t>(working, 0x40) : 0, hits);
    return hits;
}

int observe_sorted_sphere_contact(uintptr_t collider, const Vector* a, const Vector* b, const Vector* normal,
                                  uintptr_t triangle, float distance, uintptr_t wheel, uintptr_t terrain,
                                  int flags, uintptr_t geometry, int stride) {
    const auto game = gameBase.load(std::memory_order_acquire);
    const auto native = function<decltype(&observe_sorted_sphere_contact)>(game, sortedSphereContactRva);
    const auto hits = native(collider, a, b, normal, triangle, distance, wheel, terrain, flags, geometry, stride);
    record_sphere_contact(game, wheel, terrain, geometry, triangle, hits);
    return hits;
}

void observe_init_contact(uintptr_t character, uintptr_t contactRecord, uint8_t* collide,
                          uint16_t firstMaterial, uint16_t secondMaterial) {
    const auto game = gameBase.load(std::memory_order_acquire);
    const auto native = function<decltype(&observe_init_contact)>(game, initContactRva);
    PlayerGuard guard{};
    const auto player = local_player(game, 0, character, guard);
#ifdef OP2_SOURCE_HOP_DIAGNOSTICS
    if (player) mark_support(game, character, supportSelectorSeen);
#endif
    const bool hadGround = player && read<uint8_t>(character, 0x41c);
    const auto oldNormal = hadGround ? read<Vector>(character, 0x388) : Vector{};
    const auto oldPoint = hadGround ? read<Vector>(character, 0x3c8) : Vector{};
    native(character, contactRecord, collide, firstMaterial, secondMaterial);
    if (player) record_support_contact(player, game, contactRecord, hadGround, oldNormal, oldPoint);
}

bool support_face_matches(const SupportSample& support, const MeshQueryResult& result) {
    const auto& v = result.vertices;
    const auto ux = double(v[3]) - v[0], uy = double(v[4]) - v[1], uz = double(v[5]) - v[2];
    const auto vx = double(v[6]) - v[0], vy = double(v[7]) - v[1], vz = double(v[8]) - v[2];
    const auto nx = uy * vz - uz * vy, ny = uz * vx - ux * vz, nz = ux * vy - uy * vx;
    const auto length = std::hypot(nx, ny, nz);
    if (!(length > 0) || !std::isfinite(length) || std::abs(ny) / length <= minimumFloorNormalY) return false;

    // The verified wheel contact must be a face contact. Its point is on
    // the sphere, one penetration depth below the supporting triangle.
    const auto orientedLength = std::copysign(length, ny);
    const auto alignment = (nx * support.normal.x + ny * support.normal.y + nz * support.normal.z) / orientedLength;
    const auto gap = (nx * (double(v[0]) - support.point.x) + ny * (double(v[1]) - support.point.y) +
                      nz * (double(v[2]) - support.point.z)) / orientedLength;
    constexpr double normalTolerance = 0.00015; // Approximately one degree.
    constexpr double depthTolerance = 0.001; // One millimeter.
    return std::abs(1 - alignment) <= normalTolerance &&
        std::abs(gap - support.triangle.generatedDepth) <= depthTolerance;
}

struct AirProbe {
    uintptr_t actor = 0, character = 0, body = 0, world = 0;
    uint64_t step = 0, launch = 0;
    int32_t triangle = -1;
    uint32_t surface = 0;
};
thread_local AirProbe precedingProbe;

void remember_air_probe(uintptr_t game, uintptr_t character, const MeshQueryResult& result) {
    if (observationOnly || !(activeFeatures & BunnyHopping)) return;
    const auto player = controlled_player(game, 0, character);
    if (!player || !ordinary_hop_body(character) || !read<uint8_t>(character, rawAirborne) ||
        read<uint8_t>(character, jumpPending) || read<uint8_t>(character, contact) ||
        read<uint8_t>(character, previousContact) || read<uint8_t>(character, groundCandidate) ||
        read<uint8_t>(character, wallCandidate)) return;
    const auto body = read<uintptr_t>(character, 0x170);
    const auto world = read<uintptr_t>(game, worldRva);
    if (!body || !world) return;
    const auto prior = current_flight(body);
    const auto step = read<uint64_t>(world, 0xd0);
    if (prior.stage == JumpStage::Carrying && prior.actor == player.actor && prior.character == character &&
        prior.world == world && step > prior.step && recent(step, prior.step, 1024) &&
        descending_approach(game, body) && body_without_contact_effector(game, body)) {
        precedingProbe = {player.actor, character, body, world, step, prior.step, result.triangle, result.surface};
    }
}

bool filter_support_floor(uintptr_t game, uintptr_t character, int32_t triangle, const MeshQueryResult& result) {
    const auto& support = supportSample;
    if (observationOnly || !(activeFeatures & BunnyHopping) || triangle < 0 ||
        support.character != character || support.triangle.triangle != triangle ||
        result.triangle != triangle || support.triangle.surface != result.surface) return false;
    const auto player = controlled_player(game, support.actor, character);
    if (!player || !walkable_contact(character) ||
        read<uint8_t>(character, rawAirborne)) return false;
    const auto body = read<uintptr_t>(character, 0x170);
    const auto world = read<uintptr_t>(game, worldRva);
    if (!body || !world) return false;
    const auto step = read<uint64_t>(world, 0xd0);
    bool priorFloorProbe = false;
    if (read<uint8_t>(character, 0x430)) {
        const auto& probe = precedingProbe;
        if (!read<uint8_t>(character, newContact) || read<uint8_t>(character, previousContact) ||
            read<uint8_t>(character, jumpPending) || probe.character != character ||
            probe.actor != player.actor || probe.body != body || probe.world != world ||
            step <= probe.step || step - probe.step != 1 || probe.triangle != triangle ||
            probe.surface != result.surface) return false;
        priorFloorProbe = true;
    }
    if (!ordinary_hop_body(character, priorFloorProbe)) return false;
    if (!selected_support_matches(support, player, body, world, step) ||
        !body_without_contact_effector(game, body) || !support_face_matches(support, result)) return false;
    if (read<uint8_t>(character, wallCandidate) &&
        (!same_vector(support.point, read<Vector>(character, 0x3b8)) ||
         !same_vector(support.normal, read<Vector>(character, 0x378)))) return false;

    // The verified physics world caller loads the same duration into PhTune.
    const auto dt = read<float>(game, 0xd16c40);
    if (!(dt >= 0.001f && dt <= 0.05f)) return false;
    if (read<uint8_t>(character, jumpPending)) {
        // The native queue consumes the landing sample before PhTune scans
        // again. Recheck the current floor for only its immediate next tick.
        if (!read<uint8_t>(character, previousContact)) return false;
        const auto queued = current_flight(body);
        return queued.stage == JumpStage::Queued && queued.filteredSourceLanding &&
            queued.actor == player.actor && queued.character == character && queued.world == world &&
            step > queued.step && recent(step, queued.step, 1);
    }

    if (read<uint8_t>(character, previousContact)) {
        AcquireSRWLockShared(&flightLock);
        const bool continuing = landing.filteredSourceLanding && landing.actor == player.actor &&
            next_floor_step(character, body, world, step, dt);
        ReleaseSRWLockShared(&flightLock);
        return continuing;
    }

    if (!read<uint8_t>(character, newContact)) return false;
    const auto prior = current_flight(body);
    return prior.stage == JumpStage::Carrying && prior.actor == player.actor &&
        prior.character == character && prior.world == world && step > prior.step &&
        recent(step, prior.step, 1024) && (!priorFloorProbe || prior.step == precedingProbe.launch) &&
        descending_approach(game, body).has_value();
}
} // namespace

extern "C" uint8_t ObserveSourceMeshTest(const Vector* center, const Vector* side, const Vector* forward,
                                         const Vector* halfExtents, int32_t triangle,
                                         const MeshQueryResult* result, uintptr_t character, MeshProbe probe) {
    const auto game = gameBase.load(std::memory_order_acquire);
    using Test = uint8_t(*)(const Vector*, const Vector*, const Vector*, const Vector*, int32_t);
    const auto accepted = function<Test>(game, meshTestRva)(center, side, forward, halfExtents, triangle);
    if (accepted && character && probe == MeshProbe::StepUp && filter_support_floor(game, character, triangle, *result)) {
        mark_support(game, character, supportFloorFiltered);
        return 0; // The native low scan continues to the next candidate.
    }
#ifdef OP2_SOURCE_HOP_DIAGNOSTICS
    if (accepted && character)
        record_mesh_hit(game, character, probe, triangle, *result, *center, *side, *forward, *halfExtents);
#endif
    if (accepted && character && probe == MeshProbe::StepUp && result && result->triangle == triangle)
        remember_air_probe(game, character, *result);
    return accepted;
}

extern "C" __declspec(dllexport) DWORD WINAPI InitializeSourceMovement(const sourcemovement::InitRequest* request) {
    if (!request || request->size != sizeof(*request) || request->protocolVersion != sourcemovement::version ||
        !request->game || request->engine != reinterpret_cast<uintptr_t>(GetModuleHandleW(nullptr)) ||
        request->observeOnly > (tracing ? 1u : 0u) || !valid_features(request->features) ||
        !valid_air_acceleration(request->airAcceleration)) return 0;
    const uintptr_t callbacks[SlotCount]{
        reinterpret_cast<uintptr_t>(&apply_acceleration), reinterpret_cast<uintptr_t>(&can_jump),
        reinterpret_cast<uintptr_t>(&queue_jump), reinterpret_cast<uintptr_t>(&apply_takeoff),
        reinterpret_cast<uintptr_t>(&apply_native_jump_force), reinterpret_cast<uintptr_t>(&apply_native_jump_force),
#ifdef OP2_SOURCE_HOP_DIAGNOSTICS
        reinterpret_cast<uintptr_t>(&SourceMeshClearanceEntry),
#endif
        reinterpret_cast<uintptr_t>(&SourceMeshStepEntry),
        reinterpret_cast<uintptr_t>(&observe_static_contacts), reinterpret_cast<uintptr_t>(&observe_sphere_contact),
        reinterpret_cast<uintptr_t>(&observe_sorted_sphere_contact), reinterpret_cast<uintptr_t>(&observe_sorted_sphere_contact),
        reinterpret_cast<uintptr_t>(&observe_init_contact), reinterpret_cast<uintptr_t>(&observe_init_contact),
    };
    for (unsigned i = 0; i < SlotCount; ++i) {
        const auto slot = request->slots[i];
        if (!uses_slot(request->features, i)) {
            if (slot) return 0;
            continue;
        }
        MEMORY_BASIC_INFORMATION memory{};
        if (!slot || slot % alignof(void*) ||
            VirtualQuery(reinterpret_cast<const void*>(slot), &memory, sizeof(memory)) != sizeof(memory) ||
            memory.State != MEM_COMMIT || memory.Type != MEM_PRIVATE || memory.Protect != PAGE_READWRITE ||
            read<uintptr_t>(slot, 0) != 0) return 0;
        for (unsigned previous = 0; previous < i; ++previous)
            if (request->slots[previous] == slot) return 0;
    }
    if (initializing.test_and_set(std::memory_order_acquire)) return 0;
    engineBase = request->engine;
    activeFeatures = request->features;
    activeAirAcceleration = request->airAcceleration;
#if defined(OP2_SOURCE_HOP_DIAGNOSTICS) || defined(OP2_SOURCE_MOVEMENT_FIXTURE)
    observationOnly = request->observeOnly != 0;
#endif
    gameBase.store(request->game, std::memory_order_release);
    for (unsigned i = 0; i < SlotCount; ++i)
        if (request->slots[i]) InterlockedExchangePointer(
            reinterpret_cast<void* volatile*>(request->slots[i]), reinterpret_cast<void*>(callbacks[i]));
    return sourcemovement::initialized;
}
