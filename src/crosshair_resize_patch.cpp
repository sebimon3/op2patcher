#include "crosshair_resize_patch.h"
#include "artifact_decay.h"
#include "crosshair_armed_relation.h"
#include "crosshair_armed_frame.h"
#include "crosshair_fallback_protocol.h"
#include "crosshair_fallback_relay.h"
#include "crosshair_resize_code.h"
#include "crosshair_spread_code.h"
#include "crosshair_settings.h"
#include "head_bob.h"
#include "quickload.h"
#include "loading_screen.h"
#include "near_code_allocation.h"
#include "overlay_install.h"
#include "source_movement.h"
#include "third_person_install.h"

#include <array>


namespace {
constexpr uint32_t bodyRva = 0xb693c0;
constexpr uint32_t bodyFileOffset = 0xb687c0;
constexpr size_t bodySize = 0xb6a847 - bodyRva;

bool has_image_protection(HANDLE process, uint64_t base, uint64_t location,
                          size_t size, DWORD protection) {
    MEMORY_BASIC_INFORMATION info{};
    if (VirtualQueryEx(process, reinterpret_cast<void*>(location), &info, sizeof(info)) != sizeof(info))
        return false;
    const auto start = reinterpret_cast<uint64_t>(info.BaseAddress);
    return info.AllocationBase == reinterpret_cast<void*>(base) && info.Type == MEM_IMAGE &&
           info.State == MEM_COMMIT && info.Protect == protection && location >= start &&
           size <= info.RegionSize && location - start <= info.RegionSize - size;
}

bool read_matches(HANDLE process, uint64_t location, const void* expected, size_t size) {
    std::vector<uint8_t> actual(size);
    SIZE_T read = 0;
    return ReadProcessMemory(process, reinterpret_cast<const void*>(location), actual.data(), size, &read) &&
           read == size && std::memcmp(actual.data(), expected, size) == 0;
}

bool write_verified(HANDLE process, uint64_t location, const void* bytes, size_t size) {
    SIZE_T written = 0;
    return WriteProcessMemory(process, reinterpret_cast<void*>(location), bytes, size, &written) &&
           written == size && read_matches(process, location, bytes, size);
}
bool verify_renderer(HANDLE process, HANDLE verifiedFile, uint64_t gameBase,
                     uint32_t rva, uint32_t fileOffset, size_t size) {
    std::vector<uint8_t> stock(size);
    LARGE_INTEGER offset{};
    offset.QuadPart = fileOffset;
    DWORD read = 0;
    return SetFilePointerEx(verifiedFile, offset, nullptr, FILE_BEGIN) &&
        ReadFile(verifiedFile, stock.data(), static_cast<DWORD>(stock.size()), &read, nullptr) &&
        read == stock.size() &&
        has_image_protection(process, gameBase, gameBase + rva, size, PAGE_EXECUTE_READ) &&
        read_matches(process, gameBase + rva, stock.data(), stock.size());
}

bool replace_code(HANDLE process, uint64_t gameBase, uint64_t site, const uint8_t* before,
                  const uint8_t* after, size_t size) {
    auto* destination = reinterpret_cast<void*>(site);
    DWORD previous = 0;
    if (!VirtualProtectEx(process, destination, size, PAGE_READWRITE, &previous)) return false;
    const bool writable = previous == PAGE_EXECUTE_READ &&
        (has_image_protection(process, gameBase, site, size, PAGE_READWRITE) ||
         has_image_protection(process, gameBase, site, size, PAGE_WRITECOPY));
    const bool published = writable && read_matches(process, site, before, size) &&
        write_verified(process, site, after, size);
    DWORD ignored = 0;
    const bool restored = VirtualProtectEx(process, destination, size, PAGE_EXECUTE_READ, &ignored) &&
        has_image_protection(process, gameBase, site, size, PAGE_EXECUTE_READ);
    return published && restored && FlushInstructionCache(process, destination, size);
}

uint64_t prepare_relay(HANDLE process, uint64_t callNext, const uint8_t* code, size_t codeSize,
                       size_t slotOffset, std::string& error) {
    const size_t allocationSize = slotOffset ? slotOffset + sizeof(uint64_t) : codeSize;
    void* allocation = patchmemory::allocate_near_code(process, allocationSize, callNext, callNext);
    if (!allocation) {
        error = "Crosshair: no code page is available near the verified DLL.";
        return 0;
    }
    const auto address = reinterpret_cast<uint64_t>(allocation);
    const auto displacement = static_cast<int64_t>(address) - static_cast<int64_t>(callNext);
    DWORD previous = 0;
    MEMORY_BASIC_INFORMATION codePage{};
    if (displacement < INT32_MIN || displacement > INT32_MAX ||
        !write_verified(process, address, code, codeSize) ||
        !VirtualProtectEx(process, allocation, codeSize, PAGE_EXECUTE_READ, &previous) ||
        previous != PAGE_READWRITE ||
        VirtualQueryEx(process, allocation, &codePage, sizeof(codePage)) != sizeof(codePage) ||
        codePage.AllocationBase != allocation || codePage.Type != MEM_PRIVATE ||
        codePage.Protect != PAGE_EXECUTE_READ || !FlushInstructionCache(process, allocation, codeSize)) {
        VirtualFreeEx(process, allocation, 0, MEM_RELEASE); // no image instruction references it yet
        error = "Crosshair: cannot prepare and verify the executable renderer adapter.";
        return 0;
    }
    if (slotOffset) {
        const uint64_t zero = 0;
        MEMORY_BASIC_INFORMATION slotPage{};
        const auto* slotAddress = reinterpret_cast<const void*>(address + slotOffset);
        if (VirtualQueryEx(process, slotAddress, &slotPage, sizeof(slotPage)) != sizeof(slotPage) ||
            slotPage.AllocationBase != allocation || slotPage.Protect != PAGE_READWRITE ||
            !read_matches(process, address + slotOffset, &zero, sizeof(zero))) {
            VirtualFreeEx(process, allocation, 0, MEM_RELEASE);
            error = "Crosshair: cannot verify the initially inactive renderer relay.";
            return 0;
        }
    }
    return address;
}

template<size_t Size, size_t SuffixSize = 0>
bool install_code(HANDLE process, uint64_t gameBase, uint32_t siteRva,
                  const std::array<uint8_t,Size>& preimage, const uint8_t* code, size_t codeSize,
                  size_t slotOffset, uint64_t& slot, std::string& error,
                  const std::array<uint8_t, SuffixSize>& suffix = {}) {
    static_assert(Size >= 5 + SuffixSize);
    const uint64_t site = gameBase + siteRva;
    if (!read_matches(process, site, preimage.data(), preimage.size())) {
        error = "Crosshair: renderer site does not match its verified instruction.";
        return false;
    }

    const unsigned callOffset = slotOffset ? Size - 5 - SuffixSize : 0;
    const auto callNext = site + callOffset + 5;
    const auto address = prepare_relay(process, callNext, code, codeSize, slotOffset, error);
    if (!address) return false;

    std::array<uint8_t,Size> patch{};
    patch.fill(0x90);
    patch[callOffset] = 0xe8;
    const auto relative = static_cast<int32_t>(static_cast<int64_t>(address) - static_cast<int64_t>(callNext));
    std::memcpy(patch.data() + callOffset + 1, &relative, sizeof(relative));
    if constexpr (SuffixSize) std::copy(suffix.begin(), suffix.end(), patch.begin() + callOffset + 5);
    if (!replace_code(process, gameBase, site, preimage.data(), patch.data(), patch.size())) {
        // A partial write may already reference the leaf. The loader callback
        // must terminate the stopped process without releasing this allocation.
        error = "Crosshair: site publication or protection verification failed.";
        return false;
    }
    if (slotOffset) slot = address + slotOffset;
    return true;
}
} // namespace

