#include "game/lcs_radar_smooth.h"

#include "game/fixed_rate_30hz.h"
#include "game/near_stub_page.h"
#include "graphics/render_bridge.h"

#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iostream>
#include <iterator>
#include <string>

namespace lcs::game {
namespace {

void patch_words(lcs::cpu::DynarmicCore& cpu, uint64_t va, uint32_t word) {
    auto* dst = reinterpret_cast<uint32_t*>(va);
#if defined(LCS_PLATFORM_WINDOWS) || defined(LCS_PLATFORM_LINUX)
    DWORD old_prot = 0;
    VirtualProtect(dst, sizeof(word), PAGE_EXECUTE_READWRITE, &old_prot);
    *dst = word;
    VirtualProtect(dst, sizeof(word), old_prot, &old_prot);
#else
    *dst = word;
#endif
    cpu.invalidate_cache(va, sizeof(word));
}

} // namespace

void install_radar_smooth(const lcs::cpu::ElfImage& image_game, lcs::cpu::DynarmicCore& cpu) {
    if (const char* e = std::getenv("LCS_RADAR_SMOOTH"); e && e[0] == '0') return;
    const uint64_t base = image_game.get_load_bias();

    // 1. Sprite2DVs.glsl ignores in_position.z: below -32000 it now means that x and y are in quarters of a pixel.
    {
        std::ifstream f("assets/ipad/Sprite2DVs.glsl", std::ios::binary);
        const std::string src{std::istreambuf_iterator<char>(f), {}};
        for (const char* need : {"float(in_position.x)", "float(in_position.y)", "fRatio * in_position.x)"}) {
            if (src.find(need) == std::string::npos) {
                std::cerr << "  [RadarSmooth] Sprite2DVs.glsl differs; the minimap keeps whole pixels.\n";
                return;
            }
        }
    }

    // 2. The map's tiles, CSprite2d::SetVertices(int, float*, float*, CRGBA), called by CRadar::DrawRadarSection alone.
    struct Word { uint64_t rva; uint32_t expected, replacement; };
    static constexpr Word kMap[] = {
        {0x4a4e8cULL, 0x1a89c14au, 0x128fac6au}, // csel w10, w10, w9, gt -> mov w10, #-32100 (the mark, in z)
        {0x4a4ed8ULL, 0x1e380011u, 0x1e18f811u}, // fcvtzs w17, s0        -> fcvtzs w17, s0, #2
        {0x4a4edcULL, 0x1e380020u, 0x1e18f820u}, // fcvtzs w0, s1         -> fcvtzs w0, s1, #2
        // The round mask under them, CSprite2d::SetMaskVertices, called by CRadar::DrawRadarMask alone: in whole pixels
        // the tiles stuck out of it by a line.
        {0x4a5028ULL, 0x1a89c14au, 0x128fac6au}, // csel w10, w10, w9, gt -> mov w10, #-32100
        {0x4a5060ULL, 0x1e38000eu, 0x1e18f80eu}, // fcvtzs w14, s0        -> fcvtzs w14, s0, #2
        {0x4a5064ULL, 0x1e38002fu, 0x1e18f82fu}, // fcvtzs w15, s1        -> fcvtzs w15, s1, #2
    };
    constexpr uint64_t kMaskDraw = 0x35cb40ULL, kSetShader = 0x4a27e0ULL, kDraw2D = 0x516a40ULL;

    // 3. Its icons: each drawing call goes through a stub that sets CSprite2d's scale to 4x and its z to the mark.
    struct Call { uint64_t rva, fn; bool rect; };
    constexpr uint64_t kDraw = 0x4a3c40ULL, kDrawCorners = 0x4a45f4ULL, kPolygon = 0x4a4c18ULL, kRect = 0x4a50a0ULL;
    static constexpr Call kIcons[] = {
        {0x359394ULL, kDraw, false},        // DrawRadarSprite
        {0x35af20ULL, kDraw, false},        // DrawYouAreHereSprite
        {0x35ad58ULL, kDrawCorners, false}, // DrawRotatingRadarSprite
        {0x358f24ULL, kPolygon, false},     // ShowRadarTraceWithHeight
        {0x359064ULL, kPolygon, false},
        {0x3590f8ULL, kPolygon, false},
        {0x3591a4ULL, kRect, true},
        {0x359218ULL, kRect, true},
        {0x35bda8ULL, kRect, true},         // ShowRadarTrace
        {0x35bde8ULL, kRect, true},
    };
    auto word_at = [&](uint64_t rva) { return *reinterpret_cast<const uint32_t*>(base + rva); };
    for (const auto& w : kMap) {
        if (word_at(w.rva) != w.expected) {
            std::cerr << "  [RadarSmooth] CSprite2d's vertices differ; the minimap keeps whole pixels.\n";
            return;
        }
    }
    bool calls = (word_at(kMaskDraw) >> 26) == 0x25u; // bl
    for (const auto& c : kIcons) calls = calls && (word_at(c.rva) >> 26) == 0x25u;
    if (!calls) {
        std::cerr << "  [RadarSmooth] CRadar differs; the minimap keeps whole pixels.\n";
        return;
    }
    uint8_t* page = alloc_near_stub_page(base);
    if (!page) {
        std::cerr << "  [RadarSmooth] No page near libGame; the minimap keeps whole pixels.\n";
        return;
    }
    const uint64_t page_va = reinterpret_cast<uint64_t>(page);

    auto& bridge = lcs::graphics::RenderBridge::instance();
    const std::string scale = " * mix(1.0, 0.25, step(in_position.z, -32000.0)))";
    bridge.add_shader_source_rewrite("float(in_position.x)", "(in_position.x" + scale);
    bridge.add_shader_source_rewrite("float(in_position.y)", "(in_position.y" + scale);
    bridge.add_shader_source_rewrite("(fRatio * in_position.x)", "(fRatio * (in_position.x" + scale + ")");
    for (const auto& w : kMap) patch_words(cpu, base + w.rva, w.replacement);

    const uint64_t scale_x = *reinterpret_cast<const uint64_t*>(base + 0x7fc588ULL);
    const uint64_t scale_y = *reinterpret_cast<const uint64_t*>(base + 0x7fc598ULL);
    const uint64_t near_z = *reinterpret_cast<const uint64_t*>(base + 0x7fc590ULL);
    constexpr size_t kStubBytes = 0xb0;
    size_t slot = 0;
    for (const auto& c : kIcons) {
        uint32_t w[kStubBytes / 4] = {
            0xa9be7bfdu, // 0x00: stp  x29, x30, [sp, #-0x20]!
            0x58000429u, // 0x04: ldr  x9, =scale_x
            0x5800044bu, // 0x08: ldr  x11, =scale_y
            0x5800046du, // 0x0c: ldr  x13, =near_z
            0xbd400131u, // 0x10: ldr  s17, [x9]
            0xbd400172u, // 0x14: ldr  s18, [x11]
            0xbd4001b3u, // 0x18: ldr  s19, [x13]
            0x2d024bf1u, // 0x1c: stp  s17, s18, [sp, #0x10]
            0xbd001bf3u, // 0x20: str  s19, [sp, #0x18]
            0x7100005fu, // 0x24: cmp  w2, #0                 DrawRect(rect, colour, scaled): not scaled is 1.0
            0x1e2e1010u, // 0x28: fmov s16, #1.0
            0x1e301e31u, // 0x2c: fcsel s17, s17, s16, ne
            0x1e301e52u, // 0x30: fcsel s18, s18, s16, ne
            0x52800022u, // 0x34: mov  w2, #1
            0x1e221010u, // 0x38: fmov s16, #4.0
            0x1e300a31u, // 0x3c: fmul s17, s17, s16
            0x1e300a52u, // 0x40: fmul s18, s18, s16
            0x1c000333u, // 0x44: ldr  s19, =-32100.0
            0xbd000131u, // 0x48: str  s17, [x9]
            0xbd000172u, // 0x4c: str  s18, [x11]
            0xbd0001b3u, // 0x50: str  s19, [x13]
            0x58000270u, // 0x54: ldr  x16, =function
            0xd63f0200u, // 0x58: blr  x16
            0x58000169u, // 0x5c: ldr  x9, =scale_x
            0x5800018bu, // 0x60: ldr  x11, =scale_y
            0x580001adu, // 0x64: ldr  x13, =near_z
            0x2d424bf1u, // 0x68: ldp  s17, s18, [sp, #0x10]
            0xbd401bf3u, // 0x6c: ldr  s19, [sp, #0x18]
            0xbd000131u, // 0x70: str  s17, [x9]
            0xbd000172u, // 0x74: str  s18, [x11]
            0xbd0001b3u, // 0x78: str  s19, [x13]
            0xa8c27bfdu, // 0x7c: ldp  x29, x30, [sp], #0x20
            0xd65f03c0u, // 0x80: ret
            0xd503201fu, // 0x84: nop
        };
        if (!c.rect) {
            for (size_t i = 0x24 / 4; i <= 0x34 / 4; ++i) w[i] = 0xd503201fu;
        }
        const uint64_t lits[4] = {scale_x, scale_y, near_z, base + c.fn};
        std::memcpy(&w[0x88 / 4], lits, sizeof(lits));
        w[0xa8 / 4] = 0xc6fac800u; // -32100.0f
        const uint64_t stub_va = page_va + slot * kStubBytes;
        const auto b = encode_arm64_b(base + c.rva, stub_va);
        if (!b) continue;
        std::memcpy(reinterpret_cast<void*>(stub_va), w, sizeof(w));
        cpu.invalidate_cache(stub_va, sizeof(w));
        patch_words(cpu, base + c.rva, *b | 0x80000000u); // bl
        ++slot;
    }
    // The mask is drawn with whatever shader was left set: make it the 2D one, which knows the mark.
    {
        const uint32_t w[] = {
            0xa9bd7bfdu, // stp x29, x30, [sp, #-0x30]!
            0xa90107e0u, // stp x0, x1, [sp, #0x10]
            0xf90013e2u, // str x2, [sp, #0x20]
            0x580000f0u, // ldr x16, =SetSprite2DShader
            0xd63f0200u, // blr x16
            0xa94107e0u, // ldp x0, x1, [sp, #0x10]
            0xf94013e2u, // ldr x2, [sp, #0x20]
            0xa8c37bfdu, // ldp x29, x30, [sp], #0x30
            0x58000090u, // ldr x16, =Draw2DPrimitive
            0xd61f0200u, // br  x16
        };
        const uint64_t lits[2] = {base + kSetShader, base + kDraw2D};
        const uint64_t stub_va = page_va + std::size(kIcons) * kStubBytes;
        if (const auto b = encode_arm64_b(base + kMaskDraw, stub_va)) {
            std::memcpy(reinterpret_cast<void*>(stub_va), w, sizeof(w));
            std::memcpy(reinterpret_cast<void*>(stub_va + sizeof(w)), lits, sizeof(lits));
            cpu.invalidate_cache(stub_va, sizeof(w) + sizeof(lits));
            patch_words(cpu, base + kMaskDraw, *b | 0x80000000u);
        }
    }
    std::cout << "  - Minimap drawn in quarters of a pixel (tiles, " << slot << "/" << std::size(kIcons) << " icon calls).\n";
}

} // namespace lcs::game
