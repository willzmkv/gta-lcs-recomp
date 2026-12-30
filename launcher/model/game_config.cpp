#include "game_config.h"

#include "settings/settings_io.h"

#include "os.h"
#include "system.h"

#ifdef _WIN32
#include <windows.h>
#endif

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <set>
#include <sstream>

namespace fs = std::filesystem;

namespace launcher
{
    namespace
    {
        std::string trim(std::string s)
        {
            while (!s.empty() && (s.back() == '\r' || s.back() == '\n' || s.back() == ' ' || s.back() == '\t'))
                s.pop_back();
            size_t i = 0;
            while (i < s.size() && (s[i] == ' ' || s[i] == '\t'))
                ++i;
            return s.substr(i);
        }

        std::string toLowerAscii(std::string_view s)
        {
            std::string out;
            out.reserve(s.size());
            for (unsigned char c : s)
                out.push_back(char(std::tolower(c)));
            return out;
        }

        bool iequals(std::string_view a, std::string_view b)
        {
            if (a.size() != b.size())
                return false;
            for (size_t i = 0; i < a.size(); ++i)
                if (std::tolower(static_cast<unsigned char>(a[i])) != std::tolower(static_cast<unsigned char>(b[i])))
                    return false;
            return true;
        }

        int parseInt(const std::string &s, int fallback)
        {
            if (s.empty())
                return fallback;
            char *end = nullptr;
            const long v = std::strtol(s.c_str(), &end, 10);
            return (end && end != s.c_str()) ? int(v) : fallback;
        }
    }

    std::string GameConfig::normalizeModKey(std::string_view folderName)
    {
        return lcs::settings::mod_key(folderName);
    }

    namespace
    {
        // the game takes the window mode, V-Sync, the frame limit and the colour calibration from gtalcs/lcs.conf when
        // it starts (main.cpp, after lcs.ini; its menu writes both): read from there, and written back there when
        // they change. Only an existing lcs.conf, and only the lines that differ, are touched.
        fs::path confPath(const fs::path &iniPath) { return iniPath.parent_path() / "gtalcs" / "lcs.conf"; }
        // and the mouse's three from its controls profile, the same way
        fs::path controlsPath(const fs::path &iniPath) { return iniPath.parent_path() / "gtalcs" / "controls.ini"; }

        std::vector<std::pair<std::string, std::string>> confValues(const lcs::settings::RuntimeSettings &s)
        {
            return {{"fullscreen", s.display_window == 0 ? "on" : "off"},
                    {"vsync", s.display_vsync ? "on" : "off"},
                    {"max_fps", std::to_string(s.display_fps)},
                    {"brightness", std::to_string(s.brightness)},
                    {"contrast", std::to_string(s.contrast)},
                    {"saturation", std::to_string(s.saturation)}};
        }

        std::vector<std::pair<std::string, std::string>> controlsValues(const lcs::settings::RuntimeSettings &s)
        {
            std::ostringstream sensitivity;
            sensitivity << float(s.mouse_sensitivity) / 100.0f; // written as src/input/pc_controls.cpp writes it
            return {{"FreeAim", s.mouse_free_aim ? "1" : "0"},
                    {"MouseSensitivity", sensitivity.str()},
                    {"InvertY", s.mouse_invert_y ? "1" : "0"}};
        }

