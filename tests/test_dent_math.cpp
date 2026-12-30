#include "game/dent_math.h"

#include <cstdio>

using namespace lcs::game::dents;
namespace gore = lcs::game::gore;
using gore::length;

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
    check(dents[0].depth > 0.1f && dents[0].depth < 0.27f, "the doors do not reach the people inside");

    check(!add(dents, {{-0.9f, 0.1f, 0}, {1, 0, 0}, 0.4f, 0.6f}) && add(dents, {{0, 2.3f, 0}, {0, -1, 0}, 0.1f, 0.6f}),
          "says whether something changed");

    // A wall presses the whole front to one plane; a post makes a V; half a front stays as it was.
    const Dent wall{{0.2f, 2.3f, 0}, {0, -1, 0}, 0.4f, 0.4f, -1.2f, 0.8f, -0.4f, 0.6f};
    const auto front = [&](float x) { return moved(dents, {x, 2.3f, -0.2f}).y; };
    dents = {wall};
    float least = 9, most = -9;
    for (float x = -0.9f; x <= 0.9f; x += 0.05f) least = std::min(least, front(x)), most = std::max(most, front(x));
    check(most < 2.0f && most - least < 0.16f, "a wall leaves the front flat");
    dents = {{{0, 2.3f, 0}, {0, -1, 0}, 0.4f, 0.4f, -0.1f, 0.1f, -0.4f, 0.6f}};
    check(front(0) < 2.0f && front(0.6f) == 2.3f, "a post goes in where it stands");
    dents = {{{0.5f, 2.3f, 0}, {0, -1, 0}, 0.4f, 0.4f, -0.4f, 0.5f, -0.4f, 0.6f}};
    check(front(0.7f) < 2.0f && front(-0.6f) == 2.3f, "half a front: the other half stays");
    check(moved({wall}, {0, 0.4f, 0}).y == 0.4f, "the people behind the front stay clear");
    check(moved({wall}, {0, 2.0f, 0.25f}).z > 0.265f && moved({wall}, {0, 0.4f, 1.0f}).z == 1.0f, "the bonnet buckles, the roof does not");

    dents.clear();
    for (float x : {-0.8f, 0.8f}) add(dents, {{x, 2.3f, 0}, {0, -1, 0}, 0.2f, 0.4f, -0.9f - x, 0.9f - x, -0.4f, 0.6f});
    check(dents.size() == 1, "both ends of a bumper on one wall: one dent");
    for (float y = 2.6f; y > 0; y -= 0.1f)
        for (float x = -1; x < 1; x += 0.3f) check(touches(wall, {x, y, 0}, {x + 0.1f, y, 0.1f}) || length(moved({wall}, {x, y, 0}) - Vec{x, y, 0}) == 0, "says so of every edge it moves");

    // The metal never folds: along the push, points keep their order, wherever two dents meet too.
    for (const bool two : {false, true})
        for (const float x : {-0.8f, -0.3f, 0.1f, 0.5f}) {
            dents.clear();
            for (int i = 0; i < 9; ++i) add(dents, {{0, 2, 0}, {0, -1, 0}, 0.4f, 0.3f, -0.9f, 0.9f});
            if (two) for (int i = 0; i < 9; ++i) add(dents, {{0.6f, 2, 0}, gore::unit({-0.8f, -0.6f, 0}, {}), 0.4f, 0.4f, -0.5f, 0.5f});
            float last = -9;
            bool order = true;
            for (float y = 0; y < 3.5f; y += 0.01f) {
                const float now = moved(dents, {x, y, 0.1f}).y;
                order = order && now >= last - 1e-3f;
                last = now;
            }
            check(order, two ? "two dents do not fold" : "the metal does not fold");
        }
    // A bullet: a small hollow of its own, also inside a dent, which stays as it was.
    dents = {wall};
    const Vec shot = moved(dents, {0.3f, 2.3f, 0.1f});
    check(length(unmoved(dents, shot) - Vec{0.3f, 2.3f, 0.1f}) < 0.05f, "back to where it was before the crash");
    check(add_mark(dents, {{0.3f, 2.3f, 0.1f}, {0, -1, 0}, 0.02f, 0.08f}) && dents.size() == 2 && dents[0].depth == wall.depth, "a mark is apart from a dent");
    check(std::fabs(length(moved(dents, {0.3f, 2.3f, 0.1f}) - shot) - 0.02f) < 0.002f && length(moved(dents, {0.5f, 2.3f, 0.1f}) - moved({wall}, {0.5f, 2.3f, 0.1f})) == 0, "a mark is small");
    for (int i = 0; i < 100; ++i) add_mark(dents, {{0.01f * i, 1.0f, 0.02f * i}, {0, -1, 0}, 0.02f, 0.08f});
    check(dents.size() <= 1 + kMostMarks && dents[0].depth == wall.depth, "marks never push a dent out");
    // Wheels: a hard blow reaches them, a light one does not.
    Vec way;
    const Vec wheel{-0.8f, 1.4f, -0.3f};
    check(wheel_hit({{{-1, 1.4f, 0}, {1, 0, 0}, 0.4f, 0.4f, -0.5f, 0.5f, -0.4f, 0.4f, 30, 0.4f}}, wheel, way) > 0 && way.x == 1, "a wheel hit from the side");
    check(wheel_hit({{{-1, 1.4f, 0}, {1, 0, 0}, 0.1f, 0.4f, -0.5f, 0.5f, -0.4f, 0.4f, 30, 0.1f}}, wheel, way) == 0, "a scratch spares the wheel");
    check(wheel_hit({{{1, -1.4f, 0}, {-1, 0, 0}, 0.4f, 0.4f, -0.5f, 0.5f, -0.4f, 0.4f, 30, 0.4f}}, wheel, way) == 0, "the other side's wheel is spared");
    dents.clear();
    for (int i = 0; i < 20; ++i) add(dents, {{-1, 1.4f, 0}, {1, 0, 0}, 0.4f, 0.4f, -0.5f, 0.5f, -0.4f, 0.4f, 20});
    check(wheel_hit(dents, wheel, way) == 0, "slower crashes never burst a tyre, however many");
    dents.clear();
    add(dents, {{-1, 1.4f, 0}, {1, 0, 0}, 0.1f, 0.4f, -0.5f, 0.5f, -0.4f, 0.4f, 30});
    for (int i = 0; i < 20; ++i) add(dents, {{-1, 1.4f, 0}, {1, 0, 0}, 0.4f, 0.4f, -0.5f, 0.5f, -0.4f, 0.4f, 20});
    check(dents.size() == 1 && wheel_hit(dents, wheel, way) == 0, "nor after a fast one that spared the wheel");
    add(dents, {{-1, 1.4f, 0}, {1, 0, 0}, 0.4f, 0.4f, -0.5f, 0.5f, -0.4f, 0.4f, 30});
    check(wheel_hit(dents, wheel, way) > 0, "a fast one that reaches it does");

    if (!g_failed) std::printf("ok\n");
    return g_failed != 0;
}