namespace headbob {
bool install(HANDLE child, HANDLE verifiedEngine, uint64_t engine, uint64_t& slot, std::string& error) {
    // Preserve the original return address and all seven native arguments.
    // RAX already holds the effect vtable for the inactive relay.
    constexpr uint32_t site = 0x88bf0;
    constexpr std::array<uint8_t, 6> expected{0x48, 0x8b, 0xcf, 0xff, 0x50, 0x18};
    constexpr std::array<uint8_t, 3> receiver{0x48, 0x8b, 0xcf}; // mov rcx,rdi
    slot = 0;
    if (!verify_renderer(child, verifiedEngine, engine, 0x88bc8, 0x87fc8, 0x40)) {
        error = "Fix zero head bob: camera effector call differs from the verified engine.";
        return false;
    }

    SYSTEM_INFO system{};
    GetSystemInfo(&system);
    const auto dispatch = crosshairfallback::relay_code(system.dwPageSize -
        static_cast<unsigned>(receiver.size()), 0x18);
    std::vector<uint8_t> code(receiver.begin(), receiver.end());
    code.insert(code.end(), dispatch.begin(), dispatch.end());
    if (install_code(child, engine, site, expected, code.data(), code.size(), system.dwPageSize, slot, error))
        return true;
    error = "Fix zero head bob: camera relay installation failed (" + error + ")";
    return false;
}
} // namespace headbob

namespace overlay {
bool install(HANDLE child, HANDLE verifiedEngine, uint64_t engine, Slots& slots, std::string& error) {
    struct Span { uint32_t rva, fileOffset, length; };
    constexpr Span spans[] = {{0xae56c, 0xad96c, 0x36}, {0xb4412, 0xb3812, 0x70},
                              {0x6ff10, 0x6f310, 0x71}, {0x70857, 0x6fc57, 0x74}};
    for (const auto& span : spans) {
        if (!verify_renderer(child, verifiedEngine, engine, span.rva, span.fileOffset, span.length)) {
            error = "Overlay: native frame, reset, or input code differs from the verified engine.";
            return false;
        }
    }

    SYSTEM_INFO system{};
    GetSystemInfo(&system);
    const size_t page = system.dwPageSize;
    constexpr std::array<uint8_t, 6> end{0xff, 0x90, 0x50, 0x01, 0, 0};
    constexpr std::array<uint8_t, 6> reset{0xff, 0x90, 0x80, 0, 0, 0};
    constexpr std::array<uint8_t, 7> keyboard{0x41, 0x8d, 0x56, 0x18, 0xff, 0x50, 0x50};
    constexpr std::array<uint8_t, 8> mouse{0x41, 0x8d, 0x54, 0x24, 0x18, 0xff, 0x50, 0x50};
    constexpr std::array<uint8_t, 11> retry{0xba, 0x18, 0, 0, 0, 0x48, 0x8b, 0x01, 0xff, 0x50, 0x50};

    const auto publish = [&](Slot slot, uint32_t site, const auto& expected, uint32_t method, bool input) {
        // The input sites also replaced the constant object size and one
        // retry-path vtable load; set both before either tail-jump.
        constexpr std::array<uint8_t, 8> inputPrefix{0xba, 0x18, 0, 0, 0, 0x48, 0x8b, 0x01};
        const auto dispatch = crosshairfallback::relay_code(static_cast<unsigned>(page) -
            (input ? static_cast<unsigned>(inputPrefix.size()) : 0u), method);
        std::vector<uint8_t> code;
        if (input) code.insert(code.end(), inputPrefix.begin(), inputPrefix.end());
        code.insert(code.end(), dispatch.begin(), dispatch.end());
        if (install_code(child, engine, site, expected, code.data(), code.size(), page, slots[slot], error))
            return true;
        error = "Overlay: relay publication failed (" + error + ")";
        return false;
    };

    slots.fill(0);
    return publish(EndScene, 0xae576, end, 0x150, false) &&
        publish(Reset, 0xb4423, reset, 0x80, false) &&
        publish(ResetRetry, 0xb4478, reset, 0x80, false) &&
        publish(Keyboard, 0x7087c, keyboard, 0x50, true) &&
        publish(KeyboardRetry, 0x708b8, retry, 0x50, true) &&
        publish(Mouse, 0x6ff30, mouse, 0x50, true) &&
        publish(MouseRetry, 0x6ff6e, retry, 0x50, true);
}
} // namespace overlay