        void readConf(const fs::path &path, lcs::settings::RuntimeSettings &s)
        {
            std::ifstream in(path);
            for (std::string line; std::getline(in, line);)
            {
                if (const size_t hash = line.find('#'); hash != std::string::npos)
                    line.resize(hash);
                const size_t eq = line.find('=');
                if (eq == std::string::npos)
                    continue;
                const std::string key = trim(line.substr(0, eq)), value = trim(line.substr(eq + 1));
                const bool on = value == "on" || value == "1" || value == "true";
                if (key == "fullscreen") s.display_window = on ? 0 : 1;
                else if (key == "vsync") s.display_vsync = on ? 1 : 0;
                else if (key == "max_fps") lcs::settings::set_key(s, "display.fps", value);
                else if (key == "brightness") lcs::settings::set_key(s, "graphics.brightness", value);
                else if (key == "contrast") lcs::settings::set_key(s, "graphics.contrast", value);
                else if (key == "saturation") lcs::settings::set_key(s, "graphics.saturation", value);
                else if (key == "FreeAim") s.mouse_free_aim = on ? 1 : 0;
                else if (key == "InvertY") s.mouse_invert_y = on ? 1 : 0;
                else if (key == "MouseSensitivity" && std::atof(value.c_str()) > 0)
                    s.mouse_sensitivity = std::clamp(int(std::lround(std::atof(value.c_str()) * 100)), 10, 400);
            }
        }

        // addMissing: a key the file lacks goes at its end (not in the controls profile, which has sections)
        bool syncConf(const fs::path &path, const std::vector<std::pair<std::string, std::string>> &want, bool addMissing)
        {
            std::error_code ec;
            if (!fs::is_regular_file(path, ec))
                return true;
            std::vector<std::string> lines;
            std::set<std::string> seen;
            bool changed = false;
            {
                std::ifstream in(path);
                for (std::string raw; std::getline(in, raw);)
                {
                    if (!raw.empty() && raw.back() == '\r')
                        raw.pop_back();
                    std::string code = raw, comment;
                    if (const size_t hash = raw.find('#'); hash != std::string::npos)
                    {
                        code = raw.substr(0, hash);
                        comment = raw.substr(hash);
                    }
                    const size_t eq = code.find('=');
                    if (eq != std::string::npos)
                    {
                        const std::string key = trim(code.substr(0, eq)), value = trim(code.substr(eq + 1));
                        for (const auto &[k, v] : want)
                            if (key == k)
                            {
                                seen.insert(k);
                                if (value != v)
                                {
                                    raw = k + "=" + v + (comment.empty() ? "" : " " + comment);
                                    changed = true;
                                }
                            }
                    }
                    lines.push_back(raw);
                }
            }
            for (const auto &[k, v] : want)
                if (addMissing && !seen.count(k))
                {
                    lines.push_back(k + "=" + v);
                    changed = true;
                }
            if (!changed)
                return true;
            std::ofstream out(path, std::ios::trunc | std::ios::binary);
            if (!out)
                return false;
            for (const std::string &l : lines)
                out << l << "\n";
            return bool(out);
        }
    }

    bool GameConfig::loadIni(const fs::path &iniPath)
    {
        int keysRead = 0;
        if (!lcs::settings::read_ini(iniPath, s, &keysRead))
        {
            graphicsConfigured = false;
            readConf(confPath(iniPath), s);
            readConf(controlsPath(iniPath), s);
            return false;
        }
        graphicsConfigured = keysRead > 0;
        readConf(confPath(iniPath), s);
        readConf(controlsPath(iniPath), s);
        // the mods' own switches (mods.<name>), beside the game's mods.enabled
        std::ifstream in(iniPath);
        std::string line;
        while (std::getline(in, line))
        {
            line = trim(line);
            const size_t eq = line.find('=');
            if (line.empty() || line[0] == '#' || line[0] == ';' || eq == std::string::npos)
                continue;
            const std::string key = trim(line.substr(0, eq));
            if (key.rfind("mods.", 0) == 0 && key != "mods.enabled")
                modStates[key] = parseInt(trim(line.substr(eq + 1)), 1) ? 1 : 0;
        }
        for (ModEntry &m : mods)
            if (auto it = modStates.find(m.key); it != modStates.end())
                m.enabled = it->second != 0;
        return true;
    }

