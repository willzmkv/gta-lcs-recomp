#include "test_harness.h"

#include "input/stick_math.h"
#include "settings/settings_io.h"

#include <filesystem>
#include <fstream>

using namespace lcs::settings;

namespace {

RuntimeSettings read_text(const char* text) {
    const auto path = std::filesystem::temp_directory_path() / "lcs_test_options.ini";
    std::ofstream(path, std::ios::binary) << text;
    RuntimeSettings s;
    read_ini(path, s);
    std::filesystem::remove(path);
    return s;
}

} // namespace

LCS_TEST(pad_preset_and_its_settings) {
    RuntimeSettings s;
    EXPECT_EQ(matching_pad_preset(s), kPadPresetModern);
    int before = s.pad_preset;
    s.pad_trigger_drive = 0; // one of the four changed on the page
    settle_pad_preset(s, before);
    EXPECT_EQ(s.pad_preset, kPadPresetCustom);
    before = s.pad_preset;
    s.pad_preset = kPadPresetOriginal; // the preset itself changed
    settle_pad_preset(s, before);
    EXPECT_TRUE(!s.pad_trigger_drive && !s.pad_trigger_shoot && !s.pad_free_aim);
    before = s.pad_preset;
    s.pad_preset = kPadPresetCustom; // stepping past "Custom"
    settle_pad_preset(s, before);
    EXPECT_EQ(s.pad_preset, kPadPresetModern);
    EXPECT_TRUE(s.pad_trigger_drive && s.pad_trigger_shoot && s.pad_free_aim);
}

LCS_TEST(old_files_keep_their_behaviour) {
    RuntimeSettings s = read_text("mouse.free_aim=0\nmouse.invert_y=1\n");
    EXPECT_EQ(s.pad_free_aim, 0);
    EXPECT_EQ(s.pad_invert_y, 1);
    EXPECT_EQ(s.pad_preset, kPadPresetCustom);
    s = read_text("mouse.free_aim=0\npad.free_aim=1\n");
    EXPECT_EQ(s.pad_free_aim, 1);
    s = read_text("pad.preset=1\n");
    EXPECT_TRUE(!s.pad_trigger_drive && !s.pad_trigger_shoot && !s.pad_free_aim);
    s = read_text("pad.preset=2\npad.trigger_drive=0\n");
    EXPECT_EQ(s.pad_trigger_drive, 0);
    EXPECT_EQ(s.pad_preset, kPadPresetCustom);
}

LCS_TEST(stick_deadzone) {
    float x = 0.1f, y = 0.05f;
    lcs::input::apply_radial_deadzone(x, y, 0.14f);
    EXPECT_TRUE(x == 0.0f && y == 0.0f);
    x = 1.0f; y = 0.0f;
    lcs::input::apply_radial_deadzone(x, y, 0.4f);
    EXPECT_TRUE(std::abs(x - 1.0f) < 1e-5f);
    x = 0.01f; y = 0.0f;
    lcs::input::apply_radial_deadzone(x, y, 0.0f);
    EXPECT_TRUE(std::abs(x - 0.01f) < 1e-6f);
}

LCS_TEST(stick_camera_speed) {
    using lcs::input::camera_stick_axis;
    EXPECT_EQ(camera_stick_axis(0.7f, 1.0f), 0.7f);
    EXPECT_EQ(camera_stick_axis(0.1f, 4.0f), 0.1f); // under the game's own cut
    const float cut2 = 0.125f * 0.125f;
    const float fast = camera_stick_axis(-0.8f, 2.0f);
    EXPECT_TRUE(fast < 0.0f);
    EXPECT_TRUE(std::abs((fast * fast - cut2) - 2.0f * (0.64f - cut2)) < 1e-4f);
    EXPECT_TRUE(camera_stick_axis(1.0f, 0.1f) > 0.125f);
}

int main() {
    return ::lcs::test::run_all();
}
