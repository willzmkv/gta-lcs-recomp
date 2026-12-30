// The pages behind the top tabs, in the game menu's language (sub-tab chips, rows with hairlines, the white
// selection, a description panel with this PC's real numbers under each): MODS (drawMods), CONTROLES (drawControls),
// CONFIGURAÇÕES (drawConfig) and SOBRE (drawAbout), plus the slide-over sheets (drawSheets).
#include "shell.h"

#include "model/controls_ini.h"
#include "settings/settings_io.h"
#include "model/perf.h"

#include "model/os.h"
#include "model/shader_cache.h"
#include "model/sound.h"
#include "model/system.h"
#include "platform/platform.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <fstream>

namespace fs = std::filesystem;

namespace screens
{
    using namespace render;
    using core::alphaOf;
    using core::mix;
    using core::rgb;
    using core::withAlpha;
    using ui::ButtonStyle;

    namespace
    {
        int indexInList(int value, const int *list, int count, int fallbackIdx = 0)
        {
            for (int i = 0; i < count; ++i)
                if (list[i] == value)
                    return i;
            return fallbackIdx;
        }

        // the page's sub-tabs: a row of the game menus' slanted chips (ui::vcSubTab)
        void drawVcCategoryBar(Rect barR, const char *const *labels, int count, int &activeTab)
        {
            if (activeTab < 0 || activeTab >= count)
                activeTab = 0;
            const float cellW = std::floor(barR.w / float(std::max(1, count)));
            for (int i = 0; i < count; ++i)
            {
                const float x = barR.x + float(i) * cellW;
                const float w = (i + 1 == count) ? (barR.right() - x) : cellW;
                const Rect cell{x, barR.y, w, barR.h};
                const std::string idStr = std::string("#vc-subtab-") + std::to_string(i) + "-" + labels[i];
                if (ui::vcSubTab(idStr, cell, labels[i], activeTab == i))
                    activeTab = i;
            }
        }

        // The rows carry their own hairlines (ui::vcActionRow and friends); below the last one the table stays open
        // down to the inspector. Kept for the callers' row count.
        void fillRemainingVcStripes(Rect tableR, float currentY, float rowH, int &rowIdx)
        {
            while (currentY + px(8) < tableR.bottom())
            {
                currentY += std::min(rowH, tableR.bottom() - currentY);
                ++rowIdx;
            }
        }

        struct VcOptionInspector
        {
            std::string title;
            std::string desc;
            std::string badge;
        };

        // how long ago a Unix time was, in words
        std::string agoText(long long when)
        {
            const long long s = std::max<long long>(0, (long long)std::time(nullptr) - when);
            char buf[64];
            if (s < 120)
                return tr("agora há pouco", "just now");
            if (s < 3600)
                std::snprintf(buf, sizeof(buf), tr("há %lld min", "%lld min ago"), s / 60);
            else if (s < 86400)
                std::snprintf(buf, sizeof(buf), tr("há %lld h", "%lld h ago"), s / 3600);
            else
                std::snprintf(buf, sizeof(buf), tr("há %lld dias", "%lld days ago"), s / 86400);
            return buf;
        }

        // Under each page: what the hovered option does (as the game menu's description column), and below it what the
        // game will take from this PC with these settings - its frame rate, its share of the processor and the graphics
        // card, its memory - measured by the "Measure performance" benchmark (or the last time it was played), else
        // estimated (launcher::perf::expected).
        void drawVcInspectorPanel(Rect panelR, const VcOptionInspector &info, bool gauges = true)
        {
            rect(panelR, withAlpha(theme::kBase, 0.94f));
            rect({panelR.x, panelR.y, panelR.w, px(2)}, theme::kPink);

            const float topH = px(64);
            const Rect topR{panelR.x, panelR.y + px(2), panelR.w, topH};

            const float padL = topR.x + px(18);
            const std::string badge = ui::upper(info.badge);
            const float badgeW = badge.empty() ? 0.0f : (measure(kFontDisplay, px(12.5f), badge) + px(26));
            const Rect titleR{padL, topR.y + px(8), topR.w - px(36) - badgeW, px(22)};
            ui::label(kFontDisplay, px(15.0f), titleR, theme::kText, ui::upper(info.title), ui::Align::Left);

            if (!badge.empty())
            {
                // the game menus' slanted chip
                const Rect badgeR{topR.right() - badgeW - px(14), topR.y + px(9), badgeW, px(21)};
                const float lean = badgeR.h * 0.30f;
                const float q[8] = {badgeR.x + lean, badgeR.y, badgeR.right(), badgeR.y, badgeR.right() - lean, badgeR.bottom(), badgeR.x, badgeR.bottom()};
                quad(q, theme::kPink);
                ui::label(kFontDisplay, px(12.5f), badgeR, theme::kOnPink, badge, ui::Align::Centre);
            }

            if (!gauges) // Setup: what the step means, whole, where the settings pages have the PC's numbers
            {
                ui::paragraph(kFontBody, px(14.0f), {padL, topR.y + px(36), topR.w - px(36), 0}, theme::kDim, info.desc);
                return;
            }

            const Rect descR{padL, topR.y + px(34), topR.w - px(32), px(22)};
            ui::label(kFontBody, px(13.0f), descR, theme::kDim, info.desc, ui::Align::Left);

            const float divY = topR.bottom();
            rect({panelR.x + px(18), divY, panelR.w - px(36), 1}, theme::ink(0.10f));
            const Rect botR{panelR.x, divY + 1, panelR.w, panelR.bottom() - (divY + 1)};

            // what the game will take from this PC with these settings: measured, or estimated until it is
            App &app = *shell.app;
            const launcher::perf::Live live = launcher::perf::live();
            const launcher::perf::Expected ex =
                launcher::perf::expected(app.gameConfig.s, app.root, platform::window.refreshHz);
            ui::wakeAt(ui::state.wall + 1.0); // the run's seconds and the PC's parts arrive over time

            struct Gauge
            {
                std::string name, value, sub;
                float frac; // < 0: no bar
            };
            const char *approx = ex.measured ? "" : "~";
            char buf[200];
            Gauge g[4];
            char sub[200];
            const float target = app.gameConfig.s.display_fps > 0 ? float(app.gameConfig.s.display_fps) : 144.0f;
            std::snprintf(buf, sizeof(buf), "%s%.0f FPS", approx, ex.fps);
            std::snprintf(sub, sizeof(sub), "1%% low %s%.0f  ·  %.1f ms%s", approx, ex.low1, ex.frameMs,
                          ex.capped ? tr("  ·  no limite", "  ·  at the cap") : "");
            g[0] = {tr("DESEMPENHO", "PERFORMANCE"), buf, sub, core::clamp01(ex.fps / target)};
            std::snprintf(buf, sizeof(buf), "%s%.0f%%", approx, ex.cpuPct);
            g[1] = {tr("PROCESSADOR", "PROCESSOR"), buf, live.cpuName.empty() ? std::string("—") : live.cpuName,
                    core::clamp01(ex.cpuPct / 100.0f)};
            std::snprintf(buf, sizeof(buf), "%s%.0f%%", approx, ex.gpuPct);
            g[2] = {tr("PLACA DE VÍDEO", "GRAPHICS CARD"), buf, live.gpuName.empty() ? std::string("—") : live.gpuName,
                    core::clamp01(ex.gpuPct / 100.0f)};
            std::snprintf(buf, sizeof(buf), "%s%.1f GB", approx, ex.ramGb);
            std::snprintf(sub, sizeof(sub), "%s %s%.1f GB", tr("vídeo", "video"), approx, ex.vramGb);
            g[3] = {tr("MEMÓRIA", "MEMORY"), buf, sub, live.ramTotalGb > 0 ? core::clamp01(float(ex.ramGb / live.ramTotalGb)) : -1.0f};

            // on the right: where the numbers come from, and the button that measures them
            const float sideW = px(210);
            const Rect sideR{botR.right() - sideW - px(18), botR.y + px(8), sideW, botR.h - px(12)};
            rect({sideR.x - px(12), botR.y + px(12), 1, botR.h - px(24)}, theme::ink(0.10f));
            std::string source;
            if (app.benchRunning())
            {
                const int secs = int(ui::state.wall - app.benchStart + 0.5);
                std::snprintf(buf, sizeof(buf), tr("medindo em segundo plano... %d s", "measuring in the background... %d s"), secs);
                source = buf;
            }
            else if (ex.measured)
                source = std::string(tr("medido ", "measured ")) + agoText(ex.measuredAt);
            else if (ex.fromThisPc)
                source = tr("estimado pela medição deste PC", "estimated from this PC's run");
            else
                source = tr("estimado pelo PC de referência", "estimated from the reference PC");
            const launcher::perf::Session &bench = launcher::perf::benchResult(app.root);
            if (!app.benchRunning() && !bench.error.empty() && !ex.measured)
                source = tr("a última medição não conseguiu entrar no jogo", "the last measurement couldn't get into the game");
            ui::label(kFontBody, px(11.5f), {sideR.x, sideR.y + px(30), sideR.w, px(18)}, theme::kFaint, source, ui::Align::Left);
            if (app.benchRunning())
            {
                const float t = core::clamp01(float((ui::state.wall - app.benchStart) / 85.0));
                const Rect barR{sideR.x, sideR.y + px(4), sideR.w, px(22)};
                rect(barR, theme::ink(0.08f), px(3));
                rect({barR.x, barR.y, std::max(px(3), barR.w * t), barR.h}, withAlpha(theme::kPink, 0.85f), px(3));
                ui::label(kFontDisplay, px(13.0f), barR, theme::kText, tr("MEDINDO DESEMPENHO", "MEASURING"), ui::Align::Centre);
                ui::keepAnimating();
            }
            else if (ui::button(tr("Medir desempenho", "Measure performance"), {sideR.x, sideR.y + px(2), sideR.w, px(26)},
                                ex.measured ? ui::ButtonStyle::Secondary : ui::ButtonStyle::Primary, 0,
                                !app.gameRunning && !app.busy(), px(12.0f)))
            {
                std::string err;
                if (app.startBenchmark(err))
                    toast(tr("Medindo o jogo em segundo plano: cerca de um minuto e meio, sem janela e sem som.",
                             "Measuring the game in the background: about a minute and a half, no window, no sound."),
                          theme::kTeal);
                else if (!err.empty())
                    toast(err, theme::kRed);
            }

            const float gap = px(20);
            const float gaugesW = sideR.x - px(24) - (botR.x + px(18));
            const float colW = std::floor((gaugesW - gap * 3.0f) / 4.0f);
            for (int i = 0; i < 4; ++i)
            {
                const float cx = botR.x + px(18) + float(i) * (colW + gap);
                const Rect cR{cx, botR.y + px(9), colW, botR.h - px(12)};
                if (i > 0)
                    rect({std::floor(cx - gap * 0.5f), botR.y + px(12), 1, botR.h - px(24)}, theme::ink(0.10f));
                const float valueW = measure(kFontDisplay, px(15.0f), g[i].value);
                ui::label(kFontDisplay, px(12.5f), {cR.x, cR.y + px(1), cR.w - valueW - px(6), px(20)}, theme::kDim, g[i].name,
                          ui::Align::Left);
                ui::label(kFontDisplay, px(15.0f), {cR.right() - valueW, cR.y, valueW, px(20)}, theme::kText, g[i].value,
                          ui::Align::Right);
                const Rect barR{cR.x, cR.y + px(27), cR.w, px(5)};
                if (g[i].frac >= 0)
                {
                    rect(barR, theme::ink(0.12f));
                    if (g[i].frac > 0.002f)
                        rect({barR.x, barR.y, std::max(px(2), std::round(barR.w * g[i].frac)), barR.h},
                             ex.measured ? theme::kPink : withAlpha(theme::kPink, 0.65f));
                }
                ui::label(kFontBody, px(11.5f), {cR.x, barR.bottom() + px(7), cR.w, px(18)}, theme::kFaint, g[i].sub,
                          ui::Align::Left);
            }
        }
    }

    void pageTabs(Rect bar, const char *const *labels, int count, int &active)
    {
        drawVcCategoryBar(bar, labels, count, active);
    }

    void pagePanel(Rect r, std::string_view title, std::string_view desc, std::string_view badge)
    {
        drawVcInspectorPanel(r, {std::string(title), std::string(desc), std::string(badge)}, false);
    }

