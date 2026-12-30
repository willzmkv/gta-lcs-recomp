// Dents in a car's body (enhance.car_dents). The game changes a whole door or wing for its damaged model; those stay.
// Here a crash also pushes the body in where it was hit.
//
// The game keeps a collision's force, but not its place: that is only in the CColPoint given to CPhysical::ApplyCollision,
// so those calls are watched. All cars of a model share one mesh, and draws are queued: the car's number travels with
// its draws in a part of the texture parameters that no shader reads (z), and the renderer (RenderBridge::dent_car_mesh)
// draws a bent copy of the mesh for it.
//
// The rest of the car follows. Its collision model, one for all cars of a model too, is swapped for a bent copy in the
// calls that take it (CCollision). Parts crushed far enough come loose or fall by the game's own means, and a wheel that
// was reached stands crooked with its tyre burst. Bullets and blows leave small marks.
#include "game/lcs_car_dents.h"

#include "cpu/callbacks.h"
#include "cpu/dynarmic_core.h"
#include "cpu/elf_loader.h"
#include "game/lcs_gore.h"
#include "settings/settings.h"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <iostream>
#include <mutex>
#include <unordered_map>
#include <utility>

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

using namespace dents;

constexpr uint64_t kGotCollisionRva = 0x8031b8ULL;    // CPhysical::ApplyCollision(CPhysical*, CColPoint&, float&, float&)
constexpr uint64_t kGotCollisionAltRva = 0x803198ULL; // CPhysical::ApplyCollisionAlt(CEntity*, CColPoint&, float&, ...)
constexpr uint64_t kGotFreeBatchRva = 0x808948ULL;    // BatchedModel::C_DeferredBatchManager::GetFreeBatch
constexpr uint64_t kGotViewOffsetRva = 0x7f9750ULL;   // gCurrentViewOffs: what the game adds to the world's positions to draw
constexpr uint64_t kGotEntityRenderRva = 0x802020ULL; // CEntity::Render: the body, called by CAutomobile::Render
constexpr uint64_t kGotAlphaElementsRva = 0x803750ULL; // CVisibilityComponents::RenderAlphaElements
constexpr uint64_t kGotVehicleRva = 0x8071c0ULL;      // CVehicle::CVehicle(uint8_t)
constexpr uint64_t kGotExplosionRva = 0x8050d8ULL;    // CExplosion::AddExplosion
constexpr uint64_t kGotFixRva = 0x804e18ULL;          // CAutomobile::Fix
constexpr uint64_t kGotVehicleDamageRva = 0x806390ULL; // CAutomobile::VehicleDamage(float, uint16_t)
constexpr uint64_t kGotInflictRva = 0x802608ULL;      // CVehicle::InflictDamage(CEntity*, eWeaponType, float, CVector)
constexpr uint64_t kGotColModelsRva = 0x803250ULL;    // CCollision::ProcessColModels
constexpr uint64_t kGotTestLineRva = 0x803c00ULL;     // CCollision::TestLineOfSight
constexpr uint64_t kGotLineRva = 0x803c30ULL;         // CCollision::ProcessLineOfSight
constexpr uint64_t kGotVerticalLineRva = 0x803c40ULL; // CCollision::ProcessVerticalLine
constexpr uint64_t kPreRenderRva = 0x7ef668ULL;       // in CAutomobile's virtual table

lcs::cpu::DynarmicCore* g_cpu = nullptr;
uint64_t g_collision = 0, g_collision_alt = 0, g_pool = 0, g_view_offset = 0, g_models = 0; // CModelInfo::ms_modelInfoPtrs
uint64_t g_remove_planes = 0, g_burst = 0, g_touched = 0; // CCollision::RemoveTrianglePlanes, CAutomobile::BurstTyre, gaTempSphereColPoints
uint64_t g_get_door = 0, g_set_door = 0, g_door = 0, g_get_panel = 0, g_set_panel = 0, g_panel = 0, g_bumper = 0, g_get_wheel = 0;
uint64_t g_find_player = 0, g_find_vehicle = 0, g_moved = 0; // for the tests
uint32_t* g_dented = nullptr; // how many cars have dents, for the stubs
bool g_test = false;

template <class T> T& at(uint64_t address) { return *reinterpret_cast<T*>(address); }

std::unordered_map<uint64_t, std::shared_ptr<const Body>> g_cars; // game thread only; a new car at the address starts without
uint64_t g_versions = 0, g_ever = 0;

constexpr uint64_t kModelIndex = 0x7c; // CEntity
constexpr uint32_t kDraws = 8192; // several frames of dented cars; the numbers are exact as floats
constexpr uint32_t kFirst = 1024; // other draws have 0 or 1 there
std::mutex g_draws_mutex;
std::array<Drawn, kDraws> g_draws;
uint32_t g_next_draw = 0;

bool is_car(uint64_t entity) {
    return entity && (at<uint32_t>(entity + 0x58) & 0xe) == 4 && at<int32_t>(entity + 0x3a8) == 0;
}

// A car's own collision model: the game's, with the spheres and the corners of the triangles moved.
struct Shape {
    alignas(16) uint8_t model[0x80] = {}; // CColModel
    uint64_t version = 0;
    std::vector<uint8_t> spheres;
    std::vector<int16_t> corners;
};
std::unordered_map<uint64_t, std::unique_ptr<Shape>> g_shapes;
std::unordered_map<uint64_t, uint64_t> g_loosened; // the version whose parts were looked at

void drop_planes(Shape& shape) { // the game keeps them in a list of its own
    if (at<uint64_t>(reinterpret_cast<uint64_t>(shape.model) + 0x70)) g_cpu->call_nested(g_remove_planes, {reinterpret_cast<uint64_t>(shape.model)});
}

