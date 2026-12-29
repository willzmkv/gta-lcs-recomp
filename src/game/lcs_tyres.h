#pragma once

namespace lcs::cpu {
class DynarmicCore;
class ElfImage;
}

namespace lcs::game {

// The player's bullets burst tyres.
void install_tyres(const lcs::cpu::ElfImage& image_game, lcs::cpu::DynarmicCore& cpu);

} // namespace lcs::game
