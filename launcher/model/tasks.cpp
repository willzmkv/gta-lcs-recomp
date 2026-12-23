#include "tasks.h"

#include "hardware.h"
#include "shader_cache.h"

#include "os.h"
#include "system.h"

#ifdef _WIN32
#include <windows.h>
#endif

#include <cstdlib>
#include <cstring>
#include <fstream>
#include <map>

namespace fs = std::filesystem;

namespace launcher
{
    namespace
    {
        constexpr const char *kEventPrefix = "@vcs ";
        constexpr const char *kEventPrefixLcs = "@lcs ";
        // Required scripts in tools/
        constexpr const char *kTools[] = {"doctor.py", "build.py", "extract_assets.py"};
        constexpr size_t kLogLines = 4000;

        std::string findOnPath(const char *name)
        {
#ifdef _WIN32
            wchar_t buffer[MAX_PATH * 2];
            const DWORD n = SearchPathW(nullptr, widen(name).c_str(), nullptr, DWORD(std::size(buffer)), buffer, nullptr);
            if (n == 0 || n >= std::size(buffer))
                return {};
            return narrow(buffer);
#else
            const char *path = std::getenv("PATH");
            std::string_view rest = path ? path : "/usr/local/bin:/usr/bin:/bin";
            while (!rest.empty())
            {
                const size_t colon = rest.find(':');
                const std::string_view dir = rest.substr(0, colon);
                rest = colon == std::string_view::npos ? std::string_view() : rest.substr(colon + 1);
                if (dir.empty())
                    continue;
                const fs::path candidate = pathFrom(std::string(dir)) / name;
                std::error_code ec;
                if (fs::is_regular_file(candidate, ec) &&
                    (fs::status(candidate, ec).permissions() & fs::perms::others_exec) != fs::perms::none)
                    return pathText(candidate);
            }
            return {};
#endif
        }

        std::string toolPath(const fs::path &root, const char *name) { return pathText(root / "tools" / name); }

        std::string readFile(const fs::path &path)
        {
            std::ifstream in(path, std::ios::binary);
            return std::string(std::istreambuf_iterator<char>(in), {});
        }

        std::string trim(std::string s)
        {
            while (!s.empty() && (s.back() == '\r' || s.back() == '\n' || s.back() == ' ' || s.back() == '\t'))
                s.pop_back();
            size_t i = 0;
            while (i < s.size() && (s[i] == ' ' || s[i] == '\t'))
                ++i;
            return s.substr(i);
        }

        const std::map<std::string, ErrorHelp> kErrors = {
            {"no_vs", {"Visual Studio's C++ tools aren't installed",
                       "The game is compiled on your PC. Use \"Install build tools\" on the Build tools step (a free "
                       "download from Microsoft, about 6 GB)."}},
            {"no_cpp_tools", {"Visual Studio has no C++ tools",
                              "Use \"Install build tools\", or in the Visual Studio Installer choose Modify and tick "
                              "\"Desktop development with C++\" and \"C++ Clang tools for Windows\"."}},
            {"no_clang", {"The C++ Clang tools are missing",
                          "Use \"Add the Clang tools\", or in the Visual Studio Installer choose Modify and tick "
                          "\"C++ Clang tools for Windows\"."}},
            {"old_clang", {"Visual Studio's clang is too old",
                           "Update Visual Studio: open the Visual Studio Installer and choose Update."}},
            {"no_cmake", {"CMake couldn't be found or downloaded",
                          "The build downloads CMake when none is installed, and that failed: check the internet "
                          "connection and build again, or install CMake (cmake.org) or Visual Studio's \"C++ CMake "
                          "tools for Windows\" (Visual Studio Installer, Modify)."}},
            {"vcvars_failed", {"Visual Studio's environment could not be set up",
                               "Repair Visual Studio from the Visual Studio Installer (More > Repair)."}},
            {"no_disc", {"Game files missing", "Choose your GTA: Liberty City Stories Android (.apk) and iPad (.ipa) copies on the Game files step."}},
            {"disc_not_found", {"The disc image is gone", "It was moved or deleted: choose it again on the Disc step."}},
            {"wrong_disc", {"This is not the supported disc",
                            "Only GTA: Liberty City Stories for Android and iPad works. Choose other files."}},
            {"download_failed", {"A download failed",
                                 "The first build downloads libraries. Check the internet connection and try again "
                                 "(a release with a deps folder needs none)."}},
            {"configure_failed", {"Setting up the build failed", "Open the log for the details, or copy a report for help."}},
            {"disk_full", {"The drive is full", "Free some space (a build needs about 3 GB) and build again."}},
            {"path_too_long", {"A path is too long for Windows",
                               "Move the whole folder somewhere short, like C:\\Games\\LCS, and build again."}},
            {"file_locked", {"A file was locked",
                             "Often an antivirus scanning the build, or a cloud-synced folder. Build again; if it keeps "
                             "happening, add the folder to Windows Security's exclusions or move it out of OneDrive."}},
            {"out_of_memory", {"The PC ran out of memory",
                               "Close other programs and build again; it continues where it stopped."}},
            {"file_dates", {"Files are dated in the future",
                            "Some files in the folder are newer than the PC's clock, so the build keeps starting over. "
                            "Check that Windows' clock and time zone are right, then build again."}},
            {"build_failed", {"The build failed", "Open the log for the details, or copy a report for help."}},
            {"recompiler_failed", {"Recompiling the game failed", "Open the log for the details, or copy a report for help."}},
            {"cpu_unsupported", {"This processor is too old for the game",
                                 "The game needs a processor with SSE4.2: an Intel Core i (2008) or AMD Bulldozer (2011) "
                                 "or newer."}},
            {"illegal_instruction", {"A program used an instruction this processor doesn't have",
                                     "It was built for a newer processor. Build again: the build is set up for this "
                                     "PC's processor. If it happens again, copy a report for help."}},
            {"missing_dll", {"A program is missing a library",
                             "Install the latest Microsoft Visual C++ Redistributable (x64) from Microsoft, then build "
                             "again."}},
            {"elevation_denied", {"The installer wasn't allowed to run",
                                  "Installing the build tools needs administrator rights: accept the Windows prompt."}},
            {"install_failed", {"The installer didn't finish",
                                "Run it again, or install \"Build Tools for Visual Studio\" yourself from "
                                "visualstudio.microsoft.com with \"Desktop development with C++\" and \"C++ Clang tools "
                                "for Windows\"."}},
            {"reboot_needed", {"Restart Windows to finish", "The installer needs a restart before the tools work."}},
            {"python_failed", {"A tool could not run", "Python stopped with an error: open the log."}},
            {"shader_cache_failed", {"The shader cache wasn't filled",
                                     "The game stopped before the end of the tour: open the log. Shaders are still "
                                     "added to the cache while playing."}},
            {"git_checkout", {"This is a git checkout", "Update it with git pull, then build again."}},
            {"build_dir_refused", {"That folder can't be used", "Choose another folder for the build."}},
            {"network", {"No connection", "Check the internet connection and try again."}},
            {"update_incomplete", {"The update couldn't replace every file",
                                   "Something held some of them open (often an antivirus or a cloud-synced folder); "
                                   "the folder is still the old release. Close the game and update again, or extract "
                                   "the new release's zip into a new folder."}},
        };
#ifndef _WIN32
        // the same codes where Linux needs other words, and its own (tools/build.py --install-deps, doctor.py)
        const std::map<std::string, ErrorHelp> kLinuxErrors = {
            {"missing_packages", {"Packages the build needs are missing",
                                  "Use \"Install packages\" on the Build tools step (it asks for your password), or "
                                  "\"Install in a terminal\"."}},
            {"no_polkit", {"No password prompt could be shown",
                           "Use \"Install in a terminal\" on the Build tools step: the command runs there and asks "
                           "for your password."}},
            {"elevation_denied", {"The password prompt was cancelled",
                                  "Installing packages needs your password: use \"Install packages\" again and enter it."}},
            {"install_failed", {"The package manager didn't finish",
                                "Open the log for its message. Another update running at the same time locks it: try "
                                "again once that is done, or use \"Install in a terminal\"."}},
            {"file_locked", {"A file was locked", "Something else held a file of the build. Build again."}},
            {"file_dates", {"Files are dated in the future",
                            "Some files in the folder are newer than the PC's clock, so the build keeps starting over. "
                            "Check the clock and time zone, then build again."}},
            {"out_of_memory", {"The PC ran out of memory",
                               "Close other programs and build again; it continues where it stopped."}},
        };
#endif
        const ErrorHelp kUnknown = {"Something went wrong", "Open the log for the details, or copy a report for help."};
    }

