// Setup: the guided sequence until the game can be played, laid out as the launcher's other pages (and the game's
// menu): the four steps as sub-tab chips (Folder, Game files, Build tools, Build), each step a list of rows - what was
// found on the left, its value on the right, the things to do as rows of their own - and under it the step's buttons
// and the panel that says what the hovered row means. The first step that isn't done is shown unless one is picked.
#include "shell.h"

#include "model/os.h"
#include "model/sound.h"
#include "model/system.h"
#include "platform/platform.h"

#include <cmath>

namespace fs = std::filesystem;

namespace screens
{
    using namespace render;
    using core::mix;
    using core::withAlpha;
    using core::rgb;
    using ui::ButtonStyle;

    namespace
    {
        bool setupNeeded(const App &app)
        {
            if (!app.gameFilesReady())
                return true;
            if (!app.doctorDone || app.doctorFailed())
                return false;
            const std::string next = app.next();
            return next == "tools" || cpuUnsupported(app) || (next == "build" && !app.doctor["build"]["built"].boolean());
        }

        int autoStep(const App &app)
        {
            const bool built = app.doctor["build"]["built"].boolean();
            if (app.doctorDone && !app.doctorCached && folderStatus(app) == ui::Status::Warning && !shell.folderSeen && !built)
                return kStepFolder;
            if (!app.gameFilesReady())
                return kStepDisc;
            const ui::Status tools = toolsStatus(app);
            if (tools != ui::Status::Good && tools != ui::Status::Warning)
                return kStepTools;
            return kStepGame;
        }

        // a button cut from the footer row: from the right (the primary end) or the left
        bool footerButton(Rect &row, std::string_view text, ButtonStyle style, char32_t icon = 0, bool enabled = true,
                          bool fromRight = true)
        {
            const float w = ui::buttonWidth(text, icon);
            const Rect r = fromRight ? core::cutRight(row, w) : core::cutLeft(row, w);
            if (fromRight)
                core::cutRight(row, px(10));
            else
                core::cutLeft(row, px(8));
            bool clicked = ui::button(text, core::centred(r, r.w, px(40)), style, icon, enabled);
            // Enter does the primary thing (unless the keyboard is walking the controls)
            if (style == ButtonStyle::Primary && enabled && ui::inputAllowed() && !ui::state.focusVisible &&
                platform::input.key(platform::kKeyEnter))
                clicked = true;
            return clicked;
        }

        // ---- a page: rows top to bottom, the panel's words follow the hovered one ----------------------------------
        struct Page
        {
            Rect table;
            float y = 0;
            int row = 0;
            std::string title, desc, badge;
            const float rowH = px(44), secH = px(48);

            void section(const char *text)
            {
                ui::vcSectionRow({table.x, y, table.w, secH}, text);
                y += secH;
            }
            void describe(bool hov, std::string_view t, std::string_view d)
            {
                if (!hov)
                    return;
                title = std::string(t);
                desc = std::string(d);
            }
            // what was found: the name, its value on the right (in a colour when it needs a look)
            bool info(std::string_view id, std::string_view name, std::string_view value, Color color = 0,
                      std::string_view hoverTitle = {}, std::string_view hoverDesc = {})
            {
                bool hov = false;
                const bool clicked = ui::vcActionRow(id, {table.x, y, table.w, rowH}, row++, name, value, color, &hov);
                if (!hoverTitle.empty())
                    describe(hov, hoverTitle, hoverDesc);
                y += rowH;
                return clicked;
            }
            // a thing to do: "< Choose >" on the right
            bool action(std::string_view id, std::string_view name, std::string_view verb, bool enabled = true,
                        std::string_view hoverTitle = {}, std::string_view hoverDesc = {})
            {
                bool hov = false;
                const std::string right = "< " + std::string(verb) + " >";
                const bool clicked = ui::vcActionRow(id, {table.x, y, table.w, rowH}, row++, name, right, 0, &hov, enabled);
                if (!hoverTitle.empty())
                    describe(hov, hoverTitle, hoverDesc);
                y += rowH;
                return clicked && enabled;
            }
        };