    bool GameConfig::saveIni(const fs::path &iniPath) const
    {
        std::error_code ec;
        if (iniPath.has_parent_path())
            fs::create_directories(iniPath.parent_path(), ec);
        if (!lcs::settings::write_ini(iniPath, s))
            return false;
        syncConf(confPath(iniPath), confValues(s), true);
        syncConf(controlsPath(iniPath), controlsValues(s), false);

        // then each mod's switch, in place or appended
        std::map<std::string, std::string> modKeys;
        for (const auto &[k, v] : modStates)
            modKeys[k] = v ? "1" : "0";
        for (const ModEntry &m : mods)
            modKeys[m.key] = m.enabled ? "1" : "0";
        if (modKeys.empty())
            return true;
        std::vector<std::string> lines;
        std::set<std::string> written;
        {
            std::ifstream in(iniPath);
            std::string raw;
            while (std::getline(in, raw))
            {
                if (!raw.empty() && raw.back() == '\r')
                    raw.pop_back();
                const std::string t = trim(raw);
                const size_t eq = t.find('=');
                if (!t.empty() && t[0] != '#' && t[0] != ';' && eq != std::string::npos)
                {
                    const std::string key = trim(t.substr(0, eq));
                    if (auto it = modKeys.find(key); it != modKeys.end())
                    {
                        lines.push_back(key + "=" + it->second);
                        written.insert(key);
                        continue;
                    }
                }
                lines.push_back(raw);
            }
        }
        for (const auto &[k, v] : modKeys)
            if (!written.count(k))
                lines.push_back(k + "=" + v);
        std::ofstream out(iniPath, std::ios::trunc | std::ios::binary);
        if (!out)
            return false;
        for (const std::string &l : lines)
            out << l << "\n";
        return bool(out);
    }

    void GameConfig::applyPreset(GraphicsPreset preset)
    {
        // what weighs on the PC: anti-aliasing, the texture filter, the dynamic shadows, how much of the city is HD and how far it is
        // drawn, the population's reach and the streaming memory. Medium is the game's own defaults.
        struct Tier
        {
            int msaa, aniso, shadows, hdRadius, view, detail, population, memory;
        };
        static constexpr Tier kTiers[] = {
            {1, 4, 0, 0, 0, 0, 0, 64},           // Original: the mobile game's reach
            {1, 8, 1, 1, 25, 25, 25, 128},       // Low
            {4, 16, 1, 2, 50, 50, 50, 128},      // Medium (the game's defaults)
            {4, 16, 1, 3, 75, 75, 75, 256},      // High
            {8, 16, 1, 3, 100, 100, 100, 512},   // Ultra
        };
        if (preset == GraphicsPreset::Custom)
            return;
        const Tier &t = kTiers[std::clamp(int(preset) - 1, 0, 4)];
        s.display_msaa = t.msaa;
        s.display_aniso = t.aniso;
        s.ipad_shadows = t.shadows;
        s.world_hd_radius = t.hdRadius;
        s.view_distance = t.view;
        s.detail_distance = t.detail;
        s.population_distance = t.population;
        s.streaming_memory = t.memory;
    }

    bool GameConfig::hasTextureMods() const
    {
        for (const ModEntry &m : mods)
        {
            if (m.hasTextures)
                return true;
        }
        return false;
    }

