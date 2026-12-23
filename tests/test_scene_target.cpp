#include "test_harness.h"
#include "graphics/scene_target.h"

using namespace lcs::graphics::gfx;

LCS_TEST(exposure_from_the_setting) {
    EXPECT_EQ(exposure_from_setting(100), 1.0f); // the pass does not run
    EXPECT_EQ(exposure_from_setting(200), 2.0f);
    EXPECT_EQ(exposure_from_setting(0), 0.5f);
}

LCS_TEST(quality_from_settings) {
    EXPECT_TRUE((scene_quality_from_settings(1, 0) == SceneQuality{1, 1}));
    EXPECT_TRUE(scene_quality_from_settings(1, 0).direct());
    EXPECT_TRUE((scene_quality_from_settings(8, 2) == SceneQuality{8, 2}));
    EXPECT_TRUE((scene_quality_from_settings(3, 9) == SceneQuality{2, 4}));
}

LCS_TEST(quality_fits_the_graphics_card) {
    SceneLimits all;
    all.sample_mask = 1 | 2 | 4 | 8;
    EXPECT_TRUE((fit_scene_quality({8, 2}, 1920, 1080, all) == SceneQuality{8, 2}));
    SceneLimits four = all;
    four.sample_mask = 1 | 4;
    EXPECT_TRUE((fit_scene_quality({8, 1}, 1920, 1080, four) == SceneQuality{4, 1}));
    EXPECT_TRUE((fit_scene_quality({2, 1}, 1920, 1080, four) == SceneQuality{1, 1}));
    SceneLimits small = all;
    small.max_dimension = 8192;
    EXPECT_TRUE((fit_scene_quality({1, 4}, 3840, 2160, small) == SceneQuality{1, 2}));
    SceneLimits gig = all;
    gig.max_bytes = 1ull << 30; // 4K, 8x, 4 times: 4K, 8x, 1 time is 506 MiB and 2 times is over 1 GiB
    EXPECT_TRUE((fit_scene_quality({8, 4}, 3840, 2160, gig) == SceneQuality{8, 1}));
    SceneQuality q{4, 2};
    int steps = 0;
    while (!q.direct() && steps < 10) { q = lower_scene_quality(q); ++steps; }
    EXPECT_TRUE(q.direct() && steps == 3);
}

LCS_TEST(aspect_fits_the_window) {
    uint32_t w = 0, h = 0;
    fit_aspect(0, 2560, 1080, w, h);
    EXPECT_TRUE(w == 2560 && h == 1080);
    fit_aspect(169, 2560, 1080, w, h);
    EXPECT_TRUE(w == 1920 && h == 1080);
    fit_aspect(43, 1920, 1080, w, h);
    EXPECT_TRUE(w == 1440 && h == 1080);
    fit_aspect(219, 1920, 1080, w, h);
    EXPECT_TRUE(w == 1920 && h == 810);
    fit_aspect(219, 3440, 1440, w, h); // 2.389: a "21:9" monitor
    EXPECT_TRUE(w == 3440 && h == 1440);
    fit_aspect(169, 1366, 768, w, h);
    EXPECT_TRUE(w == 1366 && h == 768);
}

LCS_TEST(bars_around_the_picture) {
    auto bars = content_bars(1920, 1080, {240, 0, 1440, 1080});
    EXPECT_TRUE((bars[0] == PixelRect{0, 0, 240, 1080}) && (bars[1] == PixelRect{1680, 0, 240, 1080}));
    EXPECT_TRUE((picture_rect(1920, 1080, {240, 0, 1440, 1080}) == PixelRect{240, 0, 1440, 1080}));
    bars = content_bars(1920, 1080, {0, 135, 1920, 810});
    EXPECT_TRUE((bars[0] == PixelRect{0, 0, 1920, 135}) && (bars[1] == PixelRect{0, 945, 1920, 135}));
    EXPECT_TRUE((picture_rect(1920, 1080, {0, 135, 1920, 810}) == PixelRect{0, 135, 1920, 810}));
    bars = content_bars(1366, 768, {0, 0, 1365, 768}); // rounding, not a bar
    EXPECT_TRUE(bars[0].w == 0 && bars[1].w == 0);
    EXPECT_TRUE((picture_rect(1366, 768, {0, 0, 1365, 768}) == PixelRect{0, 0, 1366, 768}));
}

int main() {
    return ::lcs::test::run_all();
}
