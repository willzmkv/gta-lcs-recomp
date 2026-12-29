#pragma once

#include "game/gore_math.h"

namespace lcs::cpu {
class DynarmicCore;
class ElfImage;
}

namespace lcs::game {

// enhance.dismemberment: a head, an arm or a leg comes off.
void install_gore(const lcs::cpu::ElfImage& image_game, lcs::cpu::DynarmicCore& cpu);

// For the executions (lcs_execution.cpp); in the game's calls only.
namespace gore {
float* skeleton_of(uint64_t ped, Skeleton& s); // the world matrices, 16 floats a bone; null: none
uint8_t owner_of(uint64_t ped);                // changes when another ped takes the place
void blood(Vec at, Vec direction);
void stain(Vec at, float size);
void take_head(uint64_t ped, bool burst);      // with the bones as they are now
void write_stub(uint8_t* stub, uint64_t pre, uint64_t orig); // 0x50 bytes: pre(x0..x5), then the original
} // namespace gore

} // namespace lcs::game
