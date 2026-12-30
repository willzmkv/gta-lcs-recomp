// CWeapon::CheckForShootingVehicleOccupant finds the head of whoever sits where a bullet has met a vehicle, and breaks the
// windscreen in its way. CWeapon::FireInstantHit asks it only when the shooter has no target, and free aim's reticle is a
// target (its dummy), so the player's bullets stopped at the body. Here they go on to the head behind the glass. Who was
// found did not die there either: with room for the door, CPed::InflictDamage has them dragged out with 1 of health, and
// without it CPed::SetDie makes them vanish. Here the body stays in its seat, with no health, until somebody pulls it out.
//
// A helicopter falls after 500 points, and CHeli::TestBulletCollision counts 4 for any bullet of any weapon: 126 hits, more
// than anybody has the time for. The player's now count what the weapon's own damage is.
#include "game/lcs_vehicle_shots.h"

#include "cpu/callbacks.h"
#include "cpu/dynarmic_core.h"
#include "cpu/elf_loader.h"
#include "game/lcs_gore.h"
#include "game/lcs_trainer.h"
#include "graphics/gfx_backend.h"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <initializer_list>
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

using gore::Vec;
template <class T> T& at(uint64_t address) { return *reinterpret_cast<T*>(address); }

constexpr uint64_t kGotBulletImpact = 0x807778, kGotHeliBullet = 0x8074e0, kGotCanExit = 0x806110, kGotSetDie = 0x805618, kGotSetExitCar = 0x806118, kGotDragged = 0x806168, kGotOccupant = 0x807690, kGotAudio = 0x7f9098;
constexpr uint64_t kDriver = 0x248, kSeats = 9; // CVehicle: the driver, then the passengers
constexpr float kHead = 0.2f;                   // m, as the game's own test

lcs::cpu::DynarmicCore* g_cpu = nullptr;
uint64_t g_find_player = 0, g_weapon_info = 0, g_occupant = 0, g_inflict = 0, g_panes = 0, g_sound = 0, g_audio = 0, g_heli_bullet = 0, g_can_exit = 0, g_out = 0;
uint64_t g_set_driver = 0, g_rocket = 0;                                        // LCS_DIAG_VEHICLE_SHOTS
uint64_t g_helis = 0, g_vehicles = 0, g_time_ms = 0;

int weapon_of(uint64_t ped) { return at<int32_t>(ped + 0x6a8 + at<uint8_t>(ped + 0x7cc) * 0x1cULL); }
uint64_t info_of(uint64_t ped) { return g_cpu->call_nested(g_weapon_info, {static_cast<uint64_t>(weapon_of(ped))}); }

bool head_of(uint64_t ped, Vec& head) {
    gore::Skeleton s;
    const float* m = gore::skeleton_of(ped, s);
    const int i = m ? s.index(5) : -1;
    if (i < 0) return false;
    head = {m[i * 16 + 12], m[i * 16 + 13], m[i * 16 + 14] + 0.1f};
    return true;
}

// The pane on the side the bullet came from, in pieces, as CGlass::CarWindscreenShatters makes them of the windscreen.
void shatter(uint64_t vehicle, const Vec& head, const Vec& way) {
    const float* m = &at<float>(vehicle + 0x10);
    const Vec right{m[0], m[1], m[2]}, forward{m[4], m[5], m[6]}, up{m[8], m[9], m[10]};
    const float side = way.x * right.x + way.y * right.y + way.z * right.z, ahead = way.x * forward.x + way.y * forward.y + way.z * forward.z;
    const bool door = std::fabs(side) > std::fabs(ahead);
    const Vec out = door ? right * (side > 0 ? -1.0f : 1.0f) : forward * (ahead > 0 ? -1.0f : 1.0f), along = door ? forward : right;
    const Vec corner = head + out * (door ? 0.4f : 0.7f) - along * 0.4f - up * 0.2f, middle = corner + along * 0.4f + up * 0.2f;
    alignas(16) float v[5][4] = {{corner.x, corner.y, corner.z, 1}, {up.x * 0.4f, up.y * 0.4f, up.z * 0.4f, 0}, {along.x * 0.8f, along.y * 0.8f, along.z * 0.8f, 0},
                                 {way.x * 0.05f, way.y * 0.05f, way.z * 0.05f, 0}, {middle.x, middle.y, middle.z, 1}};
    const auto p = [&](int i) { return reinterpret_cast<uint64_t>(v[i]); };
    auto* stack = reinterpret_cast<uint64_t*>((g_cpu->get_sp() - 64ULL) & ~15ULL); // the last two arguments
    stack[0] = 1, stack[1] = 0;
    g_cpu->call_nested_f(g_panes, {2, p(0), p(1), p(2), p(3), p(4), 0, 0}, {0.1f});
    g_cpu->call_nested_f(g_sound, {at<uint64_t>(g_audio), at<uint32_t>(vehicle + 0x84), 12}, {0.0f}); // as the windscreen's
}

