#include <algorithm>
#include <cmath>
#include <cstdio>
#include <fstream>
#include <optional>
#include <sstream>
#include <string>
#include <vector>

#include <windows.h>
#include <dwmapi.h>
#include <d3d9.h>

#include "imgui.h"
#include "imgui_internal.h"
#include "backends/imgui_impl_win32.h"
#include "backends/imgui_impl_dx9.h"

#include "mini_json.h"
#include "patcher.h"
#include "fov_controller.h"
#include "autowalk.h"
#include "style.h"
#include "game_paths.h"
#include "crosshair_config.h"
#include "crosshair_live_session.h"
#include "crosshair_geometry.h"
#include "crosshair_appearance_ui.h"
#include "overlay_session.h"

extern IMGUI_IMPL_API LRESULT ImGui_ImplWin32_WndProcHandler(HWND hWnd, UINT msg, WPARAM wParam, LPARAM lParam);

static const char* WINDOW_TITLE = "OP2.2 Patch Manager";
static const int WINDOW_W = 800;
static const int WINDOW_H = 600;
static const float PATCH_ROW_HEIGHT = 22.0f;
// One gap value used between all top-section blocks and info lines.
static const float TOP_SECTION_GAP = 4.0f;
static const float INFO_LINE_STEP = 18.0f;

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
    std::string fovWarning;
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
static crosshair::Settings g_crosshairOpts;
static int g_unarmedScaleInstalled = 0;
static bool g_armedInstalled = false;
static crosshair::LiveSession g_crosshairLive;
static overlay::Session g_overlay;
static hotkeys::Binding g_overlayHotkey;
static std::string g_overlayWarning;
static DWORD g_overlayPid = 0;
static uint32_t g_overlayRunningPatches = 0;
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
enum class CaptureTarget { None, FovAction, AutowalkToggle, OverlayToggle };
static CaptureTarget g_captureTarget = CaptureTarget::None;
static int g_captureAction = -1;
static bool g_openCapture = false;
static std::string g_captureMessage;

static void text_disabled_wrapped(const char* text) {
    ImGui::PushStyleColor(ImGuiCol_Text, ImGui::GetStyleColorVec4(ImGuiCol_TextDisabled));
    ImGui::TextWrapped("%s", text);
    ImGui::PopStyleColor();
}

static void text_colored_wrapped(const ImVec4& color, const char* text) {
    ImGui::PushStyleColor(ImGuiCol_Text, color);
    ImGui::TextWrapped("%s", text);
    ImGui::PopStyleColor();

}

// Which path field is currently being edited ("exe" / "cwd"), plus a one-frame
// request to focus the InputText as soon as it appears.
static std::string g_editField;
static bool g_editFocusPending = false;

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
    if (id == "windows_keyboard_layout") return overlay::WindowsLayout;
    return 0;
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
    out += "  \"overlayBinding\": [";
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

static POINT center_on_primary(int w, int h) {
    POINT pos{0, 0};
    HMONITOR mon = MonitorFromPoint(pos, MONITOR_DEFAULTTOPRIMARY);
    MONITORINFO mi{};
    mi.cbSize = sizeof(mi);
    if (GetMonitorInfo(mon, &mi)) {
        pos.x = mi.rcWork.left + ((mi.rcWork.right - mi.rcWork.left) - w) / 2;
        pos.y = mi.rcWork.top + ((mi.rcWork.bottom - mi.rcWork.top) - h) / 2;
    }
    return pos;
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
            cancel_overlay_preview();
            g_overlay.reset();
            g_crosshairLive.reset();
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

static void render_copy_button(const char* value) {
    ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(6, 1));
    if (ImGui::Button("Copy")) {
        ImGui::SetClipboardText(value);
        g_app.status = "Copied to clipboard.";
    }
    ImGui::PopStyleVar();
}

// Read-only looking green text that turns into an editable InputText on click.
static void render_path_line(const char* id, const char* label, const char* help,
                             char* value, bool copyButton) {
    ImGui::PushID(id);
    const ImVec4 green(0.20f, 1.0f, 0.35f, 1.0f);
    const ImVec4 dim(0.48f, 0.40f, 0.40f, 1.0f);

    style::help_marker(help);
    ImGui::SameLine();
    ImGui::TextUnformatted(label);
    ImGui::SameLine();

    bool editing = g_editField == id;
    if (editing) {
        float width = ImGui::GetContentRegionAvail().x - (copyButton ? 48.0f : 4.0f);
        if (width < 80.0f) width = 80.0f;
        ImGui::SetNextItemWidth(width);
        if (g_editFocusPending) {
            ImGui::SetKeyboardFocusHere();
            g_editFocusPending = false;
        }
        bool committed = ImGui::InputText("##path_edit", value, MAX_PATH,
            ImGuiInputTextFlags_EnterReturnsTrue | ImGuiInputTextFlags_AutoSelectAll);
        bool deactivated = ImGui::IsItemDeactivated();
        if (committed || deactivated) {
            g_editField.clear();
            save_config();
            g_app.status = "Paths updated.";
        }
        if (copyButton) {
            ImGui::SameLine();
            render_copy_button(value);
        }
    } else {
        const char* shown = value[0] ? value : "(click to set path)";
        ImGui::PushStyleColor(ImGuiCol_Text, value[0] ? green : dim);
        ImGui::TextUnformatted(shown);
        bool clicked = ImGui::IsItemClicked(0);
        ImGui::PopStyleColor();
        if (ImGui::IsItemHovered()) ImGui::SetMouseCursor(ImGuiMouseCursor_TextInput);
        if (copyButton) {
            ImGui::SameLine();
            render_copy_button(value);
        }
        if (clicked) {
            g_editField = id;
            g_editFocusPending = true;
            g_app.status = "Editing path - press Enter to save.";
        }
    }
    ImGui::PopID();
}

