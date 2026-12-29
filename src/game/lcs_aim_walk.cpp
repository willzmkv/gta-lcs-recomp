// Free aim held the player still: the game's own one is a turret (CPlayerPed::PlayerControlFreeAim). Its data still has Vice
// City's steps to the sides and back, though (the groups "playerback", "playerleft" and "playerright", used by nothing), and
// CPlayerPed::SetRealMoveAnim walks and runs in whatever group the ped is given. So, aiming on foot, the stick picks the
// group and the speed, the body keeps facing the reticle, and the ped goes where the stick points at the clip's own speed.
//
// The health of whoever the reticle is on is a small arrow over the head, green to red: the game's lock-on shows it by its
// colour, free aim did not.
#include "game/lcs_aim_walk.h"

#include "cpu/callbacks.h"
#include "cpu/dynarmic_core.h"
#include "cpu/elf_loader.h"
#include "game/lcs_crouch.h"
#include "game/lcs_execution.h"
#include "game/lcs_free_aim.h"
#include "game/lcs_gore.h"
#include "graphics/gfx_backend.h"
#include "settings/settings.h"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <initializer_list>
#include <iostream>
#include <iterator>
#include <string>
#include <utility>
#include <vector>

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#else
#include "core/win32_compat.h"
#endif

namespace lcs::game {
namespace {

using gore::Vec;
template <class T> T& at(uint64_t address) { return *reinterpret_cast<T*>(address); }

constexpr int kBack = 0x36, kLeft = 0x37, kRight = 0x38; // AssocGroupId
constexpr float kRun = 2.0f;                             // CPlayerPed's move speed: 1 walks, 2 runs

lcs::cpu::DynarmicCore* g_cpu = nullptr;
uint64_t g_get_pad = 0, g_left_right = 0, g_up_down = 0, g_time_step = 0;
uint64_t g_association = 0, g_of_group = 0, g_add = 0; // RslAnimBlendElementGroupGetAssociation, CAnimManager's
uint64_t g_state = 0, g_screen = 0, g_polygon = 0, g_height = 0, g_hud = 0, g_hud_on = 0;
uint64_t g_teleport = 0; // CPed::Teleport
uint64_t g_node = 0; // CAnimBlendNode::Update
uint64_t g_real_move = 0, g_anim_groups = 0, g_render = 0;

struct Walk {
    float right = 0, forward = 0; // where to, of length 1
    float speed = 0;
    int group = 0; // 0: the weapon's own, forward
} g_walk;

// The clips of the ped's group take the place of the others, as CPlayerPed::ProcessAnimGroups does it.
void set_group(uint64_t ped, int group) {
    if (at<int32_t>(ped + 0x370) == group) return;
    const uint64_t clump = at<uint64_t>(ped + 0x70);
    for (uint64_t id = 0; id < 5; ++id)
        if (!g_cpu->call_nested(g_of_group, {static_cast<uint64_t>(group), id})) return; // not in these files
    at<int32_t>(ped + 0x370) = group;
    for (uint64_t id = 0; id < 5; ++id) {
        const uint64_t old = g_cpu->call_nested(g_association, {clump, id});
        if (!old) continue;
        if (const uint64_t now = g_cpu->call_nested(g_add, {clump, static_cast<uint64_t>(group), id})) {
            at<float>(now + 0x38) = at<float>(old + 0x38);
            at<float>(now + 0x18) = at<float>(old + 0x18);
        }
        at<float>(old + 0x38) = -1000.0f;
        at<uint16_t>(old + 0x10) |= 4;
    }
}

// The aiming clip of a pistol moves the arm alone; that of a two-handed weapon holds the whole body, legs and place too.
// While he walks its nodes for the root, the pelvis and the legs have no keys, as the pistol's have none, and get them back.
constexpr int kLegs[] = {0, 1, 16, 17, 18, 19, 20, 21, 22, 23};
struct Held {
    uint64_t clip = 0, nodes = 0, keys[std::size(kLegs)] = {};
    Vec pelvis[3]; // its axes in the ped's space, as the clip has them
};
std::vector<Held> g_held;
template <class F> void aiming_clips(uint64_t ped, F&& f) {
    const uint64_t clump = at<uint64_t>(ped + 0x70), data = clump ? at<uint64_t>(clump + 0x30) : 0;
    for (uint64_t a = data ? at<uint64_t>(data) : 0; a; a = at<uint64_t>(a))
        if (const int id = at<int16_t>(a + 0x44); (at<uint16_t>(a + 0x10) & 0x10) && id >= 0xc9 && id <= 0xcb && at<int32_t>(a + 0x20) == 24) f(a);
}
struct Turn { float x = 0, y = 0, z = 0, w = 1; };
Turn turn_of(uint64_t node) { // what the clip has there now
    alignas(16) float place[4] = {};
    alignas(16) Turn q{0, 0, 0, 0};
    if (at<uint64_t>(node + 0x20)) g_cpu->call_nested_f(g_node, {node, reinterpret_cast<uint64_t>(place), reinterpret_cast<uint64_t>(&q)}, {1.0f});
    const float length = std::sqrt(q.x * q.x + q.y * q.y + q.z * q.z + q.w * q.w);
    return length < 0.01f ? Turn{} : Turn{q.x / length, q.y / length, q.z / length, q.w / length};
}
Vec turned(const Turn& q, const Vec& v) {
    const Vec t{2 * (q.y * v.z - q.z * v.y), 2 * (q.z * v.x - q.x * v.z), 2 * (q.x * v.y - q.y * v.x)};
    return {v.x + q.w * t.x + q.y * t.z - q.z * t.y, v.y + q.w * t.y + q.z * t.x - q.x * t.z, v.z + q.w * t.z + q.x * t.y - q.y * t.x};
}
bool free_legs(uint64_t ped) { // true: a clip has let go of them now
    bool any = false;
    aiming_clips(ped, [&](uint64_t a) {
        Held h{at<uint64_t>(a + 0x30), at<uint64_t>(a + 0x28)};
        bool has = false;
        if (at<uint64_t>(h.nodes + 0x20)) {
            const Turn root = turn_of(h.nodes), pelvis = turn_of(h.nodes + 0x30);
            const Vec axes[3] = {{1, 0, 0}, {0, 1, 0}, {0, 0, 1}};
            for (int i = 0; i < 3; ++i) h.pelvis[i] = turned(root, turned(pelvis, axes[i]));
        }
        for (size_t i = 0; i < std::size(kLegs); ++i) {
            uint64_t& keys = at<uint64_t>(h.nodes + kLegs[i] * 0x30 + 0x20);
            has |= (h.keys[i] = std::exchange(keys, 0)) != 0;
        }
        if (!has) return;
        std::erase_if(g_held, [&](const Held& o) { return o.nodes == h.nodes; });
        g_held.push_back(h);
        any = true;
    });
    return any;
}
void hold_legs(uint64_t ped) {
    if (g_held.empty()) return;
    aiming_clips(ped, [&](uint64_t a) { // only what is still there: the game frees them
        for (const Held& h : g_held)
            if (h.nodes == at<uint64_t>(a + 0x28) && h.clip == at<uint64_t>(a + 0x30))
                for (size_t i = 0; i < std::size(kLegs); ++i)
                    if (uint64_t& keys = at<uint64_t>(h.nodes + kLegs[i] * 0x30 + 0x20); !keys) keys = h.keys[i];
    });
    g_held.clear();
}

void draw_health() {
    const uint64_t ped = LCSFreeAim::instance().aimed_ped();
    if (!ped || !lcs::settings::get().aim_health || !at<uint8_t>(g_hud) || !at<uint8_t>(g_hud_on)) return;
    const float most = at<float>(ped + 0x91c), health = most > 0 ? std::clamp(at<float>(ped + 0x5a0) / most, 0.0f, 1.0f) : 0;
    gore::Skeleton s;
    const float* bones = health > 0 ? gore::skeleton_of(ped, s) : nullptr;
    const int head = bones ? s.index(5) : -1;
    if (head < 0) return;
    alignas(16) const float over[4] = {bones[head * 16 + 12], bones[head * 16 + 13], bones[head * 16 + 14] + 0.42f, 1};
    alignas(16) float screen[4] = {};
    float w = 0, h = 0;
    if (!(g_cpu->call_nested(g_screen, {reinterpret_cast<uint64_t>(over), reinterpret_cast<uint64_t>(screen), reinterpret_cast<uint64_t>(&w),
                                        reinterpret_cast<uint64_t>(&h), 1, 0}) & 1) || screen[2] <= 0) return;
    const auto state = [](uint64_t which, uint64_t value) { g_cpu->call_nested(g_state, {which, value}); };
    state(1, 0), state(6, 0), state(4, 0), state(10, 1), state(8, 5), state(9, 8); // no texture; the rest as CWeaponEffects::Render
    const float unit = static_cast<float>(static_cast<int>(g_cpu->call_nested(g_height, {}))) / 720.0f * std::clamp(w / 80.0f, 0.6f, 1.0f); // smaller far away
    const auto arrow = [&](float wide, float top, float tip, uint32_t colour) {
        alignas(16) const uint32_t rgba[4] = {colour};
        const float x = screen[0], y = screen[1];
        g_cpu->call_nested_f(g_polygon, {reinterpret_cast<uint64_t>(rgba)}, {x - wide * unit, y + top * unit, x + wide * unit, y + top * unit, x, y + tip * unit, x, y + tip * unit});
    };
    const auto red = static_cast<uint32_t>(255 * std::min(1.0f, 2 * (1 - health))), green = static_cast<uint32_t>(255 * std::min(1.0f, 2 * health));
    arrow(11.5f, -9.0f, 9.0f, 0xb0000000u);
    arrow(8.0f, -7.0f, 5.5f, 0xf0000000u | green << 8 | red);
    state(10, 0), state(6, 1), state(4, 1);
}

} // namespace

namespace aim_walk {

bool walking() { return g_walk.speed > 0; }

void frame(uint64_t ped, bool aiming) {
    const uint32_t doing = at<uint32_t>(ped + 0x3dc);
    const bool can = aiming && g_cpu && lcs::settings::get().aim_walk && !(at<uint64_t>(ped + 0x1c0) >> 36 & 1) && // not crouched
                     (doing == 1 || doing == 16 || doing == 22) && !execution::owns(ped);
    const auto stop = [&] {
        if (g_walk.speed > 0) fade_player_pose();
        g_walk = {};
        hold_legs(ped);
    };
    if (!can) return stop();
    const uint64_t pad = g_cpu->call_nested(g_get_pad, {0});
    const auto stick = [&](uint64_t f) { return static_cast<float>(static_cast<int16_t>(g_cpu->call_nested(f, {pad}))) / 128.0f; };
    const float right = stick(g_left_right), forward = -stick(g_up_down), pushed = std::hypot(right, forward);
    const float want = pushed > 0.1f ? std::min(1.0f, pushed) * kRun : 0;
    if (want == 0) return stop();
    const int group = g_walk.group;
    g_walk.right = right / pushed, g_walk.forward = forward / pushed;
    g_walk.group = g_walk.forward > 0.5f ? 0 : g_walk.forward < -0.5f ? kBack : g_walk.right < 0 ? kLeft : kRight;
    const float step = std::clamp(at<float>(g_time_step), 0.0f, 3.0f) * 0.07f; // as the game's own walk
    const bool freed = free_legs(ped);
    if (g_walk.speed == 0 || group != g_walk.group || freed) fade_player_pose();
    g_walk.speed += std::clamp(want - g_walk.speed, -step, step);
}

void move(uint64_t ped) {
    if (!walking()) return;
    float &x = at<float>(ped + 0x5c0), &y = at<float>(ped + 0x5c4);
    const float way = std::hypot(x, y), heading = at<float>(ped + 0x5c8), s = std::sin(heading), c = std::cos(heading);
    x = way * (-s * g_walk.forward + c * g_walk.right);
    y = way * (c * g_walk.forward + s * g_walk.right);
}

// The clip turns him aside by the root, and the arms with it: without that, the weapon would point to the side. The chest gets
// the turn of the clip back, half at each of the two joints of the spine.
void turn_chest(float* m, const gore::Skeleton& s, float heading) {
    const int pelvis = s.index(1), spine = s.index(2), chest = s.index(3);
    if (g_walk.speed <= 0 || g_held.empty() || pelvis < 0 || spine < 0 || chest < 0) return;
    const float sn = std::sin(heading), cs = std::cos(heading);
    const auto world = [&](const Vec& v) { return Vec{cs * v.x - sn * v.y, sn * v.x + cs * v.y, v.z}; };
    float c[3][3] = {}; // from the pelvis as it is to the pelvis of the clip
    for (int row = 0; row < 3; ++row) {
        const Vec to = world(g_held.back().pelvis[row]);
        const float* now = m + pelvis * 16 + row * 4;
        const float t[3] = {to.x, to.y, to.z};
        for (int i = 0; i < 3; ++i)
            for (int j = 0; j < 3; ++j) c[i][j] += t[i] * now[j];
    }
    const Vec axis{c[2][1] - c[1][2], c[0][2] - c[2][0], c[1][0] - c[0][1]};
    const float sine = std::hypot(axis.x, axis.y, axis.z), half = std::atan2(sine, c[0][0] + c[1][1] + c[2][2] - 1) / 2;
    if (sine < 1e-4f) return;
    const Vec k{axis.x / sine, axis.y / sine, axis.z / sine};
    const float sh = std::sin(half), ch = std::cos(half);
    for (const int joint : {spine, chest}) {
        const float at[3] = {m[joint * 16 + 12], m[joint * 16 + 13], m[joint * 16 + 14]};
        for (int i = 0; i < s.count; ++i) {
            if (i != joint && !s.under(i, joint)) continue;
            for (int row = 0; row < 4; ++row) {
                float* p = m + i * 16 + row * 4;
                const float o = row == 3 ? 1.0f : 0.0f;
                const Vec v{p[0] - o * at[0], p[1] - o * at[1], p[2] - o * at[2]};
                const float along = (k.x * v.x + k.y * v.y + k.z * v.z) * (1 - ch);
                p[0] = o * at[0] + v.x * ch + (k.y * v.z - k.z * v.y) * sh + k.x * along;
                p[1] = o * at[1] + v.y * ch + (k.z * v.x - k.x * v.z) * sh + k.y * along;
                p[2] = o * at[2] + v.z * ch + (k.x * v.y - k.y * v.x) * sh + k.z * along;
            }
        }
    }
}

// LCS_DIAG_AIM_HEALTH: somebody stands on the aim line, with less and less health, further and further ([AimHealth],
// scratch/health_<n>.bmp). Goes with LCS_DIAG_CROUCH=weapon:s.
void test_target(uint64_t pool, uint64_t player, uint64_t aimed, float x, float y, float z, float to_x, float to_y) {
    static const bool s_on = std::getenv("LCS_DIAG_AIM_HEALTH") != nullptr;
    static uint64_t s_ped = 0;
    static float s_time = 0;
    static size_t s_shown = 0;
    static constexpr struct { float away, health; } kCases[] = {{6, 1}, {6, 0.6f}, {6, 0.3f}, {6, 0.05f}, {6, 0}, {20, 1}, {38, 0.3f}, {90, 1}};
    if (!s_on || !g_cpu) return;
    for (int i = 0; !s_ped && i < at<int32_t>(pool + 0x10); ++i)
        if (const uint64_t p = at<uint64_t>(pool) + 0xdc0ULL * i; !(at<uint8_t>(at<uint64_t>(pool + 8) + i) & 0x80) && p != player && !at<uint8_t>(p + 0x618) && at<float>(p + 0x5a0) > 0) s_ped = p;
    const auto step = static_cast<size_t>(s_time / 0.45f);
    if (!s_ped || step >= std::size(kCases)) return;
    s_time += at<float>(g_time_step) / 50.0f;
    const auto& c = kCases[step];
    alignas(16) const float to[4] = {x + to_x * c.away, y + to_y * c.away, z - 0.6f, 1};
    g_cpu->call_nested(g_teleport, {s_ped, reinterpret_cast<uint64_t>(to)});
    at<float>(s_ped + 0x5a0) = c.health * at<float>(s_ped + 0x91c);
    if (s_shown > step || s_time < 0.45f * static_cast<float>(step) + 0.3f) return;
    std::cout << "[AimHealth] " << step << ": " << c.away << " m, health " << at<float>(s_ped + 0x5a0) << " of " << at<float>(s_ped + 0x91c) << ", aimed at " << (aimed == s_ped) << "\n" << std::flush;
    lcs::graphics::gfx::request_screenshot(("scratch/health_" + std::to_string(step) + ".bmp").c_str());
    s_shown = step + 1;
}

} // namespace aim_walk

void install_aim_walk(const lcs::cpu::ElfImage& image_game, lcs::cpu::DynarmicCore& cpu) {
    const uint64_t bias = image_game.get_load_bias();
    bool found = true;
    for (const auto& [address, name] : std::initializer_list<std::pair<uint64_t*, const char*>>{
             {&g_get_pad, "_ZN4CPad6GetPadEi"}, {&g_left_right, "_ZN4CPad19GetPedWalkLeftRightEv"}, {&g_up_down, "_ZN4CPad16GetPedWalkUpDownEv"},
             {&g_time_step, "_ZN6CTimer12ms_fTimeStepE"}, {&g_association, "_Z38RslAnimBlendElementGroupGetAssociationP15RslElementGroupj"},
             {&g_of_group, "_ZN12CAnimManager18GetAnimAssociationE12AssocGroupId11AnimationId"},
             {&g_add, "_ZN12CAnimManager12AddAnimationEP15RslElementGroup12AssocGroupId11AnimationId"},
             {&g_state, "_Z17RslRenderStateSet14RslRenderStatePv"}, {&g_screen, "_ZN7CSprite15CalcScreenCoorsERK7CVectorPS0_PfS4_bb"},
             {&g_hud, "_ZN4CHud19m_Wants_To_Draw_HudE"}, {&g_hud_on, "_ZN12CMenuManager14m_PrefsDrawHUDE"},
             {&g_polygon, "_ZN9CSprite2d13Draw2DPolygonEffffffffRK5CRGBA"}, {&g_height, "_ZN7Display15GetScreenHeightEv"},
             {&g_teleport, "_ZN4CPed8TeleportE7CVector"}, {&g_node, "_ZN14CAnimBlendNode6UpdateER7CVectorR11CQuaternionf"},
             {&g_real_move, "_ZN10CPlayerPed15SetRealMoveAnimEv"}, {&g_anim_groups, "_ZN10CPlayerPed17ProcessAnimGroupsEv"},
             {&g_render, "_ZN14CWeaponEffects6RenderEv"}})
        found = (*address = image_game.find_symbol(name)) != 0 && found;
    auto& hle = lcs::cpu::HLEManager::instance();
    const struct { uint64_t slot, original; } hooks[] = {{bias + 0x806440, g_real_move}, {bias + 0x8064b0, g_anim_groups}, {bias + 0x8077a0, g_render}};
    for (const auto& h : hooks) found = found && at<uint64_t>(h.slot) == h.original;
    if (!found) {
        std::cerr << "[AimWalk] Symbols not found: free aim stands still.\n";
        return;
    }
    const uint64_t targets[] = {
        hle.register_function("__lcs_aim_move_anim", [](const uint64_t* a) -> uint64_t {
            const uint64_t ped = a[0];
            if (aim_walk::walking() && at<uint32_t>(ped + 0x650) == 0) at<float>(ped + 0xc28) = g_walk.speed;
            return g_cpu->call_nested(g_real_move, {ped});
        }),
        hle.register_function("__lcs_aim_anim_groups", [](const uint64_t* a) -> uint64_t {
            const uint64_t ped = a[0];
            if (aim_walk::walking() && g_walk.group) return set_group(ped, g_walk.group), 0;
            return g_cpu->call_nested(g_anim_groups, {ped});
        }),
        hle.register_function("__lcs_aim_health", [](const uint64_t*) -> uint64_t {
            g_cpu->call_nested(g_render, {});
            draw_health();
            return 0;
        }),
    };
    for (size_t i = 0; i < std::size(hooks); ++i) {
        DWORD prot = 0;
        VirtualProtect(reinterpret_cast<void*>(hooks[i].slot), 8, PAGE_EXECUTE_READWRITE, &prot);
        std::memcpy(reinterpret_cast<void*>(hooks[i].slot), &targets[i], 8);
        VirtualProtect(reinterpret_cast<void*>(hooks[i].slot), 8, prot, &prot);
        cpu.invalidate_cache(hooks[i].slot, 8);
    }
    g_cpu = &cpu;
}

} // namespace lcs::game
