#include "lcs_tyres.h"

// CWeapon::DoBulletImpact bursts the tyre a bullet hits, but the tyres are only in the bullet's way while
// CWorld::bIncludeCarTyres is set, and the game sets it for the first person weapons alone (FireM16_1stPerson): from
// behind the shoulder every bullet went through them, and a tyre only burst by the dice CVehicle::InflictDamage throws for
// a hit on the body. Here it is also set while the player fires the other ways. The pellets of a shotgun do not go
// through DoBulletImpact: their own lines (CWeapon::DoShotgunFire) are looked at after the game has drawn them.

#include "cpu/callbacks.h"
#include "cpu/dynarmic_core.h"
#include "cpu/elf_loader.h"
#include "game/lcs_car_dents.h"
#include "game/lcs_gore.h"
#include "game/lcs_vehicle_shots.h"
#include "game/near_stub_page.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <iostream>
#include <string>
#include <utility>
#include <vector>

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

using gore::Vec;

template <typename T>
T& at(uint64_t address) { return *reinterpret_cast<T*>(address); }

struct Fire { uint64_t slot; const char* symbol; const char* name; uint64_t original; };
Fire g_fires[] = {
    {0x805898, "_ZN7CWeapon14FireInstantHitEP7CEntityP7CVector", "__lcs_tyres_hit", 0},
    {0x807720, "_ZN7CWeapon11FireShotgunEP7CEntityP7CVector", "__lcs_tyres_shotgun", 0},
    {0x807790, "_ZN7CWeapon21FireInstantHitFromCarEP8CVehiclebb", "__lcs_tyres_car", 0},
    {0x807728, "_ZN7CWeapon17FireM16_1stPersonEP7CEntity", "__lcs_tyres_first_person", 0},
};

lcs::cpu::DynarmicCore* g_cpu = nullptr;
uint64_t g_weapon_info = 0, g_include = 0, g_find_player = 0, g_find_vehicle = 0;

// LCS_DIAG_TYRES: puts a car across the camera's line at every shot, a wheel right on it. "original": without the fix.
// Goes with LCS_DIAG_CROUCH=weapon:s.
struct Test { uint64_t line = 0, on_screen = 0, peds = 0, teleport = 0; bool on = false, original = false; uint64_t pool = 0, wheel = 0, moved = 0, status = 0; bool seen = false; float hit[3] = {}; bool range = false, people = false; uint64_t clear = 0; float from[3] = {}, to[3] = {}; } g_test;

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
uint64_t g_line[6]; // of the line being drawn: return address, CColPoint, where the entity goes, result, from, to

// A pellet's line has ended: CWorld::ProcessLineOfSight(from, to, point, entity, ...).
uint64_t on_pellet(const uint64_t*) {
    if (g_test.range) {
        std::memcpy(g_test.from, reinterpret_cast<const void*>(g_line[4]), sizeof g_test.from);
        std::memcpy(g_test.to, reinterpret_cast<const void*>(g_line[5]), sizeof g_test.to);
        return 0;
    }
    if (g_test.on && g_player_fires && (g_line[3] & 1)) test_saw(g_line[1]);
    const uint64_t entity = g_player_fires && (g_line[3] & 1) ? at<uint64_t>(g_line[2]) : 0;
    if (!entity || (at<uint32_t>(entity + 0x58) & 0xe) != 4) return 0; // a vehicle
    const uint8_t piece = at<uint8_t>(g_line[1] + 0x27);
    if (g_test.on) std::cout << "[Tyres] piece " << static_cast<int>(piece) << "\n";
    dent_by_pellet(entity, g_line[1], &at<float>(g_line[4]));
    vehicle_shots::through_glass(entity, &at<float>(g_line[4]), &at<float>(g_line[5]));
    if (piece >= 13 && piece <= 16) g_cpu->call_nested(at<uint64_t>(at<uint64_t>(entity) + 0x128), {entity, piece, 1}); // BurstTyre
    return 0;
}

