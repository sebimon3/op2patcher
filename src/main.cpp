#include <algorithm>
#include <cctype>
#include <charconv>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <optional>
#include <sstream>
#include <string>
#include <string_view>
#include <vector>

#include <windows.h>
#include <dwmapi.h>
#include <d3d9.h>

#include "imgui.h"
#include "imgui_internal.h"
#include "backends/imgui_impl_win32.h"
#include "backends/imgui_impl_dx9.h"

#include "mini_json.h"
#include "notes_store.h"
#include "save_browser.h"
#include "save_history.h"
#include "rolling_host.h"
#include "launcher_resource.h"
#include "patcher.h"
#include "fov_controller.h"
#include "autowalk.h"
#include "style.h"
#include "game_paths.h"
#include "crosshair_config.h"
#include "crosshair_live_session.h"
#include "crosshair_geometry.h"
#include "crosshair_appearance_ui.h"
#include "head_bob.h"
#include "loading_screen.h"
#include "quickload.h"
#include "source_movement.h"
#include "source_movement_math.h"
#include "overlay_session.h"
#include "diagnostic_recorder.h"
#include "wiki_host.h"
#include "artifact_decay_config.h"
#include "artifact_decay_ui.h"
#include "third_person_config.h"
#include "third_person_live_session.h"
#include "third_person_ui.h"

extern IMGUI_IMPL_API LRESULT ImGui_ImplWin32_WndProcHandler(HWND hWnd, UINT msg, WPARAM wParam, LPARAM lParam);

static const char* WINDOW_TITLE = "OP2.2 Patch Manager";
static const int WINDOW_W = 1280;
static const int WINDOW_H = 720;
static const float PATCH_ROW_HEIGHT = 22.0f;
static const float TOP_SECTION_GAP = 4.0f;
static const ImVec4 TEXT_MUTED(0.55f, 0.50f, 0.50f, 1.0f);
static const ImVec4 TEXT_SUCCESS(0.20f, 1.0f, 0.35f, 1.0f);
static const ImVec4 TEXT_WARNING(1.0f, 0.65f, 0.30f, 1.0f);
static const ImVec4 TEXT_ERROR(1.0f, 0.25f, 0.25f, 1.0f);

static HWND g_hwnd = nullptr;
static IDirect3D9* g_d3d = nullptr;
static IDirect3DDevice9* g_device = nullptr;
static D3DPRESENT_PARAMETERS g_pp{};

struct AppState {
    std::vector<JsonValue> definitions;
    std::vector<bool> enabled;
    std::vector<LogLine> log;
    char exePath[MAX_PATH] = "";
    char workingDir[MAX_PATH] = "";
    std::string status = "Ready.";
    std::string launchStatus = "No launch attempted yet.";
    std::string fovWarning;
    bool statusIsError = false;
    bool launchFailed = false;
};
static AppState g_app;

// One controller for the whole app; its lifetime is independent of tab selection
// and of the ImGui/D3D render state.
static fov::Controller g_fov;
// Owns the launched child handle independently of Dynamic FOV and keeps the
// single-game session guard active even when Autowalk itself is disabled.
static autowalk::Controller g_autowalk;

static fov::Settings g_fovOpts;
static autowalk::Settings g_autowalkOpts;
static float g_sourceAirAcceleration = sourcemovement::airAcceleration;
static artifactdecay::Options g_artifactDecayOptions;
static crosshair::Settings g_crosshairOpts;
static thirdperson::Settings g_viewSettings;
static thirdperson::LiveSession g_viewLive;
static std::optional<thirdperson::Settings> g_desktopViewDraft;
static bool g_viewTabVisible = false;
static bool g_overlayViewPreview = false;
static std::string g_viewWarning;
static int g_unarmedScaleInstalled = 0;
static crosshair::LiveSession g_crosshairLive;
static overlay::Session g_overlay;
static diagnostics::Recorder g_recorder;
static history::Monitor g_history;
static rolling::Host g_slots;
static hotkeys::Binding g_overlayHotkey;
static std::string g_overlayWarning;
static wiki::Host g_wiki;
static DWORD g_overlayPid = 0;
static uint32_t g_overlayRunningPatches = 0;
static notes::Store g_notes;
static notes::Store g_stashNames;

static void finish_notes() {
    auto* status = g_overlay.status();
    if (!status) return;
    const auto* requests = g_overlay.requests();
    const auto now = GetTickCount64();
    const auto deadline = now+2500;
    const bool settings = g_overlayRunningPatches & (overlay::PdaNotes | overlay::PdaStashes | overlay::PdaArtifacts | overlay::PdaItems);
    // Queue both final snapshots before waiting so a slow drive gets the
    // entire shutdown budget for each file.
    if (settings) g_stashNames.tick(status->stashNames,requests->stashNames,now,true,now);
    if ((g_overlayRunningPatches & overlay::PdaNotes) &&
        !g_notes.tick(status->notebook,requests->notebook,now,true,deadline))
        g_app.log.push_back({"PDA edits not confirmed saved. Check notes.json and its backup.",true});
    if (settings && !g_stashNames.tick(status->stashNames,requests->stashNames,now,true,deadline))
        g_app.log.push_back({"PDA settings not confirmed saved. Check stashes.json and its backup.",true});
}
static std::optional<float> g_fovBeforeDrag;
static std::optional<int32_t> g_reticlePreviewScale;
static std::optional<float> g_desktopSpreadPreview;
static bool g_desktopSpreadVisible = false;
static bool g_unarmedTextureInstalled = false;
static std::string g_textureExportStatus;
static std::string g_crosshairWarning;
static crosshair::Target g_crosshairTarget = crosshair::Target::Armed;
static crosshair::Background g_crosshairBackground = crosshair::Background::Dark;
static int g_crosshairPreviewZoom = 1;
static int g_crosshairSampleSpread = 0;
static bool g_crosshairCenterGuide = false;
static std::string g_autowalkWarning;
static hotkeys::Capture g_keyCapture;
enum class CaptureTarget { None, FovAction, AutowalkToggle, OverlayToggle, ExportReport };
static CaptureTarget g_captureTarget = CaptureTarget::None;
static int g_captureAction = -1;
static bool g_openCapture = false;
static std::string g_captureMessage;

static void set_status(const std::string& message, bool error = false) {
    g_app.status = message;
    g_app.statusIsError = error;
}

static void text_disabled_wrapped(const char* text) {
    ImGui::PushStyleColor(ImGuiCol_Text, TEXT_MUTED);
    ImGui::TextWrapped("%s", text);
    ImGui::PopStyleColor();
}

static void text_colored_wrapped(const ImVec4& color, const char* text) {
    ImGui::PushStyleColor(ImGuiCol_Text, color);
    ImGui::TextWrapped("%s", text);
    ImGui::PopStyleColor();
}

static const char* fov_action_name(int action);
static void cancel_overlay_preview();

static std::string app_dir() {
    char path[MAX_PATH]{};
    GetModuleFileNameA(nullptr, path, MAX_PATH);
    std::string s(path);
    size_t slash = s.find_last_of("\\/");
    return slash == std::string::npos ? s : s.substr(0, slash);
}

static std::filesystem::path exported_texture_path() {
    wchar_t path[MAX_PATH]{};
    const DWORD length = GetModuleFileNameW(nullptr, path, MAX_PATH);
    if (!length || length >= MAX_PATH) return {};
    return std::filesystem::path(path).parent_path() / crosshair::exportedTextureName;
}

static bool save_armed_texture(bool replace, std::string& result) {
    const auto path = exported_texture_path();
    if (path.empty()) {
        result = "Cannot find the launcher directory.";
        return false;
    }
    crosshair::TexturePixels pixels{};
    if (!crosshair::bake_texture(crosshair::appearance_for(g_crosshairOpts, crosshair::Target::Armed), pixels, result) ||
        !crosshair::save_texture(path, pixels, replace, result)) return false;
    result = "Saved unarmed-reticle.dds beside the launcher. Select it on the Unarmed page.";
    return true;
}

static bool exported_texture_exists() {
    const auto path = exported_texture_path();
    return !path.empty() && GetFileAttributesW(path.c_str()) != INVALID_FILE_ATTRIBUTES;
}

static void export_armed_texture() {
    const bool replace = exported_texture_exists();
    if (replace && MessageBoxW(g_hwnd, L"Replace the existing unarmed-reticle.dds beside the launcher?",
                                L"Export Armed reticle", MB_YESNO | MB_DEFBUTTON2) != IDYES) return;
    save_armed_texture(replace, g_textureExportStatus);
}

static std::string join_path(const std::string& dir, const std::string& name) {
    return dir + "\\" + name;
}

static std::string read_file(const std::string& path) {
    std::ifstream f(path, std::ios::binary);
    if (!f) return "";
    std::ostringstream ss;
    ss << f.rdbuf();
    return ss.str();
}

static uint32_t overlay_patch(const std::string& id) {
    if (id == "focus_pause") return overlay::FocusPause;
    if (id == "cursor_clip") return overlay::CursorClip;
    if (id == "fix_clipped_cursor") return overlay::RoundedCursor;
    if (id == "windows_keyboard_layout") return overlay::WindowsLayout;
    if (id == headbob::patchId) return overlay::ZeroHeadBob;
    if (id == artifactdecay::patchId) return overlay::ArtifactDecay;
    if (id == loading::patchId) return overlay::LoadingScreen;
    if (id == quickload::patchId) return overlay::Quickload;
    if (id == "pda_wiki") return overlay::PdaWiki;
    if (id == "pda_notes") return overlay::PdaNotes;
    if (id == "pda_stashes") return overlay::PdaStashes;
    if (id == "pda_artifacts") return overlay::PdaArtifacts;
    if (id == "pda_items") return overlay::PdaItems;
    if (id == sourcemovement::patchId) return overlay::SourceAirStrafing;
    if (id == sourcemovement::hopPatchId) return overlay::SourceBunnyHopping;
    if (id == sourcemovement::holdPatchId) return overlay::SourceHoldToHop;
    if (id == thirdperson::patchId) return overlay::BetterThirdPerson;
    return 0;
}

static constexpr uint32_t sourceMovementPatches =
    overlay::SourceAirStrafing | overlay::SourceBunnyHopping | overlay::SourceHoldToHop;

static size_t overlay_patch_index(uint32_t bit) {
    for (size_t i = 0; i < g_app.definitions.size(); ++i) {
        if (overlay_patch(g_app.definitions[i].str("id")) == bit) return i;
    }
    return g_app.enabled.size();
}

static bool patch_enabled(uint32_t bit) {
    const auto index = overlay_patch_index(bit);
    return index < g_app.enabled.size() && g_app.enabled[index];
}

static void load_definitions() {
    std::string text = read_file(join_path(app_dir(), "patches.json"));
    JsonValue root;
    std::string err;
    if (text.empty() || !json_parse(text, root, err) || root.type != JsonValue::Array) {
        g_app.log.push_back({"Could not load patches.json: " + (err.empty() ? "file missing or invalid" : err), true});
        return;
    }
    g_app.definitions.clear();
    for (const JsonValue& def : root.array) {
        const std::string id = def.str("id");
        if (id != "dynamic_fov" && id != "wide_fov_render") g_app.definitions.push_back(def);
    }
    g_app.enabled.assign(g_app.definitions.size(), false);
}

static void autodetect_paths() {
    const game_paths::Paths paths = game_paths::autodetect(app_dir());
    std::snprintf(g_app.exePath, MAX_PATH, "%s", paths.gameExe.c_str());
    std::snprintf(g_app.workingDir, MAX_PATH, "%s", paths.workingDir.c_str());
}

static bool valid_binding_value(const JsonValue* value) {
    if (!value || value->type != JsonValue::Array || value->array.size() > hotkeys::kMaxKeys) return false;
    hotkeys::Binding candidate;
    for (const JsonValue& key : value->array) {
        if (key.type != JsonValue::Number || !std::isfinite(key.number) ||
            key.number < 8 || key.number > 254 || (double)(int)key.number != key.number) return false;
        candidate.keys.push_back((int)key.number);
    }
    return hotkeys::normalize(candidate);
}

static bool overlay_key_conflicts(const hotkeys::Binding& binding) {
    if (autowalk::conflicts(g_autowalkOpts.toggle, binding)) return true;
    return std::any_of(g_fovOpts.bindings.begin(), g_fovOpts.bindings.end(),
                       [&](const auto& other) { return autowalk::conflicts(binding, other); });
}

static void load_overlay_binding(const JsonValue& root) {
    g_overlayHotkey = {};
    g_overlayWarning.clear();
    if (const auto* binding = root.find("overlayBinding")) {
        if (!valid_binding_value(binding)) {
            g_overlayWarning = "Invalid overlay hotkey was cleared.";
            return;
        }
        for (const auto& key : binding->array) g_overlayHotkey.keys.push_back(static_cast<int>(key.number));
        hotkeys::normalize(g_overlayHotkey);
    } else if (const auto* legacy = root.find("overlayHotkey");
               legacy && legacy->type == JsonValue::Number && legacy->number >= VK_F6 &&
               legacy->number <= VK_F12 && static_cast<int>(legacy->number) == legacy->number) {
        g_overlayHotkey.keys = {static_cast<int>(legacy->number)};
    }
    if (overlay_key_conflicts(g_overlayHotkey)) {
        g_overlayHotkey = {};
        g_overlayWarning = "Overlay hotkey conflicted with a FOV or Autowalk shortcut and was cleared.";
    }
}

static bool valid_autowalk_config(const JsonValue* value) {
    if (!value || value->type != JsonValue::Object) return false;
    if (const JsonValue* enabled = value->find("enabled"))
        if (enabled->type != JsonValue::Bool) return false;
    const JsonValue* toggle = value->find("toggleBinding");
    return valid_binding_value(toggle);
}

static void load_autowalk_config(const JsonValue* value) {
    g_autowalkOpts = autowalk::Settings{};
    g_autowalkWarning.clear();
    if (!value) return;
    if (!valid_autowalk_config(value)) {
        g_autowalkWarning = "Invalid Autowalk settings were disabled and unbound.";
        return;
    }

    autowalk::Settings loaded;
    autowalk::load_settings(value, loaded);
    if (!loaded.toggle.keys.empty()) {
        for (int i = 0; i < hotkeys::kActionCount; ++i) {
            if (g_fovOpts.bindings[(size_t)i].keys.empty()) continue;
            if (autowalk::conflicts(loaded.toggle, g_fovOpts.bindings[(size_t)i])) {
                g_autowalkWarning = std::string("Autowalk toggle conflicts with ") +
                    fov_action_name(i) + "; Autowalk was disabled and unbound.";
                return;
            }
        }
    }
    g_autowalkOpts = loaded;
}