static void render_info_line(const char* label, const std::string& value, const char* help) {
    style::help_marker(help);
    ImGui::SameLine();
    ImGui::TextUnformatted(label);
    ImGui::SameLine();
    const ImVec4 green(0.20f, 1.0f, 0.35f, 1.0f);
    ImGui::TextColored(green, "%s", value.c_str());
}

// Larger status box: empty for OFF, bold red check for ON.
// The box itself is a click target, just like the patch-name text.
static void draw_status_cell(int patchIndex, const ImVec4& red, const ImVec4& off) {
    const float boxSize = 14.0f;
    // Center the box/text block vertically inside the 22px patch row.
    ImGui::SetCursorPosY(ImGui::GetCursorPosY() + (PATCH_ROW_HEIGHT - boxSize) * 0.5f);
    ImVec2 p = ImGui::GetCursorScreenPos();
    std::string id = "##chk" + std::to_string(patchIndex);
    if (ImGui::InvisibleButton(id.c_str(), ImVec2(boxSize, boxSize))) {
        size_t idx = (size_t)patchIndex;
        g_app.enabled[idx] = !g_app.enabled[idx];
        save_config();
    }
    if (ImGui::IsItemHovered()) ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);

    bool on = g_app.enabled[(size_t)patchIndex];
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
            ImGui::GetColorU32(red), 2.4f);
        dl->AddLine(ImVec2(cx + 4.5f, cy + 5.0f), ImVec2(cx + 11.0f, cy - 3.5f),
            ImGui::GetColorU32(red), 2.4f);
    }
    ImGui::SetCursorScreenPos(ImVec2(p.x + boxSize + 3.0f,
        p.y + (boxSize - ImGui::GetTextLineHeight()) * 0.5f));
    ImGui::TextColored(on ? red : off, "%s", on ? "ON" : "off");
}

static const char* fov_action_name(int action) {
    static const char* names[] = {"Decrease", "Increase", "Restore", "Preset 1", "Preset 2", "Preset 3"};
    return action >= 0 && action < hotkeys::kActionCount ? names[action] : "Unknown";
}

