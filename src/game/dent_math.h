// The dents of a car's body, in the car's own space (x right, y forward, z up; metres). No game state here
// (tests/test_dent_math.cpp).
#pragma once

#include "game/gore_math.h"

#include <algorithm>
#include <utility>
#include <vector>

namespace lcs::game::dents {

using gore::Vec;

struct Dent {
    Vec at, push;     // where it was hit, and the way the metal went (length 1)
    float depth = 0;  // metres at the middle
    float radius = 0; // metres: how far across it fades beyond the span
    // What hit it, across the push, from `at` (see Across): a wall presses the whole front flat, a post only its own width.
    float left = 0, right = 0, down = 0, up = 0;
    float speed = 0; // m/s the hit took from the car
    float hard = 0;  // how deep it was after the last hit hard enough for the wheels (kWheelSpeed)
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

// A bullet or a blow leaves a mark: small, and apart from the dents of a crash, which would swallow it.
inline constexpr float kMarkRadius = 0.2f; // narrower than this it is a mark
inline constexpr size_t kMostMarks = 16;
inline bool is_mark(const Dent& d) { return d.radius < kMarkRadius; }

// Only a crash this hard, 90 km/h into a wall, bends a wheel and bursts its tyre; light ones never do, nor deepen a hard one to it.
inline constexpr float kWheelSpeed = 25.0f;

// Between the axles people sit, and the frame holds.
inline float deepest_at(Vec at) { return 0.26f + (kDeepest - 0.26f) * smooth((std::fabs(at.y) - 0.9f) / 0.45f); }
// How far behind the place that was hit the metal still gives: short, a crash crushes what is before the wheels and leaves
// their arches; long enough that it never folds through itself.
// A mark is looked for this far in: the sheet lies behind the shape a bullet stops at.
inline constexpr float kMarkReach = 0.25f;
inline float length_of(const Dent& d) { return is_mark(d) ? kMarkReach : 0.15f + 1.5f * d.depth; }

// One more hit. Near an older dent it deepens that one, less the deeper it already is. False: nothing to see changed.
inline bool add(std::vector<Dent>& dents, Dent hit) {
    Dent* closest = nullptr;
    float best = 0.4f;
    for (Dent& d : dents) {
        if (is_mark(d)) continue;
        const Vec to = hit.at - d.at;
        const Across a = across(d.push);
        // What is left between them, beyond what each of them covers.
        const float x = dot(to, a.side), z = dot(to, a.up), same = dot(d.push, hit.push);
        const float aside = std::max({0.0f, x + hit.left - d.right, d.left - x - hit.right}), over = std::max({0.0f, z + hit.down - d.up, d.down - z - hit.up});
        const float away = same > 0.9f ? std::sqrt(aside * aside + over * over + dot(to, d.push) * dot(to, d.push)) : gore::length(to);
        if (same > 0.5f && away < best) best = away, closest = &d;
    }
    if (!closest && dents.size() >= kMostDents + static_cast<size_t>(std::count_if(dents.begin(), dents.end(), is_mark))) { // full: the shallowest makes room
        closest = &*std::min_element(dents.begin(), dents.end(), [](const Dent& a, const Dent& b) { return std::pair(is_mark(a), a.depth) < std::pair(is_mark(b), b.depth); });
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
    if (hit.speed >= kWheelSpeed) closest->hard = closest->depth;
    closest->radius = std::max({closest->radius, hit.radius, closest->depth * 1.1f});
    return closest->depth - before > 0.005f;
}
// One more mark. On an older one it goes deeper, up to twice as deep; when there are too many the oldest goes.
inline bool add_mark(std::vector<Dent>& dents, Dent hit) {
    size_t marks = 0;
    for (Dent& d : dents) {
        if (!is_mark(d)) continue;
        ++marks;
        if (gore::length(hit.at - d.at) > d.radius * 0.6f) continue;
        const float before = d.depth;
        d.depth = std::max(d.depth, std::min(2.0f * std::max(hit.depth, d.depth * 0.5f), d.depth + hit.depth * 0.5f));
        return d.depth - before > 0.002f;
    }
    if (marks >= kMostMarks) dents.erase(std::find_if(dents.begin(), dents.end(), is_mark));
    dents.push_back(hit);
    return true;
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
// Corners of a box, along the car's axes, round all that a dent may move.
inline std::pair<Vec, Vec> box_of(const Dent& d) {
    const Across a = across(d.push);
    const float l = length_of(d);
    Vec low{1e9f, 1e9f, 1e9f}, high{-1e9f, -1e9f, -1e9f};
    for (int i = 0; i < 8; ++i) {
        const Vec p = d.at + d.push * (i & 1 ? l : is_mark(d) ? -l : -0.25f - l) + a.side * (i & 2 ? d.right + d.radius : d.left - d.radius) + a.up * (i & 4 ? d.up + d.radius : d.down - d.radius);
        low = {std::min(low.x, p.x), std::min(low.y, p.y), std::min(low.z, p.z)};
        high = {std::max(high.x, p.x), std::max(high.y, p.y), std::max(high.z, p.z)};
    }
    return {low, high};
}
// Whether a dent may move something between two points. Never says no to one it does.
inline bool touches(const Dent& d, Vec a, Vec b) {
    if (is_mark(d)) { // how near the edge passes; three edges round a mark have one within 0.29 of their length
        const Vec p = a - d.at, ab = b - a;
        const float from = dot(p, d.push), to = dot(b - d.at, d.push);
        if (std::max(from, to) < -kMarkReach || std::min(from, to) > kMarkReach) return false;
        const Vec flat = p - d.push * from, along = ab - d.push * (to - from);
        const float size = dot(along, along), t = size > 1e-9f ? std::clamp(-dot(flat, along) / size, 0.0f, 1.0f) : 0.0f;
        if (gore::length(flat + along * t) >= d.radius + 0.29f * gore::length(ab)) return false;
    }
    const Across c = across(d.push);
    const auto apart = [&](Vec way, float from, float to) {
        const float p = dot(a - d.at, way), q = dot(b - d.at, way);
        return std::max(p, q) < from || std::min(p, q) > to;
    };
    const float l = length_of(d);
    return !apart(d.push, is_mark(d) ? -l : -0.25f - l, l) && !apart(c.side, d.left - d.radius, d.right + d.radius) && !apart(c.up, d.down - d.radius, d.up + d.radius);
}

inline Vec moved(const std::vector<Dent>& dents, Vec p) {
    Vec sum;
    float deepest = 0, lift = 0, torn = 0;
    Vec creased;
    Vec marks;
    for (const Dent& d : dents) {
        if (is_mark(d)) {
            const Vec to = p - d.at;
            const float t = dot(to, d.push), q = (dot(to, to) - t * t) / (d.radius * d.radius);
            if (q < 1.0f && std::fabs(t) < kMarkReach) marks = marks + d.push * (d.depth * (1.0f - q) * (1.0f - q) * (1.0f - smooth((std::fabs(t) - 0.17f) / 0.08f)));
            continue;
        }
        const float k = reach(d, p);
        if (k <= 0) continue;
        // Metal does not give evenly; never along the push, where it would fold.
        const Across a = across(d.push);
        const bool aside = std::fabs(d.push.x) > 0.7f;
        const float x = dot(p, a.side), z = dot(p, a.up);
        float by = d.depth * k * (1.0f + (aside ? 0.3f : 0.13f) * std::sin(x * 7.0f + z * 3.0f + d.at.y) * std::sin(z * 8.0f - x * 4.0f));
        // A side caves in between the sill and the roof, which hold.
        if (aside) by *= smooth((p.z + 0.55f) / 0.35f) * (1.0f - 0.6f * smooth((p.z - 0.2f) / 0.35f));
        sum = sum + d.push * by;
        deepest = std::max(deepest, by);
        // Pushed together from the end, the bonnet or the boot lid buckles up in the middle.
        const float t = dot(p - d.at, d.push) / length_of(d);
        if (t > 0 && std::fabs(d.push.y) > 0.6f) {
            const float bow = 16.0f * t * t * (1.0f - t) * (1.0f - t), side = k / std::pow(1.0f - t, 1.5f);
            lift = std::max(lift, 0.2f * d.depth * bow * side * smooth((p.z - 0.05f) / 0.2f) * smooth((0.45f - p.z) / 0.15f));
        }
        // What is crushed is creased: across the push, up and to the sides.
        const float along = dot(p, d.push), crease = std::min(0.035f, 0.1f * d.depth) * std::min(1.0f, 2.5f * k);
        if (crease > torn) {
            torn = crease;
            creased = a.up * (crease * std::sin(along * 10.0f + x * 4.0f + d.at.x * 6.0f)) + a.side * (crease * std::sin(along * 9.0f - z * 6.0f + d.at.x * 12.0f));
        }
    }
    if (deepest <= 0) return p + marks;
    // Dents over one another do not add up.
    const float most = std::min(deepest, deepest_at(p)), size = gore::length(sum);
    if (size > most) sum = sum * (most / size);
    return p + sum + creased + marks + Vec{0, 0, lift};
}
// Where a point of the bent body was before it was bent: dents are kept there.
inline Vec unmoved(const std::vector<Dent>& dents, Vec p) {
    Vec from = p;
    for (int i = 0; i < 24; ++i) from = p - (moved(dents, from) - from);
    return from;
}

// How far a wheel was pushed over what it stands: 0 not at all, 1 a lot. The way of the push goes in `way`.
inline float wheel_hit(const std::vector<Dent>& dents, Vec wheel, Vec& way) {
    float most = 0;
    for (Dent d : dents) {
        if (is_mark(d) || d.hard <= 0 || std::fabs(d.push.z) > 0.6f) continue;
        d.depth = d.hard;
        Vec face = wheel - d.push * 0.3f;
        face.z = std::clamp(face.z, d.at.z + d.down, std::max(d.at.z + d.down, d.at.z + d.up));
        const float by = d.depth * reach(d, face), enough = std::fabs(d.push.x) > 0.7f ? 0.17f : 0.08f;
        if (by > enough && (by - enough) / 0.2f + 0.2f > most) most = (by - enough) / 0.2f + 0.2f, way = d.push;
    }
    return std::min(most, 1.0f);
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
