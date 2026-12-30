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
uint64_t g_association = 0, g_blend = 0; // RslAnimBlendElementGroupGetAssociation, CAnimManager::BlendAnimation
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
        {11700, "diagonal"}, {12300, "diagonal 1"}, {12400, "fire"}, {12700, "firing"}, {13000, "hold"}, {13100, "stop"}, {13120, "slow"}, {13350, "slow 1"}, {13650, "slow 2"}, {13660, "stop"}, {13700, "rest"}, {13900, "wheel"}, {14300, "lowered"}, {14400, "walk"}, {14800, "fire"}, {15300, "= hip"}, {15600, "from the hip"}, {15900, "hold"}, {15950, "stop"},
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
struct Motion {
    uint64_t ped = 0;             // the player
    float heading = 0;            // the game would face the camera all the time
    float walk = 0, phase = 0;    // -1..1 of the full speed; 0..1 of the cycle
    int roll = 0;                 // which way
    float roll_time = 0;
    float fade = 0;               // seconds left from the pose last drawn into the new one
    bool ducking = false, aiming = false;
    bool down = false;            // the crouched pose has been reached
    float gap = 0;                // seconds since it was all there
    int weapon = 0;
    int count = 0;
    float whole = kFade;          // of the fade
    float turn = 0;               // of the body, on the way
    bool changed = false;         // a fade is to start from the pose drawn last
    Vec place;                    // of the pose drawn last
    float facing = 0;             // the hips', as the game has them
    bool armed = false;           // aiming or shooting then
    std::array<float, gore::kMaxBones * 16> drawn{}, own{}, from{}; // as drawn, in the world and in the ped's space; the fade's start
    void change() { changed = true, fade = std::max(fade, 0.01f); }
};
Motion g_move;

bool ducking(uint64_t ped) { return (at<uint64_t>(ped + 0x1c0) >> 36 & 1) != 0; }

// Lowering a weapon, the game goes back to the standing animations and forgets the crouched one (0x9b), while the ped still
// counts as crouched: he stood up. Never while he aims or shoots: that is an animation of its own (0xca), which this one
// would push out, and with it the shot.
void keep_crouched(uint64_t ped) {
    const uint64_t clump = at<uint64_t>(ped + 0x70);
    if (!clump || !g_association || !g_blend) return;
    for (const uint64_t animation : {0x99, 0x9a, 0x9b}) // the shot and the reload of the other peds, the pose
        if (const uint64_t a = g_cpu->call_nested(g_association, {clump, animation}); a && at<float>(a + 0x38) >= 0) return;
    g_cpu->call_nested_f(g_blend, {clump, 0, 0x9b}, {1000.0f}); // at once: the game's own way there half stands up
    g_move.change();
}

// How much of the pose comes from the crouched animations: the pose, the shots, the reloads. `complete`: all of it, now.
float crouched_part(uint64_t ped, bool complete) {
    float part = 0;
    const uint64_t clump = at<uint64_t>(ped + 0x70), data = clump ? at<uint64_t>(clump + 0x30) : 0;
    for (uint64_t a = data ? at<uint64_t>(data) : 0; a; a = at<uint64_t>(a)) {
        const int id = at<int16_t>(a + 0x44);
        if (id != 0x99 && id != 0x9a && id != 0x9b && id != 0xca && id != 0xcc) continue;
        float &weight = at<float>(a + 0x18), &change = at<float>(a + 0x38);
        if (complete && change > 0) weight = 1, change = 0;
        else if (complete && change < 0) weight = 0;
        part += weight;
    }
    return std::min(part, 1.0f);
}
bool can_complete(uint64_t ped) { // standing by, attacking, aiming; not falling or hurt
    const uint32_t state = at<uint32_t>(ped + 0x3dc);
    return state == 1 || state == 16 || state == 22;
}
// From one crouched animation to the next, as after every shot of a shotgun, the game fades through the standing pose under
// them and he bobs up. Once down there is no such fade, only ours from the pose shown last.
void complete_crouch(uint64_t ped) {
    if (!g_move.down || !can_complete(ped) || crouched_part(ped, false) > 0.98f) return;
    if (crouched_part(ped, true) > 0.98f) g_move.change();
}

