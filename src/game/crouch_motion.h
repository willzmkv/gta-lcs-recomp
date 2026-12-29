#pragma once

#include "game/execution_data.h"

#include <algorithm>
#include <cmath>

// Walking and rolling while crouched. The game has the crouched pose and no movement for it: the steps are worked out
// here, no animation file is needed. Metres and seconds; in the ped's space x is right, y forward, z up.
namespace lcs::game::crouch {

using gore::Vec;
using execution::Basis;

constexpr float kPi = 3.14159265f;
constexpr float kForward = 2.8f, kBackward = 1.8f; // at full stick
constexpr float kCycle = 0.62f;                    // both feet once, at full stick
constexpr float kStance = 0.56f;                   // the part of it a foot stands
constexpr float kRollTime = 0.9f, kRollLength = 2.6f;

inline float smooth(float t) {
    t = std::clamp(t, 0.0f, 1.0f);
    return t * t * (3.0f - 2.0f * t);
}

// What the stick asks for. Aiming, forward and back only, and all the way to a side is a roll; else the ped turns to
// where the stick points and walks there.
struct Command {
    float walk = 0; // -1..1
    int roll = 0;   // -1 left, 1 right
};
inline Command command_of(float right, float forward, bool aiming) {
    if (!aiming) return {std::min(1.0f, std::hypot(right, forward)), 0};
    if (std::fabs(right) >= 0.9f && std::fabs(forward) < 0.1f) return {0, right < 0 ? -1 : 1};
    return {std::clamp(forward, -1.0f, 1.0f), 0};
}

struct Foot {
    float along = 0, lift = 0; // metres, from under the hip
    float pitch = 0;           // radians, toes up
};
// phase: 0..1 of the cycle. A standing foot goes back exactly as fast as the ped goes forward: it does not slide.
inline Foot foot_at(float phase, float speed, float cycle) {
    phase -= std::floor(phase);
    const float half = speed * cycle * kStance * 0.5f;
    if (phase < kStance) {
        const float t = phase / kStance;
        return {half * (1.0f - 2.0f * t), 0, -0.55f * smooth((t - 0.7f) / 0.3f) * (speed > 0 ? 1.0f : 0.0f)};
    }
    const float t = (phase - kStance) / (1.0f - kStance), up = std::sin(kPi * t);
    return {half * (2.0f * smooth(t) - 1.0f), 0.13f * up, speed > 0 ? -0.55f * (1.0f - smooth(t * 1.6f)) + 0.15f * up : 0.1f * up};
}

struct Leg {
    Vec knee, ankle;
};
inline Leg bend(Vec hip, Vec target, Vec knee_way, float thigh, float shin) {
    const Vec n = gore::unit(target - hip, {0, 0, -1});
    const float d = std::clamp(gore::length(target - hip), std::fabs(thigh - shin) + 0.01f, thigh + shin - 0.005f);
    const Vec across = gore::unit(knee_way - n * gore::dot(knee_way, n), {0, 1, 0});
    const float x = (thigh * thigh - shin * shin + d * d) / (2 * d);
    return {hip + n * x + across * std::sqrt(std::max(0.0f, thigh * thigh - x * x)), hip + n * d};
}

// A bone's axes carried from one pair of directions to another: along, and the hinge it bends about.
inline Basis frame(Vec along, Vec hinge) {
    along = gore::unit(along, {0, 0, -1});
    hinge = gore::unit(hinge - along * gore::dot(hinge, along), {1, 0, 0});
    return {along, hinge, gore::cross(along, hinge)};
}
inline Basis carry(const Basis& bone, const Basis& from, const Basis& to) {
    return {to.out(from.in(bone.right)), to.out(from.in(bone.up)), to.out(from.in(bone.at))};
}

// A roll at `t`: how far it has turned and gone, 0..1, and how tucked in the body is.
struct Roll {
    float turn = 0, way = 0, tuck = 0;
};
inline Roll roll_at(float t) {
    const float k = std::clamp(t / kRollTime, 0.0f, 1.0f);
    return {smooth(k), 0.35f * k + 0.65f * smooth(k), std::min(smooth(k / 0.25f), smooth((1.0f - k) / 0.25f))};
}

} // namespace lcs::game::crouch
