#pragma once

namespace lcs::cpu {
class ElfImage;
class DynarmicCore;
}

namespace lcs::game {

// iPad dynamic shadows (_SDWMAP): the game renders the shadow casters into a 1024x1024 depth
// map (CDynamicShadows::Initialise) and the world shader samples it with four Poisson taps one
// texel apart. Raises the map to LCS_SHADOW_RES (default 4096; 1024 = the game's) and keeps the
// Poisson spread at two texels of the new map, so shadow edges are sharper and less blocky.
void install_shadow_quality(const lcs::cpu::ElfImage& image_game, lcs::cpu::DynarmicCore& cpu);

// The menu's "Dynamic iPad shadows" (settings ipad_shadows) as the game's own preference
// (CMenuManager::m_PrefsDynamicShadows). Once per frame from the main loop.
void sync_dynamic_shadows_setting();

} // namespace lcs::game
