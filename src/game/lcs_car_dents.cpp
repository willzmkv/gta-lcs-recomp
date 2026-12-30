// Dents in a car's body (enhance.car_dents). The game changes a whole door or wing for its damaged model; those stay.
// Here a crash also pushes the body in where it was hit.
//
// The game keeps a collision's force, but not its place: that is only in the CColPoint given to CPhysical::ApplyCollision,
// so those calls are watched. All cars of a model share one mesh, and draws are queued: the car's number travels with
// its draws in a part of the texture parameters that no shader reads (z), and the renderer (RenderBridge::dent_car_mesh)
// draws a bent copy of the mesh for it.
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

lcs::cpu::DynarmicCore* g_cpu = nullptr;
uint64_t g_collision = 0, g_collision_alt = 0, g_pool = 0, g_view_offset = 0, g_models = 0; // CModelInfo::ms_modelInfoPtrs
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

void dent(uint64_t car, Dent hit) {
    const auto old = g_cars.find(car);
    auto body = std::make_shared<Body>(old == g_cars.end() ? Body{} : *old->second);
    if (!body->car) body->car = ++g_ever;
    if (!add(body->dents, hit)) return; // scraping along a wall: the mesh is not made again
    body->version = ++g_versions;
    g_cars[car] = std::move(body);
    any = true;
}

Vec row(uint64_t car, int i) { return {at<float>(car + 0x10 + i * 16), at<float>(car + 0x14 + i * 16), at<float>(car + 0x18 + i * 16)}; }
Vec into(uint64_t car, Vec v) { return {dot(v, row(car, 0)), dot(v, row(car, 1)), dot(v, row(car, 2))}; }

// How far the box round an entity reaches, across a push into the car, from the place that was hit.
void span_of(uint64_t car, uint64_t entity, const Dent& hit, float (&low)[2], float (&high)[2]) {
    const uint64_t models = at<uint64_t>(g_models), model = models ? at<uint64_t>(models + at<int16_t>(entity + kModelIndex) * 8ull) : 0;
    const uint64_t shape = model ? at<uint64_t>(model + 0x30) : 0; // CColModel: a sphere, then the two ends of the box, 16 bytes each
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
    const Vec where = into(car, Vec{at<float>(point), at<float>(point + 4), at<float>(point + 8)} - row(car, 3));
    Vec push = gore::unit(into(car, {at<float>(point + 0x14), at<float>(point + 0x18), at<float>(point + 0x1c)}), {0, 1, 0});
    if (dot(push, where) > 0) push = push * -1.0f; // always into the car
    if (gore::length(where) > 12.0f || push.z > 0.7f) return; // a landing: the suspension's matter
    // The game's cars are spheres under their boxes: what meets a wall below the middle of one seems to push down.
    if (std::fabs(push.z) < 0.6f) push = gore::unit({push.x, push.y, 0}, push);
    const uint32_t kind = other ? at<uint32_t>(other + 0x58) >> 1 & 7 : 1;
    // A lorry's frame is stronger than a car's.
    const float strength = std::clamp(std::pow(mass / 1500.0f, 0.35f), 0.8f, 1.6f);
    Dent hit{where, push, std::min(0.5f, (speed - 1.2f) * 0.035f / strength), kind == 3 ? 0.3f : 0.4f};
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

// LCS_DIAG_DENT=1: a dent in the front corner, one in the side and one in the back of the first car drawn. 3: its front in a wall,
// 4: in a post, 5: half of it in a wall, 6: its side in a lorry's front.
void test_dents(uint64_t car) {
    static bool s_done = false;
    if (std::exchange(s_done, true)) return;
    if (const int kind = std::atoi(std::getenv("LCS_DIAG_DENT")); kind >= 3) {
        const uint64_t models = at<uint64_t>(g_models), shape = at<uint64_t>(at<uint64_t>(models + at<int16_t>(car + kModelIndex) * 8ull) + 0x30);
        Dent hit{{0, at<float>(shape + 0x24), -0.1f}, {0, -1, 0}, 0.5f, 0.4f};
        if (kind == 6) hit.at = {at<float>(shape + 0x20), 0.3f, 0}, hit.push = {-1, 0, 0};
        float low[2], high[2];
        span_of(car, car, hit, low, high);
        hit.left = low[0], hit.right = high[0], hit.down = low[1], hit.up = high[1];
        if (kind == 4) hit.left = -0.12f, hit.right = 0.12f;
        if (kind == 5) hit.left = 0;
        if (kind == 6) hit.left = -1, hit.right = 1;
        dent(car, hit);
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

} // namespace

namespace dents {
Drawn drawn(float number) {
    if (!(number >= kFirst && number < static_cast<float>(kFirst + kDraws))) return {};
    const std::lock_guard lock(g_draws_mutex);
    return g_draws[static_cast<uint32_t>(number) - kFirst];
}
} // namespace dents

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
    if (!g_pool || !g_view_offset || !render || !g_collision || at<uint64_t>(bias + kGotCollisionRva) != g_collision ||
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
        g_cars.erase(a[0]);
        return 0;
    });
    gore::write_stub(page + 0x200, smooth, fix);
    gore::write_stub(page + 0x280, smooth, vehicle);
    gore::write_stub(page + 0x300, hle.register_function("__lcs_dents_explosion", [](const uint64_t* a) -> uint64_t {
        on_explosion(a);
        return 0;
    }), explosion);
    cpu.invalidate_cache(base, 0x1000);
    const std::pair<uint64_t, uint64_t> slots[] = {
        {kGotEntityRenderRva, base}, {kGotFreeBatchRva, base + 0x100}, {kGotFixRva, base + 0x200}, {kGotVehicleRva, base + 0x280}, {kGotExplosionRva, base + 0x300}, {kGotAlphaElementsRva, base + 0x180},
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
