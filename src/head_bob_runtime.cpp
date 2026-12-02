#include "head_bob.h"

#include <atomic>
#include <cstring>

namespace {

constexpr unsigned sliderRva = 0x146974;
constexpr unsigned gameTypeRva = 0x14ad44, levelRva = 0x14b3b0, playerRva = 0xd453c0;
constexpr unsigned actorTable = 0xbd7cc0, firstEyeTable = 0xbd3990;
constexpr unsigned firstEyeCamera = 0x788, cameraMode = 0x7a0, actorManager = 0x7d0;
constexpr unsigned viewEntity = 0x30, controlEntity = 0x38, levelManager = 0x60;
constexpr unsigned getEffectorRva = 0x89600, scriptedView = 0;
constexpr unsigned processMethod = 0x18, effectType = 8, gunfireHit = 0x35;
constexpr unsigned bobbingProcess = 0x7c1da0, landingProcess = 0x7c3a80;
constexpr unsigned aimSwayProcess = 0x7c7640, hitAnimationProcess = 0x7bd120;
constexpr unsigned scriptAnimationTable = 0xbd62c0, scriptAnimationProcess = 0x7be990;
constexpr unsigned cyclicAnimation = 0x10, absoluteAnimation = 0x20;
constexpr unsigned psyDogAnimation1 = 9901, psyDogAnimation2 = 9902;
constexpr unsigned updateImport = 0xb88070, updateRva = 0x89140;

uintptr_t engineBase;
std::atomic<uintptr_t> gameBase{0};

struct Vector {
    float x, y, z;
};

using Process = int(*)(uintptr_t, Vector&, Vector&, Vector&, float&, float&, float&);
using GetEffector = uintptr_t(*)(uintptr_t, int);

template<typename T>
T read(uintptr_t base, unsigned offset = 0) {
    T value;
    std::memcpy(&value, reinterpret_cast<const void*>(base + offset), sizeof(T));
    return value;
}

bool is_patched_effect(uintptr_t game, uintptr_t effect, uintptr_t table, uintptr_t process) {
    if (process == game + bobbingProcess || process == game + landingProcess || process == game + aimSwayProcess)
        return true;
    if (process == game + hitAnimationProcess)
        return read<unsigned>(effect, effectType) == gunfireHit;

    // The monster binder submits these two relative animations separately
    // from the hit and post-process effect. Keep other scripts' cameras intact.
    if (table != game + scriptAnimationTable || process != game + scriptAnimationProcess) return false;
    const auto type = read<unsigned>(effect, effectType);
    return (type == psyDogAnimation1 || type == psyDogAnimation2) &&
        !read<uint8_t>(effect, cyclicAnimation) && !read<uint8_t>(effect, absoluteAnimation);
}

bool suppress_motion(uintptr_t effect, uintptr_t table, uintptr_t process, uintptr_t manager) {
    const auto game = gameBase.load(std::memory_order_acquire);
    // Test the bits so only +0 and -0 match, even with denormals flushed.
    if (!game || (read<uint32_t>(engineBase, sliderRva) & 0x7fffffff)) return false;
    if (!is_patched_effect(game, effect, table, process)) return false;

    if (read<int>(engineBase, gameTypeRva) != 1) return false;
    const auto level = read<uintptr_t>(engineBase, levelRva);
    if (!level) return false;
    const auto actor = read<uintptr_t>(level, viewEntity);
    if (!actor || actor != read<uintptr_t>(level, controlEntity) ||
        actor != read<uintptr_t>(game, playerRva) || read<uintptr_t>(actor) != game + actorTable ||
        read<int>(actor, cameraMode) != 0 || read<uintptr_t>(actor, actorManager) != manager) return false;
    const auto camera = read<uintptr_t>(actor, firstEyeCamera);
    const auto levelView = read<uintptr_t>(level, levelManager);
    return camera && read<uintptr_t>(camera) == game + firstEyeTable && levelView &&
        !reinterpret_cast<GetEffector>(engineBase + getEffectorRva)(levelView, scriptedView);
}

int process_effect(uintptr_t effect, Vector& position, Vector& direction, Vector& up,
                   float& fov, float& farPlane, float& aspect) {
    const auto table = read<uintptr_t>(effect);
    const auto address = read<uintptr_t>(table, processMethod);
    const auto native = reinterpret_cast<Process>(address);
    if (!suppress_motion(effect, table, address, reinterpret_cast<uintptr_t>(&position)))
        return native(effect, position, direction, up, fov, farPlane, aspect);

    // Run the effect once on a copy: only its spatial offsets are dropped.
    // The engine still sees the native lifetime, return value and lens data.
    Vector unchangedPosition = position, unchangedDirection = direction, unchangedUp = up;
    return native(effect, unchangedPosition, unchangedDirection, unchangedUp, fov, farPlane, aspect);
}

} // namespace

extern "C" __declspec(dllexport) DWORD WINAPI InitializeHeadBob(const headbob::InitRequest* request) {
    if (!request || request->size != sizeof(*request) || request->protocolVersion != headbob::version ||
        !request->game || request->engine != reinterpret_cast<uintptr_t>(GetModuleHandleW(nullptr)) ||
        gameBase.load(std::memory_order_acquire)) return 0;
    const auto slot = request->slot;
    MEMORY_BASIC_INFORMATION memory{};
    if (!slot || slot % alignof(void*) ||
        VirtualQuery(reinterpret_cast<const void*>(slot), &memory, sizeof(memory)) != sizeof(memory) ||
        memory.State != MEM_COMMIT || memory.Type != MEM_PRIVATE || memory.Protect != PAGE_READWRITE ||
        read<uintptr_t>(slot) != 0 ||
        read<uintptr_t>(request->game, updateImport) != request->engine + updateRva) return 0;
    engineBase = request->engine;
    gameBase.store(request->game, std::memory_order_release);
    InterlockedExchangePointer(reinterpret_cast<void* volatile*>(slot), reinterpret_cast<void*>(&process_effect));
    return headbob::initialized;
}
