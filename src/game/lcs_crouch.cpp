// Liberty City Stories still has all of Vice City's crouching: CPlayerPed::ProcessPlayerWeapon, PlayerControlM16 and
// PlayerControlSniper crouch and stand up again (also by sprinting, jumping or getting into a car), the weapons have
// their crouched shots and reloads, the police and gangs use it. Only the button is gone: CPad::DuckJustDown returns 0.
// Neither game walks crouched. The rules here are San Andreas' (command_of), the movement is our own (crouch_motion.h).
#include "game/lcs_crouch.h"

#include "cpu/callbacks.h"
#include "cpu/dynarmic_core.h"
#include "cpu/elf_loader.h"
#include "game/crouch_motion.h"
#include "game/lcs_aim_walk.h"
#include "game/lcs_execution.h"
#include "game/lcs_gore.h"
#include "game/lcs_trainer.h"
#include "game/pose_blend.h"
#include "graphics/gfx_backend.h"
#include "input/input_system.h"
#include "input/pc_controls.h"

#include <array>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <initializer_list>
#include <iostream>
#include <iterator>
#include <random>
#include <span>
#include <string>
#include <utility>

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

template <class T> T& at(uint64_t address) { return *reinterpret_cast<T*>(address); }

constexpr uint64_t kGotDuckJustDownRva = 0x802fd0ULL;
uint64_t g_clear_duck = 0, g_get_pad = 0, g_get_target = 0, g_get_weapon = 0, g_left_right = 0, g_up_down = 0, g_time_step = 0, g_camera = 0;
uint64_t g_blend = 0, g_set_time = 0, g_weapon_info = 0; // CAnimManager::BlendAnimation, CAnimBlendAssociation::SetCurrentTime, CWeaponInfo::GetWeaponInfo
uint64_t g_frame = 0; // CTimer::m_FrameCounter

// LCS_DIAG_CROUCH=weapon: crouches, walks, turns, aims, shoots, backs off, rolls, stands up by the button, crouches and sprints ([Crouch],
// scratch/crouch_<n>.bmp).
bool g_test = false;
int g_test_weapon = 0;
char g_test_way = 0; // LCS_DIAG_CROUCH=weapon:m on the move, weapon:a aiming and shooting (b: walks towards the camera, s: the same standing); tools/check_crouch.py reads the result
uint32_t g_test_time = 0;
uint64_t g_find_player = 0, g_time_ms = 0;
lcs::cpu::DynarmicCore* g_cpu = nullptr;

