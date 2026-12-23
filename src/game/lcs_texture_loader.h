#pragma once

namespace lcs::cpu {
class DynarmicCore;
class ElfImage;
}

namespace lcs::game {

// Gives each thread its own work area in lglTextureLoader::loadTexture (see the .cpp).
void install_texture_loader_fix(const lcs::cpu::ElfImage& image_game, lcs::cpu::DynarmicCore& cpu);

} // namespace lcs::game
