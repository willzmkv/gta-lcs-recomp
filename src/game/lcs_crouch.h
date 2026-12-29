#pragma once

#include <cstdint>

namespace lcs::cpu {
class DynarmicCore;
class ElfImage;
}

namespace lcs::game {

// Crouching on foot: C, or L3 on the gamepad.
void install_crouch(const lcs::cpu::ElfImage& image_game, lcs::cpu::DynarmicCore& cpu);

// The crouched player's steps and rolls, into the ped's bones as they are about to be drawn.
void pose_crouch(uint64_t ped);

} // namespace lcs::game