std::string g_test_part; // see kAiming
bool test_held() {
    static size_t s_next = 0;
    static bool s_down = false;
    static uint32_t s_start = 0;
    const uint32_t time = *reinterpret_cast<const uint32_t*>(g_time_ms);
    if (!s_start) s_start = time;
    g_test_time = time - s_start;
    auto& input = lcs::input::InputSystem::instance();
    if (const uint64_t ped = g_cpu->call_nested(g_find_player, {})) { // every change of the game's own flag
        static int s_was = 0;
        const int is = static_cast<int>(*reinterpret_cast<const uint64_t*>(ped + 0x1c0) >> 35 & 3);
        if (is != s_was) std::cout << "[Crouch] " << time - s_start << " ms: flags " << s_was << " -> " << is << ", move state "
                                   << *reinterpret_cast<const uint32_t*>(ped + 0x3e4) << "\n" << std::flush;
        s_was = is;
    }
    if (g_test_way == 'z') { // at random, from LCS_DIAG_SEED
        static std::minstd_rand s_random(std::getenv("LCS_DIAG_SEED") ? std::atoi(std::getenv("LCS_DIAG_SEED")) : 1);
        static uint32_t s_when = 2000;
        static bool s_given = false, s_aims = false;
        const auto pick = [](int n) { return static_cast<int>(s_random() / 7 % static_cast<unsigned>(n)); };
        if (!s_given && g_test_time > 1500) s_given = true, LCSTrainer::instance().give_weapon(17, 400), LCSTrainer::instance().give_weapon(19, 400), LCSTrainer::instance().give_weapon(g_test_weapon, 400);
        if (g_test_time < s_when) return s_down;
        s_when = g_test_time + 40 + static_cast<uint32_t>(pick(450));
        const int what = pick(14);
        std::cout << "[Crouch] random " << g_test_time << ": " << what << "\n";
        if (what < 5) s_aims = !s_aims, s_aims ? input.queue_joy_button_down(0, 7) : input.queue_joy_button_up(0, 7);
        else if (what < 7) input.queue_joy_axis(0, 0, static_cast<float>(pick(3) - 1)), input.queue_joy_axis(0, 1, static_cast<float>(pick(3) - 1));
        else if (what == 7) input.queue_joy_button_down(0, 1);
        else if (what == 8) input.queue_joy_button_up(0, 1);
        else if (what == 9) input.queue_joy_button_down(0, 0); // sprints
        else if (what == 10) input.queue_joy_button_up(0, 0);
        else if (what == 11) input.queue_joy_button_down(0, 2), input.queue_joy_button_up(0, 3); // jumps
        else if (what == 12) s_down = !s_down, input.queue_joy_button_up(0, 2);
        else lcs::input::PCControls::instance().on_mouse_wheel(pick(2) ? 120 : -120);
        return s_down;
    }
    struct Step { uint32_t at; const char* what; };
    static constexpr Step kSteps[] = {
        {2000, "weapon"}, {4000, "standing"}, {4100, "down"}, {4200, "up"}, {5500, "crouched"}, {5600, "walk"}, {6400, "from behind 1"}, {6490, "from behind 2"},
        {6580, "from behind 3"}, {6670, "from behind 4"}, {6760, "from behind 5"}, {6850, "from behind 6"}, {6940, "from behind 7"}, {7030, "from behind 8"}, {7400, "from the side 1"}, {7490, "from the side 2"}, {7580, "from the side 3"}, {7670, "from the side 4"},
        {7760, "from the side 5"}, {7850, "from the side 6"}, {7940, "from the side 7"}, {8030, "from the side 8"}, {8100, "side"}, {8400, "aside 1"}, {8700, "aside 2"}, {9100, "aside 3"},
        {9200, "stop"}, {9800, "aim"}, {10400, "aiming"}, {10500, "fire"}, {10700, "firing"}, {10900, "hold"}, {11000, "back"},
        {11500, "back 1"}, {11700, "back 2"}, {11800, "stop"}, {12200, "side"}, {12400, "roll 1"}, {12550, "roll 2"}, {12700, "roll 3"}, {12800, "stop"},
        {12900, "roll 4"}, {13050, "roll 5"}, {13400, "rest"}, {14000, "still crouched"}, {14100, "down"}, {14200, "up"}, {15300, "after the button"},
        {15400, "down"}, {15500, "up"}, {16500, "button again"}, {16600, "sprint"}, {17600, "sprinting"}, {17700, "stop"},
    };
    static constexpr Step kMoving[] = { // the stick stays forward: down, up, down; aims and lets go
        {2000, "weapon"}, {5400, "walk"}, {6500, "down"}, {6520, "= down"}, {6540, "moving 1"}, {6600, "up"}, {6640, "moving 2"}, {6800, "moving 3"}, {7600, "moving 4"},
        {7999, "= up"}, {8000, "down"}, {8100, "up"}, {8200, "moving 5"}, {9000, "down"}, {9020, "= down"}, {9040, "moving 6"}, {9100, "up"}, {9200, "moving 7"}, {10000, "aim"}, {10001, "= raise"}, {10500, "= aimed walk"}, {10800, "moving 8"},
        {11300, "rest"}, {11301, "= lowered walk"}, {11350, "moving 9"}, {11500, "moving 10"}, {12200, "moving 11"}, {12900, "stop"}, {13500, "moving 12"}, {13600, "= lowered"},
    };
    static constexpr Step kAiming[] = { // still, then walking; "= name" opens a part of the table
        {2000, "weapon"}, {4100, "down"}, {4200, "up"}, {5000, "= crouched"}, {5500, "aim"}, {5550, "= raise"}, {5700, "raising"}, {6100, "= aimed"}, {6400, "aimed"},
        {6600, "fire"}, {6601, "= shoot"}, {6700, "hold"}, {6750, "shot"}, {7300, "fire"}, {7500, "shooting 1"}, {7700, "shooting 2"}, {7900, "shooting 3"},
        {8300, "hold"}, {8800, "= aimed"}, {9000, "aimed again"}, {9300, "rest"}, {9301, "= lowered"}, {9500, "lowered 1"}, {10000, "lowered 2"},
        {10500, "walk"}, {10900, "= walk"}, {11200, "walking"}, {11300, "aim"}, {11301, "= raise"}, {11900, "= aimed walk"}, {12100, "aimed walking 1"},
        {12400, "aimed walking 2"}, {12500, "rest"}, {12501, "= lowered walk"}, {12800, "lowered walking"}, {13300, "stop"}, {13600, "= lowered"},
        {14000, "still crouched"}, {14300, "fire"}, {14301, "= shoot"}, {14600, "from the hip"}, {15300, "hold"}, {15800, "= lowered"}, {16300, "end"}, {16400, "= end"},
    };
    static constexpr Step kWalking[] = { // standing, aiming: forward, back, to the sides, diagonally, shooting on the way
        {2000, "weapon"}, {4000, "aim"}, {5000, "aimed"}, {5100, "walk"}, {5900, "forward 1"}, {6200, "forward 2"}, {6500, "stop"}, {7000, "still"}, {7100, "back"}, {7900, "back 1"},
        {8200, "back 2"}, {8500, "stop"}, {8700, "wheel"}, {9000, "still"}, {9100, "side"}, {9900, "right 1"}, {10200, "right 2"}, {10500, "left"}, {11300, "left 1"}, {11600, "left 2"},
        {11700, "diagonal"}, {12300, "diagonal 1"}, {12400, "fire"}, {12700, "firing"}, {13000, "hold"}, {13100, "stop"}, {13120, "slow"}, {13350, "slow 1"}, {13650, "slow 2"}, {13660, "stop"}, {13700, "rest"}, {13900, "wheel"}, {14300, "lowered"},
    };
    static constexpr Step kRunning[] = { // on the move already: aims, lets go, aims backwards, shoots until he reloads
        {2000, "weapon"}, {4500, "walk"}, {5300, "running"}, {5400, "aim"}, {5450, "50 ms"}, {5550, "150 ms"}, {5700, "300 ms"}, {6200, "800 ms"}, {6300, "rest"}, {6450, "let go"}, {7000, "running on"},
        {7100, "aim"}, {7200, "back"}, {8000, "back"}, {8100, "rest"}, {8250, "let go backwards"}, {8800, "running back"}, {8900, "aim"}, {9500, "side"}, {9600, "= five"}, {9700, "fire"},
        {10100, "firing 1"}, {10500, "firing 2"}, {10800, "firing 3"}, {11100, "firing 4"}, {11500, "firing 5"}, {12000, "firing 6"}, {12600, "firing 7"}, {13200, "hold"}, {13500, "after"}, {13600, "stop"}, {14200, "still"},
    };
    static constexpr Step kTurning[] = { // towards the camera, stands still, aims: he turns right round; then the same without stopping
        {2000, "weapon"}, {4000, "back"}, {4700, "stop"}, {5300, "aim"}, {5305, "still 1"}, {5335, "still 2"}, {5365, "still 3"}, {5395, "still 4"}, {5425, "still 5"}, {5455, "still 6"},
        {5485, "still 7"}, {5515, "still 8"}, {5560, "still 9"}, {5620, "still 10"}, {5900, "still 11"}, {6500, "rest"}, {7000, "back"}, {7700, "aim"}, {7705, "moving 1"}, {7735, "moving 2"},
        {7765, "moving 3"}, {7795, "moving 4"}, {7825, "moving 5"}, {7855, "moving 6"}, {7885, "moving 7"}, {7915, "moving 8"}, {7960, "moving 9"}, {8020, "moving 10"}, {8300, "moving 11"},
        {9000, "rest"}, {9030, "let go 1"}, {9100, "let go 2"}, {9500, "stop"},
    };
    static constexpr Step kFiring[] = { // shoots on the way: from the hip and aiming, standing and then crouched (with LCS_DIAG_FIRE)
        {2000, "weapon"}, {3500, "walk"}, {4490, "= hip"}, {4500, "fire"}, {5000, "hip"}, {5500, "hold"}, {6000, "= aim"}, {6010, "aim"}, {7000, "fire"}, {7500, "aimed"}, {8000, "hold"}, {8500, "rest"}, {8510, "stop"},
        {9500, "down"}, {9600, "up"}, {10000, "= crouched hip"}, {10010, "walk"}, {11000, "fire"}, {11500, "crouched hip"}, {12000, "hold"}, {12500, "= crouched aim"}, {12510, "aim"}, {13500, "fire"}, {14000, "crouched aim"}, {14500, "rest"}, {14600, "stop"},
    };
    static constexpr Step kHolding[] = {{2000, "weapon"}, {3000, "aim"}, {5500, "fire"}, {8500, "rest"}, {9000, "gets in"}, {9200, "gets in no more"}, {60000, "rest"}}; // LCS_DIAG_VEHICLE_SHOTS aims
    static const char* const s_vehicles = std::getenv("LCS_DIAG_VEHICLE_SHOTS");
    // Through a scope or a rocket launcher's sight, shot by shot.
    static constexpr Step kSight[] = {{2000, "weapon"}, {3000, "aim"}, {7500, "fire"}, {7700, "hold"}, {9500, "fire"}, {9700, "hold"}, {11500, "fire"}, {11700, "hold"}, {13500, "fire"}, {13700, "hold"}, {16000, "fire"}, {16200, "hold"}, {18000, "fire"}, {18200, "hold"}, {20000, "fire"}, {20200, "hold"}, {22000, "fire"}, {22200, "hold"}, {60000, "rest"}};
    static const std::span<const Step> s_steps = g_test_way == 'f' || g_test_way == 'p' ? std::span<const Step>(kFiring) : g_test_way == 'h' && g_test_weapon >= 28 && g_test_weapon <= 30 ? std::span<const Step>(kSight) : g_test_way == 't' ? std::span<const Step>(kTurning) : g_test_way == 'h' ? std::span<const Step>(kHolding).first(!s_vehicles || std::strncmp(s_vehicles, "heli", 4) ? std::size(kHolding) : 3) : g_test_way == 'r' ? std::span<const Step>(kRunning) : g_test_way == 'w' ? std::span<const Step>(kWalking) : g_test_way == 'm' ? std::span<const Step>(kMoving) : g_test_way == 'a' || g_test_way == 'b' || g_test_way == 's' ? std::span<const Step>(kAiming) : std::span<const Step>(kSteps);
    static bool s_taps = false, s_tapped = false; // p: short clicks instead of the button held down
    if (const bool tap = s_taps && (time - s_start) % 300 < 60; tap != s_tapped) s_tapped = tap, tap ? input.queue_joy_button_down(0, 1) : input.queue_joy_button_up(0, 1);
    if (s_next < s_steps.size() && time - s_start >= s_steps[s_next].at) { // one a frame: a press must be seen
        const std::string what = s_steps[s_next++].what;
        if (what[0] == '=') {
            if (const uint64_t ped = g_test_part.empty() && g_test_way != 'f' && g_test_way != 'p' ? g_cpu->call_nested(g_find_player, {}) : 0) { // five in the clip: he reloads on the way
                auto& clip = at<int32_t>(ped + 0x6a8 + at<uint8_t>(ped + 0x7cc) * 0x1cULL + 8);
                clip = std::min(clip, 5);
            }
            g_test_part = what.substr(2);
        }
        else if (what == "wheel") lcs::input::PCControls::instance().on_mouse_wheel(120);
        else if (what == "weapon") g_test_way == 'w' ? (void)LCSTrainer::instance().give_weapon(g_test_weapon == 17 ? 26 : 17, 50) : void(), LCSTrainer::instance().give_weapon(g_test_weapon, 200), std::getenv("LCS_DIAG_TYRES") ? LCSTrainer::instance().spawn_vehicle("kuruma", 152) : void();
        else if (what == "down") s_down = g_test_way != 's' && g_test_way != 'w' && g_test_way != 'r' && g_test_way != 'h' && g_test_way != 't';
        else if (what == "up") s_down = false;
        else if (what == "walk") input.queue_joy_axis(0, 1, g_test_way == 'b' ? 1.0f : -1.0f);
        else if (what == "sprint") input.queue_joy_axis(0, 1, -1.0f), input.queue_joy_button_down(0, 0);
        else if (what == "back") g_test_time > 7900 && g_test_way == 'r' ? void() : input.queue_joy_axis(0, 0, 0.0f), input.queue_joy_axis(0, 1, 1.0f);
        else if (what == "side") input.queue_joy_axis(0, 1, 0.0f), input.queue_joy_axis(0, 0, 1.0f);
        else if (what == "slow") input.queue_joy_axis(0, 1, -0.45f); // the Walk key
        else if (what == "left") input.queue_joy_axis(0, 0, -1.0f);
        else if (what == "diagonal") input.queue_joy_axis(0, 1, -1.0f);
        else if (what == "hold") s_taps = false, input.queue_joy_button_up(0, 1);
        else if (what == "stop") input.queue_joy_axis(0, 0, 0.0f), input.queue_joy_axis(0, 1, 0.0f), input.queue_joy_button_up(0, 0);
        else if (what == "aim") input.queue_joy_button_down(0, 7);
        else if (what == "fire" && g_test_way == 'p') s_taps = true;
        else if (what == "fire") input.queue_joy_button_down(0, 1);
        else if (what == "gets in") input.queue_joy_button_down(0, 3);
        else if (what == "gets in no more") input.queue_joy_button_up(0, 3);
        else if (what == "rest") s_taps = false, input.queue_joy_button_up(0, 1), input.queue_joy_button_up(0, 7);
        else {
            const uint64_t ped = g_cpu->call_nested(g_find_player, {});
            const auto* p = reinterpret_cast<const float*>(ped + 0x40);
            const uint64_t weapon = ped + 0x6a8 + *reinterpret_cast<const uint8_t*>(ped + 0x7cc) * 0x1cULL;
            std::cout << "[Crouch] " << what << ": ducking " << (*reinterpret_cast<const uint64_t*>(ped + 0x1c0) >> 36 & 1) << ", at " << p[0]
                      << " " << p[1] << " " << p[2] << ", heading " << at<float>(ped + 0x5c8) << ", camera " << at<float>(g_camera + 0x160) << ", rounds " << *reinterpret_cast<const int32_t*>(weapon + 0xc) << "\n" << std::flush;
            gore::Skeleton s;
            if (const float* m = gore::skeleton_of(ped, s)) {
                std::cout << "[Crouch]   above the ped's lowest point: pelvis, left and right ankle and toes";
                for (const int tag : {1, 43, 54, 53, 55}) std::cout << " " << m[std::max(0, s.index(tag)) * 16 + 14] - p[2] + 1.0f;
                if (const int arm = s.index(22), hand = s.index(24); arm >= 0 && hand >= 0) {
                    const float *a = m + arm * 16 + 12, *h = m + hand * 16 + 12;
                    std::cout << ", right arm up " << std::atan2(h[2] - a[2], std::hypot(h[0] - a[0], h[1] - a[1])) * 57.3f << " degrees";
                }
                std::cout << "\n" << std::flush;
            }
            static int s_picture = 0;
            lcs::graphics::gfx::request_screenshot(("scratch/crouch_" + std::to_string(s_picture++) + ".bmp").c_str());
        }
    }
    return s_down;
}

