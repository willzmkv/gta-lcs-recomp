#include "game/lcs_flicker_probe.h"

#include <array>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <iostream>
#include <mutex>
#include <unordered_map>

namespace lcs::game::flicker {

namespace {

constexpr uint32_t kLongestGap = 120;  // frames; longer is something that really left

struct Piece {
    std::array<float, 3> pos{};
    uint32_t drawn_frame = 0;   // the last frame it was drawn in
    uint32_t seen_frame = 0;    // the last frame somebody asked for it
    uint32_t steady = 0;        // frames drawn in a row before the gap
    uint32_t gap = 0;           // frames in view without being drawn
    double gap_ms = 0.0;        // when the gap started
    float gap_at[2]{};          // where on the screen the gap started
    Fate fate = Fate::Absent;   // why, in the first frame of the gap
    int model = 0;
    uint32_t instance = 0;
    bool is_entity = false;
};

std::mutex g_mutex;
std::unordered_map<uint64_t, Piece> g_pieces;
std::array<float, 104> g_frustum{};
std::array<float, 3> g_offset{};
bool g_has_view = false;
uint32_t g_frame = 1;

double now_ms() {
    return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now().time_since_epoch()).count();
}

// Well inside the view (a tenth away from the edges); `dist` = distance to the camera.
bool in_view(const Piece& p, float& dist, float* at = nullptr) {
    const auto& f = g_frustum;
    const float dx = p.pos[0] + g_offset[0] - f[90], dy = p.pos[1] + g_offset[1] - f[91], dz = p.pos[2] + g_offset[2] - f[92];
    dist = std::sqrt(dx * dx + dy * dy + dz * dz);
    const float z = -f[89] - dx * f[86] - dy * f[87] - dz * f[88];
    if (z < 5.0f || z > f[100] * 0.95f) return false;
    const float ty = z * f[96] * 0.9f;
    const float y = dx * f[82] + dy * f[83] + dz * f[84] + f[85];
    const float x = dx * f[78] + dy * f[79] + dz * f[80] + f[81];
    if (at) { at[0] = x / (ty * f[98]) * 0.9f; at[1] = y / ty * 0.9f; }
    return std::fabs(x) <= ty * f[98] && std::fabs(y) <= ty;
}

const char* name(Fate f) {
    switch (f) {
        case Fate::Drawn: return "drawn";
        case Fate::NoModel: return "no-model";
        case Fate::Pvs: return "pvs";
        case Fate::Skipped: return "skipped";
        case Fate::OutOfView: return "box-out-of-view";
        case Fate::Faded: return "faded";
        case Fate::Overflow: return "overflow";
        case Fate::Hidden: return "hidden";
        case Fate::OffScreen: return "off-screen";
        case Fate::Loading: return "loading";
        case Fate::Absent: return "absent";
    }
    return "?";
}

void mark(uint64_t key, const float* pos, Fate fate, int model, uint32_t instance, bool is_entity, bool moves = false) {
    std::lock_guard<std::mutex> lk(g_mutex);
    auto [it, fresh] = g_pieces.try_emplace(key);
    Piece& p = it->second;
    if (fresh && fate != Fate::Drawn) {
        g_pieces.erase(it);
        return;
    }
    // The same address and model far from where it was: another one, created in its place.
    if (moves && p.gap > 0 && std::hypot(pos[0] - p.pos[0], pos[1] - p.pos[1]) > 20.0f) p.gap = p.steady = 0;
    p.pos = {pos[0], pos[1], pos[2]};
    p.model = model;
    p.instance = instance;
    p.is_entity = is_entity;
    p.seen_frame = g_frame;
    if (fate == Fate::Drawn) {
        p.drawn_frame = g_frame;
    } else if (p.gap == 0) {
        p.fate = fate;
    }
}

} // namespace

bool on() {
    static const bool s_on = std::getenv("LCS_DIAG_FLICKER") != nullptr;
    return s_on;
}

uint32_t frame() {
    std::lock_guard<std::mutex> lk(g_mutex);
    return g_frame;
}

