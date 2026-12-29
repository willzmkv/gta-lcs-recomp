#include "test_harness.h"
#include "game/zone_population.h"

using lcs::game::zone_ped_limit;

// Zone values are the game's own (cars, pedestrians by day). 84 is the limit at world.ped_density=100, 30 the game's.

LCS_TEST(busy_zones_keep_the_whole_limit) {
    EXPECT_TRUE(zone_ped_limit(84, 30, 20, 30, 2.2f) == 84); // Chinatown
    EXPECT_TRUE(zone_ped_limit(84, 30, 50, 40, 2.2f) == 84); // Staunton's shops
}

LCS_TEST(quiet_zones_hold_fewer) {
    EXPECT_TRUE(zone_ped_limit(84, 30, 16, 10, 2.2f) == 28); // the docks
    EXPECT_TRUE(zone_ped_limit(84, 30, 40, 10, 2.2f) == 30); // Portland View
    EXPECT_TRUE(zone_ped_limit(84, 30, 30, 17, 2.2f) == 48); // Saint Mark's
}

LCS_TEST(never_under_the_original_game) {
    EXPECT_TRUE(zone_ped_limit(84, 30, 20, 2, 2.2f) == 22); // the ferry terminal
    EXPECT_TRUE(zone_ped_limit(46, 30, 16, 10, 1.1f) == 26);
}

LCS_TEST(a_low_setting_lowers_every_zone) {
    EXPECT_TRUE(zone_ped_limit(15, 30, 20, 30, 0.35f) == 15);
    EXPECT_TRUE(zone_ped_limit(15, 30, 16, 10, 0.35f) == 9);
}

int main() {
    return ::lcs::test::run_all();
}