// The game asks up to twice a frame: the same answer both times.
bool just_down() {
    static uint32_t s_frame = 0;
    static bool s_held = false, s_pressed = false;
    if (const uint32_t frame = *reinterpret_cast<const uint32_t*>(g_frame); frame != s_frame) {
        s_frame = frame;
        const bool held = lcs::input::PCControls::instance().kb_crouch() || lcs::input::InputSystem::instance().pad_crouch() ||
                          (g_test && test_held());
        s_pressed = held && !s_held;
        s_held = held;
    }
    return s_pressed;
}

using gore::Vec;
using execution::Basis;
constexpr float kFade = 0.16f, kFadeTurning = 0.12f; // seconds; as much longer for half a turn
constexpr float kRaise = 0.2f, kLinger = 0.8f;       // raising a weapon, keeping it up after a shot
using Bones = std::array<float, gore::kMaxBones * 16>;
struct Motion {
    uint64_t ped = 0;             // the player
    float heading = 0;            // the game would face the camera all the time
    float walk = 0, phase = 0;    // -1..1 of the full speed; 0..1 of the cycle
    int roll = 0;                 // which way
    float roll_time = 0;
    float fade = 0;               // seconds left from the pose last drawn into the new one
    bool ducking = false, aiming = false;
    bool aimed = false;           // shown with the game's own aimed or reloading upper body
    bool both = false, pistol = false; // the weapon is for both hands; is a pistol
    float breath = 0;             // -1..1
    bool down = false;            // the crouched pose has been reached
    float gap = 0;                // seconds since it was all there
    int count = 0;
    Bones level{};                // the weapon held to aim, in the ped's space
    int shot_weapon = 0, level_weapon = 0; // whose shot `shot_time` and whose hold `level` are
    float shot_time = -1, wait = 0, linger = 0;
    bool over = false;            // the last shot's kick is
    bool held = false;            // the weapon still up after a shot
    float asked = 0;              // seconds the next fade takes at least
    float whole = kFade;          // of the fade
    float turn = 0;               // of the body, on the way
    bool changed = false;         // a fade is to start from the pose drawn last
    Vec place;                    // of the pose drawn last
    float facing = 0;             // the hips', as the game has them
    bool armed = false;           // aiming or shooting then
    Bones drawn{}, own{}, from{}; // as drawn, in the world and in the ped's space; the fade's start
    void change(float time = kFade) { changed = true, asked = std::max(asked, time), fade = std::max(fade, 0.01f); }
    bool moving() const { return walk != 0 || roll != 0; }
};
Motion g_move;

bool ducking(uint64_t ped) { return (at<uint64_t>(ped + 0x1c0) >> 36 & 1) != 0; }

// The ped's animations: +0 next, +0x10 flags, +0x18 weight, +0x38 its change, +0x3c time, +0x44 the number.
template <class Each> void animations(uint64_t ped, Each each) {
    const uint64_t clump = at<uint64_t>(ped + 0x70), data = clump ? at<uint64_t>(clump + 0x30) : 0;
    for (uint64_t a = data ? at<uint64_t>(data) : 0; a; a = at<uint64_t>(a)) each(a, static_cast<int>(at<int16_t>(a + 0x44)));
}
constexpr int kShot = 0xca, kReload = 0xcc, kDuck = 0x9b; // crouched; 0x99 and 0x9a are the other peds'
bool crouched_one(int id) { return (id >= 0x99 && id <= kDuck) || id == kShot || id == kReload; }
float length_of(uint64_t animation) { return at<float>(at<uint64_t>(animation + 0x30) + 0x24); }
void set_time(uint64_t animation, float time) { g_cpu->call_nested_f(g_set_time, {animation}, {time}); }

int weapon_of(uint64_t ped) { return at<int32_t>(ped + 0x6a8 + at<uint8_t>(ped + 0x7cc) * 0x1cULL); }
// CWeaponInfo: +0x48 where the loop of the crouched shot starts, and he holds it to aim; +0x4c its end; +0x64 flags.
uint64_t info_of(int weapon) { return g_cpu->call_nested(g_weapon_info, {static_cast<uint64_t>(weapon)}); }
bool is_shotgun(int weapon) { return weapon >= 19 && weapon <= 21; }

// The shotguns' times do not fit their animation: it is held with the barrel still 45 degrees up on its way down, and for two of
// them the loop ends after the animation does, so he lowered the gun after every shot. While he is crouched with one.
void fix_shotgun(uint64_t ped) {
    static uint64_t s_at = 0;
    static float s_start = 0, s_end = 0;
    const int weapon = weapon_of(ped);
    const uint64_t info = is_shotgun(weapon) && ducking(ped) ? info_of(weapon) : 0;
    if (info != s_at) {
        if (s_at) at<float>(s_at + 0x48) = s_start, at<float>(s_at + 0x4c) = s_end;
        if (info) s_start = at<float>(info + 0x48), s_end = at<float>(info + 0x4c);
        s_at = info;
    }
    if (!info) return;
    at<float>(info + 0x48) = std::max(s_start, 0.367f);
    at<float>(info + 0x4c) = std::min(s_end, 0.92f);
}

// The first part of the crouched shot swings the weapon up from the ground, barrel to the sky. He goes straight from the pose shown
// last to where it is held, kRaise long, and only then may the shot come. The guns of single shots go back to it from the end of
// the kick in a jump: a fade, and the pump-action ones wait, for the pace of their table. After the last shot's kick (the loop's
// end) the animation lifts the barrel, lowers it to the ground, and takes no other shot meanwhile: over at once, and the weapon
// stays up (`held`).
void raise(uint64_t ped, int weapon, float dt) {
    Motion& m = g_move;
    uint64_t shot = 0, over = 0;
    animations(ped, [&](uint64_t a, int id) { if (id == kShot) (at<float>(a + 0x38) >= 0 ? shot : over) = a; });
    m.over = over && !shot;
    if (!shot || weapon != m.shot_weapon) m.shot_weapon = weapon, m.shot_time = -1, m.wait = m.held ? 0.02f : kRaise;
    if (!shot || weapon < 17 || weapon > 27) return;
    const uint64_t info = info_of(weapon);
    const float time = at<float>(shot + 0x3c);
    if (weapon >= 18 && weapon <= 21 && m.shot_time > time + 0.2f) m.change(0.15f), m.wait = weapon >= 20 ? 0.15f : 0.0f;
    m.shot_time = time;
    m.over = m.wait <= 0 && at<uint32_t>(ped + 0x3dc) == 16 && time > at<float>(info + 0x4c) + 0.035f;
    if (m.wait <= 0 && !m.over) return;
    m.wait -= dt;
    set_time(shot, m.over ? length_of(shot) - 0.002f : at<float>(info + 0x48));
}

