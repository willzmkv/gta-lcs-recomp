#include "game_files_check.h"

#include "system.h"

#include <algorithm>
#include <cctype>
#include <cstdint>
#include <fstream>
#include <iterator>
#include <string_view>
#include <vector>

namespace fs = std::filesystem;

namespace launcher
{
    namespace
    {
        std::string toLower(std::string s)
        {
            for (char &c : s)
                c = char(std::tolower(static_cast<unsigned char>(c)));
            return s;
        }

        uint16_t readU16(const uint8_t *p) { return uint16_t(p[0]) | (uint16_t(p[1]) << 8); }
        uint32_t readU32(const uint8_t *p)
        {
            return uint32_t(p[0]) | (uint32_t(p[1]) << 8) | (uint32_t(p[2]) << 16) | (uint32_t(p[3]) << 24);
        }

        // Lightweight ZIP central-directory scanner (no zlib needed, reads only entry filenames).
        bool listZipEntries(const fs::path &zipPath, std::vector<std::string> &outNames)
        {
            outNames.clear();
            std::ifstream f(zipPath, std::ios::binary | std::ios::ate);
            if (!f)
                return false;
            const std::streamoff size = f.tellg();
            if (size < 22)
                return false;

            const size_t tailSize = static_cast<size_t>(std::min<std::streamoff>(size, 65557));
            std::vector<uint8_t> tail(tailSize);
            f.seekg(size - static_cast<std::streamoff>(tailSize));
            if (!f.read(reinterpret_cast<char *>(tail.data()), static_cast<std::streamsize>(tailSize)))
                return false;

            // Locate End of Central Directory (PK\x05\x06)
            size_t eocd = std::string::npos;
            for (size_t i = tailSize - 22;; --i)
            {
                if (tail[i] == 0x50 && tail[i + 1] == 0x4B && tail[i + 2] == 0x05 && tail[i + 3] == 0x06)
                {
                    eocd = i;
                    break;
                }
                if (i == 0)
                    break;
            }
            if (eocd == std::string::npos)
                return false;

            const uint32_t cdSize = readU32(&tail[eocd + 12]);
            const uint32_t cdOffset = readU32(&tail[eocd + 16]);
            if (cdSize == 0 || static_cast<std::streamoff>(cdOffset) + static_cast<std::streamoff>(cdSize) > size)
                return false;
            if (cdSize > 64 * 1024 * 1024)
                return false;

            std::vector<uint8_t> cd(cdSize);
            f.seekg(static_cast<std::streamoff>(cdOffset));
            if (!f.read(reinterpret_cast<char *>(cd.data()), static_cast<std::streamsize>(cdSize)))
                return false;

            size_t pos = 0;
            while (pos + 46 <= cd.size())
            {
                if (cd[pos] != 0x50 || cd[pos + 1] != 0x4B || cd[pos + 2] != 0x01 || cd[pos + 3] != 0x02)
                    break;
                const uint16_t nameLen = readU16(&cd[pos + 28]);
                const uint16_t extraLen = readU16(&cd[pos + 30]);
                const uint16_t commentLen = readU16(&cd[pos + 32]);
                if (pos + 46 + nameLen > cd.size())
                    break;
                outNames.emplace_back(reinterpret_cast<const char *>(&cd[pos + 46]), nameLen);
                pos += 46 + nameLen + extraLen + commentLen;
            }
            return !outNames.empty();
        }

        bool endsWith(const std::string &s, std::string_view end)
        {
            return s.size() >= end.size() && s.compare(s.size() - end.size(), end.size(), end) == 0;
        }

        // what tools/ipad_shaders.py adds to WorldPs.glsl, which tools/extract_assets.py writes last
        bool ipadComplete(const fs::path &shader)
        {
            std::ifstream in(shader, std::ios::binary);
            const std::string text(std::istreambuf_iterator<char>(in), {});
            return text.find("pc_color_grade") != std::string::npos;
        }
    } // namespace

    AndroidSourceResult checkAndroidSource(const fs::path &root, const fs::path &picked, bool pt)
    {
        AndroidSourceResult r;
        std::error_code ec;
        const fs::path libs = root / "gtalcs" / "gamefiles" / "android-libs";
        const fs::path assets = root / "gtalcs" / "gamefiles" / "assets";
        if (fs::is_regular_file(libs / "libGame.so", ec) && fs::is_regular_file(libs / "libopenal.so", ec) &&
            fs::is_regular_file(libs / "libVendor_mpg123.so", ec))
            r.libGamePath = libs / "libGame.so";
        if (fs::is_regular_file(assets / "data_main.wad", ec))
            r.dataMainPath = assets / "data_main.wad";
        if (fs::is_regular_file(assets / "data_music.wad", ec))
            r.dataMusicPath = assets / "data_music.wad";
        r.extracted = !r.libGamePath.empty() && !r.dataMainPath.empty();

        auto refuse = [&](const char *code, const char *messagePt, const char *message) {
            r.ok = false;
            r.code = code;
            r.message = pt ? messagePt : message;
            return r;
        };
        if (!picked.empty() && picked != r.libGamePath)
        {
            if (!fs::is_regular_file(picked, ec))
                return refuse("not_found", "O arquivo escolhido não existe mais.", "The chosen file isn't there any more.");
            const std::string ext = toLower(pathText(picked.extension()));
            if (ext != ".so" && ext != ".wad") // both are copied as they are: extract_assets.py knows them by name
            {
                std::vector<std::string> entries;
                if (!listZipEntries(picked, entries))
                    return refuse("not_android", "Este arquivo não é um APK ou OBB, ou está incompleto.",
                                  "This file isn't an APK or OBB, or it is incomplete.");
                bool found = false, lib = false, other = false;
                for (const std::string &e : entries)
                {
                    const std::string low = toLower(e);
                    lib = lib || endsWith(low, "arm64-v8a/libgame.so");
                    other = other || endsWith(low, "/libgame.so");
                    // a bundle (.apks, .apkm, .xapk) holds .apk files: extract_assets.py looks inside
                    found = found || lib || endsWith(low, "data_main.wad") || endsWith(low, "data_music.wad") ||
                            endsWith(low, ".apk") || endsWith(low, ".obb");
                }
                if (other && !lib)
                    return refuse("not_android", "Este APK só tem a versão de 32 bits. É preciso o de 64 bits (arm64-v8a).",
                                  "This APK only has the 32-bit version. The 64-bit one (arm64-v8a) is needed.");
                if (!found)
                    return refuse("not_android", "Este arquivo não é o GTA: Liberty City Stories para Android.",
                                  "This file isn't GTA: Liberty City Stories for Android.");
            }
            r.archivePath = picked;
        }
        if (!r.extracted && r.archivePath.empty())
            return refuse("not_found", "Escolha o APK de GTA: Liberty City Stories para Android, versão 2.4.379 (arm64-v8a).",
                          "Choose the APK of GTA: Liberty City Stories for Android, version 2.4.379 (arm64-v8a).");
        r.ok = true;
        r.code = "ok";
        r.message = !r.extracted ? (pt ? "Encontrado. Os arquivos são copiados e conferidos antes de compilar."
                                       : "Found. Its files are copied and checked before the build.")
                    : r.dataMusicPath.empty() ? (pt ? "Copiados e conferidos, mas sem a música (data_music.wad)."
                                                    : "Copied and checked, but without the music (data_music.wad).")
                                              : (pt ? "Copiados e conferidos." : "Copied and checked.");
        return r;
    }