    // =================================================================================================================
    // TAB 2: MODS — Classic 1980s GTA: Vice City Menu Style
    // Layout requested by user: [BOTÃO DE LIGA/DESLIGA] - [NOME DO MOD] - [SLIDER ROSA] on the same page
    // =================================================================================================================
    void drawMods(Rect r)
    {
        App &app = *shell.app;
        launcher::GameConfig &cfg = app.gameConfig;
        const Rect area = r.inset(px(38), px(10));

        const char *subTabs[3] = {
            tr("TODOS OS MODS", "ALL MODS"),
            tr("COMPATÍVEIS", "COMPATIBLE"),
            tr("INCOMPATÍVEIS", "INCOMPATIBLE"),
        };
        const Rect tabBar{area.x, area.y, area.w, px(46)};
        drawVcCategoryBar(tabBar, subTabs, 3, shell.modsSubTab);

        const float inspH = px(140);
        const Rect inspR{area.x, area.bottom() - inspH, area.w, inspH};
        const Rect tableR{area.x, tabBar.bottom() + px(6), area.w, inspR.y - tabBar.bottom() - px(12)};

        int compatTotal = 0, incompatTotal = 0, activeTotal = 0;
        for (const auto &m : cfg.mods)
        {
            if (m.compat == launcher::ModCompat::Incompatible)
                ++incompatTotal;
            else
            {
                ++compatTotal;
                if (m.enabled)
                    ++activeTotal;
            }
        }

        VcOptionInspector inspector{
            tr("GERENCIADOR DE MODS & PRIORIDADES (MODLOADER)", "MODLOADER & PRIORITY MANAGER"),
            tr("Use o botão à esquerda para ligar/desligar o mod e arraste o slider à direita para ajustar a prioridade (1..100).",
               "Use the left toggle button to enable/disable a mod and drag the slider on the right to set priority (1..100)."),
            tr("BOTÃO LIGA/DESLIGA  •  MOD  •  SLIDER", "TOGGLE  •  MOD NAME  •  SLIDER"),
        };

        const ui::Id scrollId = ui::id("#vc-mods-scroll", shell.modsSubTab);
        ui::beginScroll(scrollId, tableR);
        float y = tableR.y;
        const float rowH = px(44);
        int rowIdx = 0;

        // Global ModLoader switch & HD Texture switch at the top of the page
        if (shell.modsSubTab != 2)
        {
            {
                int enIdx = cfg.s.mods_enabled ? 1 : 0;
                bool hov = false;
                if (ui::vcCycleRow("#mod-opt-master", {tableR.x, y, tableR.w, rowH}, rowIdx++,
                                   tr("Mod Loader Global", "Global Mod Loader"),
                                   {tr("Desligado", "Off"), tr("Ligado", "On")}, enIdx, &hov))
                {
                    cfg.s.mods_enabled = enIdx;
                    app.saveGameConfig();
                }
                if (hov)
                {
                    inspector.title = tr("MOD LOADER GLOBAL", "GLOBAL MOD LOADER");
                    inspector.desc = tr("Ativa ou desativa o carregamento de todas as pastas de mods dentro de modloader/ ao iniciar o jogo.",
                                        "Enables or disables loading all mod folders inside modloader/ when launching the game.");
                    inspector.badge = cfg.s.mods_enabled ? tr("ATIVO", "ENABLED") : tr("DESATIVADO", "DISABLED");
                }
                y += rowH;
            }
            if (cfg.hasTextureMods())
            {
                int texIdx = cfg.s.texture_replacements ? 1 : 0;
                bool hov = false;
                if (ui::vcCycleRow("#mod-opt-tex", {tableR.x, y, tableR.w, rowH}, rowIdx++,
                                   tr("Texturas dos mods", "Mod textures"),
                                   {tr("Desligado", "Off"), tr("Ligado", "On")}, texIdx, &hov))
                {
                    cfg.s.texture_replacements = texIdx;
                    app.saveGameConfig();
                }
                if (hov)
                {
                    inspector.title = tr("TEXTURAS DOS MODS", "MOD TEXTURES");
                    inspector.desc = tr("Permite substituir texturas originais do PS2 por pacotes de texturas HD em alta resolução.",
                                        "Allows replacing original PS2 textures with high-resolution PNG or DDS texture packs.");
                    inspector.badge = tr("IMPACTO GPU: +4%  •  STREAMING: +2.0 MB", "GPU COST: +4%  •  STREAMING: +2.0 MB");
                }
                y += rowH;
            }
        }

        if (shell.modsSubTab != 2) // the executions: a mod the player downloads, installed by the launcher
        {
            const bool there = cfg.executionsMod, busy = app.installingExecutions(), waits = app.settings.awaitExecutions;
            bool hov = false;
            const Rect rowR{tableR.x, y, tableR.w, rowH};
            const char *title = tr("Execuções (mod Ultra Violence)", "Executions (Ultra Violence mod)");
            if (there)
            {
                int on = cfg.s.executions ? 1 : 0;
                if (ui::vcCycleRow("#mod-exec", rowR, rowIdx++, title, {tr("Desligado", "Off"), tr("Ligado", "On")}, on, &hov))
                {
                    cfg.s.executions = on;
                    app.saveGameConfig();
                }
            }
            else if (ui::vcActionRow("#mod-exec-get", rowR, rowIdx++, title,
                                     busy    ? tr("Instalando", "Installing")
                                     : waits ? tr("Aguardando o download", "Waiting for the download")
                                             : tr("< Baixar >", "< Download >"),
                                     0, &hov) &&
                     !busy)
                app.enableExecutions();
            if (hov)
            {
                inspector.title = tr("EXECUÇÕES", "EXECUTIONS");
                inspector.desc = there ? tr("Por trás de alguém desprevenido, segure a mira e ataque de perto.",
                                            "Behind somebody who suspects nothing, keep your aim on them and attack up close.")
                                 : waits ? tr("Baixe o arquivo na página que abriu. Quando ele chegar em Downloads, o launcher instala sozinho. Clique para abrir a página de novo.",
                                              "Download the file from the page that opened. Once it is in Downloads, the launcher installs it by itself. Click to open the page again.")
                                         : tr("Abre a página do mod no ModDB. Baixe o arquivo e volte: o launcher o encontra em Downloads e instala sozinho.",
                                              "Opens the mod's page on ModDB. Download the file and come back: the launcher finds it in Downloads and installs it by itself.");
                inspector.badge = there ? tr("INSTALADO", "INSTALLED") : tr("CONTEÚDO VIOLENTO, DE FÃS", "VIOLENT FAN CONTENT");
            }
            y += rowH;
            {
                // the port's own, no mod needed; the same mod's name brings people here
                int on = cfg.s.dismemberment ? 1 : 0;
                bool over = false;
                if (ui::vcCycleRow("#mod-gore", {tableR.x, y, tableR.w, rowH}, rowIdx++, tr("Desmembramento", "Dismemberment"),
                                   {tr("Desligado", "Off"), tr("Ligado", "On")}, on, &over))
                {
                    cfg.s.dismemberment = on;
                    app.saveGameConfig();
                }
                if (over)
                {
                    inspector.title = tr("DESMEMBRAMENTO", "DISMEMBERMENT");
                    inspector.desc = tr("Cabeças e membros são arrancados por tiros, lâminas e explosões. Já vem no jogo: não precisa baixar nada.",
                                        "Heads and limbs come off to shots, blades and explosions. It is part of the game: there is nothing to download.");
                    inspector.badge = cfg.s.dismemberment ? tr("ATIVO", "ENABLED") : tr("DESATIVADO", "DISABLED");
                }
                y += rowH;
            }
        }

        // Unified Mod rows: [BOTÃO DE TOGGLE] - [NOME DO MOD] - [SLIDER ROSA]
        int shownMods = 0;
        for (size_t i = 0; i < cfg.mods.size(); ++i)
        {
            launcher::ModEntry &m = cfg.mods[i];
            const bool isIncompat = (m.compat == launcher::ModCompat::Incompatible);
            if (shell.modsSubTab == 1 && isIncompat)
                continue;
            if (shell.modsSubTab == 2 && !isIncompat)
                continue;

            ++shownMods;
            bool hov = false;
            const Rect rowR{tableR.x, y, tableR.w, rowH};
            if (isIncompat)
            {
                const std::string rightTag = tr("Incompatível (x86)", "Incompatible (x86)");
                ui::vcActionRow("#mod-inc-" + m.key, rowR, rowIdx++, m.folderName, rightTag, theme::kRed, &hov, true);
                if (hov)
                {
                    inspector.title = m.folderName + tr(" — INCOMPATÍVEL", " — INCOMPATIBLE");
                    inspector.desc = m.summary + " • " + m.detail;
                    inspector.badge = tr("INCOMPATÍVEL", "INCOMPATIBLE");
                }
            }
            else
            {
                const std::string compatTag = (m.compat == launcher::ModCompat::Partial)
                                                  ? tr("  •  Parcial", "  •  Partial")
                                                  : tr("  •  Compatível", "  •  Compatible");
                const std::string title = m.folderName + compatTag;
                if (ui::vcModRow("#mod-row-" + m.key, rowR, rowIdx++, m.enabled,
                                 title, m.priority, 1, 100, 1, "",
                                 &hov, cfg.s.mods_enabled != 0))
                {
                    cfg.modStates[m.key] = m.enabled ? 1 : 0;
                    app.saveGameConfig();
                }
                if (hov)
                {
                    inspector.title = m.folderName + (m.enabled ? tr(" — MOD ATIVO", " — ACTIVE MOD")
                                                                : tr(" — MOD DESATIVADO", " — MOD DISABLED"));
                    inspector.desc = m.summary + " • " +
                                     tr("A prioridade maior no slider prevalece quando dois mods trocam o mesmo arquivo.",
                                        "The higher slider priority wins when two mods replace the same file.");
                    char bbuf[96];
                    std::snprintf(bbuf, sizeof(bbuf),
                                  app.isPt() ? "PRIORIDADE: %d" : "PRIORITY: %d",
                                  m.priority);
                    inspector.badge = bbuf;
                }
            }
            y += rowH;
        }

        if (shownMods == 0)
        {
            ui::vcActionRow("#mod-empty", {tableR.x, y, tableR.w, rowH}, rowIdx++,
                            tr("Nenhum mod encontrado nesta categoria",
                               "No mods found in this category"),
                            "", theme::kFaint);
            y += rowH;
        }

        // Standard Vice City bottom table actions
        {
            bool hov = false;
            if (ui::vcActionRow("#mod-open-dir", {tableR.x, y, tableR.w, rowH}, rowIdx++,
                                tr("Abrir pasta de mods", "Open mods folder"),
                                tr("< Abrir Pasta >", "< Open Folder >"), 0, &hov))
            {
                std::error_code ec;
                fs::create_directories(app.root / "modloader", ec);
                launcher::openFolder(app.root / "modloader");
            }
            if (hov)
            {
                inspector.title = tr("PASTA DE MODS", "MODS DIRECTORY");
                inspector.desc = tr("Abre a pasta modloader no Windows Explorer para instalar novas pastas de mods.",
                                    "Opens the modloader folder in Windows Explorer to install new mod folders.");
                inspector.badge = tr("EXPLORADOR", "EXPLORER");
            }
            y += rowH;
        }
        {
            bool hov = false;
            if (ui::vcActionRow("#mod-refresh-list", {tableR.x, y, tableR.w, rowH}, rowIdx++,
                                tr("Atualizar lista de mods", "Refresh mod list"),
                                tr("< Atualizar >", "< Refresh >"), 0, &hov))
            {
                app.refreshMods();
                toast(tr("Lista de mods atualizada.", "Mod list refreshed."));
            }
            if (hov)
            {
                inspector.title = tr("REESCANEAR PASTA DE MODS", "RESCAN MODS FOLDER");
                inspector.desc = tr("Verifica todas as subpastas de mods e classifica automaticamente a compatibilidade.",
                                    "Scans all mod subfolders and automatically classifies mod compatibility.");
                inspector.badge = tr("VERIFICAÇÃO AUTOMÁTICA", "AUTO SCAN");
            }
            y += rowH;
        }

        fillRemainingVcStripes(tableR, y, rowH, rowIdx);
        ui::endScroll(scrollId, y);

        char rightStat[128];
        std::snprintf(rightStat, sizeof(rightStat),
                      app.isPt() ? "Mods Ativos: %d/%d  •  Bloqueados: %d" : "Active Mods: %d/%d  •  Blocked: %d",
                      activeTotal, compatTotal, incompatTotal);
        drawVcInspectorPanel(inspR, inspector);
    }

    // =================================================================================================================
    // TAB 3: CONTROLES — the game menu's ESQUEMA DE CONTROLE (each controller's commands, as on foot, aiming, in melee
    // or in a vehicle, with the button prompts the game shows) and its CONTROLE page (sensitivity, vibration and the
    // keyboard and mouse bindings, gtalcs/controls.ini)
    // =================================================================================================================
    namespace
    {
        // the game menu's callouts (src/ui/global_menu.cpp, ESQUEMA DE CONTROLE): what does what on each controller.
        // Schemes: 0 Xbox, 1 PlayStation 5, 2 PlayStation 2, 3 Nintendo Switch, 4 keyboard and mouse.
        struct PlatformKeys
        {
            const char *map, *aim, *prevWep, *radio, *sprint, *move;
            const char *pause, *shoot, *enterVeh, *jump, *lookBack, *look;
            const char *brake, *accel, *handbrake, *horn, *drivebyL, *camera;
            const char *carShoot, *subMission;
        };
        constexpr PlatformKeys kPlat[5] = {
            {nullptr, "LT", "D-PAD", "D-PAD", "A", "LS", "MENU", "RT", "Y", "X", "R3", "RS", "LT", "RT", "A", "L3", "LB / RB", "VIEW", "B", "L3"},
            {nullptr, "L2", "D-PAD", "D-PAD", "X", "L", "OPTIONS", "R2", "TRIANGLE", "SQUARE", "R3", "R", "L2", "R2", "X", "L3",
             "L1 / R1", "TOUCHPAD", "CIRCLE", "L3"},
            {nullptr, "R1", "D-PAD", "D-PAD", "X", "L", "START", "CIRCLE", "TRIANGLE", "SQUARE", "R3", "R", "SQUARE", "X", "R1",
             "L3", "L2 / R2", "SELECT", "CIRCLE", "L3"},
            {nullptr, "ZL", "D-PAD", "D-PAD", "B", "LS", "PLUS", "ZR", "X", "Y", "R3", "RS", "ZL", "ZR", "B", "L3", "L / R", "MINUS",
             "A", "L3"},
            {"M", "RMB", "SCROLL", "R", "SHIFT", "WASD", "ESC", "LMB", "F", "SPACE", "C", "MOUSE", "S", "W", "SPACE", "H", "Q / E",
             "V", "LMB", "H"},
        };

        struct Callout
        {
            const char *pt = nullptr, *en = nullptr, *key = nullptr;
        };

        // a prompt token's image, as the game resolves it (src/ui/imgui_overlay.cpp inputPromptTexture)
        const char *promptFile(int scheme, std::string_view k)
        {
            if (scheme == 0)
            {
                static const std::pair<const char *, const char *> m[] = {
                    {"VIEW", "xbox_button_view_outline"}, {"MENU", "xbox_button_menu_outline"}, {"LT", "xbox_lt_outline"},
                    {"LB", "xbox_lb_outline"}, {"RT", "xbox_rt_outline"}, {"RB", "xbox_rb_outline"}, {"D-PAD", "xbox_dpad_none"},
                    {"LS", "xbox_ls_outline"}, {"RS", "xbox_rs_outline"}, {"L3", "xbox_stick_l_press"},
                    {"R3", "xbox_stick_r_press"}, {"A", "xbox_button_a_outline"}, {"B", "xbox_button_b_outline"},
                    {"X", "xbox_button_x_outline"}, {"Y", "xbox_button_y_outline"}};
                for (const auto &[t, f] : m)
                    if (k == t)
                        return f;
            }
            else if (scheme == 1 || scheme == 2)
            {
                static const std::pair<const char *, const char *> m[] = {
                    {"TOUCHPAD", "playstation5_touchpad_outline"}, {"OPTIONS", "playstation5_button_options_outline"},
                    {"SELECT", "playstation3_button_select_outline"}, {"START", "playstation3_button_start_outline"},
                    {"L1", "playstation_trigger_l1_outline"}, {"L2", "playstation_trigger_l2_outline"},
                    {"R1", "playstation_trigger_r1_outline"}, {"R2", "playstation_trigger_r2_outline"},
                    {"D-PAD", "playstation_dpad_none"}, {"L", "playstation_stick_l"}, {"R", "playstation_stick_r"},
                    {"L3", "playstation_button_l3_outline"}, {"R3", "playstation_button_r3_outline"},
                    {"X", "playstation_button_cross_outline"}, {"CIRCLE", "playstation_button_circle_outline"},
                    {"SQUARE", "playstation_button_square_outline"}, {"TRIANGLE", "playstation_button_triangle_outline"}};
                for (const auto &[t, f] : m)
                    if (k == t)
                        return f;
            }
            else if (scheme == 3)
            {
                static const std::pair<const char *, const char *> m[] = {
                    {"MINUS", "switch_button_minus"}, {"PLUS", "switch_button_plus"}, {"L", "switch_button_l"},
                    {"ZL", "switch_button_zl"}, {"R", "switch_button_r"}, {"ZR", "switch_button_zr"}, {"D-PAD", "switch_dpad"},
                    {"LS", "switch_stick_l"}, {"RS", "switch_stick_r"}, {"L3", "switch_stick_l_press"},
                    {"R3", "switch_stick_r_press"}, {"A", "switch_button_a"}, {"B", "switch_button_b"},
                    {"X", "switch_button_x"}, {"Y", "switch_button_y"}};
                for (const auto &[t, f] : m)
                    if (k == t)
                        return f;
            }
            static const std::pair<const char *, const char *> kb[] = {
                {"M", "keyboard_m"}, {"R", "keyboard_r"}, {"SHIFT", "keyboard_shift"}, {"W", "keyboard_w"}, {"A", "keyboard_a"},
                {"S", "keyboard_s"}, {"D", "keyboard_d"}, {"F", "keyboard_f"}, {"C", "keyboard_c"}, {"H", "keyboard_h"},
                {"Q", "keyboard_q"}, {"E", "keyboard_e"}, {"V", "keyboard_v"}, {"X", "keyboard_x"}, {"SPACE", "keyboard_space"},
                {"ESC", "keyboard_escape"}, {"ENTER", "keyboard_enter"}, {"TAB", "keyboard_tab"},
                {"BACKSPACE", "keyboard_backspace"}, {"LMB", "mouse_left"}, {"RMB", "mouse_right"}, {"SCROLL", "mouse_scroll"},
                {"MOUSE", "mouse_move"}};
            for (const auto &[t, f] : kb)
                if (k == t)
                    return f;
            return nullptr;
        }

