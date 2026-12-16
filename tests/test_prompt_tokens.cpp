#include "test_harness.h"
#include "input/pad_prompt_resolve.h"

using lcs::input::PadPromptContext;
using lcs::input::resolve_pad_prompt_token;

static constexpr PadPromptContext kModernVeh{.in_menu = false, .in_vehicle = true, .classic_ps2_triggers = false};
static constexpr PadPromptContext kClassicVeh{.in_menu = false, .in_vehicle = true, .classic_ps2_triggers = true};
static constexpr PadPromptContext kModernFoot{.in_menu = false, .in_vehicle = false, .classic_ps2_triggers = false};

LCS_TEST(modern_vehicle_handbrake_prompts_show_south_button) {
    // PS5 (1): X, Xbox (0): A, Switch (3): B
    EXPECT_EQ(resolve_pad_prompt_token(1, "HANDBRAKE", kModernVeh), std::string("X"));
    EXPECT_EQ(resolve_pad_prompt_token(0, "VEHICLE_HANDBRAKE", kModernVeh), std::string("A"));
    EXPECT_EQ(resolve_pad_prompt_token(3, "HANDBRAKE", kModernVeh), std::string("B"));
    EXPECT_EQ(resolve_pad_prompt_token(1, "BTNR1", kModernVeh), std::string("X"));
    // Classic PS2 (2): stays R1
    EXPECT_EQ(resolve_pad_prompt_token(2, "HANDBRAKE", kClassicVeh), std::string("R1"));
    EXPECT_EQ(resolve_pad_prompt_token(2, "BTNR1", kClassicVeh), std::string("R1"));
}

LCS_TEST(modern_vehicle_look_sideways_prompts_show_l1_r1) {
    EXPECT_EQ(resolve_pad_prompt_token(1, "BTNL2", kModernVeh), std::string("L1"));
    EXPECT_EQ(resolve_pad_prompt_token(1, "BTNR2", kModernVeh), std::string("R1"));
    EXPECT_EQ(resolve_pad_prompt_token(0, "BTNL2", kModernVeh), std::string("LB"));
    EXPECT_EQ(resolve_pad_prompt_token(0, "BTNR2", kModernVeh), std::string("RB"));
    // Classic PS2: stays L2 / R2
    EXPECT_EQ(resolve_pad_prompt_token(2, "BTNL2", kClassicVeh), std::string("L2"));
    EXPECT_EQ(resolve_pad_prompt_token(2, "BTNR2", kClassicVeh), std::string("R2"));
}

LCS_TEST(modern_vehicle_radio_prompts_show_dpad) {
    EXPECT_EQ(resolve_pad_prompt_token(1, "BTNDLEFT", kModernVeh), std::string("D-PAD"));
    EXPECT_EQ(resolve_pad_prompt_token(1, "BTNDRIGHT", kModernVeh), std::string("D-PAD"));
    EXPECT_EQ(resolve_pad_prompt_token(0, "DPADLEFT", kModernVeh), std::string("D-PAD"));
    EXPECT_EQ(resolve_pad_prompt_token(0, "DPADRIGHT", kModernVeh), std::string("D-PAD"));
}

LCS_TEST(modern_vehicle_submission_and_onfoot_aim_unchanged) {
    EXPECT_EQ(resolve_pad_prompt_token(1, "BTNL1", kModernVeh), std::string("L3"));
    EXPECT_EQ(resolve_pad_prompt_token(1, "BTNR1", kModernFoot), std::string("L2"));
    EXPECT_EQ(resolve_pad_prompt_token(1, "BTNB", kModernVeh), std::string("CIRCLE"));
}

int main() {
    return ::lcs::test::run_all();
}