    IpadSourceResult checkIpadSource(const fs::path &root, const fs::path &picked, bool pt)
    {
        IpadSourceResult r;
        std::error_code ec;
        r.extracted = ipadComplete(root / "assets" / "ipad" / "WorldPs.glsl");
        auto refuse = [&](const char *code, const char *messagePt, const char *message) {
            r.ok = false;
            r.code = code;
            r.message = pt ? messagePt : message;
            return r;
        };
        if (!picked.empty())
        {
            if (!fs::is_regular_file(picked, ec))
                return refuse("not_found", "O arquivo escolhido não existe mais.", "The chosen file isn't there any more.");
            std::vector<std::string> entries;
            if (!listZipEntries(picked, entries))
                return refuse("not_ipa", "Este arquivo não é um .ipa, ou está incompleto.", "This file isn't an .ipa, or it is incomplete.");
            if (std::none_of(entries.begin(), entries.end(),
                             [](const std::string &e) { return endsWith(toLower(e), ".app/worldps.glsl"); }))
                return refuse("missing_assets", "Este arquivo não é o GTA: Liberty City Stories para iPad.",
                              "This file isn't GTA: Liberty City Stories for iPad.");
            r.ipaPath = picked;
        }
        if (!r.extracted && r.ipaPath.empty())
            return refuse("not_found", "Escolha o .ipa de GTA: Liberty City Stories para iPad.",
                          "Choose the .ipa of GTA: Liberty City Stories for iPad.");
        r.ok = true;
        r.code = "ok";
        r.message = r.extracted ? (pt ? "Copiados e conferidos." : "Copied and checked.")
                                : (pt ? "Encontrado. Os arquivos são copiados e conferidos antes de compilar."
                                      : "Found. Its files are copied and checked before the build.");
        return r;
    }

    SourceKind classifyDroppedFile(const fs::path &path)
    {
        const std::string ext = toLower(pathText(path.extension()));
        if (ext == ".ipa")
            return SourceKind::Ipad;
        if (ext == ".apk" || ext == ".apks" || ext == ".apkm" || ext == ".xapk" || ext == ".obb" || ext == ".so" || ext == ".wad")
            return SourceKind::Android;
        if (ext == ".zip")
        {
            std::vector<std::string> entries;
            if (listZipEntries(path, entries))
            {
                for (const std::string &e : entries)
                {
                    const std::string low = toLower(e);
                    if (low.find("payload/") != std::string::npos && low.find("worldps.glsl") != std::string::npos)
                        return SourceKind::Ipad;
                    if (low.find("libgame.so") != std::string::npos || low.find("data_main.wad") != std::string::npos)
                        return SourceKind::Android;
                }
            }
        }
        return SourceKind::Unknown;
    }

    namespace
    {
        std::vector<fs::path> scanCandidates(const fs::path &root, const std::vector<std::string> &exts)
        {
            std::vector<fs::path> out;
            std::vector<fs::path> dirs = {
                root,
                root / "gtalcs" / "gamedata",
                knownFolder(Folder::Downloads),
                knownFolder(Folder::Desktop),
                knownFolder(Folder::Documents),
            };
            std::error_code ec;
            for (const fs::path &d : dirs)
            {
                if (d.empty() || !fs::is_directory(d, ec))
                    continue;
                for (const auto &entry : fs::directory_iterator(d, ec))
                {
                    if (!entry.is_regular_file(ec))
                        continue;
                    const std::string ext = toLower(pathText(entry.path().extension()));
                    if (std::find(exts.begin(), exts.end(), ext) != exts.end())
                        out.push_back(entry.path());
                }
            }
            return out;
        }
    } // namespace

    std::vector<fs::path> androidCandidates(const fs::path &root)
    {
        return scanCandidates(root, {".apk", ".apks", ".apkm", ".xapk"});
    }

    std::vector<fs::path> ipadCandidates(const fs::path &root)
    {
        return scanCandidates(root, {".ipa"});
    }
}