        // a key or button as the game menu shows it: its prompt image(s) ("L2 / R2", WASD as four keys), else a white
        // chip with its name. anchorX is the cluster's right end when rightAlign. Returns the width.
        float drawPromptKeys(int scheme, std::string_view token, float anchorX, float cy, bool rightAlign, float h)
        {
            std::vector<std::string_view> parts;
            std::string_view sep;
            if (scheme == 4 && token == "WASD")
                parts = {"W", "A", "S", "D"};
            else if (const size_t at = token.find(" / "); at != std::string_view::npos)
            {
                parts = {token.substr(0, at), token.substr(at + 3)};
                sep = "/";
            }
            else
                parts = {token};
            std::vector<ImageId> ids;
            for (std::string_view p : parts)
            {
                const char *f = promptFile(scheme, p);
                const ImageId id = f ? promptImage(f) : ImageId::Count;
                if (id == ImageId::Count)
                {
                    ids.clear();
                    break;
                }
                ids.push_back(id);
            }
            const float sepW = sep.empty() ? px(2) : measure(kFontSemibold, px(13.0f), " / ");
            if (ids.empty())
            {
                const float w = std::max(px(30), measure(kFontSemibold, px(12.5f), token) + px(16));
                const Rect chip{rightAlign ? anchorX - w : anchorX, cy - px(12), w, px(24)};
                rect(chip, theme::current.ink, px(12));
                ui::label(kFontSemibold, px(12.5f), chip, theme::selectionText(), token, ui::Align::Centre);
                return w;
            }
            float total = 0;
            for (size_t i = 0; i < ids.size(); ++i)
                total += h * imageInfo(ids[i]).aspect + (i + 1 < ids.size() ? sepW : 0.0f);
            float x = rightAlign ? anchorX - total : anchorX;
            for (size_t i = 0; i < ids.size(); ++i)
            {
                const float w = h * imageInfo(ids[i]).aspect;
                image({x, cy - h * 0.5f, w, h}, ids[i]);
                x += w;
                if (i + 1 < ids.size())
                {
                    if (!sep.empty())
                        ui::label(kFontSemibold, px(13.0f), {x, cy - px(10), sepW, px(20)}, theme::kDim, " / ", ui::Align::Centre);
                    x += sepW;
                }
            }
            return total;
        }

        launcher::controls::Profile g_keys;
        fs::file_time_type g_keysStamp{};
        int g_capture = -1;          // the bind waiting for a key (index into onFoot() then inVehicle()), -1: none
        uint64_t g_captureFrame = 0; // the frame it started (its own click is not the new key)
    }

