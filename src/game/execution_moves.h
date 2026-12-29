#pragma once

#include "game/execution_data.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <type_traits>
#include <utility>
#include <vector>

// The port's own executions: who moves where is written down below as a few places in time for the hips, the back, the
// head, the hands and the feet of the two; the bones are worked out from that on the ped's own lengths. No animation
// file is needed. Metres, seconds, degrees. Everything is in the victim's space at the start: x right, y forward, z up
// from the ground; the attacker comes from -y.
namespace lcs::game::execution::moves {

inline float ease(float t) {
    t = std::clamp(t, 0.0f, 1.0f);
    return t * t * (3.0f - 2.0f * t);
}

template <class T> struct Mark {
    float first;
    T second;
    bool hard = false; // an impact: reached at full speed, and stopped by it
};
template <class T> void put_mark(std::vector<Mark<T>>& marks, Mark<T> m) { // in order; of two at one time the later one counts
    marks.insert(std::upper_bound(marks.begin(), marks.end(), m.first, [](float t, const Mark<T>& o) { return t < o.first; }), m);
}
inline float component(float v, int) { return v; }
inline float component(const Vec& v, int i) { return i == 0 ? v.x : i == 1 ? v.y : v.z; }
inline void set_component(float& v, int, float to) { v = to; }
inline void set_component(Vec& v, int i, float to) { (i == 0 ? v.x : i == 1 ? v.y : v.z) = to; }

// Between the marks around `t`, without stopping at those on the way and without going past any (a monotone cubic).
template <class T, class Marks, class Value> T through(const Marks& marks, float t, Value value) {
    if (marks.empty()) return T{};
    const size_t n = marks.size();
    size_t i = 0;
    while (i + 1 < n && marks[i + 1].first <= t) ++i;
    if (i + 1 == n || t <= marks[i].first) return value(marks[i].second);
    const float h = marks[i + 1].first - marks[i].first, u = (t - marks[i].first) / h;
    const T a = value(marks[i].second), b = value(marks[i + 1].second);
    const bool before = i > 0 && marks[i].first > marks[i - 1].first, after = i + 2 < n && marks[i + 2].first > marks[i + 1].first;
    const T a0 = before ? value(marks[i - 1].second) : a, b1 = after ? value(marks[i + 2].second) : b;
    T out{};
    for (int c = 0; c < (std::is_same_v<T, float> ? 1 : 3); ++c) {
        const float pa = component(a, c), pb = component(b, c), slope = (pb - pa) / h;
        const float was = before ? (pa - component(a0, c)) / (marks[i].first - marks[i - 1].first) : 0;
        const float next = after ? (component(b1, c) - pb) / (marks[i + 2].first - marks[i + 1].first) : 0;
        const auto mean = [](float x, float y) { return x * y <= 0 ? 0.0f : 2.0f * x * y / (x + y); };
        const float ma = marks[i].hard ? 0 : mean(was, slope), mb = marks[i + 1].hard ? 2.4f * slope : mean(slope, next);
        const float u2 = u * u, u3 = u2 * u;
        set_component(out, c, (2 * u3 - 3 * u2 + 1) * pa + (u3 - 2 * u2 + u) * h * ma + (3 * u2 - 2 * u3) * pb + (u3 - u2) * h * mb);
    }
    return out;
}

template <class T> struct Track {
    std::vector<Mark<T>> keys;
    void key(float t, T v, bool hard = false) { put_mark(keys, {t, v, hard}); }
    // from where it is at `t0` to `v` at `t1`; what was to come after that is off
    void go(float t0, float t1, T v, bool hard = false) {
        const T was = at(t0);
        while (!keys.empty() && keys.back().first >= t0) keys.pop_back();
        key(t0, was), key(t1, v, hard);
    }
    T at(float t) const { return through<T>(keys, t, [](const T& v) { return v; }); }
};

// What a hand, or the weapon in it, goes by.
enum class To { Ground, Own, Weapon, VictimHead, VictimChest };
struct Goal {
    To to = To::Own;
    Vec at;
};

struct Body {
    Track<Vec> hips;
    Track<float> yaw;         // to the left
    Track<float> tilt, lean;  // forward: all of the body from the hips; the back only
    Track<float> bend, twist; // of the back: to the right; to the left
    Track<float> nod, turn;   // of the head: down; to the left
    std::array<std::vector<Mark<Goal>>, 2> hand; // left, right: in the space of `to`
    std::vector<Mark<Goal>> weapon;           // the way it points; none: as the hand hangs
    std::array<Track<Vec>, 2> foot;                          // the ankles
    float grip = 0; // the weapon hangs this many degrees below the thumb
    float shake = 0, shake_from = 0, shake_to = 0;           // the saw's

    struct Fight {
        float from, to, hard; // how much they fight back, 0..1
    };
    std::vector<Fight> fights;
    bool watches = false; // the head follows the victim's