        std::string statusBadge(const App &app, int step)
        {
            switch (stepStatus(app, step))
            {
            case ui::Status::Good: return tr("PRONTO", "READY");
            case ui::Status::Warning: return tr("VALE CONFERIR", "WORTH A LOOK");
            case ui::Status::Missing: return tr("FALTANDO", "MISSING");
            case ui::Status::Failed: return tr("COM PROBLEMA", "FAILED");
            default: return tr("VERIFICANDO", "CHECKING");
            }
        }

        // ---- the steps ---------------------------------------------------------------------------------------------

        void folderPage(Page &p)
        {
            p.title = tr("ONDE O JOGO É COMPILADO", "WHERE IT'S BUILT");
            p.desc = tr("O jogo é compilado numa pasta só dele. Ela pode ficar em outro disco com mais espaço; uma pasta local "
                        "de caminho curto funciona melhor.",
                        "The game is compiled into a folder of its own. It can go on another drive with more room; a short "
                        "local folder works best.");
            float y = p.y;
            drawFolderBody({p.table.x, y, p.table.w, 0}, y);
            p.y = y;
        }

        void filesPage(App &app, Page &p)
        {
            p.title = tr("ARQUIVOS DO JOGO (ANDROID + IPAD)", "GAME FILES (ANDROID + IPAD)");
            p.desc = tr("Este port junta o binário ARM64 e o áudio da versão Android (.apk/.obb) com os gráficos HD da versão "
                        "iPad (GTALcs.ipa). Arraste os arquivos para a janela ou escolha abaixo.",
                        "This port combines the Android ARM64 binary and audio (.apk/.obb) with the iPad HD art "
                        "(GTALcs.ipa). Drop the files on the window or choose them below.");
            if (platform::input.dragOver)
            {
                p.title = tr("SOLTE OS ARQUIVOS", "DROP THE FILES");
                p.desc = tr(".apk e .obb vão para Android, .ipa para iPad.", ".apk and .obb go to Android, .ipa to iPad.");
            }
            const std::string androidFile = !app.androidPath.empty() ? launcher::pathText(app.androidPath.filename())
                                            : !app.gameFiles.android.libGamePath.empty()
                                                ? launcher::pathText(app.gameFiles.android.libGamePath.filename())
                                                : std::string(tr("nenhum arquivo", "no file"));
            const std::string ipadFile = !app.ipaPath.empty() ? launcher::pathText(app.ipaPath.filename())
                                         : !app.gameFiles.ipad.ipaPath.empty()
                                             ? launcher::pathText(app.gameFiles.ipad.ipaPath.filename())
                                             : std::string(tr("nenhum arquivo", "no file"));
            const bool aOk = app.gameFiles.android.ok, iOk = app.gameFiles.ipad.ok;

            p.section(tr("ANDROID (.APK / .OBB)", "ANDROID (.APK / .OBB)"));
            p.info("#and-file", tr("Arquivo", "File"), androidFile, 0, tr("ARQUIVO ANDROID", "ANDROID FILE"),
                   tr("O .apk (com o .obb ao lado) ou a pasta com libGame.so e os .wad.",
                      "The .apk (with its .obb beside it) or the folder with libGame.so and the .wad files."));
            p.info("#and-state", tr("Situação", "State"),
                   aOk ? std::string(tr("VERIFICADO", "VERIFIED")) : std::string(tr("FALTANDO", "MISSING")),
                   aOk ? theme::kTeal : theme::kRed, tr("O QUE FOI ENCONTRADO", "WHAT WAS FOUND"),
                   app.gameFiles.android.message);
            if (p.action("#and-pick", tr("Escolher o arquivo Android", "Choose the Android file"), tr("Escolher", "Choose")))
                chooseAndroidFile();

            p.section(tr("IPAD HD (GTALCS.IPA)", "IPAD HD (GTALCS.IPA)"));
            p.info("#ipa-file", tr("Arquivo", "File"), ipadFile, 0, tr("ARQUIVO IPAD", "IPAD FILE"),
                   tr("O GTALcs.ipa da versão iPad: os gráficos HD e os shaders.",
                      "The iPad release's GTALcs.ipa: the HD art and the shaders."));
            p.info("#ipa-state", tr("Situação", "State"),
                   iOk ? std::string(tr("VERIFICADO", "VERIFIED")) : std::string(tr("FALTANDO", "MISSING")),
                   iOk ? theme::kTeal : theme::kRed, tr("O QUE FOI ENCONTRADO", "WHAT WAS FOUND"), app.gameFiles.ipad.message);
            if (p.action("#ipa-pick", tr("Escolher o arquivo iPad", "Choose the iPad file"), tr("Escolher", "Choose")))
                chooseIpadFile();

            p.section(tr("PROCURAR", "SEARCH"));
            if (p.action("#files-scan", tr("Procurar os arquivos neste PC", "Look for the files on this PC"),
                         tr("Buscar", "Search"), true, tr("BUSCAR AUTOMATICAMENTE", "AUTO-DETECT"),
                         tr("Procura o .apk/.obb e o .ipa nas pastas de sempre (Downloads, Documentos, a pasta do port).",
                            "Looks for the .apk/.obb and the .ipa in the usual folders (Downloads, Documents, the port's folder).")))
            {
                app.scanForGameFiles();
                if (!app.gameFilesReady())
                    toast(tr("Arquivos Android (.apk/.obb) ou iPad (.ipa) não encontrados automaticamente.",
                             "Android (.apk/.obb) or iPad (.ipa) files not found automatically."),
                          theme::kAmber);
                else
                    toast(tr("Arquivos Android + iPad verificados!", "Android + iPad files verified!"), theme::kTeal);
            }
        }