constexpr uint32_t kSeated = 0x32, kDead = 0x37; // CPed's state: what the scripts read to know who died
uint64_t g_pulled = 0;           // the body being pulled out of its seat
bool g_in_the_seat = false; // whoever dies now stays where they sit
bool dead_in_seat(uint64_t ped) { return at<uint8_t>(ped + 0x618) && at<float>(ped + 0x5a0) <= 0 && (at<uint32_t>(ped + 0x3dc) == kDead || at<uint32_t>(ped + 0x3dc) == kSeated) && ped != g_cpu->call_nested(g_find_player, {}); }

struct Test { bool heli = false, driver = false, stock = false, passenger = false; uint64_t car = 0, ped = 0; uint32_t start = 0; int shown = 0; } g_test;

uint64_t on_heli_bullet(const uint64_t* a) {
    const uint64_t from = a[0], to = a[1], point = a[2], extra = a[4], player = g_cpu->call_nested(g_find_player, {});
    uint64_t damage = a[3];
    const float* p = &at<float>(from);
    if (player && !at<uint8_t>(player + 0x618) && std::hypot(p[0] - at<float>(player + 0x40), p[1] - at<float>(player + 0x44), p[2] - at<float>(player + 0x48)) < 2.5f)
        if (const uint64_t info = info_of(player)) damage = static_cast<uint64_t>(std::clamp(at<int32_t>(info + 0x14), 20, 100));
    const uint64_t hit = g_cpu->call_nested(g_heli_bullet, {from, to, point, damage, extra});
    if (g_test.heli && (hit & 1)) {
        const uint64_t heli = at<uint64_t>(g_helis);
        std::cout << "[VehicleShots] helicopter hit for " << damage << ": " << (heli ? at<uint32_t>(heli + 0x454) : 0) << " points, state " << (heli ? int(at<uint8_t>(heli + 0x3f0)) : -1) << "\n" << std::flush;
    }
    return hit;
}

} // namespace