void forget(uint64_t car) {
    if (!g_cars.erase(car)) return;
    if (const auto shape = g_shapes.find(car); shape != g_shapes.end()) {
        drop_planes(*shape->second);
        g_shapes.erase(shape);
    }
    g_loosened.erase(car);
    *g_dented = static_cast<uint32_t>(g_cars.size());
}

void dent(uint64_t car, Dent hit) {
    const auto old = g_cars.find(car);
    auto body = std::make_shared<Body>(old == g_cars.end() ? Body{} : *old->second);
    if (!body->car) body->car = ++g_ever;
    if (!(is_mark(hit) ? add_mark(body->dents, hit) : add(body->dents, hit))) return; // scraping along a wall: the mesh is not made again
    body->version = ++g_versions;
    g_cars[car] = std::move(body);
    *g_dented = static_cast<uint32_t>(g_cars.size());
    any = true;
}

Vec row(uint64_t car, int i) { return {at<float>(car + 0x10 + i * 16), at<float>(car + 0x14 + i * 16), at<float>(car + 0x18 + i * 16)}; }
Vec into(uint64_t car, Vec v) { return {dot(v, row(car, 0)), dot(v, row(car, 1)), dot(v, row(car, 2))}; }

uint64_t shape_of(uint64_t entity) { // CColModel: a sphere, then the two ends of the box, 16 bytes each
    const uint64_t models = at<uint64_t>(g_models), model = models ? at<uint64_t>(models + at<int16_t>(entity + kModelIndex) * 8ull) : 0;
    return model ? at<uint64_t>(model + 0x30) : 0;
}

// A place in the world on a car, where it was before the car was bent.
Vec place(uint64_t car, uint64_t point) {
    const Vec p = into(car, Vec{at<float>(point), at<float>(point + 4), at<float>(point + 8)} - row(car, 3));
    const auto body = g_cars.find(car);
    const uint64_t shape = shape_of(car);
    if (body == g_cars.end() || !shape) return p;
    // Within the car as it was: the second contact of one step was still made with the body before the first.
    const float* box = &at<float>(shape + 0x10);
    const Vec from = unmoved(body->second->dents, p);
    return {std::clamp(from.x, std::min(p.x, box[0]), std::max(p.x, box[4])), std::clamp(from.y, std::min(p.y, box[1]), std::max(p.y, box[5])),
            std::clamp(from.z, std::min(p.z, box[2]), std::max(p.z, box[6]))};
}

// How far the box round an entity reaches, across a push into the car, from the place that was hit.
void span_of(uint64_t car, uint64_t entity, const Dent& hit, float (&low)[2], float (&high)[2]) {
    const uint64_t shape = shape_of(entity);
    low[0] = low[1] = high[0] = high[1] = 0;
    if (!shape) return;
    const float* box = &at<float>(shape + 0x10);
    const Across a = across(hit.push);
    for (int i = 0; i < 8; ++i) {
        const Vec corner = row(entity, 0) * box[i & 1 ? 4 : 0] + row(entity, 1) * box[i & 2 ? 5 : 1] + row(entity, 2) * box[i & 4 ? 6 : 2] + row(entity, 3);
        const Vec from = into(car, corner - row(car, 3)) - hit.at;
        const float to[2] = {dot(from, a.side), dot(from, a.up)};
        for (int k = 0; k < 2; ++k) low[k] = std::min(low[k], to[k]), high[k] = std::max(high[k], to[k]);
    }
}

void on_hit(uint64_t car, uint64_t other, uint64_t point, float impulse) {
    if (!is_car(car) || (at<uint8_t>(car + 0x5b) & 0x10) /* proof against collisions */) return;
    const float mass = at<float>(car + 0xf0), speed = mass > 0 ? impulse / mass * 50.0f : 0.0f; // m/s the crash took
    if (!(speed > 1.5f)) return;
    const Vec where = place(car, point);
    Vec push = gore::unit(into(car, {at<float>(point + 0x14), at<float>(point + 0x18), at<float>(point + 0x1c)}), {0, 1, 0});
    if (dot(push, where) > 0) push = push * -1.0f; // always into the car
    if (gore::length(where) > 12.0f || push.z > 0.7f) return; // a landing: the suspension's matter
    // The game's cars are spheres under their boxes: what meets a wall below the middle of one seems to push down.
    if (std::fabs(push.z) < 0.6f) push = gore::unit({push.x, push.y, 0}, push);
    const uint32_t kind = other ? at<uint32_t>(other + 0x58) >> 1 & 7 : 1;
    // A lorry's frame is stronger than a car's.
    const float strength = std::clamp(std::pow(mass / 1500.0f, 0.35f), 0.8f, 1.6f);
    Dent hit{where, push, std::min(0.5f, (speed - 1.2f) * 0.035f / strength), kind == 3 ? 0.3f : 0.4f};
    hit.speed = speed;
    if (other && kind != 3) { // as wide as the two of them meet
        float low[2], high[2], own_low[2], own_high[2];
        span_of(car, other, hit, low, high);
        span_of(car, car, hit, own_low, own_high);
        hit.left = std::max(low[0], own_low[0]), hit.right = std::min(high[0], own_high[0]);
        hit.down = std::max(low[1], own_low[1]), hit.up = std::min(high[1], own_high[1]);
    }
    dent(car, hit);
    if (g_test && g_cars.count(car)) std::printf("[Dents] %.1f m/s at %.2f %.2f %.2f way %.2f %.2f %.2f by kind %u: %.2f m, span %.2f %.2f, %.2f %.2f, %zu dents\n", speed, where.x, where.y, where.z,
                            push.x, push.y, push.z, kind, hit.depth, hit.left, hit.right, hit.down, hit.up, g_cars[car]->dents.size());
}

bool on() { return lcs::settings::get().car_dents != 0; }

uint64_t on_collision(const uint64_t* a) {
    const uint64_t self = a[0], other = a[1], point = a[2], force = a[3], other_force = a[4];
    const uint64_t hit = g_cpu->call_nested(g_collision, {self, other, point, force, other_force});
    if ((hit & 1) && on()) {
        on_hit(self, other, point, at<float>(force));
        on_hit(other, self, point, at<float>(other_force));
    }
    return hit;
}

