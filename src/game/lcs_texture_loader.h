#pragma once

namespace lcs::cpu {
class DynarmicCore;
class ElfImage;
}

namespace lcs::game {

// Gives each thread its own work area in lglTextureLoader::loadTexture (see the .cpp).
void install_texture_loader_fix(const lcs::cpu::ElfImage& image_game, lcs::cpu::DynarmicCore& cpu);

// Lets the wait of an island change, a teleport or a load run at full speed (see the .cpp). LCS_STREAM_WAIT_FAST=0: off.
void install_streamer_wait_fix(const lcs::cpu::ElfImage& image_game, lcs::cpu::DynarmicCore& cpu);

} // namespace lcs::game
