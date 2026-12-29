// Crouched steps and rolls (src/game/crouch_motion.h).
#include "game/crouch_motion.h"

#include <cstdio>

using namespace lcs::game;
using namespace lcs::game::crouch;

static int g_failed = 0;
#define CHECK(ok) \
    do { \
        if (!(ok)) std::printf("FAIL %d: %s\n", __LINE__, #ok), ++g_failed; \
    } while (0)

int main() {
    // The stick: San Andreas' rules.
    CHECK(command_of(1, 0, false).roll == 0 && command_of(1, 0, false).walk == 1);
    CHECK(command_of(1, 0, true).roll == 1 && command_of(-0.95f, 0.05f, true).roll == -1);
    CHECK(command_of(0.7f, 0.7f, true).roll == 0 && command_of(0, -1, true).walk == -1);

    // A standing foot does not slide, and the path has no jumps.
    for (const float walk : {1.0f, 0.5f, 0.2f, -1.0f, -0.4f}) {
        const float speed = walk * (walk > 0 ? kForward : kBackward), cycle = cycle_of(walk), stance = stance_of(walk);
        for (int i = 0; i < 1000; ++i) {
            const float a = i / 1000.0f, b = a + 0.001f;
            const Foot p = foot_at(a, speed, cycle, stance), q = foot_at(b, speed, cycle, stance);
            if (b < stance) CHECK(std::fabs(q.along - p.along + speed * cycle * 0.001f) < 1e-4f && p.lift == 0);
            CHECK(std::fabs(q.along - p.along) < 0.02f && std::fabs(q.lift - p.lift) < 0.02f && std::fabs(q.pitch - p.pitch) < 0.05f);
        }
    }

    // The leg is long enough for every place of the foot: one that is not would slide.
    for (float walk = -1.0f; walk <= 1.0f; walk += 0.05f) {
        if (std::fabs(walk) < 0.02f) continue;
        const float speed = walk * (walk > 0 ? kForward : kBackward), stance = stance_of(walk);
        CHECK(std::fabs(speed) * cycle_of(walk) * stance * 0.5f <= kReach + 1e-4f && stance > 0.3f);
    }

    // The bones keep their lengths, the knee goes to the front, a target out of reach is only approached.
    for (const Vec target : {Vec{0, 0.4f, -0.5f}, Vec{0.1f, -0.4f, -0.5f}, Vec{0, 2, -1}}) {
        const Leg l = bend({}, target, {0, 1, 0}, 0.42f, 0.44f);
        CHECK(std::fabs(gore::length(l.knee) - 0.42f) < 1e-3f && std::fabs(gore::length(l.ankle - l.knee) - 0.44f) < 1e-3f);
        CHECK(gore::dot(l.knee - l.ankle * 0.5f, {0, 1, 0}) > -1e-4f);
    }

    // Carrying a bone keeps its axes square; onto the same frame it changes nothing.
    const Basis f = frame({0, 0.3f, -1}, {1, 0.1f, 0}), g = frame({0.2f, 1, -0.4f}, {1, 0, 0}), b = carry({}, f, g);
    CHECK(std::fabs(gore::dot(b.right, b.up)) < 1e-4f && std::fabs(gore::length(b.at) - 1) < 1e-4f);
    CHECK(gore::length(carry({}, f, f).up - Vec{0, 1, 0}) < 1e-4f);

    // A roll starts and ends as the crouched pose.
    CHECK(roll_at(0).chest == 0 && roll_at(0).hips == 0 && roll_at(0).tuck == 0 && roll_at(kRollTime).chest == 1 && roll_at(kRollTime).hips == 1 && roll_at(kRollTime).tuck == 0);
    CHECK(roll_at(kRollTime / 2).tuck == 1 && std::fabs(roll_at(kRollTime).way - 1) < 1e-5f);
    return g_failed ? 1 : 0;
}