namespace {
auto direct_relay(unsigned page, uint64_t fallback) {
    std::array<uint8_t, 25> code{
        0x4c,0x8b,0x1d,0,0,0,0,    // mov r11,[rip+slot]
        0x4d,0x85,0xdb,            // test r11,r11
        0x75,0x0a,                 // jnz dispatch
        0x49,0xbb,0,0,0,0,0,0,0,0, // mov r11,fallback
        0x41,0xff,0xe3             // dispatch: jmp r11
    };
    const auto relative = static_cast<int32_t>(page) - 7;
    std::memcpy(code.data() + 3, &relative, sizeof(relative));
    std::memcpy(code.data() + 14, &fallback, sizeof(fallback));
    return code;
}

auto imported_relay(unsigned page, uint64_t import) {
    // Same dispatch as a direct relay. The inactive path dereferences the
    // import slot at call time, after the game's loader has resolved it.
    const auto direct = direct_relay(page, import);
    std::array<uint8_t, 28> code{};
    std::copy_n(direct.begin(), 22, code.begin());
    code[11] = 0x0d;
    constexpr std::array<uint8_t, 6> tail{0x4d,0x8b,0x1b,0x41,0xff,0xe3};
    std::copy(tail.begin(), tail.end(), code.begin() + 22);
    return code;
}

auto headlamp_camera_relay(unsigned page) {
    std::array<uint8_t, 23> code{
        0x4c,0x8b,0x1d,0,0,0,0,   // mov r11,[rip+slot]
        0x4d,0x85,0xdb,           // test r11,r11
        0x74,0x03,               // jz stock
        0x41,0xff,0xe3,          // jmp r11
        0x48,0x8b,0x81,0x88,0x07,0,0, // stock: mov rax,[rcx+788h]
        0xc3                     // ret
    };
    const auto relative = static_cast<int32_t>(page) - 7;
    std::memcpy(code.data() + 3, &relative, sizeof(relative));
    return code;
}

auto pickup_camera_relay(unsigned page) {
    std::array<uint8_t, 25> code{
        0x4c,0x8b,0x1d,0,0,0,0,  // mov r11,[rip+slot]
        0x4d,0x85,0xdb,          // test r11,r11
        0x74,0x06,               // jz stock
        0x48,0x8b,0xc8,          // mov rcx,rax (actor)
        0x41,0xff,0xe3,          // jmp r11
        0x8b,0x80,0xa0,0x07,0,0, // stock: mov eax,[rax+7a0h]
        0xc3                     // ret
    };
    const auto relative = static_cast<int32_t>(page) - 7;
    std::memcpy(code.data() + 3, &relative, sizeof(relative));
    return code;
}

auto stock_call(uint32_t site, uint32_t target) {
    std::array<uint8_t, 5> call{0xe8};
    const auto displacement = static_cast<int32_t>(target) - static_cast<int32_t>(site + call.size());
    std::memcpy(call.data() + 1, &displacement, sizeof(displacement));
    return call;
}
} // namespace

namespace quickload {
Install install(HANDLE child, HANDLE file, HANDLE engineFile, HANDLE rendererFile,
                InitRequest& request, std::string& error) {
    if (request.renderer &&
        (!verify_renderer(child, rendererFile, request.renderer, 0x34ce0, 0x340e0, 0x14e6) ||
         !verify_renderer(child, engineFile, request.engine, 0xcd2b3, 0xcc6b3, 0x59) ||
         !verify_renderer(child, engineFile, request.engine, 0x6d9e0, 0x6cde0, 0x19a))) {
        error = "loading texture instructions differ from the verified images";
        return Install::Unavailable;
    }
    if (!verify_renderer(child, engineFile, request.engine, 0xad270, 0xac670, 12) ||
        !verify_renderer(child, engineFile, request.engine, 0xad740, 0xacb40, 32) ||
        !verify_renderer(child, engineFile, request.engine, 0xae41a, 0xad81a, 0x29) ||
        !verify_renderer(child, engineFile, request.engine, 0x6d7a6, 0x6cba6, 0x2c) ||
        !verify_renderer(child, engineFile, request.engine, 0xae518, 0xad918, 0x33) ||
        !verify_renderer(child, engineFile, request.engine, 0x6d940, 0x6cd40, 0x99)) {
        error = "frame, PreCache or LoadEnd instructions differ from the locked executable";
        return Install::Unavailable;
    }
    const auto game = request.game;
    struct Range { uint32_t start, size; };
    // Both same-level calls, both six-pass loops, the restriction call chain
    // and shared_str helpers must match before publishing the first relay.
    constexpr Range ranges[] = {
        {0x7d87c5, 0x49}, {0x7ca2e0, 0x269}, {0x7d5240, 0x43a}, {0x99f8c0, 0x28d},
        {0x930c00, 0x20}, {0x62b230, 0x3df}, {0x610b09, 5}, {0x629dd1, 5},
        {0x628c4c, 0x83}, {0xb7e00, 0x335}, {0x87f0, 0x100}, {0x3ca70, 0x60},
        {0x662360, 0x719}, {0x6615a0, 0x653}, {0x1cfc0, 0x137}, {0x1ea70, 0xab},
        {0x7a8262, 0x59}, {0x7a8690, 0x28c},
        {0x3461a0, 0xe0}, {0x3463a0, 0x1a4}, {0x886a90, 0x143}, {0x9d3b80, 0xd7a},
        {0x7b4d40, 0x39}, {0x47fe50, 0xa1},
        {0x7ce976, 0x7b}, {0x7cf310, 0x185}, {0x7d4bf0, 0x10b},
        {0xc3ca0, 0x1a8}, {0x62ca80, 0x883}, {0x73740, 0xfc},
        {0x731b0, 0xed}, {0x9a4b0, 0x463}, {0xc2150, 0xf5}, {0x3811c0, 0x2e7}
    };
    for (auto r : ranges) {
        if (!verify_renderer(child, file, game, r.start, r.start - 0xc00, r.size)) {
            error = "live quickload instructions differ from the locked game DLL";
            return Install::Unavailable;
        }
    }
    SYSTEM_INFO system{};
    GetSystemInfo(&system);
    const auto page = system.dwPageSize;
    for (size_t i = 0; i < (request.renderer ? Count : LoadBegin); ++i) {
        const auto site = sites[i];
        const auto image = i >= Decode ? request.renderer : engine_site(i) ? request.engine : game;
        const auto publish = [&](const auto& stock, const auto& code) {
            return install_code(child, image, site.call, stock, code.data(), code.size(),
                                page, request.slots[i], error);
        };
        if (i == RegisterObject) {
            constexpr std::array<uint8_t, 6> call{0xff,0x90,0xc0,1,0,0};
            auto code = direct_relay(page, 0);
            constexpr std::array<uint8_t, 6> fallback{0xff,0xa0,0xc0,1,0,0};
            std::copy(fallback.begin(), fallback.end(), code.begin() + 12);
            if (!publish(call, code)) return Install::Unsafe;
            continue;
        }
        if (i == Texture) {
            // Inactive fallback retains the original virtual dispatch.
            constexpr std::array<uint8_t, 6> call{0x48,0x8b,0x01,0xff,0x50,0x38};
            auto code = direct_relay(page, 0);
            constexpr std::array<uint8_t, 6> fallback{0x48,0x8b,0x01,0xff,0x60,0x38};
            std::copy(fallback.begin(), fallback.end(), code.begin() + 12);
            if (!publish(call, code)) return Install::Unsafe;
        } else if (site.imported) {
            std::array<uint8_t, 6> call{0xff, 0x15};
            const uint32_t displacement = site.target - site.call - 6;
            std::memcpy(call.data() + 2, &displacement, 4);
            if (!publish(call, imported_relay(page, image + site.target))) return Install::Unsafe;
        } else if (!publish(stock_call(site.call, site.target), direct_relay(page, image + site.target))) {
            return Install::Unsafe;
        }
    }
    return Install::Installed;
}
} // namespace quickload