    const ErrorHelp &errorHelp(const std::string &code)
    {
#ifndef _WIN32
        if (const auto it = kLinuxErrors.find(code); it != kLinuxErrors.end())
            return it->second;
#endif
        const auto it = kErrors.find(code);
        return it == kErrors.end() ? kUnknown : it->second;
    }

    bool App::init(std::string &error)
    {
#ifndef _WIN32
        // AppImage / packaged Linux launch: AppRun sets LCS_ROOT_DIR to the writable game data folder.
        if (const char *envRoot = std::getenv("LCS_ROOT_DIR"); envRoot && *envRoot)
        {
            const fs::path candidate = pathFrom(envRoot);
            if (fs::is_directory(candidate))
                root = candidate;
        }
        // a Linux AppImage: the release's files are in the image next to the launcher (usr/bin -> usr/share), and the
        // game is built in a folder of its own they are copied to
        if (root.empty())
        if (const fs::path files = exePath().parent_path().parent_path() / "share" / "vcs-recomp" / "release";
            fs::is_regular_file(files / "RELEASE.json"))
        {
            payload = files;
            const char *dir = std::getenv("VCS_INSTALL_DIR");
            root = dir && *dir ? pathFrom(dir) : knownFolder(Folder::LocalAppData) / "VCSRecomp" / "install";
        }
#endif
        // the repository: the exe's folder (a release, or a clone after build.py --launcher), or one above it
        for (fs::path dir = exePath().parent_path(); root.empty() && !dir.empty(); dir = dir.parent_path())
        {
            if (fs::is_regular_file(dir / "tools" / "build.py"))
            {
                root = dir;
                break;
            }
            if (dir == dir.parent_path())
                break;
        }
#ifdef _WIN32
        // Standalone single-EXE GitHub release: if tools/build.py isn't next to VCSLauncher.exe, check if this .exe
        // carries an appended ZIP payload (trailer: 8-byte uint64 zip_size + 18-byte magic "VCSREC_ZIP_PAYLOAD") or
        // if a previously extracted engine folder already exists in %LOCALAPPDATA%\VCSRecomp\engine.
        if (root.empty())
        {
            const fs::path engineDir = knownFolder(Folder::LocalAppData) / "VCSRecomp" / "engine";
            std::ifstream selfIn(exePath(), std::ios::binary | std::ios::ate);
            if (selfIn)
            {
                const std::streamoff totalSize = selfIn.tellg();
                constexpr const char kMagic[18] = {'V','C','S','R','E','C','_','Z','I','P','_','P','A','Y','L','O','A','D'};
                if (totalSize > 32)
                {
                    selfIn.seekg(totalSize - 26);
                    uint64_t zipSize = 0;
                    char magic[18] = {};
                    selfIn.read(reinterpret_cast<char *>(&zipSize), 8);
                    selfIn.read(magic, 18);
                    if (std::memcmp(magic, kMagic, 18) == 0 && zipSize > 0 &&
                        static_cast<std::streamoff>(zipSize + 26) < totalSize)
                    {
                        std::error_code ec;
                        const fs::path stampFile = engineDir / ".payload_size";
                        const std::string expectedStamp = std::to_string(zipSize);
                        const bool alreadyExtracted =
                            fs::is_regular_file(engineDir / "tools" / "build.py", ec) &&
                            trim(readFile(stampFile)) == expectedStamp;
                        if (!alreadyExtracted)
                        {
                            fs::create_directories(engineDir, ec);
                            const fs::path tempZip = engineDir / "_payload_extract.zip";
                            selfIn.seekg(totalSize - 26 - static_cast<std::streamoff>(zipSize));
                            std::ofstream zipOut(tempZip, std::ios::binary | std::ios::trunc);
                            std::vector<char> buf(65536);
                            uint64_t rem = zipSize;
                            while (rem > 0 && selfIn && zipOut)
                            {
                                const size_t chunk = static_cast<size_t>(std::min<uint64_t>(rem, buf.size()));
                                selfIn.read(buf.data(), static_cast<std::streamsize>(chunk));
                                zipOut.write(buf.data(), static_cast<std::streamsize>(chunk));
                                rem -= chunk;
                            }
                            zipOut.close();
                            Process::Options tarOpts;
                            tarOpts.cwd = engineDir;
                            Process tarProc;
                            std::string tarErr;
                            if (tarProc.start({"tar.exe", "-xf", pathText(tempZip), "-C", pathText(engineDir)}, tarOpts, tarErr))
                                tarProc.wait();
                            fs::remove(tempZip, ec);
                            std::ofstream(stampFile, std::ios::binary | std::ios::trunc) << expectedStamp;
                        }
                    }
                }
            }
            if (fs::is_regular_file(engineDir / "tools" / "build.py"))
                root = engineDir;
        }
#endif
        if (root.empty())
        {
            error = std::string(os::kLauncherExe) + " must stay in the game's folder, next to tools and src (it builds the "
                    "game from there). It was started from " + pathText(exePath().parent_path());
            return false;
        }
        // the build folder as the tools see it (toolchain.BUILD): VCS_BUILD_DIR, else .vcs-build-dir, else build/
        build = root / "build";
        if (const char *env = std::getenv("VCS_BUILD_DIR"); env && *env)
            build = pathFrom(env);
        else if (const std::string chosen = trim(readFile(root / ".vcs-build-dir")); !chosen.empty())
            build = pathFrom(chosen);
        {
            // an update replaces the running launcher by renaming it (tools/update.py set_aside): gone now
            std::error_code ec;
            fs::remove(root / (std::string(os::kLauncherExe) + ".old"), ec);
        }

        // a release's own python\ first; else the PC's, each tried (a py.exe can exist with no Python behind it, and
        // the Microsoft Store's python.exe stub only opens the Store). Linux: the distro's python3
        std::vector<std::vector<std::string>> candidates;
#ifdef _WIN32
        if (fs::path bundled = root / "python" / "python.exe"; fs::is_regular_file(bundled))
            candidates.push_back({pathText(bundled)});
        if (std::string exe = findOnPath("python.exe"); !exe.empty() && exe.find("WindowsApps") == std::string::npos)
            candidates.push_back({exe});
        if (std::string py = findOnPath("py.exe"); !py.empty())
            candidates.push_back({py, "-3"});
#else
        if (fs::path bundled = root / "python" / "bin" / "python3"; fs::is_regular_file(bundled))
            candidates.push_back({pathText(bundled)});
        for (const char *name : {"python3", "python"})
            if (std::string exe = findOnPath(name); !exe.empty())
                candidates.push_back({exe});
#endif
        for (const auto &candidate : candidates)
        {
            std::vector<std::string> argv = candidate;
            argv.insert(argv.end(), {"-I", "-c", "import sys; print(sys.version_info >= (3, 8))"});
            Process probe;
            Process::Options options;
            std::string ignored;
            if (!probe.start(argv, options, ignored))
                continue;
            probe.wait();
            const auto lines = probe.takeLines();
            if (probe.exitCode() == 0 && !lines.empty() && lines.back() == "True")
            {
                python = candidate;
                break;
            }
        }
        if (python.empty())
        {
            error = os::kWindows
                        ? "Python 3 wasn't found. A release brings its own (the python folder next to the launcher); in a "
                          "git clone, install Python from python.org (tick \"Add python.exe to PATH\")."
                        : "Python 3 wasn't found: install your distribution's python3 package (Python 3.8 or newer).";
            return false;
        }
        pythonText = python[0];

        // an AppImage whose files aren't in the install folder yet, or are another version's: they go in place first
        // (tools/update.py install, the image's own copy; a task the window shows), then the folder opens
        if (!payload.empty() && readFile(payload / "RELEASE.json") != readFile(root / "RELEASE.json"))
        {
            std::error_code ec;
            fs::create_directories(root, ec);
            if (ec)
            {
                error = "Could not create the game's folder " + pathText(root) + " (" + ec.message() + ")";
                return false;
            }
            sourceVersion = trim(readFile(payload / "VERSION")); // the title bar's, before the folder opens
            runTool("install", "Putting the game's files in place",
                    {toolPath(payload, "update.py"), "install", "--from", pathText(payload), "--to", pathText(root)});
            return true;
        }
        loadFolder();
        return true;
    }