        void toolsPage(App &app, Page &p)
        {
            const launcher::Json &d = app.doctor;
            const launcher::Json &c = d["compiler"], &cpu = d["cpu"], &dl = d["downloads"];
            const bool cached = app.doctorCached;
            const std::string code = c["code"].str();
            const bool needCompiler = app.doctorDone && !app.doctorFailed() && !c["ok"].boolean() && !cached;
            p.title = tr("FERRAMENTAS DE COMPILAÇÃO", "BUILD TOOLS");
            p.desc = launcher::os::kWindows && c["toolchain"].str() == "msvc"
                         ? tr("O jogo é compilado no seu PC com as ferramentas C++ gratuitas da Microsoft e o clang. Nada do jogo "
                              "é baixado, só o compilador.",
                              "The game is compiled on your PC with Microsoft's free C++ tools and clang. Nothing of the game is "
                              "downloaded - only the compiler.")
                     : launcher::os::kWindows
                         ? tr("O jogo é compilado no seu PC com o clang (llvm-mingw), que a primeira compilação baixa sozinha. "
                              "Nada do jogo é baixado, só o compilador.",
                              "The game is compiled on your PC with clang (llvm-mingw), which the first build downloads by "
                              "itself. Nothing of the game is downloaded - only the compiler.")
                         : tr("O jogo é compilado no seu PC com o clang e os pacotes da sua distribuição. Nada do jogo é "
                              "baixado, só o compilador e as bibliotecas.",
                              "The game is compiled on your PC with clang and your distribution's packages. Nothing of the "
                              "game is downloaded - only the compiler and libraries.");
            p.section(tr("ESTE PC", "THIS PC"));
            if (!app.doctorDone)
            {
                p.info("#tools-checking", tr("Verificando este PC...", "Checking this PC..."), "");
                return;
            }
            if (app.doctorFailed())
            {
                p.info("#tools-failed", tr("Não foi possível verificar", "Couldn't check"), "", theme::kRed,
                       tr("NÃO FOI POSSÍVEL VERIFICAR", "COULDN'T CHECK"), app.doctorError);
                return;
            }
            auto color = [&](bool good, bool bad) {
                return cached ? theme::kFaint : good ? Color(0) : bad ? theme::kRed : theme::kAmber;
            };
            if (cpu.isObject())
                p.info("#cpu", tr("Processador", "Processor"), cpu["message"].str(), color(cpu["ok"].boolean(), true));
            p.info("#compiler", tr("Compilador", "Compiler"),
                   c["ok"].boolean() ? c["message"].str() : std::string(tr("Faltando", "Missing")), color(c["ok"].boolean(), true),
                   tr("COMPILADOR", "COMPILER"),
                   needCompiler ? std::string(launcher::errorHelp(code).title) + ". " + c["message"].str() : c["message"].str());
            p.info("#libraries", tr("Bibliotecas", "Libraries"),
                   dl["bundled"].boolean() ? std::string(tr("Incluídas nesta versão", "Bundled with this release"))
                                           : dl["message"].str(),
                   color(dl["ok"].boolean(), true));
            p.info("#python", "Python",
                   d["python"]["version"].str() +
                       (d["python"]["bundled"].boolean() ? std::string(tr("  (incluído)", "  (bundled)")) : std::string()),
                   0, "PYTHON", app.pythonText);
            p.info("#memory", tr("Memória", "Memory"), d["memory"]["message"].str(), color(d["memory"]["ok"].boolean(), false));

            if (cpuUnsupported(app) && !cached)
            {
                p.title = launcher::errorHelp("cpu_unsupported").title;
                p.desc = cpu["message"].str() + ". " + launcher::errorHelp("cpu_unsupported").fix;
            }
            else if (needCompiler)
            {
                p.title = launcher::errorHelp(code).title;
                p.desc = c["message"].str() +
                         (launcher::os::kWindows
                              ? tr(". O launcher pode abrir o instalador da Microsoft com as opções certas marcadas; o Windows pede "
                                   "permissão antes, e o instalador mostra o próprio progresso.",
                                   ". The launcher can run Microsoft's installer with the right options ticked; Windows asks for "
                                   "permission first, and the installer shows its own progress.")
                              : tr(". O launcher instala com o gerenciador de pacotes da sua distribuição e pede sua senha antes.",
                                   ". The launcher installs them with your distribution's package manager and asks for your "
                                   "password first."));
            }
            if (!dl["ok"].boolean() && !cached && launcher::os::kWindows)
            {
                p.section(tr("O QUE FALTA", "WHAT'S MISSING"));
                if (p.action("#get-git", tr("Baixar o Git", "Get Git"), tr("Abrir o site", "Open the site")))
                    launcher::openUrl("https://git-scm.com/download/win");
            }
        }