// Lowering a weapon, the game goes back to the standing animations and forgets the crouched one (0x9b), while the ped still
// counts as crouched: he stood up. Never while he aims or shoots: that is an animation of its own (0xca), which this one
// would push out, and with it the shot.
void keep_crouched(uint64_t ped) {
    bool there = false;
    animations(ped, [&](uint64_t a, int id) { there |= crouched_one(id) && id != kShot && at<float>(a + 0x38) >= 0; });
    const uint64_t clump = at<uint64_t>(ped + 0x70);
    if (there || !clump) return;
    const uint64_t a = g_cpu->call_nested_f(g_blend, {clump, 0, kDuck}, {1000.0f}); // at once: the game's own way there half stands up
    if (!a) return;
    at<uint16_t>(a + 0x10) &= ~8; // it stays at its end, as in CPed::SetDuck
    set_time(a, length_of(a) - 0.002f);
    g_move.change();
}

// Does the whole pose come from the crouched animations: the pose, the shots, the reloads? Less half stands.
bool all_crouched(uint64_t ped) {
    float part = 0;
    animations(ped, [&](uint64_t a, int id) { if (crouched_one(id)) part += at<float>(a + 0x18); });
    return std::fabs(part - 1.0f) <= 0.02f;
}
bool can_complete(uint64_t ped) { // standing by, attacking, aiming; not falling or hurt
    const uint32_t state = at<uint32_t>(ped + 0x3dc);
    return state == 1 || state == 16 || state == 22;
}
// From one crouched animation to the next, as after every shot of a shotgun, the game fades through the standing pose under
// them and he bobs up. Once down there is no such fade, only ours from the pose shown last.
void complete_crouch(uint64_t ped) {
    if (!g_move.down || !can_complete(ped) || all_crouched(ped)) return;
    const auto end = [](uint64_t a) { const float change = at<float>(a + 0x38); return change > 0 ? 1.0f : change < 0 ? 0.0f : at<float>(a + 0x18); };
    float part = 0;
    animations(ped, [&](uint64_t a, int id) { if (crouched_one(id)) part += end(a); });
    if (std::fabs(part - 1.0f) > 0.02f) return;
    animations(ped, [&](uint64_t a, int id) {
        if (!crouched_one(id)) return;
        at<float>(a + 0x18) = end(a);
        if (at<float>(a + 0x38) > 0) at<float>(a + 0x38) = 0;
    });
    g_move.change();
}

// Before CPed::UpdatePosition, which makes +0x5c0 (metres in 1/50 s) the ped's speed: walls and slopes stay the game's.
void on_update_position(uint64_t ped) {
    if (!ped || at<uint32_t>(ped + 0x650) != 0) return; // the player
    Motion& m = g_move;
    const float step = std::clamp(at<float>(g_time_step), 0.0f, 3.0f), dt = step / 50.0f;
    m.ped = ped;
    m.fade = std::max(0.0f, m.fade - dt);
    m.linger = std::max(0.0f, m.linger - dt);
    fix_shotgun(ped);
    const bool walked = m.walk != 0;
    const auto stand = [&] { m.walk = 0, m.roll = 0, m.ducking = m.aiming = m.aimed = m.held = false; };
    if (!ducking(ped) || execution::owns(ped)) {
        if (m.moving() || m.ducking) m.change();
        stand();
        aim_walk::move(ped);
        return;
    }
    float& heading = at<float>(ped + 0x5c8);
    const bool began = !m.ducking;
    if (began) m.heading = heading, m.change(0.25f);
    m.ducking = true;
    const uint64_t pad = g_cpu->call_nested(g_get_pad, {0});
    const auto stick = [&](uint64_t f) { return static_cast<float>(static_cast<int16_t>(g_cpu->call_nested(f, {pad}))) / 128.0f; };
    const float right = stick(g_left_right), forward = -stick(g_up_down);
    const int weapon = weapon_of(ped);
    const bool aiming = weapon >= 12 && (g_cpu->call_nested(g_get_target, {pad}) & 0xff) != 0; // blades do not aim
    const bool firing = (g_cpu->call_nested(g_get_weapon, {pad}) & 0xff) != 0;
    // Rocket launcher, flamethrower, M60 and minigun: the game has no crouched shot for them, so he gets up.
    if (weapon >= 30 && weapon <= 33 && (aiming || firing)) {
        g_cpu->call_nested(g_clear_duck, {ped, 1});
        m.change();
        stand();
        return;
    }
    m.aiming = aiming || firing;
    raise(ped, weapon, dt);
    crouch::Command want = crouch::command_of(right, forward, aiming);
    const uint32_t state = at<uint32_t>(ped + 0x3dc); // 1 neither points a weapon (22) nor attacks (16)
    if (aiming || want.walk != 0) m.linger = 0;
    else if (state == 16) m.linger = kLinger;
    // Only then the arms and the back are the game's; its crouch is one squat for every weapon.
    bool aimed = state != 1;
    animations(ped, [&](uint64_t a, int id) { aimed |= (id == kShot || id == kReload) && at<float>(a + 0x18) > 0.02f; });
    const bool held = (!aimed ? m.linger > 0 : m.over) && m.level_weapon == weapon && !m.roll; // one click after another: he keeps it up between them
    aimed |= held;
    if (aimed != m.aimed || held != m.held) m.change(aimed ? 0.22f : 0.3f);
    m.aimed = aimed, m.held = held;
    m.pistol = weapon == 17 || weapon == 18 || weapon == 22;
    m.both = is_shotgun(weapon) || weapon >= 25;
    if (state == 1) keep_crouched(ped);
    complete_crouch(ped);
    if (aiming || firing || m.roll) m.heading = heading;
    if (firing && !m.roll) want = {}, m.walk = 0;

    if (!m.roll && want.roll) m.roll = want.roll, m.roll_time = 0, m.walk = 0, m.change();
    float along = 0, aside = 0; // m/s
    if (m.roll) {
        const float before = crouch::roll_at(m.roll_time).way;
        m.roll_time += dt;
        if (dt > 0) aside = static_cast<float>(m.roll) * (crouch::roll_at(m.roll_time).way - before) * crouch::kRollLength / dt;
        if (m.roll_time >= crouch::kRollTime) m.roll = 0, m.change();
    } else {
        const float most = began ? 1.0f : step * 0.07f; // on the move already: no stop between the run and the crouched one
        m.walk += std::clamp(want.walk - m.walk, -most, most);
        if (std::fabs(m.walk) < 0.01f && want.walk == 0) m.walk = 0;
        // Locked on, to who he aims at: the game only twists his chest there, and forward would lead aside. Free aim turns him itself.
        const uint64_t target = aiming && !at<uint8_t>(ped + 0xda1) ? at<uint64_t>(ped + 0x7d0) : 0;
        if (target || (!aiming && want.walk > 0)) {
            const float to = target ? std::atan2(at<float>(ped + 0x40) - at<float>(target + 0x40), at<float>(target + 0x44) - at<float>(ped + 0x44))
                                    : std::atan2(-right, forward) - at<float>(g_camera + 0x160);
            const float off = std::remainder(to - m.heading, 2 * crouch::kPi), turn = 9.0f * dt;
            m.heading = std::remainder(m.heading + std::clamp(off, -turn, turn), 2 * crouch::kPi);
        }
        heading = at<float>(ped + 0x5cc) = m.heading;
        if (m.walk != 0) {
            if (!walked) m.phase = 0;
            m.phase = std::fmod(m.phase + dt / crouch::cycle_of(m.walk), 1.0f);
            along = m.walk * (m.walk > 0 ? crouch::kForward : crouch::kBackward);
        }
        if ((m.walk != 0) != walked) m.change();
    }
    if (along == 0 && aside == 0) return;
    const float s = std::sin(heading), c = std::cos(heading);
    at<float>(ped + 0x5c0) = (-s * along + c * aside) / 50.0f;
    at<float>(ped + 0x5c4) = (c * along + s * aside) / 50.0f;
}