    void App::loadFolder()
    {
        // the scripts every button runs: all there, or the folder doesn't match this launcher - a release made from the
        // last commit while the launcher was built from newer, uncommitted code, or files lost on the way
        {
            std::string missing;
            int count = 0;
            for (const char *tool : kTools)
                if (!fs::is_regular_file(root / "tools" / tool))
                {
                    missing += std::string(count ? ", " : "") + tool;
                    ++count;
                }
            if (count)
                toolsProblem = "The launcher's scripts are missing from " + std::string(os::kTools) + " (" + missing +
                               "), so nothing can be checked. Download the release again. If you made this release "
                               "yourself, its scripts are older than the launcher: tools/release.py packages the last "
                               "commit - commit first, or make it with --worktree.";
        }

        // VERSION (the repository's, or the one a release wrote); a clone adds its commit, since the same number
        // covers many commits there
        sourceVersion = trim(readFile(root / "VERSION"));
        {
            std::string head = trim(readFile(root / ".git" / "HEAD"));
            if (head.rfind("ref:", 0) == 0)
                head = trim(readFile(root / ".git" / trim(head.substr(4))));
            if (head.size() >= 7)
                sourceVersion = sourceVersion.empty() ? "git " + head.substr(0, 7) : sourceVersion + " (" + head.substr(0, 7) + ")";
            else if (sourceVersion.empty())
                sourceVersion = "development";
        }
        loadSettings();
        gameConfig.loadIni(iniPath());
        gameConfig.scanMods(root, build);

        // Read remembered android= and ipa= paths from lcs.ini
        std::string iniAndroid, iniIpa;
        {
            std::ifstream in(iniPath());
            std::string line;
            while (std::getline(in, line))
            {
                if (line.rfind("android=", 0) == 0)
                    iniAndroid = trim(line.substr(8));
                else if (line.rfind("ipa=", 0) == 0)
                    iniIpa = trim(line.substr(4));
            }
        }
        auto unquote = [](std::string &s) {
            if (s.size() >= 2 && s.front() == '"' && s.back() == '"')
                s = s.substr(1, s.size() - 2);
        };
        unquote(iniAndroid);
        unquote(iniIpa);

        chooseAndroid(iniAndroid.empty() ? fs::path{} : pathFrom(iniAndroid), true);
        chooseIpad(iniIpa.empty() ? fs::path{} : pathFrom(iniIpa), true);
        if (!gameFilesReady())
            scanForGameFiles();
        {
            bool ok = false;
            Json cached = Json::parse(readFile(build / "launcher_state.json"), &ok);
            if (ok && cached.isObject() && !cached["next"].str().empty())
            {
                doctor = cached;
                doctorDone = doctorCached = true;
            }
        }
        refresh();
    }