bool watch_pellets(const lcs::cpu::ElfImage& image_game, lcs::cpu::DynarmicCore& cpu) {
    const uint64_t bias = image_game.get_load_bias(), line = image_game.find_symbol("_ZN6CWorld18ProcessLineOfSightERK7CVectorS2_R9CColPointRP7CEntitybbbbbbbbb");
    std::vector<uint64_t> calls{bias + 0x511864, bias + 0x511a08};
    const uint64_t plt = bias + 0x7cb610;
    if (g_test.range) calls.insert(calls.end(), {bias + 0x50a3d4, bias + 0x50a550, bias + 0x50a9bc, bias + 0x50ab00}); // CWeapon::FireInstantHit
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
        0xa9020600u, // 0x0c: stp x0, x1, [x16, #0x20]
        0x58000210u, // 0x10: ldr x16, #0x40 (the game's)
        0xd63f0200u, // 0x14: blr x16
        0x58000190u, // 0x18: ldr x16, #0x30 (g_line)
        0xf9000e00u, // 0x1c: str x0, [x16, #0x18]
        0x580001d0u, // 0x20: ldr x16, #0x38 (on_pellet)
        0xd63f0200u, // 0x24: blr x16
        0x58000110u, // 0x28: ldr x16, #0x20 (g_line)
        0xf9400e00u, // 0x2c: ldr x0, [x16, #0x18]
        0xf940021eu, // 0x30: ldr x30, [x16]
        0xd65f03c0u, // 0x34: ret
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

// Somebody not drawn yet has the bones where the model was made: no use as a target.
bool bones_with(uint64_t ped) {
    gore::Skeleton s;
    const float* b = gore::skeleton_of(ped, s);
    const int pelvis = b ? std::max(0, s.index(1)) * 16 + 12 : 0;
    return b && gore::length(Vec{b[pelvis], b[pelvis + 1], b[pelvis + 2]} - Vec{at<float>(ped + 0x40), at<float>(ped + 0x44), at<float>(ped + 0x48)}) < 2;
}

uint64_t on_fire(const Fire& fire, const uint64_t* a, bool player);
// CWorld::ProcessLineOfSight as CWeapon::FireInstantHit asks it; half of its arguments go on the stack.
bool bullet_meets(uint64_t target, const float* from, const float* to) {
    static uint32_t* s_stub = nullptr;
    if (!s_stub) {
        s_stub = static_cast<uint32_t*>(VirtualAlloc(nullptr, 0x1000, MEM_RESERVE | MEM_COMMIT, PAGE_EXECUTE_READWRITE));
        static constexpr uint32_t kCall[] = {
            0xd10143ffu, 0xa9047bfdu, 0x52800028u, 0x390003e8u, 0x390023ffu, 0x390043ffu, 0x390063e8u, 0x390083e8u, // 1, 0, 0, 1, 1
            0x52800024u, 0x52800025u, 0x52800026u, 0x52800027u, 0x580000b0u, 0xd63f0200u, 0xa9447bfdu, 0x910143ffu, 0xd65f03c0u, 0xd503201fu};
        std::memcpy(s_stub, kCall, sizeof kCall);
        s_stub[12] = 0x58000000u | (6u << 5) | 16u; // ldr x16, the function
        std::memcpy(s_stub + 18, &g_test.line, 8);
    }
    alignas(16) uint8_t point[0x40] = {};
    uint64_t entity = 0;
    g_cpu->call_nested(reinterpret_cast<uint64_t>(s_stub), {reinterpret_cast<uint64_t>(from), reinterpret_cast<uint64_t>(to), reinterpret_cast<uint64_t>(point), reinterpret_cast<uint64_t>(&entity)});
    return entity == target;
}
// Everybody around as they are: how far their bones are from where they stand, and whether a line through the chest hits.
void test_people(uint64_t player) {
    const uint64_t pool = at<uint64_t>(g_test.peds);
    const Vec me{at<float>(player + 0x40), at<float>(player + 0x44), at<float>(player + 0x48)};
    for (int i = 1; i < at<int32_t>(pool + 0x10); ++i) {
        const uint64_t ped = at<uint64_t>(pool) + 0xdc0ULL * i;
        if ((at<uint8_t>(at<uint64_t>(pool + 8) + i) & 0x80) || ped == player || at<uint32_t>(ped + 0x3dc) >= 0x36 || (at<uint8_t>(ped + 0x618) && at<uint64_t>(ped + 0x610))) continue;
        const Vec p{at<float>(ped + 0x40), at<float>(ped + 0x44), at<float>(ped + 0x48)};
        const float metres = gore::length(p - me);
        gore::Skeleton s;
        const float* b = metres < 300 ? gore::skeleton_of(ped, s) : nullptr;
        if (!b) continue;
        int hits = 0;
        for (const Vec way : {Vec{1, 0, 0}, Vec{0, 1, 0}, Vec{0.7f, 0.7f, 0}}) {
            const Vec from = p - way * 0.9f + Vec{0, 0, 0.35f}, to = p + way * 0.9f + Vec{0, 0, 0.35f};
            alignas(16) const float lf[4] = {from.x, from.y, from.z, 0}, lt[4] = {to.x, to.y, to.z, 0};
            hits += bullet_meets(ped, lf, lt);
        }
        const int pelvis = std::max(0, s.index(1));
        std::cout << "[People] " << metres << " m, bones off " << gore::length(Vec{b[pelvis * 16 + 12], b[pelvis * 16 + 13], b[pelvis * 16 + 14]} - p) << ", hits " << hits << " screen " << (g_cpu->call_nested(g_test.on_screen, {ped}) & 1) << " state " << at<uint32_t>(ped + 0x3dc) << " flags " << std::hex << at<uint64_t>(ped + 0x58) << std::dec << "\n";
    }
    std::cout << std::flush;
}

// LCS_DIAG_TYRES=range: the line of every gun, as long as it is without and with the fix, drawn level high over the town
// through a car and a person put ever farther along it. The length with the fix is that of a real shot.
void test_level(const uint64_t* a) {
    const uint64_t pool = at<uint64_t>(g_test.peds);
    uint64_t person = 0;
    for (int i = 1; !person && i < at<int32_t>(pool + 0x10); ++i) { // the first is not in the world
        const uint64_t ped = at<uint64_t>(pool) + 0xdc0ULL * i;
        if (!(at<uint8_t>(at<uint64_t>(pool + 8) + i) & 0x80) && ped != a[1] && at<uint32_t>(ped + 0x3dc) >= 1 && at<uint32_t>(ped + 0x3dc) < 20 && std::hypot(at<float>(ped + 0x40) - at<float>(a[1] + 0x40), at<float>(ped + 0x44) - at<float>(a[1] + 0x44)) < 250.0f && bones_with(ped) && !(at<uint8_t>(ped + 0x618) && at<uint64_t>(ped + 0x610))) person = ped;
    }
    const uint64_t targets[] = {test_car(), person};
    const Vec from{at<float>(a[2]), at<float>(a[2] + 4), at<float>(a[2] + 8) + 80.0f};
    const auto clear = [&](Vec to) {
        alignas(16) const float lf[4] = {from.x, from.y, from.z, 0}, lt[4] = {to.x, to.y, to.z, 0};
        return g_cpu->call_nested(g_test.clear, {reinterpret_cast<uint64_t>(lf), reinterpret_cast<uint64_t>(lt), 1, 0, 0, 0, 0, 0}) & 1;
    };
    Vec way{};
    for (int i = 0; i < 16 && gore::length(way) < 0.5f; ++i) {
        const Vec w{std::cos(i * 0.3927f), std::sin(i * 0.3927f), 0};
        if (clear(from + w * 210)) way = w;
    }
    std::cout << "[Range] way " << way.x << " " << way.y << "\n";
    constexpr float kFar[] = {5, 14, 25, 35, 42, 55, 70, 100, 140, 190};
    for (const int weapon : {17, 18, 19, 20, 21, 22, 23, 24, 25, 26, 27, 32, 33}) {
        uint8_t gun[0x1c];
        std::memcpy(gun, reinterpret_cast<const void*>(a[0]), sizeof gun);
        *reinterpret_cast<int32_t*>(gun) = weapon;
        const uint64_t args[] = {reinterpret_cast<uint64_t>(gun), a[1], a[2], a[3]};
        on_fire(g_fires[weapon >= 19 && weapon <= 21], args, true);
        const float now = gore::length(Vec{g_test.to[0], g_test.to[1], g_test.to[2]} - Vec{g_test.from[0], g_test.from[1], g_test.from[2]});
        const float before = at<float>(g_cpu->call_nested(g_weapon_info, {static_cast<uint64_t>(weapon)}) + 4);
        std::cout << "[Range] " << weapon << " before " << before << " now " << now << " m";
        for (int k = 0; k < 2; ++k) {
            if (!targets[k]) { std::cout << (k ? " | no person" : " | no car"); continue; }
            float* m = &at<float>(targets[k] + 0x40);
            const Vec old{m[0], m[1], m[2]};
            const auto move = [&](Vec p) {
                alignas(16) const float where[4] = {p.x, p.y, p.z, 0};
                if (k) g_cpu->call_nested(g_test.teleport, {targets[k], reinterpret_cast<uint64_t>(where)});
                else m[0] = p.x, m[1] = p.y, m[2] = p.z;
                g_cpu->call_nested(g_test.moved, {targets[k]});
            };
            std::string hit[2];
            for (const float metres : kFar) {
                move(from + way * metres);
                for (int j = 0; j < 2; ++j) {
                    const Vec to = from + way * (j ? now : before);
                    alignas(16) const float lf[4] = {from.x, from.y, from.z, 0}, lt[4] = {to.x, to.y, to.z, 0};
                    hit[j] += bullet_meets(targets[k], lf, lt) ? 'X' : '.';
                }
            }
            move(old);
            std::cout << (k ? " | person " : " | car ") << hit[0] << " " << hit[1];
        }
        std::cout << "\n" << std::flush;
    }
    uint8_t gun[0x1c]; // looking down the sights
    std::memcpy(gun, reinterpret_cast<const void*>(a[0]), sizeof gun);
    *reinterpret_cast<int32_t*>(gun) = 26;
    const uint64_t args[] = {reinterpret_cast<uint64_t>(gun), a[1], a[2], a[3]};
    on_fire(g_fires[3], args, true);
    std::cout << "[Range] first person shot done, range back to " << at<float>(g_cpu->call_nested(g_weapon_info, {26}) + 4) << "\n" << std::flush;
}

// A bullet is a line as long as the weapon's range in weapon.dat: 30 m for the pistols, 15 to 40 m for the shotguns, 90 m
// for the rifles. Behind a console's fog that was enough; here who stands in plain sight farther off could not be hit.
// Longer for the player's own shots alone, while they are fired: the others, and the aim that locks, keep their range.
class LongShot {
public:
    LongShot(const uint64_t* a, bool player) {
        const int weapon = at<int32_t>(a[0]);
        const uint64_t info = player && !g_test.original ? g_cpu->call_nested(g_weapon_info, {static_cast<uint64_t>(weapon)}) : 0;
        if (!info) return;
        m_range = &at<float>(info + 4), m_old = *m_range;
        *m_range = std::max(m_old, weapon >= 19 && weapon <= 21 ? 60.0f : 200.0f);
    }
    ~LongShot() { if (m_range) *m_range = m_old; }
    LongShot(const LongShot&) = delete;
    LongShot& operator=(const LongShot&) = delete;

private:
    float* m_range = nullptr;
    float m_old = 0;
};

uint64_t on_fire(const Fire& fire, const uint64_t* a, bool player) {
    g_player_fires = player;
    if (g_test.people && player) test_people(a[1]);
    if (g_test.range && !g_test.people && player && !std::exchange(g_test.seen, true)) test_level(a);
    const uint64_t car = g_test.on && !g_test.range && player ? test_car() : 0;
    if (car && a[2] && a[1] != g_cpu->call_nested(g_find_vehicle, {})) aim_at_wheel(car, a[2]);
    const std::string before = car ? tyres_of(car) : "";
    const LongShot long_shot(a, player);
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
    g_weapon_info = image_game.find_symbol("_ZN11CWeaponInfo13GetWeaponInfoE11eWeaponType");
    bool found = g_include && g_find_player && g_find_vehicle && g_weapon_info;
    for (Fire& fire : g_fires) {
        fire.original = image_game.find_symbol(fire.symbol);
        found = found && fire.original && at<uint64_t>(bias + fire.slot) == fire.original;
    }
    if (!found) {
        std::cerr << "[Tyres] Symbols not found: bullets go through tyres and end early.\n";
        return;
    }
    if (const char* diag = std::getenv("LCS_DIAG_TYRES")) {
        g_test = {image_game.find_symbol("_ZN6CWorld18ProcessLineOfSightERK7CVectorS2_R9CColPointRP7CEntitybbbbbbbbb"), image_game.find_symbol("_ZN7CEntity13GetIsOnScreenEv"), 0, image_game.find_symbol("_ZN4CPed8TeleportE7CVector"), true, !std::strcmp(diag, "original"), image_game.find_symbol("_ZN6CPools15ms_pVehiclePoolE"), 
                  image_game.find_symbol("_ZN11CAutomobile18SetUpWheelColModelEP9CColModel"), image_game.find_symbol("_ZN9CPhysical12RemoveAndAddEv"),
                  image_game.find_symbol("_ZN14CDamageManager14GetWheelStatusEi")};
        g_test.range = !std::strcmp(diag, "range");
        g_test.people = !std::strcmp(diag, "people");
        g_test.range = g_test.range || g_test.people;
        g_test.original = std::strstr(diag, "original") != nullptr;
        g_test.peds = image_game.find_symbol("_ZN6CPools11ms_pPedPoolE");
        g_test.clear = at<uint64_t>(bias + 0x800fd0); // CWorld::GetIsLineOfSightClear
        g_test.on = g_test.pool && g_test.wheel && g_test.moved && g_test.status;
        // Before CWeapon::DoBulletImpact(shooter, victim, from, to, point, ahead).
        const uint64_t slot = bias + 0x807778;
        auto* page = static_cast<uint8_t*>(VirtualAlloc(nullptr, 0x1000, MEM_RESERVE | MEM_COMMIT, PAGE_EXECUTE_READWRITE));
        if (g_test.on && page) {
            std::memset(page, 0, 0x1000);
            gore::write_stub(page, lcs::cpu::HLEManager::instance().register_function("__lcs_tyres_impact", [](const uint64_t* a) -> uint64_t {
                if (g_test.range) return 1; // nobody gets hurt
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
        hle.register_function(g_fires[3].name, [](const uint64_t* a) -> uint64_t { return on_fire(g_fires[3], a, a[1] && a[1] == g_cpu->call_nested(g_find_player, {})); }),
    };
    for (size_t i = 0; i < std::size(hooks); ++i) put(cpu, bias + g_fires[i].slot, hooks[i]);
    if (!watch_pellets(image_game, cpu)) std::cerr << "[Tyres] CWeapon::DoShotgunFire differs: shotguns do not burst tyres.\n";
}

} // namespace lcs::game
