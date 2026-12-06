#include "overlay_graphics.h"
#include "artifact_decay_world_draw.h"
#include "overlay_input.h"
#include "overlay_protocol.h"
#include "source_movement.h"

#define DIRECTINPUT_VERSION 0x0800
#include <dinput.h>

#include <algorithm>
#include <array>

namespace {
using namespace overlay;
using overlay_input::Device;
using overlay_input::Event;
using overlay_input::Phase;
static_assert(sizeof(Event) == sizeof(DIDEVICEOBJECTDATA));
static_assert(overlay_input::kMouseXOffset == DIMOFS_X && overlay_input::kMouseYOffset == DIMOFS_Y);

struct Pending {
    std::array<Event, overlay_input::kMaxOutputEvents> events;
    size_t count = 0;

    void append(Event event) { events[count++] = event; }
    size_t drain(DIDEVICEOBJECTDATA* output, size_t capacity) {
        const auto written = std::min(count, capacity);
        std::memcpy(output, events.data(), written * sizeof(Event));
        count -= written;
        if (count) std::memmove(events.data(), events.data() + written, count * sizeof(Event));
        return written;
    }
};

struct Runtime {
    const Status* status = nullptr;
    Requests* requests = nullptr;
    Graphics graphics;
    Graphics::Frame frame;
    artifactdecay::Options decayOptions;
    overlay_input::Gate input;
    overlay_input::QuietDrain quiet;
    Pending pending[2]{};
    DWORD frameThread = 0;
    DWORD inputThread = 0;
    HKL keyboardLayout = nullptr;
    bool keyboardLayoutReady = false;
    uint64_t frameAt = 0;
    uint64_t lastInspect = 0;
    uint64_t mouseOverflowAt = 0;
    std::array<uint64_t, 2> cleanPollAt{};
    bool disabled = false;
};

Runtime runtime;
std::atomic<bool> ready{false};
std::atomic<bool> gameplayBlocked{false};
std::atomic_flag initializing = ATOMIC_FLAG_INIT;
SRWLOCK callbackLock = SRWLOCK_INIT;

using SortedHud = void (*)(void*);
SortedHud sortedHud = nullptr;
uint64_t r2Base = 0;
uint64_t engineBase = 0;
uint64_t gameBase = 0;
bool worldDrawFailed = false;
uint64_t worldBlockedAt = 0;

bool world_targets(IDirect3DDevice9& device, uint64_t hw, uint64_t renderer) noexcept {
    using artifactdecay::boundary::read_field;
    const auto target = read_field<uint64_t>(renderer, 0x6d0);
    const auto generic = target ? read_field<uint64_t>(target, 0x90) : 0;
    auto* const expectedColor = generic ? read_field<IDirect3DSurface9*>(generic, 0x18) : nullptr;
    auto* const expectedDepth = read_field<IDirect3DSurface9*>(hw, 0x20);
    if (!expectedColor || !expectedDepth) return false;

    IDirect3DSurface9* color = nullptr;
    IDirect3DSurface9* depth = nullptr;
    const bool same = SUCCEEDED(device.GetRenderTarget(0, &color)) && color == expectedColor &&
        SUCCEEDED(device.GetDepthStencilSurface(&depth)) && depth == expectedDepth;
    if (color) color->Release();
    if (depth) depth->Release();
    return same;
}

void draw_world(uint64_t renderer) noexcept {
    namespace boundary = artifactdecay::boundary;
    if (!ready.load(std::memory_order_acquire) || worldDrawFailed ||
        renderer != r2Base + boundary::rendererObject) return;
    const auto now = GetTickCount64();
    View view{};
    uint32_t ticket = 0;
    const bool active = fresh(now, runtime.status->heartbeat.load(std::memory_order_acquire), hostTimeout) &&
        runtime.status->view.read(view, ticket) && (view.runningPatches & ArtifactDecay) &&
        artifactdecay::decode_options(view.decayOptions).showBoundary;
    artifactdecay::set_boundary_polling(engineBase, gameBase, active);
    if (!active) return;

    const auto sample = artifactdecay::read(now);
    if (sample.zone >= std::size(boundary::zones) || !fresh(now, sample.sampledAt, 350)) return;
    const auto thread = GetCurrentThreadId();
    if (sample.scene.thread != thread || !sample.scene.matches(boundary::gameplay_scene(engineBase, gameBase, thread))) {
        worldBlockedAt = now;
        return;
    }
    if (sample.sampledAt <= worldBlockedAt) return;
    boundary::Mesh mesh;
    if (!boundary::build(boundary::zones[sample.zone], sample.actor, mesh)) return;

    // Pinned engine exports HW and Device. Forward binds generic0 and base
    // depth and uses Device.mFullTransform for its full world viewport.
    const auto hw = engineBase + boundary::hwRva;
    auto* const device = boundary::read_field<IDirect3DDevice9*>(hw, 0x10);
    if (!device || !world_targets(*device, hw, renderer)) return;
    const auto matrix = boundary::read_field<D3DMATRIX>(engineBase + boundary::deviceRva, 0x340);
    if (boundary::draw(*device, matrix, mesh) == boundary::DrawResult::RestoreFailed) {
        worldDrawFailed = true;
        artifactdecay::set_boundary_polling(engineBase, gameBase, false);
    }
}

void draw_before_sorted_hud(void* renderer) noexcept {
    draw_world(reinterpret_cast<uint64_t>(renderer));
    sortedHud(renderer);
}

class CallbackLock {
public:
    CallbackLock() { AcquireSRWLockExclusive(&callbackLock); }
    ~CallbackLock() { ReleaseSRWLockExclusive(&callbackLock); }
};

bool valid_region(uint64_t address, size_t size, DWORD type, DWORD access) {
    if (!address || (address & 7)) return false;
    MEMORY_BASIC_INFORMATION memory{};
    if (VirtualQuery(reinterpret_cast<const void*>(address), &memory, sizeof(memory)) != sizeof(memory))
        return false;
    const auto first = reinterpret_cast<uint64_t>(memory.BaseAddress);
    return memory.State == MEM_COMMIT && memory.Type == type && memory.Protect == access &&
        address >= first && size <= memory.RegionSize && address - first <= memory.RegionSize - size;
}

bool host_alive(uint64_t now) {
    return fresh(now, runtime.status->heartbeat.load(std::memory_order_acquire), hostTimeout);
}

HRESULT WINAPI end_scene(IDirect3DDevice9* device) noexcept;
HRESULT WINAPI reset(IDirect3DDevice9* device, D3DPRESENT_PARAMETERS* parameters) noexcept;
HRESULT WINAPI keyboard(IDirectInputDevice8W* device, DWORD size, DIDEVICEOBJECTDATA* events,
                        DWORD* count, DWORD flags) noexcept;
HRESULT WINAPI mouse(IDirectInputDevice8W* device, DWORD size, DIDEVICEOBJECTDATA* events,
                     DWORD* count, DWORD flags) noexcept;
bool input_open();
void close_input();

bool same_focused_window() {
    return runtime.frame.window && GetForegroundWindow() == runtime.frame.window &&
        !IsIconic(runtime.frame.window);
}

bool input_open() { return runtime.input.phase() == Phase::Open; }

void close_input() {
    runtime.input.request_close();
    runtime.cleanPollAt = {};
    runtime.mouseOverflowAt = 0;
    gameplayBlocked.store(runtime.input.phase() != Phase::Closed || runtime.pending[0].count ||
                          runtime.pending[1].count, std::memory_order_release);
    runtime.requests->panelFrame.store(0, std::memory_order_release);
    runtime.graphics.close();
}

bool all_physical_controls_up() {
    // VK 1..254 includes the real mouse buttons and side-specific modifiers.
    // Only called while the exact owned game HWND is still foreground.
    for (int vk = 1; vk < 255; ++vk)
        if (GetAsyncKeyState(vk) & 0x8000) return false;
    return true;
}

overlay_input::ScanToVk make_scan_to_vk(HKL layout) {
    overlay_input::ScanToVk result{};
    for (UINT scan = 1; scan < result.size(); ++scan) {
        const UINT virtualScan = (scan & 0x7f) | ((scan & 0x80) ? 0xe000 : 0);
        result[scan] = static_cast<std::uint8_t>(
            MapVirtualKeyExW(virtualScan, MAPVK_VSC_TO_VK_EX, layout));
    }
    // These DirectInput offsets are not ordinary set-1 E0 scan codes.
    result[DIK_PAUSE] = VK_PAUSE;
    result[DIK_NUMLOCK] = VK_NUMLOCK;
    result[DIK_SYSRQ] = VK_SNAPSHOT;
    return result;
}

HRESULT WINAPI end_scene(IDirect3DDevice9* device) noexcept {
    if (ready.load(std::memory_order_acquire)) {
        CallbackLock lock;
        const auto now = GetTickCount64();
        const auto thread = GetCurrentThreadId();
        if (!runtime.frameThread) runtime.frameThread = thread;
        if (runtime.frameThread != thread || (runtime.inputThread && runtime.inputThread != thread))
            runtime.disabled = true;
        if (runtime.disabled || !host_alive(now)) {
            runtime.frameAt = 0;
            if (runtime.frameThread == thread) close_input();
        } else {
            try {
                const auto decay = artifactdecay::read(now);
                if (decay.state != artifactdecay::State::Off) {
                    View view;
                    uint32_t sequence = 0;
                    if (runtime.status->view.read(view, sequence))
                        runtime.decayOptions = artifactdecay::decode_options(view.decayOptions);
                }
                const auto previousWindow = runtime.frame.window;
                const auto hud = artifactdecay::make_hud(decay, runtime.decayOptions, now);
                if (input_open() || hud || runtime.input.waiting_for_mouse(now) ||
                    !fresh(now, runtime.lastInspect, 100)) {
                    runtime.lastInspect = now;
                    if (!runtime.graphics.inspect(*device, runtime.frame)) runtime.frame = {};
                }
                runtime.frameAt = same_focused_window() ? now : 0;
                if (!runtime.frameAt || (previousWindow && previousWindow != runtime.frame.window)) {
                    close_input();
                } else if (input_open()) {
                    runtime.requests->interactiveFrame.store(now, std::memory_order_release);
                    runtime.requests->panelFrame.store(now, std::memory_order_release);
                    if (!runtime.graphics.draw(*device, runtime.frame, now, *runtime.status, *runtime.requests, decay))
                        close_input();
                } else if (runtime.input.phase() == Phase::Closed && hud) {
                    runtime.graphics.draw_decay_hud(*device, runtime.frame, now, hud);
                }
            } catch (...) {
                runtime.disabled = true;
                runtime.frameAt = 0;
                close_input();
            }
        }
    }
    return device->EndScene();
}

HRESULT WINAPI reset(IDirect3DDevice9* device, D3DPRESENT_PARAMETERS* parameters) noexcept {
    const bool observe = ready.load(std::memory_order_acquire);
    if (observe) {
        CallbackLock lock;
        runtime.frameAt = runtime.lastInspect = 0;
        runtime.quiet.reset();
        close_input();
        runtime.graphics.invalidate_before_reset(*device);
    }
    const HRESULT result = device->Reset(parameters);
    if (observe) {
        CallbackLock lock;
        runtime.graphics.reset_result(*device, result);
    }
    return result;
}

void feed_mouse(const Event& event) {
    const auto signedData = static_cast<LONG>(event.data);
    if (event.offset == DIMOFS_X) runtime.graphics.motion(static_cast<float>(signedData), 0.0f, runtime.frame);
    else if (event.offset == DIMOFS_Y) runtime.graphics.motion(0.0f, static_cast<float>(signedData), runtime.frame);
    else if (event.offset == DIMOFS_Z) runtime.graphics.wheel(static_cast<float>(signedData) / WHEEL_DELTA);
    else if (event.offset >= DIMOFS_BUTTON0 && event.offset <= DIMOFS_BUTTON7)
        runtime.graphics.button(event.offset - DIMOFS_BUTTON0, (event.data & overlay_input::kPressed) != 0);
}

HRESULT buffer(Device source, IDirectInputDevice8W* device, DWORD size, DIDEVICEOBJECTDATA* events,
               DWORD* count, DWORD flags) noexcept {
    const DWORD capacity = count ? *count : 0;
    const HRESULT result = device->GetDeviceData(size, events, count, flags);
    if (!ready.load(std::memory_order_acquire) || size != sizeof(Event) || !count || !events || flags ||
        !capacity || capacity > overlay_input::kMaxInputEvents) return result;

    CallbackLock lock;
    const auto now = GetTickCount64();
    const bool focused = same_focused_window();
    const bool validBatch = SUCCEEDED(result) && *count <= capacity;
    if (!validBatch) {
        runtime.quiet.reset();
        close_input();
        return result; // Native acquire/retry and status are untouched.
    }
    const auto index = static_cast<unsigned>(source);
    const DWORD thread = GetCurrentThreadId();
    const bool live = focused && fresh(now, runtime.frameAt, inputTimeout) && host_alive(now);
    if (live) {
        if (!runtime.inputThread) runtime.inputThread = thread;
        if (runtime.inputThread != thread || runtime.frameThread != thread) runtime.disabled = true;
    }
    const bool validContext = live && !runtime.disabled;
    if (!validContext) {
        // A later successful mouse poll must not inherit readiness or a
        // deferred shortcut across a focus, render, or host interruption.
        runtime.cleanPollAt = {};
        runtime.mouseOverflowAt = 0;
    } else if (source == Device::Keyboard && result == DI_OK) {
        // Query on the validated engine keyboard-polling thread: the remote
        // initializer thread may have a different per-thread keyboard layout.
        const HKL layout = GetKeyboardLayout(0);
        if (!runtime.keyboardLayoutReady || layout != runtime.keyboardLayout) {
            runtime.keyboardLayout = layout;
            runtime.keyboardLayoutReady = true;
            runtime.input.set_scan_to_vk(make_scan_to_vk(layout));
            runtime.quiet.reset();
            close_input();
        }
    }
    if (validContext) {
        runtime.cleanPollAt[index] = result == DI_OK ? now : 0;
        if (source == Device::Mouse)
            runtime.mouseOverflowAt = result == DI_BUFFEROVERFLOW ? now : 0;
    }
    const bool keyboardReady = fresh(now, runtime.cleanPollAt[static_cast<unsigned>(Device::Keyboard)], inputTimeout);
    const bool available = validContext && keyboardReady && result == DI_OK &&
        fresh(now, runtime.cleanPollAt[static_cast<unsigned>(Device::Mouse)], inputTimeout);
    const bool mouseRecovering = validContext && keyboardReady &&
        fresh(now, runtime.mouseOverflowAt, inputTimeout) &&
        (result == DI_OK || (source == Device::Mouse && result == DI_BUFFEROVERFLOW));
    const Phase before = runtime.input.phase();
    std::array<Event, overlay_input::kMaxInputEvents> original{};
    std::memcpy(original.data(), events, *count * sizeof(Event));
    if (validContext && source == Device::Keyboard && result == DI_OK && *count < capacity) {
        runtime.input.reconcile_releases(original.data(), *count,
            [](int vk) { return (GetAsyncKeyState(vk) & 0x8000) != 0; });
    }
    const bool drained = !runtime.pending[0].count && !runtime.pending[1].count;
    const bool releaseReady = before == Phase::Closing && runtime.quiet.ready(source, now,
        drained && focused && result == DI_OK && all_physical_controls_up(), original.data(), *count);
    if (before != Phase::Closing) runtime.quiet.reset();
    std::array<overlay_input::RoutedEvent, overlay_input::kMaxOutputEvents> routed;
    const auto filtered = runtime.input.process(source, original.data(), *count, available, releaseReady,
                                                routed.data(), routed.size(), now, mouseRecovering);
    if (filtered.overflow) {
        // Bounded input plus the statically sized output makes this impossible.
        runtime.disabled = true;
        close_input();
        return result;
    }
    for (size_t i = 0; i < filtered.count; ++i) {
        const auto& item = routed[i];
        auto& pending = runtime.pending[static_cast<unsigned>(item.device)];
        // A transition can add at most kMaxControls releases and one native
        // batch. Modal mode adds no events, and rearming waits for both drains.
        pending.append(item.event);
    }
    const auto inputCount = *count;
    *count = static_cast<DWORD>(runtime.pending[index].drain(events, capacity));
    if (source == Device::Mouse && before == Phase::Open && input_open()) {
        for (size_t i = 0; i < inputCount; ++i) feed_mouse(original[i]);
    }
    if (before == Phase::Open && !input_open()) close_input();
    const bool blocked = runtime.input.phase() != Phase::Closed || runtime.pending[0].count ||
        runtime.pending[1].count;
    gameplayBlocked.store(blocked, std::memory_order_release);
    runtime.requests->interactiveFrame.store(blocked ? now : 0, std::memory_order_release);
    return result;
}

HRESULT WINAPI keyboard(IDirectInputDevice8W* device, DWORD size, DIDEVICEOBJECTDATA* events,
                        DWORD* count, DWORD flags) noexcept {
    return buffer(Device::Keyboard, device, size, events, count, flags);
}

HRESULT WINAPI mouse(IDirectInputDevice8W* device, DWORD size, DIDEVICEOBJECTDATA* events,
                     DWORD* count, DWORD flags) noexcept {
    return buffer(Device::Mouse, device, size, events, count, flags);
}

} // namespace

