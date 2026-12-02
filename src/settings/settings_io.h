// lcs.ini on disk: read into RuntimeSettings and written back from it. Standard library only, so the launcher
// (LCSLauncher.exe, launcher/CMakeLists.txt) compiles this same file: the game and the launcher read and write the
// very same keys, ranges and defaults.
#pragma once

#include "settings/settings.h"

#include <filesystem>
#include <string>

namespace lcs::settings {

// Reads path into s (keys it doesn't know are left alone, values outside a key's range are clamped). False when the
// file can't be opened: s is untouched. keys_read, when given, counts the settings found.
bool read_ini(const std::filesystem::path& path, RuntimeSettings& s, int* keys_read = nullptr);

// One setting by its lcs.ini key ("display.msaa", "4"), clamped as when read; false for a key it doesn't know.
bool set_key(RuntimeSettings& s, const std::string& key, const std::string& value);

// Rewrites path: each setting in place (or appended), every other line kept as it was (the launcher's own keys,
// mods.<name>), and the keys this file no longer uses dropped: the old spellings read above as aliases and the
// Vice City Stories launcher's settings, which this game never had.
bool write_ini(const std::filesystem::path& path, const RuntimeSettings& s);

} // namespace lcs::settings
