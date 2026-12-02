// The game's keyboard and mouse bindings (gtalcs/controls.ini, the [Keybinds] section src/input/pc_controls.cpp reads
// and writes): the rows of the game menu's keyboard pages, read and changed in place, every other line kept.
#pragma once

#include <filesystem>
#include <map>
#include <string>
#include <vector>

namespace launcher::controls
{
    struct Bind
    {
        const char *key;  // its name in [Keybinds]
        int defaultVk;    // KeybindSet's default (src/input/pc_controls.h)
        const char *pt, *en;
    };

    // the game menu's two keyboard sections, in its order (src/ui/global_menu.cpp, CONTROLE)
    const std::vector<Bind> &onFoot();
    const std::vector<Bind> &inVehicle();

    struct Profile
    {
        std::map<std::string, int> vk; // key -> virtual key (0: none)
        bool loaded = false;

        int get(const Bind &b) const;
        void set(const Bind &b, int code) { vk[b.key] = code; }
        void reset(); // every row back to the game's default
        bool load(const std::filesystem::path &path);
        bool save(const std::filesystem::path &path) const;
    };

    // a key's name as the game menu shows it ("ESPAÇO", "LMB", "SETA CIMA"...)
    std::string keyName(int vk, bool pt);
}