uint64_t on_collision_alt(const uint64_t* a) {
    const uint64_t self = a[0], other = a[1], point = a[2], force = a[3];
    const uint64_t hit = g_cpu->call_nested(g_collision_alt, {self, other, point, force, a[4], a[5]});
    if ((hit & 1) && on()) on_hit(self, other, point, at<float>(force));
    return hit;
}

// CExplosion::AddExplosion(what explodes, who did it, type, position): the cars around cave in on that side, and one that
// blows up swells between its crushed ends.
void on_explosion(const uint64_t* a) {
    constexpr uint32_t kMolotov = 1;
    constexpr float kFar = 7.0f;
    const uint64_t pool = at<uint64_t>(g_pool), where = a[3];
    if (!on() || !pool || !where || static_cast<uint32_t>(a[2]) == kMolotov) return;
    const Vec blast{at<float>(where), at<float>(where + 4), at<float>(where + 8)};
    for (uint32_t i = 0; i < at<uint32_t>(pool + 0x10); ++i) {
        const uint64_t car = at<uint64_t>(pool) + i * 0x7b0ull;
        if ((at<uint8_t>(at<uint64_t>(pool + 8) + i) & 0x80) /* a free place */ || !is_car(car)) continue;
        if (car == a[0]) {
            for (const float end : {1.0f, -1.0f}) {
                dent(car, {{0.1f, 1.9f * end, 0.3f}, gore::unit({0.1f, -0.5f * end, -0.8f}, {}), 0.3f, 0.8f});
                dent(car, {{0.95f * end, 0.0f, 0.0f}, {end, 0, 0}, 0.14f, 0.8f});
            }
            dent(car, {{0.0f, -0.3f, 0.7f}, {0, 0, 1}, 0.14f, 0.8f});
            continue;
        }
        const Vec from = into(car, blast - row(car, 3));
        const float away = gore::length(from);
        if (away > kFar || away < 0.1f) continue;
        const Vec side{std::clamp(from.x, -0.95f, 0.95f), std::clamp(from.y, -2.3f, 2.3f), std::clamp(from.z, 0.0f, 0.4f)};
        dent(car, {side, gore::unit({-from.x, -from.y, -0.3f * from.z}, {0, 0, -1}), 0.4f * (1.0f - away / kFar), 0.8f});
    }
}

void mark(uint64_t car, uint64_t point, Vec from, float depth, float radius) {
    const Vec where = place(car, point);
    if (gore::length(where) > 12.0f) return;
    dent(car, {where, gore::unit(where - into(car, from - row(car, 3)), {0, 1, 0}), depth, radius});
    if (g_test) std::printf("[Dents] shot at %.2f %.2f %.2f\n", where.x, where.y, where.z);
}

// CVehicle::InflictDamage(this, who, weapon, where; damage): a bullet that hit a car. The pellets come by themselves.
void on_shot(const uint64_t* a) {
    const uint32_t weapon = static_cast<uint32_t>(a[2]);
    if (!on() || !is_car(a[0]) || !a[1] || !a[3] || weapon < 17 || weapon > 33 || weapon == 30 || weapon == 31 || (weapon >= 19 && weapon <= 21)) return; // guns alone
    mark(a[0], a[3], row(a[1], 3), weapon >= 26 ? 0.03f : 0.02f, 0.08f);
}

// What was crushed comes off. Status as the game's CDamageManager has them: 2 a door that swings, 3 gone.
void loosen(uint64_t car) {
    const auto found = g_cars.find(car);
    if (found == g_cars.end() || std::exchange(g_loosened[car], found->second->version) == found->second->version) return;
    const uint64_t shape = shape_of(car), damage = car + 0x3b0;
    if (!shape) return;
    const auto& dents = found->second->dents;
    const float wide = at<float>(shape + 0x20), front = at<float>(shape + 0x24), rear = at<float>(shape + 0x14);
    const auto node = [&](uint64_t component) { return at<uint64_t>(car + 0x4c0 + component * 8); };
    const auto went = [&](Vec p) { return gore::length(moved(dents, p) - p); };
    const struct { uint32_t component, door; Vec place; float loose, gone; } doors[] = {
        {0x11, 0, {0, front - 0.25f, 0.2f}, 0.22f, 0.5f}, {0x12, 1, {0, rear + 0.25f, 0.2f}, 0.22f, 0.5f},
        {0x0f, 2, {-wide, 0.45f, 0}, 0.16f, 0.24f}, {0x0b, 3, {wide, 0.45f, 0}, 0.16f, 0.24f},
        {0x10, 4, {-wide, -0.55f, 0}, 0.16f, 0.24f}, {0x0c, 5, {wide, -0.55f, 0}, 0.16f, 0.24f}};
    for (const auto& d : doors) {
        const float by = went(d.place);
        const uint64_t status = by > d.gone ? 3 : by > d.loose ? 2 : 0;
        if (!status || !node(d.component) || (g_cpu->call_nested(g_get_door, {damage, d.door}) & 0xff) >= status) continue;
        g_cpu->call_nested(g_set_door, {damage, d.door, status});
        g_cpu->call_nested(g_door, {car, d.component, d.door, 0});
        if (g_test) std::printf("[Dents] door %u: %llu\n", d.door, static_cast<unsigned long long>(status));
    }
    const struct { uint32_t component, panel; Vec place; float gone; } panels[] = {
        {7, 5, {0, front, -0.2f}, 0.32f}, {8, 6, {0, rear, -0.2f}, 0.32f},
        {0x0d, 0, {-wide * 0.9f, front - 0.35f, 0}, 0.4f}, {9, 1, {wide * 0.9f, front - 0.35f, 0}, 0.4f},
        {0x0e, 2, {-wide * 0.9f, rear + 0.35f, 0}, 0.4f}, {0x0a, 3, {wide * 0.9f, rear + 0.35f, 0}, 0.4f}};
    for (const auto& p : panels) {
        if (went(p.place) <= p.gone || !node(p.component) || (g_cpu->call_nested(g_get_panel, {damage, p.panel}) & 0xff) >= 3) continue;
        g_cpu->call_nested(g_set_panel, {damage, p.panel, 3});
        g_cpu->call_nested(p.panel >= 5 ? g_bumper : g_panel, {car, p.component, p.panel, 0});
        if (g_test) std::printf("[Dents] panel %u: gone\n", p.panel);
    }
    constexpr uint32_t kWheels[4] = {4, 6, 1, 3}; // left front, left rear, right front, right rear
    for (uint32_t i = 0; i < 4; ++i) {
        Vec way;
        if (!node(kWheels[i]) || wheel_hit(dents, {at<float>(node(kWheels[i]) + 0x50), at<float>(node(kWheels[i]) + 0x54), at<float>(node(kWheels[i]) + 0x58)}, way) <= 0 ||
            (g_cpu->call_nested(g_get_wheel, {damage, i}) & 0xff)) continue;
        g_cpu->call_nested(g_burst, {car, i, 1});
        if (g_test) std::printf("[Dents] wheel %u: burst\n", i);
    }
}

