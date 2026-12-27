#include "test_harness.h"
#include "game/mesh_borders.h"

#include <array>

using lcs::game::MeshBorders;

namespace {
struct Vertex { int16_t x, y, z; uint8_t uv[2]; uint32_t colour; };
constexpr float kScale[3] = {50.0f, 50.0f, 50.0f};

uint32_t widen(std::vector<Vertex>& v, const std::vector<uint16_t>& i, const float* scale = kScale, float steps = 2.0f) {
    MeshBorders m;
    return m.widen(reinterpret_cast<uint8_t*>(v.data()), v.size() * sizeof(Vertex), sizeof(Vertex), 0, i.data(), i.size(), scale, steps);
}
} // namespace

LCS_TEST(open_edges_go_out_and_the_middle_stays) {
    // 2 x 2 squares; the shared corner of the middle appears twice (another texture)
    std::vector<Vertex> v;
    for (int y = 0; y < 3; ++y) for (int x = 0; x < 3; ++x) v.push_back({int16_t(x * 1000), int16_t(y * 1000), 0, {}, 0});
    v.push_back(v[4]);
    std::vector<uint16_t> i;
    auto quad = [&](int a, int b, int c, int d) { for (int k : {a, b, c, a, c, d}) i.push_back(uint16_t(k)); };
    quad(0, 1, 4, 3); quad(1, 2, 5, 4); quad(3, 4, 7, 6); quad(9, 5, 8, 7);
    EXPECT_EQ(widen(v, i), 8u);
    EXPECT_EQ(v[4].x, 1000); EXPECT_EQ(v[4].y, 1000);
    EXPECT_EQ(v[9].x, 1000);
    EXPECT_EQ(v[0].x, -2); EXPECT_EQ(v[0].y, -2);   // a corner clears both edges
    EXPECT_EQ(v[1].x, 1000); EXPECT_EQ(v[1].y, -2);
    EXPECT_EQ(v[8].x, 2002); EXPECT_EQ(v[8].y, 2002);
}

LCS_TEST(a_closed_box_does_not_move) {
    std::vector<Vertex> v;
    for (int k = 0; k < 8; ++k) v.push_back({int16_t((k & 1) * 500), int16_t(((k >> 1) & 1) * 500), int16_t((k >> 2) * 500), {}, 0});
    const std::vector<uint16_t> i{0,2,1, 1,2,3, 4,5,6, 5,7,6, 0,1,4, 1,5,4, 2,6,3, 3,6,7, 0,4,2, 2,4,6, 1,3,5, 3,7,5};
    EXPECT_EQ(widen(v, i), 0u);
}

LCS_TEST(the_push_follows_the_slope_and_the_scale) {
    // z is stored ten times finer than x and y; the slope is 45 degrees in metres
    std::vector<Vertex> v{{0, 0, 0, {}, 0}, {1000, 0, 10000, {}, 0}, {1000, 1000, 10000, {}, 0}, {0, 1000, 0, {}, 0}};
    const float scale[3] = {50.0f, 50.0f, 5.0f};
    widen(v, {0, 1, 2, 0, 2, 3}, scale, 10.0f);
    EXPECT_EQ(v[1].x, 1007); EXPECT_EQ(v[1].z, 10071);
    EXPECT_EQ(v[1].y, -10);
}

LCS_TEST(bad_input_is_left_alone) {
    std::vector<Vertex> v{{0, 0, 0, {}, 0}, {10, 0, 0, {}, 0}, {0, 10, 0, {}, 0}};
    EXPECT_EQ(widen(v, {0, 1, 7}), 0u);
    const float flat[3] = {1.0f, 0.0f, 1.0f};
    EXPECT_EQ(widen(v, {0, 1, 2}, flat), 0u);
    EXPECT_EQ(widen(v, {0, 1, 1}), 0u);
    std::vector<Vertex> edge{{32767, 0, 0, {}, 0}, {0, 0, 0, {}, 0}, {0, 32767, 0, {}, 0}};
    widen(edge, {0, 1, 2});
    EXPECT_EQ(edge[0].x, 32767); // never wraps
}

int main() {
    return ::lcs::test::run_all();
}
