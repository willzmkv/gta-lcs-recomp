// From a car, a boat or a bike, DoDriveByShootings fires again at the first frame after the gun's firing rate has passed
// (59 ms for the Uzi). The PS2 ran at 30 frames per second, so there the time between two shots was always a whole
// number of 1/30 s: 67 ms for the Uzi, 100 ms for the MP5 (89 ms). With more frames per second the guns are faster.
// enhance.driveby_rate = 0 keeps the PS2's pace at any frame rate; 1 leaves the gun's own rate.
//
// DoDriveByShootings asks CPad::GetCarGunFired for the button, then fires if now > weapon.timer, then sets the timer to
// now + firing rate. CWeapon::FireFromCar tells which weapon fired and when; the next GetCarGunFired moves the timer.
#include "game/lcs_driveby.h"

#include "cpu/callbacks.h"
#include "cpu/dynarmic_core.h"
#include "cpu/elf_loader.h"
#include "settings/settings.h"

#include <cmath>
#include <cstdint>
#include <cstdlib>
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
namespace {

constexpr uint64_t kGotFireFromCarRva = 0x807788ULL;     // CWeapon::FireFromCar(CVehicle*, bool, bool)
constexpr uint64_t kGotGetCarGunFiredRva = 0x801bc0ULL;  // CPad::GetCarGunFired()

// CWeapon: +0x00 type, +0x10 the time of the next shot (ms)
constexpr uint64_t kWeaponTimerOff = 0x10;
constexpr uint64_t kInfoRateOff = 0x08;  // CWeaponInfo: firing rate (ms)
constexpr double kPs2Frame = 1000.0 / 30.0;

// Game thread only.
struct Shot {
    uint64_t weapon = 0;   // the weapon that fired last from a vehicle
    double due = 0.0;      // when it may fire again, in ms
    bool pending = false;  // its timer has the game's own rate
};
Shot g_shot;
lcs::cpu::DynarmicCore* g_cpu = nullptr;
uint64_t g_time_ms = 0;          // CTimer::m_snTimeInMilliseconds
uint64_t g_get_weapon_info = 0;  // CWeaponInfo::GetWeaponInfo(eWeaponType)

void on_fire(uint64_t weapon) {
    if (!weapon) return;
    const uint32_t now = *reinterpret_cast<const uint32_t*>(g_time_ms);
    static const bool s_log = std::getenv("LCS_DIAG_DRIVEBY") != nullptr;
    if (s_log) std::cout << "[DriveBy] shot at " << now << " ms\n" << std::flush;
    g_shot.pending = false;
    if (lcs::settings::get().driveby_rate != 0) return;
    const uint64_t info = g_cpu->call_nested(g_get_weapon_info, {*reinterpret_cast<const uint32_t*>(weapon)});
    if (!info) return;
    // It fires at the first frame with now > timer: the first whole frame after the rate has passed.
    const double rate = *reinterpret_cast<const uint32_t*>(info + kInfoRateOff);
    const double interval = (std::floor(rate / kPs2Frame) + 1.0) * kPs2Frame;
    // Counted from when the shot was due, not from the frame it came in: the pace is exact at any frame rate.
    const bool burst = g_shot.weapon == weapon && now + 1.0 >= g_shot.due && now < g_shot.due + interval;
    g_shot = {weapon, (burst ? g_shot.due : now) + interval, true};
}

void on_trigger() {
    if (!g_shot.pending) return;
    g_shot.pending = false;
    // One millisecond before, for the comparison, and one for the clock's whole milliseconds.
    *reinterpret_cast<uint32_t*>(g_shot.weapon + kWeaponTimerOff) = static_cast<uint32_t>(g_shot.due) - 1u;
}

} // namespace

void install_driveby_rate(const lcs::cpu::ElfImage& image_game, lcs::cpu::DynarmicCore& cpu) {
    g_cpu = &cpu;
    g_time_ms = image_game.find_symbol("_ZN6CTimer22m_snTimeInMillisecondsE");
    g_get_weapon_info = image_game.find_symbol("_ZN11CWeaponInfo13GetWeaponInfoE11eWeaponType");
    if (!g_time_ms || !g_get_weapon_info) {
        std::cerr << "[DriveBy] Weapon symbols not found: the drive-by rate stays the game's.\n";
        return;
    }
    auto* page = static_cast<uint8_t*>(VirtualAlloc(nullptr, 0x1000, MEM_RESERVE | MEM_COMMIT, PAGE_EXECUTE_READWRITE));
    if (!page) return;
    std::memset(page, 0, 0x1000);

    auto& hle = lcs::cpu::HLEManager::instance();
    // pre(x0..x3), then the game's function with its own arguments.
    static constexpr uint32_t kStub[10] = {
        0xa9bd7bfdu, // 0x00: stp x29, x30, [sp, #-0x30]!
        0xa90107e0u, // 0x04: stp x0, x1, [sp, #0x10]
        0xa9020fe2u, // 0x08: stp x2, x3, [sp, #0x20]
        0x580000f0u, // 0x0c: ldr x16, #0x28 (pre)
        0xd63f0200u, // 0x10: blr x16
        0xa94107e0u, // 0x14: ldp x0, x1, [sp, #0x10]
        0xa9420fe2u, // 0x18: ldp x2, x3, [sp, #0x20]
        0xa8c37bfdu, // 0x1c: ldp x29, x30, [sp], #0x30
        0x58000090u, // 0x20: ldr x16, #0x30 (orig)
        0xd61f0200u, // 0x24: br x16
    };
    struct Hook { uint64_t got_rva; const char* symbol; uint64_t pre; };
    const Hook hooks[] = {
        {kGotFireFromCarRva, "_ZN7CWeapon11FireFromCarEP8CVehiclebb",
         hle.register_function("__lcs_driveby_fire", [](const uint64_t* a) -> uint64_t { on_fire(a[0]); return 0; })},
        {kGotGetCarGunFiredRva, "_ZN4CPad14GetCarGunFiredEv",
         hle.register_function("__lcs_driveby_trigger", [](const uint64_t*) -> uint64_t { on_trigger(); return 0; })},
    };
    for (size_t i = 0; i < std::size(hooks); ++i) {
        const uint64_t slot = image_game.get_load_bias() + hooks[i].got_rva;
        const uint64_t expected = image_game.find_symbol(hooks[i].symbol);
        const uint64_t current = *reinterpret_cast<const uint64_t*>(slot);
        if (!expected || (current && current != expected)) {
            std::cerr << "[DriveBy] GOT slot for " << hooks[i].symbol << " does not match; skipped.\n";
            return;
        }
        uint8_t* stub = page + i * 0x40;
        const uint64_t literals[2] = {hooks[i].pre, expected};
        std::memcpy(stub, kStub, sizeof(kStub));
        std::memcpy(stub + 0x28, literals, sizeof(literals));
        const uint64_t target = reinterpret_cast<uint64_t>(stub);
        cpu.invalidate_cache(target, 0x40);
        DWORD prot = 0;
        VirtualProtect(reinterpret_cast<void*>(slot), 8, PAGE_EXECUTE_READWRITE, &prot);
        std::memcpy(reinterpret_cast<void*>(slot), &target, 8);
        VirtualProtect(reinterpret_cast<void*>(slot), 8, prot, &prot);
        cpu.invalidate_cache(slot, 8);
    }
    std::cout << "  - Drive-by rate hooks installed.\n";
}

} // namespace lcs::game
