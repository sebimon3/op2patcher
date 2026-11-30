#pragma once

#include "renderer_image.h"
#include "crosshair_armed_protocol.h"
#include "crosshair_texture.h"

#include <cstddef>

namespace crosshairfallback {

class Payload {
public:
    // Checks the DLL adjacent to the launcher before creating a game child.
    bool verify(std::string& error);
    // Call only after the load-stop relay is installed and debugger detached.
    // The caller must terminate its child if initialization cannot be verified.
    bool start(HANDLE child, const crosshairarmed::InitRequest& request, std::string& error,
               const crosshair::TexturePixels* texture = nullptr) const;

private:
    bool start_verified(HANDLE child, const void* request, size_t requestSize, DWORD expectedResult,
                        const uint64_t* slots, size_t slotCount, std::string& error) const;
    rendererimage::LockedFile file_;
    uintptr_t initRva_ = 0;
};

} // namespace crosshairfallback