static void load_config() {
    g_sourceAirAcceleration = sourcemovement::airAcceleration;
    g_artifactDecayOptions = {};
    std::string text = read_file(join_path(app_dir(), "config.json"));
    JsonValue root;
    std::string err;
    if (text.empty() || !json_parse(text, root, err) || root.type != JsonValue::Object) return;

    // A saved path is only honored when it still exists. Invalid/stale entries
    // leave the autodetected (or empty) values in place.
    game_paths::Paths paths{g_app.exePath, g_app.workingDir};
    game_paths::apply_saved(paths, app_dir(), root.str("gameExe"), root.str("workingDir"));
    std::snprintf(g_app.exePath, MAX_PATH, "%s", paths.gameExe.c_str());
    std::snprintf(g_app.workingDir, MAX_PATH, "%s", paths.workingDir.c_str());
    const JsonValue* enabled = root.find("enabled");
    if (enabled && enabled->type == JsonValue::Array) {
        for (const JsonValue& v : enabled->array) {
            if (v.type != JsonValue::String) continue;
            for (size_t k = 0; k < g_app.definitions.size(); ++k) {
                if (g_app.definitions[k].str("id") == v.text) g_app.enabled[k] = true;
            }
        }
    }

    // Old Ctrl+Alt bindings migrate without changing their meaning.
    const JsonValue* fovSettings = root.find("fov");
    fov::load_settings(fovSettings, g_fovOpts);
    const JsonValue* fovEnabled = fovSettings ? fovSettings->find("enabled") : nullptr;
    if (fovEnabled) {
        // Explicit malformed values must not fall back to the legacy selection.
        g_fovOpts.enabledForNextLaunch = fovEnabled->type == JsonValue::Bool && fovEnabled->boolean;
    } else {
        g_fovOpts.enabledForNextLaunch = false;
        // A malformed FOV object also fails closed rather than reviving an old selection.
        if ((!fovSettings || fovSettings->type == JsonValue::Object) && enabled && enabled->type == JsonValue::Array) {
            for (const JsonValue& v : enabled->array) {
                if (v.type == JsonValue::String && v.text == "dynamic_fov") {
                    g_fovOpts.enabledForNextLaunch = true;
                    break;
                }
            }
        }
    }
    load_autowalk_config(root.find("autowalk"));
    crosshair::load_settings_from_document(&root, g_crosshairOpts, g_crosshairWarning);
    load_overlay_binding(root);
    g_recorder.enabled = false;
    g_recorder.shortcut() = {};
    g_history.options.load(root);
    if (const auto* settings = root.find("diagnostics"); settings && settings->type == JsonValue::Object) {
        const auto* on = settings->find("enabled");
        g_recorder.enabled = on && on->type == JsonValue::Bool && on->boolean;
        if (const auto* binding = settings->find("exportBinding"); valid_binding_value(binding)) {
            auto& key = g_recorder.shortcut();
            for (const auto& v : binding->array) key.keys.push_back(int(v.number));
            hotkeys::normalize(key);
            if (overlay_key_conflicts(key) || autowalk::conflicts(key, g_overlayHotkey)) {
                key = {};
                g_overlayWarning += " Conflicting diagnostic shortcut cleared.";
            }
        }
    }
    g_viewSettings = thirdperson::load_settings(root.find("view"));
    g_artifactDecayOptions = artifactdecay::load_options(root.find("artifactDecay"));
    if (const auto* movement = root.find("movement")) {
        const auto* acceleration = movement->find("airAcceleration");
        if (acceleration && acceleration->type == JsonValue::Number &&
            sourcemovement::valid_air_acceleration(acceleration->number))
            g_sourceAirAcceleration = static_cast<float>(acceleration->number);
    }
}

static bool save_config() {
    std::string out = "{\n";
    out += "  \"gameExe\": " + json_quote(g_app.exePath) + ",\n";
    out += "  \"workingDir\": " + json_quote(g_app.workingDir) + ",\n";
    out += "  \"enabled\": [";
    bool first = true;
    for (size_t k = 0; k < g_app.definitions.size(); ++k) {
        if (!g_app.enabled[k]) continue;
        if (!first) out += ", ";
        out += json_quote(g_app.definitions[k].str("id"));
        first = false;
    }
    out += "],\n";
    out += "  \"crosshair\": " + crosshair::settings_json(g_crosshairOpts) + ",\n";
    out += "  \"autowalk\": " + autowalk::settings_json(g_autowalkOpts) + ",\n";
    out += "  \"fov\": " + fov::settings_json(g_fovOpts) + ",\n";
    out += "  \"view\": " + thirdperson::settings_json(g_viewSettings) + ",\n";
    out += "  \"artifactDecay\": " + artifactdecay::options_json(g_artifactDecayOptions) + ",\n";
    char acceleration[32];
    const auto formatted = std::to_chars(acceleration, acceleration + sizeof(acceleration), g_sourceAirAcceleration);
    out += "  \"movement\": {\"airAcceleration\": ";
    out.append(acceleration, formatted.ptr);
    out += "},\n";
    out += "  \"saveHistory\": "+g_history.options.json()+",\n";
    out += "  \"diagnostics\": {\"enabled\": ";
    out += g_recorder.enabled ? "true" : "false";
    out += ", \"exportBinding\": [";
    for (size_t i = 0; i < g_recorder.shortcut().keys.size(); ++i) {
        if (i) out += ", ";
        out += std::to_string(g_recorder.shortcut().keys[i]);
    }
    out += "]},\n  \"overlayBinding\": [";
    for (size_t i = 0; i < g_overlayHotkey.keys.size(); ++i) {
        if (i) out += ", ";
        out += std::to_string(g_overlayHotkey.keys[i]);
    }
    out += "]\n}\n";

    // Both front ends commit through this function on the launcher thread.
    // Replace the previous config only after the new one has been fully written.
    char temporary[MAX_PATH]{};
    const auto directory = app_dir();
    if (!GetTempFileNameA(directory.c_str(), "op2", 0, temporary)) return false;
    const HANDLE file = CreateFileA(temporary, GENERIC_WRITE, 0, nullptr, TRUNCATE_EXISTING,
                                    FILE_ATTRIBUTE_NORMAL, nullptr);
    DWORD written = 0;
    const bool saved = file != INVALID_HANDLE_VALUE &&
        WriteFile(file, out.data(), static_cast<DWORD>(out.size()), &written, nullptr) &&
        written == out.size() && FlushFileBuffers(file);
    if (file != INVALID_HANDLE_VALUE) CloseHandle(file);
    const auto path = join_path(directory, "config.json");
    if (saved && MoveFileExA(temporary, path.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH))
        return true;
    DeleteFileA(temporary);
    return false;
}

// Share the package probe between the desktop and overlay. Always recheck
// on an enable request and at launch, even within the display cache window.
static bool wiki_available(bool refresh = false) {
    static ULONGLONG nextCheck = 0;
    static bool installed = false;
    const auto now = GetTickCount64();
    if (refresh || now >= nextCheck) {
        installed = wiki::Host::installed();
        nextCheck = now + 2000;
    }
    return installed;
}

static overlay::Result commit_patch_selection(size_t index, bool enabled) {
    using overlay::Result;
    if (index >= g_app.enabled.size()) return Result::Invalid;
    const auto bit = overlay_patch(g_app.definitions[index].str("id"));
    if (enabled && bit == overlay::PdaWiki && !wiki_available(true)) return Result::Invalid;
    if (enabled && bit == overlay::SourceHoldToHop && !patch_enabled(overlay::SourceBunnyHopping))
        return Result::Invalid;
    const bool previous = g_app.enabled[index];
    if (previous == enabled) return Result::Ok;
    g_app.enabled[index] = enabled;
    if (save_config()) return Result::Ok;
    g_app.enabled[index] = previous;
    return Result::SaveFailed;
}

static overlay::Result commit_artifact_decay_options(const artifactdecay::Options& options) {
    using overlay::Result;
    if (overlay_patch_index(overlay::ArtifactDecay) >= g_app.enabled.size() ||
        options.countdown > artifactdecay::Countdown::WhilePending)
        return Result::Invalid;
    const auto previous = g_artifactDecayOptions;
    if (artifactdecay::encode_options(previous) == artifactdecay::encode_options(options))
        return Result::Ok;
    g_artifactDecayOptions = options;
    if (save_config()) return Result::Ok;
    g_artifactDecayOptions = previous;
    return Result::SaveFailed;
}

static overlay::Result commit_air_acceleration(float acceleration) {
    using overlay::Result;
    if (overlay_patch_index(overlay::SourceAirStrafing) >= g_app.enabled.size() ||
        !sourcemovement::valid_air_acceleration(acceleration))
        return Result::Invalid;
    const float previous = g_sourceAirAcceleration;
    if (previous == acceleration) return Result::Ok;
    g_sourceAirAcceleration = acceleration;
    if (save_config()) return Result::Ok;
    g_sourceAirAcceleration = previous;
    return Result::SaveFailed;
}

static size_t view_patch_index() {
    for (size_t i = 0; i < g_app.definitions.size(); ++i) {
        if (g_app.definitions[i].str("id") == thirdperson::patchId &&
            g_app.definitions[i].str("type") == "third_person") return i;
    }
    return g_app.enabled.size();
}

static void cancel_desktop_view_preview() {
    if (!g_desktopViewDraft) return;
    g_desktopViewDraft.reset();
    if (!g_overlayViewPreview) g_viewLive.publish(g_viewSettings);
}

static overlay::Result commit_view(const thirdperson::Settings& settings, bool enabled) {
    using overlay::Result;
    const auto patch = view_patch_index();
    if (patch >= g_app.enabled.size() || !thirdperson::valid_settings(settings)) return Result::Invalid;
    const auto previous = g_viewSettings;
    const bool wasEnabled = g_app.enabled[patch];
    g_viewSettings = settings;
    g_app.enabled[patch] = enabled;
    if (!save_config()) {
        g_app.enabled[patch] = wasEnabled;
        g_viewSettings = previous;
        g_viewLive.publish(g_viewSettings);
        return Result::SaveFailed;
    }
    g_viewLive.publish(g_viewSettings);
    return Result::Ok;
}

static RECT initial_window_bounds(const RECT& work) {
    const LONG width = std::min<LONG>(WINDOW_W, work.right - work.left);
    const LONG height = std::min<LONG>(WINDOW_H, work.bottom - work.top);
    const LONG left = work.left + (work.right - work.left - width) / 2;
    const LONG top = work.top + (work.bottom - work.top - height) / 2;
    return {left, top, left + width, top + height};
}

static bool create_device() {
    g_pp = {};
    g_pp.Windowed = TRUE;
    g_pp.SwapEffect = D3DSWAPEFFECT_DISCARD;
    g_pp.BackBufferFormat = D3DFMT_UNKNOWN;
    g_pp.EnableAutoDepthStencil = FALSE;
    g_pp.PresentationInterval = D3DPRESENT_INTERVAL_IMMEDIATE;
    RECT rc;
    GetClientRect(g_hwnd, &rc);
    g_pp.BackBufferWidth = (UINT)(rc.right - rc.left);
    g_pp.BackBufferHeight = (UINT)(rc.bottom - rc.top);

    g_d3d = Direct3DCreate9(D3D_SDK_VERSION);
    if (!g_d3d) return false;
    HRESULT hr = g_d3d->CreateDevice(D3DADAPTER_DEFAULT, D3DDEVTYPE_HAL, g_hwnd,
        D3DCREATE_SOFTWARE_VERTEXPROCESSING | D3DCREATE_MULTITHREADED, &g_pp, &g_device);
    if (FAILED(hr)) {
        hr = g_d3d->CreateDevice(D3DADAPTER_DEFAULT, D3DDEVTYPE_REF, g_hwnd,
            D3DCREATE_SOFTWARE_VERTEXPROCESSING, &g_pp, &g_device);
    }
    return SUCCEEDED(hr);
}

static void cleanup_device() {
    if (g_device) { g_device->Release(); g_device = nullptr; }
    if (g_d3d) { g_d3d->Release(); g_d3d = nullptr; }
}

static LRESULT CALLBACK wnd_proc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    if (msg == WM_ACTIVATEAPP && !wParam) cancel_desktop_view_preview();
    // While recording a chord, keys are sampled directly; don't let them also
    // activate ImGui navigation or trigger the launcher's Alt+F4 handling.
    if (g_captureTarget != CaptureTarget::None && (msg == WM_KEYDOWN || msg == WM_KEYUP ||
        msg == WM_SYSKEYDOWN || msg == WM_SYSKEYUP || msg == WM_CHAR || msg == WM_SYSCHAR)) return 0;
    if (ImGui_ImplWin32_WndProcHandler(hwnd, msg, wParam, lParam)) return 1;
    switch (msg) {
        case WM_GETMINMAXINFO: {
            RECT rc{0, 0, 540, 300};
            DWORD style = (DWORD)GetWindowLongPtr(hwnd, GWL_STYLE);
            DWORD ex = (DWORD)GetWindowLongPtr(hwnd, GWL_EXSTYLE);
            if (AdjustWindowRectEx(&rc, style, FALSE, ex)) {
                MINMAXINFO* mmi = reinterpret_cast<MINMAXINFO*>(lParam);
                mmi->ptMinTrackSize.x = rc.right - rc.left;
                mmi->ptMinTrackSize.y = rc.bottom - rc.top;
            }
            return 0;
        }
        case WM_SIZE:
            if (g_device && wParam != SIZE_MINIMIZED) {
                g_pp.BackBufferWidth = (UINT)LOWORD(lParam);
                g_pp.BackBufferHeight = (UINT)HIWORD(lParam);
                ImGui_ImplDX9_InvalidateDeviceObjects();
                HRESULT hr = g_device->Reset(&g_pp);
                if (SUCCEEDED(hr)) ImGui_ImplDX9_CreateDeviceObjects();
            }
            return 0;
        case WM_DESTROY:
            if (g_desktopSpreadPreview) g_crosshairLive.publish_spread(g_crosshairOpts.spreadSpeed);
            cancel_desktop_view_preview();
            cancel_overlay_preview();
            finish_notes();
            g_overlay.reset();
            g_wiki.reset();
            g_crosshairLive.reset();
            g_viewLive.reset();
            // Detach runtime controllers before the window/render teardown. Both
            // controllers close only their handles; neither terminates the game.
            g_autowalk.detach();
            g_fov.detach();
            PostQuitMessage(0);
            return 0;
        default:
            return DefWindowProc(hwnd, msg, wParam, lParam);
    }
}

static void render_path_line(const char* label, const char* hint, char (&value)[MAX_PATH],
                             char (&draft)[MAX_PATH]) {
    ImGui::PushID(label);
    ImGui::AlignTextToFramePadding();
    ImGui::TextUnformatted(label);
    ImGui::SameLine(135.0f);
    const auto& style = ImGui::GetStyle();
    const float copyWidth = ImGui::CalcTextSize("Copy").x + 2.0f * style.FramePadding.x;
    ImGui::SetNextItemWidth(ImGui::GetContentRegionAvail().x - copyWidth - style.ItemSpacing.x);
    constexpr char pathId[] = "##path";
    if (ImGui::GetActiveID() != ImGui::GetID(pathId))
        std::snprintf(draft, MAX_PATH, "%s", value);
    ImGui::PushStyleColor(ImGuiCol_Text, TEXT_SUCCESS);
    ImGui::PushStyleColor(ImGuiCol_TextDisabled, TEXT_MUTED);
    const bool enter = ImGui::InputTextWithHint(pathId, hint, draft, MAX_PATH,
        ImGuiInputTextFlags_EnterReturnsTrue | ImGuiInputTextFlags_AutoSelectAll);
    ImGui::PopStyleColor(2);
    if ((enter || ImGui::IsItemDeactivatedAfterEdit()) && std::string_view(value) != draft) {
        char prior[MAX_PATH];
        std::snprintf(prior, MAX_PATH, "%s", value);
        std::snprintf(value, MAX_PATH, "%s", draft);
        if (save_config()) {
            set_status("Game paths saved.");
        } else {
            std::snprintf(value, MAX_PATH, "%s", prior);
            set_status("Could not save game paths to config.json.", true);
        }
    }
    if (value[0] && ImGui::IsItemHovered(ImGuiHoveredFlags_DelayNormal) && !ImGui::IsItemActive())
        ImGui::SetTooltip("%s", value);
    ImGui::SameLine();
    ImGui::BeginDisabled(!value[0]);
    if (ImGui::Button("Copy", ImVec2(copyWidth, 0.0f))) {
        ImGui::SetClipboardText(value);
        set_status("Path copied to clipboard.");
    }
    ImGui::EndDisabled();
    ImGui::PopID();
}

