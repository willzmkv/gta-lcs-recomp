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
#include "game/pose_blend.h"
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

using execution::Basis;
using gore::Vec;
template <class T> T& at(uint64_t address) { return *reinterpret_cast<T*>(address); }

constexpr int kBack = 0x36, kLeft = 0x37, kRight = 0x38; // AssocGroupId
constexpr float kRun = 2.0f;                             // CPlayerPed's move speed: 1 walks, 2 runs

lcs::cpu::DynarmicCore* g_cpu = nullptr;
uint64_t g_get_pad = 0, g_left_right = 0, g_up_down = 0, g_time_step = 0;
uint64_t g_association = 0, g_of_group = 0, g_add = 0; // RslAnimBlendElementGroupGetAssociation, CAnimManager's
uint64_t g_state = 0, g_screen = 0, g_polygon = 0, g_height = 0, g_hud = 0, g_hud_on = 0;
uint64_t g_teleport = 0; // CPed::Teleport
uint64_t g_node = 0, g_find_key = 0; // CAnimBlendNode::Update, FindKeyFrame
uint64_t g_fire = 0, g_player = 0; // CWeapon::Fire, FindPlayerPed
uint64_t g_real_move = 0, g_anim_groups = 0, g_render = 0;

struct Walk {
    float right = 0, forward = 0; // where to, of length 1
    float speed = 0;
    int group = 0; // 0: the weapon's own, forward
    float turn = 0; // of the legs, from the group's own way to where he goes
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

// The aiming clip of a pistol moves the arm alone; those of a two-handed weapon, the reload too, hold the whole body, legs and
// place as well. While he walks their nodes for the root, the pelvis and the legs have no keys, as the pistol's have none, and
// get them back.
constexpr int kLegs[] = {0, 1, 16, 17, 18, 19, 20, 21, 22, 23};
struct Turn { float x = 0, y = 0, z = 0, w = 1; };
struct Held { uint64_t clip = 0, nodes = 0, keys[std::size(kLegs)] = {}; };
std::vector<Held> g_held;
struct { Turn pelvis; float part = 0; } g_aimed; // where those clips have the pelvis in the ped's space, and how much they count

template <class F> void aiming_clips(uint64_t ped, F&& f) {
    const uint64_t clump = at<uint64_t>(ped + 0x70), data = clump ? at<uint64_t>(clump + 0x30) : 0;
    for (uint64_t a = data ? at<uint64_t>(data) : 0; a; a = at<uint64_t>(a))
        if (const int id = at<int16_t>(a + 0x44); (at<uint16_t>(a + 0x10) & 0x10) && id >= 0xc9 && id <= 0xcb && at<int32_t>(a + 0x20) == 24) f(a);
}
Turn times(const Turn& a, const Turn& b) {
    return {a.w * b.x + a.x * b.w + a.y * b.z - a.z * b.y, a.w * b.y - a.x * b.z + a.y * b.w + a.z * b.x,
            a.w * b.z + a.x * b.y - a.y * b.x + a.z * b.w, a.w * b.w - a.x * b.x - a.y * b.y - a.z * b.z};
}
Turn unit(const Turn& q) {
    const float length = std::sqrt(q.x * q.x + q.y * q.y + q.z * q.z + q.w * q.w);
    return length < 0.01f ? Turn{} : Turn{q.x / length, q.y / length, q.z / length, q.w / length};
}
// What a node without its keys would have at this time of its clip.
Turn turn_at(uint64_t node, uint64_t keys, float time) {
    alignas(16) float place[4] = {};
    alignas(16) Turn q{0, 0, 0, 0};
    if (!keys) return {};
    at<uint64_t>(node + 0x20) = keys;
    g_cpu->call_nested_f(g_find_key, {node}, {time});
    g_cpu->call_nested_f(g_node, {node, reinterpret_cast<uint64_t>(place), reinterpret_cast<uint64_t>(&q)}, {1.0f});
    at<uint64_t>(node + 0x20) = 0;
    return unit(q);
}
bool free_legs(uint64_t ped) { // once a frame; true: a clip has let go of them now
    bool any = false;
    std::vector<Held> live;
    Turn sum{0, 0, 0, 0};
    float part = 0;
    aiming_clips(ped, [&](uint64_t a) {
        Held h{at<uint64_t>(a + 0x30), at<uint64_t>(a + 0x28)};
        bool fresh = false;
        for (size_t i = 0; i < std::size(kLegs); ++i)
            fresh |= (h.keys[i] = std::exchange(at<uint64_t>(h.nodes + kLegs[i] * 0x30 + 0x20), 0)) != 0;
        if (!fresh) {
            const auto was = std::find_if(g_held.begin(), g_held.end(), [&](const Held& o) { return o.nodes == h.nodes && o.clip == h.clip; });
            if (was == g_held.end()) return; // a pistol's
            h = *was;
        }
        any |= fresh;
        live.push_back(h);
        if (!h.keys[0]) return;
        float& weight = at<float>(a + 0x18); // the game multiplies by it
        float& step = at<float>(a + 0x14); // and goes on by it
        const float w = std::exchange(weight, 1.0f), by = std::exchange(step, 0.0f), time = at<float>(a + 0x3c);
        const Turn root = turn_at(h.nodes, h.keys[0], time), pelvis = times(root, turn_at(h.nodes + 0x30, h.keys[1], time));
        weight = w, step = by;
        const float way = sum.x * pelvis.x + sum.y * pelvis.y + sum.z * pelvis.z + sum.w * pelvis.w < 0 ? -w : w;
        sum = {sum.x + way * pelvis.x, sum.y + way * pelvis.y, sum.z + way * pelvis.z, sum.w + way * pelvis.w};
        part += w;
    });
    g_held = std::move(live);
    g_aimed = {unit(sum), std::min(part, 1.0f)};
    return any;
}
void hold_legs(uint64_t ped) {
    g_aimed = {};
    if (g_held.empty()) return;
    aiming_clips(ped, [&](uint64_t a) { // only what is still there: the game frees them
        for (const Held& h : g_held) {
            if (h.nodes != at<uint64_t>(a + 0x28) || h.clip != at<uint64_t>(a + 0x30)) continue;
            for (size_t i = 0; i < std::size(kLegs); ++i) {
                const uint64_t node = h.nodes + kLegs[i] * 0x30;
                if (at<uint64_t>(node + 0x20) || !h.keys[i]) continue;
                at<uint64_t>(node + 0x20) = h.keys[i];
                g_cpu->call_nested_f(g_find_key, {node}, {at<float>(a + 0x3c)}); // the clip went on without them
            }
        }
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
    constexpr float kHalf = 7.5f, kTall = 14.0f, kTop = -10.0f, kEdge = 1.25f; // the outline is as thick on every side
    const float side = std::hypot(kHalf, kTall);
    arrow(kHalf + kEdge * (side + kHalf) / kTall, kTop - kEdge, kTop + kTall + kEdge * side / kHalf, 0xb0000000u);
    arrow(kHalf, kTop, kTop + kTall, 0xf0000000u | green << 8 | red);
    state(10, 0), state(6, 1), state(4, 1);
}

} // namespace

namespace aim_walk {

bool walking() { return g_walk.speed > 0; }

void frame(uint64_t ped, bool aiming) {
    const uint32_t doing = at<uint32_t>(ped + 0x3dc);
    const int weapon = at<int32_t>(ped + 0x6a8 + at<uint8_t>(ped + 0x7cc) * 0x1cULL);
    const bool heavy = weapon >= 30 && weapon <= 33; // rocket launcher, flamethrower, M60, minigun: he stands still
    const bool can = aiming && g_cpu && lcs::settings::get().aim_walk && !heavy && !(at<uint64_t>(ped + 0x1c0) >> 36 & 1) && // not crouched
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
    const float ahead = g_walk.group == 0 ? 0 : g_walk.group == kBack ? pose_blend::kPi : g_walk.group == kLeft ? pose_blend::kPi / 2 : -pose_blend::kPi / 2;
    const float turn = std::remainder(std::atan2(-g_walk.right, g_walk.forward) - ahead, 2 * pose_blend::kPi);
    if (g_walk.speed == 0 || group != g_walk.group) g_walk.turn = turn; // the fade takes it there
    else g_walk.turn += (turn - g_walk.turn) * std::min(1.0f, at<float>(g_time_step) * 0.15f);
    const float step = std::clamp(at<float>(g_time_step), 0.0f, 3.0f) * 0.07f; // as the game's own walk
    const bool freed = free_legs(ped);
    if (g_walk.speed == 0 || group != g_walk.group || freed) fade_player_pose();
    if (g_walk.speed == 0) g_walk.speed = std::clamp(at<float>(ped + 0xc28), 0.0f, kRun); // on the move already
    g_walk.speed += std::clamp(want - g_walk.speed, -step, step);
}

void move(uint64_t ped) {
    if (!walking()) return;
    float &x = at<float>(ped + 0x5c0), &y = at<float>(ped + 0x5c4);
    const float way = std::hypot(x, y), heading = at<float>(ped + 0x5c8), s = std::sin(heading), c = std::cos(heading);
    x = way * (-s * g_walk.forward + c * g_walk.right);
    y = way * (c * g_walk.forward + s * g_walk.right);
}

// Aiming a two-handed weapon the game stands him sideways, 64 degrees round. On the move that is a man in profile on legs that
// run ahead: the trunk stays with the run, nearly square to the aim, the arms and the head keep the turn of the aiming clip, and
// the left hand its hold of the weapon. The legs turn to the way he walks, the hips half as much. A pistol's arm stays as it is.
void pose_walk(float* m, const gore::Skeleton& s, float heading, const float* place) {
    using namespace pose_blend;
    const int pelvis = s.index(1), spine = s.index(2), chest = s.index(3), hand = s.index(24);
    if (!walking() || pelvis < 0 || spine < 0 || chest < 0 || hand < 0) return;
    constexpr float kAside = 0.45f; // of the chest, at most
    const Vec up{0, 0, 1}, origin{place[0], place[1], place[2]};
    std::array<float, gore::kMaxBones * 16> old;
    std::copy(m, m + s.count * 16, old.begin());
    const auto was = [&](int i) { return basis_at(old.data() + i * 16); };
    const auto stood = [&](int i) { return place_at(old.data() + i * 16); };
    const float part = g_aimed.part, sn = std::sin(heading), cs = std::cos(heading);
    Vec axis = up;
    float angle = 0;
    if (part > 0) {
        const Turn& q = g_aimed.pelvis;
        const Basis clip = execution::basis_of({q.x, q.y, q.z, q.w}), own{{cs, sn, 0}, {-sn, cs, 0}, up};
        angle = turn_between(was(pelvis), execution::times(clip, own), axis) * part;
    }
    const auto aimed = [&](Vec v) { return gore::turned(v, axis, angle); };
    const float square = heading + kPi, before = std::remainder(facing(old.data() + chest * 16) - square, 2 * kPi);
    const Vec side = aimed(was(chest).at);
    const float after = std::clamp(std::remainder(std::atan2(side.y, side.x) - square, 2 * kPi), -kAside, kAside);
    // To the sides the clips lean over and, without the aiming clip's hips, turn a little too far or too short.
    const float legs = g_walk.turn - part * (g_walk.group == kLeft ? 0.35f : g_walk.group == kRight ? 0.15f : 0.0f), hips = legs * 0.6f, back = (after - before) * part;
    // The spine half way between the hips and the chest, wherever the clips had it: neither joint takes all of the turn.
    const auto yaw = [&](int i) { return facing(old.data() + i * 16); };
    const float low = yaw(pelvis) + hips, over = std::remainder(yaw(chest) + back - low, 2 * kPi);
    const float middle = std::remainder(low + over / 2 - yaw(spine), 2 * kPi);
    const auto under = [&](int i, int tag) { const int root = s.index(tag); return root >= 0 && s.under(i, root); };
    for (int i = 0; i < s.count; ++i) {
        const int parent = s.parent[i], tag = s.id[i];
        Basis b = was(i);
        Vec p = i ? place_at(m + parent * 16) + basis_at(m + parent * 16).out(was(parent).in(stood(i) - stood(parent))) : Vec{};
        if (i == 0 || i == pelvis) p = origin + gore::turned(stood(i) - origin, up, hips), b = turned(b, up, hips);
        else if (under(i, 41) || under(i, 51)) { // they hang from the spine in this game
            if (tag == 41 || tag == 51) p = place_at(m + pelvis * 16) + gore::turned(stood(i) - stood(pelvis), up, hips);
            b = turned(b, up, legs);
        } else if (under(i, 5) || under(i, 22) || under(i, 32)) b = turned(b, axis, angle);
        else {
            b = turned(b, up, i == spine ? middle : back);
            const Vec across{cs, sn, 0}, along = b.right, straight = gore::unit(along - across * (gore::dot(along, across) * 0.75f), along);
            b = {execution::turn_onto(b.right, along, straight), execution::turn_onto(b.up, along, straight), execution::turn_onto(b.at, along, straight)};
        }
        put(m + i * 16, b, p);
    }
    const int shoulder = s.index(32), elbow = s.index(33), left = s.index(34);
    if (part <= 0 || shoulder < 0 || elbow < 0 || left < 0) return;
    const Vec from = place_at(m + shoulder * 16), bend = place_at(m + elbow * 16), to = place_at(m + left * 16);
    const Vec want = place_at(m + hand * 16) + aimed(stood(left) - stood(hand)), goal = to + (want - to) * part;
    const execution::Arm arm = execution::reach(from, bend, to, goal);
    const auto swing = [&](int i, Vec a, Vec b) {
        const Vec x = gore::unit(a, up), y = gore::unit(b, up);
        const Basis now = basis_at(m + i * 16);
        put(m + i * 16, {execution::turn_onto(now.right, x, y), execution::turn_onto(now.up, x, y), execution::turn_onto(now.at, x, y)}, place_at(m + i * 16));
    };
    swing(shoulder, bend - from, arm.elbow - from);
    swing(elbow, to - bend, arm.hand - arm.elbow);
    for (int i = 0; i < s.count; ++i)
        if (i == elbow) put(m + i * 16, basis_at(m + i * 16), arm.elbow);
        else if (s.under(i, left)) put(m + i * 16, basis_at(m + i * 16), place_at(m + i * 16) + arm.hand - to);
    if (std::getenv("LCS_DIAG_CROUCH")) {
        static int s_n = 0;
        if (s_n++ % 40 == 0) std::cout << "[AimWalk] left hand " << gore::length(want - arm.hand) << " m off, chest " << before << " to " << after << ", legs " << legs << "\n";
    }
}

// LCS_DIAG_AIM_HEALTH: somebody stands on the aim line, with less and less health, further and further ([AimHealth],
// scratch/health_<n>.bmp). Goes with LCS_DIAG_CROUCH=weapon:s.
void test_target(uint64_t pool, uint64_t player, uint64_t aimed, float x, float y, float z, float to_x, float to_y, float& pitch) {
    static const bool s_on = std::getenv("LCS_DIAG_AIM_HEALTH") != nullptr;
    static uint64_t s_ped = 0;
    static float s_time = 0;
    static size_t s_shown = 0;
    static constexpr struct { float away, health; } kCases[] = {{6, 1}, {6, 0.6f}, {6, 0.3f}, {6, 0.05f}, {20, 1}, {38, 0.3f}, {90, 1}, {6, 0}};
    if (!s_on || !g_cpu) return;
    for (int i = 0; !s_ped && i < at<int32_t>(pool + 0x10); ++i)
        if (const uint64_t p = at<uint64_t>(pool) + 0xdc0ULL * i; !(at<uint8_t>(at<uint64_t>(pool + 8) + i) & 0x80) && p != player && !at<uint8_t>(p + 0x618) && at<float>(p + 0x5a0) > 0) s_ped = p;
    static const bool s_hits = s_on && !std::strcmp(std::getenv("LCS_DIAG_AIM_HEALTH"), "hits");
    if (s_hits && s_ped) { // always 8 m away and well: what each shot takes from him
        const float full = 1000, left = at<float>(s_ped + 0x5a0);
        if (s_time > 0 && left < full) std::cout << "[AimHealth] hit: " << full - left << ", ducking " << (at<uint64_t>(player + 0x1c0) >> 36 & 1) << ", walking " << walking() << "\n";
        s_time = 1;
        alignas(16) const float to[4] = {x + to_x * 8, y + to_y * 8, z - 0.6f, 1};
        g_cpu->call_nested(g_teleport, {s_ped, reinterpret_cast<uint64_t>(to)});
        pitch = std::atan2(at<float>(s_ped + 0x48) + 0.2f - z, 8.0f);
        at<float>(s_ped + 0x5a0) = full;
        return;
    }
    const auto step = static_cast<size_t>(s_time / 0.45f);
    if (!s_ped || step >= std::size(kCases)) return;
    s_time += at<float>(g_time_step) / 50.0f;
    const auto& c = kCases[step];
    alignas(16) const float to[4] = {x + to_x * c.away, y + to_y * c.away, z - 0.6f, 1};
    g_cpu->call_nested(g_teleport, {s_ped, reinterpret_cast<uint64_t>(to)});
    pitch = std::atan2(at<float>(s_ped + 0x48) + 0.2f - z, c.away); // the street may rise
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
             {&g_teleport, "_ZN4CPed8TeleportE7CVector"}, {&g_find_key, "_ZN14CAnimBlendNode12FindKeyFrameEf"}, {&g_node, "_ZN14CAnimBlendNode6UpdateER7CVectorR11CQuaternionf"},
             {&g_fire, "_ZN7CWeapon4FireEP7CEntityP7CVector"}, {&g_player, "_Z13FindPlayerPedv"},
             {&g_real_move, "_ZN10CPlayerPed15SetRealMoveAnimEv"}, {&g_anim_groups, "_ZN10CPlayerPed17ProcessAnimGroupsEv"},
             {&g_render, "_ZN14CWeaponEffects6RenderEv"}})
        found = (*address = image_game.find_symbol(name)) != 0 && found;
    auto& hle = lcs::cpu::HLEManager::instance();
    const struct { uint64_t slot, original; } hooks[] = {{bias + 0x806440, g_real_move}, {bias + 0x8064b0, g_anim_groups}, {bias + 0x8077a0, g_render}, {bias + 0x806348, g_fire}};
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
        hle.register_function("__lcs_aim_fire", [](const uint64_t* a) -> uint64_t {
            const uint64_t weapon = a[0], ped = a[1], muzzle = a[2];
            static const bool s_log = std::getenv("LCS_DIAG_FIRE") != nullptr;
            if (!s_log || ped != g_cpu->call_nested(g_player, {})) return g_cpu->call_nested(g_fire, {weapon, ped, muzzle});
            const int before = at<int32_t>(weapon + 0xc);
            const uint64_t fired = g_cpu->call_nested(g_fire, {weapon, ped, muzzle});
            std::cout << "[Fire] weapon " << at<int32_t>(weapon) << ", state " << at<uint32_t>(ped + 0x3dc) << ", ducking " << (at<uint64_t>(ped + 0x1c0) >> 36 & 1) << ", walking "
                      << aim_walk::walking() << ", speed " << std::hypot(at<float>(ped + 0x5c0), at<float>(ped + 0x5c4)) * 50 << ", fired " << (fired & 0xff) << ", rounds " << before << " to " << at<int32_t>(weapon + 0xc);
            if (muzzle) std::cout << ", muzzle " << at<float>(muzzle) - at<float>(ped + 0x40) << " " << at<float>(muzzle + 4) - at<float>(ped + 0x44) << " " << at<float>(muzzle + 8) - at<float>(ped + 0x48);
            std::cout << "\n";
            return fired;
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
