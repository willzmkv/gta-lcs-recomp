// The library on the left (the author's mark, "My games", the Liberty City Stories entry, the language) and across
// the top the tabs (JOGO, MODS, CONTROLES, CONFIGURAÇÕES, SOBRE) as the game menus' slanted chips, and the window's
// buttons. Laid out as the Vice City Stories launcher's; drawn in Liberty City Stories' colours.
#include "shell.h"

#include "model/sound.h"
#include "platform/platform.h"

namespace screens
{
    using namespace render;
    using core::mix;
    using core::rgb;
    using core::withAlpha;
    using ui::label;

    namespace
    {
        bool windowButton(std::string_view idLabel, char32_t icon, Rect r, bool close, bool darkInk)
        {
            const ui::Interaction in = ui::interact(ui::id(idLabel), r, false);
            const float hover = in.w->hover;
            if (close)
                rect(r, withAlpha(rgb(0xC42B1C), hover * (1.0f - 0.25f * in.w->press)));
            else
                rect(r, withAlpha(darkInk ? rgb(0x000000) : rgb(0xFFFFFF), 0.08f * hover + 0.05f * in.w->press));

            const Color baseCol = darkInk ? rgb(0x140D20) : theme::kDim;
            const Color hoverCol = close ? rgb(0xFFFFFF) : (darkInk ? rgb(0x000000) : theme::kText);
            const Color c = mix(baseCol, hoverCol, hover);
            drawIcon(kFontIcons, px(10.5f), r.cx(), r.cy(), platform::window.focused ? c : withAlpha(c, 0.55f), icon);
            return in.clicked;
        }

        bool topTabButton(std::string_view idLabel, std::string_view text, Rect r, bool active, bool darkInk,
                          std::vector<Rect> &hits)
        {
            hits.push_back(r);
            const ui::Interaction in = ui::interact(ui::id(idLabel), r, true);
            ui::Widget &w = *in.w;
            if (w.fresh)
                w.t = active ? 1.0f : 0.0f;
            ui::animate(w.t, active ? 1.0f : 0.0f, 18.0f);

            (void)darkInk;
            // the game menus' tab chip: a parallelogram, white with dark ink when chosen, outlined when not
            const Rect chip = r.inset(0, px(9)).scaled(1.0f - 0.03f * w.press);
            const float lean = chip.h * 0.30f;
            const float q[8] = {chip.x + lean, chip.y, chip.right(), chip.y, chip.right() - lean, chip.bottom(), chip.x, chip.bottom()};
            if (w.t < 0.99f)
            {
                quad(q, theme::ink(0.10f * w.hover));
                const Color edge = theme::ink(0.22f + 0.22f * w.hover);
                const float t = ui::hairline();
                line(q[0], q[1], q[2], q[3], t, edge);
                line(q[2], q[3], q[4], q[5], t, edge);
                line(q[4], q[5], q[6], q[7], t, edge);
                line(q[6], q[7], q[0], q[1], t, edge);
            }
            if (w.t > 0.01f)
                quad(q, withAlpha(theme::current.ink, w.t * core::alphaOf(theme::current.ink)));
            const Color textCol = mix(mix(theme::kDim, theme::kText, w.hover), theme::selectionText(), w.t);
            label(kFontDisplay, px(14.5f), chip, textCol, ui::upper(text), ui::Align::Centre);
            return in.clicked;
        }
    }

