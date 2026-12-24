// Cars and people far away (world.distant_traffic, world.distant_crowds).
//
// They follow the path network the game made for its own traffic (path_walk.h), in a ring that starts where the real
// ones end. Drawing them needs no new code in the renderer: CRenderer::RenderVehicles draws the cars and the people of
// the frame, and at its end, with the render state still set, a car of the game's pool (the model) is drawn again with
// its scene node moved to each distant car's place, then put back. The distance level is the renderer's own choice.
//
// The meshes are not drawn at once: they wait in a queue (C_DeferredBatchManager), and there each one is known by the
// address of the matrix inside its RslElement. So while the copies are drawn, Lucid::C_Mesh::Render gets a copy of the
// element, which keeps this copy's matrix until the queue is drawn, at the end of RenderVehicles.
//
// People need bones too. They are in world space, one array for each pedestrian: a walk cycle is taken from the real
// ones as they walk by (walk_cycle.h), and a copy is a real one's body with that cycle's bones at the copy's place.
//
// With world.crowd_bands the distant ones begin nearer, and nobody turns up or goes away at that edge: one that comes
// nearer becomes a pedestrian of the game (CPopulation::AddPed) where it stands, and a pedestrian that goes further away
// becomes one of these.
//
// The missions come first (docs/DIAGNOSTICO.md, LCS_DIAG_DISTANT_TEST): where the script wants fewer cars or people there
// are fewer here, its own cars and characters are never copied nor taken away, and with a scripted camera nobody comes
// near the player either. The near edge is never within reach of a rifle (100 m): a copy cannot be hurt.
#include "game/lcs_distant.h"
#include "game/lcs_distance.h"
#include "game/path_walk.h"
#include "game/walk_cycle.h"

#include "cpu/callbacks.h"
#include "cpu/dynarmic_core.h"
#include "cpu/elf_loader.h"
#include "settings/settings.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <iostream>
#include <iterator>
#include <map>
#include <random>
#include <set>
#include <string>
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

constexpr uint64_t kGotRenderFerriesRva = 0x803768ULL; // CFerry::RenderAllRemaning, only called by RenderVehicles
constexpr uint64_t kGotMeshRenderRva = 0x807ac0ULL;    // Lucid::C_Mesh::Render(RslElement*)
constexpr uint64_t kGotPopulationRva = 0x802bd8ULL;    // CPopulation::Update(bool), called by CGame::Process
constexpr uint64_t kGotVehiclePoolRva = 0x7f9720ULL;
constexpr uint64_t kGotPedPoolRva = 0x7f9a38ULL;
constexpr size_t kVehicleSize = 0x7b0, kPedSize = 0xdc0;

// CEntity
constexpr uint64_t kEntMatrix = 0x10;  // CMatrix: right, forward, up, position, 16 bytes each
constexpr uint64_t kEntFlags = 0x58;   // bits 1-3 the type, 4-8 the status
constexpr uint64_t kEntGroup = 0x70;   // RslElementGroup*
constexpr uint64_t kEntModel = 0x7c;   // int16
constexpr uint32_t kStatusPlayer = 0, kStatusWrecked = 5;
// CVehicle
constexpr uint64_t kVehColour1 = 0x240, kVehColour2 = 0x241;
constexpr uint64_t kVehDriver = 0x248;     // CPed*, then eight passengers
constexpr uint64_t kVehCreatedBy = 0x2cc;
constexpr uint8_t kCreatedByMission = 2; // peds and vehicles
constexpr uint64_t kCarHeight = 0x6dc;     // CAutomobile::GetHeightAboveRoad
constexpr uint64_t kVehLastSeen = 0x2f0;   // CAutomobile::Render: the time plus three seconds
constexpr size_t kVehSeats = 9;
// CPed
constexpr uint64_t kPedCreatedBy = 0x1d8;
constexpr uint64_t kPedWeaponObject = 0x368;
constexpr uint64_t kPedState = 0x3dc, kPedMoveState = 0x3e4;
constexpr uint64_t kPedHeading = 0x5c8, kPedHeadingWanted = 0x5cc;
constexpr uint64_t kPedInVehicle = 0x618;
constexpr uint64_t kPedType = 0x650;
constexpr uint32_t kStateWander = 5, kStateDie = 54, kStateDead = 55, kMoveWalk = 2;
constexpr uint32_t kTypeCivMale = 4, kTypeCivFemale = 5;
constexpr uint64_t kPedStays = 0x5c;        // bit 0: CPopulation::ManagePopulation leaves it alone
constexpr int kFirstCharacter = 109, kLastCharacter = 129; // CStreaming::RequestSpecialChar
// RslTAnimTree
constexpr uint64_t kTreeBones = 0x04, kTreeMatrices = 0x48;
constexpr uint64_t kGroupAlpha = 0x28; // CVisibilityComponents::SetElementGroupAlpha
// RslElementGroup, RslNode
constexpr uint64_t kGroupNode = 0x08, kGroupList = 0x10, kLinkAlpha = 0xa8;
// RslElement: +0x80 its matrix for this draw, +0xc0 somewhere else to write it as well (may be null)
constexpr size_t kElementSize = 0xf0;
constexpr uint64_t kElementMatrixCopy = 0xc0;
constexpr uint64_t kNodeModelling = 0x20, kNodeRoot = 0xb0;
constexpr size_t kNodeMatrices = 0x80; // its own and, after it, the one worked out from the root

constexpr float kLane = 2.6f;      // to the right of the road's middle
constexpr float kFade = 25.0f;     // metres over which one appears and disappears
constexpr float kGap = 14.0f;      // metres kept behind the car in front
constexpr size_t kMostCars = 60;
constexpr size_t kMostPeople = 100;
constexpr size_t kMostAlike = 15;  // copies of one model: few models on the streets, few copies
constexpr float kPedTurning = 0.7f; // metres
constexpr float kPedHeight = 1.0f; // a pedestrian's origin above the pavement
constexpr float kReach = 120.0f;   // metres: the least near edge
constexpr float kTogether = 40.0f; // metres from the player to a camera that follows them
constexpr int kMostLights = 20;    // of the game's 56 coronas, and never the last free ones

struct Symbols {
    uint64_t render_one = 0, set_pass_state = 0, automobile_vtable = 0, camera = 0, paths = 0, time_step = 0,
             user_pause = 0, area = 0, cutscene = 0, shadow_pass = 0, fov = 0, hours = 0, coronas = 0, light_stub = 0;
    uint64_t civilian_vtable = 0, anim_tree = 0, ped_lod = 0, add_ped = 0, remove_ped = 0, wander = 0;
    uint64_t vehicle_pool = 0, ped_pool = 0; // where the pointer to the pool is
    uint64_t centre = 0, player_in_focus = 0, ped_density = 0, car_density = 0, block_peds = 0, only_type = 0, frame = 0, cutscene_processing = 0,
             civ_men = 0, civ_women = 0;
};
Symbols g_sym;
lcs::cpu::DynarmicCore* g_cpu = nullptr;
std::minstd_rand g_rng{0x1c5u};
std::array<PathWalker, kMostCars> g_cars;
struct Person : PathWalker {
    float phase = 0.0f; // seconds into the walk cycle
    float turned = 0.0f; // seconds until it may turn back again
};
std::array<Person, kMostPeople> g_people;

template <class T> T rd(uint64_t a) {
    T v;
    std::memcpy(&v, reinterpret_cast<const void*>(a), sizeof(T));
    return v;
}
template <class T> void wr(uint64_t a, const T& v) { std::memcpy(reinterpret_cast<void*>(a), &v, sizeof(T)); }

using Rows = std::array<float, 16>;

// The game copies three floats of each row and leaves the fourth (flags) alone.
void write_rows(uint64_t at, const Rows& m) {
    for (int r = 0; r < 4; ++r) std::memcpy(reinterpret_cast<void*>(at + r * 16u), &m[r * 4], 12);
}
// RslNodeUpdateObjects: this node and all below it have to be worked out again.
void touch(uint64_t node) {
    const uint64_t root = rd<uint64_t>(node + kNodeRoot);
    if (root) wr<uint8_t>(root + 3, rd<uint8_t>(root + 3) | 1u);
    wr<uint8_t>(node + 3, rd<uint8_t>(node + 3) | 2u);
}

// The elements of the copies in the queue, until the next frame.
constexpr size_t kMostElements = 8192;
uint8_t* g_elements = nullptr;
size_t g_elements_used = 0;
uint64_t g_mesh_slot = 0, g_mesh_render = 0, g_mesh_stub = 0;

uint64_t own_element(uint64_t element) {
    if (g_elements_used == kMostElements) return element;
    uint8_t* own = g_elements + kElementSize * g_elements_used++;
    std::memcpy(own, reinterpret_cast<const void*>(element), kElementSize);
    const uint64_t none = 0;
    std::memcpy(own + kElementMatrixCopy, &none, sizeof(none));
    return reinterpret_cast<uint64_t>(own);
}

// While it lives, everything the game draws goes to the queue with an element of its own.
struct OwnElements {
    OwnElements() { wr(g_mesh_slot, g_mesh_stub); }
    ~OwnElements() { wr(g_mesh_slot, g_mesh_render); }
};

// CVisibilityComponents::SetObjectDistanceAlpha for a group.
int distance_alpha(uint64_t group) {
    const uint64_t head = group + kGroupList, link = rd<uint64_t>(head);
    return link == head || !link ? 255 : rd<int32_t>(link + kLinkAlpha);
}
void set_distance_alpha(uint64_t group, int alpha) {
    const uint64_t head = group + kGroupList;
    for (uint64_t link = rd<uint64_t>(head); link && link != head; link = rd<uint64_t>(link)) wr<int32_t>(link + kLinkAlpha, alpha);
}