namespace loading {
bool install(HANDLE child, HANDLE file, HANDLE engineFile, Request& r, std::string& error) {
    // Quickload installs first and owns the virtual on_register call and census calls.
    struct Range { uint32_t first, end; };
    constexpr Range parts[] = {
        {0x6611c8,0x6611f1}, {0x6615a0,0x661b63}, {0x661b69,0x661bbd},
        {0x11b8e0,0x11ba5b}, {0x659f50,0x65a0e4}
    };
    constexpr Range draw[] = {
        {0x6b5a0,0x6cc54}, {0x6d6e0,0x6d733}, {0x2e30,0x2f80},
        {0x6d7d2,0x6d82d}, {0xaadc0,0xaae09}, {0xac2b0,0xacdca},
        {0xae3e4,0xae3ee}, {0xae54b,0xae55a}, {0x6da26,0x6da57}, {0x6d8d0,0x6d934}
    };
    error = "loading or rendering instructions differ from the verified images";
    if (!r.features || (r.features & ~(Enhanced | NotesFont))) return false;
    for (auto part : parts)
        if (!verify_renderer(child,file,r.game,part.first,part.first-0xc00,part.end-part.first)) return false;
    for (auto part : draw)
        if (!verify_renderer(child,engineFile,r.engine,part.first,part.first-0xc00,part.end-part.first)) return false;
    SYSTEM_INFO system{};
    GetSystemInfo(&system);
    const auto page = system.dwPageSize;
    for (size_t i = 0; i < Count; ++i) {
        if (!r.needs(i)) continue;
        const auto [call,target] = sites[i];
        const auto image = i == Title || i >= Background ? r.engine : r.game;
        const auto publish = [&](const auto& stock, const auto& code) {
            return install_code(child,image,call,stock,code.data(),code.size(),page,r.slots[i],error);
        };
        if (i == Font) {
            constexpr std::array<uint8_t,5> stock{0x48,0x8b,0x00,0xff,0x10};
            auto code = direct_relay(page,0);
            std::copy(stock.begin(),stock.end(),code.begin()+12);
            code[16] = 0x20; // mov rax,[rax]; jmp [rax]
            if (!publish(stock,code)) return false;
        } else if (i >= Background && i <= Strip) {
            std::array<uint8_t,6> stock{0xff,0x90};
            std::memcpy(stock.data()+2,&target,4);
            auto code = direct_relay(page,0);
            std::copy(stock.begin(),stock.end(),code.begin()+12);
            code[13] = 0xa0; // jmp [rax+method]
            if (!publish(stock,code)) return false;
        } else if (i == Title || i == SpawnCount || i == ObjectCount) {
            std::array<uint8_t,6> stock{0xff,0x15};
            const uint32_t displacement = target-call-6;
            std::memcpy(stock.data()+2,&displacement,4);
            if (!publish(stock,imported_relay(page,image+target))) return false;
        } else if (!publish(stock_call(call,target),direct_relay(page,image+target))) return false;
    }
    error.clear();
    return true;
}
} // namespace loading

