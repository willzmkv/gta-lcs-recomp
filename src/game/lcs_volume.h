#pragma once

namespace lcs::cpu {
class ElfImage;
}

namespace lcs::game {

// The menu's music and effects volumes (settings audio_music, audio_sfx) as the game's own mixer volumes.
// The master volume is applied to the finished mix (audio_system.cpp).
void install_volume_settings(const lcs::cpu::ElfImage& image_game);
void sync_volume_settings();

} // namespace lcs::game