// Larger status box: empty for OFF, bold red check for ON.
// The box itself is a click target, just like the patch-name text.
static void draw_status_cell(size_t patchIndex) {
    const float boxSize = 14.0f;
    // Center the box/text block vertically inside the 22px patch row.
    ImGui::SetCursorPosY(ImGui::GetCursorPosY() + (PATCH_ROW_HEIGHT - boxSize) * 0.5f);
    ImVec2 p = ImGui::GetCursorScreenPos();
    if (ImGui::InvisibleButton("##check", ImVec2(boxSize, boxSize))) {
        g_app.enabled[patchIndex] = !g_app.enabled[patchIndex];
        save_config();
    }
    if (ImGui::IsItemHovered()) ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);

    bool on = g_app.enabled[patchIndex];
    ImVec2 boxMin(p.x, p.y);
    ImVec2 boxMax(p.x + boxSize, p.y + boxSize);
    ImDrawList* dl = ImGui::GetWindowDrawList();
    dl->AddRectFilled(boxMin, boxMax, ImGui::GetColorU32(ImVec4(0.11f, 0.08f, 0.08f, 1.0f)));
    dl->AddRect(boxMin, boxMax, ImGui::GetColorU32(ImVec4(0.42f, 0.34f, 0.34f, 1.0f)),
        0.0f, 0, 1.0f);
    if (on) {
        const float cx = boxMin.x + 2.0f;
        const float cy = boxMin.y + 7.0f;
        dl->AddLine(ImVec2(cx, cy + 0.5f), ImVec2(cx + 4.5f, cy + 5.0f),
            ImGui::GetColorU32(TEXT_ERROR), 2.4f);
        dl->AddLine(ImVec2(cx + 4.5f, cy + 5.0f), ImVec2(cx + 11.0f, cy - 3.5f),
            ImGui::GetColorU32(TEXT_ERROR), 2.4f);
    }
    ImGui::SetCursorScreenPos(ImVec2(p.x + boxSize + 3.0f,
        p.y + (boxSize - ImGui::GetTextLineHeight()) * 0.5f));
    ImGui::TextColored(on ? TEXT_ERROR : TEXT_MUTED, "%s", on ? "ON" : "off");
}

static const char* fov_action_name(int action) {
    static const char* names[] = {"Decrease", "Increase", "Restore", "Preset 1", "Preset 2", "Preset 3"};
    return action >= 0 && action < hotkeys::kActionCount ? names[action] : "Unknown";
}

static void binding_control(int action) {
    ImGui::PushID(action);
    const std::string label = hotkeys::describe(g_fovOpts.bindings[(size_t)action]);
    const auto& style = ImGui::GetStyle();
    const float trailingWidth = ImGui::CalcTextSize("Clear   (!)").x + 2.0f * style.FramePadding.x
        + 2.0f * style.ItemSpacing.x;
    const float width = std::min(170.0f, ImGui::GetContentRegionAvail().x - trailingWidth);
    if (ImGui::Button((label + "###binding").c_str(), ImVec2(width, 0))) {
        g_captureTarget = CaptureTarget::FovAction;
        g_captureAction = action;
        g_keyCapture.reset();
        g_captureMessage.clear();
        g_openCapture = true;
        ImGui::GetIO().ClearInputKeys();
    }
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("Click to record: %s", label.c_str());
    ImGui::SameLine();
    if (ImGui::Button("Clear")) {
        g_fovOpts.bindings[(size_t)action].keys.clear();
        save_config();
    }
    ImGui::PopID();
}

static void autowalk_binding_control() {
    ImGui::PushID("autowalk_toggle_binding");
    const std::string label = hotkeys::describe(g_autowalkOpts.toggle);
    if (ImGui::Button((label + "##binding").c_str(), ImVec2(170, 0))) {
        g_captureTarget = CaptureTarget::AutowalkToggle;
        g_captureAction = -1;
        g_keyCapture.reset();
        g_captureMessage.clear();
        g_openCapture = true;
        ImGui::GetIO().ClearInputKeys();
    }
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("Click to record: %s", label.c_str());
    ImGui::SameLine();
    if (ImGui::Button("Clear")) {
        g_autowalkOpts.toggle.keys.clear();
        g_autowalkWarning.clear();
        save_config();
    }
    ImGui::PopID();
}

static void render_capture_popup() {
    if (g_openCapture) {
        ImGui::OpenPopup("Record shortcut");
        g_openCapture = false;
    }
    if (!ImGui::BeginPopupModal("Record shortcut", nullptr, ImGuiWindowFlags_AlwaysAutoResize)) return;
    const bool capturingFov = g_captureTarget == CaptureTarget::FovAction &&
        g_captureAction >= 0 && g_captureAction < hotkeys::kActionCount;
    const bool capturingOverlay = g_captureTarget == CaptureTarget::OverlayToggle;
    const bool capturingReport = g_captureTarget == CaptureTarget::ExportReport;
    ImGui::Text("Binding: %s", capturingFov ? fov_action_name(g_captureAction) :
                capturingOverlay ? "In-game overlay" : capturingReport ? "Export diagnostic report" : "Autowalk toggle");
    ImGui::TextUnformatted("Press one key, or hold a combination, then release all keys.");
    ImGui::TextUnformatted("Up to 8 keyboard keys; click Cancel to keep the old binding.");
    const auto& candidate = g_keyCapture.candidate();
    ImGui::Text("Currently recorded: %s", hotkeys::describe(candidate).c_str());
    if (g_keyCapture.too_many()) ImGui::TextColored(ImVec4(1, .45f, .3f, 1), "Too many keys; release and try again.");
    if (!g_captureMessage.empty()) ImGui::TextColored(ImVec4(1, .45f, .3f, 1), "%s", g_captureMessage.c_str());
    hotkeys::Binding captured;
    if (g_captureTarget != CaptureTarget::None && g_keyCapture.poll(GetForegroundWindow() == g_hwnd, hotkeys::sample(), captured)) {
        int conflict = -1;
        bool conflictsWithAutowalk = false;
        for (int i = 0; i < hotkeys::kActionCount; ++i) {
            if (capturingFov && i == g_captureAction) continue;
            const bool matches = capturingFov
                ? hotkeys::equal(captured, g_fovOpts.bindings[(size_t)i])
                : autowalk::conflicts(captured, g_fovOpts.bindings[(size_t)i]);
            if (matches && !g_fovOpts.bindings[(size_t)i].keys.empty()) { conflict = i; break; }
        }
        if ((capturingFov || capturingOverlay || capturingReport) && conflict < 0 &&
            autowalk::conflicts(captured, g_autowalkOpts.toggle)) conflictsWithAutowalk = true;
        if (!capturingReport && autowalk::conflicts(captured, g_recorder.shortcut())) {
            g_captureMessage = "Conflicts with the diagnostic report hotkey; choose another.";
        } else if (!capturingOverlay && autowalk::conflicts(captured, g_overlayHotkey)) {
            g_captureMessage = "Conflicts with the in-game overlay hotkey; choose another.";
        } else if (conflict >= 0) {
            g_captureMessage = capturingFov
                ? std::string("Already assigned to ") + fov_action_name(conflict) + "; choose another."
                : std::string("Conflicts with ") + fov_action_name(conflict) + "; choose another.";
        } else if (conflictsWithAutowalk) {
            g_captureMessage = "Conflicts with the Autowalk toggle; choose another.";
        } else {
            bool saved = true;
            if (capturingOverlay || capturingReport) {
                auto& binding = capturingReport ? g_recorder.shortcut() : g_overlayHotkey;
                const auto prior = binding;
                binding = captured;
                saved = save_config();
                if (saved) g_overlayWarning.clear();
                else {
                    binding = prior;
                    g_captureMessage = "Could not save config.json. The previous binding is unchanged.";
                }
            } else if (capturingFov) {
                g_fovOpts.bindings[(size_t)g_captureAction] = captured;
            } else {
                g_autowalkOpts.toggle = captured;
                g_autowalkWarning.clear();
            }
            if (!capturingOverlay && !capturingReport) save_config();
            if (saved) {
                g_captureTarget = CaptureTarget::None;
                g_captureAction = -1;
                ImGui::GetIO().ClearInputKeys();
                ImGui::CloseCurrentPopup();
            }
        }
    }
    if (ImGui::Button("Cancel")) {
        g_captureTarget = CaptureTarget::None;
        g_captureAction = -1;
        g_keyCapture.reset();
        ImGui::GetIO().ClearInputKeys();
        ImGui::CloseCurrentPopup();
    }
    ImGui::EndPopup();
}

static void render_fov_tab() {
    // Edit separate buffers: partial typed values must not be clamped or used
    // by live preset hotkeys before the user commits/leaves the field.
    static float edits[5]{};
    static float lastDestination[5]{};
    auto edit_float = [&](const char* id, int index, float& destination, float low, float high, float fallback, const char* format) {
        if (lastDestination[index] != destination && ImGui::GetActiveID() != ImGui::GetID(id))
            edits[index] = lastDestination[index] = destination;
        ImGui::SetNextItemWidth(82);
        bool enter = ImGui::InputFloat(id, &edits[index], 0, 0, format, ImGuiInputTextFlags_EnterReturnsTrue);
        if (enter || ImGui::IsItemDeactivatedAfterEdit()) {
            if (!std::isfinite(edits[index])) edits[index] = fallback;
            edits[index] = (std::max)(low, (std::min)(high, edits[index]));
            destination = lastDestination[index] = edits[index];
            save_config();
        }
    };
    ImGui::SeparatorText("Dynamic FOV");
    if (ImGui::Checkbox("Enable on next launch", &g_fovOpts.enabledForNextLaunch)) save_config();
    ImGui::SameLine();
    style::help_marker("Uses the saved target as the baseline at startup. Keep the launcher open "
                        "for live controls. Gameplay with zoom has not been verified.");
    ImGui::AlignTextToFramePadding();
    ImGui::TextUnformatted("Target (deg)");
    ImGui::SameLine(96.0f);
    edit_float("##target", 0, g_fovOpts.desired, fov::kMin, fov::kTargetMax, fov::kDefault, "%.1f");
    ImGui::SameLine();
    ImGui::BeginDisabled(!g_fov.ready());
    if (ImGui::Button("Apply target")) {
        if (g_fov.apply(g_fovOpts.desired)) set_status("FOV target applied.");
        else set_status("FOV apply failed: " + g_fov.status(), true);
    }
    ImGui::EndDisabled();
    ImGui::SameLine();
    if (g_fovOpts.desired >= 120.0f)
        style::warn_marker("From 120 degrees, lower depth precision may cause z-fighting.", nullptr);
    else
        style::help_marker("From 120 degrees, lower depth precision may cause z-fighting.");

    ImGui::Spacing();
    ImGui::SeparatorText("Live session");
    text_disabled_wrapped(g_fov.status().c_str());
    if (!g_app.fovWarning.empty()) text_colored_wrapped(TEXT_WARNING, g_app.fovWarning.c_str());
    if (g_fov.has_value()) {
        ImGui::AlignTextToFramePadding();
        ImGui::Text("Current: %.2f deg    Initial: %.2f deg", g_fov.value(), g_fov.initial_value());
        ImGui::SameLine();
        ImGui::BeginDisabled(!g_fov.ready());
        if (ImGui::Button("Restore initial")) {
            if (g_fov.restore()) set_status("FOV restored to value observed at attach.");
            else set_status("FOV restore failed: " + g_fov.status(), true);
        }
        ImGui::EndDisabled();
    }
    if (g_fov.attached()) {
        ImGui::TextColored(TEXT_SUCCESS, "Game PID %u | %s | %s", g_fov.pid(),
            g_fov.ready() ? "ready" : "not ready", g_fov.foreground() ? "foreground" : "background");
    }

    ImGui::Spacing();
    ImGui::SeparatorText("Presets");
    text_disabled_wrapped("Set a value in degrees and optionally bind a hotkey.");
    for (int i = 0; i < 3; ++i) {
        ImGui::PushID(i);
        ImGui::AlignTextToFramePadding();
        ImGui::Text("Preset %d", i + 1);
        ImGui::SameLine(96.0f);
        edit_float("##value", 2 + i, g_fovOpts.presets[(size_t)i], fov::kMin, fov::kMax, fov::kDefault, "%.1f");
        ImGui::SameLine();
        ImGui::BeginDisabled(!g_fov.ready());
        if (ImGui::Button("Apply")) {
            if (g_fov.apply(g_fovOpts.presets[(size_t)i])) set_status("FOV preset applied.");
            else set_status("FOV preset failed: " + g_fov.status(), true);
        }
        ImGui::EndDisabled();
        ImGui::SameLine(); binding_control(fov::Preset1 + i);
        if (g_fovOpts.presets[(size_t)i] >= 120.0f) {
            ImGui::SameLine();
            style::warn_marker("From 120 degrees, lower depth precision may cause z-fighting.",
                               "At 180 degrees, rendering may break.");
        }
        ImGui::PopID();
    }

    ImGui::Spacing();
    ImGui::SeparatorText("FOV hotkeys");
    bool suspend = !g_fovOpts.hotkeysEnabled;
    if (ImGui::Checkbox("Suspend FOV hotkeys", &suspend)) {
        g_fovOpts.hotkeysEnabled = !suspend;
        save_config();
    }
    ImGui::SameLine();
    style::help_marker("Only active while the game is in the foreground. Shortcuts do not block "
                        "other actions assigned to the same keys.");
    ImGui::AlignTextToFramePadding();
    ImGui::TextUnformatted("Step (deg)");
    ImGui::SameLine(96.0f);
    edit_float("##step", 1, g_fovOpts.step, 0.01f, 10.0f, 2.5f, "%.2f");
    for (int action = fov::Decrease; action <= fov::Restore; ++action) {
        ImGui::AlignTextToFramePadding();
        ImGui::TextUnformatted(fov_action_name(action));
        ImGui::SameLine(96.0f);
        binding_control(action);
    }
}