    void drawControls(Rect r)
    {
        App &app = *shell.app;
        lcs::settings::RuntimeSettings &s = app.gameConfig.s;
        const Rect area = r.inset(px(38), px(10));

        const char *subTabs[6] = {"XBOX", "PLAYSTATION 5", "PLAYSTATION 2", "NINTENDO SWITCH",
                                  tr("TECLADO & MOUSE", "KEYBOARD & MOUSE"), tr("CONTROLE", "CONTROLS")};
        const Rect tabBar{area.x, area.y, area.w, px(46)};
        const int prevSub = shell.controlsSubTab;
        drawVcCategoryBar(tabBar, subTabs, 6, shell.controlsSubTab);
        if (shell.controlsSubTab != prevSub)
            g_capture = -1;

        const float inspH = px(140);
        const Rect inspR{area.x, area.bottom() - inspH, area.w, inspH};
        const Rect tableR{area.x, tabBar.bottom() + px(6), area.w, inspR.y - tabBar.bottom() - px(12)};
        const bool editable = !app.gameRunning;

        static const char *const kSchemePt[5] = {"Xbox", "PlayStation 5", "PlayStation 2", "Nintendo Switch", "Teclado & Mouse"};
        static const char *const kSchemeEn[5] = {"Xbox", "PlayStation 5", "PlayStation 2", "Nintendo Switch", "Keyboard & Mouse"};

        if (shell.controlsSubTab <= 4)
        {
            const int scheme = shell.controlsSubTab;
            VcOptionInspector inspector{
                tr("ESQUEMA DE CONTROLE", "CONTROL SCHEME"),
                tr("O que cada botão faz no jogo, como o menu dele mostra. A prévia muda com a situação: a pé, mirando, corpo a "
                   "corpo ou em veículos. O jogo usa o controle que estiver ligado; os ícones de botões ficam em Configurações > "
                   "Interface.",
                   "What each button does in the game, as its menu shows it. The preview follows the situation: on foot, "
                   "aiming, melee or in a vehicle. The game uses whichever controller is connected; the button prompts are in "
                   "Settings > Interface."),
                tr(kSchemePt[scheme], kSchemeEn[scheme]),
            };

            // PRÉVIA: the game menu's four situations, as slanted chips
            const float stripH = px(44);
            const Rect stripR{tableR.x, tableR.y, tableR.w, stripH};
            rect(stripR, withAlpha(theme::kBase, 0.94f));
            rect({stripR.x, stripR.bottom() - 1, stripR.w, 1}, theme::ink(0.10f));
            ui::label(kFontDisplay, px(15.0f), {stripR.x + px(16), stripR.y, px(90), stripH}, theme::kDim, tr("PRÉVIA", "PREVIEW"),
                      ui::Align::Left);
            static const char *const kPrevPt[4] = {"A pé", "Mira", "Corpo a corpo", "Veículos terrestres/aquáticos"};
            static const char *const kPrevEn[4] = {"On foot", "Aiming", "Melee", "Land/water vehicles"};
            float cx = stripR.x + px(110);
            for (int i = 0; i < 4; ++i)
            {
                const std::string text = ui::upper(tr(kPrevPt[i], kPrevEn[i]));
                const float w = measure(kFontDisplay, px(14.0f), text) + px(34);
                if (ui::vcSubTab(std::string("#ctl-prev-") + std::to_string(i), {cx, stripR.y + px(1), w, stripH - px(2)}, text,
                                 shell.controlsPreview == i))
                {
                    if (shell.controlsPreview != i)
                        sound::play(sound::Sfx::Nav);
                    shell.controlsPreview = i;
                }
                cx += w + px(4);
            }

            const Rect stageR{tableR.x, stripR.bottom(), tableR.w, tableR.bottom() - stripR.bottom()};
            rect(stageR, withAlpha(theme::kNight, 0.55f));

            static constexpr ImageId kPads[5] = {ImageId::ControllerXbox, ImageId::ControllerPs5, ImageId::ControllerPs2,
                                                 ImageId::ControllerSwitch, ImageId::ControllerKbMouse};
            const ImageId pad = kPads[scheme];
            const float cW = std::min(stageR.w * 0.34f, px(scheme == 4 ? 400.0f : 360.0f));
            const float cH = imageInfo(pad).valid ? cW / imageInfo(pad).aspect : cW * 0.75f;
            const Rect ctrlR{stageR.cx() - cW * 0.5f, stageR.cy() - cH * 0.5f, cW, cH};
            if (imageInfo(pad).valid)
                image(ctrlR, pad);

            const PlatformKeys &pk = kPlat[scheme];
            const Callout mapOrCamera = pk.map ? Callout{"MAPA", "MAP", pk.map} : Callout{"CÂMERA", "CAMERA", pk.camera};
            const Callout cameraIfMap = pk.map ? Callout{"CÂMERA", "CAMERA", pk.camera} : Callout{};
            Callout left[6], right[6];
            switch (shell.controlsPreview)
            {
            case 3: // vehicles
                left[0] = {"CÂMERA", "CAMERA", pk.camera};
                left[1] = {"FREAR / RÉ", "BRAKE / REVERSE", pk.brake};
                left[2] = {"OLHAR LATERAL", "LOOK SIDEWAYS", pk.drivebyL};
                left[3] = {"ESTAÇÃO DE RÁDIO", "RADIO STATION", pk.radio};
                left[4] = {"BUZINA / SUB-MISSÃO", "HORN / SUB-MISSION", pk.horn};
                left[5] = {"DIREÇÃO", "STEERING", pk.move};
                right[0] = {"PAUSAR", "PAUSE", pk.pause};
                right[1] = {"ACELERAR", "ACCELERATE", pk.accel};
                right[2] = {"SAIR DO VEÍCULO", "EXIT VEHICLE", pk.enterVeh};
                right[3] = {"FREIO DE MÃO", "HANDBRAKE", pk.handbrake};
                right[4] = {"OLHAR PARA TRÁS", "LOOK BEHIND", pk.lookBack};
                right[5] = {"ATIRAR DO VEÍCULO", "VEHICLE FIRE", pk.carShoot};
                break;
            case 1: // aiming
                left[0] = mapOrCamera;
                left[1] = {"MANTER MIRA (1:1)", "HOLD AIM (1:1)", pk.aim};
                left[2] = {"TROCAR ARMA", "SWITCH WEAPON", pk.prevWep};
                left[3] = cameraIfMap;
                left[4] = {"ESQUIVAR / CORRER", "DODGE / SPRINT", pk.sprint};
                left[5] = {"STRAFE (LATERAL)", "STRAFE", pk.move};
                right[0] = {"PAUSAR", "PAUSE", pk.pause};
                right[1] = {"DISPARAR", "FIRE", pk.shoot};
                right[2] = {"ENTRAR VEÍCULO", "ENTER VEHICLE", pk.enterVeh};
                right[3] = {"PULAR", "JUMP", pk.jump};
                right[4] = {"OLHAR PARA TRÁS", "LOOK BEHIND", pk.lookBack};
                right[5] = {"MIRAR (PRECISÃO)", "AIM (PRECISION)", pk.look};
                break;
            case 2: // melee
                left[0] = mapOrCamera;
                left[1] = {"TRAVAR ALVO", "LOCK ON", pk.aim};
                left[2] = {"TROCAR ARMA", "SWITCH WEAPON", pk.prevWep};
                left[3] = cameraIfMap;
                left[4] = {"CORRER", "SPRINT", pk.sprint};
                left[5] = {"MOVER-SE", "MOVE", pk.move};
                right[0] = {"PAUSAR", "PAUSE", pk.pause};
                right[1] = {"GOLPE / SOCO", "STRIKE / PUNCH", pk.shoot};
                right[2] = {"ENTRAR VEÍCULO", "ENTER VEHICLE", pk.enterVeh};
                right[3] = {"PULAR / ESQUIVAR", "JUMP / DODGE", pk.jump};
                right[4] = {"OLHAR PARA TRÁS", "LOOK BEHIND", pk.lookBack};
                right[5] = {"CÂMERA", "CAMERA", pk.look};
                break;
            default: // on foot
                left[0] = mapOrCamera;
                left[1] = {"MIRAR (FREE AIM)", "AIM (FREE AIM)", pk.aim};
                left[2] = {"TROCAR ARMA", "SWITCH WEAPON", pk.prevWep};
                left[3] = cameraIfMap;
                left[4] = {"CORRER", "SPRINT", pk.sprint};
                left[5] = {"MOVER-SE", "MOVE", pk.move};
                right[0] = {"PAUSAR", "PAUSE", pk.pause};
                right[1] = {"ATIRAR", "FIRE", pk.shoot};
                right[2] = {"ENTRAR VEÍCULO", "ENTER VEHICLE", pk.enterVeh};
                right[3] = {"PULAR / ESCALAR", "JUMP / CLIMB", pk.jump};
                right[4] = {"OLHAR PARA TRÁS", "LOOK BEHIND", pk.lookBack};
                right[5] = {"OLHAR / CÂMERA", "LOOK / CAMERA", pk.look};
                break;
            }

            const float rowGap = std::min(px(48), stageR.h / 6.6f);
            const float y0 = stageR.cy() - rowGap * 2.5f;
            const float iconH = px(28);
            const float leftAnchor = ctrlR.x - px(28), rightAnchor = ctrlR.right() + px(28);
            for (int i = 0; i < 6; ++i)
            {
                const float cy = y0 + rowGap * float(i);
                if (left[i].key)
                {
                    const float bw = drawPromptKeys(scheme, left[i].key, leftAnchor, cy, true, iconH);
                    const float tw = leftAnchor - bw - px(12) - stageR.x - px(16);
                    ui::label(kFontDisplay, px(15.0f), {stageR.x + px(16), cy - px(12), tw, px(24)}, theme::kText,
                              tr(left[i].pt, left[i].en), ui::Align::Right);
                }
                if (right[i].key)
                {
                    const float bw = drawPromptKeys(scheme, right[i].key, rightAnchor, cy, false, iconH);
                    const float tx = rightAnchor + bw + px(12);
                    ui::label(kFontDisplay, px(15.0f), {tx, cy - px(12), stageR.right() - px(16) - tx, px(24)}, theme::kText,
                              tr(right[i].pt, right[i].en), ui::Align::Left);
                }
            }
            drawVcInspectorPanel(inspR, inspector);
            return;
        }

        // ---- CONTROLE: the game menu's page, sensitivity, vibration and the keys --------------------------------------
        const fs::path keysPath = app.root / "gtalcs" / "controls.ini";
        {
            std::error_code ec;
            const fs::file_time_type stamp = fs::last_write_time(keysPath, ec);
            if (!g_keys.loaded || (!ec && stamp != g_keysStamp))
            {
                g_keys.load(keysPath);
                g_keysStamp = ec ? fs::file_time_type{} : stamp;
                g_keys.loaded = true;
            }
        }

        VcOptionInspector inspector{
            tr("CONTROLE", "CONTROLS"),
            editable ? tr("As mesmas opções da página Controle do menu do jogo.",
                          "The same options as the game menu's Controls page.")
                     : tr("O jogo está aberto: mude as teclas no menu dele (Esc). Elas voltam para cá quando ele fechar.",
                          "The game is running: change the keys in its menu (Esc). They come back here when it closes."),
            editable ? tr("TECLAS: CLIQUE E APERTE", "KEYS: CLICK, THEN PRESS") : tr("JOGO ABERTO", "GAME RUNNING"),
        };

        // a bind waiting: the next key or mouse button (Esc cancels); its own click doesn't count
        const auto &onFoot = launcher::controls::onFoot();
        const auto &inVehicle = launcher::controls::inVehicle();
        auto bindAt = [&](int i) -> const launcher::controls::Bind & {
            return i < int(onFoot.size()) ? onFoot[size_t(i)] : inVehicle[size_t(i) - onFoot.size()];
        };
        if (g_capture >= 0 && ui::state.frame > g_captureFrame)
        {
            int got = 0;
            if (platform::input.key(platform::kKeyEscape))
                got = -1;
            else if (platform::input.pressed[platform::kMouseLeft])
                got = 1;
            else if (platform::input.pressed[platform::kMouseRight])
                got = 2;
            else if (platform::input.pressed[platform::kMouseMiddle])
                got = 4;
            else
                for (int vk = 8; vk < 256 && !got; ++vk)
                    if (platform::input.keyPressed[vk])
                        got = vk;
            if (got != 0)
            {
                if (got > 0)
                {
                    g_keys.set(bindAt(g_capture), got);
                    g_keys.save(keysPath);
                    std::error_code ec;
                    g_keysStamp = fs::last_write_time(keysPath, ec);
                    sound::play(sound::Sfx::Play);
                }
                else
                    sound::play(sound::Sfx::Back);
                g_capture = -1;
            }
            ui::keepAnimating();
        }

        const ui::Id scrollId = ui::id("#vc-controls-scroll");
        ui::beginScroll(scrollId, tableR);
        float y = tableR.y;
        const float rowH = px(44), secH = px(48);
        int rowIdx = 0;
        bool changed = false;
        auto section = [&](const char *pt, const char *en) {
            ui::vcSectionRow({tableR.x, y, tableR.w, secH}, tr(pt, en));
            y += secH;
        };
        auto describe = [&](bool hov, const char *tPt, const char *tEn, const char *dPt, const char *dEn) {
            if (hov && editable)
            {
                inspector.title = tr(tPt, tEn);
                inspector.desc = tr(dPt, dEn);
            }
        };

        auto toggle = [&](const char *id, const char *lPt, const char *lEn, int &v, const char *tPt, const char *tEn,
                          const char *dPt, const char *dEn) {
            bool hov = false;
            changed |= ui::vcToggleRow(id, {tableR.x, y, tableR.w, rowH}, rowIdx++, tr(lPt, lEn), v, &hov, editable);
            describe(hov, tPt, tEn, dPt, dEn);
            y += rowH;
        };
        auto slider = [&](const char *id, const char *lPt, const char *lEn, int &v, int mn, int mx, int step,
                          const char *suffix, const char *tPt, const char *tEn, const char *dPt, const char *dEn) {
            bool hov = false;
            changed |= ui::vcSliderRow(id, {tableR.x, y, tableR.w, rowH}, rowIdx++, tr(lPt, lEn), v, mn, mx, step, suffix,
                                       &hov, editable);
            describe(hov, tPt, tEn, dPt, dEn);
            y += rowH;
        };

        section("SENSIBILIDADE DE MIRA E VISÃO", "AIM & CAMERA SENSITIVITY");
        {
            bool hov = false;
            changed |= ui::vcSliderRow("#msens", {tableR.x, y, tableR.w, rowH}, rowIdx++,
                                       tr("Sensibilidade do mouse", "Mouse Sensitivity"), s.mouse_sensitivity, 10, 400, 5, "%",
                                       &hov, editable);
            describe(hov, "SENSIBILIDADE DO MOUSE", "MOUSE SENSITIVITY", "Velocidade da câmera e mira 1:1 ao mover o mouse.",
                     "Camera and 1:1 aim speed when moving the mouse.");
            y += rowH;
        }
        {
            bool hov = false;
            changed |= ui::vcToggleRow("#minv", {tableR.x, y, tableR.w, rowH}, rowIdx++,
                                       tr("Inverter eixo Y do mouse", "Invert Mouse Y-Axis"), s.mouse_invert_y, &hov, editable);
            describe(hov, "INVERTER EIXO Y", "INVERT Y-AXIS",
                     "Inverte o movimento vertical da câmera ao olhar para cima e para baixo.",
                     "Inverts vertical camera movement when looking up and down.");
            y += rowH;
        }
        toggle("#camera", "Mover a câmera com o mouse", "Mouse Camera", s.mouse_camera, "MOVER A CÂMERA COM O MOUSE", "MOUSE CAMERA",
               "Ligado: o mouse gira a câmera em volta do personagem e do veículo. Desligado: a câmera segue o personagem como no jogo original, e o mouse só mira.",
               "On: the mouse turns the camera around the character and the vehicle. Off: the camera follows the character as in the original game, and the mouse only aims.");
        toggle("#wheel", "Roda do mouse troca arma e rádio", "Mouse Wheel Changes Weapon & Radio", s.mouse_wheel, "RODA DO MOUSE", "MOUSE WHEEL",
               "A roda troca de arma a pé e de estação de rádio no veículo. Desligada, ela só muda o zoom das miras telescópicas.",
               "The wheel changes weapon on foot and radio station in a vehicle. Off, it only zooms scoped weapons.");
        section("CONTROLE (XBOX / DUALSENSE)", "CONTROLLER (XBOX / DUALSENSE)");
        {
            const int before = s.pad_preset;
            bool hov = false;
            const std::vector<std::string> opts = {tr("Personalizado", "Custom"), tr("Original (PS2)", "Original (PS2)"),
                                                   tr("Moderno", "Modern")};
            int sel = std::clamp(s.pad_preset, 0, 2);
            if (ui::vcCycleRow("#preset", {tableR.x, y, tableR.w, rowH}, rowIdx++, tr("Esquema do controle", "Controller Layout"),
                               opts, sel, &hov, editable))
            {
                s.pad_preset = sel;
                changed = true;
            }
            describe(hov, "ESQUEMA DO CONTROLE", "CONTROLLER LAYOUT",
                     "Moderno: gatilhos para dirigir e atirar, com mira livre. Original: os botões do PlayStation 2, com mira travada no alvo. Mudar uma das opções abaixo torna o esquema personalizado.",
                     "Modern: triggers to drive and shoot, with free aim. Original: the PlayStation 2 buttons, with lock-on aiming. Changing one of the options below makes the layout custom.");
            y += rowH;
            toggle("#tdrive", "Gatilhos aceleram e freiam", "Triggers Accelerate & Brake", s.pad_trigger_drive, "GATILHOS AO DIRIGIR", "TRIGGERS WHEN DRIVING",
                   "Ligado: R2 acelera e L2 freia. Desligado: Cruz acelera e Quadrado freia (A e X no Xbox), e os gatilhos olham para os lados.",
                   "On: R2 accelerates and L2 brakes. Off: Cross accelerates and Square brakes (A and X on Xbox), and the triggers look to the sides.");
            toggle("#tshoot", "Gatilhos atiram e miram", "Triggers Fire & Aim", s.pad_trigger_shoot, "GATILHOS AO ATIRAR", "TRIGGERS WHEN SHOOTING",
                   "Ligado: a pé, R2 atira e L2 mira. Desligado: Círculo atira e R1 mira (B e RB no Xbox).",
                   "On: on foot, R2 fires and L2 aims. Off: Circle fires and R1 aims (B and RB on Xbox).");
            toggle("#pfa", "Mira livre no controle", "Controller Free Aim", s.pad_free_aim, "MIRA LIVRE NO CONTROLE", "CONTROLLER FREE AIM",
                   "Ligada: o analógico direito move a mira para qualquer lugar. Desligada: a mira trava no alvo mais próximo.",
                   "On: the right stick moves the aim anywhere. Off: the aim locks on to the nearest target.");
            toggle("#assist", "Assistência de mira", "Aim Assist", s.pad_aim_assist, "ASSISTÊNCIA DE MIRA", "AIM ASSIST",
                   "Com a mira livre ligada: a mira primeiro trava no alvo, e mover o analógico direito a solta até você parar de mirar.",
                   "With free aim on: the aim locks on to the target first, and moving the right stick frees it until you stop aiming.");
            lcs::settings::settle_pad_preset(s, before);
        }
        slider("#pspd", "Velocidade da câmera no controle", "Controller Camera Speed", s.pad_camera_speed, 10, 400, 5, "%", "VELOCIDADE DA CÂMERA NO CONTROLE", "CONTROLLER CAMERA SPEED",
               "Velocidade da câmera e da mira com o analógico direito.",
               "Camera and aim speed with the right stick.");
        toggle("#pinv", "Inverter eixo Y do controle", "Invert Controller Y-Axis", s.pad_invert_y, "INVERTER EIXO Y DO CONTROLE", "INVERT CONTROLLER Y-AXIS",
               "Inverte o movimento vertical do analógico direito ao olhar e mirar.",
               "Inverts the right stick's vertical movement when looking and aiming.");
        slider("#dzl", "Zona morta do analógico esquerdo", "Left Stick Deadzone", s.pad_deadzone_left, 0, 40, 1, "%", "ZONA MORTA ESQUERDA", "LEFT DEADZONE",
               "Quanto o analógico esquerdo precisa sair do centro para valer. Aumente se o personagem andar sozinho.",
               "How far the left stick has to leave its centre to count. Raise it if the character walks alone.");
        slider("#dzr", "Zona morta do analógico direito", "Right Stick Deadzone", s.pad_deadzone_right, 0, 40, 1, "%", "ZONA MORTA DIREITA", "RIGHT DEADZONE",
               "Quanto o analógico direito precisa sair do centro para valer. Aumente se a câmera girar sozinha.",
               "How far the right stick has to leave its centre to count. Raise it if the camera turns alone.");
        {
            bool hov = false;
            changed |= ui::vcSliderRow("#vib", {tableR.x, y, tableR.w, rowH}, rowIdx++,
                                       tr("Vibração do controle", "Controller Vibration"), s.pad_vibration, 0, 200, 10, "%", &hov,
                                       editable);
            describe(hov, "VIBRAÇÃO", "VIBRATION", "Força de toda a vibração do controle: batidas, tiros e explosões. Em 0% o controle não vibra.",
                     "Strength of all the controller's vibration: crashes, shots and explosions. At 0% the controller does not vibrate.");
            y += rowH;
        }
        section("DUALSENSE (PS5)", "DUALSENSE (PS5)");
        {
            bool hov = false;
            changed |= ui::vcToggleRow("#dstrig", {tableR.x, y, tableR.w, rowH}, rowIdx++,
                                       tr("Gatilhos adaptativos DualSense", "DualSense Adaptive Triggers"), s.ds_triggers, &hov,
                                       editable);
            describe(hov, "GATILHOS ADAPTATIVOS", "ADAPTIVE TRIGGERS",
                     "Os gatilhos L2 e R2 do DualSense oferecem resistência ao acelerar, frear, mirar e atirar, por USB ou Bluetooth.",
                     "The DualSense's L2 and R2 triggers push back when accelerating, braking, aiming and firing, over USB or Bluetooth.");
            y += rowH;
        }
        {
            bool hov = false;
            const std::vector<std::string> opts = app.isPt()
                ? std::vector<std::string>{"Desligado", "Fraca", "Média", "Forte"}
                : std::vector<std::string>{"Off", "Weak", "Medium", "Strong"};
            int sel = std::clamp(s.ds_trigger_strength, 0, 3);
            if (ui::vcCycleRow("#dstrigstr", {tableR.x, y, tableR.w, rowH}, rowIdx++,
                               tr("Intensidade dos gatilhos", "Trigger Strength"), opts, sel, &hov, editable))
            {
                s.ds_trigger_strength = sel;
                changed = true;
            }
            describe(hov, "INTENSIDADE DOS GATILHOS", "TRIGGER STRENGTH",
                     "Quanta força os gatilhos L2 e R2 fazem contra os dedos. Muda assim que você volta ao jogo.",
                     "How hard the L2 and R2 triggers push against your fingers. Changes as soon as you return to the game.");
            y += rowH;
        }
        {
            bool hov = false;
            const std::vector<std::string> opts = app.isPt()
                ? std::vector<std::string>{"Dinâmica", "Fixa", "Desligada"}
                : std::vector<std::string>{"Dynamic", "Static", "Off"};
            int sel = std::clamp(s.ds_lightbar, 0, 2);
            if (ui::vcCycleRow("#dsled", {tableR.x, y, tableR.w, rowH}, rowIdx++,
                               tr("Barra de luz LED", "LED Light Bar"), opts, sel, &hov, editable))
            {
                s.ds_lightbar = sel;
                changed = true;
            }
            describe(hov, "BARRA DE LUZ DUALSENSE", "DUALSENSE LIGHT BAR",
                     "Controla ao vivo a barra de luz LED: efeitos dinâmicos (polícia, dano, vida baixa, veículo), cor fixa ou desligada.",
                     "Controls the DualSense LED light bar live: dynamic game effects, static color or off.");
            y += rowH;
        }
        toggle("#pol", "Luzes da polícia na barra de luz", "Police Lights on the Light Bar", s.ds_police, "LUZES DA POLÍCIA", "POLICE LIGHTS",
               "Com a barra de luz dinâmica: ela pisca em vermelho e azul enquanto você é procurado.",
               "With the dynamic light bar: it flashes red and blue while you are wanted.");
        {
            bool hov = false;
            changed |= ui::vcToggleRow("#dshap", {tableR.x, y, tableR.w, rowH}, rowIdx++,
                                       tr("Vibração detalhada", "Detailed Vibration"), s.ds_haptics, &hov, editable);
            describe(hov, "VIBRAÇÃO DETALHADA", "DETAILED VIBRATION",
                     "O corpo do DualSense vibra junto com os sons do jogo, como batidas, tiros e explosões. Motores ficam bem leves; música e rádio não vibram.",
                     "The DualSense's body vibrates along with the game's sounds, such as crashes, shots and explosions. Engines stay very light; music and radio do not vibrate.");
            y += rowH;
        }
        {
            bool hov = false;
            changed |= ui::vcSliderRow("#dshapg", {tableR.x, y, tableR.w, rowH}, rowIdx++,
                                       tr("Força da vibração detalhada", "Detailed Vibration Strength"), s.ds_haptics_strength, 0, 100, 5, "%", &hov,
                                       editable);
            describe(hov, "FORÇA DA VIBRAÇÃO DETALHADA", "DETAILED VIBRATION STRENGTH",
                     "Quanto o corpo do DualSense vibra com os sons do jogo. 0% desliga, 50% é o padrão.",
                     "How much the DualSense's body vibrates with the game's sounds. 0% turns it off, 50% is the default.");
            y += rowH;
        }
        {
            bool hov = false;
            const std::vector<std::string> opts = app.isPt()
                ? std::vector<std::string>{"Desligado", "Todo o som", "Só a rádio da polícia"}
                : std::vector<std::string>{"Off", "All sound", "Police radio only"};
            int sel = std::clamp(s.ds_speaker, 0, 2);
            if (ui::vcCycleRow("#dsspk", {tableR.x, y, tableR.w, rowH}, rowIdx++,
                               tr("Áudio no alto-falante do controle", "Controller Speaker Audio"), opts, sel, &hov, editable))
            {
                s.ds_speaker = sel;
                changed = true;
            }
            describe(hov, "ALTO-FALANTE DO CONTROLE", "CONTROLLER SPEAKER",
                     "Toca no alto-falante do DualSense, por USB ou Bluetooth, todo o som do jogo ou só a central da polícia. Esse som deixa de sair na saída normal.",
                     "Plays all the game's sound, or only the police dispatcher, on the speaker of the DualSense, over USB or Bluetooth. That sound leaves the normal output.");
            y += rowH;
        }

        auto keyRows = [&](const std::vector<launcher::controls::Bind> &binds, int base) {
            for (size_t i = 0; i < binds.size(); ++i)
            {
                const int idx = base + int(i);
                const bool waiting = g_capture == idx;
                const std::string name = waiting ? std::string(tr("APERTE UMA TECLA...", "PRESS A KEY..."))
                                                 : launcher::controls::keyName(g_keys.get(binds[i]), app.isPt());
                bool hov = false;
                if (ui::vcKeyRow(std::string("#key-") + binds[i].key, {tableR.x, y, tableR.w, rowH}, rowIdx++,
                                 tr(binds[i].pt, binds[i].en), name, waiting, &hov) &&
                    editable && g_capture < 0)
                {
                    g_capture = idx;
                    g_captureFrame = ui::state.frame;
                    sound::play(sound::Sfx::Nav);
                }
                describe(hov, "TECLA", "KEY",
                         "Clique para trocar; depois aperte a nova tecla ou botão do mouse. Esc cancela.",
                         "Click to change it, then press the new key or mouse button. Esc cancels.");
                y += rowH;
            }
        };
        section("TECLADO & MOUSE — A PÉ", "KEYBOARD & MOUSE — ON FOOT");
        keyRows(onFoot, 0);
        section("TECLADO & MOUSE — VEÍCULO", "KEYBOARD & MOUSE — VEHICLE");
        keyRows(inVehicle, int(onFoot.size()));
        {
            bool hov = false;
            if (ui::vcActionRow("#keys-reset", {tableR.x, y, tableR.w, rowH}, rowIdx++,
                                tr("Restaurar teclas padrão", "Reset default keys"), tr("< Restaurar >", "< Reset >"), 0, &hov,
                                editable))
            {
                g_keys.reset();
                g_keys.save(keysPath);
                std::error_code ec;
                g_keysStamp = fs::last_write_time(keysPath, ec);
                g_capture = -1;
                sound::play(sound::Sfx::Play);
            }
            describe(hov, "RESTAURAR PADRÃO", "RESET DEFAULTS", "Volta todas as teclas do teclado e do mouse para o padrão.",
                     "Puts every keyboard and mouse key back to its default.");
            y += rowH;
        }

        if (changed)
            app.saveGameConfig();
        ui::endScroll(scrollId, y);
        drawVcInspectorPanel(inspR, inspector);
    }