    bool App::canUpdate() const
    {
#ifdef _WIN32
        return true;
#else
        return !payload.empty();
#endif
    }

    void App::refresh()
    {
        if (m_doctor)
            return;
        if (!toolsProblem.empty()) // the scripts aren't there: nothing to run, say why
        {
            doctor = Json();
            doctorError = toolsProblem;
            doctorDone = true;
            return;
        }
        std::vector<std::string> argv = python;
        argv.insert(argv.end(), {"-I", toolPath(root, "doctor.py"), "--json"});
        Process::Options options;
        options.cwd = root;
        options.env = {{"PYTHONUTF8", "1"}, {"PYTHONIOENCODING", "utf-8"}};
        m_doctor = std::make_unique<Process>();
        m_doctorOut.clear();
        std::string error;
        if (!m_doctor->start(argv, options, error))
        {
            doctorError = error;
            m_doctor.reset();
            return;
        }
        doctorRunning = true;
    }

    void App::say(const std::string &text, double now)
    {
        toast = text;
        toastTime = now < 0 ? m_now : now;
    }

    void App::update(double now)
    {
        m_now = now;
        if (m_doctor)
        {
            for (auto &line : m_doctor->takeLines())
                m_doctorOut.push_back(std::move(line));
            if (!m_doctor->running())
            {
                for (auto &line : m_doctor->takeLines())
                    m_doctorOut.push_back(std::move(line));
                bool ok = false;
                for (auto it = m_doctorOut.rbegin(); it != m_doctorOut.rend() && !ok; ++it)
                    if (!it->empty() && (*it)[0] == '{')
                    {
                        Json parsed = Json::parse(*it, &ok);
                        if (ok)
                        {
                            doctor = parsed;
                            std::error_code ec;
                            fs::create_directories(build, ec);
                            std::ofstream(build / "launcher_state.json", std::ios::binary | std::ios::trunc) << *it << '\n';
                        }
                    }
                doctorError.clear();
                if (!ok)
                {
                    doctor = Json(); // no answer: nothing below may read an old or empty one as "missing"
                    doctorError = "tools/doctor.py failed";
                    for (size_t i = m_doctorOut.size() > 12 ? m_doctorOut.size() - 12 : 0; i < m_doctorOut.size(); ++i)
                        doctorError += "\n" + m_doctorOut[i];
                }
                doctorRunning = false;
                doctorDone = true;
                doctorCached = false;
                m_doctor.reset();
            }
        }

        if (task && task->process)
        {
            for (const auto &line : task->process->takeLines())
                handleLine(*task, line);
            if (!task->process->running())
            {
                for (const auto &line : task->process->takeLines())
                    handleLine(*task, line);
                task->exitCode = task->process->exitCode();
                task->process.reset();
                finishTask(*task);
            }
        }

        if (game && gameRunning && !game->running())
        {
            gameExit = game->exitCode();
            gameRunning = false;
            gameEnded = true;
            gameEnd = now;
            game.reset();
        }
        if (bench && !bench->running())
            bench.reset(); // perf_bench.ini is read where it's shown (model/perf.cpp)
    }

    bool App::startBenchmark(std::string &error)
    {
        if (bench || gameRunning || (busy() && task->kind == "shader_cache"))
            return false;
        std::error_code ec;
        fs::path exe = root / os::kGameExe;
        if (!fs::is_regular_file(exe, ec))
            exe = build / "bin" / "Release" / os::kGameExe;
        if (!fs::is_regular_file(exe, ec))
        {
            error = isPt() ? "Compile o jogo antes de medir." : "Build the game first.";
            return false;
        }
        fs::create_directories(build / "run", ec);
        Process::Options options;
        options.cwd = root;
        options.outputFile = build / "run" / "benchmark.log";
        options.env = {{"LCS_HIDDEN_WINDOW", "1"}, {"LCS_BENCHMARK", "1"}};
        bench = std::make_unique<Process>();
        if (!bench->start({pathText(exe)}, options, error))
        {
            bench.reset();
            return false;
        }
        benchStart = m_now;
        return true;
    }

    void App::cancelBenchmark()
    {
        if (bench)
            bench->kill();
        bench.reset();
    }

