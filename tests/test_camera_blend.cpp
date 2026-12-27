#include "test_harness.h"
#include "game/camera_blend.h"

using lcs::game::CameraBlend;

namespace {
const CameraBlend::View kBehind{{0.0f, 4.0f, 0.9f}, -1.5708f, -0.05f};
const CameraBlend::View kShoulder{{-0.74f, 3.6f, 0.9f}, -1.5249f, -0.05f};
float apart(const CameraBlend::View& a, const CameraBlend::View& b) {
    return std::hypot(a.pos[0] - b.pos[0], a.pos[1] - b.pos[1], a.pos[2] - b.pos[2]);
}
} // namespace

LCS_TEST(it_starts_at_the_last_picture_and_ends_at_the_new_camera) {
    CameraBlend b;
    b.start(kBehind, kShoulder);
    EXPECT_TRUE(apart(b.step(kShoulder, 0.0f), kBehind) < 1e-3f);
    CameraBlend::View prev = kBehind;
    float most = 0.0f;
    for (int i = 0; i < 20; ++i) {
        const auto v = b.step(kShoulder, 1.0f / 60.0f);
        most = std::max(most, apart(v, prev));
        prev = v;
    }
    EXPECT_TRUE(most < 0.10f); // 0.84 m in all; it used to be one step
    EXPECT_FALSE(b.active());
    EXPECT_TRUE(apart(prev, kShoulder) < 1e-6f);
}

LCS_TEST(the_mouse_turns_at_once_during_the_blend) {
    CameraBlend b;
    b.start(kBehind, kShoulder);
    const auto still = b.step(kShoulder, 0.1f);
    auto turned = kShoulder;
    turned.yaw += 0.5f;
    const float c = std::cos(0.5f), s = std::sin(0.5f);
    turned.pos[0] = c * kShoulder.pos[0] - s * kShoulder.pos[1];
    turned.pos[1] = s * kShoulder.pos[0] + c * kShoulder.pos[1];
    EXPECT_TRUE(std::abs(b.step(turned, 0.0f).yaw - still.yaw - 0.5f) < 1e-4f);
}

LCS_TEST(the_short_way_round) {
    CameraBlend b;
    b.start({{1, 0, 0}, 3.1f, 0.0f}, {{1, 0, 0}, -3.1f, 0.0f});
    const auto v = b.step({{1, 0, 0}, -3.1f, 0.0f}, 0.12f);
    EXPECT_TRUE(std::abs(v.yaw) > 3.09f);
}

int main() {
    return ::lcs::test::run_all();
}
