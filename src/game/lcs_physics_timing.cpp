#include "game/lcs_physics_timing.h"
#include "game/fixed_rate_30hz.h"

#include "cpu/dynarmic_core.h"
#include "cpu/elf_loader.h"
#include "cpu/callbacks.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <chrono>
#include <cstring>
#include <initializer_list>
#include <iostream>
#include <vector>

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

constexpr float kPs2TimeStep = 50.0f / 30.0f; // 1.66667 in RW 1/50s time-step units

constexpr uint64_t kGotTimeStepRva        = 0x7f91e8ULL; // CTimer::ms_fTimeStep*
constexpr uint64_t kGotHandlingMgrPtrRva  = 0x7f9340ULL; // pmod_HandlingManager (CHandlingDataMgr**)
constexpr uint64_t kGotApplyTurnForceRva  = 0x803140ULL; // CPhysical::ApplyTurnForce(float...)
constexpr uint64_t kGotProcessWheelRva    = 0x807328ULL; // CVehicle::ProcessWheel
constexpr uint64_t kGotProcessBikeWheelRva= 0x807380ULL; // CVehicle::ProcessBikeWheel

// Return addresses (RVA) of per-frame ApplyTurnForce calls lacking CTimer::ms_fTimeStep scaling:
constexpr uint64_t kRaBikeWobble   = 0x4deab8ULL; // CBike::ProcessControl brake wobble (0.007*sin*turnMass)

// Exact locked-brake instructions where unclamped s1 = -fwd_speed / step overwrote longitudinal impulse:
constexpr uint64_t kWheelLockPatchRva = 0x4f770cULL;
constexpr uint64_t kWheelLockRetRva   = 0x4f7750ULL;
constexpr uint64_t kBikeLockPatchRva  = 0x4f7db8ULL;
constexpr uint64_t kBikeLockRetRva    = 0x4f7dfcULL;

inline uint32_t ldr_x_rel(uint8_t rt, size_t cur_off, size_t lit_off) {
    const int32_t imm = static_cast<int32_t>(lit_off - cur_off) >> 2;
    return 0x58000000u | ((static_cast<uint32_t>(imm) & 0x7ffffu) << 5) | (rt & 0x1fu);
}

void patch_bytes(lcs::cpu::DynarmicCore& cpu, uint64_t guest_va, const void* src, size_t sz) {
#if defined(LCS_PLATFORM_WINDOWS) || defined(LCS_PLATFORM_LINUX)
    DWORD old_prot = 0;
    auto* dst = reinterpret_cast<void*>(guest_va);
    VirtualProtect(dst, sz, PAGE_EXECUTE_READWRITE, &old_prot);
    std::memcpy(dst, src, sz);
    VirtualProtect(dst, sz, old_prot, &old_prot);
#else
    std::memcpy(reinterpret_cast<void*>(guest_va), src, sz);
#endif
    cpu.invalidate_cache(guest_va, sz);
}

// A zeroed RWX page for code stubs; they jump back with absolute branches, so it can live anywhere.
uint8_t* alloc_stub_page() {
#if defined(LCS_PLATFORM_WINDOWS) || defined(LCS_PLATFORM_LINUX)
    auto* page = static_cast<uint8_t*>(VirtualAlloc(nullptr, 0x1000, MEM_RESERVE | MEM_COMMIT, PAGE_EXECUTE_READWRITE));
#else
    auto* page = static_cast<uint8_t*>(std::aligned_alloc(4096, 0x1000));
#endif
    if (page) std::memset(page, 0, 0x1000);
    return page;
}

uint64_t patch_got(lcs::cpu::DynarmicCore& cpu, uint64_t load_bias, uint64_t got_rva, uint64_t new_target,
                   const lcs::cpu::ElfImage& image, const char* sym) {
    const uint64_t slot_va = load_bias + got_rva;
    uint64_t orig = *reinterpret_cast<const uint64_t*>(slot_va);
    if (!orig && sym) orig = image.find_symbol(sym);
    patch_bytes(cpu, slot_va, &new_target, sizeof(uint64_t));
    return orig;
}

float compute_frame_scale(uint64_t timestep_ptr_va) {
    if (!timestep_ptr_va) return 1.0f;
    const auto* ts_ptr = reinterpret_cast<const float* const*>(timestep_ptr_va);
    if (!ts_ptr || !*ts_ptr) return 1.0f;
    const float step = **ts_ptr;
    if (step > 0.0f && step < kPs2TimeStep) {
        return std::clamp(step / kPs2TimeStep, 0.02f, 1.0f);
    }
    return 1.0f;
}

} // namespace

namespace {
volatile uint32_t* g_scrollbar_tick = nullptr;
const float* g_cloud_rotation = nullptr;     // CClouds::CloudRotation (LCS_DIAG_CLOUDS)
const uint32_t* g_individual_rotation = nullptr;
const float* g_wind = nullptr;
const uint8_t* g_pads = nullptr;             // CPad Pads[]: horn history ring at +0xa6, index at +0xae
const uint32_t* g_time_ms = nullptr;         // CTimer::m_snTimeInMilliseconds

// Shared 30 Hz tick word read by per-site ARM64 stubs:
// bit 31 = is_30hz_tick, bits 0..30 = 30 Hz counter T.
alignas(8) uint32_t g_tick_word_30hz = 0;

// Allocates a 4 KB RWX page within +-128 MB of near_va so single-instruction ARM64 `b` works.
uint8_t* alloc_near_stub_page(uint64_t near_va) {
#if defined(LCS_PLATFORM_WINDOWS) || defined(LCS_PLATFORM_LINUX)
    auto try_alloc = [](uint64_t addr) -> uint8_t* {
        void* p = VirtualAlloc(reinterpret_cast<void*>(addr), 0x1000,
                               MEM_RESERVE | MEM_COMMIT, PAGE_EXECUTE_READWRITE);
        if (!p) return nullptr;
        if (reinterpret_cast<uint64_t>(p) != addr) {  // Linux: a taken address gives a page elsewhere, out of `b`'s reach
            VirtualFree(p, 0, MEM_RELEASE);
            return nullptr;
        }
        std::memset(p, 0, 0x1000);
        return static_cast<uint8_t*>(p);
    };
    const uint64_t base_aligned = (near_va + 0x1000000ULL) & ~0xffffULL;
    for (uint64_t off = 0; off < 0x6000000ULL; off += 0x10000ULL) {
        if (auto* p = try_alloc(base_aligned + off)) return p;
    }
    for (uint64_t off = 0x1000000ULL; off < 0x7000000ULL; off += 0x10000ULL) {
        if (near_va <= off) break;
        if (auto* p = try_alloc((near_va - off) & ~0xffffULL)) return p;
    }
    return nullptr;
#else
    (void)near_va;
    return nullptr;
#endif
}

// Horn button on a siren vehicle (CAutomobile::ProcessControl): the game decides from an
// 8-frame horn history (released within 7 frames = toggle the siren, held 8 frames = horn), so
// at 144 FPS a tap had to be shorter than ~49 ms. Same decision on the game clock, 7 frames at
// 30 FPS = 233 ms. Returns 0 = no horn, 1 = horn, 2 = toggle the siren.
uint64_t siren_horn_decision() {
    constexpr uint32_t kTapMs = 233;
    static bool s_down = false;
    static uint32_t s_press_ms = 0;
    const bool down = g_pads[0xa6 + (g_pads[0xae] & 7)] != 0;
    const uint32_t now = *g_time_ms;
    uint64_t result = 0;
    if (down) {
        if (!s_down) s_press_ms = now;
        result = (now - s_press_ms >= kTapMs) ? 1 : 0;
    } else if (s_down) {
        result = (now - s_press_ms < kTapMs) ? 2 : 0;
    }
    s_down = down;
    return result;
}
} // namespace

void tick_fixed_rate_effects() {
    using Clock = std::chrono::steady_clock;
    // LCS_DIAG_CLOUDS=1: cloud rotation rates per second (frame-rate independent when the
    // IndividualRotation rate is 3000 * (Wind * 0.5 + 0.18) at any fps).
    static const bool s_diag_clouds = std::getenv("LCS_DIAG_CLOUDS") != nullptr;
    if (s_diag_clouds && g_cloud_rotation && g_individual_rotation && g_wind) {
        static Clock::time_point s_t0 = Clock::now();
        static float s_rot0 = *g_cloud_rotation;
        static uint32_t s_ind0 = *g_individual_rotation;
        static int s_frames = 0;
        ++s_frames;
        const double dt = std::chrono::duration<double>(Clock::now() - s_t0).count();
        if (dt >= 2.0) {
            const uint32_t ind = *g_individual_rotation;
            std::printf("  [Clouds] fps %.0f wind %.3f CloudRotation/s %.5f IndividualRotation/s %.0f (expected %.0f)\n",
                        s_frames / dt, *g_wind, (*g_cloud_rotation - s_rot0) / dt,
                        static_cast<double>(static_cast<uint16_t>(ind - s_ind0)) / dt,
                        3000.0 * (*g_wind * 0.5 + 0.18));
            std::fflush(stdout);
            s_t0 = Clock::now();
            s_rot0 = *g_cloud_rotation;
            s_ind0 = ind;
            s_frames = 0;
        }
    }
    // Advance the shared 30 Hz clock word (bit 31 = tick, bits 0..30 = counter) and CScrollBar tick.
    {
        static FixedRate30HzClock s_clock30;
        static Clock::time_point s_prev = Clock::now();
        const auto now = Clock::now();
        const int64_t dt_us = std::chrono::duration_cast<std::chrono::microseconds>(now - s_prev).count();
        s_prev = now;
        const uint32_t word = s_clock30.step(dt_us);
        g_tick_word_30hz = word;
        if (g_scrollbar_tick) {
            *g_scrollbar_tick = (word & kTickBit30Hz) ? 1u : 0u;
        }
    }
}

