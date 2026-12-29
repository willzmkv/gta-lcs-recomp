#include "test_harness.h"
#include "input/pad_prompt_resolve.h"
#include "input/kb_prompt_resolve.h"

#include <string>

using lcs::input::KbPromptContext;
using lcs::input::KeybindSet;
using lcs::input::PadPromptContext;
using lcs::input::resolve_kb_prompt_token;
using lcs::input::resolve_pad_prompt_token;

static constexpr PadPromptContext kModernVeh{.in_menu = false, .in_vehicle = true, .trigger_drive = true, .trigger_shoot = true};
static constexpr PadPromptContext kClassicVeh{.in_menu = false, .in_vehicle = true, .trigger_drive = false, .trigger_shoot = false};
static constexpr PadPromptContext kModernFoot{.in_menu = false, .in_vehicle = false, .trigger_drive = true, .trigger_shoot = true};
static constexpr PadPromptContext kClassicFoot{.in_menu = false, .in_vehicle = false, .trigger_drive = false, .trigger_shoot = false};
static constexpr PadPromptContext kPadMenu{.in_menu = true, .in_vehicle = false, .trigger_drive = true, .trigger_shoot = true};

static std::string test_vk_name(int vk) {
    switch (vk) {
        case 1: return "LMB";
        case 2: return "RMB";
        case 4: return "MMB";
        case 8: return "BACKSPACE";
        case 9: return "TAB";
        case 13: return "ENTER";
        case 16: return "SHIFT";
        case 27: return "ESC";
        case 32: return "SPACE";
        case 37: return "LEFT";
        case 38: return "UP";
        case 39: return "RIGHT";
        case 40: return "DOWN";
        default:
            if (vk >= 'A' && vk <= 'Z') return std::string(1, static_cast<char>(vk));
            if (vk >= '0' && vk <= '9') return std::string(1, static_cast<char>(vk));
            return "VK" + std::to_string(vk);
    }
}

