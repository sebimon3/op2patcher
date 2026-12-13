#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace game_paths {

struct Paths {
    std::string gameExe;
    std::string workingDir;
};

// appDir must be the absolute directory containing the launcher.
Paths autodetect(const std::string& appDir);
void apply_saved(Paths& paths, const std::string& appDir,
                 const std::string& gameExe, const std::string& workingDir);

struct StartupSave {
    std::string filename; // UTF-8 for ImGui, including the extension
    std::string stem;     // exact game code page, without .sav
    std::string reason;
};

struct SaveFile {
    std::wstring name;
    uint64_t modified;
    bool newest = false;
};

struct SaveList {
    std::wstring folder;
    std::vector<SaveFile> files; // newest first
    std::string reason;

    StartupSave preview(size_t index) const;
};

SaveList startup_saves(const std::string& workingDir);
StartupSave recheck_save(const std::string& workingDir, const SaveFile& selected);

} // namespace game_paths