    ModEntry GameConfig::classifyModFolder(const fs::path &modDir)
    {
        ModEntry entry;
        entry.folderName = pathText(modDir.filename());
        entry.key = "mods." + normalizeModKey(entry.folderName);

        const std::string lowerModName = toLowerAscii(entry.folderName);
        if (lowerModName.find("texture") != std::string::npos || lowerModName.find("textura") != std::string::npos)
            entry.hasTextures = true;

        static const std::set<std::string> kCompatibleExts = {
            ".wad", ".chk", ".xtx", ".gxt", ".dat", ".cfg", ".ped", ".ide", ".ipl", ".zon", ".cut",
            ".dir", ".img", ".col", ".ifp", ".txd", ".dff", ".fxt", ".scm", ".adf", ".vag",
            ".nam", ".sfx", ".raw", ".sdt", ".wav", ".ogg", ".mp3", ".png", ".dds", ".pvr", ".glsl",
            ".lcs", ".mdl"
        };
        static const std::set<std::string> kIncompatibleCodeExts = {
            ".asi", ".dll", ".cleo", ".cs", ".csa", ".csi", ".flt", ".sf", ".elf", ".so"
        };
        static const std::set<std::string> kDocExts = {
            ".txt", ".md", ".ini", ".json", ".jpg", ".jpeg", ".bmp", ".url", ".pdf"
        };

        int codeFiles = 0;
        int unknownFiles = 0;
        std::string firstCodeExt;
        std::error_code ec;
        for (fs::recursive_directory_iterator it(modDir, ec), end; it != end && !ec; it.increment(ec))
        {
            if (!it->is_regular_file(ec))
                continue;
            const std::string ext = toLowerAscii(pathText(it->path().extension()));
            if (kCompatibleExts.count(ext))
                ++entry.compatibleCount;
            else if (kIncompatibleCodeExts.count(ext))
            {
                ++codeFiles;
                ++entry.unsupportedCount;
                if (firstCodeExt.empty())
                    firstCodeExt = ext;
            }
            else if (!kDocExts.count(ext) && !ext.empty())
            {
                ++unknownFiles;
                ++entry.unsupportedCount;
            }
        }

        if (codeFiles > 0 && entry.compatibleCount == 0)
        {
            entry.compat = ModCompat::Incompatible;
            entry.summary = "Incompatível • Plugin nativo (" + firstCodeExt + ")";
            entry.detail = "Contém código compilado para GTA III/VC/SA de PC (" + firstCodeExt +
                           ") que não pode ser executado na engine nativa de GTA: Liberty City Stories.";
        }
        else if (codeFiles > 0 && entry.compatibleCount > 0)
        {
            entry.compat = ModCompat::Partial;
            entry.summary = "Parcial • " + std::to_string(entry.compatibleCount) + " assets + plugin ignorado (" + firstCodeExt + ")";
            entry.detail = "Os " + std::to_string(entry.compatibleCount) +
                           " arquivos de dados/texturas serão carregados, mas scripts/DLLs (" + firstCodeExt + ") serão ignorados.";
        }
        else if (entry.compatibleCount > 0 && unknownFiles > 0)
        {
            entry.compat = ModCompat::Partial;
            entry.summary = "Parcial • " + std::to_string(entry.compatibleCount) + " suportados, " +
                            std::to_string(unknownFiles) + " ignorados";
            entry.detail = "A maioria dos arquivos é compatível com o Mod Loader de GTA: LCS, mas há arquivos extras ignorados.";
        }
        else if (entry.compatibleCount > 0)
        {
            entry.compat = ModCompat::Compatible;
            entry.summary = "Compatível • " + std::to_string(entry.compatibleCount) +
                            (entry.compatibleCount == 1 ? " arquivo suportado" : " arquivos suportados");
            entry.detail = "100% compatível com o sistema de substituição de arquivos de GTA: LCS.";
        }
        else
        {
            entry.compat = ModCompat::Partial;
            entry.summary = "Pasta vazia • Aguardando arquivos do mod";
            entry.detail = "Coloque aqui arquivos com o mesmo caminho e nome que os do jogo.";
        }
        return entry;
    }

    namespace
    {
        // as the game looks for it (src/game/lcs_execution.cpp): manhunt/ or manhunt2/ with an executions.ini
        bool hasExecutions(const fs::path &modDir)
        {
            std::error_code ec;
            for (fs::recursive_directory_iterator it(modDir, ec), end; it != end && !ec; it.increment(ec))
            {
                if (it.depth() > 4)
                    it.disable_recursion_pending();
                const std::string dir = toLowerAscii(pathText(it->path().parent_path().filename()));
                if ((dir == "manhunt" || dir == "manhunt2") && pathText(it->path().filename()) == "executions.ini")
                    return true;
            }
            return false;
        }
    }