static void binding_control(int action) {
    ImGui::PushID(action);
    const std::string label = hotkeys::describe(g_fovOpts.bindings[(size_t)action]);
    if (ImGui::Button((label + "##binding").c_str(), ImVec2(170, 0))) {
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
    ImGui::Text("Binding: %s", capturingFov ? fov_action_name(g_captureAction) :
                capturingOverlay ? "In-game overlay" : "Autowalk toggle");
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
        if ((capturingFov || capturingOverlay) && conflict < 0 &&
            autowalk::conflicts(captured, g_autowalkOpts.toggle)) conflictsWithAutowalk = true;
        if (!capturingOverlay && autowalk::conflicts(captured, g_overlayHotkey)) {
            g_captureMessage = "Conflicts with the in-game overlay hotkey; choose another.";
        } else if (conflict >= 0) {
            g_captureMessage = capturingFov
                ? std::string("Already assigned to ") + fov_action_name(conflict) + "; choose another."
                : std::string("Conflicts with ") + fov_action_name(conflict) + "; choose another.";
        } else if (conflictsWithAutowalk) {
            g_captureMessage = "Conflicts with the Autowalk toggle; choose another.";
        } else {
            bool saved = true;
            if (capturingOverlay) {
                const auto prior = g_overlayHotkey;
                g_overlayHotkey = captured;
                saved = save_config();
                if (saved) g_overlayWarning.clear();
                else {
                    g_overlayHotkey = prior;
                    g_captureMessage = "Could not save config.json. The previous binding is unchanged.";
                }
            } else if (capturingFov) {
                g_fovOpts.bindings[(size_t)g_captureAction] = captured;
            } else {
                g_autowalkOpts.toggle = captured;
                g_autowalkWarning.clear();
            }
            if (!capturingOverlay) save_config();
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
    ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(8, TOP_SECTION_GAP));
    const ImVec4 green(0.20f, 1.0f, 0.35f, 1.0f);
    ImGui::TextWrapped(
        "Experimental runtime FOV control (10-180 degrees). Keep this manager open. Changes the baseline; zoom "
        "code is unchanged but not yet verified in gameplay.");
    ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1, .65f, .3f, 1));
    ImGui::TextWrapped("From 120 degrees, reduced depth precision may cause z-fighting. At 180 degrees, projection becomes singular and rendering may break.");
    ImGui::PopStyleColor();

    if (ImGui::Checkbox("Enable Dynamic FOV", &g_fovOpts.enabledForNextLaunch)) save_config();
    ImGui::SameLine();
    style::help_marker("Applies to the next game launch only. Changing this does not affect a running game's controller or rendering hook.");
    ImGui::TextUnformatted("When enabled, the saved target is applied on the next launch.");
    if (!g_app.fovWarning.empty()) {
        ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1, .65f, .3f, 1));
        ImGui::TextWrapped("Dynamic FOV: %s", g_app.fovWarning.c_str());
        ImGui::PopStyleColor();
    }

    char current[32] = "n/a";
    char initial[32] = "n/a";
    if (g_fov.has_value()) {
        std::snprintf(current, sizeof(current), "%.2f deg", g_fov.value());
        std::snprintf(initial, sizeof(initial), "%.2f deg", g_fov.initial_value());
    }
    ImGui::TextWrapped("Status: %s", g_fov.status().c_str());
    ImGui::Text("Current: %s    Initial at attach: %s", current, initial);
    if (g_fov.attached()) {
        ImGui::TextColored(green, "Attached to game PID %u | %s | %s", g_fov.pid(),
            g_fov.ready() ? "ready" : "not ready",
            g_fov.foreground() ? "foreground" : "background");
    } else {
        ImGui::TextDisabled("Not attached to a game process.");
    }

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
    ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(6, 3));
    const bool narrow = ImGui::GetContentRegionAvail().x < 590.0f;
    ImGui::TextUnformatted("Target"); ImGui::SameLine();
    edit_float("##target", 0, g_fovOpts.desired, fov::kMin, fov::kTargetMax, fov::kDefault, "%.1f");
    ImGui::SameLine(); ImGui::TextUnformatted("Step"); ImGui::SameLine();
    edit_float("##step", 1, g_fovOpts.step, 0.01f, 10.0f, 2.5f, "%.2f");
    if (!narrow) ImGui::SameLine();
    if (ImGui::Button("Apply target")) {
        if (g_fov.apply(g_fovOpts.desired)) g_app.status = "FOV target applied.";
        else g_app.status = "FOV apply failed: " + g_fov.status();
    }
    ImGui::SameLine();
    if (ImGui::Button("Restore observed at attach")) {
        if (g_fov.restore()) g_app.status = "FOV restored to value observed at attach.";
        else g_app.status = "FOV restore failed: " + g_fov.status();
    }
    ImGui::Separator();
    ImGui::TextUnformatted("Presets (degrees and optional shortcut)");
    for (int i = 0; i < 3; ++i) {
        ImGui::PushID(i);
        ImGui::Text("Preset %d", i + 1); ImGui::SameLine();
        edit_float("##value", 2 + i, g_fovOpts.presets[(size_t)i], fov::kMin, fov::kMax, fov::kDefault, "%.1f");
        ImGui::SameLine();
        if (ImGui::Button("Apply")) {
            if (g_fov.apply(g_fovOpts.presets[(size_t)i])) g_app.status = "FOV preset applied.";
            else g_app.status = "FOV preset failed: " + g_fov.status();
        }
        ImGui::SameLine(); binding_control(fov::Preset1 + i);
        ImGui::PopID();
    }
    ImGui::Separator();
    ImGui::TextUnformatted("Other hotkeys");
    for (int action = fov::Decrease; action <= fov::Restore; ++action) {
        ImGui::TextUnformatted(fov_action_name(action)); ImGui::SameLine(90);
        binding_control(action);
    }
    bool suspend = !g_fovOpts.hotkeysEnabled;
    if (ImGui::Checkbox("Suspend FOV hotkeys", &suspend)) {
        g_fovOpts.hotkeysEnabled = !suspend;
        save_config();
    }

    ImGui::TextWrapped("Shortcuts only work while the game is foreground. They are non-consuming and may conflict with game or Windows keys.");
    ImGui::PopStyleVar(); // FramePadding
    ImGui::PopStyleVar(); // ItemSpacing
}

