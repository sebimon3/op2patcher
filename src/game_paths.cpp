#include "game_paths.h"

#include <algorithm>
#include <cctype>
#include <filesystem>
#include <system_error>
#include <windows.h>

namespace game_paths {
namespace fs = std::filesystem;

static bool is_file(const fs::path& path) {
    std::error_code ec;
    return fs::is_regular_file(path, ec);
}

static bool directory_exists(const fs::path& path) {
    std::error_code ec;
    return fs::is_directory(path, ec);
}

Paths autodetect(const std::string& appDir) {
    if (appDir.empty()) return {};
    const fs::path dir = fs::path(appDir).lexically_normal();
    const fs::path nested = dir / "bin" / "XR_3DA.exe";
    if (is_file(nested)) return {nested.string(), dir.string()};

    const fs::path alongside = dir / "XR_3DA.exe";
    if (!is_file(alongside)) return {};
    std::string name = dir.filename().string();
    // A trailing separator gives an empty filename; inspect the directory itself.
    fs::path actualDir = dir;
    if (name.empty()) {
        actualDir = dir.parent_path();
        name = actualDir.filename().string();
    }
    std::transform(name.begin(), name.end(), name.begin(), [](unsigned char c) {
        return static_cast<char>(std::tolower(c));
    });
    return {alongside.string(), (name == "bin" ? actualDir.parent_path() : dir).string()};
}

static fs::path resolve(const std::string& appDir, const std::string& saved) {
    if (saved.empty()) return {};
    fs::path path(saved);
    if (!path.is_absolute()) {
        // Drive-relative and root-relative Windows paths depend on process state.
        if (path.has_root_name() || path.has_root_directory() || appDir.empty()) return {};
        path = fs::path(appDir) / path;
    }
    return path.lexically_normal();
}

void apply_saved(Paths& paths, const std::string& appDir,
                 const std::string& gameExe, const std::string& workingDir) {
    const fs::path exe = resolve(appDir, gameExe);
    const fs::path cwd = resolve(appDir, workingDir);
    if (!exe.empty() && is_file(exe)) paths.gameExe = exe.string();
    if (!cwd.empty() && directory_exists(cwd)) paths.workingDir = cwd.string();
}

static bool valid_stem(const std::string& stem) {
    // The engine lowercases and searches the entire raw command line for
    // switches. Its server parser also looks for "client" anywhere and stops
    // at a closing parenthesis followed later by another opening parenthesis.
    if (stem.empty() || stem.front() == ' ' || stem.back() == ' ' ||
        stem.find_first_of("\\/:\";") != std::string::npos ||
        stem.find("##") != std::string::npos ||
        stem.find('(', stem.find(')')) != std::string::npos) return false;
    std::string lower = stem;
    for (char& c : lower) {
        if (c >= 'A' && c <= 'Z') c += 'a' - 'A';
        if (static_cast<unsigned char>(c) < 32) return false;
    }
    if (lower.find("client") != std::string::npos) return false;
    // OP2.2 tests switches with strstr, even mid-word. Allow ordinary
    // hyphenated names without turning part of a filename into an option.
    static constexpr const char* switches[] = {
        "-batch_benchmark", "-build", "-bug", "-center_screen", "-debug_ge", "-demomode",
        "-depth16", "-designer", "-developer", "-disasm", "-dump", "-ebuild", "-file_activity",
        "-fsltx", "-gloss", "-gpu_", "-hq", "-i", "-keep_lua", "-launcher", "-load", "-ltx",
        "-mblur", "-mem_debug", "-nes_texture_storing", "-no_", "-nodf24", "-nodistort",
        "-nointro", "-nolog", "-noprefetch", "-noshadows", "-nosound", "-ogg_check",
        "-overlaypath", "-psp", "-pure_alloc", "-r2", "-r4xx", "-silent_error_mode",
        "-sjitter", "-skinw", "-slt", "-smap", "-ss_tga", "-start", "-sunfilter", "-svcfg",
        "-swap_on_compact", "-tdemo", "-techdemo", "-tsh", "-tune", "-wf", "-xclsx"
    };
    if (lower.find('-') != std::string::npos)
        for (auto option : switches)
            if (lower.find(option) != std::string::npos) return false;
    return true;
}

SaveList startup_saves(const std::string& workingDir) {
    const SaveList missing{{}, {}, "No .sav file found in userdata\\savedgames."};
    const SaveList unreadable{{}, {}, "Cannot read userdata\\savedgames in the working folder."};
    if (workingDir.empty()) return unreadable;
    wchar_t root[MAX_PATH];
    if (!MultiByteToWideChar(CP_ACP, MB_ERR_INVALID_CHARS, workingDir.c_str(), -1, root, MAX_PATH))
        return unreadable;
    const auto folder = fs::path(root) / L"userdata" / L"savedgames";
    SaveList saves;
    saves.folder = folder.native();
    WIN32_FIND_DATAW entry{};
    HANDLE search = FindFirstFileW((folder / L"*.sav").c_str(), &entry);
    if (search == INVALID_HANDLE_VALUE)
        return GetLastError() == ERROR_FILE_NOT_FOUND ? missing : unreadable;
    do {
        if (entry.dwFileAttributes & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT)) continue;
        const auto length = wcslen(entry.cFileName);
        if (length < 4 || _wcsicmp(entry.cFileName + length - 4, L".sav")) continue;
        const auto& time = entry.ftLastWriteTime;
        saves.files.push_back({entry.cFileName, (uint64_t(time.dwHighDateTime) << 32) | time.dwLowDateTime});
    } while (FindNextFileW(search, &entry));
    const DWORD result = GetLastError();
    FindClose(search);
    if (result != ERROR_NO_MORE_FILES) return unreadable;
    if (saves.files.empty()) return missing;
    std::sort(saves.files.begin(), saves.files.end(), [](const SaveFile& a, const SaveFile& b) {
        return a.modified != b.modified ? a.modified > b.modified : a.name < b.name;
    });
    saves.files.front().newest = true;
    return saves;
}

