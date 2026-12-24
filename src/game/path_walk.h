#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <random>

namespace lcs::game {

// The city's path network as the game keeps it (CPathFind): the car nodes come first, then the pedestrian ones.
// Nothing changes it after the load, except the bit that switches a road off (missions, closed bridges).
class PathNetwork {
public:
    struct Node {
        float x, y, z;
        int first;       // its first link
        uint32_t links;  // how many
        uint32_t flags;
    };

    PathNetwork() = default;
    explicit PathNetwork(uint64_t paths) { // CPathFind*
        if (!paths) return;
        const auto* p = reinterpret_cast<const uint8_t*>(paths);
        uint64_t nodes = 0, links = 0;
        int32_t all = 0, cars = 0, peds = 0;
        std::memcpy(&nodes, p, 8);
        std::memcpy(&links, p + 0x10, 8);
        std::memcpy(&all, p + 0x28, 4);
        std::memcpy(&cars, p + 0x2c, 4);
        std::memcpy(&peds, p + 0x30, 4);
        if (!nodes || !links || cars <= 0 || peds < 0 || cars + peds != all || all > 0x4000) return;
        m_nodes = reinterpret_cast<const uint8_t*>(nodes);
        m_links = reinterpret_cast<const uint16_t*>(links);
        m_cars = cars;
        m_all = all;
    }

    explicit operator bool() const { return m_nodes != nullptr; }
    int cars() const { return m_cars; }
    int all() const { return m_all; }

    Node node(int i) const {
        const uint8_t* p = m_nodes + static_cast<size_t>(i) * 0x14;
        int16_t v[5];
        std::memcpy(v, p + 4, sizeof(v)); // x, y, z in eighths of a metre, a spare, the first link
        uint16_t flags = 0;
        std::memcpy(&flags, p + 0x10, 2);
        return {v[0] * 0.125f, v[1] * 0.125f, v[2] * 0.125f, v[4], flags & 0xfu, flags};
    }
    int neighbour(const Node& n, uint32_t k) const { return m_links[n.first + static_cast<int>(k)] & 0x3fff; }
    static bool usable(const Node& n) { return n.links != 0 && !(n.flags & 0x120u); } // switched off, or a boat's path

private:
    const uint8_t* m_nodes = nullptr;
    const uint16_t* m_links = nullptr;
    int m_cars = 0, m_all = 0;
};

// Somebody going along the network: no physics and no thoughts, only a place, a direction and a speed.
struct PathWalker {
    bool alive = false;
    int from = 0, to = 0;
    float t = 0.0f;       // how far along the link, 0..1
    float length = 1.0f;  // of the link, metres
    float speed = 10.0f;  // metres a second
    float side = 0.0f;    // metres to the right of the link's middle
    float turning = 6.0f; // metres it takes to turn into another link
    float lane = 0.0f;    // the angle `side` is measured from: turns too, but never in less than three metres
    float x = 0.0f, y = 0.0f, z = 0.0f;
    float fx = 0.0f, fy = 1.0f, fz = 0.0f; // where it is heading, one metre long
    float age = 0.0f;     // seconds since it appeared
    int look = 0;         // whoever draws it: which model
    uint8_t colour1 = 0, colour2 = 0;
};

// Which part of the network is used (cars or pedestrians), and the ring around the camera where its walkers live.
struct WalkBand {
    int first = 0, last = 0; // nodes [first, last)
    float cx = 0.0f, cy = 0.0f, vx = 0.0f, vy = 1.0f; // the camera and where it looks (level, one metre long)
    float near_edge = 200.0f, far_edge = 500.0f;
    float px = 1.0e9f, py = 1.0e9f; // the player, when somewhere else (a scripted camera): kept as far from there