    // =================================================================================================================
    // TAB 4: CONFIGURAÇÕES — the game menu's settings pages (src/ui/global_menu.cpp, CONFIGURAÇÕES), the same rows,
    // ranges and words, written to the same lcs.ini through the game's own code (src/settings/settings_io.cpp). The
    // keyboard, mouse and controller rows are on CONTROLES, as the game's ESQUEMA DE CONTROLE and CONTROLE pages.
    // =================================================================================================================
    void drawConfig(Rect r)
    {
        App &app = *shell.app;
        lcs::settings::RuntimeSettings &s = app.gameConfig.s;
        const Rect area = r.inset(px(38), px(10));

        const char *subTabs[6] = {
            tr("JOGABILIDADE", "GAMEPLAY"), tr("TELA", "DISPLAY"),   tr("GRÁFICOS", "GRAPHICS"),
            tr("INTERFACE", "INTERFACE"),   tr("CÂMERA", "CAMERA"), tr("ÁUDIO", "AUDIO"),
        };
        const Rect tabBar{area.x, area.y, area.w, px(46)};
        drawVcCategoryBar(tabBar, subTabs, 6, shell.configSubTab);

        const float inspH = px(140);
        const Rect inspR{area.x, area.bottom() - inspH, area.w, inspH};
        const Rect tableR{area.x, tabBar.bottom() + px(6), area.w, inspR.y - tabBar.bottom() - px(12)};

        // while the game runs it owns lcs.ini (its menu saves the whole file): the rows wait
        const bool editable = !app.gameRunning;
        VcOptionInspector inspector{
            tr("CONFIGURAÇÕES DO JOGO", "GAME SETTINGS"),
            editable ? tr("As mesmas opções do menu do jogo. Cada mudança vale na próxima vez que o jogo abrir.",
                          "The same options as the game's menu. Each change applies the next time the game starts.")
                     : tr("O jogo está aberto: mude as opções no menu dele (Esc). Elas voltam para cá quando ele fechar.",
                          "The game is running: change the options in its menu (Esc). They come back here when it closes."),
            editable ? tr("SALVO EM LCS.INI", "SAVED TO LCS.INI") : tr("JOGO ABERTO", "GAME RUNNING"),
        };

        const ui::Id scrollId = ui::id("#vc-config-scroll", shell.configSubTab);
        ui::beginScroll(scrollId, tableR);
        float y = tableR.y;
        const float rowH = px(44), secH = px(48);
        int rowIdx = 0;
        bool changed = false;

        struct Opt
        {
            int v;
            const char *pt, *en;
        };
        auto section = [&](const char *pt, const char *en) {
            ui::vcSectionRow({tableR.x, y, tableR.w, secH}, tr(pt, en));
            y += secH;
        };
        auto describe = [&](bool hov, const char *tPt, const char *tEn, const char *dPt, const char *dEn) {
            if (hov && editable)
            {
                inspector.title = tr(tPt, tEn);
                inspector.desc = tr(dPt, dEn);
            }
        };
        auto toggle = [&](const char *id, const char *lPt, const char *lEn, int &v, const char *tPt, const char *tEn,
                          const char *dPt, const char *dEn) {
            bool hov = false;
            changed |= ui::vcToggleRow(id, {tableR.x, y, tableR.w, rowH}, rowIdx++, tr(lPt, lEn), v, &hov, editable);
            describe(hov, tPt, tEn, dPt, dEn);
            y += rowH;
        };
        auto slider = [&](const char *id, const char *lPt, const char *lEn, int &v, int mn, int mx, int step,
                          const char *suffix, const char *tPt, const char *tEn, const char *dPt, const char *dEn) {
            bool hov = false;
            changed |= ui::vcSliderRow(id, {tableR.x, y, tableR.w, rowH}, rowIdx++, tr(lPt, lEn), v, mn, mx, step, suffix,
                                       &hov, editable);
            describe(hov, tPt, tEn, dPt, dEn);
            y += rowH;
        };
        auto cycle = [&](const char *id, const char *lPt, const char *lEn, int &v, std::initializer_list<Opt> opts,
                         const char *tPt, const char *tEn, const char *dPt, const char *dEn) {
            std::vector<std::string> names;
            int sel = 0, i = 0;
            for (const Opt &o : opts)
            {
                names.push_back(tr(o.pt, o.en));
                if (o.v == v)
                    sel = i;
                ++i;
            }
            bool hov = false;
            if (ui::vcCycleRow(id, {tableR.x, y, tableR.w, rowH}, rowIdx++, tr(lPt, lEn), names, sel, &hov, editable))
            {
                v = (opts.begin() + sel)->v;
                changed = true;
            }
            describe(hov, tPt, tEn, dPt, dEn);
            y += rowH;
        };

        switch (shell.configSubTab)
        {
        case 0: // JOGABILIDADE
            section("COMBATE & MIRA", "COMBAT & AIMING");
            {
                // Mouse and controller together; the Controls page has one for the controller alone.
                const int before = s.mouse_free_aim, preset = s.pad_preset;
                toggle("#mfa", "Mira livre", "Free Aim", s.mouse_free_aim, "MIRA LIVRE", "FREE AIM",
                       "A pé, com o mouse ou com o controle, a mira vai para onde você apontar. Desligada, ela trava no alvo mais próximo, como no original.",
                       "On foot, with the mouse or a controller, the aim goes wherever you point it. Off, it locks onto the nearest target, as in the original.");
                if (s.mouse_free_aim != before) {
                    s.pad_free_aim = s.mouse_free_aim;
                    lcs::settings::settle_pad_preset(s, preset);
                }
            }
            cycle("#drv", "Cadência de tiro em veículos", "Drive-By Firing Rate", s.driveby_rate,
                  {{0, "Original (PS2)", "Original (PS2)"}, {1, "Real da arma", "Gun's own rate"}},
                  "CADÊNCIA DE TIRO EM VEÍCULOS", "DRIVE-BY FIRING RATE",
                  "Cadência das armas ao atirar de um veículo. Original: o ritmo do PlayStation 2, que rodava a 30 quadros por segundo. Real da arma: a cadência da própria arma, um pouco mais rápida.",
                  "How fast guns fire from a vehicle. Original: the PlayStation 2's pace, which ran at 30 frames per second. Gun's own rate: the weapon's real rate, slightly faster.");
            section("INICIALIZAÇÃO", "STARTUP");
            toggle("#skip", "Pular vídeos de introdução", "Skip Intro Videos", s.skip_intro, "PULAR INTRODUÇÃO", "SKIP INTRO",
                   "Inicia o jogo diretamente na tela principal sem exibir os vídeos de abertura.",
                   "Boots straight to the Main Menu without playing opening logos.");
            break;

        case 1: // TELA
            section("TELA", "DISPLAY");
            cycle("#win", "Modo de exibição", "Display Mode", s.display_window,
                  {{0, "Tela cheia sem borda", "Borderless Fullscreen"}, {1, "Janela", "Windowed"}}, "MODO DE EXIBIÇÃO",
                  "DISPLAY MODE", "Alterna instantaneamente entre Tela Cheia sem borda (Alt+Enter) e Janela.",
                  "Switches instantly between Borderless Fullscreen and Windowed mode.");
            cycle("#fps", "Limite de FPS", "Frame Rate Limit", s.display_fps,
                  {{30, "30 FPS", "30 FPS"},
                   {60, "60 FPS", "60 FPS"},
                   {120, "120 FPS", "120 FPS"},
                   {144, "144 FPS", "144 FPS"},
                   {240, "240 FPS", "240 FPS"},
                   {0, "Ilimitado", "Unlimited"}},
                  "LIMITE DE FPS", "FPS LIMIT", "Define a taxa máxima de quadros por segundo do jogo em tempo real.",
                  "Sets the maximum frame rate in real time.");
            toggle("#vsy", "Sincronização vertical (V-Sync)", "Vertical Sync (V-Sync)", s.display_vsync, "SINCRONIZAÇÃO VERTICAL",
                   "VERTICAL SYNC", "Sincroniza a apresentação de quadros com o monitor para evitar screen tearing.",
                   "Synchronizes frame presentation with your monitor to eliminate tearing.");
            cycle("#time", "Ritmo do jogo", "Game Pace", s.display_timing,
                  {{1, "Independente", "Independent"}, {0, "Original (30 FPS)", "Original (30 FPS)"}},
                  "RITMO DO JOGO", "GAME PACE",
                   "Independente: o jogo segue o limite de FPS. Original (30 FPS): roda a 30 quadros por segundo, como no PlayStation 2.",
                   "Independent: the game follows the frame rate limit. Original (30 FPS): it runs at 30 frames per second, as on the PlayStation 2.");
            toggle("#bars", "Barras pretas nas cutscenes", "Cutscene Black Bars", s.cutscene_bars, "BARRAS NAS CUTSCENES", "CUTSCENE BARS",
                   "Mostra barras pretas em cima e embaixo durante as cutscenes, como no PlayStation 2.",
                   "Shows black bars above and below during cutscenes, as on the PlayStation 2.");
            cycle("#bg", "Jogo em segundo plano", "Game in the Background", s.background,
                  {{0, "Continua", "Keeps running"}, {1, "Continua sem som", "Runs muted"}, {2, "Pausa", "Pauses"}},
                  "JOGO EM SEGUNDO PLANO", "GAME IN THE BACKGROUND",
                   "O que acontece quando você usa outra janela: o jogo continua, continua sem som ou pausa.",
                   "What happens while you use another window: the game keeps running, keeps running without sound, or pauses.");
            section("CALIBRAGEM DE COR (IPAD RETINA)", "COLOR GRADING (IPAD RETINA)");
            slider("#exp", "Exposição", "Exposure", s.exposure, 0, 200, 5, "%", "EXPOSIÇÃO", "EXPOSURE",
                   "Quantidade de luz na imagem: 0% é metade, 100% é a do jogo e 200% é o dobro. Não depende do Color Grading.",
                   "Amount of light in the picture: 0% is half, 100% is the game's own and 200% is twice. Does not depend on Color Grading.");
            toggle("#cg", "Color Grading iPad Retina", "iPad Retina Color Grading", s.color_grading, "COLOR GRADING IPAD",
                   "IPAD COLOR GRADING", "Aplica o contraste e as cores da versão de iPad.",
                   "Applies the contrast and colours of the iPad version.");
            slider("#bri", "Calibragem do brilho", "Brightness", s.brightness, 0, 100, 2, "%", "CALIBRAGEM DO BRILHO", "BRIGHTNESS",
                   "Ajusta o brilho geral da imagem em tempo real.", "Adjusts overall image brightness in real time.");
            slider("#con", "Contraste", "Contrast", s.contrast, 0, 100, 2, "%", "CONTRASTE", "CONTRAST",
                   "Ajusta o contraste entre sombras noturnas e luzes de Liberty City.",
                   "Adjusts contrast between dark shadows and bright city lights.");
            slider("#sat", "Saturação", "Saturation", s.saturation, 0, 100, 2, "%", "SATURAÇÃO", "SATURATION",
                   "Ajusta a intensidade das cores da cena.", "Adjusts overall color saturation in the scene.");
            break;

        case 2: // GRÁFICOS
            section("RENDERIZADOR & QUALIDADE", "RENDERER & QUALITY");
            cycle("#ren", "API gráfica", "Graphics API", s.display_renderer,
#if defined(_WIN32)
                  {{0, "Direct3D 12", "Direct3D 12"}, {1, "Vulkan (experimental)", "Vulkan (experimental)"}},
#else
                  {{1, "Vulkan", "Vulkan"}},
#endif
                  "API GRÁFICA", "GRAPHICS API",
                  "Qual API desenha o jogo. A imagem é a mesma nas duas; troque se uma delas falhar ou travar no seu computador. Vale na próxima vez que o jogo abrir.",
                  "Which API draws the game. The picture is the same with both; switch if one fails or stutters on your PC. Takes effect the next time the game starts.");
            cycle("#ups", "Upscaler (AMD FSR)", "Upscaler (AMD FSR)", s.display_upscaler,
                  {{0, "Desligado", "Off"}, {3, "FSR 3.1", "FSR 3.1"}, {4, "FSR 4.1", "FSR 4.1"}}, "UPSCALER", "UPSCALER",
                  "Desenha a cidade menor que a janela e reconstrói a imagem com os quadros anteriores: mais quadros por segundo quando a placa de vídeo é o limite, e bordas suaves. O FSR 4.1 tem a melhor imagem, custa mais e só existe em algumas placas AMD. Substitui o MSAA e a resolução interna; sem suporte na placa, o jogo usa essas duas opções.",
                  "Draws the city smaller than the window and rebuilds the picture from the previous frames: more frames per second when the graphics card is the limit, and smooth edges. FSR 4.1 looks best, costs more and exists only on some AMD cards. Replaces MSAA and the internal resolution; if the card has no support, the game uses those two.");
            cycle("#upq", "Qualidade do upscaler", "Upscaler Quality", s.upscale_quality,
                  {{0, "AA nativo", "Native AA"}, {1, "Qualidade", "Quality"}, {2, "Equilibrado", "Balanced"}, {3, "Desempenho", "Performance"},
                   {4, "Ultradesempenho", "Ultra Performance"}},
                  "QUALIDADE DO UPSCALER", "UPSCALER QUALITY",
                  "Só com o FSR ligado. Quanto menor que a janela a cidade é desenhada. AA nativo: do mesmo tamanho, só para suavizar as bordas. Ultradesempenho: um terço da largura e da altura.",
                  "Only with FSR on. How much smaller than the window the city is drawn. Native AA: the same size, only to smooth the edges. Ultra Performance: a third of the width and height.");
            slider("#upn", "Nitidez do upscaler", "Upscaler Sharpness", s.upscale_sharpness, 0, 100, 5, "%", "NITIDEZ DO UPSCALER", "UPSCALER SHARPNESS",
                   "Só com o FSR ligado. Realça os detalhes depois do upscaler. 0% desliga.",
                   "Only with FSR on. Brings out the detail after the upscaler. 0% turns it off.");
            cycle("#msaa", "Antisserrilhamento (MSAA)", "Anti-Aliasing (MSAA)", s.display_msaa,
                  {{1, "Desligado", "Off"}, {2, "2x MSAA", "2x MSAA"}, {4, "4x MSAA", "4x MSAA"}, {8, "8x MSAA", "8x MSAA"}},
                  "ANTISSERRILHAMENTO", "ANTI-ALIASING", "Suaviza bordas serrilhadas em veículos, prédios e postes.",
                  "Smooths jagged edges on vehicles, buildings, and poles.");
            cycle("#sca", "Resolução interna", "Internal Resolution", s.display_scale,
                  {{0, "Da janela", "Window's"}, {2, "2x", "2x"}, {3, "3x", "3x"}, {4, "4x", "4x"}},
                  "RESOLUÇÃO INTERNA", "INTERNAL RESOLUTION",
                  "Desenha a cidade em resolução maior que a da janela e reduz: imagem mais nítida, com mais trabalho para a placa de vídeo.",
                  "Draws the city at a higher resolution than the window's and scales it down: a sharper picture, with more work for the graphics card.");
            cycle("#ani", "Filtro anisotrópico", "Anisotropic Filtering", s.display_aniso,
                  {{0, "Desligado", "Off"}, {2, "2x", "2x"}, {4, "4x", "4x"}, {8, "8x", "8x"}, {16, "16x", "16x"}},
                  "FILTRO ANISOTRÓPICO", "ANISOTROPIC FILTERING", "Mantém asfalto e fachadas nítidos em ângulos inclinados.",
                  "Keeps asphalt and facades crisp at grazing angles.");
            toggle("#sdw", "Sombras dinâmicas", "Dynamic Shadows", s.ipad_shadows, "SOMBRAS DINÂMICAS",
                   "DYNAMIC SHADOWS", "Ativa o mapa de sombras em tempo real portado da versão iPad Retina.",
                   "Enables real-time dynamic shadow map from iPad Retina.");
            cycle("#sto", "Texturas estocásticas", "Stochastic Textures", s.stochastic_textures,
                  {{0, "Desligado", "Off"}, {1, "SkyGfx", "SkyGfx"}, {2, "Contraste preservado", "Contrast preserved"}},
                  "TEXTURAS ESTOCÁSTICAS", "STOCHASTIC TEXTURES",
                  "Quebra a repetição de grama, concreto e terra: amostra a textura em três posições aleatórias e mistura "
                  "(técnica do SkyGfx). \"Contraste preservado\" deixa as transições mais curtas.",
                  "Breaks up the tiling of grass, concrete and dirt: samples the texture at three random positions and blends "
                  "them (SkyGfx's technique). \"Contrast preserved\" keeps the transitions shorter.");

            section("MUNDO & DISTÂNCIAS (PC)", "WORLD & DISTANCES (PC)");
            slider("#vd", "Distância de visão", "Draw Distance", s.view_distance, 0, 100, 5, "%", "DISTÂNCIA DE VISÃO",
                   "DRAW DISTANCE", "Até que distância os edifícios e veículos de Liberty City aparecem.",
                   "How far away the buildings and vehicles of Liberty City are shown.");
            slider("#fd", "Distância da neblina", "Fog Distance", s.fog_distance, 10, 100, 5, "%", "DISTÂNCIA DA NEBLINA",
                   "FOG DISTANCE", "Controla onde a neblina atmosférica encerra a visibilidade sem cortar os prédios distantes.",
                   "Controls where atmospheric fog completes without clipping distant buildings.");
            slider("#fs", "Início da neblina", "Fog Start", s.fog_start, 0, 300, 5, "%", "INÍCIO DA NEBLINA", "FOG START",
                   "Define a distância em que a neblina atmosférica começa a surgir no horizonte.",
                   "Sets how close to the camera atmospheric fog begins to blend in.");
            cycle("#hdrad", "Raio de cidade HD", "HD City Streaming Radius", s.world_hd_radius,
                  {{0, "Original (Desligado)", "Original (Off)"},
                   {1, "Próximo (Anel 1 — 7 células)", "Near (Ring 1 — 7 cells)"},
                   {2, "Estendido (Anel 2 — 19 células)", "Extended (Ring 2 — 19 cells)"},
                   {3, "Horizonte Total (Anel 3 — 37 células)", "Full Horizon (Ring 3 — 37 cells)"}},
                  "RAIO DE CIDADE HD", "HD CITY STREAMING RADIUS",
                  "Mantém múltiplas células hexadecimais de geometria HD carregadas ao redor da câmera via Models/<ilha>.img.",
                  "Keeps multiple hex cells of static HD world geometry streamed around the camera via Models/<island>.img.");
            slider("#dd", "Distância de detalhe", "Detail Distance (LOD)", s.detail_distance, 0, 100, 5, "%",
                   "DISTÂNCIA DE DETALHE", "DETAIL DISTANCE (LOD)",
                   "Controla a distância em que edifícios de alta definição substituem os modelos distantes.",
                   "Controls the distance at which full-detail buildings replace low-detail LOD meshes.");
            slider("#pd", "Distância da população", "Population Distance", s.population_distance, 0, 100, 5, "%",
                   "DISTÂNCIA DA POPULAÇÃO", "POPULATION DISTANCE",
                   "Amplia o raio de surgimento e visibilidade de pedestres e veículos ao redor do jogador.",
                   "Expands spawn and visibility range for pedestrians and vehicles around the player.");
            slider("#td", "Densidade de tráfego", "Traffic Density", s.traffic_density, 0, 100, 5, "%", "DENSIDADE DE TRÁFEGO",
                   "TRAFFIC DENSITY", "Ajusta a quantidade de carros e motos circulando pelas ruas de Liberty City.",
                   "Adjusts the density of cars and bikes driving through Liberty City streets.");
            slider("#pedd", "Densidade de pedestres", "Pedestrian Density", s.ped_density, 0, 100, 5, "%",
                   "DENSIDADE DE PEDESTRES", "PEDESTRIAN DENSITY",
                   "Ajusta a quantidade de pedestres caminhando pelas calçadas de Liberty City.",
                   "Adjusts the density of pedestrians walking along Liberty City sidewalks.");
            cycle("#ftgt", "Meta de quadros por segundo", "Frame-Rate Target", s.fps_target,
                  {{0, "Desligado", "Off"}, {30, "30 FPS", "30 FPS"}, {45, "45 FPS", "45 FPS"}, {60, "60 FPS", "60 FPS"},
                   {75, "75 FPS", "75 FPS"}, {90, "90 FPS", "90 FPS"}, {120, "120 FPS", "120 FPS"}, {144, "144 FPS", "144 FPS"}},
                  "META DE QUADROS POR SEGUNDO", "FRAME-RATE TARGET",
                  "Abaixo desta taxa, o jogo reduz aos poucos a distância de visão, o detalhe, o tráfego e os pedestres; com "
                  "folga, devolve os valores escolhidos acima.",
                  "Below this rate the game slowly lowers draw distance, detail, traffic and pedestrians; with time to spare "
                  "it goes back to the values chosen above.");
            cycle("#smem", "Memória de streaming", "Streaming Memory Budget", s.streaming_memory,
                  {{64, "64 MB (Mobile)", "64 MB (Mobile)"},
                   {128, "128 MB (PC Padrão)", "128 MB (PC Default)"},
                   {256, "256 MB (Alto)", "256 MB (High)"},
                   {384, "384 MB (Ultra)", "384 MB (Ultra)"},
                   {512, "512 MB (Máximo)", "512 MB (Maximum)"}},
                  "MEMÓRIA DE STREAMING", "STREAMING MEMORY BUDGET",
                  "Reserva memória RAM adicional para manter modelos e texturas do mapa carregados sem engasgos.",
                  "Allocates additional host RAM budget to keep streamed models and textures resident without stutters.");

            section("EFEITOS VISUAIS DO PLAYSTATION 2", "PLAYSTATION 2 VISUAL EFFECTS");
            toggle("#ps2_pipe", "Efeitos visuais do PS2", "PS2 Visual Effects", s.ps2_pipeline,
                   "EFEITOS VISUAIS DO PS2", "PS2 VISUAL EFFECTS",
                   "Dá à imagem os efeitos da versão de PlayStation 2: brilho das luzes, filtro de cor e rastros de movimento. As opções abaixo ajustam cada um.",
                   "Gives the picture the effects of the PlayStation 2 version: glowing lights, colour filter and motion trails. The options below adjust each one.");
            cycle("#ps2_tc", "Cores do dia e do clima", "Day and Weather Colours", s.ps2_timecycle,
                  {{0, "Recomp (Padrão PC)", "Recomp (PC Default)"},
                   {1, "PS2 Original", "PS2 Original"},
                   {2, "Híbrido (PS2 + Recomp)", "Hybrid (PS2 + Recomp)"}},
                  "CORES DO DIA E DO CLIMA", "DAY AND WEATHER COLOURS",
                  "Escolhe as cores do céu, da luz e da neblina: as do PC, as do PlayStation 2 ou uma mistura das duas.",
                  "Chooses the colours of the sky, the light and the fog: the PC ones, the PlayStation 2 ones or a mix of both.");
            toggle("#ps2_rad", "Brilho das luzes PS2", "PS2 Light Glow", s.ps2_radiosity,
                   "BRILHO DAS LUZES PS2", "PS2 LIGHT GLOW",
                   "O céu, os faróis e as superfícies claras espalham luz em volta, como no PlayStation 2.",
                   "The sky, headlights and bright surfaces spread light around them, as on the PlayStation 2.");
            slider("#ps2_radi", "Intensidade do brilho das luzes", "Light Glow Intensity", s.ps2_radiosity_intensity, 0, 200,
                   10, "%", "INTENSIDADE DO BRILHO DAS LUZES", "LIGHT GLOW INTENSITY",
                   "Força da luz espalhada em volta do céu, dos faróis e das superfícies claras.",
                   "Strength of the light spread around the sky, headlights and bright surfaces.");
            toggle("#ps2_cf", "Filtro de cor PS2", "PS2 Color Filter", s.ps2_color_filter,
                   "FILTRO DE COR PS2", "PS2 COLOR FILTER",
                   "Tinge a imagem conforme a hora e o clima, com as cores do PlayStation 2.",
                   "Tints the picture by time of day and weather, with the PlayStation 2's colours.");
            slider("#ps2_cfi", "Intensidade do Filtro de Cor PS2", "PS2 Color Filter Intensity", s.ps2_color_filter_intensity, 0,
                   200, 10, "%", "INTENSIDADE DO FILTRO DE COR", "COLOR FILTER INTENSITY",
                   "Ajusta o equilíbrio de contraste quente (amanhecer/entardecer/noite) do filtro de cor do PS2.",
                   "Adjusts the warm contrast balance (dawn/dusk/night) of the PS2 colour filter.");
            toggle("#ps2_tr", "Rastros de movimento PS2", "PS2 Motion Trails", s.ps2_trails,
                   "RASTROS DE MOVIMENTO PS2", "PS2 MOTION TRAILS",
                   "O que se move deixa um rastro leve, como no PlayStation 2, igual em qualquer taxa de quadros.",
                   "Whatever moves leaves a faint trail, as on the PlayStation 2, the same at any frame rate.");
            slider("#ps2_tri", "Intensidade dos rastros", "Trail Intensity", s.ps2_trails_intensity, 0, 200, 10, "%",
                   "INTENSIDADE DOS RASTROS", "TRAIL INTENSITY",
                   "Controla a persistência temporal dos rastros de luz e movimento (100% = calibração original do PS2).",
                   "Controls the persistence of light and motion trails (100% = original PS2 calibration).");
            toggle("#ps2_spd", "Motion Blur de Alta Velocidade PS2", "PS2 High-Speed Motion Blur", s.ps2_speed_blur,
                   "MOTION BLUR DE VELOCIDADE", "SPEED MOTION BLUR",
                   "Adiciona desfoque radial periférico progressivo ao dirigir veículos em alta velocidade.",
                   "Adds progressive peripheral radial blur when driving vehicles at high speed.");
            toggle("#cam_spdfx", "Câmera de Alta Velocidade", "High-Speed Camera", s.camera_speed_fx, "CÂMERA DE ALTA VELOCIDADE",
                   "HIGH-SPEED CAMERA",
                   "Como no GTA San Andreas e no Vice City Stories: em alta velocidade a câmera abre o campo de visão e treme "
                   "levemente.",
                   "As in GTA San Andreas and Vice City Stories: at high speed the camera widens its field of view and shakes "
                   "slightly.");
            break;

        case 3: // INTERFACE
            section("IDIOMA", "LANGUAGE");
            // without its text file, Portuguese covers the menus and the game's own text stays in English
            static const bool ptText = std::filesystem::exists(app.root / "assets" / "lang" / "portuguese.gxt") ||
                                       std::filesystem::exists(app.root / "launcher" / "assets" / "lang" / "portuguese.gxt");
            cycle("#lang", "Idioma do jogo e menus", "Game & Menu Language", s.game_language,
                  {{0, "English", "English"},
                   {1, "Français", "Français"},
                   {2, "Deutsch", "Deutsch"},
                   {3, "Italiano", "Italiano"},
                   {4, "Español", "Español"},
                   {5, "Русский", "Русский"},
                   {6, "日本語", "日本語"},
                   {7, ptText ? "Português (Brasil)" : "Português (só menus)", ptText ? "Português (Brasil)" : "Português (menus only)"}},
                  "IDIOMA DO JOGO E MENUS", "GAME & MENU LANGUAGE",
                  "Altera o idioma dos textos/legendas do jogo e de todos os menus.",
                  "Changes both in-game text/subtitles and PC launcher menus across all supported languages.");
            section("LEGENDAS", "SUBTITLES");
            {
                const char *subTitlePt = "Exibe legendas e caixas de ajuda com fonte Oswald SemiBold nítida, contorno, caixa "
                                         "escura e escala ajustável.";
                const char *subTitleEn = "Renders dialogue subtitles and help boxes cleanly using Oswald SemiBold, crisp "
                                         "outline, optional dark box and size scaling.";
                cycle("#sub_fnt", "Fonte das legendas", "Subtitle font", s.subtitle_font,
                      {{0, "Original", "Original"}, {1, "Oswald", "Oswald"}}, "FONTE DAS LEGENDAS", "SUBTITLE FONT", subTitlePt,
                      subTitleEn);
                slider("#sub_out", "Contorno das legendas", "Subtitle outline", s.subtitle_outline, 0, 100, 10, "%",
                       "CONTORNO DAS LEGENDAS", "SUBTITLE OUTLINE", subTitlePt, subTitleEn);
                slider("#sub_sz", "Tamanho das legendas", "Subtitle size", s.subtitle_size, 80, 150, 5, "%",
                       "TAMANHO DAS LEGENDAS", "SUBTITLE SIZE", subTitlePt, subTitleEn);
                toggle("#sub_sh", "Sombra das legendas", "Subtitle shadow", s.subtitle_shadow, "SOMBRA DAS LEGENDAS",
                       "SUBTITLE SHADOW", subTitlePt, subTitleEn);
                cycle("#sub_bg", "Fundo das legendas", "Subtitle background", s.subtitle_background,
                      {{0, "Desligado", "Off"}, {25, "Leve (25%)", "Light (25%)"}, {50, "Médio (50%)", "Medium (50%)"},
                       {75, "Escuro (75%)", "Dark (75%)"}},
                      "FUNDO DAS LEGENDAS", "SUBTITLE BACKGROUND", subTitlePt, subTitleEn);
                cycle("#sub_col", "Cor das legendas", "Subtitle colour", s.subtitle_colour,
                      {{0, "Do jogo", "Game's"}, {1, "Branco", "White"}}, "COR DAS LEGENDAS", "SUBTITLE COLOUR", subTitlePt,
                      subTitleEn);
            }
            section("TAMANHO E LEGIBILIDADE", "SIZE & READABILITY");
            cycle("#fnt", "Tamanho das fontes", "Font Scale", s.ui_font_scale,
                  {{90, "Compacta (90%)", "Compact (90%)"},
                   {100, "Padrão (100%)", "Default (100%)"},
                   {110, "Grande (110%)", "Large (110%)"},
                   {120, "Extra Grande (120%)", "Extra Large (120%)"},
                   {130, "Máxima (130%)", "Maximum (130%)"},
                   {140, "Acessibilidade (140%)", "Accessibility (140%)"}},
                  "TAMANHO DAS FONTES", "FONT SCALE",
                  "Acessibilidade: ajusta a escala de textos, listas e avisos em todos os menus.",
                  "Accessibility: adjusts the scale of text, lists and prompts across all menus.");
            cycle("#asp", "Proporção da tela", "Aspect Ratio", s.display_aspect,
                  {{0, "Automático", "Auto"}, {169, "16:9", "16:9"}, {219, "21:9", "21:9"}, {43, "4:3", "4:3"}},
                  "PROPORÇÃO DA TELA", "ASPECT RATIO", "Define a proporção de exibição do viewport.",
                  "Sets the viewport display aspect ratio.");
            cycle("#hud", "Layout do HUD", "HUD Layout", s.display_hud,
                  {{0, "Esticado", "Stretched"}, {1, "Centralizado 4:3", "Centered 4:3"}, {2, "Widescreen", "Widescreen"}},
                  "LAYOUT DO HUD", "HUD LAYOUT", "Widescreen mantém radar, dinheiro e armas perfeitamente proporcionais.",
                  "Widescreen keeps radar, cash and weapon HUD elements unstretched.");
            cycle("#prm", "Ícones de botões", "Button Prompts", s.button_prompts,
                  {{1, "Automático", "Auto"}, {2, "PlayStation", "PlayStation"}, {3, "Xbox", "Xbox"}, {4, "Teclado", "Keyboard"}},
                  "ÍCONES DE BOTÕES", "BUTTON PROMPTS", "Escolhe qual família de ícones de botão aparece na interface.",
                  "Selects which controller or keyboard prompt family appears across the UI.");
            cycle("#pst", "Estilo dos ícones", "Icon Style", s.prompt_style,
                  {{0, "Kenney", "Kenney"}, {1, "Clássico", "Classic"}}, "ESTILO DOS ÍCONES", "ICON STYLE",
                  "Kenney: ícones modernos e coloridos para cada controle e tecla. Clássico: os botões desenhados no estilo do próprio jogo.",
                  "Kenney: modern coloured icons for every controller and key. Classic: the buttons drawn in the game's own style.");
            cycle("#fpsc", "Contador de FPS", "FPS Counter", s.display_fps_counter,
                  {{0, "Desligado", "Off"}, {1, "Simples", "Simple"}, {2, "Detalhado", "Detailed"}}, "CONTADOR DE FPS",
                  "FPS COUNTER", "Exibe a taxa de quadros e tempo de frame no canto superior direito.",
                  "Displays current FPS and frame time in the top-right corner.");
            break;

        case 4: // CÂMERA
            section("VEÍCULO", "VEHICLE");
            toggle("#cam_recenter", "Recentralizar câmera do veículo", "Recenter vehicle camera", s.camera_vehicle_recenter,
                   "RECENTRALIZAR CÂMERA DO VEÍCULO", "RECENTER VEHICLE CAMERA",
                   "Ligado: como no jogo, a câmera volta para trás do veículo pouco depois de você parar de mexer o mouse. "
                   "Desligado: sem mola, a câmera fica apontada para onde está e não gira junto com o veículo; só o mouse a move. "
                   "Olhar para trás ou sair do veículo a solta.",
                   "On: as in the game, the camera swings back behind the vehicle shortly after you stop moving the mouse. "
                   "Off: no spring - the camera keeps pointing where it is and does not turn with the vehicle; only the mouse "
                   "moves it. Looking back or leaving the vehicle releases it.");
            section("CÂMERA LIVRE (F6)", "FREE CAMERA (F6)");
            slider("#fcs", "Velocidade da câmera livre", "Free Camera Speed", s.free_cam_speed, 25, 400, 25, "%",
                   "VELOCIDADE DA CÂMERA LIVRE", "FREE CAMERA SPEED",
                   "Multiplicador de velocidade de deslocamento quando a Câmera Livre (F6) está ativa.",
                   "Movement speed multiplier while Free Camera (F6) is active.");
            break;

        default: // ÁUDIO
            section("VOLUME", "VOLUME");
            slider("#vol", "Volume geral", "Master Volume", s.audio_volume, 0, 100, 5, "%", "VOLUME GERAL", "MASTER VOLUME",
                   "Volume geral do jogo.", "The game's overall volume.");
            slider("#mus", "Música e estações de rádio", "Music & Radio Stations", s.audio_music, 0, 100, 5, "%",
                   "MÚSICA E RÁDIO", "MUSIC & RADIO", "Volume das rádios e das cenas de vídeo.",
                   "Volume of the radio stations and cutscenes.");
            slider("#sfx", "Efeitos sonoros", "Sound Effects (SFX)", s.audio_sfx, 0, 100, 5, "%", "EFEITOS SONOROS",
                   "SOUND EFFECTS", "Controla o volume de tiros, motores, sirenes e diálogos.",
                   "Controls volume for gunfire, engines, sirens and speech.");
            cycle("#out", "Saída de som", "Sound Output", s.audio_output,
                  {{0, "Estéreo", "Stereo"}, {1, "Mono", "Mono"}, {2, "Lados trocados", "Sides swapped"}},
                  "SAÍDA DE SOM", "SOUND OUTPUT",
                   "Estéreo, mono (o mesmo som nos dois lados) ou estéreo com os lados trocados.",
                   "Stereo, mono (the same sound on both sides) or stereo with the sides swapped.");
            break;
        }

        // the game menu's "RESTAURAR PADRÃO" (X): every setting back to the game's default
        {
            y += px(10);
            bool hov = false;
            if (ui::vcActionRow("#cfg-reset", {tableR.x, y, tableR.w, rowH}, rowIdx++, tr("Restaurar padrão", "Reset defaults"),
                                tr("< Restaurar >", "< Reset >"), 0, &hov, editable))
            {
                s = lcs::settings::RuntimeSettings{};
                changed = true;
                sound::play(sound::Sfx::Play);
            }
            describe(hov, "RESTAURAR PADRÃO", "RESET DEFAULTS",
                     "Volta todas as configurações do jogo para o padrão (as teclas ficam em CONTROLES).",
                     "Puts every game setting back to its default (the keys are on CONTROLS).");
            y += rowH;
        }

        if (changed)
            app.saveGameConfig();

        ui::endScroll(scrollId, y);
        drawVcInspectorPanel(inspR, inspector);
    }

