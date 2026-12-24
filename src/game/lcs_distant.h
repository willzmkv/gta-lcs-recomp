#pragma once

#include <cstdint>

namespace lcs::cpu {
class DynarmicCore;
class ElfImage;
} // namespace lcs::cpu

namespace lcs::game {

// world.distant_traffic and world.distant_crowds: cars and people on the city's roads and pavements beyond the ones the
// game simulates. They are only drawn: the game's own renderer draws a car or a person of its pools once more, in
// another place.
void install_distant_life(const lcs::cpu::ElfImage& image_game, lcs::cpu::DynarmicCore& cpu);

// For the test rig (lcs_distant_test.h), on the game's thread and with LCS_DIAG_DISTANT_CHECK=1: the drawn person nearest
// to a place, the one that has become real nearest to it (a CPed*, or 0), and the totals of the check since the last report.
bool nearest_distant_person(float x, float y, float out[3]);
uint64_t nearest_swapped_person(float x, float y);
void distant_check_report(const char* label);

} // namespace lcs::game
