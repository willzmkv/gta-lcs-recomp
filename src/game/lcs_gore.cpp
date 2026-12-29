// Dismemberment (enhance.dismemberment). The method and the numbers are those of the VCS port's vcs_gore.cpp.
//
// The game kept GTA III's CPed::RemoveBodyPart, called by CPed::InflictDamage: rifles always, other guns 1 in 8 or 16,
// explosions at random. Only the head vanishes; an arm or a leg just bleeds. Here the part that was hit by the killing
// shot, or by a blade, comes off too.
//
// A ped is one skinned model, so a part is taken off by its bones. The body is drawn with the part's bones shrunk into
// the joint; the part is the same ped drawn once more, with every other bone shrunk into that joint and the part's own
// bones moved to where it flies or lies. The bones are copied at each draw, so one array serves both.
#include "game/lcs_gore.h"
#include "game/lcs_crouch.h"

#include "cpu/callbacks.h"
#include "cpu/dynarmic_core.h"
#include "cpu/elf_loader.h"
#include "game/gore_math.h"
#include "game/lcs_execution.h"
#include "graphics/gfx_backend.h"
#include "settings/settings.h"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <iostream>
#include <iterator>
#include <random>
#include <string>
#include <unordered_map>
#include <vector>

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

using namespace gore;

constexpr uint64_t kGotInflictDamageRva = 0x802610ULL;
constexpr uint64_t kGotBulletImpactRva = 0x807778ULL; // CWeapon::DoBulletImpact
constexpr uint64_t kGotRemoveBodyPartRva = 0x8063a8ULL;
constexpr uint64_t kGotEntityRenderRva = 0x802020ULL; // CEntity::Render: a ped's model, without its weapon
constexpr uint64_t kGotPedPoolRva = 0x7f9a38ULL;      // CPools::ms_pPedPool
constexpr uint64_t kGotBloodTextureRva = 0x7fb5e0ULL; // the texture of the game's own pool under a bleeding ped
constexpr uint64_t kPreRenderSlots[] = {0x7ee3c0ULL, 0x7ee4a8ULL, 0x7ee660ULL, 0x7ee748ULL, 0x7eeb38ULL}; // vtables

// CPed
constexpr uint64_t kPosOff = 0x40, kTypeFlagsOff = 0x58, kClumpOff = 0x70, kModelOff = 0x7c;
constexpr uint64_t kPedFlagsOff = 0x1c0;      // 0x200000: no head
constexpr uint64_t kPedFlags2Off = 0x1c8;     // bit 1: a script said no critical hits
constexpr uint64_t kStateOff = 0x3dc;         // 0x36 dying, 0x37 dead
constexpr uint64_t kVehicleOff = 0x610, kInVehicleOff = 0x618, kPedTypeOff = 0x650; // type 0: the player
constexpr uint64_t kPedStride = 0xdc0;

constexpr uint64_t kBloodSpurt = 8; // tParticleType

template <class T> T rd(uint64_t a) { return *reinterpret_cast<const T*>(a); }
Vec vec_at(const float* m) { return {m[0], m[1], m[2]}; }
void put_vec(float* m, Vec v) { m[0] = v.x; m[1] = v.y; m[2] = v.z; }
Vec position(uint64_t entity) { return vec_at(reinterpret_cast<const float*>(entity + kPosOff)); }

lcs::cpu::DynarmicCore* g_cpu = nullptr;
uint64_t g_bias = 0, g_time_ms = 0, g_tree_of = 0, g_entity_render = 0, g_particle = 0, g_shadow = 0;
uint64_t g_find_player = 0;
uint64_t g_ground_thunk = 0;                       // FindGroundZFor3DCoord with its float in w0
uint64_t g_inflict_hooked = 0, g_remove_hooked = 0; // the stubs: the game's function with the hook before it

} // namespace

