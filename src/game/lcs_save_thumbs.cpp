#include "game/lcs_save_thumbs.h"

#include "cpu/elf_loader.h"
#include "graphics/r_d3d12/d3d12_backend.h"
#include "graphics/render_bridge.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <mutex>
#include <random>
#include <vector>

#if defined(LCS_PLATFORM_WINDOWS)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#else
#include "core/win32_compat.h"
#endif

namespace lcs::game::save_thumbs {
namespace {

constexpr uint32_t kThumbW = 960, kThumbH = 540;

struct Picture {
    std::vector<uint8_t> rgba;
    uint32_t w = 0, h = 0;
};

std::mutex g_mtx;
Picture g_pick;             // the last mission's picture (or, before any mission, the story's)
uint32_t g_pick_count = 0;  // cutscene frames kept for it so far
uint32_t g_pick_epoch = 0;  // the mission it belongs to
uint32_t g_epoch = 0;       // missions started so far
bool g_was_in_mission = false;
std::atomic<bool> g_want = false;  // a capture is due (set by tick, taken by the pre-overlay hook)
float g_timer = 1.0f;
float g_scene_time = 0.0f;  // seconds the current cinematic scene has been on
float g_cast_time = 0.0f;   // seconds someone has been in the shot without a break
std::mt19937 g_rng{std::random_device{}()};
bool g_enabled = true;

uint64_t g_camera = 0;  // TheCamera (resolved in install)

// A frame worth keeping: not a fade (too dark / too bright), not a flat colour and not washed in one
// colour (the intro's red flash).
bool usable(const std::vector<uint8_t>& rgba) {
    const size_t n = rgba.size() / 4;
    if (n == 0) return false;
    double sum = 0.0, sum2 = 0.0, ch[3] = {0.0, 0.0, 0.0};
    for (size_t i = 0; i < n; i += 7) {
        const double l = 0.299 * rgba[i * 4] + 0.587 * rgba[i * 4 + 1] + 0.114 * rgba[i * 4 + 2];
        sum += l;
        sum2 += l * l;
        for (int c = 0; c < 3; ++c) ch[c] += rgba[i * 4 + c];
    }
    const double cnt = static_cast<double>((n + 6) / 7);
    const double mean = sum / cnt, var = sum2 / cnt - mean * mean;
    const double hi = std::max({ch[0], ch[1], ch[2]}), lo = std::min({ch[0], ch[1], ch[2]});
    return mean > 22.0 && mean < 235.0 && var > 120.0 && hi < lo * 3.0 + cnt;
}

// Cuts the cinema bars off: rows at the top and bottom that are (almost) black all across.
void crop_letterbox(std::vector<uint8_t>& rgba, uint32_t w, uint32_t& h) {
    auto dark_row = [&](uint32_t y) {
        const uint8_t* r = &rgba[static_cast<size_t>(y) * w * 4];
        uint32_t bright = 0;
        for (uint32_t x = 0; x < w; x += 4) bright += (r[x * 4] + r[x * 4 + 1] + r[x * 4 + 2]) > 3 * 20;
        return bright * 4 * 50 < w;  // under 2% of the row lit
    };
    uint32_t top = 0, bottom = h;
    while (top < h / 3 && dark_row(top)) ++top;
    while (bottom > h - h / 3 && dark_row(bottom - 1)) --bottom;
    if (top == 0 && bottom == h) return;
    std::vector<uint8_t> out(rgba.begin() + static_cast<size_t>(top) * w * 4, rgba.begin() + static_cast<size_t>(bottom) * w * 4);
    rgba.swap(out);
    h = bottom - top;
}

bool write_bmp(const std::string& path, const Picture& p);

void on_frame(std::vector<uint8_t>&& rgba, uint32_t w, uint32_t h, uint32_t epoch) {
    crop_letterbox(rgba, w, h);
    if (h < w / 4 || !usable(rgba)) return;
    // LCS_DIAG_THUMBS=1: every kept frame to scratch/thumb_cand_<n>.bmp
    static const bool s_diag = std::getenv("LCS_DIAG_THUMBS") != nullptr;
    if (static int s_n = 0; s_diag && s_n < 40) write_bmp("scratch/thumb_cand_" + std::to_string(s_n++) + ".bmp", Picture{rgba, w, h});
    std::lock_guard<std::mutex> lock(g_mtx);
    if (epoch != g_pick_epoch) {  // the first frame of a new mission's cutscenes
        g_pick_epoch = epoch;
        g_pick_count = 0;
    }
    ++g_pick_count;
    if (std::uniform_int_distribution<uint32_t>(1, g_pick_count)(g_rng) == 1) {
        g_pick.rgba = std::move(rgba);
        g_pick.w = w;
        g_pick.h = h;
    }
}

bool write_bmp(const std::string& path, const Picture& p) {
    const uint32_t row = (p.w * 3 + 3) & ~3u;
    const uint32_t data = row * p.h;
    std::vector<uint8_t> out(54 + data, 0);
    auto put32 = [&](size_t o, uint32_t v) { std::memcpy(&out[o], &v, 4); };
    out[0] = 'B';
    out[1] = 'M';
    put32(2, static_cast<uint32_t>(out.size()));
    put32(10, 54);
    put32(14, 40);
    put32(18, p.w);
    put32(22, p.h);
    out[26] = 1;
    out[28] = 24;
    put32(34, data);
    for (uint32_t y = 0; y < p.h; ++y) {
        const uint8_t* src = &p.rgba[static_cast<size_t>(p.h - 1 - y) * p.w * 4];
        uint8_t* dst = &out[54 + static_cast<size_t>(y) * row];
        for (uint32_t x = 0; x < p.w; ++x) {
            dst[x * 3] = src[x * 4 + 2];
            dst[x * 3 + 1] = src[x * 4 + 1];
            dst[x * 3 + 2] = src[x * 4];
        }
    }
    std::error_code ec;
    std::filesystem::create_directories(std::filesystem::path(path).parent_path(), ec);
    const std::string tmp = path + ".tmp";
    {
        std::ofstream f(tmp, std::ios::binary);
        if (!f) return false;
        f.write(reinterpret_cast<const char*>(out.data()), static_cast<std::streamsize>(out.size()));
        if (!f) return false;
    }
    std::filesystem::rename(tmp, path, ec);
    return !ec;
}

} // namespace

std::string path_for_slot(int slot) {
    return "thumbs/slot_" + std::to_string(slot + 1) + ".bmp";
}

void install(const lcs::cpu::ElfImage& image_game, lcs::cpu::DynarmicCore& cpu) {
    (void)cpu;
    if (const char* e = std::getenv("LCS_SAVE_THUMBS"); e && e[0] == '0') {
        g_enabled = false;
        return;
    }
    g_camera = image_game.find_symbol("TheCamera");
    // The finished game frame, before the port's own overlays (subtitles, menus) are drawn over it.
#if defined(LCS_ENABLE_D3D12)
    lcs::graphics::d3d12::set_d3d12_pre_overlay_hook([] {
        if (!g_want.load(std::memory_order_relaxed)) return;
        const uint32_t epoch = g_epoch;
        if (lcs::graphics::d3d12::capture_d3d12_thumbnail(
                kThumbW, kThumbH, [epoch](std::vector<uint8_t>&& rgba, uint32_t w, uint32_t h) {
                    on_frame(std::move(rgba), w, h, epoch);
                })) {
            g_want.store(false, std::memory_order_relaxed);
        }
    });
#endif
    std::cout << "  - Save pictures: frames of the last mission's cutscenes and scripted scenes for the save cards.\n";
}

void tick(float dt, bool in_cutscene, bool in_mission, bool menu_open) {
    if (!g_enabled || !g_camera) return;
    if (in_mission && !g_was_in_mission) ++g_epoch;  // a new mission: its scenes make the next picture
    g_was_in_mission = in_mission;
    // A cinematic scene: a cutscene, or a mission's scripted scene (the cinema bars on, as when
    // Vincenzo briefs Toni); never the free gameplay.
    const auto* cam = reinterpret_cast<const uint8_t*>(g_camera);
    const bool widescreen = cam[0x85] != 0;  // CCamera::m_WideScreenOn
    const bool scene = in_cutscene || (in_mission && widescreen);
    if (!scene || menu_open) {
        g_want.store(false, std::memory_order_relaxed);
        g_scene_time = 0.0f;
        g_cast_time = 0.0f;
        g_timer = 1.0f;
        return;
    }
    g_scene_time += dt;
    // LCS_DIAG_THUMBS=1: the scene state once a second ([SaveThumbScene])
    const uint32_t chars = lcs::graphics::RenderBridge::instance().characters_in_view();
    static const bool s_diag = std::getenv("LCS_DIAG_THUMBS") != nullptr;
    static float s_next = 0.0f;
    if (g_scene_time < s_next - 1.5f) s_next = 0.0f;  // a new scene
    if (s_diag && g_scene_time >= s_next) {
        s_next = g_scene_time + 1.0f;
        std::cout << "  [SaveThumbScene] t=" << g_scene_time << " cut=" << in_cutscene << " ws=" << widescreen
                  << " fade=" << *reinterpret_cast<const float*>(cam + 0x1984ULL) << " fading=" << int(cam[0x1980])
                  << " chars=" << chars << std::endl;
    }
    // Not while the screen fades (CCamera::GetScreenFadeStatus reads +0x1984: 0 clear, 255 black),
    // not before the bars are in, and only once someone has stood in the shot for 0.6 s (RenderBridge::characters_in_view).
    const float fade = *reinterpret_cast<const float*>(cam + 0x1984ULL);
    const bool fading = cam[0x1980] != 0;
    g_cast_time = chars ? g_cast_time + dt : 0.0f;
    if (fade > 0.0f || fading || g_scene_time < 1.5f || g_cast_time < 0.6f) {
        g_want.store(false, std::memory_order_relaxed);
        return;
    }
    g_timer -= dt;
    if (g_timer <= 0.0f) {
        g_timer = std::uniform_real_distribution<float>(1.0f, 3.0f)(g_rng);
        g_want.store(true, std::memory_order_relaxed);
    }
}

void commit(int slot) {
    if (!g_enabled || slot < 0) return;
    Picture pick;
    {
        std::lock_guard<std::mutex> lock(g_mtx);
        pick = g_pick;
    }
    if (pick.rgba.empty()) return;
    if (!write_bmp(path_for_slot(slot), pick)) {
        std::cerr << "[SaveThumbs] Could not write " << path_for_slot(slot) << "\n";
    }
}

} // namespace lcs::game::save_thumbs