    void GameConfig::scanMods(const fs::path &rootDir, const fs::path &buildDir)
    {
        mods.clear();
        executionsMod = false;
        fs::path modloaderDir = rootDir / "modloader";
        std::error_code ec;
        if (!fs::is_directory(modloaderDir, ec) && fs::is_directory(buildDir / "modloader", ec))
            modloaderDir = buildDir / "modloader";
        if (!fs::is_directory(modloaderDir, ec))
            fs::create_directories(modloaderDir, ec);

        // Read priorities from modloader/modloader.ini ([Profiles.Default.Priority])
        std::map<std::string, int> priorities;
        {
            std::ifstream in(modloaderDir / "modloader.ini");
            std::string line, section;
            while (std::getline(in, line))
            {
                line = trim(line);
                if (line.empty() || line[0] == '#' || line[0] == ';')
                    continue;
                if (line.front() == '[' && line.back() == ']')
                {
                    section = toLowerAscii(trim(line.substr(1, line.size() - 2)));
                    continue;
                }
                const size_t eq = line.find('=');
                if (eq != std::string::npos && section.find("priority") != std::string::npos)
                {
                    const std::string k = toLowerAscii(trim(line.substr(0, eq)));
                    const int p = std::clamp(parseInt(trim(line.substr(eq + 1)), 50), 1, 100);
                    priorities[k] = p;
                }
            }
        }

        for (fs::directory_iterator it(modloaderDir, ec), end; it != end && !ec; it.increment(ec))
        {
            if (!it->is_directory(ec))
                continue;
            const std::string name = pathText(it->path().filename());
            if (name.empty() || name[0] == '.')
                continue;
            if (hasExecutions(it->path()))
            {
                executionsMod = true;
                continue;
            }
            ModEntry entry = classifyModFolder(it->path());
            if (auto pit = priorities.find(toLowerAscii(name)); pit != priorities.end())
                entry.priority = pit->second;
            else if (std::ifstream own(it->path() / "priority.txt"); own)
                if (int p = 0; own >> p)
                    entry.priority = std::clamp(p, 1, 100);
            if (auto sit = modStates.find(entry.key); sit != modStates.end())
                entry.enabled = sit->second != 0;
            else
                entry.enabled = entry.compat != ModCompat::Incompatible;
            modStates[entry.key] = entry.enabled ? 1 : 0;
            mods.push_back(std::move(entry));
        }

        std::sort(mods.begin(), mods.end(), [](const ModEntry &a, const ModEntry &b) {
            if (a.priority != b.priority)
                return a.priority > b.priority;
            return toLowerAscii(a.folderName) < toLowerAscii(b.folderName);
        });
    }

    bool GameConfig::saveModPriorities(const fs::path &rootDir, const fs::path &buildDir) const
    {
        fs::path modloaderDir = rootDir / "modloader";
        std::error_code ec;
        if (!fs::is_directory(modloaderDir, ec) && fs::is_directory(buildDir / "modloader", ec))
            modloaderDir = buildDir / "modloader";
        fs::create_directories(modloaderDir, ec);
        std::ofstream out(modloaderDir / "modloader.ini", std::ios::trunc | std::ios::binary);
        if (!out)
            return false;
        out << "; Gerenciado pelo LCS Launcher\n"
            << "[Profiles.Default.Priority]\n";
        for (const ModEntry &m : mods)
            out << m.folderName << "=" << std::clamp(m.priority, 1, 100) << "\n";
        return bool(out);
    }

    uint32_t GameConfig::steamAppId(const std::string &exeQuoted, const std::string &appName)
    {
        const std::string input = exeQuoted + appName;
        uint32_t crc = 0xFFFFFFFFu;
        for (unsigned char b : input)
        {
            crc ^= uint32_t(b);
            for (int i = 0; i < 8; ++i)
                crc = (crc >> 1) ^ (0xEDB88320u & (-(int32_t(crc & 1u))));
        }
        return (~crc) | 0x80000000u;
    }