struct Pool {
    uint64_t objects = 0, used = 0;
    int32_t size = 0;
};
Pool pool(uint64_t pointer) {
    const uint64_t p = pointer ? rd<uint64_t>(pointer) : 0;
    return p ? Pool{rd<uint64_t>(p), rd<uint64_t>(p + 8), rd<int32_t>(p + 0x10)} : Pool{};
}

struct View {
    float x, y, z;    // the camera
    float fx, fy, fz; // where it looks
    float vx, vy;     // the same, level
    float cos_half;   // of the widest angle in the picture, with some to spare
};
View view() {
    const auto f = rd<std::array<float, 3>>(g_sym.camera + 0x10);
    const auto p = rd<std::array<float, 3>>(g_sym.camera + 0x30);
    const float flat = std::max(0.001f, std::hypot(f[0], f[1]));
    const float fov = g_sym.fov ? std::clamp(rd<float>(g_sym.fov), 20.0f, 120.0f) : 70.0f;
    const float half = std::min(80.0f, fov * 0.75f + 12.0f) * 3.14159265f / 180.0f;
    return {p[0], p[1], p[2], f[0], f[1], f[2], f[0] / flat, f[1] / flat, std::cos(half)};
}

// Where the player is, or whatever the game fills with people instead (FindPlayerCentreOfWorld).
struct Spot {
    float x = 0.0f, y = 0.0f;
};
Spot centre_of_world() {
    const uint64_t focus = g_sym.player_in_focus ? rd<uint8_t>(g_sym.player_in_focus) : 0;
    const uint64_t at = g_cpu->call_nested(g_sym.centre, {focus});
    return at ? Spot{rd<float>(at), rd<float>(at + 4)} : Spot{};
}

Spot g_centre;                 // as it was in the last picture
constexpr float kJump = 60.0f; // metres in one frame: not on foot nor on wheels

// LCS_DIAG_DISTANT_CHECK=1: what must never happen, looked for in every frame. The first few of each kind are printed as
// they happen, and distant_check_report() prints the totals.
namespace check {
bool on() {
    static const bool s_on = std::getenv("LCS_DIAG_DISTANT_CHECK") != nullptr;
    return s_on;
}
std::map<std::string, int> g_bad;
float g_nearest = 1.0e9f; // of the copies drawn, to the player
size_t g_drawn = 0;
std::set<uint32_t> g_changed; // bytes of a body that its drawing left different

void bad(const char* what, const char* format, ...) {
    if (g_bad[what]++ >= (std::strcmp(what, "changed by drawing") ? 4 : 32)) return;
    char text[256];
    va_list args;
    va_start(args, format);
    std::vsnprintf(text, sizeof(text), format, args);
    va_end(args);
    std::printf("[DistantBad] %s: %s\n", what, text);
    std::fflush(stdout);
}

// The body before and after its copies are drawn.
struct Untouched {
    uint64_t entity;
    size_t size;
    const char* what;
    std::vector<uint8_t> before;
    Untouched(uint64_t e, size_t n, const char* w) : entity(e), size(n), what(w) {
        if (on()) before.assign(reinterpret_cast<const uint8_t*>(e), reinterpret_cast<const uint8_t*>(e) + n);
    }
    ~Untouched() {
        for (size_t i = 0; i + 4 <= before.size(); i += 4) {
            if (std::memcmp(&before[i], reinterpret_cast<const uint8_t*>(entity) + i, 4) == 0) continue;
            if (i == 0 && std::strstr(what, "node")) continue; // touch(): to be worked out again
            if (g_changed.insert(static_cast<uint32_t>(i)).second) bad("changed by drawing", "%s +0x%zx: %08x -> %08x", what, i, *reinterpret_cast<const uint32_t*>(&before[i]), rd<uint32_t>(entity + i));
        }
    }
};

// Nothing nearer than this, unless a test has moved the ring.
float allowed() {
    static const bool s_moved = std::getenv("LCS_CROWD_BAND") || std::getenv("LCS_DISTANT_BAND");
    return s_moved ? 0.0f : 99.0f;
}

void copy_at(const char* what, float x, float y) {
    static Spot s_player;
    static uint32_t s_frame = 0xffffffffu;
    if (const uint32_t now = rd<uint32_t>(g_sym.frame); now != s_frame) {
        s_frame = now;
        s_player = centre_of_world();
    }
    const float d = std::hypot(x - s_player.x, y - s_player.y);
    g_nearest = std::min(g_nearest, d);
    ++g_drawn;
    if (d < allowed()) bad("copy near the player", "%s %.0f m away", what, d);
}

// Those that changed sides, watched for a while.
struct Followed {
    uint64_t entity;
    int model;
    float x, y, z, health;
    int frames;
    bool hurt, dead;
};
std::vector<Followed> g_followed;
int g_hurt = 0, g_dead = 0, g_gone = 0, g_followed_all = 0;

void follow(const Pool& p) {
    std::erase_if(g_followed, [&](Followed& f) {
        const uint64_t index = (f.entity - p.objects) / kPedSize;
        if (index >= static_cast<uint64_t>(p.size) || (rd<uint8_t>(p.used + index) & 0x80u) || rd<int16_t>(f.entity + kEntModel) != f.model) {
            ++g_gone;
            return true;
        }
        const float z = rd<float>(f.entity + kEntMatrix + 0x38), health = rd<float>(f.entity + 0x5a0);
        if (++f.frames == 60 && !rd<uint8_t>(f.entity + kPedInVehicle) && std::fabs(z - f.z) > 2.5f) {
            bad("swapped one off the ground", "model %d at %.1f %.1f: %.1f -> %.1f", f.model, f.x, f.y, f.z, z);
        }
        if (!f.hurt && health < f.health - 0.5f) { f.hurt = true; ++g_hurt; }
        const uint32_t state = rd<uint32_t>(f.entity + kPedState);
        if (!f.dead && (state == kStateDie || state == kStateDead)) { f.dead = true; ++g_dead; }
        return false;
    });
}

void count_people(const Pool& p) {
    static int s_wait = 0;
    if (++s_wait % 60) return;
    int men = 0, women = 0;
    for (int32_t i = 0; i < p.size; ++i) {
        if (rd<uint8_t>(p.used + static_cast<uint64_t>(i)) & 0x80u) continue;
        const uint32_t type = rd<uint32_t>(p.objects + static_cast<uint64_t>(i) * kPedSize + kPedType);
        men += type == kTypeCivMale || type == 18; // criminals and prostitutes are counted with them
        women += type == kTypeCivFemale || type == 20;
    }
    const int32_t m = rd<int32_t>(g_sym.civ_men), w = rd<int32_t>(g_sym.civ_women);
    if (m != men || w != women) bad("count of people", "the game says %d + %d, the pool has %d + %d", m, w, men, women);
}
} // namespace check

// How clearly one at this distance is seen: 0 outside the ring, 255 well inside.
int ring_alpha(float d, float near_edge, float far_edge) {
    const float k = std::min(d - near_edge, far_edge - d) / kFade;
    return static_cast<int>(std::clamp(k, 0.0f, 1.0f) * 255.0f);
}

// One that appears in the view does it over a second.
int age_alpha(const PathWalker& w) { return static_cast<int>(std::clamp(w.age, 0.0f, 1.0f) * 255.0f); }

struct Model {
    uint64_t entity;
    int id;
    int rank; // 0 traffic, 1 the player's own, 2 police, ambulances, firemen, soldiers
};
std::vector<Model> g_models; // this frame's
int g_pool_cars = 0;

int car_rank(int model, uint32_t status) {
    switch (model) {
        case 138: case 147: case 148: case 157: case 158: case 162: case 163: case 196: return 2;
        default: return status == kStatusPlayer ? 1 : 0;
    }
}

// One car of each kind that is alive and whole, always the first of the pool so that it stays the same one. Police and
// the like only when there is nothing else: a road full of them looks like an emergency.
void find_cars() {
    g_models.clear();
    g_pool_cars = 0;
    const Pool p = pool(g_sym.vehicle_pool);
    for (int32_t i = 0; i < p.size; ++i) {
        if (rd<uint8_t>(p.used + static_cast<uint64_t>(i)) & 0x80u) continue;
        const uint64_t e = p.objects + static_cast<uint64_t>(i) * kVehicleSize;
        if (rd<uint64_t>(e) != g_sym.automobile_vtable || !rd<uint64_t>(e + kEntGroup)) continue;
        if (((rd<uint64_t>(e + kEntFlags) >> 4) & 0x1fu) == kStatusWrecked) continue;
        if (rd<uint8_t>(e + kVehCreatedBy) == kCreatedByMission) continue; // a street full of the car to be chased
        ++g_pool_cars;
        const int id = rd<int16_t>(e + kEntModel);
        const int rank = car_rank(id, static_cast<uint32_t>(rd<uint64_t>(e + kEntFlags) >> 4) & 0x1fu);
        const auto known = std::find_if(g_models.begin(), g_models.end(), [&](const Model& m) { return m.id == id; });
        if (known == g_models.end()) g_models.push_back({e, id, rank});
        else if (rank < known->rank) *known = {e, id, rank};
    }
    int best = 2;
    for (const Model& m : g_models) best = std::min(best, m.rank);
    if (best < 2) std::erase_if(g_models, [](const Model& m) { return m.rank == 2; });
}

struct Place {
    Rows m;
    int alpha;
    uint8_t colour1, colour2;
};