namespace overlay {
bool verify_slot_readers(HANDLE child,HANDLE file,uint64_t core) {
    constexpr struct { uint32_t address,size; } ranges[]={
        {0x29dd0,0x63}, {0x3b000,0x40}, {0x2b9b0,0x2a}, {0x2fe60,0x20},
        {0xbe20,0xa}, {0x318c0,0x30}
    };
    for (auto range:ranges)
        if (!verify_renderer(child,file,core,range.address,range.address-0xc00,range.size)) return false;
    return true;
}

bool install_slots(HANDLE child,HANDLE file,HANDLE engineFile,InitRequest& request,std::string& error) {
    const auto game=request.rollingGame;
    // Validate after Quickload's stock range checks. Its reconstruction
    // relay at +6629be is downstream of the storage reader.
    // CALifeUpdateManager::load_game checks the selected name before
    // rewriting the server options used by cross-level restarts.
    if (!verify_renderer(child,file,game,0x65e410,0x65d810,0x319) ||
        !verify_renderer(child,file,game,0x65bb60,0x65af60,0x7d) ||
        !verify_renderer(child,file,game,0x661160,0x660560,0x81) ||
        !verify_renderer(child,file,game,0x6624f0,0x6618f0,0x17c) ||
        !verify_renderer(child,file,game,0x663970,0x662d70,0xe0) ||
        !verify_renderer(child,file,game,0x663ec0,0x6632c0,0x1ff) ||
        !verify_renderer(child,file,game,0x382d90,0x382190,0x295) ||
        !verify_renderer(child,engineFile,request.engine,0xe2ca0,0xe20a0,0x42)) {
        error="Quicksave slots: save readers or load command differ from the verified images.";
        return false;
    }
    SYSTEM_INFO system{};
    GetSystemInfo(&system);
    constexpr uint32_t sites[]={0x663f7b,0x663eeb,0x6639bf,0x65e4d8,0x663f09,0x663a31,0x66265a,0x6625ab,0x65bb93};
    static_assert(std::size(sites)==std::tuple_size_v<decltype(request.rollingSlots)>);
    for (size_t i=0;i<std::size(sites);++i) {
        const uint32_t target=(i<4 || i==8)?0xb88df0:i<7?0xb88ff8:0xb89030;
        const uint32_t displacement=target-sites[i]-6;
        std::array<uint8_t,6> stock{0xff,0x15};
        memcpy(stock.data()+2,&displacement,4);
        auto code=imported_relay(system.dwPageSize,game+target);
        if (!install_code(child,game,sites[i],stock,code.data(),code.size(),
                          system.dwPageSize,request.rollingSlots[i],error)) return false;
    }
    return true;
}

bool install_wiki(HANDLE child, HANDLE file, uint64_t game, HANDLE engineFile,
                  uint64_t engine, uint64_t& slot, uint64_t& cursorSlot, std::string& error) {
    slot = cursorSlot = 0;
    constexpr uint32_t site = 0xaba6fe, native = 0xb1f290;
    constexpr struct { uint32_t start, size; } spans[] = {
        {0xaba6f0,0x22}, {native,0x135}, {0xaba280,0x41e}, {0xaba6b0,0x38},
        {0x54a820,0xee}, {0x84d30,0x18d}, {0xaa49d0,0x52}, {0xb6abc0,0x1b4},
        {0xb2adc0,0x74}, {0xb2a3a0,0x111}, {0xb2a0b0,0x8b}, {0xb2ee00,0x44f},
        {0xb3fd00,0x77}, {0xb41cf0,0xc9}, {0xb155d0,0x1fc}, {0xb3fea0,0x509},
        {0xb30650,0x6e}, {0xaa3020,0x70}, {0xb6a950,0xe5}
    };
    for (const auto& span : spans) {
        if (!verify_renderer(child,file,game,span.start,span.start-0xc00,span.size)) {
            error = "PDA tabs: native tabs, drawing or cursor code differs from the verified DLL.";
            return false;
        }
    }
    if (!verify_renderer(child,engineFile,engine,0xaac00,0xaa000,0x107) ||
        !verify_renderer(child,engineFile,engine,0xaadc0,0xaa1c0,0x49) ||
        !verify_renderer(child,engineFile,engine,0xaae60,0xaa260,0x377) ||
        !verify_renderer(child,engineFile,engine,0xac340,0xab740,0xa8a)) {
        error = "PDA tabs: native font rendering differs from the verified EXE.";
        return false;
    }
    SYSTEM_INFO system{};
    GetSystemInfo(&system);
    const auto relay = direct_relay(system.dwPageSize, game + native);
    // CUICursor::OnRender has already positioned and updated its widget.
    // Both RAX and RCX point at it. Preserve Draw's original return address.
    constexpr std::array<uint8_t,6> draw{0x48,0x8b,0x00,0xff,0x50,0x18};
    auto cursor = direct_relay(system.dwPageSize,0);
    std::copy(draw.begin(),draw.end(),cursor.begin()+12);
    cursor[16] = 0x60; // mov rax,[rax]; jmp [rax+18h]
    if (install_code(child, game, site, stock_call(site, native), relay.data(), relay.size(),
                     system.dwPageSize, slot, error) &&
        install_code(child, game, 0xb6aa2a, draw, cursor.data(), cursor.size(),
                     system.dwPageSize, cursorSlot, error)) return true;
    error = "PDA tabs: tab or cursor relay installation failed (" + error + ")";
    return false;
}
WorldInstall install_decay_world(HANDLE child, HANDLE file, uint64_t renderer,
                                 uint64_t& slot, std::string& error) {
    using namespace artifactdecay::boundary;
    slot = 0;
    if (!verify_renderer(child, file, renderer, 0x25290, 0x24690, 0x93) ||
        !verify_renderer(child, file, renderer, 0x73000, 0x72400, 0x19d)) {
        error = "Native R2 forward pass did not match the verified image.";
        return WorldInstall::Unsupported;
    }
    SYSTEM_INFO system{};
    GetSystemInfo(&system);
    const auto relay = direct_relay(system.dwPageSize, renderer + sortedHud);
    if (!install_code(child, renderer, worldCall, stock_call(worldCall, sortedHud),
                      relay.data(), relay.size(), system.dwPageSize, slot, error))
        return WorldInstall::Unsafe;
    return WorldInstall::Installed;
}

bool install_decay(HANDLE child, HANDLE file, uint64_t game, uint64_t& slot, std::string& error) {
    constexpr uint32_t binderProxy = 0x1ea7a0;
    constexpr uint32_t updateWrapper = 0x767ea0;
    constexpr std::array<uint8_t, 6> call{0xff, 0x15, 0xe1, 0xeb, 0x99, 0};
    slot = 0;
    if (!verify_renderer(child, file, game, binderProxy, binderProxy - 0xc00, 0xe7) ||
        !verify_renderer(child, file, game, updateWrapper, updateWrapper - 0xc00, 0x61)) {
        error = "Artifact decay: the script binder differs from the verified DLL.";
        return false;
    }
    SYSTEM_INFO system{};
    GetSystemInfo(&system);
    const auto relay = imported_relay(system.dwPageSize, game + artifactdecay::binderImport);
    return install_code(child, game, artifactdecay::binderCall, call, relay.data(), relay.size(),
                        system.dwPageSize, slot, error);
}
} // namespace overlay