static void render_autowalk_tab() {
    ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(8, TOP_SECTION_GAP));
    ImGui::TextUnformatted("Autowalk");
    ImGui::Separator();
    if (ImGui::Checkbox("Enable Autowalk", &g_autowalkOpts.enabled)) save_config();
    ImGui::TextWrapped(
        "Press the assigned toggle in-game to start or stop walking. Autowalk stops and disarms "
        "when the game loses focus, is paused, or enters a menu/text input; press the toggle again to resume. "
        "Pressing forward or backward cancels it; strafing is allowed. Keep this launcher open while playing.");

    ImGui::TextUnformatted("Toggle hotkey");
    ImGui::SameLine(120);
    autowalk_binding_control();

    if (!g_autowalkWarning.empty()) {
        ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1, .65f, .3f, 1));
        ImGui::TextWrapped("Autowalk settings: %s", g_autowalkWarning.c_str());
        ImGui::PopStyleColor();
    }

    ImGui::Separator();
    ImGui::Text("Status: %s", g_autowalk.status().c_str());
    ImGui::Text("State: %s | %s", g_autowalk.ready() ? "ready" : "not ready",
        g_autowalk.walking() ? "walking" : "off");
    const std::string& forward = g_autowalk.forward_key();
    const std::string& backward = g_autowalk.backward_key();
    ImGui::Text("Forward: %s", forward.empty() ? "unavailable" : forward.c_str());
    ImGui::Text("Backward: %s", backward.empty() ? "unavailable" : backward.c_str());
    ImGui::Separator();
    ImGui::TextUnformatted("In-game overlay");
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
    if (!g_overlayWarning.empty())
        ImGui::TextColored(ImVec4(1, .65f, .3f, 1), "%s", g_overlayWarning.c_str());
    ImGui::TextWrapped("Set a keyboard shortcut before launching the game. Keep this launcher open; "
                       "Esc closes the in-game overlay.");
    ImGui::PopStyleVar();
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

