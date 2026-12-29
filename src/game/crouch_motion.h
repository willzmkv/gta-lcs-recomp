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
// San Andreas' pace: long low strides forward, slow careful steps back.
constexpr float kForward = 3.7f, kBackward = 1.85f;  // at full stick
constexpr float kRollTime = 0.93f, kRollLength = 2.8f;
// San Andreas' posture too: not a squat. The hips are high, the back is far down and still, the head looks ahead; only the
// legs work, straight ahead.
constexpr float kHipsHigh = 0.8f;                                  // the pelvis over the ground
constexpr Vec kBackForward{0.16f, 0.84f, 0.52f}, kBackBackward{0.16f, 0.66f, 0.73f}; // from the hips to the neck
constexpr float kReach = 0.5f;                                    // a foot on the ground, before or behind the hip, at most; less backwards, on a flat foot
inline float cycle_of(float walk) { // seconds for both feet once; slower steps are shorter and rarer
    return (walk < 0 ? 1.0f : 0.73f) / (0.45f + 0.55f * std::fabs(walk));
}
inline float stance_of(float walk) { // the part of it a foot stands: as long as the leg reaches
    const float stride = std::fabs(walk) * (walk < 0 ? kBackward : kForward) * cycle_of(walk);
    return std::min(0.6f, 2.0f * (walk < 0 ? 0.84f : 1.0f) * kReach / std::max(0.01f, stride));
}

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
inline Foot foot_at(float phase, float speed, float cycle, float stance) {
    phase -= std::floor(phase);
    const float half = speed * cycle * stance * 0.5f, fast = std::clamp(speed / kForward, 0.0f, 1.0f);
    if (phase < stance) { // the heel first, off the toes at last
        const float t = phase / stance;
        return {half * (1.0f - 2.0f * t), 0, speed > 0 ? 0.22f * fast * (1.0f - smooth(t / 0.25f)) - 0.75f * smooth((t - 0.6f) / 0.4f) : 0.0f};
    }
    const float t = (phase - stance) / (1.0f - stance), up = std::sin(kPi * std::pow(t, 0.8f));
    return {half * (2.0f * smooth(t) - 1.0f), (speed > 0 ? 0.1f + 0.14f * fast : 0.1f) * up,
            speed > 0 ? -0.75f * (1.0f - smooth(t * 1.5f)) + 0.22f * fast * smooth((t - 0.5f) * 2.0f) : -0.12f * up};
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

// A roll at `t`: over the shoulder, the back and up again. How far the chest and, after it, the hips have turned; how
// far it has gone; how low and tucked in the body is; all 0..1.
struct Roll {
    float chest = 0, hips = 0, way = 0, tuck = 0;
};
inline Roll roll_at(float t) {
    const float k = std::clamp(t / kRollTime, 0.0f, 1.0f);
    return {smooth((k - 0.06f) / 0.76f), smooth((k - 0.16f) / 0.78f), 0.3f * k + 0.7f * smooth(k / 0.92f), std::min(smooth(k / 0.24f), smooth((1.0f - k) / 0.3f))};
}

} // namespace lcs::game::crouch
