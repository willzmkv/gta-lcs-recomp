// The launcher's state and what it runs. Everything long is a Python tool from tools/ (the same scripts people run by
// hand): doctor.py for the checks, build.py for the build, setup_vs.py, backup.py, report.py, update.py.
// They print `@lcs {...}` events (tools/common.py) that become a Task's stages, progress, error and result.
#pragma once

#include "game_files_check.h"
#include "game_config.h"
#include "json.h"
#include "os.h"
#include "process.h"

#include <deque>
#include <filesystem>
#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace launcher
{
    struct Task
    {
        std::string kind;  // build, tools, backup, restore, report, update_check, update, extract
        std::string title;
        std::unique_ptr<Process> process;
        struct Stage
        {
            std::string id, title;
            double start = 0, end = 0;
        };
        std::vector<Stage> stages;
        int done = 0, total = 0, eta = -1;
        std::string note;
        std::deque<std::string> log;
        std::string errorCode, errorMessage, errorLog;
        Json result;
        bool finished = false, cancelled = false;
        int exitCode = 0;
        double startTime = 0, endTime = 0;

        bool ok() const { return finished && !cancelled && exitCode == 0 && errorCode.empty(); }
    };

    // What a failure code from the tools means and what the player can do (shown under the error).
    struct ErrorHelp
    {
        const char *title;
        const char *fix;
    };
    ErrorHelp errorHelp(const std::string &code, bool pt);

    struct Settings
    {
        std::string afterLaunch = "minimize"; // minimize, close, stay
        std::string opt;                      // "" (keep the build's), lto, quick
        bool checkUpdates = false;            // ask GitHub for a newer release when the launcher starts
        bool reduceMotion = false;            // the launcher's animations off; this alone decides (off until set)
        std::string theme = "system";         // system (Windows' app mode), light, dark
        std::string language = "pt";          // "pt" (Português do Brasil) or "en" (English)
        bool languageChosen = false;          // true once the user selected a language on first launch
        bool awaitExecutions = false;         // the Ultra Violence mod's page was opened: its zip is looked for in Downloads
        bool autoPresetDone = false;          // the first install's graphics preset was chosen from the hardware (hardware.h)
    };

    class App
    {
    public:
        bool init(std::string &error);
        void update(double now); // polls the processes; call every frame

        // the repository (where tools/build.py is) and its build folder
        std::filesystem::path root, build;
        // Linux AppImage (tools/release.py): the release's files inside the read-only image; root is then the install
        // folder they are copied to ($XDG_DATA_HOME/LCSRecomp/install, LCS_INSTALL_DIR) - empty otherwise
        std::filesystem::path payload;
        bool installing() const { return task && task->kind == "install" && !task->finished; }
        // a release that updates itself: Windows (a release folder or not: update.py says), a Linux AppImage
        bool canUpdate() const;
        std::vector<std::string> python; // the interpreter (+ args): a release's python\, else py -3 / python (Linux: python3)
        std::string pythonText;
        std::string sourceVersion;        // VERSION, or the clone's commit

        // tools/doctor.py --json
        Json doctor;
        bool doctorRunning = false, doctorDone = false;
        // shown from build/launcher_state.json (the last answer) until this run's check answers: the first frame
        // already has the right layout; nothing in it may act on what the cache says (the UI shows it as checking)
        bool doctorCached = false;
        std::string doctorError;
        std::string toolsProblem; // the scripts the launcher runs aren't all in tools/ (set by init)
        // the check ran and gave no answer: the steps it decides are unknown, never "missing"
        bool doctorFailed() const { return doctorDone && !doctorRunning && !doctor.isObject(); }
        void refresh();

        // Frankenstein game files (Android ARM64 + iPad HD IPA), remembered as android= and ipa= in lcs.ini
        std::filesystem::path androidPath;
        std::filesystem::path ipaPath;
        GameFilesCheck gameFiles;
        bool androidChecked = false, ipadChecked = false;
        bool gameFilesReady() const { return gameFiles.ready(); }
        void chooseAndroid(const std::filesystem::path &path, bool byScan = false);
        void chooseIpad(const std::filesystem::path &path, bool byScan = false);
        SourceKind chooseDroppedFile(const std::filesystem::path &path);
        void scanForGameFiles();
        void startExtractAsset(const std::filesystem::path &path);
        std::filesystem::path iniPath() const { return root / os::kBuildIni; }

        std::unique_ptr<Task> task; // the one long thing running (or finished, until dismissed)
        bool busy() const { return task && !task->finished; }
        void startBuild(bool copyFiles = true); // copyFiles: the game's files first, when they were only found
        void startBuildTo(const std::filesystem::path &targetDir);
        bool extractMissing();      // starts copying what was found but isn't in the game's folder; false: nothing to copy
        void startUpdateAndBuild(); // a newer release if there is one, else this one built if it needs it
        // fills the game's shader cache (shader_cache.h): lcs.exe unseen tours the benchmark's streets
        // (LCS_BENCHMARK + LCS_SHADER_WARMUP, which leaves perf_bench.ini as it is)
        void startShaderCacheBuild();
        void startInstallTools();
        void startBackup();
        void startRestore(const std::string &backup);
        void startBackupList();
        void startReport();
        void startUpdateCheck(bool quiet);
        void startUpdate();
        // the build folder (tools/build_dir.py): check what a chosen folder means, then use it
        void startBuildDirCheck(const std::filesystem::path &path);
        void startBuildDirSet(const std::filesystem::path &path);
        Json buildDirCheck; // the last check's answer, for the confirmation
        bool buildCustom() const;
        void cancelTask();
        void dismissTask() { if (task && task->finished) task.reset(); }
        Json backups, updateInfo; // results kept from their tasks
        bool updateQuiet = false, updateThenBuild = false, offerUpdate = false;
        // an update put in place (update.py apply said restart): the version; this launcher is the old one until then
        std::string updatedTo;
        std::filesystem::path restartTarget() const; // the new launcher: root's LCSLauncher.exe, or $APPIMAGE
        // the new launcher started (--after-update <our pid>: it waits for us to end); the caller closes this one
        bool restart(std::string &error);

        // the game
        std::unique_ptr<Process> game;
        bool gameRunning = false, gameEnded = false;
        int gameExit = 0;
        double gameStart = 0, gameEnd = 0;
        std::filesystem::path gameLog;
        bool play(std::string &error);
        std::string gameExitText() const;

        // "Measure performance": the game unseen (LCS_HIDDEN_WINDOW, LCS_BENCHMARK) tours a few streets with the
        // player's settings and writes perf_bench.ini (src/core/perf_log.cpp); about a minute and a half
        std::unique_ptr<Process> bench;
        double benchStart = 0;
        bool benchRunning() const { return bench != nullptr; }
        bool startBenchmark(std::string &error);
        void cancelBenchmark();

        Settings settings;
        bool isPt() const { return settings.language != "en"; }
        void saveSettings();

        GameConfig gameConfig;
        void saveGameConfig();
        void applyFirstInstallPreset(); // once: the graphics preset from the PC's hardware (hardware.h)
        void refreshMods();
        // the executions' mod (tools/ultra_violence.py), which the player downloads: turned on, its page opens unless the
        // zip is in Downloads already; from then on, also after a restart, it is installed as soon as it is there
        void enableExecutions();
        bool installingExecutions() const { return m_modInstall != nullptr; }
        std::filesystem::path assetsFolder() const;
        bool addToSteam(std::string &messageOut);

        std::string toast; // a short message under the buttons
        double toastTime = 0;
        void say(const std::string &text, double now = -1);

        bool shortcut(std::string &error);
        std::filesystem::path savesFolder() const;
        std::string next() const; // doctor's "next" with the launcher's own disc check over it; "recheck" when it failed

    private:
        std::unique_ptr<Process> m_doctor;
        std::unique_ptr<Process> m_restarted; // the new launcher (restart): never killed
        std::vector<std::string> m_doctorOut;
        std::unique_ptr<Process> m_modInstall;
        std::filesystem::path m_modZip, m_badZip; // being installed; the last one that was not it
        std::filesystem::file_time_type m_badZipTime{};
        double m_nextLook = 0;
        std::filesystem::path findExecutionsZip() const;
        void updateExecutions();
        double m_now = 0;
        void runTool(const std::string &kind, const std::string &title, const std::vector<std::string> &args);
        void handleLine(Task &t, const std::string &line);
        void finishTask(Task &t);
        std::deque<std::function<void()>> m_next; // what follows the running task when it ends well
        void runNext();
        void loadSettings();
        void loadFolder(); // root's scripts, version, settings, game files, the doctor - once root holds the files
        bool writeKeyToIni(const std::string &key, const std::string &value);
    };
}