static void render_autowalk_controls() {
    ImGui::SeparatorText("Autowalk");
    if (ImGui::Checkbox("Enable Autowalk", &g_autowalkOpts.enabled)) save_config();
    ImGui::SameLine();
    style::help_marker("Autowalk stops when the game loses focus, is paused, or enters a menu or text input. "
                        "Forward and backward cancel it; strafing does not. Keep the launcher open.");
    text_disabled_wrapped("Applies to the current game. Use the toggle below to start or stop walking.");
    ImGui::AlignTextToFramePadding();
    ImGui::TextUnformatted("Toggle hotkey");
    ImGui::SameLine(120);
    autowalk_binding_control();

    if (!g_autowalkWarning.empty()) text_colored_wrapped(TEXT_WARNING, g_autowalkWarning.c_str());

    ImGui::Spacing();
    ImGui::SeparatorText("Autowalk session");
    text_disabled_wrapped(g_autowalk.status().c_str());
    if (g_autowalk.attached()) {
        ImGui::Text("State: %s | %s", g_autowalk.ready() ? "ready" : "not ready",
            g_autowalk.walking() ? "walking" : "off");
        const auto& forward = g_autowalk.forward_key();
        const auto& backward = g_autowalk.backward_key();
        ImGui::Text("Forward: %s    Backward: %s", forward.empty() ? "unavailable" : forward.c_str(),
            backward.empty() ? "unavailable" : backward.c_str());
    }
}

static void render_movement_tab() {
    render_autowalk_controls();
    ImGui::Spacing();
    ImGui::SeparatorText("Source movement (experimental)");
    text_disabled_wrapped("Source movement changes take effect after a restart.");
    const struct { const char* name; uint32_t bit; } patches[] = {
        {"Source air strafing", overlay::SourceAirStrafing},
        {"Source bunny hopping", overlay::SourceBunnyHopping},
        {"Source hold-to-hop", overlay::SourceHoldToHop},
    };
    if (ImGui::BeginTable("Movement patches", 3, ImGuiTableFlags_RowBg | ImGuiTableFlags_BordersInnerH)) {
        ImGui::TableSetupColumn("Patch", ImGuiTableColumnFlags_WidthStretch);
        ImGui::TableSetupColumn("This game", ImGuiTableColumnFlags_WidthFixed, ImGui::CalcTextSize("This game").x);
        ImGui::TableSetupColumn("Next launch", ImGuiTableColumnFlags_WidthFixed, ImGui::CalcTextSize("Next launch").x);
        ImGui::TableHeadersRow();
        for (const auto& patch : patches) {
            const auto index = overlay_patch_index(patch.bit);
            const bool available = index < g_app.enabled.size();
            const bool running = (g_overlayRunningPatches & patch.bit) != 0;
            ImGui::PushID(static_cast<int>(patch.bit));
            ImGui::TableNextRow();
            ImGui::TableSetColumnIndex(0);
            ImGui::AlignTextToFramePadding();
            ImGui::TextUnformatted(patch.name);
            if (available) {
                const auto description = g_app.definitions[index].str("description");
                if (!description.empty()) ImGui::SetItemTooltip("%s", description.c_str());
            }
            ImGui::TableSetColumnIndex(1);
            ImGui::AlignTextToFramePadding();
            if (running) ImGui::TextUnformatted("On");
            else ImGui::TextColored(TEXT_MUTED, "%s", available && g_autowalk.attached() ? "Off" : "-");
            ImGui::TableSetColumnIndex(2);
            if (available) {
                const bool requiresBunny = patch.bit == overlay::SourceHoldToHop &&
                    !patch_enabled(overlay::SourceBunnyHopping);
                bool enabled = g_app.enabled[index];
                ImGui::BeginDisabled(requiresBunny);
                if (ImGui::Checkbox("##enabled", &enabled)) {
                    if (commit_patch_selection(index, enabled) == overlay::Result::Ok)
                        set_status("Saved for next launch.");
                    else
                        set_status("Could not save Source movement settings.", true);
                }
                ImGui::EndDisabled();
                ImGui::SameLine();
                const bool nextLaunch = g_app.enabled[index] && !requiresBunny;
                ImGui::TextColored(g_autowalk.attached() && nextLaunch != running ? TEXT_WARNING : TEXT_MUTED,
                                   "%s", nextLaunch ? "On" : "Off");
            } else {
                ImGui::AlignTextToFramePadding();
                ImGui::TextColored(TEXT_MUTED, "Unavailable");
            }
            ImGui::PopID();
        }
        ImGui::EndTable();
    }
    text_disabled_wrapped("Hold-to-hop requires Bunny hopping; its saved choice is kept.");

    ImGui::Spacing();
    const bool airAvailable = overlay_patch_index(overlay::SourceAirStrafing) < g_app.enabled.size();
    ImGui::BeginDisabled(!airAvailable);
    ImGui::AlignTextToFramePadding();
    ImGui::TextUnformatted("Air acceleration");
    ImGui::SameLine();
    const float resetWidth = ImGui::CalcTextSize("Reset").x + 2.0f * ImGui::GetStyle().FramePadding.x;
    ImGui::SetNextItemWidth(-resetWidth - ImGui::GetStyle().ItemSpacing.x);
    constexpr char sliderId[] = "##Air acceleration";
    static float draft = sourcemovement::airAcceleration;
    if (ImGui::GetActiveID() != ImGui::GetID(sliderId)) draft = g_sourceAirAcceleration;
    ImGui::SliderFloat(sliderId, &draft, sourcemovement::airAccelerationMin,
        sourcemovement::airAccelerationMax, "%.2f", ImGuiSliderFlags_NoInput);
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
        ImGui::SetTooltip("0 suppresses Source steering without turning off the patch.");
    bool commit = ImGui::IsItemDeactivatedAfterEdit();
    ImGui::SameLine();
    if (ImGui::Button("Reset")) {
        draft = sourcemovement::airAcceleration;
        commit = true;
    }
    ImGui::EndDisabled();
    if (airAvailable && commit) {
        if (commit_air_acceleration(draft) == overlay::Result::Ok)
            set_status("Air acceleration saved for next launch.");
        else
            set_status("Could not save air acceleration.", true);
    }
    text_disabled_wrapped("Air strafing only. Next launch; direction cap unchanged.");
}

static void draw_startup_checkbox(overlay::Patch patch, const char* label) {
    const size_t index = overlay_patch_index(patch);
    const bool missingBrowser = patch == overlay::PdaWiki && !wiki_available();
    const bool available = index < g_app.enabled.size() && !missingBrowser;
    const bool running = (g_overlayRunningPatches & patch) != 0;
    bool enabled = available && g_app.enabled[index];
    ImGui::BeginDisabled(!available);
    if (ImGui::Checkbox(label, &enabled)) {
        const auto name = g_app.definitions[index].str("name");
        if (commit_patch_selection(index, enabled) == overlay::Result::Ok)
            set_status(name + " saved for next launch.");
        else {
            enabled = g_app.enabled[index];
            set_status(name + " setting could not be saved.", true);
        }
    }
    ImGui::EndDisabled();
    if (!available) {
        text_colored_wrapped(TEXT_WARNING, missingBrowser ?
            "Install the optional Wiki package (wiki/libcef.dll and supporting files)." :
            "Unavailable in patches.json.");
        return;
    }
    ImGui::SameLine();
    ImGui::TextColored(running ? TEXT_SUCCESS : TEXT_MUTED, "This game: %s", running ? "On" : "Off");
    ImGui::SameLine();
    ImGui::TextColored(enabled != running ? TEXT_WARNING : TEXT_MUTED, "Next launch: %s",
                       enabled ? "On" : "Off");
}

static void render_pda_tab() {
    ImGui::SeparatorText("PDA tabs");
    draw_startup_checkbox(overlay::PdaWiki, "PDA Wiki (experimental)");
    if (wiki_available()) text_disabled_wrapped("Preloads Fandom at game launch. Closes after 30 minutes outside Wiki.");
    draw_startup_checkbox(overlay::PdaNotes, "PDA Notes");
    text_disabled_wrapped("Notes and checklists are shared across saves in notes.json beside the launcher.");
    draw_startup_checkbox(overlay::PdaStashes, "PDA Stashes (experimental)");
    text_disabled_wrapped("Search nearby rucksacks, store excess items and restock with Quick Stash.");
    draw_startup_checkbox(overlay::PdaArtifacts, "PDA Artifacts (experimental)");
    text_disabled_wrapped("Inspect belt resistances, plan combinations and retrieve missing artifacts from nearby list-mode bags.");
    draw_startup_checkbox(overlay::PdaItems, "PDA Items (experimental)");
    text_disabled_wrapped("Browse item descriptions, compare stats and bookmark favorites. Read-only; may contain spoilers.");
}

static void render_history() {
    ImGui::SeparatorText("Quicksaves");
    auto& settings=g_history.options;
    auto prior=settings;
    ImGui::BeginDisabled(g_autowalk.attached() || g_history.busy());
    bool changed=ImGui::Checkbox("Multiple quicksave slots on next launch",&settings.enabled);
    if (settings.enabled) {
        text_disabled_wrapped("Hold Shift and press your quickload key to choose from five quicksaves. Normal quickload still loads the newest. Rapid overwrites can be missed.");
    }
    ImGui::EndDisabled();
    if (changed && !save_config()) {
        settings=prior;
        set_status("Could not save history settings.",true);
    }
    auto message=g_history.status();
    if (!message.empty()) ImGui::TextWrapped("%s",message.c_str());
}

static void render_others_tab() {
    ImGui::Spacing();
    ImGui::SeparatorText("In-game overlay");
    text_disabled_wrapped(g_autowalk.attached() ? "Close the game to change the overlay hotkey."
        : "Assign a hotkey before starting the game. Esc closes the overlay.");
    ImGui::AlignTextToFramePadding();
    ImGui::TextUnformatted("Overlay hotkey");
    ImGui::SameLine(120);
    ImGui::PushID("overlay_toggle_binding");
    ImGui::BeginDisabled(g_autowalk.attached());
    const auto label = hotkeys::describe(g_overlayHotkey);
    if (ImGui::Button((label + "##binding").c_str(), ImVec2(170, 0))) {
        g_captureTarget = CaptureTarget::OverlayToggle;
        g_captureAction = -1;
        g_keyCapture.reset();
        g_captureMessage.clear();
        g_openCapture = true;
        ImGui::GetIO().ClearInputKeys();
    }
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("Click to record: %s", label.c_str());
    ImGui::SameLine();
    if (ImGui::Button("Clear")) {
        const auto prior = g_overlayHotkey;
        g_overlayHotkey = {};
        if (save_config()) g_overlayWarning.clear();
        else {
            g_overlayHotkey = prior;
            g_overlayWarning = "Could not save config.json. The previous binding is unchanged.";
        }
    }
    ImGui::EndDisabled();
    ImGui::PopID();
    if (!g_overlayWarning.empty()) text_colored_wrapped(TEXT_WARNING, g_overlayWarning.c_str());

    ImGui::Spacing();
    render_history();
    ImGui::SeparatorText("Diagnostics");
    ImGui::BeginDisabled(g_autowalk.attached());
    if (ImGui::Checkbox("Record performance on next launch", &g_recorder.enabled) && !save_config()) {
        g_recorder.enabled = !g_recorder.enabled;
        set_status("Could not save diagnostic settings.", true);
    }
    ImGui::PushID("report_binding");
    ImGui::AlignTextToFramePadding();
    ImGui::TextUnformatted("Save report");
    ImGui::SameLine(120);
    if (ImGui::Button((hotkeys::describe(g_recorder.shortcut()) + "##binding").c_str(), {170, 0})) {
        g_captureTarget = CaptureTarget::ExportReport;
        g_captureAction = -1;
        g_keyCapture.reset();
        g_captureMessage.clear();
        g_openCapture = true;
        ImGui::GetIO().ClearInputKeys();
    }
    ImGui::SameLine();
    if (ImGui::Button("Clear")) {
        const auto prior = g_recorder.shortcut();
        g_recorder.shortcut() = {};
        if (!save_config()) {
            g_recorder.shortcut() = prior;
            set_status("Could not save diagnostic shortcut.", true);
        }
    }
    ImGui::PopID();
    ImGui::EndDisabled();
    text_disabled_wrapped("Keeps up to 60 seconds of timings, memory and feature states in RAM. "
        "Export here or use the shortcut in game (also reaches the game). No images, key history or save contents.");
    if (g_recorder.available() || g_recorder.enabled || g_recorder.writing()) {
        text_disabled_wrapped("CSV folder: %LOCALAPPDATA%\\OP2Patcher\\Diagnostics");
        if (g_recorder.available()) {
            ImGui::BeginDisabled(g_recorder.writing());
            if (ImGui::Button(g_autowalk.attached() ? "Export current report" : "Export last game report"))
                g_recorder.save();
            ImGui::EndDisabled();
            ImGui::SameLine();
            if (g_autowalk.attached()) ImGui::TextUnformatted("Recording");
            else if (ImGui::Button("Discard")) g_recorder.clear();
        }
        if (g_recorder.writing()) ImGui::TextUnformatted("Exporting...");
        else if (!g_recorder.message().empty()) ImGui::TextWrapped("%s", g_recorder.message().c_str());
    }

    ImGui::Spacing();
    ImGui::SeparatorText("Interface");
    draw_startup_checkbox(overlay::RoundedCursor, "Fix clipped cursor");
    text_disabled_wrapped("Show the full rounded edge of the stock cursor in menus and the PDA.");
    draw_startup_checkbox(overlay::LoadingScreen, "Enhanced loading screen");
    text_disabled_wrapped("Keep one picture per load and show each stage, live object counts and a segmented progress bar.");

    ImGui::Spacing();
    ImGui::SeparatorText("Artifact decay");
    draw_startup_checkbox(overlay::ArtifactDecay, "Enable artifact decay readout##artifact_decay_master");
    text_disabled_wrapped("Assign the overlay hotkey above before launching. HUD settings apply immediately when the readout is active.");

    ImGui::SeparatorText("Artifact decay HUD");
    auto options = g_artifactDecayOptions;
    if (artifactdecay::ui::draw_options(options)) {
        const auto result = commit_artifact_decay_options(options);
        if (result == overlay::Result::Ok) set_status("Artifact decay HUD settings saved.");
        else set_status("Could not save artifact decay HUD settings.", true);
    }
}

static ImU32 crosshair_imgui_color(const crosshair::Color& color) {
    return ImGui::ColorConvertFloat4ToU32(ImVec4(color.r, color.g, color.b, color.a));
}

static void draw_crosshair_sample_background(ImDrawList* draw, const ImVec2& origin,
                                             int width, int height) {
    const ImVec2 canvasMax(origin.x + width, origin.y + height);
    if (g_crosshairBackground != crosshair::Background::Busy) {
        draw->AddRectFilled(origin, canvasMax,
            crosshair_imgui_color(crosshair::sample_background(g_crosshairBackground, 0, 0)));
        return;
    }
    for (int y = 0; y < height; y += 24) {
        for (int x = 0; x < width; x += 24) {
            const ImVec2 tileMin(origin.x + x, origin.y + y);
            const ImVec2 tileMax(origin.x + (std::min)(x + 24, width),
                                 origin.y + (std::min)(y + 24, height));
            draw->AddRectFilled(tileMin, tileMax,
                crosshair_imgui_color(crosshair::sample_background(g_crosshairBackground, x, y)));
        }
    }
}

