#pragma once

#include <cstdint>

namespace lcs::cpu {
class ElfImage;
class DynarmicCore;
}

// The free camera (F6, or Trainer > Câmera): fly anywhere while the game keeps running and the player stands still.
//
// CCamera::Process runs the game's own camera as always (a cutscene only ends when its camera has played its path) and
// builds the frame's matrix; right before it derives the frustum and hands the matrix to the renderer, the free camera
// puts its own position and direction there. Culling, level of detail and streaming follow it as any other camera.
namespace lcs::game::free_camera {

void install(const lcs::cpu::ElfImage& image_game, lcs::cpu::DynarmicCore& cpu);

// The switch is on and the game is in play: the keyboard, mouse and controller fly the camera and the game gets none.
bool flying();

// Once per frame, before the game's update. Look angles in radians (left / up positive). `hold`: a menu is open.
void frame(float look_turn, float look_tilt, float dt, bool hold);

// The field of view CCamera::Process should set: the free camera's while it flies, else the game's.
float field_of_view(float game_fov);

struct Pose {
    float x = 0, y = 0, z = 0;
    float yaw = 0, pitch = 0;  // radians: yaw from +x toward +y, pitch up
};
Pose pose();

} // namespace lcs::game::free_camera
