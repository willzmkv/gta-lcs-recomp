// Liberty City Stories still has all of Vice City's crouching: CPlayerPed::ProcessPlayerWeapon, PlayerControlM16 and
// PlayerControlSniper crouch and stand up again (also by sprinting, jumping or getting into a car), the weapons have
// their crouched shots and reloads, the police and gangs use it. Only the button is gone: CPad::DuckJustDown returns 0.
// Neither game walks crouched. The rules here are San Andreas' (command_of), the movement is our own (crouch_motion.h).
#include "game/lcs_crouch.h"

#include "cpu/callbacks.h"
#include "cpu/dynarmic_core.h"
#include "cpu/elf_loader.h"
#include "game/crouch_motion.h"
#include "game/lcs_execution.h"
#include "game/lcs_gore.h"
#include "game/lcs_trainer.h"
#include "graphics/gfx_backend.h"
#include "input/input_system.h"
#include "input/pc_controls.h"

#include <array>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <initializer_list>
#include <iostream>
#include <iterator>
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
uint64_t g_get_pad = 0, g_get_target = 0, g_get_weapon = 0, g_left_right = 0, g_up_down = 0, g_time_step = 0, g_camera = 0;
uint64_t g_frame = 0; // CTimer::m_FrameCounter

// LCS_DIAG_CROUCH=weapon: crouches, walks, turns, aims, shoots, backs off, rolls, stands up by the button, crouches and sprints ([Crouch],
// scratch/crouch_<n>.bmp).
bool g_test = false;
int g_test_weapon = 0;
uint32_t g_test_time = 0;
uint64_t g_find_player = 0, g_time_ms = 0;
lcs::cpu::DynarmicCore* g_cpu = nullptr;

void print_shape();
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
    if (s_next < std::size(kSteps) && time - s_start >= kSteps[s_next].at) { // one a frame: a press must be seen
        const std::string what = kSteps[s_next++].what;
        if (what == "weapon") LCSTrainer::instance().give_weapon(g_test_weapon, 200);
        else if (what == "down") s_down = true;
        else if (what == "up") s_down = false;
        else if (what == "walk") input.queue_joy_axis(0, 1, -1.0f);
        else if (what == "sprint") input.queue_joy_axis(0, 1, -1.0f), input.queue_joy_button_down(0, 0);
        else if (what == "back") input.queue_joy_axis(0, 1, 1.0f);
        else if (what == "side") input.queue_joy_axis(0, 1, 0.0f), input.queue_joy_axis(0, 0, 1.0f);
        else if (what == "hold") input.queue_joy_button_up(0, 1);
        else if (what == "stop") input.queue_joy_axis(0, 0, 0.0f), input.queue_joy_axis(0, 1, 0.0f), input.queue_joy_button_up(0, 0);
        else if (what == "aim") input.queue_joy_button_down(0, 7);
        else if (what == "fire") input.queue_joy_button_down(0, 1);
        else if (what == "rest") input.queue_joy_button_up(0, 1), input.queue_joy_button_up(0, 7);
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
                std::cout << "\n" << std::flush;
            }
            static int s_picture = 0;
            print_shape();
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

constexpr float kFade = 0.16f;
struct Motion {
    uint64_t ped = 0;             // the player
    float heading = 0;            // the game would face the camera all the time
    float walk = 0, phase = 0;    // -1..1 of the full speed; 0..1 of the cycle
    int roll = 0;                 // which way
    float roll_time = 0;
    float fade = 0;               // seconds left from the pose last drawn into the new one
    bool ducking = false, aiming = false;
    int weapon = 0;
    int count = 0;
    std::array<float, gore::kMaxBones * 16> drawn{}, own{}, from{}; // as drawn, in the world and in the ped's space; the fade's start
    void change() { from = own, fade = kFade; }
};
Motion g_move;

