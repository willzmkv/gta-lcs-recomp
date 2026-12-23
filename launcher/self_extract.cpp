#include "self_extract.h"

#ifndef _WIN32
namespace launcher
{
    bool selfExtract(const std::vector<std::string> &, int &) { return false; }
}
#else

#include "launcher_version.h"
#include "model/json.h"
#include "model/process.h"
#include "model/system.h"

#include <windows.h>

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <iterator>
#include <tuple>

namespace fs = std::filesystem;

namespace launcher
{
    namespace
    {
        constexpr char kMagic[] = "LCSREC_ZIP_PAYLOAD"; // tools/release.py PAYLOAD_MAGIC; before it, the zip's size
        constexpr std::streamoff kTrailer = 8 + sizeof(kMagic) - 1;
        constexpr const char *kFolder = "LibertyStories";
        constexpr const char *kUnfinished = "extracting.tmp"; // there while the files are being written

        const wchar_t *say(const wchar_t *pt, const wchar_t *en)
        {
            return PRIMARYLANGID(GetUserDefaultUILanguage()) == LANG_PORTUGUESE ? pt : en;
        }

        // 0.1.0-alpha < 0.1.0-beta < 0.1.0 < 0.1.1
        std::tuple<int, int, int, bool, std::string> versionKey(const std::string &text)
        {
            int a = 0, b = 0, c = 0;
            std::sscanf(text.c_str(), "%d.%d.%d", &a, &b, &c);
            const size_t dash = text.find('-');
            return {a, b, c, dash == std::string::npos, dash == std::string::npos ? "" : text.substr(dash)};
        }

        std::string readText(const fs::path &path)
        {
            std::ifstream in(path, std::ios::binary);
            return std::string(std::istreambuf_iterator<char>(in), {});
        }

        bool writable(const fs::path &dir)
        {
            std::error_code ec;
            fs::create_directories(dir, ec);
            const fs::path probe = dir / "write_test.tmp";
            const bool ok = bool(std::ofstream(probe, std::ios::binary) << "x");
            fs::remove(probe, ec);
            return ok;
        }

        bool extract(std::ifstream &in, std::streamoff start, uint64_t size, const fs::path &dir)
        {
            std::error_code ec;
            const fs::path zip = dir / "payload.tmp";
            {
                std::ofstream out(zip, std::ios::binary | std::ios::trunc);
                std::vector<char> buffer(1 << 20);
                in.seekg(start);
                for (uint64_t left = size; left > 0;)
                {
                    const auto chunk = std::streamsize(std::min<uint64_t>(left, buffer.size()));
                    if (!in.read(buffer.data(), chunk) || !out.write(buffer.data(), chunk))
                        return false;
                    left -= uint64_t(chunk);
                }
            }
            wchar_t system[MAX_PATH] = {};
            GetSystemDirectoryW(system, MAX_PATH);
            Process tar; // Windows' own; it works in the folder, so the folder's name never goes through its arguments
            Process::Options options;
            options.cwd = dir;
            std::string error;
            bool ok = tar.start({pathText(fs::path(system) / "tar.exe"), "-xf", "payload.tmp"}, options, error);
            if (ok)
            {
                while (tar.running())
                {
                    MSG message;
                    while (PeekMessageW(&message, nullptr, 0, 0, PM_REMOVE))
                        DispatchMessageW(&message);
                    Sleep(20);
                }
                ok = tar.exitCode() == 0;
            }
            fs::remove(zip, ec);
            return ok;
        }

        HWND notice(const wchar_t *text)
        {
            const int w = 460, h = 90;
            HWND window = CreateWindowExW(WS_EX_TOPMOST | WS_EX_TOOLWINDOW, L"STATIC", text,
                                          WS_POPUP | WS_BORDER | WS_VISIBLE | SS_CENTER | SS_CENTERIMAGE,
                                          (GetSystemMetrics(SM_CXSCREEN) - w) / 2, (GetSystemMetrics(SM_CYSCREEN) - h) / 2, w, h,
                                          nullptr, nullptr, GetModuleHandleW(nullptr), nullptr);
            SendMessageW(window, WM_SETFONT, WPARAM(GetStockObject(DEFAULT_GUI_FONT)), TRUE);
            UpdateWindow(window);
            return window;
        }
    }