    void App::handleLine(Task &t, const std::string &line)
    {
        if (line.rfind(kEventPrefix, 0) == 0 || line.rfind(kEventPrefixLcs, 0) == 0)
        {
            bool ok = false;
            const Json e = Json::parse(std::string_view(line).substr(5), &ok);
            if (!ok)
                return;
            if (e.has("stage"))
            {
                if (!t.stages.empty() && t.stages.back().end == 0)
                    t.stages.back().end = m_now;
                t.stages.push_back({e["stage"].str(), e["title"].str(), m_now, 0});
                t.done = t.total = 0;
                t.eta = -1;
                t.note.clear();
            }
            if (e.has("progress"))
            {
                t.done = int(e["progress"].num());
                t.total = int(e["total"].num());
                t.eta = e["eta"].type() == Json::Type::Number ? int(e["eta"].num()) : -1;
                t.note = e["note"].str();
            }
            if (e.has("error") && t.errorCode.empty())
            {
                t.errorCode = e["error"].str();
                t.errorMessage = e["message"].str();
                t.errorLog = e["log"].str();
            }
            if (e.has("result"))
                t.result = e;
            return;
        }
        t.log.push_back(line);
        if (t.log.size() > kLogLines)
            t.log.pop_front();
    }

    void App::finishTask(Task &t)
    {
        t.finished = true;
        t.endTime = m_now;
        if (!t.stages.empty() && t.stages.back().end == 0)
            t.stages.back().end = m_now;
        keepAwake(false);
        if (!t.cancelled && t.exitCode != 0 && t.errorCode.empty())
        {
            t.errorCode = t.kind == "install"        ? "install_failed"
                          : t.kind == "shader_cache" ? "shader_cache_failed"
                                                     : "python_failed";
            t.errorMessage = t.title + " stopped (exit code " + std::to_string(t.exitCode) + ")";
        }
        if (t.kind == "install" && t.ok())
        {
            task.reset(); // the files are in place: the folder opens as if they had always been there
            loadFolder();
            return;
        }
        if (t.kind == "build_dir_check" && t.result.has("path"))
        {
            buildDirCheck = t.result; // "can't use it" is an answer too (exit 1): the confirmation shows why
            task.reset();
            return;
        }
        if (t.kind == "build_dir_set" && t.ok())
        {
            build = pathFrom(t.result["path"].str());
            loadSettings();
            gameConfig.loadIni(iniPath());
            gameConfig.scanMods(root, build);
            say(t.result["old_built"].boolean()
                    ? "Build folder changed. The game is built again there; the old folder can be deleted afterwards: " +
                          t.result["previous"].str()
                    : "Build folder changed: " + t.result["path"].str());
            task.reset();
            refresh();
            return;
        }
        if (t.kind == "shader_cache" && t.ok())
        {
            const ShaderCacheStatus st = inspectShaderCache(build);
            say(isPt() ? "Cache de shaders pronto: " + std::to_string(st.shaders) + " shaders."
                       : "Shader cache ready: " + std::to_string(st.shaders) + " shaders.");
        }
        if (t.kind == "build" && t.ok())
        {
            std::error_code ec;
            if (!fs::equivalent(build, root / "build", ec) && fs::is_directory(root / "modloader", ec) &&
                !fs::exists(build / "modloader", ec))
            {
                fs::copy(root / "modloader", build / "modloader", fs::copy_options::recursive | fs::copy_options::skip_existing, ec);
            }
        }
        if (t.kind == "backup_list" && t.ok())
            backups = t.result["backups"];
        if (t.kind == "rip_list" && t.ok())
            drives = t.result["drives"];
        if ((t.kind == "update_check") && t.ok())
            updateInfo = t.result;
        if (t.kind == "update" && t.ok() && t.result["restart"].boolean())
        {
            updatedTo = t.result["version"].str(); // in place: this launcher is the old one until it restarts
            updateInfo = Json();
        }
        if (t.kind == "extract" && t.ok())
        {
            chooseAndroid(androidPath, true);
            chooseIpad(ipaPath, true);
            say(isPt() ? "Assets extraídos e verificados com sucesso!" : "Assets extracted and verified!");
        }
        if (t.kind == "backup" && t.ok())
            say("Saves backed up: " + t.result["path"].str());
        if (t.kind == "restore" && t.ok())
            say("Saves restored (the card before it was backed up too)");
        if (t.kind == "update_check" && t.ok() && !updateQuiet && !t.result["newer"].boolean())
            say(t.result["message"].str().empty() ? "You have the latest release." : t.result["message"].str());
        // a quiet check that found nothing new, or failed, leaves no trace
        if (t.kind == "update_check" && updateQuiet && (!t.ok() || !t.result["newer"].boolean()))
            task.reset();
        else if ((t.kind == "backup_list" || t.kind == "rip_list" || t.kind == "update_check" || t.kind == "backup" ||
                  t.kind == "restore") && t.ok())
            task.reset(); // their results show elsewhere
        refresh();
    }

    void App::runTool(const std::string &kind, const std::string &title, const std::vector<std::string> &args)
    {
        if (busy())
            return;
        task = std::make_unique<Task>();
        task->kind = kind;
        task->title = title;
        task->startTime = m_now;
        std::vector<std::string> argv = python;
        argv.push_back("-I");
        argv.insert(argv.end(), args.begin(), args.end());
        Process::Options options;
        options.cwd = root;
        options.env = {{"VCS_PROGRESS", "json"}, {"PYTHONUTF8", "1"}, {"PYTHONIOENCODING", "utf-8"},
                       {"PYTHONUNBUFFERED", "1"}};
        task->process = std::make_unique<Process>();
        std::string error;
        if (!task->process->start(argv, options, error))
        {
            task->process.reset();
            task->errorCode = "python_failed";
            task->errorMessage = error;
            finishTask(*task);
        }
    }

    void App::startBuild()
    {
        std::vector<std::string> args = {toolPath(root, "build.py")};
        if (settings.opt == "none")
            args.push_back("--quick");
        else if (!settings.opt.empty())
            args.insert(args.end(), {"--opt", settings.opt});
        runTool("build", isPt() ? "Compilando GTA: Liberty City Stories (lcs.exe)" : "Building GTA: Liberty City Stories (lcs.exe)", args);
        if (busy())
            keepAwake(true);
    }