namespace gore {
uint8_t owner_of(uint64_t ped) {
    const uint64_t var = rd<uint64_t>(g_bias + kGotPedPoolRva);
    const uint64_t pool = var ? rd<uint64_t>(var) : 0;
    if (!pool) return 0;
    const uint64_t entries = rd<uint64_t>(pool), flags = rd<uint64_t>(pool + 8);
    const uint64_t i = (ped - entries) / kPedStride;
    return ped >= entries && i < rd<uint32_t>(pool + 0x10) ? rd<uint8_t>(flags + i) : 0;
}

// RslTAnimTree: +0x04 count, +0x48 the world matrices (16 floats each), +0x58 the nodes.
float* skeleton_of(uint64_t ped, Skeleton& s) {
    const uint64_t clump = rd<uint64_t>(ped + kClumpOff);
    const uint64_t tree = clump ? g_cpu->call_nested(g_tree_of, {clump}) : 0;
    if (!tree || !s.read(rd<const uint8_t*>(tree + 0x58), rd<int32_t>(tree + 4))) return nullptr;
    return rd<float*>(tree + 0x48);
}

void blood(Vec at, Vec direction) {
    alignas(16) const float p[4] = {at.x, at.y, at.z, 0}, d[4] = {direction.x, direction.y, direction.z, 0};
    g_cpu->call_nested_f(g_particle, {kBloodSpurt, reinterpret_cast<uint64_t>(p), reinterpret_cast<uint64_t>(d), 0, 0, 0, 0, 0},
                         {0.0f});
}

// A stain on the ground, as the game's own under a bleeding ped (CPed::ProcessControl, 0x41f854).
void stain(Vec at, float size) {
    const uint64_t var = rd<uint64_t>(g_bias + kGotBloodTextureRva);
    if (!var || !rd<uint64_t>(var)) return;
    alignas(16) const float p[4] = {at.x, at.y, at.z + 1.0f, 0};
    g_cpu->call_nested_f(g_shadow, {1, rd<uint64_t>(var), reinterpret_cast<uint64_t>(p), 255, 255, 0, 0, 30000},
                         {size, 0.0f, 0.0f, -size, 4.0f, 1.0f});
}

void write_stub(uint8_t* stub, uint64_t pre, uint64_t orig) {
    // pre(x0..x5); if it returns 0, the game's function with its own arguments (x0..x5, s0).
    static constexpr uint32_t kStub[17] = {
        0xa9bb7bfdu, // 0x00: stp x29, x30, [sp, #-0x50]!
        0xa90107e0u, // 0x04: stp x0, x1, [sp, #0x10]
        0xa9020fe2u, // 0x08: stp x2, x3, [sp, #0x20]
        0xa90317e4u, // 0x0c: stp x4, x5, [sp, #0x30]
        0x3d8013e0u, // 0x10: str q0, [sp, #0x40]
        0x580001b0u, // 0x14: ldr x16, #0x48 (pre)
        0xd63f0200u, // 0x18: blr x16
        0xb5000100u, // 0x1c: cbnz x0, #0x3c
        0x3dc013e0u, // 0x20: ldr q0, [sp, #0x40]
        0xa94317e4u, // 0x24: ldp x4, x5, [sp, #0x30]
        0xa9420fe2u, // 0x28: ldp x2, x3, [sp, #0x20]
        0xa94107e0u, // 0x2c: ldp x0, x1, [sp, #0x10]
        0xa8c57bfdu, // 0x30: ldp x29, x30, [sp], #0x50
        0x580000f0u, // 0x34: ldr x16, #0x50 (orig)
        0xd61f0200u, // 0x38: br x16
        0xa8c57bfdu, // 0x3c: ldp x29, x30, [sp], #0x50
        0xd65f03c0u, // 0x40: ret
    };
    const uint64_t literals[2] = {pre, orig};
    std::memcpy(stub, kStub, sizeof(kStub));
    std::memcpy(stub + 0x48, literals, sizeof(literals));
}
} // namespace gore

