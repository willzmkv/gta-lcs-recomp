#include "game/lcs_free_camera.h"

#include "game/lcs_crouch.h"
#include "game/lcs_execution.h"

#include "cpu/callbacks.h"
#include "cpu/dynarmic_core.h"
#include "cpu/elf_loader.h"
#include "game/lcs_trainer.h"
#include "input/input_system.h"
#include "input/pc_controls.h"
#include "settings/settings.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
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

namespace lcs::game::free_camera {

namespace {

constexpr uint64_t kGotCalcDerived = 0x801db0ULL;  // CCamera::CalculateDerivedValues(): called by CCamera::Process only
// TheCamera's matrix, one vector each 16 bytes
constexpr size_t kRight = 0x00, kFront = 0x10, kUp = 0x20, kPos = 0x30;

constexpr float kBaseSpeed = 20.0f;   // metres a second at 100%
constexpr float kTurnRate = 2.5f;     // radians a second, the stick at full tilt
constexpr float kZoomRate = 40.0f;    // degrees a second
constexpr float kPitchLimit = 1.55f;
constexpr float kDeadZone = 0.15f;

struct State {
    uint8_t* camera = nullptr;  // TheCamera; null: not installed
    uint64_t orig_calc_derived = 0;
    bool placed = false;        // the pose is ours (taken from the game's camera when the flight began)
    bool was_flying = false;
    bool shot = false;          // an execution's camera, this frame
    float shot_fov = 70.0f;
    Pose pose;
    float fov = 70.0f;
};
State g;

// LCS_DIAG_FREECAM=1 (hidden test runs): flies forward from 5 s to 8 s of play and logs the camera and the player.
const bool g_test = std::getenv("LCS_DIAG_FREECAM") != nullptr;

float* vec(size_t offset) { return reinterpret_cast<float*>(g.camera + offset); }

// Where the game's camera is: no jump when the flight begins.
void take_game_camera() {
    const float* p = vec(kPos);
    const float* f = vec(kFront);
    g.pose = {p[0], p[1], p[2], std::atan2(f[1], f[0]),
              std::clamp(std::asin(std::clamp(f[2], -1.0f, 1.0f)), -kPitchLimit, kPitchLimit)};
    g.placed = true;
}

void write_matrix() {
    const float cy = std::cos(g.pose.yaw), sy = std::sin(g.pose.yaw);
    const float cp = std::cos(g.pose.pitch), sp = std::sin(g.pose.pitch);
    const float front[3] = {cp * cy, cp * sy, sp};
    const float up[3] = {-cy * sp, -sy * sp, cp};
    // As CCamera::Process builds it: CrossProduct(up, front), which points left.
    const float right[3] = {up[1] * front[2] - up[2] * front[1], up[2] * front[0] - up[0] * front[2],
                            up[0] * front[1] - up[1] * front[0]};
    const float pos[3] = {g.pose.x, g.pose.y, g.pose.z};
    std::memcpy(vec(kRight), right, sizeof(right));
    std::memcpy(vec(kFront), front, sizeof(front));
    std::memcpy(vec(kUp), up, sizeof(up));
    std::memcpy(vec(kPos), pos, sizeof(pos));
}

// A fixed camera, looking at a point; the roll turns it clockwise seen from behind.
void write_shot(const execution::Shot& s) {
    const float d[3] = {s.look[0] - s.pos[0], s.look[1] - s.pos[1], s.look[2] - s.pos[2]};
    const float n = std::max(1e-4f, std::sqrt(d[0] * d[0] + d[1] * d[1] + d[2] * d[2]));
    const float front[3] = {d[0] / n, d[1] / n, d[2] / n};
    const float h = std::max(1e-4f, std::sqrt(front[0] * front[0] + front[1] * front[1]));
    const float side[3] = {front[1] / h, -front[0] / h, 0.0f}; // to the right
    const float top[3] = {side[1] * front[2], -side[0] * front[2], side[0] * front[1] - side[1] * front[0]};
    const float c = std::cos(s.roll * 0.0174533f), r = std::sin(s.roll * 0.0174533f);
    const float up[3] = {top[0] * c + side[0] * r, top[1] * c + side[1] * r, top[2] * c + side[2] * r};
    const float right[3] = {up[1] * front[2] - up[2] * front[1], up[2] * front[0] - up[0] * front[2],
                            up[0] * front[1] - up[1] * front[0]};
    std::memcpy(vec(kRight), right, sizeof(right));
    std::memcpy(vec(kFront), front, sizeof(front));
    std::memcpy(vec(kUp), up, sizeof(up));
    std::memcpy(vec(kPos), s.pos, sizeof(s.pos));
}

float stick(int axis) {
    const float v = lcs::input::InputSystem::instance().get_pad_axis(0, axis);
    return std::abs(v) < kDeadZone ? 0.0f : std::copysign((std::abs(v) - kDeadZone) / (1.0f - kDeadZone), v);
}

} // namespace

void install(const lcs::cpu::ElfImage& image_game, lcs::cpu::DynarmicCore& cpu) {
    auto* camera = reinterpret_cast<uint8_t*>(image_game.find_symbol("TheCamera"));
    const uint64_t orig = image_game.find_symbol("_ZN7CCamera22CalculateDerivedValuesEv");
    if (!camera || !orig) {
        std::cerr << "  [WARN] Free camera: symbols missing; not installed.\n";
        return;
    }
    g.camera = camera;
    g.orig_calc_derived = orig;
    const uint64_t hook = lcs::cpu::HLEManager::instance().register_function(
        "__pc_free_camera", [](const uint64_t* args) -> uint64_t {
            const uint64_t self = args[0];
            execution::Shot shot;
            g.shot = execution::frame(shot) || crouch_test_shot(shot);
            if (g.shot) {
                g.shot_fov = shot.fov;
                write_shot(shot);
            } else if (flying()) {
                if (!g.placed) take_game_camera();
                write_matrix();
            } else {
                g.placed = false;
            }
            // Nested: a plain call() would reuse the stack CCamera::Process is standing on.
            auto* core = lcs::cpu::DynarmicCore::current();
            return core ? core->call_nested(g.orig_calc_derived, {self}) : 0;
        });
    auto* slot = reinterpret_cast<uint64_t*>(image_game.get_load_bias() + kGotCalcDerived);
    DWORD old_prot = 0;
    VirtualProtect(slot, sizeof(uint64_t), PAGE_EXECUTE_READWRITE, &old_prot);
    *slot = hook;
    VirtualProtect(slot, sizeof(uint64_t), old_prot, &old_prot);
    (void)cpu;
    std::cout << "  - Installed free camera (F6).\n";
}

bool flying() {
    const auto& trainer = LCSTrainer::instance();
    return g.camera && trainer.free_camera && trainer.is_in_gameplay();
}

void frame(float look_turn, float look_tilt, float dt, bool hold) {
    if (g_test && LCSTrainer::instance().is_in_gameplay()) {
        static float s_time = 0.0f;
        const int before = static_cast<int>(s_time * 2.0f);
        s_time += std::clamp(dt, 0.0f, 0.1f);
        LCSTrainer::instance().free_camera = s_time >= 5.0f && s_time < 8.0f;
        if (static_cast<int>(s_time * 2.0f) != before && s_time > 4.0f && s_time < 10.0f) {
            const float* c = vec(kPos);
            const DiagSnapshot player = LCSTrainer::instance().read_diag();
            const float* p = player.pos;
            std::printf("[FreeCamera] t=%.1f camera %.1f %.1f %.1f player %.1f %.1f %.1f\n", s_time, c[0], c[1], c[2], p[0], p[1], p[2]);
        }
    }
    const bool on = flying();
    if (on != g.was_flying) {
        g.was_flying = on;
        // What was held when the flight began must not keep the player walking
        if (on) lcs::input::InputSystem::instance().release_all_guest_inputs();
        std::printf("[FreeCamera] %s\n", on ? "on" : "off");
    }
    if (!on) {
        g.fov = 70.0f;
        return;
    }
    if (!g.placed || hold) return;

    const auto& keys = lcs::input::PCControls::instance();
    const auto& pad = lcs::input::InputSystem::instance();
    auto axis = [&](int plus, int minus) {
        return (keys.is_key_held(plus) ? 1.0f : 0.0f) - (keys.is_key_held(minus) ? 1.0f : 0.0f);
    };
    float forward = std::clamp(axis('W', 'S') - stick(1), -1.0f, 1.0f);
    const float strafe = std::clamp(axis('D', 'A') + stick(0), -1.0f, 1.0f);
    const float rise = std::clamp(axis('E', 'Q') + (keys.is_key_held(VK_SPACE) ? 1.0f : 0.0f) +
                                      pad.get_pad_axis(0, 5) - pad.get_pad_axis(0, 4), -1.0f, 1.0f);
    const float zoom = std::clamp(axis('X', 'Z') + (pad.is_joy_button_held(0, 8) ? 1.0f : 0.0f) -
                                      (pad.is_joy_button_held(0, 9) ? 1.0f : 0.0f), -1.0f, 1.0f);
    const bool fast = keys.is_key_held(VK_SHIFT) || pad.is_joy_button_held(0, 0);
    const bool slow = keys.is_key_held(VK_CONTROL) || pad.is_joy_button_held(0, 1);
    if (g_test) forward = 1.0f;

    // Real time: neither the frame rate nor the game's speed changes how fast it flies.
    dt = std::clamp(dt, 0.0f, 0.1f);
    g.pose.yaw = std::remainder(g.pose.yaw + look_turn - stick(2) * kTurnRate * dt, 6.2831855f);
    g.pose.pitch = std::clamp(g.pose.pitch + look_tilt - stick(3) * kTurnRate * dt, -kPitchLimit, kPitchLimit);
    g.fov = std::clamp(g.fov - zoom * kZoomRate * dt, 20.0f, 110.0f);

    const float percent = static_cast<float>(lcs::settings::get().free_cam_speed) / 100.0f;
    const float step = kBaseSpeed * percent * (fast ? 4.0f : 1.0f) * (slow ? 0.25f : 1.0f) * dt;
    const float cy = std::cos(g.pose.yaw), sy = std::sin(g.pose.yaw);
    const float cp = std::cos(g.pose.pitch), sp = std::sin(g.pose.pitch);
    g.pose.x += (cp * cy * forward + sy * strafe) * step;
    g.pose.y += (cp * sy * forward - cy * strafe) * step;
    g.pose.z += (sp * forward + rise) * step;
}

float field_of_view(float game_fov) { return g.shot ? g.shot_fov : flying() && g.placed ? g.fov : game_fov; }

Pose pose() { return g.pose; }

} // namespace lcs::game::free_camera
