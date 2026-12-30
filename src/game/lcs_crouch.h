#pragma once

#include "game/lcs_execution.h"

#include <cstdint>

namespace lcs::cpu {
class DynarmicCore;
class ElfImage;
}

namespace lcs::game {

// Crouching on foot: C, or L3 on the gamepad.
void install_crouch(const lcs::cpu::ElfImage& image_game, lcs::cpu::DynarmicCore& cpu);

// The crouched player's steps and rolls, into the ped's bones as they are about to be drawn.
void pose_crouch(uint64_t ped);

float crouch_camera_drop(); // metres, 0 or less: the crouched player's camera
void crouch_camera_view(uint64_t cam, bool aims); // its field of view, after the game has set its own
void fade_player_pose(); // the next pose comes in from the one shown last, in 0.16 s

bool crouch_test_shot(execution::Shot& shot); // LCS_DIAG_CROUCH's own camera

} // namespace lcs::game
