#include "lcs_tyres.h"

// CWeapon::DoBulletImpact bursts the tyre a bullet hits, but the tyres are only in the bullet's way while
// CWorld::bIncludeCarTyres is set, and the game sets it for the first person weapons alone (FireM16_1stPerson): from
// behind the shoulder every bullet went through them, and a tyre only burst by the dice CVehicle::InflictDamage throws for
// a hit on the body. Here it is also set while the player fires the other ways. The pellets of a shotgun do not go
// through DoBulletImpact: their own lines (CWeapon::DoShotgunFire) are looked at after the game has drawn them.

#include "cpu/callbacks.h"
#include "cpu/dynarmic_core.h"
#include "cpu/elf_loader.h"
#include "game/lcs_gore.h"
#include "game/near_stub_page.h"

#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <iostream>
#include <string>
#include <utility>

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#else
#include "core/win32_compat.h"
#endif

namespace lcs::game {

namespace {

template <typename T>
T& at(uint64_t address) { return *reinterpret_cast<T*>(address); }

struct Fire { uint64_t slot; const char* symbol; const char* name; uint64_t original; };
Fire g_fires[] = {
    {0x805898, "_ZN7CWeapon14FireInstantHitEP7CEntityP7CVector", "__lcs_tyres_hit", 0},
    {0x807720, "_ZN7CWeapon11FireShotgunEP7CEntityP7CVector", "__lcs_tyres_shotgun", 0},
    {0x807790, "_ZN7CWeapon21FireInstantHitFromCarEP8CVehiclebb", "__lcs_tyres_car", 0},
};

lcs::cpu::DynarmicCore* g_cpu = nullptr;
uint64_t g_include = 0, g_find_player = 0, g_find_vehicle = 0;

// LCS_DIAG_TYRES: puts a car across the camera's line at every shot, a wheel right on it. "original": without the fix.
// Goes with LCS_DIAG_CROUCH=weapon:s.
struct Test { bool on = false, original = false; uint64_t pool = 0, wheel = 0, moved = 0, status = 0; bool seen = false; float hit[3] = {}; } g_test;

uint64_t test_car() {
    const uint64_t pool = at<uint64_t>(g_test.pool);
    for (int i = 0; pool && i < at<int32_t>(pool + 0x10); ++i)
        if (!(at<uint8_t>(at<uint64_t>(pool + 8) + i) & 0x80))
            if (const uint64_t car = at<uint64_t>(pool) + 0x7b0ULL * i; at<int16_t>(car + 0x7c) == 152) return car;
    return 0;
}

void test_saw(uint64_t point) { // where the first bullet ended
    if (!std::exchange(g_test.seen, true)) std::memcpy(g_test.hit, reinterpret_cast<const void*>(point), sizeof g_test.hit);
}

std::string tyres_of(uint64_t car) {
    std::string text;
    for (uint64_t i = 0; i < 4; ++i) text += std::to_string(g_cpu->call_nested(g_test.status, {car + 0x3b0, i}) & 0xff);
    return text;
}

void aim_at_wheel(uint64_t car, uint64_t muzzle) {
    if (!g_test.seen) return; // the first shot shows where the bullets go
    const float *from = &at<float>(muzzle), *to = g_test.hit;
    float front[3];
    const float length = std::hypot(to[0] - from[0], to[1] - from[1], to[2] - from[2]);
    for (int i = 0; i < 3; ++i) front[i] = (to[i] - from[i]) / length;
    const float flat = std::hypot(front[0], front[1]), x = front[0] / flat, y = front[1] / flat;
    alignas(16) uint8_t shape[0x100] = {}; // a CColModel: +0x30 how many spheres fit, +0x40 where they go
    alignas(16) float wheels[6][8] = {};   // centre, radius, ...
    *reinterpret_cast<uint16_t*>(shape + 0x30) = 6;
    *reinterpret_cast<uint64_t*>(shape + 0x40) = reinterpret_cast<uint64_t>(wheels);
    g_cpu->call_nested(g_test.wheel, {car, reinterpret_cast<uint64_t>(shape)});
    const float* wheel = wheels[0];
    float* m = &at<float>(car + 0x10);
    const float side = wheel[0] < 0 ? 1.0f : -1.0f; // that wheel towards the camera
    const float right[3] = {x * side, y * side, 0}, forward[3] = {-y * side, x * side, 0};
    for (int i = 0; i < 3; ++i) {
        m[i] = right[i], m[4 + i] = forward[i], m[8 + i] = i == 2 ? 1.0f : 0.0f;
        m[12 + i] = to[i] - front[i] * 4.0f - right[i] * wheel[0] - forward[i] * wheel[1] - (i == 2 ? wheel[2] : 0.0f);
    }
    g_cpu->call_nested(g_test.moved, {car});
    at<float>(car + 0xa0) = at<float>(car + 0xa4) = at<float>(car + 0xa8) = 0;
}

void put(lcs::cpu::DynarmicCore& cpu, uint64_t slot, uint64_t target) {
    DWORD prot = 0;
    VirtualProtect(reinterpret_cast<void*>(slot), 8, PAGE_EXECUTE_READWRITE, &prot);
    std::memcpy(reinterpret_cast<void*>(slot), &target, 8);
    VirtualProtect(reinterpret_cast<void*>(slot), 8, prot, &prot);
    cpu.invalidate_cache(slot, 8);
}

bool g_player_fires = false;
uint64_t g_line[4]; // of the line being drawn: return address, CColPoint, where the entity goes, result

// A pellet's line has ended: CWorld::ProcessLineOfSight(from, to, point, entity, ...).
uint64_t on_pellet(const uint64_t*) {
    if (g_test.on && g_player_fires && (g_line[3] & 1)) test_saw(g_line[1]);
    const uint64_t entity = g_player_fires && (g_line[3] & 1) ? at<uint64_t>(g_line[2]) : 0;
    if (!entity || (at<uint32_t>(entity + 0x58) & 0xe) != 4) return 0; // a vehicle
    const uint8_t piece = at<uint8_t>(g_line[1] + 0x27);
    if (g_test.on) std::cout << "[Tyres] piece " << static_cast<int>(piece) << "\n";
    if (piece >= 13 && piece <= 16) g_cpu->call_nested(at<uint64_t>(at<uint64_t>(entity) + 0x128), {entity, piece, 1}); // BurstTyre
    return 0;
}

bool watch_pellets(const lcs::cpu::ElfImage& image_game, lcs::cpu::DynarmicCore& cpu) {
    const uint64_t bias = image_game.get_load_bias(), line = image_game.find_symbol("_ZN6CWorld18ProcessLineOfSightERK7CVectorS2_R9CColPointRP7CEntitybbbbbbbbb");
    const uint64_t calls[] = {bias + 0x511864, bias + 0x511a08}, plt = bias + 0x7cb610;
    const auto branch = [](uint64_t from, uint64_t to) { return 0x94000000u | (static_cast<uint32_t>(static_cast<int64_t>(to - from) / 4) & 0x3ffffffu); };
    for (const uint64_t call : calls)
        if (!line || at<uint32_t>(call) != branch(call, plt)) return false;
    uint8_t* page = alloc_near_stub_page(calls[0]);
    if (!page) return false;
    // The stack is left alone: half of the arguments are there.
    static constexpr uint32_t kStub[] = {
        0x58000250u, // 0x00: ldr x16, #0x48 (g_line)
        0xa9000a1eu, // 0x04: stp x30, x2, [x16]
        0xf9000a03u, // 0x08: str x3, [x16, #0x10]
        0x58000230u, // 0x0c: ldr x16, #0x44 (the game's)
        0xd63f0200u, // 0x10: blr x16
        0x580001b0u, // 0x14: ldr x16, #0x34 (g_line)
        0xf9000e00u, // 0x18: str x0, [x16, #0x18]
        0x580001f0u, // 0x1c: ldr x16, #0x3c (on_pellet)
        0xd63f0200u, // 0x20: blr x16
        0x58000130u, // 0x24: ldr x16, #0x24 (g_line)
        0xf9400e00u, // 0x28: ldr x0, [x16, #0x18]
        0xf940021eu, // 0x2c: ldr x30, [x16]
        0xd65f03c0u, // 0x30: ret
    };
    std::memcpy(page, kStub, sizeof kStub);
    const uint64_t words[] = {reinterpret_cast<uint64_t>(g_line), line, lcs::cpu::HLEManager::instance().register_function("__lcs_tyres_pellet", on_pellet)};
    std::memcpy(page + 0x48, words, sizeof words);
    cpu.invalidate_cache(reinterpret_cast<uint64_t>(page), 0x1000);
    for (const uint64_t call : calls) {
        DWORD prot = 0;
        VirtualProtect(reinterpret_cast<void*>(call), 4, PAGE_EXECUTE_READWRITE, &prot);
        at<uint32_t>(call) = branch(call, reinterpret_cast<uint64_t>(page));
        VirtualProtect(reinterpret_cast<void*>(call), 4, prot, &prot);
        cpu.invalidate_cache(call, 4);
    }
    return true;
}

uint64_t on_fire(const Fire& fire, const uint64_t* a, bool player) {
    g_player_fires = player;
    const uint64_t car = g_test.on && player ? test_car() : 0;
    if (car && a[2] && a[1] != g_cpu->call_nested(g_find_vehicle, {})) aim_at_wheel(car, a[2]);
    const std::string before = car ? tyres_of(car) : "";
    at<uint8_t>(g_include) = player && !g_test.original ? 1 : 0;
    const uint64_t fired = g_cpu->call_nested(fire.original, {a[0], a[1], a[2], a[3]});
    at<uint8_t>(g_include) = 0;
    g_player_fires = false;
    if (car) std::cout << "[Tyres] weapon " << at<int32_t>(a[0]) << ": " << before << " -> " << tyres_of(car) << "\n" << std::flush;
    return fired;
}

} // namespace

void install_tyres(const lcs::cpu::ElfImage& image_game, lcs::cpu::DynarmicCore& cpu) {
    const uint64_t bias = image_game.get_load_bias();
    g_cpu = &cpu;
    g_include = image_game.find_symbol("_ZN6CWorld16bIncludeCarTyresE");
    g_find_player = image_game.find_symbol("_Z13FindPlayerPedv");
    g_find_vehicle = image_game.find_symbol("_Z17FindPlayerVehiclev");
    bool found = g_include && g_find_player && g_find_vehicle;
    for (Fire& fire : g_fires) {
        fire.original = image_game.find_symbol(fire.symbol);
        found = found && fire.original && at<uint64_t>(bias + fire.slot) == fire.original;
    }
    if (!found) {
        std::cerr << "[Tyres] Symbols not found: bullets go through tyres.\n";
        return;
    }
    if (const char* diag = std::getenv("LCS_DIAG_TYRES")) {
        g_test = {true, !std::strcmp(diag, "original"), image_game.find_symbol("_ZN6CPools15ms_pVehiclePoolE"), 
                  image_game.find_symbol("_ZN11CAutomobile18SetUpWheelColModelEP9CColModel"), image_game.find_symbol("_ZN9CPhysical12RemoveAndAddEv"),
                  image_game.find_symbol("_ZN14CDamageManager14GetWheelStatusEi")};
        g_test.on = g_test.pool && g_test.wheel && g_test.moved && g_test.status;
        // Before CWeapon::DoBulletImpact(shooter, victim, from, to, point, ahead).
        const uint64_t slot = bias + 0x807778;
        auto* page = static_cast<uint8_t*>(VirtualAlloc(nullptr, 0x1000, MEM_RESERVE | MEM_COMMIT, PAGE_EXECUTE_READWRITE));
        if (g_test.on && page) {
            std::memset(page, 0, 0x1000);
            gore::write_stub(page, lcs::cpu::HLEManager::instance().register_function("__lcs_tyres_impact", [](const uint64_t* a) -> uint64_t {
                if (a[5]) test_saw(a[5]);
                if (a[5]) std::cout << "[Tyres] piece " << static_cast<int>(at<uint8_t>(a[5] + 0x27)) << "\n";
                return 0;
            }), at<uint64_t>(slot));
            put(cpu, slot, reinterpret_cast<uint64_t>(page));
        }
    }
    auto& hle = lcs::cpu::HLEManager::instance();
    const uint64_t hooks[] = {
        hle.register_function(g_fires[0].name, [](const uint64_t* a) -> uint64_t { return on_fire(g_fires[0], a, a[1] && a[1] == g_cpu->call_nested(g_find_player, {})); }),
        hle.register_function(g_fires[1].name, [](const uint64_t* a) -> uint64_t { return on_fire(g_fires[1], a, a[1] && a[1] == g_cpu->call_nested(g_find_player, {})); }),
        hle.register_function(g_fires[2].name, [](const uint64_t* a) -> uint64_t { return on_fire(g_fires[2], a, a[1] && a[1] == g_cpu->call_nested(g_find_vehicle, {})); }),
    };
    for (int i = 0; i < 3; ++i) put(cpu, bias + g_fires[i].slot, hooks[i]);
    if (!watch_pellets(image_game, cpu)) std::cerr << "[Tyres] CWeapon::DoShotgunFire differs: shotguns do not burst tyres.\n";
}

} // namespace lcs::game