Basis basis_at(const float* m) { return {{m[0], m[1], m[2]}, {m[4], m[5], m[6]}, {m[8], m[9], m[10]}}; }
Vec place_at(const float* m) { return {m[12], m[13], m[14]}; }
void put_bone(float* m, const Basis& b, Vec p) {
    const Vec rows[4] = {b.right, b.up, b.at, p};
    for (int r = 0; r < 4; ++r) m[r * 4] = rows[r].x, m[r * 4 + 1] = rows[r].y, m[r * 4 + 2] = rows[r].z;
}

// The game builds a skeleton from each bone's own turn, parents first (RslTAnimTreeUpdateMatrices); so does this. A bone
// named in pose_of gets that direction, one that is not keeps its turn on its parent, and every bone keeps its
// place on its parent: no length changes. The legs are worked out from where the feet stand.
void write_motion(const Motion& move, const Basis& own, Vec origin, float* m, const gore::Skeleton& s) {
    const Vec ground = origin - Vec{0, 0, 1.0f};
    const int pelvis = s.index(1), spine = s.index(2);
    if (pelvis < 0 || spine < 0) return;
    const int thighs[2] = {s.index(41), s.index(51)};
    const auto upper = [&](int i) { // the legs hang from the spine in this game, not from the pelvis
        for (const int thigh : thighs) if (thigh >= 0 && s.under(i, thigh)) return false;
        return s.under(i, spine);
    };
    std::array<float, gore::kMaxBones * 16> old;
    std::memcpy(old.data(), m, static_cast<size_t>(s.count) * 16 * sizeof(float));
    const auto was = [&](int i) { return basis_at(old.data() + i * 16); };
    const auto offset = [&](int i) { return was(s.parent[i]).in(place_at(old.data() + i * 16) - place_at(old.data() + s.parent[i] * 16)); };

    const float part = move.roll ? crouch::roll_at(move.roll_time).part : 1.0f; // of the roll; the rest is the pose before and after it
    const crouch::Pose roll = move.roll ? crouch::roll_pose(move.roll_time, move.roll) : crouch::Pose{};
    crouch::Pose pose = move.walk == 0 ? crouch::rest(move.breath) : crouch::pose_of(move.walk, move.phase, move.both ? crouch::Carry::BothHands : crouch::Carry::OneHand);
    const bool aimed = move.aimed;
    // The hips' turn. Aiming, the game turns them up to 65 degrees to the right with the back; walking that would put one leg
    // through the other, and hips straight ahead under such a back wring the waist flat: each bone takes a part of it.
    const Vec hipsAt = own.in(was(pelvis).at);
    const float turn = aimed ? std::clamp(std::atan2(hipsAt.y, -hipsAt.x), -0.4f, 0.4f) : 0.4f;
    // Walking he leans forward under the weapon, which keeps its aim: only the back turns, not the arms.
    const auto most = [&](int tag) { return tag == 1 ? 0.38f : tag == 2 ? 0.52f : tag == 3 ? 0.8f : 4.0f; };
    const auto lean = [&](int tag) { return tag == 1 ? 10.0f : tag == 2 ? 14.0f : tag == 3 ? 22.0f : tag == 4 ? 14.0f : 0.0f; };
    const Vec hips = place_at(old.data() + pelvis * 16);
    Vec to = aimed && move.walk == 0 ? hips : ground + own.out(pose.hips);
    if (move.roll)
        to = to + (ground + own.out(roll.hips) - to) * part;
    std::array<Basis, gore::kMaxBones> base; // without the roll

    for (int i = 0; i < s.count; ++i) {
        const int up = s.parent[i], tag = s.id[i];
        const Basis parent = i ? basis_at(m + up * 16) : own, before = i ? was(up) : own;
        const Vec p = i == pelvis ? to : i ? place_at(m + up * 16) + parent.out(offset(i)) : to + place_at(old.data()) - hips;
        if (move.walk != 0 && (tag == 41 || tag == 51)) { // the leg, down to where its foot stands
            const int side = tag == 51, shin = s.index(tag + 1), foot = s.index(tag + 2), toe = s.index(side ? 55 : 54);
            if (shin > i && foot > shin && toe > foot) {
                const crouch::Step step = crouch::step_of(move.walk, move.phase, side, offset(toe), turn);
                const Vec ankle = ground + own.out(step.ankle);
                const crouch::Leg leg = crouch::bend(p, ankle, own.out({std::sin(crouch::knee_turn(turn, side)), std::cos(crouch::knee_turn(turn, side)), 0}), gore::length(offset(shin)), gore::length(offset(foot)));
                const Vec hinge = own.in(gore::cross(leg.ankle - leg.knee, leg.knee - p));
                pose.set(tag, crouch::along(own.in(leg.knee - p), hinge));
                pose.set(tag + 1, crouch::along(own.in(leg.ankle - leg.knee), hinge));
                pose.set(tag + 2, step.foot);
                pose.set(side ? 55 : 54, step.toes);
            }
        }
        const Basis within{before.in(was(i).right), before.in(was(i).up), before.in(was(i).at)};
        Basis b{parent.out(within.right), parent.out(within.up), parent.out(within.at)};
        const bool games = aimed && (i == pelvis || upper(i)); // aims with the game's own arms and back
        if (games) {
            b = was(i);
            if (const float part = std::min(1.0f, std::fabs(move.walk) * 2.0f); part > 0 && tag >= 1 && tag <= 4) {
                const Vec at = own.in(b.at);
                const float yaw = std::atan2(at.y, -at.x), by = -lean(tag) * crouch::kPi / 180.0f * part, back = (yaw - std::clamp(yaw, -most(tag), most(tag))) * part;
                const auto round = [&](Vec v) { return gore::turned(gore::turned(v, own.at, back), own.right, by); };
                b = {round(b.right), round(b.up), round(b.at)};
            }
        }
        else if (aimed && move.walk == 0) b = was(i);
        else if (const Basis* want = pose.of(tag)) b = {own.out(want->right), own.out(want->up), own.out(want->at)};
        if (move.roll) {
            const Basis& up = i ? base[s.parent[i]] : own;
            if (i && !pose.of(tag) && !aimed) b = {up.out(within.right), up.out(within.up), up.out(within.at)};
            base[i] = b;
            if (const Basis* want = roll.of(tag)) b = crouch::between(b, {own.out(want->right), own.out(want->up), own.out(want->at)}, part);
            else if (i) b = {parent.out(up.in(b.right)), parent.out(up.in(b.up)), parent.out(up.in(b.at))};
        }
        put_bone(m + i * 16, b, p);
    }
    if (!move.roll) return;
    float low = 0; // nothing goes into the ground
    for (int i = 0; i < s.count; ++i) low = std::max(low, ground.z + 0.05f - m[i * 16 + 14]);
    for (int i = 0; i < s.count; ++i) m[i * 16 + 14] += low * part;
}

// Crouched the game holds a pistol out on straight arms. Both hands come back towards the shoulder, and over to that side
// instead of before his face, the elbows down and out;
// the hands keep their turn, and with it the aim, and the shot's kick.
void bend_arms(const Basis &own, float *m, const gore::Skeleton &s) {
    constexpr float kBack = 0.13f, kAside = 0.11f;
    const auto at = [&](int i) { return place_at(m + i * 16); };
    const int gun = s.index(24), shoulder = s.index(22), fore = s.index(23);
    if (gun < 0 || shoulder < 0 || fore < 0)
        return;
    const float reach = gore::length(at(gun) - at(shoulder)), arm = gore::length(at(fore) - at(shoulder)) + gore::length(at(gun) - at(fore));
    const float out = crouch::smooth((reach / arm - 0.8f) / 0.15f); // reloading they are bent already
    const Vec back = (gore::unit(at(shoulder) - at(gun), own.up) * kBack + own.right * kAside) * out;
    for (const int tag : {22, 32}) {
        const int upper = s.index(tag), lower = s.index(tag + 1), hand = s.index(tag + 2);
        if (upper < 0 || lower <= upper || hand <= lower)
            return;
        const Vec from = at(upper), to = at(hand) + back, elbow = at(lower);
        const crouch::Leg bent = crouch::bend(from, to, own.out({tag == 22 ? 0.75f : -0.75f, 0, -0.65f}), gore::length(elbow - from), gore::length(at(hand) - elbow));
        const Vec hinge = gore::cross(bent.ankle - bent.knee, bent.knee - from), moved = bent.ankle - at(hand);
        for (int i = hand; i < s.count; ++i)
            if (s.under(i, hand))
                put_bone(m + i * 16, basis_at(m + i * 16), at(i) + moved);
        put_bone(m + upper * 16, crouch::along(bent.knee - from, hinge), from);
        put_bone(m + lower * 16, crouch::along(bent.ankle - bent.knee, hinge), bent.knee);
    }
}

} // namespace

