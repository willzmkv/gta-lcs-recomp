#include "game/lcs_camera_test.h"

#include "core/config.h"
#include "game/lcs_prompts.h"
#include "game/lcs_trainer.h"
#include "input/mouse_aim.h"

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>

namespace lcs::game {
namespace {

template <typename T> T rd(uint64_t va) {
    T v;
    std::memcpy(&v, reinterpret_cast<const void*>(va), sizeof(T));
    return v;
}

void log_camera(const lcs::cpu::ElfImage& image_game, lcs::cpu::DynarmicCore& cpu, int f, const char* what) {
    static const uint64_t s_cam = image_game.find_symbol("TheCamera");
    static const uint64_t s_ped_fn = image_game.find_symbol("_Z13FindPlayerPedv");
    const uint64_t ped = s_ped_fn ? cpu.call_nested(s_ped_fn, {}) : 0;
    const uint8_t idx = s_cam ? rd<uint8_t>(s_cam + 0x8fULL) : 2;
    if (!ped || idx > 1) return;
    const uint64_t cam = s_cam + 0x1a0ULL + idx * 0x298ULL;
    const auto* m = reinterpret_cast<const float*>(s_cam); // right, front, up, place: what is drawn
    const auto* p = reinterpret_cast<const float*>(ped + 0x40ULL);
    const uint64_t rsl = rd<uint64_t>(image_game.get_load_bias() + 0x7f9330ULL);
    const uint64_t scene_cam = rsl ? rd<uint64_t>(rsl) : 0;
    const float dx = m[12] - p[0], dy = m[13] - p[1], dz = m[14] - p[2];
    std::printf("  [Cam] f=%d %s mode=%d beta=%.4f alpha=%.4f pos=%.3f,%.3f,%.3f yaw=%.4f pitch=%.4f fov=%.2f near=%.3f dist=%.3f ped=%.3f,%.3f,%.3f\n",
                f, what, rd<int16_t>(cam + 0x1cULL), rd<float>(cam + 0xccULL), rd<float>(cam + 0xbcULL), m[12], m[13], m[14], std::atan2(m[5], m[4]),
                std::asin(std::fmax(-1.0f, std::fmin(1.0f, m[6]))), rd<float>(cam + 0xc4ULL),
                scene_cam ? rd<float>(scene_cam + 0x88ULL) : 0.0f, std::sqrt(dx * dx + dy * dy + dz * dz), p[0], p[1], p[2]);
}

// Toni at the wheel of the Kuruma the test asked for.
void enter_car(const lcs::cpu::ElfImage& image_game, lcs::cpu::DynarmicCore& cpu) {
    const uint64_t fn_ped = image_game.find_symbol("_Z13FindPlayerPedv");
    const uint64_t fn_warp = image_game.find_symbol("_ZN4CPed14WarpPedIntoCarEP8CVehicle");
    const uint64_t pool_ptr = image_game.find_symbol("_ZN6CPools15ms_pVehiclePoolE");
    const uint64_t ped = fn_ped ? cpu.call_nested(fn_ped, {}) : 0;
    const uint64_t pool = pool_ptr ? rd<uint64_t>(pool_ptr) : 0;
    if (!ped || !pool || !fn_warp) return;
    const uint64_t cars = rd<uint64_t>(pool), used = rd<uint64_t>(pool + 8);
    for (int32_t i = 0; i < rd<int32_t>(pool + 0x10); ++i) {
        const uint64_t v = cars + static_cast<uint64_t>(i) * 0x7b0ULL;
        if (rd<int8_t>(used + i) < 0 || rd<int16_t>(v + 0x7cULL) != 152) continue;
        *reinterpret_cast<uint32_t*>(ped + 0x270ULL) = 18; // OBJECTIVE_ENTER_CAR_AS_DRIVER
        cpu.call_nested(fn_warp, {ped, v});
        return;
    }
}

} // namespace

bool tick_camera_test(const lcs::cpu::ElfImage& image_game, lcs::cpu::DynarmicCore& cpu, int f,
                      const std::function<void(int, bool)>& hold_key, const std::function<void(const char*)>& shot) {
    static const bool s_aim = [] {
        const char* e = std::getenv("LCS_DIAG_CAMERA_DO");
        return e && std::strcmp(e, "aim") == 0;
    }();
    static const bool s_car = std::getenv("LCS_DIAG_CAMERA_CAR") != nullptr;
    static const int s_fps = std::getenv("LCS_DIAG_CAMERA_FPS") ? std::atoi(std::getenv("LCS_DIAG_CAMERA_FPS")) : 60;
    static const int s_shots = std::getenv("LCS_DIAG_CAMERA_SHOTS") ? std::atoi(std::getenv("LCS_DIAG_CAMERA_SHOTS")) : 0;
    auto& tr = LCSTrainer::instance();
    auto mouse = [](int dx, int dy) {
        LCSPrompts::instance().notify_keyboard_mouse();
        lcs::input::MouseAim::instance().add_delta(dx, dy);
    };
    if (f == 1) {
        lcs::core::g_config.max_fps = s_fps;
        tr.set_time_of_day(12);
        tr.set_weather(0);
        float at[4]{};
        if (const char* e = std::getenv("LCS_DIAG_CAMERA"); e && std::sscanf(e, "%f,%f,%f,%f", &at[0], &at[1], &at[2], &at[3]) == 4) {
            tr.teleport_to(at[0], at[1], at[2], "camera");
        }
        return false;
    }
    const int start = 3 * s_fps;       // the area loads and Toni lands
    const int t = f - start;
    if (t == -s_fps && s_aim) tr.give_weapon(17, 200);
    if (s_car && t == -2 * s_fps) tr.spawn_vehicle("kuruma", 152);
    if (s_car && t == -s_fps) enter_car(image_game, cpu);
    if (t < 0) return false;

    const char* what = "still";
    int end = 0;
    if (s_aim) {
        // twice: 1 s still, 1.5 s aiming (the mouse turns in the middle), 1 s let go
        const int round = 7 * s_fps / 2, r = t % round;
        const int on = s_fps, turn = on + s_fps / 2, stop = turn + s_fps / 2, off = on + 3 * s_fps / 2;
        if (r == on) hold_key(2, true);
        if (r == off) hold_key(2, false);
        if (r >= turn && r < stop) mouse(6, t / round ? 2 : 0);
        what = r < on ? "still" : r < off ? "aim" : "let_go";
        end = 2 * round;
    } else {
        const int turn = 6 * s_fps, walk = turn + 2 * s_fps;
        // 2 pi at 0.0025 rad a count is about 2500 counts
        // one second down, two up, one down, and again: the ground and the ceiling get their turn too
        const int beat = t % (4 * s_fps);
        if (t < turn) mouse(2500 / turn + (t % 3 == 0 ? 1 : 0), beat < s_fps || beat >= 3 * s_fps ? 3 : -3);
        if (t == turn) hold_key('W', true);
        if (t == walk) hold_key('W', false);
        what = t < turn ? "turn" : "walk";
        end = walk;
    }
    log_camera(image_game, cpu, t, what);
    if (s_shots > 0 && t % s_shots == 0) {
        char name[40];
        std::snprintf(name, sizeof(name), "scratch/cam_%04d.bmp", t);
        shot(name);
    }
    if (t < end) return false;
    std::printf("  [VerifyDone] Camera test complete.\n");
    std::fflush(stdout);
    return true;
}

} // namespace lcs::game
