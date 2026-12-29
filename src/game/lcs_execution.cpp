// Executions: the Ultra Violence mod for San Andreas, played here. Its files are not in the port: the animations, cameras
// and sound tracks are read from the player's own copy, a folder "manhunt" and / or "manhunt2" anywhere in modloader/
// (execution_data.h has the formats; tools/ultra_violence.py puts them there). Without them there are no executions.
//
// The bones of San Andreas and of this game have the same tags and axes, so a pose is the animation's rotations on this
// ped's own bone lengths. It is written over the bones right before the ped is drawn (lcs_gore.cpp). The game itself
// goes on: both peds are kept in place, the pad is off, and at the end the victim dies by CPed::InflictDamage.
#include "game/lcs_execution.h"

#include "audio/openal_bridge.h"
#include "cpu/callbacks.h"
#include "cpu/dynarmic_core.h"
#include "cpu/elf_loader.h"
#include "game/execution_data.h"
#include "game/lcs_gore.h"
#include "game/lcs_trainer.h"
#include "input/input_system.h"
#include "graphics/gfx_backend.h"
#include "settings/settings.h"

#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <memory>
#include <random>

#if defined(LCS_PLATFORM_WINDOWS)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#else
#include "core/win32_compat.h"
#endif

namespace lcs::game::execution {
namespace {

using gore::is_gun;
using gore::Skeleton;

constexpr uint64_t kGotProcessWeaponRva = 0x806478ULL; // CPlayerPed::ProcessPlayerWeapon(CPad*)
constexpr uint64_t kGotPedPoolRva = 0x7f9a38ULL;       // CPools::ms_pPedPool
constexpr uint64_t kGotAudioRva = 0x7f9098ULL;         // DMAudio
constexpr uint64_t kPedStride = 0xdc0;
// CPed
constexpr uint64_t kForwardOff = 0x20, kPosOff = 0x40, kPedFlags2Off = 0x1c8, kStateOff = 0x3dc, kHealthOff = 0x5a0,
                   kArmourOff = 0x5a4, kHeadingOff = 0x5c8, kAimHeadingOff = 0x5cc, kVehicleOff = 0x610, kInVehicleOff = 0x618,
                   kTypeOff = 0x650, kWeaponsOff = 0x6a8, kSlotOff = 0x7cc;
constexpr uint64_t kWeaponStride = 0x1c, kCreatedByOff = 0x1d8, // 2: by a mission
                   kWantedLevelOff = 0x948, kAudioOff = 0x84;
constexpr uint32_t kTypeCop = 6, kTypeCriminal = 20;
constexpr uint64_t kEventGunshot = 4, kEventShotPed = 11, kEventShotCop = 12; // eEventType
constexpr uint64_t kGotReactToGunRva = 0x805e70ULL; // CPed::ReactToPointGun(CEntity*)
// CPad
constexpr uint64_t kPadFireOff = 0x2c, kPadFireBeforeOff = 0x60, kPadDisabledOff = 0xa2;
constexpr uint16_t kPadOurs = 0x40;

template <class T> T& at(uint64_t a) { return *reinterpret_cast<T*>(a); }
Vec position(uint64_t ped) { return {at<float>(ped + kPosOff), at<float>(ped + kPosOff + 4), at<float>(ped + kPosOff + 8)}; }

struct Game { // manhunt or manhunt2
    std::filesystem::path folder;
    Animations animations;
    Ini executions, cameras;
};
Game g_games[2];

// This game's weapons and the mod's own choice of execution for each (GoreMod.ini, VanillaExecutions; weapons.ini).
struct Style {
    int weapon, game;
    const char* name;
};
constexpr Style kStyles[] = {
    {2, 0, "iceaxe"},        {3, 1, "bat"},        {4, 1, "small_bat"},     {5, 1, "shard"},         {6, 0, "bat"},
    {7, 0, "hammer"},        {8, 0, "cleaver"},    {9, 0, "cleaver"},       {10, 1, "katana"},       {11, 0, "chainsaw"},
    {17, 1, "1hfirearm"},    {18, 1, "6shooter"},  {19, 1, "shotgun"},      {20, 1, "shotgun"},      {21, 1, "shotgun"},
    {22, 1, "uzi"},          {23, 1, "uzi"},       {24, 1, "uzi"},          {25, 1, "uzi"},          {26, 1, "assaultrifle"},
    {27, 1, "assaultrifle"}, {28, 1, "2hfirearm"}, {29, 1, "2hfirearm"},
};

lcs::cpu::DynarmicCore* g_cpu = nullptr;
uint64_t g_get_pad = 0, g_get_target = 0, g_wanted = 0, g_is_gang = 0, g_objective = 0, g_move_state = 0, g_weapon_info = 0,
         g_shot_effects = 0, g_register_event = 0, g_reload = 0, g_play_sound = 0,
         g_stop_aiming = 0, g_stop_attack = 0, g_reset_anim = 0;
uint64_t g_bias = 0, g_time_ms = 0, g_find_player = 0, g_inflict = 0, g_set_near = 0, g_line_thunk = 0;
std::minstd_rand g_random{20031120u};

struct Place { // where an animation plays: x right, y forward, z up
    Vec origin;
    Basis axes;
    Vec out(Vec v) const { return origin + axes.out(v); }
};
// A ped and what of its own body an animation needs.
struct Actor {
    uint64_t ped = 0;
    uint8_t owner = 0;
    const Animation* animation = nullptr;
    Place place;                                // its origin: the ped's, a metre over the ground
    Shape shape;
    float end = 0;                              // seconds
    uint32_t start = 0;
    bool loops = false, laid = false;           // laid: on the ground that is really there
    float blend = 0;                            // seconds from the game's own pose into the animation
    bool here() const { return ped && gore::owner_of(ped) == owner; }
};
struct Running {
    bool on = false, killed = false;
    Actor attacker, victim;
    int weapon = 0;
    float length = 0, head_at = -1;
    bool head_bursts = false;
    bool police_saw = false;
    std::vector<Burst> bursts;
    size_t next_burst = 0;
    std::vector<float> shots; // when the gun goes off
    size_t next_shot = 0;
    // where the attacker's hands belong on this victim, now: in the victim's space, 0..1
    Vec hand[2];
    float hold[2]{};
    Vec attacker_end;
    float health = 0, armour = 0;
    uint64_t pad = 0;
    struct Cut {
        float time;
        Shot shot;
    };
    std::vector<Cut> cuts;
};
Running g_run;
bool g_testing = false;        // LCS_DIAG_EXEC
std::vector<Actor> g_corpses; // they stay as the animation left them
std::vector<Actor> g_witnesses; // who stands and watches
uint32_t g_looked = 0;          // when witnesses were last looked for
Animations g_watching;          // mh2watch.ifp
struct {
    uint64_t victim = 0;
    uint32_t since = 0;
} g_behind; // who the player aims at from behind, and since when

uint32_t now() { return at<uint32_t>(g_time_ms); }
float seconds_of(const Actor& a) { return static_cast<float>(now() - a.start) * 0.001f; }
bool dying(uint64_t ped) {
    const uint32_t s = at<uint32_t>(ped + kStateOff);
    return s == 0x36u || s == 0x37u;
}
uint64_t weapon_slot(uint64_t ped) { return ped + kWeaponsOff + static_cast<uint64_t>(at<uint8_t>(ped + kSlotOff) % 10u) * kWeaponStride; }
int weapon_of(uint64_t ped) { return at<int32_t>(weapon_slot(ped)); } // then: state, rounds in the clip (+8), in all (+0xc)

// None without the mod.
const Section* style_of(int weapon, const Game** game) {
    for (const Style& s : kStyles) {
        if (s.weapon != weapon) continue;
        const auto it = g_games[s.game].executions.find(s.name);
        if (it == g_games[s.game].executions.end()) return nullptr;
        *game = &g_games[s.game];
        return &it->second;
    }
    return nullptr;
}

std::string read_file(const std::filesystem::path& p) {
    std::ifstream in(p, std::ios::binary);
    return {std::istreambuf_iterator<char>(in), {}};
}

// San Andreas' tag for a bone of this game: only the toes differ.
int tag_of(int id) { return id == 54 ? 44 : id == 55 ? 54 : id; }

std::string utf8(const std::filesystem::path& p) { // string() throws on Windows for names outside the ANSI code page
    const std::u8string u = p.u8string();
    return {u.begin(), u.end()};
}

Basis basis_at(const float* m) { return {{m[0], m[1], m[2]}, {m[4], m[5], m[6]}, {m[8], m[9], m[10]}}; }
Vec place_at(const float* m) { return {m[12], m[13], m[14]}; }

// The ped's bone lengths from the pose it was last drawn in.
bool measure(Actor& a) {
    Skeleton s;
    const float* m = gore::skeleton_of(a.ped, s);
    if (!m || gore::length(place_at(m) - position(a.ped)) > 3.0f) return false;
    a.owner = gore::owner_of(a.ped);
    a.shape.count = s.count;
    for (int i = 0; i < s.count; ++i) {
        const Basis own = basis_at(m + i * 16), parent = i ? basis_at(m + s.parent[i] * 16) : a.place.axes;
        a.shape.id[i] = static_cast<uint8_t>(s.id[i]), a.shape.parent[i] = static_cast<uint8_t>(s.parent[i]);
        if (i) a.shape.offset[i] = parent.in(place_at(m + i * 16) - place_at(m + s.parent[i] * 16));
        a.shape.local[i] = {parent.in(own.right), parent.in(own.up), parent.in(own.at)};
    }
    return true;
}

void put_row(float* row, Vec v) { row[0] = v.x, row[1] = v.y, row[2] = v.z; }

// Turns a bone and moves its joint.
void turn_bone(float* m, Vec joint, Vec from, Vec to) {
    const Basis b = basis_at(m);
    put_row(m, turn_onto(b.right, from, to));
    put_row(m + 4, turn_onto(b.up, from, to));
    put_row(m + 8, turn_onto(b.at, from, to));
    put_row(m + 12, joint);
}

float g_off[4]; // metres the hands were moved

// The attacker's hands onto the victim as they are here: the animation was made for somebody of another size.
void hold_on(float* m, const Skeleton& s) {
    constexpr int kUpper[2] = {22, 32}; // right, left; then the forearm, the hand, the fingers
    for (int side = 0; side < 2; ++side) {
        const int upper = s.index(kUpper[side]), fore = s.index(kUpper[side] + 1), hand = s.index(kUpper[side] + 2);
        if (hand >= 0 && s.index(kUpper[1 - side] + 2) >= 0) // for the diagnostic: right as it is, or the two swapped
            g_off[side] = gore::length(g_run.victim.place.out(g_run.hand[side]) - place_at(m + hand * 16)),
            g_off[side + 2] = gore::length(g_run.victim.place.out(g_run.hand[side]) - place_at(m + s.index(kUpper[1 - side] + 2) * 16));
        if (g_run.hold[side] < 0.01f || upper < 0 || fore < 0 || hand < 0) continue;
        const Vec shoulder = place_at(m + upper * 16), elbow = place_at(m + fore * 16), old = place_at(m + hand * 16);
        Vec move = (g_run.victim.place.out(g_run.hand[side]) - old) * g_run.hold[side];
        if (const float reach_m = gore::length(move); reach_m > 0.25f) move = move * (0.25f / reach_m);
        const Arm arm = reach(shoulder, elbow, old, old + move);
        turn_bone(m + upper * 16, shoulder, gore::unit(elbow - shoulder, {}), gore::unit(arm.elbow - shoulder, {}));
        turn_bone(m + fore * 16, arm.elbow, gore::unit(old - elbow, {}), gore::unit(arm.hand - arm.elbow, {}));
        for (int i = hand; i < s.count; ++i)
            if (s.under(i, hand)) put_row(m + i * 16 + 12, place_at(m + i * 16) + arm.hand - old);
    }
}

// Where the hands belong: beside the same place of the body as on the victim the animation was made for.
void find_holds(const float* victim, const Skeleton& s, float t) {
    const std::vector<Hold>& holds = g_run.attacker.animation->holds;
    g_run.hold[0] = g_run.hold[1] = 0;
    if (holds.empty()) return;
    const Hold& h = holds[std::min(static_cast<size_t>(std::max(0.0f, t) * 30.0f), holds.size() - 1)];
    constexpr int kBody[5] = {5, 4, 3, 1, 0};
    Vec off[5];
    for (int i = 0; i < 5; ++i) {
        const int bone = std::max(0, s.index(kBody[i]));
        off[i] = g_run.victim.place.axes.in(place_at(victim + bone * 16) - g_run.victim.place.origin) - h.body[i];
    }
    for (int side = 0; side < 2; ++side) {
        Vec sum;
        float total = 0;
        for (int i = 0; i < 5; ++i) { // the nearest places count most
            const float w = 1.0f / (0.0025f + gore::dot(h.hand[side] - h.body[i], h.hand[side] - h.body[i]));
            sum = sum + off[i] * (w * w);
            total += w * w;
        }
        g_run.hand[side] = h.hand[side] + sum * (1.0f / total);
        g_run.hold[side] = std::clamp(h.weight[side], 0.0f, 1.0f);
    }
}

// The animation at `t` in the ped's bones.
float* write_pose(const Actor& a, float t, Skeleton& s) {
    float* m = gore::skeleton_of(a.ped, s);
    if (!m || s.count != a.shape.count) return nullptr;
    std::array<float, gore::kMaxBones * 16> old;
    const float fade = t < a.blend ? t / a.blend : 1.0f;
    if (fade < 1.0f) std::memcpy(old.data(), m, sizeof(float) * 16 * static_cast<size_t>(s.count));
    t = a.loops ? std::fmod(t, a.end) : std::clamp(t, 0.0f, a.end);
    for (int i = 0; i < s.count; ++i) {
        Key key;
        const bool has = a.animation->sample(tag_of(s.id[i]), t, key);
        const float* up = m + s.parent[i] * 16;
        const Basis b = times(has ? basis_of(key.turn) : a.shape.local[i], i ? basis_at(up) : a.place.axes);
        const Vec ground = a.animation->root_at(t);
        const Vec p = i ? place_at(up) + basis_at(up).out(a.shape.offset[i]) : a.place.out({ground.x, ground.y, key.z});
        float* o = m + i * 16;
        const Vec rows[4] = {b.right, b.up, b.at, p};
        for (int r = 0; r < 4; ++r) put_row(o + r * 4, rows[r]);
    }
    if (&a == &g_run.attacker) hold_on(m, s);
    if (fade < 1.0f)
        for (int i = 0; i < s.count * 16; ++i) m[i] = old[i] + (m[i] - old[i]) * fade;
    return m;
}

const Actor* actor_of(uint64_t ped) {
    if (g_run.on) {
        if (ped == g_run.attacker.ped && !g_run.killed) return &g_run.attacker;
        if (ped == g_run.victim.ped && g_run.victim.here()) return &g_run.victim;
    }
    for (const Actor& a : g_witnesses)
        if (a.ped == ped && a.here() && !dying(ped)) return &a;
    for (const Actor& a : g_corpses)
        if (a.ped == ped && a.here() && dying(ped)) return &a;
    return nullptr;
}

void put(uint64_t ped, Vec p, Vec forward) { // stand there, facing that way
    float* pos = &at<float>(ped + kPosOff);
    pos[0] = p.x, pos[1] = p.y, pos[2] = p.z;
    const float heading = std::atan2(-forward.x, forward.y);
    at<float>(ped + kHeadingOff) = at<float>(ped + kAimHeadingOff) = heading;
}

// The game's near plane, 0.9 m, would cut the two open in shots this close.
void set_near_plane(float metres) {
    const uint64_t scene = at<uint64_t>(g_bias + 0x7f9330ULL), camera = scene ? at<uint64_t>(scene) : 0;
    if (camera) g_cpu->call_nested_f(g_set_near, {camera}, {metres});
}

bool clear_line(Vec a, Vec b, bool vehicles = true) {
    alignas(16) const float from[4] = {a.x, a.y, a.z, 0}, to[4] = {b.x, b.y, b.z, 0};
    // buildings, vehicles, objects; not peds, dummies; the camera's own exceptions
    return g_cpu->call_nested(g_line_thunk, {reinterpret_cast<uint64_t>(from), reinterpret_cast<uint64_t>(to), 1, vehicles, 0, vehicles, 0, 0}) & 1u;
}

// cameras.ini: fixed shots with cuts, in the victim's space; one of the tracks whose shots nothing stands in front of.
// Both are carried without the game's collision while it plays, and a wall is solid from its outside only: whoever ends up
// behind one falls out of the world. A ped can get from `a`, where it stands, to `b`: nothing between, and ground under it.
bool can_stand(Vec a, Vec b) {
    constexpr float kWide = 0.4f; // a ped, and a little
    for (const Vec side : {Vec{kWide, 0, 0}, Vec{-kWide, 0, 0}, Vec{0, kWide, 0}, Vec{0, -kWide, 0}})
        if (!clear_line(a, b + side)) return false;
    return !clear_line(b, b - Vec{0, 0, 1.6f});
}
// The way of one of the two through the whole animation, from where it is now.
bool has_room(const Actor& a, Vec now_at, Vec end) {
    Vec last = a.place.origin;
    if (!can_stand(now_at, last)) return false;
    for (float t = 0; t <= a.end; t += 0.1f) {
        const Vec root = a.animation->root_at(t), p = a.place.out({root.x, root.y, 0});
        if (gore::length(p - last) < 0.2f) continue;
        if (!can_stand(last, p)) return false;
        last = p;
    }
    return can_stand(a.place.origin, a.place.out(end));
}
// Moves the scene off a wall, by as little as it takes; false if there is no room for it here.
bool find_room(Running& run) {
    const Vec attacker = run.attacker.place.origin, victim = run.victim.place.origin;
    for (int i = 0; i <= 32; ++i) { // here, then round and round, 0.3 m farther each time
        const float angle = static_cast<float>(i % 8) * 0.785398f, far_off = 0.3f * static_cast<float>((i + 7) / 8);
        const Vec by{std::cos(angle) * far_off, std::sin(angle) * far_off, 0};
        run.attacker.place.origin = attacker + by, run.victim.place.origin = victim + by;
        if (has_room(run.attacker, position(run.attacker.ped), run.attacker_end) && has_room(run.victim, victim, {})) return true;
    }
    return false;
}

void choose_camera(const Game& game, const std::string& section, const Place& place) {
    g_run.cuts.clear();
    const auto it = game.cameras.find(section);
    if (it == game.cameras.end()) return;
    const int tracks = std::atoi(text_of(it->second, "tracks").c_str());
    if (tracks <= 0) return;
    const int first = static_cast<int>(g_random() % static_cast<unsigned>(tracks));
    int best = -1;
    for (int n = 0; n < tracks; ++n) {
        const std::string track = "t" + std::to_string((first + n) % tracks + 1) + "k";
        std::vector<Running::Cut> cuts;
        int clear = 0;
        for (int k = 1;; ++k) {
            const std::vector<float> v = numbers_of(text_of(it->second, track + std::to_string(k)));
            if (v.size() < 10) break;
            const Vec from = place.out({v[2], v[3], v[4]}), to = place.out({v[5], v[6], v[7]});
            if (clear_line(to, from)) ++clear;
            cuts.push_back({v[0], {{from.x, from.y, from.z}, {to.x, to.y, to.z}, v[8], v[9]}});
        }
        if (clear > best) best = clear, g_run.cuts = cuts;
        if (!cuts.empty() && clear == static_cast<int>(cuts.size())) return;
    }
    if (best <= 0) g_run.cuts.clear(); // walls all round: the game's own camera
}

// The pad goes off in the middle of the game's own aiming and attack: without this the arm stays up afterwards.
void arms_down(uint64_t player) {
    g_cpu->call_nested(g_stop_attack, {player});
    g_cpu->call_nested(g_stop_aiming, {player});
    g_cpu->call_nested(g_reset_anim, {player}); // the raised arms of the long guns are an animation of their own
}

// ---- blades ----

constexpr uint64_t kGotPlayOneShotRva = 0x8015b0, kGotPlayHitSoundRva = 0x8063a0;
constexpr bool is_blade(int weapon) { return weapon >= 0 && weapon <= 10 && ((0x724 >> weapon) & 1); } // the game's own list for its cutting sound

// Something wet: short grains of noise, each ringing at a falling pitch, over a dull thud. Made here, from no recording.
std::vector<int16_t> wet_sound() {
    constexpr float kRate = 22050;
    std::uniform_real_distribution<float> any(0, 1);
    std::vector<float> out(static_cast<size_t>(kRate * 0.42f));
    for (int grain = 0; grain < 16; ++grain) {
        const float from = 0.01f + 0.24f * std::pow(any(g_random), 1.7f), decay = 0.007f + 0.02f * any(g_random), loud = (0.4f + 0.6f * any(g_random)) * (1.0f - 2.6f * from);
        const float pitch = 450.0f + 1500.0f * any(g_random);
        float y1 = 0, y2 = 0;
        for (size_t i = static_cast<size_t>(from * kRate); i < out.size(); ++i) {
            const float t = static_cast<float>(i) / kRate - from, env = std::exp(-t / decay) * std::min(1.0f, t * 900.0f);
            if (t > decay * 7) break;
            const float w = 6.2831853f * pitch * (1.0f - std::min(0.5f, t * 9.0f)) / kRate, y = 1.88f * std::cos(w) * y1 - 0.8836f * y2 + (any(g_random) - 0.5f);
            y2 = y1, y1 = y;
            out[i] += y * env * loud;
        }
    }
    float peak = 1e-6f;
    for (const float v : out) peak = std::max(peak, std::fabs(v));
    std::vector<int16_t> samples(out.size());
    for (size_t i = 0; i < out.size(); ++i) {
        const float t = static_cast<float>(i) / kRate, thud = 0.35f * std::sin(6.2831853f * (95.0f - 60.0f * t) * t) * std::exp(-t * 26.0f);
        samples[i] = static_cast<int16_t>(std::clamp(out[i] / peak * 0.65f + thud, -1.0f, 1.0f) * 32000.0f);
    }
    return samples;
}
// A melee weapon in somebody, as the game asks for it: 3 is flesh. The two requests are two recordings for a blade.
void hit_sound(uint32_t source, int weapon, bool near_by) {
    g_cpu->call_nested_f(g_play_sound, {at<uint64_t>(g_bias + kGotAudioRva), source, is_blade(weapon) && g_random() % 2u ? 0x32ULL : 0x33ULL},
                         {static_cast<float>(weapon * 256 + 3)});
    if (near_by && is_blade(weapon))
        lcs::audio::OpenALBridge::instance().play_clip(wet_sound(), 22050, 0.55f * static_cast<float>(lcs::settings::get().audio_sfx) * 0.01f);
}
// Many of the game's fight moves sound like a fist whatever is in it: on somebody down, a knife too.
struct {
    bool on = false;
    uint64_t ped = 0;
    uint32_t time = 0;
} g_cut;
uint64_t on_hit_sound(const uint64_t* a) {
    g_cut = {a[0] && is_blade(weapon_of(a[0])), a[0], now()};
    return 0;
}
uint64_t on_one_shot(const uint64_t* a) {
    if (!g_cut.on) return 0;
    const uint32_t sound = static_cast<uint32_t>(a[2]) & 0xffffu;
    if (now() != g_cut.time) g_cut.on = false;
    if (!g_cut.on || sound < 0x25 || sound > 0x33 || static_cast<uint32_t>(a[1]) != at<uint32_t>(g_cut.ped + kAudioOff)) return 0;
    g_cut.on = false;
    hit_sound(static_cast<uint32_t>(a[1]), weapon_of(g_cut.ped), at<uint32_t>(g_cut.ped + kTypeOff) == 0);
    return 1; // instead of the fist
}

bool start(uint64_t player, uint64_t victim, int level, uint64_t pad) {
    const Game* game = nullptr;
    const int weapon = weapon_of(player);
    const Section* style = style_of(weapon, &game);
    if (!style || (is_gun(weapon) && at<int32_t>(weapon_slot(player) + 0xc) <= 0)) return false;
    const std::string l = "l" + std::to_string(level);
    const auto animation = [&](const char* who) -> const Animation* {
        const auto a = game->animations.find(text_of(*style, l + who));
        return a == game->animations.end() ? nullptr : &a->second;
    };
    Running run;
    run.weapon = weapon;
    run.pad = pad;
    run.attacker.animation = animation("player");
    run.victim.animation = animation("victim");
    if (!run.attacker.animation || !run.victim.animation) return false;
    const float* f = &at<float>(victim + kForwardOff);
    const Vec forward = gore::unit({f[0], f[1], 0}, {0, 1, 0}), right{forward.y, -forward.x, 0};
    const auto general = game->executions.find("general");
    const std::vector<float> behind = numbers_of(general == game->executions.end() ? "" : text_of(general->second, "behind"));
    run.victim.ped = victim;
    run.victim.place = {position(victim), {right, forward, {0, 0, 1}}};
    run.attacker.ped = player;
    run.attacker.place = run.victim.place;
    run.attacker.place.origin = run.victim.place.origin - forward * (behind.empty() ? 0.9f : behind[0]);
    run.attacker.place.origin.z = position(player).z;
    if (!measure(run.attacker) || !measure(run.victim)) return false;
    const auto number = [&](const char* key, float otherwise) {
        const std::vector<float> v = numbers_of(text_of(*style, l + key));
        return v.empty() ? otherwise : v[0];
    };
    run.length = run.attacker.end = number("duration", 3.0f);
    run.victim.end = number("victimduration", run.length);
    run.attacker.start = run.victim.start = now();
    run.head_at = number("headsever", -1.0f);
    if (run.head_at < 0) run.head_at = number("headexplode", -1.0f), run.head_bursts = run.head_at >= 0;
    run.bursts = bursts_of(text_of(*style, l + "bursts"));
    std::sort(run.bursts.begin(), run.bursts.end(), [](const Burst& a, const Burst& b) { return a.time < b.time; });
    if (is_gun(weapon)) run.shots = numbers_of(text_of(*style, l + "shots"));
    if (const std::vector<float> v = numbers_of(text_of(*style, l + "playerend")); v.size() > 1) run.attacker_end = {v[0], v[1], 0};
    if (!find_room(run)) return false; // the game's own attack instead
    run.health = at<float>(player + kHealthOff);
    run.armour = at<float>(player + kArmourOff);
    run.on = true;
    g_run = std::move(run);

    const char* name = nullptr;
    for (const Style& s : kStyles)
        if (s.weapon == weapon) name = s.name;
    choose_camera(*game, std::string(name) + "_" + std::to_string(level), g_run.victim.place);
    std::vector<int16_t> samples;
    uint32_t rate = 0;
    const std::string sound = text_of(*style, l + "sound");
    if (!sound.empty() && read_wav(read_file(game->folder / "sounds" / (sound + ".wav")), samples, rate)) {
        const float track = game == &g_games[1] ? 0.6f : 1.0f; // Manhunt 2's are mixed louder (its TrackVolume)
        lcs::audio::OpenALBridge::instance().play_clip(std::move(samples), rate,
                                                       track * static_cast<float>(lcs::settings::get().audio_sfx) * 0.01f);
    }
    arms_down(player);
    if (pad) at<uint16_t>(pad + kPadDisabledOff) |= kPadOurs;
    return true;
}

// Somebody on foot who goes about their day.
bool calm(uint64_t ped) {
    const uint32_t s = at<uint32_t>(ped + kStateOff);
    return ((s >= 1 && s <= 7) || s == 11 || s == 15 || (s >= 18 && s <= 20) || s == 28 || s == 29) &&
           at<uint32_t>(ped + kTypeOff) != 0 && !(at<uint32_t>(ped + kPedFlags2Off) & 2u) &&
           !(at<uint8_t>(ped + kInVehicleOff) && at<uint64_t>(ped + kVehicleOff));
}

template <class F> void each_ped(F f) {
    const uint64_t var = at<uint64_t>(g_bias + kGotPedPoolRva), pool = var ? at<uint64_t>(var) : 0;
    if (!pool) return;
    const uint64_t peds = at<uint64_t>(pool), flags = at<uint64_t>(pool + 8);
    for (int i = 0; i < at<int32_t>(pool + 0x10); ++i)
        if (!(at<uint8_t>(flags + i) & 0x80u)) f(peds + static_cast<uint64_t>(i) * kPedStride);
}

// Manhunt 2's: whoever sees it stops and watches; up to 12 within 15 m, 70 degrees to either side of where they look.
void find_witnesses(uint64_t player) {
    const auto watch = g_watching.find("exec_watch1");
    if (watch == g_watching.end() || (g_looked && now() - g_looked < 200u)) return;
    g_looked = now();
    const Vec there = g_run.victim.place.origin;
    each_ped([&](uint64_t ped) {
        if (g_witnesses.size() >= 12 || ped == player || ped == g_run.victim.ped || !calm(ped) || at<uint8_t>(ped + kCreatedByOff) == 2 ||
            actor_of(ped))
            return;
        Vec to = there - position(ped);
        if (gore::length(to) > 15.0f || std::fabs(to.z) > 4.0f) return;
        const float* f = &at<float>(ped + kForwardOff);
        const Vec flat = gore::unit({to.x, to.y, 0}, {0, 1, 0});
        if (gore::dot(flat, {f[0], f[1], 0}) < 0.342f || !clear_line(position(ped) + Vec{0, 0, 0.7f}, there + Vec{0, 0, 0.5f})) return;
        Actor a;
        a.ped = ped;
        a.animation = &watch->second;
        a.place = {position(ped), {{flat.y, -flat.x, 0}, flat, {0, 0, 1}}};
        if (!measure(a)) return;
        for (const auto& [bone, keys] : a.animation->bones)
            if (!keys.empty()) a.end = std::max(a.end, keys.back().time);
        if (a.end <= 0) return;
        a.start = now();
        a.loops = true;
        a.blend = 0.4f;
        g_witnesses.push_back(a);
    });
}

// A police officer, on foot or in a car, with the two in view: ahead of them, or anywhere around from close by.
bool police_sees(Vec there) {
    bool seen = false;
    each_ped([&](uint64_t ped) {
        if (seen || at<uint32_t>(ped + kTypeOff) != kTypeCop || ped == g_run.victim.ped || dying(ped)) return;
        const Vec to = there - position(ped);
        const float distance = gore::length(to), *f = &at<float>(ped + kForwardOff);
        if (distance > 40.0f || (distance > 8.0f && to.x * f[0] + to.y * f[1] < 0)) return;
        seen = clear_line(position(ped) + Vec{0, 0, 0.7f}, there + Vec{0, 0, 0.5f}, false); // over and through cars
    });
    return seen;
}

// It is over: gangs and criminals attack, everybody else runs. The police have the wanted level.
void send_witnesses(uint64_t player) {
    const std::vector<Actor> all = std::move(g_witnesses);
    g_witnesses.clear();
    for (const Actor& a : all) {
        if (!a.here() || dying(a.ped)) continue;
        const uint32_t type = at<uint32_t>(a.ped + kTypeOff);
        if (type == kTypeCop) continue;
        const bool fights = type == kTypeCriminal || (g_cpu->call_nested(g_is_gang, {a.ped}) & 1u);
        g_cpu->call_nested(g_objective, {a.ped, fights ? 8u : 10u, player}); // kill, flee from: on foot
        if (!fights) g_cpu->call_nested(g_move_state, {a.ped, 4}); // running
    }
}

// One shot of the execution's gun: flash, light, smoke, a round less, and the street hears it.
void shoot(uint64_t player, const float* attacker, const Skeleton& s, const float* victim, const Skeleton& vs) {
    const uint64_t slot = weapon_slot(player);
    if (at<int32_t>(slot) != g_run.weapon) return;
    const uint64_t info = g_cpu->call_nested(g_weapon_info, {static_cast<uint64_t>(g_run.weapon)});
    const int hand = std::max(0, s.index(24)), head = std::max(0, vs.index(5));
    const float* off = &at<float>(info + 0x28); // the muzzle in the hand's space
    const Vec from = place_at(attacker + hand * 16) + basis_at(attacker + hand * 16).out({off[0], off[1], off[2]});
    const Vec at_head = place_at(victim + head * 16), way = gore::unit(at_head - from, g_run.attacker.place.axes.up);
    alignas(16) const float muzzle[4] = {from.x, from.y, from.z, 1}, target[4] = {at_head.x, at_head.y, at_head.z, 1};
    alignas(16) const float ahead[4] = {way.x, way.y, 0, 0};
    g_cpu->call_nested(g_shot_effects, {static_cast<uint64_t>(g_run.weapon), reinterpret_cast<uint64_t>(muzzle),
                                        reinterpret_cast<uint64_t>(target), at<uint32_t>(slot + 8) & 0xffffu, player,
                                        reinterpret_cast<uint64_t>(ahead), 0, 0});
    g_cpu->call_nested(g_register_event, {kEventGunshot, 1, player, player, 1000});
    const auto& trainer = LCSTrainer::instance();
    if (!trainer.unlimited_ammo) {
        int32_t &clip = at<int32_t>(slot + 8), &all = at<int32_t>(slot + 0xc);
        if (all > 0) --all;
        if (clip > 0 && !trainer.no_reload) --clip;
        if (clip <= 0 && all > 0) g_cpu->call_nested(g_reload, {slot});
    }
}

void release_player() {
    if (g_run.pad) at<uint16_t>(g_run.pad + kPadDisabledOff) &= static_cast<uint16_t>(~kPadOurs);
    g_run.pad = 0;
}

void stop() {
    release_player();
    g_witnesses.clear();
    lcs::audio::OpenALBridge::instance().stop_clip();
    g_run = {};
}

void make_wanted(uint64_t player) {
    g_cpu->call_nested(g_wanted, {player, at<uint32_t>(g_run.victim.ped + kTypeOff) == kTypeCop ? 2u : 1u});
}

// How high the ground is under a place.
float ground_under(Vec p) {
    const Vec top = p + Vec{0, 0, 0.8f};
    float clear = 0, blocked = 5.0f;
    if (clear_line(top, top - Vec{0, 0, blocked})) return p.z - 100.0f;
    for (int i = 0; i < 10; ++i) {
        const float middle = (clear + blocked) * 0.5f;
        (clear_line(top, top - Vec{0, 0, middle}) ? clear : blocked) = middle;
    }
    return top.z - blocked;
}

// The animations end on a floor that is flat and as high as where they began. Once the dead body lies still: tilted as the
// ground under it, and down (or up) until it touches.
void lay(Actor& a) {
    a.laid = true;
    constexpr struct { int tag; float thick; } kParts[] = {{0, 0.12f}, {3, 0.12f}, {4, 0.08f}, {5, 0.1f}, {24, 0.04f}, {34, 0.04f}, {42, 0.07f}, {43, 0.05f}, {52, 0.07f}, {53, 0.05f}};
    const auto look = [&](Vec* places, float* grounds, float* over) {
        Skeleton s;
        const float* m = write_pose(a, a.end, s);
        int count = 0;
        if (m)
            for (const auto& part : kParts)
                if (const int bone = s.index(part.tag); bone >= 0) {
                    places[count] = place_at(m + bone * 16);
                    grounds[count] = ground_under(places[count]);
                    over[count] = places[count].z - part.thick - grounds[count];
                    ++count;
                }
        return count;
    };
    Vec places[std::size(kParts)];
    float grounds[std::size(kParts)], over[std::size(kParts)];
    int count = look(places, grounds, over);
    if (count < 4) return;
    const float before = *std::min_element(over, over + count);
    // the plane through the ground under it: height = middle.z + slope . (x, y)
    Vec middle;
    for (int i = 0; i < count; ++i) middle = middle + Vec{places[i].x, places[i].y, grounds[i]} * (1.0f / static_cast<float>(count));
    float xx = 0.05f, xy = 0, yy = 0.05f, xz = 0, yz = 0;
    for (int i = 0; i < count; ++i) {
        const float x = places[i].x - middle.x, y = places[i].y - middle.y, z = grounds[i] - middle.z;
        xx += x * x, xy += x * y, yy += y * y, xz += x * z, yz += y * z;
    }
    const float all = xx * yy - xy * xy;
    const Vec up = gore::unit({-(xz * yy - yz * xy) / all, -(yz * xx - xz * xy) / all, 1}, {0, 0, 1});
    if (const float steep = std::sqrt(up.x * up.x + up.y * up.y); steep > 0.02f && steep < 0.6f) {
        const Vec axis{-up.y / steep, up.x / steep, 0};
        const float angle = std::asin(steep);
        const Vec centre{middle.x, middle.y, a.place.origin.z - 1.0f};
        a.place.origin = centre + gore::turned(a.place.origin - centre, axis, angle);
        for (Vec* v : {&a.place.axes.right, &a.place.axes.up, &a.place.axes.at}) *v = gore::turned(*v, axis, angle);
        look(places, grounds, over);
    }
    const float down = std::clamp(*std::min_element(over, over + count), -1.0f, 3.0f);
    a.place.origin.z -= down;
    if (g_testing) std::cout << "[Exec]   the body was " << before << " m over the ground, slope " << 1 - up.z << ", moved by " << -down << "\n";
    if (g_testing) lcs::graphics::gfx::request_screenshot(("scratch/exec_dead_" + std::to_string(now()) + ".bmp").c_str());
}

void run_frame(uint64_t player, Shot& shot, bool& has_shot) {
    Running& r = g_run;
    if (player != r.attacker.ped || !r.victim.here() || dying(player)) {
        if (player && player == r.attacker.ped && !dying(player)) arms_down(player);
        return stop();
    }
    const float t = seconds_of(r.victim);
    Skeleton s, s2;
    const float* v = write_pose(r.victim, t, s);
    if (v) find_holds(v, s, t);
    const float* a = r.killed ? nullptr : write_pose(r.attacker, t, s2);
    if (!v) {
        arms_down(player);
        return stop();
    }
    for (; r.next_burst < r.bursts.size() && r.bursts[r.next_burst].time <= t; ++r.next_burst) {
        const Burst& b = r.bursts[r.next_burst];
        const float* m = b.attacker ? a : v;
        if (!m) continue;
        const Skeleton& sk = b.attacker ? s2 : s;
        const int bone = std::max(0, sk.index(b.bone));
        const Basis axes = basis_at(m + bone * 16);
        const Vec from = place_at(m + bone * 16) + axes.out(b.at), way = axes.out(b.way);
        std::uniform_real_distribution<float> spread(-0.02f, 0.02f);
        for (int i = 0; i < 6; ++i) gore::blood(from, way * 0.05f + Vec{spread(g_random), spread(g_random), spread(g_random)});
    }
    for (; a && r.next_shot < r.shots.size() && r.shots[r.next_shot] <= t; ++r.next_shot) shoot(player, a, s2, v, s);
    if (r.head_at >= 0 && t >= r.head_at) {
        r.head_at = -1;
        gore::take_head(r.victim.ped, r.head_bursts);
    }
    if (!r.killed) {
        put(player, r.attacker.place.origin, r.attacker.place.axes.up);
        if (!dying(r.victim.ped)) put(r.victim.ped, r.victim.place.origin, r.victim.place.axes.up);
        find_witnesses(player);
        for (const Actor& w : g_witnesses)
            if (w.here() && !dying(w.ped)) put(w.ped, w.place.origin, w.place.axes.up);
        at<float>(player + kHealthOff) = r.health;
        at<float>(player + kArmourOff) = r.armour;
        for (const Running::Cut& c : r.cuts)
            if (c.time <= t || &c == &r.cuts.front()) shot = c.shot, has_shot = true;
    }
    static uint32_t s_police = 0;
    if (!r.police_saw && now() - s_police >= 200u) {
        s_police = now();
        r.police_saw = police_sees(r.victim.place.origin);
        if (r.police_saw && g_testing) std::cout << "[Exec]   the police saw it at " << t << " s\n";
        if (r.police_saw && r.killed) make_wanted(player);
    }
    if (!r.killed && t >= r.length) {
        r.killed = true;
        has_shot = false;
        const Vec end = r.attacker.place.out(r.attacker_end); // a car may have stopped there since
        put(player, can_stand(r.attacker.place.origin, end) ? end : r.attacker.place.origin, r.attacker.place.axes.up);
        arms_down(player);
        release_player();
        send_witnesses(player);
        if (r.police_saw) make_wanted(player);
        const uint64_t event = at<uint32_t>(r.victim.ped + kTypeOff) == kTypeCop ? kEventShotCop : kEventShotPed;
        g_cpu->call_nested(g_register_event, {event, 1, r.victim.ped, player, 10000}); // the crime: seen, reported
        // the original function: no part comes off for this hit
        g_cpu->call_nested_f(g_inflict, {r.victim.ped, player, static_cast<uint64_t>(r.weapon), 0, 0}, {1000.0f});
        std::erase_if(g_corpses, [](const Actor& c) { return !c.here() || !dying(c.ped); });
        if (dying(r.victim.ped)) g_corpses.push_back(r.victim);
        const int neck = std::max(0, s.index(4));
        Vec under = place_at(v + neck * 16);
        under.z = r.victim.place.origin.z - 1.0f;
        gore::stain(under, 0.6f);
    }
    if (r.killed && t >= r.victim.end) r = {}; // the sound plays out
}

// Alive, on foot, in front of the player with the back to them, and not running, fighting or falling.
constexpr float kReach = 1.7f, kAimReach = 3.0f; // to strike; to stay the one that is aimed at
bool suits(uint64_t player, uint64_t ped, float reach) {
    if (ped == player || !calm(ped)) return false;
    Vec to = position(ped) - position(player);
    if (std::fabs(to.z) > 0.6f) return false;
    to.z = 0;
    const float distance = gore::length(to);
    const float *pf = &at<float>(player + kForwardOff), *vf = &at<float>(ped + kForwardOff);
    const Vec way = gore::unit(to, {0, 1, 0});
    return distance > 0.3f && distance < reach && gore::dot(way, {pf[0], pf[1], 0}) > 0.6f && gore::dot(way, {vf[0], vf[1], 0}) > 0.5f;
}

uint64_t find_victim(uint64_t player) {
    uint64_t best = 0;
    float nearest = 100.0f;
    each_ped([&](uint64_t ped) {
        if (!suits(player, ped, kAimReach)) return;
        const float d = gore::length(position(ped) - position(player));
        if (d < nearest) nearest = d, best = ped;
    });
    return best;
}

bool available() { return lcs::settings::get().executions != 0 && installed(); }

void on_player_weapon(uint64_t player, uint64_t pad) {
    if (g_run.on || !pad || !available() || at<uint16_t>(pad + kPadDisabledOff)) return;
    if (!at<uint16_t>(pad + kPadFireOff) || at<uint16_t>(pad + kPadFireBeforeOff)) return;
    const uint64_t victim = g_behind.victim;
    if (!victim || !suits(player, victim, kReach)) return;
    const uint32_t held = now() - g_behind.since; // the longer the aim is on the victim, the worse
    start(player, victim, held >= 5000u ? 3 : held >= 2000u ? 2 : 1, pad);
}

// LCS_DIAG_EXEC=weapon:level,...: one execution after another on people put in front of the player, with pictures in
// scratch/exec_<case>_<n>.bmp.
constexpr int kTestAim = 7, kTestFire = 1;
float g_test_cop = 0; // LCS_DIAG_EXEC_COP=metres: a police officer that far ahead of the victim; below 0: with the back turned
float g_test_apart = 1.0f, g_test_turn = 0; // LCS_DIAG_EXEC_APART=metres:degrees: from the player to the victim, who faces that much to the right
struct Test {
    std::vector<std::pair<int, int>> cases;
    size_t next = 0;
    int step = 0, picture = 0;
    int buttons = 0, ammo = 0;
    bool stage = false;
    uint64_t victim = 0;
    Vec stands, faces;
    std::vector<std::pair<uint64_t, Vec>> watchers; // others, a few metres off, facing the victim
    uint32_t at = 0;
};
Test g_test;

void test_frame(uint64_t player) {
    Test& t = g_test;
    const uint32_t time = now();
    if (t.next >= t.cases.size() || time < 6000) return;
    const auto [weapon, level] = t.cases[t.next];
    if (t.step == 0) {
        LCSTrainer::instance().give_weapon(weapon, 100);
        LCSTrainer::instance().set_wanted_level(0);
        t.watchers.clear();
        t.victim = 0;
        t.step = 1, t.at = time;
    } else if (t.step == 1 && time - t.at > 1500) {
        const uint64_t var = at<uint64_t>(g_bias + kGotPedPoolRva), pool = at<uint64_t>(var), peds = at<uint64_t>(pool);
        for (int i = 0; i < at<int32_t>(pool + 0x10); ++i) {
            const uint64_t ped = peds + static_cast<uint64_t>(i) * kPedStride;
            if ((at<uint8_t>(at<uint64_t>(pool + 8) + i) & 0x80u) || ped == player || dying(ped) || at<uint32_t>(ped + kTypeOff) == kTypeCop || at<uint32_t>(ped + kStateOff) == 0 ||
                (at<uint8_t>(ped + kInVehicleOff) && at<uint64_t>(ped + kVehicleOff)))
                continue;
            Skeleton s;
            float* m = gore::skeleton_of(ped, s);
            const Vec old = position(ped);
            if (!m || gore::length(place_at(m) - old) > 3.0f || gore::length(old - position(player)) > 200.0f) continue;
            const float* f = &at<float>(player + kForwardOff);
            const Vec ahead{f[0], f[1], 0}, side{f[1], -f[0], 0};
            const float n = static_cast<float>(t.watchers.size());
            const Vec to = position(player) + (t.stage ? ahead * 5.0f + side * (n * 1.2f - 1.8f) : ahead * g_test_apart);
            for (int b = 0; b < s.count; ++b) m[b * 16 + 12] += to.x - old.x, m[b * 16 + 13] += to.y - old.y, m[b * 16 + 14] += to.z - old.z;
            put(ped, to, {f[0], f[1], 0});
            for (int k = 0; k < 8; ++k) at<float>(ped + 0x10 + k * 4) = at<float>(player + 0x10 + k * 4);
            if (t.victim && t.stage) { // the victim stands already
                t.watchers.push_back({ped, to});
                if (t.watchers.size() < 4) continue;
                t.stage = false, t.step = 3, t.at = time, t.picture = 0;
                return;
            }
            t.stage = true;
            t.victim = ped, t.stands = to, t.faces = gore::turned({f[0], f[1], 0}, {0, 0, 1}, -g_test_turn);
            for (int k = 0; k < 8; ++k) at<float>(ped + 0x10 + k * 4) = at<float>(player + 0x10 + k * 4);
        }
        if (t.victim) t.stage = false, t.step = 3, t.at = time, t.picture = 0;
    } else if (t.step == 3) { // held there until the time for the level is over, then the button
        if (!g_run.on) {
            put(t.victim, t.stands, t.faces);
            float* m = &at<float>(t.victim + 0x10); // right, forward
            m[0] = t.faces.y, m[1] = -t.faces.x, m[4] = t.faces.x, m[5] = t.faces.y;
        }
        if (!g_run.on)
            for (const auto& [ped, where] : t.watchers) {
                put(ped, where, t.faces * -1.0f);
                float* m = &at<float>(ped + 0x10); // right, forward
                m[0] = -t.faces.y, m[1] = t.faces.x, m[4] = -t.faces.x, m[5] = -t.faces.y;
            }
        if (g_test_cop != 0) {
            uint64_t cop = 0;
            each_ped([&](uint64_t ped) { if (!cop && at<uint32_t>(ped + kTypeOff) == kTypeCop && calm(ped)) cop = ped; });
            const Vec way = t.faces * (g_test_cop < 0 ? 1.0f : -1.0f);
            if (cop) {
                put(cop, t.stands + t.faces * std::fabs(g_test_cop), way);
                float* m = &at<float>(cop + 0x10); // right, forward
                m[0] = way.y, m[1] = -way.x, m[4] = way.x, m[5] = way.y;
            }
            static bool s_had = false;
            if (std::exchange(s_had, cop != 0) != s_had) std::cout << "[Exec]   police officer " << (s_had ? "there" : "gone") << "\n";
        }
        // the pad's own buttons: R1 aims (not for level 0, which must start nothing), Circle attacks
        auto& input = lcs::input::InputSystem::instance();
        const uint32_t press = level == 3 ? 5600u : level == 2 ? 2600u : 800u;
        if (level && t.buttons == 0 && time - t.at > 200) input.queue_joy_button_down(0, kTestAim), t.buttons = 1;
        if (t.buttons < 2 && time - t.at > press) input.queue_joy_button_down(0, kTestFire), t.buttons = 2;
        t.ammo = at<int32_t>(weapon_slot(player) + 0xc);
        if (g_run.on || time - t.at > press + 700u) {
            input.queue_joy_button_up(0, kTestFire);
            input.queue_joy_button_up(0, kTestAim);
            t.buttons = 0;
            std::cout << "[Exec]   victim state " << at<uint32_t>(t.victim + kStateOff) << ", type " << at<uint32_t>(t.victim + kTypeOff) << ", "
                      << gore::length(position(t.victim) - position(player)) << " m, aimed at " << (g_behind.victim == t.victim) << " for "
                      << time - g_behind.since << " ms, player state " << at<uint32_t>(player + kStateOff) << "\n";
            std::cout << "[Exec] case " << t.next << " weapon " << weapon << " (in hand " << weapon_of(player) << ") level " << level
                      << (g_run.on ? ": started, " : ": NOT STARTED, ") << (g_run.victim.ped == t.victim ? "the one" : "ANOTHER") << ", "
                      << g_run.cuts.size() << " shots, " << g_run.length << " / " << g_run.victim.end << " s\n" << std::flush;
            if (g_run.on) t.step = 2, t.at = time;
            else ++t.next, t.step = 0;
        }
    } else if (t.step == 2) {
        static float s_length = 0;
        static uint64_t s_ped = 0;
        if (g_run.on) s_length = g_run.length, s_ped = g_run.victim.ped;
        constexpr float kWhen[] = {0.12f, 0.28f, 0.44f, 0.6f, 0.76f, 0.92f};
        constexpr int kPictures = static_cast<int>(std::size(kWhen));
        const float t01 = static_cast<float>(time - t.at) * 0.001f / std::max(0.1f, s_length);
        const auto shoot = [&] {
            Skeleton s, vs;
            const float* m = g_run.on ? gore::skeleton_of(player, s) : nullptr;
            const float* v = m ? gore::skeleton_of(g_run.victim.ped, vs) : nullptr;
            if (v && !g_run.killed) {
                const float at_s = seconds_of(g_run.victim);
                std::cout << "[Exec]   " << at_s << " s, " << g_witnesses.size() << " watch; hands off by";
                for (int i = 0; i < 2; ++i) std::cout << " " << g_off[i] << " (swapped " << g_off[i + 2] << ", hold " << g_run.hold[i] << ")";
                if (const auto& holds = g_run.attacker.animation->holds; !holds.empty()) {
                    const Hold& h = holds[std::min(static_cast<size_t>(at_s * 30), holds.size() - 1)];
                    std::cout << "; body";
                    constexpr int kBody[5] = {5, 4, 3, 1, 0};
                    for (int i = 0; i < 5; ++i) {
                        const Vec d = g_run.victim.place.axes.in(place_at(v + vs.index(kBody[i]) * 16) - g_run.victim.place.origin) - h.body[i];
                        std::cout << " (" << d.x << " " << d.y << " " << d.z << ")";
                    }
                }
                std::cout << "\n";
            }
            const std::string f = "scratch/exec_" + std::to_string(t.next) + "_" + std::to_string(t.picture++) + ".bmp";
            lcs::graphics::gfx::request_screenshot(f.c_str());
        };
        if (t.picture < kPictures && t01 >= kWhen[t.picture]) shoot();
        else if (t.picture == kPictures && !g_run.on) shoot(), t.at = time, s_length = 1000;
        else if (t.picture == kPictures + 1 && time - t.at > 1500) {
            shoot();
            const uint64_t flags = at<uint64_t>(player + 0x1c0); // 0x8 points a gun, 0x80 aims, 0x100 puts the arm back
            std::cout << "[Exec]   1.5 s after: player state " << at<uint32_t>(player + kStateOff) << ", aim flags " << std::hex << (flags & 0x188u)
                      << std::dec << "\n";
        } else if (t.picture == kPictures + 2 && time - t.at > 1700) {
            std::cout << "[Exec] case " << t.next << ": " << (s_ped && dying(s_ped) ? "dead" : "ALIVE") << ", rounds used " << t.ammo - at<int32_t>(weapon_slot(player) + 0xc) << ", wanted "
                      << at<int32_t>(player + kWantedLevelOff) << "\n" << std::flush;
            ++t.next, t.step = 0;
        }
    }
}

void load(int which, const std::filesystem::path& folder) {
    Game& g = g_games[which];
    const char* stem = which ? "mh2exec" : "mhexec";
    if (!read_ifp(read_file(folder / (std::string(stem) + ".ifp")), g.animations) ||
        !read_root(read_file(folder / (std::string(stem) + ".root")), g.animations)) {
        std::cerr << "[Exec] The animations in " << folder.filename().string() << " could not be read.\n";
        g = {};
        return;
    }
    g.folder = folder;
    read_hands(read_file(folder / (std::string(stem) + ".hands")), g.animations); // without: the hands as animated
    if (which) read_ifp(read_file(folder / "mh2watch.ifp"), g_watching);              // without: nobody stops to watch
    g.executions = read_ini(read_file(folder / "executions.ini"));
    g.cameras = read_ini(read_file(folder / "cameras.ini"));
}

} // namespace

bool pose(uint64_t ped) {
    const Actor* a = actor_of(ped);
    Skeleton s;
    return a && write_pose(*a, seconds_of(*a), s);
}

bool installed() { return !g_games[0].executions.empty() || !g_games[1].executions.empty(); }

bool owns(uint64_t ped) { return actor_of(ped) != nullptr; }

bool frame(Shot& shot) {
    if (!g_cpu) return false;
    const uint64_t player = g_cpu->call_nested(g_find_player, {});
    if (!player) {
        if (g_run.on) stop();
        return false;
    }
    if (!g_test.cases.empty()) test_frame(player);
    for (Actor& c : g_corpses)
        if (!c.laid && c.here() && dying(c.ped) && seconds_of(c) >= c.end) lay(c);
    bool has_shot = false;
    static bool s_had_shot = false;
    if (g_run.on) {
        run_frame(player, shot, has_shot);
        g_behind = {};
    } else if (available()) {
        const bool on_foot = !(at<uint8_t>(player + kInVehicleOff) && at<uint64_t>(player + kVehicleOff));
        const bool aims = (g_cpu->call_nested(g_get_target, {g_cpu->call_nested(g_get_pad, {0})}) & 1u) != 0;
        uint64_t victim = 0;
        const Game* game = nullptr;
        if (on_foot && aims && style_of(weapon_of(player), &game))
            victim = g_behind.victim && suits(player, g_behind.victim, kAimReach) ? g_behind.victim : find_victim(player);
        if (victim != g_behind.victim) g_behind = {victim, now()};
    }
    if (has_shot || s_had_shot) set_near_plane(has_shot ? 0.1f : 0.9f);
    s_had_shot = has_shot;
    return has_shot;
}

void install(const lcs::cpu::ElfImage& image_game, lcs::cpu::DynarmicCore& cpu) {
    std::error_code ec;
    for (std::filesystem::recursive_directory_iterator it("modloader", std::filesystem::directory_options::follow_directory_symlink, ec), end;
         !ec && it != end; it.increment(ec)) {
        if (it.depth() > 5) it.disable_recursion_pending();
        const std::string name = lower(utf8(it->path().filename()));
        const int which = name == "manhunt" ? 0 : name == "manhunt2" ? 1 : -1;
        if (which >= 0 && g_games[which].executions.empty() && std::filesystem::exists(it->path() / "executions.ini", ec)) load(which, it->path());
    }

    g_bias = image_game.get_load_bias();
    g_time_ms = image_game.find_symbol("_ZN6CTimer22m_snTimeInMillisecondsE");
    g_find_player = image_game.find_symbol("_Z13FindPlayerPedv");
    g_inflict = image_game.find_symbol("_ZN4CPed13InflictDamageEPv11eWeaponTypef14ePedPieceTypesh");
    g_set_near = image_game.find_symbol("_Z25RslCameraSetNearClipPlaneP9RslCameraf");
    uint64_t line = 0;
    if (const uint64_t slot = at<uint64_t>(g_bias + 0x800fd0ULL)) line = slot; // CWorld::GetIsLineOfSightClear
    const uint64_t slot = g_bias + kGotProcessWeaponRva;
    bool found = true;
    for (const auto& [address, name] : std::initializer_list<std::pair<uint64_t*, const char*>>{
             {&g_get_pad, "_ZN4CPad6GetPadEi"}, {&g_get_target, "_ZN4CPad9GetTargetEv"},
             {&g_wanted, "_ZN10CPlayerPed20SetWantedLevelNoDropEi"}, {&g_is_gang, "_ZNK4CPed12IsGangMemberEv"},
             {&g_objective, "_ZN4CPed12SetObjectiveE10eObjectivePv"}, {&g_move_state, "_ZN4CPed12SetMoveStateE10eMoveState"},
             {&g_weapon_info, "_ZN11CWeaponInfo13GetWeaponInfoE11eWeaponType"},
             {&g_shot_effects, "_Z23FireInstantHitParticlesiRK7CVectorS1_tP7CEntityRK9CVector2Dbb"},
             {&g_register_event, "_ZN10CEventList13RegisterEventE10eEventType12eEventEntityP7CEntityP4CPedi"},
             {&g_stop_aiming, "_ZN10CPlayerPed17ClearWeaponTargetEv"}, {&g_stop_attack, "_ZN4CPed25ClearAttackByRemovingAnimEv"},
             {&g_reset_anim, "_ZN4CPed19SetIdleAndResetAnimEv"},
             {&g_play_sound, "_ZN8cDMAudio11PlayOneShotEitf"}, {&g_reload, "_ZN7CWeapon6ReloadEv"}})
        found = (*address = image_game.find_symbol(name)) != 0 && found;
    if (!found || !g_time_ms || !g_find_player || !g_inflict || !g_set_near || !line || !at<uint64_t>(slot)) {
        std::cerr << "[Exec] Symbols not found: no executions.\n";
        return;
    }
    auto* page = static_cast<uint8_t*>(VirtualAlloc(nullptr, 0x1000, MEM_RESERVE | MEM_COMMIT, PAGE_EXECUTE_READWRITE));
    if (!page) return;
    std::memset(page, 0, 0x1000);
    const uint64_t pre = lcs::cpu::HLEManager::instance().register_function(
        "__lcs_execution_weapon", [](const uint64_t* a) -> uint64_t { on_player_weapon(a[0], a[1]); return 0; });
    gore::write_stub(page, pre, at<uint64_t>(slot)); // the free aim's hook, or the game's function
    // GetIsLineOfSightClear takes ten arguments: the last two, false, go on the stack.
    static constexpr uint32_t kLineThunk[8] = {0xd10083ffu, 0xa9017bfdu, 0xa9007fffu, 0x580000b0u, 0xd63f0200u, 0xa9417bfdu, 0x910083ffu, 0xd65f03c0u};
    std::memcpy(page + 0x100, kLineThunk, sizeof(kLineThunk));
    std::memcpy(page + 0x120, &line, 8);
    g_line_thunk = reinterpret_cast<uint64_t>(page + 0x100);
    cpu.invalidate_cache(reinterpret_cast<uint64_t>(page), 0x1000);
    // Somebody aimed at from behind does not see the gun: they do not put their hands up.
    const uint64_t react = g_bias + kGotReactToGunRva;
    if (at<uint64_t>(react))
        gore::write_stub(page + 0x80, lcs::cpu::HLEManager::instance().register_function("__lcs_execution_react",
            [](const uint64_t* a) -> uint64_t { return a[0] && (a[0] == g_behind.victim || owns(a[0])); }), at<uint64_t>(react));
    const uint64_t hit = g_bias + kGotPlayHitSoundRva, ask = g_bias + kGotPlayOneShotRva;
    if (at<uint64_t>(hit) && at<uint64_t>(ask)) {
        gore::write_stub(page + 0x200, lcs::cpu::HLEManager::instance().register_function("__lcs_hit_sound", on_hit_sound), at<uint64_t>(hit));
        gore::write_stub(page + 0x280, lcs::cpu::HLEManager::instance().register_function("__lcs_one_shot", on_one_shot), at<uint64_t>(ask));
    }
    cpu.invalidate_cache(reinterpret_cast<uint64_t>(page), 0x1000);
    for (const auto& [where, stub] : {std::pair{slot, page}, std::pair{react, page + 0x80}, std::pair{hit, page + 0x200}, std::pair{ask, page + 0x280}}) {
        if (!at<uint64_t>(where)) continue;
        const uint64_t target = reinterpret_cast<uint64_t>(stub);
        DWORD prot = 0;
        VirtualProtect(reinterpret_cast<void*>(where), 8, PAGE_EXECUTE_READWRITE, &prot);
        std::memcpy(reinterpret_cast<void*>(where), &target, 8);
        VirtualProtect(reinterpret_cast<void*>(where), 8, prot, &prot);
        cpu.invalidate_cache(where, 8);
    }
    g_cpu = &cpu;

    g_testing = std::getenv("LCS_DIAG_EXEC") != nullptr;
    if (const char* cop = std::getenv("LCS_DIAG_EXEC_COP")) g_test_cop = static_cast<float>(std::atof(cop));
    if (const char* apart = std::getenv("LCS_DIAG_EXEC_APART")) {
        g_test_apart = static_cast<float>(std::atof(apart));
        if (const char* turn = std::strchr(apart, ':')) g_test_turn = static_cast<float>(std::atof(turn + 1)) * 0.0174533f;
    }
    if (const char* cases = std::getenv("LCS_DIAG_EXEC")) {
        int weapon = 0, level = 0, used = 0;
        while (std::sscanf(cases, "%d:%d%n", &weapon, &level, &used) == 2) {
            g_test.cases.push_back({weapon, level});
            cases += used;
            if (*cases == ',') ++cases;
        }
    }
    std::cout << "  - Executions: the port's own";
    if (const size_t n = g_games[0].animations.size() + g_games[1].animations.size()) std::cout << ", and " << n << " animations from modloader/";
    std::cout << ".\n";
}

} // namespace lcs::game::execution