        const char *optNote(const std::string &opt)
        {
            if (opt == "none")
                return tr("Compila mais rápido; o jogo roda um pouco mais lento.", "Builds faster; the game runs a little slower.");
            if (opt == "pgo")
                return tr("Leva uns 30 minutos a mais: o jogo roda uma vez, escondido, para afinar a compilação.",
                          "Adds about 30 minutes: the game is played once, hidden, to tune the build.");
            return tr("Otimizado (ThinLTO). O que a maioria dos jogadores quer.", "Optimised (ThinLTO). What most players want.");
        }

        void buildPage(App &app, Page &p)
        {
            const launcher::Json &b = app.doctor["build"];
            const bool built = b["built"].boolean(), current = b["current"].boolean();
            p.title = tr("COMPILAR O JOGO", "BUILD THE GAME");
            p.desc = std::string(tr("O port é compilado no seu PC como ", "The port is compiled on this PC into ")) +
                     launcher::os::kGameExe +
                     tr("; o jogo em si vem dos seus arquivos Android e iPad. A primeira vez leva de 10 a 60 minutos; dá para "
                        "usar o PC enquanto isso e, se parar, continua de onde parou.",
                        "; the game itself comes from your Android and iPad files. The first time takes 10 to 60 minutes; the "
                        "PC stays usable meanwhile, and if it stops it continues where it stopped.");
            p.section(tr("SITUAÇÃO", "STATE"));
            if (!app.doctorDone)
            {
                p.info("#build-checking", tr("Verificando este PC...", "Checking this PC..."), "");
                return;
            }
            if (app.doctorFailed())
            {
                p.info("#build-failed", tr("Não foi possível verificar", "Couldn't check"), "", theme::kRed,
                       tr("NÃO FOI POSSÍVEL VERIFICAR", "COULDN'T CHECK"), app.doctorError);
                return;
            }
            p.info("#build-state", tr("Compilação", "Build"),
                   current ? tr("EM DIA", "UP TO DATE") : built ? tr("PRECISA ATUALIZAR", "NEEDS AN UPDATE")
                                                         : tr("AINDA NÃO COMPILADO", "NOT BUILT YET"),
                   current ? theme::kTeal : built ? theme::kAmber : theme::kFaint);
            if (built)
                p.info("#build-last", tr("Última compilação", "Last build"), buildSummary(app));
            for (size_t i = 0; i < b["reasons"].size() && !current; ++i)
                p.info("#build-reason-" + std::to_string(i), tr("Mudou", "Changed"), b["reasons"][i].str(), theme::kAmber,
                       tr("POR QUE ATUALIZAR", "WHY UPDATE"),
                       tr("Atualizar leva minutos: só o que mudou é compilado de novo.",
                          "Updating takes minutes: only what changed is compiled again."));

            p.section(tr("TIPO DE COMPILAÇÃO", "BUILD TYPE"));
            static const char *opts[] = {"lto", "none", "pgo"};
            std::string opt = app.settings.opt;
            if (opt.empty())
            {
                const std::string had = b["info"]["opt"].str();
                opt = had.rfind("none", 0) == 0 ? "none" : had.rfind("pgo", 0) == 0 ? "pgo" : "lto";
            }
            int selected = opt == "none" ? 1 : opt == "pgo" ? 2 : 0;
            bool hov = false;
            if (ui::vcCycleRow("#opt", {p.table.x, p.y, p.table.w, p.rowH}, p.row++, tr("Tipo de compilação", "Build type"),
                               {tr("Padrão", "Standard"), tr("Compila rápido", "Quick to build"), tr("Jogo mais rápido", "Fastest game")},
                               selected, &hov, !app.busy()))
            {
                app.settings.opt = opts[selected];
                app.saveSettings();
            }
            p.describe(hov, tr("TIPO DE COMPILAÇÃO", "BUILD TYPE"), optNote(opts[selected]));
            p.y += p.rowH;
            p.info("#game-settings", tr("Configurações do jogo", "The game's settings"),
                   tr("aba Configurações ou Esc no jogo", "Settings tab, or Esc in the game"), 0,
                   tr("CONFIGURAÇÕES DO JOGO", "GAME SETTINGS"),
                   tr("Gráficos, tela, controles e som ficam na aba Configurações daqui ou no menu do jogo (Esc durante a partida).",
                      "Graphics, display, controls and sound are on the Settings tab here or in the game's menu (Esc while playing)."));
        }