// The game draws `car` in each of the places. Everything touched is put back.
void draw_car(uint64_t car, const std::vector<Place>& places) {
    const uint64_t group = rd<uint64_t>(car + kEntGroup);
    const uint64_t node = rd<uint64_t>(group + kGroupNode);
    if (!node) return;
    if (check::on()) {
        if (rd<uint8_t>(car + kVehCreatedBy) == kCreatedByMission) check::bad("copies of a mission's car", "model %d, %zu copies", rd<int16_t>(car + kEntModel), places.size());
        static int s_none = 0;
        s_none = rd<float>(g_sym.car_density) == 0.0f ? s_none + 1 : 0;
        if (s_none > 600) check::bad("cars where the mission wants none", "%zu copies", places.size()); // they fade out
        for (const Place& p : places) check::copy_at("car", p.m[12], p.m[13]);
    }
    const check::Untouched body(car, kVehicleSize, "car"), nodes(node, 0xc0, "car's node"), clump(group, 0x40, "car's group");
    const auto modelling = rd<std::array<uint8_t, kNodeMatrices>>(node + kNodeModelling);
    const auto seats = rd<std::array<uint64_t, kVehSeats>>(car + kVehDriver);
    const uint32_t last_seen = rd<uint32_t>(car + kVehLastSeen);
    const uint8_t colour1 = rd<uint8_t>(car + kVehColour1), colour2 = rd<uint8_t>(car + kVehColour2);
    const int alpha = distance_alpha(group);

    wr(car + kVehDriver, std::array<uint64_t, kVehSeats>{}); // they are drawn where they really are
    const OwnElements own;
    int pass = 255;
    for (const Place& p : places) {
        write_rows(node + kNodeModelling, p.m);
        touch(node);
        set_distance_alpha(group, p.alpha);
        wr(car + kVehColour1, p.colour1);
        wr(car + kVehColour2, p.colour2);
        if ((p.alpha == 255) != (pass == 255)) g_cpu->call_nested(g_sym.set_pass_state, {p.alpha == 255 ? 1u : 4u});
        pass = p.alpha;
        g_cpu->call_nested(g_sym.render_one, {car});
    }
    if (pass != 255) g_cpu->call_nested(g_sym.set_pass_state, {1u});

    wr(car + kVehDriver, seats);
    wr(car + kVehLastSeen, last_seen);
    wr(car + kVehColour1, colour1);
    wr(car + kVehColour2, colour2);
    set_distance_alpha(group, alpha);
    wr(node + kNodeModelling, modelling);
    touch(node);
}

Rows place_rows(const PathWalker& w, float height) {
    const float flat = std::max(0.001f, std::hypot(w.fx, w.fy));
    const float rx = w.fy / flat, ry = -w.fx / flat; // to the right
    // up = right x forward
    return {rx, ry, 0.0f, 0.0f,
            w.fx, w.fy, w.fz, 0.0f,
            ry * w.fz, -rx * w.fz, rx * w.fy - ry * w.fx, 0.0f,
            w.x, w.y, w.z + height, 1.0f};
}

// Headlights towards the camera, tail lights away from it: the game's own coronas, one for each distant car.
struct Light {
    uint64_t id;
    uint32_t r, g, b, a;
    uint64_t pad = 0;
    float position[4];
    float size, distance, near_clip = 0.0f, roll = 1.5f;
};
static_assert(offsetof(Light, position) == 0x20 && offsetof(Light, size) == 0x30 && sizeof(Light) == 0x40);

constexpr uint64_t kLightId = 0x4c43530000ull;
int free_lights() { // or ours already: otherwise the ones lit now would take the place of the next frame's
    int free = 0;
    for (int i = 0; i < 56; ++i) {
        const uint64_t id = rd<uint64_t>(g_sym.coronas + i * 0x78u + 0x10);
        free += id == 0 || id - kLightId < kMostCars;
    }
    return free;
}

bool light(size_t index, const PathWalker& w, float height, const View& v, int alpha, float far_edge) {
    const float dx = v.x - w.x, dy = v.y - w.y, d = std::max(1.0f, std::hypot(dx, dy));
    const float facing = (dx * w.fx + dy * w.fy) / d;
    if (std::fabs(facing) < 0.25f || alpha <= 0) return false;
    const bool front = facing > 0.0f;
    const float k = std::min(1.0f, (std::fabs(facing) - 0.25f) * 2.0f) * static_cast<float>(alpha) / 255.0f;
    static Light l; // the game reads it
    l.id = kLightId + index;
    l.r = static_cast<uint32_t>((front ? 255.0f : 220.0f) * k);
    l.g = static_cast<uint32_t>((front ? 240.0f : 12.0f) * k);
    l.b = static_cast<uint32_t>((front ? 200.0f : 6.0f) * k);
    l.a = 255;
    const float along = front ? 2.2f : -2.4f;
    l.position[0] = w.x + w.fx * along;
    l.position[1] = w.y + w.fy * along;
    l.position[2] = w.z + w.fz * along + height;
    l.position[3] = 1.0f;
    l.size = (front ? 1.1f : 0.8f) * std::max(1.0f, d / 120.0f); // a light carries further than a car
    l.distance = far_edge * 1.1f;
    g_cpu->call_nested(g_sym.light_stub, {reinterpret_cast<uint64_t>(&l)});
    static const bool s_log = std::getenv("LCS_DIAG_DISTANT") != nullptr;
    static int s_n = 0;
    if (s_log && s_n++ % 1200 < 3) {
        for (int i = 0; i < 56; ++i) {
            const uint64_t c = g_sym.coronas + i * 0x78u;
            if (rd<uint64_t>(c + 0x10) != l.id) continue;
            std::printf("[Distant] light %zu %s at %.0f m, size %.2f, limit %.0f, colour %u %u %u, alpha %u of %u, flags %02x\n", index,
                        front ? "front" : "back", d, rd<float>(c + 0x28), rd<float>(c + 0x30), rd<uint8_t>(c + 0x3c), rd<uint8_t>(c + 0x3d),
                        rd<uint8_t>(c + 0x3e), rd<uint8_t>(c + 0x40), rd<uint8_t>(c + 0x3f), rd<uint8_t>(c + 0x44));
        }
    }
    return true;
}

bool in_view(const View& v, const PathWalker& w) {
    const float dx = w.x - v.x, dy = w.y - v.y, dz = w.z - v.z;
    return dx * v.fx + dy * v.fy + dz * v.fz > v.cos_half * std::sqrt(dx * dx + dy * dy + dz * dz);
}

bool forced_band(const char* name, WalkBand& b) { // "from,to" in metres, to look at them from near
    const char* e = std::getenv(name);
    return e && std::sscanf(e, "%f,%f", &b.near_edge, &b.far_edge) == 2;
}

// As many as the script lets the game have (SET_CAR_DENSITY_MULTIPLIER and the other).
size_t scaled(size_t n, uint64_t density) {
    return static_cast<size_t>(static_cast<float>(n) * std::clamp(rd<float>(density), 0.0f, 1.0f));
}
// Those over the number go away in half a second instead of at once.
template <class Walkers> void fade_out(Walkers& all, size_t wanted, float seconds) {
    for (size_t i = wanted; i < all.size(); ++i) {
        if (!all[i].alive) continue;
        all[i].age = std::min(all[i].age, 1.0f) - 2.0f * seconds;
        if (all[i].age <= 0.0f) all[i].alive = false;
    }
}

