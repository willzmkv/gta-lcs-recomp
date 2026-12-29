// Liberty City Stories still has all of Vice City's crouching: CPlayerPed::ProcessPlayerWeapon, PlayerControlM16 and
// PlayerControlSniper crouch and stand up again (also by sprinting, jumping or getting into a car), the weapons have
// their crouched shots and reloads, the police and gangs use it. Only the button is gone: CPad::DuckJustDown returns 0.
#include "game/lcs_crouch.h"

#include "cpu/callbacks.h"
#include "cpu/dynarmic_core.h"
#include "cpu/elf_loader.h"
#include "game/lcs_trainer.h"
#include "graphics/gfx_backend.h"
#include "input/input_system.h"
#include "input/pc_controls.h"

#include <cstdlib>
#include <cstring>
#include <iostream>
#include <iterator>
#include <string>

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

constexpr uint64_t kGotDuckJustDownRva = 0x802fd0ULL;
uint64_t g_frame = 0; // CTimer::m_FrameCounter

// LCS_DIAG_CROUCH=weapon: crouches, walks, aims and shoots, stands up by the button, crouches and sprints ([Crouch],
// scratch/crouch_<n>.bmp).
bool g_test = false;
int g_test_weapon = 0;
uint64_t g_find_player = 0, g_time_ms = 0;
lcs::cpu::DynarmicCore* g_cpu = nullptr;

bool test_held() {
    static size_t s_next = 0;
    static bool s_down = false;
    static uint32_t s_start = 0;
    const uint32_t time = *reinterpret_cast<const uint32_t*>(g_time_ms);
    if (!s_start) s_start = time;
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
        {2000, "weapon"}, {4000, "standing"}, {4100, "down"}, {4200, "up"}, {5500, "crouched"}, {5600, "walk"}, {7000, "walking"},
        {7100, "stop"}, {7600, "aim"}, {8600, "aiming"}, {8700, "fire"}, {9200, "firing"}, {9700, "rest"}, {10700, "still crouched"},
        {10800, "down"}, {10900, "up"}, {12000, "after the button"}, {12100, "aim"}, {12900, "aiming"}, {13000, "fire"}, {13400, "firing"}, {13800, "rest"},
        {14300, "after shooting"}, {14400, "walk"}, {15400, "walking"}, {15500, "stop"}, {16000, "after walking"}, {16100, "down"}, {16200, "up"},
        {17200, "button again"}, {17300, "sprint"}, {18300, "sprinting"}, {18400, "stop"},
    };
    for (; s_next < std::size(kSteps) && time - s_start >= kSteps[s_next].at; ++s_next) {
        const std::string what = kSteps[s_next].what;
        if (what == "weapon") LCSTrainer::instance().give_weapon(g_test_weapon, 200);
        else if (what == "down") s_down = true;
        else if (what == "up") s_down = false;
        else if (what == "walk") input.queue_joy_axis(0, 1, -1.0f);
        else if (what == "sprint") input.queue_joy_axis(0, 1, -1.0f), input.queue_joy_button_down(0, 0);
        else if (what == "stop") input.queue_joy_axis(0, 1, 0.0f), input.queue_joy_button_up(0, 0);
        else if (what == "aim") input.queue_joy_button_down(0, 7);
        else if (what == "fire") input.queue_joy_button_down(0, 1);
        else if (what == "rest") input.queue_joy_button_up(0, 1), input.queue_joy_button_up(0, 7);
        else {
            const uint64_t ped = g_cpu->call_nested(g_find_player, {});
            const auto* p = reinterpret_cast<const float*>(ped + 0x40);
            const uint64_t weapon = ped + 0x6a8 + *reinterpret_cast<const uint8_t*>(ped + 0x7cc) * 0x1cULL;
            std::cout << "[Crouch] " << what << ": ducking " << (*reinterpret_cast<const uint64_t*>(ped + 0x1c0) >> 36 & 1) << ", at " << p[0]
                      << " " << p[1] << " " << p[2] << ", rounds " << *reinterpret_cast<const int32_t*>(weapon + 0xc) << "\n" << std::flush;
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

} // namespace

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
}

} // namespace lcs::game