// CAutomobile::VehicleDamage(this, piece; force): every step with no force, and with one when somebody strikes the car.
uint64_t on_damage(const uint64_t* a) {
    const uint64_t car = a[0];
    float force = 0;
    std::memcpy(&force, &a[2], 4);
    if (!on() || !is_car(car)) return 0;
    if (force > 0) {
        const Vec where = place(car, g_touched);
        const uint64_t shape = shape_of(car);
        if (shape && gore::length(where) < 12.0f) {
            const bool side = std::fabs(where.x) / at<float>(shape + 0x20) > std::fabs(where.y) / at<float>(shape + 0x24);
            const Vec push = side ? Vec{where.x > 0 ? -1.0f : 1.0f, 0, 0} : Vec{0, where.y > 0 ? -1.0f : 1.0f, 0};
            dent(car, {where, push, std::clamp(force / at<float>(car + 0xf0) * 0.1f, 0.012f, 0.035f), 0.16f});
            if (g_test) std::printf("[Dents] a blow of %.0f at %.2f %.2f %.2f\n", force, where.x, where.y, where.z);
        }
    }
    loosen(car);
    return 0;
}

// After CAutomobile::PreRender, which turns every wheel anew: the ones that were hit stand crooked.
uint64_t on_wheels(const uint64_t* a) {
    const auto body = g_cars.find(a[0]);
    if (body == g_cars.end() || !on() || !is_car(a[0])) return 0;
    for (const uint32_t component : {4u, 6u, 1u, 3u}) {
        const uint64_t node = at<uint64_t>(a[0] + 0x4c0 + component * 8);
        if (!node) continue;
        const Vec wheel{at<float>(node + 0x50), at<float>(node + 0x54), at<float>(node + 0x58)};
        Vec way;
        const float hit = wheel_hit(body->second->dents, wheel, way);
        if (hit <= 0) continue;
        const bool side = std::fabs(way.x) > 0.7f;
        const float out = wheel.x > 0 ? 1.0f : -1.0f, lean = out * (side ? 0.12f + 0.2f * hit : 0.08f), toe = out * (side ? 0.08f : 0.12f + 0.2f * hit);
        for (int i = 0; i < 3; ++i) { // the top in, then the front in
            float* v = &at<float>(node + 0x20 + i * 0x10);
            const float x = v[0] * std::cos(lean) - v[2] * std::sin(lean), z = v[0] * std::sin(lean) + v[2] * std::cos(lean);
            v[0] = x * std::cos(toe) - v[1] * std::sin(toe), v[1] = x * std::sin(toe) + v[1] * std::cos(toe), v[2] = z;
        }
    }
    return 0;
}

// The collision model a call was given for the entity at `matrix`: a dented car's own instead of its model's.
void swap_shape(uint64_t matrix, uint64_t& given) {
    const auto body = g_cars.find(matrix - 0x10);
    if (body == g_cars.end() || !on() || given != shape_of(body->first)) return;
    auto& slot = g_shapes[body->first];
    if (!slot) slot = std::make_unique<Shape>();
    Shape& shape = *slot;
    const uint64_t own = reinterpret_cast<uint64_t>(shape.model);
    // Everything else stays the game's, which may move its lists about; the planes (0x70) are the copy's.
    std::memcpy(shape.model, reinterpret_cast<const void*>(given), 0x70);
    if (std::exchange(shape.version, body->second->version) != body->second->version) {
        drop_planes(shape);
        const auto& dents = body->second->dents;
        const auto level = [&](Vec p) { // the way a place went, but not up: wheels and feet stand where they stood
            Vec by = moved(dents, p) - p;
            by.z = 0;
            return by;
        };
        const int spheres = at<int16_t>(given + 0x30), triangles = at<int16_t>(given + 0x34);
        const auto* from = reinterpret_cast<const uint8_t*>(at<uint64_t>(given + 0x40));
        shape.spheres.assign(from, from + std::max(spheres, 0) * 0x20);
        for (int i = 0; i < spheres; ++i) {
            float* s = reinterpret_cast<float*>(shape.spheres.data() + i * 0x20);
            Vec most;
            for (const Dent& d : dents) {
                if (is_mark(d)) continue;
                const Vec by = level(Vec{s[0], s[1], s[2]} - d.push * s[3]);
                if (dot(by, by) > dot(most, most)) most = by;
            }
            s[0] += most.x, s[1] += most.y;
        }
        int corners = 0;
        for (int i = 0; i < triangles; ++i)
            for (int k = 0; k < 3; ++k) corners = std::max(corners, at<uint16_t>(at<uint64_t>(given + 0x68) + i * 8 + k * 2) + 1);
        const auto* c = reinterpret_cast<const int16_t*>(at<uint64_t>(given + 0x60));
        shape.corners.assign(c, c + corners * 3);
        for (int i = 0; i < corners; ++i) {
            int16_t* p = shape.corners.data() + i * 3;
            const Vec by = level(Vec{float(p[0]), float(p[1]), float(p[2])} * (1.0f / 128.0f));
            p[0] = static_cast<int16_t>(std::lround(p[0] + by.x * 128.0f)), p[1] = static_cast<int16_t>(std::lround(p[1] + by.y * 128.0f));
        }
        if (g_test) std::printf("[Dents] collision bent: %d spheres, %d corners\n", spheres, corners);
    }
    if (!shape.spheres.empty()) at<uint64_t>(own + 0x40) = reinterpret_cast<uint64_t>(shape.spheres.data());
    if (!shape.corners.empty()) at<uint64_t>(own + 0x60) = reinterpret_cast<uint64_t>(shape.corners.data());
    given = own;
}
// The arguments as they were saved; what is put there is what the game's function gets.
uint64_t on_col_models(const uint64_t* a) { // (matrix, model, matrix, model, ...)
    auto* args = reinterpret_cast<uint64_t*>(a[0]);
    swap_shape(args[0], args[1]);
    swap_shape(args[2], args[3]);
    return 0;
}
uint64_t on_line(const uint64_t* a) { // (line, matrix, model, ...)
    auto* args = reinterpret_cast<uint64_t*>(a[0]);
    swap_shape(args[1], args[2]);
    return 0;
}

