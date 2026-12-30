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
    float radius = 0; // metres: how far across it fades beyond the span
    // What hit it, across the push, from `at` (see Across): a wall presses the whole front flat, a post only its own width.
    float left = 0, right = 0, down = 0, up = 0;
};

inline float smooth(float t) {
    t = std::clamp(t, 0.0f, 1.0f);
    return t * t * (3.0f - 2.0f * t);
}
// The two ways across a push: level, and up along the body.
struct Across {
    Vec side, up;
};
inline Across across(Vec push) {
    const Vec side = gore::unit(cross({0, 0, 1}, push), {1, 0, 0});
    return {side, cross(push, side)};
}
inline constexpr size_t kMostDents = 16;
inline constexpr float kDeepest = 0.65f;

// Between the axles people sit, and the frame holds.
inline float deepest_at(Vec at) { return 0.2f + (kDeepest - 0.2f) * smooth((std::fabs(at.y) - 0.9f) / 0.45f); }
// How far behind the place that was hit the metal still gives: short, a crash crushes what is before the wheels and leaves
// their arches; long enough that it never folds through itself.
inline float length_of(const Dent& d) { return 0.15f + 1.5f * d.depth; }
// From -1 to 1 and back once in every unit, with sharp turns: a crease.
inline float zigzag(float v) { return std::fabs(v - std::floor(v) - 0.5f) * 4.0f - 1.0f; }

// One more hit. Near an older dent it deepens that one, less the deeper it already is. False: nothing to see changed.
inline bool add(std::vector<Dent>& dents, Dent hit) {
    Dent* closest = nullptr;
    float best = 0.4f;
    for (Dent& d : dents) {
        const Vec to = hit.at - d.at;
        const Across a = across(d.push);
        // What is left between them, beyond what each of them covers.
        const float x = dot(to, a.side), z = dot(to, a.up), same = dot(d.push, hit.push);
        const float aside = std::max({0.0f, x + hit.left - d.right, d.left - x - hit.right}), over = std::max({0.0f, z + hit.down - d.up, d.down - z - hit.up});
        const float away = same > 0.9f ? std::sqrt(aside * aside + over * over + dot(to, d.push) * dot(to, d.push)) : gore::length(to);
        if (same > 0.5f && away < best) best = away, closest = &d;
    }
    if (!closest && dents.size() >= kMostDents) { // full: the shallowest makes room
        closest = &*std::min_element(dents.begin(), dents.end(), [](const Dent& a, const Dent& b) { return a.depth < b.depth; });
        if (closest->depth >= hit.depth) return false;
        *closest = {};
    }
    if (!closest) closest = &dents.emplace_back();
    if (closest->depth <= 0) *closest = hit, closest->depth = 0;
    else if (dot(closest->push, hit.push) > 0.9f) { // a wider one the same way: as wide as both
        const Across a = across(closest->push);
        const float x = dot(hit.at - closest->at, a.side), z = dot(hit.at - closest->at, a.up);
        closest->left = std::min(closest->left, x + hit.left), closest->right = std::max(closest->right, x + hit.right);
        closest->down = std::min(closest->down, z + hit.down), closest->up = std::max(closest->up, z + hit.up);
    }
    const float most = deepest_at(closest->at), before = closest->depth;
    closest->depth = std::min(most, closest->depth + hit.depth * std::max(0.0f, 1.0f - closest->depth / most));
    closest->radius = std::max({closest->radius, hit.radius, closest->depth * 1.1f});
    return closest->depth - before > 0.005f;
}

// How much of a dent's depth a point of the body goes: 1 at the place that was hit, 0 out of reach.
inline float reach(const Dent& d, Vec p) {
    const Vec to = p - d.at;
    const Across a = across(d.push);
    const float t = dot(to, d.push), x = dot(to, a.side), z = dot(to, a.up), l = length_of(d);
    const float aside = std::max({0.0f, d.left - x, x - d.right}), over = std::max({0.0f, d.down - z, z - d.up});
    const float q = (aside * aside + over * over) / (d.radius * d.radius);
    if (q >= 1.0f || t >= l) return 0.0f;
    // What stood out before the place is pressed back to it; behind it the metal gives less and less.
    const float along = t >= 0 ? std::pow(1.0f - t / l, 1.5f) : (1.0f + 1.5f * std::min(-t, 0.25f) / l) * (1.0f - smooth((-t - 0.25f) / l));
    return (1.0f - q) * (1.0f - q) * along;
}
// Whether a dent may move something between two points. Never says no to one it does.
inline bool touches(const Dent& d, Vec a, Vec b) {
    const Across c = across(d.push);
    const auto apart = [&](Vec way, float from, float to) {
        const float p = dot(a - d.at, way), q = dot(b - d.at, way);
        return std::max(p, q) < from || std::min(p, q) > to;
    };
    const float l = length_of(d);
    return !apart(d.push, -0.25f - l, l) && !apart(c.side, d.left - d.radius, d.right + d.radius) && !apart(c.up, d.down - d.radius, d.up + d.radius);
}

inline Vec moved(const std::vector<Dent>& dents, Vec p) {
    Vec sum;
    float deepest = 0, lift = 0, torn = 0;
    Vec creased;
    for (const Dent& d : dents) {
        const float k = reach(d, p);
        if (k <= 0) continue;
        // Metal does not give evenly; never along the push, where it would fold.
        const Across a = across(d.push);
        const float x = dot(p, a.side), z = dot(p, a.up), by = d.depth * k * (1.0f + 0.13f * std::sin(x * 7.0f + z * 3.0f + d.at.y) * std::sin(z * 8.0f - x * 4.0f));
        sum = sum + d.push * by;
        deepest = std::max(deepest, by);
        // Pushed together from the end, the bonnet or the boot lid buckles up in the middle.
        const float t = dot(p - d.at, d.push) / length_of(d);
        if (t > 0 && std::fabs(d.push.y) > 0.6f) {
            const float bow = 16.0f * t * t * (1.0f - t) * (1.0f - t), side = k / std::pow(1.0f - t, 1.5f);
            lift = std::max(lift, 0.3f * d.depth * bow * side * smooth((p.z - 0.05f) / 0.2f) * smooth((0.45f - p.z) / 0.15f));
        }
        // What is crushed is creased: across the push, up and to the sides.
        const float along = dot(p, d.push), crease = std::min(0.05f, 0.12f * d.depth) * std::min(1.0f, 2.5f * k);
        if (crease > torn) {
            torn = crease;
            creased = a.up * (crease * zigzag(along * 2.1f + x * 0.9f + d.at.x)) + a.side * (crease * zigzag(along * 1.8f - z * 1.3f + d.at.x * 2.0f));
        }
    }
    if (deepest <= 0) return p;
    // Dents over one another do not add up.
    const float most = std::min(deepest, deepest_at(p)), size = gore::length(sum);
    if (size > most) sum = sum * (most / size);
    return p + sum + creased + Vec{0, 0, lift};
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