void install_physics_timing_hooks(const lcs::cpu::ElfImage& image_game, lcs::cpu::DynarmicCore& cpu) {
    static const bool s_enabled = [] {
        const char* env = std::getenv("LCS_PHYSICS_TIMESTEP");
        return !(env && env[0] == '0');
    }();
    if (!s_enabled) {
        std::cout << "  [PhysicsTiming] Disabled via LCS_PHYSICS_TIMESTEP=0.\n";
        return;
    }

#if defined(LCS_PLATFORM_WINDOWS) || defined(LCS_PLATFORM_LINUX)
    void* page = VirtualAlloc(nullptr, 0x2000, MEM_RESERVE | MEM_COMMIT, PAGE_EXECUTE_READWRITE);
    if (!page) {
        std::cerr << "  [WARN] Failed to allocate physics timing RWX hook page.\n";
        return;
    }
    auto* base = reinterpret_cast<uint8_t*>(page);
    std::memset(base, 0, 0x2000);
    const uint64_t base_addr = reinterpret_cast<uint64_t>(base);
    size_t cursor = 0;

    const uint64_t load_bias = image_game.get_load_bias();
    const uint64_t ts_ptr_va = load_bias + kGotTimeStepRva;
    const uint64_t handling_ptr_va = load_bias + kGotHandlingMgrPtrRva;

    auto& hle = lcs::cpu::HLEManager::instance();

    // Scratch state for rolling resistance save/restore across ProcessWheel / ProcessBikeWheel
    struct RollResState {
        float saved_val;
        uint32_t active;
        float steer_lim_car;
        float straight_lim_car;
        float handbrake_lim_car;
        float steer_thresh;
        float bike_lim;
        float bike_handbrake_grip;
    };
    const uint64_t phys_state_va = base_addr + 0x1e00ULL;
    auto* phys_state = reinterpret_cast<RollResState*>(base + 0x1e00ULL);
    phys_state->saved_val = 0.0f;
    phys_state->active = 0;
    phys_state->steer_lim_car = 0.80f;     // Front & Square footbraking cornering cap (78% lateral steering retained!)
    phys_state->straight_lim_car = 1.00f;  // Straight-line max braking = 100% traction
    phys_state->handbrake_lim_car = 1.28f; // Rear R1 handbrake drift allows breaking traction smoothly
    phys_state->steer_thresh = 0.005f;
    phys_state->bike_lim = 0.82f;          // Motorcycle wheel brake lock cap (prevents rear spinout/endo flip)
    phys_state->bike_handbrake_grip = 0.7f; // Of the rear tyre locked by the handbrake: the tail comes round before the bike stops
    if (const char* e = std::getenv("LCS_PHYS_BIKE_HANDBRAKE")) phys_state->bike_handbrake_grip = static_cast<float>(std::atof(e));

    // Each fix below can be turned off on its own (=0) to A/B it in the rig.
    auto fix_on = [](const char* name) { const char* e = std::getenv(name); return !(e && e[0] == '0'); };

    // 1. ApplyTurnForce(this [x0], fx [s0], fy [s1], fz [s2], px [s3], py [s4], pz [s5]) (LCS_PHYS_TURN)
    if (fix_on("LCS_PHYS_TURN")) {
        const uint64_t cb_va = hle.register_function("__phys_turn_scale",
            [load_bias, ts_ptr_va](const uint64_t* args) -> uint64_t {
                const uint64_t ra = args[0] - load_bias;
                float scale = 1.0f;
                // Only scale per-frame brake speed wobble (matching VCS Recomp);
                // keep Lean1/2 and Steer1/2 unscaled so bikes retain full upright & steering authority.
                if (ra == kRaBikeWobble) {
                    scale = compute_frame_scale(ts_ptr_va);
                }
                uint32_t bits = 0;
                std::memcpy(&bits, &scale, 4);
                return bits;
            });

        const uint64_t stub_va = base_addr + cursor;
        auto* code = reinterpret_cast<uint32_t*>(base + cursor);
        const uint64_t orig_atf = patch_got(
            cpu, load_bias, kGotApplyTurnForceRva, stub_va, image_game, "_ZN9CPhysical14ApplyTurnForceEffffff");

        // Save x0, x30 and d0..d5 across HLE call, scale s0..s2 by returned float bits in w0, tail-branch to orig.
        const uint32_t words[24] = {
            0xd10143ffu, // 0x00: sub sp, sp, #0x50
            0xa9007be0u, // 0x04: stp x0, x30, [sp, #0x00]
            0x6d0107e0u, // 0x08: stp d0, d1, [sp, #0x10]
            0x6d020fe2u, // 0x0c: stp d2, d3, [sp, #0x20]
            0x6d0317e4u, // 0x10: stp d4, d5, [sp, #0x30]
            0xaa1e03e0u, // 0x14: mov x0, x30
            ldr_x_rel(16, 0x18, 0x68),
            0xd63f0200u, // 0x1c: blr x16 (__phys_turn_scale)
            0x1e270010u, // 0x20: fmov s16, w0 (caller-saved; never clobber callee-saved d8/s8 used by CBike!)
            0xa9407be0u, // 0x24: ldp x0, x30, [sp, #0x00]
            0x6d4107e0u, // 0x28: ldp d0, d1, [sp, #0x10]
            0x6d420fe2u, // 0x2c: ldp d2, d3, [sp, #0x20]
            0x6d4317e4u, // 0x30: ldp d4, d5, [sp, #0x30]
            0x910143ffu, // 0x34: add sp, sp, #0x50
            0x1e300800u, // 0x38: fmul s0, s0, s16
            0x1e300821u, // 0x3c: fmul s1, s1, s16
            0x1e300842u, // 0x40: fmul s2, s2, s16
            ldr_x_rel(16, 0x44, 0x60),
            0xd61f0200u, // 0x48: br x16 (orig_ApplyTurnForce)
            0xd503201fu, // 0x4c: nop
            0xd503201fu, // 0x50: nop
            0xd503201fu, // 0x54: nop
            0xd503201fu, // 0x58: nop
            0xd503201fu, // 0x5c: nop
        };
        std::memcpy(code, words, sizeof(words));
        auto* lits = reinterpret_cast<uint64_t*>(code + 24);
        lits[0] = orig_atf;
        lits[1] = cb_va;
        cursor += sizeof(words) + 16;
        cursor = (cursor + 15) & ~size_t(15);
    }

    // 2. Rolling resistance scaling wrapper for ProcessWheel (GOT 0x807328) & ProcessBikeWheel (GOT 0x807380)
    //    No instruction inside either function accesses GOT 0x7f9340 except rolling resistance ([*pmod_HandlingMgr + 4]).
    auto install_roll_wrapper = [&](uint64_t got_rva, const char* sym, const char* name_pre, const char* name_post) {
        const uint64_t pre_va = hle.register_function(name_pre,
            [ts_ptr_va, handling_ptr_va, phys_state](const uint64_t*) -> uint64_t {
                phys_state->active = 0;
                const float scale = compute_frame_scale(ts_ptr_va);
                if (scale < 0.999f) {
                    // GOT[0x7f9340] points to pmod_HandlingManager (float**), whose pointee +4 is fRollingResistance.
                    auto* const* p_mgr_ptr = reinterpret_cast<float* const* const*>(handling_ptr_va);
                    float* const* mgr_ptr = p_mgr_ptr ? *p_mgr_ptr : nullptr;
                    float* mgr_obj = (mgr_ptr && *mgr_ptr) ? *mgr_ptr : nullptr;
                    if (mgr_obj) {
                        phys_state->saved_val = mgr_obj[1];
                        mgr_obj[1] = phys_state->saved_val * scale;
                        phys_state->active = 1;
                    }
                }
                return 0;
            });
        const uint64_t post_va = hle.register_function(name_post,
            [handling_ptr_va, phys_state](const uint64_t*) -> uint64_t {
                if (phys_state->active) {
                    auto* const* p_mgr_ptr = reinterpret_cast<float* const* const*>(handling_ptr_va);
                    float* const* mgr_ptr = p_mgr_ptr ? *p_mgr_ptr : nullptr;
                    float* mgr_obj = (mgr_ptr && *mgr_ptr) ? *mgr_ptr : nullptr;
                    if (mgr_obj) {
                        mgr_obj[1] = phys_state->saved_val;
                    }
                    phys_state->active = 0;
                }
                return 0;
            });

        const uint64_t stub_va = base_addr + cursor;
        auto* code = reinterpret_cast<uint32_t*>(base + cursor);
        const uint64_t orig_fn = patch_got(cpu, load_bias, got_rva, stub_va, image_game, sym);

        // Clean frame layout: sub sp, sp, #0xd0 (stack args from caller sit at [sp+0xd0 .. sp+0xe8])
        const uint32_t wrap_words[40] = {
            0xd10343ffu, // 0x00: sub sp, sp, #0xd0
            0xa9027bfdu, // 0x04: stp x29, x30, [sp, #0x20]
            0xa90307e0u, // 0x08: stp x0, x1, [sp, #0x30]
            0xa9040fe2u, // 0x0c: stp x2, x3, [sp, #0x40]
            0xa90517e4u, // 0x10: stp x4, x5, [sp, #0x50]
            0xa9061fe6u, // 0x14: stp x6, x7, [sp, #0x60]
            0x6d0707e0u, // 0x18: stp d0, d1, [sp, #0x70]
            0x6d080fe2u, // 0x1c: stp d2, d3, [sp, #0x80]
            0x6d0917e4u, // 0x20: stp d4, d5, [sp, #0x90]
            0x6d0a1fe6u, // 0x24: stp d6, d7, [sp, #0xa0]
            0xa94d2feau, // 0x28: ldp x10, x11, [sp, #0xd0] (copy 32 bytes stack args to [sp, #0])
            0xa94e37ecu, // 0x2c: ldp x12, x13, [sp, #0xe0]
            0xa9002feau, // 0x30: stp x10, x11, [sp, #0x00]
            0xa90137ecu, // 0x34: stp x12, x13, [sp, #0x10]
            ldr_x_rel(16, 0x38, 0xa8), // pre_va
            0xd63f0200u, // 0x3c: blr x16
            0xa94307e0u, // 0x40: ldp x0, x1, [sp, #0x30]
            0xa9440fe2u, // 0x44: ldp x2, x3, [sp, #0x40]
            0xa94517e4u, // 0x48: ldp x4, x5, [sp, #0x50]
            0xa9461fe6u, // 0x4c: ldp x6, x7, [sp, #0x60]
            0x6d4707e0u, // 0x50: ldp d0, d1, [sp, #0x70]
            0x6d480fe2u, // 0x54: ldp d2, d3, [sp, #0x80]
            0x6d4917e4u, // 0x58: ldp d4, d5, [sp, #0x90]
            0x6d4a1fe6u, // 0x5c: ldp d6, d7, [sp, #0xa0]
            ldr_x_rel(16, 0x60, 0xa0), // orig_fn
            0xd63f0200u, // 0x64: blr x16
            ldr_x_rel(16, 0x68, 0xb0), // post_va
            0xd63f0200u, // 0x6c: blr x16
            0xa9427bfdu, // 0x70: ldp x29, x30, [sp, #0x20]
            0x910343ffu, // 0x74: add sp, sp, #0xd0
            0xd65f03c0u, // 0x78: ret
            0xd503201fu, // 0x7c..0x9c padding
            0xd503201fu, 0xd503201fu, 0xd503201fu, 0xd503201fu,
            0xd503201fu, 0xd503201fu, 0xd503201fu, 0xd503201fu,
        };
        std::memcpy(code, wrap_words, sizeof(wrap_words));
        auto* lits = reinterpret_cast<uint64_t*>(code + 40);
        lits[0] = orig_fn;
        lits[1] = pre_va;
        lits[2] = post_va;
        cursor += sizeof(wrap_words) + 24;
        cursor = (cursor + 15) & ~size_t(15);
    };

    if (fix_on("LCS_PHYS_ROLL")) install_roll_wrapper(kGotProcessWheelRva,
                         "_ZN8CVehicle12ProcessWheelER7CVectorS1_S1_S1_ifffcPfP11tWheelStatet",
                         "__phys_car_wheel_pre", "__phys_car_wheel_post");
    if (fix_on("LCS_PHYS_ROLL")) install_roll_wrapper(kGotProcessBikeWheelRva,
                         "_ZN8CVehicle16ProcessBikeWheelER7CVectorS1_S1_S1_iffffcPfP11tWheelState17eBikeWheelSpecialt",
                         "__phys_bike_wheel_pre", "__phys_bike_wheel_post");

    // 3. Locked-wheel longitudinal brake clamp in CVehicle::ProcessWheel (0x4f770c):
    //    Replaces unclamped `s16 = s1 (-fwd_speed / step)` with `clamp(s1, -lim, +lim)` so steering under Square
    //    retains lateral grip while straight-line braking and R1 handbrake drift remain full strength.
    //    (LCS_PHYS_WHEEL_LOCK)
    if (fix_on("LCS_PHYS_WHEEL_LOCK")) {
        const uint64_t patch_va = load_bias + kWheelLockPatchRva;
        static constexpr uint32_t kExpected[4] = {0x1e204160u, 0x1e204030u, 0x52800068u, 0xb9000388u};
        uint32_t actual[4]{};
        std::memcpy(actual, reinterpret_cast<const void*>(patch_va), sizeof(actual));
        if (std::memcmp(actual, kExpected, sizeof(kExpected)) == 0) {
            const uint64_t stub_va = base_addr + cursor;
            auto* code = reinterpret_cast<uint32_t*>(base + cursor);
            // Only a driven car gets the clamp. Without a driver (parked or abandoned) the wheels keep
            // the game's unclamped locked-wheel impulse: the clamp let parked cars slide when a ped ran
            // into them (cruise rig, Kuruma pushed 3.6 m at 30 fps vs 0.04 m with the game's impulse).
            // Re-checked branch offsets explicitly:
            const uint32_t car_words[28] = {
                0x1e204160u, // 0x00: fmov s0, s11
                0x52800068u, // 0x04: mov w8, #3
                0xb9000388u, // 0x08: str w8, [x28]
                0xf9412688u, // 0x0c: ldr x8, [x20, #0x248] (m_pDriver)
                0xb5000068u, // 0x10: cbnz x8, +0x0c (0x1c)
                0x1e204030u, // 0x14: fmov s16, s1 (the game's impulse)
                0x14000014u, // 0x18: b +0x50 (0x68)
                ldr_x_rel(9, 0x1c, 0x70), // 0x1c: ldr x9, =phys_state_va
                0x394b3688u, // 0x20: ldrb w8, [x20, #0x2cd]
                0x362800a8u, // 0x24: tbz w8, #5, +0x14 (0x38 not handbrake)
                0x36000097u, // 0x28: tbz w23, #0, +0x10 (0x38 front wheel)
                0xbd401123u, // 0x2c: ldr s3, [x9, #0x10] (handbrake_lim_car = 1.28f)
                0x14000009u, // 0x30: b +0x24 (0x54)
                0xd503201fu, // 0x34: nop
                0xbd42c282u, // 0x38: ldr s2, [x20, #0x2c0] (m_fSteerAngle)
                0x1e20c042u, // 0x3c: fabs s2, s2
                0xbd401523u, // 0x40: ldr s3, [x9, #0x14] (steer_thresh = 0.005f)
                0x1e232040u, // 0x44: fcmp s2, s3
                0xbd400d22u, // 0x48: ldr s2, [x9, #0x0c] (straight = 1.00f)
                0xbd400923u, // 0x4c: ldr s3, [x9, #0x08] (steer = 0.80f)
                0x1e22cc63u, // 0x50: fcsel s3, s3, s2, gt
                0x1e290863u, // 0x54: fmul s3, s3, s9 (cap = factor * s9)
                0x1e235902u, // 0x58: fmin s2, s8, s3 (lim = min(s8, cap))
                0x1e214043u, // 0x5c: fneg s3, s2
                0x1e225830u, // 0x60: fmin s16, s1, s2
                0x1e234a10u, // 0x64: fmax s16, s16, s3
                ldr_x_rel(16, 0x68, 0x78),
                0xd61f0200u, // 0x6c: br x16 -> kWheelLockRetRva
            };
            std::memcpy(code, car_words, sizeof(car_words));
            auto* lits = reinterpret_cast<uint64_t*>(code + 28);
            lits[0] = phys_state_va;
            lits[1] = load_bias + kWheelLockRetRva;
            cursor += sizeof(car_words) + 16;
            cursor = (cursor + 15) & ~size_t(15);

            struct { uint32_t ldr_x16, br_x16; uint64_t target; } detour{0x58000050u, 0xd61f0200u, stub_va};
            patch_bytes(cpu, patch_va, &detour, sizeof(detour));
        } else {
            std::cerr << "  [WARN] ProcessWheel lock signature mismatch; car braking grip patch skipped.\n";
        }
    }

    // 5. Sideways grip in CVehicle::ProcessWheel (LCS_PHYS_LATERAL): `right = -contactSpeedRight /
    //    wheelsOnGround` (+0x4f755c) cancels the whole sideways speed at the contact every frame, but the
    //    adhesion it is checked against is scaled by the timestep (s9 = timestep * adhesion, +0x4f74b4).
    //    Above 30 fps the needed impulse stays the same while the adhesion shrinks, so the tyres went
    //    past it in every turn: WHEEL_STATE_SKIDDING (tyre smoke), fTractionLoss, a stiff wide turn and
    //    longer braking. re3 flags the same line (FIX_BUGS: right *= GetTimeStepFix()); here `right` is
    //    scaled by min(1, timestep / 1.667), unchanged at 30 fps and below.
    if (fix_on("LCS_PHYS_LATERAL")) {
        constexpr uint64_t kSiteRva = 0x4f755cULL, kContRva = 0x4f756cULL, kNeRva = 0x4f75a8ULL;
        // fdiv s11, s0, s1; and w9, w9, #0xffff; cmp w9, #1; b.ne +0x40 (0x4f75a8)
        static constexpr uint32_t kExpected[4] = {0x1e21180bu, 0x12003d29u, 0x7100053fu, 0x54000201u};
        const uint64_t ts_va = image_game.find_symbol("_ZN6CTimer12ms_fTimeStepE");
        uint8_t* page = (ts_va && std::memcmp(reinterpret_cast<const void*>(load_bias + kSiteRva), kExpected, sizeof(kExpected)) == 0)
                            ? alloc_stub_page() : nullptr;
        if (!page) {
            std::cerr << "  [PhysicsTiming] ProcessWheel sideways grip layout differs; left alone.\n";
        } else {
            static constexpr uint32_t kStub[16] = {
                0x1e21180bu, // 0x00: fdiv  s11, s0, s1        right (s0 / s1 are dead after this)
                0x580001f0u, // 0x04: ldr   x16, =ms_fTimeStep (0x40)
                0xbd400200u, // 0x08: ldr   s0, [x16]
                0x1c000261u, // 0x0c: ldr   s1, 0.6f (0x58)
                0x1e210800u, // 0x10: fmul  s0, s0, s1          timestep / 1.667
                0x1e2e1001u, // 0x14: fmov  s1, #1.0
                0x1e215800u, // 0x18: fmin  s0, s0, s1
                0x1e20096bu, // 0x1c: fmul  s11, s11, s0
                0x12003d29u, // 0x20: and   w9, w9, #0xffff     (the replaced instructions)
                0x7100053fu, // 0x24: cmp   w9, #1
                0x54000081u, // 0x28: b.ne  0x38
                0x580000f0u, // 0x2c: ldr   x16, =+0x4f756c (0x48)
                0xd61f0200u, // 0x30: br    x16
                0xd503201fu, // 0x34: nop
                0x580000d0u, // 0x38: ldr   x16, =+0x4f75a8 (0x50)
                0xd61f0200u, // 0x3c: br    x16
            };
            std::memcpy(page, kStub, sizeof(kStub));
            const uint64_t lits[3] = {ts_va, load_bias + kContRva, load_bias + kNeRva};
            std::memcpy(page + 0x40, lits, sizeof(lits));
            const float inv_step = 0.6f;
            std::memcpy(page + 0x58, &inv_step, sizeof(inv_step));
            const uint64_t page_va = reinterpret_cast<uint64_t>(page);
            cpu.invalidate_cache(page_va, 0x60);
            struct { uint32_t ldr_x16, br_x16; uint64_t target; } detour{0x58000050u, 0xd61f0200u, page_va};
            patch_bytes(cpu, load_bias + kSiteRva, &detour, sizeof(detour));
            std::cout << "  - Applied frame-rate independent sideways tyre grip (ProcessWheel).\n";
        }
    }

    // 6. Steering response (LCS_PHYS_STEER): CAutomobile::ProcessControlInputs eases the steer input
    //    towards the stick with `input += (stick - input) * 0.2 * timestep` (+0x4d62d0), and
    //    CBike::ProcessControlInputs does the same for steering (+0x4e262c) and lean (+0x4e2664).
    //    Stepped at 120 fps this approaches the stick more slowly than at 30 fps (64% vs 70% after
    //    0.1 s; the steer angle is input squared), so cars turned in late and stiff. The factor is now
    //    1 - (1 - 0.2 * 1.667)^(timestep / 1.667): every frame rate follows the 30 fps curve.
    if (fix_on("LCS_PHYS_STEER")) {
        const uint64_t rate_cb = hle.register_function("__phys_steer_rate", [](const uint64_t* args) -> uint64_t {
            float ts = 0.0f;
            const uint32_t in = static_cast<uint32_t>(args[0]);
            std::memcpy(&ts, &in, sizeof(ts));
            float k = 0.2f * ts;
            if (ts > 0.0f && ts < kPs2TimeStep) k = 1.0f - std::pow(1.0f - 0.2f * kPs2TimeStep, ts / kPs2TimeStep);
            uint32_t out = 0;
            std::memcpy(&out, &k, sizeof(out));
            return out;
        });
        // pre: replaced instructions that run first; ts_in_x8: the timestep is still at [x8] (car), else
        // already in s2 (bike); post: the fmadd with the new factor plus the replaced instruction after it.
        auto install_steer_ramp = [&](uint64_t site_rva, uint64_t ret_rva, const uint32_t (&expected)[4],
                                      std::initializer_list<uint32_t> pre, bool ts_in_x8, uint32_t after) {
            if (std::memcmp(reinterpret_cast<const void*>(load_bias + site_rva), expected, sizeof(expected)) != 0) return false;
            uint8_t* page = alloc_stub_page();
            if (!page) return false;
            std::vector<uint32_t> w(pre);
            w.insert(w.end(), {
                0xd10103ffu, // sub  sp, sp, #0x40
                0xa9007be0u, // stp  x0, x30, [sp]       (w0 already holds the pad index for the next GetPad)
                0x6d0107e0u, // stp  d0, d1, [sp, #0x10] (stick - input, input)
                0xa90227e8u, // stp  x8, x9, [sp, #0x20]
            });
            if (ts_in_x8) w.push_back(0xbd400102u); // ldr s2, [x8]
            w.push_back(0x1e260040u);               // fmov w0, s2 (timestep)
            const size_t cb_ldr = w.size();
            w.push_back(0);                         // ldr x16, =__phys_steer_rate
            w.insert(w.end(), {
                0xd63f0200u, // blr  x16
                0x1e270002u, // fmov s2, w0 (factor)
                0x6d4107e0u, // ldp  d0, d1, [sp, #0x10]
                0xa94227e8u, // ldp  x8, x9, [sp, #0x20]
                0xa9407be0u, // ldp  x0, x30, [sp]
                0x910103ffu, // add  sp, sp, #0x40
                0x1f020400u, // fmadd s0, s0, s2, s1
                after,
            });
            const size_t ret_ldr = w.size();
            w.insert(w.end(), {0, 0xd61f0200u}); // ldr x16, =return; br x16
            const size_t lits = (w.size() * 4 + 7) & ~size_t(7);
            w[cb_ldr] = ldr_x_rel(16, cb_ldr * 4, lits);
            w[ret_ldr] = ldr_x_rel(16, ret_ldr * 4, lits + 8);
            std::memcpy(page, w.data(), w.size() * 4);
            const uint64_t targets[2] = {rate_cb, load_bias + ret_rva};
            std::memcpy(page + lits, targets, sizeof(targets));
            const uint64_t page_va = reinterpret_cast<uint64_t>(page);
            cpu.invalidate_cache(page_va, lits + sizeof(targets));
            struct { uint32_t ldr_x16, br_x16; uint64_t target; } detour{0x58000050u, 0xd61f0200u, page_va};
            patch_bytes(cpu, load_bias + site_rva, &detour, sizeof(detour));
            return true;
        };
        // fmul s0, s0, s2; ldr s2, [x8]; fmadd s0, s0, s2, s1; fmov s1, #-1.0
        static constexpr uint32_t kCarSite[4] = {0x1e220800u, 0xbd400102u, 0x1f020400u, 0x1e3e1001u};
        // fsub s0, s0, s1; fmul s0, s0, s10; fmadd s0, s0, s2, s1; fmaxnm s0, s0, s11
        static constexpr uint32_t kBikeSite[4] = {0x1e213800u, 0x1e2a0800u, 0x1f020400u, 0x1e2b6800u};
        const int done = install_steer_ramp(0x4d62d0ULL, 0x4d62e0ULL, kCarSite, {}, true, 0x1e3e1001u) +
                         install_steer_ramp(0x4e262cULL, 0x4e263cULL, kBikeSite, {0x1e213800u}, false, 0x1e2b6800u) +
                         install_steer_ramp(0x4e2664ULL, 0x4e2674ULL, kBikeSite, {0x1e213800u}, false, 0x1e2b6800u);
        if (done == 3) {
            std::cout << "  - Applied frame-rate independent steering response (cars, bikes).\n";
        } else {
            std::cerr << "  [PhysicsTiming] Steering response: " << done << "/3 sites matched.\n";
        }
    }

    // 7. Tyre smoke (LCS_PHYS_TYRE_SMOKE): CAutomobile::PreRender and CBike::PreRender add one
    //    particle 0x42 (tyre smoke, used nowhere else) per spinning/skidding/locked wheel on every
    //    rendered frame: 4x the smoke at 120 fps, a cloud on any hard turn. The AddParticle GOT slot
    //    goes through a stub that keeps type 0x42 with a chance of timestep / 1.667.
    if (fix_on("LCS_PHYS_TYRE_SMOKE")) {
        constexpr uint64_t kGotAddParticleRva = 0x802628ULL;
        if (uint8_t* page = alloc_stub_page()) {
            const uint64_t page_va = reinterpret_cast<uint64_t>(page);
            const uint64_t gate_cb = hle.register_function("__tyre_smoke_gate", [ts_ptr_va](const uint64_t*) -> uint64_t {
                static uint32_t s_rng = 0x9e3779b9u;
                s_rng ^= s_rng << 13; s_rng ^= s_rng >> 17; s_rng ^= s_rng << 5;
                return (static_cast<float>(s_rng & 0xffffffu) / 16777216.0f < compute_frame_scale(ts_ptr_va)) ? 0u : 1u;
            });
            static constexpr uint32_t kStub[26] = {
                0x7101081fu, // 0x00: cmp  w0, #0x42
                0x540002a1u, // 0x04: b.ne 0x58 (other particles: straight to AddParticle)
                0xd10183ffu, // 0x08: sub  sp, sp, #0x60
                0xa90007e0u, // 0x0c: stp  x0, x1, [sp]
                0xa9010fe2u, // 0x10: stp  x2, x3, [sp, #0x10]
                0xa90217e4u, // 0x14: stp  x4, x5, [sp, #0x20]
                0xa9031fe6u, // 0x18: stp  x6, x7, [sp, #0x30]
                0x6d0407e0u, // 0x1c: stp  d0, d1, [sp, #0x40]
                0xf9002bfeu, // 0x20: str  x30, [sp, #0x50]
                0xaa1e03e0u, // 0x24: mov  x0, x30
                0x58000210u, // 0x28: ldr  x16, =__tyre_smoke_gate (0x68)
                0xd63f0200u, // 0x2c: blr  x16
                0xaa0003e9u, // 0x30: mov  x9, x0 (1 = skip)
                0xa94007e0u, // 0x34: ldp  x0, x1, [sp]
                0xa9410fe2u, // 0x38: ldp  x2, x3, [sp, #0x10]
                0xa94217e4u, // 0x3c: ldp  x4, x5, [sp, #0x20]
                0xa9431fe6u, // 0x40: ldp  x6, x7, [sp, #0x30]
                0x6d4407e0u, // 0x44: ldp  d0, d1, [sp, #0x40]
                0xf9402bfeu, // 0x48: ldr  x30, [sp, #0x50]
                0x910183ffu, // 0x4c: add  sp, sp, #0x60
                0xb5000089u, // 0x50: cbnz x9, 0x60
                0xd503201fu, // 0x54: nop
                0x580000d0u, // 0x58: ldr  x16, =AddParticle (0x70)
                0xd61f0200u, // 0x5c: br   x16
                0xaa1f03e0u, // 0x60: mov  x0, xzr (no particle; the PreRender callers ignore it)
                0xd65f03c0u, // 0x64: ret
            };
            std::memcpy(page, kStub, sizeof(kStub));
            // Code first, then the GOT slot, then the original's address the slot held.
            const uint64_t orig = patch_got(cpu, load_bias, kGotAddParticleRva, page_va, image_game,
                                            "_ZN9CParticle11AddParticleE13tParticleTypeRK7CVectorS3_P7CEntityfiiii");
            const uint64_t lits[2] = {gate_cb, orig};
            std::memcpy(page + 0x68, lits, sizeof(lits));
            cpu.invalidate_cache(page_va, 0x78);
            std::cout << "  - Applied frame-rate independent tyre smoke.\n";
        }
    }

    // 8. Spin damping (LCS_PHYS_TURN_DAMP): for anything whose air resistance is below 0.1 (every
    //    vehicle) the move speed is scaled by a timestep power but the turn speed by a flat 0.99 every
    //    frame: 0.74 a second at 30 fps, 0.30 at 120 fps, so cars resisted every turn (stiff steering,
    //    slow turn-in, the handbrake barely swung the rear). The code is in CPhysical::ProcessControl
    //    (inlined, +0x348fac: the one vehicles run) and CPhysical::ApplyAirResistance (+0x348bf8).
    //    The 0.99 becomes 0.99^min(1, timestep / 1.667).
    if (fix_on("LCS_PHYS_TURN_DAMP")) {
        constexpr uint64_t kPowfPltRva = 0x7c91c0ULL;
        const uint64_t ts_va = image_game.find_symbol("_ZN6CTimer12ms_fTimeStepE");
        // Both sites build 0.99 in w8 (mov w8, #0x70a4 ... movk w8, #0x3f7d, lsl #16) around two other
        // instructions, which the stub runs after computing the new factor (s0 holds the move speed factor).
        struct Site { uint64_t rva, ret_rva; uint32_t expected[4]; uint32_t tail[2]; };
        static constexpr Site kSites[2] = {
            {0x348facULL, 0x348fbcULL, {0x528e1488u, 0x3dc003e3u, 0x72a7efa8u, 0x1e270101u},
             {0x3dc003e3u, 0x1e270101u}},  // ldr q3, [sp]; fmov s1, w8
            {0x348bf8ULL, 0x348c08ULL, {0x528e1488u, 0x1e200922u, 0x72a7efa8u, 0xfc5f8263u},
             {0x1e200922u, 0xfc5f8263u}},  // fmul s2, s9, s0; ldur d3, [x19, #-8]
        };
        int done = 0;
        for (const Site& site : kSites) {
            if (!ts_va || std::memcmp(reinterpret_cast<const void*>(load_bias + site.rva), site.expected, sizeof(site.expected)) != 0) continue;
            uint8_t* page = alloc_stub_page();
            if (!page) continue;
            const uint32_t stub[20] = {
                0xd10083ffu, // 0x00: sub   sp, sp, #0x20
                0xf90003feu, // 0x04: str   x30, [sp]
                0xfd000be0u, // 0x08: str   d0, [sp, #0x10]  (the move speed factor)
                0x58000270u, // 0x0c: ldr   x16, =ms_fTimeStep (0x58)
                0xbd400201u, // 0x10: ldr   s1, [x16]
                0x1c0002e2u, // 0x14: ldr   s2, 0.6f (0x70)
                0x1e220821u, // 0x18: fmul  s1, s1, s2
                0x1e2e1003u, // 0x1c: fmov  s3, #1.0
                0x1e237821u, // 0x20: fminnm s1, s1, s3
                0x1c000280u, // 0x24: ldr   s0, 0.99f (0x74)
                0x580001d0u, // 0x28: ldr   x16, =powf (0x60)
                0xd63f0200u, // 0x2c: blr   x16
                0x1e260008u, // 0x30: fmov  w8, s0           (was the 0.99 constant)
                0xfd400be0u, // 0x34: ldr   d0, [sp, #0x10]
                0xf94003feu, // 0x38: ldr   x30, [sp]
                0x910083ffu, // 0x3c: add   sp, sp, #0x20
                site.tail[0], // 0x40: the two replaced instructions
                site.tail[1], // 0x44
                0x58000110u, // 0x48: ldr   x16, =return (0x68)
                0xd61f0200u, // 0x4c: br    x16
            };
            std::memcpy(page, stub, sizeof(stub));
            const uint64_t lits[3] = {ts_va, load_bias + kPowfPltRva, load_bias + site.ret_rva};
            std::memcpy(page + 0x58, lits, sizeof(lits));
            const float consts[2] = {1.0f / kPs2TimeStep, 0.99f};
            std::memcpy(page + 0x70, consts, sizeof(consts));
            const uint64_t page_va = reinterpret_cast<uint64_t>(page);
            cpu.invalidate_cache(page_va, 0x78);
            struct { uint32_t ldr_x16, br_x16; uint64_t target; } detour{0x58000050u, 0xd61f0200u, page_va};
            patch_bytes(cpu, load_bias + site.rva, &detour, sizeof(detour));
            ++done;
        }
        if (done == 2) {
            std::cout << "  - Applied frame-rate independent spin damping (CPhysical).\n";
        } else {
            std::cerr << "  [PhysicsTiming] Spin damping: " << done << "/2 sites matched.\n";
        }
    }

    // 4. Locked-wheel longitudinal brake clamp in CVehicle::ProcessBikeWheel (0x4f7db8):
    //    Replaces unclamped `s6 = s1 (-fwd_speed / step)` with `clamp(s1, -lim, +lim)` (`lim = min(s9, 0.82*s10)`).
    //    The rear wheel under the handbrake keeps the game's impulse, with bike_handbrake_grip of the grip: clamped
    //    like the rest, or with all of the grip, it stopped the bike before the tail came round.
    //    (LCS_PHYS_BIKE_HANDBRAKE=grip, 0 = clamped as the others)
    {
        const uint64_t patch_va = load_bias + kBikeLockPatchRva;
        static constexpr uint32_t kExpected[4] = {0x1e204180u, 0x1e204026u, 0x52800068u, 0xb9000388u};
        uint32_t actual[4]{};
        std::memcpy(actual, reinterpret_cast<const void*>(patch_va), sizeof(actual));
        if (std::memcmp(actual, kExpected, sizeof(kExpected)) == 0) {
            const uint64_t stub_va = base_addr + cursor;
            auto* code = reinterpret_cast<uint32_t*>(base + cursor);
            // Inputs live: s1=-fwd_speed/step, s9=brake_imp, s10=grip_lim, s12=lat_imp, x19=bike, w20=wheel, x28=&state.
            // Scratch: x9, w8, s2, s3. Exits to kBikeLockRetRva with s0=s12, s6=clamped, [x28]=3.
            const uint32_t bike_words[20] = {
                0x1e204180u, // 0x00: fmov s0, s12
                0x52800068u, // 0x04: mov w8, #3
                0xb9000388u, // 0x08: str w8, [x28]
                ldr_x_rel(9, 0x0c, 0x50), // 0x0c: ldr x9, =phys_state_va
                0x394b3668u, // 0x10: ldrb w8, [x19, #0x2cd]
                phys_state->bike_handbrake_grip > 0.0f
                    ? 0x362800c8u  // 0x14: tbz w8, #5, 0x2c (not the handbrake)
                    : 0x14000006u, //       b 0x2c
                0x360000b4u, // 0x18: tbz w20, #0, 0x2c (front wheel)
                0xbd401d23u, // 0x1c: ldr s3, [x9, #0x1c] (bike_handbrake_grip)
                0x1e23094au, // 0x20: fmul s10, s10, s3
                0x1e204026u, // 0x24: fmov s6, s1 (the game's impulse)
                0x14000007u, // 0x28: b 0x44
                0xbd401923u, // 0x2c: ldr s3, [x9, #0x18] (bike_lim = 0.82f)
                0x1e2a0863u, // 0x30: fmul s3, s3, s10 (cap = 0.82 * grip)
                0x1e235922u, // 0x34: fmin s2, s9, s3  (lim = min(brake, cap))
                0x1e214043u, // 0x38: fneg s3, s2
                0x1e225826u, // 0x3c: fmin s6, s1, s2
                0x1e2348c6u, // 0x40: fmax s6, s6, s3
                ldr_x_rel(16, 0x44, 0x58),
                0xd61f0200u, // 0x48: br x16 -> kBikeLockRetRva
                0xd503201fu, // 0x4c: nop
            };
            std::memcpy(code, bike_words, sizeof(bike_words));
            auto* lits = reinterpret_cast<uint64_t*>(code + 20);
            lits[0] = phys_state_va;
            lits[1] = load_bias + kBikeLockRetRva;
            cursor += sizeof(bike_words) + 16;
            cursor = (cursor + 15) & ~size_t(15);

            struct { uint32_t ldr_x16, br_x16; uint64_t target; } detour{0x58000050u, 0xd61f0200u, stub_va};
            patch_bytes(cpu, patch_va, &detour, sizeof(detour));
        } else {
            std::cerr << "  [WARN] ProcessBikeWheel lock signature mismatch; bike braking grip patch skipped.\n";
        }
    }

    cpu.invalidate_cache(base_addr, 0x2000);
    std::cout << "  - Installed vehicle physics timing & braking lateral-grip hooks.\n";

    // Blinking HUD: CHud::Draw tests bits 2/3 of CTimer::m_FrameCounter 8 times (flashing health,
    // wanted stars, timers...), CDarkel::DrawMessages once (rampage texts): 4x too fast at 120 fps.
    // Their GOT slots point to wrappers that set m_FrameCounter to the 30 fps count of the game
    // clock (m_snTimeInMilliseconds * 3 / 100) for the call and restore it afterwards.
    {
        const uint64_t fc_va = image_game.find_symbol("_ZN6CTimer14m_FrameCounterE");
        const uint64_t ms_va = image_game.find_symbol("_ZN6CTimer22m_snTimeInMillisecondsE");
        struct Wrapped { uint64_t got_rva; const char* sym; };
        static constexpr Wrapped kBlinkers[] = {
            {0x806a48ULL, "_ZN4CHud4DrawEv"},
            {0x804be8ULL, "_ZN7CDarkel12DrawMessagesEv"},
        };
        uint8_t* page = (fc_va && ms_va) ? alloc_stub_page() : nullptr;
        int wrapped = 0;
        for (size_t i = 0; page && i < std::size(kBlinkers); ++i) {
            uint8_t* stub = page + i * 0x60;
            const uint64_t stub_va = reinterpret_cast<uint64_t>(stub);
            const uint64_t orig = patch_got(cpu, image_game.get_load_bias(), kBlinkers[i].got_rva, stub_va,
                                            image_game, kBlinkers[i].sym);
            if (!orig) continue;
            static constexpr uint32_t kWrap[] = {
                0xa9be7bfdu, // stp   x29, x30, [sp, #-32]!
                0xf9000bf3u, // str   x19, [sp, #16]
                0x58000210u, // ldr   x16, fc_ptr
                0xb9400213u, // ldr   w19, [x16]          the real frame counter
                0x58000211u, // ldr   x17, ms_ptr
                0xb9400231u, // ldr   w17, [x17]
                0x52800069u, // mov   w9, #3
                0x9ba97e31u, // umull x17, w17, w9
                0xd2800c89u, // mov   x9, #100
                0x9ac90a31u, // udiv  x17, x17, x9        ms * 3 / 100: frames at 30 fps
                0xb9000211u, // str   w17, [x16]
                0x58000170u, // ldr   x16, orig
                0xd63f0200u, // blr   x16
                0x580000b0u, // ldr   x16, fc_ptr
                0xb9000213u, // str   w19, [x16]          restored
                0xf9400bf3u, // ldr   x19, [sp, #16]
                0xa8c27bfdu, // ldp   x29, x30, [sp], #32
                0xd65f03c0u, // ret
            };
            const uint64_t lits[3] = {fc_va, ms_va, orig};
            std::memcpy(stub, kWrap, sizeof(kWrap));
            std::memcpy(stub + 0x48, lits, sizeof(lits));
            cpu.invalidate_cache(stub_va, 0x60);
            ++wrapped;
        }
        std::cout << "  - Applied 30 fps blink rate to " << wrapped << " HUD draw functions.\n";
    }

    // Peds pushing cars: CPhysical::ApplyCollision gives a ped (A) a mass factor (s9: 10, or about
    // 1 for the player against an abandoned vehicle) and every frame of contact nudges the vehicle,
    // 4x as often per second at 120 fps: a parked car's locked wheels hold at 30 fps but slide
    // above it. Measured with LCS_DIAG_PUSH (sprinting into a parked Kuruma): 0.04 m at 30 fps,
    // 7.7 m at ~115 fps. A smaller factor pushes harder (a version that multiplied it by
    // min(1, timestep * 0.6) pushed 3.6 m even at 30 fps), so where A's factor is final
    // (+0x34e604) a vehicle B divides it by max(0.125, min(1, timestep * 0.6)): unchanged at
    // 30 fps, the ped weighs more against the car's per-frame response above it.
    // LCS_PED_PUSH_FIX=0 leaves it alone.
    if (const char* e = std::getenv("LCS_PED_PUSH_FIX"); !(e && e[0] == '0')) {
        const uint64_t lb = image_game.get_load_bias();
        const uint64_t ts_va = image_game.find_symbol("_ZN6CTimer12ms_fTimeStepE");
        const auto* site = reinterpret_cast<const uint32_t*>(lb + 0x34e604ULL);
        const bool layout_ok = site[0] == 0xf9402e88u &&  // ldr x8, [x20, #0x58]   A's flags
                               site[1] == 0x927f0908u &&  // and x8, x8, #0xe        entity type
                               site[2] == 0xf100191fu &&  // cmp x8, #6              ped
                               site[3] == 0x540001c1u;    // b.ne +0x44
        uint8_t* page = (layout_ok && ts_va) ? alloc_stub_page() : nullptr;
        if (page) {
            static constexpr uint32_t kPushStub[] = {
                0xadbf07e0u, // 0x00: stp   q0, q1, [sp, #-32]!
                0xf9402e68u, // 0x04: ldr   x8, [x19, #0x58]     B's flags
                0x927f0908u, // 0x08: and   x8, x8, #0xe
                0xf100111fu, // 0x0c: cmp   x8, #4               vehicle
                0x54000161u, // 0x10: b.ne  restore (0x3c)
                0x580002b0u, // 0x14: ldr   x16, ts_ptr (0x68)
                0xbd400200u, // 0x18: ldr   s0, [x16]            CTimer::ms_fTimeStep
                0x1c000321u, // 0x1c: ldr   s1, k (0x80)         0.6
                0x1e210800u, // 0x20: fmul  s0, s0, s1
                0x1e2e1001u, // 0x24: fmov  s1, #1.0
                0x1e215800u, // 0x28: fmin  s0, s0, s1
                0x1e281001u, // 0x2c: fmov  s1, #0.125
                0x1e214800u, // 0x30: fmax  s0, s0, s1
                0x1e201929u, // 0x34: fdiv  s9, s9, s0           A's mass factor
                0xd503201fu, // 0x38: nop
                0xacc107e0u, // 0x3c: restore: ldp q0, q1, [sp], #32
                0xf9402e88u, // 0x40: ldr   x8, [x20, #0x58]     (the replaced instructions)
                0x927f0908u, // 0x44: and   x8, x8, #0xe
                0xf100191fu, // 0x48: cmp   x8, #6
                0x54000061u, // 0x4c: b.ne  not_ped (0x58)
                0x58000110u, // 0x50: ldr   x16, cont (0x70)     +0x34e614
                0xd61f0200u, // 0x54: br    x16
                0x58000110u, // 0x58: not_ped: ldr x16, not_ped_va (0x78)   +0x34e648
                0xd61f0200u, // 0x5c: br    x16
                0xd503201fu, // 0x60: nop
                0xd503201fu, // 0x64: nop
            };
            const uint64_t page_va = reinterpret_cast<uint64_t>(page);
            const uint64_t lits[3] = {ts_va, lb + 0x34e614ULL, lb + 0x34e648ULL};
            const float k = 0.6f;
            std::memcpy(page, kPushStub, sizeof(kPushStub));
            std::memcpy(page + 0x68, lits, sizeof(lits));
            std::memcpy(page + 0x80, &k, sizeof(k));
            cpu.invalidate_cache(page_va, 0x90);
            const uint32_t jump[4] = {0x58000050u, 0xd61f0200u,  // ldr x16, #8 ; br x16
                                      static_cast<uint32_t>(page_va), static_cast<uint32_t>(page_va >> 32)};
            patch_bytes(cpu, lb + 0x34e604ULL, jump, sizeof(jump));
            std::cout << "  - Applied frame-rate independent ped -> vehicle push (ApplyCollision).\n";
        } else {
            std::cerr << "  [PhysicsTiming] ApplyCollision layout differs; ped push fix not applied.\n";
        }
    }

    // CScrollBar::Update (LED ticker signs): a per-instance frame counter scrolls the text one
    // column every 8 calls, tuned for 30 fps (4x too fast at 120 fps). Its GOT slot points to a
    // stub that runs the original only on frames where the 30 Hz tick (scrollbar_tick) is set.
    {
        if (auto* page = alloc_stub_page()) {
            const uint64_t page_va = reinterpret_cast<uint64_t>(page);
            const uint64_t load_bias = image_game.get_load_bias();
            const uint64_t orig = patch_got(cpu, load_bias, 0x806828ULL, page_va + 0x10, image_game,
                                            "_ZN10CScrollBar6UpdateEv");
            if (orig) {
                *reinterpret_cast<uint64_t*>(page) = orig;
                static constexpr uint32_t kStub[] = {
                    0x10FFFF90u, // adr  x16, page
                    0xB9400A11u, // ldr  w17, [x16, #8]   tick flag
                    0x34000071u, // cbz  w17, ret
                    0xF9400210u, // ldr  x16, [x16]       original
                    0xD61F0200u, // br   x16
                    0xD65F03C0u, // ret
                };
                std::memcpy(page + 0x10, kStub, sizeof(kStub));
                cpu.invalidate_cache(page_va, 0x40);
                g_scrollbar_tick = reinterpret_cast<volatile uint32_t*>(page + 0x08);
                *g_scrollbar_tick = 1;
                std::cout << "  - Applied 30 Hz CScrollBar::Update (LED ticker signs).\n";
            }
        }
    }

    // Additional frame-rate independent 30 Hz GOT gates for per-frame logic functions with zero
    // CTimer references and zero corona/render calls (audited in libGame.so):
    //   - CUpsideDownCarCheck::UpdateTimers (0x805288): flipped mission car timer (4x too fast at 120 FPS)
    //   - CSkidmarks::Update                (0x802bb8): tire skidmark fade-out (4x too fast at 120 FPS)
    //   - CAntennas::Update                 (0x802bc0): car antenna whip/decay (4x too fast at 120 FPS)
    //   - CMotionBlurStreaks::Update        (0x806ce8): nighttime taillight streak ring (4x too short at 120 FPS)
    if (const char* e = std::getenv("LCS_EXTRA_30HZ"); !(e && e[0] == '0') && g_scrollbar_tick) {
        struct Extra30HzGate {
            uint64_t got_rva;
            const char* sym;
        };
        static constexpr Extra30HzGate kExtraGates[] = {
            {0x805288ULL, "_ZN19CUpsideDownCarCheck12UpdateTimersEv"},
            {0x802bb8ULL, "_ZN10CSkidmarks6UpdateEv"},
            {0x802bc0ULL, "_ZN9CAntennas6UpdateEv"},
            {0x806ce8ULL, "_ZN18CMotionBlurStreaks6UpdateEv"},
        };
        const uint64_t load_bias = image_game.get_load_bias();
        if (auto* page = alloc_stub_page()) {
            const uint64_t page_va = reinterpret_cast<uint64_t>(page);
            size_t installed = 0;
            for (size_t i = 0; i < std::size(kExtraGates); ++i) {
                const uint64_t slot_va = page_va + i * 0x40ULL;
                uint8_t* slot_ptr = page + i * 0x40ULL;
                const uint64_t orig = patch_got(cpu, load_bias, kExtraGates[i].got_rva, slot_va + 0x10ULL,
                                                image_game, kExtraGates[i].sym);
                if (!orig) continue;
                *reinterpret_cast<uint64_t*>(slot_ptr) = orig;
                *reinterpret_cast<uint64_t*>(slot_ptr + 8) = reinterpret_cast<uint64_t>(g_scrollbar_tick);
                static constexpr uint32_t kStub[] = {
                    0x10FFFF90u, // adr  x16, slot_ptr
                    0xF9400611u, // ldr  x17, [x16, #8]   &tick flag
                    0xB9400231u, // ldr  w17, [x17]
                    0x34000071u, // cbz  w17, ret
                    0xF9400210u, // ldr  x16, [x16]       original
                    0xD61F0200u, // br   x16
                    0xD65F03C0u, // ret
                };
                std::memcpy(slot_ptr + 0x10ULL, kStub, sizeof(kStub));
                ++installed;
            }
            cpu.invalidate_cache(page_va, 0x200);
            std::cout << "  - Applied 30 Hz logic gates (UpsideDownCar, Skidmarks, Antennas, TaillightStreaks): "
                      << installed << "/" << std::size(kExtraGates) << ".\n";
        }
    }

    // Rain at high frame rates (LCS_RAIN_30HZ=0 disables):
    // - CWeather::AddRain (called by CWeather::Update through GOT 0x806fd0) spawns its splash and
    //   drop particles in a loop every frame: it now runs on the 30 Hz tick only, like CScrollBar.
    // - CWeather::RenderRainStreaks starts a streak in an idle slot when (Random() & 0xf00) == 0, a
    //   1/16 chance a frame (the streaks' motion is already on the clock): 4.8x the streaks at
    //   144 fps. The Random call and its test (0x4b72a4..0x4b72b0) jump to a stub whose chance is
    //   1/16 scaled by the frame's timestep over the PS2's 1/30 s.
    if (const char* e = std::getenv("LCS_RAIN_30HZ"); !(e && e[0] == '0') && g_scrollbar_tick) {
        const uint64_t load_bias = image_game.get_load_bias();
        if (auto* page = alloc_stub_page()) {
            const uint64_t page_va = reinterpret_cast<uint64_t>(page);
            const uint64_t orig = patch_got(cpu, load_bias, 0x806fd0ULL, page_va + 0x10, image_game,
                                            "_ZN8CWeather7AddRainEv");
            if (orig) {
                *reinterpret_cast<uint64_t*>(page) = orig;
                *reinterpret_cast<uint64_t*>(page + 8) = reinterpret_cast<uint64_t>(g_scrollbar_tick);
                static constexpr uint32_t kStub[] = {
                    0x10FFFF90u, // adr  x16, page
                    0xF9400611u, // ldr  x17, [x16, #8]   &tick flag
                    0xB9400231u, // ldr  w17, [x17]
                    0x34000071u, // cbz  w17, ret
                    0xF9400210u, // ldr  x16, [x16]       original
                    0xD61F0200u, // br   x16
                    0xD65F03C0u, // ret
                };
                std::memcpy(page + 0x10, kStub, sizeof(kStub));
                cpu.invalidate_cache(page_va, 0x40);
                std::cout << "  - Applied 30 Hz CWeather::AddRain (rain particles).\n";
            }
        }
        constexpr uint64_t kStreakSpawnRva = 0x4b72a4ULL, kStreakSpawnRet = 0x4b72b4ULL, kStreakSkipRet = 0x4b7250ULL;
        // bl Random; tst w0, #0xf00; b.ne 0x4b7250; ldr d0, [x22, #0x30]
        static constexpr uint32_t kStreakExpected[4] = {0x940c4823u, 0x72180c1fu, 0x54fffd21u, 0xfd401ac0u};
        const auto* site = reinterpret_cast<const uint32_t*>(load_bias + kStreakSpawnRva);
        const bool layout_ok = std::memcmp(site, kStreakExpected, sizeof(kStreakExpected)) == 0;
        uint8_t* spage = layout_ok ? alloc_stub_page() : nullptr;
        if (!layout_ok) {
            std::cerr << "  [PhysicsTiming] RenderRainStreaks layout differs; streak spawn rate left per frame.\n";
        } else if (spage) {
            const uint64_t ts_ptr_va = load_bias + kGotTimeStepRva;
            const uint64_t cb_va = lcs::cpu::HLEManager::instance().register_function(
                "__rain_streak_spawn", [ts_ptr_va](const uint64_t*) -> uint64_t {
                    // 0 = start a streak in this slot, 1 = skip (the game's 1/16 a frame at 30 fps)
                    static uint32_t s_rng = 0x2545F491u;
                    s_rng ^= s_rng << 13; s_rng ^= s_rng >> 17; s_rng ^= s_rng << 5;
                    const float chance = std::min(1.0f, compute_frame_scale(ts_ptr_va) / 16.0f);
                    return (static_cast<float>(s_rng & 0xffffffu) / 16777216.0f < chance) ? 0u : 1u;
                });
            const uint64_t spage_va = reinterpret_cast<uint64_t>(spage);
            const uint32_t stub[] = {
                ldr_x_rel(16, 0x00, 0x20), // 0x00: ldr x16, =__rain_streak_spawn
                0xd63f0200u,               // 0x04: blr x16 (clobbers what the Random call did)
                0xb5000080u,               // 0x08: cbnz x0, 0x18 (skip)
                0xfd401ac0u,               // 0x0c: ldr d0, [x22, #0x30] (replaced instruction)
                ldr_x_rel(16, 0x10, 0x28), // 0x10: ldr x16, =0x4b72b4
                0xd61f0200u,               // 0x14: br x16
                ldr_x_rel(16, 0x18, 0x30), // 0x18: ldr x16, =0x4b7250
                0xd61f0200u,               // 0x1c: br x16
            };
            std::memcpy(spage, stub, sizeof(stub));
            auto* lits = reinterpret_cast<uint64_t*>(spage + 0x20);
            lits[0] = cb_va;
            lits[1] = load_bias + kStreakSpawnRet;
            lits[2] = load_bias + kStreakSkipRet;
            cpu.invalidate_cache(spage_va, 0x40);
            struct {
                uint32_t ldr_x16;
                uint32_t br_x16;
                uint64_t target;
            } detour{0x58000050u, 0xd61f0200u, spage_va};
            patch_bytes(cpu, load_bias + kStreakSpawnRva, &detour, sizeof(detour));
            std::cout << "  - Applied frame-rate independent rain streak spawning.\n";
        }
    }

    // CClouds::Update, tuned for 30 fps (timestep 1.667) and applied every frame:
    //   CloudRotation      += sin(camera heading - 0.85) * 0.001 * Wind           (clouds orbit)
    //   IndividualRotation += 60 * (Wind * timestep * 0.5 + 0.3)                  (sprites spin)
    // Both had per-frame terms, ~4x too fast at 120 fps. Rewritten as
    //   CloudRotation      += sin(...) * 0.0006 * timestep * Wind
    //   IndividualRotation += 60 * timestep * (Wind * 0.5 + 0.18)
    // which give the same values at 30 fps. Here s1 = Wind and s2 = timestep.
    const uint64_t upd = image_game.find_symbol("_ZN7CClouds6UpdateEv");
    const uint64_t ts_va = image_game.find_symbol("_ZN6CTimer12ms_fTimeStepE");
    const uint64_t wind_va = image_game.find_symbol("_ZN8CWeather4WindE");
    if (upd && ts_va && wind_va) {
        auto* code = reinterpret_cast<uint32_t*>(upd);
        const bool layout_ok = code[0x90 / 4] == 0x52824de8u &&                      // mov  w8, #0x126f (0.001)
                               code[0xa8 / 4] == 0x1e220800u &&                      // fmul s0, s0, s2
                               code[0xac / 4] == 0xbd400262u &&                      // ldr  s2, [x19]
                               code[0xb0 / 4] == 0x1f010800u &&                      // fmadd s0, s0, s1, s2
                               code[0xb8 / 4] == 0x52933349u && code[0xbc / 4] == 0x72a7d329u &&  // w9 = 0.3
                               code[0xd4 / 4] == 0x1e210841u &&                      // fmul s1, s2, s1
                               code[0xd8 / 4] == 0x1e270122u &&                      // fmov s2, w9
                               code[0xe4 / 4] == 0x1f030821u;                        // fmadd s1, s1, s3, s2
        uint8_t* page = layout_ok ? alloc_stub_page() : nullptr;
        if (page) {
            // CloudRotation: +0x90..+0xb0 computes it after sinf; jump to a stub that returns to +0xb4
            // with s0 = new CloudRotation and s1 = Wind, as the original. x16 is free after the call.
            static constexpr uint32_t kCloudStub[] = {
                0x58000190u, // ldr   x16, ts_ptr
                0xbd400201u, // ldr   s1, [x16]        timestep
                0x1c000202u, // ldr   s2, k            0.0006
                0x1e220800u, // fmul  s0, s0, s2
                0x1e210800u, // fmul  s0, s0, s1
                0x58000130u, // ldr   x16, wind_ptr
                0xbd400201u, // ldr   s1, [x16]        Wind
                0xbd400262u, // ldr   s2, [x19]        CloudRotation
                0x1f010800u, // fmadd s0, s0, s1, s2
                0x580000f0u, // ldr   x16, back
                0xd61f0200u, // br    x16
                0xd503201fu, // nop
            };
            const uint64_t page_va = reinterpret_cast<uint64_t>(page);
            const uint64_t lits[3] = {ts_va, wind_va, upd + 0xb4};
            const float k = 0.0006f;
            std::memcpy(page, kCloudStub, sizeof(kCloudStub));
            std::memcpy(page + 0x30, lits, sizeof(lits));
            std::memcpy(page + 0x48, &k, sizeof(k));
            cpu.invalidate_cache(page_va, 0x50);
            const uint32_t jump[4] = {
                0x58000050u, // ldr x16, #8
                0xd61f0200u, // br  x16
                static_cast<uint32_t>(page_va), static_cast<uint32_t>(page_va >> 32),
            };
            patch_bytes(cpu, upd + 0x90, jump, sizeof(jump));

            // IndividualRotation: w9 = 0.18 at +0xb8, and +0xd4..+0xe4 combine with s3 = 0.5.
            const uint32_t mov_w9 = code[0xdc / 4];   // mov w9, #60.0
            const uint32_t ldr_s4 = code[0xe0 / 4];   // ldr s4, [x8]
            const uint32_t consts[2] = {0x528a3d89u, 0x72a7c709u};  // w9 = 0.18f
            const uint32_t combine[5] = {
                0x1e270124u, // fmov  s4, w9          s4 = 0.18
                0x1f031021u, // fmadd s1, s1, s3, s4  s1 = Wind * 0.5 + 0.18
                mov_w9,      // mov   w9, #60.0
                0x1e220821u, // fmul  s1, s1, s2      s1 *= timestep
                ldr_s4,      // ldr   s4, [x8]        IndividualRotation (moved after its use)
            };
            patch_bytes(cpu, upd + 0xb8, consts, sizeof(consts));
            patch_bytes(cpu, upd + 0xd4, combine, sizeof(combine));
            g_cloud_rotation = reinterpret_cast<const float*>(image_game.find_symbol("_ZN7CClouds13CloudRotationE"));
            g_individual_rotation = reinterpret_cast<const uint32_t*>(image_game.find_symbol("_ZN7CClouds18IndividualRotationE"));
            g_wind = reinterpret_cast<const float*>(wind_va);
            std::cout << "  - Applied frame-rate independent CClouds::Update rotation.\n";
        } else {
            std::cerr << "  [PhysicsTiming] CClouds::Update layout differs; clouds fix not applied.\n";
        }
    }

    // Siren toggle vs. horn (FramerateVigilante's SirenTurnOnFix for GTA III, same logic in LCS):
    // the 8-frame horn history check after CVehicle::UsesSiren() at +0x4cba3c is replaced by
    // siren_horn_decision(). LCS_SIREN_TAP_FIX=0 leaves it alone.
    if (const char* e = std::getenv("LCS_SIREN_TAP_FIX"); !(e && e[0] == '0')) {
        const uint64_t lb = image_game.get_load_bias();
        const auto* site = reinterpret_cast<const uint32_t*>(lb + 0x4cba3cULL);
        static constexpr uint32_t kExpect[4] = {0xd0001968u, 0xf9414108u, 0x3942b909u, 0x9102990bu};
        g_pads = reinterpret_cast<const uint8_t*>(image_game.find_symbol("Pads"));
        g_time_ms = reinterpret_cast<const uint32_t*>(image_game.find_symbol("_ZN6CTimer22m_snTimeInMillisecondsE"));
        uint8_t* page = nullptr;
        if (g_pads && g_time_ms && std::memcmp(site, kExpect, sizeof(kExpect)) == 0 && (page = alloc_stub_page())) {
            const uint64_t hle_va = lcs::cpu::HLEManager::instance().register_function(
                "__lcs_siren_horn_decision", [](const uint64_t*) -> uint64_t { return siren_horn_decision(); });
            const uint32_t stub[16] = {
                0xaa1303e0u,             // mov  x0, x19 (this)
                ldr_x_rel(16, 0x04, 0x40),
                0xd63f0200u,             // blr  x16 -> siren_horn_decision
                0x7100041fu,             // cmp  w0, #1
                0x540000a0u,             // b.eq horn
                0x7100081fu,             // cmp  w0, #2
                0x540000a0u,             // b.eq toggle
                ldr_x_rel(16, 0x1c, 0x48),
                0xd61f0200u,             // br   x16 -> no horn (m_nCarHornTimer = 0)
                ldr_x_rel(16, 0x24, 0x50),
                0xd61f0200u,             // br   x16 -> horn (m_nCarHornTimer = 1)
                ldr_x_rel(16, 0x2c, 0x58),
                0xd61f0200u,             // br   x16 -> toggle m_bSirenOrAlarm
                0xd503201fu, 0xd503201fu, 0xd503201fu,
            };
            const uint64_t lits[4] = {hle_va, lb + 0x4cbaecULL, lb + 0x4cbac8ULL, lb + 0x4cd190ULL};
            const uint64_t page_va = reinterpret_cast<uint64_t>(page);
            std::memcpy(page, stub, sizeof(stub));
            std::memcpy(page + 0x40, lits, sizeof(lits));
            cpu.invalidate_cache(page_va, 0x60);
            const uint32_t jump[4] = {
                0x58000050u, // ldr x16, #8
                0xd61f0200u, // br  x16
                static_cast<uint32_t>(page_va), static_cast<uint32_t>(page_va >> 32),
            };
            patch_bytes(cpu, lb + 0x4cba3cULL, jump, sizeof(jump));
            std::cout << "  - Applied time-based siren toggle / horn (tap < 233 ms).\n";
        } else {
            std::cerr << "  [PhysicsTiming] Siren horn-history layout differs; siren fix not applied.\n";
        }
    }

    // 10. Per-site 30 Hz gating for CTimer::m_FrameCounter readers (docs/AUDITORIA_30HZ.md, Batch 1).
    //     Replaces each `ldr/ldrb wN, [xN]` with a 4-byte `b stub` into a near RWX page.
    //     Periodic sites skip on non-tick frames and read the 30 Hz counter T on tick frames
    //     (zero phase aliasing at 60/120/144/240 FPS); selector sites read T without skipping.
    //     LCS_30HZ_SITES=0 disables all sites for A/B comparison.
    if (fix_on("LCS_30HZ_SITES")) {
        struct FrameSiteSpec {
            const char* name;
            uint64_t load_rva;
            uint64_t skip_rva;      // 0 = counter-only (no skip)
            uint32_t expected_insn; // ldr/ldrb wN, [xN]
            uint8_t reg;
            bool is_byte;
        };
        static constexpr FrameSiteSpec kFrameCounterSites[] = {
            // --- Batch 1 (19 critical gameplay sites) ---
            // Spawn zone selectors (counter-only: intervening fdiv/mov before branch)
            {"GenerateOneRandomCar#1",       0x3b29f8ULL, 0ULL,        0xb9400108u, 8, false},
            {"GenerateOneRandomCar#2",       0x3b2a80ULL, 0ULL,        0xb9400108u, 8, false},
            {"GenerateOneRandomCar#3",       0x3b2ae0ULL, 0ULL,        0x39400108u, 8, true},
            // Pool cleanup & garages
            {"RemoveCarsIfThePoolGetsFull",  0x3b5304ULL, 0x3b53e0ULL, 0xb9400108u, 8, false},
            {"RemovePedsIfThePoolGetsFull",  0x46351cULL, 0x4635f8ULL, 0xb9400108u, 8, false},
            {"CGarages::Update",             0x3c1200ULL, 0x3c12bcULL, 0xb9400108u, 8, false},
            {"CGarage::Update#1",            0x3c2760ULL, 0x3c3da4ULL, 0x39400108u, 8, true},
            {"CGarage::Update#2",            0x3c2d08ULL, 0x3c3da4ULL, 0xb9400108u, 8, false},
            // Water cannon, flamethrower/shot info, AI & threats
            {"CWaterCannon::Update",         0x4b42d4ULL, 0x4b42e4ULL, 0xb9400108u, 8, false},
            {"CShotInfo::Update",            0x508e44ULL, 0x508c28ULL, 0xb9400108u, 8, false},
            {"CCarAI::UpdateCarAI#1",        0x3b0590ULL, 0x3b061cULL, 0xb9400108u, 8, false},
            {"CCarAI::UpdateCarAI#2",        0x3b0a50ULL, 0x3b1120ULL, 0x39400129u, 9, true},
            {"CCarAI::UpdateCarAI#3",        0x3b1724ULL, 0x3b1120ULL, 0x39400129u, 9, true},
            {"CPed::ScanForThreats",         0x41bc44ULL, 0x41be78ULL, 0xb9400108u, 8, false},
            // Damaged vehicle smoke/spark particles
            {"CAutomobile::AddDamaged#1",    0x4cf1fcULL, 0x4cf7b8ULL, 0xb9400108u, 8, false},
            {"CAutomobile::AddDamaged#2",    0x4cf530ULL, 0x4cf7b8ULL, 0xb9400108u, 8, false},
            {"CAutomobile::AddDamaged#3",    0x4cf65cULL, 0x4cf7b8ULL, 0xb9400108u, 8, false},
            {"CBike::AddDamaged#1",          0x4df01cULL, 0x4df2a8ULL, 0xb9400108u, 8, false},
            {"CBike::AddDamaged#2",          0x4df1a0ULL, 0x4df21cULL, 0xb9400108u, 8, false},

            // --- Batch 2 (35 remaining audited sites; CPlane::ProcessControl#1 frame-delta excluded) ---
            {"CCamera::Process",             0x329508ULL, 0x329524ULL, 0xb9400108u, 8, false},
            {"CPlayerInfo::Process",         0x353200ULL, 0x35320cULL, 0x39400368u, 8, true},
            {"CTimeCycle::Update",           0x3705f8ULL, 0x370604ULL, 0x39400108u, 8, true},
            {"CWorld::Process",              0x377d3cULL, 0x377d4cULL, 0x39400108u, 8, true},
            {"CRoadBlocks::GenRoadBlocks",   0x3db0a8ULL, 0ULL,        0xb9400108u, 8, false},
            {"CCopPed::ProcessControl",      0x416618ULL, 0x4166ccULL, 0xb9400108u, 8, false},
            {"CPed::ProcessControl",         0x41f370ULL, 0x41f388ULL, 0xb9400308u, 8, false},
            {"CPed::Flee",                   0x425690ULL, 0x4256a0ULL, 0xb9400129u, 9, false},
            {"CPed::PlayFootSteps",          0x4269f8ULL, 0x426b28ULL, 0x39400108u, 8, true},
            {"CPed::SetGetUp",               0x4282e4ULL, 0x42835cULL, 0xb9400108u, 8, false},
            {"CPed::PreRender [visual]",     0x42d520ULL, 0ULL,        0x39400108u, 8, true},
            {"CPed::Seek",                   0x42ee30ULL, 0x42ed3cULL, 0xb9400108u, 8, false},
            {"CPed::SetCarJack",             0x4424ecULL, 0x4425acULL, 0xb9400108u, 8, false},
            {"CPlayerPed::ProcessControl",   0x45b4e4ULL, 0x45b554ULL, 0xb9400108u, 8, false},
            {"CRubbish::Update",             0x491148ULL, 0x491274ULL, 0xb94002e9u, 9, false},
            {"CRubbish::StirUp",             0x491910ULL, 0x491c00ULL, 0xb9400108u, 8, false},
            {"CWeather::Update",             0x4b60c0ULL, 0x4b60e8ULL, 0x39400108u, 8, true},
            {"CCullZones::Update",           0x4b7c48ULL, 0ULL,        0xb9400128u, 8, false},
            {"CAutomobile::ProcessBuoyancy", 0x4c87d4ULL, 0x4c85b4ULL, 0x39400108u, 8, true},
            {"CAutomobile::ProcessCtrl#1",   0x4c9494ULL, 0x4c94ccULL, 0xb9400108u, 8, false},
            {"CAutomobile::ProcessCtrl#2",   0x4cc1d8ULL, 0x4cc20cULL, 0xb9400108u, 8, false},
            {"CAutomobile::AddWheelDirt",    0x4cfad0ULL, 0x4cff08ULL, 0x39400108u, 8, true},
            {"CBike::AddWheelDirt",          0x4df888ULL, 0x4dfc88ULL, 0x39400108u, 8, true},
            {"CBoat::ProcessControl#1",      0x4e4b24ULL, 0x4e4b58ULL, 0xb9400108u, 8, false},
            {"CBoat::ProcessControl#2",      0x4e528cULL, 0x4e53f4ULL, 0xb9400108u, 8, false},
            {"CBoat::ProcessControl#3",      0x4e59acULL, 0x4e605cULL, 0x39400108u, 8, true},
            {"CHeli::ProcessControl",        0x4eeddcULL, 0ULL,        0xb9400129u, 9, false},
            {"CPlane::ProcessControl#2",     0x4f2fa4ULL, 0x4f2fb4ULL, 0xb9400108u, 8, false},
            {"CPlane::TestRocketCollision",  0x4f3aa0ULL, 0ULL,        0xb9400129u, 9, false},
            {"CTrain::ProcessControl",       0x4f5194ULL, 0x4f513cULL, 0xb9400108u, 8, false},
            {"CFerry::ProcessControl",       0x502bc8ULL, 0x502afcULL, 0xb940014au, 10, false},
            {"CExplosion::Update#1 [vis]",   0x5068acULL, 0ULL,        0x39400108u, 8, true},
            {"CExplosion::Update#2 [vis]",   0x506d1cULL, 0ULL,        0x39400108u, 8, true},
            {"CWeapon::FireInstantHit",      0x50ac30ULL, 0x50ac4cULL, 0x39400108u, 8, true},
            {"CWeapon::FireInstantHitCar",   0x50db2cULL, 0x50db38ULL, 0x39400108u, 8, true},
        };

        uint8_t* near_page = alloc_near_stub_page(load_bias);
        if (!near_page) {
            std::cerr << "  [PhysicsTiming] Failed to allocate near RWX page for 30 Hz sites.\n";
        } else {
            const uint64_t page_va = reinterpret_cast<uint64_t>(near_page);
            const uint64_t tick_va = reinterpret_cast<uint64_t>(&g_tick_word_30hz);
            size_t installed = 0;
            size_t slot = 0;
            for (const auto& s : kFrameCounterSites) {
                const uint64_t load_va = load_bias + s.load_rva;
                const uint32_t actual = *reinterpret_cast<const uint32_t*>(load_va);
                if (actual != s.expected_insn) {
                    std::cerr << "  [PhysicsTiming] 30Hz site mismatch for " << s.name << " (got 0x"
                              << std::hex << actual << std::dec << "); skipped.\n";
                    continue;
                }
                const uint64_t stub_va = page_va + slot * 32ULL;
                const uint64_t skip_va = s.skip_rva ? (load_bias + s.skip_rva) : 0ULL;
                const auto b_stub = encode_arm64_b(load_va, stub_va);
                uint32_t words[8]{};
                if (!b_stub || !emit_30hz_site_stub(stub_va, load_va, skip_va, tick_va, s.reg, s.is_byte, words)) {
                    std::cerr << "  [PhysicsTiming] 30Hz branch out of range for " << s.name << "; skipped.\n";
                    continue;
                }
                std::memcpy(near_page + slot * 32ULL, words, sizeof(words));
                cpu.invalidate_cache(stub_va, sizeof(words));
                const uint32_t patch_word = *b_stub;
                patch_bytes(cpu, load_va, &patch_word, sizeof(patch_word));
                ++installed;
                ++slot;
            }
            std::cout << "  - Applied 30 Hz m_FrameCounter sites: " << installed << "/"
                      << std::size(kFrameCounterSites) << ".\n";
        }
    }

    // 11. Opt-in 30 Hz CTheScripts::Process gate (LCS_SCRIPTS_30HZ=1) for A/B testing WAIT 0 mission loops.
    if (const char* e = std::getenv("LCS_SCRIPTS_30HZ"); e && std::strcmp(e, "1") == 0) {
        constexpr uint64_t kScriptsProcessGotRva = 0x8029b8ULL;
        auto* got_slot = reinterpret_cast<uint64_t*>(load_bias + kScriptsProcessGotRva);
        const uint64_t orig_scripts_process = *got_slot;
        if (orig_scripts_process) {
            const uint64_t hle_va = lcs::cpu::HLEManager::instance().register_function(
                "__lcs_scripts_process_30hz", [&cpu, orig_scripts_process](const uint64_t*) -> uint64_t {
                    if (should_run_30hz_scripts(g_tick_word_30hz, true)) {
                        cpu.call_nested(orig_scripts_process, {});
                    }
                    return 0;
                });
            patch_bytes(cpu, load_bias + kScriptsProcessGotRva, &hle_va, sizeof(hle_va));
            std::cout << "  - Applied opt-in 30 Hz CTheScripts::Process gate (LCS_SCRIPTS_30HZ=1).\n";
        } else {
            std::cerr << "  [PhysicsTiming] CTheScripts::Process GOT slot is null; 30 Hz script gate not applied.\n";
        }
    }

    // 12. Frame-rate independent particle animation & vehicle exhaust smoke (LCS_PARTICLE_30HZ=0 to disable).
    //     CParticle::Update runs size expansion (0x48cff0), fade-to-black / alpha-fade / sprite anim /
    //     rotation (0x48d500 & 0x48d224) per frame without ms_fTimeStep, and CAutomobile/CBike::PreRender
    //     roll exhaust-fumes emission (0x4d0db4, 0x4d4238, 0x4e2140) every frame -> 2.5-4x accelerated
    //     exhaust smoke at 75-120 fps. Scale expansion smoothly by ms_fTimeStep * 0.6 and gate the
    //     integer particle steps & exhaust rolls to the shared 30 Hz accumulator (g_tick_word_30hz).
    if (const char* e = std::getenv("LCS_PARTICLE_30HZ"); !(e && e[0] == '0')) {
        uint8_t* ppage = alloc_near_stub_page(load_bias);
        if (!ppage) {
            std::cerr << "  [PhysicsTiming] Failed to allocate near RWX page for particle 30 Hz fix.\n";
        } else {
            const uint64_t page_va = reinterpret_cast<uint64_t>(ppage);
            const uint64_t tick_va = reinterpret_cast<uint64_t>(&g_tick_word_30hz);
            size_t slot = 0;
            size_t installed = 0;

            // 12a. CParticle::Update size expansion: scale m_fExpansionRate (s0) by ms_fTimeStep * 0.6f.
            {
                const uint64_t site_va = load_bias + 0x48cff0ULL;
                const uint32_t expected = 0x2d460281u; // ldp s1, s0, [x20, #0x30]
                if (*reinterpret_cast<const uint32_t*>(site_va) == expected) {
                    const uint64_t stub_va = page_va + slot * 32ULL;
                    const auto b_stub = encode_arm64_b(site_va, stub_va);
                    const auto b_back = encode_arm64_b(stub_va + 0x14ULL, site_va + 4ULL);
                    if (b_stub && b_back) {
                        uint32_t w[8] = {
                            0x2d460281u, // 0x00: ldp  s1, s0, [x20, #0x30]
                            0xbd4002e2u, // 0x04: ldr  s2, [x23] (CTimer::ms_fTimeStep)
                            0x1c000083u, // 0x08: ldr  s3, [pc, #0x10] (0x18: 0.6f)
                            0x1e230842u, // 0x0c: fmul s2, s2, s3
                            0x1e220800u, // 0x10: fmul s0, s0, s2
                            *b_back,     // 0x14: b    0x48cff4
                            0x3f19999au, // 0x18: 0.6f (30/50 = 1/kPs2TimeStep)
                            0xd503201fu, // 0x1c: nop
                        };
                        std::memcpy(ppage + slot * 32ULL, w, sizeof(w));
                        cpu.invalidate_cache(stub_va, sizeof(w));
                        const uint32_t pw = *b_stub;
                        patch_bytes(cpu, site_va, &pw, sizeof(pw));
                        ++slot; ++installed;
                    }
                }
            }

            // 12b. CParticle::Update fade/anim/rot main entry (0x48d500): mov w8, wzr then 30 Hz gate -> skip to 0x48d5c4.
            {
                const uint64_t site_va = load_bias + 0x48d500ULL;
                const uint64_t skip_va = load_bias + 0x48d5c4ULL;
                if (*reinterpret_cast<const uint32_t*>(site_va) == 0x2a1f03e8u) {
                    const uint64_t stub_va = page_va + slot * 32ULL;
                    const auto b_stub = encode_arm64_b(site_va, stub_va);
                    const auto b_cont = encode_arm64_b(stub_va + 0x10ULL, site_va + 4ULL);
                    const auto b_skip = encode_arm64_b(stub_va + 0x14ULL, skip_va);
                    if (b_stub && b_cont && b_skip) {
                        uint32_t w[8] = {
                            0x2a1f03e8u, // 0x00: mov w8, wzr
                            0x580000a9u, // 0x04: ldr x9, [pc, #0x14] (0x18)
                            0xb9400129u, // 0x08: ldr w9, [x9]
                            0x36f80049u, // 0x0c: tbz w9, #31, +8 (0x14)
                            *b_cont,     // 0x10: b   0x48d504
                            *b_skip,     // 0x14: b   0x48d5c4
                            static_cast<uint32_t>(tick_va),
                            static_cast<uint32_t>(tick_va >> 32),
                        };
                        std::memcpy(ppage + slot * 32ULL, w, sizeof(w));
                        cpu.invalidate_cache(stub_va, sizeof(w));
                        const uint32_t pw = *b_stub;
                        patch_bytes(cpu, site_va, &pw, sizeof(pw));
                        ++slot; ++installed;
                    }
                }
            }

            // 12c. 30 Hz gate for alt particle fade entry (0x48d224) and exhaust fumes rolls (CAutomobile + CBike).
            struct ParticleGateSite {
                const char* name;
                uint64_t site_rva;
                uint64_t skip_rva;
                uint32_t expected_insn;
                uint32_t scratch_reg;
            };
            static constexpr ParticleGateSite kGateSites[] = {
                {"CParticle::Update#alt",        0x48d224ULL, 0x48d5c4ULL, 0x79c07289u, 9u},
                {"CAutomobile::PreRender#exh1",  0x4d0db4ULL, 0x4d07b8ULL, 0x529999a8u, 8u},
                {"CAutomobile::PreRender#exh2",  0x4d4238ULL, 0x4d07b8ULL, 0x911403e1u, 8u},
                {"CBike::PreRender#exh",         0x4e2140ULL, 0x4e2194ULL, 0x2f00e400u, 8u},
            };
            for (const auto& gs : kGateSites) {
                const uint64_t site_va = load_bias + gs.site_rva;
                const uint64_t skip_va = load_bias + gs.skip_rva;
                if (*reinterpret_cast<const uint32_t*>(site_va) != gs.expected_insn) {
                    std::cerr << "  [PhysicsTiming] Particle gate mismatch for " << gs.name << "; skipped.\n";
                    continue;
                }
                const uint64_t stub_va = page_va + slot * 32ULL;
                const auto b_stub = encode_arm64_b(site_va, stub_va);
                const auto b_cont = encode_arm64_b(stub_va + 0x10ULL, site_va + 4ULL);
                const auto b_skip = encode_arm64_b(stub_va + 0x14ULL, skip_va);
                if (!b_stub || !b_cont || !b_skip) continue;
                const uint32_t r = gs.scratch_reg;
                uint32_t w[8] = {
                    0x580000c0u | r,                // 0x00: ldr xR, [pc, #0x18] (0x18)
                    0xb9400000u | (r << 5) | r,     // 0x04: ldr wR, [xR]
                    0x36f80060u | r,                // 0x08: tbz wR, #31, +12 (0x14)
                    gs.expected_insn,               // 0x0c: original instruction
                    *b_cont,                        // 0x10: b   site+4
                    *b_skip,                        // 0x14: b   skip_va
                    static_cast<uint32_t>(tick_va),
                    static_cast<uint32_t>(tick_va >> 32),
                };
                std::memcpy(ppage + slot * 32ULL, w, sizeof(w));
                cpu.invalidate_cache(stub_va, sizeof(w));
                const uint32_t pw = *b_stub;
                patch_bytes(cpu, site_va, &pw, sizeof(pw));
                ++slot; ++installed;
            }
            std::cout << "  - Applied 30 Hz particle animation & exhaust smoke sites: " << installed << "/6.\n";

            // 12d. No exhaust smoke from a vehicle nobody drives (status 4, abandoned): the game never clears the
            //      engine flag when its driver gets out. Runs before the 30 Hz gate; x19 = vehicle at both sites.
            size_t parked = 0;
            for (const auto& gs : {kGateSites[1], kGateSites[3]}) {
                const uint64_t site_va = load_bias + gs.site_rva;
                const uint64_t stub_va = page_va + slot * 32ULL;
                const uint32_t cur = *reinterpret_cast<const uint32_t*>(site_va);
                if ((cur >> 26) != 0x05u) continue;  // the gate above is not in place
                const int64_t gate_off = static_cast<int64_t>(static_cast<int32_t>(cur << 6) >> 6) * 4;
                const auto b_stub = encode_arm64_b(site_va, stub_va);
                const auto b_gate = encode_arm64_b(stub_va + 0x10ULL, site_va + static_cast<uint64_t>(gate_off));
                const auto b_skip = encode_arm64_b(stub_va + 0x14ULL, load_bias + gs.skip_rva);
                if (!b_stub || !b_gate || !b_skip) continue;
                const uint32_t w[8] = {
                    0xb9405a68u, // 0x00: ldr  w8, [x19, #0x58]
                    0x53042108u, // 0x04: ubfx w8, w8, #4, #5 (status)
                    0x7100111fu, // 0x08: cmp  w8, #4
                    0x54000040u, // 0x0c: b.eq 0x14
                    *b_gate,     // 0x10: b    30 Hz gate
                    *b_skip,     // 0x14: b    skip_va
                    0xd503201fu, 0xd503201fu,
                };
                std::memcpy(ppage + slot * 32ULL, w, sizeof(w));
                cpu.invalidate_cache(stub_va, sizeof(w));
                const uint32_t pw = *b_stub;
                patch_bytes(cpu, site_va, &pw, sizeof(pw));
                ++slot; ++parked;
            }
            std::cout << "  - Applied no exhaust smoke from abandoned vehicles: " << parked << "/2.\n";
        }
    }
#else
    (void)image_game; (void)cpu;
#endif
}

} // namespace lcs::game
