#include "game/pose_blend.h"

#include <cstdio>

using namespace lcs::game;
using gore::Vec;

static int g_failed = 0;
#define CHECK(ok) ((ok) ? void() : (std::printf("FAIL line %d: %s\n", __LINE__, #ok), void(++g_failed)))

// Hips, a back and two legs that hang from it, turned `yaw` as a whole and bent a little.
static gore::Skeleton body(float yaw, float bend, float* m) {
    gore::Skeleton s;
    s.count = 6;
    s.id = {0, 1, 2, 3, 41, 51};
    s.parent = {0, 0, 1, 2, 2, 2};
    const Vec offset[] = {{}, {0, 0, 0.1f}, {0, 0, 0.2f}, {0, 0, 0.3f}, {0.1f, 0, -0.2f}, {-0.1f, 0, -0.2f}};
    for (int i = 0; i < s.count; ++i) {
        const execution::Basis up = i ? pose_blend::basis_at(m + s.parent[i] * 16) : pose_blend::turned({}, {0, 0, 1}, yaw);
        const Vec at = i ? pose_blend::place_at(m + s.parent[i] * 16) + up.out(offset[i]) : Vec{5, 7, 1};
        pose_blend::put(m + i * 16, i ? pose_blend::turned(up, up.right, bend) : execution::Basis{up.at, up.right, up.up}, at);
    }
    return s;
}

static void a_turning_body_keeps_its_size() {
    for (const float yaw : {0.4f, 1.57f, 2.9f, 3.14159f, -3.1f}) {
        float from[96] = {}, to[96] = {};
        body(0, 0.1f, from);
        const gore::Skeleton s = body(yaw, 0.7f, to);
        float turn = 0;
        for (float k = 0; k <= 1.0f; k += 0.1f) {
            float m[96];
            std::copy(to, to + 96, m);
            pose_blend::blend(m, from, s, 1, {5, 7, 0}, turn, k);
            for (int i = 0; i < s.count; ++i) {
                const execution::Basis b = pose_blend::basis_at(m + i * 16);
                CHECK(std::fabs(gore::dot(gore::cross(b.right, b.up), b.at) - 1) < 1e-3f);
                CHECK(std::fabs(gore::length(b.right) - 1) < 1e-3f);
                if (i < 2) continue; // the root is no limb
                const float is = gore::length(pose_blend::place_at(m + i * 16) - pose_blend::place_at(m + s.parent[i] * 16));
                CHECK(std::fabs(is - gore::length(pose_blend::place_at(to + i * 16) - pose_blend::place_at(to + s.parent[i] * 16))) < 2e-3f);
            }
        }
    }
}

static void it_starts_and_ends_at_the_poses() {
    float from[96] = {}, to[96] = {}, m[96];
    body(0.3f, 0.2f, from);
    const gore::Skeleton s = body(2.5f, 0.6f, to);
    for (const float k : {0.0f, 1.0f}) {
        float turn = 0;
        std::copy(to, to + 96, m);
        pose_blend::blend(m, from, s, 1, {5, 7, 0}, turn, k);
        const float* want = k > 0 ? to : from;
        for (int i = 0; i < 96; ++i) CHECK(std::fabs(m[i] - want[i]) < 2e-3f);
    }
}

static void half_a_turn_keeps_its_way() {
    float from[96] = {}, to[96] = {}, m[96];
    body(0, 0.1f, from);
    float turn = 3.1f;
    const gore::Skeleton s = body(3.2f, 0.1f, to); // a little past the half: the short way is now the other one
    std::copy(to, to + 96, m);
    pose_blend::blend(m, from, s, 1, {5, 7, 0}, turn, 0.5f);
    CHECK(std::fabs(turn - 3.2f) < 1e-3f);
}

int main() {
    a_turning_body_keeps_its_size();
    it_starts_and_ends_at_the_poses();
    half_a_turn_keeps_its_way();
    if (!g_failed) std::printf("ok\n");
    return g_failed != 0;
}
