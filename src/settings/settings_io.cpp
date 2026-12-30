#include "settings/settings_io.h"

#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <fstream>
#include <map>
#include <set>
#include <string>
#include <vector>

namespace lcs::settings {

namespace {

// Every setting: its key in lcs.ini, its field, and the range a value read is clamped to.
struct Key {
    const char* name;
    int RuntimeSettings::*field;
    int min, max;
};

constexpr Key kKeys[] = {
    {"display.window", &RuntimeSettings::display_window, 0, 1},
    {"display.aspect", &RuntimeSettings::display_aspect, 0, 219},
    {"display.hud", &RuntimeSettings::display_hud, 0, 2},
    {"display.scale", &RuntimeSettings::display_scale, 0, 4},
    {"display.msaa", &RuntimeSettings::display_msaa, 1, 8},
    {"display.upscaler", &RuntimeSettings::display_upscaler, 0, 4},
    {"display.upscale_quality", &RuntimeSettings::upscale_quality, 0, 4},
    {"display.upscale_sharpness", &RuntimeSettings::upscale_sharpness, 0, 100},
    {"display.fps", &RuntimeSettings::display_fps, 0, 500},
    {"display.timing", &RuntimeSettings::display_timing, 0, 1},
    {"display.cutscene_bars", &RuntimeSettings::cutscene_bars, 0, 1},
    {"game.background", &RuntimeSettings::background, 0, 2},
    {"display.vsync", &RuntimeSettings::display_vsync, 0, 1},
    {"display.fps_counter", &RuntimeSettings::display_fps_counter, 0, 2},
    {"game.language", &RuntimeSettings::game_language, 0, 7},
    {"enhance.subtitle_font", &RuntimeSettings::subtitle_font, 0, 1},
    {"enhance.subtitle_outline", &RuntimeSettings::subtitle_outline, 0, 100},
    {"enhance.subtitle_size", &RuntimeSettings::subtitle_size, 80, 150},
    {"enhance.subtitle_shadow", &RuntimeSettings::subtitle_shadow, 0, 1},
    {"enhance.subtitle_background", &RuntimeSettings::subtitle_background, 0, 100},
    {"enhance.subtitle_colour", &RuntimeSettings::subtitle_colour, 0, 1},
    {"display.renderer", &RuntimeSettings::display_renderer, 0, 1},
    {"display.aniso", &RuntimeSettings::display_aniso, 0, 16},
    {"graphics.ipad_shadows", &RuntimeSettings::ipad_shadows, 0, 1},
    {"graphics.stochastic_textures", &RuntimeSettings::stochastic_textures, 0, 2},
    {"graphics.exposure", &RuntimeSettings::exposure, 0, 200},
    {"graphics.color_grading", &RuntimeSettings::color_grading, 0, 1},
    {"graphics.brightness", &RuntimeSettings::brightness, 0, 100},
    {"graphics.contrast", &RuntimeSettings::contrast, 0, 100},
    {"graphics.saturation", &RuntimeSettings::saturation, 0, 100},
    {"world.view_distance", &RuntimeSettings::view_distance, 0, 100},
    {"fog.distance", &RuntimeSettings::fog_distance, 10, 100},
    {"fog.start", &RuntimeSettings::fog_start, 0, 300},
    {"world.hd_radius", &RuntimeSettings::world_hd_radius, 0, 3},
    {"world.detail_distance", &RuntimeSettings::detail_distance, 0, 100},
    {"world.population_distance", &RuntimeSettings::population_distance, 0, 100},
    {"world.traffic_density", &RuntimeSettings::traffic_density, 0, 100},
    {"world.ped_density", &RuntimeSettings::ped_density, 0, 100},
    {"world.fps_target", &RuntimeSettings::fps_target, 0, 240},
    {"world.streaming_memory", &RuntimeSettings::streaming_memory, 64, 512},
    {"ps2.pipeline", &RuntimeSettings::ps2_pipeline, 0, 1},
    {"ps2.timecycle", &RuntimeSettings::ps2_timecycle, 0, 2},
    {"ps2.radiosity", &RuntimeSettings::ps2_radiosity, 0, 1},
    {"ps2.radiosity_intensity", &RuntimeSettings::ps2_radiosity_intensity, 0, 200},
    {"ps2.color_filter", &RuntimeSettings::ps2_color_filter, 0, 1},
    {"ps2.color_filter_intensity", &RuntimeSettings::ps2_color_filter_intensity, 0, 200},
    {"ps2.trails", &RuntimeSettings::ps2_trails, 0, 1},
    {"ps2.trails_intensity", &RuntimeSettings::ps2_trails_intensity, 0, 200},
    {"ps2.speed_blur", &RuntimeSettings::ps2_speed_blur, 0, 1},
    {"camera.speed_fx", &RuntimeSettings::camera_speed_fx, 0, 1},
    {"camera.vehicle_recenter", &RuntimeSettings::camera_vehicle_recenter, 0, 1},
    {"camera.foot_mode", &RuntimeSettings::camera_foot_mode, -1, 3},
    {"camera.vehicle_mode", &RuntimeSettings::camera_vehicle_mode, -1, 5},
    {"audio.volume", &RuntimeSettings::audio_volume, 0, 100},
    {"audio.music_volume", &RuntimeSettings::audio_music, 0, 100},
    {"audio.sfx_volume", &RuntimeSettings::audio_sfx, 0, 100},
    {"audio.output", &RuntimeSettings::audio_output, 0, 2},
    {"mouse.free_aim", &RuntimeSettings::mouse_free_aim, 0, 1},
    {"mouse.sensitivity", &RuntimeSettings::mouse_sensitivity, 10, 400},
    {"mouse.invert_y", &RuntimeSettings::mouse_invert_y, 0, 1},
    {"mouse.camera", &RuntimeSettings::mouse_camera, 0, 1},
    {"mouse.wheel", &RuntimeSettings::mouse_wheel, 0, 1},
    {"ui.font_scale", &RuntimeSettings::ui_font_scale, 90, 140},
    {"pad.preset", &RuntimeSettings::pad_preset, 0, 2},
    {"pad.trigger_drive", &RuntimeSettings::pad_trigger_drive, 0, 1},
    {"pad.trigger_shoot", &RuntimeSettings::pad_trigger_shoot, 0, 1},
    {"pad.free_aim", &RuntimeSettings::pad_free_aim, 0, 1},
    {"pad.aim_assist", &RuntimeSettings::pad_aim_assist, 0, 1},
    {"pad.deadzone_left", &RuntimeSettings::pad_deadzone_left, 0, 40},
    {"pad.deadzone_right", &RuntimeSettings::pad_deadzone_right, 0, 40},
    {"pad.camera_speed", &RuntimeSettings::pad_camera_speed, 10, 400},
    {"pad.invert_y", &RuntimeSettings::pad_invert_y, 0, 1},
    {"pad.vibration", &RuntimeSettings::pad_vibration, 0, 200},
    {"pad.ds_triggers", &RuntimeSettings::ds_triggers, 0, 1},
    {"pad.ds_trigger_strength", &RuntimeSettings::ds_trigger_strength, 0, 3},
    {"pad.ds_lightbar", &RuntimeSettings::ds_lightbar, 0, 2},
    {"pad.ds_police", &RuntimeSettings::ds_police, 0, 1},
    {"pad.ds_haptics", &RuntimeSettings::ds_haptics, 0, 1},
    {"pad.ds_haptics_strength", &RuntimeSettings::ds_haptics_strength, 0, 100},
    {"pad.ds_speaker", &RuntimeSettings::ds_speaker, 0, 2},
    {"enhance.prompts", &RuntimeSettings::button_prompts, 1, 4},
    {"enhance.prompt_style", &RuntimeSettings::prompt_style, 0, 1},
    {"enhance.driveby_rate", &RuntimeSettings::driveby_rate, 0, 1},
    {"enhance.dismemberment", &RuntimeSettings::dismemberment, 0, 1},
    {"enhance.executions", &RuntimeSettings::executions, 0, 1},
    {"enhance.car_dents", &RuntimeSettings::car_dents, 0, 1},
    {"enhance.aim_walk", &RuntimeSettings::aim_walk, 0, 1},
    {"enhance.aim_health", &RuntimeSettings::aim_health, 0, 1},
    {"display.skip_intro", &RuntimeSettings::skip_intro, 0, 1},
    {"enhance.free_cam_speed", &RuntimeSettings::free_cam_speed, 25, 400},
    {"mods.enabled", &RuntimeSettings::mods_enabled, 0, 1},
    {"graphics.texture_replacements", &RuntimeSettings::texture_replacements, 0, 1},
};

// Older spellings, read as the setting they meant and dropped on the next write.
const std::map<std::string, std::string>& aliases() {
    static const std::map<std::string, std::string> k = {
        {"graphics.post_process", "graphics.color_grading"},
        {"world.vehicle_density", "world.traffic_density"},
        {"world.pedestrian_density", "world.ped_density"},
        {"audio.movie_volume", "audio.music_volume"},
        {"graphics.ps2_pipeline", "ps2.pipeline"},
        {"graphics.ps2_timecycle", "ps2.timecycle"},
        {"graphics.ps2_radiosity", "ps2.radiosity"},
        {"graphics.ps2_radiosity_intensity", "ps2.radiosity_intensity"},
        {"graphics.ps2_color_filter", "ps2.color_filter"},
        {"graphics.ps2_color_filter_intensity", "ps2.color_filter_intensity"},
        {"graphics.ps2_trails", "ps2.trails"},
        {"graphics.ps2_trails_intensity", "ps2.trails_intensity"},
        {"graphics.ps2_speed_blur", "ps2.speed_blur"},
    };
    return k;
}

// Settings of the Vice City Stories launcher (this launcher began as its copy) that have another name and other units
// here: memory.streaming, megabytes of the PS2's memory, is world.streaming_memory.
// The world.distant_* ones and world.crowd_bands were the drawn-only cars and people of 1.0 previews, taken out.
const std::set<std::string>& obsolete() {
    static const std::set<std::string> k = {"memory.streaming", "world.distant_traffic", "world.distant_crowds",
                                            "world.crowd_bands"};
    return k;
}

const Key* find_key(const std::string& name) {
    for (const Key& k : kKeys)
        if (name == k.name) return &k;
    return nullptr;
}

std::string trim(std::string s) {
    while (!s.empty() && std::isspace(static_cast<unsigned char>(s.front()))) s.erase(s.begin());
    while (!s.empty() && std::isspace(static_cast<unsigned char>(s.back()))) s.pop_back();
    return s;
}

bool parse_int(const std::string& s, int& out) {
    if (s.empty()) return false;
    char* end = nullptr;
    const long v = std::strtol(s.c_str(), &end, 10);
    if (!end || end == s.c_str()) return false;
    out = static_cast<int>(v);
    return true;
}

} // namespace

std::string mod_key(std::string_view folder) {
    std::string out;
    out.reserve(folder.size());
    for (const char c : folder) {
        const auto u = static_cast<unsigned char>(c);
        const bool plain = (u >= '0' && u <= '9') || (u >= 'a' && u <= 'z') || (u >= 'A' && u <= 'Z');
        out.push_back(plain ? static_cast<char>(std::tolower(u)) : '_');
    }
    return out.empty() ? "mod" : out;
}

void apply_pad_preset(RuntimeSettings& s, int preset) {
    s.pad_preset = preset;
    if (preset == kPadPresetCustom) return;
    const int modern = (preset == kPadPresetModern) ? 1 : 0;
    s.pad_trigger_drive = s.pad_trigger_shoot = s.pad_free_aim = modern;
    s.pad_aim_assist = 0;
}

int matching_pad_preset(const RuntimeSettings& s) {
    // Without free aim everything locks on: the assist makes no difference there.
    if (!s.pad_trigger_drive && !s.pad_trigger_shoot && !s.pad_free_aim) return kPadPresetOriginal;
    if (s.pad_trigger_drive && s.pad_trigger_shoot && s.pad_free_aim && !s.pad_aim_assist) return kPadPresetModern;
    return kPadPresetCustom;
}

void settle_pad_preset(RuntimeSettings& s, int before) {
    if (s.pad_preset == before) s.pad_preset = matching_pad_preset(s);
    else if (s.pad_preset != kPadPresetCustom) apply_pad_preset(s, s.pad_preset);
    else apply_pad_preset(s, before == kPadPresetOriginal ? kPadPresetModern : kPadPresetOriginal);
}

bool set_key(RuntimeSettings& s, const std::string& key, const std::string& value) {
    std::string name = trim(key);
    if (auto a = aliases().find(name); a != aliases().end()) name = a->second;
    const Key* k = find_key(name);
    int v = 0;
    if (!k || !parse_int(trim(value), v)) return false;
    s.*(k->field) = std::clamp(v, k->min, k->max);
    if (k->field == &RuntimeSettings::pad_preset) apply_pad_preset(s, s.pad_preset);
    else s.pad_preset = matching_pad_preset(s);
    return true;
}

bool read_ini(const std::filesystem::path& path, RuntimeSettings& s, int* keys_read) {
    std::ifstream in(path);
    if (!in.is_open()) return false;
    int count = 0;
    std::set<std::string> seen;
    std::string line;
    while (std::getline(in, line)) {
        line = trim(line);
        if (line.empty() || line[0] == '#' || line[0] == ';') continue;
        const size_t eq = line.find('=');
        if (eq == std::string::npos) continue;
        std::string name = trim(line.substr(0, eq));
        if (auto a = aliases().find(name); a != aliases().end()) name = a->second;
        const Key* k = find_key(name);
        int v = 0;
        if (!k || !parse_int(trim(line.substr(eq + 1)), v)) continue;
        s.*(k->field) = std::clamp(v, k->min, k->max);
        seen.insert(name);
        ++count;
    }
    // Files from before the controller had settings of its own: the mouse's two were for both.
    if (!seen.count("pad.free_aim") && seen.count("mouse.free_aim")) s.pad_free_aim = s.mouse_free_aim;
    if (!seen.count("pad.invert_y") && seen.count("mouse.invert_y")) s.pad_invert_y = s.mouse_invert_y;
    // The four settings say what the preset is; a file with only the preset gets its four.
    if (seen.count("pad.preset") && !seen.count("pad.trigger_drive") && !seen.count("pad.trigger_shoot") &&
        !seen.count("pad.free_aim") && !seen.count("pad.aim_assist"))
        apply_pad_preset(s, s.pad_preset);
    s.pad_preset = matching_pad_preset(s);
    if (keys_read) *keys_read = count;
    return true;
}

bool write_ini(const std::filesystem::path& path, const RuntimeSettings& s) {
    std::vector<std::string> lines;
    std::set<std::string> written;
    {
        std::ifstream in(path);
        std::string raw;
        while (std::getline(in, raw)) {
            if (!raw.empty() && raw.back() == '\r') raw.pop_back();
            const std::string t = trim(raw);
            const size_t eq = t.find('=');
            if (!t.empty() && t[0] != '#' && t[0] != ';' && eq != std::string::npos) {
                const std::string name = trim(t.substr(0, eq));
                if (aliases().count(name) || obsolete().count(name) || written.count(name)) continue;
                if (const Key* k = find_key(name)) {
                    lines.push_back(name + "=" + std::to_string(s.*(k->field)));
                    written.insert(name);
                    continue;
                }
            }
            lines.push_back(raw);
        }
    }
    for (const Key& k : kKeys)
        if (!written.count(k.name)) lines.push_back(std::string(k.name) + "=" + std::to_string(s.*(k.field)));

    std::ofstream out(path, std::ios::trunc | std::ios::binary);
    if (!out.is_open()) return false;
    for (const std::string& l : lines) out << l << "\n";
    return out.good();
}

} // namespace lcs::settings