void tick_cars(const PathNetwork& net, const View& v, float seconds) {
    const int setting = lcs::settings::get().distant_traffic;
    find_cars();
    const size_t wanted = std::min({kMostCars, scaled(static_cast<size_t>(setting) * kMostCars / 100u, g_sym.car_density), g_models.size() * kMostAlike});
    if (g_models.empty()) {
        for (PathWalker& c : g_cars) c.alive = false;
        return;
    }
    fade_out(g_cars, wanted, seconds);

    WalkBand band{0, net.cars(), v.x, v.y, v.vx, v.vy};
    band.px = g_centre.x;
    band.py = g_centre.y;
    band.near_edge = std::max(kReach, LcsDistance::instance().traffic_outer_radius());
    band.far_edge = band.near_edge + 50.0f + 4.5f * static_cast<float>(setting);
    if (const float far_clip = LcsDistance::instance().last_far_clip(); far_clip > 1.0f) band.far_edge = std::min(band.far_edge, far_clip * 0.95f);
    static const bool s_forced = std::getenv("LCS_DISTANT_BAND") != nullptr;
    if (s_forced) forced_band("LCS_DISTANT_BAND", band);
    if (band.far_edge < band.near_edge + 2.0f * kFade) return;

    int born = 0; // a few a frame: a turned camera fills its view over a second
    for (size_t i = 0; i < wanted; ++i) {
        PathWalker& c = g_cars[i];
        if (c.alive) {
            // Behind another car: at its pace.
            float pace = 1.0f;
            for (size_t k = 0; k < wanted; ++k) {
                const PathWalker& o = g_cars[k];
                if (k == i || !o.alive || c.fx * o.fx + c.fy * o.fy < 0.5f) continue;
                const float dx = o.x - c.x, dy = o.y - c.y, ahead = dx * c.fx + dy * c.fy;
                if (ahead <= 0.0f || ahead > kGap || std::fabs(dx * c.fy - dy * c.fx) > 2.5f || std::fabs(o.z - c.z) > 4.0f) continue;
                if (ahead == 0.0f && k < i) continue;
                pace = std::min(pace, std::clamp((ahead - 7.0f) / (kGap - 7.0f), 0.0f, 1.0f));
            }
            move_walker(net, band, c, seconds * pace, g_rng);
            continue;
        }
        if (born == 4) continue;
        ++born;
        spawn_walker(net, band, c, g_rng);
        for (size_t k = 0; k < wanted && c.alive; ++k) {
            const PathWalker& o = g_cars[k];
            if (k != i && o.alive && std::hypot(o.x - c.x, o.y - c.y) < kGap) c.alive = false; // on top of another
        }
        c.speed = 8.0f + static_cast<float>(g_rng() % 700u) / 100.0f;
        c.side = kLane;
        // As the traffic near the player: a model and a paint that are on the streets now.
        c.look = g_models[g_rng() % g_models.size()].id;
        const uint64_t paint = g_models[g_rng() % g_models.size()].entity;
        c.colour1 = rd<uint8_t>(paint + kVehColour1);
        c.colour2 = rd<uint8_t>(paint + kVehColour2);
    }

    const int hour = g_sym.hours ? rd<uint8_t>(g_sym.hours) : 12;
    int lights = 0;
    if (hour >= 20 || hour < 7) {
        // The game's own lights blink: what they leave free goes down at once and up slowly, or the last ones here
        // would blink with them.
        static int s_room = 0, s_wait = 0;
        const int room = std::clamp(free_lights() - 6, 0, kMostLights);
        if (room <= s_room) {
            s_room = room;
            s_wait = 0;
        } else if (++s_wait >= 45) {
            ++s_room;
            s_wait = 30;
        }
        lights = s_room;
    }
    int lit = 0;
    if (lights > 0) { // the nearest ones
        static std::vector<size_t> s_seen;
        s_seen.clear();
        for (size_t i = 0; i < wanted; ++i) {
            if (g_cars[i].alive && in_view(v, g_cars[i])) s_seen.push_back(i);
        }
        const auto distance = [&](size_t i) { return std::hypot(g_cars[i].x - v.x, g_cars[i].y - v.y); };
        std::sort(s_seen.begin(), s_seen.end(), [&](size_t a, size_t b) { return distance(a) < distance(b); });
        for (const size_t i : s_seen) {
            if (lit == lights) break;
            lit += light(i, g_cars[i], 0.6f, v, ring_alpha(distance(i), band.near_edge, band.far_edge), band.far_edge);
        }
    }
    if (static const bool s_lights = std::getenv("LCS_DIAG_DISTANT") != nullptr; s_lights && lights > 0) {
        static int s_n = 0, s_least = 99, s_most = 0, s_before = 0, s_swings = 0;
        s_least = std::min(s_least, lit);
        s_most = std::max(s_most, lit);
        s_swings += std::abs(lit - s_before) > 1;
        s_before = lit;
        if (++s_n % 60 == 0) {
            std::printf("[Distant] lights over 60 frames: %d to %d, %d jumps of more than one\n", s_least, s_most, s_swings);
            s_least = 99;
            s_most = s_swings = 0;
        }
    }
    static std::vector<Place> s_places;
    size_t drawn = 0;
    for (const Model& m : g_models) {
        s_places.clear();
        const float height = std::clamp(rd<float>(m.entity + kCarHeight), 0.2f, 3.0f);
        for (size_t i = 0; i < g_cars.size(); ++i) {
            PathWalker& c = g_cars[i];
            if (!c.alive) continue;
            if (std::none_of(g_models.begin(), g_models.end(), [&](const Model& k) { return k.id == c.look; })) {
                c.look = g_models[i % g_models.size()].id; // that model has left the streets
            }
            if (c.look != m.id || !in_view(v, c)) continue;
            const int alpha = std::min(ring_alpha(std::hypot(c.x - v.x, c.y - v.y), band.near_edge, band.far_edge), age_alpha(c));
            if (alpha <= 0) continue;
            s_places.push_back({place_rows(c, height), alpha, c.colour1, c.colour2});
        }
        // The opaque ones first: the pass state changes at most once.
        std::stable_sort(s_places.begin(), s_places.end(), [](const Place& a, const Place& b) { return a.alpha > b.alpha; });
        if (!s_places.empty()) draw_car(m.entity, s_places);
        drawn += s_places.size();
    }

    static const bool s_log = std::getenv("LCS_DIAG_DISTANT") != nullptr;
    static int s_frame = 0;
    if (s_log && s_frame++ % 120 == 0) {
        const auto alive = std::count_if(g_cars.begin(), g_cars.end(), [](const PathWalker& c) { return c.alive; });
        std::printf("[Distant] cars: %d of %zu alive, %zu drawn, %zu models of %d cars, ring %.0f-%.0f m, network %d + %d, hour %d, %d coronas free, %d lights\n",
                    static_cast<int>(alive), wanted, drawn, g_models.size(), g_pool_cars, band.near_edge, band.far_edge, net.cars(),
                    net.all() - net.cars(), hour, free_lights(), lit);
    }
}

// The people. A body is a civilian of the game's pool, in whatever state: only its meshes are used.
struct Body {
    uint64_t entity;
    int id;
    uint32_t type;
};
struct Watch { // a walk cycle being taken, or taken
    WalkCycle cycle;
    uint64_t from = 0;
    float x = 0.0f, y = 0.0f;
};
std::vector<Body> g_bodies;           // this frame's, one for each model that has its cycle
std::map<int, Watch> g_cycles;        // by model
int g_pool_people = 0, g_to_real = 0, g_from_real = 0;
uint32_t g_people_frame = 0; // when g_bodies and g_people were last seen to
bool g_fresh = false;        // seen to since the last CPopulation::Update
constexpr float kWaiting = 18.0f; // metres inside the edge where one waits to become real

struct Bones {
    uint64_t at = 0;
    size_t count = 0;
};
Bones bones_of(uint64_t group) {
    const uint64_t tree = group ? g_cpu->call_nested(g_sym.anim_tree, {group}) : 0;
    if (!tree) return {};
    const int32_t n = rd<int32_t>(tree + kTreeBones);
    const uint64_t at = rd<uint64_t>(tree + kTreeMatrices);
    return at && n > 0 && n <= 64 ? Bones{at, static_cast<size_t>(n)} : Bones{};
}

bool civilian(uint64_t e) {
    if (rd<uint64_t>(e) != g_sym.civilian_vtable || !rd<uint64_t>(e + kEntGroup)) return false;
    const uint32_t type = rd<uint32_t>(e + kPedType);
    const int id = rd<int16_t>(e + kEntModel);
    if (id >= kFirstCharacter && id <= kLastCharacter) return false; // somebody of the story, also after the mission
    return (type == kTypeCivMale || type == kTypeCivFemale) && rd<uint8_t>(e + kPedCreatedBy) != kCreatedByMission;
}
bool strolling(uint64_t e) {
    return !rd<uint8_t>(e + kPedInVehicle) && rd<uint32_t>(e + kPedState) == kStateWander && rd<uint32_t>(e + kPedMoveState) == kMoveWalk;
}

// Takes one more pose of `e`. False when its bones are not this frame's: the game moves only those of the ones it draws.
bool watch(Watch& w, uint64_t e, float seconds) {
    const uint64_t group = rd<uint64_t>(e + kEntGroup), node = rd<uint64_t>(group + kGroupNode);
    const Bones bones = bones_of(group);
    if (!node || !bones.count) return false;
    const auto place = rd<Mat>(node + kNodeModelling);
    const Mat back = undo(place);
    static std::vector<Mat> s_pose;
    s_pose.resize(bones.count);
    std::memcpy(s_pose.data(), reinterpret_cast<const void*>(bones.at), bones.count * sizeof(Mat));
    for (Mat& m : s_pose) m = after(m, back);
    const float way = std::hypot(place[12] - w.x, place[13] - w.y);
    const bool same = w.from == e, fresh = std::hypot(s_pose[0][12], s_pose[0][13]) < 0.35f;
    w.from = fresh ? e : 0;
    w.x = place[12];
    w.y = place[13];
    if (!fresh || !same || way > 3.0f * seconds + 0.05f) w.cycle.restart();
    else w.cycle.add(seconds, way, s_pose);
    return fresh;
}

void find_people(float seconds, const View& v) {
    g_bodies.clear();
    g_pool_people = 0;
    const Pool p = pool(g_sym.ped_pool);
    static std::vector<int> s_watched; // one of each model a frame
    s_watched.clear();
    for (int32_t i = 0; i < p.size; ++i) {
        if (rd<uint8_t>(p.used + static_cast<uint64_t>(i)) & 0x80u) continue;
        const uint64_t e = p.objects + static_cast<uint64_t>(i) * kPedSize;
        if (!civilian(e)) continue;
        ++g_pool_people;
        const int id = rd<int16_t>(e + kEntModel);
        Watch& w = g_cycles[id];
        if (w.cycle.ready()) {
            const uint32_t state = rd<uint32_t>(e + kPedState);
            if (state == kStateDie || state == kStateDead) continue; // it may have lost a part
            if (std::none_of(g_bodies.begin(), g_bodies.end(), [&](const Body& b) { return b.id == id; })) {
                if (bones_of(rd<uint64_t>(e + kEntGroup)).count == w.cycle.bones()) g_bodies.push_back({e, id, rd<uint32_t>(e + kPedType)});
            }
            continue;
        }
        if (seconds <= 0.0f || !strolling(e) || std::find(s_watched.begin(), s_watched.end(), id) != s_watched.end()) continue;
        if (w.from && w.from != e) {
            // Stay with the one being watched while it is there, walking and seen.
            const uint64_t index = (w.from - p.objects) / kPedSize;
            if (index < static_cast<uint64_t>(p.size) && !(rd<uint8_t>(p.used + index) & 0x80u) && rd<int16_t>(w.from + kEntModel) == id && civilian(w.from) && strolling(w.from)) continue;
        }
        PathWalker at;
        at.x = rd<float>(e + kEntMatrix + 0x30);
        at.y = rd<float>(e + kEntMatrix + 0x34);
        at.z = rd<float>(e + kEntMatrix + 0x38);
        if (!in_view(v, at)) {
            if (w.from == e) w.from = 0;
            continue;
        }
        if (watch(w, e, seconds)) s_watched.push_back(id);
    }
}