    void App::startBuildTo(const fs::path &targetDir)
    {
        if (!targetDir.empty())
        {
            std::error_code ec;
            fs::path resolved = targetDir;
            if (fs::equivalent(targetDir, root, ec) || fs::equivalent(targetDir, root / "build", ec))
            {
                resolved = root / "build";
                fs::remove(root / ".lcs-build-dir", ec);
            }
            else
            {
                fs::create_directories(resolved, ec);
                std::ofstream ptr(root / ".lcs-build-dir", std::ios::binary | std::ios::trunc);
                ptr << pathText(resolved) << "\n";
            }
            build = resolved;
        }
        startBuild();
    }

    void App::startInstallTools()
    {
#ifdef _WIN32
        runTool("tools", "Installing the build tools", {toolPath(root, "setup_vs.py"), "install"});
#else
        // the distribution's packages, through pkexec (the desktop's password prompt): build.py --install-deps
        runTool("tools", "Installing the packages the build needs",
                {toolPath(root, "build.py"), "--install-deps", "--progress", "json"});
#endif
    }

    void App::startBackup() { runTool("backup", "Backing up your saves", {toolPath(root, "backup.py"), "create"}); }

    void App::startBackupList() { runTool("backup_list", "Listing backups", {toolPath(root, "backup.py"), "list"}); }

    void App::startRestore(const std::string &name)
    {
        runTool("restore", "Restoring saves", {toolPath(root, "backup.py"), "restore", name});
    }

    void App::startReport() { runTool("report", "Making a report", {toolPath(root, "report.py")}); }

    void App::startUpdateCheck(bool quiet)
    {
        updateQuiet = quiet;
        runTool("update_check", "Checking for updates", {toolPath(root, "update.py"), "check"});
    }

    void App::startUpdate() { runTool("update", "Updating", {toolPath(root, "update.py"), "apply"}); }

    void App::startAutoUpdateBuild()
    {
        std::vector<std::string> args = {toolPath(root, "build.py"), "--quick"};
        runTool("auto_update", isPt() ? "Atualizando e recompilando a build (lcs.exe)" : "Updating and rebuilding (lcs.exe)", args);
        if (busy())
            keepAwake(true);
    }

    void App::startShaderCacheBuild()
    {
        if (busy() || bench || gameRunning)
            return;
        task = std::make_unique<Task>();
        task->kind = "shader_cache";
        task->title = isPt() ? "Aquecendo o cache de shaders" : "Warming up the shader cache";
        task->startTime = m_now;
        std::error_code ec;
        fs::path exe = root / os::kGameExe;
        if (!fs::is_regular_file(exe, ec))
            exe = build / "bin" / "Release" / os::kGameExe;
        std::string error;
        if (!fs::is_regular_file(exe, ec))
            error = isPt() ? "Compile o jogo antes de aquecer o cache." : "Build the game first.";
        if (error.empty())
        {
            Process::Options options;
            options.cwd = root;
            options.env = {{"LCS_HIDDEN_WINDOW", "1"}, {"LCS_BENCHMARK", "1"}, {"LCS_SHADER_WARMUP", "1"}};
            task->process = std::make_unique<Process>();
            if (task->process->start({pathText(exe)}, options, error))
            {
                keepAwake(true);
                return;
            }
            task->process.reset();
        }
        task->errorCode = "shader_cache_failed";
        task->errorMessage = error;
        finishTask(*task);
    }

    void App::startBuildDirCheck(const fs::path &path)
    {
        buildDirCheck = Json();
        runTool("build_dir_check", "Checking the folder", {toolPath(root, "build_dir.py"), "check", pathText(path)});
    }

    void App::startBuildDirSet(const fs::path &path)
    {
        runTool("build_dir_set", "Changing the build folder", {toolPath(root, "build_dir.py"), "set", pathText(path)});
    }

    bool App::buildCustom() const
    {
        std::error_code ec;
        return !fs::equivalent(build, root / "build", ec);
    }

    void App::startRipList() { runTool("rip_list", "Looking for discs", {toolPath(root, "rip_disc.py"), "list"}); }

    void App::startRip(const std::string &drive, const fs::path &out)
    {
        runTool("rip", "Copying the disc", {toolPath(root, "rip_disc.py"), "rip", drive, pathText(out)});
        if (busy())
            keepAwake(true);
    }

    void App::cancelTask()
    {
        if (!busy() || !task->process)
            return;
        task->cancelled = true;
        task->process->kill();
    }

    void App::chooseAndroid(const fs::path &path, bool byScan)
    {
        AndroidSourceResult result = checkAndroidSource(root, path);
        if (byScan && !result.ok && androidChecked && gameFiles.android.ok)
            return;
        if (!path.empty())
            androidPath = path;
        else if (!result.libGamePath.empty())
            androidPath = result.libGamePath;
        gameFiles.android = result;
        androidChecked = true;
        androidFound = byScan;
        if (result.ok && !path.empty())
            writeKeyToIni("android", pathText(path));
        if (!byScan && result.needsExtract && !result.archivePath.empty())
            startExtractAsset(result.archivePath);
        if (!byScan)
            refresh();
    }

    void App::chooseIpad(const fs::path &path, bool byScan)
    {
        IpadSourceResult result = checkIpadSource(root, path);
        if (byScan && !result.ok && ipadChecked && gameFiles.ipad.ok)
            return;
        if (!path.empty())
            ipaPath = path;
        else if (!result.ipaPath.empty())
            ipaPath = result.ipaPath;
        else if (!result.extractedDir.empty())
            ipaPath = result.extractedDir;
        gameFiles.ipad = result;
        ipadChecked = true;
        ipadFound = byScan;
        if (result.ok && !result.ipaPath.empty())
            writeKeyToIni("ipa", pathText(result.ipaPath));
        if (!byScan && result.needsExtract && !result.ipaPath.empty())
            startExtractAsset(result.ipaPath);
        if (!byScan)
            refresh();
    }

