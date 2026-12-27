#pragma once

#include "cpu/dynarmic_core.h"
#include "cpu/elf_loader.h"

namespace lcs::game {

// Test rig (part of LCS_DIAG_DRIVE): what happens to the car the player leaves, and to its exhaust smoke.
//   LCS_DIAG_LEFT_CAR=metres     idles, gets out, then moves the player away up to that distance:
//                                north if positive (the car is behind the camera), south if negative (in view)
//   LCS_DIAG_LEFT_CAR_BACK=1     stays there instead, and gets in again
//   LCS_DIAG_LEFT_CAR_PAUSE=1    first pauses the game for 3 s as the menu does (with LCS_DIAG_AUDIO_LEVEL=1: what is heard)
// Logs one exhaust particle at a time ([Smoke]: age, distance from where it appeared, size, alpha) and the car once
// a second ([LeftCar]). Returns true when finished.
bool tick_left_car_test(const lcs::cpu::ElfImage& image_game, lcs::cpu::DynarmicCore& cpu, uint64_t veh, uint32_t game_ms);

} // namespace lcs::game
