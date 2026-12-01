#include "third_person_aim.h"
#include "third_person_camera.h"
#include "third_person_live.h"
#include "third_person_protocol.h"

#include <atomic>
#include <cstddef>
#include <cstring>
#include <windows.h>

namespace {
using namespace thirdperson;

constexpr unsigned playerRva = 0xd453c0, standardActorTable = 0xbd7cc0;
constexpr unsigned lookTable = 0xbd3a40, eyeTable = 0xbd3990;
constexpr unsigned cameraArray = 0x788, cameraMode = 0x7a0;
constexpr unsigned actorHolder = 0x720, actorCondition = 0x278;
constexpr unsigned levelRva = 0x14b3b0, deviceRva = 0x14b4e0;
constexpr unsigned rayPickRva = 0x8c600;

std::atomic<uintptr_t> gameBase{0};
uintptr_t engineBase = 0;
Settings viewSettings;
const LiveChannel* liveView = nullptr;

Settings current_view_settings() {
    if (!liveView) return viewSettings;
    thread_local LiveView last{viewSettings};
    LiveView snapshot;
    uint32_t ticket = 0;
    if (liveView->read(snapshot, ticket) && valid_settings(snapshot.committed)) last = snapshot;
    return last.effective(last.previewUntil ? GetTickCount64() : 0);
}

struct PlayerState {
    uintptr_t actor = 0, level = 0;
    unsigned id = 0;
    AimTransition aim;
    Boom boom;
    Vec pivot{};
    Vec renderedEye{};
    ULONGLONG renderedAt = 0;
    bool renderedChase = false;
    uintptr_t glideItem = 0;
    bool manualGlide = false;
    AdsGlide glide;
    float outwardElapsed = 0.0f;
    float outwardDuration = 0.0f;
    int32_t previousX = 0, previousY = 0;
    bool haveOffset = false;
    bool outwardTransition = false;
    bool useCheckedViewPose = false;
};
thread_local PlayerState state;

template<typename T>
T read(uintptr_t base, unsigned offset = 0) {
    T value;
    std::memcpy(&value, reinterpret_cast<const void*>(base + offset), sizeof(T));
    return value;
}

template<typename T>
void write(uintptr_t base, unsigned offset, const T& value) {
    std::memcpy(reinterpret_cast<void*>(base + offset), &value, sizeof(T));
}

template<typename Fn>
Fn function(uintptr_t base, unsigned rva) {
    return reinterpret_cast<Fn>(base + rva);
}

uintptr_t camera(uintptr_t actor, CameraMode mode) {
    return read<uintptr_t>(actor, cameraArray + mode * sizeof(uintptr_t));
}

uintptr_t view_level(uintptr_t base, uintptr_t actor) {
    if (!actor || read<uintptr_t>(base, playerRva) != actor ||
        read<uintptr_t>(actor) != base + standardActorTable ||
        read<int>(engineBase, 0x14ad44) != 1) return 0;
    const auto level = read<uintptr_t>(engineBase, levelRva);
    if (!level || read<uintptr_t>(level, 0x30) != actor || read<uintptr_t>(level, 0x38) != actor)
        return 0;
    const auto condition = read<uintptr_t>(actor, actorCondition);
    if (!condition || !(read<float>(condition, 8) > 0) ||
        read<uintptr_t>(actor, actorHolder) || (read<unsigned>(actor, 0x84c) & 0x800)) return 0;
    return level;
}

bool valid_cameras(uintptr_t base, uintptr_t actor) {
    const auto chase = camera(actor, Chase);
    const auto eye = camera(actor, FirstEye);
    return chase && eye && read<uintptr_t>(chase) == base + lookTable &&
        read<uintptr_t>(eye) == base + eyeTable;
}

bool interactive(uintptr_t base, uintptr_t level) {
    using Paused = int(*)(uintptr_t);
    using Effector = uintptr_t(*)(uintptr_t, int);
    if (read<unsigned char>(base, 0xd43a0f) ||
        function<Paused>(engineBase, 0xad8a0)(engineBase + deviceRva)) return false;
    DWORD pid = 0;
    GetWindowThreadProcessId(GetForegroundWindow(), &pid);
    if (pid != GetCurrentProcessId()) return false;
    const auto manager = read<uintptr_t>(level, 0x60);
    if (!manager || function<Effector>(engineBase, 0x89600)(manager, 0)) return false;
    const auto input = read<uintptr_t>(engineBase, 0x14b388);
    if (!input) return false;
    const auto begin = read<uintptr_t>(input, 0x468);
    const auto end = read<uintptr_t>(input, 0x470);
    if (!begin || end <= begin || end - begin > 1024 ||
        read<uintptr_t>(end - sizeof(uintptr_t)) != level + 0x10) return false;
    const auto hud = read<uintptr_t>(level, 0x1f8);
    const auto ui = hud && read<uintptr_t>(hud) == base + 0xc51ad0 ? read<uintptr_t>(hud, 0x18) : 0;
    return ui && read<uintptr_t>(ui, 0x18) == read<uintptr_t>(ui, 0x20);
}

struct ActiveItem {
    uintptr_t item = 0;
    uintptr_t weapon = 0;
    bool aiming = false;
};

ActiveItem active_item(uintptr_t base, uintptr_t actor) {
    using InventoryItem = uintptr_t(*)(uintptr_t, unsigned);
    using Cast = uintptr_t(*)(uintptr_t);
    const auto inventory = read<uintptr_t>(actor, 0x3b0);
    const auto item = inventory ? function<InventoryItem>(base, 0x86fd80)(inventory, 0) : 0;
    const auto weapon = item ? function<Cast>(base, 0x988470)(item) : 0;
    return {item, weapon, weapon && read<unsigned char>(weapon, 0x680) != 0};
}

void refresh_hud_mode(uintptr_t base, uintptr_t actor, uintptr_t item) {
    using HudView = int(*)(uintptr_t);
    using Cast = uintptr_t(*)(uintptr_t);
    // The scheduled update normally refreshes HUD mode. Do it at the
    // transition as well so the current frame can draw the native item.
    const auto hudItem = item ? function<Cast>(base, 0x988110)(item) : 0;
    if (hudItem) write(hudItem, 0x20, function<HudView>(base, 0x82ca50)(actor));
}

void settle_zoom_pose(const ActiveItem& active) {
    // Native HUD transforms advance this factor only while the viewmodel
    // is active. Bring it to the current endpoint before the first-eye FOV
    // and scope draw read it; the native aim flag itself is untouched.
    constexpr unsigned zoomRotationFactor = 0x684;
    if (active.weapon) write(active.weapon, zoomRotationFactor, active.aiming ? 1.0f : 0.0f);
}

void change_camera(uintptr_t base, uintptr_t actor, CameraMode from, CameraMode to, uintptr_t item) {
    using Set = void(*)(uintptr_t, int);
    const auto source = camera(actor, from);
    const auto target = camera(actor, to);
    const float pitch = read<float>(source, 0x20);
    function<Set>(base, setCameraRva)(actor, to);
    if (std::isfinite(pitch) && (read<uint32_t>(source, 0x28) & 1) == (read<uint32_t>(target, 0x28) & 1)) {
        const float low = read<float>(target, 0x38), high = read<float>(target, 0x3c);
        if (!read<int>(target, 0x14)) write(target, 0x20, pitch);
        else if (std::isfinite(low) && std::isfinite(high) && low <= high)
            write(target, 0x20, std::clamp(pitch, low, high));
    }
    refresh_hud_mode(base, actor, item);
}

void clear_glide() {
    state.glideItem = 0;
    state.manualGlide = false;
    state.glide = {};
    state.useCheckedViewPose = false;
}

AdsGlide start_glide() {
    if (state.renderedChase && GetTickCount64() - state.renderedAt <= 150)
        return AdsGlide::from_offset(state.renderedEye - state.pivot, current_view_settings().thirdToFirstMs);
    return {};
}

void step_glide() {
    const auto dt = read<float>(engineBase + deviceRva, 0x27c);
    state.glide.elapsed += std::isfinite(dt) && dt > 0.0f ? dt : state.glide.duration;
}

void start_outward_transition() {
    state.boom = {};
    state.outwardElapsed = 0.0f;
    state.outwardDuration = current_view_settings().firstToThirdMs / 1000.0f;
    state.outwardTransition = true;
}

bool advance_glide(int mode, const ActiveItem& active, bool canSwitch) {
    if (!canSwitch || !state.aim.requests_first_eye(mode, active.item, active.aiming)) {
        clear_glide();
        return true;
    }
    if (state.glideItem && state.glideItem != active.item) {
        state.aim.manual_camera(active.aiming);
        clear_glide();
        return true;
    }
    if (!state.glideItem) {
        state.glideItem = active.item;
        state.glide = start_glide();
    } else {
        step_glide();
    }
    return state.glide.ready();
}

void enter_first_eye(uintptr_t base, uintptr_t actor, const ActiveItem& active) {
    clear_glide();
    change_camera(base, actor, Chase, FirstEye, active.item);
    settle_zoom_pose(active);
}

float actor_fov(uintptr_t actor) {
    using Fov = float(*)(uintptr_t);
    const auto base = gameBase.load(std::memory_order_acquire);
    const auto level = view_level(base, actor);
    if (level && valid_cameras(base, actor)) {
        const auto id = read<unsigned>(actor, 0xd8) & 0xffff;
        if (state.actor != actor || state.level != level || state.id != id) {
            state = {};
            state.actor = actor;
            state.level = level;
            state.id = id;
        }
        const int mode = read<int>(actor, cameraMode);
        if (mode == Chase || state.aim.owner || state.aim.waitForAimRelease) {
            const auto active = active_item(base, actor);
            const bool canSwitch = interactive(base, level);
            if (state.manualGlide && mode == Chase) {
                if (canSwitch) step_glide();
                if (!canSwitch || state.glide.ready()) enter_first_eye(base, actor, active);
            } else {
                const bool canEnter = advance_glide(mode, active, canSwitch);
                switch (state.aim.update(mode, active.item, active.aiming, canSwitch, canEnter)) {
                case AimChange::EnterFirstEye:
                    enter_first_eye(base, actor, active);
                    break;
                case AimChange::ReturnToChase:
                    change_camera(base, actor, FirstEye, Chase, active.item);
                    start_outward_transition();
                    break;
                case AimChange::None: break;
                }
            }
        }
        if (read<int>(actor, cameraMode) != Chase) {
            clear_glide();
            state.renderedChase = false;
            state.outwardTransition = false;
            state.boom = {};
        }
    } else if (state.actor == actor) {
        state = {};
    }
    return function<Fov>(base, actorFovRva)(actor);
}

void select_camera(uintptr_t actor, int mode) {
    using Set = void(*)(uintptr_t, int);
    const auto base = gameBase.load(std::memory_order_acquire);
    const bool tracked = state.actor == actor;
    const int previous = read<int>(actor, cameraMode);
    const auto level = mode == FirstEye &&
        (previous == Chase || (previous == FirstEye && tracked && state.aim.owner))
        ? view_level(base, actor) : 0;
    const bool settleFirstEye = level && valid_cameras(base, actor);
    const auto active = tracked || settleFirstEye ? active_item(base, actor) : ActiveItem{};
    if (tracked) {
        if (state.manualGlide && settleFirstEye && previous == Chase) return;
        state.aim.manual_camera(active.aiming);
        if (settleFirstEye && level == state.level && previous == Chase && interactive(base, level)) {
            const auto glide = start_glide();
            if (!glide.ready()) {
                clear_glide();
                state.manualGlide = true;
                state.glide = glide;
                return;
            }
        }
        if (previous != Chase || mode != Chase) state.boom = {};
        state.renderedChase = false;
        state.outwardTransition = false;
        clear_glide();
    }
    function<Set>(base, setCameraRva)(actor, mode);
    if (settleFirstEye) {
        settle_zoom_pose(active);
        refresh_hud_mode(base, actor, active.item);
    }
    if (tracked && previous == FirstEye && mode == Chase &&
        state.level == view_level(base, actor) && valid_cameras(base, actor)) start_outward_transition();
}

struct Hit {
    uintptr_t object;
    float range;
    int element;
};
static_assert(sizeof(Hit) == 16 && offsetof(Hit, range) == 8);

void update_camera(uintptr_t current, const Vec* pivot, Vec* angles) {
    using Update = void(*)(uintptr_t, const Vec*, Vec*);
    using RayPick = int(*)(uintptr_t, const Vec&, const Vec&, float, int, Hit&, uintptr_t);
    const auto table = read<uintptr_t>(current);
    function<Update>(read<uintptr_t>(table, 0x28), 0)(current, pivot, angles);
    const auto base = gameBase.load(std::memory_order_acquire);
    if (table != base + lookTable || !state.actor || state.level != view_level(base, state.actor) ||
        read<int>(state.actor, cameraMode) != Chase || current != camera(state.actor, Chase)) return;

    state.useCheckedViewPose = false;
    const auto direction = read<Vec>(current, 0x60);
    const auto up = read<Vec>(current, 0x6c);
    const auto device = engineBase + deviceRva;
    const auto ray = function<RayPick>(engineBase, rayPickRva);
    auto trace = [&](Vec start, Vec end) {
        const Vec delta = end - start;
        const float distance = length(delta);
        if (!std::isfinite(distance)) return 0.0f;
        if (distance < 0.0001f) return 1.0f;
        const Vec unit = delta * (1.0f / distance);
        Hit hit{};
        const auto space = state.level + 0x138;
        if (ray(space, start, unit, distance, 3, hit, state.actor)) return hit.range / distance;
        // Stock static ray picks cull backfaces. Check them from the other
        // side as well, so thin one-sided world geometry can block the boom.
        if (ray(space, end, unit * -1.0f, distance, 2, hit, state.actor)) return 1.0f - hit.range / distance;
        return 1.0f;
    };

    if (length(*pivot - state.pivot) > 3.0f) {
        state.boom = {};
        state.glide.elapsed = state.glide.duration;
        state.renderedChase = false;
    }
    state.pivot = *pivot;
    Vec eye{};
    const float widthOverHeight = 1.0f / read<float>(device, 0x3c4);
    const float fov = read<float>(base, 0xd16a40);
    const float requested = read<float>(current, 0x90);
    const auto settings = current_view_settings();
    const bool changedOffset = state.haveOffset &&
        (state.previousX != settings.horizontal || state.previousY != settings.vertical);
    state.previousX = settings.horizontal;
    state.previousY = settings.vertical;
    state.haveOffset = true;
    const bool gliding = (state.glideItem || state.manualGlide) && !state.glide.ready();
    if (gliding) {
        const Vec offset = state.glide.offset();
        eye = *pivot + offset;
        Footprint footprint{};
        if (state.renderedChase && std::isfinite(requested) && dot(offset, direction) < 0.0f &&
            near_footprint(direction, up, fov, widthOverHeight, footprint) &&
            trace(*pivot, eye) >= 1.0f && trace(state.renderedEye, eye) >= 1.0f &&
            footprint_clear(*pivot, eye, footprint, trace)) {
            // If aim is released before handoff, let the chase boom extend
            // again from the shortened distance instead of jumping back.
            state.boom.extension = std::min(state.boom.extension,
                length(offset) / length({settings.x(), settings.y(), shoulder_depth(requested)}));
            write(current, 0x54, eye);
            state.useCheckedViewPose = true;
            return;
        }
        // Keep the normal collision solver for this frame; take native
        // first eye on the next camera update if the weapon still wants aim.
        state.glide.elapsed = state.glide.duration;
    }
    const float dt = read<float>(device, 0x27c);
    const bool outward = state.outwardTransition;
    float transitionStep = -1.0f;
    if (outward) {
        const float duration = state.outwardDuration;
        if (duration > 0.0f && std::isfinite(dt) && dt >= 0.0f) {
            const float previous = ease(state.outwardElapsed / duration);
            state.outwardElapsed = std::min(duration, state.outwardElapsed + dt);
            transitionStep = ease(state.outwardElapsed / duration) - previous;
            state.outwardTransition = state.outwardElapsed < duration;
        } else {
            state.outwardTransition = false;
            transitionStep = 1.0f;
        }
    }
    if (shoulder_position(state.boom, *pivot, direction, up, requested, fov, widthOverHeight,
                          dt, trace, eye, settings, transitionStep)) {
        write(current, 0x54, eye);
        // On a blocked glide, don't let inertia carry the rendered eye
        // through the obstruction toward the replacement pose.
        state.useCheckedViewPose = gliding || outward || changedOffset;
    }
}

void update_view(uintptr_t manager, uintptr_t current) {
    using Update = void(*)(uintptr_t, uintptr_t);
    const auto base = gameBase.load(std::memory_order_acquire);
    const bool chase = state.actor && state.level == view_level(base, state.actor) &&
        state.level && manager == read<uintptr_t>(state.level, 0x60) &&
        read<int>(state.actor, cameraMode) == Chase && current == camera(state.actor, Chase);
    if (chase && state.useCheckedViewPose) {
        // The level view already applies positional inertia. Seed only its
        // position for the checked transition so inertia doesn't trail it.
        // The separate actor manager and native camera effectors stay native.
        write(manager, 0, read<Vec>(current, 0x54));
    }
    function<Update>(engineBase, managerUpdateRva)(manager, current);
    if (chase) {
        state.renderedChase = true;
        state.renderedEye = read<Vec>(manager);
        state.renderedAt = GetTickCount64();
    }
}

bool valid_slot(uint64_t slot) {
    MEMORY_BASIC_INFORMATION memory{};
    return slot && slot % alignof(void*) == 0 &&
        VirtualQuery(reinterpret_cast<const void*>(slot), &memory, sizeof(memory)) == sizeof(memory) &&
        memory.State == MEM_COMMIT && memory.Type == MEM_PRIVATE && memory.Protect == PAGE_READWRITE &&
        read<uintptr_t>(slot) == 0;
}

bool valid_live_view(uint64_t address) {
    if (!address) return true;
    const auto* channel = reinterpret_cast<const LiveChannel*>(address);
    MEMORY_BASIC_INFORMATION memory{};
    if (address % alignof(LiveChannel) ||
        VirtualQuery(channel, &memory, sizeof(memory)) != sizeof(memory) ||
        memory.State != MEM_COMMIT || memory.Type != MEM_MAPPED || memory.Protect != PAGE_READONLY ||
        memory.RegionSize - (address - reinterpret_cast<uint64_t>(memory.BaseAddress)) < sizeof(LiveChannel))
        return false;
    LiveView snapshot;
    uint32_t ticket = 0;
    return channel->read(snapshot, ticket) && valid_settings(snapshot.committed);
}
} // namespace

