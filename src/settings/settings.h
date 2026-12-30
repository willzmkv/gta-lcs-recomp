// Shared runtime settings for GTA: Liberty City Stories (PC), synced with lcs.ini (settings_io.cpp: read and
// written by both LCSLauncher.exe, which compiles this header and settings_io.cpp, and the in-game menu).
#pragma once

#include <string>

namespace lcs::settings {

struct RuntimeSettings {
    // Display
    int display_window = 1;       // 0 = Borderless Fullscreen, 1 = Windowed
    int display_aspect = 0;       // 0 = Auto, 169 = 16:9, 219 = 21:9, 43 = 4:3
    int display_hud = 2;          // 0 = Stretched, 1 = Centered 4:3, 2 = Widescreen
    int display_fps = 0;          // 0 = Monitor V-Sync / Unlimited, 30, 60, 120, 144, 240
    int display_timing = 1;       // 0 = Original: the game at 30 FPS, 1 = Independent: at the frame rate limit
    int cutscene_bars = 0;        // 1 = black bars in the cutscenes, as on the PS2; the mobile game has none on a wide screen
    int background = 0;           // Without focus: 0 = keep running, 1 = mute, 2 = pause
    int display_vsync = 1;        // 0 = Off, 1 = On
    int display_fps_counter = 0;  // 0 = Off, 1 = Simple, 2 = Detailed
    int game_language = 0;        // 0=EN, 1=FR, 2=DE, 3=IT, 4=ES, 5=RU, 6=JA, 7=PT-BR
    int subtitle_font = 1;        // 0=Original, 1=Oswald
    int subtitle_outline = 50;    // 0..100%
    int subtitle_size = 100;      // 80..150%
    int subtitle_shadow = 1;      // 0=Off, 1=On
    int subtitle_background = 0;  // 0, 25, 50, 75 (%)
    int subtitle_colour = 0;      // 0=Game's, 1=White

    // Graphics
    int display_renderer = 0;     // 0 = Direct3D 12, 1 = Vulkan (read when the game starts)
    int display_scale = 0;        // 0 = Match Window, 1..4
    int display_msaa = 4;         // 1, 2, 4, 8
    int display_upscaler = 0;     // 0 = off, 3 = FSR 3.1, 4 = FSR 4.1 (they replace display_msaa and display_scale)
    int upscale_quality = 1;      // 0 Native AA, 1 Quality, 2 Balanced, 3 Performance, 4 Ultra Performance
    int upscale_sharpness = 80;   // 0..100
    int display_aniso = 16;       // 0, 2, 4, 8, 16
    int ipad_shadows = 1;         // 0 = Off, 1 = Dynamic iPad Shadows (_SDWMAP)
    int stochastic_textures = 1;  // 0 = Off, 1 = SkyGfx (linear blend), 2 = Sharpened blend (more contrast)
    int exposure = 100;           // 0..200 (100 = the game's own)
    int color_grading = 1;        // 0 = Off, 1 = iPad Retina Color Grading
    int brightness = 62;          // 0..100
    int contrast = 50;            // 0..100
    int saturation = 50;          // 0..100
    int view_distance = 50;       // 0..100
    int fog_distance = 75;        // 10..100 (VCS atmospheric fog end %)
    int fog_start = 120;          // 0..300 (VCS atmospheric fog start %)
    int world_hd_radius = 2;      // 0 = Off (Original), 1..3 = Multi-cell HD streaming
    int detail_distance = 50;     // 0..100 (LOD switch distance)
    int population_distance = 50; // 0..100 (Ped & traffic spawn/cull radius)
    int traffic_density = 50;     // 0..100
    int ped_density = 50;         // 0..100
    int fps_target = 0;           // 0 = off, else distances and population give way below this frame rate
    int streaming_memory = 128;   // 64..512 MiB (retained Rsl/world cache)

    // PS2 Graphical Effects Pipeline (SLUS_214.23 + GAME.DTZ combined with Recomp)
    int ps2_pipeline = 1;               // 0 = Off, 1 = On (Master toggle for PS2 post-processing)
    int ps2_timecycle = 1;              // 0 = Recomp/iPad, 1 = PS2 Original (GAME.DTZ), 2 = Hibrido PS2 + Recomp
    int ps2_radiosity = 1;              // 0 = Off, 1 = On (PS2 0x001d17d8 Radiosity / Bloom light bleed)
    int ps2_radiosity_intensity = 100;  // 0..200 (%)
    int ps2_color_filter = 1;           // 0 = Off, 1 = On (PS2 CMBlur BlurRGB atmospheric color grading)
    int ps2_color_filter_intensity = 100; // 0..200 (%)
    int ps2_trails = 1;                 // 0 = Off, 1 = On (PS2 0x00272348 Frame-History Trails)
    int ps2_trails_intensity = 100;     // 0..200 (%)
    int ps2_speed_blur = 1;             // 0 = Off, 1 = On (PS2 High-Speed Vehicle Motion Blur)
    int camera_speed_fx = 1;            // 0 = Off, 1 = On (high-speed camera shake and FOV, GTA SA / VCS style)
    int camera_vehicle_recenter = 1;    // 0 = no spring: the vehicle camera keeps its world direction, 1 = swings back behind (game)