namespace {
struct Place { // of the ped
    Basis axes;
    Vec origin;
};
Bones world_of(const Bones& own, const Place& at) {
    Bones out;
    for (size_t i = 0; i < out.size(); i += 4) {
        const Vec v{own[i], own[i + 1], own[i + 2]}, w = i % 16 == 12 ? at.origin + at.axes.out(v) : at.axes.out(v);
        out[i] = w.x, out[i + 1] = w.y, out[i + 2] = w.z, out[i + 3] = 0;
    }
    return out;
}
void keep(Bones& own, const float* m, size_t size, const Place& at) {
    for (size_t i = 0; i < size; i += 4) {
        const Vec v{m[i], m[i + 1], m[i + 2]}, in = at.axes.in(i % 16 == 12 ? v - at.origin : v);
        own[i] = in.x, own[i + 1] = in.y, own[i + 2] = in.z;
    }
}
// The weapon held to aim, for when he keeps it up; and the pistols' crouched shots: they throw it straight up, both arms before
// his face. Half of that.
void hold_level(uint64_t ped, const Place& place, float* m, const gore::Skeleton& s) {
    Motion& move = g_move;
    if (!move.aimed || move.roll || move.walk != 0) return;
    const int weapon = weapon_of(ped);
    const auto toward = [&](float k) {
        float turn = 0;
        pose_blend::blend(m, world_of(move.level, place).data(), s, s.index(1), place.origin, turn, k);
    };
    if (move.held) return toward(0);
    if (weapon < 17 || weapon > 27) return;
    const float hold = at<float>(info_of(weapon) + 0x48);
    float time = -1;
    animations(ped, [&](uint64_t a, int id) { if (id == kShot && at<float>(a + 0x18) > 0.99f) time = at<float>(a + 0x3c); });
    if (time > hold - 0.001f && time < hold + 0.04f) keep(move.level, m, static_cast<size_t>(s.count) * 16, place), move.level_weapon = weapon;
    else if ((weapon == 17 || weapon == 18) && move.level_weapon == weapon && time > hold) toward(0.5f);
}
void show_crouch(uint64_t ped) {
    Motion& move = g_move;
    if (!ped || ped != move.ped) return; // standing too: a fade starts from the pose shown last
    gore::Skeleton s;
    float* m = gore::skeleton_of(ped, s);
    const size_t size = static_cast<size_t>(s.count) * 16;
    if (!m || (s.count == move.count && !std::memcmp(m, move.drawn.data(), size * sizeof(float)))) return; // done in this frame
    const float heading = at<float>(ped + 0x5c8), sn = std::sin(heading), cs = std::cos(heading);
    const Basis own{{cs, sn, 0}, {-sn, cs, 0}, {0, 0, 1}};
    const Vec origin = place_at(reinterpret_cast<const float*>(ped + 0x10));
    // Letting go of the aim while he reloads, the game takes every animation off him; without a crouched one CPed::Duck stands him
    // up in the next frame, before on_update_position.
    if (move.ducking && ducking(ped) && at<uint32_t>(ped + 0x3dc) == 1 && !execution::owns(ped)) keep_crouched(ped);
    if (move.ducking) {
        move.breath = std::sin(static_cast<float>(at<uint32_t>(g_time_ms) % 3200u) * (2 * crouch::kPi / 3200.0f));
        hold_level(ped, {own, origin}, m, s);
        const bool pistol = move.aimed && move.pistol;
        if (pistol && move.roll) bend_arms(own, m, s); // before the roll goes over it, else the arms are straight for a moment as he comes up
        if (move.moving() || !move.aimed) write_motion(move, own, origin, m, s);
        if (pistol && !move.roll) bend_arms(own, m, s);
    } else aim_walk::pose_walk(m, s, heading, &at<float>(ped + 0x40));
    // The game turns him to the camera at once when he aims, and cuts from the raising of a long gun to the end of it: he turns
    // instead. While he aims the body is as quick as the mouse.
    const int pelvis = s.index(1);
    const bool armed = at<uint32_t>(ped + 0x3dc) == 22 || at<uint32_t>(ped + 0x3dc) == 16;
    const float facing = pelvis < 0 ? 0 : pose_blend::facing(m + pelvis * 16) - (armed || move.ducking ? heading : 0);
    if (move.ducking) { // on_update_position knows when
    } else if (armed == move.armed) {
        if (std::fabs(std::remainder(facing - move.facing, 2 * crouch::kPi)) > 0.35f && can_complete(ped)) move.change();
    } else if (can_complete(ped)) move.change();
    move.facing = facing, move.armed = armed;
    if (std::exchange(move.changed, false)) {
        move.asked = std::max(move.asked, kFade);
        move.fade = 0;
        if (s.count == move.count && pelvis >= 0 && gore::length(origin - move.place) < 1.5f) {
            for (size_t i = 0; i < size; i += 4) { // where it is in the world, whatever his heading has become
                const Vec v{move.drawn[i], move.drawn[i + 1], move.drawn[i + 2]}, in = own.in(i % 16 == 12 ? v - move.place : v);
                move.from[i] = in.x, move.from[i + 1] = in.y, move.from[i + 2] = in.z;
            }
            move.turn = std::remainder(pose_blend::facing(m + pelvis * 16) - pose_blend::facing(move.drawn.data() + pelvis * 16), 2 * crouch::kPi);
            move.fade = move.whole = move.asked + kFadeTurning * std::fabs(move.turn) / crouch::kPi;
        }
    }
    if (s.count == move.count && move.fade > 0) {
        std::array<float, gore::kMaxBones * 16> from;
        for (size_t i = 0; i < size; i += 4) {
            const Vec v{move.from[i], move.from[i + 1], move.from[i + 2]}, w = i % 16 == 12 ? origin + own.out(v) : own.out(v);
            from[i] = w.x, from[i + 1] = w.y, from[i + 2] = w.z;
        }
        pose_blend::blend(m, from.data(), s, pelvis, origin, move.turn, crouch::smooth(1.0f - move.fade / move.whole));
    }
    move.asked = move.changed ? move.asked : 0;
    const bool crouched = all_crouched(ped);
    if (!move.ducking) move.down = false;
    else if (crouched) move.down = true, move.gap = 0;
    // The frame or two before complete_crouch gets to it: the pose shown last.
    if (move.down && !crouched && !move.roll && s.count == move.count && can_complete(ped) && (move.gap += at<float>(g_time_step) / 50.0f) < 0.1f)
        for (size_t i = 0; i < size; i += 4) {
            if (move.walk != 0 && !s.under(static_cast<int>(i / 16), std::max(0, s.index(3)))) continue; // the legs are our own
            const Vec v{move.own[i], move.own[i + 1], move.own[i + 2]}, old = i % 16 == 12 ? origin + own.out(v) : own.out(v);
            m[i] = old.x, m[i + 1] = old.y, m[i + 2] = old.z;
        }
    std::memcpy(move.drawn.data(), m, size * sizeof(float));
    keep(move.own, m, size, {own, origin});
    move.count = s.count;
    move.place = origin;
}

// ---- the camera, lower for the crouched player as San Andreas has it, and over the shoulder while he aims: the legs stay under
// the picture. Metres to the right, how much lower the point it looks at (walking he is taller), how far behind it (the game's:
// 4.1), degrees (the game's: 70, the assault rifles 50).
constexpr float kSide = 0.55f; // the game's
constexpr float kCrouchSide = 0.45f, kCrouchDrop = -0.33f, kCrouchWalkDrop = 0.0f, kCrouchBack = 1.65f, kCrouchFov = 50.0f;
float g_drop = 0, g_near = 0; // metres; 0..1 the aim's way over the shoulder
float g_zoom = 0;             // 0..1 of its narrower view, as long on the way as LCSFreeAim::blend_cameras
uint32_t g_drop_frame = 0, g_zoom_frame = 0;
float g_row[2] = {};          // AIMWEAPON_SETTINGS' distances
uint64_t g_settings = 0, g_line = 0; // AIMWEAPON_SETTINGS, CWorld::ProcessLineOfSight

bool crouch_camera() {
    static const char* const s_off = std::getenv("LCS_CROUCH_CAMERA");
    return !s_off || s_off[0] != '0';
}
float lower_camera(uint64_t point, bool aims) {
    const uint64_t ped = g_cpu->call_nested(g_find_player, {});
    const uint32_t frame = at<uint32_t>(g_frame);
    const bool down = crouch_camera() && ped && ped == g_move.ped && g_move.ducking && ducking(ped), moving = g_move.moving();
    const float goal = !down ? 0.0f : aims ? (moving ? kCrouchWalkDrop : kCrouchDrop) : moving ? -0.2f : -0.7f;
    const float near_goal = down && aims ? 1.0f : 0.0f, was = g_drop;
    const float part = 1.0f - std::exp((aims ? -0.13f : -0.1f) * std::clamp(at<float>(g_time_step), 0.0f, 3.0f));
    if (frame - g_drop_frame > 2u) g_drop = goal, g_near = near_goal; // another camera until now
    else if (frame != g_drop_frame)
        g_drop += (goal - g_drop) * part, g_near = std::fabs(near_goal - g_near) < 0.002f || !aims ? near_goal : g_near + (near_goal - g_near) * part;
    g_drop_frame = frame;
    at<float>(point + 8) += g_drop;
    return g_drop - was;
}
// Before CCam::Process_AimWeapon(point) and CCam::Process_FollowPed_SA(point).
void on_aim_camera(uint64_t, uint64_t point) {
    lower_camera(point, true);
    for (int i = 0; i < 2; ++i) at<float>(g_settings + i * 4) = g_row[i] * (1.0f + (kCrouchBack / (g_row[0] + g_row[1]) - 1.0f) * g_near);
}
void on_follow_camera(uint64_t cam, uint64_t point) {
    if (const float lower = lower_camera(point, false); lower != 0) at<float>(cam + 0x1b4) += lower; // where it stands goes down too, else it only looks down
}
// CCam::GetFreeAimPositionAbovePlayer(ped), the game's but for where the crouched player's is: 0.6 m over him and 0.55 m to his
// right, each a little more with a narrower view, and this side of a wall.
uint64_t on_aim_point(uint64_t cam, uint64_t ped, uint64_t out) {
    if (!ped || ped != g_move.ped || (g_drop > -0.001f && g_near < 0.001f) || weapon_of(ped) < 17) return 0;
    const float narrow = std::max(0.0f, 70.0f - std::min(at<float>(cam + 0xc4), 70.0f + (kCrouchFov - 70.0f) * g_near));
    const Vec from = place_at(reinterpret_cast<const float*>(ped + 0x10)), right{at<float>(ped + 0x10), at<float>(ped + 0x14), at<float>(ped + 0x18)};
    Vec to = from + right * (kSide + (kCrouchSide - kSide) * g_near + std::min(1.0f, narrow / 35.0f) * 0.1f);
    to.z += 0.6f + g_drop + std::min(1.0f, narrow / 20.0f) * 0.1f;
    alignas(16) const float a[4] = {from.x, from.y, from.z, 1}, b[4] = {to.x, to.y, to.z, 1};
    alignas(16) float hit[24]{};
    uint64_t entity = 0;
    // call_nested gives the callee the 64 bytes under the caller's stack; its last five arguments go at their start.
    std::memset(reinterpret_cast<void*>((g_cpu->get_sp() - 64ULL) & ~15ULL), 0, 40);
    if (g_cpu->call_nested(g_line, {reinterpret_cast<uint64_t>(a), reinterpret_cast<uint64_t>(b), reinterpret_cast<uint64_t>(hit), reinterpret_cast<uint64_t>(&entity), 1, 0, 0, 0}) & 1)
        to = Vec{hit[0], hit[1], hit[2]} + Vec{hit[5], hit[6], hit[7]} * 0.1f;
    const float point[4] = {to.x, to.y, to.z, 1};
    std::memcpy(reinterpret_cast<void*>(out), point, sizeof(point));
    return 1;
}

// One line a frame, scratch/crouch.csv: what the game thinks and what is shown.
void test_table(uint64_t ped) {
    static std::ofstream s_out("scratch/crouch.csv");
    static uint32_t s_frame = 0;
    gore::Skeleton s;
    const float* m = gore::skeleton_of(ped, s);
    if (!m || (g_test_part.empty() && g_test_way != 'w' && g_test_way != 'r' && g_test_way != 't') || s_frame == at<uint32_t>(g_frame)) return;
    s_frame = at<uint32_t>(g_frame);
    const auto bone = [&](int tag) { return m + std::max(0, s.index(tag)) * 16; };
    const float heading = at<float>(ped + 0x5c8);
    const Vec p = place_at(reinterpret_cast<const float*>(ped + 0x10)), ahead{-std::sin(heading), std::cos(heading), 0};
    const Vec arm = gore::unit(place_at(bone(24)) - place_at(bone(22)), {}), chest{bone(3)[4], bone(3)[5], 0};
    const uint64_t weapon = ped + 0x6a8 + at<uint8_t>(ped + 0x7cc) * 0x1cULL;
    float least = 1; // the shortest axis of a bone: under 1 he is drawn thinner than he is
    for (int i = 0; i < s.count * 16; i += i % 16 == 8 ? 8 : 4) least = std::min(least, gore::length({m[i], m[i + 1], m[i + 2]}));
    const auto turn = [&](int tag) { return std::atan2(bone(tag)[9], bone(tag)[8]); }; // of the hips, the spine, the chest
    const auto apart = [&](int a, int b) { return std::fabs(std::remainder(turn(a) - turn(b), 2 * crouch::kPi)); };
    const Vec knee = gore::cross({0, 0, 1}, {bone(41)[8], bone(41)[9], 0});
    if (!s_out.tellp()) s_out << "part,ms,ducking,state,flags,rounds,clip,pelvis,foot,size,arm_ahead,chest_ahead,heading_off,x,y,z,bones,wring,legs_ahead,heading,hips,fade,legs,animations\n";
    s_out << g_test_part << ',' << g_test_time << ',' << (at<uint64_t>(ped + 0x1c0) >> 36 & 1) << ',' << at<uint32_t>(ped + 0x3dc) << ',' << (at<uint64_t>(ped + 0x1c0) & 0x188) << ','
          << at<int32_t>(weapon + 0xc) << ',' << at<int32_t>(weapon + 8) << ',' << bone(1)[14] - p.z + 1 << ',' << std::min({bone(43)[14], bone(53)[14], bone(54)[14], bone(55)[14]}) - p.z + 1 << ','
          << gore::length({bone(1)[0], bone(1)[1], bone(1)[2]}) << ',' << gore::dot(arm, ahead) << ',' << gore::dot(gore::unit(chest, {}), ahead) << ','
          << std::remainder(heading + at<float>(g_camera + 0x160), 2 * crouch::kPi) << ',' << p.x << ',' << p.y << ',' << p.z << ','
          << least << ',' << std::max(apart(1, 2), apart(2, 3)) << ',' << gore::dot(gore::unit(knee, {}), ahead) << ',' << heading << ',' << turn(1) << ',' << g_move.fade << ','
          << crouch::legs_apart({place_at(bone(41)), place_at(bone(42)), place_at(bone(43)), place_at(bone(54))}, {place_at(bone(51)), place_at(bone(52)), place_at(bone(53)), place_at(bone(55))}) << ',';
    const uint64_t data = at<uint64_t>(at<uint64_t>(ped + 0x70) + 0x30);
    for (uint64_t a = data ? at<uint64_t>(data) : 0; a; a = at<uint64_t>(a))
        s_out << std::hex << at<int16_t>(a + 0x44) << std::dec << ':' << at<float>(a + 0x18) << ':' << at<float>(a + 0x38) << ' ';
    s_out << '\n' << std::flush;
}
} // namespace

