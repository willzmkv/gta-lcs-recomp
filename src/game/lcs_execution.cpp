// Executions, after the Ultra Violence mod for San Andreas: Manhunt's animations, cameras and sound tracks. Nothing of it
// is in the port: the files are read from the player's own copy, a folder "manhunt" and / or "manhunt2" anywhere in
// modloader/ (execution_data.h has the formats).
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
#include "graphics/gfx_backend.h"
#include "settings/settings.h"

#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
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

using gore::Skeleton;

constexpr uint64_t kGotProcessWeaponRva = 0x806478ULL; // CPlayerPed::ProcessPlayerWeapon(CPad*)
constexpr uint64_t kGotPedPoolRva = 0x7f9a38ULL;       // CPools::ms_pPedPool
constexpr uint64_t kPedStride = 0xdc0;
// CPed
constexpr uint64_t kForwardOff = 0x20, kPosOff = 0x40, kPedFlags2Off = 0x1c8, kStateOff = 0x3dc, kHealthOff = 0x5a0,
                   kArmourOff = 0x5a4, kHeadingOff = 0x5c8, kAimHeadingOff = 0x5cc, kVehicleOff = 0x610, kInVehicleOff = 0x618,
                   kTypeOff = 0x650, kWeaponsOff = 0x6a8, kSlotOff = 0x7cc;
constexpr uint64_t kWeaponStride = 0x1c;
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
    Place place;
    int count = 0;
    std::array<Vec, gore::kMaxBones> offset{};  // each bone in its parent's space
    std::array<Basis, gore::kMaxBones> local{}; // for the bones an animation does not have
    float end = 0;                              // seconds
    uint32_t start = 0;
    bool here() const { return ped && gore::owner_of(ped) == owner; }
};
struct Running {
    bool on = false, killed = false;
    Actor attacker, victim;
    int weapon = 0;
    float length = 0, head_at = -1;
    bool head_bursts = false;
    std::vector<Burst> bursts;
    size_t next_burst = 0;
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
std::vector<Actor> g_corpses; // they stay as the animation left them
struct {
    uint64_t victim = 0;
    uint32_t since = 0;
} g_behind; // who the player stands behind, and since when

uint32_t now() { return at<uint32_t>(g_time_ms); }
float seconds_of(const Actor& a) { return static_cast<float>(now() - a.start) * 0.001f; }
bool dying(uint64_t ped) {
    const uint32_t s = at<uint32_t>(ped + kStateOff);
    return s == 0x36u || s == 0x37u;
}
int weapon_of(uint64_t ped) { return at<int32_t>(ped + kWeaponsOff + static_cast<uint64_t>(at<uint8_t>(ped + kSlotOff) % 10u) * kWeaponStride); }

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
    a.count = s.count;
    for (int i = 0; i < s.count; ++i) {
        const Basis own = basis_at(m + i * 16), parent = i ? basis_at(m + s.parent[i] * 16) : a.place.axes;
        if (i) a.offset[i] = parent.in(place_at(m + i * 16) - place_at(m + s.parent[i] * 16));
        a.local[i] = {parent.in(own.right), parent.in(own.up), parent.in(own.at)};
    }
    return true;
}

// The animation at `t` in the ped's bones.
float* write_pose(const Actor& a, float t, Skeleton& s) {
    float* m = gore::skeleton_of(a.ped, s);
    if (!m || s.count != a.count) return nullptr;
    t = std::clamp(t, 0.0f, a.end);
    for (int i = 0; i < s.count; ++i) {
        Key key;
        const bool has = a.animation->sample(tag_of(s.id[i]), t, key);
        const float* up = m + s.parent[i] * 16;
        const Basis b = times(has ? basis_of(key.turn) : a.local[i], i ? basis_at(up) : a.place.axes);
        const Vec ground = a.animation->root_at(t);
        const Vec p = i ? place_at(up) + basis_at(up).out(a.offset[i]) : a.place.out({ground.x, ground.y, key.z});
        float* o = m + i * 16;
        const Vec rows[4] = {b.right, b.up, b.at, p};
        for (int r = 0; r < 4; ++r) o[r * 4] = rows[r].x, o[r * 4 + 1] = rows[r].y, o[r * 4 + 2] = rows[r].z;
    }
    return m;
}

