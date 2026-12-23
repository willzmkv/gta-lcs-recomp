// Dual-source "Frankenstein" validator for GTA: Liberty City Stories (PC):
//   1. Android Source: .apk (.apks / .apkm / .xapk / .obb / .zip) OR the files tools/extract_assets.py copied from it.
//   2. iPad Source: GTALcs.ipa (ZIP with Payload/GTALcs.app/WorldPs.glsl) OR the extracted assets/ipad/.
// Only a quick look: extract_assets.py checks the contents and the version when it copies them.
#pragma once

#include <filesystem>
#include <string>
#include <vector>

namespace launcher
{
    enum class SourceKind
    {
        Unknown = 0,
        Android = 1,
        Ipad = 2,
    };

    struct AndroidSourceResult
    {
        bool ok = false;
        bool extracted = false;    // everything is in gtalcs/gamefiles (which version it is: tools/doctor.py says)
        std::string code;          // ok, not_found, missing_wad, not_android
        std::string message;
        std::filesystem::path libGamePath;
        std::filesystem::path dataMainPath;
        std::filesystem::path dataMusicPath;
        std::filesystem::path archivePath;
    };

    struct IpadSourceResult
    {
        bool ok = false;
        bool extracted = false; // assets/ipad is complete
        std::string code; // ok, not_found, not_ipa, missing_assets
        std::string message;
        std::filesystem::path ipaPath;
    };

    struct GameFilesCheck
    {
        AndroidSourceResult android;
        IpadSourceResult ipad;

        bool ready() const { return android.ok && ipad.ok; }
    };

    // Validates a single file (either .apk, .obb, .zip, .so, .wad) or checks the extracted gtalcs/ folder.
    AndroidSourceResult checkAndroidSource(const std::filesystem::path &root, const std::filesystem::path &picked = {}, bool pt = true);

    // Validates an iPad .ipa file or the extracted assets/ipad/ folder.
    IpadSourceResult checkIpadSource(const std::filesystem::path &root, const std::filesystem::path &picked = {}, bool pt = true);

    // Inspects a file dropped onto the launcher window to route it to the Android or iPad slot automatically.
    SourceKind classifyDroppedFile(const std::filesystem::path &path);

    // Searches common folders (root, Downloads, Desktop, Documents) for candidate .apk/.obb and .ipa files.
    std::vector<std::filesystem::path> androidCandidates(const std::filesystem::path &root);
    std::vector<std::filesystem::path> ipadCandidates(const std::filesystem::path &root);
}
