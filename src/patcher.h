#pragma once
#include <string>
#include <vector>
#include <windows.h>
#include "mini_json.h"
#include "source_movement_math.h"

struct LogLine {
    std::string text;
    bool isError = false;
};

namespace crosshair { struct Appearance; struct LaunchOptions; }
namespace game_paths { struct SaveFile; }
namespace overlay { struct LaunchOptions; }
namespace thirdperson { struct Settings; class LiveSession; }

namespace patcher {
    bool launch_game(
        const std::string& exePath,
        const std::string& workingDir,
        const std::vector<std::string>& enabledIds,
        const std::vector<JsonValue>& definitions,
        std::vector<LogLine>& log,
        std::string& fatalError,
        HANDLE* childProcess = nullptr,
        DWORD* childPid = nullptr,
        bool enableDynamicFov = false,
        bool* dynamicFovInstalled = nullptr,
        std::string* dynamicFovWarning = nullptr,
        int unarmedScaleExponent = 0,
        const crosshair::Appearance* armedProfile = nullptr,
        const crosshair::LaunchOptions* crosshairOptions = nullptr,
        const overlay::LaunchOptions* overlayOptions = nullptr,
        const thirdperson::Settings* viewSettings = nullptr,
        thirdperson::LiveSession* viewLive = nullptr,
        float sourceAirAcceleration = sourcemovement::airAcceleration,
        std::string* quickloadStatus = nullptr,
        const game_paths::SaveFile* startupSave = nullptr,
        bool* quickloadInstalled = nullptr);
}
