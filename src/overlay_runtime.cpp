#include "overlay_graphics.h"
#include "rolling_load.h"
#include "diagnostics.h"
#include "artifact_decay_world_draw.h"
#include "overlay_input.h"
#include "overlay_protocol.h"
#include "source_movement.h"
#include "wiki_pda.h"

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
    uintptr_t rollingGame=0, rollingCore=0, rollingEngine=0;
    const Status* status = nullptr;
    Requests* requests = nullptr;
    Graphics graphics;
    wiki::Panel reader;
    Graphics::Frame frame;
    uint32_t pdaTabs = 0;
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
    uint64_t lastFrameUs = 0, lastSampleUs = 0;
    uint32_t lastInput = UINT32_MAX;
    bool lastFocus = false, lastAlive = false;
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

// Only the render thread that just drew the native PDA can expose the tab.
// Never keep a pointer to a game window or cursor past the native call.
thread_local wiki::Cursor pdaDraw{};
// A native tab or lost focus can hide our reader while the PDA still draws.
thread_local bool pdaPresent = false, inPda = false;
thread_local bool wikiDrawn = false;
uint64_t wikiGame = 0;
uint64_t wikiEngine = 0;
bool same_focused_window();
void close_input();

// Pinned xrGame's actor:alive() (0x78f3f0). Sample only in the PDA
// draw callback; never retain an actor or condition across frames.
bool pda_actor_alive() noexcept {
    __try {
        const auto actor = wiki::Pda::get<BYTE*>(reinterpret_cast<BYTE*>(wikiGame),0xd453c0);
        if (!actor || wiki::Pda::get<uint64_t>(actor,0) != wikiGame + 0xbd7cc0) return false;
        const auto condition = wiki::Pda::get<BYTE*>(actor,0x278);
        return condition && wiki::Pda::get<float>(condition,8) > 0.f;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

void render_pda(void* window, void(*children)(void*), wiki::Pda& pda) {
    pdaDraw = {};
    wikiDrawn = false;
    if (!ready.load(std::memory_order_acquire)) return children(window);
    bool active = false, eligible = false, editing = false, stashes = false, artifacts = false, items = false;
    int selection = -1;
    wiki::Cursor previous{};
    {
        CallbackLock lock;
        const auto now = GetTickCount64();
        // The native PDA can keep drawing after death. Treat that as
        // leaving the PDA, including the visit journal and pending clicks.
        pdaPresent = runtime.frameThread == GetCurrentThreadId() && pda_actor_alive();
        if (!pdaPresent && runtime.reader.active) close_input();
        active = runtime.reader.active;
        editing = runtime.reader.editing();
        stashes = runtime.reader.showingStashes;
        artifacts = runtime.reader.showingArtifacts;
        items = runtime.reader.showingItems;
        View view{};
        uint32_t ticket = 0;
        // A concurrent settings publication must not hide a running tab.
        if (runtime.status->view.read(view,ticket))
            runtime.pdaTabs = view.runningPatches & (PdaNotes | PdaWiki | PdaStashes | PdaArtifacts | PdaItems);
        pda.showItems = (runtime.pdaTabs & PdaItems)!=0;
        pda.showArtifacts = (runtime.pdaTabs & PdaArtifacts)!=0;
        pda.showStashes = (runtime.pdaTabs & PdaStashes)!=0;
        pda.showNotes = (runtime.pdaTabs & PdaNotes)!=0;
        pda.showWiki = (runtime.pdaTabs & PdaWiki)!=0;
        eligible = pdaPresent && !runtime.disabled &&
            host_alive(now) && same_focused_window() &&
            (active || runtime.input.phase() != Phase::Open);
        if (eligible && active && runtime.reader.selection >= 0) {
            if (fresh(now,runtime.frameAt,inputTimeout)) selection = runtime.reader.selection;
            previous = runtime.reader.cursor;
            close_input();
            active = false;
        }
    }
    // No engine callbacks under callbackLock. A selection can only be used
    // on the next verified draw, before any child iterators are live.
    if (!eligible || !pda.inspect(static_cast<BYTE*>(window)) || (active && stashes && !pda.showStashes) ||
        (active && artifacts && !pda.showArtifacts) || (active && items && !pda.showItems) ||
        !pda.locate(active || selection >= 0))
        return children(window);
    if (selection >= 0) {
        if (pda.accepts(previous,selection)) pda.select(selection);
        // A tab change may replace the active child. Revalidate before drawing.
        if (!pda.inspect(static_cast<BYTE*>(window)) || !pda.locate(false)) return children(window);
    }
    pda.draw(window,children,active,editing,stashes,artifacts,items);
    if (active && editing && !runtime.graphics.notebook.heading) {
        auto* device = wiki::Pda::get<IDirect3DDevice9*>(reinterpret_cast<BYTE*>(wikiEngine),0x14b900);
        try {
            if (device) runtime.graphics.notebook.font.capture(*device,pda.font);
        } catch (...) {} // The editor can also use its fallback font.
    }
    pdaDraw = pda.strip;
}

void draw_pda(void* window) {
    wiki::Pda pda{wikiGame,wikiEngine};
    render_pda(window,reinterpret_cast<void(*)(void*)>(wikiGame+0xb1f290),pda);
}

HRESULT WINAPI end_scene(IDirect3DDevice9* device) noexcept;
HRESULT WINAPI reset(IDirect3DDevice9* device, D3DPRESENT_PARAMETERS* parameters) noexcept;
HRESULT WINAPI keyboard(IDirectInputDevice8W* device, DWORD size, DIDEVICEOBJECTDATA* events,
                        DWORD* count, DWORD flags) noexcept;
HRESULT WINAPI mouse(IDirectInputDevice8W* device, DWORD size, DIDEVICEOBJECTDATA* events,
                     DWORD* count, DWORD flags) noexcept;
bool input_open();

bool same_focused_window() {
    return runtime.frame.window && GetForegroundWindow() == runtime.frame.window &&
        !IsIconic(runtime.frame.window);
}

bool input_open() { return runtime.input.phase() == Phase::Open; }

void close_input() {
    if (runtime.reader.showingNotes) runtime.graphics.notebook.flush(runtime.requests->notebook);
    runtime.reader.close();
    runtime.requests->wikiFrame.store(0, std::memory_order_release);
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

// Draw after native hints, but before the unclipped, game-owned cursor.
// Only a matching PDA draw on this thread can authorize the browser pass.
void draw_before_cursor(BYTE* widget) noexcept {
    const auto table = wiki::Pda::get<BYTE*>(widget,0);
    const auto draw = wiki::Pda::get<wiki::Pda::Update>(table,0x18);
    if (pdaDraw.visible && !wikiDrawn && ready.load(std::memory_order_acquire)) {
        CallbackLock lock;
        const auto now = GetTickCount64();
        if (runtime.reader.active && input_open() && !runtime.disabled &&
            runtime.frameThread == GetCurrentThreadId() && host_alive(now) && same_focused_window()) {
            try {
                // HW.pDevice is the same slot loaded by the verified EndScene site.
                auto* device = wiki::Pda::get<IDirect3DDevice9*>(reinterpret_cast<BYTE*>(wikiEngine),0x14b900);
                Graphics::Frame frame{};
                if (device && runtime.graphics.inspect(*device,frame) && frame.window == runtime.frame.window &&
                    frame.width == runtime.frame.width && frame.height == runtime.frame.height) {
                    runtime.reader.cursor = pdaDraw;
                    if (runtime.reader.editing()) {
                        runtime.graphics.pdaTabs=runtime.pdaTabs;
                        wikiDrawn = runtime.graphics.draw_notes(*device,frame,now,pdaDraw,*runtime.status,*runtime.requests,
                                                               runtime.reader.showingStashes,runtime.reader.showingArtifacts,runtime.reader.showingItems);
                        if (wikiDrawn && runtime.graphics.stashes.jump_to_items() && (runtime.pdaTabs&PdaItems)) {
                            if (runtime.reader.showingNotes) runtime.graphics.notebook.flush(runtime.requests->notebook);
                            runtime.graphics.close();
                            runtime.graphics.stashes.open_item();
                            runtime.reader.close();
                            runtime.reader.open(float(frame.width),float(frame.height),false,false,false,true);
                        }
                    } else {
                        wiki::Offer offer{};
                        uint32_t ticket = 0;
                        runtime.status->wikiOffer.read(offer,ticket);
                        wikiDrawn = runtime.graphics.draw_wiki(*device,frame,now,runtime.reader,offer);
                    }
                }
            } catch (...) {
                runtime.disabled = true;
            }
        }
    }
    // Never call game code while holding callbackLock.
    draw(widget);
}

// Called under the existing callback lock. Intervals include all CPU time
// between EndScene callbacks (menus, loads, focus loss and waits included).
void record_frame(diagnostics::Ring& ring, uint64_t tick, bool pda) noexcept {
    const auto at = diagnostics::now();
    if (runtime.lastFrameUs) ring.add(at, diagnostics::Frame, at - runtime.lastFrameUs);
    runtime.lastFrameUs = at;
    const bool sample = !runtime.lastSampleUs || at - runtime.lastSampleUs >= 1'000'000;
    const bool focused = runtime.frameAt != 0;
    const auto beat = runtime.status->heartbeat.load(std::memory_order_acquire);
    const bool alive = fresh(tick, beat, hostTimeout);
    const uint32_t state = uint32_t(runtime.input.phase()) | (runtime.reader.active ? 4u : 0u) |
        (pda ? 8u : 0u) | (runtime.disabled ? 16u : 0u) |
        (fresh(tick, runtime.cleanPollAt[0], inputTimeout) ? 32u : 0u) |
        (fresh(tick, runtime.cleanPollAt[1], inputTimeout) ? 64u : 0u) |
        (fresh(tick, runtime.mouseOverflowAt, inputTimeout) ? 128u : 0u);
    if (sample || alive != runtime.lastAlive)
        ring.add(at, diagnostics::Heartbeat, beat && beat <= tick ? tick - beat : UINT32_MAX);
    if (sample || focused != runtime.lastFocus) ring.add(at, diagnostics::Focus, focused);
    if (sample || state != runtime.lastInput) ring.add(at, diagnostics::Input, state);
    if (sample) runtime.lastSampleUs = at;
    runtime.lastFocus = focused;
    runtime.lastInput = state;
    runtime.lastAlive = alive;
}

HRESULT WINAPI end_scene(IDirect3DDevice9* device) noexcept {
    if (ready.load(std::memory_order_acquire)) {
        CallbackLock lock;
        const auto now = GetTickCount64();
        const auto thread = GetCurrentThreadId();
        const auto pda = pdaDraw;
        if (inPda && !pdaPresent) stash::end_visit();
        inPda = pdaPresent;
        pdaPresent = false;
        const bool drawn = wikiDrawn;
        pdaDraw = {};
        wikiDrawn = false;
        runtime.reader.cursor = {};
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
                auto& graphics=runtime.graphics;
                if (graphics.stashes.observing && !runtime.pdaTabs) {
                    View view{};
                    uint32_t ticket=0;
                    if (runtime.status->view.read(view,ticket))
                        runtime.pdaTabs=view.runningPatches & (PdaNotes|PdaWiki|PdaStashes|PdaArtifacts|PdaItems);
                }
                if (input_open() || pda.visible || hud || now<graphics.completionUntil || runtime.input.waiting_for_mouse(now) ||
                    !fresh(now, runtime.lastInspect, 100)) {
                    runtime.lastInspect = now;
                    if (!runtime.graphics.inspect(*device, runtime.frame)) runtime.frame = {};
                }
                runtime.frameAt = same_focused_window() ? now : 0;
                if (runtime.frameAt && graphics.stashes.observing) {
                    graphics.stashes.connect((runtime.pdaTabs&PdaNotes)?&graphics.notebook:nullptr,
                        runtime.status->notebook,runtime.requests->notebook,runtime.status->stashNames,
                        runtime.requests->stashNames,(runtime.pdaTabs&PdaItems)!=0);
                    const bool gameplay=!inPda && !pda.visible && !input_open();
                    graphics.notify(graphics.stashes.update_goals(now,gameplay),now,gameplay);
                }
                if (!runtime.frameAt || (previousWindow && previousWindow != runtime.frame.window)) {
                    close_input();
                } else if (runtime.reader.active) {
                    // A missing cursor pass must not leave an invisible browser capturing input.
                    if (!drawn || !pda.visible || !input_open()) close_input();
                    else {
                        runtime.reader.cursor = pda;
                        runtime.requests->interactiveFrame.store(now, std::memory_order_release);
                        runtime.requests->wikiFrame.store(runtime.reader.editing() ? 0 : now, std::memory_order_release);
                    }
                } else if (input_open()) {
                    runtime.requests->interactiveFrame.store(now, std::memory_order_release);
                    runtime.requests->panelFrame.store(now, std::memory_order_release);
                    if (!runtime.graphics.draw(*device, runtime.frame, now, *runtime.status, *runtime.requests, decay))
                        close_input();
                    else if (runtime.graphics.picker.active) {
                        runtime.graphics.picker.transfer(runtime.graphics.choice,runtime.status->saves,
                                                         runtime.requests->saves,now);
                        runtime.graphics.choice=-1;
                    }
                } else if (runtime.input.phase() == Phase::Closed && pda.visible) {
                    runtime.reader.cursor = pda;
                } else if (runtime.input.phase() == Phase::Closed && (hud || now<graphics.completionUntil)) {
                    runtime.graphics.draw_decay_hud(*device, runtime.frame, now, hud);
                }
            } catch (...) {
                runtime.disabled = true;
                runtime.frameAt = 0;
                close_input();
            }
        }
        if (auto* ring = diagnostics::active.load()) record_frame(*ring, now, inPda);
    }
    const auto result = device->EndScene();
    if (FAILED(result)) diagnostics::mark(diagnostics::EndSceneFailure, uint32_t(result));
    return result;
}

HRESULT WINAPI reset(IDirect3DDevice9* device, D3DPRESENT_PARAMETERS* parameters) noexcept {
    const bool observe = ready.load(std::memory_order_acquire);
    if (observe) {
        CallbackLock lock;
        runtime.frameAt = runtime.lastInspect = 0;
        pdaDraw = {};
        wikiDrawn = false;
        runtime.quiet.reset();
        close_input();
        runtime.graphics.invalidate_before_reset(*device);
    }
    diagnostics::mark(diagnostics::Reset);
    const HRESULT result = device->Reset(parameters);
    diagnostics::mark(diagnostics::ResetResult, uint32_t(result));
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

// Same gameplay gates as Autowalk, sampled on the verified engine thread.
bool rolling_context(rolling::Profile& profile) noexcept {
    const auto game=runtime.rollingGame,core=runtime.rollingCore,exe=runtime.rollingEngine;
    if (!game || !core || !exe) return false;
    __try {
        const auto ptr=[](uintptr_t address){return *reinterpret_cast<const uintptr_t*>(address);};
        if (*reinterpret_cast<const int*>(core+0x82628) ||
            *reinterpret_cast<const int*>(exe+0x14ad44)!=1 ||
            *reinterpret_cast<const BYTE*>(game+0xd43a0f)) return false;
        const auto level=ptr(exe+0x14b3b0),actor=ptr(game+0xd453c0),input=ptr(exe+0x14b388);
        if (!level || !actor || !input || ptr(level+0x30)!=actor) return false;
        const auto begin=ptr(input+0x468),end=ptr(input+0x470);
        if (!begin || end<=begin || end-begin>1024 || ptr(end-8)!=level+0x10 ||
            ptr(level+0x10)!=game+0xbd4f70) return false;
        const auto hud=ptr(level+0x1f8);
        if (!hud || ptr(hud)!=game+0xc51ad0) return false;
        const auto ui=ptr(hud+0x18);
        if (!ui || ptr(ui+0x18)!=ptr(ui+0x20)) return false;
        memcpy(profile.name,reinterpret_cast<const void*>(core+0x82630+0x652),sizeof profile.name);
        return profile.name[0] && memchr(profile.name,0,sizeof profile.name);
    } __except(EXCEPTION_EXECUTE_HANDLER) { return false; }
}

// Read the live primary and secondary bindings on the engine input thread.
// The action/descriptor layout is shared with Autowalk's StateReader.
overlay_input::ScreenshotKeys screenshot_keys(uintptr_t game) noexcept {
    overlay_input::ScreenshotKeys keys{};
    if (!game) return keys;
    constexpr unsigned action = 48;
    const auto descriptor = game + 0xd16400 + action * 16;
    const auto row = reinterpret_cast<const uintptr_t*>(game + 0xd44a70 + action * 24);
    __try {
        if (row[0] != descriptor || *reinterpret_cast<const int*>(descriptor + 8) != action ||
            *reinterpret_cast<const uintptr_t*>(descriptor) != game + 0xbd69b8 ||
            std::memcmp(reinterpret_cast<const void*>(game + 0xbd69b8), "screenshot", 11)) return {};
        for (int i = 1; i <= 2; ++i) {
            const auto key = row[i];
            if (!key) continue;
            if (key < game + 0xd16000 || key > game + 0xd63fa8 - 12 || key % 8) return {};
            const auto scan = *reinterpret_cast<const unsigned*>(key + 8);
            if (scan && scan < keys.size()) keys[scan] = true;
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return {};
    }
    return keys;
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
            const bool editing = runtime.reader.editing();
            runtime.input.set_scan_to_vk(make_scan_to_vk(layout), editing);
            runtime.quiet.reset();
            if (editing) runtime.graphics.notes_layout();
            else close_input();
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
    // Match CUICursor::UpdateCursorPosition, including OS mouse acceleration.
    // Freeze a pending tab click until it is consumed by draw_pda.
    auto& cursor = runtime.reader.cursor;
    if (validContext && source == Device::Mouse && *count && cursor.visible &&
        runtime.reader.selection < 0) {
        POINT pt{};
        if (GetCursorPos(&pt) && runtime.frame.width && runtime.frame.height) {
            cursor.x = std::clamp(pt.x * (1024.f/runtime.frame.width),0.f,1024.f);
            cursor.y = std::clamp(pt.y * (768.f/runtime.frame.height),0.f,768.f);
        } else {
            cursor.visible = false;
            if (runtime.reader.active) close_input();
        }
    }
    const bool openReader = available && before == Phase::Closed && source == Device::Mouse &&
        runtime.reader.cursor.over_tab() && !runtime.input.waiting_for_mouse(now) &&
        std::any_of(original.begin(), original.begin()+*count, [](const Event& e) {
            return e.offset == DIMOFS_BUTTON0 && (e.data & overlay_input::kPressed);
        });
    // Mouse overflow loses transitions, not focus. Keep a visible editor
    // modal and discard the incomplete batch. Still close on keyboard loss,
    // missing frames, focus changes or an expired launcher heartbeat.
    const bool recoverEditor = mouseRecovering && runtime.reader.active && runtime.reader.editing() && input_open();
    const bool discardMouse = recoverEditor && source == Device::Mouse;
    if (discardMouse) {
        runtime.graphics.cancel_editor_mouse();
        runtime.reader.pressing = false;
    }
    const auto screenshots = (available || recoverEditor) && runtime.reader.active && source == Device::Keyboard && *count
        ? screenshot_keys(wikiGame) : overlay_input::ScreenshotKeys{};
    rolling::Profile profile{};
    const auto trigger=runtime.rollingGame && available && before==Phase::Closed && !openReader &&
        *count && !cursor.visible && rolling_context(profile) ?
        overlay_input::quickload_trigger(runtime.rollingGame) : overlay_input::ModalTrigger{};
    const auto filtered = runtime.input.process(source, original.data(), *count, available || recoverEditor, releaseReady,
                                                routed.data(), routed.size(), now, mouseRecovering,
                                                openReader, runtime.reader.active, runtime.reader.editing(), screenshots,trigger);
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
        // batch. Screenshot forwarding adds at most one event per input;
        // rearming waits for both drains.
        pending.append(item.event);
    }
    const auto inputCount = discardMouse ? 0u : *count;
    *count = static_cast<DWORD>(runtime.pending[index].drain(events, capacity));
    if (filtered.openedPicker && input_open()) {
        runtime.graphics.picker.open(runtime.requests->saves,profile);
    } else if (runtime.graphics.picker.active && source==Device::Keyboard && input_open()) {
        for (size_t i=0;i<inputCount;++i)
            if (original[i].data & overlay_input::kPressed) runtime.graphics.picker.key(original[i].offset);
    } else if (openReader && input_open()) {
        runtime.reader.open(float(runtime.frame.width), float(runtime.frame.height), cursor.over_notes(),cursor.over_stashes(),cursor.over_artifacts(),cursor.over_items());
    } else if (runtime.reader.active && input_open()) {
        for (size_t i = 0; i < inputCount; ++i) {
            const auto& e = original[i];
            if (source == Device::Keyboard && e.offset < screenshots.size() && screenshots[e.offset]) continue;
            auto& reader = runtime.reader;
            if (reader.selection>=0) break;
            const bool down = (e.data & overlay_input::kPressed)!=0;
            if (source==Device::Mouse && e.offset==DIMOFS_BUTTON0) {
                if (down && reader.pressing) continue;
                reader.pressing = down;
                if (down && cursor.over_tab()) {
                    if (reader.showingNotes!=cursor.over_notes() || reader.showingStashes!=cursor.over_stashes() ||
                        reader.showingArtifacts!=cursor.over_artifacts() || reader.showingItems!=cursor.over_items()) {
                        const auto saved = cursor;
                        if (reader.showingNotes) runtime.graphics.notebook.flush(runtime.requests->notebook);
                        runtime.graphics.close();
                        reader.close();
                        runtime.requests->wikiFrame.store(0);
                        reader.cursor = saved;
                        reader.open(float(runtime.frame.width),float(runtime.frame.height),saved.over_notes(),saved.over_stashes(),saved.over_artifacts(),saved.over_items());
                        reader.pressing = true;
                    }
                    continue;
                }
                if (down && cursor.native_tab()>=0) {
                    reader.selection = cursor.native_tab();
                    break;
                }
            }
            if (reader.editing()) {
                if (source==Device::Mouse)
                    runtime.graphics.notes_mouse(cursor.x*runtime.frame.width/1024,cursor.y*runtime.frame.height/768,
                                                 e.offset,static_cast<LONG>(e.data),true);
                else runtime.graphics.notes_key(e.offset,down,runtime.keyboardLayout,now);
            } else if (!(source==Device::Mouse ? reader.mouse(e.offset,static_cast<LONG>(e.data))
                                               : reader.key(e.offset,down,runtime.keyboardLayout))) {
                close_input();
                break;
            }
        }
    } else if (source == Device::Mouse && before == Phase::Open && input_open()) {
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
    const auto hr=buffer(Device::Keyboard, device, size, events, count, flags);
    if (hr!=DI_OK || !ready.load(std::memory_order_acquire) ||
        GetCurrentThreadId()!=rolling::route.thread || flags || size!=sizeof(Event)) return hr;
    rolling::Bytes bytes;
    rolling::Profile profile{};
    {
        CallbackLock lock;
        auto& picker=runtime.graphics.picker;
        if (!picker.active || picker.queued.empty() || !input_open()) return hr;
        if (!host_alive(GetTickCount64()) || !same_focused_window() ||
            !rolling_context(profile) || !picker.same_profile(profile)) {
            close_input();
            return hr;
        }
        bytes.swap(picker.queued);
    }
    // The native command may invoke engine callbacks. Never hold the overlay
    // lock across it, or dispatch from a renderer/launcher worker thread.
    const bool dispatched=rolling::route.dispatch(std::move(bytes),profile.name);
    CallbackLock lock;
    if (dispatched) close_input();
    else runtime.graphics.picker.failed();
    return hr;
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
    if (request->observeDecay>1 || request->observeStashes>1 ||
        (request->observeStashes && !request->wikiSlot) ||
        bool(request->decaySlot)!=bool(request->observeDecay || request->observeStashes) ||
        (request->decayWorldSlot && !request->observeDecay)) return 0;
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
    if (request->wikiGame || request->wikiSlot || request->wikiCursorSlot) {
        if (!request->wikiGame || request->wikiGame != reinterpret_cast<uint64_t>(GetModuleHandleW(L"xrGame.dll")) ||
            request->wikiSlot == request->wikiCursorSlot) return 0;
        for (auto address : {request->wikiSlot, request->wikiCursorSlot}) {
            if (!valid_region(address, sizeof(uintptr_t), MEM_PRIVATE, PAGE_READWRITE) ||
                address == request->decaySlot || address == request->decayWorldSlot ||
                std::find(request->slots.begin(), request->slots.end(), address) != request->slots.end() ||
                InterlockedCompareExchangePointer(reinterpret_cast<void* volatile*>(address), nullptr, nullptr))
                return 0;
        }
    }
    const auto* status = reinterpret_cast<const overlay::Status*>(request->status);
    if (request->recorder && (request->recorder == request->requests ||
        !valid_region(request->recorder, sizeof(diagnostics::Ring), MEM_MAPPED, PAGE_READWRITE)))
        return 0;
    if (request->rollingGame || request->rollingCore || request->rollingThread) {
        const auto& slots=request->rollingSlots;
        for (size_t i=0;i<slots.size();++i) {
            const auto slot=slots[i];
            if (!valid_region(slot,sizeof(uintptr_t),MEM_PRIVATE,PAGE_READWRITE) ||
                std::find(slots.begin(),slots.begin()+i,slot)!=slots.begin()+i ||
                std::find(request->slots.begin(),request->slots.end(),slot)!=request->slots.end() ||
                slot==request->wikiSlot || slot==request->wikiCursorSlot ||
                slot==request->decaySlot || slot==request->decayWorldSlot ||
                InterlockedCompareExchangePointer(reinterpret_cast<void* volatile*>(slot),nullptr,nullptr)) return 0;
        }
        if (!request->rollingGame || !request->rollingCore ||
            request->rollingGame!=reinterpret_cast<uintptr_t>(GetModuleHandleW(L"xrGame.dll")) ||
            request->rollingCore!=reinterpret_cast<uintptr_t>(GetModuleHandleW(L"xrCore.dll"))) return 0;
    } else if (request->rollingSlots!=decltype(request->rollingSlots){}) return 0;
    if ((!overlay::valid_hotkey(status->hotkey) &&
         !((request->wikiSlot || request->recorder || request->rollingGame) && status->hotkey == overlay::Hotkey{})) ||
        initializing.test_and_set(std::memory_order_acq_rel)) return 0;
    HMODULE self = nullptr;
    if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_PIN,
                            reinterpret_cast<LPCWSTR>(&InitializeOverlayPrototype), &self)) return 0;

    void* entries[] = {reinterpret_cast<void*>(&end_scene), reinterpret_cast<void*>(&reset),
        reinterpret_cast<void*>(&reset), reinterpret_cast<void*>(&keyboard), reinterpret_cast<void*>(&keyboard),
        reinterpret_cast<void*>(&mouse), reinterpret_cast<void*>(&mouse)};
    static_assert(std::size(entries) == overlay::SlotCount);
    runtime.status = status;
    runtime.rollingGame=request->rollingGame;
    runtime.rollingEngine=request->engine;
    runtime.rollingCore=request->rollingCore;
    if (request->rollingGame && !rolling::initialize(*request)) return 0;
    runtime.requests = reinterpret_cast<overlay::Requests*>(request->requests);
    runtime.input = overlay_input::Gate(status->hotkey);
    if (request->wikiSlot) {
        wchar_t exe[1024];
        auto count = GetModuleFileNameW(nullptr,exe,_countof(exe));
        if (count && count<_countof(exe)) runtime.graphics.stashes.icons.prepare(exe,request->observeStashes!=0);
        wikiGame = request->wikiGame;
        wikiEngine = request->engine;
        if (InterlockedCompareExchangePointer(reinterpret_cast<void* volatile*>(request->wikiSlot),
                                             reinterpret_cast<void*>(&draw_pda), nullptr)) return 0;
        if (InterlockedCompareExchangePointer(reinterpret_cast<void* volatile*>(request->wikiCursorSlot),
                                             reinterpret_cast<void*>(&draw_before_cursor), nullptr)) return 0;
    }
    for (size_t i = 0; i < request->slots.size(); ++i) {
        if (InterlockedCompareExchangePointer(reinterpret_cast<void* volatile*>(request->slots[i]), entries[i], nullptr))
            return 0;
    }
    const bool observing = request->decaySlot &&
        artifactdecay::initialize(request->decayGame, request->decayLua, request->decaySlot, status->heartbeat,
                                  request->observeDecay!=0, request->observeStashes!=0);
    runtime.graphics.stashes.observing = observing && request->observeStashes;
    if (observing && request->decayWorldSlot) {
        engineBase = request->engine;
        gameBase = request->decayGame;
        r2Base = request->decayRenderer;
        sortedHud = reinterpret_cast<SortedHud>(r2Base + artifactdecay::boundary::sortedHud);
        InterlockedCompareExchangePointer(reinterpret_cast<void* volatile*>(request->decayWorldSlot),
                                          reinterpret_cast<void*>(&draw_before_sorted_hud), nullptr);
    }
    diagnostics::active.store(reinterpret_cast<diagnostics::Ring*>(request->recorder), std::memory_order_release);
    ready.store(true, std::memory_order_release);
    return overlay::initialized;
}