// Before CPed::UpdatePosition, which makes +0x5c0 (metres in 1/50 s) the ped's speed: walls and slopes stay the game's.
void on_update_position(uint64_t ped) {
    if (!ped || at<uint32_t>(ped + 0x650) != 0) return; // the player
    Motion& m = g_move;
    const float step = std::clamp(at<float>(g_time_step), 0.0f, 3.0f), dt = step / 50.0f;
    m.ped = ped;
    m.fade = std::max(0.0f, m.fade - dt);
    const bool was = m.walk != 0 || m.roll != 0, walked = m.walk != 0;
    if (!ducking(ped) || execution::owns(ped)) {
        if (was) m.change();
        m.walk = 0, m.roll = 0;
        m.ducking = false;
        aim_walk::move(ped);
        return;
    }
    float& heading = at<float>(ped + 0x5c8);
    const bool began = !m.ducking;
    if (began) m.heading = heading;
    m.ducking = true;
    const uint64_t pad = g_cpu->call_nested(g_get_pad, {0});
    const auto stick = [&](uint64_t f) { return static_cast<float>(static_cast<int16_t>(g_cpu->call_nested(f, {pad}))) / 128.0f; };
    const float right = stick(g_left_right), forward = -stick(g_up_down);
    const int weapon = at<int32_t>(ped + 0x6a8 + at<uint8_t>(ped + 0x7cc) * 0x1cULL);
    const bool aiming = weapon >= 12 && (g_cpu->call_nested(g_get_target, {pad}) & 0xff) != 0; // blades do not aim
    const bool firing = (g_cpu->call_nested(g_get_weapon, {pad}) & 0xff) != 0;
    // Rocket launcher, flamethrower, M60 and minigun: the game has no crouched shot for them, so he gets up.
    if (weapon >= 30 && weapon <= 33 && (aiming || firing)) {
        g_cpu->call_nested(g_clear_duck, {ped, 1});
        m.change();
        m.walk = 0, m.roll = 0;
        m.ducking = m.aiming = false;
        return;
    }
    m.aiming = aiming || firing, m.weapon = weapon;
    if (!m.aiming && at<uint32_t>(ped + 0x3dc) == 1) keep_crouched(ped); // neither pointing a weapon (22) nor attacking (16)
    complete_crouch(ped);
    if (aiming || firing || m.roll) m.heading = heading;
    crouch::Command want = crouch::command_of(right, forward, aiming);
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
        if (!aiming && want.walk > 0) {
            const float to = std::atan2(-right, forward) - at<float>(g_camera + 0x160);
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
// named in crouch::pose_of gets that direction, one that is not keeps its turn on its parent, and every bone keeps its
// place on its parent: no length changes. The legs are worked out from where the feet stand.
void write_motion(const Motion& move, uint64_t ped, float* m, const gore::Skeleton& s) {
    const float heading = at<float>(ped + 0x5c8), sn = std::sin(heading), cs = std::cos(heading);
    const Basis own{{cs, sn, 0}, {-sn, cs, 0}, {0, 0, 1}};
    const Vec ground = place_at(reinterpret_cast<const float*>(ped + 0x10)) - Vec{0, 0, 1.0f};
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

    // Aiming a long gun the game turns his back up to 64 degrees aside. The hips straight under it would wring the waist flat: hips,
    // spine and chest take a third each.
    const int chest = s.index(3);
    const auto turn_of = [&](int i) { const Vec side = own.in(was(i).at); return std::atan2(-side.y, -side.x); };
    const float aside = move.aiming && !move.roll && chest >= 0 ? turn_of(chest) : 0;

    const crouch::Roll roll = move.roll ? crouch::roll_at(move.roll_time) : crouch::Roll{};
    const float part = move.roll ? roll.tuck : 1.0f; // of the pose; the rest is the game's crouch
    crouch::Pose pose = move.roll ? crouch::tucked() : crouch::pose_of(move.walk, move.phase, move.aiming);
    const Vec hips = place_at(old.data() + pelvis * 16);
    const Vec to = hips + (ground + own.out(pose.hips) - hips) * part;

    for (int i = 0; i < s.count; ++i) {
        const int up = s.parent[i], tag = s.id[i];
        const Basis parent = i ? basis_at(m + up * 16) : own, before = i ? was(up) : own;
        const Vec p = i == pelvis ? to : i ? place_at(m + up * 16) + parent.out(offset(i)) : to + place_at(old.data()) - hips;
        if (!move.roll && (tag == 41 || tag == 51)) { // the leg, down to where its foot stands
            const int side = tag == 51, shin = s.index(tag + 1), foot = s.index(tag + 2), toe = s.index(side ? 55 : 54);
            if (shin > i && foot > shin && toe > foot) {
                const crouch::Step step = crouch::step_of(move.walk, move.phase, side, offset(toe));
                const Vec ankle = ground + own.out(step.ankle);
                const crouch::Leg leg = crouch::bend(p, ankle, own.out({side ? 0.2f : -0.12f, 1, 0}), gore::length(offset(shin)), gore::length(offset(foot)));
                const Vec hinge = own.in(gore::cross(leg.ankle - leg.knee, leg.knee - p));
                pose.set(tag, crouch::along(own.in(leg.knee - p), hinge));
                pose.set(tag + 1, crouch::along(own.in(leg.ankle - leg.knee), hinge));
                pose.set(tag + 2, step.foot);
                pose.set(side ? 55 : 54, step.toes);
            }
        }
        const Basis turn{before.in(was(i).right), before.in(was(i).up), before.in(was(i).at)};
        Basis b{parent.out(turn.right), parent.out(turn.up), parent.out(turn.at)};
        const bool games = !move.roll && move.aiming && upper(i); // aims with the game's own arms and back
        if (games && (i == spine || i == chest)) b = i == chest ? was(i) : pose_blend::turned(was(i), own.at, aside * 2 / 3 - turn_of(spine));
        else if (const Basis* want = games ? nullptr : pose.of(tag)) {
            const Basis w{own.out(want->right), own.out(want->up), own.out(want->at)};
            const Vec along = gore::unit(b.right + (w.right - b.right) * part, w.right), across = b.at + (w.at - b.at) * part;
            const Vec z = gore::unit(across - along * gore::dot(across, along), w.at);
            b = part >= 1.0f ? w : Basis{along, gore::cross(z, along), z};
        }
        if (i == pelvis && aside != 0) b = pose_blend::turned(b, own.at, aside / 3);
        put_bone(m + i * 16, b, p);
    }
    if (!move.roll) return;
    // Down along the ground, the head forward, and round the length of the body; the chest goes first, the hips follow.
    const float down = -1.15f * roll.tuck, side = static_cast<float>(move.roll);
    const Vec middle = place_at(m + pelvis * 16) + own.out({0, 0.0f, 0.02f});
    float low = 1e9f;
    for (int i = 0; i < s.count; ++i) {
        const float angle = 2 * crouch::kPi * side * (upper(i) ? roll.chest : roll.hips);
        const auto round = [&](Vec v) { return gore::turned(gore::turned(v, own.right, down), own.up, angle); };
        const Basis b = basis_at(m + i * 16);
        const Vec p = middle + round(place_at(m + i * 16) - middle);
        put_bone(m + i * 16, {round(b.right), round(b.up), round(b.at)}, p);
        low = std::min(low, p.z);
    }
    const float lift = (ground.z + 0.09f - low) * roll.tuck + std::max(0.0f, ground.z + 0.04f - low) * (1.0f - roll.tuck); // it lies on the ground, whatever is lowest
    for (int i = 0; i < s.count; ++i) m[i * 16 + 14] += lift;
}

} // namespace

namespace {
void show_crouch(uint64_t ped) {
    Motion& move = g_move;
    if (!ped || ped != move.ped) return; // standing too: a fade starts from the pose shown last
    gore::Skeleton s;
    float* m = gore::skeleton_of(ped, s);
    const size_t size = static_cast<size_t>(s.count) * 16;
    if (!m || (s.count == move.count && !std::memcmp(m, move.drawn.data(), size * sizeof(float)))) return; // done in this frame
    if (move.walk != 0 || move.roll) {
        write_motion(move, ped, m, s);
    } else aim_walk::pose_walk(m, s, at<float>(ped + 0x5c8), &at<float>(ped + 0x40));
    const float heading = at<float>(ped + 0x5c8), sn = std::sin(heading), cs = std::cos(heading);
    const Basis own{{cs, sn, 0}, {-sn, cs, 0}, {0, 0, 1}};
    const Vec origin = place_at(reinterpret_cast<const float*>(ped + 0x10));
    // The game turns him to the camera at once when he aims, and cuts from the raising of a long gun to the end of it: he turns
    // instead. While he aims the body is as quick as the mouse.
    const int pelvis = s.index(1);
    const bool armed = at<uint32_t>(ped + 0x3dc) == 22 || at<uint32_t>(ped + 0x3dc) == 16;
    const float facing = pelvis < 0 ? 0 : pose_blend::facing(m + pelvis * 16) - (armed || move.ducking ? heading : 0);
    if (armed == move.armed) {
        if (std::fabs(std::remainder(facing - move.facing, 2 * crouch::kPi)) > 0.35f && can_complete(ped)) move.change();
    } else if (can_complete(ped)) move.change();
    move.facing = facing, move.armed = armed;
    if (std::exchange(move.changed, false)) {
        move.fade = 0;
        if (s.count == move.count && pelvis >= 0 && gore::length(origin - move.place) < 1.5f) {
            for (size_t i = 0; i < size; i += 4) { // where it is in the world, whatever his heading has become
                const Vec v{move.drawn[i], move.drawn[i + 1], move.drawn[i + 2]}, in = own.in(i % 16 == 12 ? v - move.place : v);
                move.from[i] = in.x, move.from[i + 1] = in.y, move.from[i + 2] = in.z;
            }
            move.turn = std::remainder(pose_blend::facing(m + pelvis * 16) - pose_blend::facing(move.drawn.data() + pelvis * 16), 2 * crouch::kPi);
            move.fade = move.whole = kFade + kFadeTurning * std::fabs(move.turn) / crouch::kPi;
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
    const float crouched = crouched_part(ped, false);
    if (!move.ducking) move.down = false;
    else if (crouched > 0.98f) move.down = true, move.gap = 0;
    // The frame or two before complete_crouch gets to it: the pose shown last.
    if (move.down && crouched <= 0.98f && !move.roll && s.count == move.count && can_complete(ped) && (move.gap += at<float>(g_time_step) / 50.0f) < 0.1f)
        for (size_t i = 0; i < size; i += 4) {
            if (move.walk != 0 && !s.under(static_cast<int>(i / 16), std::max(0, s.index(3)))) continue; // the legs are our own
            const Vec v{move.own[i], move.own[i + 1], move.own[i + 2]}, old = i % 16 == 12 ? origin + own.out(v) : own.out(v);
            m[i] = old.x, m[i + 1] = old.y, m[i + 2] = old.z;
        }
    std::memcpy(move.drawn.data(), m, size * sizeof(float));
    for (size_t i = 0; i < size; i += 4) {
        const Vec v{m[i], m[i + 1], m[i + 2]}, in = own.in(i % 16 == 12 ? v - origin : v);
        move.own[i] = in.x, move.own[i + 1] = in.y, move.own[i + 2] = in.z;
    }
    move.count = s.count;
    move.place = origin;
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
    if (!s_out.tellp()) s_out << "part,ms,ducking,state,flags,rounds,clip,pelvis,foot,size,arm_ahead,chest_ahead,heading_off,x,y,z,bones,wring,legs_ahead,heading,hips,fade,animations\n";
    s_out << g_test_part << ',' << g_test_time << ',' << (at<uint64_t>(ped + 0x1c0) >> 36 & 1) << ',' << at<uint32_t>(ped + 0x3dc) << ',' << (at<uint64_t>(ped + 0x1c0) & 0x188) << ','
          << at<int32_t>(weapon + 0xc) << ',' << at<int32_t>(weapon + 8) << ',' << bone(1)[14] - p.z + 1 << ',' << std::min({bone(43)[14], bone(53)[14], bone(54)[14], bone(55)[14]}) - p.z + 1 << ','
          << gore::length({bone(1)[0], bone(1)[1], bone(1)[2]}) << ',' << gore::dot(arm, ahead) << ',' << gore::dot(gore::unit(chest, {}), ahead) << ','
          << std::remainder(heading + at<float>(g_camera + 0x160), 2 * crouch::kPi) << ',' << p.x << ',' << p.y << ',' << p.z << ','
          << least << ',' << std::max(apart(1, 2), apart(2, 3)) << ',' << gore::dot(gore::unit(knee, {}), ahead) << ',' << heading << ',' << turn(1) << ',' << g_move.fade << ',';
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
    g_association = image_game.find_symbol("_Z38RslAnimBlendElementGroupGetAssociationP15RslElementGroupj");
    g_blend = image_game.find_symbol("_ZN12CAnimManager14BlendAnimationEP15RslElementGroup12AssocGroupId11AnimationIdf");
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
             {&g_up_down, "_ZN4CPad16GetPedWalkUpDownEv"}, {&g_camera, "TheCamera"}, {&g_time_step, "_ZN6CTimer12ms_fTimeStepE"}})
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
}

} // namespace lcs::game
