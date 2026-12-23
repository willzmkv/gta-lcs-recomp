#pragma once

#include <cstddef>
#include <span>
#include <string>
#include <unordered_map>
#include <vector>

namespace lcs::vfs {

struct ModPackInfo {
    std::string name;
    int priority = 50;
    size_t file_count = 0;
};

// Scans modloader/<mod_name>/ and answers which mod file, if any, replaces a file of the game.
// - The launcher's switches count: mods.<name>=0 in lcs.ini leaves a mod out, and modloader/modloader.ini has the
//   priorities (priority.txt in the mod's folder otherwise, 50 without either). The higher priority wins.
// - Textures may be .pvr, .png or .dds (mod_texture.h), in the game's folder tree or loose in the mod's folder,
//   where the name alone has to match.
class ModLoader {
public:
    static ModLoader& instance();

    void scan_directory(const std::string& modloader_root = "modloader", const std::string& ini = "lcs.ini");
    // `candidates`: the names the game's file goes by (lower case, forward slashes), the preferred one first.
    bool resolve_override(std::span<const std::string> candidates, std::string& out_physical_rel) const;

    const std::vector<ModPackInfo>& mods() const { return m_mods; }
    size_t file_count() const { return m_overrides.size(); }

private:
    ModLoader() = default;

    struct Entry {
        std::string path;
        int rank = 0;  // position of the mod by priority: the higher wins
    };

    std::vector<ModPackInfo> m_mods;
    std::unordered_map<std::string, Entry> m_overrides;
    std::unordered_map<std::string, Entry> m_images;  // textures by path, by folder and name, and by name alone
};

void scan_modloader_directory();

} // namespace lcs::vfs