        void stepFooter(App &app, int step, Rect row)
        {
            switch (step)
            {
            case kStepFolder:
                if (footerButton(row, tr("Está bom", "Looks good"), ButtonStyle::Primary, theme::icon::kCheck, app.doctorDone))
                {
                    shell.folderSeen = true;
                    shell.pinnedStep = -1;
                }
                break;
            case kStepDisc:
                if (app.gameFilesReady() &&
                    footerButton(row, tr("Continuar", "Continue"), ButtonStyle::Primary, theme::icon::kChevronRight))
                {
                    shell.pinnedStep = -1;
                    shell.setupOpen = false;
                }
                break;
            case kStepTools:
            {
                const launcher::Json &c = app.doctor["compiler"];
                const std::string code = c["code"].str();
                const bool ready = app.doctorDone && !app.doctorFailed();
                if (ready && !c["ok"].boolean() && !app.doctorCached)
                {
                    const char *label = !launcher::os::kWindows ? tr("Instalar pacotes", "Install packages")
                                        : code == "no_clang"   ? tr("Adicionar as ferramentas Clang", "Add the Clang tools")
                                        : code == "old_clang"  ? tr("Atualizar o Visual Studio", "Update Visual Studio")
                                                               : tr("Instalar ferramentas de compilação", "Install build tools");
                    if (footerButton(row, label, ButtonStyle::Primary, theme::icon::kDownload, !app.busy()))
                        app.startInstallTools();
                    if (!launcher::os::kWindows &&
                        footerButton(row, tr("Instalar num terminal", "Install in a terminal"), ButtonStyle::Ghost,
                                     theme::icon::kCode, !app.busy(), false))
                        launcher::openTerminal(c["command"].str());
                }
                else if (footerButton(row, tr("Continuar", "Continue"), ButtonStyle::Primary, theme::icon::kChevronRight,
                                      ready && !cpuUnsupported(app) && !app.doctorCached))
                    shell.pinnedStep = -1;
                if (footerButton(row, app.doctorRunning ? tr("Verificando...", "Checking...") : tr("Verificar de novo", "Check again"),
                                 ButtonStyle::Ghost, theme::icon::kRefresh, !app.doctorRunning, false))
                    app.refresh();
                break;
            }
            default:
            {
                const launcher::Json &b = app.doctor["build"];
                const bool built = b["built"].boolean(), current = b["current"].boolean();
                const char *label = current ? tr("Compilar de novo", "Build again")
                                    : built ? tr("Atualizar a compilação", "Update the build")
                                            : tr("Compilar o jogo", "Build the game");
                if (footerButton(row, label, ButtonStyle::Primary, theme::icon::kRepair,
                                 !app.busy() && app.gameFilesReady() && app.doctorDone && !app.doctorCached && !app.doctorFailed()))
                    app.startBuild();
                if (footerButton(row, app.doctorRunning ? tr("Verificando...", "Checking...") : tr("Verificar de novo", "Check again"),
                                 ButtonStyle::Ghost, theme::icon::kRefresh, !app.doctorRunning, false))
                    app.refresh();
                break;
            }
            }
            // everything ready and Setup opened from Home: a way back, beside the step's own buttons
            if (shell.setupOpen && !setupNeeded(app) && footerButton(row, tr("Fechar##setup", "Close##setup"), ButtonStyle::Secondary))
            {
                shell.setupOpen = false;
                shell.pinnedStep = -1;
            }
        }
    }

