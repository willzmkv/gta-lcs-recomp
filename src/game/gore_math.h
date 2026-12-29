// Dismemberment: the bones of a ped and the way of a part that came off. No game state here (tests/test_gore_math.cpp).
#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>

namespace lcs::game::gore {

struct Vec {
    float x = 0, y = 0, z = 0;
};
inline Vec operator+(Vec a, Vec b) { return {a.x + b.x, a.y + b.y, a.z + b.z}; }
inline Vec operator-(Vec a, Vec b) { return {a.x - b.x, a.y - b.y, a.z - b.z}; }
inline Vec operator*(Vec a, float s) { return {a.x * s, a.y * s, a.z * s}; }
inline float dot(Vec a, Vec b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
inline Vec cross(Vec a, Vec b) { return {a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x}; }
inline float length(Vec a) { return std::sqrt(dot(a, a)); }
inline Vec unit(Vec a, Vec otherwise) {
    const float n = length(a);
    return n > 1e-4f ? a * (1.0f / n) : otherwise;
}
inline Vec turned(Vec v, Vec axis, float angle) { // Rodrigues
    const float c = std::cos(angle), s = std::sin(angle);
    return v * c + cross(axis, v) * s + axis * (dot(axis, v) * (1.0f - c));
}

// The turn (axis, 0..pi) that lays a limb down: its length `along` onto `level`, and its bend (`side`, square to the
// plane of the knee or elbow) upright, so that it lies on its side with nothing of it in the ground.
inline void lay_down(Vec along, Vec side, Vec level, Vec& axis, float& angle) {
    side = unit(side - along * dot(along, side), unit(cross(along, {0, 0, 1}), {1, 0, 0}));
    const Vec third = cross(along, side);
    angle = 10.0f;
    for (const float up : {1.0f, -1.0f}) { // either side down: the shorter way
        const Vec top{0, 0, up}, across = cross(level, top);
        const float a = std::acos(std::clamp((dot(along, level) + dot(side, top) + dot(third, across) - 1.0f) * 0.5f, -1.0f, 1.0f));
        if (a >= angle) continue;
        angle = a;
        axis = unit(cross(along, level) + cross(side, top) + cross(third, across), top);
    }
}

inline constexpr int kMaxBones = 64;

struct Skeleton {
    int count = 0;
    std::array<uint8_t, kMaxBones> id{}, parent{};

    // Nodes of 16 bytes: +0 the bone's tag, +2 bit 1 "a sibling follows" (push), bit 0 "no children" (pop).
    bool read(const uint8_t* nodes, int n) {
        if (!nodes || n <= 0 || n > kMaxBones) return false;
        count = n;
        std::array<uint8_t, kMaxBones> stack{};
        int depth = 0;
        uint8_t up = 0;
        for (int i = 0; i < n; ++i) {
            const uint8_t flags = nodes[i * 16 + 2];
            id[i] = nodes[i * 16];
            parent[i] = up;
            if ((flags & 2u) && depth < kMaxBones) stack[depth++] = up;
            if (!(flags & 1u)) up = static_cast<uint8_t>(i);
            else if (depth) up = stack[--depth];
        }
        return true;
    }
    int index(int tag) const {
        for (int i = 0; i < count; ++i)
            if (id[i] == tag) return i;
        return -1;
    }
    bool under(int bone, int root) const {
        while (bone > root) bone = parent[bone];
        return bone == root;
    }
};

// Seconds until something thrown up at `up` m/s is `drop` metres lower.
inline float flight_seconds(float up, float drop) {
    return (up + std::sqrt(std::max(0.0f, up * up + 19.6f * drop))) / 9.8f;
}

struct Flight {
    Vec middle, velocity;               // where the part's middle was when it came off, m/s
    float angle = 0, landing = 0, floor = 0; // radians turned when it lands, seconds, the middle's height at rest
};

// The part `t` seconds after it came off: its middle and how far it has turned.
inline void place(const Flight& f, float t, Vec& middle, float& angle) {
    const float flown = std::min(t, f.landing);
    middle = f.middle + f.velocity * flown + Vec{0, 0, -4.9f * flown * flown};
    angle = f.angle * (f.landing > 0.0f ? flown / f.landing : 1.0f);
    if (t < f.landing) return;
    middle.z = f.floor;
    constexpr float kBounce = 0.28f; // one low bounce, on along the way at a third of the speed
    const float b = std::min(t - f.landing, kBounce);
    middle = middle + Vec{f.velocity.x, f.velocity.y, 0} * (0.33f * b) + Vec{0, 0, 4.9f * b * (kBounce - b)};
}

// CPed's body part nodes, and the bone each hangs from (ConvertPedNode2BoneTag).
inline constexpr int kHead = 2, kArmL = 3, kArmR = 4, kLegL = 7, kLegR = 8;
inline int bone_of(int node) {
    switch (node) {
    case kHead: return 5;
    case kArmL: return 32;
    case kArmR: return 22;
    case kLegL: return 41;
    case kLegR: return 51;
    default: return -1;
    }
}

// eWeaponType: 8 cleaver, 9 machete, 10 katana, 11 chainsaw; 17 pistol to 29 laser sniper, 32 M60, 33 minigun.
inline bool is_blade(int weapon) { return weapon >= 8 && weapon <= 11; }
inline bool is_gun(int weapon) { return (weapon >= 17 && weapon <= 29) || weapon == 32 || weapon == 33; }

// How many hits of a gun on the same part it takes until it comes off (a shotgun's pellets count one by one).
inline int hits_needed(int weapon) {
    switch (weapon) {
    case 17: return 3;                   // pistol
    case 18: return 2;                   // python
    case 19: case 20: case 21: return 8; // shotguns: about two shots
    case 28: case 29: return 2;          // sniper rifles
    case 26: case 27: return 4;          // assault rifles
    default: return 5;                   // sub-machine guns, M60, minigun
    }
}

// The part the killing hit takes off; 0 none. Melee hits name the torso, so a blade rolls (0..3).
inline int part_killed_at(int weapon, int piece, unsigned roll) {
    constexpr int kNodes[] = {0, 0, kArmL, kArmR, kLegL, kLegR, kHead};
    constexpr int kSwung[] = {kHead, kHead, kArmL, kArmR};
    if ((is_gun(weapon) || is_blade(weapon)) && piece >= 2 && piece <= 6) return kNodes[piece];
    return is_blade(weapon) ? kSwung[roll % 4u] : 0;
}

} // namespace lcs::game::gore