namespace vehicle_shots {

void through_glass(uint64_t vehicle, const float* from, const float* to) {
    const uint64_t player = g_cpu ? g_cpu->call_nested(g_find_player, {}) : 0;
    if (!player || !vehicle || (at<uint32_t>(vehicle + 0x58) & 0xe) != 4 || at<int32_t>(vehicle + 0x3a8) != 0 /* a car: only those have glass */ || at<uint8_t>(player + 0x618)) return;
    const Vec start{from[0], from[1], from[2]}, line = Vec{to[0], to[1], to[2]} - start;
    const float length = std::hypot(line.x, line.y, line.z);
    if (length < 0.1f || g_test.stock) return;
    const Vec way = line * (1 / length);
    uint64_t hit = 0;
    Vec there{};
    float nearest = length;
    for (uint64_t seat = 0; seat < kSeats; ++seat) {
        const uint64_t ped = at<uint64_t>(vehicle + kDriver + seat * 8);
        Vec head;
        if (!ped || ped == player || (at<uint32_t>(ped + 0x3dc) & ~1u) == 0x36 || at<float>(ped + 0x5a0) <= 0 || !head_of(ped, head)) continue;
        const Vec d = head - start;
        const float t = d.x * way.x + d.y * way.y + d.z * way.z;
        const Vec off = d - way * t;
        if (t <= 0 || t >= nearest || std::hypot(off.x, off.y, off.z) > kHead) continue;
        hit = ped, there = head, nearest = t;
    }
    if (g_test.driver) std::cout << "[VehicleShots] vehicle " << at<int16_t>(vehicle + 0x7c) << " hit, a head in the way " << (hit != 0) << "\n" << std::flush;
    // The windscreen, if that is what the bullet met: the game's own test, on copies.
    uint64_t entity = vehicle;
    alignas(16) uint8_t point[0x40] = {};
    alignas(16) float ends[2][4] = {{from[0], from[1], from[2], 1}, {to[0], to[1], to[2], 1}};
    g_cpu->call_nested(g_occupant, {reinterpret_cast<uint64_t>(&entity), reinterpret_cast<uint64_t>(point), static_cast<uint64_t>(weapon_of(player)),
                                    reinterpret_cast<uint64_t>(ends[0]), reinterpret_cast<uint64_t>(ends[1])});
    if (!hit) return;
    shatter(vehicle, there, way);
    const bool spared = (at<uint32_t>(hit + 0x1c8) >> 1 & 1) != 0; // a script said no critical hits
    const uint64_t info = info_of(player);
    const float damage = spared ? static_cast<float>(info ? at<int32_t>(info + 0x14) : 25) : 1000.0f;
    g_in_the_seat = true;
    g_cpu->call_nested_f(g_inflict, {hit, player, static_cast<uint64_t>(weapon_of(player)), 6, 0}, {damage});
    g_in_the_seat = false;
    if (at<float>(hit + 0x5a0) <= 1) { // the 1 is the game's, for who dies in a vehicle
        at<float>(hit + 0x5a0) = 0;
        at<uint32_t>(hit + 0x3dc) = kDead;
        at<uint32_t>(hit + 0x838) = at<uint32_t>(g_time_ms); // since when
        gore::take_head(hit, true);
    }
    if (g_test.driver) g_test.ped = hit;
}

void test_aim(uint64_t player, const float* eye, float& yaw, float& pitch) {
    if (!g_test.heli && !g_test.driver) return;
    const uint32_t time = at<uint32_t>(g_time_ms);
    if (!g_test.start) {
        g_test.start = time;
        if (const uint64_t info = info_of(player)) {
            std::cout << "[VehicleShots] weapon " << weapon_of(player) << ":";
            for (uint64_t i = 0; i < 0x30; i += 4) std::cout << " +" << std::hex << i << std::dec << "=" << at<int32_t>(info + i) << "/" << at<float>(info + i);
            std::cout << "\n" << std::flush;
        }
    }
    LCSTrainer::instance().god_mode = true;
    const auto aim = [&](Vec to) {
        const Vec d{to.x - eye[0], to.y - eye[1], to.z - eye[2]};
        yaw = std::atan2(d.y, d.x), pitch = std::atan2(d.z, std::hypot(d.x, d.y));
    };
    if (g_test.heli) {
        LCSTrainer::instance().set_wanted_level(4);
        const uint64_t heli = at<uint64_t>(g_helis);
        static int s_state = -2;
        const int state = heli ? at<uint8_t>(heli + 0x3f0) : -1;
        if (state != s_state) std::cout << "[VehicleShots] " << time - g_test.start << " ms: helicopter state " << state << "\n" << std::flush;
        s_state = state;
        static const bool s_rocket = !std::strcmp(std::getenv("LCS_DIAG_VEHICLE_SHOTS"), "helirocket");
        if (s_rocket && state == 1) { // a rocket 5 m from it
            alignas(16) float at_it[4] = {at<float>(heli + 0x40) + 5, at<float>(heli + 0x44), at<float>(heli + 0x48), 1};
            std::cout << "[VehicleShots] rocket: " << (g_cpu->call_nested(g_rocket, {reinterpret_cast<uint64_t>(at_it)}) & 1) << "\n" << std::flush;
        }
        if (heli) aim({at<float>(heli + 0x40), at<float>(heli + 0x44), at<float>(heli + 0x48)});
        return;
    }
    const uint64_t pool = at<uint64_t>(g_vehicles);
    for (int i = 0; !g_test.car && i < at<int32_t>(pool + 0x10); ++i) { // a parked one, with people the game puts in it
        const uint64_t car = at<uint64_t>(pool) + 0x7b0ULL * i;
        if ((at<uint8_t>(at<uint64_t>(pool + 8) + i) & 0x80) || at<int32_t>(car + 0x3a8) != 0 || at<int16_t>(car + 0x7c) <= 0 || at<uint64_t>(car + kDriver)) continue;
        at<uint8_t>(car + 0x2cc) = 1; // as the traffic's: only those get people
        g_cpu->call_nested(g_set_driver, {car});
        if (at<uint64_t>(car + kDriver)) g_test.car = car;
        if (g_test.passenger) std::swap(at<uint64_t>(car + kDriver), at<uint64_t>(car + kDriver + 8));
        std::cout << "[VehicleShots] " << time - g_test.start << " ms: vehicle " << at<int16_t>(car + 0x7c) << ", driver " << (at<uint64_t>(car + kDriver) != 0) << ", passenger " << (at<uint64_t>(car + kDriver + 8) != 0) << "\n" << std::flush;
    }
    if (!g_test.car) return;
    static const int s_side = std::atoi(std::getenv("LCS_DIAG_VEHICLE_SHOTS") + (g_test.stock ? 5 : 6)); // degrees between the bullet and the car's front
    static const float s_yaw = yaw;
    float* m = &at<float>(g_test.car + 0x10);
    const float turn = s_yaw + static_cast<float>(s_side) * 0.0174533f, c = std::cos(turn), s = std::sin(turn);
    if (!g_test.ped) {
        const float place[] = {s, -c, 0, 0, c, s, 0, 0, 0, 0, 1, 0};
        std::memcpy(m, place, sizeof place);
        m[12] = at<float>(player + 0x40) + std::cos(s_yaw) * 6, m[13] = at<float>(player + 0x44) + std::sin(s_yaw) * 6, m[14] = at<float>(player + 0x48) - 0.3f;
        for (uint64_t i = 0xa0; i <= 0xb4; i += 4) at<float>(g_test.car + i) = 0;
    }
    Vec head;
    if (const uint64_t ped = g_test.ped ? g_test.ped : at<uint64_t>(g_test.car + kDriver + (g_test.passenger ? 8 : 0)); ped && head_of(ped, head)) {
        aim(head);
    }
}

// The clip of being pulled out ends on their feet. A body goes down from where it is thrown lowest.
void frame() {
    static uint64_t s_ped = 0;
    static uint32_t s_since = 0;
    static float s_top = 0, s_low = 0;
    static uint64_t s_in_the_way = 0;
    // Nobody pulls out who is dead: Toni sat down inside them. While he gets into their vehicle they are somebody seated.
    if (const uint64_t player = g_cpu ? g_cpu->call_nested(g_find_player, {}) : 0) {
        const uint32_t state = at<uint32_t>(player + 0x3dc);
        const uint64_t vehicle = state == 0x35 || state == 0x38 || state == 0x3a || state == 0x3b ? at<uint64_t>(player + 0x608) : 0;
        if (s_in_the_way && !vehicle) {
            if (dead_in_seat(s_in_the_way)) at<uint32_t>(s_in_the_way + 0x3dc) = kDead;
            s_in_the_way = 0;
        }
        if (vehicle && !s_in_the_way)
            for (uint64_t seat = 0; seat < 2; ++seat)
                if (const uint64_t ped = at<uint64_t>(vehicle + kDriver + seat * 8); ped && dead_in_seat(ped)) at<uint32_t>(ped + 0x3dc) = kSeated, s_in_the_way = ped;
        if (g_test.driver) {
            static uint32_t s_state = 0;
            if (state != s_state) std::cout << "[VehicleShots] player: state " << (s_state = state) << "\n" << std::flush;
        }
    }
    if (!g_pulled) return;
    const uint64_t ped = g_pulled;
    gore::Skeleton s;
    const float* m = at<uint32_t>(ped + 0x3dc) == 0x39 ? gore::skeleton_of(ped, s) : nullptr;
    const int neck = m ? s.index(4) : -1;
    const uint64_t clip = at<uint64_t>(ped + 0x378);
    if (neck < 0) { // it is over
        s_ped = g_pulled = 0;
        return;
    }
    const float z = m[neck * 16 + 14];
    if (s_ped != ped) s_ped = ped, s_since = at<uint32_t>(g_time_ms), s_top = s_low = z;
    if (z > s_top) s_top = s_low = z;
    s_low = std::min(s_low, z);
    if (g_test.driver) std::cout << "[VehicleShots] pulled for " << at<uint32_t>(g_time_ms) - s_since << " ms, neck at " << z - s_top << ", clip " << (clip != 0) << "\n";
    if (!clip || at<uint32_t>(g_time_ms) - s_since < 700 || s_low > s_top - 0.12f || z < s_low + 0.02f) return;
    s_ped = g_pulled = 0;
    if (g_test.driver) std::cout << "[VehicleShots] let go\n" << std::flush;
    g_cpu->call_nested(g_out, {clip, ped});
}

void test_frame() {
    if (!g_test.start) return;
    const uint32_t time = at<uint32_t>(g_time_ms);
    static uint32_t s_last = 0;
    if (g_test.shown <= 90 && time - g_test.start > 2300 && time - s_last > (g_pulled ? 90u : 250u)) {
        s_last = time;
        lcs::graphics::gfx::request_screenshot(("scratch/shots_" + std::to_string(g_test.shown++) + ".bmp").c_str());
    }
    if (const uint64_t ped = g_test.ped) {
        static uint32_t s_state = 0;
        if (const uint32_t state = at<uint32_t>(ped + 0x3dc); state != s_state)
            std::cout << "[VehicleShots] " << time - g_test.start << " ms: ped of type " << at<int32_t>(ped + 0x650) << ": state " << (s_state = state) << ", health " << at<float>(ped + 0x5a0) << ", in the vehicle " << int(at<uint8_t>(ped + 0x618)) << ", flag " << (at<uint32_t>(ped + 0x1c8) >> 27 & 1) << "\n" << std::flush;
    }
}

} // namespace vehicle_shots

