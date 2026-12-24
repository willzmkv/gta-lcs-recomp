// LCS_DIAG_DISTANT_TEST, a list with commas:
//   walk        the player runs and punches at the drawn people, which walk through (LCS_CROWD_BAND=-60,60)
//   punch       the player runs after the ones that have just become real and punches them (LCS_CROWD_BAND=14,110)
//   shoot       fires a machine gun at them
//   blast       explosions among them
//   ram         a car thrown at them
//   scope       a sniper rifle, aiming at the furthest ones
//   speed       a car along the city at 45 m/s
//   density     the script wants no cars and no people for a while
//   camera      a scripted camera 150 m away from the player
//   interior    indoors, and out again somewhere else
//   teleport    ten jumps across the city
//   death, arrest, load
//   missions=9-20   those missions of the script, one after the other: started, their cutscenes skipped, the player
//                   taken to their markers, failed, and the save loaded again. LCS_DIAG_MISSION_SECONDS each (30).
//                   LCS_DIAG_MISSION_STAY=1: not taken to the markers. LCS_DIAG_MISSION_ROUGH=1: launched without the
//                   preparation of the game's own launches (some then create cars whose models are gone, and hang)
#include "game/lcs_distant_test.h"
#include "game/lcs_distant.h"
#include "game/lcs_prompts.h"
#include "game/lcs_trainer.h"

#include "cpu/dynarmic_core.h"
#include "cpu/elf_loader.h"
#include "input/input_system.h"
#include "settings/settings.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <initializer_list>
#include <sstream>
#include <string>

