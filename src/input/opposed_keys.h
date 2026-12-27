#pragma once

namespace lcs::input {

// Axis value of two opposed digital keys (left / right). With both held the one pressed last wins: fingers
// overlap when the sides alternate quickly, and cancelling out left the steering centred meanwhile.
// last_pressed: -1 = the negative key, +1 = the positive one.
inline float opposed_keys_axis(bool negative, bool positive, int last_pressed) {
    if (negative && positive) return last_pressed < 0 ? -1.0f : 1.0f;
    if (positive) return 1.0f;
    return negative ? -1.0f : 0.0f;
}

} // namespace lcs::input
