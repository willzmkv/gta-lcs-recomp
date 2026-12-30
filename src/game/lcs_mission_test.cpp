#include "game/lcs_mission_test.h"

#include "game/lcs_trainer.h"
#include "graphics/gfx_backend.h"

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>

namespace lcs::game {

namespace {

constexpr uint64_t kGotMissionOffsets = 0x7fb340ULL; // CTheScripts::MultiScriptArray: each mission's start in main.scm
constexpr uint64_t kGotMissionSpace = 0x7fb328ULL;   // where in the script space a mission is loaded
constexpr uint64_t kGotActiveScripts = 0x7fb2e0ULL;
constexpr uint64_t kGotScriptSpace = 0x7fadc8ULL;
constexpr uint64_t kGotVehiclePool = 0x7f9720ULL, kGotObjectPool = 0x7f9a40ULL;
constexpr uint64_t kScriptIp = 0x20, kScriptIsMission = 0x216;
constexpr uint32_t kLargestMission = 0x5c40;

int env_int(const char* name, int fallback) {
    const char* e = std::getenv(name);
    return e && *e ? std::atoi(e) : fallback;
}

} // namespace

void tick_mission_test(const lcs::cpu::ElfImage& image_game, lcs::cpu::DynarmicCore& cpu, float dt) {
    static const int s_mission = env_int("LCS_DIAG_MISSION", -1);
    if (s_mission < 0 || s_mission > 117) return;
    static const int s_slot = env_int("LCS_DIAG_MISSION_SLOT", 8), s_car = env_int("LCS_DIAG_MISSION_CAR", -1),
                     s_veh_slot = env_int("LCS_DIAG_MISSION_VEHSLOT", -1),
                     s_object = env_int("LCS_DIAG_MISSION_OBJECT", -1), s_obj_slot = env_int("LCS_DIAG_MISSION_OBJSLOT", -1),
                     s_shots = env_int("LCS_DIAG_MISSION_SHOTS", 0),
                     s_seconds = env_int("LCS_DIAG_MISSION_SECONDS", 120);
    static int s_stage = 0;
    static float s_time = 0.0f, s_report = 0.0f;
    static uint32_t s_ip_was = 0;

    auto& trainer = LCSTrainer::instance();
    const uint64_t bias = image_game.get_load_bias();
    auto got = [&](uint64_t rva) { return *reinterpret_cast<const uint64_t*>(bias + rva); };
    s_time += dt;

    if (s_stage == 0) {
        if (!trainer.is_in_main_menu() || s_time < 1.0f) return;
        std::printf("  [MissionTest] loading slot %d\n", s_slot);
        trainer.request_load_slot(s_slot);
        s_stage = 1;
        s_time = 0.0f;
        return;
    }
    if (!trainer.is_in_gameplay()) {
        if (s_stage == 1) s_time = 0.0f;
        return;
    }
    auto* space = reinterpret_cast<uint8_t*>(*reinterpret_cast<const uint64_t*>(got(kGotScriptSpace)));
    const uint32_t loaded_at = *reinterpret_cast<const uint32_t*>(got(kGotMissionSpace));
    const uint32_t start = reinterpret_cast<const uint32_t*>(got(kGotMissionOffsets))[s_mission];
    if (!space) return;

    if (s_stage == 1) {
        if (s_time < 5.0f) return; // the save's world and scripts settle
        if (s_veh_slot >= 0) {
            const uint64_t pool = *reinterpret_cast<const uint64_t*>(got(kGotVehiclePool));
            *reinterpret_cast<int32_t*>(pool + 0x14) = s_veh_slot;
        }
        // LOAD_AND_LAUNCH_MISSION n; TERMINATE_THIS_SCRIPT - past the largest mission, which is loaded over the space before
        const uint32_t at = loaded_at + kLargestMission - 16;
        const uint8_t code[] = {0x1c, 0x04, 0x07, static_cast<uint8_t>(s_mission), 0x4e, 0x00};
        std::memcpy(space + at, code, sizeof(code));
        cpu.call(image_game.find_symbol("_ZN11CTheScripts14StartNewScriptEi"), {at});
        std::printf("  [MissionTest] mission %d started\n", s_mission);
        s_stage = 2;
        s_time = 0.0f;
        return;
    }

    uint64_t script = *reinterpret_cast<const uint64_t*>(got(kGotActiveScripts));
    while (script && *reinterpret_cast<const uint8_t*>(script + kScriptIsMission) == 0) script = *reinterpret_cast<const uint64_t*>(script);
    const uint32_t ip = script ? *reinterpret_cast<const uint32_t*>(script + kScriptIp) - loaded_at + start : 0;

    static const char* s_jumps = std::getenv("LCS_DIAG_MISSION_JUMP");
    uint32_t from = 0, to = 0;
    if (s_jumps && std::sscanf(s_jumps, "%x:%x", &from, &to) == 2 && ip >= from && ip < to) {
        *reinterpret_cast<uint32_t*>(script + kScriptIp) = to - start + loaded_at;
        s_jumps = std::strchr(s_jumps, ',');
        if (s_jumps) ++s_jumps;
        std::printf("  [MissionTest] %.1f s: script moved from %06x to %06x\n", s_time, ip, to);
    }

    if (s_obj_slot >= 0) { // the streamed world takes slots all the time
        int32_t& next = *reinterpret_cast<int32_t*>(*reinterpret_cast<const uint64_t*>(got(kGotObjectPool)) + 0x14);
        if (next < s_obj_slot) next = s_obj_slot;
    }
    static int s_shot = 0;
    if (s_shots > 0 && s_time >= static_cast<float>((s_shot + 1) * s_shots)) {
        lcs::graphics::gfx::request_screenshot(("scratch/mission_" + std::to_string(s_shot++) + ".bmp").c_str());
    }

    s_report += dt;
    const bool ended = !script && s_time > 2.0f;
    if ((ip != s_ip_was && s_report >= 0.5f) || ended) {
        s_report = 0.0f;
        s_ip_was = ip;
        std::printf("  [MissionTest] %.1f s: script at %06x", s_time, ip);
        if (s_car >= 0) {
            const uint32_t handle = *reinterpret_cast<const uint32_t*>(space + s_car * 4);
            std::printf(", car %08x slot %d", handle, static_cast<int32_t>(handle) >> 8);
        }
        if (s_object >= 0) {
            const int32_t handle = *reinterpret_cast<const int32_t*>(space + s_object * 4), slot = handle >> 8;
            const uint64_t pool = *reinterpret_cast<const uint64_t*>(got(kGotObjectPool));
            const bool there = slot >= 0 && slot < *reinterpret_cast<const int32_t*>(pool + 0x10) &&
                               reinterpret_cast<const uint8_t*>(*reinterpret_cast<const uint64_t*>(pool + 8))[slot] == (handle & 0xff);
            std::printf(", object %08x slot %d %s", handle, slot, there ? "there" : "gone");
        }
        std::printf("%s\n", ended ? ", mission over" : "");
        std::fflush(stdout);
    }
    if (ended || s_time > static_cast<float>(s_seconds)) {
        s_stage = 3;
        s_time = -1e9f;
        trainer.request_quit();
    }
}

} // namespace lcs::game
