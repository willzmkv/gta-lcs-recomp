#include "test_harness.h"
#include "game/path_walk.h"

#include <vector>

using namespace lcs::game;

namespace {

// A square of roads, 400 m each side with a node every 40 m, laid out as the game's CPathFind.
struct City {
    std::vector<uint8_t> nodes;
    std::vector<uint16_t> links;
    uint8_t paths[0x40]{};

    void add(float x, float y, std::vector<int> to, uint16_t flags = 0) {
        const size_t at = nodes.size();
        nodes.resize(at + 0x14);
        const int16_t v[5] = {static_cast<int16_t>(x * 8), static_cast<int16_t>(y * 8), 80, 0, static_cast<int16_t>(links.size())};
        std::memcpy(&nodes[at + 4], v, sizeof(v));
        const uint16_t f = static_cast<uint16_t>(to.size() | flags);
        std::memcpy(&nodes[at + 0x10], &f, 2);
        for (int t : to) links.push_back(static_cast<uint16_t>(t | 0x4000)); // the high bits mean something else
    }
    PathNetwork network(int cars, int peds) {
        const uint64_t n = reinterpret_cast<uint64_t>(nodes.data()), l = reinterpret_cast<uint64_t>(links.data());
        const int32_t counts[3] = {cars + peds, cars, peds};
        std::memcpy(paths, &n, 8);
        std::memcpy(paths + 0x10, &l, 8);
        std::memcpy(paths + 0x28, counts, 12);
        return PathNetwork(reinterpret_cast<uint64_t>(paths));
    }
};

City ring() {
    City c;
    for (int i = 0; i < 40; ++i) {
        const int side = i / 10;
        const float k = static_cast<float>(i % 10) * 40.0f;
        const float x = side == 0 ? k : side == 1 ? 400.0f : side == 2 ? 400.0f - k : 0.0f;
        const float y = side == 0 ? 0.0f : side == 1 ? k : side == 2 ? 400.0f : 400.0f - k;
        c.add(x, y, {(i + 1) % 40, (i + 39) % 40}, i == 20 ? 0x20 : 0); // the road is closed at one corner
    }
    c.add(200.0f, 200.0f, {}); // a pavement node with no way out
    return c;
}

} // namespace

LCS_TEST(reads_the_games_network) {
    City c = ring();
    const PathNetwork net = c.network(40, 1);
    EXPECT_TRUE(static_cast<bool>(net));
    EXPECT_EQ(net.cars(), 40);
    const auto n = net.node(3);
    EXPECT_TRUE(n.x == 120.0f && n.y == 0.0f && n.z == 10.0f && n.links == 2);
    EXPECT_EQ(net.neighbour(n, 0), 4);
    EXPECT_FALSE(PathNetwork::usable(net.node(20)));
    EXPECT_FALSE(PathNetwork::usable(net.node(40)));
}

LCS_TEST(refuses_a_network_that_makes_no_sense) {
    City c = ring();
    c.network(40, 1);
    const int32_t wrong = 99;
    std::memcpy(c.paths + 0x2c, &wrong, 4);
    EXPECT_FALSE(static_cast<bool>(PathNetwork(reinterpret_cast<uint64_t>(c.paths))));
    EXPECT_FALSE(static_cast<bool>(PathNetwork(0)));
}

LCS_TEST(walkers_stay_on_the_road_and_in_the_ring) {
    City c = ring();
    const PathNetwork net = c.network(40, 1);
    std::minstd_rand rng{7};
    WalkBand band{0, net.cars(), -100.0f, 200.0f, 1.0f, 0.0f, 150.0f, 520.0f};
    int lived = 0;
    for (int k = 0; k < 50; ++k) {
        PathWalker w;
        w.speed = 12.0f;
        w.side = 2.6f;
        spawn_walker(net, band, w, rng);
        float backwards = 0.0f;
        for (int step = 0; step < 6000 && w.alive; ++step) {
            const float px = w.x, py = w.y;
            const int link = w.to;
            move_walker(net, band, w, 1.0f / 60.0f, rng);
            if (!w.alive) break;
            ++lived;
            // Never backwards for long: only the inside of a sharp corner, less than a metre of it.
            const float ahead = (w.x - px) * w.fx + (w.y - py) * w.fy;
            backwards = ahead < 0.0f && w.to == link ? backwards - ahead : 0.0f;
            EXPECT_TRUE(backwards < 1.0f);
            // Beside the square's sides, never across it.
            const float to_x = std::min(std::fabs(w.x), std::fabs(w.x - 400.0f)), to_y = std::min(std::fabs(w.y), std::fabs(w.y - 400.0f));
            EXPECT_TRUE(std::min(to_x, to_y) <= 2.7f);
            EXPECT_TRUE(std::hypot(w.x - px, w.y - py) < 6.0f); // the turn at a corner, no jumps
            EXPECT_TRUE(std::fabs(std::hypot(w.fx, w.fy) - 1.0f) < 0.01f);
            const float d = std::hypot(w.x - band.cx, w.y - band.cy);
            EXPECT_TRUE(d >= band.near_edge - 2.0f && d <= band.far_edge * 1.05f);
        }
    }
    EXPECT_TRUE(lived > 1000);
}

int main() {
    return ::lcs::test::run_all();
}

// A scripted camera looks at the player from far away: nobody may walk next to the player.
LCS_TEST(walkers_keep_away_from_the_player_too) {
    City c = ring();
    const PathNetwork net = c.network(40, 1);
    std::minstd_rand rng{11};
    WalkBand band{0, net.cars(), -200.0f, 200.0f, 1.0f, 0.0f, 120.0f, 700.0f};
    band.px = 400.0f; // on the far side of the ring of roads
    band.py = 200.0f;
    int lived = 0;
    for (int k = 0; k < 50; ++k) {
        PathWalker w;
        w.speed = 12.0f;
        spawn_walker(net, band, w, rng);
        for (int step = 0; step < 400 && w.alive; ++step) {
            EXPECT_TRUE(std::hypot(w.x - band.px, w.y - band.py) > 117.0f);
            ++lived;
            move_walker(net, band, w, 0.1f, rng);
        }
    }
    EXPECT_TRUE(lived > 1000);
}
