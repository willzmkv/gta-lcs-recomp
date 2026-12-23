// lcs.ini on disk: read into RuntimeSettings and written back from it. Standard library only, so the launcher
// (LCSLauncher.exe, launcher/CMakeLists.txt) compiles this same file: the game and the launcher read and write the
// very same keys, ranges and defaults.
#pragma once

#include "settings/settings.h"

#include <filesystem>
#include <string>
#include <string_view>

namespace lcs::settings {

// Reads path into s (keys it doesn't know are left alone, values outside a key's range are clamped). False when the
// file can't be opened: s is untouched. keys_read, when given, counts the settings found.
bool read_ini(const std::filesystem::path& path, RuntimeSettings& s, int* keys_read = nullptr);

// One setting by its lcs.ini key ("display.msaa", "4"), clamped as when read; false for a key it doesn't know.
bool set_key(RuntimeSettings& s, const std::string& key, const std::string& value);

// pad.preset: what the triggers, free aim and its assist are set to. Whoever changes one of those four sets
// pad_preset to what they match.
inline constexpr int kPadPresetCustom = 0;
inline constexpr int kPadPresetOriginal = 1; // the PS2's layout: Cross / Square drive, Circle / R1 shoot and lock on
inline constexpr int kPadPresetModern = 2;   // R2 / L2 drive and shoot, free aim on the right stick (the default)
void apply_pad_preset(RuntimeSettings& s, int preset);
int matching_pad_preset(const RuntimeSettings& s);
// After a page with the preset and its four settings: `before` is the preset the page started with. "Custom" is only
// ever a result, so stepping on to it goes to the next preset.
void settle_pad_preset(RuntimeSettings& s, int before);

// Rewrites path: each setting in place (or appended), every other line kept as it was (the launcher's own keys,
// mods.<name>), and the keys this file no longer uses dropped: the old spellings read above as aliases and the
// Vice City Stories launcher's settings, which this game never had.
// The name of a mod's own switch in lcs.ini: "mods." + mod_key(folder name in UTF-8).
std::string mod_key(std::string_view folder);

bool write_ini(const std::filesystem::path& path, const RuntimeSettings& s);

} // namespace lcs::settings