extern "C" __declspec(dllexport) DWORD WINAPI InitializeThirdPerson(const thirdperson::InitRequest* request) {
    if (!request || request->size != sizeof(*request) || request->protocolVersion != thirdperson::version ||
        !valid_settings(request->settings) || !valid_live_view(request->live) ||
        !request->game || request->engine != reinterpret_cast<uintptr_t>(GetModuleHandleW(nullptr)) ||
        gameBase.load(std::memory_order_acquire) ||
        read<uintptr_t>(request->game, 0xb88438) != request->engine + rayPickRva ||
        read<uintptr_t>(request->game, managerUpdateImport) != request->engine + managerUpdateRva) return 0;
    for (const auto slot : request->slots)
        if (!valid_slot(slot)) return 0;
    engineBase = request->engine;
    viewSettings = request->settings;
    liveView = reinterpret_cast<const LiveChannel*>(request->live);
    gameBase.store(request->game, std::memory_order_release);
    const uintptr_t functions[]{
        reinterpret_cast<uintptr_t>(&update_camera), reinterpret_cast<uintptr_t>(&actor_fov),
        reinterpret_cast<uintptr_t>(&select_camera), reinterpret_cast<uintptr_t>(&select_camera),
        reinterpret_cast<uintptr_t>(&select_camera), reinterpret_cast<uintptr_t>(&update_view)
    };
    static_assert(std::size(functions) == thirdperson::SlotCount);
    for (size_t i = 0; i < std::size(functions); ++i)
        InterlockedExchangePointer(reinterpret_cast<void* volatile*>(request->slots[i]),
                                   reinterpret_cast<void*>(functions[i]));
    return thirdperson::initialized;
}