static void draw_crosshair_preview_geometry(ImDrawList* draw, const ImVec2& origin,
                                            const std::vector<crosshair::Primitive>& geometry) {
    for (const crosshair::Primitive& primitive : geometry) {
        const ImU32 color = crosshair_imgui_color(primitive.color);
        if (primitive.kind == crosshair::PrimitiveKind::Rectangle) {
            draw->AddRectFilled(ImVec2(origin.x + primitive.x0, origin.y + primitive.y0),
                                ImVec2(origin.x + primitive.x1, origin.y + primitive.y1), color);
        } else {
            draw->AddCircleFilled(ImVec2(origin.x + primitive.x0, origin.y + primitive.y0),
                                  primitive.x1, color, 32);
        }
    }
}

static void render_crosshair_sample_controls(float width) {
    auto background_button = [](const char* label, crosshair::Background value) {
        const auto color = ImGui::GetStyleColorVec4(ImGuiCol_HeaderActive);
        const bool clicked = g_crosshairBackground == value
            ? style::colored_button(label, color, ImVec2()) : ImGui::Button(label);
        if (clicked) g_crosshairBackground = value;
    };
    background_button("Dark", crosshair::Background::Dark);
    ImGui::SameLine();
    background_button("Light", crosshair::Background::Light);
    ImGui::SameLine();
    background_button("Busy", crosshair::Background::Busy);
    ImGui::SameLine();
    ImGui::TextColored(TEXT_MUTED, "Background");

    auto zoom_button = [](const char* label, int zoom) {
        const auto color = ImGui::GetStyleColorVec4(ImGuiCol_HeaderActive);
        const bool clicked = g_crosshairPreviewZoom == zoom
            ? style::colored_button(label, color, ImVec2()) : ImGui::Button(label);
        if (clicked) g_crosshairPreviewZoom = zoom;
    };
    zoom_button("1x", 1);
    ImGui::SameLine();
    zoom_button("2x", 2);
    ImGui::SameLine();
    ImGui::Checkbox("Center guide", &g_crosshairCenterGuide);
    constexpr char spreadLabel[] = "Sample spread";
    ImGui::AlignTextToFramePadding();
    ImGui::TextUnformatted(spreadLabel);
    ImGui::SameLine();
    ImGui::SetNextItemWidth(width - ImGui::CalcTextSize(spreadLabel).x - ImGui::GetStyle().ItemSpacing.x);
    ImGui::SliderInt("##SampleSpread", &g_crosshairSampleSpread, 0, 96, "%d px");
}

static void render_crosshair_canvas(const crosshair::Appearance& appearance, int maxHeight) {
    int canvasWidth = static_cast<int>(std::clamp(ImGui::GetContentRegionAvail().x, 1.0f, 481.0f));
    if ((canvasWidth % 2) == 0) --canvasWidth;
    const int canvasHeight = maxHeight % 2 == 0 ? maxHeight - 1 : maxHeight;
    const ImVec2 canvasMin = ImGui::GetCursorScreenPos();
    const ImVec2 canvasMax(canvasMin.x + canvasWidth, canvasMin.y + canvasHeight);
    ImDrawList* draw = ImGui::GetWindowDrawList();
    draw->PushClipRect(canvasMin, canvasMax, true);
    draw_crosshair_sample_background(draw, canvasMin, canvasWidth, canvasHeight);

    const float centerX = static_cast<float>(canvasWidth / 2) + 0.5f;
    const float centerY = static_cast<float>(canvasHeight / 2) + 0.5f;
    if (g_crosshairCenterGuide) {
        const ImU32 guide = IM_COL32(210, 190, 190, 70);
        draw->AddLine(ImVec2(canvasMin.x, canvasMin.y + centerY),
                      ImVec2(canvasMax.x, canvasMin.y + centerY), guide, 1.0f);
        draw->AddLine(ImVec2(canvasMin.x + centerX, canvasMin.y),
                      ImVec2(canvasMin.x + centerX, canvasMax.y), guide, 1.0f);
    }
    const std::vector<crosshair::Primitive> geometry = crosshair::make_scaled_pixel_geometry(
        appearance, canvasWidth, canvasHeight, centerX, centerY,
        static_cast<float>(g_crosshairPreviewZoom),
        static_cast<float>(g_crosshairSampleSpread * g_crosshairPreviewZoom));
    draw_crosshair_preview_geometry(draw, canvasMin, geometry);
    draw->PopClipRect();
    draw->AddRect(canvasMin, canvasMax, ImGui::GetColorU32(ImGuiCol_Border));
    ImGui::Dummy(ImVec2(static_cast<float>(canvasWidth), static_cast<float>(canvasHeight)));

    ImGui::Text("Center pixel: (%d, %d)  Zoom: %dx", canvasWidth / 2, canvasHeight / 2,
                g_crosshairPreviewZoom);
}

static void render_crosshair_preview(const crosshair::Appearance& appearance, bool split) {
    constexpr char sampleNote[] = "Sample only; the game can change spread, scale and tint.";
    ImGui::SeparatorText("Armed preview");
    if (split) {
        text_disabled_wrapped(sampleNote);
        render_crosshair_sample_controls(ImGui::GetContentRegionAvail().x);
        const float footer = ImGui::GetTextLineHeightWithSpacing() + ImGui::GetStyle().ItemSpacing.y;
        const int height = static_cast<int>(std::clamp(ImGui::GetContentRegionAvail().y - footer,
                                                       81.0f, 351.0f));
        render_crosshair_canvas(appearance, height);
    } else {
        constexpr float controlsWidth = 240.0f;
        const int height = static_cast<int>(std::clamp(ImGui::GetContentRegionAvail().y - 23.0f,
                                                       103.0f, 171.0f));
        ImGui::BeginGroup();
        render_crosshair_sample_controls(controlsWidth);
        ImGui::PushTextWrapPos(ImGui::GetCursorPosX() + controlsWidth);
        text_colored_wrapped(TEXT_MUTED, sampleNote);
        ImGui::PopTextWrapPos();
        ImGui::EndGroup();
        ImGui::SameLine();
        ImGui::BeginGroup();
        render_crosshair_canvas(appearance, height);
        ImGui::EndGroup();
    }
}

static void render_crosshair_tab(bool gameAttached) {
    bool changed = false;
    if (!g_crosshairWarning.empty())
        text_colored_wrapped(ImVec4(1.0f, 0.66f, 0.30f, 1.0f), g_crosshairWarning.c_str());
    const bool live = gameAttached && g_crosshairLive.active();
    const ImVec4 selected = ImGui::GetStyle().Colors[ImGuiCol_HeaderActive];
    const float toolbarRight = ImGui::GetCursorPosX() + ImGui::GetContentRegionAvail().x;
    for (const auto target : {crosshair::Target::Armed, crosshair::Target::Unarmed}) {
        const char* label = target == crosshair::Target::Armed ? "Armed" : "Unarmed";
        const ImVec2 size(100, 0);
        const bool clicked = target == g_crosshairTarget ? style::colored_button(label, selected, size) :
            ImGui::Button(label, size);
        if (clicked) g_crosshairTarget = target;

        if (target == crosshair::Target::Armed) ImGui::SameLine();
    }
    if (g_crosshairTarget == crosshair::Target::Armed) {
        constexpr char label[] = "Export as Unarmed DDS";
        const float width = ImGui::CalcTextSize(label).x + 2.0f * ImGui::GetStyle().FramePadding.x;
        ImGui::SameLine(toolbarRight - width);
        if (ImGui::Button(label)) export_armed_texture();
        ImGui::SetItemTooltip("Save a DDS beside the launcher for use on the Unarmed page.");
        if (!g_textureExportStatus.empty()) text_disabled_wrapped(g_textureExportStatus.c_str());
    }
    ImGui::Spacing();
    if (g_crosshairTarget == crosshair::Target::Unarmed) {
        ImGui::SeparatorText("Unarmed scale");
        static const char* sizes[] = {"Half size (0.5x)", "Stock size (1x)", "Double size (2x)", "Quadruple size (4x)"};
        int index = g_crosshairOpts.unarmedScaleExponent + 1;
        ImGui::AlignTextToFramePadding();
        ImGui::TextUnformatted(live ? "Apply live" : "Apply on next launch");
        ImGui::SameLine(164.0f);
        ImGui::SetNextItemWidth(220.0f);
        if (ImGui::Combo("##UnarmedScale", &index, sizes, IM_ARRAYSIZE(sizes))) {
            g_crosshairOpts.unarmedScaleExponent = index - 1;
            changed = true;
        }

        if (gameAttached && !live)
            ImGui::Text("Running: %s", sizes[g_unarmedScaleInstalled + 1]);
        text_disabled_wrapped("Unarmed uses one texture. Scale adjusts the whole image; "
                              "the game still controls distance response and tint.");
        ImGui::Spacing();
        ImGui::SeparatorText("Unarmed texture");
        changed |= ImGui::Checkbox("Use exported Armed texture (next launch)", &g_crosshairOpts.useExportedTexture);
        const bool textureExists = exported_texture_exists();
        if (g_crosshairOpts.useExportedTexture && !textureExists)
            text_colored_wrapped(TEXT_WARNING, "No exported texture found. Export a DDS on the Armed page before launching.");
        else
            text_disabled_wrapped(textureExists ? "unarmed-reticle.dds is available beside the launcher."
                                                 : "Export a DDS on the Armed page to use a custom Unarmed design.");
        if (gameAttached)
            ImGui::TextUnformatted(g_unarmedTextureInstalled ? "Running with exported texture."
                                                              : "Running with game texture.");
    } else {
        const ImVec2 available = ImGui::GetContentRegionAvail();
        const bool split = available.x >= 665.0f && available.y >= 260.0f;
        auto& appearance = crosshair::appearance_for(g_crosshairOpts, crosshair::Target::Armed);
        if (split) {
            ImGui::BeginChild("armed_controls", ImVec2(available.x * 0.53f, 0.0f),
                ImGuiChildFlags_Borders);
        } else {
            render_crosshair_preview(appearance, false);
            ImGui::Spacing();
        }
        ImGui::SeparatorText("Armed appearance");
        if (ImGui::Checkbox("Customize Armed reticle", &g_crosshairOpts.customizeArmed)) {
            changed = true;
        }

        if (live) text_disabled_wrapped("Armed appearance changes apply live.");
        else if (gameAttached && g_crosshairOpts.customizeArmed)
            text_disabled_wrapped("Restart the game to activate Armed customization.");
        else
            text_disabled_wrapped("Customize the design below, then enable it for launch.");
        changed |= crosshair::render_appearance_controls(appearance);

        ImGui::Spacing();
        ImGui::SeparatorText("Spread response");
        g_desktopSpreadVisible = true;
        if (g_desktopSpreadPreview && GetForegroundWindow() != g_hwnd) {
            g_desktopSpreadPreview.reset();
            if (live) g_crosshairLive.publish_spread(g_crosshairOpts.spreadSpeed);
        }
        float speed = g_desktopSpreadPreview.value_or(g_crosshairOpts.spreadSpeed);
        const auto spread = crosshair::render_spread_controls(speed);
        if (spread.commit && GetForegroundWindow() == g_hwnd) {
            const float previous = g_crosshairOpts.spreadSpeed;
            g_crosshairOpts.spreadSpeed = speed;
            if (!save_config()) g_crosshairOpts.spreadSpeed = previous;
            g_desktopSpreadPreview.reset();
            if (live) g_crosshairLive.publish_spread(g_crosshairOpts.spreadSpeed);
        } else if (spread.preview && GetForegroundWindow() == g_hwnd) {
            g_desktopSpreadPreview = speed;
            if (live) g_crosshairLive.publish_spread(speed);
        }
        if (gameAttached && !live) text_disabled_wrapped("Spread response changes apply on the next launch.");

        if (split) {
            ImGui::EndChild();
            ImGui::SameLine();
            ImGui::BeginChild("armed_preview", ImVec2(), ImGuiChildFlags_Borders,
                ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse);
            render_crosshair_preview(appearance, true);
            ImGui::EndChild();
        }
    }
    if (changed) {
        if (live) g_crosshairLive.publish(g_crosshairOpts);
        save_config();
    }
}

static std::vector<std::string> selected_patch_ids() {
    std::vector<std::string> selected;
    for (size_t k = 0; k < g_app.definitions.size(); ++k) {
        if (g_app.enabled[k]) selected.push_back(g_app.definitions[k].str("id"));
    }
    return selected;
}

static size_t launch_patch_count() {
    const auto viewPatch = view_patch_index();
    const bool inactiveHold = patch_enabled(overlay::SourceHoldToHop) && !patch_enabled(overlay::SourceBunnyHopping);
    return std::count(g_app.enabled.begin(), g_app.enabled.end(), true) -
        (viewPatch < g_app.enabled.size() && g_app.enabled[viewPatch]) - inactiveHold;
}

