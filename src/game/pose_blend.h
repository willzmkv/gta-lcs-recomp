// From one pose of a ped to another without the body losing its shape: bones turn, they are not averaged. Averaging the
// matrices of two bones a half turn apart gives a bone of no thickness. No game state here (tests/test_pose_blend.cpp).
#pragma once

#include "game/execution_data.h"
#include "game/gore_math.h"

#include <algorithm>
#include <array>
#include <cmath>

namespace lcs::game::pose_blend {

using execution::Basis;
using gore::Vec;
constexpr float kPi = 3.14159265f;

inline Basis basis_at(const float* m) { return {{m[0], m[1], m[2]}, {m[4], m[5], m[6]}, {m[8], m[9], m[10]}}; }
inline Vec place_at(const float* m) { return {m[12], m[13], m[14]}; }
inline void put(float* m, const Basis& b, Vec p) {
    const Vec rows[4] = {b.right, b.up, b.at, p};
    for (int i = 0; i < 4; ++i) m[i * 4] = rows[i].x, m[i * 4 + 1] = rows[i].y, m[i * 4 + 2] = rows[i].z;
}
inline Basis turned(const Basis& b, Vec axis, float angle) {
    return {gore::turned(b.right, axis, angle), gore::turned(b.up, axis, angle), gore::turned(b.at, axis, angle)};
}

// The turn (axis, 0..pi) that takes a to b.
inline float turn_between(const Basis& a, const Basis& b, Vec& axis) {
    const Vec twice = gore::cross(a.right, b.right) + gore::cross(a.up, b.up) + gore::cross(a.at, b.at); // 2 sin(angle) axis
    const float sine = gore::length(twice), cosine = gore::dot(a.right, b.right) + gore::dot(a.up, b.up) + gore::dot(a.at, b.at) - 1;
    if (sine > 1e-3f) axis = twice * (1 / sine);
    else if (cosine > 0) axis = {0, 0, 1};
    else { // half a turn: each axis and its image have the axis of the turn between them
        axis = {0, 0, 1};
        float most = 0;
        for (const Vec v : {a.right + b.right, a.up + b.up, a.at + b.at})
            if (const float n = gore::length(v); n > most) most = n, axis = v * (1 / n);
    }
    return std::atan2(sine, cosine);
}
inline Basis between(const Basis& a, const Basis& b, float k) {
    Vec axis;
    const float angle = turn_between(a, b, axis);
    return k >= 1 ? b : turned(a, axis, angle * k);
}
// Which way a bone of the trunk faces, round the vertical.
inline float facing(const float* bone) { return std::atan2(bone[9], bone[8]); }

// m, the new pose, becomes the pose k (0..1) of the way from `from`; both in one space, `middle` the line he turns round.
// The hips take the turn as a whole, the way `turn` says (kept by the caller, so that a half turn does not change its mind
// on the way); every other bone turns against the one it hangs from.
inline void blend(float* m, const float* from, const gore::Skeleton& s, int pelvis, Vec middle, float& turn, float k) {
    if (pelvis < 0) return;
    std::array<float, gore::kMaxBones * 16> to;
    std::copy(m, m + s.count * 16, to.begin());
    turn += std::remainder(facing(to.data() + pelvis * 16) - facing(from + pelvis * 16) - turn, 2 * kPi);
    const Vec up{0, 0, 1};
    const float back = -(1 - k) * turn;
    for (int i = 0; i < s.count; ++i) {
        const float *was = from + i * 16, *is = to.data() + i * 16;
        if (i == 0 || i == pelvis) {
            const Vec a = gore::turned(place_at(was) - middle, up, turn), b = place_at(is) - middle;
            put(m + i * 16, turned(between(turned(basis_at(was), up, turn), basis_at(is), k), up, back), middle + gore::turned(a + (b - a) * k, up, back));
            continue;
        }
        const int parent = s.parent[i];
        const Basis old = basis_at(from + parent * 16), now = basis_at(to.data() + parent * 16), here = basis_at(m + parent * 16);
        const auto within = [](const Basis& p, const Basis& b) { return Basis{p.in(b.right), p.in(b.up), p.in(b.at)}; };
        const Vec a = old.in(place_at(was) - place_at(from + parent * 16)), b = now.in(place_at(is) - place_at(to.data() + parent * 16));
        put(m + i * 16, execution::times(between(within(old, basis_at(was)), within(now, basis_at(is)), k), here), place_at(m + parent * 16) + here.out(a + (b - a) * k));
    }
}

} // namespace lcs::game::pose_blend
