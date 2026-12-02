#pragma once

#include <string>

namespace lcs::cpu {
class ElfImage;
class DynarmicCore;
} // namespace lcs::cpu

namespace lcs::game::save_thumbs {

// A picture for each save's card in the pause menu, as GTA VI shows a scene of the mission: a frame
// of one of the last mission's cinematic scenes - its cutscenes, or the scripted scenes with the cinema
// bars of missions without cutscenes (Vincenzo's), never the free gameplay. While a scene plays and
// a character stands in the shot (no fade, past its first 1.5 s), the finished frame is taken every
// 1-3 s, before the port draws its own overlays (subtitles); dark or washed-out frames are dropped
// and the letterbox bars cut off. Every kept frame of a mission has the same chance to be its
// picture (reservoir sampling); a new mission starts a new draw. Saving a slot writes the picture
// to thumbs/slot_<n>.bmp, read back by the menu. LCS_SAVE_THUMBS=0 turns it off.
void install(const lcs::cpu::ElfImage& image_game, lcs::cpu::DynarmicCore& cpu);

// Once per frame from the main loop.
void tick(float dt, bool in_cutscene, bool in_mission, bool menu_open);

// The save in `slot` was just written: store its picture.
void commit(int slot);

// thumbs/slot_<n>.bmp in the working directory.
std::string path_for_slot(int slot);

} // namespace lcs::game::save_thumbs
