#pragma once

#include "renderer_image.h"
#include "crosshair_armed_protocol.h"
#include "crosshair_texture.h"
#include "head_bob.h"
#include "quickload.h"
#include "loading_screen.h"
#include "overlay_protocol.h"
#include "source_movement.h"
#include "third_person_protocol.h"

#include <cstddef>

namespace crosshairfallback {

class Payload {
public:
    // Checks the DLL adjacent to the launcher before creating a game child.
    bool verify(std::string& error, const char* entry = crosshairarmed::initExport);
    // Call only after the load-stop relay is installed and debugger detached.
    // The caller must terminate its child if initialization cannot be verified.
    bool start(HANDLE child, const crosshairarmed::InitRequest& request, std::string& error,
               const crosshair::TexturePixels* texture = nullptr) const;
    bool start_overlay(HANDLE child, const overlay::InitRequest& request, std::string& error) const;
    bool start_third_person(HANDLE child, const thirdperson::InitRequest& request, std::string& error) const;
    bool start_head_bob(HANDLE child, const headbob::InitRequest& request, std::string& error) const;
    bool start_quickload(HANDLE child, const quickload::InitRequest& request, std::string& error) const;
    bool start_loading(HANDLE child, const loading::Request& request, std::string& error) const;
    bool start_source_movement(HANDLE child, const sourcemovement::InitRequest& request, std::string& error) const;

private:
    bool start_verified(HANDLE child, const void* request, size_t requestSize, DWORD expectedResult,
                        const uint64_t* slots, size_t slotCount, std::string& error,
                        bool sharedHooks = false) const;
    rendererimage::LockedFile file_;
    uintptr_t initRva_ = 0;
};

} // namespace crosshairfallback
