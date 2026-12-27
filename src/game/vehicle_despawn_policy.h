#pragma once

#include <cmath>
#include <cstdlib>
#include <cstdint>

namespace lcs::game {

inline constexpr uint8_t kVehicleCreatedRandom = 1;
inline constexpr float kDefaultFarVehicleDespawnDist = 380.0f;

struct VehicleDespawnConfig {
    bool enabled = true;
    float max_onscreen_dist = kDefaultFarVehicleDespawnDist;
};

// Parses LCS_FAR_VEH_DESPAWN:
//   unset / empty / "1" -> enabled at default 380 m
//   "0"                 -> disabled (preserve original GetIsOnScreen gate)
//   numeric > 1.0       -> enabled at that custom radius in meters
inline VehicleDespawnConfig parse_vehicle_despawn_config(const char* env_val) {
    VehicleDespawnConfig cfg{};
    if (!env_val || env_val[0] == '\0') return cfg;
    if (env_val[0] == '0' && env_val[1] == '\0') {
        cfg.enabled = false;
        return cfg;
    }
    char* end = nullptr;
    const double parsed = std::strtod(env_val, &end);
    if (end != env_val && *end == '\0' && std::isfinite(parsed) && parsed > 1.0) {
        cfg.max_onscreen_dist = static_cast<float>(parsed);
    }
    return cfg;
}

inline bool should_force_far_despawn(float dist_m, uint8_t created_by, const VehicleDespawnConfig& cfg) {
    if (!cfg.enabled) return false;
    if (created_by != kVehicleCreatedRandom) return false;
    return dist_m > cfg.max_onscreen_dist;
}

// The game always keeps the last two cars the player drove (CCarCtrl::apCarsToKeep), however far away. One that is
// abandoned beyond the same distance is let go; its other rules (garages, missions, locked) still apply afterwards.
inline constexpr uint32_t kVehicleStatusAbandoned = 4;
inline bool should_release_kept_car(float dist_m, uint8_t created_by, uint32_t status, const VehicleDespawnConfig& cfg) {
    return status == kVehicleStatusAbandoned && should_force_far_despawn(dist_m, created_by, cfg);
}

} // namespace lcs::game
