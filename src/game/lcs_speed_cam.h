#pragma once

namespace lcs::cpu {
class ElfImage;
class DynarmicCore;
}

namespace lcs::game {

// High-speed vehicle camera FOV: driving fast, the follow camera widens its field of view with the
// speed along the vehicle (up to +8.8 degrees at 200 km/h); LCS keeps 70 at any speed. Applied where
// CCamera::Process calls CDraw::SetFOV, eased on the game clock. The camera itself never shakes:
// the high-speed shake is GTA SA's screen-space SpeedFX, done in the PS2 composite pass
// (lcs_ps2_effects.cpp). Setting camera.speed_fx (on by default); LCS_SPEED_CAM=0 disables both.
void install_speed_camera(const lcs::cpu::ElfImage& image_game, lcs::cpu::DynarmicCore& cpu);

} // namespace lcs::game