    void drawFolderBody(Rect body, float &y)
    {
        App &app = *shell.app;
        const bool locked = app.busy() || app.gameRunning;
        Page p;
        p.table = {body.x, y, body.w, 0};
        p.y = y;
        const bool custom = app.buildCustom();

        p.section(tr("PASTA DO JOGO COMPILADO", "BUILD FOLDER"));
        if (p.info("#build-dir", tr("Local", "Location"), launcher::pathText(app.build), 0,
                   tr("PASTA DO JOGO COMPILADO", "BUILD FOLDER"),
                   std::string(tr("O jogo compilado, as configurações e os registros: de 1 a 3 GB. ",
                                  "The built game, its settings and logs: about 1 to 3 GB. ")) +
                       (custom ? tr("Escolhida por você. Clique para abrir.", "Chosen by you. Click to open it.")
                               : tr("A padrão. Clique para abrir.", "The default. Click to open it."))))
            launcher::openFolder(app.build);
        if (app.doctor.isObject())
        {
            const double need = app.doctor["folder"]["need_bytes"].num();
            std::string free = gigabytes(app.doctor["folder"]["free_bytes"].num()) + tr(" nesse disco", " on that drive");
            if (need >= 0.05 * 1024.0 * 1024.0 * 1024.0) // nothing left to build: no "about 0.0 GB"
                free += std::string(tr("  (a compilação precisa de cerca de ", "  (a build needs about ")) + gigabytes(need) + ")";
            p.info("#build-free", tr("Espaço livre", "Free space"), free);
        }
        if (p.action("#build-choose", tr("Escolher outra pasta", "Choose another folder"), tr("Escolher", "Choose"), !locked,
                     tr("OUTRA PASTA", "ANOTHER FOLDER"),
                     app.gameRunning ? tr("Feche o jogo para trocar.", "Quit the game to change it.")
                                     : tr("Compila o jogo em outro disco ou pasta. O que já está compilado não se perde.",
                                          "Builds the game on another drive or folder. What is already built is kept.")))
            chooseBuildDir(app.build.parent_path());
        if (custom && p.action("#build-default", tr("Voltar para a pasta padrão", "Back to the default folder"),
                               tr("Usar a padrão", "Use the default"), !locked))
        {
            app.startBuildDirCheck(app.root / "build");
            shell.awaitingBuildDir = true;
        }

        p.section(tr("PASTA DO PORT", "SOURCE FOLDER"));
        if (p.info("#root-dir", tr("Local", "Location"), launcher::pathText(app.root), 0, tr("PASTA DO PORT", "SOURCE FOLDER"),
                   tr("O launcher, os scripts e o código do port. Para mudar de lugar, mova a pasta inteira. Clique para abrir.",
                      "The launcher, its scripts and the port's code. Move it by moving the whole folder. Click to open it.")))
            launcher::openFolder(app.root);
        if (app.doctor.isObject() && !app.doctorCached)
        {
            const launcher::Json &m = app.doctor["memory"];
            p.info("#pc-memory", tr("Memória do PC", "PC memory"), m["message"].str(), m["ok"].boolean() ? Color(0) : theme::kAmber);
        }
        if (!app.doctorDone)
            p.info("#folder-checking", tr("Verificando este PC...", "Checking this PC..."), "");
        else if (app.doctorFailed())
            p.info("#folder-failed", tr("Não foi possível verificar", "Couldn't check"), "", theme::kRed,
                   tr("NÃO FOI POSSÍVEL VERIFICAR", "COULDN'T CHECK"), app.doctorError);
        else if (!app.doctorCached)
        {
            const launcher::Json &f = app.doctor["folder"];
            for (size_t i = 0; i < f["warnings"].size(); ++i)
                p.info("#folder-warn-" + std::to_string(i), tr("Vale corrigir", "Worth fixing"), f["warnings"][i]["message"].str(),
                       theme::kAmber, tr("VALE CORRIGIR", "WORTH FIXING"), f["warnings"][i]["message"].str());
        }
        y = p.y;
    }