    bool selfExtract(const std::vector<std::string> &args, int &exitCode)
    {
        const fs::path self = exePath();
        std::ifstream in(self, std::ios::binary | std::ios::ate);
        const std::streamoff total = in ? std::streamoff(in.tellg()) : 0;
        if (total <= kTrailer)
            return false;
        uint64_t size = 0;
        char magic[sizeof(kMagic) - 1] = {};
        in.seekg(total - kTrailer);
        in.read(reinterpret_cast<char *>(&size), 8);
        in.read(magic, sizeof(magic));
        if (!in || std::memcmp(magic, kMagic, sizeof(magic)) != 0 || size == 0 || size > uint64_t(total - kTrailer))
            return false;

        // --extract-only: no questions, no launcher afterwards (tools/release.py's test)
        const bool quiet = std::find(args.begin(), args.end(), "--extract-only") != args.end();
        exitCode = 1;
        fs::path dir = self.parent_path() / kFolder;
        if (!writable(dir))
            dir = knownFolder(Folder::LocalAppData) / "LCSRecomp" / kFolder;
        std::error_code ec;
        const fs::path unfinished = dir / kUnfinished;
        const std::string installed = Json::parse(readText(dir / "RELEASE.json"))["version"].str();
        const bool complete = !installed.empty() && fs::is_regular_file(dir / "LCSLauncher.exe", ec) && !fs::exists(unfinished, ec);
        // a folder that updated itself may be newer than this file: it stays
        if (!complete || versionKey(installed) < versionKey(LCS_VERSION_TEXT))
        {
            const std::wstring question = std::wstring(say(L"Os arquivos do port vão para a pasta:\n\n", L"The port's files go to the folder:\n\n")) +
                                          widen(pathText(dir)) + say(L"\n\nContinuar?", L"\n\nContinue?");
            if (!quiet && MessageBoxW(nullptr, question.c_str(), L"Liberty City Stories", MB_OKCANCEL | MB_ICONINFORMATION) != IDOK)
            {
                fs::remove(dir, ec); // only when it is empty: this run made it
                return true;
            }
            HWND window = quiet ? nullptr : notice(say(L"Preparando os arquivos...", L"Putting the files in place..."));
            const bool ok = writable(dir) && bool(std::ofstream(unfinished) << LCS_VERSION_TEXT) &&
                            extract(in, total - kTrailer - std::streamoff(size), size, dir);
            if (window)
                DestroyWindow(window);
            if (!ok)
            {
                if (!quiet)
                    MessageBoxW(nullptr,
                                say(L"Não foi possível gravar todos os arquivos. Feche o launcher e o jogo, confira o espaço no disco e tente de novo.",
                                    L"Not every file could be written. Close the launcher and the game, check the drive's free space and try again."),
                                L"Liberty City Stories", MB_ICONERROR);
                return true;
            }
            fs::remove(unfinished, ec);
        }
        exitCode = 0;
        if (quiet)
            return true;
        static Process next; // it outlives this one
        Process::Options options;
        options.cwd = dir;
        options.outputFile = dir / "build" / "run" / "launcher.log";
        options.killOnClose = false;
        fs::create_directories(options.outputFile.parent_path(), ec);
        std::vector<std::string> argv = {pathText(dir / "LCSLauncher.exe")};
        argv.insert(argv.end(), args.begin(), args.end());
        std::string error;
        if (!next.start(argv, options, error))
        {
            MessageBoxW(nullptr, widen(error).c_str(), L"Liberty City Stories", MB_ICONERROR);
            exitCode = 1;
        }
        return true;
    }
}
#endif