void pose_crouch(uint64_t ped) {
    show_crouch(ped);
    if (g_test_way && ped && ped == g_move.ped) test_table(ped);
}

void fade_player_pose() { g_move.change(); }

float crouch_camera_drop() { return g_drop; }
void crouch_camera_view(uint64_t cam, bool aims) {
    if (!g_settings || !g_cpu) return;
    if (const uint32_t frame = at<uint32_t>(g_frame); frame != g_zoom_frame) {
        const float goal = aims ? g_near : 0.0f, most = frame - g_zoom_frame > 2u ? 1.0f : at<float>(g_time_step) / 50.0f / 0.24f;
        g_zoom += std::clamp(goal - g_zoom, -most, most);
        g_zoom_frame = frame;
    }
    if (g_zoom <= 0) return;
    const uint64_t ped = g_cpu->call_nested(g_find_player, {});
    const int weapon = ped ? weapon_of(ped) : 0;
    const float own = aims && (weapon == 26 || weapon == 27) ? 50.0f : 70.0f;
    at<float>(cam + 0xc4) = own + (kCrouchFov - own) * crouch::smooth(g_zoom);
}

// The test looks at the walk from right behind, then from the side.
bool crouch_test_shot(execution::Shot& shot) {
    static const char* const s_view = std::getenv("LCS_DIAG_CROUCH_VIEW");
    if (g_test && s_view) {
        const uint64_t ped = g_cpu->call_nested(g_find_player, {});
        if (!ped || g_test_time < 3500) return false;
        const float angle = static_cast<float>(std::atof(s_view)) * crouch::kPi / 180 + (g_test_way == 't' ? 0.0f : at<float>(ped + 0x5c8)); // turning, he is seen from one place
        const Vec at = place_at(reinterpret_cast<const float*>(ped + 0x10));
        shot = {{at.x + std::sin(angle) * 3.4f, at.y - std::cos(angle) * 3.4f, at.z + 0.5f}, {at.x, at.y, at.z - 0.1f}, 50, 0};
        return true;
    }
    const bool aside = g_test_time > 7200 && g_test_time < 8100;
    if (!g_test || g_test_way || (!aside && (g_test_time < 6200 || g_test_time > 7100))) return false;
    const uint64_t ped = g_cpu->call_nested(g_find_player, {});
    if (!ped) return false;
    const auto* m = reinterpret_cast<const float*>(ped + 0x10);
    const Vec at = place_at(m), forward{m[4], m[5], 0}, right{m[5], -m[4], 0}, from = at + (aside ? right * 2.6f : forward * -2.6f);
    shot = {{from.x, from.y, from.z + 0.1f}, {at.x, at.y, at.z - 0.25f}, 60, 0};
    return true;
}