    void drawSetup(Rect r)
    {
        App &app = *shell.app;
        const Rect area = r.inset(px(38), px(10));

        const int shown = std::clamp(shell.pinnedStep >= 0 ? shell.pinnedStep : autoStep(app), 0, kStepCount - 1);
        const char *labels[kStepCount] = {tr("PASTA", "FOLDER"), tr("ARQUIVOS DO JOGO", "GAME FILES"),
                                          tr("FERRAMENTAS", "BUILD TOOLS"), tr("COMPILAR", "BUILD")};
        int sel = shown;
        pageTabs({area.x, area.y, area.w, px(46)}, labels, kStepCount, sel);
        if (sel != shown)
        {
            shell.pinnedStep = sel;
            if (sel == kStepFolder)
                shell.folderSeen = true;
        }
        shell.step = sel;

        const float inspH = px(140), footH = px(56);
        const Rect inspR{area.x, area.bottom() - inspH, area.w, inspH};
        const Rect footR{area.x, inspR.y - footH - px(6), area.w, footH};
        const Rect tableR{area.x, area.y + px(52), area.w, footR.y - area.y - px(52)};

        Page p;
        p.table = tableR;
        p.y = tableR.y;
        p.badge = statusBadge(app, sel);
        const ui::Id scrollId = ui::id("#setup-scroll", sel);
        ui::beginScroll(scrollId, tableR);
        switch (sel)
        {
        case kStepFolder: folderPage(p); break;
        case kStepDisc: filesPage(app, p); break;
        case kStepTools: toolsPage(app, p); break;
        default: buildPage(app, p); break;
        }
        ui::endScroll(scrollId, p.y);
        // dragging files over the window: the list lights crimson
        if (sel == kStepDisc && platform::input.dragOver)
            outline(tableR, theme::kPink, px(2), 0);

        Rect row = footR.inset(0, px(8));
        stepFooter(app, sel, row);
        pagePanel(inspR, p.title, p.desc, p.badge);
    }
}