LCS_TEST(modern_vehicle_handbrake_prompts_show_south_button) {
    // PS5 (1): X, Xbox (0): A, Switch (3/4): B
    EXPECT_EQ(resolve_pad_prompt_token(1, "HANDBRAKE", kModernVeh), std::string("X"));
    EXPECT_EQ(resolve_pad_prompt_token(0, "VEHICLE_HANDBRAKE", kModernVeh), std::string("A"));
    EXPECT_EQ(resolve_pad_prompt_token(3, "HANDBRAKE", kModernVeh), std::string("B"));
    EXPECT_EQ(resolve_pad_prompt_token(4, "HANDBRAKE", kModernVeh), std::string("B"));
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

LCS_TEST(modern_vehicle_radio_and_horn_prompts) {
    EXPECT_EQ(resolve_pad_prompt_token(1, "BTNDLEFT", kModernVeh), std::string("D-PAD"));
    EXPECT_EQ(resolve_pad_prompt_token(1, "BTNDRIGHT", kModernVeh), std::string("D-PAD"));
    EXPECT_EQ(resolve_pad_prompt_token(0, "DPADLEFT", kModernVeh), std::string("D-PAD"));
    EXPECT_EQ(resolve_pad_prompt_token(0, "DPADRIGHT", kModernVeh), std::string("D-PAD"));
    // Horn in vehicle (both Modern and Classic): L3 triggers DPadDown + L1 (pad_remap.h)
    EXPECT_EQ(resolve_pad_prompt_token(1, "BTNDDOWN", kModernVeh), std::string("L3"));
    EXPECT_EQ(resolve_pad_prompt_token(0, "DPADDOWN", kModernVeh), std::string("L3"));
    EXPECT_EQ(resolve_pad_prompt_token(2, "BTNDDOWN", kClassicVeh), std::string("L3"));
    // On foot & in menu: D-Pad down stays D-PAD
    EXPECT_EQ(resolve_pad_prompt_token(1, "BTNDDOWN", kModernFoot), std::string("D-PAD"));
    EXPECT_EQ(resolve_pad_prompt_token(1, "BTNDDOWN", kPadMenu), std::string("D-PAD"));
}

LCS_TEST(modern_onfoot_triggers_and_look_behind) {
    // Modern on-foot: L2=Aim, R2=Fire, R3=Look Behind (neither BTNL2 nor BTNR2 should say L2/R2!)
    EXPECT_EQ(resolve_pad_prompt_token(1, "BTNR1", kModernFoot), std::string("L2"));
    EXPECT_EQ(resolve_pad_prompt_token(1, "SHOOTCAM", kModernFoot), std::string("R2"));
    EXPECT_EQ(resolve_pad_prompt_token(0, "LOCKON", kModernFoot), std::string("LT"));
    EXPECT_EQ(resolve_pad_prompt_token(1, "BTNB", kModernFoot), std::string("R2"));
    EXPECT_EQ(resolve_pad_prompt_token(0, "FIRE", kModernFoot), std::string("RT"));
    EXPECT_EQ(resolve_pad_prompt_token(1, "BTNL2", kModernFoot), std::string("R3"));
    EXPECT_EQ(resolve_pad_prompt_token(1, "BTNR2", kModernFoot), std::string("R3"));
    EXPECT_EQ(resolve_pad_prompt_token(0, "BTNL2", kModernFoot), std::string("R3"));
    // Classic on-foot: R1=Aim, Circle=Fire, L2/R2 stay L2/R2
    EXPECT_EQ(resolve_pad_prompt_token(2, "BTNR1", kClassicFoot), std::string("R1"));
    EXPECT_EQ(resolve_pad_prompt_token(2, "BTNB", kClassicFoot), std::string("CIRCLE"));
    EXPECT_EQ(resolve_pad_prompt_token(2, "BTNL2", kClassicFoot), std::string("L2"));
    EXPECT_EQ(resolve_pad_prompt_token(2, "BTNR2", kClassicFoot), std::string("R2"));
}

LCS_TEST(modern_vehicle_submission_and_driveby_fire) {
    EXPECT_EQ(resolve_pad_prompt_token(1, "BTNL1", kModernVeh), std::string("L3"));
    EXPECT_EQ(resolve_pad_prompt_token(0, "SUBMISSIONS", kModernVeh), std::string("L3"));
    EXPECT_EQ(resolve_pad_prompt_token(1, "BTNB", kModernVeh), std::string("CIRCLE"));
    EXPECT_EQ(resolve_pad_prompt_token(0, "BTNB", kModernVeh), std::string("B"));
    EXPECT_EQ(resolve_pad_prompt_token(1, "BTNA", kModernVeh), std::string("R2"));
    EXPECT_EQ(resolve_pad_prompt_token(1, "BTNX", kModernVeh), std::string("L2"));
}

LCS_TEST(keyboard_onfoot_prompts_match_real_bindings) {
    const KeybindSet kb{};
    const KbPromptContext foot{.in_menu = false, .in_vehicle = false};
    EXPECT_EQ(resolve_kb_prompt_token(kb, "GO_FORWARD", foot, test_vk_name), std::string("W"));
    EXPECT_EQ(resolve_kb_prompt_token(kb, "GO_BACK", foot, test_vk_name), std::string("S"));
    EXPECT_EQ(resolve_kb_prompt_token(kb, "GO_LEFT", foot, test_vk_name), std::string("A"));
    EXPECT_EQ(resolve_kb_prompt_token(kb, "GO_RIGHT", foot, test_vk_name), std::string("D"));
    EXPECT_EQ(resolve_kb_prompt_token(kb, "TANKLEFT", foot, test_vk_name), std::string("A"));
    EXPECT_EQ(resolve_kb_prompt_token(kb, "TANKRIGHT", foot, test_vk_name), std::string("D"));
    EXPECT_EQ(resolve_kb_prompt_token(kb, "BTNLEFTSTICK", foot, test_vk_name), std::string("WASD"));
    EXPECT_EQ(resolve_kb_prompt_token(kb, "BTNRIGHTSTICK", foot, test_vk_name), std::string("MOUSE"));
    EXPECT_EQ(resolve_kb_prompt_token(kb, "BTNA", foot, test_vk_name), std::string("SHIFT"));
    EXPECT_EQ(resolve_kb_prompt_token(kb, "BTNB", foot, test_vk_name), std::string("LMB"));
    EXPECT_EQ(resolve_kb_prompt_token(kb, "BTNX", foot, test_vk_name), std::string("SPACE"));
    EXPECT_EQ(resolve_kb_prompt_token(kb, "BTNY", foot, test_vk_name), std::string("F"));
    EXPECT_EQ(resolve_kb_prompt_token(kb, "BTNR1", foot, test_vk_name), std::string("RMB"));
    EXPECT_EQ(resolve_kb_prompt_token(kb, "SHOOTCAM", foot, test_vk_name), std::string("LMB"));
    EXPECT_EQ(resolve_kb_prompt_token(kb, "BTNL1", foot, test_vk_name), std::string("TAB"));
    EXPECT_EQ(resolve_kb_prompt_token(kb, "BTNL2", foot, test_vk_name), std::string(test_vk_name(kb.look_behind)));
    EXPECT_EQ(resolve_kb_prompt_token(kb, "BTNR2", foot, test_vk_name), std::string(test_vk_name(kb.look_behind)));
    EXPECT_EQ(resolve_kb_prompt_token(kb, "CAMERA", foot, test_vk_name), std::string("V"));
    EXPECT_EQ(resolve_kb_prompt_token(kb, "BTNDLEFT", foot, test_vk_name), std::string("Q"));
    EXPECT_EQ(resolve_kb_prompt_token(kb, "BTNDRIGHT", foot, test_vk_name), std::string("E"));
    EXPECT_EQ(resolve_kb_prompt_token(kb, "BTNDUP", foot, test_vk_name), std::string("SCROLL"));
    EXPECT_EQ(resolve_kb_prompt_token(kb, "BTNDDOWN", foot, test_vk_name), std::string("SCROLL"));
}

LCS_TEST(keyboard_vehicle_and_menu_prompts_match_real_bindings) {
    KeybindSet kb{};
    const KbPromptContext veh{.in_menu = false, .in_vehicle = true};
    EXPECT_EQ(resolve_kb_prompt_token(kb, "ACCEL", veh, test_vk_name), std::string("W"));
    EXPECT_EQ(resolve_kb_prompt_token(kb, "BRAKE", veh, test_vk_name), std::string("S"));
    EXPECT_EQ(resolve_kb_prompt_token(kb, "HANDBRAKE", veh, test_vk_name), std::string("SPACE"));
    EXPECT_EQ(resolve_kb_prompt_token(kb, "BTNA", veh, test_vk_name), std::string("W"));
    EXPECT_EQ(resolve_kb_prompt_token(kb, "BTNX", veh, test_vk_name), std::string("S"));
    EXPECT_EQ(resolve_kb_prompt_token(kb, "BTNR1", veh, test_vk_name), std::string("SPACE"));
    EXPECT_EQ(resolve_kb_prompt_token(kb, "BTNL1", veh, test_vk_name), std::string("H"));
    EXPECT_EQ(resolve_kb_prompt_token(kb, "BTNL3", veh, test_vk_name), std::string("H"));
    EXPECT_EQ(resolve_kb_prompt_token(kb, "BTNDDOWN", veh, test_vk_name), std::string("H"));
    EXPECT_EQ(resolve_kb_prompt_token(kb, "BTNL2", veh, test_vk_name), std::string("Q"));
    EXPECT_EQ(resolve_kb_prompt_token(kb, "BTNR2", veh, test_vk_name), std::string("E"));
    EXPECT_EQ(resolve_kb_prompt_token(kb, "BTNDLEFT", veh, test_vk_name), std::string("SCROLL"));
    EXPECT_EQ(resolve_kb_prompt_token(kb, "BTNDRIGHT", veh, test_vk_name), std::string("R"));

    const KbPromptContext menu{.in_menu = true, .in_vehicle = false};
    EXPECT_EQ(resolve_kb_prompt_token(kb, "BTNA", menu, test_vk_name), std::string("ENTER"));
    EXPECT_EQ(resolve_kb_prompt_token(kb, "BTNB", menu, test_vk_name), std::string("BACKSPACE"));
    EXPECT_EQ(resolve_kb_prompt_token(kb, "BTNDUP", menu, test_vk_name), std::string("UP"));
    EXPECT_EQ(resolve_kb_prompt_token(kb, "BTNDDOWN", menu, test_vk_name), std::string("DOWN"));
    EXPECT_EQ(resolve_kb_prompt_token(kb, "BTNDLEFT", menu, test_vk_name), std::string("LEFT"));
    EXPECT_EQ(resolve_kb_prompt_token(kb, "BTNDRIGHT", menu, test_vk_name), std::string("RIGHT"));

    // Custom keybind propagation
    kb.enter_vehicle = 'G';
    kb.horn = 'K';
    EXPECT_EQ(resolve_kb_prompt_token(kb, "BTNY", veh, test_vk_name), std::string("G"));
    EXPECT_EQ(resolve_kb_prompt_token(kb, "HORN", veh, test_vk_name), std::string("K"));
}

int main() {
    return ::lcs::test::run_all();
}