namespace sourcemovement {
bool install(HANDLE child, HANDLE file, uint64_t game, uint32_t features, Slots& slots, std::string& error) {
    constexpr uint32_t tune = 0xa034a0, airSite = 0xa042e2;
    constexpr uint32_t gateSite = 0x80a888, queueSite = 0x9f5bd8, takeoffSite = 0xa04132;
    constexpr uint32_t earlyForceSite = 0xa04e03, reverseForceSite = 0xa04eea;
    slots.fill(0);
    const auto verify = [&](uint32_t rva, uint32_t length) {
        return verify_renderer(child, file, game, rva, rva - 0xc00, length);
    };
    if (!valid_features(features) || !verify(tune, 0x1a78) || !verify(applyAccelerationRva, 0x19a9) ||
        ((features & BunnyHopping) && (!verify(0x80a86c, 0x1e0) || !verify(canJumpRva, 0x1cf) ||
                                       !verify(0x9f58e0, 0x73a) || !verify(actorJumpRva, 0x304)))) {
        error = "Source movement: native movement instructions differ from the verified DLL.";
        return false;
    }
    if ((features & BunnyHopping) && (!verify(meshQueryRva, 0xe89) || !verify(meshTestRva, 0xfe4))) {
        error = "Source movement: native mesh probe instructions differ from the verified DLL.";
        return false;
    }
    if ((features & BunnyHopping) &&
        (!verify(0x9e5e70, 0x71) || !verify(staticContactsRva, 0xd02) ||
         !verify(collideSphereRva, 0x2b46) || !verify(sphereContactRva, 0x837) ||
         !verify(sortedSphereContactRva, 0x315) || !verify(initContactRva, 0x1122) ||
         !verify(0x9eb750, 0x4e0) || !verify(0x9eddf0, 0x1a0) ||
         !verify(0xa490f0, 0x58b) || !verify(0x4e78d0, 0x12))) {
        error = "Source movement: native support contact instructions differ from the verified DLL.";
        return false;
    }
    // ValidateWalkOn and the world caller that supplies PhTune's fixed step.
    if ((features & BunnyHopping) && (!verify(0xa068d0, 0xab) || !verify(0x9e4bd0, 0x84f))) {
        error = "Source movement: native step-up or fixed-step caller differs from the verified DLL.";
        return false;
    }

    SYSTEM_INFO system{};
    GetSystemInfo(&system);
    const auto page = system.dwPageSize;
    const auto publish = [&](Slot slot, uint32_t site, const auto& stock, const auto& relay) {
        if (install_code(child, game, site, stock, relay.data(), relay.size(), page, slots[slot], error))
            return true;
        error = "Source movement: native relay publication failed (" + error + ")";
        return false;
    };
    if (uses_slot(features, AirForce)) {
        // PhTune homes its float step argument at [rsp+268h]; the same
        // address is [rsp+270h] in the stack-neutral call relay.
        constexpr std::array<uint8_t, 9> loadStep{0xf3, 0x0f, 0x10, 0x8c, 0x24, 0x70, 0x02, 0, 0};
        auto code = std::vector<uint8_t>(loadStep.begin(), loadStep.end());
        const auto dispatch = direct_relay(page - static_cast<unsigned>(code.size()), game + applyAccelerationRva);
        code.insert(code.end(), dispatch.begin(), dispatch.end());
        if (!publish(AirForce, airSite, stock_call(airSite, applyAccelerationRva), code)) return false;
    }

    if (!(features & BunnyHopping)) return true;
    const auto meshRelay = direct_relay(page, game + meshTestRva);
#ifdef OP2_SOURCE_HOP_DIAGNOSTICS
    if (!publish(MeshClearance, meshClearanceSite, stock_call(meshClearanceSite, meshTestRva), meshRelay)) return false;
#endif
    if (!publish(MeshStep, meshStepSite, stock_call(meshStepSite, meshTestRva), meshRelay)) return false;
    const auto publishContact = [&](Slot slot, uint32_t site, uint32_t native) {
        return publish(slot, site, stock_call(site, native), direct_relay(page, game + native));
    };
    if (!publishContact(StaticContacts, staticContactsSite, staticContactsRva) ||
        !publishContact(SphereContact, sphereContactSite, sphereContactRva) ||
        !publishContact(SortedSphereContact, sortedSphereContactSite, sortedSphereContactRva) ||
        !publishContact(SortedSphereRetry, sortedSphereRetrySite, sortedSphereContactRva) ||
        !publishContact(CharacterContact, characterContactSite, initContactRva) ||
        !publishContact(SimpleContact, simpleContactSite, initContactRva)) return false;
    constexpr std::array<uint8_t, 6> virtualJump{0xff, 0x90, 0xb0, 0x01, 0, 0};
    const auto imported = [&](Slot slot, uint32_t site, uint32_t target) {
        std::array<uint8_t, 6> stock{0xff, 0x15};
        const auto displacement = static_cast<int32_t>(target) - static_cast<int32_t>(site + stock.size());
        std::memcpy(stock.data() + 2, &displacement, sizeof(displacement));
        return publish(slot, site, stock, imported_relay(page, game + target));
    };
    return publish(JumpGate, gateSite, stock_call(gateSite, canJumpRva), direct_relay(page, game + canJumpRva)) &&
        publish(QueueJump, queueSite, virtualJump, crosshairfallback::relay_code(page, 0x1b0)) &&
        imported(Takeoff, takeoffSite, setVelocityImport) &&
        imported(EarlyForce, earlyForceSite, addForceImport) &&
        imported(ReverseForce, reverseForceSite, addForceImport);
}
} // namespace sourcemovement