void view(const float* frustum, const float* offset) {
    std::lock_guard<std::mutex> lk(g_mutex);
    for (size_t i = 0; i < g_frustum.size(); ++i) g_frustum[i] = frustum[i];
    if (offset) g_offset = {offset[0], offset[1], offset[2]};
    g_has_view = true;
}

namespace {
// Neighbouring lists name the same building with different instances, and the game swaps a street object for its
// far version: the model and the place tell a piece apart.
uint64_t place_key(uint32_t model, const float* pos) {
    const auto cell = [](float v) { return static_cast<uint64_t>(static_cast<int64_t>(std::lround(v))) & 0x3fffULL; };
    return (static_cast<uint64_t>(model & 0xffffu) << 42) | (cell(pos[0]) << 28) | (cell(pos[1]) << 14) | cell(pos[2]);
}
} // namespace

void world(uint32_t geometry, uint32_t instance, const float* pos, Fate fate) {
    mark(place_key(geometry, pos), pos, fate, static_cast<int>(geometry), instance, false);
}

void entity(int model, const float* pos, Fate fate, int extra, uint64_t mover) {
    // Cars and people pass where another of the same model has just been: their address tells them apart.
    if (mover) return mark((mover * 0x9e3779b97f4a7c15ULL ^ static_cast<uint32_t>(model)) | (3ULL << 62), pos, fate, model,
                           static_cast<uint32_t>(extra), true, true);
    mark(place_key(static_cast<uint32_t>(model), pos) | (1ULL << 63), pos, fate, model, static_cast<uint32_t>(extra), true);
}

void end_frame() {
    std::lock_guard<std::mutex> lk(g_mutex);
    if (g_has_view) {
        static int s_logged = 0;
        static std::array<float, 104> s_last_view{};
        int drawn = 0, lost_world = 0, lost_entities = 0;
        for (auto it = g_pieces.begin(); it != g_pieces.end();) {
            Piece& p = it->second;
            float dist = 0.0f, at[2]{};  // `at` = place on the screen, -1..1
            const bool visible = in_view(p, dist, at);
            if (p.drawn_frame == g_frame) {
                ++drawn;
                if (p.gap > 0 && p.steady >= 3 && visible && s_logged < 4000) {
                    ++s_logged;
                    std::cout << "[Flicker] frame=" << g_frame << ' ' << (p.is_entity ? "entity" : "world")
                              << " model=" << p.model << " inst=" << p.instance << " pos=" << p.pos[0] << ',' << p.pos[1]
                              << ',' << p.pos[2] << " dist=" << dist << " gap=" << p.gap << " ms=" << now_ms() - p.gap_ms
                              << " from=" << p.gap_at[0] << ',' << p.gap_at[1]
                              << " at=" << at[0] << ',' << at[1]
                              << " why=" << name(p.fate) << "\n";
                }
                p.steady = p.gap > 0 ? 1 : p.steady + 1;
                p.gap = 0;
                p.fate = Fate::Absent;
            } else if (!visible || ++p.gap > kLongestGap) {
                it = g_pieces.erase(it);
                continue;
            } else if (p.gap == 1) {
                p.gap_ms = now_ms();
                p.gap_at[0] = at[0];
                p.gap_at[1] = at[1];
                if (p.steady >= 3) ++(p.is_entity ? lost_entities : lost_world);
                if (p.seen_frame != g_frame) p.fate = Fate::Absent;
            }
            ++it;
        }
        if (lost_world + lost_entities >= 20) {
            const auto show = [](const std::array<float, 104>& f) {
                std::cout << " cam=" << f[90] << ',' << f[91] << ',' << f[92] << " forward=" << -f[86] << ',' << -f[87] << ',' << -f[88]
                          << " tan=" << f[96] << " aspect=" << f[98] << " far=" << f[100];
            };
            std::cout << "[FlickerFrame] frame=" << g_frame << " drawn=" << drawn << " lost=" << lost_world << '+' << lost_entities;
            show(g_frustum);
            std::cout << " before:";
            show(s_last_view);
            std::cout << "\n";
        }
        s_last_view = g_frustum;
    }
    ++g_frame;
}

} // namespace lcs::game::flicker
