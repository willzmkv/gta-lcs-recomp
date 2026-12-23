#include "mod_loader.h"
#include "mod_texture.h"
#include "settings/settings_io.h"

#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <map>

namespace lcs::vfs {

namespace {

std::string normalize_vfs_key(const std::string& path) {
    std::string out;
    out.reserve(path.size());
    for (unsigned char c : path) {
        if (c == '\\') {
            out.push_back('/');
        } else {
            out.push_back(static_cast<char>(std::tolower(c)));
        }
    }
    while (out.rfind("./", 0) == 0) out.erase(0, 2);
    while (!out.empty() && out.front() == '/') out.erase(out.begin());
    if (out.rfind("assets/", 0) == 0) out.erase(0, 7);
    return out;
}

// What a texture is asked for as: ".pvr" (world, vehicles, people), ".png" (menus, HUD) or nothing.
std::string wanted_image(const std::string& key) {
    if (key.rfind("textures_", 0) != 0) return {};
    if (key.ends_with(".png")) return ".png";
    return (key.ends_with(".pvr") || key.ends_with(".etc") || key.ends_with(".ktx")) ? ".pvr" : "";
}

std::string without_extension(const std::string& key) {
    const size_t dot = key.rfind('.');
    return dot == std::string::npos || key.find('/', dot) != std::string::npos ? key : key.substr(0, dot);
}

// The same texture has one folder per platform and quality (textures_pvr, textures_etc_lod...): one name for all.
std::string any_quality(const std::string& stem) {
    const size_t slash = stem.find('/');
    if (stem.rfind("textures_", 0) != 0 || slash == std::string::npos) return {};
    return (stem.rfind("textures_shared", 0) == 0 ? "shared" : "world") + stem.substr(slash);
}

std::string base_name(const std::string& stem) {
    return stem.substr(stem.rfind('/') + 1);  // npos + 1 is 0
}

std::string lower(std::string s) {
    for (char& c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return s;
}

std::string utf8(const std::filesystem::path& p) {
    const auto u = p.u8string();
    return std::string(u.begin(), u.end());
}

// The launcher's list: "name=value" lines, of the section whose name has `section` in it when one is given.
std::map<std::string, int> read_numbers(const std::filesystem::path& file, const std::string& section) {
    std::map<std::string, int> out;
    std::ifstream in(file);
    std::string line, current;
    while (std::getline(in, line)) {
        while (!line.empty() && std::isspace(static_cast<unsigned char>(line.back()))) line.pop_back();
        if (line.empty() || line[0] == '#' || line[0] == ';') continue;
        if (line.front() == '[') { current = lower(line); continue; }
        const size_t eq = line.find('=');
        if (eq == std::string::npos || (!section.empty() && current.find(section) == std::string::npos)) continue;
        std::string name = lower(line.substr(0, eq));
        while (!name.empty() && std::isspace(static_cast<unsigned char>(name.back()))) name.pop_back();
        char* end = nullptr;
        const long v = std::strtol(line.c_str() + eq + 1, &end, 10);
        if (end != line.c_str() + eq + 1) out[name] = static_cast<int>(v);
    }
    return out;
}

int read_mod_priority(const std::filesystem::path& mod_dir) {
    std::filesystem::path prio_file = mod_dir / "priority.txt";
    std::ifstream in(prio_file);
    if (!in.is_open()) return 50;
    int val = 50;
    if (in >> val) return val;
    return 50;
}

} // namespace

ModLoader& ModLoader::instance() {
    static ModLoader s_instance;
    return s_instance;
}

void ModLoader::scan_directory(const std::string& modloader_root, const std::string& ini) {
    m_mods.clear();
    m_overrides.clear();
    m_images.clear();

    std::error_code ec;
    std::filesystem::path root(modloader_root);
    if (!std::filesystem::exists(root, ec) || !std::filesystem::is_directory(root, ec)) {
        return;
    }

    struct DiscoveredMod {
        ModPackInfo info;
        std::filesystem::path dir;
    };
    std::vector<DiscoveredMod> discovered;
    const std::map<std::string, int> switches = read_numbers(ini, "");
    const std::map<std::string, int> priorities = read_numbers(root / "modloader.ini", "priority");

    for (const auto& entry : std::filesystem::directory_iterator(root, ec)) {
        if (!entry.is_directory(ec)) continue;
        const std::string name = utf8(entry.path().filename());
        if (name.empty() || name.front() == '.') continue; // Allow disabling mods with a leading dot
        if (const auto it = switches.find("mods." + lcs::settings::mod_key(name)); it != switches.end() && it->second == 0) {
            std::cout << "[ModLoader] " << name << " is switched off in the launcher.\n";
            continue;
        }
        DiscoveredMod dm;
        dm.info.name = name;
        const auto set = priorities.find(lower(name));
        dm.info.priority = set != priorities.end() ? set->second : read_mod_priority(entry.path());
        dm.dir = entry.path();
        discovered.push_back(std::move(dm));
    }

    // Lower priority scanned first so higher priority (and later alphabetical names) win on insert_or_assign.
    std::sort(discovered.begin(), discovered.end(), [](const DiscoveredMod& a, const DiscoveredMod& b) {
        if (a.info.priority != b.info.priority) return a.info.priority < b.info.priority;
        return a.info.name < b.info.name;
    });

    std::vector<std::string> convertible;
    int rank = 0;
    for (auto& dm : discovered) {
        ++rank;
        size_t count = 0;
        for (const auto& file_it : std::filesystem::recursive_directory_iterator(dm.dir, ec)) {
            if (!file_it.is_regular_file(ec)) continue;
            if (file_it.path().filename() == "priority.txt" && file_it.path().parent_path() == dm.dir) continue;

            std::string rel, phys;
            try {
                rel = std::filesystem::relative(file_it.path(), dm.dir, ec).generic_string();
                phys = file_it.path().generic_string();
            } catch (const std::exception&) {  // a name that this Windows language cannot write
                std::cerr << "[ModLoader] " << utf8(file_it.path()) << " ignored: use only plain letters in its name.\n";
                continue;
            }
            if (ec || rel.empty()) continue;

            std::string key = normalize_vfs_key(rel);
            if (const bool pvr = key.ends_with(".pvr"); pvr || key.ends_with(".png") || key.ends_with(".dds")) {
                if (!pvr) convertible.push_back(phys);
                const std::string stem = without_extension(key);
                m_images.insert_or_assign("path:" + stem, Entry{phys, rank});
                if (const std::string any = any_quality(stem); !any.empty()) m_images.insert_or_assign("any:" + any, Entry{phys, rank});
                else m_images.insert_or_assign("name:" + base_name(stem), Entry{phys, rank});
            }
            m_overrides.insert_or_assign(std::move(key), Entry{std::move(phys), rank});
            count++;
        }
        dm.info.file_count = count;
        m_mods.push_back(dm.info);
    }
    clean_texture_cache(convertible);

    if (!m_mods.empty()) {
        std::cout << "[ModLoader] Indexed " << m_mods.size() << " mod folder(s), "
                  << m_overrides.size() << " override file(s).\n";
        for (size_t i = m_mods.size(); i > 0; --i) {
            const auto& m = m_mods[i - 1];
            std::cout << "  - [Priority " << m.priority << "] " << m.name
                      << " (" << m.file_count << " file(s))\n";
        }
    }
}

bool ModLoader::resolve_override(std::span<const std::string> candidates, std::string& out_physical_rel) const {
    if (m_overrides.empty() || candidates.empty()) return false;
    // The mod with the higher priority first; within one mod, the closer match first.
    struct Match {
        const Entry* entry;
        int closeness;
        bool exact;
    };
    std::vector<Match> found;
    int closeness = 0;
    const auto look = [&](const std::unordered_map<std::string, Entry>& map, const std::string& key, bool exact) {
        --closeness;
        if (const auto it = map.find(key); it != map.end()) found.push_back({&it->second, closeness, exact});
    };
    for (const std::string& c : candidates) look(m_overrides, c, true);
    const std::string image = wanted_image(candidates.front());
    if (!image.empty() && !m_images.empty()) {
        for (const std::string& c : candidates) look(m_images, "path:" + without_extension(c), false);
        const std::string stem = without_extension(candidates.front());
        look(m_images, "any:" + any_quality(stem), false);
        look(m_images, "name:" + base_name(stem), false);
    }
    std::sort(found.begin(), found.end(), [](const Match& a, const Match& b) {
        return a.entry->rank != b.entry->rank ? a.entry->rank > b.entry->rank : a.closeness > b.closeness;
    });
    for (const Match& m : found) {
        const std::string extension = lower(std::filesystem::path(m.entry->path).extension().string());
        if (m.exact || extension == image) {
            out_physical_rel = m.entry->path;
            return true;
        }
        if (extension == ".pvr") continue;  // cannot stand in for a PNG
        if (std::string copy = converted_texture(m.entry->path, image); !copy.empty()) {
            out_physical_rel = std::move(copy);
            return true;
        }
    }
    return false;
}

void scan_modloader_directory() {
    ModLoader::instance().scan_directory("modloader");
}

} // namespace lcs::vfs