    SourceKind App::chooseDroppedFile(const fs::path &path)
    {
        const SourceKind kind = classifyDroppedFile(path);
        if (kind == SourceKind::Android)
            chooseAndroid(path, false);
        else if (kind == SourceKind::Ipad)
            chooseIpad(path, false);
        return kind;
    }

    void App::scanForGameFiles()
    {
        if (!gameFiles.android.ok)
        {
            chooseAndroid({}, true);
            if (!gameFiles.android.ok)
            {
                for (const fs::path &cand : androidCandidates(root))
                {
                    chooseAndroid(cand, true);
                    if (gameFiles.android.ok)
                        break;
                }
            }
        }
        if (!gameFiles.ipad.ok)
        {
            chooseIpad({}, true);
            if (!gameFiles.ipad.ok)
            {
                for (const fs::path &cand : ipadCandidates(root))
                {
                    chooseIpad(cand, true);
                    if (gameFiles.ipad.ok)
                        break;
                }
            }
        }
    }

    void App::startExtractAsset(const fs::path &path)
    {
        if (path.empty())
            return;
        runTool("extract", isPt() ? "Extraindo assets do jogo" : "Extracting game assets",
                {toolPath(root, "extract_assets.py"), "--file", pathText(path)});
    }

    bool App::writeKeyToIni(const std::string &key, const std::string &value)
    {
        const fs::path ini = iniPath();
        const std::string prefix = key + "=";
        std::vector<std::string> lines;
        bool same = false; // already there as it is: the file stays untouched
        {
            std::ifstream in(ini);
            std::string line;
            while (std::getline(in, line))
            {
                if (line.rfind(prefix, 0) != 0)
                    lines.push_back(line);
                else if (line == prefix + value || line == prefix + value + "\r")
                    same = true;
            }
        }
        if (same)
            return true;
        lines.push_back(prefix + value);
        std::error_code ec;
        if (ini.has_parent_path())
            fs::create_directories(ini.parent_path(), ec);
        std::ofstream out(ini, std::ios::trunc | std::ios::binary);
        for (const auto &l : lines)
            out << (l.empty() || l.back() != '\r' ? l : l.substr(0, l.size() - 1)) << "\n";
        return bool(out);
    }

    bool App::play(std::string &error)
    {
        if (gameRunning)
            return true;
        if (bench || (busy() && task->kind == "shader_cache"))
        {
            error = isPt() ? "O jogo está rodando em segundo plano (medição ou cache de shaders): espere terminar."
                           : "The game is running in the background (measuring or the shader cache): wait for it to end.";
            return false;
        }
        std::error_code ec;
        fs::path exe = root / os::kGameExe;
        if (!fs::is_regular_file(exe, ec))
            exe = build / "bin" / "Release" / os::kGameExe;
        if (!fs::is_regular_file(exe, ec))
        {
            error = std::string(os::kBuildGame) + " not found: build the game first";
            return false;
        }
        gameLog = build / "run" / "launcher_game.log";
        fs::create_directories(gameLog.parent_path(), ec);
        Process::Options options;
        options.cwd = root;
        options.outputFile = gameLog;
        options.killOnClose = false;
        game = std::make_unique<Process>();
        if (!game->start({pathText(exe)}, options, error))
        {
            game.reset();
            return false;
        }
        gameRunning = true;
        gameEnded = false;
        gameStart = m_now;
        return true;
    }

    fs::path App::restartTarget() const
    {
        // Linux: the AppImage file (update.py renamed the new one over it; the old image stays mounted until we end)
        if (const char *appimage = std::getenv("APPIMAGE"); appimage && *appimage && !payload.empty())
            return pathFrom(appimage);
        // Windows: the release's launcher, written fresh by update.py (this one runs as VCSLauncher.exe.old)
        return root / os::kLauncherExe;
    }

    bool App::restart(std::string &error)
    {
        const fs::path exe = restartTarget();
        if (!fs::is_regular_file(exe))
        {
            error = "The new launcher isn't there: " + pathText(exe);
            return false;
        }
        Process::Options options;
        options.cwd = root;
        // its output to a file, not a pipe: the pipe's reader (us) is about to end
        options.outputFile = build / "run" / "launcher_restart.log";
        options.killOnClose = false; // it outlives us
        m_restarted = std::make_unique<Process>();
        if (!m_restarted->start({pathText(exe), "--after-update", std::to_string(processId())}, options, error))
        {
            m_restarted.reset();
            return false;
        }
        return true;
    }

    std::string App::gameExitText() const
    {
        const unsigned code = static_cast<unsigned>(gameExit);
        switch (gameExit)
        {
        case 0: return "";
        case 2: return "The game found no disc image. Choose your disc again.";
        case 3: return "The game could not read the disc image (moved, or on a drive that's gone?).";
        case 4: return "The game says these are not the supported files (GTA: Liberty City Stories, Android and iPad).";
        case 5: return "The game could not start its window, graphics or sound. Update the graphics driver; "
                       "the log has the details.";
        default: break;
        }
#ifndef _WIN32
        // a death by signal N is 128 + N (model/process_posix.cpp)
        if (gameExit > 128 && gameExit < 128 + 32)
        {
            const int sig = gameExit - 128;
            const char *what = sig == 11 ? "segmentation fault" : sig == 4 ? "illegal instruction - built for a newer processor?"
                             : sig == 6  ? "aborted" : sig == 7 ? "bus error" : sig == 8 ? "arithmetic error"
                             : sig == 9  ? "killed - out of memory?" : nullptr;
            if (sig == 15 || sig == 2 || sig == 1)
                return "The game was stopped from outside (signal " + std::to_string(sig) + ").";
            const std::string name = what ? std::string(what) : "signal " + std::to_string(sig);
            return "The game crashed (" + name + "). The log has the details: please copy a report.";
        }
#endif
        if (code == 0xC0000005u)
            return "The game crashed (access violation). The log has the details: please copy a report.";
        if (code >= 0xC0000000u)
        {
            char hex[16];
            std::snprintf(hex, sizeof(hex), "0x%08X", code);
            return std::string("The game crashed (") + hex + "). The log has the details: please copy a report.";
        }
        return "The game stopped with an error (code " + std::to_string(gameExit) + "). The log has the details.";
    }

