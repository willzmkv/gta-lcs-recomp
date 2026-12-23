#pragma once

namespace lcs::cpu {
class DynarmicCore;
class ElfImage;
} // namespace lcs::cpu

namespace lcs::game {

// world.distant_traffic and world.distant_crowds: cars and people on the city's roads and pavements beyond the ones the
// game simulates. They are only drawn: the game's own renderer draws a car or a person of its pools once more, in
// another place.
void install_distant_life(const lcs::cpu::ElfImage& image_game, lcs::cpu::DynarmicCore& cpu);

} // namespace lcs::game
