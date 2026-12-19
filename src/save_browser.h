#pragma once
#include "game_paths.h"
struct IDirect3DDevice9;
namespace saves {
using Launch = void (*)(const game_paths::SaveFile&);
void browser(IDirect3DDevice9*,const std::string& workingDir,bool attached,Launch launch);
void release_preview();
}
