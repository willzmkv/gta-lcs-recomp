#include "test_harness.h"
#include "game/walk_cycle.h"

using namespace lcs::game;

namespace {

Mat turned(float a, float x, float y, float z) {
    return {std::cos(a), std::sin(a), 0, 7, -std::sin(a), std::cos(a), 0, 7, 0, 0, 1, 7, x, y, z, 7};
}

// Two legs swinging once every `period` seconds.
std::vector<Mat> walker(float t, float period) {
    const float s = std::sin(t / period * 6.2831853f) * 0.4f, c = std::cos(t / period * 6.2831853f) * 0.1f;
    return {turned(0, 0, 0, 0), turned(s, 0.1f, s, c), turned(-s, -0.1f, -s, -c)};
}

} // namespace

LCS_TEST(there_and_back) {
    const Mat place = turned(0.7f, 1000.0f, -500.0f, 15.0f), bone = turned(-1.2f, 1000.3f, -499.8f, 15.9f);
    const Mat again = after(after(bone, undo(place)), place);
    for (int i = 0; i < 16; ++i) EXPECT_TRUE(std::fabs(again[i] - bone[i]) < 0.001f);
}

LCS_TEST(finds_the_cycle_at_any_frame_rate) {
    for (const float fps : {30.0f, 60.0f, 144.0f, 240.0f}) {
        WalkCycle w;
        for (float t = 0.0f; t < 4.0f && !w.ready(); t += 1.0f / fps) w.add(1.0f / fps, 1.4f / fps, walker(t, 1.0f));
        EXPECT_TRUE(w.ready());
        EXPECT_TRUE(std::fabs(w.seconds() - 1.0f) < 0.05f);
        EXPECT_TRUE(std::fabs(w.speed() - 1.4f) < 0.1f);
        const auto want = walker(0.25f, 1.0f);
        EXPECT_TRUE(std::fabs(w.pose(0.25f + 3.0f * w.seconds())[1][13] - want[1][13]) < 0.06f);
    }
}

LCS_TEST(one_that_does_something_else_teaches_nothing) {
    WalkCycle w;
    for (float t = 0.0f; t < 10.0f; t += 1.0f / 60.0f) {
        auto pose = walker(t, 1.0f);
        pose[1][12] += t * 0.5f; // never the same twice
        w.add(1.0f / 60.0f, 0.02f, pose);
    }
    EXPECT_FALSE(w.ready());
}

LCS_TEST(neither_does_one_that_stands) {
    WalkCycle still, slow;
    for (float t = 0.0f; t < 10.0f; t += 1.0f / 60.0f) {
        still.add(1.0f / 60.0f, 0.0f, walker(0.01f * std::sin(t), 1.0f));
        slow.add(1.0f / 60.0f, 0.3f / 60.0f, walker(t, 1.0f));
    }
    EXPECT_FALSE(still.ready());
    EXPECT_FALSE(slow.ready());
}

int main() {
    return ::lcs::test::run_all();
}
