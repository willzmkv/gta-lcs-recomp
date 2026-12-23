#include "game/lcs_texture_loader.h"

#include "cpu/callbacks.h"
#include "cpu/dynarmic_core.h"
#include "cpu/elf_loader.h"

#include <cstdint>
#include <cstring>
#include <iostream>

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

} // namespace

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
