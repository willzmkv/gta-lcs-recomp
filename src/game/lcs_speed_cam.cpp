#include "game/lcs_speed_cam.h"

#include "cpu/callbacks.h"
#include "cpu/dynarmic_core.h"
#include "cpu/elf_loader.h"
#include "settings/settings.h"

#include <algorithm>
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
#endif

namespace lcs::game {

namespace {

constexpr uint64_t kGotSetFov = 0x801898ULL;           // CDraw::SetFOV(float) GOT slot
constexpr uint64_t kSetFovRetInProcess = 0x329480ULL;  // return address of its call in CCamera::Process

// TheCamera: m_cameraMatrix right +0x00, forward +0x10, up +0x20, position +0x30 (copied to the
// render node right after SetFOV); ActiveCam index +0x8f; Cams[] at +0x1a0, 0x298 each, mode +0x1c.
constexpr uint64_t kCamRight = 0x00, kCamForward = 0x10, kCamUp = 0x20, kCamPos = 0x30;
constexpr uint64_t kCamActiveIdx = 0x8f, kCamsArray = 0x1a0, kCamSize = 0x298, kCamMode = 0x1c;
// Vehicle: matrix forward +0x20, CPhysical::m_vecMoveSpeed +0x90 (units per 1/50 s).
constexpr uint64_t kVehForward = 0x20, kVehMoveSpeed = 0x90;
// CPed: vehicle +0x610, in-vehicle flag +0x618. CWorld::Players[] stride 0x1a0, ped first.
constexpr uint64_t kPedVehicle = 0x610, kPedInVehicle = 0x618, kPlayerInfoSize = 0x1a0;

// The follow cameras of a vehicle (CCam::Process_FollowCar_SA): behind the car, on a string,
// and the bonnet / bumper views; cutscenes, fixed and aiming cameras never get the effect.
bool is_vehicle_follow_mode(int16_t mode) {
    return mode == 3 || mode == 14 || mode == 16 || mode == 18;
}

struct State {
    uint64_t load_bias = 0;
    float* fov = nullptr;                 // CDraw::ms_fFOV
    uint8_t* camera = nullptr;            // TheCamera
    const uint8_t* players = nullptr;     // CWorld::Players
    const uint8_t* player_focus = nullptr;
    const uint32_t* time_ms = nullptr;    // CTimer::m_snTimeInMilliseconds (game clock)
    const uint8_t* cutscene = nullptr;    // CCutsceneMgr::ms_running
    bool enabled_env = true;
    uint32_t last_ms = 0;
    float fov_add = 0.0f;                 // smoothed FOV widening, degrees
    float shake = 0.0f;                   // smoothed shake strength 0..1
    double t = 0.0;                       // game seconds of noise phase
};
State g;

float smoothstep01(float x) {
    x = std::clamp(x, 0.0f, 1.0f);
    return x * x * (3.0f - 2.0f * x);
}

uint64_t player_vehicle() {
    if (!g.players || !g.player_focus) return 0;
    const uint64_t ped = *reinterpret_cast<const uint64_t*>(g.players + *g.player_focus * kPlayerInfoSize);
    if (!ped || !*reinterpret_cast<const uint8_t*>(ped + kPedInVehicle)) return 0;
    return *reinterpret_cast<const uint64_t*>(ped + kPedVehicle);
}

void normalize3(float* v) {
    const float len = std::sqrt(v[0] * v[0] + v[1] * v[1] + v[2] * v[2]);
    if (len > 1e-6f) { v[0] /= len; v[1] /= len; v[2] /= len; }
}

// Runs inside CCamera::Process with the frame's final FOV; returns the FOV to set.
float apply_speed_camera(float fov) {
    const uint32_t now = *g.time_ms;
    const float dt = std::clamp(static_cast<float>(now - g.last_ms) * 0.001f, 0.0f, 0.1f);
    g.last_ms = now;

    float target_fov = 0.0f, target_shake = 0.0f;
    const bool enabled = g.enabled_env && lcs::settings::get().camera_speed_fx != 0;
    const uint64_t veh = enabled ? player_vehicle() : 0;
    const uint8_t idx = g.camera[kCamActiveIdx];
    const int16_t mode = (idx <= 1)
        ? *reinterpret_cast<const int16_t*>(g.camera + kCamsArray + idx * kCamSize + kCamMode) : -1;
    if (veh && !(g.cutscene && *g.cutscene) && is_vehicle_follow_mode(mode)) {
        const float* f = reinterpret_cast<const float*>(veh + kVehForward);
        const float* v = reinterpret_cast<const float*>(veh + kVehMoveSpeed);
        const float kmh = (f[0] * v[0] + f[1] * v[1] + f[2] * v[2]) * 50.0f * 3.6f;
        // Up to +12 degrees between 60 and 190 km/h; the shake from 80 km/h, full at 170.
        target_fov = 12.0f * smoothstep01((kmh - 60.0f) / 130.0f);
        target_shake = smoothstep01((kmh - 80.0f) / 90.0f);
    }
    // Ease toward the targets on the game clock (0.45 s for the FOV, 0.25 s for the shake).
    g.fov_add += (target_fov - g.fov_add) * (1.0f - std::exp(-dt / 0.45f));
    g.shake += (target_shake - g.shake) * (1.0f - std::exp(-dt / 0.25f));
    g.t += dt;
    if (g.fov_add < 0.01f && g.shake < 0.001f) return fov;

    if (g.shake >= 0.001f) {
        // Smooth noise: two incommensurate sines per axis (7-16 Hz), a road-like buzz that looks the
        // same at 30 and 240 fps. Up to 0.35 degrees of yaw / pitch and 3.5 cm of position.
        const double t = g.t * 6.283185307179586;
        const float n1 = static_cast<float>(0.6 * std::sin(t * 7.3) + 0.4 * std::sin(t * 13.7 + 1.3));
        const float n2 = static_cast<float>(0.6 * std::sin(t * 9.1 + 0.7) + 0.4 * std::sin(t * 15.9 + 2.1));
        const float n3 = static_cast<float>(0.5 * std::sin(t * 11.3 + 2.9) + 0.5 * std::sin(t * 6.1 + 0.4));
        const float s = g.shake;
        const float yaw = 0.006f * s * n1, pitch = 0.006f * s * n2;
        auto* right = reinterpret_cast<float*>(g.camera + kCamRight);
        auto* fwd = reinterpret_cast<float*>(g.camera + kCamForward);
        auto* up = reinterpret_cast<float*>(g.camera + kCamUp);
        auto* pos = reinterpret_cast<float*>(g.camera + kCamPos);
        float nf[3], nu[3], nr[3];
        for (int i = 0; i < 3; ++i) {
            nf[i] = fwd[i] + right[i] * yaw + up[i] * pitch;
            nu[i] = up[i] - fwd[i] * pitch;
            nr[i] = right[i] - fwd[i] * yaw;
        }
        normalize3(nf);
        normalize3(nu);
        normalize3(nr);
        for (int i = 0; i < 3; ++i) {
            pos[i] += (right[i] * n2 + up[i] * n3) * 0.035f * s;
            fwd[i] = nf[i];
            up[i] = nu[i];
            right[i] = nr[i];
        }
    }
    return fov + g.fov_add;
}

} // namespace

void install_speed_camera(const lcs::cpu::ElfImage& image_game, lcs::cpu::DynarmicCore& cpu) {
    if (const char* e = std::getenv("LCS_SPEED_CAM"); e && e[0] == '0') g.enabled_env = false;

    g.load_bias = image_game.get_load_bias();
    g.fov = reinterpret_cast<float*>(image_game.find_symbol("_ZN5CDraw7ms_fFOVE"));
    g.camera = reinterpret_cast<uint8_t*>(image_game.find_symbol("TheCamera"));
    g.players = reinterpret_cast<const uint8_t*>(image_game.find_symbol("_ZN6CWorld7PlayersE"));
    g.player_focus = reinterpret_cast<const uint8_t*>(image_game.find_symbol("_ZN6CWorld13PlayerInFocusE"));
    g.time_ms = reinterpret_cast<const uint32_t*>(image_game.find_symbol("_ZN6CTimer22m_snTimeInMillisecondsE"));
    g.cutscene = reinterpret_cast<const uint8_t*>(image_game.find_symbol("_ZN12CCutsceneMgr10ms_runningE"));
    // The call site must be CCamera::Process's `bl CDraw::SetFOV` (0x32947c) right before the render
    // node copy (`ldr x0, [x19, #0xae0]` at 0x329480).
    const auto* call_site = reinterpret_cast<const uint32_t*>(g.load_bias + kSetFovRetInProcess - 4);
    if (!g.fov || !g.camera || !g.players || !g.player_focus || !g.time_ms ||
        (call_site[0] >> 26) != 0x25 || call_site[1] != 0xf9457260u) {
        std::cerr << "  [WARN] High-speed camera: symbols or CCamera::Process layout differ; not installed.\n";
        return;
    }

    const uint64_t hook = lcs::cpu::HLEManager::instance().register_function(
        "__pc_speed_camera_set_fov", [](const uint64_t*) -> uint64_t {
            auto* core = lcs::cpu::DynarmicCore::current();
            if (!core) return 0;
            float fov = core->get_fp_float(0);
            if (core->get_reg(30) == g.load_bias + kSetFovRetInProcess) fov = apply_speed_camera(fov);
            *g.fov = fov;  // CDraw::SetFOV
            return 0;
        });
    auto* slot = reinterpret_cast<uint64_t*>(g.load_bias + kGotSetFov);
#if defined(LCS_PLATFORM_WINDOWS)
    DWORD old_prot = 0;
    VirtualProtect(slot, sizeof(uint64_t), PAGE_EXECUTE_READWRITE, &old_prot);
    *slot = hook;
    VirtualProtect(slot, sizeof(uint64_t), old_prot, &old_prot);
#else
    *slot = hook;
#endif
    (void)cpu;
    std::cout << "  - Installed high-speed vehicle camera (FOV + shake"
              << (g.enabled_env ? "" : ", disabled by LCS_SPEED_CAM=0") << ").\n";
}

} // namespace lcs::game