// The game draws this body once for each of the places, walking. Everything touched is put back.
struct Pose {
    Mat m;
    int alpha;
    float phase;
};
void draw_person(const Body& body, const WalkCycle& cycle, const std::vector<Pose>& places) {
    const uint64_t e = body.entity, group = rd<uint64_t>(e + kEntGroup), node = rd<uint64_t>(group + kGroupNode);
    const Bones bones = bones_of(group);
    if (!node || bones.count != cycle.bones()) return;
    if (check::on()) {
        const int id = rd<int16_t>(e + kEntModel);
        if (id >= kFirstCharacter && id <= kLastCharacter) check::bad("copies of a character", "model %d, %zu copies", id, places.size());
        static int s_none = 0;
        s_none = rd<float>(g_sym.ped_density) == 0.0f ? s_none + 1 : 0;
        if (s_none > 600) check::bad("people where the mission wants none", "%zu copies", places.size()); // they fade out
        for (const Pose& p : places) check::copy_at("person", p.m[12], p.m[13]);
    }
    const check::Untouched whole(e, kPedSize, "person"), nodes(node, 0xc0, "person's node"), clump(group, 0x40, "person's group");
    const auto modelling = rd<std::array<uint8_t, kNodeMatrices>>(node + kNodeModelling);
    const auto position = rd<std::array<float, 3>>(e + kEntMatrix + 0x30);
    const uint64_t weapon = rd<uint64_t>(e + kPedWeaponObject);
    const uint32_t state = rd<uint32_t>(e + kPedState);
    const uint8_t in_vehicle = rd<uint8_t>(e + kPedInVehicle);
    const int32_t group_alpha = rd<int32_t>(group + kGroupAlpha);
    const int alpha = distance_alpha(group);
    static std::vector<Mat> s_saved, s_pose;
    s_saved.resize(bones.count);
    s_pose.resize(bones.count);
    std::memcpy(s_saved.data(), reinterpret_cast<const void*>(bones.at), bones.count * sizeof(Mat));

    wr<uint64_t>(e + kPedWeaponObject, 0);
    wr<uint32_t>(e + kPedState, kStateWander);
    wr<uint8_t>(e + kPedInVehicle, 0);
    const OwnElements own;
    int pass = 255;
    for (const Pose& p : places) {
        const Mat* from = cycle.pose(p.phase);
        for (size_t b = 0; b < bones.count; ++b) s_pose[b] = after(from[b], p.m);
        std::memcpy(reinterpret_cast<void*>(bones.at), s_pose.data(), bones.count * sizeof(Mat));
        write_rows(node + kNodeModelling, p.m);
        touch(node);
        wr(e + kEntMatrix + 0x30, std::array<float, 3>{p.m[12], p.m[13], p.m[14]}); // the lights near it
        wr<int32_t>(group + kGroupAlpha, p.alpha);
        set_distance_alpha(group, p.alpha);
        if ((p.alpha == 255) != (pass == 255)) g_cpu->call_nested(g_sym.set_pass_state, {p.alpha == 255 ? 1u : 4u});
        pass = p.alpha;
        g_cpu->call_nested(g_sym.render_one, {e});
    }
    if (pass != 255) g_cpu->call_nested(g_sym.set_pass_state, {1u});

    std::memcpy(reinterpret_cast<void*>(bones.at), s_saved.data(), bones.count * sizeof(Mat));
    wr(e + kPedWeaponObject, weapon);
    wr(e + kPedState, state);
    wr(e + kPedInVehicle, in_vehicle);
    wr(e + kEntMatrix + 0x30, position);
    wr(group + kGroupAlpha, group_alpha);
    set_distance_alpha(group, alpha);
    wr(node + kNodeModelling, modelling);
    touch(node);
}

struct Crowd {
    size_t wanted = 0;
    WalkBand band;
    bool handed = false; // world.crowd_bands
    bool room = false;   // for the ring
};
Crowd crowd(const PathNetwork& net, const View& v) {
    const auto& s = lcs::settings::get();
    Crowd c;
    c.wanted = std::min({kMostPeople, scaled(static_cast<size_t>(std::max(0, s.distant_crowds)) * kMostPeople / 100u, g_sym.ped_density), g_bodies.size() * kMostAlike});
    // With the camera away from the player nobody changes sides: the game makes and removes people around the player.
    c.handed = s.crowd_bands != 0 && std::hypot(v.x - g_centre.x, v.y - g_centre.y) < kTogether;
    c.band = {net.cars(), net.all(), v.x, v.y, v.vx, v.vy};
    c.band.px = g_centre.x;
    c.band.py = g_centre.y;
    c.band.near_edge = std::max(kReach, LcsDistance::instance().people_outer_radius(c.handed));
    c.band.far_edge = c.band.near_edge + 60.0f + 1.4f * static_cast<float>(s.distant_crowds);
    if (const float far_clip = LcsDistance::instance().last_far_clip(); far_clip > 1.0f) c.band.far_edge = std::min(c.band.far_edge, far_clip * 0.95f);
    static const bool s_forced = std::getenv("LCS_CROWD_BAND") != nullptr;
    if (s_forced) forced_band("LCS_CROWD_BAND", c.band);
    c.room = c.band.far_edge >= c.band.near_edge + 2.0f * kFade;
    return c;
}

void dress(Person& p, const Body& b) {
    p.look = b.id;
    p.speed = std::clamp(g_cycles[b.id].cycle.speed(), 0.6f, 2.2f);
}

void turn_back(const PathNetwork& net, Person& p) {
    std::swap(p.from, p.to);
    p.t = 1.0f - p.t;
    p.side = -p.side; // the same place on the pavement
    face_link(net, p);
    place_on_link(net, p, 1.0f);
    p.turned = 4.0f;
}

void tick_people(const PathNetwork& net, const View& v, float seconds) {
    find_people(seconds, v);
    g_people_frame = rd<uint32_t>(g_sym.frame);
    const Crowd c = crowd(net, v);
    if (g_bodies.empty() || !c.room) {
        for (Person& p : g_people) p.alive = false;
        return;
    }
    fade_out(g_people, c.wanted, seconds);
    g_fresh = c.wanted > 0;

    WalkBand live = c.band; // where they may be: with the hand-over they wait a little inside the edge
    if (c.handed) live.near_edge -= kWaiting;
    int born = 0;
    for (size_t i = 0; i < c.wanted; ++i) {
        Person& p = g_people[i];
        if (p.alive) {
            move_walker(net, live, p, seconds, g_rng);
            p.phase += seconds;
            p.turned -= seconds;
            if (c.handed && p.alive && p.turned <= 0.0f && p.age > 1.0f) {
                const float dx = p.x - v.x, dy = p.y - v.y;
                if (std::hypot(dx, dy) < c.band.near_edge - 6.0f && dx * p.fx + dy * p.fy < 0.0f) turn_back(net, p); // no room for it
            }
            continue;
        }
        if (born == 4) continue;
        ++born;
        spawn_walker(net, c.band, p, g_rng);
        p.side = static_cast<float>(g_rng() % 260u) / 100.0f - 1.3f;
        p.turning = kPedTurning;
        p.phase = static_cast<float>(g_rng() % 1000u) / 500.0f;
        p.turned = 0.0f;
        dress(p, g_bodies[g_rng() % g_bodies.size()]);
    }

    const float lod = rd<float>(g_sym.ped_lod);
    wr(g_sym.ped_lod, 1.0e9f); // RenderPedCB draws nobody further than this
    static std::vector<Pose> s_places;
    size_t drawn = 0;
    for (size_t k = 0; k < g_bodies.size(); ++k) {
        const Body& b = g_bodies[k];
        s_places.clear();
        for (size_t i = 0; i < g_people.size(); ++i) {
            Person& p = g_people[i];
            if (!p.alive) continue;
            if (std::none_of(g_bodies.begin(), g_bodies.end(), [&](const Body& o) { return o.id == p.look; })) dress(p, g_bodies[i % g_bodies.size()]);
            if (p.look != b.id || !in_view(v, p)) continue;
            const float d = std::hypot(p.x - v.x, p.y - v.y);
            const int alpha = std::min(ring_alpha(d, c.handed ? 0.0f : c.band.near_edge, c.band.far_edge), age_alpha(p));
            if (alpha <= 0) continue;
            PathWalker level = p;
            const float flat = std::max(0.001f, std::hypot(p.fx, p.fy));
            level.fx = p.fx / flat;
            level.fy = p.fy / flat;
            level.fz = 0.0f;
            s_places.push_back({place_rows(level, kPedHeight), alpha, p.phase});
        }
        std::stable_sort(s_places.begin(), s_places.end(), [](const Pose& x, const Pose& y) { return x.alpha > y.alpha; });
        if (!s_places.empty()) draw_person(b, g_cycles[b.id].cycle, s_places);
        drawn += s_places.size();
    }
    wr(g_sym.ped_lod, lod);

    static const bool s_log = std::getenv("LCS_DIAG_DISTANT") != nullptr;
    static int s_frame = 0;
    if (s_log && s_frame++ % 120 == 0) {
        const auto alive = std::count_if(g_people.begin(), g_people.end(), [](const Person& p) { return p.alive; });
        std::printf("[Distant] people: %d of %zu alive, %zu drawn, %zu bodies of %d civilians, ring %.0f-%.0f m, handed over %d / %d\n",
                    static_cast<int>(alive), c.wanted, drawn, g_bodies.size(), g_pool_people, c.band.near_edge, c.band.far_edge, g_to_real, g_from_real);
        for (const auto& [id, w] : g_cycles) {
            if (w.cycle.ready() && s_frame % 1200 == 1) std::printf("[Distant] model %d walks in %.2f s at %.2f m/s, %zu bones\n", id, w.cycle.seconds(), w.cycle.speed(), w.cycle.bones());
        }
    }
}