    void drawSidebar(Rect sidebar)
    {
        App &app = *shell.app;
        rect(sidebar, theme::kBase);
        rect({sidebar.right() - 1, sidebar.y, 1, sidebar.h}, theme::ink(0.07f));

        // Top Brand Header
        const Rect logoRect{sidebar.x + px(16), sidebar.y + px(22), px(68), px(31)};
        if (imageInfo(ImageId::BrandLogo).valid)
        {
            image(logoRect, ImageId::BrandLogo);
        }
        else
        {
            label(kFontDisplay, px(15), logoRect, theme::kPinkHi, "LCS", ui::Align::Centre);
        }
        const float brandTextX = logoRect.right() + px(10);
        const float brandTextW = sidebar.right() - brandTextX - px(10);
        label(kFontDisplay, px(14.0f), {brandTextX, sidebar.y + px(19), brandTextW, px(19)}, theme::kText, "LCS PC");
        label(kFontBody, px(11.5f), {brandTextX, sidebar.y + px(38), brandTextW, px(17)}, theme::kFaint, "Launcher");

        // Horizontal divider
        const float divY = sidebar.y + px(80);
        rect({sidebar.x + px(16), divY, sidebar.w - px(32), 1}, theme::ink(0.08f));

        // "MEUS JOGOS": the library (one game today; Vice City Stories may join it)
        label(kFontDisplay, px(14.0f), {sidebar.x + px(20), divY + px(18), sidebar.w - px(32), px(22)}, theme::kDim,
              tr("MEUS JOGOS", "MY GAMES"));

        // the game's entry: the game menus' white selection (dark ink) when it is the page shown or hovered
        const Rect card{sidebar.x + px(8), divY + px(50), sidebar.w - px(16), px(54)};
        const ui::Interaction in = ui::interact(ui::id("#sidebar-lcs-game"), card, true);
        const float hover = in.w->hover;
        const bool isGameActive = (shell.mode == Mode::Home && shell.tab == Tab::Game && shell.sheet == Sheet::None);
        const float sel = std::max(hover, isGameActive ? 1.0f : 0.0f);
        rect(card, theme::ink(0.04f));
        if (sel > 0.01f)
            gradient(card, theme::ink(0.97f * sel), theme::ink(0.34f * sel), {}, Gradient::Horizontal);

        const Rect iconRect{card.x + px(10), card.cy() - px(17), px(34), px(34)};
        if (imageInfo(ImageId::GameIcon).valid)
            image(iconRect, ImageId::GameIcon, px(3));
        else
            rect(iconRect, theme::kPink, px(3));

        const float tx = iconRect.right() + px(10);
        const float tw = card.right() - tx - px(8);
        label(kFontSemibold, px(11.0f), {tx, card.y + px(10), tw, px(16)}, mix(theme::kDim, theme::selectionText(), sel), "Grand Theft Auto:");
        label(kFontDisplay, px(14.0f), {tx, card.y + px(26), tw, px(19)}, mix(theme::kText, theme::selectionText(), sel), "LIBERTY CITY STORIES");

        if (in.clicked)
        {
            shell.tab = Tab::Game;
            shell.tabSince = ui::state.time;
            shell.setupOpen = false;
            shell.sheet = Sheet::None;
            sound::play(sound::Sfx::Nav);
        }

        // Bottom Language Switcher: PT-BR | EN
        const Rect langBox{sidebar.x + px(16), sidebar.bottom() - px(44), sidebar.w - px(32), px(28)};
        const Rect ptBtn{langBox.x, langBox.y, langBox.w * 0.5f - px(3), langBox.h};
        const Rect enBtn{langBox.x + langBox.w * 0.5f + px(3), langBox.y, langBox.w * 0.5f - px(3), langBox.h};
        const bool isPt = app.isPt();

        auto drawLangPill = [&](std::string_view idStr, std::string_view txt, Rect b, bool active) {
            const ui::Interaction lin = ui::interact(ui::id(idStr), b, true);
            const Color bg = active ? theme::kPink : theme::ink(0.05f + 0.08f * lin.w->hover);
            rect(b.scaled(1.0f - 0.04f * lin.w->press), bg, px(3));
            label(kFontDisplay, px(13.0f), b, active ? theme::kOnPink : theme::kDim, txt, ui::Align::Centre);
            return lin.clicked;
        };

        if (drawLangPill("#lang-pt", "PT-BR", ptBtn, isPt) && !isPt)
        {
            app.settings.language = "pt";
            app.settings.languageChosen = true;
            sound::play(sound::Sfx::Nav);
            app.saveSettings();
        }
        if (drawLangPill("#lang-en", "ENGLISH", enBtn, !isPt) && isPt)
        {
            app.settings.language = "en";
            app.settings.languageChosen = true;
            sound::play(sound::Sfx::Nav);
            app.saveSettings();
        }
    }

