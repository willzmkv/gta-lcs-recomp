#include "test_harness.h"
#include "game/vehicle_despawn_policy.h"

using lcs::game::VehicleDespawnConfig;
using lcs::game::kDefaultFarVehicleDespawnDist;
using lcs::game::kVehicleCreatedRandom;
using lcs::game::parse_vehicle_despawn_config;
using lcs::game::should_force_far_despawn;

LCS_TEST(random_vehicle_beyond_radius_is_despawned) {
    const auto cfg = parse_vehicle_despawn_config(nullptr);
    EXPECT_TRUE(cfg.enabled);
    EXPECT_EQ(cfg.max_onscreen_dist, kDefaultFarVehicleDespawnDist);
    EXPECT_TRUE(should_force_far_despawn(381.0f, kVehicleCreatedRandom, cfg));
    EXPECT_TRUE(should_force_far_despawn(1200.0f, kVehicleCreatedRandom, cfg));
    EXPECT_FALSE(should_force_far_despawn(380.0f, kVehicleCreatedRandom, cfg));
    EXPECT_FALSE(should_force_far_despawn(150.0f, kVehicleCreatedRandom, cfg));
}

LCS_TEST(non_random_vehicles_are_never_forced) {
    const auto cfg = parse_vehicle_despawn_config(nullptr);
    EXPECT_FALSE(should_force_far_despawn(2000.0f, 0, cfg)); // unknown
    EXPECT_FALSE(should_force_far_despawn(2000.0f, 2, cfg)); // mission
    EXPECT_FALSE(should_force_far_despawn(2000.0f, 3, cfg)); // permanent
    EXPECT_FALSE(should_force_far_despawn(2000.0f, 4, cfg)); // parked
}

LCS_TEST(env_zero_disables_and_env_one_uses_default) {
    const auto off = parse_vehicle_despawn_config("0");
    EXPECT_FALSE(off.enabled);
    EXPECT_FALSE(should_force_far_despawn(2000.0f, kVehicleCreatedRandom, off));

    const auto on = parse_vehicle_despawn_config("1");
    EXPECT_TRUE(on.enabled);
    EXPECT_EQ(on.max_onscreen_dist, kDefaultFarVehicleDespawnDist);
    EXPECT_FALSE(should_force_far_despawn(50.0f, kVehicleCreatedRandom, on));
    EXPECT_TRUE(should_force_far_despawn(400.0f, kVehicleCreatedRandom, on));
}

LCS_TEST(env_custom_radius_overrides_threshold) {
    const auto custom = parse_vehicle_despawn_config("450");
    EXPECT_TRUE(custom.enabled);
    EXPECT_EQ(custom.max_onscreen_dist, 450.0f);
    EXPECT_FALSE(should_force_far_despawn(400.0f, kVehicleCreatedRandom, custom));
    EXPECT_TRUE(should_force_far_despawn(451.0f, kVehicleCreatedRandom, custom));

    // Non-finite or garbage strings fall back to default 380 m instead of corrupting radius.
    EXPECT_EQ(parse_vehicle_despawn_config("inf").max_onscreen_dist, kDefaultFarVehicleDespawnDist);
    EXPECT_EQ(parse_vehicle_despawn_config("450abc").max_onscreen_dist, kDefaultFarVehicleDespawnDist);
}

int main() {
    return ::lcs::test::run_all();
}
