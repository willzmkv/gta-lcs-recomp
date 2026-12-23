#pragma once

namespace lcs::cpu {
class DynarmicCore;
class ElfImage;
}

namespace lcs::game {

// The police dispatcher, which the mobile game no longer plays. Once per frame, between two frames of the game.
// `playing`: a game is running, outside a cutscene; `paused`: a menu is open over it.
void tick_police_radio(const lcs::cpu::ElfImage& image_game, lcs::cpu::DynarmicCore& cpu, float dt, bool playing,
                       bool paused);

} // namespace lcs::game