    namespace
    {
        void appendByte(std::vector<uint8_t> &buf, uint8_t b) { buf.push_back(b); }

        void appendCString(std::vector<uint8_t> &buf, std::string_view s)
        {
            buf.insert(buf.end(), s.begin(), s.end());
            buf.push_back(0);
        }

        void appendStringKV(std::vector<uint8_t> &buf, std::string_view key, std::string_view val)
        {
            appendByte(buf, 0x01);
            appendCString(buf, key);
            appendCString(buf, val);
        }

        void appendUint32KV(std::vector<uint8_t> &buf, std::string_view key, uint32_t val)
        {
            appendByte(buf, 0x02);
            appendCString(buf, key);
            buf.push_back(uint8_t(val & 0xFFu));
            buf.push_back(uint8_t((val >> 8) & 0xFFu));
            buf.push_back(uint8_t((val >> 16) & 0xFFu));
            buf.push_back(uint8_t((val >> 24) & 0xFFu));
        }

        std::vector<uint8_t> buildShortcutEntryBody(uint32_t appId, const std::string &appName,
                                                    const std::string &exeQuoted, const std::string &startDirQuoted,
                                                    const std::string &iconPath)
        {
            std::vector<uint8_t> body;
            appendUint32KV(body, "appid", appId);
            appendStringKV(body, "AppName", appName);
            appendStringKV(body, "Exe", exeQuoted);
            appendStringKV(body, "StartDir", startDirQuoted);
            appendStringKV(body, "icon", iconPath);
            appendStringKV(body, "ShortcutPath", "");
            appendStringKV(body, "LaunchOptions", "");
            appendUint32KV(body, "IsHidden", 0);
            appendUint32KV(body, "AllowDesktopConfig", 1);
            appendUint32KV(body, "AllowOverlay", 1);
            appendUint32KV(body, "OpenVR", 0);
            appendUint32KV(body, "Devkit", 0);
            appendStringKV(body, "DevkitGameID", "");
            appendUint32KV(body, "DevkitOverrideAppID", 0);
            appendUint32KV(body, "LastPlayTime", 0);
            appendStringKV(body, "FlatpakAppID", "");
            // tags sub-map
            appendByte(body, 0x00);
            appendCString(body, "tags");
            appendStringKV(body, "0", "LCS.PC");
            appendByte(body, 0x08);
            return body;
        }

        struct ParsedVdfEntry
        {
            std::string appName;
            std::string exe;
            std::vector<uint8_t> body;
        };

        bool readCString(const std::vector<uint8_t> &buf, size_t &pos, std::string &out)
        {
            out.clear();
            while (pos < buf.size() && buf[pos] != 0)
            {
                out.push_back(char(buf[pos]));
                ++pos;
            }
            if (pos >= buf.size())
                return false;
            ++pos; // consume null terminator
            return true;
        }

        bool skipVdfMap(const std::vector<uint8_t> &buf, size_t &pos, ParsedVdfEntry *info)
        {
            while (pos < buf.size())
            {
                const uint8_t type = buf[pos++];
                if (type == 0x08)
                    return true;
                std::string key;
                if (!readCString(buf, pos, key))
                    return false;
                if (type == 0x00)
                {
                    if (!skipVdfMap(buf, pos, nullptr))
                        return false;
                }
                else if (type == 0x01)
                {
                    std::string val;
                    if (!readCString(buf, pos, val))
                        return false;
                    if (info)
                    {
                        if (iequals(key, "AppName"))
                            info->appName = val;
                        else if (iequals(key, "Exe"))
                            info->exe = val;
                    }
                }
                else if (type == 0x02)
                {
                    if (pos + 4 > buf.size())
                        return false;
                    pos += 4;
                }
                else if (type == 0x07)
                {
                    if (pos + 8 > buf.size())
                        return false;
                    pos += 8;
                }
                else
                {
                    return false;
                }
            }
            return false;
        }
    }