namespace {

// Game thread only from here on.
std::minstd_rand g_random{20051024u}; // the game's own random numbers stay as they are
float roll(float lo, float hi) { return std::uniform_real_distribution<float>(lo, hi)(g_random); }

struct Bone {
    Vec row[4]; // right, up, at, position
};
struct Part {
    int node = 0, root = 0;
    bool shown = false;      // a head hit by a bullet or an explosion bursts: nothing of it is left
    bool stained = false;
    std::vector<Bone> bones; // the part's own, as they were when it came off
    Vec joint, axis;
    Flight flight;
    uint32_t since = 0;
};
struct Hit {
    int weapon = 0, piece = 0;
    uint32_t time = 0;
    bool attacked = false; // `from` is where the attacker was
    Vec from;
};
struct Body {
    uint8_t owner = 0; // the pool's flag byte: another ped in the same place has another
    uint16_t model = 0;
    std::array<uint8_t, 7> hits{}; // of guns, by ePedPieceTypes
    bool fresh = false; // `hit` not looked at since the ped died
    Hit hit;
    std::vector<Part> parts;
    uint32_t spurt = 0;
};
std::unordered_map<uint64_t, Body> g_bodies; // by ped (the pool's places: bounded)
int g_part_draws = 0;

bool on() { return lcs::settings::get().dismemberment != 0; }
uint32_t now() { return rd<uint32_t>(g_time_ms); }
bool is_player(uint64_t ped) { return rd<uint32_t>(ped + kPedTypeOff) == 0; }
bool in_vehicle(uint64_t ped) { return rd<uint8_t>(ped + kInVehicleOff) && rd<uint64_t>(ped + kVehicleOff); }
bool dying(uint64_t ped) {
    const uint32_t state = rd<uint32_t>(ped + kStateOff);
    return state == 0x36u || state == 0x37u;
}

// LCS_DIAG_GORE=weapon:piece,...: one deadly hit after another through CPed::InflictDamage, on people put in front of
// the player; each result goes to the log, with a picture in scratch/.
struct Test {
    std::vector<std::array<int, 3>> cases; // weapon, piece, hits
    int hits = 0;
    size_t next = 0;
    uint64_t ped = 0; // the one under test
    uint8_t owner = 0;
    uint32_t start = 0;
    int draws = 0;
    bool pictured = false;
};
Test g_test;

Body* known(uint64_t ped) {
    const auto it = g_bodies.find(ped);
    if (it == g_bodies.end()) return nullptr;
    if (it->second.owner == owner_of(ped) && it->second.model == rd<uint16_t>(ped + kModelOff)) return &it->second;
    if (!g_test.cases.empty() && !it->second.parts.empty()) std::cout << "[Gore] new ped in the place of one cut: whole\n";
    g_bodies.erase(it);
    return nullptr;
}

Body& body_of(uint64_t ped) {
    if (Body* b = known(ped)) return *b;
    Body& b = g_bodies[ped];
    b.owner = owner_of(ped);
    b.model = rd<uint16_t>(ped + kModelOff);
    return b;
}

// The part's bones as they are now, and its way from there: thrown away from the shot, turning, to lie flat.
void take_off(uint64_t ped, int node, const Hit& hit) {
    const bool blade = is_blade(hit.weapon), blast = !blade && !is_gun(hit.weapon);
    Body& body = body_of(ped);
    for (const Part& p : body.parts)
        if (p.node == node) return;
    Skeleton s;
    const float* m = bone_of(node) >= 0 ? skeleton_of(ped, s) : nullptr;
    const int root = m ? s.index(bone_of(node)) : -1;
    if (root < 0) return;
    const Vec centre = position(ped);
    if (length(vec_at(m + root * 16 + 12) - centre) > 3.0f) { // bones of long ago: it was not drawn lately
        static const bool s_log = std::getenv("LCS_DIAG_GORE") != nullptr;
        if (s_log) std::cout << "[Gore] bones " << length(vec_at(m + root * 16 + 12) - centre) << " m from the ped: kept whole\n";
        return;
    }
    Part p;
    p.node = node;
    p.root = root;
    p.shown = node != kHead || blade;
    p.since = now();
    Vec end;
    for (int i = root; i < s.count; ++i) {
        if (!s.under(i, root)) continue;
        const float* b = m + i * 16;
        p.bones.push_back({{vec_at(b), vec_at(b + 4), vec_at(b + 8), vec_at(b + 12)}});
        end = p.bones.back().row[3];
    }
    p.joint = p.bones.front().row[3];
    if (node == kHead) end = p.joint + Vec{0, 0, 0.2f}; // one bone: its joint is the neck
    Flight& f = p.flight;
    f.middle = (p.joint + end) * 0.5f;
    const float turn = roll(0.0f, 6.2832f);
    Vec away{std::cos(turn), std::sin(turn), 0.0f};
    if (hit.attacked && !blast) {
        away = centre - hit.from;
        away.z = 0.0f;
        away = unit(away, {0, 1, 0});
    }
    Vec outward = f.middle - centre;
    outward.z = 0.0f;
    const float force = blast ? 2.2f : 1.0f;
    f.velocity = away * (roll(0.5f, 1.3f) * force) + unit(outward, away) * (roll(0.4f, 0.9f) * force);
    f.velocity.z = roll(1.2f, 2.2f) * force;
    const float radius = node == kHead ? 0.10f : node == kArmL || node == kArmR ? 0.05f : 0.08f;
    const float feet = centre.z - 1.0f;
    // turned to lie on its side, once around on the way
    const Vec along = unit(end - p.joint, {0, 0, 1});
    const Vec level = unit({along.x, along.y, 0.0f}, away);
    const Vec bend = p.bones.size() > 1 ? cross(p.bones[1].row[3] - p.joint, end - p.joint) : Vec{};
    lay_down(along, unit(bend, {}), level, p.axis, f.angle);
    float low = 0.0f; // the lowest joint then, from the middle
    for (const Bone& b : p.bones) low = std::min(low, turned(b.row[3] - f.middle, p.axis, f.angle).z);
    f.angle += roll(0, 1) < 0.5f ? -6.2832f : 6.2832f;
    const float rest = radius - low;
    f.floor = feet + rest;
    // shortcut: the ground at the first guess of the landing place, no walls on the way (thrown a metre or two)
    f.landing = flight_seconds(f.velocity.z, f.middle.z - f.floor);
    const Vec lands = f.middle + f.velocity * f.landing;
    alignas(16) uint8_t found[16] = {};
    const uint32_t bits = static_cast<uint32_t>(
        g_cpu->call_nested_f(g_ground_thunk, {reinterpret_cast<uint64_t>(found)}, {lands.x, lands.y, centre.z}));
    float ground = 0.0f;
    std::memcpy(&ground, &bits, sizeof(ground));
    if (found[0] && ground < centre.z && ground > feet - 20.0f) {
        f.floor = ground + rest;
        f.landing = flight_seconds(f.velocity.z, f.middle.z - f.floor);
    }
    const Vec joint = p.joint;
    body.parts.push_back(std::move(p));
    for (int i = 0; i < 12; ++i) blood(joint, {roll(-0.04f, 0.04f), roll(-0.04f, 0.04f), 0.05f});
}

void on_inflict(uint64_t ped, uint64_t attacker, int weapon, int piece) {
    if (!on() || !ped || is_player(ped)) return;
    Body& body = body_of(ped);
    body.hit = {weapon, piece, now(), attacker && attacker != ped, {}};
    if (body.hit.attacked) body.hit.from = position(attacker);
    body.fresh = true;
    if (is_gun(weapon) && piece >= 0 && piece < 7 && body.hits[piece] < 255) ++body.hits[piece];
}

// CWeapon::DoBulletImpact(shooter, victim, from, to, point, ahead): the game does not hurt who is dying or dead, but
// the bullets still count.
void on_impact(uint64_t weapon, uint64_t shooter, uint64_t victim, uint64_t point) {
    if (!victim || !point || (rd<uint32_t>(victim + 0x58) & 0xeu) != 6u || !dying(victim)) return; // a ped
    on_inflict(victim, shooter, rd<int32_t>(weapon), rd<uint8_t>(point + 0x27));
}

bool g_ours = false; // the call below, not the game's

// True: the part stays on.
bool on_remove(uint64_t ped, int node) {
    if (!on() || !ped || is_player(ped) || in_vehicle(ped)) return false; // in a vehicle: the game's own (the head only)
    const Body& body = body_of(ped);
    const Hit hit = body.hit;
    if (!g_ours && is_gun(hit.weapon) && hit.piece >= 0 && hit.piece < 7 && body.hits[hit.piece] < hits_needed(hit.weapon)) return true;
    take_off(ped, node, hit);
    return false;
}

constexpr uint32_t kTestMs = 3500;

void test_step(uint64_t ped) {
    Test& t = g_test;
    const uint32_t time = now();
    const uint64_t player = g_cpu->call_nested(g_find_player, {});
    if (!player) return;
    if (t.ped) {
        const auto& [weapon, piece, hits] = t.cases[t.next];
        if (t.hits < hits && time - t.start > static_cast<uint32_t>(t.hits) * 100u) { // the next bullets, on the dying ped
            uint32_t fake_weapon[8] = {static_cast<uint32_t>(weapon)};
            uint8_t fake_point[0x30] = {};
            fake_point[0x27] = static_cast<uint8_t>(piece);
            on_impact(reinterpret_cast<uint64_t>(fake_weapon), player, t.ped, reinterpret_cast<uint64_t>(fake_point));
            ++t.hits;
        }
        if (time - t.start > kTestMs - 700 && !t.pictured) {
            t.pictured = true;
            lcs::graphics::gfx::request_screenshot(
                ("scratch/gore_" + std::to_string(t.next) + "_" + std::to_string(weapon) + "_" + std::to_string(piece) + ".bmp").c_str());
        }
        if (time - t.start < kTestMs) return;
        const bool same = owner_of(t.ped) == t.owner;
        const Body* body = same ? known(t.ped) : nullptr;
        std::cout << "[Gore] case " << t.next << " weapon " << weapon << " piece " << piece << ": "
                  << (!same ? "gone" : dying(t.ped) ? "dead" : "alive")
                  << (same && (rd<uint64_t>(t.ped + kPedFlagsOff) & 0x200000u) ? " headless" : "") << ", draws "
                  << g_part_draws - t.draws << ", parts";
        if (body)
            for (const Part& p : body->parts) {
                Vec at;
                float angle;
                place(p.flight, 100.0f, at, angle);
                std::cout << " node " << p.node << (p.shown ? " at " : " burst ") << length(at - position(t.ped)) << " m, "
                          << at.z - (position(t.ped).z - 1.0f) << " above its feet;";
            }
        std::cout << "\n" << std::flush;
        t.ped = 0;
        ++t.next;
        return;
    }
    if (t.next >= t.cases.size() || time < t.start + kTestMs + 500 || is_player(ped) || in_vehicle(ped) || dying(ped)) return;
    if (length(position(ped) - position(player)) > 200.0f || rd<uint32_t>(ped + kStateOff) == 0) return;
    const int weapon = t.cases[t.next][0], piece = t.cases[t.next][1];
    t.hits = 1;
    if (const Body* b = known(ped)) {
        if (!b->parts.empty()) std::cout << "[Gore] FAIL: a living ped with a part off\n";
    }
    // in front of the camera, one beside the other
    const Vec forward = vec_at(reinterpret_cast<const float*>(player + 0x20));
    const Vec right = vec_at(reinterpret_cast<const float*>(player + 0x10));
    const Vec old = position(ped);
    const Vec at = position(player) + forward * (2.0f + 2.4f * static_cast<float>(t.next / 2 % 3)) + right * (t.next % 2 ? 2.2f : -2.2f);
    Skeleton s;
    float* m = skeleton_of(ped, s);
    if (!m || length(vec_at(m + 12) - old) > 3.0f) return; // not drawn yet
    for (int i = 0; i < s.count; ++i) put_vec(m + i * 16 + 12, vec_at(m + i * 16 + 12) + at - old);
    put_vec(reinterpret_cast<float*>(ped + kPosOff), at);
    t.ped = ped;
    t.owner = owner_of(ped);
    t.start = time;
    t.draws = g_part_draws;
    t.pictured = false;
    g_cpu->call_nested_f(g_inflict_hooked,
                         {ped, player, static_cast<uint64_t>(weapon), static_cast<uint64_t>(piece), 0}, {1000.0f});
}

void on_pre_render(uint64_t ped) {
    if (!g_test.cases.empty()) test_step(ped);
    pose_crouch(ped);
    const bool executed = execution::pose(ped); // the bones as they are shown, for the blood below
    if (g_bodies.empty()) return;
    Body* body = known(ped);
    if (!body) return;
    if (!on()) {
        g_bodies.erase(ped);
        return;
    }
    const uint32_t time = now();
    if (!dying(ped) && !executed) {
        if (!body->parts.empty() && time - body->parts.front().since > 1000u) g_bodies.erase(ped); // revived: whole again
        return;
    }
    if (body->fresh) {
        body->fresh = false;
        const Hit& hit = body->hit;
        const bool gun = is_gun(hit.weapon);
        const bool enough = gun ? hit.piece >= 0 && hit.piece < 7 && body->hits[hit.piece] >= hits_needed(hit.weapon) : body->parts.empty();
        const int node = enough && time - body->hit.time < 1000u && !(rd<uint32_t>(ped + kPedFlags2Off) & 2u)
                             ? part_killed_at(body->hit.weapon, body->hit.piece, g_random())
                             : 0;
        const bool off = std::any_of(body->parts.begin(), body->parts.end(), [&](const Part& p) { return p.node == node; });
        if (node && !off) {
            g_ours = true;
            g_cpu->call_nested(g_remove_hooked, {ped, static_cast<uint64_t>(node), 0});
            g_ours = false;
        }
        body = known(ped);
    }
    if (!body || body->parts.empty()) return;
    // the stumps bleed for five seconds, less and less
    Skeleton s;
    const float* m = time - body->spurt >= 66u && time - body->parts.back().since < 5000u ? skeleton_of(ped, s) : nullptr;
    if (m) {
        body->spurt = time;
        for (const Part& p : body->parts) {
            const float age = static_cast<float>(time - p.since) * 0.001f;
            if (age > 5.0f || p.root >= s.count || std::fmod(age, 0.8f) > 0.45f) continue;
            const Vec joint = vec_at(m + p.root * 16 + 12), from = vec_at(m + s.parent[p.root] * 16 + 12);
            const Vec out = unit(joint - from, {0, 0, 1}) * (0.06f * (1.0f - age / 6.0f));
            for (int i = 0; i < 3; ++i) blood(joint, out + Vec{roll(-0.012f, 0.012f), roll(-0.012f, 0.012f), roll(0, 0.02f)});
        }
    }
    for (Part& p : body->parts) {
        if (p.stained || static_cast<float>(time - p.since) * 0.001f <= p.flight.landing + 0.3f) continue;
        p.stained = true;
        Vec at;
        float angle;
        place(p.flight, 100.0f, at, angle);
        stain(at, p.shown ? 0.35f : 0.6f);
    }
}

void shrink(float* matrix, Vec into) {
    for (int row = 0; row < 3; ++row) put_vec(matrix + row * 4, {});
    put_vec(matrix + 12, into);
}

void on_render(uint64_t ped) {
    static bool s_inside = false; // the nested draw of a part comes in here too
    if (s_inside) return;
    pose_crouch(ped);
    execution::pose(ped);
    if (g_bodies.empty() || !g_bodies.count(ped) || !on()) return;
    const Body* body = known(ped);
    Skeleton s;
    float* m = body && !body->parts.empty() ? skeleton_of(ped, s) : nullptr;
    if (!m) return;
    const std::vector<float> kept(m, m + s.count * 16);
    for (const Part& p : body->parts) {
        if (!p.shown) continue;
        Vec middle;
        float angle;
        place(p.flight, static_cast<float>(now() - p.since) * 0.001f, middle, angle);
        const auto moved = [&](Vec v) { return turned(v - p.flight.middle, p.axis, angle) + middle; };
        const Vec joint = moved(p.joint);
        size_t n = 0;
        for (int i = 0; i < s.count; ++i) {
            float* b = m + i * 16;
            if (!s.under(i, p.root) || n >= p.bones.size()) {
                shrink(b, joint);
                continue;
            }
            const Bone& bone = p.bones[n++];
            for (int row = 0; row < 3; ++row) put_vec(b + row * 4, turned(bone.row[row], p.axis, angle));
            put_vec(b + 12, moved(bone.row[3]));
        }
        s_inside = true;
        g_cpu->call_nested(g_entity_render, {ped});
        s_inside = false;
        ++g_part_draws;
    }
    std::memcpy(m, kept.data(), kept.size() * sizeof(float));
    for (const Part& p : body->parts) {
        const Vec joint = vec_at(m + p.root * 16 + 12);
        for (int i = p.root; i < s.count; ++i)
            if (s.under(i, p.root)) shrink(m + i * 16, joint);
    }
}

} // namespace