// LCS_DIAG_DENT=1: a dent in the front corner, one in the side and one in the back of the first car drawn. 3: its front in a wall,
// 4: in a post, 5: half of it in a wall, 6: its side in a lorry's front, 7: shots and two blows on its side, 8: a wall, fast enough for the wheels.
// 9: the player's car goes on at 126 km/h once it has reached 40. 10: a car is kept side on before the player on foot, to be struck.
void test_player(uint64_t car, int kind) {
    if (kind == 9) {
        static bool s_done = false;
        float* v = &at<float>(car + 0x90); // units per 1/50 s
        const float speed = gore::length({v[0], v[1], v[2]}) * 50.0f;
        if (s_done || car != g_cpu->call_nested(g_find_vehicle, {}) || speed < 11.0f) return;
        s_done = true;
        const Vec way = row(car, 1) * (35.0f / 50.0f);
        v[0] = way.x, v[1] = way.y, v[2] = way.z;
        return;
    }
    static uint64_t s_car = 0;
    const uint64_t ped = g_cpu->call_nested(g_find_player, {}), shape = shape_of(car);
    if (!s_car && at<int16_t>(car + kModelIndex) == 152) s_car = car; // the Kuruma of LCS_DIAG_TYRES=1
    if (!ped || !shape || car != s_car) return;
    const Vec front = gore::unit({at<float>(ped + 0x20), at<float>(ped + 0x24), 0}, {0, 1, 0}), at_ped = row(ped, 3);
    const Vec place = at_ped + front * (at<float>(shape + 0x20) + (g_cars.count(car) ? 2.0f : 0.55f)); // struck: away, to be seen
    float* m = &at<float>(car + 0x10);
    const float turned[] = {front.x, front.y, 0, m[3], -front.y, front.x, 0, m[7], 0, 0, 1, m[11], place.x, place.y, at_ped.z - 0.4f};
    std::memcpy(m, turned, sizeof(turned));
    std::memset(&at<float>(car + 0x90), 0, 12);
    std::memset(&at<float>(car + 0xa0), 0, 12);
    g_cpu->call_nested(g_moved, {car});
}

void test_dents(uint64_t car) {
    if (const int kind = std::atoi(std::getenv("LCS_DIAG_DENT")); kind >= 9) return test_player(car, kind);
    static bool s_done = false;
    if (std::exchange(s_done, true)) return;
    if (const int kind = std::atoi(std::getenv("LCS_DIAG_DENT")); kind >= 3) {
        const uint64_t shape = shape_of(car);
        Dent hit{{0, at<float>(shape + 0x24), -0.1f}, {0, -1, 0}, 0.5f, 0.4f};
        if (kind == 7) {
            const float x = at<float>(shape + 0x20);
            for (int i = 0; i < 6; ++i) dent(car, {{x, 0.8f - 0.18f * i, 0.05f * (i % 3)}, {-1, 0, 0}, i % 2 ? 0.03f : 0.02f, 0.08f});
            for (const float y : {-0.6f, -1.0f}) dent(car, {{x, y, 0}, {-1, 0, 0}, 0.035f, 0.16f});
            return;
        }
        if (kind == 8) hit.speed = 30;
        if (kind == 6) hit.at = {at<float>(shape + 0x20), 0.3f, 0}, hit.push = {-1, 0, 0};
        float low[2], high[2];
        span_of(car, car, hit, low, high);
        hit.left = low[0], hit.right = high[0], hit.down = low[1], hit.up = high[1];
        if (kind == 4) hit.left = -0.12f, hit.right = 0.12f;
        if (kind == 5) hit.left = 0;
        if (kind == 6) hit.left = -1, hit.right = 1;
        dent(car, hit);
        if (kind == 8) dent(car, hit); // both ends of the bumper
        return;
    }
    dent(car, {{0.7f, 2.2f, 0.0f}, gore::unit({-0.3f, -1.0f, 0.0f}, {}), 0.45f, 0.75f});
    dent(car, {{-0.95f, 0.0f, 0.0f}, {1, 0, 0}, 0.3f, 0.6f});
    dent(car, {{0.0f, -2.3f, 0.1f}, {0, 1, 0}, 0.4f, 0.6f});
}

