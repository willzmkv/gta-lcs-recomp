#include "lcs_left_car_test.h"

#include "game/lcs_trainer.h"
#include "input/input_system.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>

namespace lcs::game {
namespace {

constexpr uint64_t kExhaustFumes = 0x41;

template <typename T> T rd(uint64_t va) {
    T v;
    std::memcpy(&v, reinterpret_cast<const void*>(va), sizeof(T));
    return v;
}

// First particle of the exhaust list (mod_ParticleSystemManager entry: 0xa0 bytes, list head at +0x98).
uint64_t exhaust_list(uint64_t bias) {
    const uint64_t table = rd<uint64_t>(rd<uint64_t>(bias + 0x7fa8b0ULL));
    return table ? rd<uint64_t>(table + kExhaustFumes * 0xa0ULL + 0x98ULL) : 0;
}

struct TrackedParticle {
    uint64_t p = 0;
    uint32_t t0 = 0, last = 0, dies = 0;
    float pos0[3] = {};
};

void track_smoke(uint64_t bias, uint32_t now) {
    static TrackedParticle t;
    static int s_done = 0;
    bool alive = false;
    int count = 0;
    for (uint64_t p = exhaust_list(bias); p && count < 2000; p = rd<uint64_t>(p + 0x48ULL)) {
        ++count;
        if (p == t.p && rd<uint32_t>(p + 0x20ULL) == t.dies) alive = true;
    }
    if (!alive) {
        if (t.p) std::printf("  [Smoke] gone after %u ms, %d alive\n", t.last - t.t0, count);
        t = {};
        const uint64_t p = exhaust_list(bias);
        if (!p || s_done >= 12) return;
        ++s_done;
        t.p = p;
        t.t0 = t.last = now;
        t.dies = rd<uint32_t>(p + 0x20ULL);
        std::memcpy(t.pos0, reinterpret_cast<const void*>(p), sizeof(t.pos0));
        const float* v = reinterpret_cast<const float*>(p + 0x10ULL);
        std::printf("  [Smoke] new vel_mps=%.2f,%.2f,%.2f size=%.3f grow=%.4f lives_ms=%u\n", v[0] * 50.0f, v[1] * 50.0f,
                    v[2] * 50.0f, rd<float>(p + 0x30ULL), rd<float>(p + 0x34ULL), t.dies - now);
        return;
    }
    if ((now - t.t0) / 200u != (t.last - t.t0) / 200u) {
        const float* q = reinterpret_cast<const float*>(t.p);
        const float dx = q[0] - t.pos0[0], dy = q[1] - t.pos0[1], dz = q[2] - t.pos0[2];
        std::printf("  [Smoke] age=%u moved=%.3f up=%.3f size=%.3f alpha=%u bright=%u\n", now - t.t0,
                    std::sqrt(dx * dx + dy * dy), dz, rd<float>(t.p + 0x30ULL), rd<uint8_t>(t.p + 0x2dULL),
                    rd<uint8_t>(t.p + 0x2cULL));
    }
    t.last = now;
}

} // namespace

bool tick_left_car_test(const lcs::cpu::ElfImage& image_game, lcs::cpu::DynarmicCore& cpu, uint64_t veh, uint32_t now) {
    static const float s_far = static_cast<float>(std::atof(std::getenv("LCS_DIAG_LEFT_CAR")));
    static const uint64_t s_bias = image_game.get_load_bias();
    static const uint64_t s_ped_fn = image_game.find_symbol("_Z13FindPlayerPedv");
    static const uint64_t s_tp_fn = image_game.find_symbol("_ZN4CPed8TeleportE7CVector");
    static const uint64_t s_pool = image_game.find_symbol("_ZN6CPools15ms_pVehiclePoolE");
    static uint32_t s_t0 = now, s_sec = ~0u;
    static float s_start[3] = {};
    constexpr uint32_t kIdle = 6000, kOut = 11000, kStep = 25, kStepMs = 1500;

    static const bool s_pause = std::getenv("LCS_DIAG_LEFT_CAR_PAUSE") != nullptr;
    if (s_pause) {
        static const auto s_wall0 = std::chrono::steady_clock::now();
        static int s_phase = 0;
        const auto wall_ms = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - s_wall0).count();
        if ((s_phase == 0 && wall_ms >= 3000) || (s_phase == 1 && wall_ms >= 6000)) {
            LCSTrainer::instance().set_user_pause(s_phase == 0);
            std::printf("  [LeftCar] %s\n", s_phase == 0 ? "paused" : "resumed");
            ++s_phase;
        }
        if (s_phase == 1) return false;
    }