StartupSave SaveList::preview(size_t index) const {
    if (index >= files.size()) return {{}, {}, reason};
    // Only open the selected file. Never silently skip to another save.
    const fs::path name(files[index].name);
    const auto path = fs::path(folder) / name;
    char ansi[MAX_PATH];
    wchar_t roundTrip[MAX_PATH];
    if (!WideCharToMultiByte(CP_ACP, 0, name.c_str(), -1, ansi, MAX_PATH, nullptr, nullptr) ||
        !MultiByteToWideChar(CP_ACP, MB_ERR_INVALID_CHARS, ansi, -1, roundTrip, MAX_PATH) ||
        name.native() != roundTrip || path.native().size() >= MAX_PATH)
        return {{}, {}, "The selected save path cannot be represented by the game."};
    std::string stem(ansi);
    stem.resize(stem.size() - 4);
    if (!valid_stem(stem)) return {{}, {}, "The selected save name is ambiguous in the game's startup command."};
    HANDLE file = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                              nullptr, OPEN_EXISTING, 0, nullptr);
    if (file == INVALID_HANDLE_VALUE) return {{}, {}, "Cannot open the selected save."};
    LARGE_INTEGER size{};
    const bool readable = GetFileSizeEx(file, &size) != FALSE;
    CloseHandle(file);
    if (!readable || !size.QuadPart) return {{}, {}, "The selected save is empty or unreadable."};
    return {name.u8string(), stem, {}};
}

StartupSave recheck_save(const std::string& workingDir, const SaveFile& selected) {
    const auto saves = startup_saves(workingDir);
    for (size_t i = 0; i < saves.files.size(); ++i) {
        const auto& file = saves.files[i];
        if (selected.newest && !file.newest) break;
        if (file.name == selected.name && file.modified == selected.modified) return saves.preview(i);
    }
    return {{}, {}, "The selected save changed or became unavailable. Release Shift and try again."};
}

} // namespace game_paths
