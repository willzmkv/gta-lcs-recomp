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
        constexpr std::string_view kEventPrefix = "@lcs ";
        constexpr const char *kTools[] = {"common.py", "doctor.py", "build.py", "extract_assets.py", "ipad_shaders.py",
                                          "backup.py", "report.py", "build_dir.py", "update.py", "ultra_violence.py"};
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

        struct ErrorText
        {
            const char *titlePt, *fixPt, *title, *fix;
        };
        const std::map<std::string, ErrorText> kErrors = {
            {"no_vs", {"O compilador C++ da Microsoft não está instalado",
                "O jogo é compilado no seu PC. Use \"Instalar ferramentas de compilação\" na etapa Ferramentas: é um download gratuito da Microsoft, de cerca de 6 GB.",
                "Microsoft's C++ compiler isn't installed",
                "The game is compiled on your PC. Use \"Install build tools\" on the Build tools step: a free download from Microsoft, about 6 GB."}},
            {"no_cpp_tools", {"O Visual Studio está sem as ferramentas de C++",
                "Use \"Instalar ferramentas de compilação\" na etapa Ferramentas ou, no Visual Studio Installer, escolha Modificar e marque \"Desenvolvimento para desktop com C++\".",
                "Visual Studio has no C++ tools",
                "Use \"Install build tools\" on the Build tools step, or in the Visual Studio Installer choose Modify and tick \"Desktop development with C++\"."}},
            {"no_sdk", {"Falta o SDK do Windows",
                "Use \"Instalar ferramentas de compilação\" na etapa Ferramentas ou, no Visual Studio Installer, escolha Modificar e marque um SDK do Windows 11.",
                "The Windows SDK is missing",
                "Use \"Install build tools\" on the Build tools step, or in the Visual Studio Installer choose Modify and tick a Windows 11 SDK."}},
            {"no_cmake", {"Falta o CMake",
                "Use \"Instalar ferramentas de compilação\" na etapa Ferramentas: ele vem com o compilador.",
                "CMake is missing",
                "Use \"Install build tools\" on the Build tools step: it comes with the compiler."}},
            {"no_files", {"Faltam os arquivos do jogo",
                "Escolha a sua cópia para Android (.apk) e a do iPad (.ipa) na etapa Arquivos.",
                "The game's files are missing",
                "Choose your Android (.apk) and iPad (.ipa) copies on the Game files step."}},
            {"wrong_android", {"Esta cópia para Android não serve",
                "Escolha o APK da versão 2.4.379 com a parte de 64 bits (arm64-v8a).",
                "This Android copy doesn't work",
                "Choose the APK of version 2.4.379 with its 64-bit part (arm64-v8a)."}},
            {"wrong_ipad", {"Este arquivo do iPad não serve",
                "Escolha o .ipa de GTA: Liberty City Stories para iPad.",
                "This iPad file doesn't work",
                "Choose the .ipa of GTA: Liberty City Stories for iPad."}},
            {"damaged_file", {"O arquivo está danificado",
                "Copie ou baixe o arquivo de novo e tente outra vez.",
                "The file is damaged",
                "Copy or download the file again, then retry."}},
            {"configure_failed", {"A preparação da compilação falhou",
                "Abra o registro para ver os detalhes ou gere um relatório para pedir ajuda.",
                "Setting up the build failed",
                "Open the log for the details, or make a report to ask for help."}},
            {"build_failed", {"A compilação falhou",
                "Abra o registro para ver os detalhes ou gere um relatório para pedir ajuda.",
                "The build failed",
                "Open the log for the details, or make a report to ask for help."}},
            {"disk_full", {"O disco está cheio",
                "Libere espaço e tente de novo: continua de onde parou.",
                "The drive is full",
                "Free some space and try again: it continues where it stopped."}},
            {"path_too_long", {"Um caminho é longo demais para o Windows",
                "Mova a pasta inteira para um lugar curto, como C:\\Jogos\\LCS, e compile de novo.",
                "A path is too long for Windows",
                "Move the whole folder somewhere short, like C:\\Games\\LCS, and build again."}},
            {"file_locked", {"Um arquivo estava em uso",
                "Costuma ser um antivírus ou uma pasta sincronizada com a nuvem. Tente de novo; se continuar, tire a pasta do OneDrive ou adicione-a às exclusões do antivírus.",
                "A file was in use",
                "Often an antivirus or a cloud-synced folder. Try again; if it keeps happening, move the folder out of OneDrive or add it to the antivirus's exclusions."}},
            {"out_of_memory", {"Faltou memória",
                "Feche outros programas e compile de novo: continua de onde parou.",
                "The PC ran out of memory",
                "Close other programs and build again: it continues where it stopped."}},
            {"game_running", {"O jogo está aberto",
                "Feche o jogo e tente de novo.",
                "The game is running",
                "Quit the game and try again."}},
            {"cpu_unsupported", {"Este processador é antigo demais para o jogo",
                "O jogo precisa de um processador de 64 bits com SSE4.",
                "This processor is too old for the game",
                "The game needs a 64-bit processor with SSE4."}},
            {"elevation_denied", {"O instalador não teve permissão",
                "Instalar as ferramentas exige permissão de administrador: aceite o aviso do Windows.",
                "The installer wasn't allowed to run",
                "Installing the build tools needs administrator rights: accept the Windows prompt."}},
            {"install_failed", {"O instalador não terminou",
                "Tente de novo ou instale as \"Ferramentas de Build para Visual Studio\" pelo site visualstudio.microsoft.com, com \"Desenvolvimento para desktop com C++\".",
                "The installer didn't finish",
                "Run it again, or install \"Build Tools for Visual Studio\" from visualstudio.microsoft.com with \"Desktop development with C++\"."}},
            {"reboot_needed", {"Reinicie o Windows para concluir",
                "O instalador precisa de uma reinicialização antes que as ferramentas funcionem.",
                "Restart Windows to finish",
                "The installer needs a restart before the tools work."}},
            {"python_failed", {"Uma ferramenta não rodou",
                "O Python parou com um erro: abra os detalhes.",
                "A tool could not run",
                "Python stopped with an error: open the details."}},
            {"shader_cache_failed", {"O cache de shaders não foi preenchido",
                "O jogo parou antes do fim do percurso. Os shaders ainda entram no cache enquanto você joga.",
                "The shader cache wasn't filled",
                "The game stopped before the end of the tour. Shaders are still added to the cache while playing."}},
            {"git_checkout", {"Esta pasta é um clone do git",
                "Atualize com git pull e compile de novo.",
                "This is a git checkout",
                "Update it with git pull, then build again."}},
            {"build_dir_refused", {"Esta pasta não pode ser usada",
                "Escolha outra pasta para a compilação.",
                "That folder can't be used",
                "Choose another folder for the build."}},
            {"no_saves", {"Ainda não há jogos salvos",
                "Salve o jogo uma vez antes de fazer o backup.",
                "There are no saved games yet",
                "Save the game once before backing up."}},
            {"no_backup", {"Este backup não pode ser usado",
                "Escolha outro backup da lista.",
                "That backup can't be used",
                "Choose another backup from the list."}},
            {"network", {"Sem conexão",
                "Confira a internet e tente de novo.",
                "No connection",
                "Check the internet connection and try again."}},
            {"update_incomplete", {"A atualização não trocou todos os arquivos",
                "Algo os mantinha abertos, em geral um antivírus ou uma pasta sincronizada. Feche o jogo e atualize de novo.",
                "The update couldn't replace every file",
                "Something held some of them open, often an antivirus or a cloud-synced folder. Close the game and update again."}},
        };