const Actor* actor_of(uint64_t ped) {
    if (g_run.on) {
        if (ped == g_run.attacker.ped && !g_run.killed) return &g_run.attacker;
        if (ped == g_run.victim.ped && g_run.victim.here()) return &g_run.victim;
    }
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

bool clear_line(Vec a, Vec b) {
    alignas(16) const float from[4] = {a.x, a.y, a.z, 0}, to[4] = {b.x, b.y, b.z, 0};
    // buildings, vehicles, objects; not peds, dummies; the camera's own exceptions
    return g_cpu->call_nested(g_line_thunk, {reinterpret_cast<uint64_t>(from), reinterpret_cast<uint64_t>(to), 1, 1, 0, 1, 0, 0}) & 1u;
}

// cameras.ini: fixed shots with cuts, in the victim's space; one of the tracks whose shots nothing stands in front of.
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

bool start(uint64_t player, uint64_t victim, int level, uint64_t pad) {
    const Game* game = nullptr;
    const int weapon = weapon_of(player);
    const Section* style = style_of(weapon, &game);
    if (!style) return false;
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
    if (const std::vector<float> v = numbers_of(text_of(*style, l + "playerend")); v.size() > 1) run.attacker_end = {v[0], v[1], 0};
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
    if (pad) at<uint16_t>(pad + kPadDisabledOff) |= kPadOurs;
    return true;
}

void release_player() {
    if (g_run.pad) at<uint16_t>(g_run.pad + kPadDisabledOff) &= static_cast<uint16_t>(~kPadOurs);
    g_run.pad = 0;
}

void stop() {
    release_player();
    lcs::audio::OpenALBridge::instance().stop_clip();
    g_run = {};
}

void run_frame(uint64_t player, Shot& shot, bool& has_shot) {
    Running& r = g_run;
    if (player != r.attacker.ped || !r.victim.here() || dying(player)) return stop();
    const float t = seconds_of(r.victim);
    Skeleton s, s2;
    const float* v = write_pose(r.victim, t, s);
    const float* a = r.killed ? nullptr : write_pose(r.attacker, t, s2);
    if (!v) return stop();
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
    if (r.head_at >= 0 && t >= r.head_at) {
        r.head_at = -1;
        gore::take_head(r.victim.ped, r.head_bursts);
    }
    if (!r.killed) {
        put(player, r.attacker.place.origin, r.attacker.place.axes.up);
        if (!dying(r.victim.ped)) put(r.victim.ped, r.victim.place.origin, r.victim.place.axes.up);
        at<float>(player + kHealthOff) = r.health;
        at<float>(player + kArmourOff) = r.armour;
        for (const Running::Cut& c : r.cuts)
            if (c.time <= t || &c == &r.cuts.front()) shot = c.shot, has_shot = true;
    }
    if (!r.killed && t >= r.length) {
        r.killed = true;
        has_shot = false;
        put(player, r.attacker.place.out(r.attacker_end), r.attacker.place.axes.up);
        release_player();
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

// Alive, on foot, close in front of the player with the back to them, and not running, fighting or falling.
bool suits(uint64_t player, uint64_t ped) {
    const uint32_t state = at<uint32_t>(ped + kStateOff);
    const bool calm = (state >= 1 && state <= 7) || state == 11 || state == 15 || (state >= 18 && state <= 20) || state == 28 || state == 29;
    if (!calm || ped == player || at<uint32_t>(ped + kTypeOff) == 0 || (at<uint32_t>(ped + kPedFlags2Off) & 2u)) return false;
    if (at<uint8_t>(ped + kInVehicleOff) && at<uint64_t>(ped + kVehicleOff)) return false;
    Vec to = position(ped) - position(player);
    if (std::fabs(to.z) > 0.6f) return false;
    to.z = 0;
    const float distance = gore::length(to);
    const float *pf = &at<float>(player + kForwardOff), *vf = &at<float>(ped + kForwardOff);
    const Vec way = gore::unit(to, {0, 1, 0});
    return distance > 0.3f && distance < 1.7f && gore::dot(way, {pf[0], pf[1], 0}) > 0.6f && gore::dot(way, {vf[0], vf[1], 0}) > 0.5f;
}

uint64_t find_victim(uint64_t player) {
    const uint64_t var = at<uint64_t>(g_bias + kGotPedPoolRva);
    const uint64_t pool = var ? at<uint64_t>(var) : 0;
    if (!pool) return 0;
    const uint64_t peds = at<uint64_t>(pool), flags = at<uint64_t>(pool + 8);
    uint64_t best = 0;
    float nearest = 100.0f;
    for (int i = 0; i < at<int32_t>(pool + 0x10); ++i) {
        const uint64_t ped = peds + static_cast<uint64_t>(i) * kPedStride;
        if ((at<uint8_t>(flags + i) & 0x80u) || !suits(player, ped)) continue;
        const float d = gore::length(position(ped) - position(player));
        if (d < nearest) nearest = d, best = ped;
    }
    return best;
}

bool available() { return lcs::settings::get().executions != 0 && (!g_games[0].executions.empty() || !g_games[1].executions.empty()); }

bool g_press = false; // the test's button

void on_player_weapon(uint64_t player, uint64_t pad) {
    if (g_run.on || !pad || !available() || at<uint16_t>(pad + kPadDisabledOff)) return;
    if (!g_press && (!at<uint16_t>(pad + kPadFireOff) || at<uint16_t>(pad + kPadFireBeforeOff))) return;
    const uint64_t victim = g_behind.victim;
    if (!victim || !suits(player, victim)) return;
    const uint32_t held = now() - g_behind.since; // the longer behind the victim, the worse
    start(player, victim, held >= 5000u ? 3 : held >= 2000u ? 2 : 1, pad);
}

// LCS_DIAG_EXEC=weapon:level,...: one execution after another on people put in front of the player, with pictures in
// scratch/exec_<case>_<n>.bmp.
struct Test {
    std::vector<std::pair<int, int>> cases;
    size_t next = 0;
    int step = 0, picture = 0;
    uint64_t victim = 0;
    Vec stands, faces;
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
        t.step = 1, t.at = time;
    } else if (t.step == 1 && time - t.at > 1500) {
        const uint64_t var = at<uint64_t>(g_bias + kGotPedPoolRva), pool = at<uint64_t>(var), peds = at<uint64_t>(pool);
        for (int i = 0; i < at<int32_t>(pool + 0x10); ++i) {
            const uint64_t ped = peds + static_cast<uint64_t>(i) * kPedStride;
            if ((at<uint8_t>(at<uint64_t>(pool + 8) + i) & 0x80u) || ped == player || dying(ped) || at<uint32_t>(ped + kStateOff) == 0 ||
                (at<uint8_t>(ped + kInVehicleOff) && at<uint64_t>(ped + kVehicleOff)))
                continue;
            Skeleton s;
            float* m = gore::skeleton_of(ped, s);
            const Vec old = position(ped);
            if (!m || gore::length(place_at(m) - old) > 3.0f || gore::length(old - position(player)) > 200.0f) continue;
            const float* f = &at<float>(player + kForwardOff);
            const Vec to = position(player) + Vec{f[0], f[1], 0} * 1.0f;
            for (int b = 0; b < s.count; ++b) m[b * 16 + 12] += to.x - old.x, m[b * 16 + 13] += to.y - old.y, m[b * 16 + 14] += to.z - old.z;
            put(ped, to, {f[0], f[1], 0});
            for (int k = 0; k < 8; ++k) at<float>(ped + 0x10 + k * 4) = at<float>(player + 0x10 + k * 4);
            t.victim = ped, t.stands = to, t.faces = {f[0], f[1], 0};
            t.step = 3, t.at = time, t.picture = 0;
            return;
        }
    } else if (t.step == 3) { // held there until the time for the level is over, then the button
        if (!g_run.on) put(t.victim, t.stands, t.faces);
        g_press = time - t.at > (level == 3 ? 5300u : level == 2 ? 2300u : 300u);
        if (g_run.on || time - t.at > 7000) {
            g_press = false;
            std::cout << "[Exec] case " << t.next << " weapon " << weapon << " (in hand " << weapon_of(player) << ") level " << level
                      << (g_run.on ? ": started, " : ": NOT STARTED, ") << (g_run.victim.ped == t.victim ? "the one" : "ANOTHER") << ", "
                      << g_run.cuts.size() << " shots, " << g_run.length << " / " << g_run.victim.end << " s\n" << std::flush;
            t.step = 2, t.at = time;
        }
    } else if (t.step == 2) {
        static float s_length = 0;
        static uint64_t s_ped = 0;
        if (g_run.on) s_length = g_run.length, s_ped = g_run.victim.ped;
        constexpr float kWhen[] = {0.15f, 0.5f, 0.85f};
        const float t01 = static_cast<float>(time - t.at) * 0.001f / std::max(0.1f, s_length);
        const auto shoot = [&] {
            for (const Actor* a : {&g_run.attacker, &g_run.victim}) {
                Skeleton s;
                const float* m = g_run.on ? gore::skeleton_of(a->ped, s) : nullptr;
                float low = 1e9f;
                for (int b = 0; m && b < s.count; ++b) low = std::min(low, m[b * 16 + 14]);
                if (m) std::cout << "[Exec]   lowest joint " << low - a->place.origin.z << ", pelvis " << m[14] - a->place.origin.z << "\n";
            }
            const std::string f = "scratch/exec_" + std::to_string(t.next) + "_" + std::to_string(t.picture++) + ".bmp";
            lcs::graphics::gfx::request_screenshot(f.c_str());
        };
        if (t.picture < 3 && t01 >= kWhen[t.picture]) shoot();
        else if (t.picture == 3 && !g_run.on) shoot(), t.at = time, s_length = 1000;
        else if (t.picture == 4 && time - t.at > 500) {
            std::cout << "[Exec] case " << t.next << ": " << (s_ped && dying(s_ped) ? "dead" : "ALIVE") << ", kept poses " << g_corpses.size() << "\n" << std::flush;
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
    g.executions = read_ini(read_file(folder / "executions.ini"));
    g.cameras = read_ini(read_file(folder / "cameras.ini"));
}

} // namespace

bool pose(uint64_t ped) {
    const Actor* a = actor_of(ped);
    Skeleton s;
    return a && write_pose(*a, seconds_of(*a), s);
}

bool owns(uint64_t ped) { return actor_of(ped) != nullptr; }

bool frame(Shot& shot) {
    if (!g_cpu) return false;
    const uint64_t player = g_cpu->call_nested(g_find_player, {});
    if (!player) {
        if (g_run.on) stop();
        return false;
    }
    if (!g_test.cases.empty()) test_frame(player);
    bool has_shot = false;
    static bool s_had_shot = false;
    if (g_run.on) {
        run_frame(player, shot, has_shot);
        g_behind = {};
    } else if (available()) {
        const Game* game = nullptr;
        const bool on_foot = !(at<uint8_t>(player + kInVehicleOff) && at<uint64_t>(player + kVehicleOff));
        const uint64_t victim = on_foot && style_of(weapon_of(player), &game) ? find_victim(player) : 0;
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
    if (g_games[0].executions.empty() && g_games[1].executions.empty()) return;

    g_bias = image_game.get_load_bias();
    g_time_ms = image_game.find_symbol("_ZN6CTimer22m_snTimeInMillisecondsE");
    g_find_player = image_game.find_symbol("_Z13FindPlayerPedv");
    g_inflict = image_game.find_symbol("_ZN4CPed13InflictDamageEPv11eWeaponTypef14ePedPieceTypesh");
    g_set_near = image_game.find_symbol("_Z25RslCameraSetNearClipPlaneP9RslCameraf");
    uint64_t line = 0;
    if (const uint64_t slot = at<uint64_t>(g_bias + 0x800fd0ULL)) line = slot; // CWorld::GetIsLineOfSightClear
    const uint64_t slot = g_bias + kGotProcessWeaponRva;
    if (!g_time_ms || !g_find_player || !g_inflict || !g_set_near || !line || !at<uint64_t>(slot)) {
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
    const uint64_t target = reinterpret_cast<uint64_t>(page);
    DWORD prot = 0;
    VirtualProtect(reinterpret_cast<void*>(slot), 8, PAGE_EXECUTE_READWRITE, &prot);
    std::memcpy(reinterpret_cast<void*>(slot), &target, 8);
    VirtualProtect(reinterpret_cast<void*>(slot), 8, prot, &prot);
    cpu.invalidate_cache(slot, 8);
    g_cpu = &cpu;

    if (const char* cases = std::getenv("LCS_DIAG_EXEC")) {
        int weapon = 0, level = 0, used = 0;
        while (std::sscanf(cases, "%d:%d%n", &weapon, &level, &used) == 2) {
            g_test.cases.push_back({weapon, level});
            cases += used;
            if (*cases == ',') ++cases;
        }
    }
    std::cout << "  - Executions: " << g_games[0].animations.size() + g_games[1].animations.size() << " animations from modloader/.\n";
}

} // namespace lcs::game::execution