namespace thirdperson {
namespace {
bool install_fire_params(HANDLE process, uint64_t base, unsigned page, uint64_t& slot, std::string& error) {
    const auto site = base + fireParamsEntry;
    const auto native = base + fireParamsRva;
    const auto relay = direct_relay(page, native);
    const auto address = prepare_relay(process, site, relay.data(), relay.size(), page, error);
    if (!address) return false;

    auto* entry = reinterpret_cast<void*>(site);
    DWORD previous = 0;
    if (!VirtualProtectEx(process, entry, sizeof(address), PAGE_READWRITE, &previous)) {
        error = "Better third person: cannot open the verified fire-parameter table entry.";
        return false;
    }
    const bool writable = previous == PAGE_READONLY &&
        (has_image_protection(process, base, site, sizeof(address), PAGE_READWRITE) ||
         has_image_protection(process, base, site, sizeof(address), PAGE_WRITECOPY));
    const bool published = writable && read_matches(process, site, &native, sizeof(native)) &&
        write_verified(process, site, &address, sizeof(address));
    DWORD ignored = 0;
    const bool restored = VirtualProtectEx(process, entry, sizeof(address), previous, &ignored) &&
        has_image_protection(process, base, site, sizeof(address), PAGE_READONLY);
    if (!published || !restored) {
        error = "Better third person: cannot publish the fire-parameter relay with read-only table protection.";
        return false;
    }
    slot = address + page;
    return true;
}
} // namespace

bool install(HANDLE process, HANDLE file, uint64_t base, Slots& slots, std::string& error) {
    constexpr uint32_t cameraSite = 0x828cb5, fovSite = 0x7f848f, viewSite = 0x828f5a;
    constexpr uint32_t hudRaySite = 0xb629d3, scheduledHitSite = 0x800ff9;
    constexpr uint32_t useHitSite = 0x82c24d, actorUseSite = 0x82e3c9;
    constexpr std::array<uint32_t, 3> selectionSites{0x82e0c2, 0x82e0e2, 0x82e102};
    // Match surrounding argument setup as well as native sites. The FOV
    // patch's near-plane site is outside these spans.
    struct Span { uint32_t start, size; };
    constexpr Span spans[]{
        {0x828c9d, 0x39}, {0x7f8487, 0x37}, {0x82e0af, 0x58}, {0x828f17, 0x49},
        {0xb627e0, 0x28b}, {0xb62a70, 0x140}, {hudHitRva, 0x12}, {fireParamsRva, 0x261},
        {0x800fe2, 0x61}, {0x82c236, 0x3c}, {0x82e3b8, 0x1b},
        {0x8fcbc2, 0x12f}, {0x808160, 0xb51}, {canPickItemRva, 0x331},
        {actorUseRva, 0x1f}, {pickupModeOnRva, 0x12}
    };
    for (const auto& span : spans) {
        if (!verify_renderer(process, file, base, span.start, span.start - 0xc00, span.size)) {
            error = "Better third person: native camera, targeting, or headlamp code differs from the verified game.";
            return false;
        }
    }
    const uint64_t stockFireParams = base + fireParamsRva;
    if (!has_image_protection(process, base, base + fireParamsEntry, sizeof(stockFireParams), PAGE_READONLY) ||
        !read_matches(process, base + fireParamsEntry, &stockFireParams, sizeof(stockFireParams))) {
        error = "Better third person: native fire-parameter table entry differs from the verified game.";
        return false;
    }

    SYSTEM_INFO system{};
    GetSystemInfo(&system);
    const unsigned page = system.dwPageSize;
    const auto publish = [&](Slot slot, uint32_t site, const auto& original, const auto& code, const auto&... suffix) {
        if (install_code(process, base, site, original, code.data(), code.size(), page, slots[slot], error, suffix...))
            return true;
        error = "Better third person: camera relay publication failed (" + error + ")";
        return false;
    };

    // Reproduce the displaced RCX load with the added native return slot.
    constexpr std::array<uint8_t, 8> prefix{0x48,0x8b,0x8c,0x24,0x78,0x01,0,0};
    constexpr std::array<uint8_t, 11> original{0x48,0x8b,0x8c,0x24,0x70,0x01,0,0,0xff,0x50,0x28};
    const auto dispatch = crosshairfallback::relay_code(page - static_cast<unsigned>(prefix.size()), 0x28);
    std::array<uint8_t, prefix.size() + dispatch.size()> code{};
    std::copy(prefix.begin(), prefix.end(), code.begin());
    std::copy(dispatch.begin(), dispatch.end(), code.begin() + prefix.size());
    slots.fill(0);
    if (!publish(CameraUpdate, cameraSite, original, code) ||
        !publish(ActorFov, fovSite, stock_call(fovSite, actorFovRva), direct_relay(page, base + actorFovRva)))
        return false;
    for (size_t i = 0; i < selectionSites.size(); ++i) {
        const auto site = selectionSites[i];
        if (!publish(static_cast<Slot>(SelectFirstEye + i), site, stock_call(site, setCameraRva),
                     direct_relay(page, base + setCameraRva))) return false;
    }
    constexpr std::array<uint8_t, 6> viewCall{0xff,0x15,0x10,0xf1,0x35,0};
    constexpr std::array<uint8_t, 6> queryCall{0xff,0x15,0x97,0x59,0x02,0};
    // Both headlamp angle calculations use the actor in RCX and load
    // cam_FirstEye() with RAX == 0 before applying native inertia.
    constexpr std::array<uint8_t, 8> headlampCameraLoad{0x48,0x8b,0x84,0x01,0x88,0x07,0,0};
    const auto headlampRelay = headlamp_camera_relay(page);
    // Replace CMP [RAX+7A0h],0 with a call returning the mode to test.
    // The following conditional branch and the original camera stay intact.
    constexpr std::array<uint8_t, 7> pickupModeCompare{0x83,0xb8,0xa0,0x07,0,0,0};
    constexpr std::array<uint8_t, 2> testMode{0x85,0xc0};
    // Load the actor alongside the original HUD argument. The scheduled
    // callback's native receiver is the subobject at actor+0x58.
    const auto publishHit = [&](Slot slot, uint32_t call, const std::array<uint8_t, 8>& loadHud,
                                const std::array<uint8_t, 8>& loadActor, bool scheduled) {
        constexpr std::array<uint8_t, 4> adjust{0x48,0x83,0xea,0x58}; // sub rdx,58h
        const auto prefix = loadHud.size() + loadActor.size() + (scheduled ? adjust.size() : 0);
        std::vector<uint8_t> relay(loadHud.begin(), loadHud.end());
        // The relay runs after CALL has pushed its return address. Both
        // verified HUD displacements fit the low byte after adding eight.
        relay[4] += sizeof(uint64_t);
        relay.insert(relay.end(), loadActor.begin(), loadActor.end());
        if (scheduled) relay.insert(relay.end(), adjust.begin(), adjust.end());
        const auto dispatch = direct_relay(page - static_cast<unsigned>(prefix), base + hudHitRva);
        relay.insert(relay.end(), dispatch.begin(), dispatch.end());
        std::array<uint8_t, 13> original{};
        std::copy(loadHud.begin(), loadHud.end(), original.begin());
        const auto expected = stock_call(call, hudHitRva);
        std::copy(expected.begin(), expected.end(), original.begin() + loadHud.size());
        return publish(slot, call - static_cast<uint32_t>(loadHud.size()), original, relay);
    };
    return publish(ViewUpdate, viewSite, viewCall, imported_relay(page, base + managerUpdateImport)) &&
        publish(HudRayQuery, hudRaySite, queryCall, imported_relay(page, base + hudRayQueryImport)) &&
        publishHit(ScheduledHit, scheduledHitSite, {0x48,0x8b,0x8c,0x24,0xc8,0x03,0,0},
            {0x48,0x8b,0x94,0x24,0xa8,0x04,0,0}, true) &&
        publishHit(UseHit, useHitSite, {0x48,0x8b,0x8c,0x24,0x68,0x01,0,0},
            {0x48,0x8b,0x94,0x24,0x08,0x82,0,0}, false) &&
        publish(ActorUse, actorUseSite, stock_call(actorUseSite, actorUseRva), direct_relay(page, base + actorUseRva)) &&
        install_fire_params(process, base, page, slots[FireParams], error) &&
        publish(HeadlampYawCamera, headlampYawCameraSite, headlampCameraLoad, headlampRelay) &&
        publish(HeadlampPitchCamera, headlampPitchCameraSite, headlampCameraLoad, headlampRelay) &&
        publish(PickupCamera, pickupCameraSite, pickupModeCompare, pickup_camera_relay(page), testMode) &&
        publish(PickupReach, pickupReachSite, stock_call(pickupReachSite, canPickItemRva),
                direct_relay(page, base + canPickItemRva));
}
} // namespace thirdperson