bool sourcemovement::overlay_blocks_movement() {
    return gameplayBlocked.load(std::memory_order_acquire);
}

extern "C" __declspec(dllexport) DWORD WINAPI InitializeOverlayPrototype(const overlay::InitRequest* request) noexcept {
    if (!request || request->size != sizeof(*request) || request->protocolVersion != overlay::version ||
        request->engine != reinterpret_cast<uint64_t>(GetModuleHandleW(nullptr)) ||
        !valid_region(request->status, sizeof(overlay::Status), MEM_MAPPED, PAGE_READONLY) ||
        !valid_region(request->requests, sizeof(overlay::Requests), MEM_MAPPED, PAGE_READWRITE)) return 0;
    for (size_t i = 0; i < request->slots.size(); ++i) {
        const auto address = request->slots[i];
        if (!valid_region(address, sizeof(uintptr_t), MEM_PRIVATE, PAGE_READWRITE) ||
            std::find(request->slots.begin(), request->slots.begin() + i, address) != request->slots.begin() + i ||
            InterlockedCompareExchangePointer(reinterpret_cast<void* volatile*>(address), nullptr, nullptr))
            return 0;
    }
    if (request->decayGame || request->decayLua || request->decaySlot) {
        const auto address = request->decaySlot;
        if (!request->decayGame || !request->decayLua ||
            !valid_region(address, sizeof(uintptr_t), MEM_PRIVATE, PAGE_READWRITE) ||
            std::find(request->slots.begin(), request->slots.end(), address) != request->slots.end() ||
            InterlockedCompareExchangePointer(reinterpret_cast<void* volatile*>(address), nullptr, nullptr))
            return 0;
    }
    if (request->decayRenderer || request->decayWorldSlot) {
        const auto address = request->decayWorldSlot;
        if (!request->decaySlot || address == request->decaySlot ||
            request->decayRenderer != reinterpret_cast<uint64_t>(GetModuleHandleW(L"xrRender_R2.dll")) ||
            !request->decayRenderer ||
            !valid_region(address, sizeof(uintptr_t), MEM_PRIVATE, PAGE_READWRITE) ||
            std::find(request->slots.begin(), request->slots.end(), address) != request->slots.end() ||
            InterlockedCompareExchangePointer(reinterpret_cast<void* volatile*>(address), nullptr, nullptr))
            return 0;
    }
    const auto* status = reinterpret_cast<const overlay::Status*>(request->status);
    if (!overlay::valid_hotkey(status->hotkey) ||
        initializing.test_and_set(std::memory_order_acq_rel)) return 0;
    HMODULE self = nullptr;
    if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_PIN,
                            reinterpret_cast<LPCWSTR>(&InitializeOverlayPrototype), &self)) return 0;

    void* entries[] = {reinterpret_cast<void*>(&end_scene), reinterpret_cast<void*>(&reset),
        reinterpret_cast<void*>(&reset), reinterpret_cast<void*>(&keyboard), reinterpret_cast<void*>(&keyboard),
        reinterpret_cast<void*>(&mouse), reinterpret_cast<void*>(&mouse)};
    static_assert(std::size(entries) == overlay::SlotCount);
    runtime.status = status;
    runtime.requests = reinterpret_cast<overlay::Requests*>(request->requests);
    runtime.input = overlay_input::Gate(status->hotkey);
    for (size_t i = 0; i < request->slots.size(); ++i) {
        if (InterlockedCompareExchangePointer(reinterpret_cast<void* volatile*>(request->slots[i]), entries[i], nullptr))
            return 0;
    }
    if (request->decaySlot &&
        artifactdecay::initialize(request->decayGame, request->decayLua, request->decaySlot, status->heartbeat) &&
        request->decayWorldSlot) {
        engineBase = request->engine;
        gameBase = request->decayGame;
        r2Base = request->decayRenderer;
        sortedHud = reinterpret_cast<SortedHud>(r2Base + artifactdecay::boundary::sortedHud);
        InterlockedCompareExchangePointer(reinterpret_cast<void* volatile*>(request->decayWorldSlot),
                                          reinterpret_cast<void*>(&draw_before_sorted_hud), nullptr);
    }
    ready.store(true, std::memory_order_release);
    return overlay::initialized;
}