static void handle_launch_request(const std::vector<std::string>& selected, const game_paths::SaveFile* startupSave) {
    // The Autowalk controller owns the primary child handle even when disabled.
    if (g_autowalk.attached()) {
        set_status("Close the running game before launching again.", true);
        return;
    }
    if (g_history.busy()) {
        set_status("Save history is finishing the last session. Try again shortly.",true);
        return;
    }
    if (g_notes.busy() || g_stashNames.busy()) {
        set_status("Still saving PDA data from the last game. Try again shortly.", true);
        return;
    }

    g_app.log.clear();
    g_app.fovWarning.clear();
    std::string fatal;
    const bool wantFov = g_fovOpts.enabledForNextLaunch;
    if (overlay_key_conflicts(g_overlayHotkey)) {
        set_status("Launch failed: the overlay hotkey conflicts with a launcher binding.", true);
        return;
    }
    const int unarmedScale = g_crosshairOpts.unarmedScaleExponent;
    const crosshair::Appearance* armedProfile = nullptr;
    const crosshair::LaunchOptions* options = nullptr;
    crosshair::LaunchOptions request;
    request.spreadSpeed = g_crosshairOpts.spreadSpeed;
    crosshair::TexturePixels texture{};
    if (g_crosshairOpts.customizeArmed) {
        armedProfile = &crosshair::appearance_for(g_crosshairOpts, crosshair::Target::Armed);
        request.live = &g_crosshairLive;
        request.initial = &g_crosshairOpts;
    }
    if (g_crosshairOpts.useExportedTexture) {
        if (!crosshair::load_texture(exported_texture_path(), texture, fatal)) {
            set_status("Launch failed: " + fatal, true);
            return;
        }
        request.texture = &texture;
    }
    if (request.live || request.texture || request.spreadSpeed != 0.0f) options = &request;
    HANDLE childProcess = nullptr;
    DWORD childPid = 0;
    bool fovInstalled = false;
    bool fovControllerAttached = false;
    std::string quickloadStatus;
    bool quickloadInstalled = false;
    std::string fovWarning;
    overlay::LaunchOptions overlayOptions{&g_overlay};
    overlayOptions.record = g_recorder.enabled;
    overlayOptions.rolling = g_history.options.enabled;
    std::copy(g_overlayHotkey.keys.begin(), g_overlayHotkey.keys.end(), overlayOptions.hotkey.begin());
    auto active = selected;
    bool wantWiki = std::find(active.begin(), active.end(), "pda_wiki") != active.end();
    const bool wantNotes = std::find(active.begin(), active.end(), "pda_notes") != active.end();
    const bool wantStashes = std::find(active.begin(), active.end(), "pda_stashes") != active.end();
    const bool wantArtifacts = std::find(active.begin(), active.end(), "pda_artifacts") != active.end();
    const bool wantItems = std::find(active.begin(), active.end(), "pda_items") != active.end();
    if (wantWiki && !wiki_available(true)) {
        active.erase(std::remove(active.begin(), active.end(), "pda_wiki"), active.end());
        g_app.log.push_back({"PDA Wiki unavailable: browser package missing.", true});
        wantWiki = false;
    }
    bool ok = patcher::launch_game(g_app.exePath, g_app.workingDir, active,
        g_app.definitions, g_app.log, fatal,
        &childProcess, &childPid, wantFov, &fovInstalled, &fovWarning,
        unarmedScale, armedProfile, options,
        g_overlayHotkey.keys.empty() && !overlayOptions.record && !overlayOptions.rolling && !wantWiki && !wantNotes && !wantStashes && !wantArtifacts && !wantItems ? nullptr : &overlayOptions, &g_viewSettings, &g_viewLive,
        g_sourceAirAcceleration, &quickloadStatus, startupSave, &quickloadInstalled);
    g_unarmedScaleInstalled = ok ? unarmedScale : 0;
    g_unarmedTextureInstalled = ok && request.texture;
    HANDLE fovProcess = nullptr;
    if (ok && childProcess && wantFov && fovInstalled) {
        if (!DuplicateHandle(GetCurrentProcess(), childProcess, GetCurrentProcess(),
                             &fovProcess, 0, FALSE, DUPLICATE_SAME_ACCESS)) {
            if (!fovWarning.empty()) fovWarning += " ";
            fovWarning += "FOV support was installed, but its controller handle could not be duplicated (Win32 " +
                std::to_string(GetLastError()) + ").";
        }
    }
    if (ok && childProcess) {
        g_recorder.start(g_overlay.take_recorder(), childProcess);
        g_fov.detach();
        g_autowalk.detach();
        g_autowalk.attach(childProcess, childPid);
        g_history.start(g_app.workingDir);
        g_slots.reset();
        g_overlayPid = g_overlay.status() ? childPid : 0;
        g_overlayRunningPatches = 0;
        for (const auto& id : active) g_overlayRunningPatches |= overlay_patch(id);
        if (!quickloadInstalled) g_overlayRunningPatches &= ~overlay::Quickload;
        if (wantNotes && g_overlay.status())
            g_notes.start(exported_texture_path().parent_path(), g_overlay.status()->notebook);
        if ((wantNotes || wantStashes || wantArtifacts || wantItems) && g_overlay.status())
            g_stashNames.start(exported_texture_path().parent_path(), g_overlay.status()->stashNames, true);
        if (!(g_overlayRunningPatches & overlay::SourceBunnyHopping))
            g_overlayRunningPatches &= ~overlay::SourceHoldToHop;
        childProcess = nullptr; // primary handle ownership transferred
        if (fovProcess) {
            g_fov.attach(fovProcess, childPid, g_fovOpts.desired);
            fovProcess = nullptr; // FOV controller owns the duplicate
            fovControllerAttached = true;
        }
    }
    if (childProcess) CloseHandle(childProcess);
    if (fovProcess) CloseHandle(fovProcess);
    g_app.fovWarning = fovWarning;
    if (ok && wantFov && !fovInstalled && g_app.fovWarning.empty())
        g_app.fovWarning = "Support was not installed; the game launched without Dynamic FOV.";
    if (ok && !g_autowalk.attached()) {
        if (!g_app.fovWarning.empty()) g_app.fovWarning += " ";
        g_app.fovWarning += "The game launched, but its process handle could not be retained.";
    }
    save_config();
    if (ok) {
        set_status("Launched with " + std::to_string(launch_patch_count()) + " patch(es) selected." +
            (quickloadStatus.empty() ? "" : " " + quickloadStatus) +
            (fovControllerAttached ? " Dynamic FOV control attached." : "") +
            (g_unarmedScaleInstalled != 0 || g_crosshairLive.active() || g_unarmedTextureInstalled
                ? " Reticle patch installed." : ""));
    } else {
        set_status("Launch failed: " + fatal, true);
    }
}

static void render_view_tab() {
    g_viewTabVisible = true;
    const auto patch = view_patch_index();
    const bool available = patch < g_app.enabled.size();
    const bool savedEnabled = available && g_app.enabled[patch];
    bool enabled = savedEnabled;
    auto draft = g_desktopViewDraft.value_or(g_viewSettings);
    ImGui::SeparatorText("Better third person");
    if (!available)
        text_colored_wrapped(TEXT_WARNING, "Better third person is not available in patches.json.");
    ImGui::BeginDisabled(!available);
    const auto changes = thirdperson::render_view_controls(draft, enabled, available, g_viewLive.active());
    ImGui::EndDisabled();
    if (changes.commit && (!thirdperson::same_settings(draft, g_viewSettings) ||
                           enabled != savedEnabled)) {
        const auto result = commit_view(draft, enabled);
        cancel_desktop_view_preview();
        g_viewWarning = result == overlay::Result::Ok ? "" : "Could not save View settings.";
    } else if (changes.active && (changes.changed || g_desktopViewDraft)) {
        if (!g_overlayViewPreview &&
            (draft.horizontal != g_viewSettings.horizontal || draft.vertical != g_viewSettings.vertical))
            g_viewLive.publish(g_viewSettings, &draft);
        else if (!g_overlayViewPreview && g_desktopViewDraft)
            g_viewLive.publish(g_viewSettings);
        g_desktopViewDraft = draft;
    } else {
        cancel_desktop_view_preview();
    }
    if (!g_viewWarning.empty()) text_colored_wrapped(TEXT_WARNING, g_viewWarning.c_str());
}

static void render_patch_row(size_t index, const std::string& name, const std::string& description) {
    ImGui::PushID(static_cast<int>(index));
    ImGui::TableNextRow();
    ImGui::TableSetColumnIndex(0);
    const ImVec2 cellMin = ImGui::GetCursorScreenPos();
    const float cellWidth = ImGui::GetContentRegionAvail().x;
    const float lineH = ImGui::GetTextLineHeight();
    const ImVec2 namePos(cellMin.x + 2.0f, cellMin.y + (PATCH_ROW_HEIGHT - lineH) * 0.5f);
    const ImVec2 hintSize = ImGui::CalcTextSize("(?)");
    const float cellRight = cellMin.x + cellWidth;
    const ImVec2 hintPos(std::min(namePos.x + ImGui::CalcTextSize(name.c_str()).x + 5.0f,
                                 cellRight - hintSize.x), namePos.y);
    const bool clicked = ImGui::InvisibleButton("##patch_row", ImVec2(-1.0f, PATCH_ROW_HEIGHT),
                                               ImGuiButtonFlags_EnableNav);
    const bool rowHovered = ImGui::IsItemHovered();
    const ImVec2 mouse = ImGui::GetIO().MousePos;
    const bool overHint = !description.empty() && rowHovered &&
        mouse.x >= hintPos.x && mouse.x < hintPos.x + hintSize.x &&
        mouse.y >= hintPos.y && mouse.y < hintPos.y + lineH;
    if (clicked && !overHint) {
        g_app.enabled[index] = !g_app.enabled[index];
        save_config();
    }

    ImDrawList* draw = ImGui::GetWindowDrawList();
    if (rowHovered) {
        draw->AddRectFilled(cellMin, ImVec2(cellRight, cellMin.y + PATCH_ROW_HEIGHT),
                            ImGui::GetColorU32(ImGuiCol_HeaderHovered, 0.35f));
        if (!overHint) ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
    }
    const float nameRight = description.empty() ? cellRight : hintPos.x - 4.0f;
    draw->PushClipRect(cellMin, ImVec2(nameRight, cellMin.y + PATCH_ROW_HEIGHT), true);
    draw->AddText(namePos, ImGui::GetColorU32(g_app.enabled[index] ? TEXT_SUCCESS : TEXT_MUTED), name.c_str());
    draw->PopClipRect();
    if (!description.empty()) draw->AddText(hintPos, ImGui::GetColorU32(TEXT_MUTED), "(?)");
    if (overHint) {
        ImGui::BeginTooltip();
        ImGui::PushTextWrapPos(ImGui::GetFontSize() * 35.0f);
        ImGui::TextUnformatted(description.c_str());
        ImGui::PopTextWrapPos();
        ImGui::EndTooltip();
    }
    ImGui::TableSetColumnIndex(1);
    draw_status_cell(index);
    ImGui::PopID();
}

static bool is_listed_patch(size_t index, size_t viewPatch) {
    constexpr uint32_t otherTabs = overlay::ArtifactDecay | overlay::LoadingScreen | overlay::RoundedCursor | overlay::PdaWiki |
                                   overlay::PdaNotes | overlay::PdaStashes | overlay::PdaArtifacts | overlay::PdaItems | sourceMovementPatches;
    return index != viewPatch && !(overlay_patch(g_app.definitions[index].str("id")) & otherTabs);
}

static void render_patches_tab() {
    ImGui::SeparatorText("Game paths");
    static char exeDraft[MAX_PATH]{};
    static char cwdDraft[MAX_PATH]{};
    render_path_line("Game executable", "Path to XR_3DA.exe", g_app.exePath, exeDraft);
    render_path_line("Working folder", "Game installation folder", g_app.workingDir, cwdDraft);
    text_disabled_wrapped("Press Enter or click away to save a path.");

    ImGui::Spacing();
    ImGui::SeparatorText("Startup patches");
    static char search[128]{};
    const auto& style = ImGui::GetStyle();
    const float actionsWidth = ImGui::CalcTextSize("Reload list").x + ImGui::CalcTextSize("Disable listed").x
        + 4.0f * style.FramePadding.x + 2.0f * style.ItemSpacing.x;
    ImGui::SetNextItemWidth(ImGui::GetContentRegionAvail().x - actionsWidth);
    ImGui::PushStyleColor(ImGuiCol_TextDisabled, TEXT_MUTED);
    ImGui::InputTextWithHint("##search", "Filter patches...", search, IM_ARRAYSIZE(search));
    ImGui::PopStyleColor();

    size_t viewPatch = view_patch_index();
    ImGui::SameLine();
    if (ImGui::Button("Reload list")) {
        const auto previous = selected_patch_ids();
        g_app.log.clear();
        load_definitions();
        viewPatch = view_patch_index();
        if (g_app.log.empty()) {
            for (size_t k = 0; k < g_app.definitions.size(); ++k) {
                if (!is_listed_patch(k, viewPatch))
                    g_app.enabled[k] = std::find(previous.begin(), previous.end(),
                        g_app.definitions[k].str("id")) != previous.end();
            }
        }
        if (g_app.log.empty()) set_status("Reloaded patches.json.");
        else set_status(g_app.log.back().text, true);
    }
    ImGui::SetItemTooltip("Reload patches.json and clear the listed selections.");
    ImGui::SameLine();
    if (ImGui::Button("Disable listed")) {
        for (size_t k = 0; k < g_app.enabled.size(); ++k) {
            if (is_listed_patch(k, viewPatch)) g_app.enabled[k] = false;
        }
        save_config();
        set_status("All listed patches disabled.");
    }
    ImGui::SetItemTooltip("Disable all startup patches in this list, including any hidden by the filter.");

    const std::string_view filter(search);
    size_t total = 0;
    size_t matched = 0;
    size_t enabled = 0;
    if (ImGui::BeginTable("patches", 2, ImGuiTableFlags_RowBg | ImGuiTableFlags_BordersInnerH)) {
        ImGui::TableSetupColumn("Patch", ImGuiTableColumnFlags_WidthStretch);
        ImGui::TableSetupColumn("Enabled", ImGuiTableColumnFlags_WidthFixed, 84.0f);
        ImGui::TableHeadersRow();
        for (size_t k = 0; k < g_app.definitions.size(); ++k) {
            if (!is_listed_patch(k, viewPatch)) continue;
            ++total;
            const auto& def = g_app.definitions[k];
            const std::string name = def.str("name", def.str("id"));
            const auto match = std::search(name.begin(), name.end(), filter.begin(), filter.end(),
                [](unsigned char a, unsigned char b) { return std::tolower(a) == std::tolower(b); });
            if (filter.empty() || match != name.end()) {
                ++matched;
                render_patch_row(k, name, def.str("description"));
            }
            if (g_app.enabled[k]) ++enabled;
        }
        ImGui::EndTable();
    }
    if (total == 0) text_disabled_wrapped("No startup patches found in patches.json.");
    else if (matched == 0) text_disabled_wrapped("No patches match the filter.");
    else if (!filter.empty()) ImGui::TextColored(TEXT_MUTED, "Showing %zu of %zu patches.", matched, total);
    if (total) ImGui::TextColored(TEXT_MUTED, "%zu of %zu listed patches enabled.", enabled, total);
}

static void render_launch_details() {
    if (!ImGui::IsPopupOpen("Launch details")) return;
    const ImVec2 display = ImGui::GetIO().DisplaySize;
    const float height = g_app.log.empty() ? 150.0f : 380.0f;
    ImGui::SetNextWindowSize(ImVec2(std::min(620.0f, display.x - 32.0f),
                                   std::min(height, display.y - 32.0f)), ImGuiCond_Appearing);
    bool open = true;
    if (!ImGui::BeginPopupModal("Launch details", &open,
            ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoSavedSettings)) return;
    ImGui::BeginChild("log", ImVec2(0.0f, -ImGui::GetFrameHeightWithSpacing()), ImGuiChildFlags_Borders);
    text_colored_wrapped(g_app.launchFailed ? TEXT_ERROR : TEXT_MUTED, g_app.launchStatus.c_str());
    if (!g_app.fovWarning.empty()) text_colored_wrapped(TEXT_WARNING, g_app.fovWarning.c_str());
    if (!g_app.log.empty()) {
        ImGui::SeparatorText("Log");
        for (const LogLine& line : g_app.log) {
            if (line.isError) text_colored_wrapped(TEXT_ERROR, line.text.c_str());
            else ImGui::TextWrapped("%s", line.text.c_str());
        }
    }
    ImGui::EndChild();
    if (ImGui::Button("Close") || ImGui::IsKeyPressed(ImGuiKey_Escape)) ImGui::CloseCurrentPopup();
    ImGui::EndPopup();
}

static void render_footer() {
    ImGui::Separator();
    const auto& style = ImGui::GetStyle();
    const float detailsWidth = ImGui::CalcTextSize("Launch details").x + 2.0f * style.FramePadding.x;
    const float savesWidth=ImGui::CalcTextSize("Saves").x+2*style.FramePadding.x;
    const ImVec2 statusSize(ImGui::GetContentRegionAvail().x - detailsWidth - savesWidth - 2*style.ItemSpacing.x,
                            2.0f * ImGui::GetTextLineHeightWithSpacing());
    ImGui::BeginChild("status", statusSize, ImGuiChildFlags_None,
        ImGuiWindowFlags_NoBackground | ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse);
    ImGui::AlignTextToFramePadding();
    const char* status = g_app.status.c_str();
    if (g_app.status == "Ready." && !g_app.exePath[0]) status = "Set the game executable on the Patches tab.";
    text_colored_wrapped(g_app.statusIsError ? TEXT_ERROR : TEXT_MUTED, status);
    ImGui::SetItemTooltip("%s", status);
    ImGui::EndChild();
    ImGui::SameLine();
    if (ImGui::Button("Saves")) ImGui::OpenPopup("Saved games");
    ImGui::SetItemTooltip("Browse, compare or launch a saved game.");
    ImGui::SameLine();
    if (ImGui::Button("Launch details", ImVec2(detailsWidth, 0.0f))) ImGui::OpenPopup("Launch details");
    render_launch_details();
    saves::browser(g_device,g_app.workingDir,g_autowalk.attached(),[](const game_paths::SaveFile& file) {
        handle_launch_request(selected_patch_ids(),&file);
        g_app.launchStatus=g_app.status;
        g_app.launchFailed=g_app.statusIsError;
    });
}

