#pragma once

#include "cpu/dynarmic_core.h"
#include "cpu/elf_loader.h"

#include <functional>

namespace lcs::game {

// Test rig (LCS_DIAG_CAMERA with LCS_DIAG_CRUISE): logs the camera on foot every frame ([Cam]: place, direction, FOV,
// near plane, distance from Toni).
//   LCS_DIAG_CAMERA="x,y,z,heading"  where Toni stands
//   LCS_DIAG_CAMERA_DO=turn          the mouse turns once around him, then he walks 2 s (walls)
//   LCS_DIAG_CAMERA_DO=aim           a pistol: aims, turns while aiming, lets go, twice
//   LCS_DIAG_CAMERA_CAR=1            the same in a Kuruma
//   LCS_DIAG_CAMERA_FPS=n            frame limit (default 60)
//   LCS_DIAG_CAMERA_SHOTS=n          a picture every n frames (scratch/cam_NNN.bmp)
// Returns true when finished.
bool tick_camera_test(const lcs::cpu::ElfImage& image_game, lcs::cpu::DynarmicCore& cpu, int frame,
                      const std::function<void(int, bool)>& hold_key, const std::function<void(const char*)>& shot);

} // namespace lcs::game