static void render_crosshair_preview(const crosshair::Appearance& appearance) {
    ImGui::TextUnformatted("Sample preview (illustrative only)");

    ImGui::TextDisabled("Editing: Armed");


    auto background_button = [](const char* label, crosshair::Background value) {
        if (g_crosshairBackground == value) {
            if (style::colored_button(label, ImGui::GetStyle().Colors[ImGuiCol_HeaderActive], ImVec2(0.0f, 0.0f)))
                g_crosshairBackground = value;
        } else if (ImGui::Button(label)) {
            g_crosshairBackground = value;
        }

    };
    background_button("Dark", crosshair::Background::Dark);
    ImGui::SameLine();
    background_button("Light", crosshair::Background::Light);
    ImGui::SameLine();
    background_button("Busy", crosshair::Background::Busy);
    ImGui::SameLine();
    ImGui::TextDisabled("sample scenes");


    if (ImGui::Button(g_crosshairPreviewZoom == 1 ? "1x [selected]" : "1x"))
        g_crosshairPreviewZoom = 1;

    ImGui::SameLine();
    if (ImGui::Button(g_crosshairPreviewZoom == 2 ? "2x [selected]" : "2x"))
        g_crosshairPreviewZoom = 2;

    ImGui::SameLine();
    ImGui::Checkbox("Center guide", &g_crosshairCenterGuide);


    ImGui::SetNextItemWidth(138.0f);
    ImGui::SliderInt("Sample spread", &g_crosshairSampleSpread, 0, 96, "%d px");


    const ImVec2 available = ImGui::GetContentRegionAvail();
    int canvasWidth = static_cast<int>((std::min)(available.x, 351.0f));
    if (canvasWidth < 101) canvasWidth = 101;
    if ((canvasWidth % 2) == 0) --canvasWidth;
    const float footer = ImGui::GetTextLineHeightWithSpacing() *
        7.0f;
    const int canvasHeight = static_cast<int>(std::clamp(available.y - footer, 41.0f, 251.0f)) | 1;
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

static void render_crosshair_tab(bool gameAttached) {
    bool changed = false;
    if (!g_crosshairWarning.empty())
        text_colored_wrapped(ImVec4(1.0f, 0.66f, 0.30f, 1.0f), g_crosshairWarning.c_str());
    const bool live = gameAttached && g_crosshairLive.active();
    changed |= ImGui::Checkbox("Enable live editing", &g_crosshairOpts.liveEditing);

    if (gameAttached) {
        text_disabled_wrapped(live ? "Live editing active for this game." :
                                     "Live editing is not enabled for this game.");
    }
    const ImVec4 selected = ImGui::GetStyle().Colors[ImGuiCol_HeaderActive];
    for (const auto target : {crosshair::Target::Armed, crosshair::Target::Unarmed}) {
        const char* label = target == crosshair::Target::Armed ? "Armed" : "Unarmed";
        const ImVec2 size(100, 0);
        const bool clicked = target == g_crosshairTarget ? style::colored_button(label, selected, size) :
            ImGui::Button(label, size);
        if (clicked) g_crosshairTarget = target;

        if (target == crosshair::Target::Armed) ImGui::SameLine();
    }
    ImGui::Separator();

    if (g_crosshairTarget == crosshair::Target::Unarmed) {
        static const char* sizes[] = {"Half size (0.5x)", "Stock size (1x)", "Double size (2x)", "Quadruple size (4x)"};
        int index = g_crosshairOpts.unarmedScaleExponent + 1;
        ImGui::TextUnformatted(live ? "Live scale" : "Scale for next launch");

        ImGui::SetNextItemWidth(240.0f);
        if (ImGui::Combo("##UnarmedScale", &index, sizes, IM_ARRAYSIZE(sizes))) {
            g_crosshairOpts.unarmedScaleExponent = index - 1;
            changed = true;
        }

        if (gameAttached && !live) {
            ImGui::Text("Running: %s", sizes[g_unarmedScaleInstalled + 1]);

        }
        changed |= ImGui::Checkbox("Use exported Armed texture (next launch)", &g_crosshairOpts.useExportedTexture);

        if (gameAttached) {
            text_disabled_wrapped(g_unarmedTextureInstalled ? "Running with exported texture." :
                                                              "Running with game texture.");
        }
        text_disabled_wrapped("Unarmed uses one texture. Scale adjusts the whole image; "
                              "the game still controls its distance response and tint.");
        text_disabled_wrapped("Export from the Armed page to give Unarmed a static design. Its on-screen size "
                              "depends on the native quad and can differ from the Armed preview.");
    } else {
        if (ImGui::Checkbox("Customize Armed reticle", &g_crosshairOpts.customizeArmed)) {
            changed = true;
        }

        if (gameAttached && !live) {
            ImGui::TextUnformatted(g_armedInstalled ? "Running: custom armed profile installed" :
                                                     "Running: stock armed reticle");

        }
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
        text_disabled_wrapped("Preview shows the base shape. The game adds spread or applies its textured-mode "
                              "scale, and its target colors override the fill RGB.");
        if (ImGui::Button("Export as Unarmed DDS")) export_armed_texture();

        if (!g_textureExportStatus.empty()) text_disabled_wrapped(g_textureExportStatus.c_str());
        ImGui::BeginChild("crosshair_controls", ImVec2(380.0f, 0.0f), true);
        changed |= crosshair::render_appearance_controls(
            crosshair::appearance_for(g_crosshairOpts, crosshair::Target::Armed));
        ImGui::EndChild();
        ImGui::SameLine();
        ImGui::BeginChild("crosshair_preview", ImVec2(0.0f, 0.0f), true);
        render_crosshair_preview(crosshair::appearance_for(g_crosshairOpts, crosshair::Target::Armed));
        ImGui::EndChild();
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

static void render_launch_button(const std::vector<std::string>& selected) {
    std::string buttonLabel = "Launch (" + std::to_string(selected.size()) + ")";
    if (style::colored_button(buttonLabel.c_str(), ImVec4(0.30f, 0.12f, 0.12f, 1.0f),
                              ImVec2(110.0f, 0))) {
        if (g_autowalk.attached()) {
            // The Autowalk controller owns the primary child handle
            // regardless of whether its feature is enabled.
            g_app.status = "Close the running game before launching again (a game session is attached).";
        } else {
            g_app.log.clear();
            g_app.launchFailed = false;
            g_app.fovWarning.clear();
            std::string fatal;
            const bool wantFov = g_fovOpts.enabledForNextLaunch;
            if (overlay_key_conflicts(g_overlayHotkey)) {
                g_app.launchFailed = true;
                g_app.status = "Launch failed: the overlay hotkey conflicts with a launcher binding.";
                return;
            }
            const int unarmedScale = g_crosshairOpts.unarmedScaleExponent;
            const crosshair::Appearance* armedProfile = nullptr;
            const crosshair::LaunchOptions* options = nullptr;
            if (g_crosshairOpts.customizeArmed)
                armedProfile = &crosshair::appearance_for(g_crosshairOpts, crosshair::Target::Armed);
            crosshair::LaunchOptions request;
            request.spreadSpeed = g_crosshairOpts.spreadSpeed;
            crosshair::TexturePixels texture{};
            if (g_crosshairOpts.liveEditing) {
                request.live = &g_crosshairLive;
                request.initial = &g_crosshairOpts;
            }
            if (g_crosshairOpts.useExportedTexture) {
                if (!crosshair::load_texture(exported_texture_path(), texture, fatal)) {
                    g_app.launchFailed = true;
                    g_app.status = "Launch failed: " + fatal;
                    return;
                }
                request.texture = &texture;
            }
            if (request.live || request.texture || request.spreadSpeed != 0.0f) options = &request;
            HANDLE childProcess = nullptr;
            DWORD childPid = 0;
            bool fovInstalled = false;
            bool fovControllerAttached = false;
            std::string fovWarning;
            overlay::LaunchOptions overlayOptions{&g_overlay};
            std::copy(g_overlayHotkey.keys.begin(), g_overlayHotkey.keys.end(), overlayOptions.hotkey.begin());
            bool ok = patcher::launch_game(g_app.exePath, g_app.workingDir, selected,
                g_app.definitions, g_app.log, fatal,
                &childProcess, &childPid, wantFov, &fovInstalled, &fovWarning,
                unarmedScale, armedProfile, options,
                g_overlayHotkey.keys.empty() ? nullptr : &overlayOptions);
            g_unarmedScaleInstalled = ok ? unarmedScale : 0;
            g_armedInstalled = ok && armedProfile;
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
                g_fov.detach();
                g_autowalk.detach();
                g_autowalk.attach(childProcess, childPid);
                g_overlayPid = g_overlay.status() ? childPid : 0;
                g_overlayRunningPatches = 0;
                for (const auto& id : selected) g_overlayRunningPatches |= overlay_patch(id);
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
                g_app.status = "Launched with " + std::to_string(selected.size()) + " patch(es)." +
                    (fovControllerAttached ? " Dynamic FOV control attached." : "") +
                    (g_unarmedScaleInstalled != 0 || g_armedInstalled || g_crosshairLive.active() || g_unarmedTextureInstalled
                        ? " Reticle patch installed." : "");
            } else {
                g_app.launchFailed = true;
                g_app.status = "Launch failed: " + fatal;
            }
        }
    }
}

static void render_ui() {
    ImGuiIO& io = ImGui::GetIO();
    ImGui::SetNextWindowPos(ImVec2(0, 0));
    ImGui::SetNextWindowSize(io.DisplaySize);
    ImGuiWindowFlags flags = ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoResize |
        ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_NoTitleBar;
    ImGui::Begin("##Main", nullptr, flags);

    const std::vector<std::string> selected = selected_patch_ids();
    const ImVec2 headerOrigin = ImGui::GetCursorScreenPos();
    // Keep the shared action fixed when tab contents gain/lose a scrollbar.
    const float headerRight = ImGui::GetWindowPos().x + ImGui::GetWindowWidth() -
        ImGui::GetStyle().WindowPadding.x - 1.0f;
    if (style::begin_padded_tab_bar("main_tabs", 118.0f)) {
        const ImVec2 contentCursor = ImGui::GetCursorPos();
        ImGui::SetCursorScreenPos(ImVec2(headerRight - 110.0f, headerOrigin.y));
        render_launch_button(selected);
        ImGui::SetCursorPos(contentCursor);

        if (style::begin_padded_tab_item("Patches")) {
            ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(8, TOP_SECTION_GAP));

            // Snap every info line to the same 18px grid so the Copy button's
            // extra height cannot make the first gap bigger than the rest.
            ImVec2 infoPos = ImGui::GetCursorPos();
            render_path_line("exe", "Modules Path: ",
                "Game executable launched by this tool. Click the value to edit.",
                g_app.exePath, true);
            infoPos.y += INFO_LINE_STEP;
            ImGui::SetCursorPos(infoPos);
            render_path_line("cwd", "Working Path: ",
                "Working directory passed to the game process. Click the value to edit.",
                g_app.workingDir, false);
            infoPos.y += INFO_LINE_STEP;
            ImGui::SetCursorPos(infoPos);
            render_info_line("Patches JSON: ", "patches.json",
                "Patch definitions are read from this file next to the launcher.");
            infoPos.y += INFO_LINE_STEP;
            ImGui::SetCursorPos(infoPos);
            render_info_line("Selection: ",
                std::to_string(selected.size()) + " of " + std::to_string(g_app.definitions.size()),
                "Only selected patches are applied at launch.");
            infoPos.y += INFO_LINE_STEP;
            ImGui::SetCursorPos(infoPos);

            ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(8, 5));
            if (ImGui::Button("Reload")) {
                g_app.log.clear();
                load_definitions();
                g_app.status = "Reloaded patches.json.";
            }
            ImGui::SameLine();
            if (ImGui::Button("Disable all")) {
                for (size_t k = 0; k < g_app.enabled.size(); ++k) g_app.enabled[k] = false;
                g_app.status = "All patches disabled.";
                save_config();
            }
            ImGui::PopStyleVar(); // FramePadding

            static char search[128] = "";
            ImGui::InputTextWithHint("##search", "Type here to search...", search, sizeof(search));

            const ImVec4 green(0.20f, 1.0f, 0.35f, 1.0f);
            const ImVec4 red(1.0f, 0.25f, 0.25f, 1.0f);
            const ImVec4 off(0.55f, 0.50f, 0.50f, 1.0f);
            if (ImGui::BeginTable("patches", 2,
                    ImGuiTableFlags_RowBg | ImGuiTableFlags_BordersInnerH |
                    ImGuiTableFlags_ScrollY | ImGuiTableFlags_Sortable)) {
                ImGui::TableSetupColumn("Patch", ImGuiTableColumnFlags_WidthStretch);
                ImGui::TableSetupColumn("Status", ImGuiTableColumnFlags_WidthFixed, 100.0f);
                ImGui::TableHeadersRow();
                std::string needle = search;
                std::transform(needle.begin(), needle.end(), needle.begin(), [](unsigned char c) {
                    return (char)std::tolower(c);
                });
                for (size_t k = 0; k < g_app.definitions.size(); ++k) {
                    const JsonValue& def = g_app.definitions[k];
                    std::string name = def.str("name", def.str("id"));
                    std::string lower = name;
                    std::transform(lower.begin(), lower.end(), lower.begin(), [](unsigned char c) {
                        return (char)std::tolower(c);
                    });
                    if (!needle.empty() && lower.find(needle) == std::string::npos) continue;

                    ImGui::PushID((int)k);
                    ImGui::TableNextRow();
                    ImGui::TableSetColumnIndex(0);
                    bool selected = g_app.enabled[k];
                    const std::string description = def.str("description");
                    ImVec2 cellMin = ImGui::GetCursorScreenPos();
                    if (ImGui::InvisibleButton("##patch_row", ImVec2(-1, PATCH_ROW_HEIGHT))) {
                        g_app.enabled[k] = !g_app.enabled[k];
                        save_config();
                    }
                    ImDrawList* dl = ImGui::GetWindowDrawList();
                    const bool rowHovered = ImGui::IsItemHovered();
                    if (rowHovered) {
                        dl->AddRectFilled(cellMin,
                            ImVec2(cellMin.x + ImGui::GetColumnWidth(), cellMin.y + PATCH_ROW_HEIGHT),
                            ImGui::GetColorU32(ImGuiCol_HeaderHovered, 0.35f));
                    }
                    const float lineH = ImGui::GetTextLineHeight();
                    const ImVec2 namePos(cellMin.x + 2.0f,
                        cellMin.y + (PATCH_ROW_HEIGHT - lineH) * 0.5f);
                    const ImVec4 patchNameColor = selected ? green : off;
                    dl->AddText(namePos, ImGui::GetColorU32(patchNameColor), name.c_str());
                    bool hintHovered = false;
                    if (!description.empty()) {
                        const ImVec2 nameSize = ImGui::CalcTextSize(name.c_str());
                        const ImVec2 hintPos(namePos.x + nameSize.x + 5.0f, namePos.y);
                        const ImVec2 hintSize = ImGui::CalcTextSize("(?)");
                        const ImVec2 mouse = ImGui::GetIO().MousePos;
                        const float cellRight = cellMin.x + ImGui::GetColumnWidth();
                        hintHovered = rowHovered && mouse.x >= hintPos.x && mouse.x < hintPos.x + hintSize.x &&
                            mouse.x < cellRight && mouse.y >= hintPos.y && mouse.y < hintPos.y + lineH &&
                            mouse.y < cellMin.y + PATCH_ROW_HEIGHT;
                        dl->AddText(hintPos, ImGui::GetColorU32(off), "(?)");
                    }
                    if (hintHovered) {
                        ImGui::BeginTooltip();
                        ImGui::PushTextWrapPos(ImGui::GetFontSize() * 35.0f);
                        ImGui::TextUnformatted(description.c_str());
                        ImGui::PopTextWrapPos();
                        ImGui::EndTooltip();
                    }
                    ImGui::TableSetColumnIndex(1);
                    draw_status_cell((int)k, red, off);
                    ImGui::PopID();
                }
                ImGui::EndTable();
            }

            if (g_app.launchFailed) ImGui::TextColored(red, "%s", g_app.status.c_str());
            else ImGui::TextDisabled("%s", g_app.status.c_str());
            if (!g_app.fovWarning.empty()) {
                ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1, .65f, .3f, 1));
                ImGui::TextWrapped("Dynamic FOV: %s", g_app.fovWarning.c_str());
                ImGui::PopStyleColor();
            }

            if (ImGui::CollapsingHeader("Launch log")) {
                for (const LogLine& line : g_app.log) {
                    if (line.isError) ImGui::TextColored(red, "%s", line.text.c_str());
                    else ImGui::TextUnformatted(line.text.c_str());
                }
            }

            ImGui::PopStyleVar(); // ItemSpacing
            style::end_padded_tab_item();
        }
        if (style::begin_padded_tab_item("Crosshair")) {
            render_crosshair_tab(g_autowalk.attached());
            style::end_padded_tab_item();
        }
        if (style::begin_padded_tab_item("FOV")) {
            render_fov_tab();
            style::end_padded_tab_item();
        }
        if (style::begin_padded_tab_item("Others")) {
            render_autowalk_tab();
            style::end_padded_tab_item();
        }
        style::end_padded_tab_bar();
    }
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
    if (bit != overlay::FocusPause && bit != overlay::CursorClip && bit != overlay::WindowsLayout)
        return Result::Invalid;
    for (size_t i = 0; i < g_app.definitions.size(); ++i) {
        if (overlay_patch(g_app.definitions[i].str("id")) != bit) continue;
        const bool before = g_app.enabled[i];
        g_app.enabled[i] = (argument & 1u) != 0;
        if (save_config()) return Result::Ok;
        g_app.enabled[i] = before;
        return Result::SaveFailed;
    }
    return Result::Invalid;
}