void install_crouch(const lcs::cpu::ElfImage& image_game, lcs::cpu::DynarmicCore& cpu) {
    const uint64_t slot = image_game.get_load_bias() + kGotDuckJustDownRva;
    const uint64_t original = image_game.find_symbol("_ZN4CPad12DuckJustDownEv");
    g_frame = image_game.find_symbol("_ZN6CTimer14m_FrameCounterE");
    g_find_player = image_game.find_symbol("_Z13FindPlayerPedv");
    g_time_ms = image_game.find_symbol("_ZN6CTimer22m_snTimeInMillisecondsE");
    g_cpu = &cpu;
    if (const char* weapon = std::getenv("LCS_DIAG_CROUCH")) g_test = g_find_player && g_time_ms, g_test_weapon = std::atoi(weapon), g_test_way = std::strchr(weapon, ':') ? std::strchr(weapon, ':')[1] : 0;
    uint64_t current = 0;
    std::memcpy(&current, reinterpret_cast<const void*>(slot), 8);
    if (!g_frame || !original || current != original) {
        std::cerr << "[Crouch] CPad::DuckJustDown not found: no crouching.\n";
        return;
    }
    const uint64_t hook = lcs::cpu::HLEManager::instance().register_function(
        "__lcs_crouch_just_down", [](const uint64_t*) -> uint64_t { return just_down() ? 1 : 0; });
    DWORD prot = 0;
    VirtualProtect(reinterpret_cast<void*>(slot), 8, PAGE_EXECUTE_READWRITE, &prot);
    std::memcpy(reinterpret_cast<void*>(slot), &hook, 8);
    VirtualProtect(reinterpret_cast<void*>(slot), 8, prot, &prot);
    cpu.invalidate_cache(slot, 8);

    const uint64_t bias = image_game.get_load_bias(), move_slot = bias + 0x805d90ULL, weapon_slot = bias + 0x801bd8ULL;
    const uint64_t update = image_game.find_symbol("_ZN4CPed14UpdatePositionEv");
    bool found = update && g_find_player && at<uint64_t>(move_slot) == update && at<uint64_t>(weapon_slot);
    for (const auto& [address, name] : std::initializer_list<std::pair<uint64_t*, const char*>>{
             {&g_get_pad, "_ZN4CPad6GetPadEi"}, {&g_clear_duck, "_ZN4CPed9ClearDuckEb"}, {&g_get_target, "_ZN4CPad9GetTargetEv"}, {&g_left_right, "_ZN4CPad19GetPedWalkLeftRightEv"},
             {&g_up_down, "_ZN4CPad16GetPedWalkUpDownEv"},
             {&g_blend, "_ZN12CAnimManager14BlendAnimationEP15RslElementGroup12AssocGroupId11AnimationIdf"}, {&g_set_time, "_ZN21CAnimBlendAssociation14SetCurrentTimeEf"},
             {&g_weapon_info, "_ZN11CWeaponInfo13GetWeaponInfoE11eWeaponType"}, {&g_camera, "TheCamera"}, {&g_time_step, "_ZN6CTimer12ms_fTimeStepE"}})
        found = (*address = image_game.find_symbol(name)) != 0 && found;
    auto* page = found ? static_cast<uint8_t*>(VirtualAlloc(nullptr, 0x1000, MEM_RESERVE | MEM_COMMIT, PAGE_EXECUTE_READWRITE)) : nullptr;
    if (!page) {
        g_time_step = 0;
        std::cerr << "[Crouch] Symbols not found: crouched, the player stays where they are.\n";
        return;
    }
    std::memset(page, 0, 0x1000);
    auto& hle = lcs::cpu::HLEManager::instance();
    gore::write_stub(page, hle.register_function("__lcs_crouch_move", [](const uint64_t* a) -> uint64_t { on_update_position(a[0]); return 0; }), update);
    cpu.invalidate_cache(reinterpret_cast<uint64_t>(page), 0x1000);
    g_get_weapon = at<uint64_t>(weapon_slot);
    const uint64_t no_shots = hle.register_function("__lcs_crouch_weapon", [](const uint64_t* a) -> uint64_t { // none while rolling
        return g_move.roll ? 0 : g_cpu->call_nested(g_get_weapon, {a[0]}) & 0xff;
    });
    for (const auto& [where, target] : {std::pair{move_slot, reinterpret_cast<uint64_t>(page)}, std::pair{weapon_slot, no_shots}}) {
        VirtualProtect(reinterpret_cast<void*>(where), 8, PAGE_EXECUTE_READWRITE, &prot);
        std::memcpy(reinterpret_cast<void*>(where), &target, 8);
        VirtualProtect(reinterpret_cast<void*>(where), 8, prot, &prot);
        cpu.invalidate_cache(where, 8);
    }

    g_line = image_game.find_symbol("_ZN6CWorld18ProcessLineOfSightERK7CVectorS2_R9CColPointRP7CEntitybbbbbbbbb");
    const uint64_t settings = image_game.find_symbol("AIMWEAPON_SETTINGS");
    struct { uint64_t slot, original, hook; } cameras[] = {
        {bias + 0x801ae0ULL, image_game.find_symbol("_ZN4CCam17Process_AimWeaponERK7CVectorfff"),
         hle.register_function("__lcs_crouch_aim_camera", [](const uint64_t* a) -> uint64_t { on_aim_camera(a[0], a[1]); return 0; })},
        {bias + 0x801ac8ULL, image_game.find_symbol("_ZN4CCam20Process_FollowPed_SAERK7CVectorfff"),
         hle.register_function("__lcs_crouch_follow_camera", [](const uint64_t* a) -> uint64_t { on_follow_camera(a[0], a[1]); return 0; })},
        {bias + 0x801b60ULL, image_game.find_symbol("_ZN4CCam29GetFreeAimPositionAbovePlayerEP4CPed"),
         hle.register_function("__lcs_crouch_aim_point", [](const uint64_t* a) -> uint64_t { return on_aim_point(a[0], a[1], a[2]); })},
    };
    bool known = settings && g_line;
    for (const auto& c : cameras) known = known && c.original && at<uint64_t>(c.slot) == c.original;
    if (!known) {
        std::cerr << "[Crouch] The aiming camera is not as expected: it stays the game's.\n";
        return;
    }
    std::memcpy(g_row, reinterpret_cast<const void*>(settings), sizeof(g_row));
    g_settings = settings;
    uint8_t* stub = page + 0x80;
    for (const auto& c : cameras) {
        static constexpr uint32_t kResult[2] = {0xaa0803e2u, 0xd503201fu}; // mov x2, x8 (where the vector goes), nop
        std::memcpy(stub, kResult, sizeof(kResult));
        gore::write_stub(stub + sizeof(kResult), c.hook, c.original);
        const uint64_t target = reinterpret_cast<uint64_t>(stub);
        VirtualProtect(reinterpret_cast<void*>(c.slot), 8, PAGE_EXECUTE_READWRITE, &prot);
        std::memcpy(reinterpret_cast<void*>(c.slot), &target, 8);
        VirtualProtect(reinterpret_cast<void*>(c.slot), 8, prot, &prot);
        cpu.invalidate_cache(c.slot, 8);
        stub += 0x80;
    }
    cpu.invalidate_cache(reinterpret_cast<uint64_t>(page), 0x1000);
}

} // namespace lcs::game
