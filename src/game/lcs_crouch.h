#pragma once

namespace lcs::cpu {
class DynarmicCore;
class ElfImage;
}

namespace lcs::game {

// Crouching on foot: C, or L3 on the gamepad.
void install_crouch(const lcs::cpu::ElfImage& image_game, lcs::cpu::DynarmicCore& cpu);

} // namespace lcs::game
