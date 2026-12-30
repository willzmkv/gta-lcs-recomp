#include "game/dent_math.h"

#include <cstdio>

using namespace lcs::game::dents;

static int g_failed = 0;
static void check(bool ok, const char* what) {
    if (!ok) {
        std::printf("FAIL %s\n", what);
        ++g_failed;
    }
}

int main() {
    std::vector<Dent> dents;
    add(dents, {{0, 2, 0}, {0, -1, 0}, 0.3f, 0.6f});
    const Vec hit = moved(dents, {0, 2, 0}), away = moved(dents, {0, -2, 0}), side = moved(dents, {0.61f, 2, 0});
    check(hit.y < 1.8f && hit.y > 1.6f, "the middle goes in by about the depth");
    check(away.y == -2 && side.y == 2, "out of reach nothing moves");
    const Vec flat = bent_normal(dents, {0, -2, 0}, {0, 1, 0}), slope = bent_normal(dents, {0.3f, 2, 0}, {0, 1, 0});
    check(std::fabs(flat.y - 1) < 1e-3f, "normals out of reach stay");
    check(slope.x < -0.1f && slope.y > 0.5f, "the side of a dent faces its middle");

    for (int i = 0; i < 20; ++i) add(dents, {{0.05f, 2, 0}, {0, -1, 0}, 0.4f, 0.6f});
    check(dents.size() == 1 && dents[0].depth <= kDeepest, "the same place again: one dent, never deeper than the limit");
    for (int i = 0; i < 40; ++i) add(dents, {{i * 0.5f, 0, 0}, {0, 0, -1}, 0.1f + i * 0.001f, 0.5f});
    check(dents.size() == kMostDents && dents[0].depth > 0.5f, "full: the deepest stay");

    dents.clear();
    for (int i = 0; i < 20; ++i) add(dents, {{-0.9f, 0.1f, 0}, {1, 0, 0}, 0.4f, 0.6f});
    check(dents[0].depth > 0.1f && dents[0].depth < 0.17f, "the doors do not reach the people inside");

    check(!add(dents, {{-0.9f, 0.1f, 0}, {1, 0, 0}, 0.4f, 0.6f}) && add(dents, {{0, 2.3f, 0}, {0, -1, 0}, 0.1f, 0.6f}),
          "says whether something changed");

    // The metal never folds: along the push, points keep their order.
    dents.clear();
    for (int i = 0; i < 9; ++i) add(dents, {{0, 2, 0}, {0, -1, 0}, 0.4f, 0.3f});
    float last = -9;
    bool order = true;
    for (float y = 0; y < 3.5f; y += 0.01f) {
        const float now = moved(dents, {0, y, 0}).y;
        order = order && now >= last - 1e-4f;
        last = now;
    }
    check(order, "the metal does not fold");
    if (!g_failed) std::printf("ok\n");
    return g_failed != 0;
}