    // =================================================================================================================
    // TAB 4: SOBRE / ABOUT — Classic 1980s GTA: Vice City Menu Style
    // =================================================================================================================
    void drawAbout(Rect r)
    {
        App &app = *shell.app;
        launcher::GameConfig &cfg = app.gameConfig;
        if (!shell.backupsAsked && !app.busy())
        {
            shell.backupsAsked = true;
            app.startBackupList();
        }

        const Rect area = r.inset(px(38), px(10));
        const char *subTabs[3] = {
            tr("PROJETO", "PROJECT"),
            tr("ARQUIVOS & INSTALAÇÃO", "FILES & INSTALL"),
            tr("JOGOS SALVOS", "SAVED GAMES"),
        };
        const Rect tabBar{area.x, area.y, area.w, px(46)};
        drawVcCategoryBar(tabBar, subTabs, 3, shell.aboutSubTab);

        const float inspH = px(140);
        const Rect inspR{area.x, area.bottom() - inspH, area.w, inspH};
        const Rect tableR{area.x, tabBar.bottom() + px(6), area.w, inspR.y - tabBar.bottom() - px(12)};

        VcOptionInspector inspector{
            "GRAND THEFT AUTO: LIBERTY CITY STORIES (PC)",
            tr("Port nativo para PC: o libGame.so ARM64 do Android rodando sob JIT, com os gráficos HD do iPad, renderizado em Direct3D 12 ou Vulkan.",
               "Native PC port: the Android ARM64 libGame.so running under a JIT, with the iPad's HD art, rendered in Direct3D 12 or Vulkan."),
            tr("VERSÃO ", "VERSION ") + app.sourceVersion,
        };

        const ui::Id scrollId = ui::id("#vc-about-scroll", shell.aboutSubTab);
        ui::beginScroll(scrollId, tableR);
        float y = tableR.y;
        const float rowH = px(44);
        int rowIdx = 0;

        if (shell.aboutSubTab == 0)
        {
            ui::vcActionRow("#abt-title", {tableR.x, y, tableR.w, rowH}, rowIdx++,
                            tr("Projeto", "Project"), "Grand Theft Auto: Liberty City Stories (PC)", theme::kFaint);
            y += rowH;

            ui::vcActionRow("#abt-ver", {tableR.x, y, tableR.w, rowH}, rowIdx++,
                            tr("Versão", "Version"), app.sourceVersion, theme::kFaint);
            y += rowH;

            {
                bool hov = false;
                if (ui::vcActionRow("#abt-autoupdate", {tableR.x, y, tableR.w, rowH}, rowIdx++,
                                    tr("Procurar atualização", "Check for updates"),
                                    tr("< Buscar e Atualizar >", "< Check & Update >"), 0, &hov, !app.busy()))
                {
                    shell.tab = Tab::Game;
                    shell.buildConfirmOpen = false;
                    app.startUpdateAndBuild();
                }
                if (hov)
                {
                    inspector.title = tr("ATUALIZAR O PORT", "UPDATE THE PORT");
                    inspector.desc = tr("Procura uma versão nova no GitHub e pergunta antes de instalar. Se esta já é a mais nova, compila só o que mudou.",
                                        "Looks for a new version on GitHub and asks before installing it. If this is the newest, builds only what changed.");
                    inspector.badge = "GITHUB";
                }
                y += rowH;
            }
            {
                bool hov = false;
                const launcher::ShaderCacheStatus cache = launcher::inspectShaderCache(app.build);
                char cacheRight[128];
                if (cache.shaders > 0)
                {
                    std::snprintf(cacheRight, sizeof(cacheRight),
                                  app.isPt() ? "< Aquecer (%u shaders, %.1f MB) >" : "< Warm up (%u shaders, %.1f MB) >",
                                  cache.shaders, double(cache.bytes) / (1024.0 * 1024.0));
                    if (app.isPt())
                        std::replace(cacheRight, cacheRight + std::strlen(cacheRight), '.', ','); // 0,2 MB
                }
                else
                {
                    std::snprintf(cacheRight, sizeof(cacheRight), "%s", tr("< Aquecer o cache >", "< Warm up the cache >"));
                }
                if (ui::vcActionRow("#abt-scskiller", {tableR.x, y, tableR.w, rowH}, rowIdx++,
                                    tr("Cache de shaders", "Shader cache"), cacheRight, 0, &hov,
                                    !app.busy() && !app.gameRunning && !app.benchRunning()))
                {
                    shell.tab = Tab::Game;
                    shell.buildConfirmOpen = false;
                    shell.c64TerminalOpen = true;
                    app.startShaderCacheBuild();
                }
                if (hov)
                {
                    inspector.title = tr("CACHE DE SHADERS", "SHADER CACHE");
                    inspector.desc = tr("O jogo guarda cada shader que compila e, das próximas vezes, carrega do disco em vez de "
                                        "compilar no meio do jogo (as engasgadas da primeira vez). Aquecer roda o tour do benchmark "
                                        "sem janela e sem som, cerca de um minuto e meio, e compila os shaders mais comuns antes de "
                                        "jogar; os outros entram no cache enquanto você joga.",
                                        "The game keeps every shader it compiles and, from then on, loads it from disk instead of "
                                        "compiling it mid-game (the first-time hitches). Warming up runs the benchmark tour with no "
                                        "window and no sound, about a minute and a half, compiling the common shaders before you "
                                        "play; the rest are added while you play.");
                    inspector.badge = cache.shaders > 0 ? std::to_string(cache.shaders) + " SHADERS" : tr("VAZIO", "EMPTY");
                }
                y += rowH;
            }
            {
                bool hov = false;
                if (ui::vcActionRow("#abt-gh", {tableR.x, y, tableR.w, rowH}, rowIdx++,
                                    tr("Repositório Oficial no GitHub", "Official GitHub Repository"),
                                    "< github.com/willzmkv/gta-lcs-recomp >", 0, &hov))
                {
                    launcher::openUrl("https://github.com/willzmkv/gta-lcs-recomp");
                }
                if (hov)
                {
                    inspector.title = tr("REPOSITÓRIO OFICIAL", "OFFICIAL REPOSITORY");
                    inspector.desc = tr("Abre a página do projeto no GitHub com documentação técnica, código-fonte e releases.",
                                        "Opens the project GitHub page with technical documentation, source code and releases.");
                    inspector.badge = "GITHUB";
                }
                y += rowH;
            }
            {
                bool hov = false;
                if (ui::vcActionRow("#abt-steam", {tableR.x, y, tableR.w, rowH}, rowIdx++,
                                    tr("Integração com a Biblioteca Steam", "Steam Library Integration"),
                                    tr("< Adicionar à Steam >", "< Add to Steam >"), 0, &hov))
                {
                    std::string msg;
                    const bool ok = app.addToSteam(msg);
                    toast(msg, ok ? theme::kTeal : theme::kRed);
                }
                if (hov)
                {
                    inspector.title = tr("ADICIONAR À BIBLIOTECA STEAM", "ADD TO STEAM LIBRARY");
                    inspector.desc = tr("Cria o atalho na Steam com capa, banner, logo e ícone do jogo.",
                                        "Creates the Steam shortcut with the game's cover, banner, logo and icon.");
                    inspector.badge = "STEAM VDF";
                }
                y += rowH;
            }
            {
                bool hov = false;
                if (ui::vcActionRow("#abt-desk", {tableR.x, y, tableR.w, rowH}, rowIdx++,
                                    tr("Atalho na Área de Trabalho", "Desktop Shortcut"),
                                    tr("< Criar Atalho >", "< Create Shortcut >"), 0, &hov))
                {
                    std::string err;
                    toast(app.shortcut(err) ? tr("Atalho criado na Área de Trabalho!", "Desktop shortcut created!")
                                            : ("Erro: " + err),
                          err.empty() ? theme::kTeal : theme::kRed);
                }
                if (hov)
                {
                    inspector.title = tr("ATALHO NA ÁREA DE TRABALHO", "DESKTOP SHORTCUT");
                    inspector.desc = tr("Cria um atalho para o launcher na sua Área de Trabalho.",
                                        "Creates a shortcut to the launcher on your Desktop.");
                    inspector.badge = "WINDOWS .LNK";
                }
                y += rowH;
            }
        }
        else if (shell.aboutSubTab == 1)
        {
            {
                bool hov = false;
                const std::string androidStatus = app.gameFiles.android.ok
                                                      ? tr("ENCONTRADO", "FOUND")
                                                      : tr("< Selecionar Android >", "< Select Android >");
                if (ui::vcActionRow("#abt-android", {tableR.x, y, tableR.w, rowH}, rowIdx++,
                                    tr("Cópia do Android (.apk)", "Android copy (.apk)"), androidStatus, 0, &hov))
                {
                    chooseAndroidFile();
                }
                if (hov)
                {
                    inspector.title = tr("BASE ANDROID ARM64", "ANDROID ARM64 BASE");
                    inspector.desc = app.gameFiles.android.message;
                    inspector.badge = app.gameFiles.android.ok ? tr("VERIFICADO", "VERIFIED") : tr("PENDENTE", "MISSING");
                }
                y += rowH;
            }
            {
                bool hov = false;
                const std::string ipadStatus = app.gameFiles.ipad.ok
                                                   ? tr("ENCONTRADO", "FOUND")
                                                   : tr("< Selecionar iPad .ipa >", "< Select iPad .ipa >");
                if (ui::vcActionRow("#abt-ipad", {tableR.x, y, tableR.w, rowH}, rowIdx++,
                                    tr("Cópia do iPad (.ipa)", "iPad copy (.ipa)"), ipadStatus, 0, &hov))
                {
                    chooseIpadFile();
                }
                if (hov)
                {
                    inspector.title = tr("ASSETS HD iPAD (IPA)", "IPAD HD ASSETS (IPA)");
                    inspector.desc = app.gameFiles.ipad.message;
                    inspector.badge = app.gameFiles.ipad.ok ? tr("VERIFICADO", "VERIFIED") : tr("PENDENTE", "MISSING");
                }
                y += rowH;
            }
            {
                bool hov = false;
                if (ui::vcActionRow("#abt-builddir", {tableR.x, y, tableR.w, rowH}, rowIdx++,
                                    tr("Pasta de compilação", "Build folder"),
                                    launcher::pathText(app.build), 0, &hov))
                {
                    launcher::openFolder(app.build);
                }
                if (hov)
                {
                    inspector.title = tr("PASTA DE COMPILAÇÃO", "BUILD FOLDER");
                    inspector.desc = tr("Abre a pasta com os arquivos do compilador e os registros. O jogo fica na pasta do launcher.",
                                        "Opens the folder with the compiler's files and the logs. The game is in the launcher's folder.");
                    inspector.badge = tr("COMPILAÇÃO", "BUILD");
                }
                y += rowH;
            }
            {
                bool hov = false;
                if (ui::vcActionRow("#abt-changebuild", {tableR.x, y, tableR.w, rowH}, rowIdx++,
                                    tr("Trocar a pasta de compilação", "Change the build folder"),
                                    tr("< Escolher Pasta >", "< Choose Folder >"), 0, &hov, !app.busy()))
                {
                    chooseBuildDir(app.build);
                }
                if (hov)
                {
                    inspector.title = tr("TROCAR A PASTA DE COMPILAÇÃO", "CHANGE THE BUILD FOLDER");
                    inspector.desc = tr("Compila em outro disco ou pasta. O jogo continua na pasta do launcher.",
                                        "Builds on another drive or folder. The game stays in the launcher's folder.");
                    inspector.badge = tr("SELECIONAR PASTA", "SELECT FOLDER");
                }
                y += rowH;
            }
            {
                bool hov = false;
                if (ui::vcActionRow("#abt-setup", {tableR.x, y, tableR.w, rowH}, rowIdx++,
                                    tr("Diagnóstico de Ferramentas de Build", "Build Tools Diagnostics"),
                                    tr("< Verificar Ambiente >", "< Check Environment >"), 0, &hov))
                {
                    openSetup(-1);
                }
                if (hov)
                {
                    inspector.title = tr("DIAGNÓSTICO DE FERRAMENTAS DE COMPILAÇÃO", "BUILD TOOLS ENVIRONMENT DIAGNOSTICS");
                    inspector.desc = tr("Mostra o que já está pronto para compilar e o que falta: compilador, SDK do Windows, CMake e espaço.",
                                        "Shows what is ready for the build and what is missing: compiler, Windows SDK, CMake and space.");
                    inspector.badge = tr("FERRAMENTAS", "TOOLS");
                }
                y += rowH;
            }
            {
                bool hov = false;
                if (ui::vcActionRow("#abt-report", {tableR.x, y, tableR.w, rowH}, rowIdx++,
                                    tr("Relatório Técnico de Diagnóstico", "Technical Diagnostic Report"),
                                    tr("< Gerar Relatório >", "< Generate Report >"), 0, &hov, !app.busy()))
                {
                    app.startReport();
                }
                if (hov)
                {
                    inspector.title = tr("RELATÓRIO TÉCNICO DE DIAGNÓSTICO", "TECHNICAL DIAGNOSTIC REPORT");
                    inspector.desc = tr("Junta os registros e os dados do PC num zip, para mandar ao pedir ajuda. Sem arquivos do jogo, jogos salvos nem o seu nome.",
                                        "Collects the logs and the PC's details in a zip, to send when asking for help. No game files, no saves, not your name.");
                    inspector.badge = "DIAGNÓSTICO";
                }
                y += rowH;
            }
        }
        else
        {
            {
                bool hov = false;
                if (ui::vcActionRow("#abt-savesdir", {tableR.x, y, tableR.w, rowH}, rowIdx++,
                                    tr("Pasta dos jogos salvos", "Saved games folder"),
                                    tr("< Abrir Pasta >", "< Open Folder >"), 0, &hov))
                {
                    launcher::openFolder(app.savesFolder());
                }
                if (hov)
                {
                    inspector.title = tr("PASTA DOS JOGOS SALVOS", "SAVED GAMES FOLDER");
                    inspector.desc = launcher::pathText(app.savesFolder());
                    inspector.badge = "SAVES";
                }
                y += rowH;
            }
            {
                bool hov = false;
                if (ui::vcActionRow("#abt-backup-now", {tableR.x, y, tableR.w, rowH}, rowIdx++,
                                    tr("Fazer backup dos jogos salvos", "Back up saved games"),
                                    tr("< Fazer Backup Agora >", "< Backup Now >"), 0, &hov, !app.busy()))
                {
                    app.startBackup();
                    shell.backupsAsked = false;
                }
                if (hov)
                {
                    inspector.title = tr("BACKUP DOS JOGOS SALVOS", "SAVED GAMES BACKUP");
                    inspector.desc = tr("Cria uma cópia de segurança datada de todos os seus slots de salvamento atuais.",
                                        "Creates a timestamped backup copy of all your current save slots.");
                    inspector.badge = "BACKUP SEGURO";
                }
                y += rowH;
            }

            for (size_t i = 0; i < app.backups.size(); ++i)
            {
                const launcher::Json &b = app.backups[i];
                const std::string name = b["name"].str();
                bool hov = false;
                if (ui::vcActionRow("#abt-restore-" + name, {tableR.x, y, tableR.w, rowH}, rowIdx++,
                                    "Backup: " + name,
                                    tr("< Restaurar >", "< Restore >"), 0, &hov, !app.busy() && !app.gameRunning))
                {
                    shell.restoreName = name;
                    openDialog(Dialog::Restore);
                }
                if (hov)
                {
                    inspector.title = "BACKUP: " + name;
                    inspector.desc = b["saves"].str();
                    inspector.badge = tr("RESTAURAR SAVE", "RESTORE SAVE");
                }
                y += rowH;
            }
        }

        fillRemainingVcStripes(tableR, y, rowH, rowIdx);
        ui::endScroll(scrollId, y);

        drawVcInspectorPanel(inspR, inspector);
    }