void gore::take_head(uint64_t ped, bool burst) {
    if (!on()) return;
    Hit hit;
    hit.weapon = burst ? 26 : 10; // as a rifle's, as the katana's
    take_off(ped, kHead, hit);
}

void install_gore(const lcs::cpu::ElfImage& image_game, lcs::cpu::DynarmicCore& cpu) {
    g_cpu = &cpu;
    g_bias = image_game.get_load_bias();
    g_time_ms = image_game.find_symbol("_ZN6CTimer22m_snTimeInMillisecondsE");
    g_tree_of = image_game.find_symbol("_Z31GetAnimTreeFromSkinElementGroupP15RslElementGroup");
    g_find_player = image_game.find_symbol("_Z13FindPlayerPedv");
    g_entity_render = image_game.find_symbol("_ZN7CEntity6RenderEv");
    g_particle = image_game.find_symbol("_ZN9CParticle11AddParticleE13tParticleTypeRK7CVectorS3_P7CEntityfiiii");
    g_shadow = image_game.find_symbol("_ZN8CShadows18AddPermanentShadowEhP10RslTextureP7CVectorffffshhhfjf");
    const uint64_t ground = image_game.find_symbol("_ZN6CWorld21FindGroundZFor3DCoordEfffPb");
    const uint64_t inflict = image_game.find_symbol("_ZN4CPed13InflictDamageEPv11eWeaponTypef14ePedPieceTypesh");
    const uint64_t remove = image_game.find_symbol("_ZN4CPed14RemoveBodyPartEia");
    const uint64_t pre_render = image_game.find_symbol("_ZN4CPed9PreRenderEv");
    const uint64_t impact = image_game.find_symbol("_ZN7CWeapon14DoBulletImpactEP7CEntityS1_P7CVectorS3_P9CColPoint9CVector2D");
    if (!g_time_ms || !g_tree_of || !g_find_player || !g_entity_render || !g_particle || !g_shadow || !ground || !inflict ||
        !remove || !pre_render || !impact) {
        std::cerr << "[Gore] Symbols not found: no dismemberment.\n";
        return;
    }
    auto* page = static_cast<uint8_t*>(VirtualAlloc(nullptr, 0x1000, MEM_RESERVE | MEM_COMMIT, PAGE_EXECUTE_READWRITE));
    if (!page) return;
    std::memset(page, 0, 0x1000);

    auto& hle = lcs::cpu::HLEManager::instance();
    // ground(x0, s0..s2) with the float it returns in w0 too: a nested call gives back x0 only.
    static constexpr uint32_t kGroundThunk[6] = {
        0xa9bf7bfdu, // 0x00: stp x29, x30, [sp, #-0x10]!
        0x580000b0u, // 0x04: ldr x16, #0x18
        0xd63f0200u, // 0x08: blr x16
        0x1e260000u, // 0x0c: fmov w0, s0
        0xa8c17bfdu, // 0x10: ldp x29, x30, [sp], #0x10
        0xd65f03c0u, // 0x14: ret
    };
    struct Hook { uint64_t orig, pre; std::vector<uint64_t> slots; };
    const Hook hooks[] = {
        {inflict, hle.register_function("__lcs_gore_inflict", [](const uint64_t* a) -> uint64_t {
             on_inflict(a[0], a[1], static_cast<int>(a[2]), static_cast<int>(a[3])); return 0; }), {kGotInflictDamageRva}},
        {remove, hle.register_function("__lcs_gore_remove", [](const uint64_t* a) -> uint64_t {
             return on_remove(a[0], static_cast<int>(a[1])); }), {kGotRemoveBodyPartRva}},
        {pre_render, hle.register_function("__lcs_gore_prerender", [](const uint64_t* a) -> uint64_t {
             on_pre_render(a[0]); return 0; }), {std::begin(kPreRenderSlots), std::end(kPreRenderSlots)}},
        {g_entity_render, hle.register_function("__lcs_gore_render", [](const uint64_t* a) -> uint64_t {
             on_render(a[0]); return 0; }), {kGotEntityRenderRva}},
        {impact, hle.register_function("__lcs_gore_impact", [](const uint64_t* a) -> uint64_t {
             on_impact(a[0], a[1], a[2], a[5]); return 0; }), {kGotBulletImpactRva}},
    };
    for (const Hook& h : hooks) // all or none
        for (const uint64_t rva : h.slots)
            if (const uint64_t current = rd<uint64_t>(g_bias + rva); current && current != h.orig) {
                std::cerr << "[Gore] Slot 0x" << std::hex << rva << std::dec << " does not match: no dismemberment.\n";
                return;
            }
    for (size_t i = 0; i < std::size(hooks); ++i) {
        uint8_t* stub = page + i * 0x60;
        write_stub(stub, hooks[i].pre, hooks[i].orig);
        const uint64_t target = reinterpret_cast<uint64_t>(stub);
        for (const uint64_t rva : hooks[i].slots) {
            void* slot = reinterpret_cast<void*>(g_bias + rva);
            DWORD prot = 0;
            VirtualProtect(slot, 8, PAGE_EXECUTE_READWRITE, &prot);
            std::memcpy(slot, &target, 8);
            VirtualProtect(slot, 8, prot, &prot);
            cpu.invalidate_cache(g_bias + rva, 8);
        }
    }
    g_inflict_hooked = reinterpret_cast<uint64_t>(page);
    g_remove_hooked = reinterpret_cast<uint64_t>(page + 0x60);
    g_ground_thunk = reinterpret_cast<uint64_t>(page + 0x200);
    std::memcpy(page + 0x200, kGroundThunk, sizeof(kGroundThunk));
    std::memcpy(page + 0x218, &ground, 8);
    cpu.invalidate_cache(reinterpret_cast<uint64_t>(page), 0x1000);

    if (const char* cases = std::getenv("LCS_DIAG_GORE")) {
        int weapon = 0, piece = 0, used = 0;
        while (std::sscanf(cases, "%d:%d%n", &weapon, &piece, &used) == 2) {
            cases += used;
            int hits = 1;
            if (std::sscanf(cases, ":%d%n", &hits, &used) == 1) cases += used;
            g_test.cases.push_back({weapon, piece, hits});
            if (*cases == ',') ++cases;
        }
    }
    std::cout << "  - Dismemberment hooks installed.\n";
}

} // namespace lcs::game
