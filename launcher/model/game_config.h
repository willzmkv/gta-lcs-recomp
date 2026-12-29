// The game's settings (lcs.ini, read and written by the game's own code: src/settings/settings_io.cpp), the Mod
// Loader scanner + compatibility analyzer, and the Steam shortcuts.vdf + grid artwork installer.
#pragma once

#include "settings/settings.h"

#include <cstdint>
#include <filesystem>
#include <map>
#include <string>
#include <vector>

namespace launcher
{
    // a first install's starting point for this PC (model/hardware.cpp picks one): only the settings that weigh on
    // the GPU and the CPU, the rest stays at the game's defaults
    enum class GraphicsPreset
    {
        Custom = 0,
        Original = 1,
        Low = 2,
        Medium = 3,
        High = 4,
        Ultra = 5,
    };

    enum class ModCompat
    {
        Compatible = 0,
        Partial = 1,
        Incompatible = 2,
    };

    struct ModEntry
    {
        std::string folderName;
        std::string key; // mods.<normalized_name> in lcs.ini
        bool enabled = true;
        int priority = 50; // 1..100 in modloader/modloader.ini
        ModCompat compat = ModCompat::Compatible;
        int compatibleCount = 0;
        int unsupportedCount = 0;
        bool hasTextures = false;
        std::string summary;
        std::string detail;
    };

    struct GameConfig
    {
        // every setting of the game's menu, as the game keeps them (src/settings/settings.h)
        lcs::settings::RuntimeSettings s;

        // Mod Loader
        std::vector<ModEntry> mods;
        bool executionsMod = false; // the Ultra Violence mod is there (scanMods): not in `mods`, it has its own row
        std::map<std::string, int> modStates; // key -> 0/1 from lcs.ini (mods.<name>)
        bool hasTextureMods() const;

        bool graphicsConfigured = false; // the last lcs.ini read held settings (not a first install)
        bool loadIni(const std::filesystem::path &iniPath);
        bool saveIni(const std::filesystem::path &iniPath) const;

        void applyPreset(GraphicsPreset preset);

        // Mod Loader scanning & priority persistence
        static std::string normalizeModKey(std::string_view folderName);
        static ModEntry classifyModFolder(const std::filesystem::path &modDir);
        void scanMods(const std::filesystem::path &rootDir, const std::filesystem::path &buildDir);
        bool saveModPriorities(const std::filesystem::path &rootDir, const std::filesystem::path &buildDir) const;

        // Steam non-Steam shortcut + grid artwork registration
        static uint32_t steamAppId(const std::string &exeQuoted, const std::string &appName);
        static std::vector<uint8_t> upsertShortcutsVdf(const std::vector<uint8_t> &existingVdf, uint32_t appId,
                                                       const std::string &appName, const std::string &exeQuoted,
                                                       const std::string &startDirQuoted, const std::string &iconPath);
        static bool addToSteam(const std::filesystem::path &launcherExe, const std::filesystem::path &rootDir,
                               const std::filesystem::path &assetsDir, std::string &messageOut);
    };
}