    // =================================================================================================================
    // Legacy slide-over sheets (kept for Setup / Folder / CLI --screen sheet:...)
    // =================================================================================================================
    void drawSheets(Rect window)
    {
        App &app = *shell.app;
        if (shell.sheet != Sheet::None)
            shell.sheetShown = shell.sheet;
        ui::Widget &w = ui::widget(ui::id("#sheet"));
        if (w.fresh)
            shell.sheetSpring.snap(0);
        ui::spring(shell.sheetSpring, shell.sheet != Sheet::None ? 1.0f : 0.0f, 340, 0.88f);
        const float open = shell.sheetSpring.value;
        if (open <= 0.002f && shell.sheet == Sheet::None)
        {
            shell.sheetShown = Sheet::None;
            return;
        }
        Rect area = window;
        core::cutTop(area, px(56));
        const Layer previous = setLayer(Layer::Overlay);
        ui::beginLayer(kLayerSheet, shell.sheet != Sheet::None);

        rect(area, withAlpha(theme::kScrim, alphaOf(theme::kScrim) * core::clamp01(open)));
        const ui::Interaction scrim = ui::interact(ui::id("#scrim"), area, false);
        if (scrim.clicked)
            shell.sheet = Sheet::None;

        const float width = std::min(px(520), area.w * 0.9f);
        const Rect panel{area.right() - width * open, area.y, width, area.h};
        ui::blockInput(panel);
        shadow(panel.offset(-px(6), 0), theme::shade(0.8f * core::clamp01(open)), px(24), 0);
        rectEx(panel, theme::kBase, mix(theme::kBase, theme::kNight, 0.5f), {px(14), 0, 0, 0}, theme::ink(0.06f), ui::hairline());

        Rect inner = panel.inset(px(28), 0);
        float y = panel.y + px(24);
        drawText(kFontSemibold, px(22), inner.x, y + metrics(kFontSemibold, px(22)).ascent, theme::kText,
                 tr("Pasta de Build", "Build Folder"));
        if (ui::iconButton("#closesheet", theme::icon::kClose, {panel.right() - px(52), y - px(2), px(34), px(34)},
                           tr("Fechar (Esc)", "Close (Esc)"), true, px(12)))
            shell.sheet = Sheet::None;
        y += px(44);

        const Rect view{panel.x, y, panel.w, panel.bottom() - y};
        const ui::Id scroll = ui::id("#sheet-scroll", int(shell.sheetShown));
        ui::beginScroll(scroll, view);
        const Rect content{inner.x, y + px(4), inner.w, 0};
        float bottom = y + px(4);
        drawFolderBody(content, bottom);
        (void)app;
        ui::endScroll(scroll, bottom + px(24));
        ui::endLayer();
        setLayer(previous);
    }
}
