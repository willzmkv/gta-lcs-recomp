#include "game/gore_math.h"

#include <cstdio>
#include <string>
#include <vector>

using namespace lcs::game::gore;

static int g_failed = 0;
static void check(bool ok, const char* what) {
    if (!ok) {
        std::printf("FAIL %s\n", what);
        ++g_failed;
    }
}

int main() {
    // A ped's bones as the game has them: tag, flags.
    const int bones[][2] = {{0, 0},  {1, 0},  {2, 0},  {3, 2},  {4, 0},  {5, 3},  {31, 2}, {32, 0},
                            {33, 0}, {34, 0}, {35, 1}, {21, 0}, {22, 0}, {23, 0}, {24, 0}, {25, 1},
                            {41, 2}, {42, 0}, {43, 0}, {54, 1}, {51, 0}, {52, 0}, {53, 0}, {55, 1}};
    std::vector<uint8_t> nodes;
    for (const auto& b : bones) {
        nodes.resize(nodes.size() + 16);
        nodes[nodes.size() - 16] = static_cast<uint8_t>(b[0]);
        nodes[nodes.size() - 14] = static_cast<uint8_t>(b[1]);
    }
    Skeleton s;
    check(s.read(nodes.data(), 24), "read");
    const auto branch = [&](int node) {
        std::string out;
        for (int i = 0, root = s.index(bone_of(node)); i < s.count; ++i)
            if (i >= root && s.under(i, root)) out += std::to_string(s.id[i]) + " ";
        return out;
    };
    check(branch(kHead) == "5 ", "head");
    check(branch(kArmL) == "32 33 34 35 ", "left arm");
    check(branch(kArmR) == "22 23 24 25 ", "right arm");
    check(branch(kLegL) == "41 42 43 54 ", "left leg");
    check(branch(kLegR) == "51 52 53 55 ", "right leg");
    check(!s.read(nodes.data(), 65) && !s.read(nullptr, 24), "bad skeletons");

    Flight f;
    f.middle = {0, 0, 1.5f};
    f.velocity = {1, 0, 2};
    f.floor = 0.05f;
    f.landing = flight_seconds(f.velocity.z, f.middle.z - f.floor);
    f.angle = 3.0f;
    Vec at;
    float angle = 0;
    place(f, 0, at, angle);
    check(length(at - f.middle) < 1e-4f && angle == 0, "starts where it was");
    place(f, f.landing - 1e-4f, at, angle);
    check(std::fabs(at.z - f.floor) < 1e-2f, "reaches the floor");
    place(f, 100, at, angle);
    check(std::fabs(at.z - f.floor) < 1e-4f && std::fabs(angle - 3.0f) < 1e-4f, "rests on it, turned");
    Vec later;
    place(f, 200, later, angle);
    check(length(later - at) < 1e-6f, "stays there");

    // a leg bent at the knee, in several poses: level and flat on its side
    for (int k = 0; k < 40; ++k) {
        const float a = 0.37f * static_cast<float>(k);
        const Vec turn = unit({std::sin(a), std::cos(2 * a), std::sin(3 * a)}, {1, 0, 0});
        const Vec knee = turned({0, 0.2f, -0.4f}, turn, a), foot = turned({0, 0, -0.8f}, turn, a);
        const Vec along = unit(foot, {0, 0, 1}), level = unit({along.x, along.y, 0}, {1, 0, 0});
        Vec axis;
        lay_down(along, unit(cross(knee, foot), {}), level, axis, angle);
        const Vec k2 = turned(knee, axis, angle), f2 = turned(foot, axis, angle);
        check(std::fabs(k2.z) < 2e-3f && std::fabs(f2.z) < 2e-3f && length(unit(f2, {}) - level) < 2e-3f, "lies flat");
    }

    check(part_killed_at(26, 2, 0) == kArmL && part_killed_at(26, 5, 0) == kLegR, "rifle on a limb");
    check(part_killed_at(17, 6, 0) == kHead && part_killed_at(17, 0, 0) == 0, "pistol: head, chest");
    check(part_killed_at(10, 0, 0) == kHead && part_killed_at(10, 0, 3) == kArmR, "a blade rolls");
    check(part_killed_at(0, 6, 0) == 0 && part_killed_at(7, 0, 0) == 0 && part_killed_at(39, 0, 0) == 0, "fists, hammer, blast");
    check(hits_needed(17) > 1 && hits_needed(22) > hits_needed(17) && hits_needed(19) > 5, "no gun takes a part off with one shot");
    if (!g_failed) std::printf("ok\n");
    return g_failed != 0;
}