// The pavement link nearest to a place, for one that was walking there.
bool join_link(const PathNetwork& net, Person& p, float x, float y, float z, float fx, float fy) {
    constexpr float kFar = 3.0f; // from any link: it stays a real one
    float best = kFar;
    for (int i = net.cars(); i < net.all(); ++i) {
        const auto a = net.node(i);
        if (!PathNetwork::usable(a) || std::fabs(a.x - x) > 60.0f || std::fabs(a.y - y) > 60.0f || std::fabs(a.z - z) > 8.0f) continue;
        for (uint32_t k = 0; k < a.links; ++k) {
            const int j = net.neighbour(a, k);
            if (j < net.cars() || j >= net.all()) continue;
            const auto b = net.node(j);
            const float dx = b.x - a.x, dy = b.y - a.y, len2 = dx * dx + dy * dy;
            if (len2 < 1.0f || !PathNetwork::usable(b) || dx * fx + dy * fy <= 0.0f) continue; // the way it is going
            const float t = std::clamp(((x - a.x) * dx + (y - a.y) * dy) / len2, 0.0f, 1.0f), len = std::sqrt(len2);
            const float side = ((x - a.x) * dy - (y - a.y) * dx) / len;
            const float off = std::hypot(a.x + dx * t - x, a.y + dy * t - y);
            if (off >= best) continue;
            best = off;
            p.from = i;
            p.to = j;
            p.t = t;
            p.side = side;
        }
    }
    if (best >= kFar) return false;
    face_link(net, p);
    place_on_link(net, p, 1.0f);
    return true;
}

// The game goes on somewhere else, or somewhere without a street: everybody anew.
void forget() {
    for (PathWalker& c : g_cars) c.alive = false;
    for (Person& p : g_people) p.alive = false;
    g_bodies.clear();
    for (auto& [id, w] : g_cycles) w.from = 0;
    g_fresh = false;
}

// Before CPopulation::Update(more), with world.crowd_bands: who has crossed the edge changes sides. One of each a frame.
void on_population(bool more) {
    const auto& s = lcs::settings::get();
    if (check::on()) {
        check::follow(pool(g_sym.ped_pool));
        check::count_people(pool(g_sym.ped_pool));
    }
    // What was drawn in the last frame counts only once: after a load, a scene or a door it says nothing about now.
    const bool fresh = g_fresh;
    g_fresh = false;
    if (!fresh || s.crowd_bands == 0 || s.distant_crowds <= 0) return;
    if ((g_sym.area && rd<int32_t>(g_sym.area) != 0) || (g_sym.cutscene && rd<uint8_t>(g_sym.cutscene))) return;
    if (rd<uint8_t>(g_sym.cutscene_processing)) return;
    if (const Spot now = centre_of_world(); std::hypot(now.x - g_centre.x, now.y - g_centre.y) > kJump) return;
    const PathNetwork net(rd<uint64_t>(g_sym.paths));
    if (!net) return;
    const View v = view();
    const Crowd c = crowd(net, v);
    if (!c.wanted || !c.room || !c.handed) return;
    static const bool s_log = std::getenv("LCS_DIAG_DISTANT") != nullptr;
    const Pool p = pool(g_sym.ped_pool);
    static struct { uint64_t entity = 0; float x = 0.0f, y = 0.0f, z = 0.0f, heading = 0.0f; int frames = 0; } s_last;
    if (s_log && s_last.entity && ++s_last.frames % 30 == 0) {
        const auto q = rd<std::array<float, 3>>(s_last.entity + kEntMatrix + 0x30);
        std::printf("[Distant] that one, %d frames later: %.1f m further on, %.2f up, state %u / %u, heading %.2f -> %.2f\n", s_last.frames, std::hypot(q[0] - s_last.x, q[1] - s_last.y),
                    q[2] - s_last.z, rd<uint32_t>(s_last.entity + kPedState), rd<uint32_t>(s_last.entity + kPedMoveState), s_last.heading, rd<float>(s_last.entity + kPedHeading));
        if (s_last.frames == 180) s_last.entity = 0;
    }

    static struct { uint64_t entity = 0; float x = 0.0f, y = 0.0f; int frames = 0; } s_other;
    if (s_log && !s_other.entity) {
        for (int32_t i = 0; i < p.size && !s_other.entity; ++i) {
            if (rd<uint8_t>(p.used + static_cast<uint64_t>(i)) & 0x80u) continue;
            const uint64_t e = p.objects + static_cast<uint64_t>(i) * kPedSize;
            if (e == s_last.entity || !civilian(e) || !strolling(e)) continue;
            const auto q = rd<std::array<float, 3>>(e + kEntMatrix + 0x30);
            if (const float d = std::hypot(q[0] - v.x, q[1] - v.y); d > 45.0f && d < 85.0f) s_other = {e, q[0], q[1], 0};
        }
    } else if (s_log && ++s_other.frames == 180) {
        const auto q = rd<std::array<float, 3>>(s_other.entity + kEntMatrix + 0x30);
        std::printf("[Distant] one of the game's, 180 frames later: %.1f m further on, model %d, state %u\n", std::hypot(q[0] - s_other.x, q[1] - s_other.y),
                    rd<int16_t>(s_other.entity + kEntModel), rd<uint32_t>(s_other.entity + kPedState));
        s_other.entity = 0;
    }

    int32_t free = 0;
    uint64_t leaving = 0;
    for (int32_t i = 0; i < p.size; ++i) {
        if (rd<uint8_t>(p.used + static_cast<uint64_t>(i)) & 0x80u) { ++free; continue; }
        const uint64_t e = p.objects + static_cast<uint64_t>(i) * kPedSize;
        if (leaving || !civilian(e) || !strolling(e) || rd<uint8_t>(e + kPedStays) & 1u) continue;
        const auto q = rd<std::array<float, 3>>(e + kEntMatrix + 0x30);
        const int id = rd<int16_t>(e + kEntModel);
        if (c.band.nearest(q[0], q[1]) < c.band.near_edge + 10.0f || !g_cycles[id].cycle.ready()) continue;
        // The last one with this body stays: without it nobody could be drawn with it.
        if (std::any_of(g_bodies.begin(), g_bodies.end(), [&](const Body& b) { return b.entity == e; })) continue;
        leaving = e;
    }
    if (leaving) {
        Person* place = nullptr;
        for (size_t i = 0; i < c.wanted; ++i) {
            Person& o = g_people[i];
            if (!o.alive) { place = &o; break; }
            PathWalker seen = o;
            if (!in_view(v, seen) && (!place || std::hypot(o.x - v.x, o.y - v.y) > std::hypot(place->x - v.x, place->y - v.y))) place = &o;
        }
        const auto m = rd<Mat>(leaving + kEntMatrix);
        Person now;
        if (place && join_link(net, now, m[12], m[13], m[14] - kPedHeight, m[4], m[5])) {
            const int id = rd<int16_t>(leaving + kEntModel);
            now.alive = true;
            now.age = 1.0f;
            now.turning = kPedTurning;
            now.look = id;
            now.speed = std::clamp(g_cycles[id].cycle.speed(), 0.6f, 2.2f);
            *place = now;
            if (check::on()) {
                const Spot who = centre_of_world();
                if (const float d = std::hypot(m[12] - who.x, m[13] - who.y); d < check::allowed()) check::bad("one near the player taken away", "%.0f m away", d);
                if (rd<uint8_t>(leaving + kPedStays) & 1u) check::bad("one that has to stay taken away", "model %d", id);
            }
            if (s_log && g_from_real < 12) std::printf("[Distant] real -> distant: model %d at %.1f %.1f, now %.1f %.1f, %.0f m away\n", id, m[12], m[13], now.x, now.y, std::hypot(now.x - v.x, now.y - v.y));
            g_cpu->call_nested(g_sym.remove_ped, {leaving});
            ++g_from_real;
        }
    }

    // As the game's own new ones, and not while a rampage asks for one kind only.
    if (free < 20 || !more || rd<uint8_t>(g_sym.block_peds) || rd<int32_t>(g_sym.only_type) >= 0) return;
    for (size_t i = 0; i < c.wanted; ++i) {
        Person& w = g_people[i];
        if (!w.alive || w.age < 1.0f) continue;
        const float d = c.band.nearest(w.x, w.y);
        if (d > c.band.near_edge || d < c.band.near_edge - kWaiting - 5.0f) continue;
        const auto body = std::find_if(g_bodies.begin(), g_bodies.end(), [&](const Body& b) { return b.id == w.look; });
        if (body == g_bodies.end()) continue;
        // AddPed takes for granted that the model is in memory: with somebody alive wearing it, it is.
        const uint64_t index = (body->entity - p.objects) / kPedSize;
        if (index >= static_cast<uint64_t>(p.size) || (rd<uint8_t>(p.used + index) & 0x80u) || !civilian(body->entity) || rd<int16_t>(body->entity + kEntModel) != body->id) continue;
        alignas(16) static float s_place[4]; // the game reads it
        s_place[0] = w.x;
        s_place[1] = w.y;
        s_place[2] = w.z + kPedHeight;
        s_place[3] = 1.0f;
        if (check::on()) {
            const Spot who = centre_of_world();
            const float d = std::hypot(w.x - who.x, w.y - who.y);
            if (d < check::allowed()) check::bad("one appears near the player", "%.0f m away", d);
            const uint32_t now = rd<uint32_t>(g_sym.frame);
            if (now - g_people_frame > 2u) check::bad("swap from an old frame", "%u frames ago", now - g_people_frame);
            if (rd<float>(g_sym.ped_density) == 0.0f) check::bad("swap where the mission wants nobody", "model %d", body->id);
            if (rd<uint8_t>(g_sym.block_peds)) check::bad("swap in a frame without new people", "model %d", body->id);
            if (rd<uint8_t>(g_sym.cutscene_processing)) check::bad("swap in a cutscene", "model %d", body->id);
        }
        const uint64_t e = g_cpu->call_nested(g_sym.add_ped, {body->type, static_cast<uint64_t>(w.look), reinterpret_cast<uint64_t>(s_place), 0, 0});
        if (!e) return;
        const float flat = std::max(0.001f, std::hypot(w.fx, w.fy)), fx = w.fx / flat, fy = w.fy / flat;
        const float heading = std::atan2(-fx, fy);
        wr(e + kPedHeading, heading);
        wr(e + kPedHeadingWanted, heading);
        write_rows(e + kEntMatrix, {fy, -fx, 0.0f, 0.0f, fx, fy, 0.0f, 0.0f, 0.0f, 0.0f, 1.0f, 0.0f, s_place[0], s_place[1], s_place[2], 1.0f});
        // CPathFind's eight directions: 0 is north, then clockwise.
        const int direction = static_cast<int>(std::lround(std::atan2(fx, fy) / 0.78539816f)) & 7;
        g_cpu->call_nested(g_sym.wander, {e, static_cast<uint64_t>(direction)});
        if (s_log && g_to_real < 12) std::printf("[Distant] distant -> real: model %d at %.1f %.1f, %.0f m away, state %u\n", w.look, w.x, w.y, std::hypot(w.x - v.x, w.y - v.y), rd<uint32_t>(e + kPedState));
        if (s_log && !s_last.entity) s_last = {e, w.x, w.y, s_place[2], heading, 0};
        if (check::on() && check::g_followed.size() < 64) {
            ++check::g_followed_all;
            check::g_followed.push_back({e, w.look, w.x, w.y, s_place[2], rd<float>(e + 0x5a0), 0, false, false});
        }
        w.alive = false;
        ++g_to_real;
        return;
    }
}