// San Andreas' own crouched walk and rolls, if the player has them: "sa_ped.ifp" anywhere in modloader/, the animation file
// that comes with the Ultra Violence mod (tools/ultra_violence.py). It is never part of the port; without it the movement is
// worked out (crouch_motion.h).
struct Clip {
    execution::Animation animation;
    float length = 0;
    execution::Key root(float t) const { execution::Key k; animation.sample(0, t, k); return k; }
    // how far the ped goes from `a` to `b`, seconds; past the end it starts again
    execution::Vec way(float a, float b) const {
        const auto from = root(a), to = root(std::fmod(b, length));
        execution::Vec v{to.x - from.x, to.y - from.y, 0};
        if (b >= length) { const auto first = root(0), last = root(length); v = v + execution::Vec{last.x - first.x, last.y - first.y, 0}; }
        return v;
    }
};
Clip g_clips[4]; // forward, back, roll left, roll right
const Clip* clip_of(const Motion& m) {
    const Clip& c = g_clips[m.roll ? (m.roll < 0 ? 2 : 3) : m.walk < 0 ? 1 : 0];
    return c.length > 0 ? &c : nullptr;
}
void load_clips() {
    std::error_code ec;
    for (std::filesystem::recursive_directory_iterator it("modloader", std::filesystem::directory_options::follow_directory_symlink, ec), end;
         !ec && it != end; it.increment(ec)) {
        if (it.depth() > 5) it.disable_recursion_pending();
        if (it->path().filename() != "sa_ped.ifp") continue;
        std::ifstream in(it->path(), std::ios::binary);
        execution::Animations all;
        if (!execution::read_ifp({std::istreambuf_iterator<char>(in), {}}, all)) continue;
        static constexpr const char* kNames[4] = {"GunCrouchFwd", "GunCrouchBwd", "Crouch_Roll_L", "Crouch_Roll_R"};
        bool found = true;
        for (const char* name : kNames) found = found && all.contains(name) && !all[name].bones[0].empty();
        if (!found) continue;
        for (int i = 0; i < 4; ++i) g_clips[i].animation = std::move(all[kNames[i]]), g_clips[i].length = g_clips[i].animation.bones[0].back().time;
        std::cout << "  - Crouched movement: San Andreas' animations.\n";
        return;
    }
}