namespace crosshairarmed {
bool install_spread(HANDLE process, HANDLE verifiedFile, uint64_t gameBase,
                    float fixedSpeed, uint64_t liveWord, std::string& error) {
    if (!crosshair::valid_spread_speed(fixedSpeed)) {
        error = "Armed reticle: invalid spread response speed.";
        return false;
    }
    if (!liveWord && fixedSpeed == 0.0f) return true;
    // Verify the smoothing block separately: the preceding tint writes may
    // already be adapted in this same verified, suspended child.
    constexpr uint32_t smoothingRva = 0xb68f28;
    if (!verify_renderer(process, verifiedFile, gameBase, smoothingRva, smoothingRva - 0xc00,
                         parentEnd - smoothingRva)) {
        error = "Armed reticle: spread smoothing differs from the verified game.";
        return false;
    }
    const auto code = make_spread_leaf(fixedSpeed, liveWord);
    uint64_t unusedSlot = 0;
    return install_code(process, gameBase, spreadSite, spreadPreimage, code.data(), code.size(), 0, unusedSlot, error);
}

bool install_tint_capture(HANDLE process, HANDLE verifiedFile, uint64_t gameBase, std::string& error) {
    if (!verify_renderer(process, verifiedFile, gameBase, parentRva, parentFileOffset, parentEnd - parentRva)) {
        error = "Armed reticle: loaded HUD parent does not match the verified stock DLL.";
        return false;
    }
    for (const auto& branch : tintWrites) {
        const auto stock = tint_preimage(branch);
        if (!read_matches(process, gameBase + branch.rva, stock.data(), stock.size())) {
            error = "Armed reticle: native tint write did not match.";
            return false;
        }
    }
    for (const auto& branch : tintWrites) {
        const auto stock = tint_preimage(branch);
        const auto code = tint_leaf(branch);
        uint64_t unusedSlot = 0;
        if (!install_code(process, gameBase, branch.rva, stock, code.data(), code.size(), 0, unusedSlot, error))
            return false;
    }
    return true;
}
} // namespace crosshairarmed

namespace crosshairresize {
bool install_options(HANDLE process, HANDLE file, uint64_t base, int exponent,
                     uint64_t liveScale, bool texture, uint64_t& textureSlot, std::string& error) {
    textureSlot = 0;
    if (exponent < -1 || exponent > 2) {
        error = "Crosshair resize: unsupported scale.";
        return false;
    }
    if (!texture && !liveScale && !exponent) return true;
    if (!verify_renderer(process, file, base, bodyRva, bodyFileOffset, bodySize)) {
        error = "Crosshair: loaded unarmed renderer does not match the verified stock DLL.";
        return false;
    }
    if (texture &&
        (!verify_renderer(process, file, base, crosshairarmed::dispatcherRva, 0x5cd4e0,
                          crosshairarmed::dispatcherEnd - crosshairarmed::dispatcherRva) ||
         !verify_renderer(process, file, base, crosshairarmed::hudReturnRva - 5, 0xb615c7, 5))) {
        error = "Crosshair: loaded unarmed dispatcher does not match the verified stock DLL.";
        return false;
    }
    if (exponent || liveScale) {
        const auto code = liveScale ? make_live_leaf(liveScale) : make_leaf(exponent);
        uint64_t unusedSlot = 0;
        if (!install_code(process, base, siteRva, preimage, code.data(), code.size(), 0, unusedSlot, error))
            return false;
    }
    if (!texture) return true;
    SYSTEM_INFO system{};
    GetSystemInfo(&system);
    constexpr std::array<uint8_t,6> original{0xff,0x90,0x90,0x02,0,0};
    const auto code = crosshairfallback::relay_code(system.dwPageSize);
    return install_code(process, base, crosshairfallback::kDrawRva, original,
                        code.data(), code.size(), system.dwPageSize, textureSlot, error);
}
} // namespace crosshairresize

namespace crosshairarmed {
bool install_relays(HANDLE process, HANDLE file, uint64_t base,
                    RelaySlots& slots, std::string& error) {
    slots.fill(0);
    constexpr std::array<NativeDraw, 2> draws{lineDraw, texturedDraw};
    constexpr std::array<std::array<uint8_t, 6>, 2> preimages{{
        {0xff,0x90,0x88,0x02,0,0}, {0xff,0x90,0x90,0x02,0,0}
    }};
    if (!verify_renderer(process, file, base, dispatcherRva, 0x5cd4e0, dispatcherEnd - dispatcherRva) ||
        !verify_renderer(process, file, base, hudReturnRva - 5, 0xb615c7, 5)) {
        error = "Armed reticle: loaded HUD dispatcher or its caller does not match.";
        return false;
    }
    for (size_t i = 0; i < draws.size(); ++i) {
        const auto& draw = draws[i];
        if (!verify_renderer(process, file, base, draw.rendererRva, draw.rendererFileOffset,
                             draw.rendererEnd - draw.rendererRva) ||
            !read_matches(process, base + draw.drawRva, preimages[i].data(), preimages[i].size())) {
            error = "Armed reticle: loaded geometry helper or final native draw does not match.";
            return false;
        }
    }
    if (!install_tint_capture(process, file, base, error)) return false;
    SYSTEM_INFO system{};
    GetSystemInfo(&system);
    for (size_t i = 0; i < draws.size(); ++i) {
        const auto& draw = draws[i];
        const auto code = crosshairfallback::relay_code(system.dwPageSize, draw.vtableOffset);
        if (!install_code(process, base, draw.drawRva, preimages[i], code.data(), code.size(),
                          system.dwPageSize, slots[i], error)) return false;
    }
    return true;
}
} // namespace crosshairarmed
