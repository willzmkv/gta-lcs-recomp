#pragma once

#include <algorithm>
#include <cstdint>

namespace lcs::cpu {
class ElfImage;
class DynarmicCore;
}

// The "HUD layout" option (display.hud): where the radar, the clock / weapon / money block and the timers go, and how
// wide they are, on a picture wider than 4:3.
//   0 Stretched: the 4:3 layout stretched to the picture's width, as an old game on a wide screen
//   1 Centred 4:3: the right proportions, inside a 4:3 area in the middle
//   2 Widescreen: the right proportions, at the edges of the picture
// The game places the HUD with its touch buttons' rectangles and divides widths by the screen's proportion.
namespace lcs::game::hud_layout {

inline constexpr float kReferenceAspect = 4.0f / 3.0f;

// The proportion the HUD's widths are divided by.
inline float width_aspect(int mode, float aspect) {
    return mode == 0 ? std::min(aspect, kReferenceAspect) : aspect;
}

// How far the HUD's sides come in, as a fraction of the picture's width.
inline float side_inset(int mode, float aspect) {
    return (mode == 1 && aspect > kReferenceAspect) ? 0.5f * (1.0f - kReferenceAspect / aspect) : 0.0f;
}

// The setting, or LCS_HUD_LAYOUT in tests.
int mode();

void install(const lcs::cpu::ElfImage& image_game, lcs::cpu::DynarmicCore& cpu);

// The game's picture changed size, or the option changed.
void apply(uint32_t guest_width, uint32_t guest_height);

} // namespace lcs::game::hud_layout