using gore::Vec;
using execution::Basis;
bool ducking(uint64_t ped) { return (at<uint64_t>(ped + 0x1c0) >> 36 & 1) != 0; }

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
        return;
    }
    float& heading = at<float>(ped + 0x5c8);
    if (!m.ducking) m.heading = heading;
    m.ducking = true;
    const uint64_t pad = g_cpu->call_nested(g_get_pad, {0});
    const auto stick = [&](uint64_t f) { return static_cast<float>(static_cast<int16_t>(g_cpu->call_nested(f, {pad}))) / 128.0f; };
    const float right = stick(g_left_right), forward = -stick(g_up_down);
    const int weapon = at<int32_t>(ped + 0x6a8 + at<uint8_t>(ped + 0x7cc) * 0x1cULL);
    const bool aiming = weapon >= 12 && (g_cpu->call_nested(g_get_target, {pad}) & 0xff) != 0; // blades do not aim
    const bool firing = (g_cpu->call_nested(g_get_weapon, {pad}) & 0xff) != 0;
    m.aiming = aiming || firing, m.weapon = weapon;
    if (aiming || firing || m.roll) m.heading = heading;
    crouch::Command want = crouch::command_of(right, forward, aiming);
    if (firing && !m.roll) want = {}, m.walk = 0;

    if (!m.roll && want.roll) m.roll = want.roll, m.roll_time = 0, m.walk = 0, m.change();
    float along = 0, aside = 0; // m/s
    if (m.roll) {
        const float before = crouch::roll_at(m.roll_time).way, from = m.roll_time;
        const Clip* clip = clip_of(m);
        const float length = clip ? clip->length : crouch::kRollTime;
        m.roll_time += dt;
        if (clip && dt > 0) {
            const Vec way = clip->way(from, std::min(m.roll_time, length - 1e-4f));
            aside = way.x / dt, along = way.y / dt;
        } else if (dt > 0) aside = static_cast<float>(m.roll) * (crouch::roll_at(m.roll_time).way - before) * crouch::kRollLength / dt;
        if (m.roll_time >= length) m.roll = 0, m.change();
    } else {
        const float most = step * 0.07f;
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
            if (const Clip* clip = clip_of(m)) {
                const float from = m.phase * clip->length, to = from + dt * std::max(0.4f, std::fabs(m.walk));
                if (dt > 0) along = clip->way(from, to).y / dt;
                m.phase = std::fmod(to / clip->length, 1.0f);
            } else {
                m.phase = std::fmod(m.phase + dt / crouch::cycle_of(m.walk), 1.0f);
                along = m.walk * (m.walk > 0 ? crouch::kForward : crouch::kBackward);
            }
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

struct Limb { // hip, knee, ankle, toes
    int bone[4];
    Vec at[4];
    bool find(const float* m, const gore::Skeleton& s, int thigh, int toe) {
        const int tags[4] = {thigh, thigh + 1, thigh + 2, toe};
        for (int i = 0; i < 4; ++i) {
            if ((bone[i] = s.index(tags[i])) < 0) return false;
            at[i] = place_at(m + bone[i] * 16);
        }
        return true;
    }
    // The hip there, the ankle at `target`, the knee towards `knee_way`, the toes towards `toes`.
    void put(float* m, Vec hip, Vec target, Vec knee_way, Vec toes, Vec hinge) const {
        const crouch::Leg leg = crouch::bend(hip, target, knee_way, gore::length(at[1] - at[0]), gore::length(at[2] - at[1]));
        const Vec to[4] = {hip, leg.knee, leg.ankle, leg.ankle + gore::unit(toes, {0, 1, 0}) * gore::length(at[3] - at[2])};
        const Vec old_hinge = gore::cross(at[1] - at[0], at[2] - at[1]);
        const Vec new_hinge = gore::cross(to[1] - to[0], to[2] - to[1]);
        for (int i = 0; i < 3; ++i) {
            float* b = m + bone[i] * 16;
            put_bone(b, crouch::carry(basis_at(b), crouch::frame(at[i + 1] - at[i], old_hinge),
                                      crouch::frame(to[i + 1] - to[i], i == 2 ? hinge : new_hinge)), to[i]);
        }
        float* toe = m + bone[3] * 16; // with the foot
        put_bone(toe, crouch::carry(basis_at(toe), crouch::frame(at[3] - at[2], old_hinge), crouch::frame(to[3] - to[2], hinge)), to[3]);
    }
};

// The test's measure of the walk: the same ranges as can be read off San Andreas' animations.
std::array<std::array<float, 2>, 9> g_shape;
int g_shape_count = 0;
void test_shape(int side, Vec hip, Vec target, const Limb& l, const Basis& own, Vec ground, const float* m, const gore::Skeleton& s) {
    if (!g_shape_count++) g_shape.fill({1e9f, -1e9f});
    const Vec knee = place_at(m + l.bone[1] * 16), ankle = place_at(m + l.bone[2] * 16);
    const Vec thigh = own.in(gore::unit(knee - hip, {})), shin = own.in(gore::unit(ankle - knee, {}));
    const Vec back = own.in(gore::unit(place_at(m + std::max(0, s.index(4)) * 16) - place_at(m + std::max(0, s.index(2)) * 16), {}));
    const float values[9] = {place_at(m + std::max(0, s.index(1)) * 16).z - ground.z, own.in(place_at(m + std::max(0, s.index(5)) * 16) - ground).x, back.x, back.y, back.z,
                             thigh.y, thigh.x * (side ? 1.0f : -1.0f), std::acos(std::clamp(gore::dot(thigh, shin), -1.0f, 1.0f)) * 57.3f, gore::length(ankle - target)};
    for (int i = 0; i < 9; ++i) g_shape[i] = {std::min(g_shape[i][0], values[i]), std::max(g_shape[i][1], values[i])};
}
void print_shape() {
    static constexpr const char* kNames[9] = {"pelvis high", "head aside", "back x", "back y", "back z", "thigh forward", "thigh out", "knee deg", "foot short"};
    if (g_shape_count) for (int i = 0; i < 9; ++i) std::cout << (i ? ", " : "[Crouch]   ") << kNames[i] << " " << g_shape[i][0] << ".." << g_shape[i][1];
    if (g_shape_count) std::cout << "\n" << std::flush;
    g_shape_count = 0;
}

void write_motion(const Motion& move, uint64_t ped, float* m, const gore::Skeleton& s) {
    Limb limb[2]; // left, right
    const int pelvis = s.index(1), spine = s.index(2);
    if (pelvis < 0 || spine < 0 || !limb[0].find(m, s, 41, 54) || !limb[1].find(m, s, 51, 55)) return;
    const float heading = at<float>(ped + 0x5c8), sn = std::sin(heading), cs = std::cos(heading);
    const Basis own{{cs, sn, 0}, {-sn, cs, 0}, {0, 0, 1}};
    const Vec ped_at = place_at(reinterpret_cast<const float*>(ped + 0x10));
    const Vec ground = ped_at - Vec{0, 0, 1.0f};
    const Vec body = place_at(m + pelvis * 16);
    const crouch::Roll roll = move.roll ? crouch::roll_at(move.roll_time) : crouch::Roll{};

    const auto turn_under = [&](int tag, Vec axis, float angle) { // a bone and all it carries, about its own joint
        const int root = s.index(tag);
        if (root < 0) return;
        const Vec joint = place_at(m + root * 16);
        for (int i = root; i < s.count; ++i) {
            if (!s.under(i, root)) continue;
            const Basis b = basis_at(m + i * 16);
            put_bone(m + i * 16, {gore::turned(b.right, axis, angle), gore::turned(b.up, axis, angle), gore::turned(b.at, axis, angle)},
                     joint + gore::turned(place_at(m + i * 16) - joint, axis, angle));
        }
    };
    const float stance = crouch::stance_of(move.walk), fast = std::max(0.0f, move.walk);
    const float swing = std::cos(2 * crouch::kPi * move.phase); // 1: the left foot is in front

    // The body above the feet: lowest as a foot takes the weight.
    Vec to = ground + own.out({0, 0.03f, crouch::kHipsHigh - 0.025f * std::min(1.0f, std::fabs(move.walk) * 2.0f) * std::cos(4 * crouch::kPi * (move.phase - stance * 0.35f))});
    if (move.roll) to = body + (ground + Vec{0, 0, 0.3f} - body) * roll.tuck;
    const Vec shift = to - body;
    for (int i = 0; i < s.count; ++i) {
        const Vec p = place_at(m + i * 16) + shift;
        m[i * 16 + 12] = p.x, m[i * 16 + 13] = p.y, m[i * 16 + 14] = p.z;
    }
    if (!move.roll) {
        const auto turn_from = [&](int tag, Vec from, Vec onto, float part) {
            const Vec axis = gore::cross(from, onto);
            const float angle = std::atan2(gore::length(axis), gore::dot(from, onto));
            if (angle > 1e-3f) turn_under(tag, gore::unit(axis, own.up), angle * part);
            return std::pair{gore::unit(axis, own.up), angle};
        };
        // The kneeling pose has its hips askew: square to the way, one side a little ahead with its leg.
        const Vec hips = gore::unit(place_at(m + limb[1].bone[0] * 16) - place_at(m + limb[0].bone[0] * 16), own.right);
        const auto [askew, by] = turn_from(1, hips, gore::unit(own.right - own.up * (0.1f * fast * swing), own.right), 1.0f);
        turn_under(2, askew, -by);
        const int neck = s.index(4);
        if (!move.aiming && neck >= 0) { // the back down, the head and the arms as they were
            const Vec back = gore::unit(place_at(m + neck * 16) - place_at(m + spine * 16), own.up);
            const Vec down = own.out(gore::unit(move.walk < 0 ? crouch::kBackBackward : crouch::kBackForward, {0, 0, 1}));
            const auto [axis, angle] = turn_from(1, back, down, 0.45f); // from the hips up: no hump
            turn_from(2, gore::unit(place_at(m + neck * 16) - place_at(m + spine * 16), own.up), down, 1.0f);
            turn_under(4, axis, -angle * 0.9f);
            turn_under(22, axis, -angle * 0.6f), turn_under(32, axis, -angle * (move.weapon < 19 ? 0.0f : 0.6f)); // the free arm hangs
            if (move.weapon < 19) turn_under(32, own.right, -0.12f * fast * swing); // the free arm a little, against the leg
        }
    }
    if (move.roll) { // the back and the neck round, the head in
        for (const int tag : {2, 3, 4}) turn_under(tag, own.right, (tag == 4 ? -0.55f : -0.22f) * roll.tuck);
        const Vec chest = place_at(m + std::max(0, s.index(3)) * 16);
        for (int side = 0; side < 2; ++side) { // the hands before the chest, the elbows in
            const float out = side ? 1.0f : -1.0f;
            const int upper = s.index(side ? 22 : 32), fore = s.index(side ? 23 : 33), hand = s.index(side ? 24 : 34);
            if (upper < 0 || fore < 0 || hand < 0) continue;
            const Vec shoulder = place_at(m + upper * 16), elbow = place_at(m + fore * 16), old = place_at(m + hand * 16);
            const Vec want = old + (chest + own.out({0.1f * out, 0.26f, -0.04f}) - old) * roll.tuck;
            const execution::Arm arm = execution::reach(shoulder, elbow, old, want);
            const auto turn = [&](int bone, Vec from, Vec onto, Vec joint) {
                from = gore::unit(from, {0, 0, 1}), onto = gore::unit(onto, {0, 0, 1});
                const Basis b = basis_at(m + bone * 16);
                put_bone(m + bone * 16, {execution::turn_onto(b.right, from, onto), execution::turn_onto(b.up, from, onto), execution::turn_onto(b.at, from, onto)}, joint);
            };
            turn(upper, elbow - shoulder, arm.elbow - shoulder, shoulder);
            turn(fore, old - elbow, arm.hand - arm.elbow, arm.elbow);
            for (int i = hand; i < s.count; ++i) {
                if (!s.under(i, hand)) continue;
                const Vec p = place_at(m + i * 16) + arm.hand - old;
                m[i * 16 + 12] = p.x, m[i * 16 + 13] = p.y, m[i * 16 + 14] = p.z;
            }
        }
    }
    for (int side = 0; side < 2; ++side) {
        const float out = side ? 1.0f : -1.0f;
        const Vec hip = place_at(m + limb[side].bone[0] * 16);
        Vec target, toes;
        if (move.roll) {
            const Vec tucked = hip + own.out({0.05f * out, side == (move.roll > 0) ? 0.1f : 0.2f, side == (move.roll > 0) ? -0.42f : -0.33f});
            target = limb[side].at[2] + shift + (tucked - limb[side].at[2] - shift) * roll.tuck;
            const Vec old = gore::unit(limb[side].at[3] - limb[side].at[2], {0, 1, 0});
            toes = old + (own.out({0, 0.8f, -0.6f}) - old) * roll.tuck;
        } else {
            const float speed = move.walk * (move.walk > 0 ? crouch::kForward : crouch::kBackward);
            const crouch::Foot foot = crouch::foot_at(move.phase + 0.5f * static_cast<float>(side), speed,
                                                      crouch::cycle_of(move.walk), stance);
            const float slope = -0.42f + foot.pitch; // a flat foot's ankle is above its toes
            toes = own.out({0.04f * out, std::cos(slope), std::sin(slope)});
            // on its toes the ankle is higher
            const float raised = foot.pitch < 0 ? 0.16f * std::sin(-foot.pitch) : 0.0f;
            target = ground + own.out({0.1f * out, foot.along, 0.1f + foot.lift + raised});
        }
        limb[side].put(m, hip, target, own.out({(move.roll ? 0.18f : 0.03f) * out, 1, 0.1f}), toes, own.right * -1.0f);
        if (g_test && !move.roll) test_shape(side, hip, target, limb[side], own, ground, m, s);
    }
    if (!move.roll) return;
    // Down along the ground, the head forward, and round the length of the body; the chest goes first, the hips follow.
    const float down = -1.15f * roll.tuck, side = static_cast<float>(move.roll);
    const Vec pivot = place_at(m + pelvis * 16);
    float low = 1e9f;
    for (int i = 0; i < s.count; ++i) {
        const bool upper = s.under(i, spine);
        const float angle = 2 * crouch::kPi * side * (upper ? roll.chest : roll.hips);
        const auto round = [&](Vec v) { return gore::turned(gore::turned(v, own.right, down), own.up, angle); };
        const Vec middle = pivot + own.out({0, 0.0f, 0.02f});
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
// The clip's rotations on this ped's own bones, as in lcs_execution.cpp. While aiming, from the spine up it stays the game's.
void write_clip(const Clip& clip, const Motion& move, uint64_t ped, float* m, const gore::Skeleton& s) {
    const float t = move.roll ? std::min(move.roll_time, clip.length) : move.phase * clip.length;
    const float heading = at<float>(ped + 0x5c8), sn = std::sin(heading), cs = std::cos(heading);
    const Basis own{{cs, sn, 0}, {-sn, cs, 0}, {0, 0, 1}};
    const int spine = s.index(2);
    std::array<float, gore::kMaxBones * 16> old;
    std::memcpy(old.data(), m, static_cast<size_t>(s.count) * 16 * sizeof(float));
    for (int i = 0; i < s.count; ++i) {
        const float* was = old.data() + i * 16;
        const float *was_up = old.data() + s.parent[i] * 16, *up = m + s.parent[i] * 16;
        const Basis before = basis_at(was), parent = i ? basis_at(was_up) : own;
        const bool games = !move.roll && move.aiming && spine >= 0 && s.under(i, spine);
        const int tag = s.id[i] == 54 ? 44 : s.id[i] == 55 ? 54 : s.id[i]; // only the toes differ
        execution::Key key;
        Basis b;
        if (games && i == spine) b = before;
        else if (!games && clip.animation.sample(tag, t, key)) b = execution::times(execution::basis_of(key.turn), i ? basis_at(up) : own);
        else b = execution::times({parent.in(before.right), parent.in(before.up), parent.in(before.at)}, i ? basis_at(up) : own);
        const Vec p = i ? place_at(up) + basis_at(up).out(parent.in(place_at(was) - place_at(was_up)))
                        : place_at(reinterpret_cast<const float*>(ped + 0x10)) + Vec{0, 0, clip.root(t).z};
        put_bone(m + i * 16, b, p);
    }
}
} // namespace

void pose_crouch(uint64_t ped) {
    Motion& move = g_move;
    if (!ped || ped != move.ped || (!move.ducking && move.fade <= 0)) return;
    gore::Skeleton s;
    float* m = gore::skeleton_of(ped, s);
    const size_t size = static_cast<size_t>(s.count) * 16;
    if (!m || (s.count == move.count && !std::memcmp(m, move.drawn.data(), size * sizeof(float)))) return; // done in this frame
    if (move.walk != 0 || move.roll) {
        if (const Clip* clip = clip_of(move)) write_clip(*clip, move, ped, m, s);
        else write_motion(move, ped, m, s);
    }
    const float heading = at<float>(ped + 0x5c8), sn = std::sin(heading), cs = std::cos(heading);
    const Basis own{{cs, sn, 0}, {-sn, cs, 0}, {0, 0, 1}};
    const Vec origin = place_at(reinterpret_cast<const float*>(ped + 0x10));
    if (s.count == move.count && move.fade > 0) {
        const float k = crouch::smooth(1.0f - move.fade / kFade);
        for (size_t i = 0; i < size; i += 4) {
            const Vec v{move.from[i], move.from[i + 1], move.from[i + 2]}, old = i % 16 == 12 ? origin + own.out(v) : own.out(v);
            m[i] = old.x + (m[i] - old.x) * k, m[i + 1] = old.y + (m[i + 1] - old.y) * k, m[i + 2] = old.z + (m[i + 2] - old.z) * k;
        }
    }
    std::memcpy(move.drawn.data(), m, size * sizeof(float));
    for (size_t i = 0; i < size; i += 4) {
        const Vec v{m[i], m[i + 1], m[i + 2]}, in = own.in(i % 16 == 12 ? v - origin : v);
        move.own[i] = in.x, move.own[i + 1] = in.y, move.own[i + 2] = in.z;
    }
    move.count = s.count;
}

// The test looks at the walk from right behind, then from the side.
bool crouch_test_shot(execution::Shot& shot) {
    const bool aside = g_test_time > 7200 && g_test_time < 8100;
    if (!g_test || (!aside && (g_test_time < 6200 || g_test_time > 7100))) return false;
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
    if (const char* weapon = std::getenv("LCS_DIAG_CROUCH")) g_test = g_find_player && g_time_ms, g_test_weapon = std::atoi(weapon);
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
             {&g_get_pad, "_ZN4CPad6GetPadEi"}, {&g_get_target, "_ZN4CPad9GetTargetEv"}, {&g_left_right, "_ZN4CPad19GetPedWalkLeftRightEv"},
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
    load_clips();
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
