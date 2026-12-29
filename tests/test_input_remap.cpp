#include "test_harness.h"
#include "input/opposed_keys.h"
#include "input/pad_remap.h"

using namespace lcs::input;
using namespace lcs::input::war_btn;

static constexpr PadRemapContext kModernVeh{.in_menu = false, .in_cutscene = false, .in_vehicle = true, .modern_layout = true};
static constexpr PadRemapContext kClassicVeh{.in_menu = false, .in_cutscene = false, .in_vehicle = true, .modern_layout = false};
static constexpr PadRemapContext kModernFoot{.in_menu = false, .in_cutscene = false, .in_vehicle = false, .modern_layout = true};
static constexpr PadRemapContext kMenuVeh{.in_menu = true, .in_cutscene = false, .in_vehicle = true, .modern_layout = true};
static constexpr PadRemapContext kCutsceneVeh{.in_menu = false, .in_cutscene = true, .in_vehicle = true, .modern_layout = true};

LCS_TEST(opposed_keys_last_pressed_wins) {
    EXPECT_EQ(opposed_keys_axis(false, false, -1), 0.0f);
    EXPECT_EQ(opposed_keys_axis(true, false, 1), -1.0f);
    EXPECT_EQ(opposed_keys_axis(false, true, -1), 1.0f);
    EXPECT_EQ(opposed_keys_axis(true, true, -1), -1.0f);
    EXPECT_EQ(opposed_keys_axis(true, true, 1), 1.0f);
}

LCS_TEST(modern_vehicle_l1_r1_look_left_and_right) {
    auto left = remap_physical_pad_mask(kL1, kModernVeh);
    EXPECT_TRUE(left.look_left);
    EXPECT_FALSE(left.look_right);
    EXPECT_EQ(left.war_mask, 0u);

    auto right = remap_physical_pad_mask(kR1, kModernVeh);
    EXPECT_FALSE(right.look_left);
    EXPECT_TRUE(right.look_right);
    EXPECT_EQ(right.war_mask, 0u);

    auto both = remap_physical_pad_mask(kL1 | kR1, kModernVeh);
    EXPECT_TRUE(both.look_left);
    EXPECT_TRUE(both.look_right);
    EXPECT_EQ(both.war_mask, 0u);
}

LCS_TEST(modern_vehicle_dpad_left_right_keep_radio) {
    auto prev = remap_physical_pad_mask(kDPadLeft, kModernVeh);
    EXPECT_EQ(prev.war_mask, kDPadLeft);
    EXPECT_FALSE(prev.look_left);

    auto next = remap_physical_pad_mask(kDPadRight, kModernVeh);
    EXPECT_EQ(next.war_mask, kDPadRight);
    EXPECT_FALSE(next.look_right);
}

LCS_TEST(modern_vehicle_cross_is_handbrake_and_square_is_stripped) {
    auto cross = remap_physical_pad_mask(kCross, kModernVeh);
    EXPECT_EQ(cross.war_mask, kR1);
    EXPECT_FALSE(cross.look_right);

    auto sq = remap_physical_pad_mask(kSquare, kModernVeh);
    EXPECT_EQ(sq.war_mask, 0u);
}

LCS_TEST(modern_vehicle_circle_fires_while_looking_sideways) {
    auto driveby = remap_physical_pad_mask(kL1 | kCircle, kModernVeh);
    EXPECT_TRUE(driveby.look_left);
    EXPECT_EQ(driveby.war_mask, kCircle);
}

LCS_TEST(modern_vehicle_l3_horn_and_oddjob_does_not_look_left) {
    auto horn = remap_physical_pad_mask(kL3, kModernVeh);
    EXPECT_EQ(horn.war_mask, kDPadDown | kL1);
    EXPECT_FALSE(horn.look_left);
}

LCS_TEST(modern_vehicle_r3_looks_behind) {
    auto back = remap_physical_pad_mask(kR3, kModernVeh);
    EXPECT_TRUE(back.look_behind);
    EXPECT_EQ(back.war_mask, 0u);
}

LCS_TEST(classic_vehicle_preserves_original_buttons) {
    auto res = remap_physical_pad_mask(kCross | kSquare | kL1 | kR1 | kDPadLeft, kClassicVeh);
    EXPECT_EQ(res.war_mask, kCross | kSquare | kL1 | kR1 | kDPadLeft);
    EXPECT_FALSE(res.look_left);
    EXPECT_FALSE(res.look_right);
}

LCS_TEST(on_foot_and_menu_keep_expected_buttons) {
    auto foot = remap_physical_pad_mask(kCross | kL1 | kR1 | kR3, kModernFoot);
    EXPECT_EQ(foot.war_mask, kCross | kL1 | kR1);
    EXPECT_TRUE(foot.look_behind);
    EXPECT_FALSE(foot.crouch);
    auto crouch = remap_physical_pad_mask(kL3 | kCross, kModernFoot);
    EXPECT_TRUE(crouch.crouch);
    EXPECT_EQ(crouch.war_mask, kCross);
    EXPECT_FALSE(remap_physical_pad_mask(kL3, kModernVeh).crouch);

    auto menu = remap_physical_pad_mask(kCross | kL1 | kR1 | kR3, kMenuVeh);
    EXPECT_EQ(menu.war_mask, kCross | kL1 | kR1 | kR3);
    EXPECT_FALSE(menu.look_behind);

    auto cut = remap_physical_pad_mask(kCross | kL1 | kR1 | kL3 | kR3, kCutsceneVeh);
    EXPECT_EQ(cut.war_mask, kCross | kL1 | kR1 | kL3 | kR3);
    EXPECT_FALSE(cut.look_left);
    EXPECT_FALSE(cut.look_right);
    EXPECT_FALSE(cut.look_behind);
}

int main() {
    return ::lcs::test::run_all();
}