    void reach(int side, float t, To to, Vec at, bool hard = false) { put_mark(hand[side], {t, {to, at}, hard}); }
    void point(float t, To to, Vec way, bool hard = false) { put_mark(weapon, {t, {to, way}, hard}); }
    static void stays(std::vector<Mark<Goal>>& marks, float t) { // where it went last before `t`, until then
        size_t i = marks.size();
        while (i > 1 && marks[i - 1].first > t) --i;
        if (!marks.empty()) put_mark(marks, {t, marks[i - 1].second});
    }
    void stay(int side, float t) { stays(hand[side], t); }
    void aim_stays(float t) { stays(weapon, t); }
};

enum class Noise { Hit, Kick, Saw }; // with the weapon; with a foot or a gun's butt; its motor
struct Spurt {
    float time;
    To from;
    Vec at, way;
};
struct Move {
    Body attacker, victim;
    Vec from; // where the attacker comes from
    float length = 0, victim_end = 0; // when the player is free again; when the body lies still
    float head_at = -1;
    bool head_bursts = false;
    std::vector<float> shots;
    std::vector<Spurt> spurts;
    std::vector<std::pair<float, Noise>> noises;
};

// ---- the bones ----

// Axes of a part of the body: right, forward ("up"), up ("at").
inline Basis turned_left(const Basis& b, float degrees) {
    const float a = degrees * 0.01745329f, c = std::cos(a), s = std::sin(a);
    return {b.right * c + b.up * s, b.up * c - b.right * s, b.at};
}
inline Basis leaning(const Basis& b, float degrees) { // forward
    const float a = degrees * 0.01745329f, c = std::cos(a), s = std::sin(a);
    return {b.right, b.up * c - b.at * s, b.at * c + b.up * s};
}
inline Basis bending(const Basis& b, float degrees) { // to the right
    const float a = degrees * 0.01745329f, c = std::cos(a), s = std::sin(a);
    return {b.right * c - b.at * s, b.up, b.at * c + b.right * s};
}
// This game's bones: the first axis along the bone, the third against the way the joint bends.
inline Basis bone_of(Vec along, Vec hinge) {
    const Vec x = gore::unit(along, {0, 0, 1}), z = gore::unit(x * gore::dot(hinge, x) - hinge, {-1, 0, 0});
    return {x, gore::cross(z, x), z};
}
inline Basis bone_of(const Basis& part) { return {part.at, part.up, part.right * -1.0f}; } // the back, the neck, the head

struct Shape { // a ped's own: each bone in its parent's space
    int count = 0;
    std::array<uint8_t, gore::kMaxBones> id{}, parent{};
    std::array<Vec, gore::kMaxBones> offset{};
    std::array<Basis, gore::kMaxBones> local{};
    int index(int tag) const {
        for (int i = 0; i < count; ++i)
            if (id[i] == tag) return i;
        return -1;
    }
};
struct Bone {
    Basis axes;
    Vec at;
};
struct Posed {
    std::array<Bone, gore::kMaxBones> bone{};
    Basis chest, head; // as right, forward, up
    Vec chest_at, head_at, hips_at;
    std::array<Vec, 6> arm{};  // left: shoulder, elbow, hand; right
    float miss[2]{};   // metres a hand stays short of its goal
};

inline Vec bent(Vec from, Vec to, Vec way, float a, float b, Vec& end) { // the joint between two bones
    const Vec n = gore::unit(to - from, {0, 0, -1});
    const float d = std::clamp(gore::length(to - from), std::fabs(a - b) + 0.01f, a + b - 0.003f);
    const Vec across = gore::unit(way - n * gore::dot(way, n), {0, 1, 0});
    const float x = (a * a - b * b + d * d) / (2 * d);
    end = from + n * d;
    return from + n * x + across * std::sqrt(std::max(0.0f, a * a - x * x));
}

inline Vec nearest_on(Vec p, Vec a, Vec b) {
    const Vec d = b - a;
    return a + d * std::clamp(gore::dot(p - a, d) / std::max(1e-6f, gore::dot(d, d)), 0.0f, 1.0f);
}
inline float apart(Vec a, Vec b, Vec c, Vec d) { // two segments
    float least = 100;
    for (int i = 0; i <= 8; ++i) {
        const Vec p = a + (b - a) * (static_cast<float>(i) / 8.0f);
        least = std::min(least, gore::length(p - nearest_on(p, c, d)));
    }
    return least;
}
struct Solid { // a body part an arm does not go through
    Vec a, b;
    float radius;
};

inline Posed solve_once(const Body& b, const Shape& s, float t, const Posed* victim, bool gun, float ground = 0, const std::array<Vec, 2>* elbows = nullptr) { // `ground`: higher than the victim's
    Posed out;
    // The back follows the hips and the head the back, a little late. Whoever is held fights it; nobody stands quite still.
    float fight = 0;
    for (const Body::Fight& f : b.fights) fight = std::max(fight, f.hard * ease((t - f.from) / 0.2f) * ease((f.to - t) / 0.25f));
    const auto wild = [&](float speed, float from) { return std::sin(t * speed + from) * 0.6f + std::sin(t * speed * 1.73f + from * 2.1f) * 0.4f; };
    const Vec pulls = Vec{wild(7.3f, 0), wild(5.9f, 1.7f), wild(8.7f, 4) * 0.4f} * (0.055f * fight);
    const float late = t - 0.035f, later = t - 0.075f, breath = std::sin(t * 2.6f) * 0.9f;
    const Basis whole = leaning(turned_left({}, b.yaw.at(t) + wild(5.1f, 2) * 9.0f * fight), b.tilt.at(t));
    const float lean = b.lean.at(late) + breath + wild(9.1f, 3) * 8.0f * fight, bend = b.bend.at(late) + wild(7.7f, 5) * 11.0f * fight,
                twist = b.twist.at(late) + wild(6.7f, 1) * 17.0f * fight;
    const Basis pelvis = leaning(whole, lean * 0.2f), low = bending(leaning(turned_left(whole, twist * 0.5f), lean * 0.6f), bend * 0.5f);
    out.chest = bending(leaning(turned_left(whole, twist), lean), bend);
    float nod = b.nod.at(later) + wild(8.3f, 2) * 9.0f * fight, turn = b.turn.at(later) + wild(6.1f, 6) * 16.0f * fight;
    if (b.watches && victim) {
        const Vec to = out.chest.in(victim->head_at - (b.hips.at(t) + Vec{0, 0, ground} + out.chest.at * 0.68f));
        turn += std::clamp(std::atan2(-to.x, std::max(0.05f, to.y)) * 57.3f, -55.0f, 55.0f);
        nod += std::clamp(std::atan2(-to.z, std::hypot(to.x, to.y)) * 57.3f, -20.0f, 42.0f);
    }
    const Basis neck = leaning(turned_left(out.chest, turn * 0.4f), nod * 0.5f);
    out.head = leaning(turned_left(out.chest, turn), nod);

    // Not into the victim: the hips stay back as far as the two chests need.
    Vec aside;
    if (victim) {
        const Vec hips_at = b.hips.at(t) + Vec{0, 0, ground}, back = hips_at + out.chest.at * 0.42f, front = victim->hips_at;
        const float gap = apart(hips_at, back, front, victim->chest_at + victim->chest.at * 0.18f);
        const Vec off{hips_at.x - front.x, hips_at.y - front.y, 0};
        aside = gore::unit(off, {0, -1, 0}) * std::clamp(0.33f - gap, 0.0f, 0.16f);
    }

    // From the hips out; then the limbs over it.
    const auto follow = [&](int first, const auto& given) {
        for (int i = first; i < s.count; ++i) {
            const Bone& up = out.bone[s.parent[i]];
            if (i) out.bone[i] = {times(s.local[i], up.axes), up.at + up.axes.out(s.offset[i])};
            given(i);
        }
    };
    const int hips = std::max(0, s.index(1));
    const Vec sway = b.shake > 0 && t > b.shake_from && t < b.shake_to
                         ? Vec{std::sin(t * 97.0f), std::sin(t * 71.0f), std::sin(t * 83.0f)} * b.shake : Vec{};
    follow(0, [&](int i) {
        Bone& o = out.bone[i];
        switch (i ? s.id[i] : 0) {
        case 0: o = {{}, b.hips.at(t) + Vec{0, 0, ground} + pulls + aside + sway * 0.3f - (hips ? s.offset[hips] : Vec{})}; break;
        case 1: o.axes = bone_of(pelvis); break;
        case 2: o.axes = bone_of(low); break;
        case 3: o.axes = bone_of(out.chest); break;
        case 4: o.axes = bone_of(neck); break;
        case 5: o.axes = bone_of(out.head); break;
        default: break;
        }
    });
    out.chest_at = out.bone[std::max(0, s.index(3))].at;
    out.head_at = out.bone[std::max(0, s.index(5))].at;
    out.hips_at = out.bone[std::max(0, s.index(1))].at;

    const auto limb = [&](int first, int tip, Vec joint, Vec end, const Basis& last) { // sets three bones, then what hangs on them
        const int mid = s.index(first + 1), third = s.index(first + 2), top = s.index(first);
        const Vec from = out.bone[top].at, hinge = gore::cross(joint - from, end - joint);
        for (int i = top; i < s.count; ++i) {
            int up = i;
            while (up > top) up = s.parent[up];
            if (up != top) continue;
            if (i == top) out.bone[i].axes = bone_of(joint - from, hinge);
            else if (i == mid) out.bone[i] = {bone_of(end - joint, hinge), joint};
            else if (i == third) out.bone[i] = {last, end};
            else {
                const Bone& p = out.bone[s.parent[i]];
                out.bone[i] = {s.id[i] == tip ? p.axes : times(s.local[i], p.axes), p.at + p.axes.out(s.offset[i])};
            }
        }
    };
    const auto size = [&](int tag) { return gore::length(s.offset[std::max(0, s.index(tag))]); };

    for (int side = 0; side < 2; ++side) { // the legs
        const int thigh = side ? 51 : 41;
        const float outward = side ? 1.0f : -1.0f;
        if (s.index(thigh) < 0 || s.index(thigh + 1) < 0 || s.index(thigh + 2) < 0) continue;
        const int toe = s.index(side ? 55 : 54);
        const Vec front = gore::unit({pelvis.up.x, pelvis.up.y, 0}, {0, 1, 0});
        const Vec way = pelvis.up + pelvis.right * (outward * (0.15f + 1.5f * ease(-pelvis.up.z))); // lying: the knee goes aside
        Vec goal = b.foot[side].at(t) + Vec{0, 0, ground}, knee, ankle;
        if (fight > 0) goal = goal + Vec{wild(6.3f, 3.0f + side * 2) * 0.07f, wild(7.1f, side * 3.0f) * 0.09f, std::max(0.0f, wild(6.8f, side * 3.1f)) * 0.1f} * fight;
        Basis foot;
        for (int pass = 0; pass < 4; ++pass) { // again, higher, while the toes are in the ground
            knee = bent(out.bone[s.index(thigh)].at, goal, way, size(thigh + 1), size(thigh + 2), ankle);
            const Vec shin = gore::unit(ankle - knee, {0, 0, -1});
            const Vec ahead = gore::unit(gore::cross(pelvis.right, shin), front); // from the shin, where the knee points
            // Flat on the ground under an upright shin; else it stands on the toes.
            const float flat = ease((-shin.z - 0.05f) / 0.9f), angle = flat * std::atan2(gore::dot(front, ahead), gore::dot(front, shin)) + (1.0f - flat) * 1.3f;
            const Vec toes = gore::unit(shin * std::cos(angle) + ahead * std::sin(angle), front);
            const Vec right = gore::unit(pelvis.right - toes * gore::dot(pelvis.right, toes), {1, 0, 0});
            foot = {gore::cross(toes, right), toes, right};
            const float under = toe < 0 ? 0 : ground - (ankle + foot.out(s.offset[toe])).z;
            if (under <= 0) break;
            goal.z += under + 0.004f;
        }
        limb(thigh, side ? 55 : 54, knee, ankle, foot);
    }

    Bone weapon_hand;
    const auto axes_of = [&](To to) -> Bone {
        switch (to) {
        case To::Own: return {out.chest, out.chest_at};
        case To::Weapon: return weapon_hand;
        case To::VictimHead: return victim ? Bone{victim->head, victim->head_at} : Bone{out.head, out.head_at};
        case To::VictimChest: return victim ? Bone{victim->chest, victim->chest_at} : Bone{out.chest, out.chest_at};
        default: return {};
        }
    };
    const auto goal_at = [&](const std::vector<Mark<Goal>>& marks, bool way) -> Vec {
        return through<Vec>(marks, t, [&](const Goal& g) {
            const Bone f = axes_of(g.to);
            return way ? f.axes.out(g.at) : f.at + f.axes.out(g.at);
        });
    };
    std::array<Solid, 6> solids;
    size_t solid = 0;
    const Vec top = out.chest_at + out.chest.at * 0.2f;
    solids[solid++] = {out.hips_at, top, 0.185f};
    solids[solid++] = {out.head_at, out.head_at + out.head.at * 0.1f, 0.15f};
    if (victim) solids[solid++] = {victim->hips_at, victim->chest_at + victim->chest.at * 0.16f, 0.17f}, solids[solid++] = {victim->head_at, victim->head_at + victim->head.at * 0.1f, 0.13f};
    for (const int side : {1, 0}) { // the right hand first: the left one may hold the weapon too
        const int upper = side ? 22 : 32;
        const float outward = side ? 1.0f : -1.0f;
        if (s.index(upper) < 0 || s.index(upper + 1) < 0 || s.index(upper + 2) < 0) continue;
        Vec goal = (b.hand[side].empty() ? out.chest_at + out.chest.out({0.27f * outward, 0.06f, -0.24f}) : goal_at(b.hand[side], false)) + sway +
                         Vec{wild(11.3f, side * 2.0f), wild(9.7f, 1.0f + side), wild(10.9f, 4.0f - side)} * (0.035f * fight);
        for (const Vec on = nearest_on(goal, out.hips_at, top), off = goal - on; gore::length(off) < 0.2f;) { // not in the own chest
            goal = on + gore::unit(off + out.chest.up * 0.05f, out.chest.up) * 0.2f;
            break;
        }
        Vec hand;
        // The shoulder goes a little with a far reach.
        Vec& shoulder = out.bone[s.index(upper)].at;
        shoulder = shoulder + gore::unit(goal - shoulder, {}) * std::clamp(gore::length(goal - shoulder) - 0.42f, 0.0f, 0.08f);
        const float hangs = ease(gore::dot(gore::unit(goal - shoulder, {}), out.chest.at) * -1.0f); // then the elbow is behind, else below
        Vec elbow = bent(shoulder, goal, out.chest.out({0.55f * outward, -0.9f * hangs, -0.8f}), size(upper + 1), size(upper + 2), hand);
        if (elbows) { // chosen already
            const Vec n = gore::unit(hand - shoulder, {0, 0, -1}), middle = shoulder + n * gore::dot(elbow - shoulder, n), way = (*elbows)[static_cast<size_t>(side)];
            elbow = middle + gore::unit(way - n * gore::dot(way, n), elbow - middle) * gore::length(elbow - middle);
        } else { // The elbow turns about the line from the shoulder to the hand to where the arm goes through nothing.
            const Vec n = gore::unit(hand - shoulder, {0, 0, -1}), middle = shoulder + n * gore::dot(elbow - shoulder, n), u = elbow - middle, w = gore::cross(n, u);
            std::array<std::pair<float, Vec>, 23> ways;
            float least = 1e9f;
            for (int k = -11; k <= 11; ++k) {
                const float angle = static_cast<float>(k) * 0.16f;
                const Vec at = middle + u * std::cos(angle) + w * std::sin(angle);
                float cost = angle * angle * 0.8f;
                for (size_t q = 0; q < solid; ++q)
                    for (const Vec p : {at, at + (hand - at) * 0.3f, at + (hand - at) * 0.6f, at + (shoulder - at) * 0.35f})
                        cost += 70.0f * std::max(0.0f, solids[q].radius - gore::length(p - nearest_on(p, solids[q].a, solids[q].b)));
                ways[static_cast<size_t>(k + 11)] = {cost, at - middle};
                least = std::min(least, cost);
            }
            Vec sum;
            for (const auto& [cost, way] : ways) sum = sum + way * std::exp((least - cost) / 0.4f);
            if (gore::length(sum) > 1e-3f) elbow = middle + sum * (gore::length(u) / gore::length(sum));
        }
        const size_t of = side ? 3 : 0;
        out.arm[of] = shoulder, out.arm[of + 1] = elbow, out.arm[of + 2] = hand;
        if (side) solids[solid++] = {shoulder, elbow, 0.1f}, solids[solid++] = {elbow, hand + (elbow - hand) * 0.2f, 0.1f}; // the left one goes round it
        out.miss[side] = gore::length(goal - hand);
        const Vec fore = gore::unit(hand - elbow, {0, 0, -1});
        const float mirror = side ? 1.0f : -1.0f; // the thumb is the third axis of the right hand, against it on the left
        Vec thumb = out.chest.out({0, 0.5f, 0.6f});
        Vec fingers = fore;
        if (side && !b.weapon.empty()) {
            Vec way = gore::unit(goal_at(b.weapon, true), {0, 1, 0});
            const Vec over = gore::unit(out.chest.at - way * gore::dot(out.chest.at, way), out.chest.up * -1.0f);
            way = way * std::cos(b.grip * 0.01745329f) + over * std::sin(b.grip * 0.01745329f);
            if (gun) fingers = way, thumb = {0, 0, 1};
            else thumb = way, fingers = gore::unit(fore + out.chest.at * -0.3f - way * gore::dot(fore, way), fore);
        }
        Basis palm;
        if (side && !b.weapon.empty() && !gun) {
            palm.at = thumb;
            palm.right = gore::unit(fingers - thumb * gore::dot(fingers, thumb), {0, 0, -1});
        } else {
            palm.right = fingers;
            palm.at = gore::unit(thumb - fingers * gore::dot(thumb, fingers), {0, 1, 0}) * mirror;
        }
        palm.up = gore::cross(palm.at, palm.right);
        limb(upper, -1, elbow, hand, palm);
        if (side) {
            const Vec along = gun ? palm.right : palm.at, up = gun ? palm.at : palm.right * -1.0f;
            weapon_hand = {{gore::cross(along, up), along, up}, hand}; // of the hand; the saw's bars are not asked for
        }
    }
    return out;
}

// Where the elbow goes is smoothed over a third of a second: else it changes sides from one frame to the next.
inline Posed solve(const Body& b, const Shape& s, float t, const Posed* victim, bool gun, float ground = 0) {
    constexpr int kEach = 6;
    std::array<std::array<Vec, 2>, 2 * kEach + 1> along, way;
    for (int k = -kEach; k <= kEach; ++k) {
        const Posed p = solve_once(b, s, std::max(0.0f, t + 0.025f * static_cast<float>(k)), victim, gun, ground);
        for (size_t side = 0; side < 2; ++side) {
            const Vec from = p.arm[side * 3], elbow = p.arm[side * 3 + 1], n = gore::unit(p.arm[side * 3 + 2] - from, {0, 0, -1});
            along[static_cast<size_t>(k + kEach)][side] = n;
            way[static_cast<size_t>(k + kEach)][side] = gore::unit(elbow - from - n * gore::dot(elbow - from, n), {0, 0, -1});
        }
    }
    std::array<Vec, 2> elbows;
    for (size_t side = 0; side < 2; ++side) {
        float sum = 0;
        for (const int step : {-1, 1}) {
            float angle = 0;
            for (int k = kEach + step; k >= 0 && k <= 2 * kEach; k += step) {
                const Vec n = along[static_cast<size_t>(k)][side], to = way[static_cast<size_t>(k)][side], was = way[static_cast<size_t>(k - step)][side];
                angle += std::atan2(gore::dot(gore::cross(was, to), n), gore::dot(was, to));
                sum += angle;
            }
        }
        elbows[side] = gore::turned(way[kEach][side], along[kEach][side], sum / (2 * kEach + 1));
    }
    return solve_once(b, s, t, victim, gun, ground, &elbows);
}

// ---- what happens ----

inline void stand(Body& b, Vec at) {
    b.hips.key(0, {at.x, at.y, 0.96f});
    b.foot[0].key(0, {at.x - 0.1f, at.y + 0.03f, 0.12f});
    b.foot[1].key(0, {at.x + 0.1f, at.y - 0.05f, 0.12f});
}
// To x, y: `lead` (0 left, 1 right) goes first. The hips drop a little into the step.
inline void step(Body& b, float t0, float t1, float x, float y, float height = 0.93f, int lead = 0) {
    const float mid = (t0 + t1) * 0.5f;
    const Vec was = b.hips.at(t0);
    b.hips.go(t0, mid, {(was.x + x) * 0.5f, (was.y + y) * 0.5f, std::min(was.z, height) - 0.03f});
    b.hips.key(t1, {x, y, height});
    for (int side = 0; side < 2; ++side) {
        const float from = side == lead ? t0 : mid - 0.02f, to = side == lead ? mid + 0.02f : t1;
        const Vec old = b.foot[side].at(from), next{x + (side ? 0.13f : -0.13f), y + (side == lead ? 0.1f : -0.14f), 0.12f};
        b.foot[side].go(from, (from + to) * 0.5f, (old + next) * 0.5f + Vec{0, 0, 0.09f});
        b.foot[side].key(to, next, true);
    }
}
inline void kick(Body& b, float t, Vec at) { // the right foot, drawn back first; it lands at `t`
    const Vec old = b.foot[1].at(t - 0.4f), hips = b.hips.at(t - 0.4f);
    b.foot[1].go(t - 0.42f, t - 0.21f, old + Vec{0.02f, -0.12f, 0.3f});
    b.foot[1].key(t, at, true), b.foot[1].key(t + 0.12f, at + Vec{0, 0.05f, -0.04f}), b.foot[1].key(t + 0.45f, old);
    b.hips.go(t - 0.4f, t - 0.14f, hips + Vec{-0.04f, -0.05f, 0});
    b.hips.key(t, hips + Vec{-0.03f, 0.05f, -0.02f}, true), b.hips.key(t + 0.45f, hips);
    b.lean.go(t - 0.4f, t, -9), b.lean.key(t + 0.45f, 5);
}
inline void rest_hand(Body& b, int side, float t) { b.reach(side, t, To::Own, {side ? 0.29f : -0.28f, 0.08f, -0.22f}); }
inline void idle_hands(Body& b) { rest_hand(b, 0, 0), rest_hand(b, 1, 0); }

// The knees give way: down fast, a jolt, and they sag.
inline void kneel(Body& v, float t, float takes = 0.38f) {
    const Vec at = v.hips.at(t);
    v.hips.go(t, t + takes, {at.x, at.y + 0.07f, 0.49f}, true);
    v.hips.key(t + takes + 0.1f, {at.x, at.y + 0.08f, 0.53f}), v.hips.key(t + takes + 0.3f, {at.x, at.y + 0.07f, 0.49f});
    for (int side = 0; side < 2; ++side)
        v.foot[side].go(t + 0.03f * static_cast<float>(side), t + takes * 0.9f, {at.x + (side ? 0.13f : -0.12f), at.y - 0.34f - 0.05f * static_cast<float>(side), 0.1f}, true);
}
enum class Lands { Front, Side, Back };
// All the way down, without a hand to stop it: slowly out of balance, then with all of the weight, and once more up a little.
inline void collapse(Body& v, float t, Lands how = Lands::Front, float takes = 0.55f, float side_way = 1) {
    const Vec at = v.hips.at(t);
    const float end = t + takes, along = how == Lands::Back ? -1.0f : 1.0f;
    v.hips.go(t, end, {at.x + 0.05f * side_way, at.y + 0.16f * along, 0.15f}, true);
    v.hips.key(end + 0.09f, {at.x + 0.05f * side_way, at.y + 0.18f * along, 0.18f}), v.hips.key(end + 0.22f, {at.x + 0.05f * side_way, at.y + 0.18f * along, 0.15f}, true);
    v.tilt.go(t, end, 86.0f * along, true), v.tilt.key(end + 0.1f, 81.0f * along), v.tilt.key(end + 0.24f, 87.0f * along, true);
    v.yaw.go(t, end, how == Lands::Front ? 9.0f * side_way : 26.0f * side_way);
    v.lean.go(t, end + 0.1f, how == Lands::Back ? 3.0f : -2.0f);
    v.bend.go(t, end, how == Lands::Side ? 16.0f * side_way : 5.0f * side_way), v.twist.go(t, end, how == Lands::Side ? 24.0f * side_way : -7.0f * side_way);
    v.nod.go(t, end + 0.05f, how == Lands::Back ? 14.0f : -7.0f, true), v.nod.key(end + 0.16f, how == Lands::Back ? -2.0f : -16.0f), v.nod.key(end + 0.3f, how == Lands::Back ? 8.0f : -7.0f);
    v.turn.go(t, end + 0.2f, 58.0f * side_way);
    v.foot[0].go(t, end, {at.x - 0.17f, at.y - 0.64f * along, 0.13f}), v.foot[1].go(t + 0.05f, end + 0.05f, {at.x + 0.26f, at.y - 0.52f * along, 0.13f});
    v.stay(0, t), v.stay(1, t + 0.07f);
    v.reach(0, end + 0.02f, To::Own, {-0.4f, 0.1f * along, side_way > 0 ? 0.28f : -0.12f}, true);
    v.reach(1, end + 0.09f, To::Own, {0.38f, 0.1f * along, side_way > 0 ? -0.14f : 0.26f}, true);
}
inline void stagger(Body& v, float t0, float t1, float x, float y) { // on their feet still, bent, after a blow
    step(v, t0, t1, x, y, 0.84f, 1);
    v.lean.go(t0, t0 + 0.12f, 34), v.lean.key(t1, 24);
    v.bend.go(t0, t0 + 0.2f, 13), v.bend.key(t1, -9);
}
inline void hands_to(Body& v, float t, To to, Vec left, Vec right, float takes = 0.22f) {
    v.stay(0, t), v.stay(1, t + 0.04f);
    v.reach(0, t + takes, to, left), v.reach(1, t + takes + 0.05f, to, right);
}
inline void hold_throat(Body& v, float t) { hands_to(v, t, To::VictimHead, {-0.05f, 0.13f, -0.12f}, {0.06f, 0.14f, -0.1f}); }
inline void claw_at_the_arm(Body& v, float t) { hands_to(v, t, To::VictimHead, {-0.13f, 0.19f, -0.1f}, {0.11f, 0.2f, -0.13f}, 0.18f); }
inline void hold_head(Body& v, float t) { hands_to(v, t, To::VictimHead, {-0.12f, 0.02f, 0.08f}, {0.12f, -0.03f, 0.1f}); }
inline void jolt(Track<float>& track, float t, float by, float back = 0.45f) { // struck: at once there, slowly back
    const float was = track.at(t);
    track.go(t, t + 0.07f, was + by, true), track.key(t + 0.17f, was + by * 0.8f), track.key(t + 0.17f + back, was + by * 0.25f);
}
inline void bleed(Move& m, float t0, float t1, To from, Vec at, Vec way) {
    for (float t = t0; t < t1; t += 0.11f) m.spurts.push_back({t, from, at, way});
}
inline void mouth_shut(Body& a, float t) { a.stay(0, std::max(0.0f, t - 0.24f)), a.reach(0, t, To::VictimHead, {-0.01f, 0.12f, -0.03f}, true); }
inline void round_the_neck(Body& a, float t) { a.stay(0, std::max(0.0f, t - 0.26f)), a.reach(0, t, To::VictimHead, {0.1f, 0.11f, -0.11f}, true); }
inline void let_go(Body& a, float t) { a.stay(0, t), rest_hand(a, 0, t + 0.35f); }
// Both go backwards, the victim off balance, on the heels.
inline void haul(Move& m, float t0, float t1, float by) {
    const Vec a = m.attacker.hips.at(t0), v = m.victim.hips.at(t0);
    step(m.attacker, t0, t1, a.x, a.y - by, 0.9f, 1);
    step(m.victim, t0 + 0.05f, t1 + 0.05f, v.x, v.y - by, 0.89f, 0);
    m.attacker.lean.go(t0, t1, -7);
    m.victim.lean.go(t0, t0 + 0.2f, -17), m.victim.nod.go(t0, t0 + 0.2f, -16);
}

enum class Kind { Knife, Club, Blade, Saw, Pistol, Rifle };
constexpr float kNear = -0.36f; // hips of whoever holds somebody, behind theirs

inline void stab(Move& m, float t, To to, Vec at, Vec drawn, bool deep = false) {
    Body& a = m.attacker;
    a.reach(1, t - 0.14f, To::Own, drawn), a.reach(1, t, to, at, true);
    a.stay(1, t + (deep ? 0.5f : 0.07f));
    a.twist.go(t - 0.17f, t - 0.13f, -17), a.twist.key(t, 13, true), a.twist.key(t + 0.25f, 0);
    m.noises.push_back({t, Noise::Hit});
    bleed(m, t + 0.02f, t + (deep ? 0.6f : 0.2f), to, at + Vec{0, 0.08f, 0}, {0.3f, -1, 0.2f});
}

inline void knife(Move& m, int level) {
    Body &a = m.attacker, &v = m.victim;
    idle_hands(a), stand(a, m.from);
    a.point(0, To::Ground, {0, 1, 0});
    a.lean.key(0, 6), a.twist.key(0, 0);
    step(a, 0, 0.32f, 0.03f, kNear);
    const Vec kidney{0.09f, -0.23f, -0.1f}, drawn{0.36f, -0.12f, -0.2f};
    if (level == 1) { // over the mouth, twice in the back, let down slowly
        mouth_shut(a, 0.32f), claw_at_the_arm(v, 0.38f);
        v.lean.go(0.3f, 0.42f, -12), v.nod.go(0.3f, 0.42f, -17);
        v.fights = {{0.35f, 1.0f, 0.6f}, {1.0f, 2.1f, 0.95f}, {2.1f, 2.7f, 0.25f}};
        stab(m, 0.85f, To::VictimChest, kidney, drawn, true);
        jolt(v.lean, 0.85f, -15);
        a.point(0.85f, To::Ground, {0, 1, 0}), a.point(1.25f, To::Ground, {0.5f, 0.8f, 0.25f}); // turned in the wound
        a.point(1.45f, To::Ground, {0, 1, 0.15f});
        stab(m, 1.72f, To::VictimChest, {0.05f, -0.23f, 0.05f}, drawn, true);
        jolt(v.lean, 1.72f, -14);
        const Vec down{0.03f, kNear - 0.04f, 0.72f};
        kneel(v, 2.2f, 0.6f);
        a.hips.go(2.2f, 2.8f, down), a.lean.go(2.2f, 2.8f, 24);
        v.nod.go(2.3f, 2.8f, 8), v.lean.go(2.2f, 2.8f, -2);
        rest_hand(v, 0, 2.75f), rest_hand(v, 1, 2.65f);
        a.stay(1, 2.4f), rest_hand(a, 1, 2.8f);
        a.stay(0, 2.95f);
        a.reach(0, 3.15f, To::VictimHead, {-0.02f, -0.12f, 0.02f}), a.reach(0, 3.3f, To::Own, {-0.2f, 0.36f, -0.05f});
        collapse(v, 3.05f, Lands::Side);
        a.hips.go(3.3f, 3.9f, {0.03f, kNear - 0.08f, 0.94f}), a.lean.go(3.3f, 3.9f, 5);
        rest_hand(a, 0, 3.8f);
        m.length = 4.1f, m.victim_end = 4.3f;
    } else if (level == 2) { // dragged back, shown the blade, the throat
        round_the_neck(a, 0.32f), claw_at_the_arm(v, 0.36f);
        v.fights = {{0.33f, 1.4f, 1.0f}, {1.4f, 2.5f, 0.45f}, {2.5f, 3.3f, 0.9f}};
        haul(m, 0.4f, 1.2f, 0.42f);
        a.reach(1, 1.1f, To::Own, {0.36f, 0.12f, -0.02f});
        a.reach(1, 1.55f, To::VictimHead, {0.2f, 0.27f, 0.0f}), a.point(1.0f, To::Ground, {0, 1, 0.2f}), a.point(1.55f, To::VictimHead, {-0.75f, 0.1f, 0.65f}); // before the eyes
        a.reach(1, 2.1f, To::VictimHead, {0.17f, 0.24f, 0.01f}), a.point(2.1f, To::VictimHead, {-0.85f, 0.1f, 0.5f});
        a.reach(1, 2.4f, To::VictimHead, {-0.02f, 0.18f, -0.12f}), a.point(2.4f, To::VictimHead, {-1, 0.05f, 0.05f});
        a.stay(0, 1.75f), a.reach(0, 2.12f, To::VictimHead, {-0.1f, 0.02f, 0.14f}); // the head back by the hair, off the throat
        v.nod.go(2.15f, 2.45f, -36);
        a.reach(1, 2.62f, To::VictimHead, {0.27f, 0.1f, -0.06f}, true), a.point(2.62f, To::VictimHead, {-0.8f, 0.7f, 0.1f}, true);
        a.twist.go(2.4f, 2.62f, -20, true), a.twist.key(3.0f, 0);
        m.noises.push_back({2.5f, Noise::Hit});
        bleed(m, 2.5f, 4.6f, To::VictimHead, {0, 0.1f, -0.1f}, {0, 1, 0.15f});
        a.reach(1, 3.0f, To::Own, {0.33f, 0.16f, -0.16f}), a.point(3.0f, To::Ground, {0, 0.9f, -0.3f});
        a.stay(0, 3.0f), a.reach(0, 3.2f, To::VictimChest, {-0.06f, -0.13f, 0.12f}, true), a.reach(0, 3.4f, To::Own, {-0.15f, 0.44f, 0.06f}); // pushed away
        a.lean.go(3.05f, 3.35f, 13), a.lean.key(3.9f, 4);
        hold_throat(v, 2.75f);
        stagger(v, 3.25f, 3.85f, 0.06f, 0.02f);
        v.nod.go(3.0f, 3.4f, 20);
        kneel(v, 3.95f, 0.4f), v.lean.go(3.95f, 4.4f, 15);
        collapse(v, 4.75f, Lands::Front, 0.55f, -1);
        rest_hand(a, 0, 4.0f), rest_hand(a, 1, 4.2f);
        m.length = 5.4f, m.victim_end = 5.7f;
    } else { // a kick into the knees, then again and again
        mouth_shut(a, 0.32f), claw_at_the_arm(v, 0.38f);
        v.fights = {{0.34f, 1.3f, 0.9f}, {1.7f, 3.7f, 0.7f}};
        v.lean.go(0.3f, 0.42f, -12), v.nod.go(0.3f, 0.42f, -15);
        stab(m, 0.8f, To::VictimChest, kidney, drawn);
        jolt(v.lean, 0.8f, -16);
        kick(a, 1.35f, {0.08f, -0.12f, 0.42f}), m.noises.push_back({1.35f, Noise::Kick});
        kneel(v, 1.36f, 0.34f);
        a.stay(0, 1.4f), a.reach(0, 1.75f, To::VictimHead, {-0.04f, 0.02f, 0.13f}); // by the hair
        a.hips.go(1.8f, 2.05f, {0.03f, kNear - 0.02f, 0.88f}), a.lean.go(1.8f, 2.05f, 16);
        v.nod.go(1.65f, 1.95f, -30), v.lean.go(1.7f, 1.95f, -8);
        claw_at_the_arm(v, 1.7f);
        const float times[] = {2.35f, 2.75f, 3.05f, 3.3f};
        for (int i = 0; i < 4; ++i) { // from above, faster and faster
            const float t = times[i];
            a.reach(1, t - 0.15f, To::Own, {0.32f, 0.08f, 0.34f}), a.point(t - 0.15f, To::Ground, {-0.1f, 0.6f, -0.7f});
            a.reach(1, t, To::VictimChest, {0.13f, 0.0f + 0.03f * static_cast<float>(i % 2), 0.33f}, true), a.point(t, To::Ground, {-0.25f, 0.35f, -0.95f}, true);
            a.lean.go(t - 0.15f, t - 0.13f, 9), a.lean.key(t, 25, true);
            jolt(v.bend, t, i % 2 ? -13.0f : 15.0f, 0.1f);
            m.noises.push_back({t, Noise::Hit});
            bleed(m, t, t + 0.25f, To::VictimChest, {0.1f, 0.04f, 0.2f}, {0.4f, 0.3f, 1});
        }
        a.reach(1, 3.75f, To::Own, {0.35f, 0.0f, 0.42f}), a.point(3.75f, To::Ground, {-0.1f, 0.5f, -0.8f}); // the last one, held back
        a.lean.key(3.75f, 3);
        a.reach(1, 3.95f, To::VictimChest, {0.05f, 0.02f, 0.31f}, true), a.point(3.95f, To::Ground, {-0.15f, 0.25f, -1}, true);
        a.lean.key(3.95f, 30, true);
        a.stay(1, 4.55f), a.aim_stays(4.55f), a.lean.key(4.55f, 28);
        jolt(v.lean, 3.95f, 13), v.nod.go(4.0f, 4.4f, 16);
        m.noises.push_back({3.95f, Noise::Hit});
        bleed(m, 3.95f, 5.0f, To::VictimChest, {0.03f, 0.05f, 0.22f}, {0, 0.3f, 1});
        rest_hand(v, 0, 4.35f), rest_hand(v, 1, 4.25f);
        a.reach(1, 4.8f, To::Own, {0.36f, 0.1f, 0.08f}), a.point(4.8f, To::Ground, {0, 0.9f, -0.3f});
        a.stay(0, 4.75f), a.reach(0, 5.0f, To::Own, {-0.16f, 0.42f, -0.12f});
        a.lean.key(4.95f, 9), a.hips.go(4.6f, 5.0f, {0.03f, kNear - 0.06f, 0.94f});
        collapse(v, 4.8f, Lands::Front, 0.5f);
        rest_hand(a, 0, 5.5f), rest_hand(a, 1, 5.5f);
        m.length = 5.8f, m.victim_end = 6.0f;
    }
}

// Clubs and long blades: a swing goes through these places on the ground's axes, the weapon pointing these ways.
struct Swing {
    Vec back, back_way, hit, hit_way, after, after_way;
};
inline void swing(Move& m, float t, const Swing& s, bool both, float wind = 0.3f, float x = 0, float y = 0) {
    Body& a = m.attacker;
    const Vec by{x, y, 0};
    a.reach(1, t - wind, To::Ground, s.back + by), a.point(t - wind, To::Ground, s.back_way);
    a.reach(1, t - 0.17f, To::Ground, s.back + by + (s.back - s.hit) * 0.06f), a.point(t - 0.17f, To::Ground, s.back_way);
    a.reach(1, t, To::Ground, s.hit + by), a.point(t, To::Ground, s.hit_way);
    a.reach(1, t + 0.14f, To::Ground, s.after + by), a.point(t + 0.14f, To::Ground, s.after_way);
    if (both) a.reach(0, t - wind, To::Weapon, {0, -0.09f, 0}), a.reach(0, t - 0.02f, To::Weapon, {0, -0.09f, 0});
    else a.reach(0, t - 0.17f, To::Own, {-0.36f, 0.16f, 0.02f});
    a.reach(0, t + 0.25f, To::Own, {-0.4f, 0.35f, 0.1f}); // it lets go: across the body the arms would go through each other
    const float turn = s.back.x > s.after.x ? 1.0f : -1.0f;
    a.twist.go(t - wind - 0.12f, t - 0.17f, -32 * turn), a.twist.key(t + 0.02f, 16 * turn), a.twist.key(t + 0.14f, 26 * turn), a.twist.key(t + 0.6f, 5 * turn);
    a.lean.go(t - wind - 0.12f, t - 0.17f, -8), a.lean.key(t + 0.02f, 18), a.lean.key(t + 0.14f, 22), a.lean.key(t + 0.6f, 6);
    const Vec hips = a.hips.at(t - wind - 0.1f);
    a.hips.go(t - wind - 0.1f, t - 0.17f, hips + Vec{0.02f, -0.07f, -0.01f}), a.hips.key(t + 0.04f, hips + Vec{-0.02f, 0.09f, -0.06f}), a.hips.key(t + 0.55f, hips);
    m.noises.push_back({t, Noise::Hit});
}
inline void lower_weapon(Body& a, float t) {
    a.reach(1, t, To::Own, {0.31f, 0.1f, -0.2f}), a.point(t, To::Ground, {0.1f, 0.75f, -0.5f});
    rest_hand(a, 0, t);
    a.twist.key(t, 0), a.lean.key(t, 4);
}
constexpr Swing kOverhead{{0.24f, -0.84f, 1.84f}, {0.1f, -0.85f, 0.5f}, {0.09f, -0.5f, 1.7f}, {-0.05f, 1, 0.05f}, {0.0f, -0.46f, 1.25f}, {-0.15f, 0.85f, -0.65f}};
constexpr Swing kRibs{{0.42f, -0.82f, 1.38f}, {0.85f, -0.55f, 0.15f}, {0.26f, -0.5f, 1.2f}, {-0.35f, 1, 0}, {-0.14f, -0.5f, 1.12f}, {-1, 0.5f, -0.1f}};
constexpr Swing kBackhand{{-0.2f, -0.8f, 1.5f}, {-0.9f, -0.35f, 0.25f}, {0.06f, -0.46f, 1.6f}, {0.2f, 1, 0.05f}, {0.36f, -0.52f, 1.5f}, {0.95f, 0.45f, 0}};
constexpr Swing kLegs{{0.36f, -0.7f, 1.12f}, {0.8f, -0.4f, -0.1f}, {0.16f, -0.48f, 0.98f}, {-0.2f, 0.85f, -0.6f}, {-0.06f, -0.5f, 1.0f}, {-0.9f, 0.5f, -0.3f}};
constexpr Swing kKneeling{{0.26f, -0.78f, 1.78f}, {0.1f, -0.8f, 0.6f}, {0.08f, -0.44f, 1.3f}, {-0.05f, 1, -0.1f}, {0.02f, -0.42f, 0.98f}, {-0.15f, 0.85f, -0.7f}};
constexpr Swing kLying{{0.58f, 0.1f, 1.78f}, {0.2f, -0.6f, 0.75f}, {0.42f, 0.4f, 0.8f}, {-0.5f, 0.6f, -0.75f}, {0.4f, 0.38f, 0.74f}, {-0.5f, 0.6f, -0.85f}};

inline void struck_head(Move& m, float t, float side) {
    jolt(m.victim.nod, t, 34), jolt(m.victim.bend, t, 17 * side), jolt(m.victim.turn, t, -28 * side), jolt(m.victim.lean, t, 13);
    bleed(m, t, t + 0.3f, To::VictimHead, {0.05f * side, -0.08f, 0.1f}, {side * 0.6f, 0.5f, 0.6f});
}

inline void club(Move& m, int level) {
    Body &a = m.attacker, &v = m.victim;
    idle_hands(a), stand(a, m.from);
    a.point(0, To::Ground, {0, 0.8f, -0.3f});
    a.lean.key(0, 4), a.twist.key(0, 0);
    step(a, 0, 0.45f, 0.05f, -0.78f);
    if (level == 1) { // one stuns, the other fells
        swing(m, 0.85f, kOverhead, true, 0.36f);
        struck_head(m, 0.85f, 1);
        stagger(v, 0.92f, 1.55f, 0.04f, 0.2f), hold_head(v, 1.0f);
        step(a, 1.15f, 1.6f, 0.02f, -0.56f);
        swing(m, 2.05f, kBackhand, false, 0.38f, 0, 0.2f);
        struck_head(m, 2.05f, -1);
        collapse(v, 2.14f, Lands::Side, 0.55f, -1);
        lower_weapon(a, 2.95f);
        m.length = 3.2f, m.victim_end = 3.4f;
    } else if (level == 2) { // the ribs, the club across the throat, the head
        swing(m, 0.82f, kRibs, false, 0.34f);
        jolt(v.bend, 0.82f, -24), jolt(v.lean, 0.82f, 17);
        hands_to(v, 0.95f, To::Own, {0.02f, 0.16f, -0.12f}, {0.16f, 0.12f, -0.14f});
        a.reach(1, 1.35f, To::Ground, {0.3f, -0.4f, 1.72f}), a.point(1.35f, To::Ground, {-0.9f, 0.5f, 0.1f});
        step(a, 1.15f, 1.55f, 0, kNear + 0.02f);
        a.reach(0, 1.4f, To::Own, {-0.28f, 0.3f, 0.25f});
        for (const float t : {1.68f, 3.5f}) { // both hands, before the neck
            a.reach(1, t, To::VictimHead, {0.2f, 0.13f, -0.12f}, t < 2), a.reach(0, t, To::VictimHead, {-0.22f, 0.13f, -0.12f}, t < 2);
            a.point(t, To::VictimHead, {-1, 0, 0});
        }
        a.lean.go(1.7f, 1.95f, -8), a.twist.go(1.5f, 1.7f, 0);
        haul(m, 1.75f, 2.4f, 0.3f);
        claw_at_the_arm(v, 1.7f);
        v.fights = {{1.7f, 2.9f, 1.0f}, {2.9f, 3.45f, 0.5f}};
        rest_hand(v, 0, 3.55f), rest_hand(v, 1, 3.45f);
        a.stay(0, 3.55f), a.reach(0, 3.8f, To::Own, {-0.25f, 0.24f, 0});
        a.reach(1, 3.8f, To::Own, {0.34f, 0.1f, 0.12f}), a.point(3.8f, To::Ground, {0.3f, 0.5f, 0.6f});
        kneel(v, 3.6f, 0.4f), v.lean.go(3.6f, 4.0f, 14), v.nod.go(3.6f, 4.0f, 22);
        step(a, 3.65f, 4.1f, 0.05f, -1.02f);
        swing(m, 4.6f, kKneeling, true, 0.4f, 0, -0.27f);
        struck_head(m, 4.6f, 1);
        collapse(v, 4.68f, Lands::Front, 0.45f);
        lower_weapon(a, 5.4f);
        m.length = 5.6f, m.victim_end = 5.8f;
    } else { // the legs, the head, and on the ground until there is nothing left to hit
        swing(m, 0.8f, kLegs, false, 0.34f);
        jolt(v.lean, 0.8f, -15), jolt(v.bend, 0.8f, -12);
        kneel(v, 0.84f, 0.34f), hands_to(v, 1.1f, To::Own, {-0.16f, 0.2f, -0.3f}, {0.2f, 0.14f, -0.3f});
        v.fights = {{1.15f, 1.85f, 0.35f}, {2.9f, 3.4f, 0.3f}};
        swing(m, 1.95f, kKneeling, true, 0.42f);
        struck_head(m, 1.95f, -1);
        collapse(v, 2.03f, Lands::Front, 0.45f, 1);
        step(a, 2.35f, 2.95f, 0.44f, 0.0f);
        const float times[] = {3.4f, 4.05f, 4.95f};
        for (int i = 0; i < 3; ++i) {
            const float t = times[i];
            swing(m, t, kLying, false, i == 2 ? 0.55f : 0.33f);
            a.lean.go(t - 0.17f, t + 0.02f, 45, true), a.lean.key(t + 0.14f, 47), a.lean.key(t + 0.33f, 20);
            a.hips.go(t - 0.17f, t + 0.02f, {0.44f, 0, 0.77f}, true), a.hips.key(t + 0.14f, {0.44f, 0, 0.76f}), a.hips.key(t + 0.38f, {0.44f, 0, 0.93f});
            jolt(v.tilt, t, -5, 0.12f);
            bleed(m, t, t + 0.3f, To::VictimHead, {0, 0, 0.08f}, {i % 2 ? 0.7f : -0.7f, -0.6f, 0.5f});
        }
        m.head_at = 4.95f, m.head_bursts = true;
        lower_weapon(a, 5.75f);
        m.length = 6.0f, m.victim_end = 6.1f;
    }
}

inline void blade(Move& m, int level) {
    Body &a = m.attacker, &v = m.victim;
    idle_hands(a), stand(a, m.from);
    a.point(0, To::Ground, {0, 0.8f, -0.3f});
    a.lean.key(0, 4), a.twist.key(0, 0);
    if (level == 1) { // across the back, and back again
        step(a, 0, 0.45f, 0.05f, -0.74f);
        const Swing down{{0.3f, -0.8f, 1.8f}, {0.4f, -0.75f, 0.5f}, {0.14f, -0.46f, 1.5f}, {-0.3f, 1, 0.05f}, {-0.16f, -0.46f, 1.05f}, {-0.8f, 0.6f, -0.4f}};
        const Swing up{{-0.18f, -0.72f, 1.05f}, {-0.85f, -0.3f, -0.4f}, {0.04f, -0.45f, 1.25f}, {0.15f, 1, 0.05f}, {0.32f, -0.55f, 1.62f}, {0.8f, 0.5f, 0.45f}};
        swing(m, 0.82f, down, true, 0.34f);
        jolt(v.lean, 0.82f, -24, 0.7f), jolt(v.twist, 0.82f, 18, 0.5f), v.nod.go(0.82f, 1.0f, -25), v.nod.key(1.5f, 6);
        hands_to(v, 0.86f, To::Own, {-0.42f, 0.05f, 0.05f}, {0.42f, 0.0f, 0.1f});
        bleed(m, 0.82f, 1.9f, To::VictimChest, {0, -0.13f, 0.08f}, {-0.3f, -1, 0.2f});
        step(v, 1.0f, 1.45f, 0, 0.12f, 0.86f, 1);
        swing(m, 1.65f, up, false, 0.36f, 0, 0.08f);
        jolt(v.lean, 1.65f, -17, 0.4f), jolt(v.twist, 1.65f, -22, 0.4f);
        bleed(m, 1.65f, 2.5f, To::VictimChest, {0, -0.13f, 0}, {0.4f, -1, 0.4f});
        kneel(v, 1.85f, 0.42f), v.lean.go(2.1f, 2.4f, 10), v.nod.go(2.0f, 2.4f, 25);
        rest_hand(v, 0, 2.3f), rest_hand(v, 1, 2.4f);
        collapse(v, 2.65f, Lands::Front, 0.52f, -1);
        lower_weapon(a, 2.6f);
        m.length = 3.5f, m.victim_end = 3.7f;
    } else if (level == 2) { // through and through, lifted, and off the blade with a foot
        step(a, 0, 0.42f, 0.08f, -0.68f);
        a.reach(0, 0.45f, To::VictimChest, {-0.17f, -0.06f, 0.24f}, true); // by the shoulder
        a.reach(1, 0.66f, To::Own, {0.36f, -0.1f, -0.2f}), a.point(0.6f, To::Ground, {-0.05f, 1, 0.1f});
        a.twist.go(0.4f, 0.68f, -27), a.twist.key(0.85f, 17, true), a.twist.key(2.6f, 10);
        a.lean.go(0.5f, 0.68f, -2), a.lean.key(0.85f, 17, true), a.lean.key(2.6f, 14);
        a.reach(1, 0.85f, To::VictimChest, {0.05f, -0.24f, -0.1f}, true), a.point(0.85f, To::Ground, {-0.05f, 1, 0.12f});
        a.reach(1, 1.5f, To::VictimChest, {0.05f, -0.2f, -0.1f}), a.reach(1, 2.75f, To::VictimChest, {0.05f, -0.2f, -0.1f});
        a.point(1.4f, To::Ground, {-0.05f, 1, 0.3f}), a.point(2.7f, To::Ground, {-0.05f, 1, 0.22f});
        step(a, 1.0f, 1.45f, 0.06f, -0.5f, 0.92f);
        v.hips.go(0.85f, 0.98f, {0, 0.06f, 0.99f}, true), v.hips.key(1.5f, {0, 0.06f, 1.0f}), v.hips.key(2.6f, {0, 0.05f, 0.9f}); // on the toes
        for (int side = 0; side < 2; ++side) v.foot[side].go(0.9f, 1.4f, {side ? 0.12f : -0.12f, 0.06f, 0.17f});
        v.lean.go(0.85f, 0.95f, -20, true), v.lean.key(2.0f, -12), v.lean.key(2.7f, 5);
        v.nod.go(0.85f, 1.0f, -32), v.nod.key(1.9f, -20), v.nod.key(2.7f, 24);
        hands_to(v, 0.88f, To::Own, {-0.08f, 0.32f, -0.12f}, {0.12f, 0.34f, -0.1f});
        v.fights = {{0.95f, 1.9f, 0.75f}, {1.9f, 2.7f, 0.3f}};
        rest_hand(v, 0, 2.7f), rest_hand(v, 1, 2.55f);
        m.noises.push_back({0.85f, Noise::Hit});
        bleed(m, 0.86f, 2.6f, To::VictimChest, {0.05f, 0.14f, -0.08f}, {0, 1, -0.2f});
        a.stay(0, 2.75f), a.reach(0, 3.1f, To::Own, {-0.38f, 0.16f, 0.02f});
        step(a, 2.3f, 2.7f, 0.06f, -0.66f);
        kick(a, 3.15f, {0.04f, -0.12f, 0.88f}), m.noises.push_back({3.15f, Noise::Kick}), m.noises.push_back({3.2f, Noise::Hit});
        a.reach(1, 3.12f, To::VictimChest, {0.05f, -0.22f, -0.1f}), a.reach(1, 3.32f, To::Own, {0.4f, 0.02f, -0.14f}), a.point(3.32f, To::Ground, {0.15f, 1, 0.05f});
        bleed(m, 3.2f, 3.9f, To::VictimChest, {0.05f, -0.13f, -0.08f}, {0.1f, -1, 0.1f});
        v.hips.go(3.15f, 3.4f, {0.02f, 0.28f, 0.8f}), v.lean.go(3.15f, 3.3f, -14, true);
        collapse(v, 3.4f, Lands::Front, 0.5f);
        a.reach(1, 4.1f, To::Own, {0.36f, 0.16f, 0.05f}), a.point(4.0f, To::Ground, {0.6f, 0.6f, 0.4f});
        a.point(4.22f, To::Ground, {0.75f, 0.3f, -0.6f}, true), a.reach(1, 4.22f, To::Own, {0.42f, 0.06f, -0.12f}, true); // the blood off it
        lower_weapon(a, 4.7f);
        m.length = 4.8f, m.victim_end = 5.0f;
    } else { // the legs cut, a walk round, the neck
        step(a, 0, 0.45f, 0.05f, -0.76f);
        swing(m, 0.82f, kLegs, false, 0.34f);
        jolt(v.lean, 0.82f, -16);
        kneel(v, 0.86f, 0.36f), v.lean.go(1.2f, 1.6f, 12), v.nod.go(1.3f, 1.8f, 26);
        bleed(m, 0.82f, 1.3f, To::VictimChest, {0, -0.1f, -0.6f}, {0, -1, 0.2f});
        hands_to(v, 1.25f, To::Own, {-0.18f, 0.22f, -0.3f}, {0.2f, 0.18f, -0.32f});
        v.fights = {{1.3f, 3.3f, 0.28f}};
        lower_weapon(a, 1.5f);
        step(a, 1.35f, 1.85f, 0.5f, -0.5f), step(a, 1.85f, 2.35f, 0.72f, -0.02f); // to the side
        a.yaw.key(1.35f, 0), a.yaw.key(2.35f, 78);
        // measured once, slowly, then for good
        a.reach(1, 2.6f, To::VictimHead, {0.5f, -0.08f, 0.02f}), a.point(2.6f, To::VictimHead, {-1, 0.05f, -0.12f});
        a.reach(1, 2.85f, To::VictimHead, {0.5f, -0.08f, 0.02f}), a.point(2.85f, To::VictimHead, {-1, 0.05f, -0.12f});
        a.reach(0, 2.7f, To::Weapon, {0, -0.09f, 0}), a.reach(0, 4.05f, To::Weapon, {0, -0.09f, 0});
        a.reach(1, 3.35f, To::Own, {0.12f, 0.1f, 0.5f}), a.point(3.35f, To::Own, {0.45f, -0.7f, 0.5f});
        a.reach(1, 3.62f, To::Own, {0.12f, 0.08f, 0.52f}), a.point(3.62f, To::Own, {0.45f, -0.75f, 0.45f});
        a.lean.go(2.9f, 3.6f, -8), a.lean.key(3.84f, 27), a.lean.key(4.0f, 33), a.lean.key(4.6f, 6);
        a.hips.go(3.55f, 3.85f, {0.72f, -0.02f, 0.85f}), a.hips.key(4.6f, {0.72f, -0.02f, 0.93f});
        a.reach(1, 3.82f, To::Ground, {0.4f, 0.14f, 1.1f}), a.point(3.82f, To::Ground, {-1, 0, -0.08f});
        a.reach(1, 3.98f, To::Ground, {0.38f, 0.2f, 0.82f}), a.point(3.98f, To::Ground, {-0.8f, 0.2f, -0.6f});
        m.noises.push_back({3.82f, Noise::Hit});
        m.head_at = 3.82f;
        bleed(m, 3.82f, 5.2f, To::VictimHead, {0, 0, -0.08f}, {0, 0.1f, 1});
        rest_hand(v, 0, 4.2f), rest_hand(v, 1, 4.1f);
        v.lean.go(3.85f, 4.5f, 4);
        collapse(v, 4.55f, Lands::Front, 0.6f, -1); // it stays up a moment
        lower_weapon(a, 4.8f);
        m.length = 5.4f, m.victim_end = 5.6f;
    }
}

inline void saw(Move& m, int level) {
    Body &a = m.attacker, &v = m.victim;
    stand(a, m.from);
    const auto hold = [&](float t, Vec at, Vec way, bool hard = false) {
        a.reach(1, t, To::Ground, at, hard), a.point(t, To::Ground, way);
        a.reach(0, t, To::Ground, at + way * 0.15f + Vec{-0.12f, 0, 0.05f}, hard);
    };
    const auto own = [&](float t) { a.reach(1, t, To::Own, {0.2f, 0.18f, -0.14f}), a.reach(0, t, To::Own, {0.04f, 0.32f, -0.08f}), a.point(t, To::Own, {-0.1f, 1, 0.1f}); };
    own(0);
    a.lean.key(0, 6), a.twist.key(0, -22), a.grip = 45;
    step(a, 0, 0.5f, 0.02f, -0.88f);
    float from = 0.9f, to = 2.6f;
    if (level == 1) { // into the back, deeper
        own(0.55f);
        hold(0.9f, {0.12f, -0.6f, 1.2f}, {0, 1, 0.05f}, true);
        hold(1.7f, {0.1f, -0.52f, 1.24f}, {0, 1, 0.12f}), hold(2.6f, {0.12f, -0.46f, 1.28f}, {0, 1, 0.2f});
        a.hips.go(0.7f, 0.92f, {0.02f, -0.82f, 0.9f}), a.hips.key(2.6f, {0.02f, -0.72f, 0.9f}), a.lean.go(0.7f, 0.92f, 14), a.lean.key(2.6f, 17);
        v.lean.go(0.9f, 1.0f, -22, true), v.nod.go(0.9f, 1.0f, -30, true);
        hands_to(v, 0.92f, To::Own, {-0.42f, 0.14f, 0.12f}, {0.42f, 0.1f, 0.16f});
        v.fights = {{0.9f, 2.1f, 1.0f}, {2.1f, 2.75f, 0.5f}};
        bleed(m, 0.9f, 2.7f, To::VictimChest, {0, 0.13f, -0.02f}, {0, 1, 0.3f});
        hold(2.9f, {0.2f, -0.75f, 1.15f}, {0, 1, 0});
        rest_hand(v, 0, 2.85f), rest_hand(v, 1, 2.75f);
        kneel(v, 2.72f), v.lean.go(2.75f, 3.1f, 12), v.nod.go(2.75f, 3.1f, 24);
        collapse(v, 3.35f, Lands::Side);
        a.hips.go(2.7f, 3.2f, {0.02f, -0.88f, 0.94f}), a.lean.go(2.8f, 3.3f, 5);
        own(3.6f);
        m.length = 4.0f, m.victim_end = 4.2f;
    } else if (level == 2) { // down through the shoulder, leaning on it
        a.reach(1, 0.7f, To::Own, {0.22f, 0.22f, 0.36f}), a.reach(0, 0.7f, To::Own, {0.06f, 0.34f, 0.42f}), a.point(0.7f, To::Ground, {0, 0.85f, 0.5f});
        from = 1.05f, to = 3.2f;
        hold(1.05f, {0.2f, -0.6f, 1.56f}, {0, 1, 0}, true);
        hold(2.0f, {0.16f, -0.56f, 1.38f}, {0, 1, 0}), hold(3.2f, {0.12f, -0.55f, 1.0f}, {0, 1, 0});
        a.hips.go(0.8f, 1.1f, {0.02f, -0.82f, 0.92f}), a.hips.key(3.2f, {0.02f, -0.78f, 0.82f}), a.lean.go(0.8f, 1.1f, 12), a.lean.key(3.2f, 25);
        v.bend.go(1.05f, 1.2f, 20, true), v.lean.go(1.05f, 1.3f, -8), v.nod.go(1.05f, 1.2f, -26, true);
        v.hips.go(1.4f, 3.2f, {0, 0.02f, 0.72f});
        hands_to(v, 1.08f, To::Own, {-0.38f, 0.2f, 0.24f}, {0.36f, 0.26f, 0.2f});
        v.fights = {{1.05f, 2.4f, 1.0f}, {2.4f, 3.2f, 0.55f}};
        bleed(m, 1.05f, 3.3f, To::VictimChest, {0.12f, 0, 0.16f}, {0.3f, 0.3f, 1});
        rest_hand(v, 0, 3.2f), rest_hand(v, 1, 2.6f);
        hold(3.55f, {0.22f, -0.78f, 1.08f}, {0, 1, 0});
        kneel(v, 3.22f, 0.28f), v.lean.go(3.25f, 3.6f, 13);
        collapse(v, 3.75f, Lands::Side, 0.5f);
        a.hips.go(3.4f, 3.9f, {0.02f, -0.88f, 0.94f}), a.lean.go(3.4f, 3.9f, 5);
        own(4.1f);
        m.length = 4.5f, m.victim_end = 4.7f;
    } else { // on the knees, the head off, slowly
        kick(a, 0.95f, {0.08f, -0.2f, 0.45f});
        m.noises.push_back({0.95f, Noise::Kick});
        kneel(v, 0.97f, 0.34f), v.nod.go(1.3f, 1.8f, 24), v.lean.go(1.0f, 1.4f, 10);
        hands_to(v, 1.25f, To::VictimHead, {-0.24f, 0.05f, 0.08f}, {0.24f, 0.02f, 0.1f});
        own(1.3f);
        from = 2.3f, to = 4.0f;
        a.reach(1, 1.85f, To::Own, {0.3f, 0.2f, 0.14f}), a.reach(0, 1.85f, To::Own, {0.12f, 0.34f, 0.2f}), a.point(1.85f, To::Ground, {-0.1f, 0.8f, 0.6f}); // held up, howling
        hold(2.3f, {0.27f, -0.55f, 1.12f}, {-0.2f, 1, 0}, true);
        hold(3.1f, {0.14f, -0.52f, 1.1f}, {-0.2f, 1, 0}), hold(4.0f, {-0.02f, -0.5f, 1.08f}, {-0.2f, 1, 0});
        a.lean.go(2.0f, 2.35f, 15), a.lean.key(4.0f, 20), a.hips.go(2.0f, 2.35f, {0.02f, -0.82f, 0.88f}), a.hips.key(4.0f, {0.02f, -0.78f, 0.86f});
        v.fights = {{1.3f, 2.3f, 0.35f}, {2.3f, 3.5f, 1.0f}, {3.5f, 4.0f, 0.3f}};
        hands_to(v, 2.32f, To::Own, {-0.4f, 0.22f, 0.1f}, {0.36f, 0.28f, 0.06f});
        bleed(m, 2.3f, 5.0f, To::VictimHead, {0.04f, 0, -0.08f}, {0.3f, 0.1f, 1});
        m.head_at = 3.95f;
        rest_hand(v, 0, 4.2f), rest_hand(v, 1, 4.1f);
        hold(4.35f, {0.22f, -0.78f, 1.08f}, {0, 1, 0});
        collapse(v, 4.55f, Lands::Front, 0.6f);
        a.hips.go(4.2f, 4.7f, {0.02f, -0.88f, 0.94f}), a.lean.go(4.2f, 4.7f, 5);
        own(4.9f);
        m.length = 5.4f, m.victim_end = 5.6f;
    }
    a.shake = 0.006f, a.shake_from = 0, a.shake_to = m.length;
    v.shake = 0.014f, v.shake_from = from, v.shake_to = to;
    for (float t = 0.05f; t < to; t += 0.3f) m.noises.push_back({t, Noise::Saw});
}

inline void shot(Move& m, float t, bool automatic) {
    for (int i = 0; i < (automatic ? 4 : 1); ++i) m.shots.push_back(t + 0.08f * static_cast<float>(i));
    jolt(m.attacker.lean, t, -7, 0.3f), jolt(m.attacker.twist, t, -9, 0.3f);
}
inline void recoil(Body& a, float t, Vec from, Vec way) { // of the gun, held there over the ground
    a.reach(1, t, To::Ground, from), a.point(t, To::Ground, way);
    a.reach(1, t + 0.05f, To::Ground, from + way * -0.09f + Vec{0, 0, 0.05f}), a.point(t + 0.05f, To::Ground, way + Vec{0, 0, 0.45f});
    a.reach(1, t + 0.28f, To::Ground, from + Vec{0, 0, 0.01f}), a.point(t + 0.28f, To::Ground, way);
}

inline void pistol(Move& m, int level, bool automatic) {
    Body &a = m.attacker, &v = m.victim;
    idle_hands(a), stand(a, m.from);
    const Vec down{0, 0.3f, -0.9f}, ahead{0, 1, 0};
    a.point(0, To::Ground, down);
    a.lean.key(0, 4), a.twist.key(0, 0);
    const auto wound = [&](float t) { bleed(m, t, t + 0.4f, To::VictimHead, {0, 0.1f, 0.06f}, {0, 1, 0.25f}); };
    if (level == 1) { // a hand on the shoulder, the muzzle at the head
        step(a, 0, 0.42f, 0.02f, -0.74f);
        a.stay(0, 0.2f), a.reach(0, 0.46f, To::VictimChest, {-0.17f, -0.07f, 0.24f}, true);
        jolt(v.lean, 0.46f, -9), jolt(v.bend, 0.46f, -8);
        a.stay(1, 0.45f), a.aim_stays(0.45f);
        a.reach(1, 0.82f, To::VictimHead, {0.03f, -0.34f, 0.03f}, true), a.point(0.8f, To::Ground, ahead);
        v.nod.go(0.82f, 0.92f, 17, true), v.nod.key(1.55f, 10);
        hands_to(v, 0.95f, To::VictimHead, {-0.28f, 0.06f, -0.02f}, {0.29f, 0.04f, -0.04f}, 0.35f);
        v.fights = {{0.9f, 1.6f, 0.25f}};
        a.reach(1, 1.5f, To::VictimHead, {0.03f, -0.33f, 0.03f});
        recoil(a, 1.65f, {0.03f, -0.32f, 1.66f}, ahead);
        shot(m, 1.65f, automatic), wound(1.65f);
        a.stay(0, 1.68f), a.reach(0, 1.95f, To::Own, {-0.3f, 0.22f, 0.0f});
        v.nod.go(1.65f, 1.71f, 50, true), v.lean.go(1.65f, 1.8f, 18);
        for (int side = 0; side < 2; ++side) rest_hand(v, side, 1.95f);
        kneel(v, 1.7f, 0.33f), collapse(v, 2.1f, Lands::Front, 0.42f, -1);
        a.reach(1, 2.5f, To::Own, {0.2f, 0.42f, 0.02f}), a.point(2.5f, To::Ground, {0, 0.9f, -0.4f});
        lower_weapon(a, 3.0f), a.point(3.05f, To::Ground, down);
        m.length = 3.2f, m.victim_end = 3.4f;
    } else if (level == 2) { // to the knees, hands up, and made to wait
        step(a, 0, 0.42f, 0.02f, -0.62f);
        a.stay(0, 0.2f), a.reach(0, 0.45f, To::VictimChest, {-0.08f, -0.1f, 0.27f}, true); // by the collar
        jolt(v.lean, 0.45f, -14), jolt(v.nod, 0.45f, -12);
        v.fights = {{0.46f, 1.2f, 0.7f}, {1.7f, 3.6f, 0.3f}};
        a.stay(1, 0.4f), a.aim_stays(0.4f), a.reach(1, 0.72f, To::VictimHead, {0.06f, -0.33f, 0.02f}, true), a.point(0.7f, To::Ground, ahead);
        kick(a, 1.2f, {0.08f, -0.13f, 0.44f}), m.noises.push_back({1.2f, Noise::Kick});
        kneel(v, 1.21f, 0.36f);
        a.stay(0, 1.2f), a.reach(0, 1.6f, To::Own, {-0.3f, 0.26f, -0.12f}), rest_hand(a, 0, 2.2f);
        a.reach(1, 1.35f, To::Own, {0.24f, 0.36f, 0.06f});
        hands_to(v, 1.55f, To::VictimHead, {-0.22f, 0.02f, 0.14f}, {0.22f, 0.0f, 0.15f}, 0.45f);
        step(a, 1.7f, 2.3f, 0.02f, -0.86f);
        a.reach(1, 2.25f, To::Own, {0.12f, 0.46f, 0.02f}), a.point(2.25f, To::Ground, {0, 1, -0.3f});
        v.turn.go(2.2f, 2.7f, 38), v.turn.key(3.05f, 34), v.turn.key(3.3f, 0); // looks round, and is pushed back
        a.reach(1, 2.95f, To::Own, {0.12f, 0.46f, 0.02f});
        a.reach(1, 3.2f, To::VictimHead, {0.02f, -0.3f, 0.08f}, true), a.point(3.2f, To::Ground, {0, 1, -0.2f});
        a.lean.go(2.9f, 3.2f, 13), a.hips.go(2.9f, 3.2f, {0.02f, -0.72f, 0.9f});
        v.nod.go(3.2f, 3.3f, 20, true), v.nod.key(3.8f, 13);
        a.reach(1, 3.75f, To::VictimHead, {0.02f, -0.3f, 0.08f});
        recoil(a, 3.9f, {0.03f, -0.28f, 1.26f}, {0, 1, -0.18f});
        shot(m, 3.9f, automatic), wound(3.9f);
        v.nod.go(3.9f, 3.96f, 52, true);
        rest_hand(v, 0, 4.25f), rest_hand(v, 1, 4.2f);
        collapse(v, 3.98f, Lands::Front, 0.45f, 1);
        a.hips.go(4.3f, 4.8f, {0.02f, -0.8f, 0.94f});
        lower_weapon(a, 4.9f), a.point(4.95f, To::Ground, down);
        m.length = 5.1f, m.victim_end = 5.2f;
    } else { // held as a shield, shot in the back, then the head, then for nothing
        step(a, 0, 0.36f, 0.03f, kNear);
        round_the_neck(a, 0.34f), claw_at_the_arm(v, 0.38f);
        v.fights = {{0.35f, 1.4f, 1.0f}, {1.4f, 2.3f, 0.6f}, {2.9f, 3.5f, 0.3f}};
        haul(m, 0.42f, 1.1f, 0.3f);
        a.reach(1, 1.15f, To::Own, {0.36f, -0.06f, -0.22f}), a.point(1.1f, To::Ground, {-0.15f, 1, 0});
        for (const float t : {1.4f, 1.85f}) {
            a.reach(1, t - 0.05f, To::Own, {0.36f, -0.06f, -0.22f}), a.reach(1, t + 0.05f, To::Own, {0.37f, -0.13f, -0.19f}), a.reach(1, t + 0.25f, To::Own, {0.36f, -0.06f, -0.22f});
            a.point(t, To::Ground, {-0.15f, 1, 0}), a.point(t + 0.06f, To::Ground, {-0.15f, 1, 0.3f});
            shot(m, t, automatic);
            jolt(v.lean, t, -17, 0.25f);
            bleed(m, t, t + 0.35f, To::VictimChest, {0.06f, 0.14f, -0.1f}, {0, 1, 0});
        }
        a.stay(0, 2.3f), a.reach(0, 2.5f, To::VictimChest, {-0.04f, -0.12f, 0.1f}, true), a.reach(0, 2.7f, To::Own, {-0.14f, 0.44f, 0.0f}); // thrown down
        a.lean.go(2.35f, 2.6f, 15), a.lean.key(3.1f, 8);
        rest_hand(v, 0, 2.45f), rest_hand(v, 1, 2.4f);
        kneel(v, 2.5f, 0.38f), v.lean.go(2.5f, 2.8f, 22), v.lean.key(3.4f, 14), v.nod.go(2.5f, 2.9f, 18);
        hands_to(v, 2.65f, To::Own, {-0.1f, 0.2f, -0.2f}, {0.12f, 0.2f, -0.2f});
        step(a, 2.75f, 3.2f, 0.03f, -0.86f);
        a.reach(1, 3.1f, To::VictimHead, {0.05f, -0.36f, 0.12f}, true), a.point(3.1f, To::Ground, {0, 1, -0.25f});
        rest_hand(a, 0, 3.2f);
        a.reach(1, 3.5f, To::VictimHead, {0.05f, -0.36f, 0.12f});
        recoil(a, 3.65f, {0.05f, -0.46f, 1.26f}, {0, 1, -0.22f});
        shot(m, 3.65f, automatic), wound(3.65f);
        v.nod.go(3.65f, 3.71f, 50, true);
        collapse(v, 3.72f, Lands::Side, 0.45f, 1);
        step(a, 4.2f, 4.7f, 0.34f, -0.55f), step(a, 4.7f, 5.15f, 0.42f, -0.18f);
        a.stay(1, 4.2f);
        a.lean.go(4.7f, 5.1f, 13);
        a.reach(1, 5.05f, To::Ground, {0.32f, 0.12f, 1.12f}), a.point(5.05f, To::Ground, {-0.25f, 0.3f, -0.9f});
        for (const float t : {5.4f, 5.75f}) {
            recoil(a, t, {0.32f, 0.12f, 1.12f}, {-0.25f, 0.3f, -0.9f});
            shot(m, t, automatic);
            jolt(v.tilt, t, -5, 0.15f);
            bleed(m, t, t + 0.25f, To::VictimChest, {0, -0.12f, 0.05f}, {0, -1, 0});
        }
        lower_weapon(a, 6.4f), a.point(6.45f, To::Ground, down);
        m.length = 6.5f, m.victim_end = 6.6f;
    }
}

inline void rifle(Move& m, int level, bool automatic, bool heavy) {
    Body &a = m.attacker, &v = m.victim;
    stand(a, m.from);
    const auto hold = [&](float t, Vec at, Vec way, bool hard = false) { // both hands on it
        a.reach(1, t, To::Ground, at, hard), a.point(t, To::Ground, way, hard);
        a.reach(0, t, To::Weapon, {-0.03f, 0.2f, -0.04f});
    };
    const auto carry = [&](float t) { a.reach(1, t, To::Own, {0.2f, 0.12f, -0.1f}), a.reach(0, t, To::Own, {0.02f, 0.26f, -0.08f}), a.point(t, To::Own, {-0.75f, 0.6f, 0.1f}); };
    const auto fire = [&](float t, Vec at, Vec way) {
        hold(t, at, way), hold(t + 0.05f, at + way * -0.1f + Vec{0, 0, 0.03f}, way + Vec{0, 0, 0.16f}), hold(t + 0.35f, at, way);
        shot(m, t, automatic);
    };
    carry(0);
    a.twist.key(0, 0), a.twist.key(0.5f, -14), a.lean.key(0, 5);
    step(a, 0, 0.45f, 0.0f, -1.0f);
    if (level == 1) { // the muzzle in the back, hands up, and off their feet
        carry(0.35f);
        hold(0.72f, {0.15f, -0.72f, 1.3f}, {0, 1, 0}, true);
        jolt(v.lean, 0.72f, -13), jolt(v.nod, 0.72f, -10);
        hands_to(v, 0.85f, To::VictimHead, {-0.27f, 0.06f, 0.05f}, {0.27f, 0.04f, 0.06f}, 0.35f);
        v.fights = {{0.9f, 1.65f, 0.28f}};
        hold(1.5f, {0.15f, -0.72f, 1.31f}, {0, 1, 0});
        a.lean.go(1.2f, 1.6f, 9);
        fire(1.7f, {0.15f, -0.72f, 1.32f}, {0, 1, 0});
        bleed(m, 1.7f, 2.3f, To::VictimChest, {0, 0.13f, 0.05f}, {0, 1, 0.2f});
        v.lean.go(1.7f, 1.78f, -27, true), v.nod.go(1.7f, 1.8f, -30, true);
        for (int side = 0; side < 2; ++side) v.stay(side, 1.7f), v.reach(side, 1.86f, To::Own, {side ? 0.42f : -0.42f, -0.08f, 0.14f});
        v.hips.go(1.7f, 1.95f, {0.02f, 0.4f, 0.92f});
        for (int side = 0; side < 2; ++side) v.foot[side].go(1.75f, 2.0f, {side ? 0.14f : -0.12f, 0.12f - 0.1f * static_cast<float>(side), 0.16f});
        collapse(v, 1.96f, Lands::Front, 0.45f);
        a.twist.go(2.3f, 2.8f, -8), a.lean.go(2.3f, 2.8f, 4);
        carry(2.9f);
        m.length = 3.2f, m.victim_end = 3.4f;
    } else if (level == 2) { // the butt, twice, and two on the ground
        const auto butt = [&](float t, float y, float z) {
            hold(t - 0.2f, {0.27f, -0.94f + y, z + 0.02f}, {0.1f, -0.35f, 0.95f});
            hold(t, {0.1f, -0.56f + y, z}, {0.1f, -0.85f, 0.5f}, true);
            a.twist.go(t - 0.25f, t - 0.18f, -30), a.twist.key(t, 14, true), a.twist.key(t + 0.4f, -8);
            a.lean.go(t - 0.25f, t - 0.18f, -5), a.lean.key(t, 17, true), a.lean.key(t + 0.4f, 6);
            const Vec hips = a.hips.at(t - 0.2f);
            a.hips.go(t - 0.2f, t, hips + Vec{0, 0.13f, -0.03f}, true), a.hips.key(t + 0.4f, hips);
            m.noises.push_back({t, Noise::Kick});
        };
        carry(0.35f);
        butt(0.78f, 0, 1.6f);
        struck_head(m, 0.78f, 1);
        stagger(v, 0.84f, 1.35f, 0.03f, 0.14f), hold_head(v, 0.9f);
        step(a, 1.05f, 1.45f, 0, -0.86f);
        butt(1.85f, 0.12f, 1.42f);
        struck_head(m, 1.85f, -1);
        collapse(v, 1.93f, Lands::Front, 0.48f, -1);
        carry(2.4f);
        step(a, 2.5f, 3.1f, 0.14f, -0.5f);
        const Vec at{0.2f, -0.26f, 1.2f}, way{-0.1f, 0.72f, -0.75f};
        a.lean.go(2.8f, 3.2f, 12);
        hold(3.2f, at, way);
        for (const float t : {3.6f, 4.15f}) {
            fire(t, at, way);
            bleed(m, t, t + 0.3f, To::VictimChest, {0, -0.12f, 0.1f}, {0, -1, 0});
            jolt(v.tilt, t, -6, 0.15f);
        }
        a.lean.go(4.6f, 4.9f, 4);
        carry(5.0f);
        m.length = 5.1f, m.victim_end = 5.2f;
    } else { // to the knees, the barrel at the head, and time to think
        carry(0.5f);
        step(a, 0.45f, 0.65f, 0.0f, -0.76f);
        kick(a, 1.08f, {0.08f, -0.16f, 0.46f});
        m.noises.push_back({1.08f, Noise::Kick});
        kneel(v, 1.09f, 0.34f), v.lean.go(1.1f, 1.4f, 17), v.lean.key(1.9f, 4);
        carry(1.3f);
        hands_to(v, 1.55f, To::VictimHead, {-0.2f, 0.0f, 0.14f}, {0.2f, -0.02f, 0.15f}, 0.45f);
        v.fights = {{1.6f, 3.4f, 0.32f}};
        const Vec at{0.13f, -0.7f, 1.27f}, way{-0.1f, 1, -0.1f};
        hold(1.95f, at + Vec{0.05f, -0.08f, 0.06f}, way);
        hold(2.15f, at, way, true); // pushed against it
        v.nod.go(2.15f, 2.23f, 24, true), v.nod.key(2.9f, 15), a.lean.go(1.8f, 2.15f, 11);
        hold(2.75f, at + Vec{0.01f, -0.02f, 0.01f}, way), hold(3.2f, at, way);
        fire(3.4f, at, way);
        bleed(m, 3.4f, 4.6f, To::VictimHead, {0, 0.05f, 0}, {0, 0.7f, 0.7f});
        if (heavy) m.head_at = 3.42f, m.head_bursts = true;
        v.nod.go(3.4f, 3.46f, 50, true), v.lean.go(3.4f, 3.55f, 20);
        rest_hand(v, 0, 3.75f), rest_hand(v, 1, 3.7f);
        collapse(v, 3.55f, Lands::Front, 0.5f, -1);
        a.lean.go(3.9f, 4.4f, 4);
        carry(4.6f);
        m.length = 4.9f, m.victim_end = 5.0f;
    }
}

inline Kind kind_of(int weapon) {
    switch (weapon) {
    case 2: case 5: return Kind::Knife;
    case 8: case 9: case 10: return Kind::Blade;
    case 11: return Kind::Saw;
    case 17: case 18: case 22: case 23: case 24: case 25: return Kind::Pistol;
    case 19: case 20: case 21: case 26: case 27: case 28: case 29: return Kind::Rifle;
    default: return Kind::Club; // 3, 4, 6, 7
    }
}
inline bool has(int weapon) { return (weapon >= 2 && weapon <= 11) || (weapon >= 17 && weapon <= 29); }

// ---- the cameras: cut by what happens ----

struct View {
    Vec from, to; // over the ground
    float fov, roll;
};
enum class Shows { Wide, Struggle, Face, Strike, Over, Low };
struct Cut {
    float time;
    Shows what;
    float side;
};
inline std::vector<float> beats_of(const Move& m) { // when it hits
    std::vector<float> beats;
    for (const auto& [t, noise] : m.noises)
        if (noise != Noise::Saw) beats.push_back(t);
    for (const float t : m.shots) beats.push_back(t);
    if (m.victim.shake > 0) beats.push_back(m.victim.shake_from);
    if (m.head_at >= 0) beats.push_back(m.head_at);
    std::sort(beats.begin(), beats.end());
    beats.erase(std::unique(beats.begin(), beats.end(), [](float a, float b) { return b - a < 0.12f; }), beats.end());
    return beats;
}
inline std::vector<Cut> cuts_of(const Move& m, float side) {
    const std::vector<float> beats = beats_of(m);
    std::vector<Cut> cuts{{0, Shows::Wide, side}};
    const auto cut = [&](float t, Shows what, float on) {
        if (t - cuts.back().time > 0.55f && t < m.length - 0.45f) cuts.push_back({t, what, on});
    };
    constexpr Shows kHits[] = {Shows::Strike, Shows::Low, Shows::Over};
    if (!beats.empty() && beats[0] > 1.25f) cut(0.6f, Shows::Struggle, -side);
    for (size_t i = 0; i < beats.size(); ++i) {
        const bool last = i + 1 == beats.size();
        cut(beats[i] - 0.24f, last && beats.size() > 1 ? Shows::Low : kHits[i % 3], i % 2 ? -side : side);
        const float free = (last ? m.length : beats[i + 1]) - beats[i];
        if (!last && free > 1.5f) cut(beats[i] + 0.55f, i % 2 ? Shows::Struggle : Shows::Face, -side);
        if (last && free > 1.4f) cut(beats[i] + 0.7f, Shows::Wide, -side);
    }
    return cuts;
}
// `v0`, `a0`: the two at the cut, where the camera stands; `v`, `a`: now, where it looks. `u`: seconds since.
inline View view_of(const Cut& c, float u, const Posed& v0, const Posed& a0, const Posed& v, const Posed& a) {
    const float s = c.side, in = 1.0f - 0.07f * std::min(u, 2.0f); // it creeps nearer
    const Vec mid0 = (v0.head_at + a0.head_at) * 0.5f;
    // Close enough that nobody's legs are in the picture.
    const auto ends = [&](Vec from, Vec to, float fov, float roll) {
        from.z = std::max(from.z, 0.16f);
        return View{to + (from - to) * in, to, fov, roll};
    };
    const auto between = [&](float victim) { return v.head_at * victim + a.head_at * (1.0f - victim); };
    const float falls = std::clamp((v0.head_at.z - v.head_at.z) / 0.5f, 0.0f, 1.0f); // since the cut: the look goes down with them
    if (a0.head_at.z - v0.head_at.z > 0.42f) { // one stands over the other
        if (c.what == Shows::Strike || c.what == Shows::Low) // beside the victim's face, up at who does it
            return ends(v0.head_at + Vec{0.55f * s, 0.72f, -0.05f}, between(0.45f + 0.5f * falls), 66, 9 * s);
        return ends(a.head_at + Vec{-0.44f, 0.16f, 0.18f}, v.head_at, 58, 6); // with the killer's eyes, from the side without the weapon
    }
    switch (c.what) {
    case Shows::Struggle: return ends(v0.head_at + Vec{0.62f * s, 0.85f, -0.05f}, between(0.6f + 0.4f * falls) - Vec{0, 0, 0.08f}, 52, -4 * s);
    case Shows::Face: return ends(v0.head_at + Vec{0.24f * s, 0.7f, -0.12f}, between(0.75f + 0.25f * falls), 50, 5 * s);
    case Shows::Strike: return ends(mid0 + Vec{1.05f * s, 0.35f, 0.12f}, between(0.55f + 0.45f * falls) - Vec{0, 0, 0.06f}, 54, 7 * s);
    case Shows::Over: return ends(a.head_at + Vec{-0.42f, -0.2f, 0.16f}, between(0.85f + 0.15f * falls), 56, 5);
    case Shows::Low: return ends(v0.head_at + Vec{0.6f * s, 0.8f, -0.3f}, between(0.5f + 0.5f * falls), 60, 10 * s);
    default: return ends(mid0 + Vec{1.1f * s, 0.55f, -0.04f}, between(0.5f + 0.5f * falls) - Vec{0, 0, 0.1f}, 56, 2 * s);
    }
}

inline Move make(int weapon, int level, Vec from = {0, -0.95f, 0}) {
    Move m;
    m.from = from;
    stand(m.victim, {});
    m.attacker.watches = true;
    idle_hands(m.victim);
    for (Track<float>* t : {&m.victim.tilt, &m.victim.lean, &m.victim.bend, &m.victim.twist, &m.victim.nod, &m.victim.turn}) t->key(0, 0);
    const bool automatic = (weapon >= 22 && weapon <= 27);
    switch (kind_of(weapon)) {
    case Kind::Knife: idle_hands(m.attacker), knife(m, level); break;
    case Kind::Club: club(m, level); break;
    case Kind::Blade: blade(m, level); break;
    case Kind::Saw: saw(m, level); break;
    case Kind::Pistol: pistol(m, level, automatic); break;
    case Kind::Rifle: rifle(m, level, automatic, weapon < 26 || weapon > 27); break;
    }
    std::sort(m.shots.begin(), m.shots.end());
    std::sort(m.spurts.begin(), m.spurts.end(), [](const Spurt& a, const Spurt& b) { return a.time < b.time; });
    std::sort(m.noises.begin(), m.noises.end(), [](const auto& a, const auto& b) { return a.first < b.first; });
    return m;
}

// Somebody who sees it: hands to the head, a step back.
inline Body watcher() {
    Body b;
    stand(b, {});
    idle_hands(b);
    b.lean.key(0, 0), b.lean.key(0.5f, -6);
    b.reach(0, 0.55f, To::VictimHead, {-0.13f, 0.08f, 0.1f});
    b.reach(1, 0.65f, To::VictimHead, {0.13f, 0.08f, 0.08f});
    b.hips.go(0.1f, 0.5f, {0, -0.07f, 0.94f});
    b.turn.key(0.8f, 0), b.turn.key(1.6f, 14), b.turn.key(2.6f, -10), b.turn.key(3.6f, 6);
    return b;
}

} // namespace lcs::game::execution::moves
