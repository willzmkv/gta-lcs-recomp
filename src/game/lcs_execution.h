#pragma once

#include <cstdint>

namespace lcs::cpu {
class DynarmicCore;
class ElfImage;
}

// enhance.executions: from close behind somebody who does not suspect anything, the attack button kills in
// the ways of the player's own copy of the Ultra Violence mod (modloader/, never part of the port).
namespace lcs::game::execution {

// After the free aim's hooks: it goes in front of theirs on CPlayerPed::ProcessPlayerWeapon.
void install(const lcs::cpu::ElfImage& image_game, lcs::cpu::DynarmicCore& cpu);

// Every frame, from CCamera::Process before the frame's matrix is used. True: `shot` is the camera.
struct Shot {
    float pos[3], look[3];
    float fov = 70.0f, roll = 0.0f; // degrees
};
bool frame(Shot& shot);

// The mod's files are there (read at the start of the game): without them nothing here happens.
bool installed();

// One of the two, or somebody killed like that: puts the pose into the ped's bones. False: not ours.
bool pose(uint64_t ped);
bool owns(uint64_t ped);

} // namespace lcs::game::execution
