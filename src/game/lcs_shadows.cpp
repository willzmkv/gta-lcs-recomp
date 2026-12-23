#include "game/lcs_shadows.h"

#include "cpu/dynarmic_core.h"
#include "cpu/elf_loader.h"
#include "graphics/render_bridge.h"
#include "settings/settings.h"

#include <algorithm>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <iostream>
#include <string>

#if defined(LCS_PLATFORM_WINDOWS)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#else
#include "core/win32_compat.h"
#endif

namespace lcs::game {

namespace {

// CDynamicShadows::Initialise builds the shadow render texture size from 1024.0f
// (`mov w8, #0x44800000`) at these four places (width and height, two code paths each).
constexpr uint64_t kShadowSizeInsnRvas[] = {0x5600e8ULL, 0x5600fcULL, 0x560114ULL, 0x560128ULL};
constexpr uint32_t kMovW8Float1024 = 0x52a89008u;  // mov w8, #0x44800000 (1024.0f)
uint8_t* g_pref_dynamic_shadows = nullptr;  // CMenuManager::m_PrefsDynamicShadows

// mov w8, #<hi16 of the float>, lsl #16
uint32_t mov_w8_float(float value) {
    uint32_t bits = 0;
    std::memcpy(&bits, &value, sizeof(bits));
    return 0x52a00008u | (((bits >> 16) & 0xffffu) << 5);
}

} // namespace

void install_shadow_quality(const lcs::cpu::ElfImage& image_game, lcs::cpu::DynarmicCore& cpu) {
    if (const uint64_t pref = image_game.find_symbol("_ZN12CMenuManager21m_PrefsDynamicShadowsE")) {
        g_pref_dynamic_shadows = reinterpret_cast<uint8_t*>(pref);
    }
    int res = 4096;
    if (const char* e = std::getenv("LCS_SHADOW_RES"); e && *e) res = std::atoi(e);
    // Powers of two only: the map size must survive the hi16-only float encoding.
    if (res != 1024 && res != 2048 && res != 4096 && res != 8192) res = 4096;
    if (res == 1024) return;

    const uint64_t lb = image_game.get_load_bias();
    for (uint64_t rva : kShadowSizeInsnRvas) {
        if (*reinterpret_cast<const uint32_t*>(lb + rva) != kMovW8Float1024) {
            std::cerr << "  [WARN] CDynamicShadows::Initialise layout differs; shadow map stays 1024.\n";
            return;
        }
    }
    const uint32_t insn = mov_w8_float(static_cast<float>(res));
    for (uint64_t rva : kShadowSizeInsnRvas) {
        auto* dst = reinterpret_cast<uint32_t*>(lb + rva);
#if defined(LCS_PLATFORM_WINDOWS) || defined(LCS_PLATFORM_LINUX)
        DWORD old_prot = 0;
        VirtualProtect(dst, sizeof(uint32_t), PAGE_EXECUTE_READWRITE, &old_prot);
        *dst = insn;
        VirtualProtect(dst, sizeof(uint32_t), old_prot, &old_prot);
#else
        *dst = insn;
#endif
        cpu.invalidate_cache(lb + rva, sizeof(uint32_t));
    }

    // WorldPs.glsl (_USEPOISSON): four taps at +-1 texel of the 1024 map. Two texels of the new map.
    lcs::graphics::RenderBridge::instance().add_shader_source_rewrite(
        "float pixelSize = 1.0 / 1024.0;",
        "float pixelSize = 1.0 / " + std::to_string(res / 2) + ".0;");
    std::cout << "  - Dynamic shadow map " << res << "x" << res << " (was 1024x1024).\n";
}

void sync_dynamic_shadows_setting() {
    if (!g_pref_dynamic_shadows) return;
    const uint8_t want = lcs::settings::get().ipad_shadows ? 1 : 0;
    if (*g_pref_dynamic_shadows != want) *g_pref_dynamic_shadows = want;
}

} // namespace lcs::game
