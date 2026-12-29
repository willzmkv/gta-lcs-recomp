#pragma once

#include <algorithm>
#include <cmath>

namespace lcs::game {

// How many people the streets of a zone may hold. The game adds the zone's car and pedestrian densities, multiplies
// them and stops at MaxPeds. With the multiplier the player can choose, that sum reaches the limit nearly everywhere:
// the docks and Portland View (10 pedestrians, but up to 40 cars) were as crowded as Chinatown. So the limit follows
// the zone's own pedestrian number: whole from kBusyZonePeds up, in proportion below, never under what the original
// game would put there.
inline constexpr float kBusyZonePeds = 30.0f; // Chinatown, the Red Light District, most of Staunton

inline int zone_ped_limit(int limit, int original_max, int zone_cars, int zone_peds, float ped_scale) {
    const float original = static_cast<float>(std::min(original_max, zone_cars + zone_peds)) * std::min(1.0f, ped_scale);
    const float share = static_cast<float>(limit) * std::min(1.0f, static_cast<float>(zone_peds) / kBusyZonePeds);
    return std::min(limit, static_cast<int>(std::lround(std::max(original, share))));
}

} // namespace lcs::game
