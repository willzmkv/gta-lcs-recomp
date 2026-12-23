#include "test_harness.h"
#include "game/frame_budget.h"

using lcs::game::FrameBudget;
using lcs::game::budgeted;

namespace {
// seconds of frames of the given length
float run(FrameBudget& b, double ms, int target, int limit, double seconds) {
    for (double t = 0.0; t < seconds * 1000.0; t += ms) b.step(ms, target, limit);
    return b.value();
}
} // namespace

LCS_TEST(off_keeps_everything) {
    FrameBudget b;
    EXPECT_TRUE(run(b, 50.0, 0, 0, 10.0) == 1.0f);
}

LCS_TEST(slow_frames_lower_it_to_zero) {
    FrameBudget b;
    EXPECT_TRUE(run(b, 25.0, 60, 0, 3.0) < 0.6f);
    EXPECT_TRUE(run(b, 25.0, 60, 0, 20.0) == 0.0f);
    EXPECT_TRUE(run(b, 25.0, 0, 0, 0.1) == 1.0f); // switched off: back at once
}

LCS_TEST(a_target_above_the_limit_is_the_limit) {
    FrameBudget b;
    EXPECT_TRUE(run(b, 1000.0 / 30.0, 60, 30, 20.0) == 1.0f); // 30 frames a second on purpose
    EXPECT_TRUE(run(b, 1000.0 / 60.0, 144, 60, 20.0) == 1.0f);
}

LCS_TEST(loads_do_not_count) {
    FrameBudget b;
    EXPECT_TRUE(run(b, 400.0, 60, 0, 60.0) == 1.0f);
}

LCS_TEST(it_settles_instead_of_swinging) {
    // A machine whose frames get longer with the budget: 60 frames a second fit up to 0.5.
    FrameBudget b;
    double t = 0.0;
    int changes = 0;
    float last = b.value(), low = 1.0f, high = 0.0f;
    while (t < 180000.0) {
        const double ms = 1000.0 / 60.0 * (b.value() <= 0.5f ? 1.0 : 1.0 + (b.value() - 0.45f));
        b.step(ms, 60, 0);
        t += ms;
        if (t > 120000.0) {
            if (b.value() != last) ++changes;
            low = std::min(low, b.value());
            high = std::max(high, b.value());
        }
        last = b.value();
    }
    EXPECT_TRUE(low >= 0.35f && high <= 0.60f);
    EXPECT_TRUE(changes <= 12); // in the last minute
}

LCS_TEST(budgeted_percentages) {
    EXPECT_TRUE(budgeted(100, 30, 1.0f) == 100);
    EXPECT_TRUE(budgeted(100, 30, 0.5f) == 65);
    EXPECT_TRUE(budgeted(100, 30, 0.0f) == 30);
    EXPECT_TRUE(budgeted(20, 30, 0.0f) == 20);
}

int main() {
    return ::lcs::test::run_all();
}