#ifndef _WIN32
        // the same codes where Linux needs other words, and its own (tools/linux_packages.py)
        const std::map<std::string, ErrorText> kLinuxErrors = {
            {"missing_packages", {"Faltam pacotes para compilar",
                "Use \"Instalar pacotes\" na etapa Ferramentas (pede sua senha) ou \"Instalar num terminal\".",
                "Packages the build needs are missing",
                "Use \"Install packages\" on the Build tools step (it asks for your password), or \"Install in a terminal\"."}},
            {"no_polkit", {"Não foi possível pedir a senha",
                "Use \"Instalar num terminal\" na etapa Ferramentas: o comando roda lá e pede sua senha.",
                "No password prompt could be shown",
                "Use \"Install in a terminal\" on the Build tools step: the command runs there and asks for your password."}},
            {"elevation_denied", {"O pedido de senha foi cancelado",
                "Instalar pacotes exige sua senha: use \"Instalar pacotes\" de novo.",
                "The password prompt was cancelled",
                "Installing packages needs your password: use \"Install packages\" again and enter it."}},
            {"install_failed", {"O gerenciador de pacotes não terminou",
                "Veja a mensagem nos detalhes. Outra atualização ao mesmo tempo o bloqueia: tente depois ou use \"Instalar num terminal\".",
                "The package manager didn't finish",
                "Open the details for its message. Another update running at the same time locks it: try again later, or use \"Install in a terminal\"."}},
        };
