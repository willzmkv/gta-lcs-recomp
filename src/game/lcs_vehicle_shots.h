#pragma once

#include <cstdint>

namespace lcs::cpu {
class DynarmicCore;
class ElfImage;
}

namespace lcs::game {

// The player's bullets kill whoever sits in a vehicle, through its glass, and bring helicopters down.
void install_vehicle_shots(const lcs::cpu::ElfImage& image_game, lcs::cpu::DynarmicCore& cpu);
namespace vehicle_shots {
void through_glass(uint64_t vehicle, const float* from, const float* to); // the player's bullet has hit it
void frame();
void test_aim(uint64_t player, const float* eye, float& yaw, float& pitch); // LCS_DIAG_VEHICLE_SHOTS
void test_frame();
} // namespace vehicle_shots

} // namespace lcs::game
