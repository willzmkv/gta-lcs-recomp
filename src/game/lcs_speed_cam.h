#pragma once

namespace lcs::cpu {
class ElfImage;
class DynarmicCore;
}

namespace lcs::game {

// High-speed vehicle camera, as in GTA SA and VCS: driving fast the follow camera widens its field
// of view and starts to shake slightly, both growing with the speed along the vehicle. LCS has
// neither (CCamera::CamShake only runs for explosions, helicopters and the sniper). Applied where
// CCamera::Process calls CDraw::SetFOV: after the game's own shake and just before the camera
// matrix is copied to the render node. The noise and the smoothing run on the game clock, so the
// effect is the same at any frame rate and stops while paused. No controller rumble.
// Setting camera.speed_fx (on by default); LCS_SPEED_CAM=0 / 1 overrides it.
void install_speed_camera(const lcs::cpu::ElfImage& image_game, lcs::cpu::DynarmicCore& cpu);

} // namespace lcs::game