#endif
        const ErrorText kUnknown = {"Algo deu errado", "Veja os detalhes ou gere um relatório para pedir ajuda.",
                                    "Something went wrong", "Open the details, or make a report to ask for help."};
    }

    ErrorHelp errorHelp(const std::string &code, bool pt)
    {
        const ErrorText *text = &kUnknown;
        if (const auto it = kErrors.find(code); it != kErrors.end())
            text = &it->second;
#ifndef _WIN32
        if (const auto it = kLinuxErrors.find(code); it != kLinuxErrors.end())
            text = &it->second;
#endif
        return pt ? ErrorHelp{text->titlePt, text->fixPt} : ErrorHelp{text->title, text->fix};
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
        if (const fs::path files = exePath().parent_path().parent_path() / "share" / "lcs-recomp" / "release";
            fs::is_regular_file(files / "RELEASE.json"))
        {
            payload = files;
            const char *dir = std::getenv("LCS_INSTALL_DIR");
            root = dir && *dir ? pathFrom(dir) : knownFolder(Folder::LocalAppData) / "LCSRecomp" / "install";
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
        if (root.empty())
        {
            error = std::string(os::kLauncherExe) + " must stay in the game's folder, next to tools and src (it builds the "
                    "game from there). Extract the whole download first. It was started from " + pathText(exePath().parent_path());
            return false;
        }
        // the build folder as the tools see it (common.BUILD): LCS_BUILD_DIR, else .lcs-build-dir, else build/
        build = root / "build";
        if (const char *env = std::getenv("LCS_BUILD_DIR"); env && *env)
            build = pathFrom(env);
        else if (const std::string chosen = trim(readFile(root / ".lcs-build-dir")); !chosen.empty())
            build = pathFrom(chosen);
        {
            // an update replaces the running launcher by renaming it (tools/update.py set_aside): gone now
            std::error_code ec;
            fs::remove(root / (std::string(os::kLauncherExe) + ".old"), ec);
            if (std::error_code none; fs::is_directory(root / "python", none))
                for (const auto &file : fs::directory_iterator(root / "python", none))
                    if (file.path().extension() == ".old") // the one update.py ran with
                        fs::remove(file.path(), ec);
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
        // the scripts every button runs: all there, or the folder isn't a whole release (files lost on the way)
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
                               "), so nothing can be checked. Download the release again.";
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
        options.env = {{"LCS_LANG", settings.language}, {"PYTHONUTF8", "1"}, {"PYTHONIOENCODING", "utf-8"}};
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
            refreshMods(); // the options changed in the game's own menu
        }
        if (bench && !bench->running())
            bench.reset(); // perf_bench.ini is read where it's shown (model/perf.cpp)
        updateExecutions();
    }

    // The newest finished download that has the mod's name; what is in it, the tool checks.
    fs::path App::findExecutionsZip() const
    {
        fs::path best;
        fs::file_time_type newest{};
        std::error_code ec;
        for (fs::directory_iterator it(knownFolder(Folder::Downloads), ec), end; it != end && !ec; it.increment(ec))
        {
            std::string name;
            for (const char c : pathText(it->path().filename()))
                if (std::isalnum(static_cast<unsigned char>(c)) || c == '.')
                    name += char(std::tolower(static_cast<unsigned char>(c)));
            std::error_code e;
            if (name.find("ultraviolence") == std::string::npos || !name.ends_with(".zip") || !it->is_regular_file(e))
                continue;
            const auto size = it->file_size(e);
            const auto time = it->last_write_time(e);
            // a browser's placeholder is empty, and a file still being written has just changed
            if (e || size < 1u << 20 || fs::file_time_type::clock::now() - time < std::chrono::seconds(2))
                continue;
            if (it->path() == m_badZip && time == m_badZipTime)
                continue;
            if (best.empty() || time > newest)
                best = it->path(), newest = time;
        }
        return best;
    }

    void App::enableExecutions()
    {
        gameConfig.s.executions = 1;
        saveGameConfig();
        m_badZip.clear();
        settings.awaitExecutions = true;
        saveSettings();
        m_nextLook = 0;
        if (findExecutionsZip().empty())
            openUrl("https://www.moddb.com/downloads/saultraviolencerc2");
    }

    void App::updateExecutions()
    {
        if (m_modInstall)
        {
            if (m_modInstall->running())
                return;
            std::string problem;
            for (const auto &line : m_modInstall->takeLines())
                if (line.rfind(kEventPrefix, 0) == 0)
                    if (const Json e = Json::parse(std::string_view(line).substr(kEventPrefix.size())); e.has("message"))
                        problem = e["message"].str();
            const bool ok = m_modInstall->exitCode() == 0;
            m_modInstall.reset();
            if (ok)
            {
                settings.awaitExecutions = false;
                saveSettings();
                refreshMods();
                say(isPt() ? "Ultra Violence instalado. As execuções valem na próxima vez que o jogo abrir."
                           : "Ultra Violence installed. The executions are there the next time the game starts.");
                return;
            }
            std::error_code ec;
            m_badZip = m_modZip;
            m_badZipTime = fs::last_write_time(m_modZip, ec);
            say(!problem.empty() ? problem : isPt() ? "Não foi possível instalar o mod Ultra Violence." : "The Ultra Violence mod could not be installed.");
        }
        if (!settings.awaitExecutions || m_now < m_nextLook)
            return;
        m_nextLook = m_now + 1.5;
        m_modZip = findExecutionsZip();
        if (m_modZip.empty())
            return;
        std::vector<std::string> argv = python;
        argv.insert(argv.end(), {"-I", toolPath(root, "ultra_violence.py"), "install", pathText(m_modZip)});
        Process::Options options;
        options.cwd = root;
        options.env = {{"LCS_PROGRESS", "json"}, {"LCS_LANG", settings.language}, {"PYTHONUTF8", "1"}, {"PYTHONIOENCODING", "utf-8"}};
        m_modInstall = std::make_unique<Process>();
        std::string error;
        if (!m_modInstall->start(argv, options, error))
        {
            m_modInstall.reset();
            settings.awaitExecutions = false; // no Python: trying again every second would not help
            saveSettings();
            say(error);
        }
    }

    bool App::startBenchmark(std::string &error)
    {
        if (bench || gameRunning || (busy() && task->kind == "shader_cache"))
            return false;
        std::error_code ec;
        const fs::path exe = root / os::kGameExe;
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
        if (line.rfind(kEventPrefix, 0) == 0)
        {
            bool ok = false;
            const Json e = Json::parse(std::string_view(line).substr(kEventPrefix.size()), &ok);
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
                t.log.push_back("== " + e["title"].str());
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
            say((isPt() ? "Pasta de compilação: " : "Build folder: ") + t.result["path"].str());
            task.reset();
            runNext();
            refresh();
            return;
        }
        if (t.kind == "shader_cache" && t.ok())
        {
            const ShaderCacheStatus st = inspectShaderCache(build);
            say(isPt() ? "Cache de shaders pronto: " + std::to_string(st.shaders) + " shaders."
                       : "Shader cache ready: " + std::to_string(st.shaders) + " shaders.");
        }
        if (t.kind == "backup_list" && t.ok())
            backups = t.result["backups"];
        if ((t.kind == "update_check") && t.ok())
        {
            updateInfo = t.result;
            offerUpdate = updateInfo["newer"].boolean();
        }
        if (t.kind == "update" && t.ok() && t.result["restart"].boolean())
        {
            updatedTo = t.result["version"].str(); // in place: this launcher is the old one until it restarts
            updateInfo = Json();
        }
        if (t.kind == "extract")
        {
            gameFiles.android = checkAndroidSource(root, {}, isPt());
            gameFiles.ipad = checkIpadSource(root, {}, isPt());
            if (t.ok())
                say(isPt() ? "Arquivos do jogo copiados e conferidos." : "The game's files are copied and checked.");
        }
        if (t.kind == "backup" && t.ok())
            say((isPt() ? "Backup dos jogos salvos: " : "Saves backed up: ") + t.result["name"].str());
        if (t.kind == "restore" && t.ok())
            say(isPt() ? "Jogos salvos restaurados. Os de antes também foram guardados num backup."
                       : "Saves restored. The ones from before are in a backup too.");
        if (t.kind == "update_check" && t.ok() && !updateQuiet && !t.result["newer"].boolean())
        {
            say(t.result["message"].str());
            if (updateThenBuild && doctorDone && !doctor["build"]["current"].boolean())
                m_next.push_back([this] { startBuild(); });
        }
        if (t.kind == "update_check")
            updateThenBuild = false;
        // a quiet check that found nothing new, or failed, leaves no trace
        if (t.kind == "update_check" && updateQuiet && (!t.ok() || !t.result["newer"].boolean()))
            task.reset();
        else if ((t.kind == "backup_list" || t.kind == "update_check" || t.kind == "backup" || t.kind == "restore" ||
                  t.kind == "extract") && t.ok())
            task.reset(); // their results show elsewhere
        if (task && !task->ok())
            m_next.clear(); // what was to follow needed this one
        runNext();
        refresh();
    }

    void App::runNext()
    {
        if (busy() || m_next.empty())
            return;
        const std::function<void()> next = std::move(m_next.front());
        m_next.pop_front();
        next();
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
        options.env = {{"LCS_PROGRESS", "json"}, {"LCS_LANG", settings.language}, {"PYTHONUTF8", "1"},
                       {"PYTHONIOENCODING", "utf-8"}, {"PYTHONUNBUFFERED", "1"}};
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

    void App::startBuild(bool copyFiles)
    {
        if (busy())
            return;
        // files found but not copied yet: first those
        if (copyFiles && extractMissing())
        {
            m_next.push_back([this] { startBuild(false); });
            return;
        }
        std::vector<std::string> args = {toolPath(root, "build.py")};
        if (!settings.opt.empty())
            args.insert(args.end(), {"--opt", settings.opt});
        runTool("build", isPt() ? "Compilando o jogo" : "Building the game", args);
        if (busy())
            keepAwake(true);
    }

    void App::startBuildTo(const fs::path &targetDir)
    {
        std::error_code ec;
        if (targetDir.empty() || targetDir == build || fs::equivalent(targetDir, build, ec))
        {
            startBuild();
            return;
        }
        m_next.push_back([this] { startBuild(); });
        startBuildDirSet(targetDir);
    }

    bool App::extractMissing()
    {
        std::vector<fs::path> files;
        if (!gameFiles.android.extracted && !gameFiles.android.archivePath.empty())
            files.push_back(gameFiles.android.archivePath);
        if (!gameFiles.ipad.extracted && !gameFiles.ipad.ipaPath.empty())
            files.push_back(gameFiles.ipad.ipaPath);
        for (const fs::path &file : files)
            startExtractAsset(file);
        return !files.empty();
    }

    void App::startInstallTools()
    {
#ifdef _WIN32
        runTool("tools", isPt() ? "Instalando as ferramentas de compilação" : "Installing the build tools", {toolPath(root, "setup_vs.py"), "install"});
#else
        // the distribution's packages, through pkexec (the desktop's password prompt): build.py --install-deps
        runTool("tools", isPt() ? "Instalando os pacotes da compilação" : "Installing the packages the build needs",
                {toolPath(root, "build.py"), "--install-deps"});
#endif
    }

    void App::startBackup() { runTool("backup", isPt() ? "Fazendo backup dos jogos salvos" : "Backing up your saves", {toolPath(root, "backup.py"), "create"}); }

    void App::startBackupList() { runTool("backup_list", isPt() ? "Listando os backups" : "Listing backups", {toolPath(root, "backup.py"), "list"}); }

    void App::startRestore(const std::string &name)
    {
        runTool("restore", isPt() ? "Restaurando os jogos salvos" : "Restoring saves", {toolPath(root, "backup.py"), "restore", name});
    }

    void App::startReport() { runTool("report", isPt() ? "Gerando um relatório" : "Making a report", {toolPath(root, "report.py")}); }

    void App::startUpdateCheck(bool quiet)
    {
        updateQuiet = quiet;
        runTool("update_check", isPt() ? "Procurando atualizações" : "Checking for updates", {toolPath(root, "update.py"), "check"});
    }

    void App::startUpdate() { runTool("update", isPt() ? "Atualizando" : "Updating", {toolPath(root, "update.py"), "apply"}); }

    void App::startUpdateAndBuild()
    {
        // a release: the newest one is offered (Dialog::Update), or this one is built if it isn't; a clone: git's job
        if (canUpdate() && fs::is_regular_file(root / "RELEASE.json"))
        {
            updateThenBuild = true;
            startUpdateCheck(false);
        }
        else
            startBuild();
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
        const fs::path exe = root / os::kGameExe;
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
        runTool("build_dir_check", isPt() ? "Conferindo a pasta" : "Checking the folder", {toolPath(root, "build_dir.py"), "check", pathText(path)});
    }

    void App::startBuildDirSet(const fs::path &path)
    {
        runTool("build_dir_set", isPt() ? "Trocando a pasta de compilação" : "Changing the build folder", {toolPath(root, "build_dir.py"), "set", pathText(path)});
    }

    bool App::buildCustom() const
    {
        std::error_code ec;
        return !fs::equivalent(build, root / "build", ec);
    }

    void App::cancelTask()
    {
        if (!busy() || !task->process)
            return;
        task->cancelled = true;
        m_next.clear();
        task->process->kill();
    }

    void App::chooseAndroid(const fs::path &path, bool byScan)
    {
        AndroidSourceResult result = checkAndroidSource(root, path, isPt());
        if (byScan && !result.ok && androidChecked && gameFiles.android.ok)
            return;
        if (!path.empty())
            androidPath = path;
        else if (!result.libGamePath.empty())
            androidPath = result.libGamePath;
        gameFiles.android = result;
        androidChecked = true;
        if (result.ok && !path.empty())
            writeKeyToIni("android", pathText(path));
        if (!byScan && result.ok && !result.archivePath.empty()) // picked by hand: copied even over an older copy
            startExtractAsset(result.archivePath);
        else if (!byScan)
            refresh();
    }

    void App::chooseIpad(const fs::path &path, bool byScan)
    {
        IpadSourceResult result = checkIpadSource(root, path, isPt());
        if (byScan && !result.ok && ipadChecked && gameFiles.ipad.ok)
            return;
        if (!path.empty())
            ipaPath = path;
        else if (!result.ipaPath.empty())
            ipaPath = result.ipaPath;
        gameFiles.ipad = result;
        ipadChecked = true;
        if (result.ok && !path.empty())
            writeKeyToIni("ipa", pathText(path));
        if (!byScan && result.ok && !result.ipaPath.empty())
            startExtractAsset(result.ipaPath);
        else if (!byScan)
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
        if (busy()) // the other file, dropped together with it
        {
            m_next.push_back([this, path] { startExtractAsset(path); });
            return;
        }
        runTool("extract", isPt() ? "Copiando os arquivos do jogo" : "Copying the game's files",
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
        const fs::path exe = root / os::kGameExe;
        if (!fs::is_regular_file(exe, ec))
        {
            error = isPt() ? "Compile o jogo primeiro." : "Build the game first.";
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
        // Windows: the release's launcher, written fresh by update.py (this one runs as LCSLauncher.exe.old)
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
        if (gameExit == 0)
            return "";
        const unsigned code = static_cast<unsigned>(gameExit);
        std::string what = std::to_string(gameExit);
#ifdef _WIN32
        if (code >= 0xC0000000u)
        {
            char hex[16];
            std::snprintf(hex, sizeof(hex), "0x%08X", code);
            what = hex;
        }
#else
        if (gameExit > 128 && gameExit < 128 + 32) // a death by signal N is 128 + N (model/process_posix.cpp)
        {
            const int sig = gameExit - 128;
            if (sig == 15 || sig == 2 || sig == 1)
                return ""; // stopped from outside
            what = "signal " + std::to_string(sig);
        }
        (void)code;
#endif
        return isPt() ? "O jogo parou com um erro (código " + what + "). Gere um relatório: ele junta os registros e não "
                        "leva arquivos do jogo nem jogos salvos."
                      : "The game stopped with an error (code " + what + "). Make a report: it collects the logs, with no "
                        "game files and no saved games.";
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
        return root / "gtalcs" / "userdata";
    }

    std::string App::next() const
    {
        if (!gameFilesReady())
            return "disc";
        if (doctorFailed())
            return "recheck";
        const std::string n = doctor["next"].str();
        if (n == "disc" && !(gameFiles.android.extracted && gameFiles.ipad.extracted))
            return doctor["compiler"]["ok"].boolean() ? "build" : "tools"; // found; copied when the build starts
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
                else if (key == "opt" && (value.empty() || value == "lto" || value == "quick"))
                    settings.opt = value;
                else if (key == "check_updates")
                    settings.checkUpdates = value == "1";
                else if (key == "theme" && (value == "system" || value == "light" || value == "dark"))
                    settings.theme = value;
                else if (key == "reduce_motion")
                    settings.reduceMotion = value == "1";
                else if (key == "await_executions")
                    settings.awaitExecutions = value == "1";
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
            out << "# the launcher's own settings (the game's are in lcs.ini)\n"
                << "after_launch=" << settings.afterLaunch << "\n"
                << "opt=" << settings.opt << "\n"
                << "check_updates=" << (settings.checkUpdates ? 1 : 0) << "\n"
                << "theme=" << settings.theme << "\n"
                << "reduce_motion=" << (settings.reduceMotion ? 1 : 0) << "\n";
            if (!buildOnly) // the source folder's launcher.ini ships in releases: no first-run choice in it
                return;
            out << "await_executions=" << (settings.awaitExecutions ? 1 : 0) << "\n";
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