struct LaunchPreview {
    game_paths::SaveList saves;
    game_paths::StartupSave save;
    std::string folder;
    size_t index = 0;
    double refreshAt = 0;
    float wheel = 0;
    float width = 0;
    bool pressed = false;

    void update(bool attached) {
        // Keep the exact destination from mouse-down through release.
        if (pressed) return;
        if (attached || !ImGui::GetIO().KeyShift || folder != g_app.workingDir) {
            *this = {};
            if (attached || !ImGui::GetIO().KeyShift) return;
            folder = g_app.workingDir;
        }
        // While browsing, freeze the order so a new save cannot move the selection.
        if (index == 0 && ImGui::GetTime() >= refreshAt) {
            saves = game_paths::startup_saves(folder);
            save = saves.preview(0);
            refreshAt = ImGui::GetTime() + 0.5;
        }
    }

    void scroll(float delta) {
        if (saves.files.size() < 2) return;
        wheel -= delta;
        const float steps = std::trunc(wheel);
        wheel -= steps;
        if (!steps) return;
        const size_t next = static_cast<size_t>(std::clamp(double(index) + steps, 0.0, double(saves.files.size() - 1)));
        if (next == index) return;
        index = next;
        save = saves.preview(index);
    }

    void tooltip() const {
        if (saves.files.empty()) {
            if (!save.reason.empty()) ImGui::SetTooltip("%s\nLaunching to the main menu.", save.reason.c_str());
            else ImGui::SetTooltip("Hold Shift to load the newest save. Scroll here with Shift to browse saves.");
            return;
        }
        const auto& file = saves.files[index];
        FILETIME utc{DWORD(file.modified), DWORD(file.modified >> 32)}, local{};
        SYSTEMTIME date{};
        if (!ImGui::BeginTooltip()) return;
        ImGui::Text("Save %zu of %zu", index + 1, saves.files.size());
        if (FileTimeToLocalFileTime(&utc, &local) && FileTimeToSystemTime(&local, &date)) {
            ImGui::SameLine();
            ImGui::Text("  %04d-%02d-%02d  %02d:%02d:%02d", date.wYear, date.wMonth, date.wDay,
                        date.wHour, date.wMinute, date.wSecond);
        }
        ImGui::PushTextWrapPos(std::min(640.0f, ImGui::GetIO().DisplaySize.x - 50.0f));
        ImGui::TextUnformatted(std::filesystem::path(file.name).u8string().c_str());
        if (!save.reason.empty()) ImGui::TextColored(TEXT_WARNING, "%s\nLaunching to the main menu.", save.reason.c_str());
        if (saves.files.size() > 1) ImGui::TextColored(TEXT_MUTED, "Scroll down for older saves, up for newer ones.");
        ImGui::PopTextWrapPos();
        ImGui::EndTooltip();
    }
};

static std::string launch_label(const std::string& filename, float maxWidth) {
    if (filename.empty()) return "Launch (Main Menu)###launch";
    std::string text = "Launch (" + filename + ")";
    if (ImGui::CalcTextSize(text.c_str()).x > maxWidth) {
        const std::string tail = "..." + filename.substr(filename.size() - 4) + ")";
        const float space = maxWidth - ImGui::CalcTextSize(tail.c_str()).x;
        const char* end = nullptr;
        ImGui::GetFont()->CalcTextSizeA(ImGui::GetFontSize(), space, 0, text.c_str(), nullptr, &end);
        text.resize(end - text.c_str());
        text += tail;
    }
    return text + "###launch";
}

static void render_ui() {
    ImGui::SetNextWindowPos(ImVec2(0, 0));
    ImGui::SetNextWindowSize(ImGui::GetIO().DisplaySize);
    ImGui::Begin("##Main", nullptr, ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoResize |
        ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoScrollbar |
        ImGuiWindowFlags_NoScrollWithMouse | ImGuiWindowFlags_NoSavedSettings);

    constexpr float launchGap = 8.0f;
    const ImVec2 headerOrigin = ImGui::GetCursorScreenPos();
    const float headerWidth = ImGui::GetContentRegionAvail().x;
    const float footerHeight = 2.0f * ImGui::GetTextLineHeightWithSpacing() + 8.0f;
    const struct { const char* label; void (*draw)(); } pages[] = {
        {"Patches", render_patches_tab},
        {"Crosshair", [] { render_crosshair_tab(g_autowalk.attached()); }},
        {"FOV", render_fov_tab},
        {"View", render_view_tab},
        {"Movement", render_movement_tab},
        {"PDA", render_pda_tab},
        {"Others", render_others_tab},
    };
    const ImVec2 pagePadding = ImGui::GetStyle().FramePadding;
    const bool attached = g_autowalk.attached();
    static LaunchPreview preview;
    preview.update(attached);
    preview.pressed = false;
    const float tabGaps = ImGui::GetStyle().ItemInnerSpacing.x * (IM_ARRAYSIZE(pages) - 1);
    constexpr float compactPadding = 2.0f;
    float minTabs = tabGaps;
    for (const auto& page : pages) {
        // ImGui reserves one extra pixel on tabs without a close button.
        minTabs += ImGui::CalcTextSize(page.label).x + 2.0f * compactPadding + 1.0f;
    }
    const float maxWidth = headerWidth - minTabs - launchGap;
    const auto buttonLabel = launch_label(preview.save.filename, maxWidth - 2.0f * pagePadding.x);
    const float labelWidth = ImGui::CalcTextSize(buttonLabel.c_str(), nullptr, true).x + 2.0f * pagePadding.x;
    // Scrolling to a shorter name must not move the button out from under the pointer.
    preview.width = std::min(maxWidth, std::max(preview.width, labelWidth));
    const float launchWidth = preview.width;
    const bool compact = headerWidth - launchWidth - launchGap <
        minTabs + 2.0f * IM_ARRAYSIZE(pages) * (pagePadding.x + 12.0f - compactPadding);
    const float tabArea = headerWidth - launchWidth - launchGap - tabGaps;
    // Both padded tab helpers add six horizontal pixels to the frame padding.
    const float tabWidth = std::min(76.0f, tabArea / IM_ARRAYSIZE(pages) - 2.0f * (pagePadding.x + 12.0f));
    bool launchRequested = false;
    if (style::begin_padded_tab_bar("main_tabs", launchWidth + launchGap, 0, compact ? compactPadding : -1.0f)) {
        const ImVec2 pageOrigin = ImGui::GetCursorPos();
        ImGui::SetCursorScreenPos(ImVec2(headerOrigin.x + headerWidth - launchWidth, headerOrigin.y));
        ImGui::BeginDisabled(attached);
        ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(pagePadding.x, ImGui::GetStyle().FramePadding.y));
        launchRequested = style::colored_button(buttonLabel.c_str(), ImVec4(0.30f, 0.12f, 0.12f, 1.0f),
                                                 ImVec2(launchWidth, 0.0f));
        ImGui::PopStyleVar();
        preview.pressed = ImGui::IsItemActive();
        ImGui::EndDisabled();
        if (attached && ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
            ImGui::SetTooltip("Close the running game before launching again.");
        else if (!attached && !preview.pressed && !launchRequested && ImGui::IsItemHovered()) {
            const auto& io = ImGui::GetIO();
            if (io.KeyShift && io.MouseWheel) preview.scroll(io.MouseWheel);
            if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayNormal)) preview.tooltip();
        }
        ImGui::SetCursorPos(pageOrigin);
        for (const auto& page : pages) {
            // The compact strip skips the extra horizontal padding but keeps the same tab IDs.
            const bool selected = compact ? ImGui::BeginTabItem((std::string(page.label) + "###" + page.label).c_str())
                : style::begin_padded_tab_item(page.label, tabWidth);
            if (!selected) continue;
            ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(8, TOP_SECTION_GAP));
            ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, pagePadding);
            ImGui::SetCursorPosY(ImGui::GetCursorPosY() + 7.0f);
            if (ImGui::BeginChild("page", ImVec2(0.0f, -footerHeight), ImGuiChildFlags_None,
                    ImGuiWindowFlags_NoBackground))
                page.draw();
            ImGui::EndChild();
            ImGui::PopStyleVar(2);
            style::end_padded_tab_item();
        }
        style::end_padded_tab_bar();
    }
    // Let edited controls commit before using the selected patches and paths.
    if (launchRequested) {
        handle_launch_request(selected_patch_ids(), preview.save.filename.empty() ? nullptr : &preview.saves.files[preview.index]);
        g_app.launchStatus = g_app.status;
        g_app.launchFailed = g_app.statusIsError;
    }
    render_footer();
    render_capture_popup();
    ImGui::End();
}

static bool service_overlay_input() {
    const auto* requests = g_overlay.requests();
    if (!requests || !g_overlayPid) return false;
    DWORD pid = 0;
    GetWindowThreadProcessId(GetForegroundWindow(), &pid);
    return pid == g_overlayPid &&
        overlay::fresh(GetTickCount64(), requests->interactiveFrame.load(std::memory_order_acquire),
                       overlay::inputTimeout);
}

static overlay::Result set_overlay_patch(uint32_t argument) {
    using overlay::Result;
    const auto bit = argument >> 1;
    if (bit != overlay::FocusPause && bit != overlay::CursorClip && bit != overlay::WindowsLayout &&
        bit != overlay::ZeroHeadBob && bit != overlay::SourceAirStrafing && bit != overlay::SourceBunnyHopping &&
        bit != overlay::SourceHoldToHop && bit != overlay::ArtifactDecay && bit != overlay::LoadingScreen &&
        bit != overlay::PdaWiki && bit != overlay::PdaNotes && bit != overlay::PdaStashes &&
        bit != overlay::RoundedCursor && bit != overlay::Quickload && bit != overlay::PdaArtifacts && bit != overlay::PdaItems)
        return Result::Invalid;
    return commit_patch_selection(overlay_patch_index(bit), (argument & 1u) != 0);
}

static void cancel_overlay_preview() {
    if (g_fovBeforeDrag && g_fov.ready()) g_fov.apply(*g_fovBeforeDrag);
    if (g_reticlePreviewScale) g_crosshairLive.publish(g_crosshairOpts);
    if (g_overlayViewPreview) {
        g_viewLive.publish(g_viewSettings);
        g_overlayViewPreview = false;
    }
    g_fovBeforeDrag.reset();
    g_reticlePreviewScale.reset();
}

static overlay::Result preview_overlay_fov(float degrees) {
    using overlay::Result;
    if (!overlay::valid_fov(degrees) || degrees > fov::kTargetMax) return Result::Invalid;
    if (!g_fov.ready() || !g_fov.has_value() || !overlay::valid_fov(g_fov.value()))
        return Result::FovUnavailable;
    const float previous = g_fov.value();
    if (previous == degrees) return Result::Ok;
    if (!g_fov.apply(degrees)) return Result::FovUnavailable;
    if (!g_fovBeforeDrag) g_fovBeforeDrag = previous;
    return Result::Ok;
}

static bool overlay_reticle_settings(const overlay::ReticleOptions& settings, crosshair::Settings& candidate) {
    const auto& words = settings.armed;
    if (settings.useTexture > 1 || words[0] > 1 || words[6] > 1 ||
        words[1] > static_cast<uint32_t>(crosshair::Shape::CrossDot)) return false;
    for (const auto i : {2, 3, 4, 5, 7, 16})
        if (words[i] > 96) return false;
    candidate = g_crosshairOpts;
    candidate.useExportedTexture = settings.useTexture != 0;
    candidate.unarmedScaleExponent = settings.scale;
    candidate.spreadSpeed = settings.spreadSpeed;
    candidate.customizeArmed = words[0] != 0;
    crosshair::appearance_for(candidate, crosshair::Target::Armed) = crosshair::decode_armed(words);
    std::string error;
    return crosshair::valid_settings(candidate, error);
}

static overlay::Result apply_overlay_edit(const overlay::Edit& edit) {
    using overlay::Action;
    using overlay::Result;
    switch (edit.action) {
    case Action::SetPatch:
        return set_overlay_patch(edit.argument);
    case Action::SetArtifactDecayOptions:
        return artifactdecay::valid_options(edit.argument)
            ? commit_artifact_decay_options(artifactdecay::decode_options(edit.argument))
            : Result::Invalid;
    case Action::SetAirAcceleration:
        return edit.argument == 0 ? commit_air_acceleration(edit.degrees) : Result::Invalid;
    case Action::SetView:
        return edit.argument <= 1 ? commit_view(edit.camera, edit.argument != 0) : Result::Invalid;
    case Action::SetFov: {
        const auto& settings = edit.fov;
        if (edit.argument > 1 || settings.enabled > 1 || settings.hotkeys > 1 ||
            !(settings.target >= fov::kMin && settings.target <= fov::kTargetMax) ||
            !fov::valid_step(settings.step) ||
            !std::all_of(settings.presets.begin(), settings.presets.end(), overlay::valid_fov))
            return Result::Invalid;
        if (edit.argument && g_fov.ready()) {
            const auto result = preview_overlay_fov(edit.degrees);
            if (result != Result::Ok) return result;
        }
        const auto previous = g_fovOpts;
        g_fovOpts.enabledForNextLaunch = settings.enabled != 0;
        g_fovOpts.hotkeysEnabled = settings.hotkeys != 0;
        g_fovOpts.desired = settings.target;
        g_fovOpts.step = settings.step;
        g_fovOpts.presets = settings.presets;
        if (save_config()) {
            if (edit.argument) g_fovBeforeDrag.reset();
            return Result::Ok;
        }
        g_fovOpts = previous;
        return Result::SaveFailed;
    }
    case Action::ApplyFov:
        if (!overlay::valid_fov(edit.degrees)) return Result::Invalid;
        return g_fov.apply(edit.degrees) ? Result::Ok : Result::FovUnavailable;
    case Action::RestoreFov:
        return g_fov.restore() ? Result::Ok : Result::FovUnavailable;
    case Action::SetReticle: {
        crosshair::Settings candidate;
        if (!overlay_reticle_settings(edit.reticle, candidate)) return Result::Invalid;
        const auto previous = g_crosshairOpts;
        g_crosshairOpts = candidate;
        if (!save_config()) {
            g_crosshairOpts = previous;
            return Result::SaveFailed;
        }
        if (g_crosshairLive.active()) g_crosshairLive.publish(g_crosshairOpts);
        g_reticlePreviewScale.reset();
        return Result::Ok;
    }
    case Action::ExportReticle:
        if (edit.argument > 1) return Result::Invalid;
        return save_armed_texture(edit.argument != 0, g_textureExportStatus) ? Result::Ok : Result::ExportFailed;
    case Action::SetAutowalk: {
        if (edit.argument > 1) return Result::Invalid;
        const bool previous = g_autowalkOpts.enabled;
        g_autowalkOpts.enabled = edit.argument != 0;
        if (save_config()) return Result::Ok;
        g_autowalkOpts.enabled = previous;
        return Result::SaveFailed;
    }
    default:
        return Result::Invalid;
    }
}

