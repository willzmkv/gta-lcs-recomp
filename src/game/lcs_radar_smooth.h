#pragma once

#include "cpu/dynarmic_core.h"
#include "cpu/elf_loader.h"

namespace lcs::game {

// The minimap's tiles and icons no longer tremble: the game cuts every corner to a whole pixel (CSprite2d writes 16-bit
// integers), each on its own while the map turns and slides. They now go to the shader in quarters of a pixel.
// LCS_RADAR_SMOOTH=0 keeps the game's own.
void install_radar_smooth(const lcs::cpu::ElfImage& image_game, lcs::cpu::DynarmicCore& cpu);

} // namespace lcs::game