    std::vector<uint8_t> GameConfig::upsertShortcutsVdf(const std::vector<uint8_t> &existingVdf, uint32_t appId,
                                                        const std::string &appName, const std::string &exeQuoted,
                                                        const std::string &startDirQuoted, const std::string &iconPath)
    {
        std::vector<ParsedVdfEntry> entries;
        if (existingVdf.size() >= 12 && existingVdf[0] == 0x00)
        {
            size_t pos = 1;
            std::string rootKey;
            if (readCString(existingVdf, pos, rootKey) && iequals(rootKey, "shortcuts"))
            {
                while (pos < existingVdf.size())
                {
                    const uint8_t type = existingVdf[pos++];
                    if (type == 0x08)
                        break;
                    if (type != 0x00)
                    {
                        entries.clear();
                        break;
                    }
                    std::string idxKey;
                    if (!readCString(existingVdf, pos, idxKey))
                    {
                        entries.clear();
                        break;
                    }
                    const size_t bodyStart = pos;
                    ParsedVdfEntry e;
                    if (!skipVdfMap(existingVdf, pos, &e) || pos == 0)
                    {
                        entries.clear();
                        break;
                    }
                    const size_t bodyEnd = pos - 1; // exclude trailing 0x08 of the entry
                    e.body.assign(existingVdf.begin() + ptrdiff_t(bodyStart), existingVdf.begin() + ptrdiff_t(bodyEnd));
                    entries.push_back(std::move(e));
                }
            }
        }

        const std::vector<uint8_t> ourBody = buildShortcutEntryBody(appId, appName, exeQuoted, startDirQuoted, iconPath);
        bool updated = false;
        for (ParsedVdfEntry &e : entries)
        {
            if (iequals(e.appName, appName) || iequals(e.exe, exeQuoted))
            {
                e.appName = appName;
                e.exe = exeQuoted;
                e.body = ourBody;
                updated = true;
                break;
            }
        }
        if (!updated)
            entries.push_back({appName, exeQuoted, ourBody});

        std::vector<uint8_t> out;
        appendByte(out, 0x00);
        appendCString(out, "shortcuts");
        for (size_t i = 0; i < entries.size(); ++i)
        {
            appendByte(out, 0x00);
            appendCString(out, std::to_string(i));
            out.insert(out.end(), entries[i].body.begin(), entries[i].body.end());
            appendByte(out, 0x08);
        }
        appendByte(out, 0x08);
        appendByte(out, 0x08);
        return out;
    }

    namespace
    {
        fs::path findSteamPath()
        {
#ifdef _WIN32
            wchar_t buf[MAX_PATH * 2] = {};
            DWORD size = sizeof(buf);
            if (RegGetValueW(HKEY_CURRENT_USER, L"Software\\Valve\\Steam", L"SteamPath", RRF_RT_REG_SZ, nullptr, buf, &size) == ERROR_SUCCESS && buf[0])
            {
                fs::path p(buf);
                std::error_code ec;
                if (fs::is_directory(p, ec))
                    return p;
            }
            for (const char *candidate : {"C:\\Program Files (x86)\\Steam", "C:\\Program Files\\Steam", "D:\\Steam"})
            {
                fs::path p = pathFrom(candidate);
                std::error_code ec;
                if (fs::is_directory(p / "userdata", ec))
                    return p;
            }
#else
            if (const char *home = std::getenv("HOME"); home && *home)
            {
                for (const char *rel : {".steam/steam", ".local/share/Steam"})
                {
                    fs::path p = pathFrom(home) / rel;
                    std::error_code ec;
                    if (fs::is_directory(p / "userdata", ec))
                        return p;
                }
            }
#endif
            return {};
        }
    }

