#include "test_harness.h"
#include "game/lcs_rain_droplets.h"

#include <cmath>

using lcs::game::RainDropletFrameInput;
using lcs::game::RainDropletSim;
using lcs::game::rain_droplets_enabled;

LCS_TEST(env_flag_defaults_on_and_zero_disables) {
    EXPECT_TRUE(rain_droplets_enabled(nullptr));
    EXPECT_TRUE(rain_droplets_enabled(""));
    EXPECT_TRUE(rain_droplets_enabled("1"));
    EXPECT_FALSE(rain_droplets_enabled("0"));
}

LCS_TEST(rain_spawns_droplets_capped_at_max_and_suppression_clears) {
    RainDropletSim sim;
    RainDropletFrameInput in{.dt = 1.0f / 60.0f, .rain = 1.0f};
    for (int f = 0; f < 180; ++f) {
        sim.step(in);
    }
    const auto drops = sim.droplets();
    EXPECT_TRUE(!drops.empty());
    EXPECT_TRUE(drops.size() <= RainDropletSim::kMaxDrops);

    // Entering interior / cutscene / pause clears droplets immediately.
    in.suppressed = true;
    sim.step(in);
    EXPECT_EQ(sim.droplets().size(), static_cast<size_t>(0));
}

LCS_TEST(sheltered_stops_new_spawns_and_existing_drops_fade_out) {
    RainDropletSim sim;
    RainDropletFrameInput in{.dt = 1.0f / 60.0f, .rain = 1.0f};
    for (int f = 0; f < 45; ++f) sim.step(in);
    EXPECT_TRUE(!sim.droplets().empty());

    // Under a roof for 5 seconds -> all existing drops expire, none respawn.
    in.sheltered = true;
    for (int f = 0; f < 300; ++f) sim.step(in);
    EXPECT_EQ(sim.droplets().size(), static_cast<size_t>(0));
}

LCS_TEST(sliding_drops_spawn_trails_and_react_to_camera_speed) {
    RainDropletSim sim;
    RainDropletFrameInput in{.dt = 1.0f / 60.0f, .rain = 1.0f};
    bool saw_sliding = false;
    bool saw_bead = false;
    for (int f = 0; f < 120; ++f) {
        in.cam_pos[1] = static_cast<float>(f) * 0.4f; // moving forward at 24 m/s
        sim.step(in);
        for (const auto& d : sim.droplets()) {
            if (d.trail > 0.5f) saw_sliding = true;
            if (d.trail < 0.5f) saw_bead = true;
        }
    }
    EXPECT_TRUE(saw_sliding);
    EXPECT_TRUE(saw_bead);
}

int main() {
    return ::lcs::test::run_all();
}