static void cancel_overlay_preview() {
    if (g_fovBeforeDrag && g_fov.ready()) g_fov.apply(*g_fovBeforeDrag);
    if (g_reticlePreviewScale) g_crosshairLive.publish(g_crosshairOpts);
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
    if (settings.liveEditing > 1 || settings.useTexture > 1 || words[0] > 1 || words[6] > 1 ||
        words[1] > static_cast<uint32_t>(crosshair::Shape::CrossDot)) return false;
    for (const auto i : {2, 3, 4, 5, 7, 16})
        if (words[i] > 96) return false;
    candidate = g_crosshairOpts;
    candidate.liveEditing = settings.liveEditing != 0;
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
    case Action::SetFov: {
        const auto& settings = edit.fov;
        if (edit.argument > 1 || settings.enabled > 1 || settings.hotkeys > 1 ||
            !(settings.target >= fov::kMin && settings.target <= fov::kTargetMax) ||
            !(settings.step >= 0.01f && settings.step <= 10.0f) ||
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
    if (!g_autowalk.walking()) view.flags |= overlay::InputReady;
    if (g_fov.ready() && g_fov.has_value()) {
        view.flags |= overlay::FovReady;
        view.currentFov = g_fov.value();
        view.initialFov = g_fov.initial_value();
    }
    if (g_crosshairLive.active()) view.flags |= overlay::ReticleLive;
    if (g_armedInstalled) view.flags |= overlay::ReticleArmedInstalled;
    if (g_unarmedTextureInstalled) view.flags |= overlay::ReticleTextureInstalled;
    if (g_autowalkOpts.enabled) view.flags |= overlay::AutowalkEnabled;
    if (exported_texture_exists()) view.flags |= overlay::ExportExists;
    view.runningUnarmedScale = g_crosshairLive.active() ?
        g_reticlePreviewScale.value_or(g_crosshairOpts.unarmedScaleExponent) : g_unarmedScaleInstalled;
    view.runningPatches = g_overlayRunningPatches;
    for (size_t i = 0; i < g_app.definitions.size(); ++i) {
        const auto bit = overlay_patch(g_app.definitions[i].str("id"));
        view.availablePatches |= bit;
        if (g_app.enabled[i]) view.savedPatches |= bit;
    }
    view.fov = {g_fovOpts.enabledForNextLaunch, g_fovOpts.hotkeysEnabled, g_fovOpts.desired,
                g_fovOpts.step, g_fovOpts.presets};
    view.reticle = {g_crosshairOpts.liveEditing, g_crosshairOpts.useExportedTexture,
                    g_crosshairOpts.unarmedScaleExponent,
                     crosshair::encode_armed(g_crosshairOpts.customizeArmed,
                         crosshair::appearance_for(g_crosshairOpts, crosshair::Target::Armed)),
                     g_crosshairOpts.spreadSpeed};
    return view;
}

static void service_overlay(bool interactive) {
    auto* status = g_overlay.status();
    if (!status) return;
    const auto* requests = g_overlay.requests();
    const bool accepting = interactive && !g_autowalk.walking();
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
        } else {
            const bool finalDrag = edit.action == Action::SetReticle ||
                (edit.action == Action::SetFov && edit.argument == 1);
            if (!finalDrag) cancel_overlay_preview();
            if (accepting) result = apply_overlay_edit(edit);
            if (finalDrag) cancel_overlay_preview();
        }
        ack = overlay::reply(sequence, result);
    }
    if (!panelOpen) cancel_overlay_preview();
    const auto view = overlay_view();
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
        g_overlay.reset();
        g_overlayPid = 0;
        g_crosshairLive.reset();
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

    WNDCLASS wc{};
    wc.lpfnWndProc = wnd_proc;
    wc.hInstance = hInstance;
    wc.lpszClassName = "OP2LauncherWindow";
    wc.hbrBackground = nullptr;
    wc.hCursor = LoadCursor(nullptr, IDC_ARROW);
    RegisterClass(&wc);

    POINT pos = center_on_primary(WINDOW_W, WINDOW_H);
    g_hwnd = CreateWindowEx(0, wc.lpszClassName, WINDOW_TITLE, WS_OVERLAPPEDWINDOW,
        pos.x, pos.y, WINDOW_W, WINDOW_H, nullptr, nullptr, hInstance, nullptr);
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
        render_ui();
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
    ImGui_ImplDX9_Shutdown();
    ImGui_ImplWin32_Shutdown();
    ImGui::DestroyContext();
    cleanup_device();
    DestroyWindow(g_hwnd);
    UnregisterClass(wc.lpszClassName, hInstance);
    return 0;
}