// LCS_DIAG_CLONE=1: the first car near the camera once more, eight metres to its right, to check the drawing by itself.
void clone_nearest(const View& v) {
    const Pool p = pool(g_sym.vehicle_pool);
    uint64_t best = 0;
    float best_d = 60.0f;
    for (int32_t i = 0; i < p.size; ++i) {
        if (rd<uint8_t>(p.used + static_cast<uint64_t>(i)) & 0x80u) continue;
        const uint64_t e = p.objects + static_cast<uint64_t>(i) * kVehicleSize;
        if (rd<uint64_t>(e) != g_sym.automobile_vtable || !rd<uint64_t>(e + kEntGroup)) continue;
        const auto q = rd<std::array<float, 3>>(e + kEntMatrix + 0x30);
        const float dx = q[0] - v.x, dy = q[1] - v.y, d = std::hypot(dx, dy);
        if (d < best_d && dx * v.vx + dy * v.vy > 0.7f * d) { best = e; best_d = d; }
    }
    if (!best) return;
    const auto m = rd<Rows>(best + kEntMatrix);
    std::vector<Place> places;
    Rows beside = m;
    for (int k = 0; k < 3; ++k) beside[12 + k] += 4.0f * m[k];
    beside[15] = 1.0f;
    places.push_back({beside, 255, 3, 3});
    draw_car(best, places);
    static int s_frame = 0;
    if (s_frame++ % 60 == 0) {
        std::printf("[Clone] model %d at %.1f %.1f %.1f, %.0f m away, drawn again at %.1f %.1f\n", rd<int16_t>(best + kEntModel),
                    m[12], m[13], m[14], best_d, beside[12], beside[13]);
    }
}

void on_vehicles_drawn() {
    static const bool s_clone = std::getenv("LCS_DIAG_CLONE") != nullptr;
    const auto& s = lcs::settings::get();
    if (!s_clone && s.distant_traffic <= 0 && s.distant_crowds <= 0) return;
    if (g_sym.shadow_pass && rd<uint8_t>(g_sym.shadow_pass)) return; // the shadow maps: only what is near
    if ((g_sym.area && rd<int32_t>(g_sym.area) != 0) || (g_sym.cutscene && rd<uint8_t>(g_sym.cutscene))) {
        forget();
        return;
    }
    const View v = view();
    const Spot before = g_centre;
    g_centre = centre_of_world();
    if (std::hypot(g_centre.x - before.x, g_centre.y - before.y) > kJump) forget();
    g_elements_used = 0;
    if (s_clone) clone_nearest(v);
    if (s.distant_traffic <= 0 && s.distant_crowds <= 0) return;
    const PathNetwork net(rd<uint64_t>(g_sym.paths));
    if (!net) return;
    const bool paused = g_sym.user_pause && rd<uint8_t>(g_sym.user_pause);
    const float seconds = paused ? 0.0f : std::clamp(rd<float>(g_sym.time_step), 0.0f, 5.0f) / 50.0f;
    const auto t0 = std::chrono::steady_clock::now();
    if (s.distant_traffic > 0) tick_cars(net, v, seconds);
    if (s.distant_crowds > 0) tick_people(net, v, seconds);
    static const bool s_log = std::getenv("LCS_DIAG_DISTANT") != nullptr;
    if (s_log) {
        static double s_ms = 0.0;
        static int s_frames = 0;
        s_ms += std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
        if (++s_frames == 240) {
            std::printf("[Distant] %.2f ms a frame\n", s_ms / s_frames);
            s_ms = 0.0;
            s_frames = 0;
        }
    }
}

} // namespace

bool nearest_distant_person(float x, float y, float out[3]) {
    float best = 1.0e9f;
    for (const Person& p : g_people) {
        if (const float d = std::hypot(p.x - x, p.y - y); p.alive && d < best) {
            best = d;
            out[0] = p.x;
            out[1] = p.y;
            out[2] = p.z + kPedHeight;
        }
    }
    return best < 1.0e9f;
}

uint64_t nearest_swapped_person(float x, float y) {
    float best = 1.0e9f;
    uint64_t who = 0;
    for (const check::Followed& f : check::g_followed) {
        const auto q = rd<std::array<float, 3>>(f.entity + kEntMatrix + 0x30);
        if (const float d = std::hypot(q[0] - x, q[1] - y); !f.dead && d < best) {
            best = d;
            who = f.entity;
        }
    }
    return who;
}

void distant_check_report(const char* label) {
    int all = 0;
    for (const auto& [what, n] : check::g_bad) all += n;
    std::printf("[DistantCheck] %s: %d bad, %zu copies drawn, nearest %.0f m, swaps %d in / %d out, of %d followed %d hurt %d dead %d gone\n", label, all,
                check::g_drawn, check::g_nearest, g_to_real, g_from_real, check::g_followed_all, check::g_hurt, check::g_dead, check::g_gone);
    for (const auto& [what, n] : check::g_bad) std::printf("[DistantCheck]   %s: %d\n", what.c_str(), n);
    std::fflush(stdout);
    check::g_bad.clear();
    check::g_changed.clear();
    check::g_nearest = 1.0e9f;
    check::g_drawn = 0;
    g_to_real = g_from_real = 0;
    check::g_followed_all = check::g_hurt = check::g_dead = check::g_gone = 0;
}

