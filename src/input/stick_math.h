#pragma once

#include <algorithm>
#include <atomic>
#include <cmath>

namespace lcs::input {

// The controller's sticks, set from the options (pad.deadzone_left / right, pad.camera_speed) and read by the
// gamepad thread and by the XInput path.
struct StickTuning {
    std::atomic<float> deadzone_left{0.14f};
    std::atomic<float> deadzone_right{0.14f};
    std::atomic<float> camera_speed{1.0f};
};

inline StickTuning& stick_tuning() {
    static StickTuning s;
    return s;
}

// Smooth scaled radial deadzone: keeps 360-degree analog walking / turning without snapping to the axes.
inline void apply_radial_deadzone(float& x, float& y, float deadzone) {
    const float mag = std::hypot(x, y);
    if (mag <= deadzone || mag < 1e-6f) {
        x = 0.0f;
        y = 0.0f;
        return;
    }
    const float scaled = std::clamp((mag - deadzone) / (1.0f - deadzone), 0.0f, 1.0f);
    const float k = scaled / mag;
    x *= k;
    y *= k;
}

// The right stick as the game gets it for a camera `speed` times as fast. The game ignores an axis under 1/8 and
// turns the camera with the square of the rest, so the square is what is scaled, from that threshold on: a small
// speed keeps the whole travel of the stick useful, and a large one goes past the end of the axis, which the
// game accepts (it keeps the axis as 16 bits, 128 at full travel).
inline float camera_stick_axis(float v, float speed) {
    constexpr float kGameCut = 0.125f;
    const float mag = std::abs(v);
    if (mag <= kGameCut || speed == 1.0f) return v;
    const float cut2 = kGameCut * kGameCut;
    const float out = std::sqrt(cut2 + std::max(0.0f, speed) * (mag * mag - cut2));
    return v < 0.0f ? -out : out;
}

} // namespace lcs::input