    float drawTitleBar(Rect window)
    {
        App &app = *shell.app;
        const float h = px(56);
        const Rect bar{window.x, window.y, window.w, h};
        ui::beginLayer(kLayerSheet, false);
        struct EndLayer
        {
            ~EndLayer() { ui::endLayer(); }
        } endLayer;

        // Dark Noir LCS header backdrop: always light ink on dark surfaces
        const bool onBrightSky = false;

        std::vector<Rect> hits;
        Rect right = bar;
        const float bw = px(44);
        const Rect closeR = core::cutRight(right, bw);
        const Rect maxR = core::cutRight(right, bw);
        const Rect minR = core::cutRight(right, bw);
        hits.push_back(closeR);
        hits.push_back(minR);

        if (windowButton("#close", theme::icon::kClose, closeR, true, onBrightSky))
            requestQuit(app);
        if (windowButton("#max", platform::window.maximized ? theme::icon::kRestore : theme::icon::kMaximize, maxR, false, onBrightSky))
            platform::toggleMaximize();
        if (windowButton("#min", theme::icon::kMinimize, minR, false, onBrightSky))
            platform::minimize();

        // Top Navigation Tabs: JOGO/GAME | MODS | CONTROLES/CONTROLS | CONFIGURAÇÕES/OPTIONS | SOBRE/ABOUT
        struct NavTab
        {
            const char *id;
            const char *label;
            Tab tab;
        };
        const NavTab tabs[] = {
            {"#nav-game", tr("JOGO", "GAME"), Tab::Game},
            {"#nav-mods", "MODS", Tab::Mods},
            {"#nav-controls", tr("CONTROLES", "CONTROLS"), Tab::Controls},
            {"#nav-settings", tr("CONFIGURAÇÕES", "OPTIONS"), Tab::Settings},
            {"#nav-about", tr("SOBRE", "ABOUT"), Tab::About},
        };

        const float mainLeft = window.x + px(kSidebarWidth);
        const float mainW = window.w - px(kSidebarWidth);
        float totalTabsW = 0;
        constexpr int kTabCount = 5;
        float tabWidths[kTabCount] = {};
        for (int i = 0; i < kTabCount; ++i)
        {
            tabWidths[i] = std::ceil(measure(kFontDisplay, px(14.5f), ui::upper(tabs[i].label)) + px(34));
            totalTabsW += tabWidths[i];
        }
        const float tabGap = px(6);
        totalTabsW += tabGap * (kTabCount - 1);

        float tabX = std::max(mainLeft + px(20), mainLeft + mainW * 0.28f);
        if (tabX + totalTabsW > minR.x - px(16))
            tabX = std::max(mainLeft + px(16), minR.x - px(16) - totalTabsW);

        for (int i = 0; i < kTabCount; ++i)
        {
            const Rect tabR{tabX, bar.y + px(8), tabWidths[i], h - px(10)};
            const bool active = (shell.tab == tabs[i].tab && !shell.setupOpen && shell.mode != Mode::Task);
            if (topTabButton(tabs[i].id, tabs[i].label, tabR, active, onBrightSky, hits))
            {
                shell.tab = tabs[i].tab;
                shell.tabSince = ui::state.time;
                shell.setupOpen = false;
                shell.sheet = Sheet::None;
                sound::play(sound::Sfx::Nav);
                if (tabs[i].tab == Tab::Mods)
                    app.refreshMods();
            }
            tabX += tabWidths[i] + tabGap;
        }

        platform::Chrome chrome;
        chrome.caption = bar;
        chrome.maximizeButton = maxR;
        chrome.buttons = hits;
        platform::setChrome(chrome);
        return h;
    }
}
