#pragma once

#include "cpu/dynarmic_core.h"
#include "cpu/elf_loader.h"

namespace lcs::game {

// Test rig: starts a story mission by itself, can jump inside its script, and reports what the script does.
//   LCS_DIAG_MISSION=n          the mission's number in main.scm (tools/scm/dismission.py n lists it)
//   LCS_DIAG_MISSION_SLOT=s     the save to load first, 0 to 8 (default 8, the autosave)
//   LCS_DIAG_MISSION_JUMP=a:b[,a:b]  when the script waits at `a` or later (and before `b`), it goes on from `b`
//                               (hexadecimal, as the listing shows them); then the next pair
//   LCS_DIAG_MISSION_VEHSLOT=v  the vehicle pool's next free slot is searched from v on
//   LCS_DIAG_MISSION_CAR=g      global variable g holds a vehicle: its handle and slot are reported
//   LCS_DIAG_MISSION_SECONDS=t  quits after t seconds of mission (default 120)
void tick_mission_test(const lcs::cpu::ElfImage& image_game, lcs::cpu::DynarmicCore& cpu, float dt);

} // namespace lcs::game