namespace lcs::game {
namespace {

using Clock = std::chrono::steady_clock;

struct Test {
    std::string name;
    int mission = -1;
};
std::vector<Test> g_tests;
size_t g_at = 0;
int g_frame = 0; // of this test
Clock::time_point g_start;
bool g_buttons[16] = {};

template <class T> T rd(uint64_t a) {
    T v;
    std::memcpy(&v, reinterpret_cast<const void*>(a), sizeof(T));
    return v;
}
template <class T> void wr(uint64_t a, const T& v) { std::memcpy(reinterpret_cast<void*>(a), &v, sizeof(T)); }

void read_list(const char* text) {
    std::stringstream in(text);
    for (std::string item; std::getline(in, item, ',');) {
        int a = 0, b = 0;
        if (const int n = std::sscanf(item.c_str(), "missions=%d-%d", &a, &b); n >= 1) {
            for (int i = a; i <= (n == 2 ? b : a); ++i) g_tests.push_back({"mission", i});
        } else if (!item.empty()) {
            g_tests.push_back({item});
        }
    }
}

void button(int b, bool down) {
    if (g_buttons[b] == down) return;
    g_buttons[b] = down;
    if (down) lcs::input::InputSystem::instance().queue_joy_button_down(0, b);
    else lcs::input::InputSystem::instance().queue_joy_button_up(0, b);
}

void look_at(const DistantTestFrame& f, const float to[2]) {
    static const uint64_t s_camera = f.image.find_symbol("TheCamera");
    const auto p = LCSTrainer::instance().read_snapshot();
    const uint8_t index = rd<uint8_t>(s_camera + 0x8f);
    if (index > 1) return;
    const uint64_t cam = s_camera + 0x1a0 + index * 0x298ull;
    wr(cam + 0xcc, std::atan2(-(to[1] - p.pos[1]), -(to[0] - p.pos[0])));
    wr(cam + 0xd0, 0.0f);
}

// The player goes after somebody: the ones just made real first.
bool chase(const DistantTestFrame& f, bool real_only, float out[3]) {
    const auto p = LCSTrainer::instance().read_snapshot();
    if (const uint64_t e = nearest_swapped_person(p.pos[0], p.pos[1])) {
        std::memcpy(out, reinterpret_cast<const void*>(e + 0x40), 12);
    } else if (real_only || !nearest_distant_person(p.pos[0], p.pos[1], out)) {
        return false;
    }
    look_at(f, out);
    return true;
}

void let_go(const DistantTestFrame& f) {
    for (const int vk : std::initializer_list<int>{'W', 'S', 0x10, 0x01, 0x02}) f.hold(vk, false);
    for (int b = 0; b < 16; ++b) button(b, false);
}

uint64_t player(const DistantTestFrame& f) {
    static const uint64_t s_find = f.image.find_symbol("_Z13FindPlayerPedv");
    return f.cpu.call_nested(s_find, {});
}

void to_the_street(int hour = 12) {
    auto& t = LCSTrainer::instance();
    t.set_time_of_day(hour);
    t.set_weather(0);
    t.teleport_to(900.8f, -740.0f, 14.8f, "test"); // Chinatown: people on both pavements
}

void explosion(const DistantTestFrame& f, const float at[3]) {
    static const uint64_t s_add = f.image.find_symbol("_ZN10CExplosion12AddExplosionEP7CEntityS1_14eExplosionTypeRK7CVectorjhbb");
    alignas(16) static float s_at[4];
    std::memcpy(s_at, at, 12);
    f.cpu.call_nested(s_add, {0, player(f), 0, reinterpret_cast<uint64_t>(s_at), 0, 1, 0, 0});
}

// LOAD_AND_LAUNCH_MISSION_INTERNAL as the main script runs it: the command is written over the script's first bytes (a
// jump taken once, at the start of a game) for the time of the call.
bool launch(const DistantTestFrame& f, int mission) {
    static const uint64_t s_space_at = f.image.find_symbol("_ZN11CTheScripts11ScriptSpaceE");
    static const uint64_t s_running = f.image.find_symbol("_ZN11CTheScripts29bAlreadyRunningAMissionScriptE");
    static const uint64_t s_command = f.image.find_symbol("_ZN14CRunningScript17ProcessOneCommandEv");
    const uint64_t space = rd<uint64_t>(s_space_at);
    if (!space || rd<uint8_t>(s_running)) return false;
    alignas(16) static uint8_t s_script[0x230];
    std::memset(s_script, 0, sizeof(s_script));
    const auto kept = rd<std::array<uint8_t, 8>>(space);
    const std::array<uint8_t, 8> command = {0x1c, 0x04, 0x07, static_cast<uint8_t>(mission), 0, 0, 0, 0};
    wr(space, command);
    f.cpu.call_nested(s_command, {reinterpret_cast<uint64_t>(s_script)});
    wr(space, kept);
    return true;
}

bool mission_running(const DistantTestFrame& f) {
    static const uint64_t s_running = f.image.find_symbol("_ZN11CTheScripts29bAlreadyRunningAMissionScriptE");
    return rd<uint8_t>(s_running) != 0;
}

// Globals of main.scm: the flag "on a mission", and the vehicle the race TR1 starts with (the script only launches it with
// the player on a motorbike of model 210).
constexpr int kOnMission = 561, kRaceVehicle = 3764, kFirstRace = 23, kRaceModel = 210;

void script_global(const DistantTestFrame& f, int index, int32_t value) {
    static const uint64_t s_space_at = f.image.find_symbol("_ZN11CTheScripts11ScriptSpaceE");
    if (const uint64_t space = rd<uint64_t>(s_space_at)) wr(space + static_cast<uint64_t>(index) * 4u, value);
}

// The player on the motorbike of the race, and the script told so.
void ride(const DistantTestFrame& f) {
    static const uint64_t s_warp = f.image.find_symbol("_ZN4CPed14WarpPedIntoCarEP8CVehicle");
    static const uint64_t s_ref = f.image.find_symbol("_ZN6CPools13GetVehicleRefEP8CVehicle");
    static int s_since = 0;
    auto& tr = LCSTrainer::instance();
    const uint64_t ped = player(f);
    if (!ped) return;
    if (const uint64_t car = rd<uint8_t>(ped + 0x618) ? rd<uint64_t>(ped + 0x610) : 0) {
        script_global(f, kRaceVehicle, static_cast<int32_t>(f.cpu.call_nested(s_ref, {car})));
        s_since = 0;
        return;
    }
    ++s_since;
    if (s_since == 1) tr.teleport_to(1328.6f, -531.2f, 43.5f, "start of the race");
    if (s_since == 60) tr.spawn_vehicle("", kRaceModel);
    if (s_since == 90) {
        if (const uint64_t car = tr.nearest_vehicle(60.0f)) {
            wr<uint32_t>(ped + 0x270, 18); // OBJECTIVE_ENTER_CAR_AS_DRIVER
            f.cpu.call_nested(s_warp, {ped, car});
        }
    }
}

// True when this mission is over.
bool mission_tick(const DistantTestFrame& f, int mission, double t) {
    static int s_part = 0, s_ready = 0, s_visits = 0, s_scene_frames = 0;
    static double s_since = 0.0, s_seconds = 30.0;
    static float s_ped = 1.0f, s_car = 1.0f;
    auto& tr = LCSTrainer::instance();
    static const uint64_t s_density = f.image.find_symbol("_ZN11CPopulation20PedDensityMultiplierE");
    static const uint64_t s_cars = f.image.find_symbol("_ZN8CCarCtrl20CarDensityMultiplierE");
    static const uint64_t s_fail = f.image.find_symbol("_ZN11CTheScripts18FailCurrentMissionE");
    if (g_frame == 1) {
        s_part = s_ready = s_visits = s_scene_frames = 0;
        s_ped = s_car = 1.0f;
        if (const char* e = std::getenv("LCS_DIAG_MISSION_SECONDS")) s_seconds = std::max(5.0, std::atof(e));
    }
    if (f.in_cutscene) ++s_scene_frames;
    button(0, g_frame % 30 > 26); // cutscenes and scripted scenes are skipped with Cross
    s_ped = std::min(s_ped, rd<float>(s_density));
    s_car = std::min(s_car, rd<float>(s_cars));
    if (s_part == 0) {
        if (g_frame == 5) to_the_street();
        if (t < 3.0) return false;
        // Every launch of the main script goes through a subroutine (31982) that puts the flag "on a mission" up and
        // waits: the side scripts running at that moment end and give their models back BEFORE the mission asks for its
        // own. Without it they give back models that the mission has just loaded, and it creates cars without a model.
        static const bool s_rough = std::getenv("LCS_DIAG_MISSION_ROUGH") != nullptr;
        if (!s_rough && t < (mission == kFirstRace ? 9.0 : 4.5)) {
            if (!mission_running(f)) script_global(f, kOnMission, 1);
            if (mission == kFirstRace) ride(f);
            return false;
        }
        if (!launch(f, mission)) {
            std::printf("[DistantTest] mission %d could not be started\n", mission);
            return true;
        }
        s_part = 1;
        s_since = t;
    } else if (s_part == 1) {
        if (!f.in_cutscene && mission_running(f)) {
            tr.heal_player();
            // Somewhere the mission wants the player.
            if (t - s_since > 6.0 + 5.0 * s_visits) {
                const auto blips = tr.read_radar_blips();
                static const bool s_stay = std::getenv("LCS_DIAG_MISSION_STAY") != nullptr; // no markers
                if (!blips.empty() && !s_stay) {
                    const auto& b = blips[static_cast<size_t>(s_visits) % blips.size()];
                    if (b.z > -50.0f && b.z != 0.0f) tr.teleport_to(b.x, b.y, b.z + 1.0f, "marker");
                }
                ++s_visits;
            }
            f.hold('W', g_frame % 240 < 120);
        }
        if (t - s_since < s_seconds) return false;
        let_go(f);
        char name[64];
        std::snprintf(name, sizeof(name), "scratch/mission_%d.bmp", mission);
        f.picture(name);
        std::printf("[DistantTest] mission %d: running %d at the end, density %.2f people %.2f cars, %d frames of scene, %d markers\n", mission,
                    mission_running(f), s_ped, s_car, s_scene_frames, s_visits);
        if (mission_running(f)) wr<uint8_t>(s_fail, 1);
        s_part = 2;
        s_since = t;
    } else if (s_part == 2) {
        if (t - s_since < 3.0) return false;
        wr<uint8_t>(s_fail, 0);
        tr.request_load_slot(std::max(0, tr.get_recent_save_slot()));
        s_part = 3;
        s_since = t;
    } else if (s_part == 3) {
        if (t - s_since > 60.0) {
            std::printf("[DistantTest] the save did not come back after mission %d\n", mission);
            return true;
        }
        s_ready = t - s_since > 3.0 && f.in_gameplay && !f.in_cutscene ? s_ready + 1 : 0;
        return s_ready > 60;
    }
    return false;
}

// True when it is over.
bool tick(const DistantTestFrame& f, const Test& test, double t) {
    auto& tr = LCSTrainer::instance();
    auto& s = lcs::settings::get();
    static const uint64_t s_bias = f.image.get_load_bias();
    const std::string& n = test.name;
    float at[3];
    if (n == "mission") return mission_tick(f, test.mission, t);
    if (g_frame == 1 && n != "death" && n != "arrest" && n != "load") to_the_street();
    if (n != "death" && g_frame % 30 == 0) tr.heal_player();

    if (n == "walk" || n == "punch") {
        s.crowd_bands = n == "punch";
        LCSPrompts::instance().notify_keyboard_mouse();
        if (t < 5.0) return false;
        const bool target = chase(f, n == "punch", at);
        const auto p = tr.read_snapshot();
        const float dx = at[0] - p.pos[0], dy = at[1] - p.pos[1], d = std::hypot(dx, dy);
        // Every four seconds the player is put right behind the one they are after.
        static int s_jump = 0;
        if (target && n == "punch" && d > 2.0f && d < 80.0f && static_cast<int>(t / 4.0) != s_jump) {
            s_jump = static_cast<int>(t / 4.0);
            tr.teleport_to(at[0] - 1.1f * dx / d, at[1] - 1.1f * dy / d, at[2] + 0.2f, "test");
            tr.set_player_heading(std::atan2(-dx, dy) * 57.29578f);
        }
        f.hold('W', target && d > 1.2f);
        button(1, target && g_frame % 30 < 15); // blows
        if (g_frame % 600 == 0) tr.teleport_to(900.8f, -740.0f, 14.8f, "test");
        return t > 36.0;
    }
    if (n == "shoot" || n == "scope") {
        s.crowd_bands = 1;
        LCSPrompts::instance().notify_keyboard_mouse();
        if (g_frame == 30) tr.give_weapon(n == "scope" ? 28 : 24, 900);
        if (t < 5.0) return false;
        const bool target = chase(f, n == "scope" ? false : true, at);
        f.hold(0x02, true);
        f.hold(0x01, target && g_frame % 40 < 20);
        if (n == "scope" && g_frame % 120 == 0) f.picture("scratch/distant_scope.bmp");
        return t > 35.0;
    }
    if (n == "blast") {
        s.crowd_bands = s.distant_crowds > 0;
        if (t < 5.0) return false;
        if (g_frame % 90 == 0) {
            const auto p = tr.read_snapshot();
            if (nearest_distant_person(p.pos[0], p.pos[1], at)) {
                explosion(f, at);
            } else { // with the options off: ahead of the player, for comparison
                const float ahead[3] = {p.pos[0], p.pos[1] + 12.0f, p.pos[2]};
                explosion(f, ahead);
            }
        }
        if (g_frame % 90 == 45 && chase(f, true, at)) explosion(f, at);
        return t > 35.0;
    }
    if (n == "ram" || n == "speed") {
        static const uint64_t s_warp = f.image.find_symbol("_ZN4CPed14WarpPedIntoCarEP8CVehicle");
        s.crowd_bands = 1;
        if (g_frame == 20) tr.spawn_vehicle("kuruma", 152);
        if (g_frame == 90) {
            if (const uint64_t ped = player(f), car = tr.nearest_vehicle(60.0f); ped && car) {
                wr<uint32_t>(ped + 0x270, 18); // OBJECTIVE_ENTER_CAR_AS_DRIVER
                f.cpu.call_nested(s_warp, {ped, car});
            }
        }
        if (t < 5.0) return false;
        const uint64_t ped = player(f), car = ped && rd<uint8_t>(ped + 0x618) ? rd<uint64_t>(ped + 0x610) : 0;
        if (!car) return t > 10.0;
        if (n == "ram") {
            if (chase(f, true, at)) {
                const auto p = tr.read_snapshot();
                const float dx = at[0] - p.pos[0], dy = at[1] - p.pos[1], d = std::max(1.0f, std::hypot(dx, dy));
                if (g_frame % 60 < 30) { // units of 50 m/s
                    wr(car + 0x90, 0.4f * dx / d);
                    wr(car + 0x94, 0.4f * dy / d);
                }
            }
            return t > 40.0;
        }
        const float angle = static_cast<float>(t) * 0.12f;
        wr(car + 0x90, 0.9f * std::cos(angle));
        wr(car + 0x94, 0.9f * std::sin(angle));
        if (rd<float>(car + 0x48) < 5.0f || rd<float>(car + 0x48) > 60.0f) tr.teleport_to(1046.5f, -430.0f, 16.0f, "test");
        return t > 40.0;
    }
    if (n == "density") {
        s.crowd_bands = 1;
        static const uint64_t s_people = f.image.find_symbol("_ZN11CPopulation20PedDensityMultiplierE");
        static const uint64_t s_cars = f.image.find_symbol("_ZN8CCarCtrl20CarDensityMultiplierE");
        const bool none = t > 8.0 && t < 24.0;
        wr(s_people, none ? 0.0f : 1.0f);
        wr(s_cars, none ? 0.0f : 1.0f);
        if (g_frame % 100 == 0) tr.teleport_to(900.8f, g_frame % 200 ? -740.0f : -640.0f, 14.8f, "test");
        return t > 30.0;
    }
    if (n == "camera") {
        s.crowd_bands = 1;
        const uint64_t camera = f.image.find_symbol("TheCamera");
        if (g_frame % 30 == 1 && t > 6.0 && t < 26.0) {
            alignas(16) static float s_from[4], s_up[4] = {}, s_to[4];
            const auto p = tr.read_snapshot();
            const float side = t < 16.0 ? 150.0f : 60.0f;
            const float from[4] = {p.pos[0], p.pos[1] + side, p.pos[2] + 25.0f, 1.0f}, to[4] = {p.pos[0], p.pos[1], p.pos[2], 1.0f};
            std::memcpy(s_from, from, sizeof(from));
            std::memcpy(s_to, to, sizeof(to));
            f.cpu.call_nested(f.image.find_symbol("_ZN7CCamera26SetCamPositionForFixedModeERK7CVectorS2_"), {camera, reinterpret_cast<uint64_t>(s_from), reinterpret_cast<uint64_t>(s_up)});
            f.cpu.call_nested(f.image.find_symbol("_ZN7CCamera19TakeControlNoEntityERK7CVectorsi"), {camera, reinterpret_cast<uint64_t>(s_to), 2, 1});
        }
        static bool s_shot = false;
        if (t > 12.0 && !s_shot) {
            s_shot = true;
            f.picture("scratch/distant_camera.bmp");
            const auto c = rd<std::array<float, 3>>(camera + 0x30);
            const auto p = tr.read_snapshot();
            std::printf("[DistantTest] the scripted camera is %.0f m from the player\n", std::hypot(c[0] - p.pos[0], c[1] - p.pos[1]));
        }
        if (t < 26.0) return false;
        f.cpu.call_nested(f.image.find_symbol("_ZN7CCamera18RestoreWithJumpCutEb"), {camera, 1});
        return true;
    }
    if (n == "interior") {
        s.crowd_bands = 1;
        static const uint64_t s_area = f.image.find_symbol("_ZN5CGame8currAreaE");
        const int phase = static_cast<int>(t / 4.0); // four seconds outside, four inside
        static int s_before = -1;
        if (phase != s_before && phase > 0) {
            wr<int32_t>(s_area, phase % 2);
            if (phase % 4 == 1) tr.teleport_to(1195.8f, -348.8f, 24.8f, "test");
            if (phase % 4 == 3) tr.teleport_to(900.8f, -740.0f, 14.8f, "test");
        }
        s_before = phase;
        if (t < 32.0) return false;
        wr<int32_t>(s_area, 0);
        return true;
    }
    if (n == "teleport") {
        s.crowd_bands = 1;
        static constexpr float kPlaces[5][3] = {{900.8f, -740.0f, 14.8f}, {1195.8f, -348.8f, 24.8f}, {1050.8f, -420.0f, 14.8f}, {900.8f, -690.0f, 14.8f}, {785.0f, -645.0f, 15.2f}};
        static int s_last = -1;
        if (const int k = static_cast<int>(t / 3.0); k != s_last) {
            s_last = k;
            tr.teleport_to(kPlaces[k % 5][0], kPlaces[k % 5][1], kPlaces[k % 5][2], "test");
        }
        return t > 30.0;
    }
    if (n == "death" || n == "arrest" || n == "load") {
        s.crowd_bands = 1;
        static int s_ready = 0;
        if (g_frame == 1) {
            s_ready = 0;
            if (n == "load") tr.request_load_slot(std::max(0, tr.get_recent_save_slot()));
            else f.cpu.call_nested(f.image.find_symbol(n == "death" ? "_ZN11CPlayerInfo10KillPlayerEv" : "_ZN11CPlayerInfo12ArrestPlayerEv"), {s_bias + 0x872630});
        }
        s_ready = t > 12.0 && f.in_gameplay && !f.in_cutscene ? s_ready + 1 : 0;
        return s_ready > 240 || t > 60.0;
    }
    std::printf("[DistantTest] no test is called %s\n", n.c_str());
    return true;
}

} // namespace

bool distant_test_tick(const DistantTestFrame& f) {
    if (g_tests.empty()) {
        read_list(std::getenv("LCS_DIAG_DISTANT_TEST"));
        g_start = Clock::now();
        if (g_tests.empty()) return true;
    }
    const Test& test = g_tests[g_at];
    if (++g_frame == 1) {
        std::printf("[DistantTest] %s %d\n", test.name.c_str(), test.mission);
        std::fflush(stdout);
        g_start = Clock::now();
    }
    if (!tick(f, test, std::chrono::duration<double>(Clock::now() - g_start).count())) return false;
    let_go(f);
    const std::string label = test.mission < 0 ? test.name : "mission " + std::to_string(test.mission);
    distant_check_report(label.c_str());
    g_frame = 0;
    return ++g_at == g_tests.size();
}

} // namespace lcs::game
