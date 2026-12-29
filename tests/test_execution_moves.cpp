// The port's own executions (src/game/execution_moves.h) on the player's skeleton, as measured in the game.
#include "game/execution_moves.h"

#include <cstdio>
#include <cstdlib>

using namespace lcs::game;
using namespace lcs::game::execution;
using namespace lcs::game::execution::moves;

namespace {
int g_failed = 0;
bool g_talk = false;

struct Rest { int tag, parent; Vec at, x, y; }; // standing, in the ped's space
constexpr Rest kRest[] = {
    {0, 0, {-.04f, -.02f, .98f}, {1, 0, 0}, {0, 1, 0}},          {1, 0, {-.04f, -.02f, .98f}, {-.06f, -.02f, .99f}, {0, .99f, .02f}},
    {2, 1, {-.05f, -.07f, .97f}, {0, 0, 1}, {0, 1, 0}},          {3, 2, {-.05f, -.07f, 1.21f}, {0, .08f, .99f}, {0, .99f, -.08f}},
    {4, 3, {-.05f, -.05f, 1.48f}, {0, .27f, .96f}, {0, .96f, -.27f}}, {5, 4, {-.05f, 0, 1.66f}, {.14f, .13f, .97f}, {-.08f, .98f, -.12f}},
    {31, 3, {-.09f, -.05f, 1.48f}, {-.99f, -.08f, 0}, {.08f, -.99f, .08f}}, {32, 31, {-.27f, -.06f, 1.48f}, {-.17f, .09f, -.98f}, {-.37f, -.92f, 0}},
    {33, 32, {-.32f, -.04f, 1.22f}, {-.07f, .32f, -.94f}, {-.4f, -.87f, -.26f}}, {34, 33, {-.34f, .04f, .96f}, {-.1f, .32f, -.93f}, {.82f, -.49f, -.26f}},
    {21, 3, {-.01f, -.05f, 1.48f}, {.98f, -.12f, 0}, {-.11f, -.98f, .08f}}, {22, 21, {.16f, -.07f, 1.46f}, {.2f, .1f, -.97f}, {.48f, -.87f, 0}},
    {23, 22, {.21f, -.04f, 1.21f}, {.03f, .39f, -.91f}, {.52f, -.78f, -.31f}}, {24, 23, {.22f, .06f, .95f}, {.02f, .12f, -.99f}, {-.91f, -.4f, -.07f}},
    {41, 1, {-.15f, -.02f, .97f}, {-.06f, .17f, -.98f}, {-.08f, .97f, .18f}}, {42, 41, {-.18f, .05f, .54f}, {0, -.23f, -.97f}, {-.1f, .96f, -.23f}},
    {43, 42, {-.19f, -.04f, .13f}, {0, 0, -1}, {-.12f, .99f, 0}}, {54, 43, {-.22f, .18f, .01f}, {0, 0, -1}, {-.12f, .99f, 0}},
    {51, 1, {.06f, -.01f, .98f}, {.04f, .08f, -.99f}, {.11f, .98f, .09f}}, {52, 51, {.08f, .01f, .53f}, {0, -.13f, -.99f}, {.12f, .98f, -.12f}},
    {53, 52, {.09f, -.03f, .11f}, {0, 0, -1}, {.14f, .98f, 0}}, {55, 53, {.13f, .19f, 0}, {0, 0, -1}, {.14f, .98f, 0}},
};

Shape shape() {
    Shape s;
    s.count = static_cast<int>(std::size(kRest));
    std::array<Basis, 32> axes;
    const auto index = [](int tag) { for (int i = 0; i < static_cast<int>(std::size(kRest)); ++i) if (kRest[i].tag == tag) return i; return 0; };
    for (int i = 0; i < s.count; ++i) {
        const Vec x = gore::unit(kRest[i].x, {}), z = gore::unit(gore::cross(x, kRest[i].y), {});
        axes[i] = {x, gore::cross(z, x), z};
        const int up = index(kRest[i].parent);
        s.id[i] = static_cast<uint8_t>(kRest[i].tag), s.parent[i] = static_cast<uint8_t>(up);
        if (i) s.offset[i] = axes[up].in(kRest[i].at - kRest[up].at);
        s.local[i] = {axes[up].in(axes[i].right), axes[up].in(axes[i].up), axes[up].in(axes[i].at)};
    }
    return s;
}

void check(bool ok, const char* what, int weapon, int level, float t, float value = 0) {
    if (ok) return;
    ++g_failed;
    if (g_talk || g_failed < 40) std::printf("FAIL %s: weapon %d level %d at %.2f s (%.3f)\n", what, weapon, level, t, value);
}
} // namespace

