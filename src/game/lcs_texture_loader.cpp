#include "game/lcs_texture_loader.h"

#include "cpu/callbacks.h"
#include "cpu/dynarmic_core.h"
#include "cpu/elf_loader.h"

#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <iostream>
#include <mutex>

#if defined(LCS_PLATFORM_WINDOWS)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#else
#include "core/win32_compat.h"
#endif

namespace lcs::game {

// A race in the game itself. lglTextureLoader::loadTexture builds the names of the files to open inside the
// loader object (+0xa8..+0x8c8), and there is one loader: its own thread (onTick) and whoever asks for a texture
// at once (lglTextureManager::getTexture, lglTextureFallback::add) use it with no lock. When they meet, one opens
// the other's file: a wrong texture, or a .pvr read as a .png, whose error ended in an endless loop while a save
// was loading. The function uses the loader for nothing but those names, so each thread gets an area of its own.
namespace {

constexpr uint64_t kGotLoadTextureRva = 0x8097e8ULL;
constexpr size_t kLoaderBytes = 0x8c8; // the end of the last name

void write_code(lcs::cpu::DynarmicCore& cpu, uint64_t va, const void* bytes, size_t size) {
    DWORD old = 0;
    VirtualProtect(reinterpret_cast<void*>(va), size, PAGE_EXECUTE_READWRITE, &old);
    std::memcpy(reinterpret_cast<void*>(va), bytes, size);
    VirtualProtect(reinterpret_cast<void*>(va), size, old, &old);
    cpu.invalidate_cache(va, size);
}

// lglWaitForStreamerToFinishTasks: the game's thread stops until every texture, buffer and model that was asked for is
// ready and every one given up is destroyed (island change, teleport, load of a save). The work is small, but it was
// paced for play: the loader's thread slept 1 ms after each texture (600 textures = 0.6 s), this thread 1 ms between
// its rounds, and each round created and destroyed no more than a frame may. There are no frames during the wait.
constexpr uint64_t kGotWaitForStreamerRva = 0x804458ULL;
constexpr uint64_t kLoaderSleepRva = 0x596fa8ULL; // lglTextureLoader::onTick, w0 of lglSleep: waiting ? 1 : the option
constexpr uint64_t kWaitSleepRva = 0x587404ULL;   // the wait's own lglSleep(1)

// CStreaming::LoadBigBuildingsWhenNeeded calls LoadingIslandScreen twice in a row (one per buffer of the PSP). Each call
// decodes a picture picked at random, and the second is drawn over the first before anything is shown.
constexpr uint64_t kSecondIslandScreenRva = 0x4a8498ULL;
constexpr uint32_t kSecondIslandScreenCall = 0x940cb8eau; // bl LoadingIslandScreen

// The game's limits per frame (dvStreamer...PerFrame; the value is at +0x4c), and their slots in the GOT.
constexpr uint64_t kFrameLimitGotRvas[] = {
    0x7fdbf8ULL, // CreateNumTextures
    0x7fdc10ULL, // CreateNumBuffers
    0x7fdc08ULL, // DestroyNumTextures
    0x7fdc18ULL, // DestroyNumBuffers
    0x7feb68ULL, // DestroyNumVarrays
};
constexpr size_t kFrameLimits = sizeof(kFrameLimitGotRvas) / sizeof(kFrameLimitGotRvas[0]);
constexpr int32_t kWaitLimit = 4096;

struct WaitState {
    std::mutex mtx;
    int depth = 0;
    int32_t* limit[kFrameLimits] = {};
    int32_t saved[kFrameLimits] = {};
};
WaitState g_wait;

uint64_t on_wait_begin(const uint64_t*) {
    std::lock_guard<std::mutex> lk(g_wait.mtx);
    if (g_wait.depth++ == 0) {
        for (size_t i = 0; i < kFrameLimits; ++i) {
            g_wait.saved[i] = *g_wait.limit[i];
            *g_wait.limit[i] = kWaitLimit;
        }
    }
    return 0;
}

uint64_t on_wait_end(const uint64_t*) {
    std::lock_guard<std::mutex> lk(g_wait.mtx);
    if (--g_wait.depth == 0) {
        for (size_t i = 0; i < kFrameLimits; ++i) *g_wait.limit[i] = g_wait.saved[i];
    }
    return 0;
}

} // namespace

void install_streamer_wait_fix(const lcs::cpu::ElfImage& image_game, lcs::cpu::DynarmicCore& cpu) {
    if (const char* e = std::getenv("LCS_STREAM_WAIT_FAST"); e && *e == '0') return;
    const uint64_t base = image_game.get_load_bias();
    const uint64_t wait = image_game.find_symbol("_Z31lglWaitForStreamerToFinishTasksv");
    auto* slot = reinterpret_cast<uint64_t*>(base + kGotWaitForStreamerRva);
    if (!wait || *slot != wait || *reinterpret_cast<const uint32_t*>(base + kLoaderSleepRva) != 0x1a9f0500u ||
        *reinterpret_cast<const uint32_t*>(base + kWaitSleepRva) != 0x52800020u) {
        std::cerr << "  [WARN] lglWaitForStreamerToFinishTasks layout differs; island changes stay slow.\n";
        return;
    }
    for (size_t i = 0; i < kFrameLimits; ++i) {
        const uint64_t option = *reinterpret_cast<const uint64_t*>(base + kFrameLimitGotRvas[i]);
        if (!option) return;
        g_wait.limit[i] = reinterpret_cast<int32_t*>(option + 0x4cULL);
    }
    auto* page = static_cast<uint8_t*>(VirtualAlloc(nullptr, 0x1000, MEM_RESERVE | MEM_COMMIT, PAGE_EXECUTE_READWRITE));
    if (!page) return;

    constexpr uint32_t kLoaderNoSleep = 0x1a9f0100u; // csel w0, w8, wzr, eq: waiting ? 0 (yield) : the option
    constexpr uint32_t kWaitNoSleep = 0x52800000u;   // mov w0, #0
    write_code(cpu, base + kLoaderSleepRva, &kLoaderNoSleep, sizeof(kLoaderNoSleep));
    write_code(cpu, base + kWaitSleepRva, &kWaitNoSleep, sizeof(kWaitNoSleep));
    if (*reinterpret_cast<const uint32_t*>(base + kSecondIslandScreenRva) == kSecondIslandScreenCall) {
        constexpr uint32_t kNop = 0xd503201fu;
        write_code(cpu, base + kSecondIslandScreenRva, &kNop, sizeof(kNop));
    } else {
        std::cerr << "  [WARN] LoadBigBuildingsWhenNeeded layout differs; the island picture is decoded twice.\n";
    }

    auto& hle = lcs::cpu::HLEManager::instance();
    static constexpr uint32_t kStub[] = {
        0xa9bf7bfdu, // stp x29, x30, [sp, #-0x10]!
        0x58000130u, // ldr x16, begin
        0xd63f0200u, // blr x16
        0x58000130u, // ldr x16, wait
        0xd63f0200u, // blr x16
        0x58000130u, // ldr x16, end
        0xd63f0200u, // blr x16
        0xa8c17bfdu, // ldp x29, x30, [sp], #0x10
        0xd65f03c0u, // ret
        0xd503201fu, // nop
    };
    const uint64_t literals[] = {hle.register_function("__pc_streamer_wait_begin", on_wait_begin), wait,
                                 hle.register_function("__pc_streamer_wait_end", on_wait_end)};
    std::memcpy(page, kStub, sizeof(kStub));
    std::memcpy(page + sizeof(kStub), literals, sizeof(literals));
    const uint64_t stub = reinterpret_cast<uint64_t>(page);
    cpu.invalidate_cache(stub, 0x1000);
    write_code(cpu, reinterpret_cast<uint64_t>(slot), &stub, sizeof(stub));
}

void install_texture_loader_fix(const lcs::cpu::ElfImage& image_game, lcs::cpu::DynarmicCore& cpu) {
    const uint64_t load = image_game.find_symbol("_ZN16lglTextureLoader11loadTextureEP14lglTextureTaskb");
    auto* slot = reinterpret_cast<uint64_t*>(image_game.get_load_bias() + kGotLoadTextureRva);
    if (!load || *slot != load) {
        std::cerr << "  [WARN] lglTextureLoader::loadTexture layout differs; its race is not fixed.\n";
        return;
    }
    auto* page = static_cast<uint8_t*>(VirtualAlloc(nullptr, 0x1000, MEM_RESERVE | MEM_COMMIT, PAGE_EXECUTE_READWRITE));
    if (!page) return;
    const uint64_t area = lcs::cpu::HLEManager::instance().register_function(
        "__pc_texture_loader_area", [](const uint64_t*) -> uint64_t {
            alignas(16) static thread_local uint8_t t_area[kLoaderBytes];
            return reinterpret_cast<uint64_t>(t_area);
        });
    // x0 = this thread's area; then loadTexture(x0, the same x1 and x2).
    static constexpr uint32_t kStub[] = {
        0xa9be7bfdu, // stp x29, x30, [sp, #-0x20]!
        0xa9010be1u, // stp x1, x2, [sp, #0x10]
        0x580000d0u, // ldr x16, area
        0xd63f0200u, // blr x16
        0xa9410be1u, // ldp x1, x2, [sp, #0x10]
        0xa8c27bfdu, // ldp x29, x30, [sp], #0x20
        0x58000091u, // ldr x17, load
        0xd61f0220u, // br x17
    };
    const uint64_t literals[] = {area, load};
    std::memcpy(page, kStub, sizeof(kStub));
    std::memcpy(page + sizeof(kStub), literals, sizeof(literals));
    const uint64_t stub = reinterpret_cast<uint64_t>(page);
    cpu.invalidate_cache(stub, 0x1000);

    DWORD old = 0;
    VirtualProtect(slot, sizeof(*slot), PAGE_READWRITE, &old);
    *slot = stub;
    VirtualProtect(slot, sizeof(*slot), old, &old);
    cpu.invalidate_cache(reinterpret_cast<uint64_t>(slot), sizeof(*slot));
}

} // namespace lcs::game
