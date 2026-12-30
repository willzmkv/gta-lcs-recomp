#pragma once

#include "game/lcs_gore.h"

#include <cstdint>

namespace lcs::cpu {
class DynarmicCore;
class ElfImage;
}

namespace lcs::game {

// Walking in every direction while free aiming, and the health of whoever is aimed at (lcs_aim_walk.cpp).
void install_aim_walk(const lcs::cpu::ElfImage& image_game, lcs::cpu::DynarmicCore& cpu);
namespace aim_walk {
void frame(uint64_t ped, bool aiming); // before CPlayerPed::ProcessControl: what the stick asks for
bool walking();                        // the player's legs are not to be held still
void move(uint64_t ped);               // before CPed::UpdatePosition: the way they go
void turn_chest(float* bones, const gore::Skeleton& skeleton, float heading, const float* place); // as they are about to be drawn
void test_target(uint64_t pool, uint64_t player, uint64_t aimed, float x, float y, float z, float to_x, float to_y, float& pitch); // LCS_DIAG_AIM_HEALTH
} // namespace aim_walk

} // namespace lcs::game