    float nearest(float x, float y) const { return std::min(std::hypot(x - cx, y - cy), std::hypot(x - px, y - py)); }
};

template <class Rng>
int next_path_node(const PathNetwork& net, const WalkBand& b, int at, int from, Rng& rng) {
    const auto n = net.node(at);
    int choice[16];
    uint32_t count = 0;
    for (uint32_t k = 0; k < n.links; ++k) {
        const int to = net.neighbour(n, k);
        if (to != from && to >= b.first && to < b.last && PathNetwork::usable(net.node(to))) choice[count++] = to;
    }
    return count ? choice[rng() % count] : from; // a dead end: back
}

inline void face_link(const PathNetwork& net, PathWalker& w) {
    const auto a = net.node(w.from), b = net.node(w.to);
    const float dx = b.x - a.x, dy = b.y - a.y, dz = b.z - a.z;
    const float len = std::max(0.5f, std::sqrt(dx * dx + dy * dy + dz * dz));
    w.length = len;
    const float gx = dx / len, gy = dy / len, gz = dz / len;
    w.fx = gx; w.fy = gy; w.fz = gz;
}

inline void place_on_link(const PathNetwork& net, PathWalker& w, float turn) {
    const auto a = net.node(w.from), b = net.node(w.to);
    const float dx = b.x - a.x, dy = b.y - a.y, dz = b.z - a.z;
    const float len = std::max(0.5f, std::sqrt(dx * dx + dy * dy + dz * dz));
    // The heading turns into the link's instead of jumping at the corner. By its angle: the way back is a half circle,
    // towards the side it changes to.
    constexpr float kPi = 3.14159265f;
    const float link = std::atan2(dy, dx);
    const auto towards = [&](float angle, float part) {
        float left = std::remainder(link - angle, 2.0f * kPi);
        if (std::fabs(left) > 3.0f) left = std::copysign(left, w.side);
        return angle + left * part;
    };
    const float angle = towards(std::atan2(w.fy, w.fx), turn);
    w.lane = towards(w.lane, turn * std::min(1.0f, w.turning / 3.0f));
    if (turn >= 1.0f) w.lane = link;
    w.fz += (dz / len - w.fz) * turn;
    const float level = std::sqrt(std::max(0.0f, 1.0f - w.fz * w.fz));
    w.fx = std::cos(angle) * level;
    w.fy = std::sin(angle) * level;
    w.x = a.x + dx * w.t + std::sin(w.lane) * w.side;
    w.y = a.y + dy * w.t - std::cos(w.lane) * w.side;
    w.z = a.z + dz * w.t;
}

// Puts it on a random node of the band in front of the camera. Not alive when none was found.
template <class Rng>
void spawn_walker(const PathNetwork& net, const WalkBand& b, PathWalker& w, Rng& rng) {
    w.alive = false;
    if (b.last <= b.first) return;
    for (int tries = 0; tries < 48; ++tries) {
        const int i = b.first + static_cast<int>(rng() % static_cast<uint32_t>(b.last - b.first));
        const auto n = net.node(i);
        const float dx = n.x - b.cx, dy = n.y - b.cy, d = std::hypot(dx, dy);
        if (!PathNetwork::usable(n) || b.nearest(n.x, n.y) < b.near_edge || d > b.far_edge || dx * b.vx + dy * b.vy < 0.5f * d) continue;
        const int to = next_path_node(net, b, i, -1, rng);
        if (to < 0 || to == i) continue;
        w.from = i;
        w.to = to;
        face_link(net, w);
        w.t = static_cast<float>(rng() % 1000u) / 1000.0f;
        place_on_link(net, w, 1.0f);
        if (b.nearest(w.x, w.y) < b.near_edge) continue; // the link goes nearer than its node
        w.age = 0.0f;
        w.alive = true;
        return;
    }
}

// One step of `seconds`. It dies when it leaves the band or falls well behind the camera.
template <class Rng>
void move_walker(const PathNetwork& net, const WalkBand& b, PathWalker& w, float seconds, Rng& rng) {
    w.age += seconds;
    w.t += w.speed * seconds / w.length;
    for (int hops = 0; w.t >= 1.0f; ++hops) {
        if (hops == 8) { w.t = 0.0f; break; }
        const int next = next_path_node(net, b, w.to, w.from, rng);
        const float over = (w.t - 1.0f) * w.length;
        w.from = w.to;
        w.to = next;
        const auto p = net.node(w.from), q = net.node(w.to);
        w.length = std::max(0.5f, std::sqrt((q.x - p.x) * (q.x - p.x) + (q.y - p.y) * (q.y - p.y) + (q.z - p.z) * (q.z - p.z)));
        w.t = over / w.length;
    }
    place_on_link(net, w, std::min(1.0f, seconds * w.speed / w.turning));
    const float dx = w.x - b.cx, dy = w.y - b.cy, d = std::hypot(dx, dy);
    if (b.nearest(w.x, w.y) < b.near_edge - 2.0f || d > b.far_edge * 1.05f || dx * b.vx + dy * b.vy < -30.0f) w.alive = false;
}

} // namespace lcs::game
