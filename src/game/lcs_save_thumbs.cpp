#include "game/lcs_save_thumbs.h"

#include "graphics/r_d3d12/d3d12_backend.h"

#include <algorithm>
#include <atomic>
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
float g_timer = 1.5f;
std::mt19937 g_rng{std::random_device{}()};
bool g_enabled = true;

// A frame worth keeping: not a fade (too dark / too bright) and not a flat colour.
bool usable(const std::vector<uint8_t>& rgba) {
    const size_t n = rgba.size() / 4;
    if (n == 0) return false;
    double sum = 0.0, sum2 = 0.0;
    for (size_t i = 0; i < n; i += 7) {
        const double l = 0.299 * rgba[i * 4] + 0.587 * rgba[i * 4 + 1] + 0.114 * rgba[i * 4 + 2];
        sum += l;
        sum2 += l * l;
    }
    const double cnt = static_cast<double>((n + 6) / 7);
    const double mean = sum / cnt, var = sum2 / cnt - mean * mean;
    return mean > 22.0 && mean < 235.0 && var > 120.0;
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

void on_frame(std::vector<uint8_t>&& rgba, uint32_t w, uint32_t h, uint32_t epoch) {
    crop_letterbox(rgba, w, h);
    if (h < w / 4 || !usable(rgba)) return;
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
    (void)image_game;
    (void)cpu;
    if (const char* e = std::getenv("LCS_SAVE_THUMBS"); e && e[0] == '0') {
        g_enabled = false;
        return;
    }
    // The finished game frame, before the port's own overlays (subtitles, menus) are drawn over it.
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
    std::cout << "  - Save pictures: frames of the last mission's cutscenes for the save cards.\n";
}

void tick(float dt, bool in_cutscene, bool in_mission, bool menu_open) {
    if (!g_enabled) return;
    if (in_mission && !g_was_in_mission) ++g_epoch;  // a new mission: its cutscenes make the next picture
    g_was_in_mission = in_mission;
    if (!in_cutscene || menu_open) {
        g_want.store(false, std::memory_order_relaxed);
        g_timer = std::min(g_timer, 1.5f);
        return;
    }
    g_timer -= dt;
    if (g_timer <= 0.0f) {
        g_timer = std::uniform_real_distribution<float>(2.0f, 6.0f)(g_rng);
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
