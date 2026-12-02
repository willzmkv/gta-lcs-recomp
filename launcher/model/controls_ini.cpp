#include "controls_ini.h"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <set>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

namespace fs = std::filesystem;

namespace launcher::controls
{
    namespace
    {
        std::string trim(std::string s)
        {
            while (!s.empty() && (s.back() == '\r' || s.back() == ' ' || s.back() == '\t'))
                s.pop_back();
            size_t i = 0;
            while (i < s.size() && (s[i] == ' ' || s[i] == '\t'))
                ++i;
            return s.substr(i);
        }

        const std::vector<Bind> &allBinds()
        {
            static std::vector<Bind> k = [] {
                std::vector<Bind> all = onFoot();
                for (const Bind &b : inVehicle())
                    all.push_back(b);
                return all;
            }();
            return k;
        }
    }

    const std::vector<Bind> &onFoot()
    {
        static const std::vector<Bind> k = {
            {"MoveForward", 'W', "Andar para frente", "Move forward"},
            {"MoveBackward", 'S', "Andar para trás", "Move backward"},
            {"MoveLeft", 'A', "Esquerda", "Left"},
            {"MoveRight", 'D', "Direita", "Right"},
            {"Sprint", 16, "Correr", "Sprint"},
            {"Walk", 164, "Andar devagar", "Walk"},
            {"Jump", 32, "Pular (freio de mão no veículo)", "Jump (handbrake in a vehicle)"},
            {"EnterVehicle", 'F', "Entrar / sair do veículo", "Enter / exit vehicle"},
            {"Fire", 1, "Atirar", "Fire"},
            {"Aim", 2, "Mirar", "Aim"},
            {"PrevWeapon", 'Q', "Arma anterior", "Previous weapon"},
            {"NextWeapon", 'E', "Próxima arma", "Next weapon"},
            {"LookBehind", 4, "Olhar para trás", "Look behind"},
            {"CameraMode", 'V', "Trocar câmera", "Change camera"},
            {"Map", 'M', "Mapa", "Map"},
        };
        return k;
    }

    const std::vector<Bind> &inVehicle()
    {
        static const std::vector<Bind> k = {
            {"LookLeft", 'Q', "Olhar para a esquerda", "Look left"},
            {"LookRight", 'E', "Olhar para a direita", "Look right"},
            {"Horn", 'H', "Buzina / sub-missão", "Horn / sub-mission"},
            {"RadioNext", 'R', "Próxima estação de rádio", "Next radio station"},
            {"LeanForward", 38, "Inclinar para frente (moto)", "Lean forward (bike)"},
            {"LeanBack", 40, "Empinar (moto)", "Wheelie (bike)"},
            {"SubMission", 9, "Sub-missão", "Sub-mission"},
        };
        return k;
    }

    int Profile::get(const Bind &b) const
    {
        const auto it = vk.find(b.key);
        return it == vk.end() ? b.defaultVk : it->second;
    }

    void Profile::reset()
    {
        for (const Bind &b : allBinds())
            vk[b.key] = b.defaultVk;
    }

    bool Profile::load(const fs::path &path)
    {
        vk.clear();
        loaded = false;
        std::ifstream in(path);
        if (!in)
            return false;
        std::string section;
        for (std::string line; std::getline(in, line);)
        {
            if (const size_t hash = line.find('#'); hash != std::string::npos)
                line.resize(hash);
            line = trim(line);
            if (line.empty())
                continue;
            if (line.front() == '[' && line.back() == ']')
            {
                section = line.substr(1, line.size() - 2);
                continue;
            }
            const size_t eq = line.find('=');
            if (section != "Keybinds" || eq == std::string::npos)
                continue;
            const std::string key = trim(line.substr(0, eq)), value = trim(line.substr(eq + 1));
            char *end = nullptr;
            const long n = std::strtol(value.c_str(), &end, 10);
            if (end != value.c_str() && n >= 0 && n < 256)
                vk[key] = int(n);
        }
        loaded = true;
        return true;
    }