int main(int, char**) {
    g_talk = std::getenv("TALK") != nullptr;
    const Shape s = shape();
    for (const int weapon : {5, 6, 10, 11, 17, 22, 19, 26}) {
        for (int level = 1; level <= 3; ++level) {
            for (const Vec from : {Vec{0, -0.95f, 0}, Vec{0.5f, -1.3f, 0}, Vec{-0.3f, -0.6f, 0}}) {
            const Move m = make(weapon, level, from);
            const bool gun = weapon >= 17;
            check(m.length > 1.5f && m.length < 7 && m.victim_end >= m.length, "length", weapon, level, m.length);
            check(gun == !m.shots.empty(), "shots", weapon, level, 0);
            Posed before_a, before_v;
            float worst[2]{}, when[2]{}, low = 1, low_at = 0; int low_bone = 0; float crossed = 1, crossed_at = 0, inside = 1, inside_at = 0;
            for (int f = 0; f <= static_cast<int>(m.victim_end * 60); ++f) {
                const float t = static_cast<float>(f) / 60.0f;
                const Posed v = solve(m.victim, s, t, nullptr, false), a = solve(m.attacker, s, t, &v, gun);
                for (const Posed* p : {&a, &v}) {
                    const Posed& was = p == &a ? before_a : before_v;
                    for (int i = 0; i < s.count; ++i) {
                        const Bone& b = p->bone[i];
                        const float square = std::fabs(gore::dot(b.axes.right, b.axes.up)) + std::fabs(gore::dot(b.axes.right, b.axes.at)) +
                                             std::fabs(gore::length(b.axes.at) - 1) + std::fabs(gore::length(b.axes.right) - 1);
                        check(square < 0.01f, "axes", weapon, level, t, square); // also: not a number
                        check(gore::dot(gore::cross(b.axes.right, b.axes.up), b.axes.at) > 0.99f, "mirrored", weapon, level, t);
                        if (i) check(std::fabs(gore::length(b.at - p->bone[s.parent[i]].at) - gore::length(s.offset[i])) < (s.id[i] == 22 || s.id[i] == 32 ? 0.085f : 0.004f), "bone length", weapon, level, t, static_cast<float>(s.id[i]));
                        if (b.at.z < low) low = b.at.z, low_at = t, low_bone = s.id[i] + (p == &a ? 100 : 0);
                        if (f) check(gore::length(b.at - was.bone[i].at) < 0.36f, "jump", weapon, level, t, static_cast<float>(s.id[i]));
                    }
                }
                for (int side = 0; side < 2; ++side)
                    if (t <= m.length && a.miss[side] > worst[side]) worst[side] = a.miss[side], when[side] = t;
                if (gore::length({a.chest_at.x - v.chest_at.x, a.chest_at.y - v.chest_at.y, a.chest_at.z - v.chest_at.z}) < 0.2f) check(false, "bodies in one place", weapon, level, t);
                if (t <= m.length) {
                    const auto fore = [&](int k) { return a.arm[k + 1] + (a.arm[k + 2] - a.arm[k + 1]) * 0.75f; };
                    const float arms = std::min(apart(a.arm[1], fore(0), a.arm[4], fore(3)), std::min(apart(a.arm[1], fore(0), a.arm[3], a.arm[4]), apart(a.arm[0], a.arm[1], a.arm[4], fore(3))));
                    if (arms < crossed) crossed = arms, crossed_at = t;
                    for (const int k : {0, 3}) {
                        const float d = apart(a.arm[k + 1], fore(k), a.hips_at, a.chest_at + a.chest.at * 0.15f);
                        if (d < inside) inside = d, inside_at = t;
                    }
                }
                before_a = a, before_v = v;
            }
            if (g_talk) std::printf("weapon %2d level %d: %.1f s, hands short %.2f at %.2f, %.2f at %.2f, lowest %.2f at %.2f (%d)\n", weapon, level, m.length, worst[0], when[0], worst[1], when[1], low, low_at, low_bone);
            if (g_talk) std::printf("arms %d:%d apart %.2f at %.2f, from the chest %.2f at %.2f\n", weapon, level, crossed, crossed_at, inside, inside_at);
            check(crossed > 0.065f, "arms through each other", weapon, level, crossed_at, crossed);
            check(inside > 0.12f, "arm in the own chest", weapon, level, inside_at, inside);
            check(worst[0] < 0.1f, "left hand short", weapon, level, when[0], worst[0]);
            check(worst[1] < 0.1f, "right hand short", weapon, level, when[1], worst[1]);
            check(low > -0.06f, "in the ground", weapon, level, low_at, low);
            const Posed end = solve(m.victim, s, m.victim_end, nullptr, false);
            check(end.head_at.z < 0.4f && end.chest_at.z < 0.35f, "does not lie", weapon, level, m.victim_end, end.head_at.z);
            }
        }
    }
    return g_failed ? 1 : 0;
}
