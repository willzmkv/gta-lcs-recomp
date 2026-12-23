#include "game/lcs_volume.h"

#include "cpu/elf_loader.h"
#include "settings/settings.h"

#include <algorithm>
#include <cstdint>

namespace lcs::game {

namespace {

// The game's own setting goes from 0 to 127 and starts at 102. 100% here is that start: the mix the game was
// made with, and how it has always sounded in this port.
constexpr int kFull = 102;

uint8_t* g_sample_manager = nullptr;     // cSampleManager: SetEffectsMasterVolume / SetMusicMasterVolume write here
int32_t* g_pref_sfx = nullptr;           // CMenuManager::m_PrefsSfxVolume, which the game applies after a load
int32_t* g_pref_music = nullptr;         // CMenuManager::m_PrefsMusicVolume
constexpr size_t kEffectsVolume = 0x10;
constexpr size_t kMusicVolume = 0x11;
constexpr size_t kEffectsChanged = 0x14;

int32_t to_game(int percent) { return (std::clamp(percent, 0, 100) * kFull + 50) / 100; }

} // namespace

void install_volume_settings(const lcs::cpu::ElfImage& image_game) {
    g_sample_manager = reinterpret_cast<uint8_t*>(image_game.find_symbol("SampleManager"));
    g_pref_sfx = reinterpret_cast<int32_t*>(image_game.find_symbol("_ZN12CMenuManager16m_PrefsSfxVolumeE"));
    g_pref_music = reinterpret_cast<int32_t*>(image_game.find_symbol("_ZN12CMenuManager18m_PrefsMusicVolumeE"));
}

void sync_volume_settings() {
    if (!g_sample_manager || !g_pref_sfx || !g_pref_music) return;
    const auto& s = lcs::settings::get();
    const int32_t sfx = to_game(s.audio_sfx), music = to_game(s.audio_music);
    if (*g_pref_sfx != sfx) *g_pref_sfx = sfx;
    if (*g_pref_music != music) *g_pref_music = music;
    if (g_sample_manager[kEffectsVolume] != sfx) {
        g_sample_manager[kEffectsVolume] = static_cast<uint8_t>(sfx);
        g_sample_manager[kEffectsChanged] = 1;
    }
    if (g_sample_manager[kMusicVolume] != music) g_sample_manager[kMusicVolume] = static_cast<uint8_t>(music);
}

} // namespace lcs::game
