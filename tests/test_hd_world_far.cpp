#include "test_harness.h"
#include "game/hd_world_far.h"

using lcs::game::far_detail_hidden;

namespace {
constexpr float kTan = 0.5f; // half the vertical field of view of the driving camera, about
} // namespace

LCS_TEST(near_detail_is_always_drawn) {
    EXPECT_TRUE(!far_detail_hidden(100.0f, 0.5f, kTan));
    EXPECT_TRUE(!far_detail_hidden(249.0f, 0.5f, kTan));
}

LCS_TEST(far_small_pieces_are_left_out) {
    EXPECT_TRUE(far_detail_hidden(400.0f, 5.0f, kTan));
}

LCS_TEST(far_large_pieces_stay) {
    EXPECT_TRUE(!far_detail_hidden(400.0f, 40.0f, kTan));
}

LCS_TEST(a_piece_that_reaches_near_stays) {
    EXPECT_TRUE(!far_detail_hidden(255.0f, 10.0f, kTan));
}

LCS_TEST(a_scope_brings_the_detail_back) {
    EXPECT_TRUE(!far_detail_hidden(400.0f, 5.0f, kTan / 6.0f));
}

int main() {
    return ::lcs::test::run_all();
}