void install_vehicle_shots(const lcs::cpu::ElfImage& image_game, lcs::cpu::DynarmicCore& cpu) {
    const uint64_t bias = image_game.get_load_bias();
    bool found = true;
    for (const auto& [address, name] : std::initializer_list<std::pair<uint64_t*, const char*>>{
             {&g_find_player, "_Z13FindPlayerPedv"}, {&g_weapon_info, "_ZN11CWeaponInfo13GetWeaponInfoE11eWeaponType"},
             {&g_occupant, "_ZN7CWeapon31CheckForShootingVehicleOccupantEPP7CEntityP9CColPoint11eWeaponTypeRK7CVectorS8_"},
             {&g_inflict, "_ZN4CPed13InflictDamageEPv11eWeaponTypef14ePedPieceTypesh"},
             {&g_panes, "_ZN6CGlass22GeneratePanesForWindowEj7CVectorS0_S0_S0_S0_fbbib"}, {&g_sound, "_ZN8cDMAudio11PlayOneShotEitf"},
             {&g_heli_bullet, "_ZN5CHeli19TestBulletCollisionEP7CVectorS1_S1_ij"}, {&g_can_exit, "_ZN8CVehicle13CanPedExitCarEb"}, {&g_helis, "_ZN5CHeli6pHelisE"},
             {&g_out, "_ZN4CPed21PedSetDraggedOutCarCBEP21CAnimBlendAssociationPv"}, {&g_rocket, "_ZN5CHeli19TestRocketCollisionEP7CVector"}, {&g_set_driver, "_ZN8CVehicle11SetUpDriverEv"},
             {&g_vehicles, "_ZN6CPools15ms_pVehiclePoolE"}, {&g_time_ms, "_ZN6CTimer22m_snTimeInMillisecondsE"}})
        if (!(*address = image_game.find_symbol(name))) found = false, std::cerr << "[VehicleShots] " << name << " not found.\n";
    g_audio = bias + kGotAudio;
    auto* page = found && at<uint64_t>(bias + kGotHeliBullet) == g_heli_bullet
        ? static_cast<uint8_t*>(VirtualAlloc(nullptr, 0x1000, MEM_RESERVE | MEM_COMMIT, PAGE_EXECUTE_READWRITE)) : nullptr;
    if (!page) {
        std::cerr << "[VehicleShots] Not installed: bullets stop at vehicles.\n";
        return;
    }
    g_cpu = &cpu;
    if (const char* test = std::getenv("LCS_DIAG_VEHICLE_SHOTS")) g_test.heli = !std::strncmp(test, "heli", 4), g_test.driver = !g_test.heli, g_test.stock = !std::strncmp(test, "stock", 5), g_test.passenger = !std::strncmp(test, "beside", 6);
    std::memset(page, 0, 0x1000);
    auto& hle = lcs::cpu::HLEManager::instance();
    // CWeapon::DoBulletImpact(shooter, victim, from, to, point, ahead); whatever took its slot before goes on after it.
    gore::write_stub(page, hle.register_function("__lcs_vehicle_shots_impact", [](const uint64_t* a) -> uint64_t {
        const uint64_t shooter = a[1], victim = a[2], from = a[3], to = a[4];
        if (!victim || !from || !to || !shooter || shooter != g_cpu->call_nested(g_find_player, {})) return 0;
        const uint32_t kind = at<uint32_t>(victim + 0x58) & 0xe;
        if (kind == 4) vehicle_shots::through_glass(victim, &at<float>(from), &at<float>(to));
        if (kind != 6 || victim == shooter || !at<uint8_t>(victim + 0x618)) return 0;
        // The game found them itself: dead now, they are left alone, or they would be dragged out.
        vehicle_shots::through_glass(at<uint64_t>(victim + 0x610), &at<float>(from), &at<float>(to));
        return at<float>(victim + 0x5a0) <= 0;
    }), at<uint64_t>(bias + kGotBulletImpact));
    cpu.invalidate_cache(reinterpret_cast<uint64_t>(page), 0x1000);
    const uint64_t heli = hle.register_function("__lcs_vehicle_shots_heli", [](const uint64_t* a) -> uint64_t { return on_heli_bullet(a); });
    const uint64_t exit = hle.register_function("__lcs_vehicle_shots_can_exit", [](const uint64_t* a) -> uint64_t {
        return g_in_the_seat ? 0 : g_cpu->call_nested(g_can_exit, {a[0], a[1]});
    });
    // CPed::SetDie(clip, delta, speed), CPed::SetExitCar(vehicle, door) and CPed::SetBeingDraggedFromCar(vehicle, door, quick).
    gore::write_stub(page + 0x80, hle.register_function("__lcs_vehicle_shots_die", [](const uint64_t*) -> uint64_t { return g_in_the_seat; }), at<uint64_t>(bias + kGotSetDie));
    gore::write_stub(page + 0x100, hle.register_function("__lcs_vehicle_shots_leave", [](const uint64_t* a) -> uint64_t { return dead_in_seat(a[0]); }), at<uint64_t>(bias + kGotSetExitCar));
    gore::write_stub(page + 0x180, hle.register_function("__lcs_vehicle_shots_dragged", [](const uint64_t* a) -> uint64_t {
        if (g_test.driver) std::cout << "[VehicleShots] pulled out, health " << at<float>(a[0] + 0x5a0) << "\n" << std::flush;
        if (dead_in_seat(a[0])) at<float>(a[0] + 0x5a0) = 1, at<uint32_t>(a[0] + 0x3dc) = kSeated, g_pulled = a[0]; // as the game has who dies while pulled out: they fall and stay down
        return 0;
    }), at<uint64_t>(bias + kGotDragged));
    cpu.invalidate_cache(reinterpret_cast<uint64_t>(page), 0x1000);
    const auto stub = [&](uint64_t offset) { return reinterpret_cast<uint64_t>(page) + offset; };
    // CWeapon::CheckForShootingVehicleOccupant(entity, point, weapon, from, to): a sniper rifle's bullet hurts who this finds by itself.
    const uint64_t occupant = hle.register_function("__lcs_vehicle_shots_occupant", [](const uint64_t* a) -> uint64_t {
        const uint64_t vehicle = at<uint64_t>(a[0]);
        if (g_test.stock || (a[2] != 28 && a[2] != 29) || !vehicle || (at<uint32_t>(vehicle + 0x58) & 0xe) != 4 || at<int32_t>(vehicle + 0x3a8) != 0)
            return g_cpu->call_nested(g_occupant, {a[0], a[1], a[2], a[3], a[4]});
        vehicle_shots::through_glass(vehicle, &at<float>(a[3]), &at<float>(a[4]));
        return 0; // the bullet has met the vehicle
    });
    for (const auto& [slot, target] : {std::pair{bias + kGotOccupant, occupant}, std::pair{bias + kGotSetDie, stub(0x80)}, std::pair{bias + kGotSetExitCar, stub(0x100)}, std::pair{bias + kGotDragged, stub(0x180)}, std::pair{bias + kGotCanExit, exit}, std::pair{bias + kGotBulletImpact, reinterpret_cast<uint64_t>(page)}, std::pair{bias + kGotHeliBullet, heli}}) {
        DWORD prot = 0;
        VirtualProtect(reinterpret_cast<void*>(slot), 8, PAGE_EXECUTE_READWRITE, &prot);
        std::memcpy(reinterpret_cast<void*>(slot), &target, 8);
        VirtualProtect(reinterpret_cast<void*>(slot), 8, prot, &prot);
        cpu.invalidate_cache(slot, 8);
    }
}

} // namespace lcs::game