    bool GameConfig::addToSteam(const fs::path &launcherExe, const fs::path &rootDir, const fs::path &assetsDir,
                                std::string &messageOut)
    {
        const fs::path steamPath = findSteamPath();
        if (steamPath.empty())
        {
            messageOut = "Steam não foi encontrada neste computador (userdata ausente).";
            return false;
        }
        const fs::path userdata = steamPath / "userdata";
        std::error_code ec;
        if (!fs::is_directory(userdata, ec))
        {
            messageOut = "Pasta userdata da Steam não encontrada em " + pathText(steamPath);
            return false;
        }

        const std::string appName = "Grand Theft Auto: Liberty City Stories";
        const std::string exeQuoted = "\"" + pathText(launcherExe) + "\"";
        const std::string startDirQuoted = "\"" + pathText(rootDir) + "\"";
        const fs::path iconFile = fs::is_regular_file(assetsDir / "icone.png", ec) ? (assetsDir / "icone.png") : launcherExe;
        const std::string iconPath = pathText(iconFile);
        const uint32_t appId = steamAppId(exeQuoted, appName);
        const std::string appIdStr = std::to_string(appId);

        int updatedAccounts = 0;
        for (fs::directory_iterator it(userdata, ec), end; it != end && !ec; it.increment(ec))
        {
            if (!it->is_directory(ec))
                continue;
            const std::string idName = pathText(it->path().filename());
            if (idName == "0" || idName == "ac" || idName.empty())
                continue;
            bool digitsOnly = true;
            for (char c : idName)
                if (!std::isdigit(static_cast<unsigned char>(c)))
                    digitsOnly = false;
            if (!digitsOnly)
                continue;

            const fs::path configDir = it->path() / "config";
            const fs::path gridDir = configDir / "grid";
            fs::create_directories(gridDir, ec);

            const fs::path vdfPath = configDir / "shortcuts.vdf";
            std::vector<uint8_t> existing;
            {
                std::ifstream in(vdfPath, std::ios::binary);
                if (in)
                    existing.assign(std::istreambuf_iterator<char>(in), {});
            }

            const std::vector<uint8_t> updatedVdf =
                upsertShortcutsVdf(existing, appId, appName, exeQuoted, startDirQuoted, iconPath);
            {
                std::ofstream out(vdfPath, std::ios::binary | std::ios::trunc);
                if (!out)
                    continue;
                out.write(reinterpret_cast<const char *>(updatedVdf.data()), std::streamsize(updatedVdf.size()));
                if (!out)
                    continue;
            }

            // Copy Steam grid artwork:
            // <appid>p.png (vertical grid), <appid>_hero.png (hero), <appid>_logo.png (logo), <appid>_icon.png (icon)
            struct ArtCopy
            {
                const char *src;
                std::string dst;
            };
            const ArtCopy artFiles[] = {
                {"grid.png", appIdStr + "p.png"},
                {"hero.png", appIdStr + "_hero.png"},
                {"logo.png", appIdStr + "_logo.png"},
                {"icone.png", appIdStr + "_icon.png"},
                {"hero.png", appIdStr + ".png"}, // Horizontal grid fallback
            };
            for (const ArtCopy &art : artFiles)
            {
                const fs::path srcPath = assetsDir / art.src;
                if (fs::is_regular_file(srcPath, ec))
                    fs::copy_file(srcPath, gridDir / art.dst, fs::copy_options::overwrite_existing, ec);
            }
            ++updatedAccounts;
        }

        if (updatedAccounts == 0)
        {
            messageOut = "Nenhuma conta Steam encontrada em " + pathText(userdata);
            return false;
        }
        messageOut = "Adicionado à Steam com capa, hero, logo e ícone (AppID " + appIdStr +
                     ")! Reinicie a Steam para ver na Biblioteca.";
        return true;
    }
}
