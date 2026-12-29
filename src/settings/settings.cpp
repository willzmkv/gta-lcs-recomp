#include "settings/settings.h"
#include "settings/settings_io.h"
#include "audio/audio_system.h"
#include "audio/dualsense_haptics.h"

#include "core/config.h"
#include "game/lcs_distance.h"
#include "game/lcs_world_hd.h"
#include "graphics/render_bridge.h"
#include "graphics/scene_target.h"
#include "graphics/window.h"
#include "input/gamepad.h"
#include "input/input_system.h"
#include "input/mouse_aim.h"
#include "input/pc_controls.h"
#include "input/stick_math.h"

#include <algorithm>
#include <cstdlib>
#include <iostream>
#include <sstream>
#include <string>

namespace lcs::settings {

namespace {
RuntimeSettings g_settings;
} // namespace

RuntimeSettings& get() {
    return g_settings;
}

// LCS_SET="pad.preset=1;display.msaa=1": settings of one run, over the file (tests).
static void apply_environment() {
    const char* e = std::getenv("LCS_SET");
    if (!e) return;
    std::stringstream list(e);
    for (std::string item; std::getline(list, item, ';');) {
        const size_t eq = item.find('=');
        const bool ok = eq != std::string::npos && set_key(g_settings, item.substr(0, eq), item.substr(eq + 1));
        if (!item.empty()) std::cout << "[Settings] LCS_SET " << item << (ok ? "" : ": unknown") << "\n";
    }
}

bool load(const std::string& path) {
    const bool found = read_ini(path, g_settings);
    if (!found) {
        // Initialize from g_config defaults if lcs.ini does not exist yet
        g_settings.display_window = lcs::core::g_config.fullscreen ? 0 : 1;
        g_settings.display_vsync = lcs::core::g_config.vsync ? 1 : 0;
        g_settings.display_fps = lcs::core::g_config.max_fps;
        g_settings.brightness = lcs::core::g_config.brightness;
        g_settings.contrast = lcs::core::g_config.contrast;
        g_settings.saturation = lcs::core::g_config.saturation;
    }
    apply_environment();
    return found;
}

bool save(const std::string& path) {
    return write_ini(path, g_settings);
}

void apply_color_grading() {
    auto& bridge = lcs::graphics::RenderBridge::instance();
    if (!g_settings.color_grading) {
        bridge.set_color_grading(1.0f, 1.0f, 1.0f);
        return;
    }
    // Brightness: 1 at the default 62%. Contrast and saturation: 1.12 and 1.24 at the default 50%.
    bridge.set_color_grading(1.0f + static_cast<float>(g_settings.brightness - 62) * 0.0060f,
                             0.80f + static_cast<float>(g_settings.contrast) * 0.0064f,
                             0.60f + static_cast<float>(g_settings.saturation) * 0.0128f);
}

void apply_live() {
    // Sync to core g_config
    lcs::core::g_config.fullscreen = (g_settings.display_window == 0);
    lcs::core::g_config.vsync = (g_settings.display_vsync != 0);
    lcs::core::g_config.max_fps = g_settings.display_fps;
    lcs::audio::set_output_mode(g_settings.audio_output);
    lcs::core::g_config.brightness = g_settings.brightness;
    lcs::core::g_config.contrast = g_settings.contrast;
    lcs::core::g_config.saturation = g_settings.saturation;

    // Apply window fullscreen & VSync
    if (lcs::graphics::is_window_open()) {
        if (lcs::graphics::is_fullscreen() != lcs::core::g_config.fullscreen) {
            lcs::graphics::set_fullscreen(lcs::core::g_config.fullscreen);
        }
    }
    lcs::graphics::RenderBridge::instance().set_vsync_enabled(lcs::core::g_config.vsync);

    int stochastic_mode = g_settings.stochastic_textures;
    if (const char* e = std::getenv("LCS_STOCHASTIC"); e && *e) stochastic_mode = std::atoi(e); // A/B tests
    lcs::graphics::RenderBridge::instance().set_stochastic_mode(stochastic_mode);
    int aniso = g_settings.display_aniso;
    if (const char* e = std::getenv("LCS_ANISO"); e && *e) aniso = std::atoi(e); // A/B tests
    lcs::graphics::RenderBridge::instance().set_anisotropy(aniso);

    int msaa = g_settings.display_msaa, scale = g_settings.display_scale;
    if (const char* e = std::getenv("LCS_MSAA"); e && *e) msaa = std::atoi(e);   // A/B tests
    if (const char* e = std::getenv("LCS_SCALE"); e && *e) scale = std::atoi(e); // A/B tests
    lcs::graphics::RenderBridge::instance().set_scene_quality(
        msaa, scale, g_settings.display_upscaler, g_settings.upscale_quality,
        static_cast<float>(g_settings.upscale_sharpness) / 100.0f);

    apply_color_grading();
    lcs::graphics::RenderBridge::instance().set_exposure(lcs::graphics::gfx::exposure_from_setting(g_settings.exposure));

    // Apply Controls (Free Aim, Mouse Sensitivity, Invert Y, DualSense USB Haptics)
    lcs::input::PCControls::instance().options_mut().free_aim = (g_settings.mouse_free_aim != 0);
    auto& mouseCfg = lcs::input::MouseAim::instance().config();
    mouseCfg.sensitivity = static_cast<float>(g_settings.mouse_sensitivity) / 100.0f;
    mouseCfg.invert_y = (g_settings.mouse_invert_y != 0);
    lcs::input::InputSystem::instance().set_trigger_layout(g_settings.pad_trigger_drive != 0,
                                                           g_settings.pad_trigger_shoot != 0);
    auto& sticks = lcs::input::stick_tuning();
    sticks.deadzone_left.store(static_cast<float>(g_settings.pad_deadzone_left) / 100.0f, std::memory_order_relaxed);
    sticks.deadzone_right.store(static_cast<float>(g_settings.pad_deadzone_right) / 100.0f, std::memory_order_relaxed);
    sticks.camera_speed.store(static_cast<float>(g_settings.pad_camera_speed) / 100.0f, std::memory_order_relaxed);
    auto& dsHap = lcs::audio::DualSenseHaptics::instance();
    dsHap.set_enabled(g_settings.ds_haptics != 0);
    dsHap.set_strength(g_settings.ds_haptics_strength);
    lcs::input::GamepadDriver::instance().set_vibration(static_cast<float>(g_settings.pad_vibration) / 100.0f);
    dsHap.set_speaker_mode(g_settings.ds_speaker);

    // Apply World HD Streaming & Distance / Density Multipliers
    lcs::game::LcsWorldHd::instance().set_radius(g_settings.world_hd_radius);
    lcs::game::LcsDistance::instance().sync_settings_now();
}

} // namespace lcs::settings
