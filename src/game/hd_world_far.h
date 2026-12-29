#pragma once

namespace lcs::game {

// Detailed pieces of neighbour cells stand in the same place as the island's low-detail buildings, which stay drawn
// there. From far away a small piece adds a draw and next to nothing to the picture, so it is left out: past
// kFarDetailMetres, when its radius takes less than kFarDetailSize of half the picture's height (tan_y: tangent of
// half the vertical field of view, so a scope brings the detail back).
inline constexpr float kFarDetailMetres = 250.0f;
inline constexpr float kFarDetailSize = 0.11f;

inline bool far_detail_hidden(float dist, float radius, float tan_y) {
    return dist - radius > kFarDetailMetres && radius < kFarDetailSize * dist * tan_y;
}

} // namespace lcs::game
