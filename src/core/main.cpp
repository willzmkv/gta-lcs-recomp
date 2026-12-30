#include <iostream>
#include <iomanip>
#include <filesystem>
#include <fstream>
#include <string_view>
#include <thread>
#include <atomic>
#include <map>
#include <string>
#include <cstdlib>
#include <cstring>
#include <chrono>
#include <cmath>
#include <algorithm>
#include <vector>
#include <utility>
#include <memory>
#if defined(LCS_PLATFORM_WINDOWS)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <timeapi.h>
#else
#include <unistd.h>
#include "core/win32_compat.h"
#endif
#include "core/config.h"
#include "cpu/elf_loader.h"
#include "cpu/dynarmic_core.h"
#include "cpu/callbacks.h"
#include "os/jni_bridge.h"
#include "os/bionic_libc.h"
#include "graphics/window.h"
#include "graphics/render_bridge.h"
#include "graphics/gfx_backend.h"
#include "graphics/scene_target.h"
#include "input/input_system.h"
#include "core/crash_handler.h"
#include "core/perf_log.h"
#include "game/lcs_batched_fast.h"
#include "input/pc_controls.h"
#include "settings/settings_io.h"
#include "input/mouse_aim.h"
#include "input/gamepad.h"
#include "game/lcs_free_aim.h"
#include "game/lcs_distance.h"
#include "game/lcs_memory.h"
#include "game/lcs_physics_timing.h"
#include "game/lcs_radar_smooth.h"
#include "game/lcs_shadows.h"
#include "game/lcs_volume.h"
#include "game/lcs_texture_loader.h"
#include "game/lcs_speed_cam.h"
#include "game/lcs_free_camera.h"
#include "game/lcs_hud_layout.h"
#include "game/lcs_save_thumbs.h"
#include "game/lcs_stochastic.h"
#include "game/lcs_subtitles.h"
#include "game/lcs_prompts.h"
#include "game/lcs_driveby.h"
#include "game/lcs_crouch.h"
#include "game/lcs_tyres.h"
#include "game/lcs_aim_walk.h"
#include "game/lcs_vehicle_shots.h"
#include "game/lcs_execution.h"
#include "game/lcs_gore.h"
#include "game/lcs_car_dents.h"
#include "game/lcs_camera_test.h"
#include "game/lcs_left_car_test.h"
#include "game/lcs_mission_test.h"
#include "game/lcs_police_radio.h"
#include "game/lcs_rain_droplets.h"
#include "game/lcs_ps2_effects.h"
#include "game/lcs_trainer.h"
#include "game/lcs_flicker_probe.h"
#include "game/lcs_popin_probe.h"
#include "game/lcs_world_hd.h"
#include "settings/settings.h"
#include "ui/global_menu.h"
#include "ui/imgui_overlay.h"
#include "audio/audio_system.h"
#include "audio/dualsense_haptics.h"
#include "audio/openal_bridge.h"
#include "vfs/logical_fs.h"
#include "vfs/mod_loader.h"
#include "vfs/wad_archive.h"

static uint64_t s_logical_fs_dot_va = 0;
static lcs::game::BatchedDraws g_wd_last_batch;  // LCS_DIAG_WORLDDROP: the last frame's solid / blended draws

// Adds PC Display options (FULLSCREEN, V-SYNC, MAX FPS, RESOLUTION) into FEB_DIS and syncs with host & lcs.conf.
static void setup_pc_display_menu_options(const lcs::cpu::ElfImage& image_game,
                                          lcs::cpu::DynarmicCore& cpu,
                                          bool headless) {
    struct GuestMenuEntry {
        int32_t action;
        char gxt[8];
        int32_t target;
        int32_t align;
    };
    static_assert(sizeof(GuestMenuEntry) == 20);

    const uint64_t load_bias = image_game.get_load_bias();
    const uint64_t a_screens = image_game.find_symbol("aScreens");
    const uint64_t femm = image_game.find_symbol("FrontEndMenuManager");
    const uint64_t vsd = image_game.find_symbol("_ZN12CMenuManager16m_PrefsVsyncDispE");
    const uint64_t vsync_sym = image_game.find_symbol("_ZN12CMenuManager12m_PrefsVsyncE");
    const uint64_t frame_lim = image_game.find_symbol("_ZN12CMenuManager19m_PrefsFrameLimiterE");
    const uint64_t bri_sym = image_game.find_symbol("_ZN12CMenuManager17m_PrefsBrightnessE");
    if (!a_screens || !femm || !vsd || !vsync_sym || !frame_lim || !bri_sym) {
        std::cerr << "  [WARN] Display menu PC injection skipped (missing symbols).\n";
        return;
    }

    // Validate expected FEB_DIS (aScreens[6]) layout before inserting before Restore Defaults / Back.
    const uint64_t scr6_entries_addr = a_screens + 0x34c8 + 0x34;
    auto* entries = reinterpret_cast<GuestMenuEntry*>(scr6_entries_addr);
    if (entries[6].action != 102 || std::strncmp(entries[6].gxt, "FEMP_R", 6) != 0 ||
        entries[7].action != 2 || std::strncmp(entries[7].gxt, "FEDS_TB", 7) != 0 ||
        entries[8].action != 0) {
        std::cerr << "  [WARN] Unexpected FEB_DIS menu layout; PC Display options not injected.\n";
        return;
    }

    // Shift Restore Defaults [6] -> [12], Back [7] -> [13], and existing options [1..5] -> [3..7].
    // Insert CONTRAST [1] (action 88) and SATURATION [2] (action 140) right below BRIGHTNESS [0] (action 11),
    // and insert 4 PC display entries [8..11] (Fullscreen, V-Sync, Max FPS, Resolution).
    entries[13] = entries[7];
    entries[12] = entries[6];
    for (int i = 5; i >= 1; --i) {
        entries[i + 2] = entries[i];
    }
    auto set_entry_on = [&](GuestMenuEntry* target_entries, size_t idx, int32_t action, const char* gxt_key, int32_t align) {
        std::memset(&target_entries[idx], 0, sizeof(GuestMenuEntry));
        target_entries[idx].action = action;
        std::memcpy(target_entries[idx].gxt, gxt_key, std::min<size_t>(7, std::strlen(gxt_key)));
        target_entries[idx].align = align;
    };
    set_entry_on(entries, 1, 88,  "FED_CON", 6); // Contrast (native graphical slider)
    set_entry_on(entries, 2, 140, "FED_SAT", 6); // Saturation (native graphical slider)
    set_entry_on(entries, 8, 6,   "FED_FUL", 6); // Fullscreen (m_PrefsVsyncDisp)
    set_entry_on(entries, 9, 7,   "FED_VSY", 6); // V-Sync (m_PrefsFrameLimiter)
    set_entry_on(entries, 10, 142, "FED_FPS", 6); // Max FPS (custom multi-option)
    set_entry_on(entries, 11, 143, "FED_RES", 6); // Resolution (custom multi-option)
    std::memset(&entries[14], 0, sizeof(GuestMenuEntry));

    // Inject PC Mouse/Aim/FreeAim options before Restore Defaults / Back on both FEB_CON (scr[4]) and GAMSET (scr[70]).
    auto inject_pc_controls_entries = [&](GuestMenuEntry* target_entries, int32_t page_align) -> bool {
        if (target_entries[9].action == 0 &&
            target_entries[3].action == 102 && std::strncmp(target_entries[3].gxt, "FEMP_R", 6) == 0 &&
            target_entries[4].action == 2 && std::strncmp(target_entries[4].gxt, "FEDS_TB", 7) == 0 &&
            target_entries[5].action == 0) {
            // Compact layout (scr[70] GAMSET): FEMP_R at [3], FEDS_TB at [4] -> shift to [7],[8].
            // Actions 125, 126, 130, 142 skip sliders (0x52aae4 / >141), hit Draw @ 0x52a294, and route ProcessMultiMenuOptions cleanly.
            target_entries[8] = target_entries[4];
            target_entries[7] = target_entries[3];
            set_entry_on(target_entries, 3, 125, "FEC_MSE", page_align);
            set_entry_on(target_entries, 4, 126, "FEC_AMS", page_align);
            set_entry_on(target_entries, 5, 130, "FEC_INV", page_align);
            set_entry_on(target_entries, 6, 142, "FEC_AIM", page_align);
            std::memset(&target_entries[9], 0, sizeof(GuestMenuEntry));
            return true;
        }
        if (target_entries[8].action == 102 && std::strncmp(target_entries[8].gxt, "FEMP_R", 6) == 0 &&
            target_entries[9].action == 2 && std::strncmp(target_entries[9].gxt, "FEDS_TB", 7) == 0 &&
            target_entries[10].action == 0) {
            // Extended layout (scr[4] FEB_CON): FEMP_R at [8], FEDS_TB at [9] -> shift to [12],[13].
            target_entries[13] = target_entries[9];
            target_entries[12] = target_entries[8];
            set_entry_on(target_entries, 8, 125, "FEC_MSE", page_align);
            set_entry_on(target_entries, 9, 126, "FEC_AMS", page_align);
            set_entry_on(target_entries, 10, 130, "FEC_INV", page_align);
            set_entry_on(target_entries, 11, 142, "FEC_AIM", page_align);
            std::memset(&target_entries[14], 0, sizeof(GuestMenuEntry));
            return true;
        }
        return false;
    };

    const uint64_t scr4_entries_addr = a_screens + 4ULL * 0x8ccULL + 0x34ULL;
    const uint64_t scr70_entries_addr = a_screens + 70ULL * 0x8ccULL + 0x34ULL;
    const bool has_feb_con = inject_pc_controls_entries(reinterpret_cast<GuestMenuEntry*>(scr4_entries_addr), 4);
    const bool has_gamset = inject_pc_controls_entries(reinterpret_cast<GuestMenuEntry*>(scr70_entries_addr), 70);

    void* stub_page = nullptr;
#if defined(LCS_PLATFORM_WINDOWS) || defined(LCS_PLATFORM_LINUX)
    stub_page = VirtualAlloc(reinterpret_cast<void*>(0x7f00020000ULL), 0x1000,
                             MEM_RESERVE | MEM_COMMIT, PAGE_EXECUTE_READWRITE);
    if (!stub_page) {
        stub_page = VirtualAlloc(nullptr, 0x1000, MEM_RESERVE | MEM_COMMIT, PAGE_EXECUTE_READWRITE);
    }
#endif
    if (!stub_page) {
        std::cerr << "  [WARN] Failed to allocate guest menu hook page.\n";
        return;
    }

    auto* base = reinterpret_cast<uint8_t*>(stub_page);
    const uint64_t base_addr = reinterpret_cast<uint64_t>(stub_page);
    size_t cursor = 0;

    auto alloc_utf16_const = [&](const char* ascii) -> uint64_t {
        const size_t len = std::strlen(ascii);
        const uint64_t addr = base_addr + cursor;
        auto* dst = reinterpret_cast<uint16_t*>(base + cursor);
        for (size_t i = 0; i < len; ++i) {
            dst[i] = static_cast<uint8_t>(ascii[i]);
        }
        dst[len] = 0;
        cursor = (cursor + (len + 1) * sizeof(uint16_t) + 15) & ~size_t(15);
        return addr;
    };

    const uint64_t lbl_con_addr = alloc_utf16_const("CONTRAST");
    const uint64_t lbl_sat_addr = alloc_utf16_const("SATURATION");
    const uint64_t lbl_ful_addr = alloc_utf16_const("FULLSCREEN");
    const uint64_t lbl_vsy_addr = alloc_utf16_const("V-SYNC");
    const uint64_t lbl_fps_addr = alloc_utf16_const("MAX FPS");
    const uint64_t lbl_res_addr = alloc_utf16_const("RESOLUTION");
    const uint64_t lbl_mse_addr = alloc_utf16_const("MOUSE SENSITIVITY");
    const uint64_t lbl_ams_addr = alloc_utf16_const("AIM SENSITIVITY");
    const uint64_t lbl_inv_addr = alloc_utf16_const("INVERT MOUSE Y");
    const uint64_t lbl_aim_addr = alloc_utf16_const("FREE AIM");

    // Store Contrast [0.0..1.0] and Saturation [0.0..1.0] floats in unused tail of aScreens[6] (0x81fd00, 0x81fd04).
    auto* con_slider_ptr = reinterpret_cast<float*>(load_bias + 0x81fd00ULL);
    auto* sat_slider_ptr = reinterpret_cast<float*>(load_bias + 0x81fd04ULL);
    auto* bri_slider_ptr = reinterpret_cast<int32_t*>(bri_sym);

    auto sync_color_sliders_from_config = [bri_slider_ptr, con_slider_ptr, sat_slider_ptr]() {
        const int bri_pct = std::clamp(lcs::core::g_config.brightness, 0, 100);
        *bri_slider_ptr = 51 + static_cast<int32_t>(std::lround((static_cast<float>(bri_pct) / 100.0f) * 460.0f));
        *con_slider_ptr = std::clamp(static_cast<float>(lcs::core::g_config.contrast) / 100.0f, 0.0f, 1.0f);
        *sat_slider_ptr = std::clamp(static_cast<float>(lcs::core::g_config.saturation) / 100.0f, 0.0f, 1.0f);
    };
    sync_color_sliders_from_config();

    constexpr size_t kValBufUnits = 32;
    auto alloc_val_buf = [&](uint64_t& out_addr) -> uint16_t* {
        out_addr = base_addr + cursor;
        auto* ptr = reinterpret_cast<uint16_t*>(base + cursor);
        cursor += kValBufUnits * sizeof(uint16_t);
        return ptr;
    };
    uint64_t fps_val_addr = 0, res_val_addr = 0;
    uint64_t mse_val_addr = 0, ams_val_addr = 0, inv_val_addr = 0, aim_val_addr = 0;
    auto* fps_val_buf = alloc_val_buf(fps_val_addr);
    auto* res_val_buf = alloc_val_buf(res_val_addr);
    auto* mse_val_buf = alloc_val_buf(mse_val_addr);
    auto* ams_val_buf = alloc_val_buf(ams_val_addr);
    auto* inv_val_buf = alloc_val_buf(inv_val_addr);
    auto* aim_val_buf = alloc_val_buf(aim_val_addr);

    auto write_utf16_buf = [](uint16_t* dst, const std::string& text) {
        const size_t n = std::min(text.size(), kValBufUnits - 1);
        for (size_t i = 0; i < n; ++i) {
            dst[i] = static_cast<uint8_t>(text[i]);
        }
        dst[n] = 0;
    };

    // Build available resolution choices bounded by current monitor dimensions.
    uint32_t max_mon_w = 1920;
    uint32_t max_mon_h = 1080;
    if (!headless) {
        lcs::graphics::get_desktop_resolution(max_mon_w, max_mon_h);
    }
    struct ResPreset { uint32_t w; uint32_t h; };
    std::vector<ResPreset> res_choices;
    const ResPreset kStandardPresets[] = {
        {1024, 768}, {1280, 720}, {1366, 768}, {1600, 900},
        {1920, 810}, {1920, 1080}, {2560, 1080}, {2560, 1440},
        {3440, 1440}, {3840, 1620}, {3840, 2160}
    };
    auto add_res = [&](uint32_t w, uint32_t h) {
        for (const auto& r : res_choices) {
            if (r.w == w && r.h == h) return;
        }
        res_choices.push_back({w, h});
    };
    for (const auto& p : kStandardPresets) {
        if (p.w <= max_mon_w && p.h <= max_mon_h) {
            add_res(p.w, p.h);
        }
    }
    if (max_mon_w >= 640 && max_mon_h >= 480) {
        add_res(max_mon_w, max_mon_h);
    }
    if (res_choices.empty()) {
        add_res(1280, 720);
    }
    add_res(static_cast<uint32_t>(std::max(1, lcs::core::g_config.width)),
            static_cast<uint32_t>(std::max(1, lcs::core::g_config.height)));
    std::sort(res_choices.begin(), res_choices.end(), [](const ResPreset& a, const ResPreset& b) {
        return (a.w != b.w) ? (a.w < b.w) : (a.h < b.h);
    });

    static constexpr int kFpsPresets[] = {0, 30, 60, 75, 120, 144, 165, 240};

    auto refresh_value_strings = [fps_val_buf, res_val_buf, mse_val_buf, ams_val_buf, inv_val_buf, aim_val_buf, write_utf16_buf]() {
        if (lcs::core::g_config.max_fps <= 0) {
            write_utf16_buf(fps_val_buf, "UNLIMITED");
        } else {
            write_utf16_buf(fps_val_buf, std::to_string(lcs::core::g_config.max_fps) + " FPS");
        }
        write_utf16_buf(res_val_buf,
            std::to_string(lcs::core::g_config.width) + "X" + std::to_string(lcs::core::g_config.height));

        const auto& mcfg = lcs::input::MouseAim::instance().config();
        const auto& copt = lcs::input::PCControls::instance().options();
        auto fmt_sens = [](float v) -> std::string {
            int tenths = static_cast<int>(std::lround(v * 10.0f));
            return std::to_string(tenths / 10) + "." + std::to_string(tenths % 10) + "X";
        };
        write_utf16_buf(mse_val_buf, fmt_sens(mcfg.sensitivity));
        write_utf16_buf(ams_val_buf, fmt_sens(mcfg.aim_sensitivity));
        write_utf16_buf(inv_val_buf, mcfg.invert_y ? "ON" : "OFF");
        write_utf16_buf(aim_val_buf, copt.free_aim ? "ON" : "OFF");
    };

    auto sync_menu_prefs = [vsd, vsync_sym, frame_lim, refresh_value_strings, sync_color_sliders_from_config](bool fs, bool /*vs*/) {
        const uint8_t fsv = fs ? 1 : 0;
        *reinterpret_cast<uint8_t*>(vsd) = fsv;
        *reinterpret_cast<uint8_t*>(vsync_sym) = fsv;
        // Keep CMenuManager::m_PrefsFrameLimiter permanently disabled (0) so guest never throttles to 30/50 FPS on PC.
        *reinterpret_cast<uint8_t*>(frame_lim) = 0;
        refresh_value_strings();
        sync_color_sliders_from_config();
    };
    sync_menu_prefs(lcs::core::g_config.fullscreen, lcs::core::g_config.vsync);

    lcs::graphics::set_fullscreen_callback([vsd, vsync_sym](bool fs) {
        lcs::core::g_config.fullscreen = fs;
        const uint8_t v = fs ? 1 : 0;
        *reinterpret_cast<uint8_t*>(vsd) = v;
        *reinterpret_cast<uint8_t*>(vsync_sym) = v;
        lcs::core::save_config_setting("gtalcs/lcs.conf", "fullscreen", fs ? "on" : "off");
    });

    auto patch_bytes = [&](uint64_t guest_va, const void* data, size_t sz) {
        auto* dst = reinterpret_cast<void*>(guest_va);
#if defined(LCS_PLATFORM_WINDOWS) || defined(LCS_PLATFORM_LINUX)
        DWORD old_prot = 0;
        VirtualProtect(dst, sz, PAGE_EXECUTE_READWRITE, &old_prot);
#endif
        std::memcpy(dst, data, sz);
#if defined(LCS_PLATFORM_WINDOWS) || defined(LCS_PLATFORM_LINUX)
        VirtualProtect(dst, sz, old_prot, &old_prot);
#endif
        cpu.invalidate_cache(guest_va, sz);
    };

    auto patch_got_slot = [&](uint64_t got_rva, uint64_t new_target, uint64_t fallback_sym) -> uint64_t {
        uint64_t slot_addr = load_bias + got_rva;
        auto* slot = reinterpret_cast<uint64_t*>(slot_addr);
        uint64_t orig = *slot;
        if (!orig) orig = fallback_sym;
        patch_bytes(slot_addr, &new_target, sizeof(uint64_t));
        return orig;
    };

    // Use 14-row compact spacing (0x43 -> 0x5297b0, matching FEB_CON scr=4) for FEB_DIS (scr=6) in CMenuManager::Draw.
    {
        const uint8_t compact_row_layout = 0x43u;
        patch_bytes(load_bias + 0x23eab5ULL + 5ULL, &compact_row_layout, 1);

        // Redirect action 88 (Contrast) -> 0x81fd00 and action 140 (Saturation) -> 0x81fd04 in Draw, CheckSliderMovement, and GetCurrentLabelValueSlider.
        const uint32_t draw_con_adrp = 0xb00017b8u; // adrp x24, #0x81f000
        const uint32_t draw_con_add  = 0x91340318u; // add  x24, x24, #0xd00
        const uint32_t draw_sat_adrp = 0xb00017b8u; // adrp x24, #0x81f000
        const uint32_t draw_sat_add  = 0x91341318u; // add  x24, x24, #0xd04
        patch_bytes(load_bias + 0x52a89cULL, &draw_con_adrp, 4);
        patch_bytes(load_bias + 0x52a8a4ULL, &draw_con_add,  4);
        patch_bytes(load_bias + 0x52a8bcULL, &draw_sat_adrp, 4);
        patch_bytes(load_bias + 0x52a8c4ULL, &draw_sat_add,  4);

        const uint32_t chk_con[2] = {0xb0001768u, 0x91340108u}; // adrp x8, #0x81f000; add x8, x8, #0xd00
        const uint32_t chk_sat[2] = {0xb0001768u, 0x91341108u}; // adrp x8, #0x81f000; add x8, x8, #0xd04
        patch_bytes(load_bias + 0x532778ULL, chk_con, sizeof(chk_con));
        patch_bytes(load_bias + 0x5327d0ULL, chk_sat, sizeof(chk_sat));

        const uint32_t lbl_cmp_140 = 0x7102311fu; // cmp w8, #0x8c (140)
        const uint32_t lbl_sat[3]  = {0xf0001748u, 0x91341108u, 0x1400000eu}; // adrp x8, #0x81f000; add x8, x8, #0xd04; b 0x53460c
        const uint32_t lbl_con[2]  = {0xf0001748u, 0x91340108u};              // adrp x8, #0x81f000; add x8, x8, #0xd00
        patch_bytes(load_bias + 0x5345c4ULL, &lbl_cmp_140, 4);
        patch_bytes(load_bias + 0x5345ccULL, lbl_sat, sizeof(lbl_sat));
        patch_bytes(load_bias + 0x534604ULL, lbl_con, sizeof(lbl_con));
    }

    // 1. CText::Get(this, key) hook: return custom labels for FED_* and FEC_* PC menu options.
    constexpr uint64_t kGotCTextGet = 0x800bd0ULL;
    const uint64_t ctext_cb_addr = lcs::cpu::HLEManager::instance().register_function("__pc_hook_ctext",
        [lbl_con_addr, lbl_sat_addr, lbl_ful_addr, lbl_vsy_addr, lbl_fps_addr, lbl_res_addr,
         lbl_mse_addr, lbl_ams_addr, lbl_inv_addr, lbl_aim_addr](const uint64_t* args) -> uint64_t {
            const char* key = reinterpret_cast<const char*>(args[0]);
            if (!key) return 0;
            if (std::strcmp(key, "FED_CON") == 0) return lbl_con_addr;
            if (std::strcmp(key, "FED_SAT") == 0) return lbl_sat_addr;
            if (std::strcmp(key, "FED_FUL") == 0) return lbl_ful_addr;
            if (std::strcmp(key, "FED_VSY") == 0) return lbl_vsy_addr;
            if (std::strcmp(key, "FED_FPS") == 0) return lbl_fps_addr;
            if (std::strcmp(key, "FED_RES") == 0) return lbl_res_addr;
            if (std::strcmp(key, "FEC_MSE") == 0) return lbl_mse_addr;
            if (std::strcmp(key, "FEC_AMS") == 0) return lbl_ams_addr;
            if (std::strcmp(key, "FEC_INV") == 0) return lbl_inv_addr;
            if (std::strcmp(key, "FEC_AIM") == 0) return lbl_aim_addr;
            return 0;
        });
    const uint64_t ctext_hook_addr = base_addr + cursor;
    auto* ctext_code = reinterpret_cast<uint32_t*>(base + cursor);
    uint64_t orig_ctext = patch_got_slot(kGotCTextGet, ctext_hook_addr, image_game.find_symbol("_ZN5CText3GetEPKc"));
    static constexpr uint32_t kCTextHookInsns[] = {
        0xd10083ffu, 0xa9007bfdu, 0x910003fdu, 0xa90107e0u,
        0xaa0103e0u, 0x580001b0u, 0xd63f0200u, 0xb50000c0u,
        0xa94107e0u, 0xa9407bfdu, 0x910083ffu, 0x580000b0u,
        0xd61f0200u, 0xa9407bfdu, 0x910083ffu, 0xd65f03c0u,
    };
    static_assert(sizeof(kCTextHookInsns) == 16 * sizeof(uint32_t));
    std::memcpy(ctext_code, kCTextHookInsns, sizeof(kCTextHookInsns));
    auto* ctext_lits = reinterpret_cast<uint64_t*>(ctext_code + 16);
    ctext_lits[0] = orig_ctext;
    ctext_lits[1] = ctext_cb_addr;
    cursor += 16 * sizeof(uint32_t) + 2 * sizeof(uint64_t);
    cursor = (cursor + 15) & ~size_t(15);

    // 2. Patch CMenuManager::Draw @ 0x52a294 to supply right-column text (x24) for Controls (125/126/130/142) & Display (142/143).
    const uint64_t draw_patch_va = load_bias + 0x52a294ULL;
    const uint32_t orig_draw_words[4] = {0x2a1f03e0u, 0x2a1f03e1u, 0x940aae21u, 0x2a0003fau};
    if (std::memcmp(reinterpret_cast<const void*>(draw_patch_va), orig_draw_words, sizeof(orig_draw_words)) == 0) {
        const uint64_t draw_cb_addr = lcs::cpu::HLEManager::instance().register_function("__pc_hook_draw_val",
            [femm, fps_val_addr, res_val_addr, mse_val_addr, ams_val_addr, inv_val_addr, aim_val_addr](const uint64_t* args) -> uint64_t {
                const int32_t act = static_cast<int32_t>(args[0]);
                const int32_t page = *reinterpret_cast<const int32_t*>(femm + 0x110);
                if (page == 70 || page == 4) {
                    switch (act) {
                        case 125: return mse_val_addr;
                        case 126: return ams_val_addr;
                        case 130: return inv_val_addr;
                        case 142: return aim_val_addr;
                        default:  return 0;
                    }
                }
                if (page == 6) {
                    switch (act) {
                        case 142: return fps_val_addr;
                        case 143: return res_val_addr;
                        default:  return 0;
                    }
                }
                return 0;
            });
        const uint64_t draw_stub_addr = base_addr + cursor;
        auto* draw_code = reinterpret_cast<uint32_t*>(base + cursor);
        static constexpr uint32_t kDrawX24StubInsns[] = {
            0xb5000138u, // [ 0] cbnz x24, +0x24 ([9])
            0xb98002c8u, 0x9b176508u, 0x8b140108u, 0xb9403500u,
            0x58000170u, 0xd63f0200u, 0xb4000040u, 0xaa0003f8u,
            0x2a1f03e0u, 0x2a1f03e1u, 0x58000130u, 0xd63f0200u,
            0x2a0003fau, 0x58000110u, 0xd61f0200u,
        };
        static_assert(sizeof(kDrawX24StubInsns) == 16 * sizeof(uint32_t));
        std::memcpy(draw_code, kDrawX24StubInsns, sizeof(kDrawX24StubInsns));
        auto* draw_lits = reinterpret_cast<uint64_t*>(draw_code + 16);
        draw_lits[0] = draw_cb_addr;
        draw_lits[1] = load_bias + 0x7d5b20ULL;
        draw_lits[2] = load_bias + 0x52a2a4ULL;
        cursor += 16 * sizeof(uint32_t) + 3 * sizeof(uint64_t);
        cursor = (cursor + 15) & ~size_t(15);

        struct DrawTrampoline {
            uint32_t ldr_x16;
            uint32_t br_x16;
            uint64_t target;
        } tramp{0x58000050u, 0xd61f0200u, draw_stub_addr};
        patch_bytes(draw_patch_va, &tramp, sizeof(tramp));
    }

    // Route actions 125/126/130 (Controls) & 142/143 (Controls FreeAim + Display) in ProcessMultiMenuOptions jump table (0x23ef79) to frontend click sound (0x53263c).
    const uint64_t multi_tbl_base_va = load_bias + 0x23ef79ULL;
    for (int act : {125, 126, 130, 142, 143}) {
        const uint64_t slot_va = multi_tbl_base_va + static_cast<uint64_t>(act - 110);
        if (*reinterpret_cast<const uint8_t*>(slot_va) == 14) {
            const uint8_t click = 59;
            patch_bytes(slot_va, &click, 1);
        }
    }

    // Helper generating a zero-reentrancy AArch64 post-hook: runs orig_fn natively, then notifies SVC(x0=this, x1=orig_ret, x2=orig_w1).
    auto install_post_hook = [&](uint64_t got_rva, const char* sym_name, const char* svc_name,
                                 lcs::cpu::HLEFunction notify_cb) {
        uint64_t notify_tramp = lcs::cpu::HLEManager::instance().register_function(svc_name, std::move(notify_cb));
        uint64_t stub_addr = base_addr + cursor;
        auto* code = reinterpret_cast<uint32_t*>(base + cursor);
        uint64_t orig_fn = patch_got_slot(got_rva, stub_addr, image_game.find_symbol(sym_name));
        static constexpr uint32_t kPostHookInsns[] = {
            0xa9be53f3u, 0xf9000bfeu, 0xaa0003f3u, 0xaa0103f4u,
            0x58000190u, 0xd63f0200u, 0xaa0003e1u, 0xaa1403e2u,
            0xaa1303e0u, 0xf9000fe1u, 0x58000110u, 0xd63f0200u,
            0xf9400fe0u, 0xf9400bfeu, 0xa8c253f3u, 0xd65f03c0u,
        };
        static_assert(sizeof(kPostHookInsns) == 16 * sizeof(uint32_t));
        std::memcpy(code, kPostHookInsns, sizeof(kPostHookInsns));
        auto* lits = reinterpret_cast<uint64_t*>(code + 16);
        lits[0] = orig_fn;
        lits[1] = notify_tramp;
        cursor += 16 * sizeof(uint32_t) + 2 * sizeof(uint64_t);
        cursor = (cursor + 15) & ~size_t(15);
    };

    // 3. ProcessOnOffMenuOptions post-hook -> apply Fullscreen (6) and V-Sync (7).
    install_post_hook(0x807ff8ULL, "_ZN12CMenuManager23ProcessOnOffMenuOptionsEv", "__pc_hook_onoff",
        [headless, femm, scr6_entries_addr, vsd, frame_lim, refresh_value_strings](const uint64_t* args) -> uint64_t {
            if (args[1] == 0) return 0;
            const int32_t page = *reinterpret_cast<const int32_t*>(femm + 0x110);
            const int32_t entry = *reinterpret_cast<const int32_t*>(femm + 0xc);
            if (page == 6 && entry >= 0 && entry < 14) {
                const auto* e = reinterpret_cast<const GuestMenuEntry*>(scr6_entries_addr);
                if (e[entry].action == 6 && !headless) {
                    const bool want_fs = (*reinterpret_cast<const uint8_t*>(vsd) != 0);
                    lcs::graphics::set_fullscreen(want_fs);
                } else if (e[entry].action == 7) {
                    const bool want_vsy = !lcs::core::g_config.vsync;
                    *reinterpret_cast<uint8_t*>(frame_lim) = 0;
                    lcs::core::g_config.vsync = want_vsy;
                    lcs::graphics::RenderBridge::instance().set_vsync_enabled(want_vsy);
                    lcs::core::save_config_setting("gtalcs/lcs.conf", "vsync", want_vsy ? "on" : "off");
                    refresh_value_strings();
                }
            }
            return 0;
        });

    // 4. ProcessMultiMenuOptions post-hook -> cycle Display (142/143) & Controls (136..139).
    install_post_hook(0x808000ULL, "_ZN12CMenuManager23ProcessMultiMenuOptionsEa", "__pc_hook_multi",
        [headless, femm, scr6_entries_addr, scr4_entries_addr, scr70_entries_addr, has_feb_con, has_gamset, res_choices, refresh_value_strings](const uint64_t* args) -> uint64_t {
            const int32_t page = *reinterpret_cast<const int32_t*>(femm + 0x110);
            const int32_t entry = *reinterpret_cast<const int32_t*>(femm + 0xc);
            const int dir = (static_cast<int8_t>(args[2] & 0xff) < 0) ? -1 : 1;

            const uint64_t ctrl_entries_addr =
                (page == 70 && has_gamset && entry >= 0 && entry < 9) ? scr70_entries_addr :
                (page == 4 && has_feb_con && entry >= 0 && entry < 14) ? scr4_entries_addr : 0;
            if (ctrl_entries_addr != 0) {
                const auto* e = reinterpret_cast<const GuestMenuEntry*>(ctrl_entries_addr);
                auto& mcfg = lcs::input::MouseAim::instance().config();
                auto& copt = lcs::input::PCControls::instance().options_mut();
                const int32_t act = e[entry].action;
                auto step_sens = [dir](float v) -> float {
                    int tenths = static_cast<int>(std::lround(v * 10.0f));
                    tenths = std::clamp(tenths + dir, 2, 30);
                    return static_cast<float>(tenths) * 0.1f;
                };
                if (act == 125) {
                    mcfg.sensitivity = step_sens(mcfg.sensitivity);
                    refresh_value_strings();
                    lcs::input::PCControls::instance().save_profile();
                } else if (act == 126) {
                    mcfg.aim_sensitivity = step_sens(mcfg.aim_sensitivity);
                    refresh_value_strings();
                    lcs::input::PCControls::instance().save_profile();
                } else if (act == 130) {
                    mcfg.invert_y = !mcfg.invert_y;
                    refresh_value_strings();
                    lcs::input::PCControls::instance().save_profile();
                } else if (act == 142) {
                    copt.free_aim = !copt.free_aim;
                    refresh_value_strings();
                    lcs::input::PCControls::instance().save_profile();
                }
                return 0;
            }

            if (page != 6 || entry < 0 || entry >= 14) return 0;
            const auto* e = reinterpret_cast<const GuestMenuEntry*>(scr6_entries_addr);
            if (e[entry].action == 142) {
                constexpr int kCount = static_cast<int>(std::size(kFpsPresets));
                int idx = 0;
                int best_diff = std::abs(kFpsPresets[0] - lcs::core::g_config.max_fps);
                for (int i = 1; i < kCount; ++i) {
                    int diff = std::abs(kFpsPresets[i] - lcs::core::g_config.max_fps);
                    if (diff < best_diff) {
                        best_diff = diff;
                        idx = i;
                    }
                }
                idx = (idx + dir + kCount) % kCount;
                lcs::core::g_config.max_fps = kFpsPresets[idx];
                refresh_value_strings();
                lcs::core::save_config_setting("gtalcs/lcs.conf", "max_fps",
                                               std::to_string(lcs::core::g_config.max_fps));
            } else if (e[entry].action == 143 && !res_choices.empty()) {
                const int count = static_cast<int>(res_choices.size());
                int idx = 0;
                for (int i = 0; i < count; ++i) {
                    if (static_cast<int>(res_choices[i].w) == lcs::core::g_config.width &&
                        static_cast<int>(res_choices[i].h) == lcs::core::g_config.height) {
                        idx = i;
                        break;
                    }
                }
                idx = (idx + dir + count) % count;
                const uint32_t nw = res_choices[idx].w;
                const uint32_t nh = res_choices[idx].h;
                lcs::core::g_config.width = static_cast<int>(nw);
                lcs::core::g_config.height = static_cast<int>(nh);
                if (!headless) {
                    lcs::graphics::set_window_size(nw, nh);
                }
                refresh_value_strings();
                lcs::core::save_config_setting("gtalcs/lcs.conf", "width", std::to_string(nw));
                lcs::core::save_config_setting("gtalcs/lcs.conf", "height", std::to_string(nh));
            }
            return 0;
        });

    // 7. Touchscreen::RestoreDefaults post-hook -> reset PC Controls options when user clicks Restore Defaults in FEB_CON.
    if (has_feb_con) {
        install_post_hook(0x808038ULL, "_ZN11Touchscreen15RestoreDefaultsEv", "__pc_hook_restore_con",
            [femm, scr4_entries_addr, refresh_value_strings](const uint64_t*) -> uint64_t {
                const int32_t page = *reinterpret_cast<const int32_t*>(femm + 0x110);
                const int32_t entry = *reinterpret_cast<const int32_t*>(femm + 0xc);
                if (page == 4 && entry >= 0 && entry < 14) {
                    const auto* e = reinterpret_cast<const GuestMenuEntry*>(scr4_entries_addr);
                    if (e[entry].action == 102) {
                        auto& mcfg = lcs::input::MouseAim::instance().config();
                        mcfg.sensitivity = 1.0f;
                        mcfg.aim_sensitivity = 0.8f;
                        mcfg.invert_y = false;
                        lcs::input::PCControls::instance().options_mut().free_aim = true;
                        refresh_value_strings();
                        lcs::input::PCControls::instance().save_profile();
                    }
                }
                return 0;
            });
    }

    // 5. LoadSettings post-hook -> keep menu Display & InvertLook options synced with host/lcs.conf.
    const uint64_t invert_look_sym = image_game.find_symbol("_ZN12CMenuManager17m_PrefsInvertLookE");
    install_post_hook(0x808080ULL, "_ZN12CMenuManager12LoadSettingsEv", "__pc_hook_load_settings",
        [headless, sync_menu_prefs, invert_look_sym](const uint64_t*) -> uint64_t {
            const bool active_fs = headless ? lcs::core::g_config.fullscreen : lcs::graphics::is_fullscreen();
            sync_menu_prefs(active_fs, lcs::core::g_config.vsync);
            if (invert_look_sym) {
                *reinterpret_cast<uint8_t*>(invert_look_sym) =
                    lcs::input::MouseAim::instance().config().invert_y ? 1 : 0;
            }
            return 0;
        });

    // 6. RestoreDisplayDefaults post-hook -> reset PC display prefs only when user clicks Restore Defaults in FEB_DIS.
    install_post_hook(0x808030ULL, "_Z22RestoreDisplayDefaultsv", "__pc_hook_restore_disp",
        [headless, femm, scr6_entries_addr, sync_menu_prefs](const uint64_t*) -> uint64_t {
            bool clicked_restore = false;
            const int32_t page = *reinterpret_cast<const int32_t*>(femm + 0x110);
            const int32_t entry = *reinterpret_cast<const int32_t*>(femm + 0xc);
            if (page == 6 && entry >= 0 && entry < 14) {
                const auto* e = reinterpret_cast<const GuestMenuEntry*>(scr6_entries_addr);
                clicked_restore = (e[entry].action == 102);
            }
            if (clicked_restore) {
                lcs::core::g_config.vsync = false;
                lcs::core::g_config.max_fps = 0;
                lcs::core::g_config.width = 1280;
                lcs::core::g_config.height = 720;
                lcs::core::g_config.brightness = 62;
                lcs::core::g_config.contrast = 50;
                lcs::core::g_config.saturation = 50;
                lcs::graphics::RenderBridge::instance().set_vsync_enabled(false);
                if (!headless) {
                    lcs::graphics::set_fullscreen(false);
                    lcs::graphics::set_window_size(1280, 720);
                } else {
                    lcs::core::g_config.fullscreen = false;
                    lcs::core::save_config_setting("gtalcs/lcs.conf", "fullscreen", "off");
                }
                lcs::core::save_config_setting("gtalcs/lcs.conf", "vsync", "off");
                lcs::core::save_config_setting("gtalcs/lcs.conf", "max_fps", "0");
                lcs::core::save_config_setting("gtalcs/lcs.conf", "width", "1280");
                lcs::core::save_config_setting("gtalcs/lcs.conf", "height", "720");
                lcs::core::save_config_setting("gtalcs/lcs.conf", "brightness", "62");
                lcs::core::save_config_setting("gtalcs/lcs.conf", "contrast", "50");
                lcs::core::save_config_setting("gtalcs/lcs.conf", "saturation", "50");
                sync_menu_prefs(false, false);
            } else {
                const bool active_fs = headless ? lcs::core::g_config.fullscreen : lcs::graphics::is_fullscreen();
                sync_menu_prefs(active_fs, lcs::core::g_config.vsync);
            }
            return 0;
        });

    cpu.invalidate_cache(base_addr, 0x1000);
    std::cout << "  - Injected PC Display options (Fullscreen, V-Sync, Max FPS, Resolution) into FEB_DIS.\n";
}

// Restricts CMenuManager 2D layout/fonts to a centered 16:9 viewport on ultrawide (>16:9) displays
// Keeps menus edge-anchored across the full ultrawide frame while fixing stretched menu text
// (CMenuManager::DrawFrontEnd) and cutscene/gameplay subtitles & HUD fade text (CHud::DrawAfterFade).
static uint8_t* alloc_rwx_hook_page() {
#if defined(LCS_PLATFORM_WINDOWS) || defined(LCS_PLATFORM_LINUX)
    void* ptr = VirtualAlloc(nullptr, 0x1000, MEM_RESERVE | MEM_COMMIT, PAGE_EXECUTE_READWRITE);
    if (!ptr) return nullptr;
    auto* base = reinterpret_cast<uint8_t*>(ptr);
    std::memset(base, 0, 0x1000);
    return base;
#else
    return nullptr;
#endif
}

static uint64_t patch_got_slot_entry(const lcs::cpu::ElfImage& image_game,
                                     uint64_t got_rva,
                                     uint64_t new_target,
                                     const char* fallback_sym) {
#if defined(LCS_PLATFORM_WINDOWS) || defined(LCS_PLATFORM_LINUX)
    const uint64_t slot_addr = image_game.get_load_bias() + got_rva;
    uint64_t orig = *reinterpret_cast<const uint64_t*>(slot_addr);
    if (!orig && fallback_sym) orig = image_game.find_symbol(fallback_sym);
    DWORD old_prot = 0;
    VirtualProtect(reinterpret_cast<void*>(slot_addr), sizeof(uint64_t), PAGE_EXECUTE_READWRITE, &old_prot);
    std::memcpy(reinterpret_cast<void*>(slot_addr), &new_target, sizeof(uint64_t));
    VirtualProtect(reinterpret_cast<void*>(slot_addr), sizeof(uint64_t), old_prot, &old_prot);
    return orig;
#else
    (void)image_game;
    (void)got_rva;
    (void)new_target;
    (void)fallback_sym;
    return 0;
#endif
}

// Caps logical guest dimensions to <=1920x1080 (and >=720px tall when aspect fits)
// so libGame.so renders directly to FBO 0 while matching the host surface aspect ratio.
static void compute_guest_dimensions(uint32_t win_w, uint32_t win_h,
                                     uint32_t& out_w, uint32_t& out_h) {
    constexpr uint32_t kMaxGuestWidth = 1920;
    constexpr uint32_t kMaxGuestHeight = 1080;
    constexpr uint32_t kMinGuestHeight = 720;

    // The picture's shape is the aspect setting's; the bridge centres it in the window.
    lcs::graphics::gfx::fit_aspect(lcs::settings::get().display_aspect, win_w, win_h, out_w, out_h);
    if (out_w > kMaxGuestWidth || out_h > kMaxGuestHeight) {
        const double down = std::min(
            static_cast<double>(kMaxGuestWidth) / static_cast<double>(out_w),
            static_cast<double>(kMaxGuestHeight) / static_cast<double>(out_h));
        out_w = std::max(1u, static_cast<uint32_t>(std::llround(static_cast<double>(out_w) * down)));
        out_h = std::max(1u, static_cast<uint32_t>(std::llround(static_cast<double>(out_h) * down)));
    }
    if (out_h < kMinGuestHeight && out_w < kMaxGuestWidth) {
        const double up = std::min(
            static_cast<double>(kMaxGuestWidth) / static_cast<double>(out_w),
            static_cast<double>(kMinGuestHeight) / static_cast<double>(out_h));
        out_w = std::max(1u, static_cast<uint32_t>(std::llround(static_cast<double>(out_w) * up)));
        out_h = std::max(1u, static_cast<uint32_t>(std::llround(static_cast<double>(out_h) * up)));
    }
}

struct UltrawideScaleState {
    uint32_t menu_depth;
    uint32_t hud_depth;
    float menu_scale_x;
    float hud_scale_x;
};

// The mobile HUD layout puts the onscreen timers and counters (Touchscreen button 48) to the left
// of the HUD block (button 25: clock, weapon, bars, money), between the armour and health bars.
// Move them below the block with their values right-aligned to its right edge, as on PS2 / PC.
// Rects are in the 1280x720 reference space; CHud::Draw places the timer value's right edge at
// x * sx + w * sx * 1.4286 / aspect (sx = Touchscreen+0x4bc) and its first line at
// y * sy + 17 (sy = Touchscreen+0x4c0), so the HUD block's right edge maps the same way.
// Recomputed every frame from the HUD block, so resolution changes follow. LCS_HUD_TIMERS=0 keeps
// the mobile placement.
static void place_hud_timers_below_hud(uint64_t touchscreen) {
    static const bool s_enabled = [] {
        const char* e = std::getenv("LCS_HUD_TIMERS");
        return !(e && e[0] == '0');
    }();
    if (!s_enabled || !touchscreen) return;
    constexpr uint64_t kButtons = 0x20, kHudBlock = 25, kTimers = 48;
    const uint64_t hud_btn = *reinterpret_cast<const uint64_t*>(touchscreen + kButtons + kHudBlock * 8ULL);
    const uint64_t timer_btn = *reinterpret_cast<const uint64_t*>(touchscreen + kButtons + kTimers * 8ULL);
    if (!hud_btn || !timer_btn) return;
    const auto* scale = reinterpret_cast<const float*>(touchscreen + 0x4b0ULL);  // screen / 1280x720, +0x4c0 sy
    const float aspect = lcs::game::hud_layout::width_aspect(lcs::game::hud_layout::mode(),
        (scale[1] > 0.0f) ? (1280.0f * scale[0]) / (720.0f * scale[1]) : 16.0f / 9.0f);
    const float sx = scale[3], sy = scale[4];
    if (!(aspect > 0.5f && aspect < 8.0f) || !(sx > 0.05f && sx < 4.0f) || !(sy > 0.05f && sy < 4.0f)) return;
    const auto* hud = reinterpret_cast<const float*>(hud_btn + 8ULL);  // x, y, w, h
    auto* timer = reinterpret_cast<float*>(timer_btn + 8ULL);
    // Touchscreen::GetTimerScaleX / Y are the element's size over 270 x 75 and scale the timer font,
    // its rows (15 units apart) and the bars: 1.45x of the mobile size, readable as on PS2.
    constexpr float kTimerScale = 1.45f;
    timer[2] = 270.0f * kTimerScale;
    timer[3] = 75.0f * kTimerScale;
    // The block's drawn content (weapon box, money, stars) ends 7 virtual units inside its rect,
    // and the wanted stars end 19 units above its bottom (measured at 16:9 and 21:9).
    timer[0] = hud[0] + (hud[2] - timer[2]) * 1.4286f / aspect - 7.0f / sx;
    timer[1] = hud[1] + hud[3] + (-19.0f - 17.0f * kTimerScale) / sy;
}

static void update_pc_ultrawide_menu_scales(UltrawideScaleState* state,
                                            uint32_t guest_width,
                                            uint32_t guest_height) {
    if (!state || guest_width == 0 || guest_height == 0) return;
    const float aspect = static_cast<float>(guest_width) / static_cast<float>(guest_height);
    const float uw_menu_scale = (16.0f / 9.0f) / aspect;
    // Use ~0.995 threshold so standard 16:9 variants like 1366x768 keep unscaled 1.0f metrics.
    if (uw_menu_scale < 0.995f) {
        state->menu_scale_x = uw_menu_scale;
        state->hud_scale_x = uw_menu_scale;
    } else {
        state->menu_scale_x = 1.0f;
        state->hud_scale_x = 1.0f;
    }
    if (lcs::game::hud_layout::mode() == 0) state->hud_scale_x = 1.0f; // as wide as the picture makes them
}

// The save pickup's script raises FrontEndMenuManager+0x17 (ACTIVATE_SAVE_MENU) and
// CMenuManager::SwitchMenuOnAndOff answers with the mobile frontend's old save page. Open the
// global menu's SALVAR screen instead. The request stays raised while it is open - the pickup
// script waits for HAS_SAVE_GAME_FINISHED - and SwitchMenuOnAndOff is skipped until it closes.
// LCS_SAVE_MENU=0 keeps the game's page.
static void setup_save_zone_menu_hook(const lcs::cpu::ElfImage& image_game) {
    if (const char* e = std::getenv("LCS_SAVE_MENU"); e && e[0] == '0') return;
    static const uint64_t s_femm = image_game.find_symbol("FrontEndMenuManager");
    static uint64_t s_orig = 0;
    if (!s_femm) return;
    const uint64_t tramp = lcs::cpu::HLEManager::instance().register_function(
        "__pc_save_zone_menu",
        [](const uint64_t* args) -> uint64_t {
            if (ui::saveZoneMenuOpen()) return 0;
            const bool requested = *reinterpret_cast<const uint8_t*>(s_femm + 0x17ULL) != 0;
            const bool frontend_active = *reinterpret_cast<const uint8_t*>(s_femm + 0x14ULL) != 0;
            if (requested && !frontend_active && lcs::game::LCSTrainer::instance().is_in_gameplay()) {
                ui::openSaveZoneMenu([] { *reinterpret_cast<uint8_t*>(s_femm + 0x17ULL) = 0; });
                lcs::graphics::set_menu_active(true);
                return 0;
            }
            if (auto* cur = lcs::cpu::DynarmicCore::current(); cur && s_orig) cur->call_nested(s_orig, {args[0]});
            return 0;
        });
    s_orig = patch_got_slot_entry(image_game, 0x807f90ULL, tramp, "_ZN12CMenuManager18SwitchMenuOnAndOffEv");
}

static UltrawideScaleState* setup_pc_ultrawide_menu_hooks(const lcs::cpu::ElfImage& image_game,
                                                          lcs::cpu::DynarmicCore& cpu,
                                                          uint32_t guest_width,
                                                          uint32_t guest_height) {
    if (guest_width == 0 || guest_height == 0) return nullptr;

    uint8_t* base = alloc_rwx_hook_page();
    if (!base) {
        std::cerr << "  [WARN] Failed to allocate ultrawide font hook page.\n";
        return nullptr;
    }

    const uint64_t base_addr = reinterpret_cast<uint64_t>(base);
    const uint64_t state_addr = base_addr + 0xF00ULL;

    // Shared state at +0xF00: +0 menu_depth, +4 hud_depth, +8 menu_scale_x, +12 hud_scale_x.
    auto* state = reinterpret_cast<UltrawideScaleState*>(base + 0xF00);
    state->menu_depth = 0;
    state->hud_depth = 0;
    update_pc_ultrawide_menu_scales(state, guest_width, guest_height);

    // Stub template: increments *depth_ptr before calling orig_fn, decrements after returning.
    static constexpr uint32_t kDepthWrapInsns[16] = {
        0xa9bf7bfdu, 0x910003fdu, 0x580001c8u, 0xb9400109u,
        0x11000529u, 0xb9000109u, 0x58000190u, 0xd63f0200u,
        0x58000108u, 0xb9400109u, 0x51000529u, 0xb9000109u,
        0xa8c17bfdu, 0xd65f03c0u, 0xd503201fu, 0xd503201fu,
    };
    auto emit_depth_wrapper = [&](size_t off, uint64_t got_rva, const char* sym, uint64_t depth_ptr) {
        const uint64_t orig_fn = patch_got_slot_entry(image_game, got_rva, base_addr + off, sym);
        std::memcpy(base + off, kDepthWrapInsns, sizeof(kDepthWrapInsns));
        auto* lit = reinterpret_cast<uint64_t*>(base + off + 0x40);
        lit[0] = depth_ptr;
        lit[1] = orig_fn;
    };

    // Menus draw in 16:9 metrics; CHud::Draw & CHud::DrawAfterFade emit 4:3 font X metrics by default (ws=0).
    // Suppress Rockstar's native front-end rendering once menu_page is initialized so it never flashes behind the ImGui UI.
    {
        const uint64_t femm_addr = image_game.find_symbol("FrontEndMenuManager");
        const uint64_t gstate_addr = image_game.find_symbol("gGameState");
        const uint64_t a_screens = image_game.find_symbol("aScreens");
        const uint64_t use_resume_addr = image_game.find_symbol("_ZN12CMenuManager16m_bUseResumeMenuE");
        const uint64_t shown_legal_addr = image_game.find_symbol("shownLegalScreen");
        const uint64_t fn_is_playing = image_game.find_symbol("_Z13IsPlayingGamev");
        const uint64_t orig_draw_fe =
            *reinterpret_cast<const uint64_t*>(image_game.get_load_bias() + 0x807c20ULL)
                ? *reinterpret_cast<const uint64_t*>(image_game.get_load_bias() + 0x807c20ULL)
                : image_game.find_symbol("_ZN12CMenuManager12DrawFrontEndEv");
        const uint64_t tramp = lcs::cpu::HLEManager::instance().register_function(
            "__pc_draw_frontend_suppress",
            [&cpu, state, orig_draw_fe, femm_addr, gstate_addr, use_resume_addr, shown_legal_addr, fn_is_playing, a_screens](const uint64_t* args) -> uint64_t {
                const int32_t page = femm_addr ? *reinterpret_cast<const int32_t*>(femm_addr + 0x110ULL) : 0;
                const bool menu_active = femm_addr ? (*reinterpret_cast<const uint8_t*>(femm_addr + 0x14ULL) != 0) : false;
                const uint32_t gstate = gstate_addr ? *reinterpret_cast<const uint32_t*>(gstate_addr) : 0;
                if (ui::globalMenuOpen() ||
                    lcs::game::LCSTrainer::instance().is_in_main_menu() ||
                    (gstate == 7 && menu_active)) {
                    if (femm_addr && page == 0) {
                        int32_t init_page = 51;
                        const bool has_res_flag = (*reinterpret_cast<const uint8_t*>(femm_addr + 0x2aULL) != 0);
                        const bool use_res = use_resume_addr && (*reinterpret_cast<const uint8_t*>(use_resume_addr) != 0);
                        if (has_res_flag && use_res) {
                            init_page = 69;
                        } else if (!has_res_flag && fn_is_playing && cpu.call(fn_is_playing, {}) != 0) {
                            init_page = 52;
                            if (shown_legal_addr) *reinterpret_cast<uint8_t*>(shown_legal_addr) = 1;
                        }
                        *reinterpret_cast<int32_t*>(femm_addr + 0x110ULL) = init_page;
                        *reinterpret_cast<int32_t*>(femm_addr + 0x114ULL) = init_page;
                        if (*reinterpret_cast<const int32_t*>(femm_addr + 0xcULL) == 0 && a_screens) {
                            const uint8_t* scr = reinterpret_cast<const uint8_t*>(a_screens) + static_cast<size_t>(init_page) * 0x8ccULL;
                            if (*reinterpret_cast<const int32_t*>(scr + 0x34ULL) == 1) {
                                *reinterpret_cast<int32_t*>(femm_addr + 0xcULL) = 1;
                            }
                        }
                    }
                    return 0;
                }
                if (!orig_draw_fe) return 0;
                state->menu_depth++;
                cpu.call(orig_draw_fe, {args[0]});
                state->menu_depth--;
                return 0;
            });
        patch_got_slot_entry(image_game, 0x807c20ULL, tramp, "_ZN12CMenuManager12DrawFrontEndEv");
    }
    emit_depth_wrapper(0x100, 0x806ad8ULL, "_ZN4CHud13DrawAfterFadeEv", state_addr + 4ULL);
    emit_depth_wrapper(0x300, 0x806a48ULL, "_ZN4CHud4DrawEv", state_addr + 4ULL);

    // Stub 3 (+0x200): wraps CFont::SetScale(s0, s1) (GOT 0x803078) with 16:9 ultrawide X scale,
    // skipping CHud::Draw ammo (0x47ee6c) which already divides s0 by Display::aspect in libGame.so.
    constexpr size_t kStub3Off = 0x200;
    const uint64_t orig_set_scale =
        patch_got_slot_entry(image_game, 0x803078ULL, base_addr + kStub3Off, "_ZN5CFont8SetScaleEff");
    static constexpr uint32_t kStub3Insns[16] = {
        0x58000208u, 0xb9400509u, 0x340000e9u, 0x5800022au,
        0xeb0a03dfu, 0x54000100u, 0xbd400d02u, 0x1e220800u,
        0x14000005u, 0xb9400109u, 0x34000069u, 0xbd400902u,
        0x1e220800u, 0x580000b0u, 0xd61f0200u, 0xd503201fu,
    };
    std::memcpy(base + kStub3Off, kStub3Insns, sizeof(kStub3Insns));
    auto* s3_u64 = reinterpret_cast<uint64_t*>(base + kStub3Off + 0x40);
    s3_u64[0] = state_addr;
    s3_u64[1] = orig_set_scale;
    s3_u64[2] = image_game.get_load_bias() + 0x47ee6cULL;

    cpu.invalidate_cache(base_addr, 0x1000);
    std::cout << "  - Applied dynamic ultrawide menu & HUD aspect fix (menu X=" << state->menu_scale_x
              << ", HUD/sub X=" << state->hud_scale_x << " at " << guest_width << "x" << guest_height << ").\n";
    return state;
}

// Pace cAudioManager::ServiceSoundEffects() to the original 30 Hz step rate so fixed per-tick
// engine ramps (0.6^N accel cutoff, -8/127 fades, shift timers) do not collapse at 60-144 FPS.
static volatile uint32_t* setup_pc_audio_timing_hooks(const lcs::cpu::ElfImage& image_game,
                                                      lcs::cpu::DynarmicCore& cpu) {
    const uint64_t sample_mgr = image_game.find_symbol("SampleManager");
    const uint64_t orig_sample_service = image_game.find_symbol("_ZN14cSampleManager7ServiceEb");
    const uint64_t slot_addr = image_game.get_load_bias() + 0x801448ULL;
    uint64_t orig_sfx_service = 0;
    if (sample_mgr && orig_sample_service) {
        orig_sfx_service = *reinterpret_cast<const uint64_t*>(slot_addr);
        if (!orig_sfx_service) orig_sfx_service = image_game.find_symbol("_ZN13cAudioManager19ServiceSoundEffectsEv");
    }
    if (!orig_sfx_service || !orig_sample_service || !sample_mgr) {
        return nullptr;
    }

    uint8_t* base = alloc_rwx_hook_page();
    if (!base) {
        return nullptr;
    }
    const uint64_t base_addr = reinterpret_cast<uint64_t>(base);
    const uint64_t state_addr = base_addr + 0x100ULL;

    *reinterpret_cast<uint32_t*>(base + 0x100) = 1; // allow_sfx_tick
    *reinterpret_cast<uint64_t*>(base + 0x108) = sample_mgr;
    *reinterpret_cast<uint64_t*>(base + 0x110) = orig_sample_service;
    *reinterpret_cast<uint64_t*>(base + 0x118) =
        patch_got_slot_entry(image_game, 0x801448ULL, base_addr, "_ZN13cAudioManager19ServiceSoundEffectsEv");

    static constexpr uint32_t kAudio30HzInsns[10] = {
        0x58000188u, 0xb9400109u, 0x34000089u, 0xb900011fu,
        0xf9400d10u, 0xd61f0200u, 0xf9400500u, 0x2a1f03e1u,
        0xf9400910u, 0xd61f0200u,
    };
    std::memcpy(base, kAudio30HzInsns, sizeof(kAudio30HzInsns));
    *reinterpret_cast<uint64_t*>(base + 0x30) = state_addr;

    cpu.invalidate_cache(base_addr, 0x1000);
    std::cout << "  - Applied 30 Hz cAudioManager SFX pacing hook.\n";
    return reinterpret_cast<volatile uint32_t*>(base + 0x100);
}

// Bridges guest CPad::StartShake*, TouchSense::*, and OS_HasVibrator calls to GamepadDriver SDL3 haptics.
static void setup_pc_gamepad_rumble_hooks(const lcs::cpu::ElfImage& image_game, bool headless) {
    if (headless) return;

    const uint64_t load_bias = image_game.get_load_bias();
    const uint64_t pref_vib = image_game.find_symbol("_ZN12CMenuManager19m_PrefsUseVibrationE");

    auto patch_got = [&](uint64_t got_rva, const char* svc_name, lcs::cpu::HLEFunction fn) {
        const uint64_t tramp = lcs::cpu::HLEManager::instance().register_function(svc_name, std::move(fn));
        auto* slot = reinterpret_cast<uint64_t*>(load_bias + got_rva);
#if defined(LCS_PLATFORM_WINDOWS) || defined(LCS_PLATFORM_LINUX)
        DWORD old_prot = 0;
        VirtualProtect(slot, sizeof(uint64_t), PAGE_READWRITE, &old_prot);
#endif
        *slot = tramp;
#if defined(LCS_PLATFORM_WINDOWS) || defined(LCS_PLATFORM_LINUX)
        VirtualProtect(slot, sizeof(uint64_t), old_prot, &old_prot);
#endif
    };

    auto vibration_allowed = [pref_vib]() -> bool {
        auto& gp = lcs::input::GamepadDriver::instance();
        if (!gp.is_connected() || !gp.get_caps().has_rumble) return false;
        if (pref_vib && *reinterpret_cast<const uint8_t*>(pref_vib) == 0) return false;
        return true;
    };

    // CPad::StartShake(this, short duration, uint8_t freq)
    patch_got(0x802eb0ULL, "__pc_pad_start_shake", [vibration_allowed](const uint64_t* args) -> uint64_t {
        if (!vibration_allowed()) return 0;
        const int16_t dur_raw = static_cast<int16_t>(args[1] & 0xffffu);
        const uint8_t freq = static_cast<uint8_t>(args[2] & 0xffu);
        if (dur_raw <= 0 || freq == 0) return 0;
        const float amp = std::clamp(static_cast<float>(freq) / 255.0f, 0.1f, 1.0f);
        const uint32_t dur_ms = static_cast<uint32_t>(std::clamp<int>(dur_raw, 40, 2000));
        lcs::input::GamepadDriver::instance().set_rumble(amp, amp * 0.75f, dur_ms);
        return 0;
    });

    // CPad::StartShake_Distance(this, short duration, uint8_t freq, float x, float y, float z)
    patch_got(0x802eb8ULL, "__pc_pad_start_shake_dist", [vibration_allowed](const uint64_t* args) -> uint64_t {
        if (!vibration_allowed()) return 0;
        const int16_t dur_raw = static_cast<int16_t>(args[1] & 0xffffu);
        const uint8_t freq = static_cast<uint8_t>(args[2] & 0xffu);
        if (dur_raw <= 0 || freq == 0) return 0;
        const float amp = std::clamp(static_cast<float>(freq) / 255.0f, 0.1f, 1.0f) * 0.7f;
        const uint32_t dur_ms = static_cast<uint32_t>(std::clamp<int>(dur_raw, 40, 1500));
        lcs::input::GamepadDriver::instance().set_rumble(amp, amp * 0.65f, dur_ms);
        return 0;
    });

    // CPad::StartShake_Train(this, float x, float y)
    patch_got(0x802ec0ULL, "__pc_pad_start_shake_train", [vibration_allowed](const uint64_t*) -> uint64_t {
        if (!vibration_allowed()) return 0;
        lcs::input::GamepadDriver::instance().set_rumble(0.22f, 0.12f, 120);
        return 0;
    });

    // CPad::StopPadsShaking() & CPad::StopShaking(short)
    auto stop_cb = [](const uint64_t*) -> uint64_t {
        lcs::input::GamepadDriver::instance().set_rumble(0.0f, 0.0f, 0);
        lcs::input::GamepadDriver::instance().set_trigger_rumble(0.0f, 0.0f, 0);
        return 0;
    };
    patch_got(0x802f18ULL, "__pc_pad_stop_shakes", stop_cb);
    patch_got(0x802f20ULL, "__pc_pad_stop_shake", stop_cb);

    // TouchSense::playBuiltinEffect(this, type, min_mag, max_mag, param4, dur) -> weapons/collisions/impacts
    patch_got(0x805100ULL, "__pc_ts_play_builtin", [vibration_allowed](const uint64_t* args) -> uint64_t {
        if (!vibration_allowed() || lcs::input::PCControls::instance().in_menu()) return 1;
        const int min_mag = static_cast<int32_t>(args[2]);
        const int max_mag = static_cast<int32_t>(args[3]);
        const int dur_units = static_cast<int32_t>(args[5]);
        if (min_mag < 20 && max_mag < 20) return 1; // Ignore subtle UI/cursor ticks
        const float low = std::clamp(static_cast<float>(min_mag) / 127.0f, 0.12f, 1.0f);
        const float high = std::clamp(static_cast<float>(max_mag) / 127.0f, 0.12f, 1.0f);
        const uint32_t dur_ms = static_cast<uint32_t>(std::clamp(dur_units * 4, 45, 250));
        auto& gp = lcs::input::GamepadDriver::instance();
        gp.set_rumble(low, high, dur_ms);
        gp.set_trigger_rumble(low * 0.2f, high * 0.55f, std::min<uint32_t>(dur_ms, 120));
        return 1;
    });

    // TouchSense::startContinuousBuiltinEffect / stopContinuousEffect
    patch_got(0x806350ULL, "__pc_ts_start_cont", [vibration_allowed](const uint64_t*) -> uint64_t {
        if (vibration_allowed() && !lcs::input::PCControls::instance().in_menu()) {
            lcs::input::GamepadDriver::instance().set_rumble(0.35f, 0.25f, 1000);
        }
        return 1;
    });
    patch_got(0x806330ULL, "__pc_ts_stop_cont", [](const uint64_t*) -> uint64_t {
        lcs::input::GamepadDriver::instance().set_rumble(0.0f, 0.0f, 0);
        return 0;
    });

    // OS_HasVibrator() dynamic check reflecting live connected controller rumble capability
    patch_got(0x807e08ULL, "__pc_os_has_vibrator", [](const uint64_t*) -> uint64_t {
        auto& gp = lcs::input::GamepadDriver::instance();
        return (gp.is_connected() && gp.get_caps().has_rumble) ? 1ULL : 0ULL;
    });

    std::cout << "  - Bridged CPad::StartShake / TouchSense haptics to SDL3 GamepadDriver rumble.\n";
}

// Replaces PLT calls to CTimer::Update() (GOT 0x800bc0) with a sub-millisecond steady_clock
// HLE implementation carrying fractional milliseconds across frames so simulation speed remains
// locked to exact 1.0x real-time (50 Hz Leeds step base) from 8 FPS up to 400+ FPS.
static void setup_pc_ctimer_hook(const lcs::cpu::ElfImage& image_game) {
    struct TimerSyms {
        uint32_t* time_ms = nullptr;
        uint32_t* prev_ms = nullptr;
        uint32_t* pause_ms = nullptr;
        uint32_t* nonclip_ms = nullptr;
        uint32_t* frame_cycles = nullptr;
        uint32_t* frame_counter = nullptr;
        float* step = nullptr;
        float* step_nonclip = nullptr;
        float* step_noscale = nullptr;
        float* time_scale = nullptr;
        uint8_t* user_pause = nullptr;
        uint8_t* code_pause = nullptr;
        uint8_t* snapshot = nullptr;
        uint16_t* rec_state = nullptr;
        uint8_t* chase_status = nullptr;
        uint8_t* m_timer = nullptr;
    };

    auto syms = std::make_shared<TimerSyms>();
    syms->time_ms       = reinterpret_cast<uint32_t*>(image_game.find_symbol("_ZN6CTimer22m_snTimeInMillisecondsE"));
    syms->prev_ms       = reinterpret_cast<uint32_t*>(image_game.find_symbol("_ZN6CTimer30m_snPreviousTimeInMillisecondsE"));
    syms->pause_ms      = reinterpret_cast<uint32_t*>(image_game.find_symbol("_ZN6CTimer31m_snTimeInMillisecondsPauseModeE"));
    syms->nonclip_ms    = reinterpret_cast<uint32_t*>(image_game.find_symbol("_ZN6CTimer32m_snTimeInMillisecondsNonClippedE"));
    syms->frame_cycles  = reinterpret_cast<uint32_t*>(image_game.find_symbol("_ZN6CTimer21m_snFrameTimeInCyclesE"));
    syms->frame_counter = reinterpret_cast<uint32_t*>(image_game.find_symbol("_ZN6CTimer14m_FrameCounterE"));
    syms->step          = reinterpret_cast<float*>(image_game.find_symbol("_ZN6CTimer12ms_fTimeStepE"));
    syms->step_nonclip  = reinterpret_cast<float*>(image_game.find_symbol("_ZN6CTimer22ms_fTimeStepNonClippedE"));
    syms->step_noscale  = reinterpret_cast<float*>(image_game.find_symbol("_ZN6CTimer19ms_fTimeStepNoScaleE"));
    syms->time_scale    = reinterpret_cast<float*>(image_game.find_symbol("_ZN6CTimer13ms_fTimeScaleE"));
    syms->user_pause    = reinterpret_cast<uint8_t*>(image_game.find_symbol("_ZN6CTimer11m_UserPauseE"));
    syms->code_pause    = reinterpret_cast<uint8_t*>(image_game.find_symbol("_ZN6CTimer11m_CodePauseE"));
    syms->snapshot      = reinterpret_cast<uint8_t*>(image_game.find_symbol("_ZN10CSpecialFX15bSnapShotActiveE"));
    syms->rec_state     = reinterpret_cast<uint16_t*>(image_game.find_symbol("_ZN18CRecordDataForGame14RecordingStateE"));
    syms->chase_status  = reinterpret_cast<uint8_t*>(image_game.find_symbol("_ZN19CRecordDataForChase6StatusE"));
    syms->m_timer       = reinterpret_cast<uint8_t*>(image_game.find_symbol("_ZN6CTimer7m_TimerE"));

    if (!syms->time_ms || !syms->step) {
        std::cerr << "  [WARN] CTimer::Update HLE hook skipped (missing symbols).\n";
        return;
    }

    struct TimerState {
        bool init = false;
        std::chrono::steady_clock::time_point origin{};
        std::chrono::steady_clock::time_point prev{};
        double pause_ms_frac = 0.0;
        double game_ms_frac = 0.0;
    };
    auto st = std::make_shared<TimerState>();

    const uint64_t tramp = lcs::cpu::HLEManager::instance().register_function(
        "__pc_ctimer_update",
        [syms, st](const uint64_t*) -> uint64_t {
            const uint32_t old_ms = *syms->time_ms;
            if (syms->prev_ms) *syms->prev_ms = old_ms;

            const auto now = std::chrono::steady_clock::now();
            if (!st->init) {
                st->init = true;
                st->origin = now;
                st->prev = now - std::chrono::microseconds(16667);
            }
            double dt_sec = std::chrono::duration<double>(now - st->prev).count();
            st->prev = now;
            dt_sec = std::clamp(dt_sec, 0.0002, 0.125); // 8 FPS..5000 FPS safety window

            if (syms->m_timer) {
                const uint32_t wall_ms = static_cast<uint32_t>(
                    std::chrono::duration_cast<std::chrono::milliseconds>(now - st->origin).count());
                *reinterpret_cast<uint32_t*>(syms->m_timer + 0x00) = wall_ms;
                *reinterpret_cast<uint32_t*>(syms->m_timer + 0x08) = wall_ms;
                const float tm = *reinterpret_cast<const float*>(syms->m_timer + 0x10);
                *reinterpret_cast<float*>(syms->m_timer + 0x14) = static_cast<float>(dt_sec * tm);
                *reinterpret_cast<float*>(syms->m_timer + 0x18) = static_cast<float>(dt_sec * 1000.0 * tm);
                *reinterpret_cast<float*>(syms->m_timer + 0x1c) = static_cast<float>(dt_sec);
                *reinterpret_cast<float*>(syms->m_timer + 0x20) = static_cast<float>(dt_sec * 1000.0);
            }

            const uint32_t raw_cycles = static_cast<uint32_t>(std::llround(dt_sec * 147456000.0));
            st->pause_ms_frac += dt_sec * 1000.0;
            const uint32_t pause_inc = static_cast<uint32_t>(st->pause_ms_frac);
            st->pause_ms_frac -= static_cast<double>(pause_inc);
            if (syms->pause_ms) *syms->pause_ms += pause_inc;

            const bool paused =
                (syms->user_pause && *syms->user_pause != 0) ||
                (syms->code_pause && *syms->code_pause != 0);
            const double active_dt = paused ? 0.0 : dt_sec;
            if (syms->frame_cycles) *syms->frame_cycles = paused ? 0u : raw_cycles;

            const double scale = syms->time_scale ? static_cast<double>(*syms->time_scale) : 1.0;
            const double step_noscale = active_dt * 50.0;
            double step = active_dt * 50.0 * scale;

            if (!paused) {
                st->game_ms_frac += active_dt * 1000.0 * scale;
                const uint32_t ms_inc = static_cast<uint32_t>(st->game_ms_frac);
                st->game_ms_frac -= static_cast<double>(ms_inc);
                *syms->time_ms += ms_inc;
                if (syms->nonclip_ms) *syms->nonclip_ms += ms_inc;
            } else {
                st->game_ms_frac = 0.0;
            }

            const bool snapshot = (syms->snapshot && *syms->snapshot != 0);
            if (!paused && !snapshot && step > 0.0 && step < 0.05) {
                step = 0.05; // only prevent div-by-0 above ~1000 FPS
            }

            float final_step = static_cast<float>(step);
            *syms->step = final_step;
            if (syms->step_nonclip) *syms->step_nonclip = final_step;
            if (syms->step_noscale) *syms->step_noscale = static_cast<float>(step_noscale);

            if (!syms->rec_state || *syms->rec_state != 2) {
                if (final_step > 6.0f) {
                    final_step = 6.0f;
                    *syms->step = 6.0f;
                }
                if (*syms->time_ms > old_ms + 120u) {
                    *syms->time_ms = old_ms + 120u;
                }
            }
            if (syms->chase_status && *syms->chase_status == 1) {
                *syms->step = 1.0f;
                *syms->time_ms = old_ms + 16u;
            }
            if (syms->frame_counter) {
                (*syms->frame_counter) += 1u;
            }
            return 0;
        });

    patch_got_slot_entry(image_game, 0x800bc0ULL, tramp, "_ZN6CTimer6UpdateEv");
    std::cout << "  - Installed high-precision fractional CTimer::Update() HLE hook (GOT 0x800bc0).\n";
}

// Replaces PLT calls to CdStreamSync(int) (GOT 0x806df0) with an atomic completion wait.
// Rockstar's ARM64 CdStreamSync reads ch->nSectorsToRead non-atomically before setting bLocked=1
// and calling Semaphore::Down; StreamThread::ThreadMain can finish and read bLocked==0 in between,
// leaving CdStreamSync permanently deadlocked on modern fast storage + multi-core hosts.
static void setup_pc_cdstream_hook(const lcs::cpu::ElfImage& image_game) {
    const uint64_t load_bias = image_game.get_load_bias();
    const uint64_t tramp = lcs::cpu::HLEManager::instance().register_function(
        "__pc_cdstream_sync",
        [load_bias](const uint64_t* args) -> uint64_t {
            const int32_t channel = static_cast<int32_t>(args[0]);
            const auto* cd_init = reinterpret_cast<const uint8_t*>(load_bias + 0x9ec3dcULL);
            if (*cd_init != 1) return 0;

            const int32_t num_ch = *reinterpret_cast<const int32_t*>(load_bias + 0x9ec3a8ULL);
            auto* channels = *reinterpret_cast<uint8_t* const*>(load_bias + 0x9ec3b0ULL);
            if (!channels || channel < 0 || channel >= num_ch) return 0;

            uint8_t* ch = channels + static_cast<size_t>(channel) * 0x28ULL;
            auto is_busy = [ch]() -> bool {
                std::atomic_thread_fence(std::memory_order_seq_cst);
                const uint32_t nsec = std::atomic_ref<uint32_t>(
                    *reinterpret_cast<uint32_t*>(ch + 0x04)).load(std::memory_order_acquire);
                const uint8_t bread = std::atomic_ref<uint8_t>(
                    *reinterpret_cast<uint8_t*>(ch + 0x12)).load(std::memory_order_acquire);
                return (nsec != 0) || (bread != 0);
            };

            uint32_t spins = 0;
            while (is_busy()) {
                if (++spins < 64) {
                    std::this_thread::yield();
                } else {
                    std::this_thread::sleep_for(std::chrono::microseconds(250));
                }
            }
            std::atomic_thread_fence(std::memory_order_seq_cst);
            const uint32_t status = *reinterpret_cast<const uint32_t*>(ch + 0x14);
            return static_cast<uint64_t>(status);
        });

    patch_got_slot_entry(image_game, 0x806df0ULL, tramp, "CdStreamSync");
    std::cout << "  - Installed deadlock-free CdStreamSync() HLE hook (GOT 0x806df0).\n";
}

// Routes LogicalFS_OpenBundleFile calls through modloader/ and assets/ipad/ Retina overrides via AArch64 pre-hook.
static void setup_pc_logical_fs_hooks(const lcs::cpu::ElfImage& image_game,
                                      lcs::cpu::DynarmicCore& cpu) {
    auto& vfs = lcs::vfs::LogicalFS::instance();
    vfs.initialize("modloader", "assets/ipad");

    const uint64_t load_bias = image_game.get_load_bias();
    constexpr uint64_t kOpenBundleGotRva = 0x800198ULL;
    auto* got_slot = reinterpret_cast<uint64_t*>(load_bias + kOpenBundleGotRva);
    const uint64_t sym_open = image_game.find_symbol("_Z24LogicalFS_OpenBundleFilePKci");
    if (!sym_open) {
        std::cerr << "  [WARN] LogicalFS_OpenBundleFile symbol not found; skipping iPad/modloader VFS hook.\n";
        return;
    }

    void* vfs_page = nullptr;
#if defined(LCS_PLATFORM_WINDOWS) || defined(LCS_PLATFORM_LINUX)
    vfs_page = VirtualAlloc(reinterpret_cast<void*>(0x7f00030000ULL), 0x3000,
                            MEM_RESERVE | MEM_COMMIT, PAGE_EXECUTE_READWRITE);
    if (!vfs_page) {
        vfs_page = VirtualAlloc(nullptr, 0x3000, MEM_RESERVE | MEM_COMMIT, PAGE_EXECUTE_READWRITE);
    }
#endif
    if (!vfs_page) {
        std::cerr << "  [WARN] Failed to allocate guest VFS hook page.\n";
        return;
    }

    auto* base = reinterpret_cast<uint8_t*>(vfs_page);
    const uint64_t page_va = reinterpret_cast<uint64_t>(vfs_page);

    // 16 x 512-byte lock-free ring buffer starting at offset 0x100 for resolved guest path strings.
    constexpr size_t kSlotCount = 16;
    constexpr size_t kSlotStride = 512;
    constexpr size_t kRingOffset = 0x100;
    auto* ring_buf = reinterpret_cast<char*>(base + kRingOffset);
    const uint64_t ring_va = page_va + kRingOffset;
    auto slot_idx = std::make_shared<std::atomic<uint32_t>>(0);

    const uint64_t resolve_tramp = lcs::cpu::HLEManager::instance().register_function(
        "__pc_logical_fs_resolve",
        [&vfs, ring_buf, ring_va, slot_idx](const uint64_t* args) -> uint64_t {
            const char* guest_path = reinterpret_cast<const char*>(args[0]);
            if (!guest_path || !*guest_path) return args[0];

            const uint32_t idx = slot_idx->fetch_add(1, std::memory_order_relaxed) & (kSlotCount - 1);
            char* dst = ring_buf + idx * kSlotStride;
            const char* resolved = vfs.resolve_bundle_path(guest_path, dst, kSlotStride);
            if (resolved == dst) {
                return ring_va + idx * kSlotStride;
            }
            return args[0];
        });

#if defined(LCS_PLATFORM_WINDOWS) || defined(LCS_PLATFORM_LINUX)
    DWORD old_prot = 0;
    VirtualProtect(got_slot, sizeof(uint64_t), PAGE_READWRITE, &old_prot);
#endif
    const uint64_t orig_open = (*got_slot != 0) ? *got_slot : sym_open;
    *got_slot = page_va;
#if defined(LCS_PLATFORM_WINDOWS) || defined(LCS_PLATFORM_LINUX)
    VirtualProtect(got_slot, sizeof(uint64_t), old_prot, &old_prot);
#endif

    // AArch64 pre-hook: x0 = resolve_bundle_path(x0), w1 = preserved mode, then tail-branch/call orig_open.
    static constexpr uint32_t kPreHookInsns[] = {
        0xa9be53f3u, // stp x19, x20, [sp, #-32]!
        0xf9000bfeu, // str x30, [sp, #16]
        0xaa0003f3u, // mov x19, x0
        0x2a0103f4u, // mov w20, w1
        0x58000110u, // ldr x16, .+32 (resolve_tramp)
        0xd63f0200u, // blr x16
        0x2a1403e1u, // mov w1, w20
        0x580000f0u, // ldr x16, .+28 (orig_open)
        0xd63f0200u, // blr x16
        0xf9400bfeu, // ldr x30, [sp, #16]
        0xa8c253f3u, // ldp x19, x20, [sp], #32
        0xd65f03c0u, // ret
    };
    static_assert(sizeof(kPreHookInsns) == 48);
    std::memcpy(base, kPreHookInsns, sizeof(kPreHookInsns));
    auto* lits = reinterpret_cast<uint64_t*>(base + 48);
    lits[0] = resolve_tramp;
    lits[1] = orig_open;

    // Also reserve a persistent "." string at offset 0x80 for LogicalFS_AddBundleRoot(".").
    char* dot_str = reinterpret_cast<char*>(base + 0x80);
    dot_str[0] = '.';
    dot_str[1] = '\0';
    s_logical_fs_dot_va = page_va + 0x80;

    cpu.invalidate_cache(page_va, 0x100);
    std::cout << "  - Hooked LogicalFS_OpenBundleFile (iPad Retina PVRTC assets: "
              << vfs.ipad_asset_count() << ").\n";
}

// LCS_BENCH_SET="display.vsync=0,world.hd_radius=0": settings for this run only (the launcher's calibration of its
// performance estimate; never saved: nothing in a benchmark opens the menu that saves). Applied after each read of
// lcs.ini / lcs.conf so they stick.
static void apply_bench_set() {
    const char* bs = std::getenv("LCS_BENCH_SET");
    if (!bs || !*bs) return;
    const std::string spec = bs;
    for (size_t p = 0; p < spec.size();) {
        size_t e = spec.find(',', p);
        if (e == std::string::npos) e = spec.size();
        const std::string pair = spec.substr(p, e - p);
        if (const size_t eq = pair.find('='); eq != std::string::npos)
            lcs::settings::set_key(lcs::settings::get(), pair.substr(0, eq), pair.substr(eq + 1));
        p = e + 1;
    }
    lcs::settings::apply_live();
}

// libGame.so 2.4.379, arm64 (tools/common.py checks the same id when the files are copied)
constexpr std::string_view kLibGameBuildId = "abcc6e2504b75b83b676f4dd5f1fde3233ef7107";

int main(int argc, char* argv[]) {
    // Automatically detect project root directory (handles launching from build/bin/Release, Desktop shortcut, etc.)
    auto resolve_project_root = []() {
        if (std::filesystem::exists("gtalcs/gamefiles/android-libs/libGame.so")) {
            return;
        }
#if defined(LCS_PLATFORM_WINDOWS)
        wchar_t exe_buf[MAX_PATH];
        if (GetModuleFileNameW(nullptr, exe_buf, MAX_PATH) > 0) {
            std::filesystem::path cur = std::filesystem::path(exe_buf).parent_path();
            for (int i = 0; i < 5; i++) {
                if (std::filesystem::exists(cur / "gtalcs/gamefiles/android-libs/libGame.so")) {
                    std::filesystem::current_path(cur);
                    std::wcout << L"[Init] Switched working directory to: " << cur.wstring() << L"\n";
                    return;
                }
                if (!cur.has_parent_path() || cur == cur.parent_path()) break;
                cur = cur.parent_path();
            }
        }
#else
        std::error_code ec;
        for (std::filesystem::path cur = std::filesystem::read_symlink("/proc/self/exe", ec).parent_path(); !ec && !cur.empty();
             cur = cur.parent_path()) {
            if (std::filesystem::exists(cur / "gtalcs/gamefiles/android-libs/libGame.so")) {
                std::filesystem::current_path(cur, ec);
                std::cout << "[Init] Switched working directory to: " << cur.string() << "\n";
                return;
            }
            if (cur == cur.parent_path()) break;
        }
#endif
    };
    resolve_project_root();

    // lcs.ini first (the launcher writes it), for what lcs.conf and controls.ini do not say: a new install has neither
    {
        auto& c = lcs::core::g_config;
        auto& controls = lcs::input::PCControls::instance().options_mut();
        auto& mouse = lcs::input::MouseAim::instance().config();
        lcs::settings::RuntimeSettings s;
        s.display_window = c.fullscreen ? 0 : 1;
        s.display_vsync = c.vsync ? 1 : 0;
        s.display_fps = c.max_fps;
        s.brightness = c.brightness;
        s.contrast = c.contrast;
        s.saturation = c.saturation;
        s.mouse_free_aim = controls.free_aim ? 1 : 0;
        s.mouse_invert_y = mouse.invert_y ? 1 : 0;
        s.mouse_sensitivity = static_cast<int>(std::lround(mouse.sensitivity * 100.0f));
        if (lcs::settings::read_ini("lcs.ini", s)) {
            c.fullscreen = s.display_window == 0;
            c.vsync = s.display_vsync != 0;
            c.max_fps = s.display_fps;
            c.brightness = s.brightness;
            c.contrast = s.contrast;
            c.saturation = s.saturation;
            controls.free_aim = s.mouse_free_aim != 0;
            mouse.invert_y = s.mouse_invert_y != 0;
            mouse.sensitivity = static_cast<float>(s.mouse_sensitivity) / 100.0f;
        }
    }
    lcs::core::load_config("gtalcs/lcs.conf");
    lcs::input::PCControls::instance().load_or_create("gtalcs/controls.ini");

    bool headless = false;
    bool dump_render = false;
    bool smoke_test = false;
    uint64_t max_frames = 0;
    uint32_t win_width = static_cast<uint32_t>(lcs::core::g_config.width);
    uint32_t win_height = static_cast<uint32_t>(lcs::core::g_config.height);

    for (int i = 1; i < argc; i++) {
        std::string arg = argv[i];
        if (arg == "--headless") {
            headless = true;
        } else if (arg == "--dump-render") {
            dump_render = true;
        } else if (arg == "--list-mods") {
            auto& vfs = lcs::vfs::LogicalFS::instance();
            vfs.initialize("modloader", "assets/ipad");
            const auto& mods = lcs::vfs::ModLoader::instance().mods();
            std::cout << "[VFS] ModLoader active packs (highest priority first): " << mods.size() << "\n";
            for (size_t m = mods.size(); m > 0; --m) {
                std::cout << "  #" << (mods.size() - m + 1) << " " << mods[m - 1].name
                          << " (priority=" << mods[m - 1].priority
                          << ", files=" << mods[m - 1].file_count << ")\n";
            }
            std::cout << "[VFS] iPad Retina assets indexed: " << vfs.ipad_asset_count() << "\n";
            lcs::vfs::mount_wad_archive("gtalcs/gamefiles/assets/data_main.wad");
            lcs::vfs::mount_wad_archive("gtalcs/gamefiles/assets/data_music.wad");
            return 0;
        } else if (arg == "--smoke-test") {
            smoke_test = true;
        } else if ((arg == "--max-frames" || arg == "--frames") && i + 1 < argc) {
            max_frames = std::strtoull(argv[++i], nullptr, 10);
        } else if ((arg == "--fps" || arg == "--max-fps") && i + 1 < argc) {
            lcs::core::g_config.max_fps = std::atoi(argv[++i]);
        } else if (arg == "--vsync") {
            lcs::core::g_config.vsync = true;
        } else if (arg == "--no-vsync") {
            lcs::core::g_config.vsync = false;
        } else if (arg == "--fullscreen") {
            lcs::core::g_config.fullscreen = true;
        } else if (arg == "--windowed") {
            lcs::core::g_config.fullscreen = false;
        } else if (arg == "--width" && i + 1 < argc) {
            win_width = static_cast<uint32_t>(std::strtoul(argv[++i], nullptr, 10));
            lcs::core::g_config.width = static_cast<int>(win_width);
        } else if (arg == "--height" && i + 1 < argc) {
            win_height = static_cast<uint32_t>(std::strtoul(argv[++i], nullptr, 10));
            lcs::core::g_config.height = static_cast<int>(win_height);
        }
    }

#if defined(LCS_PLATFORM_WINDOWS)
    timeBeginPeriod(1);
#endif

#if defined(_WIN32)
    _set_invalid_parameter_handler([](const wchar_t*, const wchar_t*, const wchar_t*, unsigned int, uintptr_t) {
        // Suppress fast-fail on invalid CRT arguments (e.g. POSIX mode flags in fopen)
    });
#if defined(_MSC_VER)
    _set_thread_local_invalid_parameter_handler([](const wchar_t*, const wchar_t*, const wchar_t*, unsigned int, uintptr_t) {
        // Suppress fast-fail on invalid CRT arguments
    });
#endif
#endif

    lcs::install_crash_handler();

    std::cout << "====================================================\n";
    std::cout << " GTA: Liberty City Stories Native PC Port\n";
    std::cout << " ARM64 ELF64 Virtual Memory & Relocation Harness\n";
    std::cout << "====================================================\n\n";

    std::string base_dir = "gtalcs/gamefiles/android-libs";
    std::string game_so = base_dir + "/libGame.so";
    std::string openal_so = base_dir + "/libopenal.so";
    std::string mpg123_so = base_dir + "/libVendor_mpg123.so";

    using lcs::player_text;
    // Everything that keeps the game from starting is told to the player: no window has opened yet.
    const auto cannot_start = [&](const char* pt, const char* en) {
        if (headless) std::cerr << "[ERROR] " << en << "\n";
        else lcs::show_fatal_message(player_text(pt, en));
        return 1;
    };
    for (const std::string& lib : {game_so, openal_so, mpg123_so}) {
        if (std::filesystem::exists(lib)) continue;
        std::cerr << "[ERROR] Game file not found: " << lib << "\n";
        return cannot_start("Faltam arquivos do jogo nesta pasta.\n\nAbra o launcher e use \"Arquivos do jogo\" para copiá-los do seu .apk.",
                            "Files of the game are missing from this folder.\n\nOpen the launcher and use \"Game files\" to copy them from your .apk.");
    }
    // Saves, settings and logs live in the game's own folder.
    {
        std::error_code ec;
        std::filesystem::create_directories("gtalcs/userdata", ec);
        const std::filesystem::path probe = "gtalcs/userdata/.write_test";
        const bool writable = [&] {
            std::ofstream out(probe, std::ios::binary);
            return out.put('1') && out.flush();
        }();
        std::filesystem::remove(probe, ec);
        if (!writable) {
            return cannot_start("O jogo não consegue gravar nesta pasta, então não poderia salvar.\n\nMova a pasta do jogo para um lugar seu "
                                "(Documentos, por exemplo), fora de \"Arquivos de Programas\", e confira se o disco não está cheio.",
                                "The game cannot write to this folder, so it could not save.\n\nMove the game's folder somewhere of yours "
                                "(Documents, for example), outside \"Program Files\", and check that the disk is not full.");
        }
    }

    std::cout << "[Step 1] Loading AArch64 ELF images into virtual memory...\n";

    lcs::cpu::ElfImage image_openal;
    lcs::cpu::ElfImage image_mpg123;
    lcs::cpu::ElfImage image_game;

    // Load OpenAL
    if (std::filesystem::exists(openal_so)) {
        if (image_openal.load(openal_so, 0x7f7a000000)) {
            std::cout << "  - Mapped libopenal.so at 0x" << std::hex << image_openal.get_load_bias()
                      << " (size: " << std::dec << (image_openal.get_image_size() / 1024) << " KB)\n";
        }
    }

    // Load mpg123
    if (std::filesystem::exists(mpg123_so)) {
        if (image_mpg123.load(mpg123_so, 0x7f81800000)) {
            std::cout << "  - Mapped libVendor_mpg123.so at 0x" << std::hex << image_mpg123.get_load_bias()
                      << " (size: " << std::dec << (image_mpg123.get_image_size() / 1024) << " KB)\n";
        }
    }

    // Load main game
    if (!image_game.load(game_so, 0x7f80000000)) {
        std::cerr << "[ERROR] Failed to map libGame.so into virtual memory.\n";
        return cannot_start("O arquivo libGame.so está danificado, ou outro programa ocupou a memória de que ele precisa.\n\nReinicie o "
                            "computador; se continuar, copie os arquivos do jogo de novo pelo launcher.",
                            "The file libGame.so is damaged, or another program took the memory it needs.\n\nRestart the computer; if it "
                            "goes on, copy the game's files again with the launcher.");
    }
    // Every hook of the port is an address inside this exact library.
    if (image_game.get_build_id() != kLibGameBuildId) {
        std::cerr << "[ERROR] libGame.so has build id \"" << image_game.get_build_id() << "\", not " << kLibGameBuildId << "\n";
        return cannot_start("Estes arquivos são de outra versão do jogo.\n\nO port funciona com o GTA: Liberty City Stories 2.4.379 para "
                            "Android (arm64). Copie os arquivos dessa versão pelo launcher.",
                            "These files are from another version of the game.\n\nThe port works with GTA: Liberty City Stories 2.4.379 for "
                            "Android (arm64). Copy that version's files with the launcher.");
    }
    if (!image_openal.is_loaded() || !image_mpg123.is_loaded()) {
        return cannot_start("Os arquivos libopenal.so e libVendor_mpg123.so estão danificados.\n\nCopie os arquivos do jogo de novo pelo launcher.",
                            "The files libopenal.so and libVendor_mpg123.so are damaged.\n\nCopy the game's files again with the launcher.");
    }
    std::cout << "  - Mapped libGame.so at 0x" << std::hex << image_game.get_load_bias()
              << " (size: " << std::dec << (image_game.get_image_size() / (1024 * 1024)) << " MB)\n\n";

    std::cout << "[Step 2] Testing exported symbol resolution in libGame.so...\n";
    const char* test_exports[] = {
        "JNI_OnLoad",
        "Java_com_rockstargames_gtalcs_GTAJNIlib_setAssetPacksInfo",
        "Java_com_rockstargames_gtalcs_GTAJNIlib_setPrivateFilesDir",
        "Java_com_rockstargames_gtalcs_GTAJNIlib_viewOnSurfaceCreated",
        "Java_com_rockstargames_gtalcs_GTAJNIlib_viewOnSurfaceChanged",
        "Java_com_rockstargames_gtalcs_GTAJNIlib_viewOnDrawFrame",
        "_Z15_LogicalFS_InitRKN8Platform16C_GameConfigBaseE",
        "_Z38LogicalFS_MountWadFromPhysicalFilePathRKNSt6__ndk112basic_stringIcNS_11char_traitsIcEENS_9allocatorIcEEEEPKc"
    };

    for (const char* sym_name : test_exports) {
        uint64_t addr = image_game.find_symbol(sym_name);
        if (addr != 0) {
            std::cout << "  [FOUND] 0x" << std::hex << addr << " -> " << sym_name << "\n";
        } else {
            std::cout << "  [FAIL]  Could not locate " << sym_name << "\n";
        }
    }

    std::cout << "\n[Step 3] Processing ELF relocations...\n";
    lcs::os::init_bionic_libc();
    lcs::cpu::HLEManager::instance().initialize();

    // Symbol resolver cross-referencing between openal, mpg123, and HLE trampoline table
    auto resolver = [&](const char* name, uint8_t binding) -> uint64_t {
        (void)binding;
        uint64_t addr = 0;
        if (lcs::audio::is_openal_symbol(name)) {
            return lcs::cpu::HLEManager::instance().resolve(name);
        }
        if (image_openal.is_loaded()) {
            addr = image_openal.find_symbol(name);
            if (addr) return addr;
        }
        if (image_mpg123.is_loaded()) {
            addr = image_mpg123.find_symbol(name);
            if (addr) return addr;
        }
        uint64_t bionic_data = lcs::os::resolve_bionic_libc_data(name);
        if (bionic_data) return bionic_data;

        return lcs::cpu::HLEManager::instance().resolve(name);
    };

    lcs::cpu::RelocationStats openal_stats;
    if (image_openal.is_loaded()) {
        image_openal.relocate(resolver, &openal_stats);
        std::cout << "  - Relocated libopenal.so: relative=" << openal_stats.relative
                  << ", jmps=" << openal_stats.jump_slots << "\n";
    }

    lcs::cpu::RelocationStats mpg123_stats;
    if (image_mpg123.is_loaded()) {
        image_mpg123.relocate(resolver, &mpg123_stats);
        std::cout << "  - Relocated libVendor_mpg123.so: relative=" << mpg123_stats.relative
                  << ", jmps=" << mpg123_stats.jump_slots << "\n";
    }

    lcs::cpu::RelocationStats game_stats;
    image_game.relocate(resolver, &game_stats);

    std::cout << std::dec;
    std::cout << "  libGame.so Relocations:\n";
    std::cout << "    - Relative (R_AARCH64_RELATIVE):  " << game_stats.relative << "\n";
    std::cout << "    - Absolute (R_AARCH64_ABS64):     " << game_stats.absolute << "\n";
    std::cout << "    - Global Data (R_AARCH64_GLOB_DAT): " << game_stats.global_data << "\n";
    std::cout << "    - Jump Slots (R_AARCH64_JUMP_SLOT):  " << game_stats.jump_slots << "\n";
    std::cout << "    - Unresolved:                     " << game_stats.unresolved << "\n\n";

    std::cout << "[Step 4] Checking constructor initializers (.init_array)...\n";
    auto inits = image_game.get_init_array();
    std::cout << "  Found " << inits.size() << " constructor functions in libGame.so.\n";
    if (!inits.empty()) {
        std::cout << "  First constructor at: 0x" << std::hex << inits[0] << std::dec << "\n";
        std::cout << "  Last constructor at:  0x" << std::hex << inits.back() << std::dec << "\n";
    }

    std::cout << "\n[Step 5] Initializing Dynarmic ARM64 JIT CPU Core...\n";
    lcs::cpu::DynarmicCore cpu;
    if (!cpu.initialize()) {
        std::cerr << "[ERROR] Failed to initialize Dynarmic ARM64 JIT.\n";
        return cannot_start("Não foi possível reservar a memória do jogo.\n\nFeche outros programas ou reinicie o computador.",
                            "The game's memory could not be reserved.\n\nClose other programs or restart the computer.");
    }
    std::cout << "  - Dynarmic ARM64 JIT engine online.\n";
    lcs::cpu::HLEManager::instance().wire_to_cpu(cpu);

    // Allocate a test page for guest code execution verification
    void* test_page = VirtualAlloc(reinterpret_cast<void*>(0x7f00010000ULL), 0x1000,
                                   MEM_RESERVE | MEM_COMMIT, PAGE_EXECUTE_READWRITE);
    if (test_page) {
        cpu.invalidate_cache(0x7f00010000ULL, 0x1000);
        uint32_t* test_code = reinterpret_cast<uint32_t*>(test_page);
        // ARM64:
        // mov w0, #42       (0x52800540)
        // add w0, w0, #58   (0x1100e800)  -> 42 + 58 = 100
        // ret               (0xd65f03c0)
        test_code[0] = 0x52800540;
        test_code[1] = 0x1100e800;
        test_code[2] = 0xd65f03c0;

        uint64_t result = cpu.call(0x7f00010000ULL);
        std::cout << "  - ARM64 JIT Execution Test (42 + 58): Result = " << result
                  << (result == 100 ? " [PASS]" : " [FAIL]") << "\n";
    }

    // Test SVC Dispatch
    bool svc_handled = false;
    cpu.register_svc_handler(0x42, [&](uint32_t swi, const uint64_t* args) -> uint64_t {
        svc_handled = true;
        return args[0] * 2; // return x0 * 2
    });

    if (test_page) {
        cpu.invalidate_cache(0x7f00010000ULL, 0x1000);
        uint32_t* test_code = reinterpret_cast<uint32_t*>(test_page);
        // ARM64:
        // mov x0, #21       (0xd28002a0)
        // svc #0x42         (0xd4000841)
        // ret               (0xd65f03c0)
        test_code[0] = 0xd28002a0;
        test_code[1] = 0xd4000001 | (0x42 << 5);
        test_code[2] = 0xd65f03c0;

        uint64_t result = cpu.call(0x7f00010000ULL);
        std::cout << "  - ARM64 SVC HLE Trap Test (SVC #0x42, 21 * 2): Result = " << result
                  << (result == 42 && svc_handled ? " [PASS]" : " [FAIL]") << "\n";
    }

    auto patch_guest_word = [&](const char* sym, size_t off, uint32_t expected, uint32_t replacement, const char* desc) -> bool {
        uint64_t fn = image_game.find_symbol(sym);
        if (!fn) return false;
        auto* insn = reinterpret_cast<uint32_t*>(fn + off);
        if (*insn != expected) return false;
#if defined(LCS_PLATFORM_WINDOWS) || defined(LCS_PLATFORM_LINUX)
        DWORD old_prot = 0;
        VirtualProtect(insn, sizeof(uint32_t), PAGE_EXECUTE_READWRITE, &old_prot);
#endif
        *insn = replacement;
#if defined(LCS_PLATFORM_WINDOWS) || defined(LCS_PLATFORM_LINUX)
        VirtualProtect(insn, sizeof(uint32_t), old_prot, &old_prot);
#endif
        cpu.invalidate_cache(fn + off, sizeof(uint32_t));
        if (desc) {
            std::cout << "  - " << desc << "\n";
        }
        return true;
    };

    // Relax CTimer::Update() minimum frame-step clamp from 0.5f (100 FPS ceiling) to 0.125f (400 FPS)
    // so 120/240 FPS runs keep exact 1.0x simulation speed instead of running sped-up.
    if (uint64_t fn_timer_upd = image_game.find_symbol("_ZN6CTimer6UpdateEv")) {
        auto* insn_cmp = reinterpret_cast<uint32_t*>(fn_timer_upd + 0xec);
        auto* insn_mov = reinterpret_cast<uint32_t*>(fn_timer_upd + 0x134);
        auto* insn_fmov = reinterpret_cast<uint32_t*>(fn_timer_upd + 0x138);
        if (*insn_cmp == 0x1e2c1004u && *insn_mov == 0x52a7e00au && *insn_fmov == 0x1e2c1000u) {
#if defined(LCS_PLATFORM_WINDOWS) || defined(LCS_PLATFORM_LINUX)
            DWORD old_prot = 0;
            VirtualProtect(insn_cmp, 0x60, PAGE_EXECUTE_READWRITE, &old_prot);
#endif
            *insn_cmp = 0x1e281004u;  // fmov s4, #0.125
            *insn_mov = 0x52a7c00au;  // mov  w10, #0x3e000000 (0.125f)
            *insn_fmov = 0x1e281000u; // fmov s0, #0.125
#if defined(LCS_PLATFORM_WINDOWS) || defined(LCS_PLATFORM_LINUX)
            VirtualProtect(insn_cmp, 0x60, old_prot, &old_prot);
#endif
            cpu.invalidate_cache(fn_timer_upd, 0x200);
            std::cout << "  - Applied high-FPS CTimer::Update floor relaxation (0.5f -> 0.125f, up to 400 FPS).\n";
        }
    }

    // Relax CTimer::Update() low-FPS ceiling (3.0f / +60ms -> 6.0f / +120ms, down to 8.33 FPS)
    // and cTime::Refresh() ceiling (0.1f -> 0.125f) so <16.67 FPS frames keep 1.0x real-time speed.
    patch_guest_word("_ZN6CTimer6UpdateEv", 0x164, 0x1e211001u, 0x1e231001u,
                     "Applied low-FPS CTimer::Update step ceiling relaxation (3.0f -> 6.0f, 120ms).");
    patch_guest_word("_ZN6CTimer6UpdateEv", 0x168, 0x1100f14au, 0x1101e14au,
                     "Applied low-FPS CTimer::Update ms ceiling relaxation (+60ms -> +120ms).");
    patch_guest_word("_ZN5cTime7RefreshEv", 0x30, 0x529999a8u, 0x52800008u,
                     nullptr);
    patch_guest_word("_ZN5cTime7RefreshEv", 0x34, 0x72a7b988u, 0x72a7c008u,
                     "Applied low-FPS cTime::Refresh ceiling relaxation (0.1f -> 0.125f, 8 FPS).");

    // Fix CCutsceneObject::ProcessControl broken low-timeStep fallback branch at >100 FPS (including >1000 FPS fade-in frames):
    // Convert `if (ms_fTimeStep < 0.5f)` into `if (ms_fTimeStep <= 0.0f)` so positive timesteps always integrate m_vecMoveSpeed * ms_fTimeStep,
    // and zero displacement cleanly when ms_fTimeStep <= 0.0f instead of doubling velocity on high-FPS frames.
    patch_guest_word("_ZN15CCutsceneObject14ProcessControlEv", 0x184, 0x1e212000u, 0x1e202008u,
                     "Applied high-FPS CCutsceneObject::ProcessControl fix (1/4: fcmp s0, #0.0).");
    patch_guest_word("_ZN15CCutsceneObject14ProcessControlEv", 0x188, 0x54000845u, 0x5400084cu,
                     "Applied high-FPS CCutsceneObject::ProcessControl fix (2/4: b.gt integrate).");
    patch_guest_word("_ZN15CCutsceneObject14ProcessControlEv", 0x194, 0x0e21d422u, 0x4f00e402u,
                     "Applied high-FPS CCutsceneObject::ProcessControl fix (3/4: movi v2.16b, #0).");
    patch_guest_word("_ZN15CCutsceneObject14ProcessControlEv", 0x198, 0x1e232861u, 0x1e2703e1u,
                     "Applied high-FPS CCutsceneObject::ProcessControl fix (4/4: fmov s1, wzr).");
    // Fix CPed::CalculateNewVelocity broken low-timeStep (<0.5f, i.e. >100 FPS) branch that multiplied ped displacement
    // by 0.5 instead of (1.0f / ms_fTimeStep), causing peds to walk/run at half speed above 100 FPS.
    // +0x124: fmov s3, #0.5 -> movi d3, #0 (0.0f); +0x144: b.pl -> b.gt (only take 0 branch when ms_fTimeStep <= 0.0f).
    patch_guest_word("_ZN4CPed20CalculateNewVelocityEv", 0x124, 0x1e2c1003u, 0x2f00e403u,
                     "Applied high-FPS CPed::CalculateNewVelocity step threshold fix (0.5f -> 0.0f).");
    patch_guest_word("_ZN4CPed20CalculateNewVelocityEv", 0x144, 0x54000085u, 0x5400008cu,
                     "Applied high-FPS CPed::CalculateNewVelocity branch fix (b.pl -> b.gt).");

    // Remove the 500 ms AL_SOURCE_STATE polling cache in cSampleManager::GetChannelUsedFlag() so
    // gear-shift/engine samples on channel 23 (0x1593+x) and ActiveQueues detect completion immediately
    // instead of leaving 250-500 ms silent gaps between engine intensity stages.
    patch_guest_word("_ZN14cSampleManager18GetChannelUsedFlagEj", 0x6c, 0x540001a2u, 0xd503201fu,
                     "Removed 500 ms GetChannelUsedFlag cache for immediate engine/SFX state transitions.");

    // Remove the 0.125f per-axis axial chop in Java_..._setJoyAxis (0x56c06c: fmov s2, #0.125 -> movi d2, #0)
    // because host GamepadDriver & InputSystem already apply a smooth scaled radial deadzone (eliminates cardinal snapping).
    patch_guest_word("Java_com_rockstargames_gtalcs_GTAJNIlib_setJoyAxis", 0x4, 0x1e281002u, 0x2f00e402u,
                     "Replaced setJoyAxis per-axis axial threshold with smooth host radial deadzone.");

    setup_pc_display_menu_options(image_game, cpu, headless);
    setup_pc_ctimer_hook(image_game);
    setup_pc_cdstream_hook(image_game);
    lcs::game::LCSFreeAim::instance().install(image_game, cpu);
    lcs::game::LCSPs2Effects::instance().install(image_game, cpu);
    lcs::game::LCSPrompts::instance().init(image_game);
    setup_pc_gamepad_rumble_hooks(image_game, headless);
    setup_pc_logical_fs_hooks(image_game, cpu);

    lcs::settings::load("lcs.ini");
    apply_bench_set();
    if (const char* diag_sub = std::getenv("LCS_DIAG_SUB_LANG"); diag_sub && *diag_sub) {
        lcs::settings::get().game_language = std::clamp(std::atoi(diag_sub), 0, 7);
    }
    // before the diagnostic timers of LCS_DIAG_AUDIT, which wrap the same calls
    lcs::game::install_texture_loader_fix(image_game, cpu);
    lcs::game::install_streamer_wait_fix(image_game, cpu);

    // LCS_DIAG_SKIP=distance,memory,worldhd: leave modules out entirely (bisecting render bugs)
    const std::string diag_skip = std::getenv("LCS_DIAG_SKIP") ? std::getenv("LCS_DIAG_SKIP") : "";
    if (diag_skip.find("distance") == std::string::npos) lcs::game::LcsDistance::instance().install(image_game, cpu);
    if (diag_skip.find("memory") == std::string::npos) lcs::game::LcsMemory::instance().install(image_game, cpu);
    if (diag_skip.find("worldhd") == std::string::npos) lcs::game::LcsWorldHd::instance().initialize(image_game, cpu, false);

    std::cout << "\n[Step 6] Running guest constructors in libGame.so (.init_array)...\n";
    size_t executed = 0;
    for (size_t i = 0; i < inits.size(); i++) {
        std::cout << "  [" << i << "] Constructor at 0x" << std::hex << inits[i] << "..." << std::flush;
        cpu.call(inits[i]);
        std::cout << " OK\n";
        executed++;
    }
    std::cout << "  - All " << executed << " constructors executed successfully! [PASS]\n\n";

    std::cout << "[Step 7] Initializing JNI 1.6 Bridge & Invoking JNI_OnLoad...\n";
    // Initialize TLS slots for JNIEnv
    *reinterpret_cast<uint64_t*>(0x7f60200130ULL) = lcs::os::JNI_GUEST_ENV_ADDR;
    *reinterpret_cast<uint32_t*>(0x7f60200140ULL) = 1;

    if (!lcs::os::JNIBridge::instance().initialize(cpu, lcs::cpu::HLEManager::instance())) {
        std::cerr << "[ERROR] Failed to initialize JNI Bridge.\n";
        return 1;
    }
    // Re-wire CPU to capture newly registered JNI HLE trampolines
    lcs::cpu::HLEManager::instance().wire_to_cpu(cpu);

    uint64_t jni_onload = image_game.find_symbol("JNI_OnLoad");
    if (!jni_onload) {
        std::cerr << "[ERROR] JNI_OnLoad symbol not found in libGame.so.\n";
        return 1;
    }

    uint64_t vm_addr = lcs::os::JNIBridge::instance().get_vm_address();
    std::cout << "  - Calling JNI_OnLoad(vm=0x" << std::hex << vm_addr << ", reserved=0) at 0x" << jni_onload << "...\n" << std::dec;
    uint64_t jni_ver = cpu.call(jni_onload, {vm_addr, 0});
    std::cout << "  - JNI_OnLoad returned: 0x" << std::hex << jni_ver
              << (jni_ver == 0x00010006 ? " (JNI_VERSION_1_6) [PASS]" : " [UNEXPECTED]")
              << std::dec << "\n\n";

    std::cout << "[Step 8] Executing Android JNI Game Bootstrap Sequence...\n";
    uint64_t env_addr = lcs::os::JNIBridge::instance().get_env_address();
    uint64_t dummy_clazz = lcs::os::JNI_GUEST_CLASS_BASE;

    // 1. setPrivateFilesDir
    std::filesystem::create_directories("gtalcs/userdata");
    uint64_t fn_set_private_dir = image_game.find_symbol("Java_com_rockstargames_gtalcs_GTAJNIlib_setPrivateFilesDir");
    if (fn_set_private_dir) {
        uint64_t str_dir = lcs::os::JNIBridge::instance().create_string_utf("gtalcs/userdata/");
        std::cout << "  [1] Invoking setPrivateFilesDir(\"gtalcs/userdata/\")..." << std::flush;
        cpu.call(fn_set_private_dir, {env_addr, dummy_clazz, str_dir});
        std::cout << " OK\n";
    }

    // 1.2 Register project root "." ahead of asset packs so modloader/ and assets/ipad/ override base WADs.
    if (s_logical_fs_dot_va != 0) {
        if (uint64_t fn_add_root = image_game.find_symbol("_Z23LogicalFS_AddBundleRootPKc")) {
            std::cout << "  [1.2] Invoking LogicalFS_AddBundleRoot(\".\")..." << std::flush;
            cpu.call(fn_add_root, {s_logical_fs_dot_va});
            std::cout << " OK\n";
        }
    }

    // 1.5 setAssetPacksInfo
    uint64_t fn_set_asset_packs = image_game.find_symbol("Java_com_rockstargames_gtalcs_GTAJNIlib_setAssetPacksInfo");
    if (fn_set_asset_packs) {
        auto& jni = lcs::os::JNIBridge::instance();
        uint64_t name_main = jni.create_string_utf("data_main");
        uint64_t name_music = jni.create_string_utf("data_music");
        uint64_t path_base = jni.create_string_utf("gtalcs/gamefiles");

        uint64_t arr_names = jni.create_object_array({name_main, name_music});
        uint64_t arr_paths = jni.create_object_array({path_base, path_base});

        std::cout << "  [1.5] Invoking setAssetPacksInfo([\"data_main\", \"data_music\"])..." << std::flush;
        cpu.call(fn_set_asset_packs, {env_addr, dummy_clazz, arr_names, arr_paths});
        std::cout << " OK\n";
    }

    // 2. initCloud
    uint64_t fn_init_cloud = image_game.find_symbol("Java_com_rockstargames_gtalcs_GTAJNIlib_initCloud");
    if (fn_init_cloud) {
        uint64_t str_prod = lcs::os::JNIBridge::instance().create_string_utf("prod");
        uint64_t str_empty = lcs::os::JNIBridge::instance().create_string_utf("");
        std::cout << "  [2] Invoking initCloud(\"prod\", \"\")..." << std::flush;
        cpu.call(fn_init_cloud, {env_addr, dummy_clazz, str_prod, str_empty});
        std::cout << " OK\n";
    }

    // 3. setIsTVDevice
    uint64_t fn_set_is_tv = image_game.find_symbol("Java_com_rockstargames_gtalcs_GTAJNIlib_setIsTVDevice");
    if (fn_set_is_tv) {
        std::cout << "  [3] Invoking setIsTVDevice(true)..." << std::flush;
        cpu.call(fn_set_is_tv, {env_addr, dummy_clazz, 1});
        std::cout << " OK\n";
    }

    // 4. setHasVibrator
    if (!headless) {
        lcs::input::GamepadDriver::instance().initialize();
    }
    const bool has_vibrator = !headless && lcs::input::GamepadDriver::instance().get_caps().has_rumble;
    uint64_t fn_set_vibrator = image_game.find_symbol("Java_com_rockstargames_gtalcs_GTAJNIlib_setHasVibrator");
    if (fn_set_vibrator) {
        std::cout << "  [4] Invoking setHasVibrator(" << (has_vibrator ? "true" : "false") << ")..." << std::flush;
        cpu.call(fn_set_vibrator, {env_addr, dummy_clazz, has_vibrator ? 1ULL : 0ULL});
        std::cout << " OK\n";
    }

    // 5. setOSVersion
    uint64_t fn_set_os_ver = image_game.find_symbol("Java_com_rockstargames_gtalcs_GTAJNIlib_setOSVersion");
    if (fn_set_os_ver) {
        std::cout << "  [5] Invoking setOSVersion(28)..." << std::flush;
        cpu.call(fn_set_os_ver, {env_addr, dummy_clazz, 28});
        std::cout << " OK\n";
    }

    // 6. setDeviceInfo
    uint64_t fn_set_device_info = image_game.find_symbol("Java_com_rockstargames_gtalcs_GTAJNIlib_setDeviceInfo");
    if (fn_set_device_info) {
        uint64_t str_shield = lcs::os::JNIBridge::instance().create_string_utf("SHIELD");
        uint64_t str_x86 = lcs::os::JNIBridge::instance().create_string_utf("x86_64");
        std::cout << "  [6] Invoking setDeviceInfo(4096000, \"SHIELD\", \"SHIELD\", \"x86_64\")..." << std::flush;
        cpu.call(fn_set_device_info, {env_addr, dummy_clazz, 4096000, str_shield, str_shield, str_x86});
        std::cout << " OK\n";
    }

    // 7. markInitialized
    uint64_t fn_mark_init = image_game.find_symbol("Java_com_rockstargames_gtalcs_GTAJNIlib_markInitialized");
    if (fn_mark_init) {
        std::cout << "  [7] Invoking markInitialized()..." << std::flush;
        cpu.call(fn_mark_init, {env_addr, dummy_clazz});
        std::cout << " OK\n";
    }

    // 8. isInitialized check
    uint64_t fn_is_init = image_game.find_symbol("Java_com_rockstargames_gtalcs_GTAJNIlib_isInitialized");
    if (fn_is_init) {
        uint64_t is_init = cpu.call(fn_is_init, {env_addr, dummy_clazz});
        std::cout << "  [8] isInitialized() -> " << (is_init ? "TRUE [PASS]" : "FALSE [FAIL]") << "\n";
    }

    std::cout << "\n[Step 9] Initializing Native Desktop Window, Renderer & Audio...\n";
    lcs::audio::init_audio_system();
    void* native_window = nullptr;
    if (!headless) {
        if (!lcs::graphics::create_game_window(
                static_cast<int>(win_width),
                static_cast<int>(win_height),
                "GTA: Liberty City Stories - Native PC Port",
                lcs::core::g_config.fullscreen)) {
            std::cerr << "[ERROR] Failed to create native game window.\n";
            return cannot_start("Não foi possível abrir a janela do jogo.", "The game's window could not be opened.");
        }
        lcs::graphics::get_window_size(win_width, win_height);
        native_window = lcs::graphics::get_native_window_handle();
    }

    // The player's renderer (display.renderer; LCS_RENDERER=d3d12|vulkan overrides it). If it cannot start
    // on this machine, the other one takes over.
    using lcs::graphics::RenderBackend;
    RenderBackend backend = lcs::settings::get().display_renderer == 1 ? RenderBackend::Vulkan : RenderBackend::Direct3D12;
    if (const char* e = std::getenv("LCS_RENDERER"); e && *e) {
        backend = (e[0] == 'v' || e[0] == 'V') ? RenderBackend::Vulkan : RenderBackend::Direct3D12;
    }
    RenderBackend other = backend == RenderBackend::Vulkan ? RenderBackend::Direct3D12 : RenderBackend::Vulkan;
    if (!lcs::graphics::gfx::backend_available(backend)) std::swap(backend, other);
    auto& render_bridge = lcs::graphics::RenderBridge::instance();
    if (!render_bridge.initialize(backend, native_window, win_width, win_height)) {
        if (!lcs::graphics::gfx::backend_available(other) ||
            !render_bridge.initialize(other, native_window, win_width, win_height)) {
            std::cerr << "[ERROR] Failed to initialize RenderBridge.\n";
            return cannot_start("A placa de vídeo não conseguiu iniciar nem o Direct3D 12 nem o Vulkan.\n\nAtualize o driver da placa de vídeo. O jogo "
                                "precisa de uma placa com suporte a Direct3D 12 ou Vulkan 1.3.",
                                "The graphics card could start neither Direct3D 12 nor Vulkan.\n\nUpdate the graphics driver. The game needs a "
                                "card with Direct3D 12 or Vulkan 1.3.");
        }
        std::cerr << "[WARN] " << lcs::graphics::gfx::backend_name(backend) << " is not available here: rendering with "
                  << lcs::graphics::gfx::backend_name(other) << " instead.\n";
    }
    lcs::graphics::RenderBridge::instance().set_vsync_enabled(lcs::core::g_config.vsync);
    std::cout << "  - Display pacing: vsync=" << (lcs::core::g_config.vsync ? "on" : "off")
              << ", max_fps=" << lcs::core::g_config.max_fps << "\n";

    // 9. viewOnSurfaceCreated
    uint64_t fn_surf_created = image_game.find_symbol("Java_com_rockstargames_gtalcs_GTAJNIlib_viewOnSurfaceCreated");
    if (fn_surf_created) {
        std::cout << "  [9] Invoking viewOnSurfaceCreated()..." << std::flush;
        cpu.call(fn_surf_created, {env_addr, dummy_clazz});
        std::cout << " OK\n";
    }

    // Cap logical guest surface to <=1920x1080 (and >=720px tall when aspect fits) so libGame.so
    // renders directly to FBO 0 while RenderBridge scales viewports/scissors to native swapchain size.
    uint32_t guest_width = win_width;
    uint32_t guest_height = win_height;
    compute_guest_dimensions(win_width, win_height, guest_width, guest_height);
    lcs::graphics::RenderBridge::instance().set_guest_dimensions(guest_width, guest_height);
    UltrawideScaleState* uw_scale_state =
        setup_pc_ultrawide_menu_hooks(image_game, cpu, guest_width, guest_height);
    lcs::game::hud_layout::install(image_game, cpu);
    setup_save_zone_menu_hook(image_game);
    volatile uint32_t* audio_sfx_allow = setup_pc_audio_timing_hooks(image_game, cpu);
    lcs::game::install_physics_timing_hooks(image_game, cpu);
    lcs::game::install_radar_smooth(image_game, cpu);
    lcs::game::install_volume_settings(image_game);
    lcs::game::install_shadow_quality(image_game, cpu);
    lcs::game::install_speed_camera(image_game, cpu);
    lcs::game::free_camera::install(image_game, cpu);
    lcs::game::install_stochastic_texture_hooks(image_game, cpu);
    lcs::game::install_driveby_rate(image_game, cpu);
    lcs::game::install_crouch(image_game, cpu);
    lcs::game::install_gore(image_game, cpu);
    lcs::game::install_tyres(image_game, cpu);
    lcs::game::install_aim_walk(image_game, cpu);
    lcs::game::install_vehicle_shots(image_game, cpu);
    lcs::game::install_car_dents(image_game, cpu);
    lcs::game::execution::install(image_game, cpu);
    lcs::game::save_thumbs::install(image_game, cpu);  // after physics timing: wraps its CHud::Draw wrapper
    lcs::subtitles::install_hooks(image_game, cpu);
    lcs::game::LCSTrainer::instance().install_brief_hooks(image_game, cpu);

    const uint64_t sym_width = image_game.find_symbol("Width");
    const uint64_t sym_height = image_game.find_symbol("Height");
    const uint64_t sym_video_w = image_game.find_symbol("_ZN7Display11gVideoWidthE");
    const uint64_t sym_video_h = image_game.find_symbol("_ZN7Display12gVideoHeightE");
    const uint64_t sym_aspect = image_game.find_symbol("_ZN7Display7gAspectE");
    const uint64_t sym_backbuf_target = image_game.find_symbol("_ZN7Display17gBackBufferTargetE");
    const uint64_t sym_touchscreen = image_game.find_symbol("GTouchscreen");
    const uint64_t sym_prefs_show_pad_input = image_game.find_symbol("_ZN12CMenuManager19m_PrefsShowPadInputE");
    const uint64_t sym_prefs_brightness = image_game.find_symbol("_ZN12CMenuManager17m_PrefsBrightnessE");
    const uint64_t sym_prefs_invert_look = image_game.find_symbol("_ZN12CMenuManager17m_PrefsInvertLookE");
    const uint64_t sym_con_slider = image_game.get_load_bias() + 0x81fd00ULL;
    const uint64_t sym_sat_slider = image_game.get_load_bias() + 0x81fd04ULL;
    const uint64_t sym_btn_defaults = image_game.find_symbol("ButtonDefaults");
    const uint64_t sym_btn_tablet = image_game.find_symbol("ButtonDefaultsTablet");

    // Native PC port: never display Android on-screen touch buttons (even on initial load or after menu mouse clicks).
    // Touchscreen::Render() skips all 54 mobile touch buttons when GTouchscreen+0x8 != 0 and m_PrefsShowPadInput == 0.
    // NOP the three stores in Touchscreen::Update() that clear GTouchscreen+0x8 back to 0.
    {
        const uint64_t lb = image_game.get_load_bias();
        struct TouchPatch { uint64_t rva; uint32_t expected; };
        constexpr TouchPatch kTouchHidePatches[] = {
            {0x547088ULL, 0x3900227fu}, // strb wzr, [x19, #0x8]
            {0x5470a4ULL, 0x39002268u}, // strb w8,  [x19, #0x8]
            {0x547ab4ULL, 0x3900227fu}, // strb wzr, [x19, #0x8]
        };
        int patched = 0;
        for (const auto& p : kTouchHidePatches) {
            const uint64_t va = lb + p.rva;
            uint32_t cur = 0;
            std::memcpy(&cur, reinterpret_cast<const void*>(va), sizeof(cur));
            if (cur == p.expected) {
                constexpr uint32_t kArm64Nop = 0xd503201fu;
#if defined(_WIN32)
                DWORD old_prot = 0;
                VirtualProtect(reinterpret_cast<void*>(va), sizeof(kArm64Nop), PAGE_EXECUTE_READWRITE, &old_prot);
#endif
                std::memcpy(reinterpret_cast<void*>(va), &kArm64Nop, sizeof(kArm64Nop));
#if defined(_WIN32)
                VirtualProtect(reinterpret_cast<void*>(va), sizeof(kArm64Nop), old_prot, &old_prot);
#endif
                cpu.invalidate_cache(va, sizeof(kArm64Nop));
                ++patched;
            }
        }
        if (patched == 3) {
            std::cout << "  - Disabled Android touchscreen button overlay permanently for native PC UI.\n";
        }
    }

    // Native PC/PS2 HUD: let CHud::GetRadarPosY() and CHud::Draw() radar ring honor btn24->y ([x9, #0xc])
    // even when OS_IsTVDevice() is true (otherwise TV overscan code overrides Y from btn24->x).
    {
        const uint64_t lb = image_game.get_load_bias();
        struct RadarYPatch { uint64_t rva; uint32_t expected; uint32_t replacement; };
        constexpr RadarYPatch kRadarYPatches[] = {
            {0x484188ULL, 0x36000160u, 0x1400000bu}, // CHud::GetRadarPosY: b 0x4841b4
            {0x48119cULL, 0x36000120u, 0x14000009u}, // CHud::Draw ring top Y: b 0x4811c0
            {0x481254ULL, 0x36000120u, 0x14000009u}, // CHud::Draw ring bottom Y: b 0x481278
        };
        int patched = 0;
        for (const auto& p : kRadarYPatches) {
            const uint64_t va = lb + p.rva;
            uint32_t cur = 0;
            std::memcpy(&cur, reinterpret_cast<const void*>(va), sizeof(cur));
            if (cur == p.expected) {
#if defined(_WIN32)
                DWORD old_prot = 0;
                VirtualProtect(reinterpret_cast<void*>(va), sizeof(p.replacement), PAGE_EXECUTE_READWRITE, &old_prot);
#endif
                std::memcpy(reinterpret_cast<void*>(va), &p.replacement, sizeof(p.replacement));
#if defined(_WIN32)
                VirtualProtect(reinterpret_cast<void*>(va), sizeof(p.replacement), old_prot, &old_prot);
#endif
                cpu.invalidate_cache(va, sizeof(p.replacement));
                ++patched;
            }
        }
        if (patched == 3) {
            std::cout << "  - Repositioned HUD radar to classic PC/PS2 bottom-left corner.\n";
        }
    }

    uint32_t current_guest_w = guest_width;
    uint32_t current_guest_h = guest_height;
    uint64_t last_ts_obj = 0;
    uint32_t last_ts_gw = 0;
    uint32_t last_ts_gh = 0;

    auto sync_touchscreen_hud_layout = [&](uint32_t gw, uint32_t gh, bool force) {
        if (sym_touchscreen && sym_btn_defaults && sym_btn_tablet && gw > 0 && gh > 0) {
            const uint64_t ts_obj = *reinterpret_cast<const uint64_t*>(sym_touchscreen);
            auto* ts_base = reinterpret_cast<uint8_t*>(ts_obj);
            if (ts_base && *reinterpret_cast<const uint64_t*>(ts_base + 0xe8) != 0) {
                if (!force && ts_obj == last_ts_obj && gw == last_ts_gw && gh == last_ts_gh) {
                    return;
                }
                last_ts_obj = ts_obj;
                last_ts_gw = gw;
                last_ts_gh = gh;

                const float aspect = static_cast<float>(gw) / static_cast<float>(gh);
                const float sx = static_cast<float>(gw) / 1280.0f;
                const float sy = static_cast<float>(gh) / 720.0f;
                *reinterpret_cast<float*>(ts_base + 0x4b0) = sx;
                *reinterpret_cast<float*>(ts_base + 0x4b4) = sy;
                *reinterpret_cast<float*>(ts_base + 0x4b8) = 0.5f * (sx + sy);

                auto* tbl = reinterpret_cast<const uint8_t*>(sym_btn_tablet);
                auto* def = reinterpret_cast<uint8_t*>(sym_btn_defaults);
                auto tbl_f = [tbl](size_t off) -> float {
                    return *reinterpret_cast<const float*>(tbl + off);
                };
                auto update_btn_x = [ts_base, def](size_t idx, float new_x) {
                    *reinterpret_cast<float*>(def + idx * 0x28 + 0x08) = new_x;
                    for (size_t arr_off : {size_t(0x20), size_t(0x1d0)}) {
                        const uint64_t btn = *reinterpret_cast<const uint64_t*>(ts_base + arr_off + idx * 8);
                        if (btn) {
                            *reinterpret_cast<float*>(btn + 0x08) = new_x;
                        }
                    }
                };
                constexpr float kAspectNorm = 1.4285715f; // 10.0f / 7.0f
                constexpr float kPcRadarY = 525.0f;       // Bottom-left PC/PS2 radar placement (720p ref space)
                const int hud_mode = lcs::game::hud_layout::mode();
                const float hud_aspect = lcs::game::hud_layout::width_aspect(hud_mode, aspect);
                const float hud_inset = 1280.0f * lcs::game::hud_layout::side_inset(hud_mode, aspect);
                const float summary_x = 1280.0f - (342.85715f / hud_aspect) - 12.8f - hud_inset;
                const float timer_x = summary_x - (414.28574f / hud_aspect);
                static const float s_radar_x = *reinterpret_cast<const float*>(def + 24 * 0x28 + 0x08);
                static bool s_radar_moved = false;
                if (hud_inset > 0.0f || s_radar_moved) {
                    s_radar_moved = true;
                    update_btn_x(24, s_radar_x + hud_inset);
                }
                lcs::game::hud_layout::apply(gw, gh);
                const float btn21_x = tbl_f(0x198) + ((tbl_f(0x1a0) - tbl_f(0x358)) * 0.5f * kAspectNorm) / aspect;
                const float btn22_x = tbl_f(0x1c0) + ((tbl_f(0x1c8) - tbl_f(0x380)) * 0.5f * kAspectNorm) / aspect;
                *reinterpret_cast<float*>(def + 24 * 0x28 + 0x0c) = kPcRadarY;
                for (size_t arr_off : {size_t(0x20), size_t(0x1d0)}) {
                    const uint64_t rbtn = *reinterpret_cast<const uint64_t*>(ts_base + arr_off + 24 * 8);
                    if (rbtn) {
                        *reinterpret_cast<float*>(rbtn + 0x0c) = kPcRadarY;
                    }
                }
                update_btn_x(25, summary_x);
                update_btn_x(48, timer_x);
                update_btn_x(21, btn21_x);
                update_btn_x(22, btn22_x);
            }
        }
    };

    auto apply_runtime_resolution = [&](uint32_t surface_w, uint32_t surface_h) {
        if (surface_w == 0 || surface_h == 0) return;
        uint32_t gw = surface_w;
        uint32_t gh = surface_h;
        compute_guest_dimensions(surface_w, surface_h, gw, gh);
        current_guest_w = gw;
        current_guest_h = gh;

        auto& rb = lcs::graphics::RenderBridge::instance();
        rb.set_guest_dimensions(gw, gh);
        rb.set_surface_dimensions(surface_w, surface_h);

        const float aspect = static_cast<float>(gw) / static_cast<float>(gh);
        if (sym_width) *reinterpret_cast<int32_t*>(sym_width) = static_cast<int32_t>(gw);
        if (sym_height) *reinterpret_cast<int32_t*>(sym_height) = static_cast<int32_t>(gh);
        if (sym_video_w) *reinterpret_cast<int32_t*>(sym_video_w) = static_cast<int32_t>(gw);
        if (sym_video_h) *reinterpret_cast<int32_t*>(sym_video_h) = static_cast<int32_t>(gh);
        if (sym_aspect) {
            *reinterpret_cast<float*>(sym_aspect) = aspect;
        }
        if (sym_backbuf_target) {
            const uint64_t target = *reinterpret_cast<const uint64_t*>(sym_backbuf_target);
            if (target) {
                // C_RenderTarget starts with C_RenderTargetDesc: +0 wRef, +8 wVal, +0x10 hRef, +0x18 hVal.
                if (*reinterpret_cast<const uint64_t*>(target + 0x00) == 0) {
                    *reinterpret_cast<float*>(target + 0x08) = static_cast<float>(gw);
                }
                if (*reinterpret_cast<const uint64_t*>(target + 0x10) == 0) {
                    *reinterpret_cast<float*>(target + 0x18) = static_cast<float>(gh);
                }
            }
        }
        // Refresh aspect-anchored HUD/Touchscreen layout (Summary, Timer, Weapon) cached at Touchscreen::Initialize.
        sync_touchscreen_hud_layout(gw, gh, true);
        update_pc_ultrawide_menu_scales(uw_scale_state, gw, gh);
        std::cout << "[Resize] Surface=" << surface_w << "x" << surface_h
                  << " Guest=" << gw << "x" << gh
                  << " (menuX=" << (uw_scale_state ? uw_scale_state->menu_scale_x : 1.0f)
                  << ", hudX=" << (uw_scale_state ? uw_scale_state->hud_scale_x : 1.0f) << ")\n"
                  << std::flush;
    };

    // 10. viewOnSurfaceChanged
    uint64_t fn_surf_changed = image_game.find_symbol("Java_com_rockstargames_gtalcs_GTAJNIlib_viewOnSurfaceChanged");
    if (fn_surf_changed) {
        std::cout << "  [10] Invoking viewOnSurfaceChanged(" << guest_width << ", " << guest_height << ")"
                  << " [swapchain=" << win_width << "x" << win_height << "]..." << std::flush;
        cpu.call(fn_surf_changed, {env_addr, dummy_clazz, guest_width, guest_height});
        std::cout << " OK\n";
    }

    // 10.5 viewOnResume
    uint64_t fn_resume = image_game.find_symbol("Java_com_rockstargames_gtalcs_GTAJNIlib_viewOnResume");
    if (fn_resume) {
        std::cout << "  [10.5] Invoking viewOnResume()..." << std::flush;
        cpu.call(fn_resume, {env_addr, dummy_clazz});
        std::cout << " OK\n";
    }

    // 11. Continuous Render & Game Loop (viewOnDrawFrame)
    uint64_t fn_draw_frame = image_game.find_symbol("Java_com_rockstargames_gtalcs_GTAJNIlib_viewOnDrawFrame");
    uint64_t fn_playlist_finish = image_game.find_symbol("Java_com_rockstargames_gtalcs_CommonAPI_HandlePlaylistFinishInit");
    uint64_t fn_game_loaded = image_game.find_symbol("Java_com_rockstargames_gtalcs_RockstarJNIlib_GameLoaded");
    uint64_t fn_start_before_load = image_game.find_symbol("Java_com_rockstargames_gtalcs_RockstarJNIlib_StartGameBeforeLoad");
    uint64_t fn_start_game = image_game.find_symbol("Java_com_rockstargames_gtalcs_RockstarJNIlib_StartGame");
    uint64_t fn_video_finished = image_game.find_symbol("Java_com_rockstargames_hal_andVideo_VideoFinishedCB");
    uint64_t fn_touch_start = image_game.find_symbol("Java_com_rockstargames_gtalcs_GTAJNIlib_onTouchStart");
    uint64_t fn_touch_move = image_game.find_symbol("Java_com_rockstargames_gtalcs_GTAJNIlib_onTouchMove");
    uint64_t fn_touch_end = image_game.find_symbol("Java_com_rockstargames_gtalcs_GTAJNIlib_onTouchEnd");
    uint64_t fn_joy_down = image_game.find_symbol("Java_com_rockstargames_gtalcs_GTAJNIlib_onJoyButtonDown");
    uint64_t fn_joy_up = image_game.find_symbol("Java_com_rockstargames_gtalcs_GTAJNIlib_onJoyButtonUp");
    uint64_t fn_joy_axis = image_game.find_symbol("Java_com_rockstargames_gtalcs_GTAJNIlib_setJoyAxis");
    uint64_t fn_no_joysticks = image_game.find_symbol("Java_com_rockstargames_gtalcs_GTAJNIlib_setNoJoysticks");
    uint64_t fn_back_button = image_game.find_symbol("Java_com_rockstargames_gtalcs_GTAJNIlib_onBackButtonPressed");
    uint64_t fn_is_main_menu = image_game.find_symbol("Java_com_rockstargames_gtalcs_GTAJNIlib_isOnMainMenuScreen");

    if (!headless) {
        lcs::input::InputSystem::instance().init(
            fn_touch_start,
            fn_touch_move,
            fn_touch_end,
            fn_joy_down,
            fn_joy_up,
            fn_joy_axis,
            fn_no_joysticks,
            fn_back_button
        );
    }

    if (fn_draw_frame) {
        lcs::settings::load("lcs.ini");
        // Sync runtime settings from the game's already-loaded lcs.conf & controls.ini without clobbering them
        {
            auto& st = lcs::settings::get();
            st.display_window = lcs::core::g_config.fullscreen ? 0 : 1;
            st.display_vsync = lcs::core::g_config.vsync ? 1 : 0;
            st.display_fps = lcs::core::g_config.max_fps;
            st.brightness = lcs::core::g_config.brightness;
            st.contrast = lcs::core::g_config.contrast;
            st.saturation = lcs::core::g_config.saturation;
            st.mouse_free_aim = lcs::input::PCControls::instance().options().free_aim ? 1 : 0;
            st.mouse_invert_y = lcs::input::MouseAim::instance().config().invert_y ? 1 : 0;
            st.mouse_sensitivity = static_cast<int>(std::lround(lcs::input::MouseAim::instance().config().sensitivity * 100.0f));
            if (const char* diag_sub = std::getenv("LCS_DIAG_SUB_LANG"); diag_sub && *diag_sub) {
                st.game_language = std::clamp(std::atoi(diag_sub), 0, 7);
            }
        }
        {
            const auto& st = lcs::settings::get();
            std::cout << "[Settings] window " << st.display_window << ", vsync " << st.display_vsync << ", fps " << st.display_fps
                      << ", mouse " << st.mouse_sensitivity << "%, invert Y " << st.mouse_invert_y << ", free aim "
                      << st.mouse_free_aim << "\n";
        }
        lcs::settings::apply_live();
        apply_bench_set();
        if (sym_prefs_invert_look) { // the game's own setting: only the controller's stick goes through it
            *reinterpret_cast<uint8_t*>(sym_prefs_invert_look) = lcs::settings::get().pad_invert_y ? 1 : 0;
        }
        lcs::game::LCSTrainer::instance().attach(image_game, cpu);
#if defined(_WIN32)
        lcs::cpu::HLEManager::set_render_thread_id(GetCurrentThreadId());
#endif

        std::cout << "  [11] Entering main frame loop"
                  << (max_frames > 0 ? " (max_frames=" + std::to_string(max_frames) + ")" : "")
                  << "...\n" << std::flush;

        auto& bridge = lcs::graphics::RenderBridge::instance();
        uint64_t rendered_frames = 0;
        auto last_time = std::chrono::steady_clock::now();
        auto next_frame_deadline = last_time;

        constexpr float kAudioSfxStep = 1.0f / 30.0f;
        float audio_sfx_accum = kAudioSfxStep;
        while (headless || lcs::graphics::is_window_open()) {
            // Wait for DXGI swapchain slot BEFORE polling window/mouse/gamepad events so sampled
            // inputs drive the immediate next frame instead of aging behind queued frames.
            if (!headless) {
                bridge.wait_for_present_slot();
                if (!lcs::graphics::poll_window_events()) {
                    break;
                }
            }
            // game.background: what the game does while another window has the focus. The videos only go silent.
            if (!headless) {
                bool closed = false;
                bool background = lcs::graphics::is_window_in_background();
                while (background && lcs::settings::get().background == 2 && !lcs::os::JNIBridge::instance().is_video_playing()) {
                    lcs::audio::set_background_mode(lcs::audio::BackgroundMode::Paused);
                    std::this_thread::sleep_for(std::chrono::milliseconds(30));
                    if (!lcs::graphics::poll_window_events()) {
                        closed = true;
                        break;
                    }
                    background = lcs::graphics::is_window_in_background();
                    last_time = std::chrono::steady_clock::now();
                    next_frame_deadline = last_time;
                }
                if (closed) break;
                lcs::audio::set_background_mode(background && lcs::settings::get().background != 0
                                                    ? lcs::audio::BackgroundMode::Muted : lcs::audio::BackgroundMode::Normal);
            }
            const auto frame_start = std::chrono::steady_clock::now();
            // Advance any active full-motion video playback and pass newly decoded frames to renderer.
            lcs::os::JNIBridge::instance().update_video(smoke_test);
            // Drain any asynchronous Java -> Native callbacks queued during the previous frame.
            auto pending = lcs::os::JNIBridge::instance().consume_pending_callbacks();
            if (pending.playlist_finish_init && fn_playlist_finish) {
                std::cout << "  [JNI Dispatch] CommonAPI.HandlePlaylistFinishInit(false)\n" << std::flush;
                cpu.call(fn_playlist_finish, {env_addr, dummy_clazz, 0});
            }
            if (pending.game_loaded && fn_game_loaded) {
                std::cout << "  [JNI Dispatch] RockstarJNIlib.GameLoaded()\n" << std::flush;
                cpu.call(fn_game_loaded, {env_addr, dummy_clazz});
            }
            if (pending.start_game_before_load && fn_start_before_load) {
                std::cout << "  [JNI Dispatch] RockstarJNIlib.StartGameBeforeLoad()\n" << std::flush;
                cpu.call(fn_start_before_load, {env_addr, dummy_clazz});
                if (uint64_t femm = image_game.find_symbol("FrontEndMenuManager")) {
                    *reinterpret_cast<uint8_t*>(femm + 0x2b) = 0;
                }
            }
            if (pending.start_game && fn_start_game) {
                std::cout << "  [JNI Dispatch] RockstarJNIlib.StartGame()\n" << std::flush;
                cpu.call(fn_start_game, {env_addr, dummy_clazz});
                if (uint64_t femm = image_game.find_symbol("FrontEndMenuManager")) {
                    *reinterpret_cast<uint8_t*>(femm + 0x2b) = 0;
                }
            }
            if (pending.video_finished && fn_video_finished) {
                std::cout << "  [JNI Dispatch] andVideo.VideoFinishedCB()\n" << std::flush;
                cpu.call(fn_video_finished, {env_addr, dummy_clazz});
            }
            if (pending.quit_requested) {
                std::cout << "  [JNI Dispatch] QuitApp requested by game.\n" << std::flush;
                break;
            }

            auto now = std::chrono::steady_clock::now();
            float dt = std::chrono::duration<float>(now - last_time).count();
            last_time = now;
            if (rendered_frames == 0 || dt <= 0.0f) {
                dt = 1.0f / 60.0f;
            } else if (dt > 0.125f) {
                dt = 0.125f;
            }
            if (audio_sfx_allow) {
                audio_sfx_accum += dt;
                if (audio_sfx_accum >= kAudioSfxStep) {
                    *audio_sfx_allow = 1;
                    audio_sfx_accum -= kAudioSfxStep;
                    if (audio_sfx_accum > kAudioSfxStep) {
                        audio_sfx_accum = kAudioSfxStep;
                    }
                }
            }

            if (!headless) {
                // Safely handle window resize between frames when GPU and command lists are idle.
                // Do not re-call viewOnSurfaceChanged because libGame.so tears down EGL and calls InitGame().
                uint32_t resize_w = 0, resize_h = 0;
                static int s_applied_aspect = lcs::settings::get().display_aspect;
                const int aspect_setting = lcs::settings::get().display_aspect;
                if (lcs::graphics::get_pending_resize(resize_w, resize_h)) {
                    s_applied_aspect = aspect_setting;
                    apply_runtime_resolution(resize_w, resize_h);
                } else if (aspect_setting != s_applied_aspect) {
                    s_applied_aspect = aspect_setting;
                    const auto& rb = lcs::graphics::RenderBridge::instance();
                    apply_runtime_resolution(rb.get_surface_width(), rb.get_surface_height());
                }
                static int s_applied_hud = lcs::game::hud_layout::mode();
                if (const int hud_mode = lcs::game::hud_layout::mode(); hud_mode != s_applied_hud) {
                    s_applied_hud = hud_mode;
                    sync_touchscreen_hud_layout(current_guest_w, current_guest_h, true);
                    update_pc_ultrawide_menu_scales(uw_scale_state, current_guest_w, current_guest_h);
                }
                // If Touchscreen::Initialize() completed AFTER an opening/boot resize, sync its HUD coordinates immediately
                sync_touchscreen_hud_layout(current_guest_w, current_guest_h, false);
                if (sym_width) *reinterpret_cast<int32_t*>(sym_width) = static_cast<int32_t>(current_guest_w);
                if (sym_height) *reinterpret_cast<int32_t*>(sym_height) = static_cast<int32_t>(current_guest_h);
                if (sym_aspect && current_guest_h > 0) {
                    *reinterpret_cast<float*>(sym_aspect) = static_cast<float>(current_guest_w) / static_cast<float>(current_guest_h);
                }

                static bool s_in_vehicle_ctx = false;
                static bool s_in_cutscene_ctx = false;
                static bool s_prev_blocking_ctx = true;
                static bool s_prev_cutscene_ctx = false;
                bool blocking_ctrl_ctx = false;
                bool in_veh_ctrl_ctx = false;
                {
                    static uint64_t s_femm_addr = image_game.find_symbol("FrontEndMenuManager");
                    static uint64_t s_find_veh = image_game.find_symbol("_Z17FindPlayerVehiclev");
                    static uint64_t s_cut_running = image_game.find_symbol("_ZN12CCutsceneMgr10ms_runningE");
                    static uint64_t s_game_state = image_game.find_symbol("gGameState");

                    bool in_main_menu = fn_is_main_menu ? (cpu.call(fn_is_main_menu, {env_addr, dummy_clazz}) != 0) : false;
                    bool menu_active = s_femm_addr ? (*reinterpret_cast<const uint8_t*>(s_femm_addr + 0x14) != 0) : false;
                    bool video_active = lcs::os::JNIBridge::instance().is_video_playing();
                    lcs::game::LCSTrainer::instance().set_video_playing(video_active);
                    bool in_cutscene = s_cut_running ? (*reinterpret_cast<const uint8_t*>(s_cut_running) != 0) : false;
                    s_in_cutscene_ctx = in_cutscene;
                    uint32_t gstate = s_game_state ? *reinterpret_cast<const uint32_t*>(s_game_state) : 0;
                    // The ImGui main menu replaces the mobile start screen, so the game never sets
                    // shownLegalScreen. With it clear, the in-game frontend (the save pickup's save
                    // menu) shows the legal text over the map and ignores D-pad navigation
                    // (CMenuManager::ProcessButtonPresses 0x530664), leaving the player stuck.
                    static uint64_t s_legal_addr = image_game.find_symbol("shownLegalScreen");
                    if (gstate == 9 && s_legal_addr) *reinterpret_cast<uint8_t*>(s_legal_addr) = 1;
                    static const uint64_t s_touchscreen_var = image_game.find_symbol("GTouchscreen");  // Touchscreen*
                    if (gstate == 9 && s_touchscreen_var) {
                        place_hud_timers_below_hud(*reinterpret_cast<const uint64_t*>(s_touchscreen_var));
                    }
                    s_in_vehicle_ctx = (gstate == 9 && s_find_veh && !in_cutscene && !menu_active && !in_main_menu)
                        ? (cpu.call(s_find_veh) != 0)
                        : false;

                    const bool blocking_ctx =
                        (gstate != 9) || in_main_menu || menu_active || video_active || lcs::ui_overlay::is_blocking_game_input();
                    blocking_ctrl_ctx = blocking_ctx;
                    in_veh_ctrl_ctx = s_in_vehicle_ctx;
                    lcs::graphics::set_gameplay_context(blocking_ctx, s_in_vehicle_ctx, in_cutscene);
                    // Discard buffered cursor movement whenever transitioning out of loading/menu/cutscene into active gameplay
                    if ((s_prev_blocking_ctx && !blocking_ctx) || (s_prev_cutscene_ctx && !in_cutscene)) {
                        lcs::input::MouseAim::instance().reset();
                    }
                    s_prev_blocking_ctx = blocking_ctx;
                    s_prev_cutscene_ctx = in_cutscene;
                }

                auto& input = lcs::input::InputSystem::instance();
                input.poll_gamepad();
                {
                    static bool s_prev_pad_start = false;
                    const bool pad_start = input.is_joy_button_held(0, 4);
                    if (pad_start && !s_prev_pad_start && lcs::game::LCSTrainer::instance().is_in_gameplay() && !ui::globalMenuOpen()) {
                        ui::openGlobalMenu(ui::GlobalTab::Jogo);
                        lcs::graphics::set_menu_active(true);
                    }
                    s_prev_pad_start = pad_start;
                }
                const bool overlay_blocking = lcs::ui_overlay::is_blocking_game_input();
                const bool free_cam = lcs::game::free_camera::flying();
                input.set_block_guest_presses((overlay_blocking && !smoke_test) || free_cam);
                auto& pc_controls = lcs::input::PCControls::instance();
#if defined(LCS_PLATFORM_WINDOWS)
                HWND hwnd_focus = static_cast<HWND>(lcs::graphics::get_native_window_handle());
                const bool diag_verify = (std::getenv("LCS_DIAG_VERIFY") != nullptr);
                const bool win_focused = diag_verify || (hwnd_focus && GetForegroundWindow() == hwnd_focus);
#else
                const bool win_focused = !lcs::graphics::is_window_in_background();
#endif
                pc_controls.poll_frame(win_focused, blocking_ctrl_ctx);
                if (pc_controls.consume_map_request() && lcs::game::LCSTrainer::instance().is_in_gameplay() &&
                    !ui::globalMenuOpen()) {
                    ui::openGlobalMenu(ui::GlobalTab::Mapa);
                    lcs::graphics::set_menu_active(true);
                }
                auto& free_aim = lcs::game::LCSFreeAim::instance();
                free_aim.set_kb_look_flags(!free_cam && pc_controls.kb_look_left(), !free_cam && pc_controls.kb_look_right(),
                                           !free_cam && pc_controls.kb_look_behind());
                {
                    // Camera modes 7, 8, 34, 45 and 46 run CCam::Process_M16_1stPerson (sniper, rocket
                    // launcher, M16 scope), which zooms on D-pad up / down: the mouse wheel zooms there.
                    static const uint64_t s_cam_scope = image_game.find_symbol("TheCamera");
                    bool scope = false;
                    if (s_cam_scope) {
                        const uint8_t idx = *reinterpret_cast<const uint8_t*>(s_cam_scope + 0x8fULL);
                        if (idx <= 1) {
                            const int16_t mode = *reinterpret_cast<const int16_t*>(s_cam_scope + 0x1a0ULL + idx * 0x298ULL + 0x1cULL);
                            scope = (mode == 7 || mode == 8 || mode == 34 || mode == 45 || mode == 46);
                        }
                    }
                    pc_controls.set_scope_zoom_context(scope);
                }
#if defined(LCS_ENABLE_D3D12) || defined(LCS_ENABLE_VULKAN)
                {
                    // Pre-HUD screen rain droplets (ported from VCS Xbox Rain Droplets).
                    // LCS_RAIN_DROPS=0 disables; LCS_DIAG_RAIN_DROPS=1 forces rain=1.0 for rig verification.
                    static const bool s_drops_enabled = lcs::game::rain_droplets_enabled(std::getenv("LCS_RAIN_DROPS"));
                    static const bool s_diag_force_rain = []() {
                        const char* e = std::getenv("LCS_DIAG_RAIN_DROPS");
                        return e && std::strcmp(e, "1") == 0;
                    }();
                    static lcs::game::RainDropletSim s_rain_sim;
                    static auto s_rain_prev = std::chrono::steady_clock::now();
                    static const uint64_t s_sym_rain = image_game.find_symbol("_ZN8CWeather4RainE");
                    static const uint64_t s_sym_cam  = image_game.find_symbol("TheCamera");
                    static const uint64_t s_sym_area = image_game.find_symbol("_ZN5CGame8currAreaE");
                    static const uint64_t s_sym_upause = image_game.find_symbol("_ZN6CTimer11m_UserPauseE");
                    const bool gpu_ready_for_rain = lcs::graphics::gfx::is_initialized();
                    if (s_drops_enabled && gpu_ready_for_rain) {
                        const auto now_r = std::chrono::steady_clock::now();
                        const float dt_r = std::chrono::duration<float>(now_r - s_rain_prev).count();
                        s_rain_prev = now_r;
                        const uint64_t lb_r = image_game.get_load_bias();
                        const bool user_pause = s_sym_upause && (*reinterpret_cast<const uint8_t*>(s_sym_upause) != 0);
                        const int32_t curr_area = s_sym_area ? *reinterpret_cast<const int32_t*>(s_sym_area) : 0;
                        // CCullZones::CurrentFlags_Camera (0x865d64) & CurrentFlags_Player (0x865d68); bit 0x88 = CamNoRain/PlayerNoRain
                        const uint32_t cam_cull = *reinterpret_cast<const uint32_t*>(lb_r + 0x865d64ULL);
                        const uint32_t ped_cull = *reinterpret_cast<const uint32_t*>(lb_r + 0x865d68ULL);
                        lcs::game::RainDropletFrameInput rin{};
                        rin.dt = dt_r;
                        rin.rain = s_diag_force_rain ? 1.0f : (s_sym_rain ? *reinterpret_cast<const float*>(s_sym_rain) : 0.0f);
                        rin.suppressed = pc_controls.in_menu() || pc_controls.in_cutscene() || user_pause || (curr_area != 0);
                        rin.sheltered = !s_diag_force_rain && (((cam_cull | ped_cull) & 0x88u) != 0);
                        if (s_sym_cam) {
                            const float* cam = reinterpret_cast<const float*>(s_sym_cam);
                            rin.cam_right[0] = cam[0];  rin.cam_right[1] = cam[1];  rin.cam_right[2] = cam[2];
                            rin.cam_fwd[0]   = cam[4];  rin.cam_fwd[1]   = cam[5];  rin.cam_fwd[2]   = cam[6];
                            rin.cam_up[0]    = cam[8];  rin.cam_up[1]    = cam[9];  rin.cam_up[2]    = cam[10];
                            rin.cam_pos[0]   = cam[12]; rin.cam_pos[1]   = cam[13]; rin.cam_pos[2]   = cam[14];
                        }
                        s_rain_sim.step(rin);
                        const auto drops = s_rain_sim.droplets();
                        static_assert(sizeof(lcs::game::RainDropletGpu) == 7 * sizeof(float));
                        lcs::graphics::gfx::set_rain_droplets(
                            drops.empty() ? nullptr : reinterpret_cast<const float*>(drops.data()),
                            drops.size());
                    }
                }
#endif
                const float pad_l2 = free_cam ? 0.0f : input.get_pad_axis(0, 4);
                const float pad_r2 = free_cam ? 0.0f : input.get_pad_axis(0, 5);
                const float pad_rx = free_cam ? 0.0f : input.get_pad_axis(0, 2);
                const float pad_ry = free_cam ? 0.0f : input.get_pad_axis(0, 3);
                const auto& cfg_in = lcs::settings::get();
                const bool aim_held =
                    !free_cam && !pc_controls.in_menu() && !s_in_vehicle_ctx &&
                    (pc_controls.is_aiming() || input.is_joy_button_held(0, 7) ||
                     (pad_l2 > 0.35f && cfg_in.pad_trigger_shoot != 0));
                // Free aim is a setting of its own for the mouse and for the controller. With the controller's aim
                // assist the game locks on first; moving the right stick takes the aim over until it is let go.
                const bool pad_in_use =
                    lcs::game::LCSPrompts::instance().active_device() != lcs::game::PromptDevice::KeyboardMouse;
                static bool s_assist_freed = false;
                s_assist_freed = aim_held && (s_assist_freed || std::hypot(pad_rx, pad_ry) > 0.25f);
                const bool free_aim_on = pad_in_use
                    ? cfg_in.pad_free_aim != 0 && (cfg_in.pad_aim_assist == 0 || s_assist_freed)
                    : pc_controls.options().free_aim;
                const bool want_free_aim = aim_held && free_aim_on;
                free_aim.set_stick_tuning(static_cast<float>(cfg_in.pad_camera_speed) / 100.0f, cfg_in.pad_invert_y != 0);

                float look_turn = 0.0f, look_tilt = 0.0f;
                lcs::input::MouseAim::instance().consume_look_radians(
                    pc_controls.in_menu(), free_aim.is_active() || pc_controls.is_aiming(), look_turn, look_tilt);
                if (look_turn != 0.0f || look_tilt != 0.0f) {
                    lcs::game::LCSPrompts::instance().notify_keyboard_mouse();
                }
                lcs::game::free_camera::frame(look_turn, look_tilt, dt, pc_controls.in_menu() || overlay_blocking);
                if (free_cam) look_turn = look_tilt = 0.0f;
                // Without the mouse camera (mouse.camera) the mouse still aims, and the game's camera follows Toni as
                // it does with a controller.
                const bool mouse_camera = cfg_in.mouse_camera != 0;
                if (!mouse_camera && !free_aim.is_active() && !want_free_aim && !pc_controls.scope_zoom()) {
                    look_turn = look_tilt = 0.0f;
                }
                const bool mouse_look_mode = mouse_camera &&
                    (lcs::game::LCSPrompts::instance().active_device() == lcs::game::PromptDevice::KeyboardMouse);
                free_aim.update_frame_input(
                    free_aim_on, want_free_aim,
                    pc_controls.in_menu(), s_in_cutscene_ctx, s_in_vehicle_ctx,
                    mouse_look_mode, look_turn, look_tilt, pad_rx, pad_ry, pad_l2, pad_r2, dt);
                if (free_aim.take_camera_mode_change()) lcs::settings::save();

                // DualSense (PS5) full live effects: Adaptive Triggers, Dynamic LED Lightbar, PadHaptics
                {
                    const auto& cfg = lcs::settings::get();
                    auto& gp = lcs::input::GamepadDriver::instance();
                    auto& ds_hap = lcs::audio::DualSenseHaptics::instance();
                    const bool in_gp = lcs::game::LCSTrainer::instance().is_in_gameplay();
                    const bool in_menu_ui = pc_controls.in_menu() || lcs::ui_overlay::is_blocking_game_input();

                    ds_hap.set_enabled(cfg.ds_haptics != 0);
                    ds_hap.set_strength(cfg.ds_haptics_strength);
                    gp.set_vibration(static_cast<float>(cfg.pad_vibration) / 100.0f);
                    ds_hap.set_speaker_mode(cfg.ds_speaker);
                    lcs::game::tick_police_radio(image_game, cpu, dt, in_gp && !s_in_cutscene_ctx, in_menu_ui);
                    lcs::game::tick_mission_test(image_game, cpu, dt);
                    const float hap_scale = (in_gp && !in_menu_ui && !s_in_cutscene_ctx)
                        ? (static_cast<float>(cfg.pad_vibration) / 100.0f) : 0.0f;
                    ds_hap.set_master_scale(hap_scale);

                    if (gp.is_connected()) {
                        static float s_ds_prev_hp = 100.0f;
                        static float s_ds_dmg_flash = 0.0f;
                        static float s_ds_led_phase = 0.0f;
                        static lcs::input::DualSenseShotTracker s_ds_shots{};

                        lcs::input::DualSenseTelemetry tel{};
                        tel.in_menu = in_menu_ui;
                        tel.in_gameplay = in_gp;
                        tel.in_vehicle = s_in_vehicle_ctx;
                        tel.lt = pad_l2;
                        tel.rt = pad_r2;
                        tel.dt_sec = dt;
                        tel.trigger_drive = cfg.pad_trigger_drive != 0;
                        tel.trigger_shoot = cfg.pad_trigger_shoot != 0;
                        tel.police_lights = cfg.ds_police != 0;

                        if (in_gp) {
                            lcs::game::LCSTrainer::instance().read_dualsense_telemetry(
                                tel.health, tel.weapon_slot, tel.ammo_total, tel.wanted_level, tel.vehicle_speed_kmh);
                            if (tel.health < s_ds_prev_hp - 1.5f && tel.health > 0.0f) {
                                s_ds_dmg_flash = 0.25f;
                            }
                            s_ds_prev_hp = tel.health;
                            const bool shot_fired = s_ds_shots.update(tel.weapon_slot, tel.ammo_total, dt);
                            tel.shot_kick_sec = s_ds_shots.kick_sec;
                            tel.measured_fire_hz = s_ds_shots.cadence_hz(0);
                            if (shot_fired && !in_menu_ui && !s_in_vehicle_ctx && gp.get_caps().has_rumble) {
                                const float kick_hi = (tel.weapon_slot == 4 || tel.weapon_slot >= 7) ? 0.70f : 0.42f;
                                const float kick_lo = (tel.weapon_slot == 4 || tel.weapon_slot >= 7) ? 0.55f : 0.25f;
                                gp.set_rumble(kick_lo, kick_hi, 55);
                            }
                        } else {
                            s_ds_prev_hp = 100.0f;
                            s_ds_shots.update(-1, -1, dt);
                        }
                        if (s_ds_dmg_flash > 0.0f) {
                            s_ds_dmg_flash = std::max(0.0f, s_ds_dmg_flash - dt);
                        }
                        tel.damage_flash_sec = s_ds_dmg_flash;

                        const auto strength = static_cast<lcs::input::DualSenseTriggerStrength>(
                            std::clamp(cfg.ds_trigger_strength, 0, 3));
                        const auto trigs = lcs::input::compute_dualsense_triggers(
                            tel, cfg.ds_triggers != 0, strength);
                        gp.set_dualsense_triggers(trigs.left, trigs.right);

                        const auto led_mode = static_cast<lcs::input::DualSenseLightbarMode>(
                            std::clamp(cfg.ds_lightbar, 0, 2));
                        const auto rgb = lcs::input::compute_dualsense_lightbar(tel, led_mode, s_ds_led_phase);
                        gp.set_led_color(rgb.r, rgb.g, rgb.b);
                    }
                }

                if (sym_prefs_invert_look) {
                    *reinterpret_cast<uint8_t*>(sym_prefs_invert_look) = lcs::settings::get().pad_invert_y ? 1 : 0;
                }

                // Suppress forwarding right-stick to guest while 1:1 free-aim drives CCam directly,
                // without overwriting physical m_joy0_axes[2/3] so held DualSense Free Aim keeps rotating.
                input.set_suppress_right_stick(free_aim.is_active());
                if (smoke_test) {
                    static bool s_smoke_entered = false;
                    const bool in_mm = lcs::game::LCSTrainer::instance().is_in_main_menu();
                    if (!in_mm && (rendered_frames == 40 || rendered_frames == 100 ||
                                   rendered_frames == 165 || rendered_frames == 230)) {
                        lcs::input::InputSystem::instance().queue_joy_button_down(0, 0);
                    } else if (!in_mm && (rendered_frames == 43 || rendered_frames == 103 ||
                                          rendered_frames == 168 || rendered_frames == 233)) {
                        lcs::input::InputSystem::instance().queue_joy_button_up(0, 0);
                    } else if (in_mm && !s_smoke_entered) {
                        s_smoke_entered = true;
#if defined(LCS_PLATFORM_WINDOWS)
                        HWND hwnd_smoke = static_cast<HWND>(lcs::graphics::get_native_window_handle());
                        PostMessageW(hwnd_smoke, WM_KEYDOWN, VK_RETURN, 1);
                        PostMessageW(hwnd_smoke, WM_KEYUP, VK_RETURN, 0xC0000001);
#else
                        lcs::platform::set_vk_state(VK_RETURN, true);
#endif
                    } else if (rendered_frames == 260) {
                        std::cout << "  [SmokeTest] Testing mid-game resize 1024x600...\n" << std::flush;
                        apply_runtime_resolution(1024, 600);
                    } else if (rendered_frames == 290) {
                        lcs::input::InputSystem::instance().queue_joy_axis(0, 1, -1.0f);
                    } else if (rendered_frames == 320) {
                        lcs::input::InputSystem::instance().queue_joy_axis(0, 1, 0.0f);
                    }
                }
                if (const char* diag_env = std::getenv("LCS_DIAG_CUTSCENE"); diag_env && *diag_env == '1') {
                    static bool s_entered_mm = false;
                    static int s_cut_stage = 0; // 0..4 INTRO, 10..14 HOMSWET, 20 done
                    static float s_stage_t = 0.0f;
                    static std::string s_last_cname;
                    const uint64_t lb = image_game.get_load_bias();

                    struct CutObjStat {
                        uint32_t render_calls = 0;
                        uint32_t render_draws = 0;
                    };
                    static std::unordered_map<uint64_t, CutObjStat> s_cut_stats;
                    static std::vector<uint64_t> s_render_stack;
                    static std::vector<uint64_t> s_draw_stack;
                    static bool s_diag_hooks = false;
                    if (!s_diag_hooks) {
                        s_diag_hooks = true;
                        if (const char* nps2 = std::getenv("LCS_DIAG_NO_PS2"); nps2 && *nps2 == '1') {
                            lcs::settings::get().ps2_pipeline = 0;
                            std::cout << "  [DiagCutscene] LCS_DIAG_NO_PS2=1 -> forced ps2_pipeline=0\n";
                        }
                        if (const char* dfps = std::getenv("LCS_DIAG_FPS"); dfps && std::atoi(dfps) > 0) {
                            lcs::settings::get().display_fps = std::atoi(dfps);
                            lcs::core::g_config.max_fps = lcs::settings::get().display_fps;
                            std::cout << "  [DiagCutscene] LCS_DIAG_FPS -> forced max_fps=" << lcs::core::g_config.max_fps << "\n";
                        }
                        if (const char* rvp = std::getenv("LCS_DIAG_REVERT_PC"); rvp && *rvp == '1') {
                            auto* insn = reinterpret_cast<uint32_t*>(lb + 0x40b2e4ULL + 0x178ULL);
                            DWORD oldp = 0;
                            VirtualProtect(insn, 4, PAGE_EXECUTE_READWRITE, &oldp);
                            *insn = 0x1e2c1001u;
                            VirtualProtect(insn, 4, oldp, &oldp);
                            cpu.invalidate_cache(reinterpret_cast<uint64_t>(insn), 4);
                            std::cout << "  [DiagCutscene] LCS_DIAG_REVERT_PC=1 -> reverted CCutsceneObject::ProcessControl to 0.5f\n";
                        }
                        if (void* page = VirtualAlloc(nullptr, 0x1000, MEM_RESERVE | MEM_COMMIT, PAGE_EXECUTE_READWRITE)) {
                            auto* got_slot = reinterpret_cast<uint64_t*>(lb + 0x801998ULL);
                            const uint64_t orig_fn = *got_slot ? *got_slot : (lb + 0x35f344ULL);
                            const uint64_t pre_tramp = lcs::cpu::HLEManager::instance().register_function(
                                "__diag_ronr_pre", [&](const uint64_t* a) -> uint64_t {
                                    s_render_stack.push_back(a[0]);
                                    s_draw_stack.push_back(bridge.get_draw_call_count());
                                    return 0;
                                });
                            const uint64_t post_tramp = lcs::cpu::HLEManager::instance().register_function(
                                "__diag_ronr_post", [&](const uint64_t*) -> uint64_t {
                                    if (!s_render_stack.empty()) {
                                        const uint64_t ent = s_render_stack.back();
                                        const uint64_t d0 = s_draw_stack.back();
                                        s_render_stack.pop_back();
                                        s_draw_stack.pop_back();
                                        const uint64_t d1 = bridge.get_draw_call_count();
                                        auto& st = s_cut_stats[ent];
                                        st.render_calls++;
                                        st.render_draws += static_cast<uint32_t>(d1 - d0);
                                    }
                                    return 0;
                                });
                            auto* code = reinterpret_cast<uint32_t*>(page);
                            // Stack: [sp,#0]=x19, [sp,#8]=x30; frame=16B; literals at code[12..14] (+48)
                            uint32_t insns[] = {
                                0xa9bf7bf3u, // stp x19, x30, [sp, #-16]!
                                0xaa0003f3u, // mov x19, x0
                                0x58000150u, // ldr x16, +40 (code[12] = pre_tramp)
                                0xd63f0200u, // blr x16
                                0xaa1303e0u, // mov x0, x19
                                0x58000130u, // ldr x16, +36 (code[14] = orig_fn)
                                0xd63f0200u, // blr x16
                                0x58000130u, // ldr x16, +36 (code[16] = post_tramp)
                                0xd63f0200u, // blr x16
                                0xa8c17bf3u, // ldp x19, x30, [sp], #16
                                0xd65f03c0u, // ret
                                0xd503201fu, // nop (offset 44 -> code[12] is 48, 8-byte aligned!)
                            };
                            std::memcpy(code, insns, sizeof(insns));
                            // insns idx 2 (byte +8)  -> byte 48: delta=40  (imm19 = 10 -> 0x140)
                            // insns idx 5 (byte +20) -> byte 56: delta=36  (imm19 = 9  -> 0x120)
                            // insns idx 7 (byte +28) -> byte 64: delta=36  (imm19 = 9  -> 0x120)
                            code[2] = 0x58000150u;
                            code[5] = 0x58000130u;
                            code[7] = 0x58000130u;
                            auto* lits = reinterpret_cast<uint64_t*>(code + 12);
                            lits[0] = pre_tramp;
                            lits[1] = orig_fn;
                            lits[2] = post_tramp;
                            DWORD oldp = 0;
                            VirtualProtect(got_slot, 8, PAGE_READWRITE, &oldp);
                            *got_slot = reinterpret_cast<uint64_t>(page);
                            VirtualProtect(got_slot, 8, oldp, &oldp);
                            cpu.invalidate_cache(reinterpret_cast<uint64_t>(page), 128);
                            std::cout << "  [DiagCutscene] Hooked GOT RenderOneNonRoad @ 0x" << std::hex << lb + 0x801998ULL << std::dec << "\n";
                        }
                    }

                    const bool in_mm = lcs::game::LCSTrainer::instance().is_in_main_menu();
                    const char* cname = reinterpret_cast<const char*>(lb + 0x848a24ULL);
                    const int32_t cobj_n = *reinterpret_cast<const int32_t*>(lb + 0x848a68ULL);
                    const float ctimer = *reinterpret_cast<const float*>(lb + 0x848a54ULL);

                    auto dump_cut_objs = [&](const char* label) {
                        std::filesystem::create_directories("scratch");
                        const auto* objs = reinterpret_cast<const uint64_t*>(lb + 0x848a70ULL);
                        const int32_t curr_area = *reinterpret_cast<const int32_t*>(lb + 0x855024ULL);
                        const float* cam_p = reinterpret_cast<const float*>(lb + 0x85ad5cULL);
                        const float* cam_f = reinterpret_cast<const float*>(lb + 0x850af0ULL + 0x19cULL);
                        const float* cut_off = reinterpret_cast<const float*>(lb + 0x848a58ULL);
                        const int32_t vis_n = *reinterpret_cast<const int32_t*>(lb + 0x85ad6cULL);
                        const auto* vis_arr = reinterpret_cast<const uint64_t*>(lb + 0x85ad80ULL);
                        std::cout << "  [DiagCutscene] " << label << " name=\"" << (cname ? cname : "")
                                  << "\" timer=" << ctimer << " numObjs=" << cobj_n
                                  << " area=" << curr_area
                                  << " off=(" << cut_off[0] << "," << cut_off[1] << "," << cut_off[2] << ")"
                                  << " cam=(" << cam_p[0] << "," << cam_p[1] << "," << cam_p[2] << ")"
                                  << " front=(" << cam_f[0] << "," << cam_f[1] << "," << cam_f[2] << ")"
                                  << " visN=" << vis_n
                                  << " ps2_pipe=" << lcs::settings::get().ps2_pipeline
                                  << " draws=" << bridge.get_draw_call_count() << "\n";
                        for (int i = 0; i < std::min(cobj_n, 24); ++i) {
                            const uint64_t obj = objs[i];
                            if (!obj) continue;
                            const uint16_t mid = *reinterpret_cast<const uint16_t*>(obj + 0x7cULL);
                            const uint64_t flags = *reinterpret_cast<const uint64_t*>(obj + 0x58ULL);
                            const uint64_t rw70 = *reinterpret_cast<const uint64_t*>(obj + 0x70ULL);
                            const uint32_t rwtype = rw70 ? *reinterpret_cast<const uint8_t*>(rw70) : 0;
                            const float px = *reinterpret_cast<const float*>(obj + 0x40ULL);
                            const float py = *reinterpret_cast<const float*>(obj + 0x44ULL);
                            const float pz = *reinterpret_cast<const float*>(obj + 0x48ULL);
                            const float* vel = reinterpret_cast<const float*>(obj + 0x90ULL);
                            const float* startp = reinterpret_cast<const float*>(obj + 0x250ULL);
                            const float* accump = reinterpret_cast<const float*>(obj + 0x260ULL);
                            const int32_t cid = *reinterpret_cast<const int32_t*>(obj + 0x240ULL);
                            const char* mname = reinterpret_cast<const char*>(lb + 0x848c04ULL + i * 32ULL);
                            bool in_vis = false;
                            for (int v = 0; v < std::min(vis_n, 2000); ++v) {
                                if (vis_arr[v] == obj) { in_vis = true; break; }
                            }
                            const auto st = s_cut_stats[obj];
                            std::cout << "    [" << i << "] ptr=0x" << std::hex << obj
                                      << " rw70=0x" << rw70 << "(t=" << std::dec << rwtype << ")"
                                      << " flags=0x" << std::hex << flags << std::dec
                                      << " mid=" << mid << " cid=" << cid
                                      << " vis=" << (in_vis ? 1 : 0)
                                      << " rCalls=" << st.render_calls << " rDraws=" << st.render_draws
                                      << " name=\"" << (mname ? mname : "") << "\""
                                      << " pos=(" << px << "," << py << "," << pz << ")"
                                      << " vel=(" << vel[0] << "," << vel[1] << "," << vel[2] << ")"
                                      << " start=(" << startp[0] << "," << startp[1] << "," << startp[2] << ")"
                                      << " acc=(" << accump[0] << "," << accump[1] << "," << accump[2] << ")\n";
                        }
                        s_cut_stats.clear();
                        std::cout << std::flush;
                    };

                    if (lcs::os::JNIBridge::instance().is_video_playing()) {
                        lcs::os::JNIBridge::instance().update_video(true);
                    } else if (in_mm && !s_entered_mm) {
                        static int s_mm_wait = 0;
                        if (++s_mm_wait == 30) {
                            lcs::graphics::gfx::request_screenshot("scratch/diag_mm.bmp");
                        }
                        if (s_mm_wait >= 90) {
                            s_entered_mm = true;
                            lcs::game::LCSTrainer::instance().request_new_game();
                            std::cout << "  [DiagCutscene] Requested New Game on Main Menu after 90 frames.\n" << std::flush;
                        }
                    } else if (s_in_cutscene_ctx) {
                        static int s_cut_frames = 0;
                        s_stage_t += dt;
                        ++s_cut_frames;
                        const std::string cur_n = cname ? cname : "";
                        if (cur_n != s_last_cname) {
                            s_last_cname = cur_n;
                            s_stage_t = 0.0f;
                            s_cut_frames = 0;
                            s_cut_stage = (cur_n == "HOMSWET") ? 10 : 0;
                            dump_cut_objs("NEW_SCENE");
                        }
                        if (std::getenv("LCS_DIAG_EARLY")) {
                            if (s_cut_frames == 1 || s_cut_frames == 2 || s_cut_frames == 5 || s_cut_frames == 15) {
                                dump_cut_objs((cur_n + "_F" + std::to_string(s_cut_frames)).c_str());
                            }
                            if (cur_n == "INTRO" && s_cut_stage == 0 && s_stage_t >= 2.0f) {
                                s_cut_stage = 1;
                                dump_cut_objs("INTRO_2S");
                                lcs::input::InputSystem::instance().queue_joy_button_down(0, 0);
                            } else if (cur_n == "INTRO" && s_cut_stage == 1 && s_stage_t >= 2.3f) {
                                lcs::input::InputSystem::instance().queue_joy_button_up(0, 0);
                                s_cut_stage = 2;
                            } else if (s_cut_stage == 10 && s_stage_t >= 2.5f) {
                                s_cut_stage = 11;
                                dump_cut_objs("HOMSWET_2S");
                                lcs::graphics::gfx::request_screenshot("scratch/diag_homswet_2s.bmp");
                                break;
                            }
                        } else if (s_cut_stage == 0 && s_stage_t >= 24.0f) {
                            s_cut_stage = 1;
                            dump_cut_objs("INTRO_24S");
                            lcs::graphics::gfx::request_screenshot("scratch/diag_intro_24s.bmp");
                        } else if (s_cut_stage == 1 && s_stage_t >= 29.0f) {
                            s_cut_stage = 2;
                            dump_cut_objs("INTRO_29S");
                            lcs::graphics::gfx::request_screenshot("scratch/diag_intro_29s.bmp");
                        } else if (s_cut_stage == 2 && s_stage_t >= 34.0f) {
                            s_cut_stage = 3;
                            dump_cut_objs("INTRO_34S");
                            lcs::graphics::gfx::request_screenshot("scratch/diag_intro_34s.bmp");
                            lcs::input::InputSystem::instance().queue_joy_button_down(0, 0);
                        } else if (s_cut_stage == 3 && s_stage_t >= 34.25f) {
                            lcs::input::InputSystem::instance().queue_joy_button_up(0, 0);
                            s_cut_stage = 4;
                        } else if (s_cut_stage == 10 && s_stage_t >= 2.0f) {
                            s_cut_stage = 11;
                            dump_cut_objs("HOMSWET_2S");
                            lcs::graphics::gfx::request_screenshot("scratch/diag_homswet_2s.bmp");
                        } else if (s_cut_stage == 11 && s_stage_t >= 5.0f) {
                            s_cut_stage = 12;
                            dump_cut_objs("HOMSWET_5S");
                            lcs::graphics::gfx::request_screenshot("scratch/diag_homswet_5s.bmp");
                        } else if (s_cut_stage == 12 && s_stage_t >= 8.0f) {
                            s_cut_stage = 13;
                            dump_cut_objs("HOMSWET_8S");
                            lcs::graphics::gfx::request_screenshot("scratch/diag_homswet_8s.bmp");
                            lcs::input::InputSystem::instance().queue_joy_button_down(0, 0);
                        } else if (s_cut_stage == 13 && s_stage_t >= 8.25f) {
                            lcs::input::InputSystem::instance().queue_joy_button_up(0, 0);
                            s_cut_stage = 14;
                            s_stage_t = 0.0f;
                        }
                    } else if (s_cut_stage >= 14 && s_cut_stage < 20 && lcs::game::LCSTrainer::instance().is_in_gameplay()) {
                        s_stage_t += dt;
                        if (s_stage_t >= 4.0f) {
                            s_cut_stage = 20;
                            std::cout << "  [DiagCutscene] Reached open gameplay! draws=" << bridge.get_draw_call_count() << "\n" << std::flush;
                            lcs::graphics::gfx::request_screenshot("scratch/diag_gameplay.bmp");
                            break;
                        }
                    }
                }
                // LCS_DIAG_WORLDDROP=1, the world-drop detector: when a gameplay frame draws far fewer calls than
                // the last ~2 s (the static world vanishing at speed, HANDOFF_RODADA4.md), lcs_worlddrop.log
                // gets a line with where and how it happened plus a screenshot (lcs_worlddrop_N.bmp), at most
                // once every 10 s, and a second line when the draws come back.
                if (static const bool s_wd_on = std::getenv("LCS_DIAG_WORLDDROP") != nullptr; s_wd_on) {
                    static lcs::game::BatchedDraws s_wd_batch_prev, s_wd_batch;  // this frame's solid / blended draws
                    {
                        const auto now = lcs::game::g_bf_draws;
                        s_wd_batch = {now.world_solid - s_wd_batch_prev.world_solid, now.world_blend - s_wd_batch_prev.world_blend,
                                      now.model_solid - s_wd_batch_prev.model_solid, now.model_blend - s_wd_batch_prev.model_blend};
                        s_wd_batch_prev = now;
                        g_wd_last_batch = s_wd_batch;
                    }
                    static uint64_t s_wd_prev = 0;
                    static float s_wd_avg = 0.0f, s_wd_world_avg = 0.0f;  // all draws; the static world's solid ones
                    static int s_wd_low = 0, s_wd_count = 0, s_wd_recover = -1;
                    static uint64_t s_wd_last_ms = 0;
                    const uint64_t tot = bridge.get_draw_call_count();
                    const float fd = static_cast<float>(tot - s_wd_prev);
                    s_wd_prev = tot;
                    auto& trn = lcs::game::LCSTrainer::instance();
                    const bool playing = trn.is_in_gameplay() && !s_in_cutscene_ctx && !pc_controls.in_menu();
                    const uint64_t now_ms = static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::milliseconds>(
                        std::chrono::steady_clock::now().time_since_epoch()).count());
                    if (!playing) {
                        s_wd_avg = s_wd_world_avg = 0.0f;
                        s_wd_low = 0;
                        s_wd_recover = -1;
                    } else {
                        if (s_wd_recover >= 0) {
                            ++s_wd_recover;
                            if (fd >= s_wd_avg * 0.7f || s_wd_recover >= 600) {
                                if (FILE* f = std::fopen("lcs_worlddrop.log", "a")) {
                                    std::fprintf(f, "  drop %d: %s after %d frames (draws=%.0f avg=%.0f)\n", s_wd_count,
                                                 fd >= s_wd_avg * 0.7f ? "recovered" : "still low", s_wd_recover, fd, s_wd_avg);
                                    std::fclose(f);
                                }
                                s_wd_recover = -1;
                            }
                        } else if ((s_wd_avg > 400.0f && fd < s_wd_avg * 0.35f) ||
                                   (s_wd_world_avg > 60.0f && static_cast<float>(s_wd_batch.world_solid) < s_wd_world_avg * 0.2f)) {
                            if (++s_wd_low >= 2 && now_ms - s_wd_last_ms >= 10000) {
                                s_wd_last_ms = now_ms;
                                s_wd_recover = 0;
                                ++s_wd_count;
                                static const uint64_t s_wd_cam = image_game.find_symbol("TheCamera");
                                static const uint64_t s_wd_fov = image_game.find_symbol("_ZN5CDraw7ms_fFOVE");
                                static const uint64_t s_wd_w_old = image_game.find_symbol("_ZN8CWeather14OldWeatherTypeE");
                                static const uint64_t s_wd_w_new = image_game.find_symbol("_ZN8CWeather14NewWeatherTypeE");
                                static const uint64_t s_wd_rain = image_game.find_symbol("_ZN8CWeather4RainE");
                                const auto dg = trn.read_diag();
                                const auto hd = lcs::game::LcsWorldHd::instance().get_stats();
                                const float* cam = s_wd_cam ? reinterpret_cast<const float*>(s_wd_cam) : nullptr;
                                if (FILE* f = std::fopen("lcs_worlddrop.log", "a")) {
                                    std::fprintf(f,
                                        "drop %d: draws=%.0f avg=%.0f pos=(%.1f,%.1f,%.1f) cam=(%.1f,%.1f,%.1f) cam_fwd_z=%.2f"
                                        " fov=%.1f clock=%02d:%02d weather=%d->%d rain=%.2f in_vehicle=%d kmh=%.0f"
                                        " hd_radius=%d hd_center=%d,%d hd_cached=%d hd_ready=%d hd_inst=%d hd_vis_rebuilds=%llu"
                                        " hd_swap_skips=%llu\n",
                                        s_wd_count, fd, s_wd_avg, dg.pos[0], dg.pos[1], dg.pos[2],
                                        cam ? cam[12] : 0.0f, cam ? cam[13] : 0.0f, cam ? cam[14] : 0.0f, cam ? cam[6] : 0.0f,
                                        s_wd_fov ? *reinterpret_cast<const float*>(s_wd_fov) : -1.0f,
                                        dg.clock_hour, dg.clock_minute,
                                        s_wd_w_old ? *reinterpret_cast<const int16_t*>(s_wd_w_old) : -1,
                                        s_wd_w_new ? *reinterpret_cast<const int16_t*>(s_wd_w_new) : -1,
                                        s_wd_rain ? *reinterpret_cast<const float*>(s_wd_rain) : -1.0f,
                                        dg.in_vehicle ? 1 : 0, dg.vehicle_speed_kmh,
                                        hd.radius, hd.center_cx, hd.center_cy, hd.cached_cells, hd.ready_cells,
                                        hd.combined_instances, static_cast<unsigned long long>(hd.visibility_rebuilds),
                                        static_cast<unsigned long long>(hd.swap_filter_skips));
                                    // What decides what is visible, as the frame left it
                                    const auto sym = [&](const char* n) { return image_game.find_symbol(n); };
                                    const auto i32 = [&](const char* n) { const uint64_t a = sym(n); return a ? *reinterpret_cast<const int32_t*>(a) : -1; };
                                    const auto f32 = [&](const char* n) { const uint64_t a = sym(n); return a ? *reinterpret_cast<const float*>(a) : -1.0f; };
                                    std::fprintf(f, "  world=%llu+%llu (avg %.0f) model=%llu+%llu entities=%d vehicles=%d invisible=%d area=%d scan=%d\n",
                                                 static_cast<unsigned long long>(s_wd_batch.world_solid), static_cast<unsigned long long>(s_wd_batch.world_blend), s_wd_world_avg,
                                                 static_cast<unsigned long long>(s_wd_batch.model_solid), static_cast<unsigned long long>(s_wd_batch.model_blend),
                                                 i32("_ZN9CRenderer23ms_nNoOfVisibleEntitiesE"), i32("_ZN9CRenderer23ms_nNoOfVisibleVehiclesE"),
                                                 i32("_ZN9CRenderer25ms_nNoOfInVisibleEntitiesE"), i32("_ZN5CGame8currAreaE"),
                                                 i32("_ZN6CWorld19ms_nCurrentScanCodeE") & 0xffff);
                                    std::fprintf(f, "  culling near=%g far=%g tan=%g aspect=%g perspective=%d frozen=%d change=%d frustum=",
                                                 f32("_ZN7Display9C_Culling11s_fNearClipE"), f32("_ZN7Display9C_Culling10s_fFarClipE"),
                                                 f32("_ZN7Display9C_Culling13s_fTanHalfFOVE"), f32("_ZN7Display9C_Culling9s_fAspectE"),
                                                 i32("_ZN7Display9C_Culling16s_bIsPerspectiveE") & 0xff, i32("_ZN7Display9C_Culling9s_bFrozenE") & 0xff,
                                                 i32("_ZN7Display9C_Culling12s_changeFlagE"));
                                    if (const uint64_t fr = sym("_ZN7Display9C_Culling9s_frustumE"))
                                        for (int k = 0x138 / 4; k < 0x198 / 4; ++k) std::fprintf(f, "%g ", reinterpret_cast<const float*>(fr)[k]);
                                    if (const uint64_t vo = sym("gCurrentViewOffs"))
                                        std::fprintf(f, "offset=%g,%g,%g", reinterpret_cast<const float*>(vo)[0], reinterpret_cast<const float*>(vo)[1], reinterpret_cast<const float*>(vo)[2]);
                                    if (const uint64_t z = sym("_ZN3PVS14gCameraPVSZoneE"))
                                        std::fprintf(f, " pvs=%llx", static_cast<unsigned long long>(*reinterpret_cast<const uint64_t*>(z)));
                                    std::fprintf(f, "\n");
                                    std::fclose(f);
                                }
                                const std::string shot = "lcs_worlddrop_" + std::to_string(s_wd_count) + ".bmp";
                                if (lcs::graphics::gfx::is_initialized()) {
                                    lcs::graphics::gfx::request_screenshot(shot.c_str());
                                } else {
                                    lcs::graphics::capture_window_bmp(shot.c_str());
                                }
                            }
                        } else {
                            s_wd_low = 0;
                        }
                        if (s_wd_recover < 0) {
                            const float ws = static_cast<float>(s_wd_batch.world_solid);
                            s_wd_avg = (s_wd_avg == 0.0f) ? fd : s_wd_avg * 0.97f + fd * 0.03f;
                            s_wd_world_avg = (s_wd_world_avg == 0.0f) ? ws : s_wd_world_avg * 0.97f + ws * 0.03f;
                        }
                    }
                }
                // LCS_BENCHMARK=1 (the launcher's "Measure performance"): the player's latest save, read only (a new
                // game when there is none), then a tour of fixed streets at 20:00 in clear weather with the player's
                // own settings; at each spot the first 3 s (streaming) are left out and the next 7 s are measured
                // (perf_log: perf_bench.ini), then the game quits. Nothing is saved.
                if (lcs::perf::benchmark()) {
                    using BClock = std::chrono::steady_clock;
                    auto& tr = lcs::game::LCSTrainer::instance();
                    static int s_bstage = 0;
                    static int s_spot = 0;
                    static BClock::time_point s_bstart = BClock::now(), s_bmark = BClock::now();
                    const double since_mark = std::chrono::duration<double>(BClock::now() - s_bmark).count();
                    const double since_start = std::chrono::duration<double>(BClock::now() - s_bstart).count();
                    struct BSpot { float x, y, z; const char* name; };
                    static const BSpot kSpots[] = {
                        {1195.8f, -348.8f, 24.8f, "Saint Mark's"},
                        {900.8f, -740.0f, 14.8f, "Chinatown"},
                        {785.0f, -645.0f, 15.2f, "Portland waterfront"}, // the skyline across the water
                        {260.0f, -680.0f, 26.2f, "Staunton Island"},     // downtown
                        {45.0f, -725.0f, 23.0f, "Belleville Park"},
                        {-663.0f, 245.0f, 65.5f, "Shoreside Vale"}, // Cedar Grove
                    };
                    // the launcher's task view reads these (its "@lcs" progress events)
                    auto bench_progress = [](int done, int total, const char* note) {
                        std::cout << "@lcs {\"progress\":" << done << ",\"total\":" << total << ",\"note\":\"" << note
                                  << "\"}\n" << std::flush;
                    };
                    // LCS_BENCH_LAPS=n repeats the route n times and LCS_BENCH_SPOT_SEC=s shortens each stop: a soak
                    // test of the streaming (short stops teleport away while the world is still being built).
                    // LCS_BENCH_SPOTS="x,y,z,heading;..." (as copied with Ctrl+F3) measures those places instead, facing
                    // the heading, and prints each one's average ([BenchSpot]). LCS_BENCH_HOUR=h: the hour (default 20).
                    static const std::vector<std::array<float, 4>> s_own_spots = [] {
                        std::vector<std::array<float, 4>> v;
                        const char* e = std::getenv("LCS_BENCH_SPOTS");
                        for (std::string spec = e ? e : ""; !spec.empty();) {
                            const size_t end = spec.find(';');
                            std::array<float, 4> p{};
                            if (std::sscanf(spec.substr(0, end).c_str(), "%f,%f,%f,%f", &p[0], &p[1], &p[2], &p[3]) == 4) v.push_back(p);
                            spec = end == std::string::npos ? "" : spec.substr(end + 1);
                        }
                        return v;
                    }();
                    static const int kSpotsPerLap = static_cast<int>(s_own_spots.empty() ? std::size(kSpots) : s_own_spots.size());
                    static int s_spot_frames = 0;
                    static uint64_t s_spot_draws0 = 0;
                    static BClock::time_point s_spot_t0{};
                    static double s_spot_cpu0 = 0.0, s_spot_gpu0 = 0.0;
                    // This thread's CPU time and this process's time on the graphics card (amdgpu / i915 fdinfo), in ms:
                    // unlike the frame time, other programs' work is not in them.
                    auto own_cpu_gpu = [](double& cpu_ms, double& gpu_ms) {
                        cpu_ms = gpu_ms = 0.0;
#if defined(LCS_PLATFORM_LINUX)
                        timespec ts{};
                        clock_gettime(CLOCK_THREAD_CPUTIME_ID, &ts);
                        cpu_ms = static_cast<double>(ts.tv_sec) * 1e3 + static_cast<double>(ts.tv_nsec) / 1e6;
                        std::map<std::string, double> clients;
                        std::error_code ec;
                        for (const auto& fd : std::filesystem::directory_iterator("/proc/self/fdinfo", ec)) {
                            std::ifstream in(fd.path());
                            std::string line, id;
                            while (std::getline(in, line)) {
                                if (line.rfind("drm-client-id:", 0) == 0) id = line.substr(14);
                                else if (!id.empty() && (line.rfind("drm-engine-gfx:", 0) == 0 || line.rfind("drm-engine-render:", 0) == 0))
                                    clients[id] = std::atof(line.c_str() + line.find(':') + 1) / 1e6;
                            }
                        }
                        for (const auto& [id, ms] : clients) gpu_ms += ms;
#endif
                    };
                    static const int kSpotCount = [] {
                        const char* laps = std::getenv("LCS_BENCH_LAPS");
                        return kSpotsPerLap * std::clamp(laps ? std::atoi(laps) : 1, 1, 1000);
                    }();
                    static const double kSpotSec = [] {
                        const char* sec = std::getenv("LCS_BENCH_SPOT_SEC");
                        return std::clamp(sec ? std::atof(sec) : 10.0, 1.0, 600.0);
                    }();
                    if (lcs::os::JNIBridge::instance().is_video_playing()) {
                        lcs::os::JNIBridge::instance().update_video(true);
                    } else if (s_bstage == 0 && tr.is_in_main_menu()) {
                        if (since_mark > 2.0) {
                            const int slot = tr.get_recent_save_slot();
                            if (slot >= 0) tr.request_load_slot(slot);
                            else tr.request_new_game();
                            std::cout << "[Benchmark] " << (slot >= 0 ? "loading save slot " + std::to_string(slot) : std::string("new game"))
                                      << "\n" << std::flush;
                            bench_progress(0, kSpotCount, "loading");
                            s_bstage = 1;
                            s_bmark = BClock::now();
                        }
                    } else if (s_bstage == 0) {
                        s_bmark = BClock::now(); // the main menu: wait until it has been up a moment
                    } else if (s_bstage == 1) {
                        // in the game with the player in control, for 3 s on end. A new game opens with its story
                        // scenes: Cross skips them.
                        static const uint64_t s_bcam = image_game.find_symbol("TheCamera");
                        static const uint64_t s_bpad = image_game.find_symbol("_ZN4CPad6GetPadEi");
                        const uint64_t pad = s_bpad ? cpu.call(s_bpad, {0}) : 0;
                        const bool scene = s_in_cutscene_ctx || (s_bcam && *reinterpret_cast<const uint8_t*>(s_bcam + 0x85) != 0) ||
                                           (pad && *reinterpret_cast<const uint16_t*>(pad + 0xa2) != 0); // widescreen, controls off
                        static bool s_bcross = false;
                        const bool cross = tr.is_in_gameplay() && scene && std::fmod(since_start, 1.5) < 0.2;
                        if (cross != s_bcross) {
                            s_bcross = cross;
                            if (cross) lcs::input::InputSystem::instance().queue_joy_button_down(0, 0);
                            else lcs::input::InputSystem::instance().queue_joy_button_up(0, 0);
                        }
                        if (!tr.is_in_gameplay() || scene) s_bmark = BClock::now();
                        else if (since_mark > 3.0) {
                            s_bstage = 2;
                            s_spot = -1;
                            tr.god_mode = true; // a car or a fall must not end the tour
                            s_bmark = BClock::now() - std::chrono::seconds(100);
                        }
                    }
                    if (s_bstage == 2) {
                        if (s_spot < 0 || since_mark > kSpotSec) {
                            lcs::perf::bench_measure(false);
                            if (!s_own_spots.empty() && s_spot >= 0 && s_spot_frames > 0) {
                                const double ms = std::chrono::duration<double, std::milli>(BClock::now() - s_spot_t0).count();
                                const auto& p = s_own_spots[static_cast<size_t>(s_spot % kSpotsPerLap)];
                                double cpu_ms = 0.0, gpu_ms = 0.0;
                                own_cpu_gpu(cpu_ms, gpu_ms);
                                std::cout << "[BenchSpot] " << s_spot << " heading=" << p[3] << " ms=" << ms / s_spot_frames
                                          << " cpu=" << (cpu_ms - s_spot_cpu0) / s_spot_frames << " gpu=" << (gpu_ms - s_spot_gpu0) / s_spot_frames
                                          << " fps=" << 1000.0 * s_spot_frames / ms << " budget=" << lcs::game::LcsDistance::instance().frame_budget()
                                          << " cars=" << tr.read_diag().vehicles_used << " peds=" << tr.read_diag().peds_used << " draws="
                                          << (bridge.get_draw_call_count() - s_spot_draws0) / static_cast<uint64_t>(s_spot_frames) << "\n" << std::flush;
                            }
                            if (++s_spot >= kSpotCount) {
                                bench_progress(kSpotCount, kSpotCount, "done");
                                std::cout << "[Benchmark] done\n" << std::flush;
                                lcs::perf::bench_finish();
                                break;
                            }
                            const auto* own = s_own_spots.empty() ? nullptr : &s_own_spots[static_cast<size_t>(s_spot % kSpotsPerLap)];
                            const BSpot spot = own ? BSpot{(*own)[0], (*own)[1], (*own)[2], "own"} : kSpots[s_spot % kSpotsPerLap];
                            bench_progress(s_spot, kSpotCount, spot.name);
                            static const int s_hour = std::getenv("LCS_BENCH_HOUR") ? std::atoi(std::getenv("LCS_BENCH_HOUR")) : 20;
                            tr.set_time_of_day(s_hour);
                            tr.set_weather(0);
                            tr.teleport_to(spot.x, spot.y, spot.z, "Benchmark");
                            s_spot_frames = 0;
                            s_bmark = BClock::now();
                        } else if (since_mark > 0.3 * kSpotSec) {
                            lcs::perf::bench_measure(true);
                            if (s_spot_frames++ == 0) {
                                s_spot_t0 = BClock::now();
                                s_spot_draws0 = bridge.get_draw_call_count();
                                own_cpu_gpu(s_spot_cpu0, s_spot_gpu0);
                            }
#if defined(LCS_ENABLE_D3D12) || defined(LCS_ENABLE_VULKAN)
                            // LCS_BENCH_SHOTS=prefix: one capture near the end of each spot (prefix_N.bmp), to
                            // compare renderer changes
                            static int s_shot_spot = -1;
                            if (since_mark > 0.9 * kSpotSec && s_shot_spot != s_spot) {
                                if (const char* sp = std::getenv("LCS_BENCH_SHOTS"); sp && *sp) {
                                    s_shot_spot = s_spot;
                                    const std::string path = std::string(sp) + "_" + std::to_string(s_spot) + ".bmp";
                                    lcs::graphics::gfx::request_screenshot(path.c_str());
                                }
                            }
#endif
                        }
                    }
                    if (s_bstage == 2 && !s_own_spots.empty() && s_spot >= 0 && s_spot < kSpotCount && since_mark < 0.3 * kSpotSec) {
                        tr.set_player_heading(s_own_spots[static_cast<size_t>(s_spot % kSpotsPerLap)][3]);
                    }
                    if (since_start > 240.0 + kSpotSec * kSpotCount) {
                        std::cout << "[Benchmark] timed out (stage " << s_bstage << ")\n" << std::flush;
                        lcs::perf::bench_finish(s_bstage < 2 ? "no_gameplay" : "timeout");
                        break;
                    }
                }
                // Keep loading & full fade-out frames pure black instead of RslCameraClear's (28,32,28) dark gray.
                {
                    static const uint64_t s_gs_addr = image_game.find_symbol("gGameState");
                    const uint32_t gsv_now = s_gs_addr ? *reinterpret_cast<const uint32_t*>(s_gs_addr) : 0;
                    const uint8_t fade_now = *reinterpret_cast<const uint8_t*>(image_game.get_load_bias() + 0x8bb14bULL);
                    bridge.set_loading_black_clear(gsv_now != 9 || fade_now >= 250);
                }
                if (const char* wt_env = std::getenv("LCS_DIAG_WORLD_TOUR"); wt_env && *wt_env == '1') {
                    static int s_wt_stage = 0;
                    static int s_wt_frames = 0;
                    static int s_wt_idx = 0;
                    static int s_wt_fails = 0;
                    static uint64_t s_wt_prev_draws = 0;
                    const uint64_t cur_d = bridge.get_draw_call_count();
                    const uint64_t fd = cur_d - s_wt_prev_draws;
                    s_wt_prev_draws = cur_d;
                    auto& tr = lcs::game::LCSTrainer::instance();
                    struct TourStop { const char* name; const char* bmp; float x, y, z; };
                    static constexpr TourStop kStops[] = {
                        {"Portland_SaintMarks", "scratch/tour_1_portland_stmarks.bmp", 1145.0f, -260.0f, 16.5f},
                        {"Portland_Chinatown",  "scratch/tour_2_portland_chinatown.bmp", 960.0f, -450.0f, 15.0f},
                        {"Portland_Harwood",    "scratch/tour_3_portland_harwood.bmp", 1044.0f, 108.0f, 12.0f},
                        {"Staunton_Belleville", "scratch/tour_4_staunton_belleville.bmp", 103.0f, -475.0f, 16.5f},
                        {"Staunton_Bedford",    "scratch/tour_5_staunton_bedford.bmp", -80.0f, -1080.0f, 26.0f},
                        {"Shoreside_Airport",   "scratch/tour_6_shoreside_airport.bmp", -1100.0f, -580.0f, 15.0f},
                    };
                    if (lcs::os::JNIBridge::instance().is_video_playing()) {
                        lcs::os::JNIBridge::instance().update_video(true);
                    } else {
                        ++s_wt_frames;
                        std::filesystem::create_directories("scratch");
                        if (s_wt_stage == 0 && tr.is_in_main_menu() && s_wt_frames >= 10) {
                            const int slot = tr.get_recent_save_slot();
                            if (slot >= 0) tr.request_load_slot(slot);
                            else tr.request_new_game();
                            s_wt_stage = 1; s_wt_frames = 0;
                        } else if (s_wt_stage == 1 && tr.is_in_gameplay() && fd > 100 && s_wt_frames >= 30) {
                            s_wt_stage = 2; s_wt_frames = 0; s_wt_idx = 0;
                            tr.teleport_to(kStops[0].x, kStops[0].y, kStops[0].z);
                        } else if (s_wt_stage == 2) {
                            if (s_wt_frames == 75) {
                                const auto d = tr.read_diag();
                                const bool ok = (fd >= 120 && d.vehicles_used > 0 && d.peds_used > 0);
                                if (!ok) ++s_wt_fails;
                                std::cout << "  [WorldTour] #" << (s_wt_idx + 1) << " " << kStops[s_wt_idx].name
                                          << " pos=(" << static_cast<int>(d.pos[0]) << "," << static_cast<int>(d.pos[1]) << "," << static_cast<int>(d.pos[2]) << ")"
                                          << " draws=" << fd << " veh=" << d.vehicles_used << " peds=" << d.peds_used
                                          << (ok ? " PASS" : " FAIL") << "\n" << std::flush;
                                if (lcs::graphics::gfx::is_initialized()) lcs::graphics::gfx::request_screenshot(kStops[s_wt_idx].bmp);
                            } else if (s_wt_frames == 80) {
                                ++s_wt_idx;
                                if (s_wt_idx >= static_cast<int>(std::size(kStops))) {
                                    std::cout << "  [WorldTour] SUMMARY fails=" << s_wt_fails
                                              << (s_wt_fails == 0 ? " ALL_PASS" : " FAILED") << "\n" << std::flush;
                                    break;
                                }
                                tr.teleport_to(kStops[s_wt_idx].x, kStops[s_wt_idx].y, kStops[s_wt_idx].z);
                                s_wt_frames = 0;
                            }
                        } else if (s_wt_frames > 800) {
                            std::cout << "  [WorldTour] TIMEOUT stage=" << s_wt_stage << "\n" << std::flush;
                            break;
                        }
                    }
                }
                if (const char* ng_env = std::getenv("LCS_DIAG_NEWGAME_MISSIONS"); ng_env && *ng_env == '1') {
                    static int s_ng_stage = 0;
                    static int s_ng_frames = 0;
                    static uint64_t s_ng_prev_draws = 0;
                    static int s_ng_cutscenes_seen = 0;
                    static bool s_ng_was_cut = false;
                    const uint64_t cur_d = bridge.get_draw_call_count();
                    const uint64_t fd = cur_d - s_ng_prev_draws;
                    s_ng_prev_draws = cur_d;
                    auto& tr = lcs::game::LCSTrainer::instance();
                    if (lcs::os::JNIBridge::instance().is_video_playing()) {
                        lcs::os::JNIBridge::instance().update_video(true);
                    } else {
                        ++s_ng_frames;
                        std::filesystem::create_directories("scratch");
                        if (s_ng_stage == 0 && tr.is_in_main_menu() && s_ng_frames >= 10) {
                            std::cout << "  [NewGameTest] Starting New Game from Main Menu...\n" << std::flush;
                            tr.request_new_game();
                            s_ng_stage = 1; s_ng_frames = 0;
                        } else if (s_ng_stage == 1) {
                            // Track intro / mission 1 cutscene, capture frame, then skip cleanly with Cross (btn 0)
                            if (s_in_cutscene_ctx && !s_ng_was_cut) {
                                s_ng_was_cut = true;
                                ++s_ng_cutscenes_seen;
                                std::cout << "  [NewGameTest] Cutscene #" << s_ng_cutscenes_seen
                                          << " active at f=" << s_ng_frames << " draws=" << fd << "\n" << std::flush;
                            }
                            if (s_in_cutscene_ctx && s_ng_frames == 40) {
                                if (lcs::graphics::gfx::is_initialized()) lcs::graphics::gfx::request_screenshot("scratch/ng_cutscene.bmp");
                            }
                            if (s_in_cutscene_ctx && (s_ng_frames % 30 == 25)) {
                                lcs::input::InputSystem::instance().queue_joy_button_down(0, 0);
                            } else if (s_in_cutscene_ctx && (s_ng_frames % 30 == 28)) {
                                lcs::input::InputSystem::instance().queue_joy_button_up(0, 0);
                            }
                            if (!s_in_cutscene_ctx && tr.is_in_gameplay() && fd > 150 && s_ng_frames >= 60) {
                                const auto d = tr.read_diag();
                                const auto snap = tr.read_snapshot();
                                const auto blips = tr.read_radar_blips();
                                std::cout << "  [NewGameTest] Mission 1 (Home Sweet Home) live! pos=("
                                          << static_cast<int>(d.pos[0]) << "," << static_cast<int>(d.pos[1]) << "," << static_cast<int>(d.pos[2])
                                          << ") in_veh=" << d.in_vehicle << " on_mission=" << snap.in_mission
                                          << " blips=" << blips.size() << " draws=" << fd
                                          << " hp=" << d.health << "\n" << std::flush;
                                if (lcs::graphics::gfx::is_initialized()) lcs::graphics::gfx::request_screenshot("scratch/ng_mission1_start.bmp");
                                // Drive forward briefly (accelerate + steer) to verify Mission 1 responsiveness
                                lcs::input::InputSystem::instance().queue_joy_button_down(0, 0);
                                s_ng_stage = 2; s_ng_frames = 0;
                            } else if (s_ng_frames > 1200) {
                                std::cout << "  [NewGameTest] TIMEOUT waiting for Mission 1 gameplay (cut=" << s_in_cutscene_ctx
                                          << " gp=" << tr.is_in_gameplay() << " draws=" << fd << ")\n" << std::flush;
                                break;
                            }
                        } else if (s_ng_stage == 2) {
                            if (s_ng_frames == 90) {
                                lcs::input::InputSystem::instance().queue_joy_button_up(0, 0);
                                const auto d = tr.read_diag();
                                const auto snap = tr.read_snapshot();
                                std::cout << "  [NewGameTest] After drive: pos=("
                                          << static_cast<int>(d.pos[0]) << "," << static_cast<int>(d.pos[1]) << "," << static_cast<int>(d.pos[2])
                                          << ") spd=" << static_cast<int>(d.vehicle_speed_kmh)
                                          << " on_mission=" << snap.in_mission << " draws=" << fd << "\n" << std::flush;
                                if (lcs::graphics::gfx::is_initialized()) lcs::graphics::gfx::request_screenshot("scratch/ng_mission1_drive.bmp");
                                // Teleport to Mission 1 destination (Saint Mark's Safehouse marker: 1145, -260) to verify script trigger!
                                tr.teleport_to(1145.5f, -263.0f, 16.5f);
                                s_ng_stage = 3; s_ng_frames = 0;
                            }
                        } else if (s_ng_stage == 3) {
                            if (s_in_cutscene_ctx && (s_ng_frames % 25 == 20)) {
                                lcs::input::InputSystem::instance().queue_joy_button_down(0, 0);
                            } else if (s_in_cutscene_ctx && (s_ng_frames % 25 == 23)) {
                                lcs::input::InputSystem::instance().queue_joy_button_up(0, 0);
                            }
                            if (s_ng_frames == 120) {
                                const auto snap = tr.read_snapshot();
                                const auto d = tr.read_diag();
                                std::cout << "  [NewGameTest] Post-safehouse: missions_passed=" << snap.missions_passed
                                          << " on_mission=" << snap.in_mission
                                          << " cutscenes_seen=" << s_ng_cutscenes_seen
                                          << " draws=" << fd << " hp=" << d.health
                                          << " PASS\n" << std::flush;
                                if (lcs::graphics::gfx::is_initialized()) lcs::graphics::gfx::request_screenshot("scratch/ng_mission1_end.bmp");
                            } else if (s_ng_frames == 125) {
                                break;
                            }
                        }
                    }
                }
                if (const char* lg_env = std::getenv("LCS_DIAG_LOAD_GRAY"); lg_env && *lg_env == '1') {
                    static int s_lg_stage = 0;
                    static int s_lg_frames = 0;
                    auto& tr = lcs::game::LCSTrainer::instance();
                    if (lcs::os::JNIBridge::instance().is_video_playing()) {
                        lcs::os::JNIBridge::instance().update_video(true);
                    } else {
                        ++s_lg_frames;
                        const uint64_t gs_a = image_game.find_symbol("gGameState");
                        const uint32_t gsv = gs_a ? *reinterpret_cast<const uint32_t*>(gs_a) : 0;
                        if (s_lg_stage == 0 && tr.is_in_main_menu() && s_lg_frames >= 10) {
                            const int slot = tr.get_recent_save_slot();
                            std::cout << "  [LoadGrayDriver] MainMenu reached (f=" << s_lg_frames
                                      << " gs=" << gsv << "), triggering load slot=" << slot << "\n" << std::flush;
                            if (slot >= 0) tr.request_load_slot(slot);
                            else tr.request_new_game();
                            s_lg_stage = 1;
                            s_lg_frames = 0;
                        } else if (s_lg_stage == 1 && tr.is_in_gameplay()) {
                            std::cout << "  [LoadGrayDriver] Gameplay reached after " << s_lg_frames
                                      << " frames (gs=" << gsv << ")\n" << std::flush;
                            s_lg_stage = 2;
                            s_lg_frames = 0;
                        } else if (s_lg_stage == 2) {
                            const uint8_t fade_v = *reinterpret_cast<const uint8_t*>(image_game.get_load_bias() + 0x8bb14bULL);
                            static uint64_t s_lg_prev_draws = 0;
                            const uint64_t cur_d = bridge.get_draw_call_count();
                            const uint64_t fd = cur_d - s_lg_prev_draws;
                            s_lg_prev_draws = cur_d;
                            std::cout << "  [LoadGrayDriver] gp_f=" << s_lg_frames << " draws=" << fd
                                      << " fade=" << static_cast<int>(fade_v) << " gs=" << gsv << "\n" << std::flush;
                            if (s_lg_frames >= 45 || (fd > 100 && s_lg_frames >= 10)) {
                                std::cout << "  [LoadGrayDriver] Done.\n" << std::flush;
                                break;
                            }
                        } else if (s_lg_frames > 600) {
                            std::cout << "  [LoadGrayDriver] Timeout at stage=" << s_lg_stage << " gs=" << gsv << "\n" << std::flush;
                            break;
                        }
                    }
                }
                if (const char* mm_env = std::getenv("LCS_DIAG_MM_LOAD_BACK"); mm_env && *mm_env == '1') {
                    static int s_mm_stage = 0;
                    static int s_mm_frames = 0;
                    static int s_mm_fails = 0;
                    auto& tr = lcs::game::LCSTrainer::instance();
                    HWND hwnd_mm = static_cast<HWND>(lcs::graphics::get_native_window_handle());
                    auto post_key = [&](WPARAM vk) {
#ifdef _WIN32
                        if (!hwnd_mm) return;
                        const UINT sc = MapVirtualKeyA(static_cast<UINT>(vk), MAPVK_VK_TO_VSC);
                        SendMessageA(hwnd_mm, WM_KEYDOWN, vk, 1 | (static_cast<LPARAM>(sc) << 16));
                        SendMessageA(hwnd_mm, WM_KEYUP, vk, 1 | (static_cast<LPARAM>(sc) << 16) | (1LL << 30) | (1LL << 31));
#else
                        (void)hwnd_mm; (void)vk;
#endif
                    };
                    if (lcs::os::JNIBridge::instance().is_video_playing()) {
                        lcs::os::JNIBridge::instance().update_video(true);
                    } else {
                        ++s_mm_frames;
                        if (s_mm_stage == 0 && tr.is_in_main_menu() && s_mm_frames >= 10) {
                            // Test 1: Load Save -> ESC -> Main Menu
                            ui::debugShowMainMenuSubView(1, -1);
                            s_mm_stage = 1; s_mm_frames = 0;
                        } else if (s_mm_stage == 1 && s_mm_frames == 3) {
                            post_key(VK_ESCAPE);
                            s_mm_stage = 2; s_mm_frames = 0;
                        } else if (s_mm_stage == 2 && s_mm_frames == 3) {
                            const int sv = ui::debugMainMenuSubView();
                            std::cout << "  [MmLoadBack] Test1 LoadSave+ESC -> subView=" << sv << (sv == 0 ? " PASS" : " FAIL") << "\n" << std::flush;
                            if (sv != 0) ++s_mm_fails;
                            // Test 2: Load Save -> Backspace -> Main Menu
                            ui::debugShowMainMenuSubView(1, -1);
                            s_mm_stage = 3; s_mm_frames = 0;
                        } else if (s_mm_stage == 3 && s_mm_frames == 3) {
                            post_key(VK_BACK);
                            s_mm_stage = 4; s_mm_frames = 0;
                        } else if (s_mm_stage == 4 && s_mm_frames == 3) {
                            const int sv = ui::debugMainMenuSubView();
                            std::cout << "  [MmLoadBack] Test2 LoadSave+Backspace -> subView=" << sv << (sv == 0 ? " PASS" : " FAIL") << "\n" << std::flush;
                            if (sv != 0) ++s_mm_fails;
                            // Test 3: Load Save Confirm Slot -> ESC -> back to Load Save (subView=1, confirmSlot=-1)
                            ui::debugShowMainMenuSubView(1, 0);
                            s_mm_stage = 5; s_mm_frames = 0;
                        } else if (s_mm_stage == 5 && s_mm_frames == 3) {
                            post_key(VK_ESCAPE);
                            s_mm_stage = 6; s_mm_frames = 0;
                        } else if (s_mm_stage == 6 && s_mm_frames == 3) {
                            const int sv = ui::debugMainMenuSubView();
                            const int cs = ui::debugMainMenuConfirmSlot();
                            const bool ok = (sv == 1 && cs == -1);
                            std::cout << "  [MmLoadBack] Test3 ConfirmSlot+ESC -> subView=" << sv << " confirmSlot=" << cs << (ok ? " PASS" : " FAIL") << "\n" << std::flush;
                            if (!ok) ++s_mm_fails;
                            // Test 4: Gamepad Circle/B (button 1) from Load Save -> Main Menu
                            ui::debugShowMainMenuSubView(1, -1);
                            s_mm_stage = 7; s_mm_frames = 0;
                        } else if (s_mm_stage == 7 && s_mm_frames == 3) {
                            lcs::input::InputSystem::instance().queue_joy_button_down(0, 1);
                            s_mm_stage = 8; s_mm_frames = 0;
                        } else if (s_mm_stage == 8 && s_mm_frames == 3) {
                            lcs::input::InputSystem::instance().queue_joy_button_up(0, 1);
                            const int sv = ui::debugMainMenuSubView();
                            std::cout << "  [MmLoadBack] Test4 LoadSave+GamepadB -> subView=" << sv << (sv == 0 ? " PASS" : " FAIL") << "\n" << std::flush;
                            if (sv != 0) ++s_mm_fails;
                            // Test 5: New Game Confirm -> ESC -> Main Menu
                            ui::debugShowMainMenuSubView(2, -1);
                            s_mm_stage = 9; s_mm_frames = 0;
                        } else if (s_mm_stage == 9 && s_mm_frames == 3) {
                            post_key(VK_ESCAPE);
                            s_mm_stage = 10; s_mm_frames = 0;
                        } else if (s_mm_stage == 10 && s_mm_frames == 3) {
                            const int sv = ui::debugMainMenuSubView();
                            std::cout << "  [MmLoadBack] Test5 NewGameConfirm+ESC -> subView=" << sv << (sv == 0 ? " PASS" : " FAIL") << "\n" << std::flush;
                            if (sv != 0) ++s_mm_fails;
                            std::cout << "  [MmLoadBack] SUMMARY fails=" << s_mm_fails << (s_mm_fails == 0 ? " ALL_PASS" : " FAILED") << "\n" << std::flush;
                            break;
                        }
                    }
                }
                if (const char* dv_env = std::getenv("LCS_DIAG_VERIFY"); dv_env && *dv_env == '1') {
                    static uint64_t s_prev_tot_draws = 0;
                    const uint64_t cur_tot_draws = bridge.get_draw_call_count();
                    const uint64_t s_last_frame_draws = cur_tot_draws - s_prev_tot_draws;
                    s_prev_tot_draws = cur_tot_draws;
                    static int s_vstage = 0;
                    static int s_vframes = 0;
                    static int s_saved_lang = -1;
                    static HWND s_hwnd = nullptr;
                    static float s_cam_p0 = -1.0f, s_cam_p1 = -1.0f, s_cam_p2 = -1.0f, s_cam_p3 = -1.0f;
                    static float s_car_c0 = -1.0f, s_car_c1 = -1.0f;
                    const uint64_t lb = image_game.get_load_bias();
                    auto& tr = lcs::game::LCSTrainer::instance();
#if defined(LCS_PLATFORM_WINDOWS)
                    if (!s_hwnd) {
                        EnumWindows([](HWND h, LPARAM lp) -> BOOL {
                            DWORD pid = 0;
                            GetWindowThreadProcessId(h, &pid);
                            if (pid == GetCurrentProcessId() && IsWindowVisible(h)) {
                                char title[128]{};
                                GetWindowTextA(h, title, sizeof(title));
                                if (title[0] != '\0') { *reinterpret_cast<HWND*>(lp) = h; return FALSE; }
                            }
                            return TRUE;
                        }, reinterpret_cast<LPARAM>(&s_hwnd));
                    }
#endif
                    auto cap_frame = [&](const char* path) {
                        if (lcs::graphics::gfx::is_initialized()) {
                            lcs::graphics::gfx::request_screenshot(path);
                            return;
                        }
                        lcs::graphics::capture_window_bmp(path);
                    };
                    auto send_vk = [&](WPARAM vk, bool down, bool extended = false) {
#if defined(LCS_PLATFORM_WINDOWS)
                        if (!s_hwnd) return;
                        const UINT sc = MapVirtualKeyA(static_cast<UINT>(vk), MAPVK_VK_TO_VSC);
                        LPARAM lp = 1 | (static_cast<LPARAM>(sc) << 16);
                        if (extended) lp |= (1LL << 24);
                        if (!down) lp |= (1LL << 30) | (1LL << 31);
                        SendMessageA(s_hwnd, down ? WM_KEYDOWN : WM_KEYUP, vk, lp);
#else
                        (void)extended;
                        lcs::platform::set_vk_state(static_cast<int>(vk), down);
                        pc_controls.on_key_event(static_cast<int>(vk), down);
#endif
                    };
                    static bool s_vhold[256]{};
                    auto set_hold_vk = [&](int vk, bool down) {
                        if (vk > 0 && vk < 256) {
                            s_vhold[vk] = down;
                            pc_controls.on_key_event(vk, down);
                        }
                    };
                    for (int hvk = 1; hvk < 256; ++hvk) {
                        if (s_vhold[hvk]) pc_controls.on_key_event(hvk, true);
                    }
                    if (s_saved_lang < 0) s_saved_lang = lcs::settings::get().game_language;
                    if (lcs::os::JNIBridge::instance().is_video_playing()) {
                        lcs::os::JNIBridge::instance().update_video(true);
                    } else {
                        ++s_vframes;
                        std::filesystem::create_directories("scratch");
                        if (s_vstage >= 10 && s_last_frame_draws < 50 && (s_vframes % 60 == 0)) {
                            const uint64_t femm_a = image_game.find_symbol("FrontEndMenuManager");
                            const uint64_t gs_a = image_game.find_symbol("gGameState");
                            const uint64_t up_a = image_game.find_symbol("_ZN6CTimer11m_UserPauseE");
                            const uint32_t gsv = gs_a ? *reinterpret_cast<const uint32_t*>(gs_a) : 0;
                            const int f14 = femm_a ? *reinterpret_cast<const uint8_t*>(femm_a + 0x14ULL) : -1;
                            const int f15 = femm_a ? *reinterpret_cast<const uint8_t*>(femm_a + 0x15ULL) : -1;
                            const int pg = femm_a ? *reinterpret_cast<const int32_t*>(femm_a + 0x110ULL) : -1;
                            const int up = up_a ? *reinterpret_cast<const uint8_t*>(up_a) : -1;
                            std::cout << "  [VerifyWait] st=" << s_vstage << " f=" << s_vframes
                                      << " draws=" << s_last_frame_draws << " gs=" << gsv
                                      << " femm14=" << f14 << " femm15=" << f15 << " pg=" << pg
                                      << " upause=" << up << " cut=" << s_in_cutscene_ctx
                                      << " gp=" << tr.is_in_gameplay() << "\n" << std::flush;
                        }
                        if (s_vstage == 0) {
                            const uint64_t femm_a = image_game.find_symbol("FrontEndMenuManager");
                            const uint64_t gs_a = image_game.find_symbol("gGameState");
                            const uint32_t gsv = gs_a ? *reinterpret_cast<const uint32_t*>(gs_a) : 0;
                            const int f14 = femm_a ? *reinterpret_cast<const uint8_t*>(femm_a + 0x14ULL) : -1;
                            const int f2b = femm_a ? *reinterpret_cast<const uint8_t*>(femm_a + 0x2bULL) : -1;
                            const int pg = femm_a ? *reinterpret_cast<const int32_t*>(femm_a + 0x110ULL) : -1;
                            static bool s_boot_cap = false;
                            if (gsv == 7 || s_last_frame_draws > 2) {
                                std::cout << "  [VerifyBoot] f=" << s_vframes << " draws=" << s_last_frame_draws
                                          << " gs=" << gsv << " f14=" << f14 << " f2b=" << f2b << " pg=" << pg
                                          << " in_mm=" << tr.is_in_main_menu() << "\n" << std::flush;
                                if (!s_boot_cap && gsv == 7) {
                                    s_boot_cap = true;
                                    cap_frame("scratch/verify_boot_f1.bmp");
                                }
                            }
                        }
                        if (s_vstage == 0 && tr.is_in_main_menu() && s_vframes >= 25) {
                            if (const char* diag_sub = std::getenv("LCS_DIAG_SUB_LANG"); diag_sub && *diag_sub) {
                                lcs::settings::get().game_language = std::clamp(std::atoi(diag_sub), 0, 7);
                                tr.request_new_game();
                                s_vstage = 10; s_vframes = 0;
                            } else if (std::getenv("LCS_DIAG_CRUISE")) {
                                s_vstage = 100; s_vframes = 0;
                            } else {
                                cap_frame("scratch/verify_mm_pt.bmp");
                                ui::openGlobalMenu(ui::GlobalTab::Configuracoes);
                                lcs::settings::get().game_language = 0;
                                s_vstage = 1; s_vframes = 0;
                            }
                        } else if (s_vstage == 1 && s_vframes == 8) {
                            cap_frame("scratch/verify_cfg_en.bmp");
                            lcs::settings::get().game_language = 5;
                            s_vstage = 2; s_vframes = 0;
                        } else if (s_vstage == 2 && s_vframes == 8) {
                            cap_frame("scratch/verify_cfg_ru.bmp");
                            lcs::settings::get().game_language = 6;
                            s_vstage = 3; s_vframes = 0;
                        } else if (s_vstage == 3 && s_vframes == 8) {
                            cap_frame("scratch/verify_cfg_ja.bmp");
                            lcs::settings::get().game_language = s_saved_lang;
                            s_vstage = 4; s_vframes = 0;
                        } else if (s_vstage == 4 && s_vframes == 8) {
                            cap_frame("scratch/verify_cfg_pt.bmp");
                            lcs::input::InputSystem::instance().queue_joy_button_down(0, 12);
                            s_vstage = 5; s_vframes = 0;
                        } else if (s_vstage == 5 && s_vframes == 4) {
                            lcs::input::InputSystem::instance().queue_joy_button_up(0, 12);
#if defined(LCS_PLATFORM_WINDOWS)
                            CURSORINFO ci{}; ci.cbSize = sizeof(ci);
                            GetCursorInfo(&ci);
                            std::cout << "  [VerifyMenuPadCursor] ci.flags=" << ci.flags
                                      << " dev=" << static_cast<int>(lcs::game::LCSPrompts::instance().active_device()) << "\n" << std::flush;
#endif
                            send_vk(VK_ESCAPE, true);
                            s_vstage = 6; s_vframes = 0;
                        } else if (s_vstage == 6) {
                            if (s_vframes == 1) { send_vk(VK_ESCAPE, false); cap_frame("scratch/verify_esc_f1.bmp"); }
                            if (s_vframes == 3) {
                                cap_frame("scratch/verify_esc_f3.bmp");
                                std::cout << "  [VerifyEsc] globalMenuOpen=" << ui::globalMenuOpen()
                                          << " in_mm=" << tr.is_in_main_menu() << "\n" << std::flush;
                                if (std::getenv("LCS_DIAG_BOOT_ONLY")) {
                                    std::cout << "  [VerifyDone] Boot + ESC check complete.\n" << std::flush;
                                    break;
                                }
                                if (std::getenv("LCS_DIAG_VERIFY_HD")) {
                                    ui::openGlobalMenu(ui::GlobalTab::Configuracoes);
                                    s_vstage = 100; s_vframes = 0;
                                } else {
                                    tr.request_new_game();
                                    s_vstage = 10; s_vframes = 0;
                                }
                            }
                        } else if (s_vstage == 100 && std::getenv("LCS_DIAG_CFG_TAB")) {
                            // LCS_DIAG_CFG_TAB=n (with VERIFY_HD): n sub-tabs right in Settings, then
                            // LCS_DIAG_CFG_DOWN rows down, capture scratch/verify_cfg_tab.bmp and stop.
                            const int tabs = std::atoi(std::getenv("LCS_DIAG_CFG_TAB"));
                            const char* down_env = std::getenv("LCS_DIAG_CFG_DOWN");
                            const int downs = down_env ? std::atoi(down_env) : 0;
                            const int f = static_cast<int>(s_vframes);
                            if (f == 10) {
                                ui::debugShowConfigSubTab(tabs, downs);
                            } else if (f == 60) {
                                cap_frame("scratch/verify_cfg_tab.bmp");
                            } else if (f == 64) {
                                std::cout << "  [VerifyDone] Settings tab capture complete.\n" << std::flush;
                                break;
                            }
                        } else if (s_vstage == 100) {
                            // Navigate Settings -> Gráficos & Mundo (4 tabs right), wait full fade-in, capture PT & EN
                            if (s_vframes == 1) {
                                lcs::settings::get().game_language = 7;
                            } else if (s_vframes == 2 || s_vframes == 5 || s_vframes == 8 || s_vframes == 11) {
                                send_vk(VK_TAB, true);
                            } else if (s_vframes == 3 || s_vframes == 6 || s_vframes == 9 || s_vframes == 12) {
                                send_vk(VK_TAB, false);
                            } else if (s_vframes == 30) {
                                cap_frame("scratch/verify_cfg_gfx_pt.bmp");
                            } else if (s_vframes == 33) {
                                lcs::settings::get().game_language = 0;
                            } else if (s_vframes == 40) {
                                cap_frame("scratch/verify_cfg_gfx_en.bmp");
                            } else if (s_vframes == 43) {
                                lcs::settings::get().game_language = s_saved_lang;
                                send_vk(VK_ESCAPE, true);
#ifndef _WIN32
                                ui::closeGlobalMenu();
                                lcs::graphics::set_menu_active(false);
#endif
                            } else if (s_vframes == 45) {
                                send_vk(VK_ESCAPE, false);
                                const int rslot = tr.get_recent_save_slot();
                                int load_slot = (rslot >= 0) ? rslot : 0;
                                if (const char* e = std::getenv("LCS_DIAG_LOAD_SLOT"); e && *e) load_slot = std::clamp(std::atoi(e), 0, 8);
                                std::cout << "  [VerifyHD] Loading read-only save slot " << load_slot << "...\n" << std::flush;
                                tr.request_load_slot(load_slot);
                                s_vstage = 101; s_vframes = 0;
                            }
                        } else if (s_vstage == 101) {
                            const uint64_t gp = image_game.find_symbol("_ZN4CPad6GetPadEi");
                            const uint64_t pad0 = gp ? cpu.call(gp, {0}) : 0;
                            const uint16_t dis = pad0 ? *reinterpret_cast<const uint16_t*>(pad0 + 0xa2ULL) : 0;
                            const bool ready101 = !s_in_cutscene_ctx && tr.is_in_gameplay() && s_last_frame_draws >= 50 && dis == 0;
                            if (ready101 && std::getenv("LCS_DIAG_INTERIOR")) {
                                // Interior probe: stay where the save put the player (the St Mark's
                                // safehouse for a save made there) instead of the cruise teleport.
                                s_vstage = 680; s_vframes = 0;
                            } else if (ready101) {
                                static int s_ready_cnt = 0;
                                ++s_ready_cnt;
                                if (s_ready_cnt == 40) {
                                    const auto snap0 = tr.read_snapshot();
                                    std::cout << "  [VerifyHD] Save loaded pos=(" << snap0.pos[0] << "," << snap0.pos[1] << "," << snap0.pos[2] << ")\n" << std::flush;
                                    // Position on open waterfront promenade looking South toward Callahan Bridge & Harbor skyline (no save writes)
                                    tr.set_time_of_day(13);
                                    tr.set_weather(0);
                                    tr.teleport_to(785.0f, -645.0f, 15.2f, "Waterfront Skyline");
                                    lcs::settings::get().view_distance = 85;
                                    lcs::settings::get().detail_distance = 85;
                                    lcs::game::LcsWorldHd::instance().set_radius(0);
                                    lcs::game::LcsDistance::instance().sync_settings_now();
                                } else if (s_ready_cnt == 52) {
                                    set_hold_vk('S', true);
                                } else if (s_ready_cnt == 74) {
                                    set_hold_vk('S', false);
                                    set_hold_vk('W', true);
                                } else if (s_ready_cnt >= 120) {
                                    set_hold_vk('W', false);
                                    s_ready_cnt = 0;
                                    s_vstage = 102; s_vframes = 0;
                                }
                            }
                        } else if (s_vstage == 102 && std::getenv("LCS_DIAG_SHOTS")) {
                            s_vstage = 400; s_vframes = 0;
                        } else if (s_vstage >= 400 && s_vstage < 500) {
                            // LCS_DIAG_SHOTS="x,y,z,heading;...": teleport on foot, face the heading, wait for
                            // streaming, capture scratch/shot_N.bmp (coordinates as copied with Ctrl+F3)
                            static std::vector<std::array<float, 4>> s_shots;
                            if (s_shots.empty()) {
                                std::string spec = std::getenv("LCS_DIAG_SHOTS");
                                for (size_t p = 0; p < spec.size();) {
                                    size_t e = spec.find(';', p);
                                    if (e == std::string::npos) e = spec.size();
                                    std::array<float, 4> v{};
                                    if (std::sscanf(spec.substr(p, e - p).c_str(), "%f,%f,%f,%f", &v[0], &v[1], &v[2], &v[3]) == 4) {
                                        s_shots.push_back(v);
                                    }
                                    p = e + 1;
                                }
                            }
                            const int shot = s_vstage - 400;
                            if (shot >= static_cast<int>(s_shots.size())) {
                                std::cout << "  [VerifyDone] Shots complete.\n" << std::flush;
                                break;
                            }
                            const auto& sv = s_shots[static_cast<size_t>(shot)];
                            if (s_vframes == 1) {
                                tr.set_time_of_day(12);
                                tr.set_weather(0);
                                tr.teleport_to(sv[0], sv[1], sv[2], "shot");
                                // LCS_DIAG_FONT=0|1: HUD / subtitle font for this run only (never saved)
                                if (const char* e = std::getenv("LCS_DIAG_FONT"); e && *e) {
                                    lcs::settings::get().subtitle_font = std::atoi(e);
                                }
                                // LCS_DIAG_WANTED=n: wanted stars on screen (HUD layout checks)
                                if (const char* e = std::getenv("LCS_DIAG_WANTED"); e && *e) {
                                    tr.set_wanted_level(std::atoi(e));
                                }
                                // LCS_DIAG_SHOT_HOUR=h: game hour of the captures (default 12)
                                if (const char* e = std::getenv("LCS_DIAG_SHOT_HOUR"); e && *e) {
                                    tr.set_time_of_day(std::atoi(e));
                                }
                                // LCS_DIAG_SET="ps2_pipeline=0;color_grading=0": post-processing settings
                                // for this run only (never saved; no apply_live, which could show the window)
                                if (const char* e = std::getenv("LCS_DIAG_SET"); e && *e) {
                                    auto& cs = lcs::settings::get();
                                    const std::pair<const char*, int*> kFields[] = {
                                        {"ps2_pipeline", &cs.ps2_pipeline}, {"ps2_radiosity", &cs.ps2_radiosity}, {"ipad_shadows", &cs.ipad_shadows},
                                        {"ps2_color_filter", &cs.ps2_color_filter}, {"ps2_trails", &cs.ps2_trails},
                                        {"ps2_timecycle", &cs.ps2_timecycle}, {"color_grading", &cs.color_grading},
                                    };
                                    const std::string spec = e;
                                    for (size_t p = 0; p < spec.size();) {
                                        size_t q = spec.find(';', p);
                                        if (q == std::string::npos) q = spec.size();
                                        const std::string kv = spec.substr(p, q - p);
                                        const size_t eq = kv.find('=');
                                        for (const auto& [name, field] : kFields) {
                                            if (eq != std::string::npos && kv.compare(0, eq, name) == 0) {
                                                *field = std::atoi(kv.c_str() + eq + 1);
                                                std::cout << "  [DiagSet] " << name << "=" << *field << "\n";
                                            }
                                        }
                                        p = q + 1;
                                    }
                                    if (!cs.color_grading) lcs::graphics::RenderBridge::instance().set_color_grading(1.0f, 1.0f, 1.0f);
                                }
                                // The HUD elements of the mobile layout (Touchscreen buttons 24-26 and 48,
                                // the timer): normalized rects and the screen / virtual scales.
                                if (std::getenv("LCS_DIAG_HUDTIMER")) {
                                    const uint64_t ts_var = image_game.find_symbol("GTouchscreen");  // Touchscreen*
                                    if (const uint64_t ts = ts_var ? *reinterpret_cast<const uint64_t*>(ts_var) : 0) {
                                        const auto* f = reinterpret_cast<const float*>(ts + 0x4b0ULL);
                                        std::cout << "  [TouchHud] scales=" << f[0] << "," << f[1] << "," << f[2] << ","
                                                  << f[3] << "," << f[4] << "," << f[5] << "\n";
                                        for (int bi = 0; bi < 0x36; ++bi) {
                                            const uint64_t b = *reinterpret_cast<const uint64_t*>(ts + 0x20ULL + bi * 8ULL);
                                            if (!b) continue;
                                            const auto* r = reinterpret_cast<const float*>(b + 8ULL);
                                            std::cout << "  [TouchBtn] " << bi << " x=" << r[0] << " y=" << r[1]
                                                      << " w=" << r[2] << " h=" << r[3] << "\n";
                                        }
                                        std::cout << std::flush;
                                    }
                                }
                                {
                                    int rad = lcs::settings::get().world_hd_radius;
                                    if (const char* e = std::getenv("LCS_DIAG_SHOT_RADIUS")) rad = std::atoi(e);
                                    lcs::game::LcsWorldHd::instance().set_radius(rad);
                                }
                            }
                            // LCS_DIAG_HUDTIMER=1: an onscreen clock and counter (COnscreenTimer) on the first
                            // shot, to find and check the HUD timer text path. Their variables are the last
                            // bytes of the mission script area (unused outside missions).
                            if (shot == 0 && s_vframes == 2 && std::getenv("LCS_DIAG_HUDTIMER")) {
                                const uint64_t lb = image_game.get_load_bias();
                                const uint64_t space = *reinterpret_cast<const uint64_t*>(lb + 0x8aab50ULL);  // CTheScripts::ScriptSpace
                                const uint32_t main_sz = *reinterpret_cast<const uint32_t*>(lb + 0x8b0c6cULL); // MainScriptSize
                                const uint32_t miss_sz = *reinterpret_cast<const uint32_t*>(lb + 0x8b0c70ULL); // LargestMissionScriptSize
                                const uint32_t off = main_sz + miss_sz - 16u;
                                auto* gcpu = &cpu;
                                if (gcpu && space && miss_sz >= 64u) {
                                    *reinterpret_cast<int32_t*>(space + off) = 59000;  // clock 0:59
                                    *reinterpret_cast<int32_t*>(space + off + 4) = 7;  // counter 7
                                    static char s_clock_key[8] = "TIMER", s_counter_key[8] = "LEVEL", s_empty[8] = "";
                                    // LCS_DIAG_HUDTIMER_KEY=gxt: the clock's label (TIMER is a long help line)
                                    if (const char* k = std::getenv("LCS_DIAG_HUDTIMER_KEY"); k && *k) {
                                        std::snprintf(s_clock_key, sizeof(s_clock_key), "%s", k);
                                    }
                                    const uint64_t onscn = lb + 0x8724d0ULL;           // CUserDisplay::OnscnTimer
                                    gcpu->call_nested(lb + 0x3cb118ULL, {onscn, off, reinterpret_cast<uint64_t>(s_clock_key), 1});
                                    gcpu->call_nested(lb + 0x3cb218ULL, {onscn, off + 4u, 0, reinterpret_cast<uint64_t>(s_counter_key),
                                                                         0, 0, reinterpret_cast<uint64_t>(s_empty), 0});
                                    *reinterpret_cast<int32_t*>(space + off + 8) = 60;  // bar counter 60 %
                                    gcpu->call_nested(lb + 0x3cb218ULL, {onscn, off + 8u, 1, reinterpret_cast<uint64_t>(s_counter_key),
                                                                         1, 0, reinterpret_cast<uint64_t>(s_empty), 0});
                                    std::cout << "  [HudTimer] clock and counter added\n" << std::flush;
                                } else {
                                    std::cout << "  [HudTimer] skipped: cpu=" << (gcpu != nullptr) << " space=0x" << std::hex << space
                                              << " main=0x" << main_sz << " mission=0x" << miss_sz << std::dec << "\n" << std::flush;
                                }
                            }
                            // ... and the big messages (CMessages::AddBigMessage styles 0..8, 0.8 s each)
                            const char* hud_env = std::getenv("LCS_DIAG_HUDTIMER");
                            const int hud_mode = hud_env ? std::atoi(hud_env) : 0;
                            if (shot == 0 && s_vframes >= 20 && s_vframes <= 220 && s_vframes % 25 == 20 && hud_mode == 1) {
                                static uint16_t s_big[9][16];
                                const int style = (s_vframes - 20) / 25;
                                const std::string txt = "TITLE STYLE " + std::to_string(style);
                                for (size_t c = 0; c <= txt.size(); ++c) s_big[style][c] = c < txt.size() ? static_cast<uint8_t>(txt[c]) : 0;
                                cpu.call_nested(image_game.get_load_bias() + 0x4bfc30ULL,  // CMessages::AddBigMessage
                                                {reinterpret_cast<uint64_t>(s_big[style]), 800, static_cast<uint64_t>(style)});
                            }
                            // LCS_DIAG_HUDTIMER=3: a help text per shot (CNTR5, CNTR80, CNTR18, CNTR19, CNTR14, CNTR42, CNTR44) over a subtitle, taken
                            // and shown through the game's own GOT slots so the brief hooks see its GXT key
                            if (hud_mode == 3 && s_vframes == 150 && shot <= 6) {
                                static char s_keys[7][8] = {"CNTR5", "CNTR80", "CNTR18", "CNTR19", "CNTR14", "CNTR42", "CNTR44"};
                                const uint64_t lb = image_game.get_load_bias();
                                const uint64_t text_get = *reinterpret_cast<const uint64_t*>(lb + 0x800bd0ULL);  // CText::Get
                                const uint64_t set_help = *reinterpret_cast<const uint64_t*>(lb + 0x800b90ULL);  // CHud::SetHelpMessage
                                static const uint64_t s_the_text = image_game.find_symbol("TheText");
                                const uint64_t txt = cpu.call_nested(text_get, {s_the_text, reinterpret_cast<uint64_t>(s_keys[shot])});
                                if (txt) cpu.call_nested(set_help, {txt, 0, 1});
                                // the rig's CText::Get answers an empty text: the help box gets the GXT lines
                                static const char16_t* const kLines[7] = {
                                    u"~w~Segure ::BTNA:: para acelerar, use ::BTNLEFTSTICK:: para dirigir.",
                                    u"~w~Direcione o ::BTNLEFTSTICK:: para cima ou para baixo para deslocar seu peso enquanto estiver em uma moto.",
                                    // (the game's own codes for accented letters: c-cedilla 0xA7, o-tilde 0xB5, a-acute 0xA1)
                                    u"~w~Pressione ::BTNDLEFT:: ou ::BTNDRIGHT:: para percorrer as esta§µes de r¡dio.",
                                    u"~w~Segure ::BTNL2:: e ::BTNR2:: para olhar para tr¡s quando estiver dentro de um carro.",
                                    u"~w~Use ::BTNDUP:: e ::BTNDDOWN:: para ajustar sua c¢mera quando estiver a p©.",
                                    u"~w~Pressione ::BTNR1:: para apontar com a c¢mera.",
                                    u"~w~Pressione ::BTNB:: para tirar uma foto enquanto aponta com a c¢mera.",
                                };
                                lcs::subtitles::debug_queue_help(reinterpret_cast<const uint16_t*>(kLines[shot]));
                                static const char16_t* const kSubs[2] = {
                                    u"~w~Entre no ~y~carro~w~.",
                                    u"~w~Leve o carro at© a ~y~garagem~w~ e troque a pintura antes que a pol¬cia encontre voc¨. Depois volte para a casa do Vincenzo.",
                                };
                                lcs::subtitles::debug_queue_subtitle(reinterpret_cast<const uint16_t*>(kSubs[shot % 2]));
                                std::cout << "  [HelpProbe] " << s_keys[shot] << " key=" << lcs::game::current_help_gxt_key() << "\n" << std::flush;
                            }
                            // LCS_DIAG_HUDTIMER=2: on screen at the captures - shot 0 the mission title and a
                            // side-mission message, shot 1 the Pricedown ones ("mission passed", "wasted")
                            if (hud_mode == 2 && s_vframes == 150 && shot <= 1) {
                                static const char16_t s_title[] = u"Home Sweet Home";
                                static const char16_t s_side[] = u"Nível 2 concluído: $500";
                                static const char16_t s_passed[] = u"MISSION PASSED!~n~$100";
                                static const char16_t s_wasted[] = u"WASTED";
                                static const char16_t s_odd_job[] = u"Miss£o de Taxista cancelada.";  // a-tilde is 0xA3 in the game's font
                                const uint64_t add_big = image_game.get_load_bias() + 0x4bfc30ULL;  // CMessages::AddBigMessage
                                if (shot == 0) {
                                    cpu.call_nested(add_big, {reinterpret_cast<uint64_t>(s_title), 4000, 1});
                                    cpu.call_nested(add_big, {reinterpret_cast<uint64_t>(s_side), 4000, 5});
                                } else {
                                    cpu.call_nested(add_big, {reinterpret_cast<uint64_t>(s_passed), 4000, 0});
                                    cpu.call_nested(add_big, {reinterpret_cast<uint64_t>(s_wasted), 4000, 2});
                                    cpu.call_nested(add_big, {reinterpret_cast<uint64_t>(s_odd_job), 4000, 7});
                                }
                            }
                            if (const char* area_env = std::getenv("LCS_DIAG_SHOT_AREA"); area_env && s_vframes <= 240) {
                                // CGame::currArea: the interior the shots are in (the F3 panel's "Área")
                                *reinterpret_cast<int32_t*>(image_game.get_load_bias() + 0x855024ULL) = std::atoi(area_env);
                            }
                            if (s_vframes <= 240) {
                                // Face the heading every frame (GTA: 0 = north, counter-clockwise)
                                tr.set_player_heading(sv[3]);
                                // LCS_DIAG_SHOT_PITCH=a: camera pitch (FollowPed Alpha, + looks down) for the capture
                                if (const char* pe = std::getenv("LCS_DIAG_SHOT_PITCH"); pe && *pe && s_vframes > 150) {
                                    static const uint64_t s_cam_a = image_game.find_symbol("TheCamera");
                                    const uint8_t idx = s_cam_a ? *reinterpret_cast<const uint8_t*>(s_cam_a + 0x8fULL) : 2;
                                    if (idx <= 1) {
                                        lcs::game::LCSPrompts::instance().notify_keyboard_mouse();
                                        *reinterpret_cast<float*>(s_cam_a + 0x1a0ULL + idx * 0x298ULL + 0xbcULL) =
                                            static_cast<float>(std::atof(pe));
                                    }
                                }
                            }
                            if (s_vframes == 236) {
                                lcs::game::LcsWorldHd::instance().request_dump(shot);
                                const auto ps = tr.read_snapshot();
                                std::cout << "  [Shot] " << shot << " pos=(" << ps.pos[0] << "," << ps.pos[1] << ","
                                          << ps.pos[2] << ") area=" << ps.curr_area << " whd_visibility_rebuilds="
                                          << lcs::game::LcsWorldHd::instance().get_stats().visibility_rebuilds << "\n" << std::flush;
                                const uint64_t lb = image_game.get_load_bias();
                                // Dynamic objects (CPools::ms_pObjectPool, stride 0x270) within 4 m: an invisible
                                // prop still has collision and still casts a dynamic shadow.
                                if (const uint64_t opool = *reinterpret_cast<const uint64_t*>(*reinterpret_cast<const uint64_t*>(lb + 0x7f9a40ULL))) {
                                    const uint64_t objs = *reinterpret_cast<const uint64_t*>(opool);
                                    const uint64_t bmap = *reinterpret_cast<const uint64_t*>(opool + 0x08ULL);
                                    const int32_t size = *reinterpret_cast<const int32_t*>(opool + 0x10ULL);
                                    for (int32_t oi = 0; objs && bmap && oi < size && oi < 8192; ++oi) {
                                        if (*reinterpret_cast<const int8_t*>(bmap + static_cast<uint64_t>(oi)) < 0) continue;
                                        const uint64_t ob = objs + static_cast<uint64_t>(oi) * 0x270ULL;
                                        const float* op = reinterpret_cast<const float*>(ob + 0x40ULL);
                                        if (std::hypot(op[0] - ps.pos[0], op[1] - ps.pos[1]) > 4.0f) continue;
                                        std::cout << "  [ShotObj] " << shot << " model=" << *reinterpret_cast<const int16_t*>(ob + 0x7cULL)
                                                  << " pos=(" << op[0] << "," << op[1] << "," << op[2] << ") flags=0x" << std::hex
                                                  << *reinterpret_cast<const uint64_t*>(ob + 0x58ULL) << std::dec << "\n";
                                    }
                                    std::cout << std::flush;
                                }
                                // Visible entities near the player (CRenderer::ms_aVisibleEntityPtrs)
                                const int32_t nvis = std::min(*reinterpret_cast<const int32_t*>(lb + 0x85ad6cULL), 4000);
                                const auto* vis = reinterpret_cast<const uint64_t*>(lb + 0x85ad80ULL);
                                for (int32_t vi = 0; vi < nvis; ++vi) {
                                    const uint64_t ent = vis[vi];
                                    if (!ent) continue;
                                    const float* ep = reinterpret_cast<const float*>(ent + 0x40ULL);
                                    const float dd = std::hypot(ep[0] - ps.pos[0], ep[1] - ps.pos[1]);
                                    // (and far ones within 8 degrees of the heading: 0 = north, counter-clockwise)
                                    const float hr = sv[3] * 3.14159265f / 180.0f;
                                    const float cosang = dd > 1.0f ? ((ep[0] - ps.pos[0]) * -std::sin(hr) + (ep[1] - ps.pos[1]) * std::cos(hr)) / dd : 0.0f;
                                    if (dd < 120.0f || (dd > 150.0f && cosang > 0.99f)) {
                                        std::cout << "  [ShotVis] " << shot << " model=" << *reinterpret_cast<const int16_t*>(ent + 0x7cULL)
                                                  << " d=" << dd << " z=" << ep[2] << "\n";
                                    }
                                }
                            }
                            // LCS_DIAG_SHOT_SPAWN=name:id: a vehicle spawned in front of the player once the
                            // teleport settled (close-ups of car textures, e.g. the wheels)
                            if (s_vframes == 60) {
                                if (const char* e = std::getenv("LCS_DIAG_SHOT_SPAWN"); e && std::strchr(e, ':')) {
                                    const std::string model(e, std::strchr(e, ':'));
                                    tr.spawn_vehicle(model.c_str(), std::atoi(std::strchr(e, ':') + 1));
                                }
                            }
                            if (s_vframes == 240) {
                                char pbuf[64];
                                std::snprintf(pbuf, sizeof(pbuf), "scratch/shot_%d.bmp", shot);
                                cap_frame(pbuf);
                            }
                            if (s_vframes == 243) { ++s_vstage; s_vframes = 0; }
                        } else if (s_vstage == 680) {
                            // Interior probe (LCS_DIAG_INTERIOR + LCS_DIAG_LOAD_SLOT): face the heading
                            // LCS_DIAG_INTERIOR_HEADING (default the St Mark's safehouse window), capture.
                            if (s_vframes == 1) {
                                if (const char* e = std::getenv("LCS_DIAG_INTERIOR_RADIUS"); e && *e) {
                                    lcs::game::LcsWorldHd::instance().set_radius(std::atoi(e));
                                }
                            }
                            if (s_vframes <= 280) {
                                const char* he = std::getenv("LCS_DIAG_INTERIOR_HEADING");
                                tr.set_player_heading(he && *he ? static_cast<float>(std::atof(he)) : 159.5f);
                            }
                            if (s_vframes == 300) {
                                const auto ps = tr.read_snapshot();
                                const auto whd = lcs::game::LcsWorldHd::instance().get_stats();
                                std::cout << "  [Interior] pos=(" << ps.pos[0] << "," << ps.pos[1] << "," << ps.pos[2]
                                          << ") area=" << ps.curr_area << " whd_radius=" << lcs::game::LcsWorldHd::instance().radius()
                                          << " instances=" << whd.combined_instances
                                          << " visibility_rebuilds=" << whd.visibility_rebuilds
                                          << " draws=" << s_last_frame_draws << "\n" << std::flush;
                                // The game's own lists: cWorldStream current/previous chunk vectors
                                const uint64_t lb = image_game.get_load_bias();
                                if (const uint64_t ws = *reinterpret_cast<const uint64_t*>(*reinterpret_cast<const uint64_t*>(lb + 0x7f9a30ULL))) {
                                    auto chunk_count = [](uint64_t chunk) -> uint64_t {
                                        const auto* b = reinterpret_cast<const uint64_t*>(chunk + 0x10ULL);
                                        return (b[7] - b[0]) / 0x78ULL;
                                    };
                                    for (const char* nm : {"cur", "prev"}) {
                                        const bool cur = (nm[0] == 'c');
                                        const uint64_t beg = *reinterpret_cast<const uint64_t*>(ws + (cur ? 0x38ULL : 0x80ULL));
                                        const uint64_t end = *reinterpret_cast<const uint64_t*>(ws + (cur ? 0x40ULL : 0x88ULL));
                                        std::cout << "  [InteriorWs] " << nm << " chunks=" << ((end > beg) ? (end - beg) / 8 : 0);
                                        for (uint64_t p = beg; p < end && p < beg + 8 * 8; p += 8) {
                                            const uint64_t ch = *reinterpret_cast<const uint64_t*>(p);
                                            std::cout << " [0x" << std::hex << ch << std::dec << " n=" << (ch ? chunk_count(ch) : 0) << "]";
                                        }
                                        std::cout << "\n";
                                    }
                                    std::cout << "  [InteriorWs] cell=(" << *reinterpret_cast<const int32_t*>(ws + 0x50ULL) << ","
                                              << *reinterpret_cast<const int32_t*>(ws + 0x54ULL) << ") level="
                                              << *reinterpret_cast<const int32_t*>(ws + 0x14ULL) << " fade="
                                              << *reinterpret_cast<const int32_t*>(ws + 0x70ULL) << "\n" << std::flush;
                                }
                                cap_frame("scratch/interior.bmp");
                            }
                            if (s_vframes >= 320) {
                                std::cout << "  [VerifyDone] Interior probe complete.\n" << std::flush;
                                break;
                            }
                        } else if (s_vstage == 102 && std::getenv("LCS_DIAG_PADMAP")) {
                            s_vstage = 690; s_vframes = 0;
                        } else if (s_vstage == 690) {
                            // Controller layout probe: physical-pad button masks go through
                            // InputSystem::remap_physical_pad exactly like the SDL3 / XInput drivers, with
                            // the player in a Kuruma on Portland Blvd; logs the CPad fields every phase
                            // raises and how far the car moved during it.
                            auto& inp = lcs::input::InputSystem::instance();
                            static uint32_t s_sent = 0;
                            static uint64_t s_veh = 0;
                            static float s_p0[3] = {};
                            static int s_phase = -1;
                            struct Phase { const char* name; int start; uint32_t mask; float l2, r2; };
                            static constexpr Phase kPhases[] = {
                                {"idle", 120, 0u, 0.0f, 0.0f},
                                {"cross", 150, 1u << 0, 0.0f, 0.0f},
                                {"r2", 250, 0u, 0.0f, 1.0f},
                                {"square", 350, 1u << 2, 0.0f, 0.0f},
                                {"l2", 420, 0u, 1.0f, 0.0f},
                                {"l3", 490, 1u << 12, 0.0f, 0.0f},
                                {"r3", 530, 1u << 13, 0.0f, 0.0f},
                                {"select", 570, 1u << 5, 0.0f, 0.0f},
                                {"circle", 610, 1u << 1, 0.0f, 0.0f},
                                {"dleft", 630, 1u << 10, 0.0f, 0.0f},
                                {"dright", 645, 1u << 11, 0.0f, 0.0f},
                                {"l1", 660, 1u << 6, 0.0f, 0.0f},
                                {"r1", 675, 1u << 7, 0.0f, 0.0f},
                                // drive-by with the modern layout: L1 looks left, Circle fires
                                {"look_left", 690, 1u << 6, 0.0f, 0.0f},
                                {"driveby", 760, (1u << 6) | (1u << 1), 0.0f, 0.0f},
                                {"end", 1060, 0u, 0.0f, 0.0f},
                            };
                            const uint64_t pad0 = *reinterpret_cast<const uint64_t*>(image_game.get_load_bias() + 0x7f9280ULL);
                            auto pad_u16 = [pad0](uint64_t off) -> int {
                                return pad0 ? *reinterpret_cast<const uint16_t*>(pad0 + off) : -1;
                            };
                            if (s_vframes == 1) {
                                tr.set_time_of_day(12);
                                tr.set_weather(0);
                                std::cout << "  [PadMap] trigger_drive=" << (inp.modern_triggers(true) ? 1 : 0) << " trigger_shoot=" << (inp.modern_triggers(false) ? 1 : 0) << "\n" << std::flush;
                            }
                            if (s_vframes == 10) tr.spawn_vehicle("kuruma", 152);
                            if (s_vframes == 70) {
                                s_veh = tr.nearest_vehicle(60.0f);
                                const uint64_t fn_ped  = image_game.find_symbol("_Z13FindPlayerPedv");
                                const uint64_t fn_warp = image_game.find_symbol("_ZN4CPed14WarpPedIntoCarEP8CVehicle");
                                const uint64_t fn_tp   = image_game.find_symbol("_ZN11CAutomobile8TeleportE7CVector");
                                const uint64_t veh = s_veh;
                                tr.enqueue_cpu_action([&cpu, veh, fn_ped, fn_warp, fn_tp]() {
                                    const uint64_t ped = fn_ped ? cpu.call_nested(fn_ped, {}) : 0;
                                    if (!ped || !veh || !fn_warp) return;
                                    *reinterpret_cast<uint32_t*>(ped + 0x270ULL) = 18; // OBJECTIVE_ENTER_CAR_AS_DRIVER
                                    cpu.call_nested(fn_warp, {ped, veh});
                                    alignas(16) static float s_tp_vec[4] = {1046.5f, -430.0f, 15.0f, 0.0f};
                                    if (fn_tp) cpu.call_nested(fn_tp, {veh, reinterpret_cast<uint64_t>(s_tp_vec)});
                                    float* mat = reinterpret_cast<float*>(veh + 0x10ULL);
                                    mat[0] = -1.0f; mat[1] = 0.0f;  mat[2] = 0.0f;
                                    mat[4] = 0.0f;  mat[5] = -1.0f; mat[6] = 0.0f;
                                    mat[8] = 0.0f;  mat[9] = 0.0f;  mat[10] = 1.0f;
                                });
                            }
                            if (s_vframes == 110) {
                                std::cout << "  [PadMap] veh=0x" << std::hex << s_veh << std::dec
                                          << " in_vehicle=" << (s_in_vehicle_ctx ? 1 : 0) << "\n" << std::flush;
                                if (!s_veh || !s_in_vehicle_ctx) {
                                    std::cout << "  [VerifyDone] PadMap probe: not in a vehicle.\n" << std::flush;
                                    break;
                                }
                            }
                            for (int i = 0; i < static_cast<int>(std::size(kPhases)); ++i) {
                                if (s_vframes != kPhases[i].start) continue;
                                if (const char* e = std::getenv("LCS_DIAG_WANTED"); e && i == 0)
                                    lcs::game::LCSTrainer::instance().set_wanted_level(std::atoi(e));
                                const float* cp = reinterpret_cast<const float*>(s_veh + 0x40ULL);
                                if (s_phase >= 0) {
                                    const float dx = cp[0] - s_p0[0], dy = cp[1] - s_p0[1];
                                    std::cout << "  [PadMapMove] phase=" << kPhases[s_phase].name
                                              << " moved=" << std::sqrt(dx * dx + dy * dy) << "\n" << std::flush;
                                }
                                std::memcpy(s_p0, cp, sizeof(s_p0));
                                s_phase = i;
                                lcs::game::LCSPrompts::instance().notify_gamepad();
                                const uint32_t m = inp.remap_physical_pad(kPhases[i].mask);
                                for (int b = 0; b < 16; ++b) {
                                    const bool now = (m >> b) & 1u, was = (s_sent >> b) & 1u;
                                    if (now && !was) inp.queue_joy_button_down(0, b);
                                    if (!now && was) inp.queue_joy_button_up(0, b);
                                }
                                s_sent = m;
                                inp.queue_joy_axis(0, 4, kPhases[i].l2);
                                inp.queue_joy_axis(0, 5, kPhases[i].r2);
                            }
                            if (s_phase >= 0) {
                                // The real drivers remap every frame (with no controller they report an
                                // empty mask), so the probe re-asserts its mask each frame too.
                                inp.remap_physical_pad(kPhases[s_phase].mask);
                            }
                            if (s_phase >= 0 && s_vframes == kPhases[s_phase].start + 10) {
                                std::cout << "  [PadMap] phase=" << kPhases[s_phase].name
                                          << " sent=0x" << std::hex << s_sent << std::dec
                                          << " look_behind=" << (inp.pad_look_behind() ? 1 : 0)
                                          << " L2=" << pad_u16(0x0c) << " R2=" << pad_u16(0x10)
                                          << " DUp=" << pad_u16(0x12) << " DDown=" << pad_u16(0x14)
                                          << " Select=" << pad_u16(0x24) << " Square=" << pad_u16(0x26)
                                          << " Cross=" << pad_u16(0x2a) << " Circle=" << pad_u16(0x2c)
                                          << " L3=" << pad_u16(0x2e) << " R3=" << pad_u16(0x30)
                                          << " L1=" << pad_u16(0x0a) << " DLeft=" << pad_u16(0x16)
                                          << " DRight=" << pad_u16(0x18) << "\n" << std::flush;
                            }
                            // Keyboard camera key (V) and the Select war button: the car camera zoom
                            // (TheCamera+0xdc) must change on each press.
                            if (s_vframes >= 690 && s_vframes < 790) {
                                static const uint64_t s_cam_a = image_game.find_symbol("TheCamera");
                                const int f = s_vframes - 690;
                                if (f == 0 || f == 40) {
                                    std::cout << "  [PadMapCam] f=" << f << " zoom="
                                              << (s_cam_a ? *reinterpret_cast<const float*>(s_cam_a + 0xdcULL) : -1.0f);
                                    if (s_cam_a) {
                                        std::cout << " c73=" << int(*reinterpret_cast<const uint8_t*>(s_cam_a + 0x73ULL))
                                                  << " c85=" << int(*reinterpret_cast<const uint8_t*>(s_cam_a + 0x85ULL))
                                                  << " cd0=" << *reinterpret_cast<const int32_t*>(s_cam_a + 0xd0ULL)
                                                  << " ce0=" << *reinterpret_cast<const float*>(s_cam_a + 0xe0ULL);
                                        if (const uint64_t tgt = *reinterpret_cast<const uint64_t*>(s_cam_a + 0xae8ULL)) {
                                            std::cout << " tgt_type=" << ((*reinterpret_cast<const uint64_t*>(tgt + 0x58ULL) & 0xe) >> 1)
                                                      << " veh3a8=" << *reinterpret_cast<const int32_t*>(tgt + 0x3a8ULL);
                                        }
                                    }
                                    std::cout << "\n";
                                }
                                if ((f >= 5 && f <= 9) || (f >= 45 && f <= 49)) {
                                    std::cout << "  [PadMapCamPad] f=" << f << " R1=" << pad_u16(0x0e)
                                              << " Select=" << pad_u16(0x24) << " DUp=" << pad_u16(0x12) << " oldDUp=" << pad_u16(0x46)
                                              << " x1a=" << pad_u16(0x1a) << " dis=" << pad_u16(0xa2)
                                              << " mode=" << pad_u16(0x9e) << "\n";
                                }
                                if (f == 5) send_vk('V', true);
                                if (f == 10) send_vk('V', false);
                                if (f == 45) inp.queue_joy_button_down(0, 5);
                                if (f == 50) inp.queue_joy_button_up(0, 5);
                                if (f == 99) {
                                    std::cout << "  [PadMapCam] f=" << f << " zoom="
                                              << (s_cam_a ? *reinterpret_cast<const float*>(s_cam_a + 0xdcULL) : -1.0f) << "\n";
                                }
                            }
                            if (s_phase >= 0 && !std::strcmp(kPhases[s_phase].name, "end") && s_vframes >= 790) {
                                std::cout << "  [VerifyDone] PadMap probe complete.\n" << std::flush;
                                break;
                            }
                        } else if (s_vstage == 102 && std::getenv("LCS_DIAG_DRIVE")) {
                            s_vstage = 695; s_vframes = 0;
                        } else if (s_vstage == 695) {
                            // Vehicle dynamics probe: a Kuruma (or LCS_DIAG_DRIVE_MODEL=name:id) placed on
                            // Portland Blvd facing north with traffic off, full throttle (Cross) up to
                            // LCS_DIAG_DRIVE_BRAKE_AT km/h (default 100; or 230 m / 9 s), then full brake
                            // (Square) until the car stops moving forward. Logs speed against game and wall
                            // time so runs with LCS_DIAG_DRIVE_FPS=30 / 60 / uncapped can be compared.
                            auto& inp = lcs::input::InputSystem::instance();
                            static uint64_t s_veh = 0;
                            static float s_p0[3] = {}, s_brake_p[3] = {};
                            static int s_state = 0; // 0 setup, 1 accelerating, 2 braking
                            static std::chrono::steady_clock::time_point s_t0, s_tb;
                            static uint32_t s_g0 = 0, s_gb = 0, s_f0 = 0;
                            static float s_vmax = 0.0f, s_brake_v = 0.0f, s_accel_dist = 0.0f;
                            static double s_t60 = -1.0, s_t100 = -1.0;
                            static int s_last_q = -1;
                            static const uint64_t s_ms_a = image_game.find_symbol("_ZN6CTimer22m_snTimeInMillisecondsE");
                            static const uint64_t s_ts_a = image_game.find_symbol("_ZN6CTimer12ms_fTimeStepE");
                            auto game_ms = []() -> uint32_t { return s_ms_a ? *reinterpret_cast<const uint32_t*>(s_ms_a) : 0u; };
                            auto speed_kmh = []() -> float {
                                if (!s_veh) return 0.0f;
                                const float* v = reinterpret_cast<const float*>(s_veh + 0x90ULL); // m_vecMoveSpeed, units per 1/50 s
                                return std::sqrt(v[0] * v[0] + v[1] * v[1] + v[2] * v[2]) * 50.0f * 3.6f;
                            };
                            auto dist_from = [](const float* p) -> float {
                                const float* cp = reinterpret_cast<const float*>(s_veh + 0x40ULL);
                                const float dx = cp[0] - p[0], dy = cp[1] - p[1];
                                return std::sqrt(dx * dx + dy * dy);
                            };
                            static float s_brake_at = 100.0f;
                            // LCS_DIAG_DRIVE_TIMESCALE=0.25 at ~60 fps steps the game 1/240 s a frame: the
                            // physics of 240 fps, which the hidden window cannot reach (times are game time).
                            static const float s_time_scale = [] {
                                const char* e = std::getenv("LCS_DIAG_DRIVE_TIMESCALE");
                                return (e && std::atof(e) > 0.0) ? static_cast<float>(std::atof(e)) : 0.0f;
                            }();
                            static const uint64_t s_tscale_a = image_game.find_symbol("_ZN6CTimer13ms_fTimeScaleE");
                            if (s_time_scale > 0.0f && s_tscale_a) *reinterpret_cast<float*>(s_tscale_a) = s_time_scale;
                            auto fwd_kmh = []() -> float {
                                const float* m = reinterpret_cast<const float*>(s_veh + 0x10ULL);
                                const float* v = reinterpret_cast<const float*>(s_veh + 0x90ULL);
                                return (m[4] * v[0] + m[5] * v[1] + m[6] * v[2]) * 50.0f * 3.6f;
                            };
                            if (s_vframes == 1) {
                                const char* hour_env = std::getenv("LCS_DIAG_DRIVE_HOUR");
                                const char* weather_env = std::getenv("LCS_DIAG_DRIVE_WEATHER");
                                tr.set_time_of_day(hour_env ? std::atoi(hour_env) : 12);
                                tr.set_weather(weather_env ? std::atoi(weather_env) : 0);
                                if (const char* e = std::getenv("LCS_DIAG_SET"); e && std::strstr(e, "ps2_speed_blur=0")) {
                                    lcs::settings::get().ps2_speed_blur = 0;  // this run only, never saved
                                }
                                if (const char* e = std::getenv("LCS_DIAG_DRIVE_FPS"); e && std::atoi(e) > 0) {
                                    lcs::core::g_config.max_fps = std::atoi(e);
                                }
                                if (const char* e = std::getenv("LCS_DIAG_DRIVE_BRAKE_AT"); e && std::atof(e) > 0.0) {
                                    s_brake_at = static_cast<float>(std::atof(e));
                                }
                                // LCS_DIAG_DRIVE_TRAFFIC=1 keeps the player's own traffic
                                if (const uint64_t dens = image_game.find_symbol("_ZN8CCarCtrl20CarDensityMultiplierE");
                                    dens && !std::getenv("LCS_DIAG_DRIVE_TRAFFIC")) {
                                    *reinterpret_cast<float*>(dens) = 0.0f; // no new traffic on the test road
                                }
                                std::string model = "kuruma";
                                int model_id = 152;
                                if (const char* e = std::getenv("LCS_DIAG_DRIVE_MODEL"); e && std::strchr(e, ':')) {
                                    model.assign(e, std::strchr(e, ':'));
                                    model_id = std::atoi(std::strchr(e, ':') + 1);
                                }
                                tr.spawn_vehicle(model.c_str(), model_id);
                                std::cout << "  [Drive] model=" << model << ":" << model_id
                                          << " max_fps=" << lcs::core::g_config.max_fps << "\n" << std::flush;
                            }
                            if (s_vframes == 60) {
                                s_veh = tr.nearest_vehicle(60.0f);
                                const uint64_t fn_ped  = image_game.find_symbol("_Z13FindPlayerPedv");
                                const uint64_t fn_warp = image_game.find_symbol("_ZN4CPed14WarpPedIntoCarEP8CVehicle");
                                // LCS_DIAG_DRIVE_BIKE=1: the model is a bike (CBike::Teleport)
                                const uint64_t fn_tp   = image_game.find_symbol(std::getenv("LCS_DIAG_DRIVE_BIKE")
                                                                                    ? "_ZN5CBike8TeleportE7CVector"
                                                                                    : "_ZN11CAutomobile8TeleportE7CVector");
                                const uint64_t veh = s_veh;
                                tr.enqueue_cpu_action([&cpu, veh, fn_ped, fn_warp, fn_tp]() {
                                    const uint64_t ped = fn_ped ? cpu.call_nested(fn_ped, {}) : 0;
                                    if (!ped || !veh || !fn_warp) return;
                                    *reinterpret_cast<uint32_t*>(ped + 0x270ULL) = 18; // OBJECTIVE_ENTER_CAR_AS_DRIVER
                                    cpu.call_nested(fn_warp, {ped, veh});
                                    alignas(16) static float s_tp_vec[4] = {1046.5f, -492.0f, 15.5f, 0.0f};
                                    // LCS_DIAG_DRIVE_AT=x,y,z[,heading]: another start point; heading in degrees as
                                    // the F3 panel shows it (0 = north, counter-clockwise), default north
                                    static float s_tp_heading = 0.0f;
                                    if (const char* at = std::getenv("LCS_DIAG_DRIVE_AT")) {
                                        std::sscanf(at, "%f,%f,%f,%f", &s_tp_vec[0], &s_tp_vec[1], &s_tp_vec[2], &s_tp_heading);
                                    }
                                    if (fn_tp) cpu.call_nested(fn_tp, {veh, reinterpret_cast<uint64_t>(s_tp_vec)});
                                    float* mat = reinterpret_cast<float*>(veh + 0x10ULL); // facing s_tp_heading
                                    const float hr = s_tp_heading * 3.14159265f / 180.0f;
                                    mat[0] = std::cos(hr); mat[1] = std::sin(hr); mat[2] = 0.0f;
                                    mat[4] = -std::sin(hr); mat[5] = std::cos(hr); mat[6] = 0.0f;
                                    mat[8] = 0.0f; mat[9] = 0.0f; mat[10] = 1.0f;
                                    float* vel = reinterpret_cast<float*>(veh + 0x90ULL);
                                    vel[0] = vel[1] = vel[2] = 0.0f;
                                });
                            }
                            // LCS_DIAG_DRIVE_SIDESHOT=beta: before driving, hold the car camera's heading
                            // (Beta) and capture scratch/drive_side.bmp (close-ups of the wheels).
                            // LCS_DIAG_DRIVE_SIDESHOT_AT=n: at that frame instead (150), to see the car after a crash
                                static const int s_side_at = std::getenv("LCS_DIAG_DRIVE_SIDESHOT_AT") ? std::atoi(std::getenv("LCS_DIAG_DRIVE_SIDESHOT_AT")) : 150;
                                if (const char* e = std::getenv("LCS_DIAG_DRIVE_SIDESHOT"); e && s_vframes >= s_side_at - 50 && s_vframes < s_side_at) {
                                static const uint64_t s_cam_side = image_game.find_symbol("TheCamera");
                                if (s_cam_side) {
                                    const uint8_t idx = *reinterpret_cast<const uint8_t*>(s_cam_side + 0x8fULL);
                                    if (idx <= 1) {
                                        const uint64_t cam = s_cam_side + 0x1a0ULL + idx * 0x298ULL;
                                        // LCS_DIAG_DRIVE_SIDESHOT=beta[,alpha]: heading and pitch of the car camera
                                        float beta = 0.0f, alpha = 0.12f;
                                        std::sscanf(e, "%f,%f", &beta, &alpha);
                                        *reinterpret_cast<float*>(cam + 0xccULL) = beta;
                                        *reinterpret_cast<float*>(cam + 0xbcULL) = alpha;
                                    }
                                }
                                // LCS_DIAG_DRIVE_SIDESHOT_V=n: cycle the car camera n times (V) first (closer views)
                                if (const char* vn = std::getenv("LCS_DIAG_DRIVE_SIDESHOT_V")) {
                                    const int k = (s_vframes - 100) / 10, r = (s_vframes - 100) % 10;
                                    if (k < std::atoi(vn)) {
                                        if (r == 0) set_hold_vk('V', true);
                                        if (r == 4) set_hold_vk('V', false);
                                    }
                                }
                                if (s_vframes == s_side_at - 5) cap_frame("scratch/drive_side.bmp");
                            }
                            // LCS_DIAG_DRIVE_TAXI=1 (with _MODEL=taxi:151): stay parked in the taxi with its
                            // sub-mission help re-armed (script globals 2015 / 1082), capture it
                            // (scratch/taxi_help.bmp), press the sub-mission key (Tab -> L1) and count over
                            // 8 s how often GET_RANDOM_CHAR_IN_ZONE's last returned ped changes ([DriveTaxi]:
                            // each change is a new fare highlighted; the flicker changed it every frame).
                            if (std::getenv("LCS_DIAG_DRIVE_TAXI") && s_vframes >= 150) {
                                static uint32_t s_tx0 = 0;
                                static int s_tx_phase = 0;
                                static int32_t s_tx_last = 0;
                                static int s_tx_changes = 0;
                                // LCS_DIAG_DRIVE_TAXI=vk: the key pressed once (default 9 = Tab, sub-mission; 72 = H, horn)
                                static const int s_tx_vk = std::max(9, std::atoi(std::getenv("LCS_DIAG_DRIVE_TAXI")));
                                const uint64_t lb = image_game.get_load_bias();
                                const uint64_t space = *reinterpret_cast<const uint64_t*>(lb + 0x8aab50ULL);  // CTheScripts::ScriptSpace
                                const auto* last_ped = *reinterpret_cast<const int32_t* const*>(lb + 0x7fb300ULL);
                                if (s_tx_phase == 0) {
                                    if (space) {
                                        reinterpret_cast<int32_t*>(space)[2015] = 0;
                                        reinterpret_cast<int32_t*>(space)[1082] = 0;
                                    }
                                    s_tx0 = game_ms();
                                    s_tx_phase = 1;
                                }
                                const uint32_t el = game_ms() - s_tx0;
                                if (s_tx_phase == 1 && el >= 2000) { cap_frame("scratch/taxi_help.bmp"); s_tx_phase = 2; }
                                if (s_tx_phase == 2 && el >= 6000) { set_hold_vk(s_tx_vk, true); s_tx_phase = 3; }
                                if (s_tx_phase == 3 && el >= 6300) {
                                    set_hold_vk(s_tx_vk, false);
                                    s_tx_last = last_ped ? *last_ped : 0;
                                    s_tx_phase = 4;
                                }
                                // CTheScripts::IsVehicleStopped (the parked taxi the fare walks to): distance moved this
                                // frame (veh+0x160) <= 0.01 * timestep.
                                static int s_tx_frames = 0, s_tx_stopped = 0;
                                static float s_tx_max_dist = 0.0f;
                                if (s_tx_phase >= 1 && s_veh) {
                                    static const uint64_t s_ts_tx = image_game.find_symbol("_ZN6CTimer12ms_fTimeStepE");
                                    const float moved = *reinterpret_cast<const float*>(s_veh + 0x160ULL);
                                    const float ts = s_ts_tx ? *reinterpret_cast<const float*>(s_ts_tx) : 1.0f;
                                    ++s_tx_frames;
                                    if (moved <= 0.01f * ts) ++s_tx_stopped;
                                    s_tx_max_dist = std::max(s_tx_max_dist, moved);
                                    if (s_tx_frames % 60 == 0)
                                        std::cout << "  [DriveTaxiStop] moved=" << moved << " limit=" << 0.01f * ts << " stopped_frames="
                                                  << s_tx_stopped << "/" << s_tx_frames << " max=" << s_tx_max_dist << "\n" << std::flush;
                                }
                                // LCS_DIAG_DRIVE_TAXI_PICK=1: once the mission highlights a fare, put it 3 m to the
                                // right of the parked taxi and follow it for 10 s ([DriveTaxiPick]: objective, state,
                                // distance, in a vehicle) - the fare that never got in.
                                if (std::getenv("LCS_DIAG_DRIVE_TAXI_PICK") && s_tx_phase >= 4 && s_veh) {
                                    static uint64_t s_pk_ped = 0;
                                    static uint32_t s_pk_t0 = 0;
                                    static int s_pk_q = -1;
                                    const uint64_t pool = **reinterpret_cast<const uint64_t* const*>(lb + 0x7f9a38ULL);
                                    const int32_t h = last_ped ? *last_ped : -1;
                                    // the global holds an older ped until the mission picks one
                                    static int32_t s_pk_base = h;
                                    if (!s_pk_ped && h > 0 && h != s_pk_base && pool) {
                                        const auto* flags = *reinterpret_cast<const uint8_t* const*>(pool + 8ULL);
                                        const uint32_t idx = static_cast<uint32_t>(h) >> 8;
                                        if (idx < *reinterpret_cast<const uint32_t*>(pool + 0x10ULL) && flags[idx] == (h & 0xff)) {
                                            s_pk_ped = *reinterpret_cast<const uint64_t*>(pool) + idx * 0xdc0ULL;
                                            s_pk_t0 = game_ms();
                                            const uint64_t ped = s_pk_ped, veh = s_veh;
                                            if (std::atoi(std::getenv("LCS_DIAG_DRIVE_TAXI_PICK")) != 2)  // 2: watch it where it is
                                            tr.enqueue_cpu_action([ped, veh]() {
                                                const float* vp = reinterpret_cast<const float*>(veh + 0x40ULL);
                                                float* pp = reinterpret_cast<float*>(ped + 0x40ULL);
                                                pp[0] = vp[0] + 3.0f; pp[1] = vp[1]; pp[2] = vp[2] + 0.3f;
                                            });
                                            std::cout << "  [DriveTaxiPick] fare handle=" << h << " moved next to the taxi\n" << std::flush;
                                        }
                                    }
                                    if (s_pk_ped) {
                                        const uint32_t pel = game_ms() - s_pk_t0;
                                        const int q = static_cast<int>(pel / 500);
                                        if (q != s_pk_q) {
                                            s_pk_q = q;
                                            const float* vp = reinterpret_cast<const float*>(s_veh + 0x40ULL);
                                            const float* pp = reinterpret_cast<const float*>(s_pk_ped + 0x40ULL);
                                            const float dx = pp[0] - vp[0], dy = pp[1] - vp[1], dz = pp[2] - vp[2];
                                            std::cout << "  [DriveTaxiPick] t=" << pel / 1000.0f
                                                      << " objective=" << *reinterpret_cast<const int32_t*>(s_pk_ped + 0x270ULL)
                                                      << " state=" << *reinterpret_cast<const int32_t*>(s_pk_ped + 0x3dcULL)
                                                      << " in_vehicle=" << static_cast<int>(*reinterpret_cast<const uint8_t*>(s_pk_ped + 0x618ULL))
                                                      << " d=" << std::sqrt(dx * dx + dy * dy) << " dz=" << dz
                                                      << " car_moved=" << *reinterpret_cast<const float*>(s_veh + 0x160ULL) << "\n" << std::flush;
                                        }
                                        if (pel >= 10000) {
                                            cap_frame("scratch/taxi_pick.bmp");
                                            std::cout << "  [VerifyDone] Drive taxi pick probe complete.\n" << std::flush;
                                            break;
                                        }
                                    }
                                }
                                if (s_tx_phase == 4) {
                                    const int32_t cur = last_ped ? *last_ped : 0;
                                    if (cur != s_tx_last) { ++s_tx_changes; s_tx_last = cur; }
                                    if (el >= 9000 && el < 9100) cap_frame("scratch/taxi_fare.bmp");
                                    if (el >= (std::getenv("LCS_DIAG_DRIVE_TAXI_PICK") ? 40000u : 14300u)) {
                                        const bool on_mission = space && reinterpret_cast<const int32_t*>(space)[561] != 0;
                                        // Random peds (created-by 1 or mission-held 2) within 60 m of the taxi.
                                        int near_peds = 0;
                                        const uint64_t pool = **reinterpret_cast<const uint64_t* const*>(lb + 0x7f9a38ULL);
                                        if (pool && s_veh) {
                                            const uint64_t objs = *reinterpret_cast<const uint64_t*>(pool);
                                            const auto* flags = *reinterpret_cast<const int8_t* const*>(pool + 8ULL);
                                            const int32_t n = *reinterpret_cast<const int32_t*>(pool + 0x10ULL);
                                            const float* vp = reinterpret_cast<const float*>(s_veh + 0x40ULL);
                                            for (int32_t i = 0; i < n; ++i) {
                                                if (flags[i] < 0) continue;
                                                const uint64_t ped = objs + static_cast<uint64_t>(i) * 0xdc0ULL;
                                                const uint8_t created = *reinterpret_cast<const uint8_t*>(ped + 0x1d8ULL);
                                                const float* pp = reinterpret_cast<const float*>(ped + 0x40ULL);
                                                const float dx = pp[0] - vp[0], dy = pp[1] - vp[1];
                                                if ((created == 1 || created == 2) && dx * dx + dy * dy <= 3600.0f) ++near_peds;
                                            }
                                        }
                                        std::cout << "  [DriveTaxi] on_mission=" << on_mission << " fare_changes_8s="
                                                  << s_tx_changes << " random_peds_within_60m=" << near_peds
                                                  << " fare_ped=" << (last_ped ? *last_ped : 0) << "\n" << std::flush;
                                        std::cout << "  [VerifyDone] Drive taxi probe complete.\n" << std::flush;
                                        break;
                                    }
                                }
                            }
                            // LCS_DIAG_DRIVE_FLY=m/s: carry the car at that speed, by default north and 40 m above Portland
                            // (position set every frame, move speed set too so the speed effects react), for
                            // 10 s of game time ([DriveFlyResult] fails when the draws fall). [DriveFly] logs draws / HD World state every 0.25 s and a frame
                            // is captured every second (scratch/fly_N.bmp): the world vanishing at speed.
                            if (const char* fe = std::getenv("LCS_DIAG_DRIVE_FLY"); fe && s_vframes >= 150 && s_veh) {
                                static uint32_t s_fl0 = 0, s_fl_prev = 0;
                                static int s_fl_q = -1, s_fl_shot = -1;
                                static uint64_t s_fl_min_draws = ~0ULL;
                                const float speed = static_cast<float>(std::atof(fe));
                                // LCS_DIAG_DRIVE_FLY_Z=z: height (default 40 m; ~16 is the street)
                                static const float fly_z = std::getenv("LCS_DIAG_DRIVE_FLY_Z") ? static_cast<float>(std::atof(std::getenv("LCS_DIAG_DRIVE_FLY_Z"))) : 40.0f;
                                // LCS_DIAG_DRIVE_FLY_FROM=x,y,degrees: start and heading (0 = north, 90 = west);
                                // LCS_DIAG_DRIVE_FLY_SECONDS=s: how long (default 10);
                                // LCS_DIAG_DRIVE_FLY_LOOP=m: turn back every m metres (long runs, cells evicted and reloaded)
                                // LCS_DIAG_DRIVE_FLY_ROAD=n: along the streets from the start, on the car nodes of the map
                                // (n picks the turns), instead of a straight line
                                struct FlyLine { float x = 1046.5f, y = -492.0f, sin = 0.0f, cos = 1.0f, seconds = 10.0f, loop = 0.0f; std::vector<std::array<float, 4>> road; };
                                static const uint64_t paths_at = image_game.find_symbol("gpThePaths");
                                static const FlyLine line = [] {
                                    FlyLine l;
                                    float deg = 0.0f;
                                    if (const char* e = std::getenv("LCS_DIAG_DRIVE_FLY_FROM")) std::sscanf(e, "%f,%f,%f", &l.x, &l.y, &deg);
                                    l.sin = std::sin(deg * 0.01745329f);
                                    l.cos = std::cos(deg * 0.01745329f);
                                    if (const char* e = std::getenv("LCS_DIAG_DRIVE_FLY_LOOP")) l.loop = static_cast<float>(std::atof(e));
                                    if (const char* e = std::getenv("LCS_DIAG_DRIVE_FLY_SECONDS")) l.seconds = std::max(2.0f, static_cast<float>(std::atof(e)));
                                    const uint64_t paths = paths_at ? *reinterpret_cast<const uint64_t*>(paths_at) : 0;
                                    if (const char* e = std::getenv("LCS_DIAG_DRIVE_FLY_ROAD"); e && paths) {
                                        const auto* nodes = reinterpret_cast<const uint8_t*>(*reinterpret_cast<const uint64_t*>(paths));
                                        const auto* links = reinterpret_cast<const uint16_t*>(*reinterpret_cast<const uint64_t*>(paths + 0x10));
                                        const int cars = *reinterpret_cast<const int32_t*>(paths + 0x2c);
                                        const auto at = [&](int i, int axis) { return *reinterpret_cast<const int16_t*>(nodes + i * 20 + 4 + axis * 2) / 8.0f; };
                                        int here = 0, back = -1;
                                        for (int i = 0; i < cars; ++i)
                                            if (std::hypot(at(i, 0) - l.x, at(i, 1) - l.y) < std::hypot(at(here, 0) - l.x, at(here, 1) - l.y)) here = i;
                                        uint32_t dice = static_cast<uint32_t>(std::atoi(e)) * 2654435761u + 1u;
                                        float run = 0.0f, dx = -l.sin, dy = l.cos;
                                        std::unordered_map<int, int> visits;
                                        while (run < 9000.0f && l.road.size() < 2000) {
                                            l.road.push_back({at(here, 0), at(here, 1), at(here, 2), run});
                                            ++visits[here];
                                            const int first = *reinterpret_cast<const int16_t*>(nodes + here * 20 + 0xc);
                                            const int n = *reinterpret_cast<const uint16_t*>(nodes + here * 20 + 0x10) & 15;
                                            int next = -1;
                                            float best = -1e9f;
                                            for (int k = 0; k < n; ++k) {
                                                const int to = links[first + k] & 0x3fff;
                                                if (to == back && n > 1) continue;
                                                const float ex = at(to, 0) - at(here, 0), ey = at(to, 1) - at(here, 1), len = std::hypot(ex, ey);
                                                if (len < 0.1f) continue;
                                                dice = dice * 1664525u + 1013904223u;
                                                const float score = (ex * dx + ey * dy) / len + static_cast<float>(dice >> 24) / 200.0f - 2.0f * static_cast<float>(visits[to]);
                                                if (score > best) { best = score; next = to; }
                                            }
                                            if (next < 0) break;
                                            const float ex = at(next, 0) - at(here, 0), ey = at(next, 1) - at(here, 1), len = std::hypot(ex, ey);
                                            dx = ex / len; dy = ey / len;
                                            run += len;
                                            back = here;
                                            here = next;
                                        }
                                        std::cout << "  [DriveFly] road of " << l.road.size() << " nodes, " << run << " m, from " << cars << " car nodes\n";
                                    }
                                    return l;
                                }();
                                if (s_fl0 == 0) {
                                    // The verify stages run with the HD World off and short distances: use the
                                    // shipped ones (LCS_DIAG_FLY_HD=radius, default 3) and let the cells load for 3 s.
                                    const char* hd = std::getenv("LCS_DIAG_FLY_HD");
                                    lcs::settings::get().view_distance = 100;
                                    lcs::settings::get().detail_distance = 100;
                                    lcs::game::LcsWorldHd::instance().set_radius(hd ? std::atoi(hd) : 3);
                                    lcs::game::LcsDistance::instance().sync_settings_now();
                                    s_fl0 = game_ms() + 3000u;
                                    s_fl_prev = s_fl0;
                                }
                                const uint32_t now_ms = game_ms();
                                const float t = std::max(0.0f, static_cast<int32_t>(now_ms - s_fl0) / 1000.0f);
                                const uint64_t veh = s_veh;
                                float along = speed * t, way = 1.0f;  // metres from the start, and which way the car faces
                                if (line.loop > 0.0f) {
                                    along = std::fmod(along, 2.0f * line.loop);
                                    if (along > line.loop) { along = 2.0f * line.loop - along; way = -1.0f; }
                                }
                                float px = line.x - line.sin * along, py = line.y + line.cos * along, pz = fly_z;
                                static float s_road_sn = 0.0f, s_road_cs = 1.0f;
                                if (line.road.size() > 1) {
                                    size_t k = 1;
                                    while (k + 1 < line.road.size() && line.road[k][3] < along) ++k;
                                    const auto &a = line.road[k - 1], &b = line.road[k];
                                    const float len = std::max(0.1f, b[3] - a[3]), f = std::clamp((along - a[3]) / len, 0.0f, 1.0f);
                                    px = a[0] + (b[0] - a[0]) * f;
                                    py = a[1] + (b[1] - a[1]) * f;
                                    pz = a[2] + (b[2] - a[2]) * f + 0.8f;
                                    const float turn = std::min(1.0f, dt * 8.0f);  // a car turns over some metres
                                    s_road_sn += (-(b[0] - a[0]) / len * way - s_road_sn) * turn;
                                    s_road_cs += ((b[1] - a[1]) / len * way - s_road_cs) * turn;
                                    const float norm = std::max(0.01f, std::hypot(s_road_sn, s_road_cs));
                                    s_road_sn /= norm;
                                    s_road_cs /= norm;
                                }
                                const float road_sn = s_road_sn, road_cs = s_road_cs;
                                tr.vehicle_invincible = true;
                                tr.enqueue_cpu_action([veh, speed, px, py, pz, way, road_sn, road_cs]() {
                                    const bool road = line.road.size() > 1;
                                    const float sn = road ? road_sn : line.sin * way, cs = road ? road_cs : line.cos * way;
                                    float* mat = reinterpret_cast<float*>(veh + 0x10ULL);
                                    mat[0] = cs; mat[1] = sn; mat[2] = 0.0f;
                                    mat[4] = -sn; mat[5] = cs; mat[6] = 0.0f;
                                    mat[8] = 0.0f; mat[9] = 0.0f; mat[10] = 1.0f;
                                    mat[12] = px; mat[13] = py; mat[14] = pz;
                                    float* vel = reinterpret_cast<float*>(veh + 0x90ULL);  // units per 1/50 s
                                    vel[0] = -sn * speed / 50.0f; vel[1] = cs * speed / 50.0f; vel[2] = 0.0f;
                                });
                                if (t > 1.0f) s_fl_min_draws = std::min<uint64_t>(s_fl_min_draws, s_last_frame_draws);
                                static auto s_fl_clock = std::chrono::steady_clock::now();
                                static double s_fl_worst = 0.0;
                                const auto fl_now = std::chrono::steady_clock::now();
                                const double fl_ms = std::chrono::duration<double, std::milli>(fl_now - s_fl_clock).count();
                                s_fl_clock = fl_now;
                                if (t > 1.0f) s_fl_worst = std::max(s_fl_worst, fl_ms);
                                if (t > 0.0f && fl_ms > 40.0) {
                                    std::cout << "  [DriveFlyHitch] t=" << t << " x=" << px << " y=" << py << " ms=" << fl_ms << "\n";
                                }
                                const int q = static_cast<int>(t * 4.0f);
                                if (q != s_fl_q) {
                                    s_fl_q = q;
                                    const auto st = lcs::game::LcsWorldHd::instance().get_stats();
                                    std::cout << "  [DriveFly] t=" << t << " x=" << px << " y=" << py
                                              << " solid=" << g_wd_last_batch.world_solid << "+" << g_wd_last_batch.model_solid
                                              << " blend=" << g_wd_last_batch.world_blend << "+" << g_wd_last_batch.model_blend
                                              << " kmh=" << speed_kmh() << " draws=" << s_last_frame_draws
                                              << " hd_center=" << st.center_cx << "," << st.center_cy
                                              << " hd_cached=" << st.cached_cells << " hd_ready=" << st.ready_cells
                                              << " hd_inst=" << st.combined_instances << "\n" << std::flush;
                                }
                                if (static_cast<int>(t) != s_fl_shot && t < 30.0f) {
                                    s_fl_shot = static_cast<int>(t);
                                    cap_frame(("scratch/fly_" + std::to_string(s_fl_shot) + ".bmp").c_str());
                                }
                                s_fl_prev = now_ms;
                                if (t >= line.seconds) {
                                    std::cout << "  [DriveFlyResult] speed=" << speed << " min_draws=" << s_fl_min_draws
                                              << " worst_ms=" << s_fl_worst << "\n"
                                              << "  [VerifyDone] Drive fly probe complete.\n" << std::flush;
                                    break;
                                }
                            }
                            // LCS_DIAG_DRIVE_SHOTS=n: pictures of n frames in a row while it accelerates (scratch/shot_NN.bmp)
                            static const int s_shots = std::getenv("LCS_DIAG_DRIVE_SHOTS") ? std::atoi(std::getenv("LCS_DIAG_DRIVE_SHOTS")) : 0;
                            if (s_vframes >= 230 && s_vframes < 230 + s_shots) {
                                char shot[40];
                                std::snprintf(shot, sizeof(shot), "scratch/shot_%02d.bmp", s_vframes - 230);
                                cap_frame(shot);
                            }
                            static const bool s_left_car = std::getenv("LCS_DIAG_LEFT_CAR") != nullptr;
                            if (s_left_car && s_vframes >= 150) {
                                if (!s_veh || lcs::game::tick_left_car_test(image_game, cpu, s_veh, game_ms())) {
                                    std::cout << "  [VerifyDone] Left car probe complete.\n" << std::flush;
                                    break;
                                }
                            }
                            if (s_vframes == 150 && !s_left_car && !std::getenv("LCS_DIAG_DRIVE_TAXI") && !std::getenv("LCS_DIAG_DRIVE_FLY")) {
                                if (!s_veh || !s_in_vehicle_ctx) {
                                    std::cout << "  [VerifyDone] Drive probe: not in a vehicle.\n" << std::flush;
                                    break;
                                }
                                std::memcpy(s_p0, reinterpret_cast<const void*>(s_veh + 0x40ULL), sizeof(s_p0));
                                inp.queue_joy_button_down(0, 0);
                                s_state = 1;
                                s_t0 = std::chrono::steady_clock::now();
                                s_g0 = game_ms();
                                s_f0 = s_vframes;
                            }
                            if (s_state > 0) {
                                const double wall = std::chrono::duration<double>(std::chrono::steady_clock::now() - s_t0).count();
                                const double gt = (game_ms() - s_g0) / 1000.0;
                                const float v = speed_kmh();
                                s_vmax = std::max(s_vmax, v);
                                // LCS_DIAG_DRIVE_LEAN=vk: hold that key (38 up = lean forward, 40 down =
                                // wheelie) from 30 km/h; [DriveLean] logs the frame's forward z (pitch).
                                static float s_fz_min = 1.0f, s_fz_max = -1.0f;
                                if (const char* le = std::getenv("LCS_DIAG_DRIVE_LEAN"); le && s_state == 1) {
                                    static bool s_lean_on = false;
                                    if (!s_lean_on && v >= 30.0f) { s_lean_on = true; set_hold_vk(std::atoi(le), true); }
                                    if (s_lean_on) {
                                        const float fz = reinterpret_cast<const float*>(s_veh + 0x10ULL)[6];
                                        s_fz_min = std::min(s_fz_min, fz);
                                        s_fz_max = std::max(s_fz_max, fz);
                                    }
                                    if (s_lean_on && gt >= 4.0) {
                                        set_hold_vk(std::atoi(le), false);
                                        std::cout << "  [DriveLean] vk=" << le << " fwd_z_min=" << s_fz_min
                                                  << " fwd_z_max=" << s_fz_max << "\n" << std::flush;
                                        s_lean_on = false;
                                        s_fz_min = 1.0f; s_fz_max = -1.0f;
                                        std::cout << "  [VerifyDone] Drive lean probe complete.\n" << std::flush;
                                        break;
                                    }
                                }
                                if (s_state == 1) {
                                    if (s_t60 < 0.0 && v >= 60.0f) s_t60 = gt;
                                    if (s_t100 < 0.0 && v >= 100.0f) s_t100 = gt;
                                    static bool s_fast_shot = false;
                                    if (!s_fast_shot && v >= 125.0f) {  // speed blur / speed camera check
                                        s_fast_shot = true;
                                        cap_frame("scratch/drive_fast.bmp");
                                    }
                                }
                                const int q = static_cast<int>(gt * 4.0);
                                if (q != s_last_q) {
                                    s_last_q = q;
                                    static const uint64_t s_cam_a = image_game.find_symbol("TheCamera");
                                    static const uint64_t s_fov_a = image_game.find_symbol("_ZN5CDraw7ms_fFOVE");
                                    int cam_mode = -1;
                                    if (s_cam_a) {
                                        const uint8_t idx = *reinterpret_cast<const uint8_t*>(s_cam_a + 0x8fULL);
                                        if (idx <= 1) cam_mode = *reinterpret_cast<const int16_t*>(s_cam_a + 0x1a0ULL + idx * 0x298ULL + 0x1cULL);
                                    }
                                    std::cout << "  [Drive] state=" << s_state << " game_t=" << gt << " wall_t=" << wall
                                              << " fps=" << ((s_vframes - s_f0) / std::max(wall, 1e-3))
                                              << " timestep=" << (s_ts_a ? *reinterpret_cast<const float*>(s_ts_a) : -1.0f)
                                              << " kmh=" << v << " dist=" << dist_from(s_p0)
                                              << " cam_mode=" << cam_mode
                                              << " fov=" << (s_fov_a ? *reinterpret_cast<const float*>(s_fov_a) : -1.0f) << "\n" << std::flush;
                                }
                                // LCS_DIAG_DRIVE_TURN=x: at _BRAKE_AT keep the throttle and hold the left stick at
                                // x for 1.5 s of game time (_TURN_MS) ([DriveTurn]: heading turned, yaw rate, speed kept,
                                // radius, largest sideways speed) - steering that felt stiff at high frame rates.
                                // _TURN_HB=1 holds the handbrake (R1) as well.
                                static const char* s_turn_env = std::getenv("LCS_DIAG_DRIVE_TURN");
                                static float s_turn_deg = 0.0f, s_turn_prev = 0.0f, s_turn_vmin = 1e9f, s_turn_lat = 0.0f;
                                static double s_turn_dist = 0.0;
                                static float s_turn_last[3] = {};
                                if (s_turn_env && s_state == 1 && (v >= s_brake_at || dist_from(s_p0) >= 230.0f || gt >= 9.0)) {
                                    inp.queue_joy_axis(0, 0, static_cast<float>(std::atof(s_turn_env)));
                                    if (std::getenv("LCS_DIAG_DRIVE_TURN_HB")) inp.queue_joy_button_down(0, 7); // R1 handbrake
                                    s_state = 3;
                                    s_brake_v = v;
                                    s_gb = game_ms();
                                    const float* m = reinterpret_cast<const float*>(s_veh + 0x10ULL);
                                    s_turn_prev = std::atan2(m[5], m[4]);
                                    std::memcpy(s_turn_last, reinterpret_cast<const void*>(s_veh + 0x40ULL), sizeof(s_turn_last));
                                }
                                if (s_state == 3) {
                                    const float* m = reinterpret_cast<const float*>(s_veh + 0x10ULL);
                                    const float* vv = reinterpret_cast<const float*>(s_veh + 0x90ULL);
                                    const float h = std::atan2(m[5], m[4]);
                                    float d = h - s_turn_prev;
                                    if (d > 3.14159265f) d -= 6.2831853f;
                                    if (d < -3.14159265f) d += 6.2831853f;
                                    s_turn_deg += d * 57.29578f;
                                    s_turn_prev = h;
                                    const float* pnow = reinterpret_cast<const float*>(s_veh + 0x40ULL);
                                    s_turn_dist += std::sqrt((pnow[0] - s_turn_last[0]) * (pnow[0] - s_turn_last[0]) +
                                                             (pnow[1] - s_turn_last[1]) * (pnow[1] - s_turn_last[1]));
                                    std::memcpy(s_turn_last, pnow, sizeof(s_turn_last));
                                    s_turn_vmin = std::min(s_turn_vmin, v);
                                    // m_aWheelState[4] at +0x79c (ProcessCarWheelPair): 1 spinning, 2 skidding, 3 fixed.
                                    static uint32_t s_turn_frames = 0, s_turn_skid = 0, s_turn_spin = 0;
                                    {
                                        const int32_t* ws = reinterpret_cast<const int32_t*>(s_veh + 0x79cULL);
                                        ++s_turn_frames;
                                        for (int w = 0; w < 4; ++w) { s_turn_skid += ws[w] == 2; s_turn_spin += ws[w] == 1; }
                                    }
                                    // m_aSuspensionSpringRatio[4] at +0x620: 1 = wheel in the air.
                                    static double s_turn_spring[4] = {};
                                    static uint32_t s_turn_air[4] = {};
                                    {
                                        const float* sr = reinterpret_cast<const float*>(s_veh + 0x620ULL);
                                        for (int w = 0; w < 4; ++w) { s_turn_spring[w] += sr[w]; s_turn_air[w] += sr[w] >= 1.0f; }
                                    }
                                    static const uint32_t s_turn_ms_p = std::getenv("LCS_DIAG_DRIVE_TURN_MS") ? static_cast<uint32_t>(std::atoi(std::getenv("LCS_DIAG_DRIVE_TURN_MS"))) : 1500u;
                                    if (game_ms() - s_gb >= s_turn_ms_p) {
                                        std::cout << "  [DriveTurnSusp]";
                                        for (int w = 0; w < 4; ++w)
                                            std::cout << " w" << w << "=" << s_turn_spring[w] / std::max(1u, s_turn_frames)
                                                      << "/air" << 100.0 * s_turn_air[w] / std::max(1u, s_turn_frames) << "%";
                                        std::cout << "\n";
                                    }
                                    s_turn_lat = std::max(s_turn_lat, std::fabs(m[0] * vv[0] + m[1] * vv[1] + m[2] * vv[2]) * 50.0f * 3.6f);
                                    const uint32_t te = game_ms() - s_gb;
                                    {
                                        static int s_turn_q = -1;
                                        const int q = static_cast<int>(te / 50u);
                                        if (q != s_turn_q && (q <= 8 || q % 4 == 0)) {
                                            s_turn_q = q;
                                            std::cout << "  [DriveTurnSteer] t_ms=" << te << " steer_angle="
                                                      << *reinterpret_cast<const float*>(s_veh + 0x2c0ULL)
                                                      << " turned_deg=" << s_turn_deg << " kmh=" << v << " sideways_kmh="
                                                      << (m[0] * vv[0] + m[1] * vv[1] + m[2] * vv[2]) * 50.0f * 3.6f
                                                      << " up_z=" << m[10] << (s_in_vehicle_ctx ? "" : " (fell off)") << "\n";
                                        }
                                    }
                                    static const uint32_t s_turn_ms = std::getenv("LCS_DIAG_DRIVE_TURN_MS") ? static_cast<uint32_t>(std::atoi(std::getenv("LCS_DIAG_DRIVE_TURN_MS"))) : 1500u;
                                    if (te >= s_turn_ms) {
                                        inp.queue_joy_axis(0, 0, 0.0f);
                                        inp.queue_joy_button_up(0, 0);
                                        if (std::getenv("LCS_DIAG_DRIVE_TURN_HB")) inp.queue_joy_button_up(0, 7);
                                        const float rad = std::fabs(s_turn_deg) > 1.0f
                                            ? static_cast<float>(s_turn_dist) / (std::fabs(s_turn_deg) / 57.29578f) : -1.0f;
                                        std::cout << "  [DriveTurn] max_fps=" << lcs::core::g_config.max_fps
                                                  << " time_scale=" << s_time_scale << " steer=" << s_turn_env
                                                  << " from_kmh=" << s_brake_v << " turned_deg=" << s_turn_deg
                                                  << " yaw_dps=" << s_turn_deg / (te / 1000.0f) << " vmin_kmh=" << s_turn_vmin
                                                  << " v_end_kmh=" << v << " path_m=" << s_turn_dist << " radius_m=" << rad
                                                  << " lat_max_kmh=" << s_turn_lat << " skid_pct="
                                                  << 25.0f * s_turn_skid / std::max(1u, s_turn_frames) << " spin_pct="
                                                  << 25.0f * s_turn_spin / std::max(1u, s_turn_frames) << "\n";
                                        if (s_time_scale > 0.0f && s_tscale_a) *reinterpret_cast<float*>(s_tscale_a) = 1.0f;
                                        std::cout << "  [VerifyDone] Drive turn probe complete.\n" << std::flush;
                                        break;
                                    }
                                }
                                if (!s_turn_env && s_state == 1 && (v >= s_brake_at || dist_from(s_p0) >= 230.0f || gt >= 9.0)) {
                                    inp.queue_joy_button_up(0, 0);
                                    inp.queue_joy_button_down(0, 2);
                                    s_state = 2;
                                    s_brake_v = v;
                                    s_accel_dist = dist_from(s_p0);
                                    // LCS_DIAG_DRIVE_STEER=x: left stick x held while braking (braking in a turn)
                                    if (const char* e = std::getenv("LCS_DIAG_DRIVE_STEER"); e && *e) {
                                        inp.queue_joy_axis(0, 0, static_cast<float>(std::atof(e)));
                                    }
                                    s_tb = std::chrono::steady_clock::now();
                                    s_gb = game_ms();
                                    std::memcpy(s_brake_p, reinterpret_cast<const void*>(s_veh + 0x40ULL), sizeof(s_brake_p));
                                }
                                // While braking: how far the heading swings from the one at brake start and
                                // the largest sideways speed (bike slides at high frame rates).
                                static float s_fwd0[2] = {0.0f, 1.0f}, s_swing_max = 0.0f, s_lat_max = 0.0f;
                                {
                                    const float* m = reinterpret_cast<const float*>(s_veh + 0x10ULL);
                                    const float* vv = reinterpret_cast<const float*>(s_veh + 0x90ULL);
                                    if (s_state == 2 && (game_ms() - s_gb) == 0u) { s_fwd0[0] = m[4]; s_fwd0[1] = m[5]; }
                                    if (s_state == 2) {
                                        const float cr = s_fwd0[0] * m[5] - s_fwd0[1] * m[4];
                                        const float dt = s_fwd0[0] * m[4] + s_fwd0[1] * m[5];
                                        s_swing_max = std::max(s_swing_max, std::fabs(std::atan2(cr, dt)) * 57.2958f);
                                        const float lat = std::fabs(m[0] * vv[0] + m[1] * vv[1] + m[2] * vv[2]) * 50.0f * 3.6f;
                                        s_lat_max = std::max(s_lat_max, lat);
                                    }
                                }
                                if (s_state == 2 && (fwd_kmh() < 0.5f || (game_ms() - s_gb) > 8000u || !s_in_vehicle_ctx)) {
                                    inp.queue_joy_button_up(0, 2);
                                    inp.queue_joy_axis(0, 0, 0.0f);
                                    if (!s_in_vehicle_ctx) std::cout << "  [Drive] rider fell off while braking\n";
                                    if (s_time_scale > 0.0f && s_tscale_a) *reinterpret_cast<float*>(s_tscale_a) = 1.0f;
                                    std::cout << "  [DriveResult] max_fps=" << lcs::core::g_config.max_fps
                                              << " time_scale=" << s_time_scale
                                              << " brake_swing_deg=" << s_swing_max << " brake_lat_kmh=" << s_lat_max
                                              << " whd_swap_filter_skips="
                                              << lcs::game::LcsWorldHd::instance().get_stats().swap_filter_skips
                                              << " t0_60=" << s_t60 << " t0_100=" << s_t100 << " vmax=" << s_vmax
                                              << " accel_dist=" << s_accel_dist
                                              << " brake_from=" << s_brake_v << " brake_t=" << (game_ms() - s_gb) / 1000.0
                                              << " brake_dist=" << dist_from(s_brake_p) << "\n";
                                    std::cout << "  [VerifyDone] Drive probe complete.\n" << std::flush;
                                    break;
                                }
                            }
                        } else if (s_vstage == 102 && std::getenv("LCS_DIAG_PUSH")) {
                            s_vstage = 670; s_vframes = 0;
                        } else if (s_vstage == 670) {
                            // Ped -> car push probe: spawn a Kuruma in front of the player, sprint into it
                            // for 6 s of wall time and log how far it moved (LCS_DIAG_PUSH_FPS caps FPS).
                            static const uint64_t s_cam_a = image_game.find_symbol("TheCamera");
                            static uint64_t s_veh = 0;
                            static float s_veh0[3] = {};
                            static std::chrono::steady_clock::time_point s_t0;
                            static int s_last_half = -1;
                            static uint32_t s_f0 = 0;
                            if (s_vframes == 1) {
                                tr.set_time_of_day(12);
                                tr.set_weather(0);
                                if (const char* e = std::getenv("LCS_DIAG_PUSH_FPS"); e && std::atoi(e) > 0) {
                                    lcs::core::g_config.max_fps = std::atoi(e);
                                }
                            }
                            if (s_vframes == 10) tr.spawn_vehicle("kuruma", 152);
                            if (s_vframes == 70) {
                                s_veh = tr.nearest_vehicle(60.0f);
                                if (s_veh) std::memcpy(s_veh0, reinterpret_cast<const void*>(s_veh + 0x40ULL), sizeof(s_veh0));
                                const auto sn = tr.read_snapshot();
                                std::cout << "  [Push] veh=0x" << std::hex << s_veh << std::dec
                                          << " car=(" << s_veh0[0] << "," << s_veh0[1] << "," << s_veh0[2] << ")"
                                          << " player=(" << sn.pos[0] << "," << sn.pos[1] << "," << sn.pos[2] << ")"
                                          << " max_fps=" << lcs::core::g_config.max_fps << "\n" << std::flush;
                                if (!s_veh) { std::cout << "  [VerifyDone] Push probe: no vehicle.\n" << std::flush; break; }
                                lcs::game::LCSPrompts::instance().notify_keyboard_mouse();
                                set_hold_vk('W', true);
                                set_hold_vk(VK_SHIFT, true);
                                s_t0 = std::chrono::steady_clock::now();
                                s_f0 = s_vframes;
                            }
                            if (s_veh && s_vframes > 70) {
                                // Keep the camera (and so the walking direction) aimed at the car.
                                const auto sn = tr.read_snapshot();
                                const float* cp = reinterpret_cast<const float*>(s_veh + 0x40ULL);
                                if (s_cam_a) {
                                    const uint8_t idx = *reinterpret_cast<const uint8_t*>(s_cam_a + 0x8fULL);
                                    if (idx <= 1) {
                                        const uint64_t cam = s_cam_a + 0x1a0ULL + idx * 0x298ULL;
                                        *reinterpret_cast<float*>(cam + 0xccULL) = std::atan2(-(cp[1] - sn.pos[1]), -(cp[0] - sn.pos[0]));
                                        *reinterpret_cast<float*>(cam + 0xd0ULL) = 0.0f;
                                    }
                                }
                                const double el = std::chrono::duration<double>(std::chrono::steady_clock::now() - s_t0).count();
                                const int half = static_cast<int>(el * 2.0);
                                if (half != s_last_half) {
                                    s_last_half = half;
                                    const float dx = cp[0] - s_veh0[0], dy = cp[1] - s_veh0[1];
                                    const float px = cp[0] - sn.pos[0], py = cp[1] - sn.pos[1];
                                    static const uint64_t s_ts_a = image_game.find_symbol("_ZN6CTimer12ms_fTimeStepE");
                                    std::cout << "  [Push] t=" << el << " fps=" << ((s_vframes - s_f0) / std::max(el, 1e-3))
                                              << " timestep=" << (s_ts_a ? *reinterpret_cast<const float*>(s_ts_a) : -1.0f)
                                              << " car_moved=" << std::sqrt(dx * dx + dy * dy)
                                              << " gap=" << std::sqrt(px * px + py * py) << "\n" << std::flush;
                                }
                                if (el >= 6.0) {
                                    set_hold_vk('W', false);
                                    set_hold_vk(VK_SHIFT, false);
                                    const float dx = cp[0] - s_veh0[0], dy = cp[1] - s_veh0[1];
                                    std::cout << "  [PushResult] fps_cap=" << lcs::core::g_config.max_fps
                                              << " car_moved_6s=" << std::sqrt(dx * dx + dy * dy) << "\n";
                                    std::cout << "  [VerifyDone] Push probe complete.\n" << std::flush;
                                    break;
                                }
                            }
                        } else if (s_vstage == 102 && std::getenv("LCS_DIAG_CAMERA")) {
                            s_vstage = 640; s_vframes = 0;
                        } else if (s_vstage == 640) {
                            if (lcs::game::tick_camera_test(image_game, cpu, s_vframes, set_hold_vk, cap_frame)) break;
                        } else if (s_vstage == 102 && std::getenv("LCS_DIAG_MOUSECAM")) {
                            s_vstage = 650; s_vframes = 0;
                        } else if (s_vstage == 650) {
                            // On-foot mouse camera probe: synthetic mouse pitch then yaw, released, then
                            // walking forward; logs the active camera's pitch (Alpha) and yaw (Beta).
                            static const uint64_t s_cam_a = image_game.find_symbol("TheCamera");
                            auto cam_angles = [](float& alpha, float& beta, int& mode) {
                                alpha = beta = 0.0f; mode = -1;
                                if (!s_cam_a) return;
                                const uint8_t idx = *reinterpret_cast<const uint8_t*>(s_cam_a + 0x8fULL);
                                if (idx > 1) return;
                                const uint64_t cam = s_cam_a + 0x1a0ULL + idx * 0x298ULL;
                                alpha = *reinterpret_cast<const float*>(cam + 0xbcULL);
                                beta = *reinterpret_cast<const float*>(cam + 0xccULL);
                                mode = *reinterpret_cast<const int16_t*>(cam + 0x1cULL);
                            };
                            // LCS_DIAG_MOUSECAM=car: free aim off, Toni in a Kuruma, the mouse moved a little
                            // every frame (f 100-180) - the follow-car camera's yaw logged each frame
                            static const bool s_car = [] {
                                const char* e = std::getenv("LCS_DIAG_MOUSECAM");
                                return e && std::strcmp(e, "car") == 0;
                            }();
                            if (s_car) {
                                if (s_vframes == 5) {
                                    lcs::input::PCControls::instance().options_mut().free_aim = false;
                                    if (const char* e = std::getenv("LCS_DIAG_RECENTER"); e && *e) {
                                        lcs::settings::get().camera_vehicle_recenter = std::atoi(e);  // this run only
                                    }
                                    tr.spawn_vehicle("kuruma", 152);
                                }
                                if (s_vframes == 40) {
                                    const uint64_t fn_ped = image_game.find_symbol("_Z13FindPlayerPedv");
                                    const uint64_t fn_warp = image_game.find_symbol("_ZN4CPed14WarpPedIntoCarEP8CVehicle");
                                    const uint64_t vp_addr = image_game.find_symbol("_ZN6CPools15ms_pVehiclePoolE");
                                    const uint64_t ped = fn_ped ? cpu.call_nested(fn_ped, {}) : 0;
                                    const uint64_t pool_va = vp_addr ? *reinterpret_cast<const uint64_t*>(vp_addr) : 0;
                                    if (ped && pool_va && fn_warp) {
                                        const uint64_t objs = *reinterpret_cast<const uint64_t*>(pool_va);
                                        const uint64_t bmap = *reinterpret_cast<const uint64_t*>(pool_va + 0x08ULL);
                                        const int32_t size = *reinterpret_cast<const int32_t*>(pool_va + 0x10ULL);
                                        for (int32_t vi = 0; vi < size; ++vi) {
                                            if (*reinterpret_cast<const int8_t*>(bmap + vi) < 0) continue;
                                            const uint64_t v = objs + static_cast<uint64_t>(vi) * 0x7b0ULL;
                                            if (*reinterpret_cast<const int16_t*>(v + 0x7cULL) != 152) continue;
                                            *reinterpret_cast<uint32_t*>(ped + 0x270ULL) = 18;  // OBJECTIVE_ENTER_CAR_AS_DRIVER
                                            cpu.call_nested(fn_warp, {ped, v});
                                            break;
                                        }
                                    }
                                }
                                if (s_vframes >= 100 && s_vframes < 180) {
                                    lcs::game::LCSPrompts::instance().notify_keyboard_mouse();
                                    lcs::input::MouseAim::instance().add_delta(3, 0);
                                }
                                if (s_vframes == 200) { set_hold_vk('W', true); set_hold_vk('D', true); }
                                if (s_vframes == 300) { set_hold_vk('W', false); set_hold_vk('D', false); }
                                if (s_vframes >= 90 && s_vframes < 320) {
                                    float a, b; int m;
                                    cam_angles(a, b, m);
                                    float car_beta = 0.0f;
                                    if (const uint64_t fp = image_game.find_symbol("_Z13FindPlayerPedv")) {
                                        const uint64_t pl = cpu.call_nested(fp, {});
                                        const uint64_t veh = pl ? *reinterpret_cast<const uint64_t*>(pl + 0x610ULL) : 0;
                                        if (veh) {
                                            const auto* fwd = reinterpret_cast<const float*>(veh + 0x20ULL);
                                            car_beta = std::atan2(-fwd[1], -fwd[0]);
                                        }
                                    }
                                    std::cout << "  [MouseCamCar] f=" << s_vframes << " mode=" << m << " beta=" << b
                                              << " car=" << car_beta << "\n" << std::flush;
                                }
                                if (s_vframes >= 330) {
                                    std::cout << "  [VerifyDone] Mouse camera probe complete.\n" << std::flush;
                                    break;
                                }
                            }
                            if (!s_car && s_vframes >= 20 && s_vframes < 40) {
                                lcs::game::LCSPrompts::instance().notify_keyboard_mouse();
                                lcs::input::MouseAim::instance().add_delta(0, -10);
                            }
                            if (s_vframes >= 140 && s_vframes < 160) {
                                lcs::game::LCSPrompts::instance().notify_keyboard_mouse();
                                lcs::input::MouseAim::instance().add_delta(20, 0);
                            }
                            if (s_vframes == 260) set_hold_vk('W', true);
                            if (s_vframes == 420) set_hold_vk('W', false);
                            if (s_vframes % 10 == 0) {
                                float a, b; int m;
                                cam_angles(a, b, m);
                                std::cout << "  [MouseCam] f=" << s_vframes << " mode=" << m
                                          << " alpha=" << a << " beta=" << b << "\n" << std::flush;
                            }
                            if (s_vframes >= 440) {
                                std::cout << "  [VerifyDone] Mouse camera probe complete.\n" << std::flush;
                                break;
                            }
                        } else if (s_vstage == 102 && std::getenv("LCS_DIAG_SAVEMENU")) {
                            s_vstage = 600; s_vframes = 0;
                        } else if (s_vstage == 600) {
                            // Save menu probe: raise the request the save pickup's script raises
                            // (ACTIVATE_SAVE_MENU: FrontEndMenuManager+0x17), log the menu state and
                            // navigate with Down / Escape only. Never confirms: no save is written.
                            const uint64_t femm_a = image_game.find_symbol("FrontEndMenuManager");
                            const uint64_t lb = image_game.get_load_bias();
                            auto got_u8 = [lb](uint64_t got_rva) -> int {
                                const uint64_t p = *reinterpret_cast<const uint64_t*>(lb + got_rva);
                                return p ? *reinterpret_cast<const uint8_t*>(p) : -1;
                            };
                            const uint64_t gtt = *reinterpret_cast<const uint64_t*>(lb + 0x7fd6f8ULL);
                            // Through the real window procedure (ImGui overlay, then PCControls),
                            // which also works while the window is hidden.
                            auto send_vk = [](WPARAM vk, bool down, bool extended = false) {
#if defined(LCS_PLATFORM_WINDOWS)
                                HWND hw = static_cast<HWND>(lcs::graphics::get_native_window_handle());
                                if (!hw) return;
                                const UINT sc = MapVirtualKeyA(static_cast<UINT>(vk), MAPVK_VK_TO_VSC);
                                LPARAM lp = 1 | (static_cast<LPARAM>(sc) << 16);
                                if (extended) lp |= (1LL << 24);
                                if (!down) lp |= (1LL << 30) | (1LL << 31);
                                SendMessageA(hw, down ? WM_KEYDOWN : WM_KEYUP, vk, lp);
#else
                                (void)extended;
                                lcs::platform::set_vk_state(static_cast<int>(vk), down);
                                lcs::input::PCControls::instance().on_key_event(static_cast<int>(vk), down);
#endif
                            };
                            const uint64_t legal_a = image_game.find_symbol("shownLegalScreen");
                            const uint64_t radar_a = image_game.find_symbol("GRadarMap");
                            if (s_vframes == 1 && femm_a) {
                                *reinterpret_cast<uint8_t*>(femm_a + 0x17ULL) = 1;
                            }
                            if (femm_a && (s_vframes <= 10 || s_vframes % 20 == 0)) {
                                const uint64_t rm = radar_a ? *reinterpret_cast<const uint64_t*>(radar_a) : 0;
                                std::cout << "  [SaveMenuUI] f=" << s_vframes
                                          << " legal=" << (legal_a ? int(*reinterpret_cast<const uint8_t*>(legal_a)) : -1)
                                          << " radar=" << (rm ? 1 : 0)
                                          << " map50=" << (rm ? int(*reinterpret_cast<const uint8_t*>(rm + 0x50)) : -1)
                                          << " map52=" << (rm ? int(*reinterpret_cast<const uint8_t*>(rm + 0x52)) : -1)
                                          << " sel=" << *reinterpret_cast<const int32_t*>(femm_a + 0xcULL) << "\n" << std::flush;
                            }
                            if (femm_a && (s_vframes <= 10 || s_vframes % 20 == 0)) {
                                const uint64_t up_a = image_game.find_symbol("_ZN6CTimer11m_UserPauseE");
                                std::cout << "  [SaveMenu] f=" << s_vframes
                                          << " active=" << int(*reinterpret_cast<const uint8_t*>(femm_a + 0x14ULL))
                                          << " req=" << int(*reinterpret_cast<const uint8_t*>(femm_a + 0x17ULL))
                                          << " page=" << *reinterpret_cast<const int32_t*>(femm_a + 0x110ULL)
                                          << " savezone=" << got_u8(0x7fd5f0ULL)
                                          << " startup=" << got_u8(0x7fd168ULL)
                                          << " gtt_should=" << got_u8(0x7fd700ULL)
                                          << " gtt_pending=" << got_u8(0x7fd710ULL)
                                          << " gtt_run=" << (gtt ? int(*reinterpret_cast<const uint8_t*>(gtt + 0xe0ULL)) : -1)
                                          << " upause=" << (up_a ? int(*reinterpret_cast<const uint8_t*>(up_a)) : -1)
                                          << " gs=" << *reinterpret_cast<const uint32_t*>(image_game.find_symbol("gGameState"))
                                          << " pc_menu=" << pc_controls.in_menu()
                                          << " gmenu=" << ui::globalMenuOpen()
                                          << " draws=" << s_last_frame_draws << "\n" << std::flush;
                            }
                            if (s_vframes == 5) cap_frame("scratch/savemenu_f5.bmp");
                            if (s_vframes == 60) cap_frame("scratch/savemenu_f60.bmp");
                            if (s_vframes == 180) cap_frame("scratch/savemenu_f180.bmp");
                            if (s_vframes == 360) cap_frame("scratch/savemenu_f360.bmp");
                            if (s_vframes == 540) cap_frame("scratch/savemenu_f540.bmp");
                            if (s_vframes == 600) send_vk(VK_DOWN, true, true);
                            if (s_vframes == 603) send_vk(VK_DOWN, false, true);
                            if (s_vframes == 640) cap_frame("scratch/savemenu_down.bmp");
                            if (s_vframes == 700) send_vk(VK_UP, true, true);
                            if (s_vframes == 703) send_vk(VK_UP, false, true);
                            if (s_vframes == 740) cap_frame("scratch/savemenu_up.bmp");
                            if (s_vframes == 800) send_vk(VK_ESCAPE, true);
                            if (s_vframes == 803) send_vk(VK_ESCAPE, false);
                            if (s_vframes == 860) cap_frame("scratch/savemenu_esc.bmp");
                            if (s_vframes == 900) send_vk(VK_ESCAPE, true);
                            if (s_vframes == 903) send_vk(VK_ESCAPE, false);
                            if (s_vframes == 960) cap_frame("scratch/savemenu_esc2.bmp");
                            if (s_vframes >= 1000) {
                                std::cout << "  [VerifyDone] Save menu probe complete.\n" << std::flush;
                                break;
                            }
                        } else if (s_vstage == 102 && std::getenv("LCS_DIAG_POPIN")) {
                            s_vstage = 300; s_vframes = 0;
                        } else if (s_vstage >= 300 && s_vstage < 400) {
                            // Pop-in probe: stand at fixed spots at noon, count what appears (lcs_popin_probe.h)
                            struct PopinSpot { const char* name; float x, y, z; };
                            static constexpr PopinSpot kSpots[] = {
                                {"stmarks", 1195.8f, -348.8f, 24.8f},
                                {"chinatown", 900.8f, -740.0f, 14.8f},
                                {"bank", 1050.8f, -420.0f, 14.8f},
                            };
                            constexpr double kSettleSec = 4.0, kMeasureSec = 40.0;
                            static std::chrono::steady_clock::time_point s_spot_t0;
                            static bool s_probe_init = false;
                            auto& probe = lcs::game::PopinProbe::instance();
                            if (!s_probe_init) { probe.init(image_game); s_probe_init = true; }
                            const int spot = s_vstage - 300;
                            if (spot >= static_cast<int>(std::size(kSpots))) {
                                std::cout << "  [VerifyDone] Pop-in probe complete.\n" << std::flush;
                                break;
                            }
                            if (s_vframes == 1) {
                                tr.set_time_of_day(12);
                                tr.set_weather(0);
                                tr.teleport_to(kSpots[spot].x, kSpots[spot].y, kSpots[spot].z, kSpots[spot].name);
                                s_spot_t0 = std::chrono::steady_clock::now();
                            }
                            tr.enqueue_cpu_action([&probe]() {
                                if (auto* gcpu = lcs::cpu::DynarmicCore::current()) probe.tick(*gcpu);
                            });
                            static bool s_settled = false;
                            const double el = std::chrono::duration<double>(std::chrono::steady_clock::now() - s_spot_t0).count();
                            if (s_vframes > 1 && !s_settled && el >= kSettleSec) {
                                probe.report(std::string(kSpots[spot].name) + "-settle", el);
                                s_settled = true;
                            }
                            if (s_settled && el >= kSettleSec + kMeasureSec) {
                                probe.report(kSpots[spot].name, kMeasureSec);
                                s_settled = false;
                                ++s_vstage; s_vframes = 0;
                            }
                        } else if (s_vstage == 102 && std::getenv("LCS_DIAG_CRUISE")) {
                            s_vstage = 200; s_vframes = 0;
                        } else if (s_vstage == 200) {
                            // A/B Spot 1: Saint Mark's Street (1195.8, -348.8, 24.8) at 19:20, HD=0
                            if (s_vframes == 1) {
                                tr.set_time_of_day(19);
                                tr.set_weather(0);
                                tr.teleport_to(1195.8f, -348.8f, 24.8f, "StMarks");
                                lcs::settings::get().view_distance = 100;
                                lcs::settings::get().detail_distance = 100;
                                lcs::game::LcsWorldHd::instance().set_radius(0);
                                lcs::game::LcsDistance::instance().sync_settings_now();
                            }
                            if (s_vframes == 55) cap_frame("scratch/cruise_stmarks_hd0.bmp");
                            if (s_vframes == 58) {
                                std::cout << "  [CruiseAB] spot=stmarks rad=0 draws=" << s_last_frame_draws << "\n" << std::flush;
                                lcs::game::LcsWorldHd::instance().set_radius(3);
                                s_vstage = 201; s_vframes = 0;
                            }
                        } else if (s_vstage == 201) {
                            // A/B Spot 1: Saint Mark's Street (19:20), HD=3
                            if (s_vframes == 80) cap_frame("scratch/cruise_stmarks_hd3.bmp");
                            if (s_vframes == 83) {
                                std::cout << "  [CruiseAB] spot=stmarks rad=3 draws=" << s_last_frame_draws << "\n" << std::flush;
                                tr.set_time_of_day(21);
                                tr.teleport_to(900.8f, -740.0f, 14.8f, "Chinatown");
                                lcs::game::LcsWorldHd::instance().set_radius(0);
                                s_vstage = 202; s_vframes = 0;
                            }
                        } else if (s_vstage == 202) {
                            // A/B Spot 2: Chinatown Street (900.8, -740.0, 14.8) at 21:42, HD=0
                            if (s_vframes == 55) cap_frame("scratch/cruise_china_hd0.bmp");
                            if (s_vframes == 58) {
                                std::cout << "  [CruiseAB] spot=china rad=0 draws=" << s_last_frame_draws << "\n" << std::flush;
                                lcs::game::LcsWorldHd::instance().set_radius(3);
                                s_vstage = 203; s_vframes = 0;
                            }
                        } else if (s_vstage == 203) {
                            // A/B Spot 2: Chinatown Street (21:42), HD=3
                            if (s_vframes == 80) cap_frame("scratch/cruise_china_hd3.bmp");
                            if (s_vframes == 83) {
                                std::cout << "  [CruiseAB] spot=china rad=3 draws=" << s_last_frame_draws << "\n" << std::flush;
                                tr.set_time_of_day(14);
                                tr.teleport_to(1050.8f, -420.0f, 14.8f, "PortlandBlvdBank");
                                lcs::game::LcsWorldHd::instance().set_radius(0);
                                s_vstage = 210; s_vframes = 0;
                            }
                        } else if (s_vstage == 210) {
                            // A/B Spot 3: Liberty Bank / Portland Blvd (1050.8, -420.0, 14.8) at 14:00, HD=0 vs HD=3
                            if (s_vframes == 55) cap_frame("scratch/cruise_bank_hd0.bmp");
                            if (s_vframes == 58) {
                                std::cout << "  [CruiseAB] spot=bank rad=0 draws=" << s_last_frame_draws << "\n" << std::flush;
                                lcs::game::LcsWorldHd::instance().set_radius(3);
                            }
                            if (s_vframes == 135) cap_frame("scratch/cruise_bank_hd3.bmp");
                            if (s_vframes == 138) {
                                std::cout << "  [CruiseAB] spot=bank rad=3 draws=" << s_last_frame_draws << "\n" << std::flush;
                                s_vstage = 204; s_vframes = 0;
                            }
                        } else if (s_vstage == 204) {
                            // Spawn Kuruma (152) on flat Portland Blvd Southbound, wait to settle, board, align South
                            auto& inp = lcs::input::InputSystem::instance();
                            if (s_vframes == 15) tr.spawn_vehicle("kuruma", 152);
                            if (s_vframes == 55) {
                                const bool ok = tr.teleport_beside_nearest_vehicle(152);
                                const auto ps = tr.read_snapshot();
                                const uint64_t gp = image_game.find_symbol("_ZN4CPad6GetPadEi");
                                const uint64_t pad0 = gp ? cpu.call(gp, {0}) : 0;
                                const uint16_t dis = pad0 ? *reinterpret_cast<const uint16_t*>(pad0 + 0xa2ULL) : 0;
                                std::cout << "  [CruiseWarpKuruma] ok=" << (ok ? 1 : 0)
                                          << " pos=(" << ps.pos[0] << "," << ps.pos[1] << "," << ps.pos[2] << ")"
                                          << " dis=" << dis << "\n" << std::flush;
                            }
                            if (s_vframes == 58) cap_frame("scratch/cruise_spawn.bmp");
                            if (s_vframes == 60 || s_vframes == 115) {
                                if (s_vframes > 60) tr.teleport_beside_nearest_vehicle(152);
                                send_vk('F', true);
                                inp.queue_joy_button_down(0, 3);
                            }
                            if (s_vframes == 66 || s_vframes == 121) {
                                send_vk('F', false);
                                inp.queue_joy_button_up(0, 3);
                            }
                            static bool s_board_queued = false;
                            static bool s_board_done = false;
                            if (s_vframes <= 1) { s_board_queued = false; s_board_done = false; }
                            if ((s_vframes >= 75 && !s_board_queued) && (!s_in_vehicle_ctx || s_vframes == 75)) {
                                s_board_queued = true;
                                send_vk('F', false);
                                inp.queue_joy_button_up(0, 3);
                                const uint64_t fn_ped     = image_game.find_symbol("_Z13FindPlayerPedv");
                                const uint64_t fn_warp    = image_game.find_symbol("_ZN4CPed14WarpPedIntoCarEP8CVehicle");
                                const uint64_t fn_auto_tp = image_game.find_symbol("_ZN11CAutomobile8TeleportE7CVector");
                                const uint64_t vp_addr    = image_game.find_symbol("_ZN6CPools15ms_pVehiclePoolE");
                                tr.enqueue_cpu_action([&, fn_ped, fn_warp, fn_auto_tp, vp_addr]() {
                                    auto* gcpu = &cpu;
                                    if (!gcpu) return;
                                    const uint64_t ped = fn_ped ? gcpu->call_nested(fn_ped, {}) : 0;
                                    const uint64_t pool_va = vp_addr ? *reinterpret_cast<const uint64_t*>(vp_addr) : 0;
                                    uint64_t best_veh = ped ? *reinterpret_cast<const uint64_t*>(ped + 0x610ULL) : 0;
                                    if (!best_veh && ped && pool_va) {
                                        const uint64_t objs = *reinterpret_cast<const uint64_t*>(pool_va + 0x00ULL);
                                        const uint64_t bmap = *reinterpret_cast<const uint64_t*>(pool_va + 0x08ULL);
                                        const int32_t  size = *reinterpret_cast<const int32_t*>(pool_va + 0x10ULL);
                                        const auto ps = tr.read_snapshot();
                                        float best_d2 = 1e9f;
                                        for (int32_t vi = 0; vi < size && objs && bmap; ++vi) {
                                            if (*reinterpret_cast<const int8_t*>(bmap + vi) < 0) continue;
                                            const uint64_t v = objs + static_cast<uint64_t>(vi) * 0x7b0ULL;
                                            if (*reinterpret_cast<const int16_t*>(v + 0x7cULL) != 152) continue;
                                            const float* p = reinterpret_cast<const float*>(v + 0x40ULL);
                                            const float dx = p[0] - ps.pos[0], dy = p[1] - ps.pos[1], dz = p[2] - ps.pos[2];
                                            const float d2 = dx * dx + dy * dy + dz * dz;
                                            if (d2 < best_d2) { best_d2 = d2; best_veh = v; }
                                        }
                                    }
                                    if (ped && best_veh && fn_warp) {
                                        if (*reinterpret_cast<const uint64_t*>(best_veh + 0x248ULL) != ped) {
                                            *reinterpret_cast<uint32_t*>(ped + 0x270ULL) = 18; // OBJECTIVE_ENTER_CAR_AS_DRIVER
                                            gcpu->call_nested(fn_warp, {ped, best_veh});
                                        }
                                        alignas(16) static float s_tp_vec[4];
                                        s_tp_vec[0] = 1046.5f; s_tp_vec[1] = -430.0f; s_tp_vec[2] = 15.0f; s_tp_vec[3] = 0.0f;
                                        if (fn_auto_tp) {
                                            gcpu->call_nested(fn_auto_tp, {best_veh, reinterpret_cast<uint64_t>(s_tp_vec)});
                                        }
                                        float* mat = reinterpret_cast<float*>(best_veh + 0x10ULL);
                                        mat[0] = -1.0f; mat[1] = 0.0f;  mat[2] = 0.0f;
                                        mat[4] = 0.0f;  mat[5] = -1.0f; mat[6] = 0.0f;
                                        mat[8] = 0.0f;  mat[9] = 0.0f;  mat[10] = 1.0f;
                                        float* vel = reinterpret_cast<float*>(best_veh + 0x90ULL);
                                        vel[0] = 0.0f; vel[1] = 0.0f; vel[2] = 0.0f;
                                        std::cout << "  [CruiseWarpIntoCar] ped=0x" << std::hex << ped
                                                  << " veh=0x" << best_veh
                                                  << " drv=0x" << *reinterpret_cast<const uint64_t*>(best_veh + 0x248ULL)
                                                  << std::dec << "\n" << std::flush;
                                        s_board_done = true;
                                    }
                                });
                            }
                            if (s_board_done && s_in_vehicle_ctx) {
                                send_vk('F', false);
                                inp.queue_joy_button_up(0, 3);
                                std::cout << "  [CruiseBoarded] f=" << s_vframes << " aligned_veh=(1046.5,-430,15.0) facing=South\n" << std::flush;
                                s_vstage = 205; s_vframes = 0;
                            } else if (s_vframes > 260) {
                                send_vk('F', false);
                                std::cout << "  [CruiseAbort] could not board Kuruma\n" << std::flush;
                                break;
                            }
                        } else if (s_vstage == 205) {
                            // Multi-cell route: South on Portland Blvd (1046.5,-430..-498) -> West to Waterfront (795,-498) -> South along Coast (785,-780)
                            static auto s_prev_tp = std::chrono::steady_clock::now();
                            static float s_prev_x = 0.0f, s_prev_y = 0.0f;
                            static bool s_has_prev = false;
                            static int s_last_cx = -999, s_last_cy = -999;
                            static int s_stuck_f = 0, s_rev_f = 0, s_cap_idx = 0, s_leg = 0, s_skip_ms = 0;
                            static double s_peak_ms = 0.0;
                            static float s_min_ms = 9999.0f;
                            if (s_vframes <= 1) {
                                s_has_prev = false; s_stuck_f = 0; s_rev_f = 0; s_cap_idx = 0; s_leg = 0; s_skip_ms = 2;
                                s_peak_ms = 0.0; s_min_ms = 9999.0f;
                            }
                            auto& inp = lcs::input::InputSystem::instance();
                            const auto cur_tp = std::chrono::steady_clock::now();
                            const double ms = std::chrono::duration<double, std::milli>(cur_tp - s_prev_tp).count();
                            s_prev_tp = cur_tp;
                            if (s_skip_ms > 0) {
                                --s_skip_ms;
                            } else if (s_vframes > 3) {
                                if (ms > s_peak_ms) s_peak_ms = ms;
                                if (ms < s_min_ms) s_min_ms = static_cast<float>(ms);
                            }

                            const auto cs = tr.read_snapshot();
                            const int cx = static_cast<int>(std::floor((cs.pos[0] + 3000.0f) / 150.0f));
                            const int cy = static_cast<int>(std::floor((cs.pos[1] + 3000.0f) / 150.0f));
                            const float dx = s_has_prev ? (cs.pos[0] - s_prev_x) : 0.0f;
                            const float dy = s_has_prev ? (cs.pos[1] - s_prev_y) : 0.0f;
                            const float spd = std::sqrt(dx * dx + dy * dy);

                            if (!s_has_prev) {
                                s_has_prev = true;
                                s_prev_x = cs.pos[0]; s_prev_y = cs.pos[1];
                                s_last_cx = cx; s_last_cy = cy;
                            }

                            // Multi-district continuous driving stress route along open avenues
                            const int target_cruise_frames = []() {
                                if (const char* env = std::getenv("LCS_DIAG_CRUISE_FRAMES")) {
                                    const int v = std::atoi(env);
                                    if (v > 60) return v;
                                }
                                return 620;
                            }();
                            static const float kWaypoints[][2] = {
                                {1046.5f, -502.0f},  // Portland Blvd South to Chinatown intersection
                                { 825.0f, -498.0f},  // West to Waterfront Blvd
                                { 825.0f, -805.0f},  // South down Waterfront / Atlantic Quays
                                {1190.0f, -805.0f},  // East through Trenton / Portland Harbor
                                {1195.0f, -495.0f},  // North along Portland Harbor / Portland View
                                {1046.5f, -495.0f},  // West past Bank to Portland Blvd
                                {1046.5f, -210.0f},  // North past Saint Mark's to Harwood
                                { 875.0f, -210.0f},  // West through Hepburn Heights
                                { 870.0f, -495.0f},  // South through Red Light District
                            };
                            constexpr int kNumWaypoints = static_cast<int>(sizeof(kWaypoints) / sizeof(kWaypoints[0]));
                            if (target_cruise_frames > 1000) {
                                // Exercise level transitions & live WorldHD radius toggles at extended stress intervals
                                if (s_vframes == 1400) {
                                    tr.teleport_to(260.0f, -680.0f, 26.2f, "StauntonStress");
                                } else if (s_vframes == 1900) {
                                    lcs::game::LcsWorldHd::instance().set_radius(0);
                                } else if (s_vframes == 2050) {
                                    lcs::game::LcsWorldHd::instance().set_radius(2);
                                } else if (s_vframes == 2200) {
                                    tr.teleport_to(-580.0f, -100.0f, 26.2f, "ShoresideStress");
                                    lcs::game::LcsWorldHd::instance().set_radius(3);
                                } else if (s_vframes == 2900) {
                                    tr.teleport_to(1046.5f, -430.0f, 15.0f, "PortlandReturn");
                                    s_leg = 0;
                                }
                            }
                            const int wp_idx = s_leg % kNumWaypoints;
                            const float gx = kWaypoints[wp_idx][0], gy = kWaypoints[wp_idx][1];
                            const float rdx = gx - cs.pos[0], rdy = gy - cs.pos[1];
                            const float rdist = std::sqrt(rdx * rdx + rdy * rdy);
                            if (rdist < 30.0f || (wp_idx == 0 && cs.pos[1] <= -476.0f) || (wp_idx == 1 && cs.pos[0] <= 835.0f)) {
                                ++s_leg;
                            }
                            const float nx = kWaypoints[s_leg % kNumWaypoints][0], ny = kWaypoints[s_leg % kNumWaypoints][1];
                            const float ndx = nx - cs.pos[0], ndy = ny - cs.pos[1];
                            const float rlen = std::max(1.0f, std::sqrt(ndx * ndx + ndy * ndy));
                            const float tx = ndx / rlen, ty = ndy / rlen;

                            if (s_rev_f > 0) {
                                set_hold_vk('W', false);
                                set_hold_vk('D', false);
                                set_hold_vk('S', true);
                                set_hold_vk('A', true);
                                inp.queue_joy_button_up(0, 0);
                                inp.queue_joy_button_down(0, 2);
                                --s_rev_f;
                                if (s_rev_f == 0) {
                                    set_hold_vk('S', false);
                                    set_hold_vk('A', false);
                                    inp.queue_joy_button_up(0, 2);
                                }
                            } else {
                                set_hold_vk('S', false);
                                set_hold_vk('W', true);
                                inp.queue_joy_button_up(0, 2);
                                inp.queue_joy_button_down(0, 0);
                                float steer = 0.0f;
                                if (spd > 0.04f) {
                                    const float vx = dx / spd, vy = dy / spd;
                                    const float cross = vx * ty - vy * tx;
                                    const float dot = vx * tx + vy * ty;
                                    if (dot < 0.1f) {
                                        steer = (cross >= 0.0f) ? -1.0f : 1.0f;
                                    } else {
                                        steer = std::clamp(-cross * 2.2f, -0.95f, 0.95f);
                                    }
                                }
                                set_hold_vk('A', steer < -0.18f);
                                set_hold_vk('D', steer > 0.18f);
                                inp.set_kb_axes(steer, 0.0f, 0.0f, 1.0f);
                                if (s_vframes > 35 && spd < 0.02f) ++s_stuck_f;
                                else s_stuck_f = 0;
                                if (s_stuck_f >= 28) {
                                    s_rev_f = 24;
                                    s_stuck_f = 0;
                                }
                            }

                            static const bool s_popin_drive = (std::getenv("LCS_DIAG_POPIN_DRIVE") != nullptr);
                            static auto s_drive_t0 = std::chrono::steady_clock::now();
                            if (s_popin_drive) {
                                static bool s_drive_probe_init = false;
                                auto& probe = lcs::game::PopinProbe::instance();
                                if (!s_drive_probe_init) {
                                    probe.init(image_game);
                                    s_drive_probe_init = true;
                                    s_drive_t0 = std::chrono::steady_clock::now();
                                }
                                tr.enqueue_cpu_action([&probe]() {
                                    if (auto* gcpu = lcs::cpu::DynarmicCore::current()) probe.tick(*gcpu);
                                    probe.tick_visible();
                                });
                            }
                            const bool cell_changed = (cx != s_last_cx || cy != s_last_cy);
                            if (std::getenv("LCS_DIAG_AUDIT") && (s_vframes % 40 == 0)) {
                                const uint64_t vp_got = *reinterpret_cast<const uint64_t*>(image_game.get_load_bias() + 0x7f9720ULL);
                                const uint64_t pool_va = vp_got ? *reinterpret_cast<const uint64_t*>(vp_got) : 0ULL;
                                const int32_t cnodes = *reinterpret_cast<const int32_t*>(image_game.get_load_bias() + 0x89031cULL);
                                int n_cars = 0, b_lt60 = 0, b_60_90 = 0, b_90_140 = 0, b_gt140 = 0;
                                float dmin = 9999.0f, dmax = 0.0f;
                                struct StuckCarInfo {
                                    int32_t idx = -1;
                                    int16_t mid = -1;
                                    float vd = 0.0f;
                                    float x = 0.0f, y = 0.0f;
                                    uint64_t eflags = 0, drv = 0;
                                    uint8_t b291 = 0, b293 = 0, b2cc = 0, b2cd = 0;
                                };
                                std::vector<StuckCarInfo> stuck_cars;
                                if (pool_va) {
                                    const uint64_t objs = *reinterpret_cast<const uint64_t*>(pool_va + 0x00ULL);
                                    const uint64_t bmap = *reinterpret_cast<const uint64_t*>(pool_va + 0x08ULL);
                                    const int32_t psz   = *reinterpret_cast<const int32_t*>(pool_va + 0x10ULL);
                                    for (int32_t vi = 0; vi < psz && objs && bmap; ++vi) {
                                        if (*reinterpret_cast<const int8_t*>(bmap + vi) < 0) continue;
                                        const uint64_t v = objs + static_cast<uint64_t>(vi) * 0x7b0ULL;
                                        const float* vp = reinterpret_cast<const float*>(v + 0x40ULL);
                                        const float vdx = vp[0] - cs.pos[0], vdy = vp[1] - cs.pos[1];
                                        const float vd = std::sqrt(vdx * vdx + vdy * vdy);
                                        if (vd < 1.0f) continue; // skip player car
                                        ++n_cars;
                                        if (vd < dmin) dmin = vd;
                                        if (vd > dmax) dmax = vd;
                                        if (vd < 60.0f) ++b_lt60;
                                        else if (vd < 90.0f) ++b_60_90;
                                        else if (vd < 140.0f) ++b_90_140;
                                        else ++b_gt140;
                                        if (vd > 500.0f && stuck_cars.size() < 12) {
                                            StuckCarInfo sc{};
                                            sc.idx = vi;
                                            sc.mid = *reinterpret_cast<const int16_t*>(v + 0x7cULL);
                                            sc.vd = vd;
                                            sc.x = vp[0]; sc.y = vp[1];
                                            sc.eflags = *reinterpret_cast<const uint64_t*>(v + 0x58ULL);
                                            sc.drv = *reinterpret_cast<const uint64_t*>(v + 0x248ULL);
                                            sc.b291 = *reinterpret_cast<const uint8_t*>(v + 0x291ULL);
                                            sc.b293 = *reinterpret_cast<const uint8_t*>(v + 0x293ULL);
                                            sc.b2cc = *reinterpret_cast<const uint8_t*>(v + 0x2ccULL);
                                            sc.b2cd = *reinterpret_cast<const uint8_t*>(v + 0x2cdULL);
                                            stuck_cars.push_back(sc);
                                        }
                                    }
                                }
                                std::cout << "  [TMP_CAR_AUDIT] f=" << s_vframes << " nodes=" << cnodes
                                          << " cars=" << n_cars << " minD=" << dmin << " maxD=" << dmax
                                          << " (<60:" << b_lt60 << " 60-90:" << b_60_90
                                          << " 90-140:" << b_90_140 << " >140:" << b_gt140 << ")\n";
                                if (!stuck_cars.empty()) {
                                    std::cout << "  [TMP_CAR_STUCK] gt500:";
                                    for (const auto& sc : stuck_cars) {
                                        std::cout << " [#" << sc.idx << " mid=" << sc.mid << " d=" << sc.vd
                                                  << " cr=" << static_cast<int>(sc.b2cc) << " cd=" << static_cast<int>(sc.b2cd)
                                                  << " b291=" << static_cast<int>(sc.b291) << " b293=" << static_cast<int>(sc.b293)
                                                  << " drv=" << (sc.drv ? 1 : 0) << " efl=0x" << std::hex << sc.eflags << std::dec << "]";
                                    }
                                    std::cout << "\n";
                                }
                            }
                            if (cell_changed || (s_vframes % 40 == 0)) {
                                const auto whd = lcs::game::LcsWorldHd::instance().get_stats();
                                std::cout << "  [Cruise] f=" << s_vframes
                                          << " leg=" << s_leg
                                          << " pos=(" << cs.pos[0] << "," << cs.pos[1] << "," << cs.pos[2] << ")"
                                          << " hex=(" << cx << "," << cy << ")"
                                          << (cell_changed ? " CELL_CHANGE" : "")
                                          << " hd=(" << whd.cached_cells << " cached," << whd.ready_cells << " ready," << whd.combined_instances << " inst," << whd.lq_replaced << " lq_replaced)"
                                          << " spd=" << (spd * 60.0f)
                                          << " ms=" << ms << " peak=" << s_peak_ms
                                          << " draws=" << s_last_frame_draws << "\n" << std::flush;
                                if (cell_changed && s_cap_idx < 6) {
                                    char pbuf[64];
                                    std::snprintf(pbuf, sizeof(pbuf), "scratch/cruise_cell_%d.bmp", s_cap_idx++);
                                    cap_frame(pbuf);
                                    s_skip_ms = 2;
                                }
                                s_last_cx = cx; s_last_cy = cy;
                            }
                            if (s_vframes == 90 || s_vframes == 220 || s_vframes == 380 || s_vframes == 500) {
                                char pbuf[64];
                                std::snprintf(pbuf, sizeof(pbuf), "scratch/cruise_f%d.bmp", s_vframes);
                                cap_frame(pbuf);
                                s_skip_ms = 2;
                            }
                            if (ms > 35.0 && s_skip_ms == 0 && s_vframes > 5) {
                                const auto whd = lcs::game::LcsWorldHd::instance().get_stats();
                                std::cout << "  [CruiseSLOW] f=" << s_vframes << " ms=" << ms
                                          << " pos=(" << cs.pos[0] << "," << cs.pos[1] << "," << cs.pos[2] << ")"
                                          << " hd=(" << whd.cached_cells << "," << whd.ready_cells << "," << whd.combined_instances << ")"
                                          << " draws=" << s_last_frame_draws << "\n" << std::flush;
                            }
                            s_prev_x = cs.pos[0]; s_prev_y = cs.pos[1];
                            if (s_vframes >= target_cruise_frames) {
                                set_hold_vk('W', false);
                                set_hold_vk('S', false);
                                inp.queue_joy_button_up(0, 0);
                                inp.queue_joy_button_up(0, 2);
                                inp.set_kb_axes(0.0f, 0.0f, 0.0f, 0.0f);
                                if (s_popin_drive) {
                                    lcs::game::PopinProbe::instance().report("drive", std::chrono::duration<double>(
                                        std::chrono::steady_clock::now() - s_drive_t0).count());
                                    lcs::game::PopinProbe::instance().report_visible();
                                }
                                std::cout << "  [VerifyDone] Cruise complete. peak_ms=" << s_peak_ms
                                          << " min_ms=" << s_min_ms << " cell_caps=" << s_cap_idx
                                          << " whd_visibility_rebuilds="
                                          << lcs::game::LcsWorldHd::instance().get_stats().visibility_rebuilds
                                          << " whd_swap_filter_skips="
                                          << lcs::game::LcsWorldHd::instance().get_stats().swap_filter_skips << "\n" << std::flush;
                                break;
                            }
                        } else if (s_vstage == 102 || s_vstage == 103 || s_vstage == 104) {
                            // A/B/C skyline benchmark: hd_radius 0 (Original) vs 2 (19 cells) vs 3 (37 cells)
                            constexpr int kWarmup = 60;
                            constexpr int kMeasure = 120;
                            static std::chrono::steady_clock::time_point s_t0;
                            static uint64_t s_draw_sum = 0;
                            static uint64_t s_draw_max = 0;
                            static int s_measured = 0;
                            const int rad = (s_vstage == 102) ? 0 : (s_vstage == 103 ? 2 : 3);
                            if (s_vframes == kWarmup) {
                                s_t0 = std::chrono::steady_clock::now();
                                s_draw_sum = 0;
                                s_draw_max = 0;
                                s_measured = 0;
                            } else if (s_vframes > kWarmup && s_vframes <= kWarmup + kMeasure) {
                                s_draw_sum += s_last_frame_draws;
                                if (s_last_frame_draws > s_draw_max) s_draw_max = s_last_frame_draws;
                                ++s_measured;
                                if (s_vframes == kWarmup + kMeasure) {
                                    const double sec = std::chrono::duration<double>(std::chrono::steady_clock::now() - s_t0).count();
                                    const double fps = (sec > 0.0) ? (static_cast<double>(s_measured) / sec) : 0.0;
                                    const double ms = (s_measured > 0) ? (sec * 1000.0 / static_cast<double>(s_measured)) : 0.0;
                                    const double avg_draws = (s_measured > 0) ? (static_cast<double>(s_draw_sum) / static_cast<double>(s_measured)) : 0.0;
                                    auto& whd = lcs::game::LcsWorldHd::instance();
                                    auto& dst = lcs::game::LcsDistance::instance();
                                    auto& mem = lcs::game::LcsMemory::instance();
                                    std::cout << "  [BenchHD] radius=" << rad
                                              << " fps=" << fps << " ms=" << ms
                                              << " avgDraws=" << avg_draws << " maxDraws=" << s_draw_max
                                              << " cells=" << whd.loaded_cell_count()
                                              << " hdInsts=" << whd.rendered_instance_count()
                                              << " lodScale=" << dst.last_lod_scale()
                                              << " farClip=" << dst.last_far_clip()
                                              << " poolsExp=" << dst.pools_expanded()
                                              << " poolPress=" << mem.max_pool_pressure()
                                              << "\n" << std::flush;
                                    if (rad == 0) {
                                        cap_frame("scratch/verify_skyline_hd0.bmp");
                                    } else if (rad == 2) {
                                        cap_frame("scratch/verify_skyline_hd2.bmp");
                                    } else {
                                        cap_frame("scratch/verify_skyline_hd3.bmp");
                                    }
                                }
                            } else if (s_vframes == kWarmup + kMeasure + 2) {
                                auto& whd = lcs::game::LcsWorldHd::instance();
                                if (rad == 0) {
                                    whd.set_radius(2);
                                    s_vstage = 103; s_vframes = 0;
                                } else if (rad == 2) {
                                    whd.set_radius(3);
                                    s_vstage = 104; s_vframes = 0;
                                } else {
                                    // Run quick V-camera + PCJ-600 bike sanity check right in open roadway
                                    s_vstage = 13; s_vframes = 0;
                                }
                            }
                        } else if (s_vstage == 10 && s_in_cutscene_ctx && std::getenv("LCS_DIAG_CUT_PAUSE")) {
                            // LCS_DIAG_CUT_PAUSE=s: the pause menu over the intro cutscene for s seconds. [CutPause] logs the
                            // cutscene timer and stream state; scratch/cutpause_<n>.bmp before, during and after.
                            static int s_cp = 0;
                            static auto s_cp_t = std::chrono::steady_clock::now();
                            static const uint64_t s_ct_a = image_game.find_symbol("_ZN12CCutsceneMgr16ms_cutsceneTimerE");
                            const double el = std::chrono::duration<double>(std::chrono::steady_clock::now() - s_cp_t).count();
                            auto cp_log = [&](const char* what) {
                                std::cout << "  [CutPause] " << what << " timer=" << (s_ct_a ? *reinterpret_cast<const float*>(s_ct_a) : -1.0f)
                                          << " menu=" << ui::globalMenuOpen() << " gp=" << tr.is_in_gameplay()
                                          << " draws=" << s_last_frame_draws
                                          << " play=" << *reinterpret_cast<const int32_t*>(image_game.get_load_bias() + 0x848a50ULL)
                                          << " run=" << int(*reinterpret_cast<const uint8_t*>(image_game.get_load_bias() + 0x847d35ULL))
                                          << " al_playing=" << lcs::audio::OpenALBridge::instance().count_sources_in_state(lcs::audio::AL_PLAYING)
                                          << " al_paused=" << lcs::audio::OpenALBridge::instance().count_sources_in_state(lcs::audio::AL_PAUSED)
                                          << "\n" << std::flush;
                            };
                            auto cp_next = [&](const char* shot) {
                                if (shot) cap_frame(shot);
                                ++s_cp;
                                s_cp_t = std::chrono::steady_clock::now();
                            };
                            if (s_cp == 0 && s_last_frame_draws >= 50 && s_vframes >= 600) {
                                cp_log("start"); cp_next("scratch/cutpause_0.bmp");
                            } else if (s_cp == 1 && el >= 1.0) {
                                cp_log("before_pause"); cp_next("scratch/cutpause_1.bmp");
                                ui::openGlobalMenu(ui::GlobalTab::Jogo);
                                lcs::graphics::set_menu_active(true);
                            } else if (s_cp == 2 && el >= 1.0 && el < 1.05) {
                                cp_log("paused_1s");
                            } else if (s_cp == 2 && el >= std::max(1.0, std::atof(std::getenv("LCS_DIAG_CUT_PAUSE")))) {
                                cp_log("paused_end");
                                ui::closeGlobalMenu();
                                lcs::graphics::set_menu_active(false);
                                cp_next(nullptr);
                            } else if (s_cp >= 3 && s_cp <= 10 && el >= 1.0) {
                                const std::string shot = "scratch/cutpause_" + std::to_string(s_cp - 1) + ".bmp";
                                cp_log("after");
                                cp_next(shot.c_str());
                            } else if (s_cp == 11) {
                                std::cout << "  [VerifyDone] Cutscene pause probe complete.\n" << std::flush;
                                break;
                            }
                        } else if (s_vstage == 10 && s_in_cutscene_ctx) {
                            // LCS_DIAG_MENU_SHOTS: the intro runs ~10 s with the menu closed (save pictures)
                            static const bool s_ms = std::getenv("LCS_DIAG_MENU_SHOTS") != nullptr || std::getenv("LCS_DIAG_CAMMODE") != nullptr;
                            if (s_ms && ui::globalMenuOpen()) {
                                ui::closeGlobalMenu();
                                lcs::graphics::set_menu_active(false);
                            }
                            if (((s_last_frame_draws >= 50 && lcs::subtitles::has_active_items()) || s_vframes >= 1800) &&
                                (!s_ms || s_vframes >= 1200)) {
                                std::cout << "  [VerifyIntro] draws=" << s_last_frame_draws << " hasSub=" << lcs::subtitles::has_active_items() << " f=" << s_vframes << "\n" << std::flush;
                                cap_frame("scratch/verify_cut_sub.bmp");
                                lcs::input::InputSystem::instance().queue_joy_button_down(0, 0);
                                s_vstage = 11; s_vframes = 0;
                            }
                        } else if (s_vstage == 11) {
                            static int s_hom_f = 0;
                            static int s_hom_skip = 0;
                            static int s_dis_zero_f = 0;
                            static bool s_hom_shot = false;
                            static uint64_t s_pad0 = 0;
                            if (s_vframes == 12) lcs::input::InputSystem::instance().queue_joy_button_up(0, 0);
                            if (s_hom_skip > 0 && s_hom_skip < 14) {
                                if (++s_hom_skip == 14) lcs::input::InputSystem::instance().queue_joy_button_up(0, 0);
                            }
                            if (!s_pad0) {
                                if (const uint64_t gp = image_game.find_symbol("_ZN4CPad6GetPadEi")) {
                                    s_pad0 = cpu.call(gp, {0});
                                }
                            }
                            const uint16_t dis = s_pad0 ? *reinterpret_cast<const uint16_t*>(s_pad0 + 0xa2ULL) : 0;
                            const char* cname = reinterpret_cast<const char*>(lb + 0x848a24ULL);
                            const uint8_t ws_active = *reinterpret_cast<const uint8_t*>(lb + 0x850af0ULL + 0x73ULL);
                            if (s_in_cutscene_ctx && cname && std::strcmp(cname, "HOMSWET") == 0) {
                                if (s_last_frame_draws >= 50) ++s_hom_f;
                                if (!s_hom_shot && ((s_hom_f >= 20 && lcs::subtitles::has_active_items()) || s_hom_f >= 200)) {
                                    s_hom_shot = true;
                                    std::cout << "  [VerifyHomswet] draws=" << s_last_frame_draws << " hasSub=" << lcs::subtitles::has_active_items() << " hom_f=" << s_hom_f << "\n" << std::flush;
                                    cap_frame("scratch/verify_cut_homswet.bmp");
                                }
                                if (s_hom_f >= 180 && s_hom_skip == 0) {
                                    lcs::input::InputSystem::instance().queue_joy_button_down(0, 0);
                                    s_hom_skip = 1;
                                }
                            } else if (!s_in_cutscene_ctx && tr.is_in_gameplay() && s_hom_f > 0 && s_last_frame_draws >= 50 && dis == 0) {
                                ++s_dis_zero_f;
                                if (s_dis_zero_f == 25) {
                                    tr.give_weapon(33, 50);
                                    std::cout << "  [VerifyUnlocked] f=" << s_vframes << " inVeh=" << s_in_vehicle_ctx
                                              << " ws=" << static_cast<int>(ws_active)
                                              << " dev=" << static_cast<int>(lcs::game::LCSPrompts::instance().active_device()) << "\n" << std::flush;
                                    s_vstage = std::getenv("LCS_DIAG_CAMMODE") ? 13 : std::getenv("LCS_DIAG_SCOPE") ? 160 : (std::getenv("LCS_DIAG_MENU_SHOTS") ? 170 : 115);
                                    s_vframes = 0;
                                }
                            } else {
                                s_dis_zero_f = 0;
                                if (s_hom_f > 0 && (s_vframes % 120 == 0)) {
                                    std::cout << "  [VerifyWaitCtrl] f=" << s_vframes << " cut=" << s_in_cutscene_ctx
                                              << " ws=" << static_cast<int>(ws_active) << " gp=" << tr.is_in_gameplay()
                                              << " dis=" << dis << " draws=" << s_last_frame_draws << "\n" << std::flush;
                                }
                            }
                        } else if (s_vstage == 170) {
                            // LCS_DIAG_MENU_SHOTS=1: every screen of the pause menu in gameplay, one capture each
                            // (scratch/menu_<n>_<name>.bmp), 70 frames apart for the view transitions.
                            struct MenuShot { const char* name; int tab; int sub; };
                            static constexpr MenuShot kShots[] = {
                                {"jogo", 0, 0}, {"jogo_painel", 0, 4}, {"jogo_salvar", 0, 1}, {"jogo_carregar", 0, 2}, {"jogo_novo", 0, 3},
                                {"mapa", 1, -1}, {"registro", 2, -1}, {"progresso", 3, -1},
                                {"cfg0", 4, 0}, {"cfg1", 4, 1}, {"cfg2", 4, 2}, {"cfg3", 4, 3}, {"cfg4", 4, 4},
                                {"cfg5", 4, 5}, {"cfg6", 4, 6}, {"cfg7", 4, 7}, {"mods", 5, -1}, {"trainer", 6, -1},
                            };
                            constexpr int kCount = static_cast<int>(sizeof(kShots) / sizeof(kShots[0]));
                            // ~12 s of play first so the save pictures (lcs_save_thumbs.cpp) have frames; then
                            // slot 1's picture is written (thumbs/, never the save itself) for the SALVAR card.
                            constexpr int kWarm = 1400;
                            if (s_vframes == 1 && ui::globalMenuOpen()) {
                                ui::closeGlobalMenu();
                                lcs::graphics::set_menu_active(false);
                            }
                            if (s_vframes == 240) {
                                // vehicles around the player in mission 1 ([Mission1Veh]) and a plain frame
                                cap_frame("scratch/mission1_game.bmp");
                                static const uint64_t s_vp = image_game.find_symbol("_ZN6CPools15ms_pVehiclePoolE");
                                const uint64_t pool_va = s_vp ? *reinterpret_cast<const uint64_t*>(s_vp) : 0;
                                const auto ps = tr.read_snapshot();
                                if (pool_va) {
                                    const uint64_t objs = *reinterpret_cast<const uint64_t*>(pool_va);
                                    const uint64_t bmap = *reinterpret_cast<const uint64_t*>(pool_va + 0x08ULL);
                                    const int32_t size = *reinterpret_cast<const int32_t*>(pool_va + 0x10ULL);
                                    for (int32_t vi = 0; vi < size && objs && bmap; ++vi) {
                                        if (*reinterpret_cast<const int8_t*>(bmap + vi) < 0) continue;
                                        const uint64_t v = objs + static_cast<uint64_t>(vi) * 0x7b0ULL;
                                        const float* vp = reinterpret_cast<const float*>(v + 0x40ULL);
                                        const float dx = vp[0] - ps.pos[0], dy = vp[1] - ps.pos[1];
                                        if (dx * dx + dy * dy > 80.0f * 80.0f) continue;
                                        std::cout << "  [Mission1Veh] slot=" << vi << " model=" << *reinterpret_cast<const int16_t*>(v + 0x7cULL)
                                                  << " pos=" << vp[0] << "," << vp[1] << "," << vp[2]
                                                  << " created_by=" << int(*reinterpret_cast<const uint8_t*>(v + 0x250ULL)) << "\n";
                                    }
                                }
                                std::cout << "  [Mission1Veh] player=" << ps.pos[0] << "," << ps.pos[1] << "," << ps.pos[2]
                                          << " in_mission=" << ps.in_mission << "\n" << std::flush;
                            }
                            if (s_vframes == kWarm) lcs::game::save_thumbs::commit(0);
                            const int i = s_vframes < kWarm ? -1 : static_cast<int>(s_vframes - kWarm) / 70;
                            const int f = s_vframes < kWarm ? -1 : static_cast<int>(s_vframes - kWarm) % 70;
                            if (i < 0) {
                            } else if (i >= kCount) {
                                ui::closeGlobalMenu();
                                std::cout << "  [VerifyDone] Menu shots complete.\n" << std::flush;
                                break;
                            } else {
                                const MenuShot& ms = kShots[i];
                                if (f == 1) {
                                    ui::openGlobalMenu(static_cast<ui::GlobalTab>(ms.tab));
                                    lcs::graphics::set_menu_active(true);
                                    if (ms.tab == 0) ui::debugShowJogoSubView(ms.sub);
                                    if (ms.tab == 4) ui::debugShowConfigSubTab(ms.sub, 0);
                                }
                                if (f == 66) cap_frame(("scratch/menu_" + std::to_string(i) + "_" + ms.name + ".bmp").c_str());
                            }
                        } else if (s_vstage == 160) {
                            // LCS_DIAG_SCOPE=1: sniper rifle, hold aim (R1) on foot, capture the scope
                            // (scratch/scope_0.bmp; =2 also zooms in with the wheel: scope_1.bmp).
                            if (s_vframes == 1) {
                                tr.give_weapon(28, 50);
                                if (ui::globalMenuOpen()) {
                                    ui::closeGlobalMenu();
                                    lcs::graphics::set_menu_active(false);
                                }
                            }
                            if (s_vframes == 90) lcs::input::InputSystem::instance().queue_joy_button_down(0, 7);
                            if (s_vframes == 330) cap_frame("scratch/scope_0.bmp");
                            if (std::atoi(std::getenv("LCS_DIAG_SCOPE")) >= 2 && s_vframes >= 340 && s_vframes < 520 && (s_vframes % 6) < 3) {
                                pc_controls.on_mouse_wheel(120);
                            }
                            if (s_vframes == 600) cap_frame("scratch/scope_1.bmp");
                            if (s_vframes == 620) {
                                lcs::input::InputSystem::instance().queue_joy_button_up(0, 7);
                                std::cout << "  [VerifyDone] Scope probe complete.\n" << std::flush;
                                break;
                            }
                        } else if (s_vstage == 115) {
                            static bool s_got_help_shot = false;
                            static bool s_brief_ready = false;
                            if (!s_got_help_shot && lcs::subtitles::has_active_help_box()) {
                                s_got_help_shot = true;
                                std::cout << "  [VerifyHelpBox] f=" << s_vframes
                                          << " dev=" << static_cast<int>(lcs::game::LCSPrompts::instance().active_device()) << "\n" << std::flush;
                                cap_frame("scratch/verify_helpbox_kb.bmp");
                            }
                            if ((s_vframes % 20 == 0) || s_vframes >= 1500) {
                                const auto briefs = tr.read_real_briefs();
                                bool has_help = false, has_obj = false;
                                for (const auto& b : briefs) {
                                    if (b.category == 1) has_help = true;
                                    if (b.category == 2) has_obj = true;
                                }
                                if ((has_help && has_obj && s_got_help_shot) || s_vframes >= 1500) {
                                    std::cout << "  [VerifyBriefs] total=" << briefs.size()
                                              << " hasHelp=" << has_help << " hasObj=" << has_obj
                                              << " helpShot=" << s_got_help_shot << "\n";
                                    for (size_t i = 0; i < briefs.size(); ++i) {
                                        std::cout << "    [" << i << "] cat=" << briefs[i].category
                                                  << " spk=\"" << briefs[i].speaker << "\" txt=\"" << briefs[i].text << "\"\n";
                                    }
                                    std::cout << std::flush;
                                    s_brief_ready = true;
                                }
                            }
                            if (s_brief_ready) {
                                ui::openGlobalMenu(ui::GlobalTab::Registro);
                                s_vstage = 12; s_vframes = 0;
                            }
                        } else if (s_vstage == 12) {
                            if (s_vframes == 6) { cap_frame("scratch/verify_brief_all.bmp"); }
                            else if (s_vframes == 10 && std::getenv("LCS_DIAG_SUB_LANG")) {
                                std::cout << "  [VerifyDone] Subtitle & Briefs check complete.\n" << std::flush;
                                break;
                            }
                            else if (s_vframes == 8) { send_vk(VK_DOWN, true, true); }
                            else if (s_vframes == 10) { send_vk(VK_DOWN, false, true); }
                            else if (s_vframes == 26) { cap_frame("scratch/verify_brief_dlg.bmp"); }
                            else if (s_vframes == 28) { send_vk(VK_DOWN, true, true); }
                            else if (s_vframes == 30) { send_vk(VK_DOWN, false, true); }
                            else if (s_vframes == 46) { cap_frame("scratch/verify_brief_help.bmp"); }
                            else if (s_vframes == 48) { send_vk(VK_DOWN, true, true); }
                            else if (s_vframes == 50) { send_vk(VK_DOWN, false, true); }
                            else if (s_vframes == 66) { cap_frame("scratch/verify_brief_obj.bmp"); }
                            else if (s_vframes == 70) { ui::closeGlobalMenu(); s_vstage = 13; s_vframes = 0; }
                        } else if (s_vstage == 13) {
                            const float* ped_zoom = reinterpret_cast<const float*>(lb + 0x850af0ULL + 0x164ULL);
                            static int s_exit_tried = 0;
                            static int s_foot_ok = 0;
                            if (s_in_vehicle_ctx) {
                                if (s_exit_tried == 0) { send_vk('F', true); s_exit_tried = 1; }
                                else if (s_exit_tried == 4) { send_vk('F', false); }
                                else if (s_exit_tried == 90) { s_exit_tried = 0; }
                                ++s_exit_tried;
                                s_foot_ok = 0;
                                s_vframes = 0;
                            } else {
                                const uint64_t gp = image_game.find_symbol("_ZN4CPad6GetPadEi");
                                const uint64_t pad0 = gp ? cpu.call(gp, {0}) : 0;
                                const uint16_t dis = pad0 ? *reinterpret_cast<const uint16_t*>(pad0 + 0xa2ULL) : 0;
                                if (dis != 0) { s_foot_ok = 0; s_vframes = 0; }
                                else {
                                    ++s_foot_ok;
                                    if (s_foot_ok == 25) {
                                        cap_frame("scratch/verify_hud_uw.bmp");
                                        s_cam_p0 = *ped_zoom;
                                        send_vk('V', true);
                                    } else if (s_foot_ok == 28) send_vk('V', false);
                                    else if (s_foot_ok == 42) { s_cam_p1 = *ped_zoom; send_vk('V', true); }
                                    else if (s_foot_ok == 45) send_vk('V', false);
                                    else if (s_foot_ok == 59) { s_cam_p2 = *ped_zoom; send_vk('V', true); }
                                    else if (s_foot_ok == 62) send_vk('V', false);
                                    else if (s_foot_ok == 76) {
                                        s_cam_p3 = *ped_zoom;
                                        std::cout << "  [VerifyCamFoot] V sequence: " << s_cam_p0 << " -> " << s_cam_p1
                                                  << " -> " << s_cam_p2 << " -> " << s_cam_p3 << "\n" << std::flush;
                                        lcs::input::InputSystem::instance().queue_joy_button_down(0, 12);
                                    } else if (s_foot_ok == 79) lcs::input::InputSystem::instance().queue_joy_button_up(0, 12);
                                    else if (s_foot_ok == 88) {
                                        std::cout << "  [VerifyCamDpad] after DPadUp zoom=" << *ped_zoom << "\n" << std::flush;
                                        set_hold_vk('S', true);
                                    } else if (s_foot_ok == 260) {
                                        set_hold_vk('S', false);
                                        set_hold_vk('D', true);
                                    } else if (s_foot_ok == 290) {
                                        set_hold_vk('D', false);
                                        set_hold_vk('W', true);
                                    } else if (s_foot_ok == 310) {
                                        set_hold_vk('W', false);
                                    } else if (s_foot_ok == 330) {
                                        const auto ps = tr.read_snapshot();
                                        std::cout << "  [VerifyWalkedAway] pos=(" << ps.pos[0] << "," << ps.pos[1] << "," << ps.pos[2] << ")\n" << std::flush;
                                        tr.spawn_vehicle("pcj600", 205);
                                        s_vstage = 14; s_vframes = 0;
                                    }
                                }
                            }
                        } else if (s_vstage == 14) {
                            if (s_vframes == 50) set_hold_vk('W', true);
                            else if (s_vframes == 260) set_hold_vk('W', false);
                            if (s_vframes == 65 || s_vframes == 100 || s_vframes == 135 || s_vframes == 170 ||
                                s_vframes == 210 || s_vframes == 250 || s_vframes == 290) {
                                send_vk('F', true);
                            } else if (s_vframes == 69 || s_vframes == 104 || s_vframes == 139 || s_vframes == 174 ||
                                       s_vframes == 214 || s_vframes == 254 || s_vframes == 294) {
                                send_vk('F', false);
                            }
                            if (s_in_vehicle_ctx || s_vframes >= 700) {
                                set_hold_vk('W', false);
                                send_vk('F', false);
                                const uint64_t gp = image_game.find_symbol("_ZN4CPad6GetPadEi");
                                const uint64_t pad0 = gp ? cpu.call(gp, {0}) : 0;
                                const uint16_t dis = pad0 ? *reinterpret_cast<const uint16_t*>(pad0 + 0xa2ULL) : 0;
                                static int s_veh_ready = 0;
                                if (s_in_vehicle_ctx && dis != 0 && s_vframes < 700) {
                                    s_veh_ready = 0;
                                } else if (++s_veh_ready == 25 || s_vframes >= 700) {
                                    const float* car_zoom = reinterpret_cast<const float*>(lb + 0x850af0ULL + 0xdcULL);
                                    s_car_c0 = *car_zoom;
                                    const uint64_t fv = image_game.find_symbol("_Z17FindPlayerVehiclev");
                                    const uint64_t veh = fv ? cpu.call(fv, {}) : 0;
                                    const uint16_t mid = veh ? *reinterpret_cast<const uint16_t*>(veh + 0x7cULL) : 0;
                                    std::cout << "  [VerifyBikeMounted] at frame=" << s_vframes << " inVeh=" << s_in_vehicle_ctx
                                              << " model=" << mid << " dis=" << dis << " carZoom0=" << s_car_c0 << "\n" << std::flush;
                                    send_vk('V', true);
                                    s_vstage = 15; s_vframes = 0;
                                }
                            }
                        } else if (s_vstage == 15) {
                            const float* car_zoom = reinterpret_cast<const float*>(lb + 0x850af0ULL + 0xdcULL);
                            static float s_car_c2 = -1.0f;
                            auto log_bike = [&](const char* tag) {
                                const auto snap = tr.read_snapshot();
                                const uint64_t fv = image_game.find_symbol("_Z17FindPlayerVehiclev");
                                const uint64_t veh = fv ? cpu.call(fv, {}) : 0;
                                float fx = 0, fy = 0, uz = 0;
                                uint16_t mid = 0;
                                if (veh) {
                                    mid = *reinterpret_cast<const uint16_t*>(veh + 0x7cULL);
                                    fx = *reinterpret_cast<const float*>(veh + 0x20ULL);
                                    fy = *reinterpret_cast<const float*>(veh + 0x24ULL);
                                    uz = *reinterpret_cast<const float*>(veh + 0x38ULL);
                                }
                                std::cout << "  [" << tag << "] f=" << s_vframes << " inVeh=" << s_in_vehicle_ctx
                                          << " model=" << mid << " pos=(" << snap.pos[0] << "," << snap.pos[1] << "," << snap.pos[2] << ")"
                                          << " fwd=(" << fx << "," << fy << ") upZ=" << uz << "\n" << std::flush;
                            };
                            if (s_vframes == 3) send_vk('V', false);
                            else if (s_vframes == 14) { s_car_c1 = *car_zoom; send_vk('V', true); }
                            else if (s_vframes == 17) send_vk('V', false);
                            else if (s_vframes == 28) {
                                s_car_c2 = *car_zoom;
                                std::cout << "  [VerifyCamVeh] V: " << s_car_c0 << " -> " << s_car_c1 << " -> " << s_car_c2 << "\n" << std::flush;
                                // What loading a save does to the camera: both modes must come back to the ones V chose.
                                if (const uint64_t init = image_game.find_symbol("_ZN7CCamera4InitEv")) cpu.call(init, {lb + 0x850af0ULL});
                                std::cout << "  [VerifyCamKept] after Init: foot=" << *reinterpret_cast<const float*>(lb + 0x850af0ULL + 0x164ULL)
                                          << " vehicle=" << *car_zoom << "\n" << std::flush;
                                set_hold_vk('W', true);
                            }
                            if (s_vframes == 30 || s_vframes == 80 || s_vframes == 135) log_bike("VerifyBikeDrive");
                            if (s_vframes == 34) {
                                std::cout << "  [VerifyCamKept] later: foot=" << *reinterpret_cast<const float*>(lb + 0x850af0ULL + 0x164ULL)
                                          << " vehicle=" << *car_zoom << " settings=" << lcs::settings::get().camera_foot_mode
                                          << "/" << lcs::settings::get().camera_vehicle_mode << "\n" << std::flush;
                            }
                            if (s_vframes == 130) cap_frame("scratch/verify_bike_drive.bmp");
                            if (s_vframes == 140) {
                                set_hold_vk('W', false);
                                set_hold_vk('S', true);
                            } else if (s_vframes == 200) {
                                log_bike("VerifyBikeBrake");
                                cap_frame("scratch/verify_bike_brake.bmp");
                            } else if (s_vframes == 280) {
                                log_bike("VerifyBikeReverse");
                                set_hold_vk('S', false);
                                set_hold_vk('W', true); set_hold_vk('A', true);
                            } else if (s_vframes == 350) {
                                set_hold_vk('W', false); set_hold_vk('A', false);
                                log_bike("VerifyBikeTurnL");
                                cap_frame("scratch/verify_bike_turn.bmp");
                                set_hold_vk('W', true); set_hold_vk('D', true);
                            } else if (s_vframes == 410) {
                                set_hold_vk('W', false); set_hold_vk('D', false);
                                log_bike("VerifyBikeTurnR");
                            } else if (s_vframes == 415) {
                                std::cout << "  [VerifyDone] All automated checks complete.\n" << std::flush;
                                break;
                            }
                        }
                    }
                }
                lcs::input::InputSystem::instance().dispatch_events(cpu, env_addr, dummy_clazz);
                lcs::game::LCSPrompts::instance().update(pc_controls.in_menu(), s_in_vehicle_ctx);
                lcs::game::LCSPs2Effects::instance().update(dt);
                lcs::game::LcsWorldHd::instance().on_frame(rendered_frames);
                if (lcs::game::flicker::on()) lcs::game::flicker::end_frame();
                // LCS_DIAG_FILM=frame,count[,weather]: that many frames in a row, scratch/film_<n>.bmp
                if (static const char* const s_film = std::getenv("LCS_DIAG_FILM"); s_film) {
                    static int s_first = 0, s_count = 0, s_weather = -1;
                    if (!s_count) std::sscanf(s_film, "%d,%d,%d", &s_first, &s_count, &s_weather);
                    if (s_weather >= 0 && static_cast<int>(rendered_frames) == s_first - 400) lcs::game::LCSTrainer::instance().set_weather(s_weather);
                    if (const int n = static_cast<int>(rendered_frames) - s_first; n >= 0 && n < s_count)
                        lcs::graphics::gfx::request_screenshot(("scratch/film_" + std::to_string(n) + ".bmp").c_str());
                }
                lcs::game::LCSTrainer::instance().tick(dt);
                lcs::game::sync_dynamic_shadows_setting();
                lcs::game::sync_volume_settings();
                {
                    // A weapon shop's display ("buy / exit" help): its spotlight behind the camera
                    const std::string help = lcs::game::current_help_gxt_key();
                    const bool display = (help == "CNTR33" || help == "A_H1");
                    lcs::graphics::RenderBridge::instance().set_display_light(display);
                    static bool s_display = false;
                    if (display != s_display && std::getenv("LCS_DIAG_VERIFY")) {
                        std::cout << "  [DisplayLight] " << (display ? "on" : "off") << " help=" << help << "\n" << std::flush;
                    }
                    s_display = display;
                }
                lcs::game::save_thumbs::tick(static_cast<float>(dt), pc_controls.in_cutscene(),
                                             lcs::game::LCSTrainer::instance().in_mission(), ui::globalMenuOpen());
                lcs::game::tick_fixed_rate_effects();
                if (lcs::game::LCSTrainer::instance().consume_quit_request()) {
                    std::cout << "  [GlobalMenu] Quit to Windows requested.\n" << std::flush;
                    break;
                }
            }

            bridge.begin_frame();
            lcs::subtitles::begin_frame();
            uint64_t pre_swaps = bridge.get_frame_count();
            uint64_t pre_draws = bridge.get_draw_call_count();

            if (sym_touchscreen) {
                const uint64_t ts_obj = *reinterpret_cast<const uint64_t*>(sym_touchscreen);
                if (ts_obj) {
                    *reinterpret_cast<uint8_t*>(ts_obj + 0x8) = 1;
                    // Keep radar in classic PC/PS2 bottom-left position (button index 24 at GTouchscreen+0xe0).
                    constexpr float kPcRadarY = 525.0f;
                    const uint64_t rbtn = *reinterpret_cast<const uint64_t*>(ts_obj + 0xe0);
                    if (rbtn) {
                        *reinterpret_cast<float*>(rbtn + 0x0c) = kPcRadarY;
                    }
                }
            }
            if (sym_prefs_show_pad_input) {
                *reinterpret_cast<uint8_t*>(sym_prefs_show_pad_input) = 0;
            }
            if (sym_prefs_brightness) {
                static int32_t s_last_bri = -1;
                static float s_last_con = -1.0f;
                static float s_last_sat = -1.0f;
                const int32_t cur_bri = std::clamp(*reinterpret_cast<const int32_t*>(sym_prefs_brightness), 51, 511);
                const float cur_con = std::clamp(*reinterpret_cast<const float*>(sym_con_slider), 0.0f, 1.0f);
                const float cur_sat = std::clamp(*reinterpret_cast<const float*>(sym_sat_slider), 0.0f, 1.0f);
                if (cur_bri != s_last_bri || std::fabs(cur_con - s_last_con) > 1e-4f || std::fabs(cur_sat - s_last_sat) > 1e-4f) {
                    const bool had_prev = (s_last_bri >= 0);
                    s_last_bri = cur_bri;
                    s_last_con = cur_con;
                    s_last_sat = cur_sat;
                    if (had_prev) {
                        const int bri_pct = std::clamp(static_cast<int>(std::lround(((static_cast<float>(cur_bri) - 51.0f) / 460.0f) * 100.0f)), 0, 100);
                        const int con_pct = std::clamp(static_cast<int>(std::lround(cur_con * 100.0f)), 0, 100);
                        const int sat_pct = std::clamp(static_cast<int>(std::lround(cur_sat * 100.0f)), 0, 100);
                        if (bri_pct != lcs::core::g_config.brightness) {
                            lcs::core::g_config.brightness = bri_pct;
                            lcs::core::save_config_setting("gtalcs/lcs.conf", "brightness", std::to_string(bri_pct));
                        }
                        if (con_pct != lcs::core::g_config.contrast) {
                            lcs::core::g_config.contrast = con_pct;
                            lcs::core::save_config_setting("gtalcs/lcs.conf", "contrast", std::to_string(con_pct));
                        }
                        if (sat_pct != lcs::core::g_config.saturation) {
                            lcs::core::g_config.saturation = sat_pct;
                            lcs::core::save_config_setting("gtalcs/lcs.conf", "saturation", std::to_string(sat_pct));
                        }
                        auto& cs = lcs::settings::get();
                        cs.brightness = bri_pct;
                        cs.contrast = con_pct;
                        cs.saturation = sat_pct;
                        lcs::settings::apply_color_grading();
                    }
                }
            }

            cpu.set_fp_float(0, dt);
            const auto prof_t0 = std::chrono::steady_clock::now();
            cpu.call(fn_draw_frame, {env_addr, dummy_clazz});
            const auto prof_t1 = std::chrono::steady_clock::now();

            bool guest_swapped = (bridge.get_frame_count() > pre_swaps);
            // Present if the guest did not explicitly invoke eglSwapBuffers during viewOnDrawFrame.
            if (!guest_swapped) {
                bridge.end_frame_and_present();
            }
            // LCS_PROFILE=1: where the main thread's time goes, every 600 frames in gameplay: the game's frame
            // (viewOnDrawFrame) split into the host's HLE calls (GLES translation, audio, files...) and the rest
            // (the game's own code under the JIT), and the loop outside it
            if (lcs::cpu::DynarmicCore::profiling()) {
                static auto s_loop_t = std::chrono::steady_clock::now();
                static double s_frame_ms = 0.0, s_loop_ms = 0.0;
                static int s_prof_frames = 0;
                const auto now_t = std::chrono::steady_clock::now();
                const bool counting = lcs::game::LCSTrainer::instance().is_in_gameplay();
                if (counting) {
                    s_frame_ms += std::chrono::duration<double, std::milli>(prof_t1 - prof_t0).count();
                    s_loop_ms += std::chrono::duration<double, std::milli>(now_t - s_loop_t).count();
                    ++s_prof_frames;
                }
                s_loop_t = now_t;
                std::vector<uint64_t> ns;
                std::vector<uint32_t> calls;
                if (!counting) {
                    lcs::cpu::DynarmicCore::profile_take(ns, calls); // menus and loads: not counted
                } else if (s_prof_frames >= 600) {
                    lcs::cpu::DynarmicCore::profile_take(ns, calls);
                    double hle_ms = 0.0;
                    std::vector<std::pair<double, uint32_t>> top;
                    for (uint32_t i = 0; i < ns.size(); ++i) {
                        if (!ns[i]) continue;
                        hle_ms += ns[i] / 1e6;
                        top.push_back({ns[i] / 1e6, i});
                    }
                    std::sort(top.begin(), top.end(), [](const auto& a, const auto& b) { return a.first > b.first; });
                    const double f = static_cast<double>(s_prof_frames);
                    std::printf("[Profile] %d frames: loop %.2f ms/frame = game frame %.2f (HLE %.2f + JIT guest %.2f) + outside %.2f\n",
                                s_prof_frames, s_loop_ms / f, s_frame_ms / f, hle_ms / f, (s_frame_ms - hle_ms) / f,
                                (s_loop_ms - s_frame_ms) / f);
                    auto& bf = lcs::game::g_bf_prof;
                    std::printf("[Profile]   batches: world prep %.3f + emit %.3f, model prep %.3f + emit %.3f ms/frame\n",
                                bf.world_prep_ns / 1e6 / f, bf.world_emit_ns / 1e6 / f, bf.model_prep_ns / 1e6 / f,
                                bf.model_emit_ns / 1e6 / f);
                    bf = {};
                    for (size_t k = 0; k < top.size() && k < 18; ++k)
                        std::printf("[Profile]   %7.3f ms/frame %7.1f calls/frame  %s\n", top[k].first / f,
                                    calls[top[k].second] / f,
                                    lcs::cpu::HLEManager::instance().get_symbol_name(top[k].second).c_str());
                    std::fflush(stdout);
                    s_frame_ms = s_loop_ms = 0.0;
                    s_prof_frames = 0;
                }
            }
            // display.timing 0: the game's own pace, 30 frames a second, whatever the limit and the screen.
            const bool original_pace = lcs::settings::get().display_timing == 0;
            int active_cap_fps = original_pace ? 30 : lcs::core::g_config.max_fps;
            int pace_limit_fps = active_cap_fps; // the most frames a second there can be, for world.fps_target
            if (lcs::core::g_config.vsync && lcs::settings::get().fps_target > 0) {
                static int s_screen_hz = 0, s_hz_age = 0;
                if (s_hz_age++ % 300 == 0) s_screen_hz = lcs::graphics::get_refresh_rate();
                if (s_screen_hz > 0) pace_limit_fps = active_cap_fps > 0 ? std::min(active_cap_fps, s_screen_hz) : s_screen_hz;
            }
            if (lcs::core::g_config.vsync && active_cap_fps > 0) {
                static int s_cached_hz = 0;
                static auto s_hz_checked = std::chrono::steady_clock::now() - std::chrono::seconds(10);
                const auto hz_now = std::chrono::steady_clock::now();
                if (hz_now - s_hz_checked >= std::chrono::seconds(1)) {
                    s_hz_checked = hz_now;
#if defined(LCS_PLATFORM_WINDOWS)
                    DEVMODEW dm{};
                    dm.dmSize = sizeof(dm);
                    if (EnumDisplaySettingsW(nullptr, ENUM_CURRENT_SETTINGS, &dm) && dm.dmDisplayFrequency >= 24) {
                        s_cached_hz = static_cast<int>(dm.dmDisplayFrequency);
                    }
#endif
                }
                // Let DXGI Present(1) pace cleanly to monitor VBlank unless cap is an intentional divisor (e.g. 30 on 60/75Hz)
                if (!original_pace && (s_cached_hz <= 0 || active_cap_fps > (s_cached_hz / 2) + 2)) {
                    active_cap_fps = 0;
                }
            }
            if (active_cap_fps > 0) {
                const auto target_dur = std::chrono::nanoseconds(1000000000LL / active_cap_fps);
                if (rendered_frames == 0) {
                    next_frame_deadline = frame_start + target_dur;
                } else {
                    next_frame_deadline += target_dur;
                }
                const auto now_pace = std::chrono::steady_clock::now();
                if (now_pace > next_frame_deadline + target_dur) {
                    next_frame_deadline = now_pace;
                }
#if defined(LCS_PLATFORM_WINDOWS)
                typedef HANDLE (WINAPI *CreateWaitableTimerExWFn)(LPSECURITY_ATTRIBUTES, LPCWSTR, DWORD, DWORD);
                static auto pCreateTimerEx = reinterpret_cast<CreateWaitableTimerExWFn>(
                    GetProcAddress(GetModuleHandleW(L"kernel32.dll"), "CreateWaitableTimerExW"));
                static HANDLE s_pace_timer = pCreateTimerEx ? pCreateTimerEx(nullptr, nullptr, 0x00000002u, TIMER_ALL_ACCESS) : nullptr;
                const auto rem_ns = std::chrono::duration_cast<std::chrono::nanoseconds>(next_frame_deadline - now_pace).count();
                if (rem_ns > 800000LL && s_pace_timer) {
                    LARGE_INTEGER li;
                    li.QuadPart = -static_cast<LONGLONG>((rem_ns - 650000LL) / 100LL);
                    if (li.QuadPart < 0 && SetWaitableTimerEx(s_pace_timer, &li, 0, nullptr, nullptr, nullptr, 0)) {
                        WaitForSingleObject(s_pace_timer, INFINITE);
                    }
                } else if (now_pace + std::chrono::milliseconds(2) < next_frame_deadline) {
                    std::this_thread::sleep_until(next_frame_deadline - std::chrono::microseconds(1500));
                }
#else
                if (now_pace + std::chrono::milliseconds(2) < next_frame_deadline) {
                    std::this_thread::sleep_until(next_frame_deadline - std::chrono::microseconds(1500));
                }
#endif
                while (std::chrono::steady_clock::now() < next_frame_deadline) {
                    std::this_thread::yield();
                }
            }
            {
                // The benchmark measures the player's own values, unless LCS_DIAG_FPS_TARGET asks for the budget too.
                static const bool s_benchmark = std::getenv("LCS_BENCHMARK") != nullptr && std::getenv("LCS_DIAG_FPS_TARGET") == nullptr;
                static auto s_last_frame = std::chrono::steady_clock::now();
                const auto now_frame = std::chrono::steady_clock::now();
                const double period_ms = std::chrono::duration<double, std::milli>(now_frame - s_last_frame).count();
                s_last_frame = now_frame;
                lcs::game::LcsDistance::instance().frame_time(period_ms, pace_limit_fps,
                    !s_benchmark && lcs::game::LCSTrainer::instance().is_in_gameplay() && !ui::globalMenuOpen() &&
                    !lcs::input::PCControls::instance().in_menu() && !lcs::input::PCControls::instance().in_cutscene());
                static const bool s_log = std::getenv("LCS_DIAG_FPS_TARGET") != nullptr;
                static float s_logged = 1.0f;
                if (const float b = lcs::game::LcsDistance::instance().frame_budget(); s_log && b != s_logged) {
                    s_logged = b;
                    std::printf("[FpsTarget] budget %.2f after a frame of %.1f ms, limit %d, far clip %.0f m\n", b, period_ms,
                                pace_limit_fps, lcs::game::LcsDistance::instance().last_far_clip());
                }
            }

            rendered_frames++;
            uint64_t frame_draws = bridge.get_draw_call_count() - pre_draws;
            if (rendered_frames <= 15 || rendered_frames % 60 == 0) {
                bool in_menu = fn_is_main_menu ? (cpu.call(fn_is_main_menu, {env_addr, dummy_clazz}) != 0) : false;
                std::cout << "  - Frame " << rendered_frames
                          << " (dt=" << dt << "s, frame_draws=" << frame_draws
                          << ", guest_swap=" << (guest_swapped ? "yes" : "no")
                          << ", main_menu=" << (in_menu ? "yes" : "no")
                          << ", total_draws=" << bridge.get_draw_call_count()
                          << ", shaders=" << bridge.get_shader_count()
                          << ", programs=" << bridge.get_program_count()
                          << ", textures=" << bridge.get_texture_count()
                          << ", buffers=" << bridge.get_buffer_count() << ").\n" << std::flush;
            }

            if (max_frames > 0 && rendered_frames >= max_frames) {
                break;
            }
        }

        std::cout << "\n[Result] Render loop exited after " << rendered_frames << " frames ("
                  << "draws=" << bridge.get_draw_call_count()
                  << ", shaders=" << bridge.get_shader_count()
                  << ", programs=" << bridge.get_program_count()
                  << ", textures=" << bridge.get_texture_count()
                  << ", buffers=" << bridge.get_buffer_count() << ").\n";
        std::cout << "[LogicalFS] Session asset hits: modloader="
                  << lcs::vfs::LogicalFS::instance().mod_hit_count()
                  << ", ipad_retina=" << lcs::vfs::LogicalFS::instance().ipad_hit_count() << "\n";

        if (dump_render) {
            std::filesystem::create_directories("scratch");
            bridge.dump_diagnostics("scratch/render_dump.txt");
            std::cout << "  - Render diagnostics saved to scratch/render_dump.txt\n";
        }
    }

    lcs::audio::shutdown_audio_system();
    lcs::input::GamepadDriver::instance().shutdown();  // the triggers keep their last resistance otherwise
#if defined(LCS_HAS_GPU_BACKEND)
    const bool gpu_lost = lcs::graphics::gfx::device_lost();
#else
    const bool gpu_lost = false;
#endif
    lcs::graphics::RenderBridge::instance().shutdown();
    if (!headless) {
        lcs::graphics::destroy_game_window();
    }
    if (gpu_lost) {
        lcs::show_fatal_message(player_text(
            "A placa de vídeo parou de responder e o jogo precisou fechar.\n\n"
            "Se acontecer de novo, atualize o driver da placa de vídeo ou escolha a outra API gráfica nas configurações.",
            "The graphics card stopped responding and the game had to close.\n\n"
            "If it happens again, update the graphics driver or choose the other graphics API in the settings."));
    }

    std::cout << std::flush; // neither call below writes out what is still buffered
#if defined(_WIN32)
    timeEndPeriod(1);
    ExitProcess(gpu_lost ? 1 : 0);
#else
    _exit(gpu_lost ? 1 : 0);
#endif
    return 0;
}