    bool App::shortcut(std::string &error)
    {
        const fs::path desktop = knownFolder(Folder::Desktop);
        if (desktop.empty())
        {
            error = "no Desktop folder";
            return false;
        }
        // an AppImage starts from its own file, not from where it is mounted this time
        fs::path target = exePath();
        if (const char *appimage = std::getenv("APPIMAGE"); appimage && *appimage && !payload.empty())
            target = pathFrom(appimage);
        return createShortcut(desktop / os::kShortcutName, target, root,
                              "GTA: Liberty City Stories (PC port) - launcher", error);
    }

    fs::path App::savesFolder() const
    {
        if (const char *dir = std::getenv("LCS_DATA_DIR"); dir && *dir)
            return pathFrom(dir);
        return root / "gtalcs" / "saves";
    }

    std::string App::next() const
    {
        if (!gameFilesReady())
            return "disc";
        if (doctorFailed())
            return "recheck";
        const std::string n = doctor["next"].str();
        if (n == "disc")
            return doctorDone ? "build" : "";
        return n;
    }

    void App::loadSettings()
    {
        auto readIniFile = [&](const fs::path &iniPath) {
            std::ifstream in(iniPath);
            std::string line;
            while (std::getline(in, line))
            {
                line = trim(line);
                const size_t eq = line.find('=');
                if (eq == std::string::npos)
                    continue;
                const std::string key = trim(line.substr(0, eq)), value = trim(line.substr(eq + 1));
                if (key == "after_launch" && (value == "minimize" || value == "close" || value == "stay"))
                    settings.afterLaunch = value;
                else if (key == "opt" && (value.empty() || value == "lto" || value == "none" || value == "pgo"))
                    settings.opt = value;
                else if (key == "check_updates")
                    settings.checkUpdates = value == "1";
                else if (key == "theme" && (value == "system" || value == "light" || value == "dark"))
                    settings.theme = value;
                else if (key == "reduce_motion")
                    settings.reduceMotion = value == "1";
                else if (key == "auto_preset")
                    settings.autoPresetDone = value == "1";
                else if (key == "language" && (value == "pt" || value == "en"))
                {
                    settings.language = value;
                    settings.languageChosen = true;
                }
            }
        };
        readIniFile(root / "launcher.ini");
        // the first-run choices are the build folder's alone: the source folder's launcher.ini ships in releases, and
        // a language or an auto preset there would skip the language prompt and the hardware's preset for everyone
        settings.autoPresetDone = false;
        settings.languageChosen = false;
        settings.language = Settings{}.language;
        readIniFile(build / "launcher.ini");
    }

    void App::saveSettings()
    {
        auto writeIniFile = [&](const fs::path &iniPath, bool buildOnly) {
            std::error_code ec;
            fs::create_directories(iniPath.parent_path(), ec);
            std::ofstream out(iniPath, std::ios::trunc | std::ios::binary);
            out << "# the launcher's own settings (the game's are in vcs.ini)\n"
                << "after_launch=" << settings.afterLaunch << "\n"
                << "opt=" << settings.opt << "\n"
                << "check_updates=" << (settings.checkUpdates ? 1 : 0) << "\n"
                << "theme=" << settings.theme << "\n"
                << "reduce_motion=" << (settings.reduceMotion ? 1 : 0) << "\n";
            if (!buildOnly) // the source folder's launcher.ini ships in releases: no first-run choice in it
                return;
            out << "auto_preset=" << (settings.autoPresetDone ? 1 : 0) << "\n";
            if (settings.languageChosen)
                out << "language=" << settings.language << "\n";
        };
        writeIniFile(build / "launcher.ini", true);
        writeIniFile(root / "launcher.ini", false);
    }

    void App::saveGameConfig()
    {
        if (!gameConfig.saveIni(iniPath()))
            say(std::string("Não foi possível salvar ") + os::kBuildIni);
        gameConfig.saveModPriorities(root, build);
    }

    void App::applyFirstInstallPreset()
    {
        if (settings.autoPresetDone)
            return;
        if (!gameConfig.graphicsConfigured)
        {
            std::string why;
            const GraphicsPreset preset = recommendPreset(probeHardware(), why);
            gameConfig.applyPreset(preset);
            saveGameConfig();
            static const char *const kPt[] = {"Personalizado", "Original", "Baixo", "Médio", "Alto", "Liberty Ultra"};
            static const char *const kEn[] = {"Custom", "Original", "Low", "Medium", "High", "Liberty Ultra"};
            const int i = static_cast<int>(preset);
            std::printf("[launcher] first install: graphics preset %s for %s\n", kEn[i], why.c_str());
            say(isPt() ? std::string("Preset gráfico escolhido para este PC: ") + kPt[i] + " (" + why + ")"
                       : std::string("Graphics preset chosen for this PC: ") + kEn[i] + " (" + why + ")");
        }
        settings.autoPresetDone = true;
        saveSettings();
    }

    void App::refreshMods()
    {
        gameConfig.loadIni(iniPath());
        gameConfig.scanMods(root, build);
    }

    fs::path App::assetsFolder() const
    {
        std::error_code ec;
        if (fs::is_directory(root / "launcher" / "assets", ec))
            return root / "launcher" / "assets";
        if (fs::is_directory(root / "assets", ec))
            return root / "assets";
        return root / "launcher" / "assets";
    }

    bool App::addToSteam(std::string &messageOut)
    {
        fs::path target = exePath();
        if (const char *appimage = std::getenv("APPIMAGE"); appimage && *appimage && !payload.empty())
            target = pathFrom(appimage);
        else if (std::error_code ec; fs::is_regular_file(root / os::kLauncherExe, ec))
            target = root / os::kLauncherExe;
        return GameConfig::addToSteam(target, root, assetsFolder(), messageOut);
    }
}
