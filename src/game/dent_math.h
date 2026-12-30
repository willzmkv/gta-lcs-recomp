// The dents of a car's body, in the car's own space (x right, y forward, z up; metres). No game state here
// (tests/test_dent_math.cpp).
#pragma once

#include "game/gore_math.h"

#include <vector>

namespace lcs::game::dents {

using gore::Vec;

struct Dent {
    Vec at, push;     // where it was hit, and the way the metal went (length 1)
    float depth = 0;  // metres at the middle
    float radius = 0; // metres, across; along the push it reaches 1.6 times that
};

inline constexpr size_t kMostDents = 16;
inline constexpr float kDeepest = 0.55f;

// Between the axles people sit, and the frame holds.
inline float deepest_at(Vec at) { return std::fabs(at.y) < 0.9f ? 0.16f : kDeepest; }

// One more hit. Near an older dent it deepens that one, less the deeper it already is. False: nothing to see changed.
inline bool add(std::vector<Dent>& dents, Dent hit) {
    Dent* closest = nullptr;
    float best = 0.4f;
    for (Dent& d : dents) {
        const float away = gore::length(d.at - hit.at);
        if (dot(d.push, hit.push) > 0.5f && away < best) best = away, closest = &d;
    }
    if (!closest && dents.size() >= kMostDents) { // full: the shallowest makes room
        closest = &*std::min_element(dents.begin(), dents.end(), [](const Dent& a, const Dent& b) { return a.depth < b.depth; });
        if (closest->depth >= hit.depth) return false;
        *closest = {};
    }
    if (!closest) closest = &dents.emplace_back();
    if (closest->depth <= 0) closest->at = hit.at, closest->push = hit.push;
    const float most = deepest_at(closest->at), before = closest->depth;
    closest->depth = std::min(most, closest->depth + hit.depth * std::max(0.0f, 1.0f - closest->depth / most));
    // Wide enough that the metal never folds through itself: see moved().
    closest->radius = std::max({closest->radius, hit.radius, closest->depth * 1.1f});
    return closest->depth - before > 0.005f;
}

// How far a point of the body is within reach: 1 at the middle, 0 from the edge on.
inline float reach(const Dent& d, Vec p) {
    const Vec to = p - d.at;
    const float along = dot(to, d.push), r = d.radius, side2 = dot(to, to) - along * along;
    const float q = side2 / (r * r) + along * along / (2.56f * r * r);
    return q < 1.0f ? (1.0f - q) * (1.0f - q) : 0.0f;
}

inline Vec moved(const std::vector<Dent>& dents, Vec p) {
    Vec sum;
    float total = 0, deepest = 0;
    for (const Dent& d : dents) {
        const float by = d.depth * reach(d, p);
        sum = sum + d.push * by;
        total += by, deepest = std::max(deepest, by);
    }
    if (total <= 0) return p;
    // Overlapping dents do not add up beyond a little more than the deepest of them.
    const float most = std::min(kDeepest, deepest * 1.35f), size = gore::length(sum);
    if (size > most) sum = sum * (most / size);
    // Metal does not give evenly.
    const float uneven = 1.0f + 0.16f * std::sin(p.x * 11.0f + p.z * 5.0f) * std::sin(p.y * 9.0f - p.z * 7.0f);
    return p + sum * uneven;
}

// The normal of the bent surface: the plane square to it, moved.
inline Vec bent_normal(const std::vector<Dent>& dents, Vec p, Vec n) {
    const Vec a = gore::unit(cross(n, std::fabs(n.x) < 0.8f ? Vec{1, 0, 0} : Vec{0, 1, 0}), {0, 0, 1}), b = cross(n, a);
    constexpr float h = 0.01f;
    const Vec da = moved(dents, p + a * h) - moved(dents, p - a * h), db = moved(dents, p + b * h) - moved(dents, p - b * h);
    const Vec out = gore::unit(cross(da, db), n);
    return dot(out, n) < 0 ? n : out;
}

} // namespace lcs::game::dents
