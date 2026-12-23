#include "game/lcs_hud_layout.h"

#include "cpu/dynarmic_core.h"
#include "cpu/elf_loader.h"
#include "settings/settings.h"

#include <cmath>
#include <cstdlib>
#include <cstring>
#include <iostream>

#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include "core/win32_compat.h"
#endif

namespace lcs::game::hud_layout {

namespace {

constexpr uint64_t kGotGetScreenWidth = 0x803508ULL; // Display::GetScreenWidth()

// The HUD asks for the screen's width only to work out its proportion (width / height). In the stretched layout its
// functions get the width of a 4:3 screen of the same height. The scopes (the first part of CHud::Draw) and the
// pause menu's map keep the real one.
struct StubState {
    uint64_t hud_start;     // +0x00  return addresses in CHud
    uint64_t hud_size;      // +0x08
    uint64_t radar_start;   // +0x10  return addresses in CRadar
    uint64_t radar_size;    // +0x18
    uint32_t width;         // +0x20
    uint32_t pad;
    uint64_t original;      // +0x28
    uint64_t frontend;      // +0x30  FrontEndMenuManager: +0x11 and +0x14 are set while the map or a menu is open
};

struct Hook {
    uint64_t* slot = nullptr;
    uint64_t original = 0;
    uint64_t stub = 0;
    StubState* state = nullptr;
};
Hook g;

void write_slot(uint64_t value) {
    if (!g.slot || *g.slot == value) return;
    DWORD old = 0;
    VirtualProtect(g.slot, sizeof(uint64_t), PAGE_READWRITE, &old);
    *g.slot = value;
    VirtualProtect(g.slot, sizeof(uint64_t), old, &old);
}

} // namespace

int mode() {
    static const char* s_env = std::getenv("LCS_HUD_LAYOUT");
    return std::clamp(s_env && *s_env ? std::atoi(s_env) : lcs::settings::get().display_hud, 0, 2);
}

void install(const lcs::cpu::ElfImage& image_game, lcs::cpu::DynarmicCore& cpu) {
    const uint64_t frontend = image_game.find_symbol("FrontEndMenuManager");
    void* page = VirtualAlloc(nullptr, 0x1000, MEM_RESERVE | MEM_COMMIT, PAGE_EXECUTE_READWRITE);
    if (!page || !frontend) {
        std::cerr << "  [WARN] HUD layout: the stretched layout is not available.\n";
        return;
    }
    const uint64_t base = image_game.get_load_bias();
    static constexpr uint32_t kCode[18] = {
        0x58000248u, // 0x00: ldr x8, =state (0x48)
        0xa9402909u, // 0x04: ldp x9, x10, [x8]
        0xcb0903cbu, // 0x08: sub x11, x30, x9
        0xeb0a017fu, // 0x0c: cmp x11, x10
        0x54000143u, // 0x10: b.lo 0x38
        0xa9412909u, // 0x14: ldp x9, x10, [x8, #0x10]
        0xcb0903cbu, // 0x18: sub x11, x30, x9
        0xeb0a017fu, // 0x1c: cmp x11, x10
        0x54000102u, // 0x20: b.hs 0x40
        0xf9401909u, // 0x24: ldr x9, [x8, #0x30]
        0x3940452au, // 0x28: ldrb w10, [x9, #0x11]
        0x39405129u, // 0x2c: ldrb w9, [x9, #0x14]
        0x2a0a0129u, // 0x30: orr w9, w9, w10
        0x35000069u, // 0x34: cbnz w9, 0x40
        0xb9402100u, // 0x38: ldr w0, [x8, #0x20]
        0xd65f03c0u, // 0x3c: ret
        0xf9401510u, // 0x40: ldr x16, [x8, #0x28]
        0xd61f0200u, // 0x44: br x16
    };
    auto* code = static_cast<uint8_t*>(page);
    std::memcpy(code, kCode, sizeof(kCode));
    g.state = reinterpret_cast<StubState*>(code + 0x100);
    const uint64_t state_addr = reinterpret_cast<uint64_t>(g.state);
    std::memcpy(code + 0x48, &state_addr, sizeof(state_addr));

    g.slot = reinterpret_cast<uint64_t*>(base + kGotGetScreenWidth);
    g.original = *g.slot ? *g.slot : image_game.find_symbol("_ZN7Display14GetScreenWidthEv");
    g.stub = reinterpret_cast<uint64_t>(page);
    *g.state = StubState{
        base + 0x47e710ULL, 0x485460ULL - 0x47e710ULL, // CHud::Draw after the scopes .. CHud::DrawAfterFade
        base + 0x358c84ULL, 0x35bfa0ULL - 0x358c84ULL, // CRadar's drawing functions
        0, 0, g.original, frontend,
    };
    cpu.invalidate_cache(g.stub, 0x1000);
}

void apply(uint32_t guest_width, uint32_t guest_height) {
    if (!g.state || guest_width == 0 || guest_height == 0) return;
    const float aspect = static_cast<float>(guest_width) / static_cast<float>(guest_height);
    g.state->width = static_cast<uint32_t>(std::lround(static_cast<float>(guest_height) * width_aspect(0, aspect)));
    write_slot(mode() == 0 ? g.stub : g.original);
}

} // namespace lcs::game::hud_layout