static overlay::View overlay_view() {
    overlay::View view;
    if (g_recorder.available()) {
        view.flags |= overlay::Recording;
        if (g_recorder.writing()) view.flags |= overlay::ExportingReport;
        else if (!g_recorder.message().empty())
            view.flags |= g_recorder.saved() ? overlay::ReportSaved : overlay::ReportFailed;
    }
    if (!g_autowalk.walking()) view.flags |= overlay::InputReady;
    if (g_fov.ready() && g_fov.has_value()) {
        view.flags |= overlay::FovReady;
        view.currentFov = g_fov.value();
        view.initialFov = g_fov.initial_value();
    } else if (g_fov.pending()) {
        view.flags |= overlay::FovStarting;
    } else if (g_fov.attached() || !g_app.fovWarning.empty()) {
        view.flags |= overlay::FovFailed;
    }
    if (g_crosshairLive.active()) view.flags |= overlay::ReticleLive;
    if (g_viewLive.active()) view.flags |= overlay::ViewLive;
    if (g_unarmedTextureInstalled) view.flags |= overlay::ReticleTextureInstalled;
    if (g_autowalkOpts.enabled) view.flags |= overlay::AutowalkEnabled;
    if (exported_texture_exists()) view.flags |= overlay::ExportExists;
    view.runningUnarmedScale = g_crosshairLive.active() ?
        g_reticlePreviewScale.value_or(g_crosshairOpts.unarmedScaleExponent) : g_unarmedScaleInstalled;
    view.runningPatches = g_overlayRunningPatches;
    for (size_t i = 0; i < g_app.definitions.size(); ++i) {
        const auto bit = overlay_patch(g_app.definitions[i].str("id"));
        if (bit == overlay::PdaWiki && !wiki_available()) continue;
        view.availablePatches |= bit;
        if (g_app.enabled[i]) view.savedPatches |= bit;
    }
    view.fov = {g_fovOpts.enabledForNextLaunch, g_fovOpts.hotkeysEnabled, g_fovOpts.desired,
                g_fovOpts.step, g_fovOpts.presets};
    view.reticle = {g_crosshairOpts.useExportedTexture,
                    g_crosshairOpts.unarmedScaleExponent,
                     crosshair::encode_armed(g_crosshairOpts.customizeArmed,
                         crosshair::appearance_for(g_crosshairOpts, crosshair::Target::Armed)),
                    g_crosshairOpts.spreadSpeed};
    view.camera = g_viewSettings;
    view.airAcceleration = g_sourceAirAcceleration;
    view.decayOptions = artifactdecay::encode_options(g_artifactDecayOptions);
    return view;
}

static void service_overlay(bool interactive) {
    auto* status = g_overlay.status();
    if (!status) return;
    const auto* requests = g_overlay.requests();
    const bool accepting = interactive && !g_autowalk.walking();
    if (g_history.options.enabled) g_slots.tick(g_app.workingDir,status->saves,requests->saves);
    if (g_overlayRunningPatches & overlay::PdaNotes)
        g_notes.tick(status->notebook,requests->notebook,GetTickCount64());
    if (g_overlayRunningPatches & (overlay::PdaNotes | overlay::PdaStashes | overlay::PdaArtifacts | overlay::PdaItems))
        g_stashNames.tick(status->stashNames,requests->stashNames,GetTickCount64());
    if (g_overlayRunningPatches & overlay::PdaWiki) {
        const auto offer = g_wiki.tick(interactive && overlay::fresh(GetTickCount64(),
            requests->wikiFrame.load(std::memory_order_acquire), overlay::inputTimeout));
        wiki::Offer prior;
        uint32_t ticket = 0;
        if (!status->wikiOffer.read(prior, ticket) || std::memcmp(&prior, &offer, sizeof(offer)))
            status->wikiOffer.publish(offer);
    }
    const bool panelOpen = accepting && overlay::fresh(GetTickCount64(),
        requests->panelFrame.load(std::memory_order_acquire), overlay::inputTimeout);
    overlay::Edit edit;
    uint32_t sequence = 0;
    uint64_t ack = 0;
    if (requests->edit.read(edit, sequence) &&
        sequence != overlay::ticket(status->ack.load(std::memory_order_relaxed))) {
        using overlay::Action;
        using overlay::Result;
        Result result = Result::Invalid;
        if (edit.action == Action::PreviewFov) {
            if (panelOpen) result = preview_overlay_fov(edit.degrees);
        } else if (edit.action == Action::PreviewReticle) {
            crosshair::Settings candidate;
            if (panelOpen && g_crosshairLive.active() && overlay_reticle_settings(edit.reticle, candidate)) {
                g_crosshairLive.publish(candidate);
                g_reticlePreviewScale = candidate.unarmedScaleExponent;
                result = Result::Ok;
            }
        } else if (edit.action == Action::PreviewView) {
            if (panelOpen && g_viewLive.active() && thirdperson::valid_settings(edit.camera)) {
                cancel_desktop_view_preview();
                g_viewLive.publish(g_viewSettings, &edit.camera);
                g_overlayViewPreview = true;
                result = Result::Ok;
            }
        } else if (edit.action == Action::CancelViewPreview) {
            if (g_overlayViewPreview) {
                g_viewLive.publish(g_viewSettings);
                g_overlayViewPreview = false;
            }
            result = Result::Ok;
        } else {
            const bool finalDrag = edit.action == Action::SetReticle || edit.action == Action::SetView ||
                (edit.action == Action::SetFov && edit.argument == 1);
            if (!finalDrag) cancel_overlay_preview();
            if (accepting) result = apply_overlay_edit(edit);
            if (finalDrag) cancel_overlay_preview();
        }
        ack = overlay::reply(sequence, result);
    }
    if (!panelOpen) cancel_overlay_preview();
    const auto view = overlay_view();
    if (g_recorder.available() || g_recorder.writing()) {
        DWORD pid = 0;
        GetWindowThreadProcessId(GetForegroundWindow(), &pid);
        g_recorder.tick(true, pid && pid == g_overlayPid, view.runningPatches, view.flags, view.currentFov);
    }
    overlay::View previous;
    if (!status->view.read(previous, sequence) || std::memcmp(&previous, &view, sizeof(view)) != 0)
        status->view.publish(view);
    if (ack) status->ack.store(ack, std::memory_order_release);
    status->heartbeat.store(GetTickCount64(), std::memory_order_release);
}

static void tick_game_session() {
    const bool interactive = service_overlay_input();
    g_autowalk.tick(g_autowalkOpts, interactive);
    if (!g_autowalk.attached()) {
        g_recorder.tick(false, false, 0, 0, 0);
        g_history.stop();
        finish_notes();
        g_overlay.reset();
        g_wiki.reset();
        g_overlayPid = 0;
        g_overlayRunningPatches = 0;
        g_crosshairLive.reset();
        g_viewLive.reset();
        g_overlayViewPreview = false;
        g_fovBeforeDrag.reset();
        g_reticlePreviewScale.reset();
        g_desktopSpreadPreview.reset();
    }
    g_fov.tick(g_fovOpts, interactive);
    service_overlay(interactive);
}

// A fullscreen D3D9 game can leave the launcher's device lost for the entire
// session. Keep the previous 50 ms device/message retry cadence while both
// runtime controllers continue polling at roughly 10 ms intervals.
static void wait_for_device() {
    const ULONGLONG until = GetTickCount64() + 50;
    do {
        Sleep(10);
        tick_game_session();
    } while (GetTickCount64() < until);
}


int WINAPI WinMain(HINSTANCE hInstance, HINSTANCE, LPSTR commandLine, int nCmdShow) {
    const int workerExitCode = autowalk::worker_command(commandLine);
    if (workerExitCode >= 0) return workerExitCode;

    // Be DPI-aware so the 800x600 layout stays true on scaled displays.
    if (HMODULE user32 = GetModuleHandleA("user32.dll")) {
        using Fn = BOOL (WINAPI *)(void*);
        bool done = false;
        if (auto setDpi = reinterpret_cast<Fn>(GetProcAddress(user32, "SetProcessDpiAwarenessContext"))) {
            done = setDpi(reinterpret_cast<void*>(-4)) != FALSE; // PER_MONITOR_AWARE_V2
        }
        if (!done) {
            using LegacyFn = BOOL (WINAPI *)();
            if (auto setAware = reinterpret_cast<LegacyFn>(GetProcAddress(user32, "SetProcessDpiAware"))) {
                setAware();
            }
        }
    }

    WNDCLASSEX wc{};
    wc.cbSize = sizeof(wc);
    wc.lpfnWndProc = wnd_proc;
    wc.hInstance = hInstance;
    wc.lpszClassName = "OP2LauncherWindow";
    wc.hbrBackground = nullptr;
    wc.hCursor = LoadCursor(nullptr, IDC_ARROW);
    const auto icon = MAKEINTRESOURCE(IDI_LAUNCHER);
    wc.hIcon = LoadIcon(hInstance, icon);
    wc.hIconSm = static_cast<HICON>(LoadImage(hInstance, icon, IMAGE_ICON,
        GetSystemMetrics(SM_CXSMICON), GetSystemMetrics(SM_CYSMICON), LR_SHARED));
    if (!RegisterClassEx(&wc)) return 1;

    RECT work{0, 0, WINDOW_W, WINDOW_H};
    SystemParametersInfo(SPI_GETWORKAREA, 0, &work, 0);
    const RECT bounds = initial_window_bounds(work);
    g_hwnd = CreateWindowEx(0, wc.lpszClassName, WINDOW_TITLE, WS_OVERLAPPEDWINDOW,
        bounds.left, bounds.top, bounds.right - bounds.left, bounds.bottom - bounds.top,
        nullptr, nullptr, hInstance, nullptr);
    if (!g_hwnd) return 1;

    int dark = 1;
    DwmSetWindowAttribute(g_hwnd, DWMWA_USE_IMMERSIVE_DARK_MODE, &dark, sizeof(dark));

    RECT minRect{0, 0, 540, 300};
    AdjustWindowRect(&minRect, WS_OVERLAPPEDWINDOW, FALSE);
    MINMAXINFO* dummy = nullptr; (void)dummy;

    ShowWindow(g_hwnd, nCmdShow);
    UpdateWindow(g_hwnd);
    SetForegroundWindow(g_hwnd);
    SetFocus(g_hwnd);

    if (!create_device()) {
        MessageBoxA(g_hwnd, "Direct3D 9 device creation failed.", WINDOW_TITLE, MB_ICONERROR);
        return 1;
    }

    IMGUI_CHECKVERSION();
    ImGui::CreateContext();
    ImGuiIO& io = ImGui::GetIO();
    io.IniFilename = nullptr;
    io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard;
    // Use ImGui's small bitmap-style default font.
    ImFontConfig defaultCfg{};
    defaultCfg.SizePixels = 13.0f;
    io.Fonts->AddFontDefault(&defaultCfg);
    // Keep the existing UI metrics; saved names can include Cyrillic glyphs.
    char fallbackPath[MAX_PATH]{};
    const auto windowsLength=GetWindowsDirectoryA(fallbackPath,MAX_PATH);
    if (windowsLength && windowsLength<MAX_PATH-24) {
        strcat_s(fallbackPath,"\\Fonts\\segoeui.ttf");
        if (GetFileAttributesA(fallbackPath)!=INVALID_FILE_ATTRIBUTES) {
            ImFontConfig fallback{};
            fallback.MergeMode=true;
            io.Fonts->AddFontFromFileTTF(fallbackPath,13.f,&fallback);
        }
    }
    style::apply();
    ImGui_ImplWin32_Init(g_hwnd);
    ImGui_ImplDX9_Init(g_device);

    autodetect_paths();
    load_definitions();
    load_config();
    g_app.log.push_back({"Loaded " + std::to_string(g_app.definitions.size()) + " patch definition(s)."});

    MSG msg{};
    bool running = true;
    while (running) {
        while (PeekMessage(&msg, nullptr, 0, 0, PM_REMOVE)) {
            if (msg.message == WM_QUIT) { running = false; break; }
            TranslateMessage(&msg);
            DispatchMessage(&msg);
        }
        if (!running) break;

        // Runtime controllers and process-exit detection run independently of
        // the active tab and D3D device. Autowalk updates the injected-key
        // filter before FOV samples the shared hotkey state.
        tick_game_session();

        ImGui_ImplDX9_NewFrame();
        ImGui_ImplWin32_NewFrame();
        ImGui::NewFrame();
        g_desktopSpreadVisible = false;
        g_viewTabVisible = false;
        render_ui();
        if (!g_viewTabVisible) cancel_desktop_view_preview();
        if (!g_desktopSpreadVisible && g_desktopSpreadPreview) {
            g_desktopSpreadPreview.reset();
            g_crosshairLive.publish_spread(g_crosshairOpts.spreadSpeed);
        }

        // A fullscreen game exit often changes the display mode and makes our
        // D3D9 device lost. Keep pumping messages and recover automatically so
        // the launcher never appears frozen when the game closes.
        HRESULT coop = g_device ? g_device->TestCooperativeLevel() : D3DERR_DEVICELOST;
        if (coop == D3DERR_DEVICELOST) {
            ImGui::EndFrame();
            wait_for_device();
            continue;
        }
        if (coop == D3DERR_DEVICENOTRESET) {
            ImGui_ImplDX9_InvalidateDeviceObjects();
            RECT rc;
            GetClientRect(g_hwnd, &rc);
            g_pp.BackBufferWidth = (UINT)(rc.right - rc.left);
            g_pp.BackBufferHeight = (UINT)(rc.bottom - rc.top);
            HRESULT hr = g_device->Reset(&g_pp);
            if (FAILED(hr)) {
                ImGui::EndFrame();
                wait_for_device();
                continue;
            }
            ImGui_ImplDX9_CreateDeviceObjects();
        }

        ImGui::Render();
        if (SUCCEEDED(g_device->BeginScene())) {
            g_device->Clear(0, nullptr, D3DCLEAR_TARGET, D3DCOLOR_RGBA(20, 18, 18, 255), 1.0f, 0);
            ImGui_ImplDX9_RenderDrawData(ImGui::GetDrawData());
            g_device->EndScene();
        }
        HRESULT present = g_device->Present(nullptr, nullptr, nullptr, nullptr);
        if (present == D3DERR_DEVICELOST) wait_for_device();
        else Sleep(8);
    }

    // Stop Autowalk and release its session handle before tearing down UI or
    // graphics state. detach() is idempotent with WM_DESTROY.
    g_autowalk.detach();
    g_fov.detach();
    saves::release_preview();
    ImGui_ImplDX9_Shutdown();
    ImGui_ImplWin32_Shutdown();
    ImGui::DestroyContext();
    cleanup_device();
    DestroyWindow(g_hwnd);
    UnregisterClass(wc.lpszClassName, hInstance);
    return 0;
}