    const uint32_t el = now - s_t0;
    track_smoke(s_bias, now);
    auto& inp = lcs::input::InputSystem::instance();
    static bool s_pressed = false, s_released = false;
    if (el >= kIdle && !s_pressed) { s_pressed = true; inp.queue_joy_button_down(0, 3); }  // Triangle: get out
    if (el >= kIdle + 200 && !s_released) { s_released = true; inp.queue_joy_button_up(0, 3); }

    static const bool s_back = std::getenv("LCS_DIAG_LEFT_CAR_BACK") != nullptr;
    static int s_in = 0;
    if (s_back && el >= kOut && s_in == 0) { s_in = 1; inp.queue_joy_button_down(0, 3); }
    if (s_back && el >= kOut + 200 && s_in == 1) { s_in = 2; inp.queue_joy_button_up(0, 3); }

    const uint64_t ped = s_ped_fn ? cpu.call_nested(s_ped_fn, {}) : 0;
    if (!ped) return false;
    float away = 0.0f;
    if (el >= kOut && !s_back) {
        if (s_start[0] == 0.0f) std::memcpy(s_start, reinterpret_cast<const void*>(veh + 0x40ULL), sizeof(s_start));
        away = std::min(std::fabs(s_far), static_cast<float>((el - kOut) / kStepMs + 1) * kStep);
        alignas(16) static float s_to[4] = {};
        s_to[0] = s_start[0] + 3.0f;
        s_to[1] = s_start[1] + std::copysign(away, s_far);
        s_to[2] = s_start[2] + 1.0f;
        if (s_tp_fn) cpu.call_nested(s_tp_fn, {ped, reinterpret_cast<uint64_t>(s_to)});
    }
    if (el / 1000u != s_sec) {
        s_sec = el / 1000u;
        const uint64_t pool = s_pool ? rd<uint64_t>(s_pool) : 0;
        const uint64_t slot = pool ? (veh - rd<uint64_t>(pool)) / 0x7b0ULL : 0;
        const bool exists = pool && rd<int8_t>(rd<uint64_t>(pool + 8) + slot) >= 0;
        int smoke = 0;
        for (uint64_t p = exhaust_list(s_bias); p && smoke < 2000; p = rd<uint64_t>(p + 0x48ULL)) ++smoke;
        const float* c = reinterpret_cast<const float*>(veh + 0x40ULL);
        const float* q = reinterpret_cast<const float*>(ped + 0x40ULL);
        std::printf("  [LeftCar] t=%us %s status=%u created_by=%u engine=%d locked=%d dist=%.0f smoke=%d\n", s_sec,
                    exists ? "exists" : "REMOVED", (rd<uint32_t>(veh + 0x58ULL) >> 4) & 0x1f, rd<uint8_t>(veh + 0x2ccULL),
                    (rd<uint8_t>(veh + 0x2cdULL) >> 4) & 1, (rd<uint8_t>(veh + 0x2cdULL) >> 3) & 1,
                    std::hypot(c[0] - q[0], c[1] - q[1]), smoke);
        std::fflush(stdout);
        if (!exists) return true;
    }
    return el >= kOut + 5000 + static_cast<uint32_t>(std::fabs(s_far) / kStep) * kStepMs;
}

} // namespace lcs::game