void install_distant_life(const lcs::cpu::ElfImage& image_game, lcs::cpu::DynarmicCore& cpu) {
    g_cpu = &cpu;
    const uint64_t bias = image_game.get_load_bias();
    g_sym.render_one = image_game.find_symbol("_ZN9CRenderer16RenderOneNonRoadEP7CEntity");
    g_sym.set_pass_state = image_game.find_symbol("_Z12SetPassState11E_PassState");
    g_sym.automobile_vtable = image_game.find_symbol("_ZTV11CAutomobile");
    g_sym.camera = image_game.find_symbol("TheCamera");
    g_sym.paths = image_game.find_symbol("gpThePaths");
    g_sym.time_step = image_game.find_symbol("_ZN6CTimer12ms_fTimeStepE");
    g_sym.user_pause = image_game.find_symbol("_ZN6CTimer11m_UserPauseE");
    g_sym.area = image_game.find_symbol("_ZN5CGame8currAreaE");
    g_sym.cutscene = image_game.find_symbol("_ZN12CCutsceneMgr10ms_runningE");
    g_sym.shadow_pass = image_game.find_symbol("_ZN15CDynamicShadows9s_bActiveE");
    g_sym.fov = image_game.find_symbol("_ZN5CDraw7ms_fFOVE");
    g_sym.hours = image_game.find_symbol("_ZN6CClock18ms_nGameClockHoursE");
    g_sym.coronas = image_game.find_symbol("_ZN8CCoronas8aCoronasE");
    const uint64_t corona = image_game.find_symbol("_ZN8CCoronas14RegisterCoronaEmhhhhRK7CVectorffhhhhhfbf");
    g_sym.civilian_vtable = image_game.find_symbol("_ZTV12CCivilianPed");
    g_sym.anim_tree = image_game.find_symbol("_Z31GetAnimTreeFromSkinElementGroupP15RslElementGroup");
    g_sym.ped_lod = image_game.find_symbol("_ZN21CVisibilityComponents13ms_pedLodDistE");
    g_sym.add_ped = image_game.find_symbol("_ZN11CPopulation6AddPedE8ePedTypejRK7CVectorib");
    g_sym.remove_ped = image_game.find_symbol("_ZN11CPopulation9RemovePedEP4CPed");
    g_sym.wander = image_game.find_symbol("_ZN4CPed13SetWanderPathEa");
    g_sym.centre = image_game.find_symbol("_Z23FindPlayerCentreOfWorldi");
    g_sym.player_in_focus = image_game.find_symbol("_ZN6CWorld13PlayerInFocusE");
    g_sym.ped_density = image_game.find_symbol("_ZN11CPopulation20PedDensityMultiplierE");
    g_sym.car_density = image_game.find_symbol("_ZN8CCarCtrl20CarDensityMultiplierE");
    g_sym.block_peds = image_game.find_symbol("_ZN11CPopulation28ms_blockPedCreationForAFrameE");
    g_sym.only_type = image_game.find_symbol("_ZN11CPopulation23m_AllRandomPedsThisTypeE");
    g_sym.frame = image_game.find_symbol("_ZN6CTimer14m_FrameCounterE");
    g_sym.cutscene_processing = image_game.find_symbol("_ZN12CCutsceneMgr21ms_cutsceneProcessingE");
    g_sym.civ_men = image_game.find_symbol("_ZN11CPopulation14ms_nNumCivMaleE");
    g_sym.civ_women = image_game.find_symbol("_ZN11CPopulation16ms_nNumCivFemaleE");
    const uint64_t population = image_game.find_symbol("_ZN11CPopulation6UpdateEb");
    const uint64_t population_slot = bias + kGotPopulationRva;
    const uint64_t population_now = rd<uint64_t>(population_slot);
    g_sym.ped_pool = rd<uint64_t>(bias + kGotPedPoolRva);
    g_sym.vehicle_pool = rd<uint64_t>(bias + kGotVehiclePoolRva);
    const uint64_t ferries = image_game.find_symbol("_ZN6CFerry17RenderAllRemaningEv");
    const uint64_t slot = bias + kGotRenderFerriesRva;
    const uint64_t current = rd<uint64_t>(slot);
    if (!g_sym.render_one || !g_sym.set_pass_state || !g_sym.automobile_vtable || !g_sym.camera || !g_sym.paths ||
        !g_sym.time_step || !g_sym.vehicle_pool || !g_sym.coronas || !corona || !ferries || !g_sym.civilian_vtable ||
        !g_sym.anim_tree || !g_sym.ped_lod || !g_sym.add_ped || !g_sym.remove_ped || !g_sym.wander || !g_sym.ped_pool || !population ||
        !g_sym.centre || !g_sym.player_in_focus || !g_sym.ped_density || !g_sym.car_density || !g_sym.block_peds || !g_sym.only_type || !g_sym.frame ||
        !g_sym.cutscene_processing || !g_sym.civ_men || !g_sym.civ_women ||
        (population_now && population_now != population) || (current && current != ferries)) {
        std::cerr << "[Distant] The game's symbols do not match: no distant traffic or crowds.\n";
        return;
    }
    g_sym.civilian_vtable += 0x10;
    g_sym.automobile_vtable += 0x10; // past the offset and the type, where an object points

    auto* stub = static_cast<uint8_t*>(VirtualAlloc(nullptr, 0x1000, MEM_RESERVE | MEM_COMMIT, PAGE_EXECUTE_READWRITE));
    if (!stub) return;
    std::memset(stub, 0, 0x1000);
    static constexpr uint32_t kStub[6] = {
        0xa9bf7bfdu, // 0x00: stp x29, x30, [sp, #-0x10]!
        0x580000b0u, // 0x04: ldr x16, #0x18 (ours)
        0xd63f0200u, // 0x08: blr x16
        0xa8c17bfdu, // 0x0c: ldp x29, x30, [sp], #0x10
        0x58000090u, // 0x10: ldr x16, #0x20 (the ferries)
        0xd61f0200u, // 0x14: br x16
    };
    // The meshes' stub, only in the table while copies are drawn: x1 = own_element(x1), then the game's function.
    static constexpr uint32_t kMeshStub[10] = {
        0xa9be7bfdu, // 0x00: stp x29, x30, [sp, #-0x20]!
        0xa90107e0u, // 0x04: stp x0, x1, [sp, #0x10]
        0x58000110u, // 0x08: ldr x16, #0x28 (ours)
        0xd63f0200u, // 0x0c: blr x16
        0xaa0003e1u, // 0x10: mov x1, x0
        0xf9400be0u, // 0x14: ldr x0, [sp, #0x10]
        0xa8c27bfdu, // 0x18: ldp x29, x30, [sp], #0x20
        0x580000b0u, // 0x1c: ldr x16, #0x30 (the game's)
        0xd61f0200u, // 0x20: br x16
        0xd503201fu, // 0x24: nop
    };
    g_mesh_slot = bias + kGotMeshRenderRva;
    g_mesh_render = image_game.find_symbol("_ZN5Lucid6C_Mesh6RenderEP10RslElement");
    const uint64_t mesh_now = rd<uint64_t>(g_mesh_slot);
    g_elements = static_cast<uint8_t*>(VirtualAlloc(nullptr, kElementSize * kMostElements, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE));
    if (!g_mesh_render || (mesh_now && mesh_now != g_mesh_render) || !g_elements) {
        std::cerr << "[Distant] C_Mesh::Render does not match: no distant traffic.\n";
        return;
    }
    const uint64_t mesh_literals[2] = {
        lcs::cpu::HLEManager::instance().register_function("__lcs_distant_element", [](const uint64_t* a) -> uint64_t { return own_element(a[1]); }),
        g_mesh_render};
    std::memcpy(stub + 0x80, kMeshStub, sizeof(kMeshStub));
    std::memcpy(stub + 0xa8, mesh_literals, sizeof(mesh_literals));
    g_mesh_stub = reinterpret_cast<uint64_t>(stub) + 0x80;
    DWORD mesh_prot = 0;
    VirtualProtect(reinterpret_cast<void*>(g_mesh_slot), 8, PAGE_READWRITE, &mesh_prot); // it changes every frame

    // RegisterCorona(id, r, g, b, a, position, size, distance, kind 1, no flare, 0, 1.5, reflection 1, 0, 0, 0): too many
    // arguments for the registers, so this unpacks a Light.
    static constexpr uint32_t kLightStub[22] = {
        0xa9bf7bfdu, // 0x00: stp x29, x30, [sp, #-0x10]!
        0xd10083ffu, // 0x04: sub sp, sp, #0x20
        0x52800029u, // 0x08: mov w9, #1
        0x390003e9u, // 0x0c: strb w9, [sp]
        0x390023ffu, // 0x10: strb wzr, [sp, #8]
        0x390043ffu, // 0x14: strb wzr, [sp, #0x10]
        0x390063ffu, // 0x18: strb wzr, [sp, #0x18]
        0xaa0003e9u, // 0x1c: mov x9, x0
        0xf9400120u, // 0x20: ldr x0, [x9]
        0x29410921u, // 0x24: ldp w1, w2, [x9, #8]
        0x29421123u, // 0x28: ldp w3, w4, [x9, #0x10]
        0x91008125u, // 0x2c: add x5, x9, #0x20
        0x52800026u, // 0x30: mov w6, #1
        0x2a1f03e7u, // 0x34: mov w7, wzr
        0x2d460520u, // 0x38: ldp s0, s1, [x9, #0x30]
        0x2d470d22u, // 0x3c: ldp s2, s3, [x9, #0x38]
        0x580000d0u, // 0x40: ldr x16, #0x58
        0xd63f0200u, // 0x44: blr x16
        0x910083ffu, // 0x48: add sp, sp, #0x20
        0xa8c17bfdu, // 0x4c: ldp x29, x30, [sp], #0x10
        0xd65f03c0u, // 0x50: ret
        0xd503201fu, // 0x54: nop
    };
    std::memcpy(stub + 0x100, kLightStub, sizeof(kLightStub));
    std::memcpy(stub + 0x158, &corona, sizeof(corona));
    g_sym.light_stub = reinterpret_cast<uint64_t>(stub) + 0x100;

    const uint64_t literals[2] = {
        lcs::cpu::HLEManager::instance().register_function("__lcs_distant_life", [](const uint64_t*) -> uint64_t { on_vehicles_drawn(); return 0; }),
        ferries};
    std::memcpy(stub, kStub, sizeof(kStub));
    std::memcpy(stub + 0x18, literals, sizeof(literals));
    const uint64_t target = reinterpret_cast<uint64_t>(stub);
    cpu.invalidate_cache(target, 0x200);
    DWORD prot = 0;
    VirtualProtect(reinterpret_cast<void*>(slot), 8, PAGE_EXECUTE_READWRITE, &prot);
    std::memcpy(reinterpret_cast<void*>(slot), &target, 8);
    VirtualProtect(reinterpret_cast<void*>(slot), 8, prot, &prot);
    cpu.invalidate_cache(slot, 8);

    // CPopulation::Update: ours first, then the game's with its argument.
    static constexpr uint32_t kPopulationStub[8] = {
        0xa9be7bfdu, // 0x00: stp x29, x30, [sp, #-0x20]!
        0xf9000be0u, // 0x04: str x0, [sp, #0x10]
        0x580000d0u, // 0x08: ldr x16, #0x20 (ours)
        0xd63f0200u, // 0x0c: blr x16
        0xf9400be0u, // 0x10: ldr x0, [sp, #0x10]
        0xa8c27bfdu, // 0x14: ldp x29, x30, [sp], #0x20
        0x58000090u, // 0x18: ldr x16, #0x28 (the game's)
        0xd61f0200u, // 0x1c: br x16
    };
    const uint64_t population_literals[2] = {
        lcs::cpu::HLEManager::instance().register_function("__lcs_crowd_bands", [](const uint64_t* a) -> uint64_t { on_population((a[0] & 1u) != 0); return 0; }),
        population};
    std::memcpy(stub + 0x180, kPopulationStub, sizeof(kPopulationStub));
    std::memcpy(stub + 0x1a0, population_literals, sizeof(population_literals));
    const uint64_t population_target = reinterpret_cast<uint64_t>(stub) + 0x180;
    VirtualProtect(reinterpret_cast<void*>(population_slot), 8, PAGE_EXECUTE_READWRITE, &prot);
    std::memcpy(reinterpret_cast<void*>(population_slot), &population_target, 8);
    VirtualProtect(reinterpret_cast<void*>(population_slot), 8, prot, &prot);
    cpu.invalidate_cache(population_slot, 8);
    std::cout << "  - Distant traffic and crowds hook installed.\n";
}

} // namespace lcs::game