    bool Profile::save(const fs::path &path) const
    {
        // the [Keybinds] lines this launcher shows, in place; a missing one goes at the section's end
        std::vector<std::string> lines;
        std::set<std::string> written;
        int keybindsEnd = -1;
        {
            std::ifstream in(path);
            std::string section;
            for (std::string raw; std::getline(in, raw);)
            {
                if (!raw.empty() && raw.back() == '\r')
                    raw.pop_back();
                const std::string t = trim(raw);
                if (!t.empty() && t.front() == '[' && t.back() == ']')
                {
                    if (section == "Keybinds")
                        keybindsEnd = int(lines.size());
                    section = t.substr(1, t.size() - 2);
                }
                else if (section == "Keybinds" && t.find('=') != std::string::npos && t[0] != '#')
                {
                    const std::string key = trim(t.substr(0, t.find('=')));
                    if (const auto it = vk.find(key); it != vk.end())
                    {
                        lines.push_back(key + "=" + std::to_string(it->second));
                        written.insert(key);
                        continue;
                    }
                }
                lines.push_back(raw);
            }
            if (section == "Keybinds")
                keybindsEnd = int(lines.size());
        }
        std::vector<std::string> missing;
        for (const auto &[key, code] : vk)
            if (!written.count(key))
                missing.push_back(key + "=" + std::to_string(code));
        if (!missing.empty())
        {
            if (keybindsEnd < 0)
            {
                if (!lines.empty() && !lines.back().empty())
                    lines.push_back("");
                lines.push_back("[Keybinds]");
                keybindsEnd = int(lines.size());
            }
            lines.insert(lines.begin() + keybindsEnd, missing.begin(), missing.end());
        }
        std::error_code ec;
        if (path.has_parent_path())
            fs::create_directories(path.parent_path(), ec);
        std::ofstream out(path, std::ios::trunc | std::ios::binary);
        if (!out)
            return false;
        for (const std::string &l : lines)
            out << l << "\n";
        return bool(out);
    }

    std::string keyName(int vk, bool pt)
    {
        switch (vk)
        {
        case 0: return "—";
        case 1: return pt ? "BOTÃO ESQ." : "LMB";
        case 2: return pt ? "BOTÃO DIR." : "RMB";
        case 4: return pt ? "BOTÃO DO MEIO" : "MMB";
        case 5: return "MOUSE 4";
        case 6: return "MOUSE 5";
        case 8: return "BACKSPACE";
        case 9: return "TAB";
        case 13: return "ENTER";
        case 16: return "SHIFT";
        case 17: return "CTRL";
        case 18: return "ALT";
        case 20: return "CAPS LOCK";
        case 27: return "ESC";
        case 32: return pt ? "ESPAÇO" : "SPACE";
        case 33: return "PAGE UP";
        case 34: return "PAGE DOWN";
        case 35: return "END";
        case 36: return "HOME";
        case 37: return pt ? "SETA ESQ." : "LEFT ARROW";
        case 38: return pt ? "SETA CIMA" : "UP ARROW";
        case 39: return pt ? "SETA DIR." : "RIGHT ARROW";
        case 40: return pt ? "SETA BAIXO" : "DOWN ARROW";
        case 45: return "INSERT";
        case 46: return "DELETE";
        case 160: return pt ? "SHIFT ESQ." : "LEFT SHIFT";
        case 161: return pt ? "SHIFT DIR." : "RIGHT SHIFT";
        case 162: return pt ? "CTRL ESQ." : "LEFT CTRL";
        case 163: return pt ? "CTRL DIR." : "RIGHT CTRL";
        case 164: return pt ? "ALT ESQ." : "LEFT ALT";
        case 165: return "ALT GR";
        default: break;
        }
        if ((vk >= 'A' && vk <= 'Z') || (vk >= '0' && vk <= '9'))
            return std::string(1, char(vk));
        if (vk >= 0x60 && vk <= 0x69)
            return "NUM " + std::to_string(vk - 0x60);
        if (vk >= 0x70 && vk <= 0x87)
            return "F" + std::to_string(vk - 0x6f);
        char buf[64] = {};
#ifdef _WIN32
        const UINT sc = MapVirtualKeyA(UINT(vk), 0 /* MAPVK_VK_TO_VSC */);
        if (sc && GetKeyNameTextA(LONG(sc << 16), buf, sizeof(buf)) > 0)
            return buf;
#endif
        std::snprintf(buf, sizeof(buf), "VK %d", vk);
        return buf;
    }
}
