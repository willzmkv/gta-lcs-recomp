#pragma once

#include <cstdint>

// LCS_DIAG_FLICKER=1: finds world pieces and entities that stop being drawn for a short time while they are in view
// (models blinking at speed). Each one is logged when it comes back: [Flicker] what, where, how many frames, why.
namespace lcs::game::flicker {

enum class Fate : uint8_t {
    Drawn = 0,
    NoModel,     // no GPU model for the piece (being created again)
    Pvs,         // hidden by the game's visibility zones
    Skipped,     // the model says not to draw it
    OutOfView,   // its box is outside the view
    Faded,       // too small on the screen
    Overflow,    // no room left in the draw list
    Hidden,      // entity: too far, or its model is not there
    OffScreen,   // entity: the game says it is outside the view or covered
    Loading,     // entity: its model has been asked for
    Absent,      // nobody asked for it
};

bool on();
uint32_t frame();
// The view the pieces are tested with: the game's C_Frustum and the offset added to every position.
void view(const float* frustum, const float* offset);
void world(uint32_t geometry, uint32_t instance, const float* pos, Fate fate);
// `mover`: the address of a car or a person, 0 for what stays in its place.
void entity(int model, const float* pos, Fate fate, int extra, uint64_t mover);
void end_frame();

} // namespace lcs::game::flicker