    int camera_foot_mode = -1;          // The camera V chose on foot, kept until V changes it (1..3); -1 = the game's own
    int camera_vehicle_mode = -1;       // The same in vehicles (0..5)

    // Audio
    int audio_volume = 100;       // 0..100
    int audio_music = 100;        // 0..100
    int audio_sfx = 100;          // 0..100
    int audio_output = 0;         // 0 = Stereo, 1 = Mono, 2 = Left and right swapped

    // Controls
    int mouse_free_aim = 1;       // 0 = Off, 1 = On (1:1 Free Aim)
    int mouse_sensitivity = 100;  // 10..400%
    int mouse_invert_y = 0;       // 0 = Normal, 1 = Inverted
    int mouse_camera = 1;         // 0 = the mouse only aims, 1 = it also turns the camera
    int mouse_wheel = 1;          // 0 = the wheel only zooms scopes, 1 = it also changes weapon / radio station
    int ui_font_scale = 100;      // 90..140 (%) Menu font accessibility scale
    int pad_preset = 2;           // 0 = Custom, 1 = Original (PS2), 2 = Modern: the four settings below, settings_io.h
    int pad_trigger_drive = 1;    // 1 = R2 / L2 accelerate and brake, 0 = Cross / Square (R2 / L2 look around)
    int pad_trigger_shoot = 1;    // 1 = R2 / L2 fire and aim, 0 = Circle / R1
    int pad_free_aim = 1;         // 0 = Off (lock-on), 1 = On
    int pad_aim_assist = 0;       // 1 = aiming locks on first, the right stick frees the aim
    int pad_deadzone_left = 14;   // 0..40%
    int pad_deadzone_right = 14;  // 0..40%
    int pad_camera_speed = 100;   // 10..400%
    int pad_invert_y = 0;         // 0 = Normal, 1 = Inverted
    int pad_vibration = 100;      // 0..200%
    int ds_triggers = 1;          // 0 = Off, 1 = On (DualSense adaptive triggers)
    int ds_trigger_strength = 3;  // 0 = Off, 1 = Weak, 2 = Medium, 3 = Strong
    int ds_lightbar = 0;          // 0 = Dynamic, 1 = Static, 2 = Off
    int ds_police = 1;            // 1 = the dynamic light bar flashes red and blue while wanted
    int ds_haptics = 1;           // 0 = Off, 1 = On (the DualSense vibrates with the game's effects, USB or Bluetooth)
    int ds_haptics_strength = 50; // 0..100% (replaces pad.ds_haptics_gain_db, whose lowest value was already too strong)
    int ds_speaker = 0;           // the DualSense's speaker: 0 = silent, 1 = all the sound, 2 = the police dispatcher
    int button_prompts = 1;       // 1 = Auto, 2 = PlayStation, 3 = Xbox, 4 = Keyboard
    int prompt_style = 0;         // 0 = Kenney's icons, 1 = classic, drawn by the port
    int driveby_rate = 1;         // guns fired from a vehicle: 0 = the PS2's pace, 1 = the gun's own rate
    int dismemberment = 1;        // 1 = heads and limbs come off (lcs_gore.h)
    int executions = 1;           // 1 = executions from behind, with the player\'s own copy of the Ultra Violence mod; nothing without it (lcs_execution.h)

    int car_dents = 0;            // 1 = a crash dents a car's body where it was hit (lcs_car_dents.h); being made, not in the menu
    int aim_walk = 1;             // 1 = free aiming on foot, the stick walks in every direction; 0 = stands still (lcs_aim_walk.h)
    int aim_health = 1;           // 1 = an arrow over whoever is aimed at, green to red

    // Enhancements
    int skip_intro = 0;           // 0 = Off, 1 = On
    int free_cam_speed = 100;     // 25..400%

    // Mods
    int mods_enabled = 1;         // 0 = Off, 1 = On
    int texture_replacements = 1; // 0 = Off, 1 = On
};

RuntimeSettings& get();

// The colour grading the settings ask of the renderer (tools/ipad_shaders.py: the world, models and water).
void apply_color_grading();
bool load(const std::string& path = "lcs.ini");
bool save(const std::string& path = "lcs.ini");
void apply_live();

} // namespace lcs::settings