uint64_t on_render(const uint64_t* a) { // the number of this draw, as a float's bits
    static const bool s_put = g_test && std::atoi(std::getenv("LCS_DIAG_DENT")) != 2;
    if (!on() || !is_car(a[0])) return 0;
    if (s_put) test_dents(a[0]);
    const auto car = g_cars.find(a[0]);
    if (car == g_cars.end()) return 0;
    Drawn draw{car->second, {}};
    std::memcpy(draw.matrix.data(), reinterpret_cast<const void*>(a[0] + 0x10), sizeof(draw.matrix));
    for (int i = 0; i < 3; ++i) draw.matrix[12 + i] += at<float>(g_view_offset + i * 4);
    const std::lock_guard lock(g_draws_mutex);
    g_next_draw = (g_next_draw + 1) % kDraws;
    g_draws[g_next_draw] = std::move(draw);
    const float number = static_cast<float>(g_next_draw + kFirst);
    uint32_t bits = 0;
    std::memcpy(&bits, &number, 4);
    return bits;
}

// CEntity::Render(x0) of a vehicle: `var` holds what `pre` returns from then on. It only lists the parts with glass (the
// body, the doors); RenderAlphaElements draws them right after, and then `var` is cleared. Everything else clears it and goes straight on.
constexpr uint32_t kRenderStub[20] = {
    0xb9405810u, // 0x00: ldr w16, [x0, #0x58]
    0x121f0a10u, // 0x04: and w16, w16, #0xe
    0x7100121fu, // 0x08: cmp w16, #4
    0x54000181u, // 0x0c: b.ne 0x3c
    0xa9be7bfdu, // 0x10: stp x29, x30, [sp, #-0x20]!
    0xf9000be0u, // 0x14: str x0, [sp, #0x10]
    0x580001d0u, // 0x18: ldr x16, #0x50 (pre)
    0xd63f0200u, // 0x1c: blr x16
    0x58000210u, // 0x20: ldr x16, #0x60 (var)
    0xb9000200u, // 0x24: str w0, [x16]
    0xf9400be0u, // 0x28: ldr x0, [sp, #0x10]
    0x58000170u, // 0x2c: ldr x16, #0x58 (orig)
    0xd63f0200u, // 0x30: blr x16
    0xa8c27bfdu, // 0x34: ldp x29, x30, [sp], #0x20
    0xd65f03c0u, // 0x38: ret
    0x58000130u, // 0x3c: ldr x16, #0x60 (var)
    0xb900021fu, // 0x40: str wzr, [x16]
    0x580000b0u, // 0x44: ldr x16, #0x58 (orig)
    0xd61f0200u, // 0x48: br x16
    0xd503201fu, // 0x4c: nop
};
constexpr uint32_t kAlphaStub[8] = {
    0xa9bf7bfdu, // 0x00: stp x29, x30, [sp, #-0x10]!
    0x580000f0u, // 0x04: ldr x16, #0x20 (orig)
    0xd63f0200u, // 0x08: blr x16
    0x580000f0u, // 0x0c: ldr x16, #0x28 (var)
    0xb900021fu, // 0x10: str wzr, [x16]
    0xa8c17bfdu, // 0x14: ldp x29, x30, [sp], #0x10
    0xd65f03c0u, // 0x18: ret
    0xd503201fu, // 0x1c: nop
};
// The models are drawn later, from a list of batches. GetFreeBatch: what it returns gets `var`, in the room for its last
// bone; LcsBatchedFast, which draws the list, passes it on when the batch has no bones.
constexpr uint32_t kFreeBatchStub[10] = {
    0xa9bf7bfdu, // 0x00: stp x29, x30, [sp, #-0x10]!
    0x58000130u, // 0x04: ldr x16, #0x28 (the one before)
    0xd63f0200u, // 0x08: blr x16
    0xb4000080u, // 0x0c: cbz x0, 0x1c
    0x58000110u, // 0x10: ldr x16, #0x30 (var)
    0xb9400211u, // 0x14: ldr w17, [x16]
    0xb90c5011u, // 0x18: str w17, [x0, #0xc50]
    0xa8c17bfdu, // 0x1c: ldp x29, x30, [sp], #0x10
    0xd65f03c0u, // 0x20: ret
    0xd503201fu, // 0x24: nop
};
// pre(the eight arguments on the stack), which may change them, then the game's; straight there while no car has dents.
constexpr uint32_t kSwapStub[18] = {
    0x58000250u, // 0x00: ldr x16, #0x48 (how many)
    0xb9400210u, // 0x04: ldr w16, [x16]
    0x340001d0u, // 0x08: cbz w16, 0x40
    0xa9bb7bfdu, // 0x0c: stp x29, x30, [sp, #-0x50]!
    0xa90107e0u, // 0x10: stp x0, x1, [sp, #0x10]
    0xa9020fe2u, // 0x14: stp x2, x3, [sp, #0x20]
    0xa90317e4u, // 0x18: stp x4, x5, [sp, #0x30]
    0xa9041fe6u, // 0x1c: stp x6, x7, [sp, #0x40]
    0x910043e0u, // 0x20: add x0, sp, #0x10
    0x58000170u, // 0x24: ldr x16, #0x50 (pre)
    0xd63f0200u, // 0x28: blr x16
    0xa9441fe6u, // 0x2c: ldp x6, x7, [sp, #0x40]
    0xa94317e4u, // 0x30: ldp x4, x5, [sp, #0x30]
    0xa9420fe2u, // 0x34: ldp x2, x3, [sp, #0x20]
    0xa94107e0u, // 0x38: ldp x0, x1, [sp, #0x10]
    0xa8c57bfdu, // 0x3c: ldp x29, x30, [sp], #0x50
    0x580000d0u, // 0x40: ldr x16, #0x58 (orig)
    0xd61f0200u, // 0x44: br x16
};
constexpr uint32_t kDamageStub[12] = {
    0xa9bd7bfdu, // 0x00: stp x29, x30, [sp, #-0x30]!
    0xa90107e0u, // 0x04: stp x0, x1, [sp, #0x10]
    0x3d800be0u, // 0x08: str q0, [sp, #0x20]
    0x1e260002u, // 0x0c: fmov w2, s0
    0x58000110u, // 0x10: ldr x16, #0x30 (pre)
    0xd63f0200u, // 0x14: blr x16
    0x3dc00be0u, // 0x18: ldr q0, [sp, #0x20]
    0xa94107e0u, // 0x1c: ldp x0, x1, [sp, #0x10]
    0xa8c37bfdu, // 0x20: ldp x29, x30, [sp], #0x30
    0x580000b0u, // 0x24: ldr x16, #0x38 (orig)
    0xd61f0200u, // 0x28: br x16
    0xd503201fu, // 0x2c: nop
};
constexpr uint32_t kPreRenderStub[10] = {
    0xa9be7bfdu, // 0x00: stp x29, x30, [sp, #-0x20]!
    0xf9000be0u, // 0x04: str x0, [sp, #0x10]
    0x58000110u, // 0x08: ldr x16, #0x28 (orig)
    0xd63f0200u, // 0x0c: blr x16
    0xf9400be0u, // 0x10: ldr x0, [sp, #0x10]
    0x580000f0u, // 0x14: ldr x16, #0x30 (post)
    0xd63f0200u, // 0x18: blr x16
    0xa8c27bfdu, // 0x1c: ldp x29, x30, [sp], #0x20
    0xd65f03c0u, // 0x20: ret
    0xd503201fu, // 0x24: nop
};

} // namespace

