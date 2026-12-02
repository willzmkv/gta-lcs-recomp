// Home ("JOGO" / "GAME" tab), laid out as the Vice City Stories launcher's: Liberty City at dusk behind everything
// (backdrop.cpp), the Liberty City Stories logo over JOGAR on the left, Toni standing mid-screen, the action stack on
// the right as the game's pause hub, and at the bottom the build folder's confirmation, the build's log or the status
// line. The logo and Toni come from the player's own copy (render/draw.cpp's candidates); before setup, a wordmark.
#include "shell.h"

#include "model/os.h"
#include "model/sound.h"
#include "model/system.h"
#include "platform/platform.h"

#include <cmath>
#include <filesystem>

namespace fs = std::filesystem;

namespace screens
{
    using namespace render;
    using core::mix;
    using core::rgb;
    using core::withAlpha;
    using ui::ButtonStyle;

    void drawHome(Rect r)
    {
        App &app = *shell.app;
        const double since = shell.mode == Mode::Home ? shell.modeSince : ui::state.time;
        const bool c64Active = shell.c64TerminalOpen ||
                               (app.task && (app.task->kind == "build" || app.task->kind == "auto_update" ||
                                             app.task->kind == "shader_cache"));

        // 0. Toni, standing mid-screen behind everything else, from the player's copy
        if (const ImageEntry &toni = imageInfo(ImageId::Character); toni.valid)
        {
            pushReveal(since, 0);
            const float h = std::min(r.h * 0.97f, px(820));
            const float w = h * toni.aspect;
            const float cx = r.x + r.w * (c64Active ? 0.50f : 0.55f);
            image({std::round(cx - w * 0.5f), r.bottom() - h, w, h}, ImageId::Character, {},
                  core::withAlpha(rgb(0xFFFFFF), c64Active ? 0.35f : 1.0f));
            // the bottom of the figure into the status line's shade
            gradient({r.x, r.bottom() - px(120), r.w, px(120)}, withAlpha(theme::kNight, 0), withAlpha(theme::kNight, 0.75f));
            popReveal();
        }

        // 1. Left: the Liberty City Stories logo over JOGAR
        const float leftX = r.x + std::max(px(56), r.w * 0.075f);
        const float logoY = r.y + (c64Active ? px(6) : std::max(px(18), r.h * 0.04f));
        Rect logoRect{leftX, logoY, px(280), px(200)};

        pushReveal(since, 0);
        if (const ImageEntry &logo = imageInfo(ImageId::GameLogo); logo.valid)
        {
            // the logo's own proportions inside its box, top left
            const float w = std::min(logoRect.w, logoRect.h * logo.aspect);
            logoRect = {leftX, logoY, w, w / logo.aspect};
            image(logoRect, ImageId::GameLogo);
        }
        else
        {
            // before setup: the title set in the game menus' Oswald (no Rockstar mark: that comes from the player's copy)
            const float big = px(58);
            ui::label(kFontDisplay, px(17), {leftX + px(3), logoY + px(10), logoRect.w, px(22)}, theme::kDim, "GRAND THEFT AUTO");
            drawText(kFontDisplay, big, leftX, logoY + px(36) + metrics(kFontDisplay, big).ascent, theme::kText, "LIBERTY CITY");
            drawText(kFontDisplay, big, leftX, logoY + px(36) + big * 1.02f + metrics(kFontDisplay, big).ascent, theme::kPink, "STORIES");
            logoRect.h = px(36) + big * 2.1f;
        }
        popReveal();

        // Primary CTA: JOGAR / PLAY GAME
        const Rect playRect{leftX + px(2), logoRect.bottom() + px(18), px(248), px(58)};
        pushReveal(since, 1);
        if (app.gameRunning)
        {
            const double played = ui::state.wall - app.gameStart;
            const std::string playText = std::string(tr("RODANDO • ", "RUNNING • ")) + duration(played);
            ui::playGameButton(playText, playRect, theme::icon::kPlayFilled, false);
            ui::wakeAt(std::floor(ui::state.wall) + 1.0);
        }
        else
        {
            const std::string playLabel = std::string(tr("JOGAR", "PLAY GAME")) + "##home-play";
            if (shell.options.demo == "hoverplay")
            {
                ui::Widget &pw = ui::widget(ui::id(playLabel));
                pw.hover = 1.0f;
                pw.fresh = false;
                ui::state.time = 0.42;
            }
            const bool clickedPlay = ui::playGameButton(playLabel, playRect, theme::icon::kPlayFilled, !app.busy());
            const bool enterPressed = platform::input.key(platform::kKeyEnter) && !ui::state.focusVisible &&
                                      ui::inputAllowed() && !shell.buildConfirmOpen;
            if ((clickedPlay || enterPressed) && !app.busy())
            {
                std::error_code ec;
                const bool hasExe = fs::is_regular_file(app.root / launcher::os::kGameExe, ec) ||
                                    fs::is_regular_file(app.build / "bin" / "Release" / launcher::os::kGameExe, ec);
                if (!app.gameFilesReady())
                {
                    toast(tr("Selecione a base Android (.apk/.obb) e o pacote iPad (GTALcs.ipa) primeiro.",
                             "Select both Android (.apk/.obb) and iPad (GTALcs.ipa) game files first."),
                          theme::kAmber);
                    openSetup(kStepDisc);
                }
                else if (hasExe)
                {
                    play(app);
                }
                else
                {
                    chooseInstallDirForBuild();
                }
            }
        }
        popReveal();

        // 2. Right: the action stack, six rows as the game's pause hub (PT-BR / EN)
        const float btnW = px(236);
        const float btnH = c64Active ? px(44) : px(50);
        const float btnGap = c64Active ? px(4) : px(6);
        const float btnX = r.right() - btnW - px(24);
        const float stackH = btnH * 6 + btnGap * 5;
        const float btnY0 = c64Active ? (r.y + px(12)) : std::max(r.y + px(22), r.y + (r.h - stackH) * 0.34f);

        // Button 1: SELECT GAME / SELECIONAR JOGO (opens Dual-Source Frankenstein panel)
        pushReveal(since, 2);
        {
            const Rect b1{btnX, btnY0, btnW, btnH};
            if (ui::rockstarButton("#rockstar-select-game", b1, theme::icon::kFolder,
                                   tr("SELECIONAR", "SELECT"), tr("JOGO", "GAME"), !app.busy()))
            {
                if (platform::input.shift)
                    chooseBuildDir(app.build);
                else
                    openSetup(kStepDisc);
            }
            const std::string tip1 =
                std::string("Android: ") + (app.gameFiles.android.ok ? "OK" : tr("FALTANDO", "MISSING")) +
                "  |  iPad (.ipa): " + (app.gameFiles.ipad.ok ? "OK" : tr("FALTANDO", "MISSING"));
            ui::tooltip(ui::id("#rockstar-select-game"), b1, tip1);
        }
        popReveal();

        // Button 2: BUILD GAME / COMPILAR JOGO
        pushReveal(since, 3);
        {
            const Rect b2{btnX, btnY0 + (btnH + btnGap) * 1, btnW, btnH};
            if (ui::rockstarButton("#rockstar-build-game", b2, theme::icon::kCrossedTools,
                                   tr("COMPILAR", "BUILD"), tr("JOGO", "GAME"), !app.busy()))
            {
                if (!app.gameFilesReady())
                {
                    toast(tr("Verifique os arquivos Android e iPad antes de compilar.",
                             "Verify both Android and iPad files before building."),
                          theme::kAmber);
                    openSetup(kStepDisc);
                }
                else
                {
                    chooseInstallDirForBuild();
                }
            }
            ui::tooltip(ui::id("#rockstar-build-game"), b2,
                        tr("Compilar o executável nativo de GTA: Liberty City Stories (lcs.exe)",
                           "Build the native GTA: Liberty City Stories executable (lcs.exe)"));
        }
        popReveal();

        // Button 3: UPDATE BUILD / ATUALIZAR BUILD
        pushReveal(since, 4);
        {
            const Rect b3{btnX, btnY0 + (btnH + btnGap) * 2, btnW, btnH};
            if (ui::rockstarButton("#rockstar-update-build", b3, theme::icon::kSync,
                                   tr("ATUALIZAR", "UPDATE"), tr("BUILD", "BUILD"), !app.busy()))
            {
                shell.buildConfirmOpen = false;
                shell.c64TerminalOpen = true;
                app.startAutoUpdateBuild();
            }
            ui::tooltip(ui::id("#rockstar-update-build"), b3,
                        tr("Atualizar e recompilar a build nativa de GTA: Liberty City Stories",
                           "Update and rebuild the native GTA: Liberty City Stories executable"));
        }
        popReveal();

        // Button 4: SHADER CACHE / CACHE DE SHADERS
        pushReveal(since, 5);
        {
            const Rect b4{btnX, btnY0 + (btnH + btnGap) * 3, btnW, btnH};
            if (ui::rockstarButton("#rockstar-shader-cache", b4, theme::icon::kChip,
                                   tr("CACHE DE", "SHADER"), tr("SHADERS", "CACHE"),
                                   !app.busy() && !app.gameRunning && !app.benchRunning()))
            {
                shell.buildConfirmOpen = false;
                shell.c64TerminalOpen = true;
                app.startShaderCacheBuild();
            }
            ui::tooltip(ui::id("#rockstar-shader-cache"), b4,
                        tr("Compilar os shaders do jogo antes de jogar (o tour do benchmark, sem janela): menos engasgadas na primeira vez",
                           "Compile the game's shaders before playing (the benchmark tour, unseen): fewer first-time hitches"));
        }
        popReveal();

        // Button 5: CONFIGURATION / CONFIGURAÇÕES
        pushReveal(since, 6);
        {
            const Rect b5{btnX, btnY0 + (btnH + btnGap) * 4, btnW, btnH};
            if (ui::rockstarButton("#rockstar-config", b5, theme::icon::kSettings,
                                   tr("CONFIGURAÇÕES", "CONFIGURATION"), "", true))
            {
                shell.tab = Tab::Settings;
                shell.tabSince = ui::state.time;
            }
            ui::tooltip(ui::id("#rockstar-config"), b5,
                        tr("Abrir menu de opções gráficas, mundo, população e áudio",
                           "Open graphics, world, population and audio options menu"));
        }
        popReveal();

        // Button 6: ADD TO STEAM / ADICIONAR À STEAM
        pushReveal(since, 7);
        {
            const Rect b6{btnX, btnY0 + (btnH + btnGap) * 5, btnW, btnH};
            if (ui::rockstarButton("#rockstar-steam", b6, theme::icon::kSteam,
                                   tr("ADICIONAR À", "ADD TO"), "STEAM", !app.busy()))
            {
                std::string msg;
                const bool ok = app.addToSteam(msg);
                toast(msg, ok ? theme::kTeal : theme::kRed);
            }
            ui::tooltip(ui::id("#rockstar-steam"), b6,
                        tr("Adicionar o launcher à Steam com Grid, Hero, Logo e Ícone pré-configurados",
                           "Add the launcher to Steam with pre-configured Grid, Hero, Logo and Icon artwork"));
        }
        popReveal();

        // 3. Bottom Area: Build Confirmation Bar OR Vice City C64 Terminal OR Default Footer
        if (c64Active)
        {
            const float termH = px(198);
            const Rect termR{r.x + px(24), r.bottom() - termH - px(12), r.w - px(48), termH};

            std::deque<std::string> emptyLog;
            const std::deque<std::string> &logLines = (app.task && !app.task->log.empty()) ? app.task->log : emptyLog;

            float prog = 0.0f;
            std::string statusStr = tr("EXECUTANDO PIPELINE...", "RUNNING PIPELINE...");
            bool finished = false;
            if (app.task)
            {
                finished = app.task->finished;
                if (app.task->total > 0)
                {
                    prog = float(app.task->done) / float(app.task->total);
                    const int pct = std::clamp(int(std::round(prog * 100.0f)), 0, 100);
                    statusStr = "[" + std::to_string(pct) + "%]";
                }
                else if (finished)
                {
                    prog = 1.0f;
                    statusStr = app.task->ok() ? tr("[CONCLUÍDO]", "[COMPLETE]") : tr("[ERRO]", "[FAILED]");
                }
            }

            bool closeClicked = false;
            ui::c64TerminalView(ui::id("#home-c64-terminal"), termR, logLines, statusStr, prog, finished, &closeClicked);
            if (closeClicked)
            {
                if (app.busy())
                    app.cancelTask();
                else
                    app.dismissTask();
                shell.c64TerminalOpen = false;
            }
        }
        else if (shell.buildConfirmOpen)
        {
            const float barH = px(74);
            const Rect barR{r.x + px(24), r.bottom() - barH - px(16), r.w - px(48), barH};
            shadow(barR.offset(0, px(5)), theme::shade(0.75f), px(16), px(3));
            rectEx(barR, withAlpha(theme::kBase, 0.97f), withAlpha(theme::kBase, 0.97f), px(3), theme::ink(0.12f), ui::hairline());
            rect({barR.x, barR.y, barR.w, px(2)}, theme::kPink);

            const fs::path targetDir = shell.stagedBuildDir.empty() ? app.build : shell.stagedBuildDir;
            ui::label(kFontDisplay, px(15.0f), {barR.x + px(20), barR.y + px(10), barR.w * 0.55f, px(22)},
                      theme::kText, tr("PASTA DE INSTALAÇÃO DO JOGO", "GAME INSTALL FOLDER"));
            ui::label(kFontMono, px(12.5f), {barR.x + px(20), barR.y + px(36), barR.w * 0.54f, px(24)},
                      theme::kDim, launcher::pathText(targetDir));

            const float cancelW = px(96);
            const float confirmW = px(176);
            const float changeW = px(126);
            const float btnY = barR.cy() - px(19);
            const Rect cancelR{barR.right() - px(16) - cancelW, btnY, cancelW, px(38)};
            const Rect confirmR{cancelR.x - px(10) - confirmW, btnY, confirmW, px(38)};
            const Rect changeR{confirmR.x - px(10) - changeW, btnY, changeW, px(38)};

            if (ui::button(tr("Alterar pasta", "Change folder"), changeR, ButtonStyle::Secondary))
            {
                chooseInstallDirForBuild();
            }
            if (ui::button(tr("CONFIRMAR BUILD", "CONFIRM BUILD"), confirmR, ButtonStyle::Primary, theme::icon::kPlayFilled))
            {
                shell.buildConfirmOpen = false;
                shell.c64TerminalOpen = true;
                sound::play(sound::Sfx::Play);
                app.startBuildTo(targetDir);
            }
            if (ui::button(tr("Cancelar", "Cancel"), cancelR, ButtonStyle::Ghost))
            {
                shell.buildConfirmOpen = false;
                sound::play(sound::Sfx::Back);
            }
        }
        else
        {
            pushReveal(since, 6);
            const float infoY = r.bottom() - px(52);
            const float iconCx = r.x + px(36);
            const float iconCy = infoY + px(20);
            const Rect infoHit{r.x + px(22), infoY, px(420), px(40)};
            const ui::Interaction infoIn = ui::interact(ui::id("#home-info-footer"), infoHit, false);

            ui::icon(theme::icon::kInfo, px(20), iconCx, iconCy, mix(theme::kText, theme::kPinkHi, infoIn.w->hover));

            const float textX = r.x + px(54);
            ui::label(kFontSemibold, px(13.5f), {textX, infoY + px(2), px(460), px(20)}, theme::kText,
                      "Grand Theft Auto: Liberty City Stories (PC)");

            const std::string version = app.sourceVersion.empty() ? std::string("?") : app.sourceVersion;
            std::string subLine = std::string(tr("Port nativo para PC  •  Versão ", "Native PC port  •  Version ")) + version;
            if (app.gameFilesReady())
                subLine += tr("  •  Android + iPad prontos", "  •  Android + iPad ready");
            else
                subLine += tr("  •  Arquivos pendentes", "  •  Files pending");
            ui::label(kFontBody, px(12.0f), {textX, infoY + px(21), std::min(px(640), r.right() - textX - px(16)), px(18)}, theme::kFaint, subLine);

            if (infoIn.clicked)
            {
                shell.tab = Tab::About;
                shell.tabSince = ui::state.time;
            }
            popReveal();
        }
    }
}
