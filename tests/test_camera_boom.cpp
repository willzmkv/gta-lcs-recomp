#include "test_harness.h"
#include "game/camera_boom.h"

using lcs::game::CameraBoom;

LCS_TEST(free_view_keeps_the_games_distance) {
    CameraBoom b;
    for (int i = 0; i < 100; ++i) EXPECT_TRUE(std::abs(b.step(4.5f, 4.5f, 4.5f, 1.0f / 60.0f) - 4.5f) < 1e-4f);
    EXPECT_TRUE(std::abs(b.step(6.0f, 6.0f, 6.0f, 1.0f / 60.0f) - 6.0f) < 1e-4f); // a zoom is not delayed
}

LCS_TEST(a_wall_brings_it_in_within_a_tenth_of_a_second) {
    for (const float fps : {30.0f, 60.0f, 240.0f}) {
        CameraBoom b;
        b.step(4.5f, 4.5f, 4.5f, 1.0f / fps);
        float l = 4.5f;
        for (int i = 0; i < static_cast<int>(fps * 0.1f + 0.5f); ++i) l = b.step(4.5f, 1.0f, 1.0f, 1.0f / fps);
        EXPECT_TRUE(l < 1.2f);
        EXPECT_TRUE(l >= 1.0f);
    }
}

LCS_TEST(it_goes_back_out_slowly_and_never_past_the_free_distance) {
    float at_half[2]{};
    int n = 0;
    for (const int fps : {30, 240}) {
        CameraBoom b;
        b.step(4.5f, 1.0f, 1.0f, 1.0f / fps);
        float prev = 1.0f, l = 1.0f;
        for (int i = 0; i < fps * 2; ++i) {
            l = b.step(4.5f, 4.5f, 4.5f, 1.0f / fps);
            EXPECT_TRUE(l >= prev - 1e-4f);
            EXPECT_TRUE(l <= 4.5f + 1e-4f);
            prev = l;
            if (i == fps / 2 - 1) at_half[n] = l;
        }
        ++n;
        EXPECT_TRUE(l > 4.45f);
    }
    EXPECT_TRUE(at_half[0] > 2.0f && at_half[0] < 4.4f);
    EXPECT_TRUE(std::abs(at_half[0] - at_half[1]) < 0.25f); // the same at 30 and 240 FPS
}

LCS_TEST(never_inside_the_head) {
    CameraBoom b;
    EXPECT_TRUE(b.step(4.5f, 0.0f, 0.0f, 1.0f / 60.0f) >= CameraBoom::kShortest);
    b.reset();
    EXPECT_TRUE(b.step(0.3f, 0.3f, 0.3f, 1.0f / 60.0f) <= 0.3f); // unless the game itself asks for it
}

int main() {
    return ::lcs::test::run_all();
}