namespace dents {
Drawn drawn(float number) {
    if (!(number >= kFirst && number < static_cast<float>(kFirst + kDraws))) return {};
    const std::lock_guard lock(g_draws_mutex);
    return g_draws[static_cast<uint32_t>(number) - kFirst];
}
} // namespace dents

void dent_by_pellet(uint64_t vehicle, uint64_t point, const float* from) {
    if (g_dented && on() && is_car(vehicle)) mark(vehicle, point, {from[0], from[1], from[2]}, 0.015f, 0.07f);
}

void install_car_dents(const lcs::cpu::ElfImage& image_game, lcs::cpu::DynarmicCore& cpu) {
    const uint64_t bias = image_game.get_load_bias();
    g_cpu = &cpu;
    g_test = std::getenv("LCS_DIAG_DENT") != nullptr;
    g_pool = image_game.find_symbol("_ZN6CPools15ms_pVehiclePoolE");
    g_view_offset = at<uint64_t>(bias + kGotViewOffsetRva);
    g_models = at<uint64_t>(bias + 0x7f8fb0ULL);
    g_collision = image_game.find_symbol("_ZN9CPhysical14ApplyCollisionEPS_R9CColPointRfS3_");
    g_collision_alt = image_game.find_symbol("_ZN9CPhysical17ApplyCollisionAltEP7CEntityR9CColPointRfR7CVectorS6_");
    const uint64_t batch = at<uint64_t>(bias + kGotFreeBatchRva); // the port's own, by now
    const uint64_t vehicle = image_game.find_symbol("_ZN8CVehicleC2Eh");
    const uint64_t explosion = image_game.find_symbol("_ZN10CExplosion12AddExplosionEP7CEntityS1_14eExplosionTypeRK7CVectorjhbb");
    const uint64_t fix = image_game.find_symbol("_ZN11CAutomobile3FixEv");
    const uint64_t alpha = image_game.find_symbol("_ZN21CVisibilityComponents19RenderAlphaElementsEv");
    const uint64_t render = at<uint64_t>(bias + kGotEntityRenderRva); // the game's, or the dismemberment's before it
    g_remove_planes = image_game.find_symbol("_ZN10CCollision20RemoveTrianglePlanesEP9CColModel");
    g_burst = image_game.find_symbol("_ZN11CAutomobile9BurstTyreEhb");
    g_find_player = image_game.find_symbol("_Z13FindPlayerPedv");
    g_find_vehicle = image_game.find_symbol("_Z17FindPlayerVehiclev");
    g_moved = image_game.find_symbol("_ZN9CPhysical12RemoveAndAddEv");
    g_touched = image_game.find_symbol("gaTempSphereColPoints");
    g_get_door = image_game.find_symbol("_ZN14CDamageManager13GetDoorStatusEi");
    g_set_door = image_game.find_symbol("_ZN14CDamageManager13SetDoorStatusEij");
    g_door = image_game.find_symbol("_ZN11CAutomobile13SetDoorDamageEi6eDoorsb");
    g_get_panel = image_game.find_symbol("_ZN14CDamageManager14GetPanelStatusEi");
    g_set_panel = image_game.find_symbol("_ZN14CDamageManager14SetPanelStatusEij");
    g_panel = image_game.find_symbol("_ZN11CAutomobile14SetPanelDamageEi7ePanelsb");
    g_bumper = image_game.find_symbol("_ZN11CAutomobile15SetBumperDamageEi7ePanelsb");
    g_get_wheel = image_game.find_symbol("_ZN14CDamageManager14GetWheelStatusEi");
    const uint64_t inflict = at<uint64_t>(bias + kGotInflictRva); // the game's, or another of the port's
    const std::pair<uint64_t, uint64_t> same[] = {
        {kGotVehicleDamageRva, image_game.find_symbol("_ZN11CAutomobile13VehicleDamageEft")},
        {kGotColModelsRva, image_game.find_symbol("_ZN10CCollision16ProcessColModelsERK7CMatrixR9CColModelS2_S4_P9CColPointS6_Pf")},
        {kGotTestLineRva, image_game.find_symbol("_ZN10CCollision15TestLineOfSightERK8CColLineRK7CMatrixR9CColModelbb")},
        {kGotLineRva, image_game.find_symbol("_ZN10CCollision18ProcessLineOfSightERK8CColLineRK7CMatrixR9CColModelR9CColPointRfbb")},
        {kGotVerticalLineRva, image_game.find_symbol("_ZN10CCollision19ProcessVerticalLineERK8CColLineRK7CMatrixR9CColModelR9CColPointRfbbP15CStoredCollPoly")},
        {kPreRenderRva, image_game.find_symbol("_ZN11CAutomobile9PreRenderEv")},
    };
    bool found = inflict && g_remove_planes && g_burst && g_touched && g_get_door && g_set_door && g_door && g_get_panel && g_set_panel && g_panel && g_bumper && g_get_wheel;
    for (const auto& [rva, symbol] : same) found = found && symbol && at<uint64_t>(bias + rva) == symbol;
    if (!found || !g_pool || !g_view_offset || !render || !g_collision || at<uint64_t>(bias + kGotCollisionRva) != g_collision ||
        !g_collision_alt || at<uint64_t>(bias + kGotCollisionAltRva) != g_collision_alt || !batch || !alpha ||
        at<uint64_t>(bias + kGotAlphaElementsRva) != alpha || !fix || at<uint64_t>(bias + kGotFixRva) != fix ||
        !vehicle || at<uint64_t>(bias + kGotVehicleRva) != vehicle || !explosion || at<uint64_t>(bias + kGotExplosionRva) != explosion) {
        std::cerr << "[Dents] The game differs: no dents in cars.\n";
        return;
    }
    auto* page = static_cast<uint8_t*>(VirtualAlloc(nullptr, 0x1000, MEM_RESERVE | MEM_COMMIT, PAGE_EXECUTE_READWRITE));
    if (!page) return;
    std::memset(page, 0, 0x1000);
    auto& hle = lcs::cpu::HLEManager::instance();
    const uint64_t base = reinterpret_cast<uint64_t>(page), var = base + 0x800;
    const uint64_t render_words[] = {hle.register_function("__lcs_dents_render", on_render), render, var};
    std::memcpy(page, kRenderStub, sizeof(kRenderStub));
    std::memcpy(page + 0x50, render_words, sizeof(render_words));
    const uint64_t batch_words[] = {batch, var};
    std::memcpy(page + 0x100, kFreeBatchStub, sizeof(kFreeBatchStub));
    std::memcpy(page + 0x128, batch_words, sizeof(batch_words));
    const uint64_t alpha_words[] = {alpha, var};
    std::memcpy(page + 0x180, kAlphaStub, sizeof(kAlphaStub));
    std::memcpy(page + 0x1a0, alpha_words, sizeof(alpha_words));
    const uint64_t smooth = hle.register_function("__lcs_dents_smooth", [](const uint64_t* a) -> uint64_t {
        forget(a[0]);
        return 0;
    });
    gore::write_stub(page + 0x200, smooth, fix);
    gore::write_stub(page + 0x280, smooth, vehicle);
    gore::write_stub(page + 0x300, hle.register_function("__lcs_dents_explosion", [](const uint64_t* a) -> uint64_t {
        on_explosion(a);
        return 0;
    }), explosion);
    gore::write_stub(page + 0x380, hle.register_function("__lcs_dents_shot", [](const uint64_t* a) -> uint64_t {
        on_shot(a);
        return 0;
    }), inflict);
    g_dented = reinterpret_cast<uint32_t*>(page + 0x808);
    const uint64_t models_pre = hle.register_function("__lcs_dents_col_models", on_col_models), line_pre = hle.register_function("__lcs_dents_line", on_line);
    for (int i = 0; i < 4; ++i) {
        const uint64_t words[] = {base + 0x808, i ? line_pre : models_pre, same[1 + i].second};
        std::memcpy(page + 0x400 + i * 0x80, kSwapStub, sizeof(kSwapStub));
        std::memcpy(page + 0x448 + i * 0x80, words, sizeof(words));
    }
    const uint64_t damage_words[] = {hle.register_function("__lcs_dents_damage", on_damage), same[0].second};
    std::memcpy(page + 0x600, kDamageStub, sizeof(kDamageStub));
    std::memcpy(page + 0x630, damage_words, sizeof(damage_words));
    const uint64_t wheel_words[] = {same[5].second, hle.register_function("__lcs_dents_wheels", on_wheels)};
    std::memcpy(page + 0x680, kPreRenderStub, sizeof(kPreRenderStub));
    std::memcpy(page + 0x6a8, wheel_words, sizeof(wheel_words));
    cpu.invalidate_cache(base, 0x1000);
    const std::pair<uint64_t, uint64_t> slots[] = {
        {kGotEntityRenderRva, base}, {kGotFreeBatchRva, base + 0x100}, {kGotFixRva, base + 0x200}, {kGotVehicleRva, base + 0x280}, {kGotExplosionRva, base + 0x300}, {kGotAlphaElementsRva, base + 0x180},
        {kGotInflictRva, base + 0x380}, {kGotColModelsRva, base + 0x400}, {kGotTestLineRva, base + 0x480}, {kGotLineRva, base + 0x500}, {kGotVerticalLineRva, base + 0x580},
        {kGotVehicleDamageRva, base + 0x600}, {kPreRenderRva, base + 0x680},
        {kGotCollisionRva, hle.register_function("__lcs_dents_collision", on_collision)},
        {kGotCollisionAltRva, hle.register_function("__lcs_dents_collision_alt", on_collision_alt)},
    };
    for (const auto& [rva, target] : slots) {
        void* slot = reinterpret_cast<void*>(bias + rva);
        DWORD protection = 0;
        VirtualProtect(slot, 8, PAGE_EXECUTE_READWRITE, &protection);
        std::memcpy(slot, &target, 8);
        VirtualProtect(slot, 8, protection, &protection);
        cpu.invalidate_cache(bias + rva, 8);
    }
}

} // namespace lcs::game
