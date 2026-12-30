#include "ui/global_menu.h"

#include "core/config.h"
#include "game/lcs_prompts.h"
#include "game/lcs_execution.h"
#include "game/lcs_save_thumbs.h"
#include "game/lcs_subtitles.h"
#include "game/lcs_trainer.h"
#include "graphics/gfx_backend.h"
#include "graphics/render_bridge.h"
#include "graphics/window.h"
#include "input/input_system.h"
#include "input/mouse_aim.h"
#include "input/pc_controls.h"
#include "settings/settings.h"
#include "settings/settings_io.h"
#include "ui/ui_assets.h"
#include "ui/ui_loc.h"
#include "ui/ui_theme.h"
#include "vfs/logical_fs.h"

#include <algorithm>
#include <utility>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <functional>
#include <string>
#include <vector>

#if defined(LCS_PLATFORM_WINDOWS)
#include <windows.h>  // GetAsyncKeyState / GetKeyNameTextA for key rebinding (NOMINMAX from CMake)
#endif

namespace ui
{
    namespace
    {
        bool g_open = false;
        bool g_justOpened = false;
        GlobalTab g_tab = GlobalTab::Jogo;

        // Selection indices per screen
        int g_hubSel = 0;
        int g_jogoSubView = 0;      // 0 hub, 4 JOGO panel, 1 save, 2 load, 3 new game?, 5 quit? (drawTabJogo)
        bool g_saveZone = false;    // opened by the save pickup: SALVAR only, back closes the menu
        void (*g_saveZoneOnClose)() = nullptr;
        int g_jogoSlotSel = 0;      // 0..8 (Slots 1..8 + Slot 9 AutoSave)
        int g_jogoConfirmSlot = -1; // >=0 when confirming overwrite or load of a slot
        int g_jogoConfirmBtn = 0;   // 0=Confirmar, 1=Cancelar
        int g_mmSel = 0;            // Main Menu bottom-bar index
        int g_mmSubView = 0;        // 0=Main bar, 1=Load Slot picker, 2=Confirm New Game, 3=Confirm Quit
        int g_mmSlotSel = 0;
        int g_mmConfirmSlot = -1;
        int g_mmConfirmBtn = 0;     // 0=Confirmar, 1=Cancelar
        float g_mmAnimTime = 0.0f;
        int g_briefFilter = 0; // 0=Tudo, 1=Dialogo, 2=Ajuda, 3=Objetivo
        int g_cfgSubTab = 0;   // 0=Esquema, 1=Controle, 2=Jogabilidade, 3=Tela, 4=Graficos, 5=Interface, 6=Camera, 7=Audio
        int g_cfgRow = 0;
        int g_cfgReveal = 0;  // frames left to scroll the chosen row into view (captures)
        int g_cfgLastRows = 0;
        int g_schemePreset = 4;  // 0=Xbox, 1=PS5, 2=PS2, 3=Switch, 4=Teclado & Mouse
        int g_schemePreview = 0; // 0=A pe, 1=Mira, 2=Corpo a corpo, 3=Veiculos

        // Keyboard / mouse rebinding (Settings > Controle): the bind being captured, and whether every
        // key was released since the capture started (so Enter / the click that started it is not taken).
        int *g_bindCapture = nullptr;
        bool g_bindCaptureArmed = false;

        // Display name of a Win32 virtual-key code as PCControls binds it (16 / 17 / 18 = either Shift /
        // Ctrl / Alt).
        std::string vkDisplayName(int vk)
        {
            switch (vk)
            {
            case 0: return "—";
            case 1: return "LMB";
            case 2: return "RMB";
            case 4: return "MMB";
            case 5: return "MOUSE 4";
            case 6: return "MOUSE 5";
            case 8: return "BACKSPACE";
            case 9: return "TAB";
            case 13: return "ENTER";
            case 16: return "SHIFT";
            case 17: return "CTRL";
            case 18: return "ALT";
            case 20: return "CAPS LOCK";
            case 27: return "ESC";
            case 32: return "ESPAÇO";
            case 33: return "PAGE UP";
            case 34: return "PAGE DOWN";
            case 35: return "END";
            case 36: return "HOME";
            case 37: return "SETA ESQ.";
            case 38: return "SETA CIMA";
            case 39: return "SETA DIR.";
            case 40: return "SETA BAIXO";
            case 45: return "INSERT";
            case 46: return "DELETE";
            case 160: return "SHIFT ESQ.";
            case 161: return "SHIFT DIR.";
            case 162: return "CTRL ESQ.";
            case 163: return "CTRL DIR.";
            case 164: return "ALT ESQ.";
            case 165: return "ALT GR";
            default: break;
            }
            if ((vk >= 'A' && vk <= 'Z') || (vk >= '0' && vk <= '9')) return std::string(1, static_cast<char>(vk));
            if (vk >= 0x60 && vk <= 0x69) return "NUM " + std::to_string(vk - 0x60);
            if (vk >= 0x70 && vk <= 0x87) return "F" + std::to_string(vk - 0x6f);
            char buf[64] = {};
#if defined(LCS_PLATFORM_WINDOWS)
            const UINT sc = MapVirtualKeyA(static_cast<UINT>(vk), 0 /* MAPVK_VK_TO_VSC */);
            if (sc && GetKeyNameTextA(static_cast<LONG>(sc << 16), buf, sizeof(buf)) > 0) return buf;
#endif
            std::snprintf(buf, sizeof(buf), "VK %d", vk);
            return buf;
        }

        // While a bind is being captured: the first key or mouse button pressed after everything was
        // released, as PCControls binds it (left / right Shift and Ctrl become either); 27 (Esc) cancels.
        int pollCapturedVk()
        {
#if defined(LCS_PLATFORM_WINDOWS)
            int pressed = 0;
            for (int vk = 1; vk < 255; ++vk)
            {
                if (vk == 16 || vk == 17 || vk == 18) continue; // generic codes: the L/R ones report
                if (GetAsyncKeyState(vk) & 0x8000) { pressed = vk; break; }
            }
            if (!g_bindCaptureArmed)
            {
                if (pressed == 0) g_bindCaptureArmed = true;
                return 0;
            }
            if (pressed == 160 || pressed == 161) return 16;
            if (pressed == 162 || pressed == 163) return 17;
            return pressed;
#else
            return 0;
#endif
        }
        bool g_mapShowLegend = true;
        int g_modsRow = 0;
        int g_trainerCat = 0; // 0=Jogador, 1=Armas, 2=Veiculos, 3=Teleporte, 4=Camera, 5=Mundo
        int g_trainerRow = 0;
        int g_trainerLastRows = 0;

        // Trainer selector states
        int g_wantedLevel = 0;
        int g_moneyIdx = 1;
        int g_weaponIdx = 0;
        int g_vehicleIdx = 0;
        int g_weatherIdx = 0;
        int g_timeHour = 12;

        // Interactive Liberty City Map state
        float g_mapPanX = 0.0f;
        float g_mapPanY = 0.0f;
        float g_mapZoom = 1.0f;
        bool g_mapInit = false;

        // Smooth UI transition & gliding selection bar animation state
        float g_uiDt = 1.0f / 60.0f;
        float g_menuGlowTime = 0.0f;
        float g_tabFade = 1.0f;
        float g_tabSlide = 0.0f;
        float g_subViewFade = 1.0f;
        float g_hubBarY = -1.0f;
        float g_cfgBarY = -1.0f;
        float g_trainerBarY = -1.0f;
        float g_modsBarY = -1.0f;
        float g_slotBarY = -1.0f;
        float g_briefBarY = -1.0f;
        float g_topTabX = -1.0f;
        float g_topTabW = 0.0f;
        float g_mmBarX = -1.0f;
        float g_mmBarW = 0.0f;
        bool g_justClosedToMain = false;
        bool g_backRequested = false;  // a footer VOLTAR clicked: handled like Esc on the next frame
        float g_blurAmount = 0.0f;     // globalMenuBackdropBlur, eased towards the screen's need
        double g_lastSliderSfxTime = -10.0;

        inline void playMenuSfx(lcs::game::MenuSfx sfx)
        {
            lcs::game::LCSTrainer::instance().play_menu_sfx(sfx);
        }

        inline void triggerViewTransition(float slideDir = 1.0f)
        {
            g_tabFade = 0.0f;
            g_tabSlide = slideDir * 16.0f;
            g_hubBarY = -1.0f;
            g_cfgBarY = -1.0f;
            g_trainerBarY = -1.0f;
            g_modsBarY = -1.0f;
            g_slotBarY = -1.0f;
            g_briefBarY = -1.0f;
        }

        inline float smoothStepFactor(float speed)
        {
            return std::clamp(1.0f - std::exp(-speed * std::clamp(g_uiDt, 0.001f, 0.05f)), 0.04f, 1.0f);
        }

        inline float glideFloat(float &cur, float target, float speed = 22.0f)
        {
            if (cur < -0.5f)
                cur = target;
            else
                cur += (target - cur) * smoothStepFactor(speed);
            return cur;
        }

        // Layout unit helpers (1920x1080 reference space + user font accessibility scale)
        // The settings' and the trainer's lists: from under the tabs to above the footer, so that few options are out of
        // sight even with large text.
        constexpr float kListTop = 160.0f, kListBottom = 976.0f, kListRow = 52.0f;

        struct Layout
        {
            float sw = 1920.0f;
            float sh = 1080.0f;
            float unit = 1.0f;
            float ox = 0.0f;
            float contentW = 1920.0f;
            float fontScale = 1.0f;

            float u(float v) const { return v * unit; }
            float ux(float v) const { return ox + v * unit; }
            float uf(float v) const { return v * unit * fontScale; }
            float rf(float v) const { return v * unit * (1.0f + std::max(0.0f, fontScale - 1.0f) * 0.72f); }
        };

        Layout computeLayout(const ImGuiIO &io)
        {
            Layout L;
            L.sw = std::max(320.0f, io.DisplaySize.x);
            L.sh = std::max(240.0f, io.DisplaySize.y);
            // Reference 1920x1080; on ultrawide (>16:9), keep comfortable centered 16:9 stage while backdrop fills 100%
            L.unit = std::min(L.sw / 1920.0f, L.sh / 1080.0f);
            L.contentW = 1920.0f * L.unit;
            L.ox = (L.sw - L.contentW) * 0.5f;
            L.fontScale = std::clamp(static_cast<float>(lcs::settings::get().ui_font_scale) / 100.0f, 0.85f, 1.45f);
            return L;
        }

        // ---- Shared visual primitives: GTA VI's menu language in Liberty City Stories' colours ----------------------

        // Upper case for the menu's condensed labels: ASCII, Latin-1 accents (á -> Á) and Cyrillic; other
        // scripts (Japanese) pass through.
        std::string upperUtf8(const char *text)
        {
            std::string out(text ? text : "");
            for (size_t i = 0; i < out.size(); ++i)
            {
                unsigned char c = static_cast<unsigned char>(out[i]);
                if (c >= 'a' && c <= 'z')
                {
                    out[i] = static_cast<char>(c - 32);
                }
                else if (c == 0xC3 && i + 1 < out.size())
                {
                    const unsigned char d = static_cast<unsigned char>(out[i + 1]);
                    if (d >= 0xA0 && d <= 0xBE && d != 0xB7) out[i + 1] = static_cast<char>(d - 0x20);
                    ++i;
                }
                else if ((c == 0xD0 || c == 0xD1) && i + 1 < out.size())
                {
                    const unsigned char d = static_cast<unsigned char>(out[i + 1]);
                    if (c == 0xD0 && d >= 0xB0 && d <= 0xBF) out[i + 1] = static_cast<char>(d - 0x20);
                    else if (c == 0xD1 && d >= 0x80 && d <= 0x8F) { out[i] = static_cast<char>(0xD0); out[i + 1] = static_cast<char>(d + 0x20); }
                    else if (c == 0xD1 && d >= 0x90 && d <= 0x9F) { out[i] = static_cast<char>(0xD0); out[i + 1] = static_cast<char>(d - 0x10); }
                    ++i;
                }
                else if (c >= 0x80)
                {
                    while (i + 1 < out.size() && (static_cast<unsigned char>(out[i + 1]) & 0xC0) == 0x80) ++i;
                }
            }
            return out;
        }

        // A character cut out of an official artwork (ui::assets::characterArt), as tall as `heightFrac` of the
        // screen and standing on its bottom edge. It stands against the screen edge on the side the art is
        // cut along (the left one when it is cut on neither side), at most `maxWidthFrac` of the screen wide.
        // `inner` gets the x of its edge facing the rest of the screen. Returns true when it stands on the right.
        bool drawCharacterArt(ImDrawList *dl, const Layout &L, ui::assets::Character who, float heightFrac, float maxWidthFrac,
                              float alpha, float slide, float &inner)
        {
            const auto &art = ui::assets::characterArt(who);
            const bool right = art.cutRight && !art.cutLeft;
            inner = right ? L.sw - L.ox : L.ox;
            if (!art.tex.valid())
                return right;
            const auto &ch = art.tex;
            const float aspectFix = (ch.w == ch.h) ? 0.74f : 1.0f;  // the iPad portraits are stretched to squares
            const float aspect = static_cast<float>(ch.w) / static_cast<float>(std::max(1, ch.h)) * aspectFix;
            const float artH = std::min(L.sh * heightFrac, L.contentW * maxWidthFrac / aspect);
            const float artW = artH * aspect;
            const float x = right ? (L.sw - L.ox - artW - slide) : (L.ox + slide);
            const int a = static_cast<int>(std::clamp(alpha, 0.0f, 1.0f) * 255.0f);
            dl->AddImage(ch.id, ImVec2(x, L.sh - artH), ImVec2(x + artW, L.sh), ImVec2(0, 0), ImVec2(1, 1), IM_COL32(255, 255, 255, a));
            inner = right ? x : x + artW;
            return right;
        }

        // The menu's backdrop: a diagonal dusk gradient (dark wine bottom-left, crimson glow top-right) with
        // Liberty City's skyline (the iPad sub-menu art) as a darker silhouette along the bottom, where
        // GTA VI has its palms.
        void drawBackdrop(ImDrawList *dl, const Layout &L)
        {
            using namespace palette;
            dl->AddRectFilledMultiColor(ImVec2(0, 0), ImVec2(L.sw, L.sh),
                                        u32(kBgMid), u32(kBgWarm), u32(kBgMid), u32(kBgDeep));
            const auto &sky = ui::assets::skylineTexture();
            if (sky.valid())
            {
                // The texture's top half holds the skyline (1024x256): kept at its own aspect, as wide as
                // the screen, standing on the bottom edge.
                const float h = L.sw * 0.25f;
                dl->AddImage(sky.id, ImVec2(0, L.sh - h), ImVec2(L.sw, L.sh), ImVec2(0, 0), ImVec2(1, 0.5f),
                             u32(kSkyline, 0.62f));
            }
        }

        // The selection: white on the left fading towards the backdrop on the right (GTA VI's rows).
        void drawSelectionFill(ImDrawList *dl, ImVec2 p0, ImVec2 p1, float alpha)
        {
            using namespace palette;
            dl->AddRectFilledMultiColor(p0, p1, u32(kSelectBar, 0.96f * alpha), u32(kSelectBar, 0.68f * alpha),
                                        u32(kSelectBar, 0.68f * alpha), u32(kSelectBar, 0.96f * alpha));
        }

        // A sub-tab (GTA VI's settings tabs): a slanted chip, white with ink text when active, outlined otherwise.
        void drawTabChip(ImDrawList *dl, const Layout &L, ImVec2 p0, ImVec2 p1, bool active, bool hov, float alpha)
        {
            using namespace palette;
            const float k = (p1.y - p0.y) * 0.16f;
            const ImVec2 a(p0.x + k, p0.y), b(p1.x + k, p0.y), c(p1.x - k, p1.y), d(p0.x - k, p1.y);
            if (active)
            {
                dl->AddQuadFilled(a, b, c, d, u32(kSelectBar, 0.97f * alpha));
            }
            else
            {
                dl->AddQuadFilled(a, b, c, d, u32(kWhite, (hov ? 0.12f : 0.04f) * alpha));
                dl->AddQuad(a, b, c, d, u32(kWhite, (hov ? 0.55f : 0.30f) * alpha), std::max(1.0f, L.u(1.2f)));
            }
        }

        // A heading's rule: a 2 px crimson line fading out to the right.
        void drawHeaderRule(ImDrawList *dl, const Layout &L, float x0, float x1, float y, float alpha)
        {
            using namespace palette;
            const float t = std::max(1.0f, L.u(2.0f));
            dl->AddRectFilledMultiColor(ImVec2(x0, y), ImVec2(x1, y + t), u32(kCrimson, alpha), u32(kCrimson, 0.0f),
                                        u32(kCrimson, 0.0f), u32(kCrimson, alpha));
        }

        // A screen's title, with an optional breadcrumb above it ("JOGO /" over "SALVAR").
        void drawPageTitle(ImDrawList *dl, const Layout &L, float x, float alpha, const char *crumb, const char *title)
        {
            using namespace palette;
            float y = L.u(30.0f);
            if (crumb && crumb[0])
            {
                ImGui::PushFont(fontCondensed(), L.uf(30.0f));
                dl->AddText(ImVec2(x, y), u32(kDim, 0.62f * alpha), crumb);
                y += ImGui::GetFontSize() * 1.12f;
                ImGui::PopFont();
            }
            ImGui::PushFont(fontCondensed(), L.uf(crumb && crumb[0] ? 44.0f : 36.0f));
            dl->AddText(ImVec2(x, y), u32(kWhite, alpha), title);
            ImGui::PopFont();
        }

        // "1 / 25": the position white, the total muted.
        void drawCounter(ImDrawList *dl, const Layout &L, float x, float y, int cur, int total, float alpha)
        {
            using namespace palette;
            char a[16], b[24];
            std::snprintf(a, sizeof(a), "%d", cur);
            std::snprintf(b, sizeof(b), "  /  %d", total);
            ImGui::PushFont(fontRegular(), L.uf(22.0f));
            dl->AddText(ImVec2(x, y), u32(kWhite, alpha), a);
            dl->AddText(ImVec2(x + ImGui::CalcTextSize(a).x, y), u32(kMuted, alpha), b);
            ImGui::PopFont();
        }

        // A folded map (three panels, the middle one raised), drawn to sit with the iPad menu glyphs.
        void drawMapGlyph(ImDrawList *dl, ImVec2 c, float size, ImU32 col)
        {
            const float w = size * 0.92f, h = size * 0.80f;
            const float x0 = c.x - w * 0.5f, y0 = c.y - h * 0.5f;
            const float pw = w / 3.0f, lift = h * 0.10f, gap = std::max(1.0f, size * 0.06f);
            for (int i = 0; i < 3; ++i)
            {
                const float a = x0 + i * pw + (i > 0 ? gap * 0.5f : 0.0f);
                const float b = x0 + (i + 1) * pw - (i < 2 ? gap * 0.5f : 0.0f);
                const float top0 = y0 + (i == 1 ? 0.0f : lift), top1 = y0 + (i == 1 ? lift : 0.0f);
                const float bot0 = y0 + h - (i == 1 ? lift : 0.0f), bot1 = y0 + h - (i == 1 ? 0.0f : lift);
                dl->AddQuadFilled(ImVec2(a, top0), ImVec2(b, top1), ImVec2(b, bot1), ImVec2(a, bot0), col);
            }
        }

        struct PromptPart
        {
            const ui::assets::RealTexture *tex = nullptr;
            std::string sep;
            float w = 0.0f;
            float h = 0.0f;
        };

        bool buildPromptCluster(const Layout &L, int platPreset, const char *keyTxt,
                                std::vector<PromptPart> &outParts, float &outTotalW, float &outMaxH)
        {
            outParts.clear();
            outTotalW = 0.0f;
            outMaxH = 0.0f;
            if (!keyTxt || !keyTxt[0])
                return false;

            auto pushIcon = [&](const char *tok, float iconH) -> bool {
                const auto &tex = ui::assets::inputPromptTexture(platPreset, tok);
                if (!tex.valid())
                    return false;
                const float iconW = iconH * (static_cast<float>(tex.w) / static_cast<float>(std::max(1, tex.h)));
                outParts.push_back({&tex, {}, iconW, iconH});
                outTotalW += iconW;
                outMaxH = std::max(outMaxH, iconH);
                return true;
            };

            const std::string s(keyTxt);
            if (platPreset == 3 && s == "WASD")
            {
                static constexpr const char *kWasd[] = {"W", "A", "S", "D"};
                const float iconH = L.u(25.0f);
                const float gap = L.u(2.0f);
                for (int i = 0; i < 4; ++i)
                {
                    if (!pushIcon(kWasd[i], iconH))
                    {
                        outParts.clear();
                        return false;
                    }
                    if (i < 3)
                    {
                        outParts.push_back({nullptr, "", gap, iconH});
                        outTotalW += gap;
                    }
                }
                return true;
            }

            const size_t slashPos = s.find(" / ");
            if (slashPos != std::string::npos)
            {
                const std::string leftTok = s.substr(0, slashPos);
                const std::string rightTok = s.substr(slashPos + 3);
                const float iconH = L.u(28.0f);
                if (!pushIcon(leftTok.c_str(), iconH))
                {
                    outParts.clear();
                    return false;
                }
                ImGui::PushFont(fontSemibold(), L.u(15.0f));
                const ImVec2 slashSz = ImGui::CalcTextSize(" / ");
                ImGui::PopFont();
                outParts.push_back({nullptr, " / ", slashSz.x, slashSz.y});
                outTotalW += slashSz.x;
                outMaxH = std::max(outMaxH, slashSz.y);
                if (!pushIcon(rightTok.c_str(), iconH))
                {
                    outParts.clear();
                    return false;
                }
                return true;
            }

            if (pushIcon(s.c_str(), L.u(28.0f)))
                return true;
            outParts.clear();
            return false;
        }

        // Renders Kenney PNG prompt icons (with crisp pill fallback) and returns total width consumed.
        float drawPromptCluster(ImDrawList *dl, const Layout &L, int platPreset, const char *keyTxt,
                                float anchorX, float cy, bool rightAlign, float alpha = 1.0f)
        {
            using namespace palette;
            std::vector<PromptPart> parts;
            float totalW = 0.0f;
            float maxH = 0.0f;
            if (buildPromptCluster(L, platPreset, keyTxt, parts, totalW, maxH))
            {
                float curX = rightAlign ? (anchorX - totalW) : anchorX;
                for (const auto &p : parts)
                {
                    if (p.tex)
                    {
                        dl->AddImage(p.tex->id, ImVec2(curX, cy - p.h * 0.5f), ImVec2(curX + p.w, cy + p.h * 0.5f),
                                     ImVec2(0, 0), ImVec2(1, 1), u32(kWhite, alpha));
                    }
                    else if (!p.sep.empty())
                    {
                        ImGui::PushFont(fontSemibold(), L.u(15.0f));
                        dl->AddText(ImVec2(curX, cy - p.h * 0.5f), u32(kDim, alpha), p.sep.c_str());
                        ImGui::PopFont();
                    }
                    curX += p.w;
                }
                return totalW;
            }

            ImGui::PushFont(fontSemibold(), L.u(14.5f));
            const ImVec2 ks = ImGui::CalcTextSize(keyTxt ? keyTxt : "");
            const float bw = std::max(L.u(28.0f), ks.x + L.u(14.0f));
            const float bh = L.u(24.0f);
            const float bx0 = rightAlign ? (anchorX - bw) : anchorX;
            dl->AddRectFilled(ImVec2(bx0, cy - bh * 0.5f), ImVec2(bx0 + bw, cy + bh * 0.5f), u32(kSelectBar, alpha), L.u(4.0f));
            dl->AddText(ImVec2(bx0 + (bw - ks.x) * 0.5f, cy - ks.y * 0.5f), u32(kSelectText, alpha), keyTxt ? keyTxt : "");
            ImGui::PopFont();
            return bw;
        }

        // Bidirectional mapping between 5-scheme UI selector (0=Xbox, 1=PS5, 2=PS2, 3=Switch, 4=KB+Mouse)
        // and inputPromptTexture presets (0=Xbox, 1=PS5, 2=PS2, 3=KB+Mouse, 4=Switch) + live LCSPrompts device.
        int schemeIndexToPromptPreset(int schemeIdx)
        {
            switch (schemeIdx)
            {
            case 0: return 0; // Xbox
            case 1: return 1; // PlayStation 5
            case 2: return 2; // PlayStation 2
            case 3: return 4; // Nintendo Switch
            case 4: return 3; // Keyboard & Mouse
            default: return 3;
            }
        }

        // The PS2's scheme is the triggers looking around instead of driving and shooting.
        bool triggersAsPs2()
        {
            const auto &s = lcs::settings::get();
            return !s.pad_trigger_drive && !s.pad_trigger_shoot;
        }

        int promptDeviceToSchemeIndex(lcs::game::PromptDevice dev)
        {
            using PD = lcs::game::PromptDevice;
            switch (dev)
            {
            case PD::Xbox: return 0;
            case PD::PlayStation: return triggersAsPs2() ? 2 : 1;
            case PD::Switch: return 3;
            case PD::KeyboardMouse:
            default: return 4;
            }
        }

        lcs::game::PromptDevice schemeIndexToPromptDevice(int schemeIdx)
        {
            using PD = lcs::game::PromptDevice;
            switch (schemeIdx)
            {
            case 0: return PD::Xbox;
            case 1:
            case 2: return PD::PlayStation;
            case 3: return PD::Switch;
            case 4:
            default: return PD::KeyboardMouse;
            }
        }

        lcs::game::PromptDevice g_lastSyncedPromptDev = lcs::game::PromptDevice::KeyboardMouse;
        bool g_promptDevSyncedOnce = false;

        void syncSchemeWithActiveDevice(bool allowKbReset = true)
        {
            const auto dev = lcs::game::LCSPrompts::instance().active_device();
            if (!g_promptDevSyncedOnce || dev != g_lastSyncedPromptDev)
            {
                if (!allowKbReset && dev == lcs::game::PromptDevice::KeyboardMouse && g_promptDevSyncedOnce)
                {
                    // Do not snap the preview diagram back to KB/Mouse while the user is actively cycling presets here.
                    g_lastSyncedPromptDev = dev;
                    return;
                }
                g_promptDevSyncedOnce = true;
                g_lastSyncedPromptDev = dev;
                g_schemePreset = promptDeviceToSchemeIndex(dev);
            }
        }

        void applyManualSchemePreset(int newScheme)
        {
            // Choosing the PS2's scheme takes its triggers; leaving it gives back the ones from before.
            static int s_driveBefore = 1, s_shootBefore = 1;
            auto &s = lcs::settings::get();
            newScheme = ((newScheme % 5) + 5) % 5;
            if (newScheme == 2 && !triggersAsPs2())
            {
                s_driveBefore = s.pad_trigger_drive;
                s_shootBefore = s.pad_trigger_shoot;
                s.pad_trigger_drive = s.pad_trigger_shoot = 0;
            }
            else if (g_schemePreset == 2 && newScheme != 2 && triggersAsPs2())
            {
                s.pad_trigger_drive = s_driveBefore;
                s.pad_trigger_shoot = s_shootBefore;
            }
            s.pad_preset = lcs::settings::matching_pad_preset(s);
            lcs::settings::apply_live();
            g_schemePreset = newScheme;
            const auto newDev = schemeIndexToPromptDevice(g_schemePreset);
            lcs::game::LCSPrompts::instance().set_active_device(newDev);
            g_lastSyncedPromptDev = newDev;
            g_promptDevSyncedOnce = true;
        }

        inline bool isControllerPromptPreset(int platPreset) { return platPreset != 3; }

        int activePromptPreset()
        {
            const int manual = lcs::settings::get().button_prompts;
            if (manual == 2) return 1; // PlayStation
            if (manual == 3) return 0; // Xbox
            if (manual == 4) return 3; // Teclado & Mouse
            const bool browsingScheme = (g_tab == GlobalTab::Configuracoes && g_cfgSubTab == 0 && g_open);
            syncSchemeWithActiveDevice(!browsingScheme);
            return schemeIndexToPromptPreset(g_schemePreset);
        }

        const char *deviceTokenForAction(int platPreset, const char *kbToken)
        {
            if (!kbToken)
                return "";
            const std::string s(kbToken);
            if (platPreset == 0) // Xbox
            {
                if (s == "Q") return "LB";
                if (s == "E") return "RB";
                if (s == "ENTER") return "A";
                if (s == "ESC") return "B";
                if (s == "TAB") return "Y";
                if (s == "X") return "X";
                if (s == "R") return "R3";
                if (s == "SCROLL") return "LT / RT";
                if (s == "SUB_BAR") return "LT / RT";
                if (s == "SUB_PREV") return "LT";
                if (s == "SUB_NEXT") return "RT";
                if (s == "MOUSE") return "LS";
            }
            else if (platPreset == 1 || platPreset == 2) // PlayStation 5 / PlayStation 2
            {
                if (s == "Q") return "L1";
                if (s == "E") return "R1";
                if (s == "ENTER") return "X";
                if (s == "ESC") return "CIRCLE";
                if (s == "TAB") return "TRIANGLE";
                if (s == "X") return "SQUARE";
                if (s == "R") return "R3";
                if (s == "SCROLL") return "L2 / R2";
                if (s == "SUB_BAR") return "L2 / R2";
                if (s == "SUB_PREV") return "L2";
                if (s == "SUB_NEXT") return "R2";
                if (s == "MOUSE") return "L";
            }
            else if (platPreset == 4) // Nintendo Switch
            {
                if (s == "Q") return "L";
                if (s == "E") return "R";
                if (s == "ENTER") return "A";
                if (s == "ESC") return "B";
                if (s == "TAB") return "X";
                if (s == "X") return "Y";
                if (s == "R") return "R3";
                if (s == "SCROLL") return "ZL / ZR";
                if (s == "SUB_BAR") return "ZL / ZR";
                if (s == "SUB_PREV") return "ZL";
                if (s == "SUB_NEXT") return "ZR";
                if (s == "MOUSE") return "LS";
            }
            if (s == "SUB_BAR") return "TAB";
            return kbToken;
        }

        // A footer prompt (label + the active device's button), right-aligned at rightX. With `clicked`,
        // the prompt is also a button for the mouse and reports a click there.
        float drawFooterPrompt(ImDrawList *dl, const Layout &L, float rightX, float cy, const char *label, const char *keyTxt,
                               bool *clicked = nullptr)
        {
            using namespace palette;
            const std::string labelUp = upperUtf8(ui::loc::tx(label));
            label = labelUp.c_str();
            ImGui::PushFont(fontCondensed(), L.uf(22.0f));
            const ImVec2 ls = ImGui::CalcTextSize(label);
            ImGui::PopFont();

            const int plat = activePromptPreset();
            const char *tok = deviceTokenForAction(plat, keyTxt);
            const float badgeW = drawPromptCluster(dl, L, plat, tok, rightX, cy, true);
            const float bx0 = rightX - badgeW;
            const float lx = bx0 - L.u(10.0f) - ls.x;

            bool hov = false;
            if (clicked)
            {
                const float h = std::max(ls.y, L.u(32.0f));
                ImGui::SetCursorScreenPos(ImVec2(lx - L.u(6.0f), cy - h * 0.5f));
                *clicked = ImGui::InvisibleButton((std::string("##fp_") + label).c_str(), ImVec2(rightX - lx + L.u(12.0f), h));
                hov = ImGui::IsItemHovered();
            }
            ImGui::PushFont(fontCondensed(), L.uf(22.0f));
            dl->AddText(ImVec2(lx, cy - ls.y * 0.5f), hov ? u32(kCrimsonHi) : u32(kWhite), label);
            ImGui::PopFont();

            return lx - L.u(28.0f);
        }

        bool isMapGroup(GlobalTab t) { return t == GlobalTab::Mapa || t == GlobalTab::Registro || t == GlobalTab::Progresso; }

        // GTA VI's tab bar for MAPA / REGISTRO / PROGRESSO: [Q/LB] MAPA  REGISTRO  PROGRESSO [E/RB], the
        // active tab in crimson with a short rule under it.
        void drawGlobalTopBar(ImDrawList *dl, const Layout &L)
        {
            using namespace palette;
            const float barH = L.rf(92.0f);
            dl->AddRectFilled(ImVec2(0, 0), ImVec2(L.sw, barH), u32(kTopBarBg, 0.84f));

            struct TopTabEntry { GlobalTab tab; const char *name; };
            const TopTabEntry tabs[] = {
                {GlobalTab::Mapa,      ui::loc::get(ui::loc::Text::TabMap)},
                {GlobalTab::Registro,  ui::loc::get(ui::loc::Text::TabBrief)},
                {GlobalTab::Progresso, ui::loc::get(ui::loc::Text::TabStats)},
            };
            constexpr int kN = 3;
            ImGui::PushFont(fontCondensed(), L.uf(30.0f));
            float widths[kN]{};
            float totalW = 0.0f;
            const float gap = L.u(46.0f);
            for (int i = 0; i < kN; ++i)
            {
                widths[i] = ImGui::CalcTextSize(tabs[i].name).x;
                totalW += widths[i] + (i ? gap : 0.0f);
            }
            float x = (L.sw - totalW) * 0.5f;
            const float cy = barH * 0.5f;
            const int plat = activePromptPreset();
            drawPromptCluster(dl, L, plat, deviceTokenForAction(plat, "Q"), x - L.u(40.0f), cy, true);

            float targetX = x, targetW = widths[0];
            for (int i = 0; i < kN; ++i)
            {
                const bool active = (g_tab == tabs[i].tab);
                const ImVec2 p0(x - L.u(10.0f), 0.0f);
                ImGui::SetCursorScreenPos(p0);
                if (ImGui::InvisibleButton((std::string("##gtab_") + std::to_string(i)).c_str(), ImVec2(widths[i] + L.u(20.0f), barH)) &&
                    !active)
                {
                    const float dir = (static_cast<int>(tabs[i].tab) > static_cast<int>(g_tab)) ? 1.0f : -1.0f;
                    g_tab = tabs[i].tab;
                    triggerViewTransition(dir);
                    playMenuSfx(lcs::game::MenuSfx::Confirm);
                }
                const bool hov = ImGui::IsItemHovered();
                const ImVec2 ts = ImGui::CalcTextSize(tabs[i].name);
                dl->AddText(ImVec2(x, cy - ts.y * 0.5f), active ? u32(kCrimsonHi) : u32(kWhite, hov ? 1.0f : 0.92f), tabs[i].name);
                if (active)
                {
                    targetX = x;
                    targetW = widths[i];
                }
                x += widths[i] + gap;
            }
            glideFloat(g_topTabX, targetX, 20.0f);
            glideFloat(g_topTabW, targetW, 20.0f);
            const float ruleY = cy + L.u(22.0f);
            dl->AddRectFilled(ImVec2(g_topTabX + g_topTabW * 0.15f, ruleY), ImVec2(g_topTabX + g_topTabW * 0.85f, ruleY + L.u(2.0f)),
                              u32(kCrimsonHi));
            drawPromptCluster(dl, L, plat, deviceTokenForAction(plat, "E"), x - gap + L.u(40.0f), cy, false);
            ImGui::PopFont();
        }

        // GTA 6 Toggle Pill ("Sim" / "Não" + oval switch with crimson active fill)
        bool drawGta6Toggle(ImDrawList *dl, const Layout &L, const char *id, ImVec2 rightEdge, float rowH, bool &val, bool selected)
        {
            using namespace palette;
            const float pw = L.rf(50.0f);
            const float ph = L.rf(24.0f);
            const ImVec2 p0(rightEdge.x - pw, rightEdge.y + (rowH - ph) * 0.5f);
            const ImVec2 p1(rightEdge.x, p0.y + ph);

            ImGui::SetCursorScreenPos(ImVec2(p0.x - L.u(52.0f), rightEdge.y));
            const bool clicked = ImGui::InvisibleButton(id, ImVec2(pw + L.u(52.0f), rowH));
            if (clicked)
            {
                val = !val;
                playMenuSfx(lcs::game::MenuSfx::Confirm);
            }

            const char *txt = ui::loc::tx(val ? "Sim" : "Não");
            ImGui::PushFont(fontRegular(), L.uf(23.0f));
            const ImVec2 ts = ImGui::CalcTextSize(txt);
            dl->AddText(ImVec2(p0.x - L.u(14.0f) - ts.x, rightEdge.y + (rowH - ts.y) * 0.5f),
                        selected ? u32(kSelectText) : u32(kWhite), txt);
            ImGui::PopFont();

            const ImU32 trackCol = val ? u32(kCrimson) : (selected ? u32(kSelectTrack) : u32(kPillOff, 0.92f));
            const ImU32 borderCol = val ? u32(kCrimsonHi) : (selected ? u32(kSelectDim) : u32(kWhite, 0.55f));
            dl->AddRectFilled(p0, p1, trackCol, ph * 0.5f);
            dl->AddRect(p0, p1, borderCol, ph * 0.5f, 0, L.u(1.4f));

            const float r = ph * 0.36f;
            const float cx = val ? (p1.x - ph * 0.5f) : (p0.x + ph * 0.5f);
            const float cy = (p0.y + p1.y) * 0.5f;
            dl->AddCircleFilled(ImVec2(cx, cy), r, u32(kWhite));
            return clicked;
        }

        // GTA 6 Cycle Control ("Valor   i / N   < >")
        bool drawGta6Cycle(ImDrawList *dl, const Layout &L, const char *id, ImVec2 rightEdge, float rowH,
                           int &sel, const char *const *opts, int count, bool selected)
        {
            using namespace palette;
            if (count <= 0) return false;
            sel = std::clamp(sel, 0, count - 1);
            bool changed = false;

            const float cy = rightEdge.y + rowH * 0.5f;
            const float chevW = L.u(22.0f);
            const float rx = rightEdge.x - chevW * 0.5f;
            const float lx = rx - L.u(26.0f);

            ImGui::PushID(id);
            ImGui::SetCursorScreenPos(ImVec2(lx - chevW * 0.5f, rightEdge.y));
            if (ImGui::InvisibleButton("##prev", ImVec2(chevW, rowH)))
            {
                sel = (sel - 1 + count) % count;
                changed = true;
                playMenuSfx(lcs::game::MenuSfx::Move);
            }
            const bool hovL = ImGui::IsItemHovered();
            ImGui::SetCursorScreenPos(ImVec2(rx - chevW * 0.5f, rightEdge.y));
            if (ImGui::InvisibleButton("##next", ImVec2(chevW, rowH)))
            {
                sel = (sel + 1) % count;
                changed = true;
                playMenuSfx(lcs::game::MenuSfx::Move);
            }
            const bool hovR = ImGui::IsItemHovered();

            const ImU32 textCol = selected ? u32(kSelectText) : u32(kWhite);
            const ImU32 subCol = selected ? u32(kSelectDim) : u32(kDim, 0.85f);
            drawChevron(dl, ImVec2(lx, cy), false, L.u(0.75f), hovL ? u32(kCrimson) : textCol);
            drawChevron(dl, ImVec2(rx, cy), true, L.u(0.75f), hovR ? u32(kCrimson) : textCol);

            char idxBuf[24];
            std::snprintf(idxBuf, sizeof(idxBuf), "%d / %d", sel + 1, count);
            ImGui::PushFont(fontRegular(), L.uf(23.0f));
            const ImVec2 is = ImGui::CalcTextSize(idxBuf);
            const float ix = lx - L.u(18.0f) - is.x;
            dl->AddText(ImVec2(ix, cy - is.y * 0.5f), subCol, idxBuf);
            ImGui::PopFont();

            const char *optTxt = ui::loc::tx(opts[sel]);
            ImGui::PushFont(fontRegular(), L.uf(23.0f));
            const ImVec2 vs = ImGui::CalcTextSize(optTxt);
            dl->AddText(ImVec2(ix - L.u(14.0f) - vs.x, cy - vs.y * 0.5f), textCol, optTxt);
            ImGui::PopFont();
            ImGui::PopID();
            return changed;
        }

        // GTA 6 Slider Bar (thin horizontal bar + vertical "|" marker + integer number)
        bool drawGta6Slider(ImDrawList *dl, const Layout &L, const char *id, ImVec2 rightEdge, float rowH,
                            int &val, int mn, int mx, int step, const char *suffix, bool selected)
        {
            using namespace palette;
            bool changed = false;
            const float cy = rightEdge.y + rowH * 0.5f;
            const float numW = L.rf(58.0f);
            const float trackW = L.u(186.0f);
            const float trackH = L.u(10.0f);
            const float tx1 = rightEdge.x - numW;
            const float tx0 = tx1 - trackW;

            ImGui::PushID(id);
            ImGui::SetCursorScreenPos(ImVec2(tx0 - L.u(6.0f), rightEdge.y));
            ImGui::InvisibleButton("##sld", ImVec2(trackW + L.u(12.0f), rowH));
            if (ImGui::IsItemActive())
            {
                const float t = std::clamp((ImGui::GetIO().MousePos.x - tx0) / std::max(1.0f, trackW), 0.0f, 1.0f);
                int raw = mn + static_cast<int>(std::round(t * static_cast<float>(mx - mn)));
                if (step > 1)
                    raw = mn + ((raw - mn + step / 2) / step) * step;
                raw = std::clamp(raw, mn, mx);
                if (raw != val)
                {
                    val = raw;
                    changed = true;
                    const double now = ImGui::GetTime();
                    if ((now - g_lastSliderSfxTime) >= 0.065)
                    {
                        g_lastSliderSfxTime = now;
                        playMenuSfx(lcs::game::MenuSfx::Move);
                    }
                }
            }

            const float frac = std::clamp(static_cast<float>(val - mn) / std::max(1.0f, static_cast<float>(mx - mn)), 0.0f, 1.0f);
            const float fillX = tx0 + trackW * frac;
            dl->AddRectFilled(ImVec2(tx0, cy - trackH * 0.5f), ImVec2(tx1, cy + trackH * 0.5f),
                              selected ? u32(kSelectTrack, 0.45f) : u32(kWhite, 0.18f), L.u(2.0f));
            dl->AddRect(ImVec2(tx0, cy - trackH * 0.5f), ImVec2(tx1, cy + trackH * 0.5f),
                        selected ? u32(kSelectTrack) : u32(kWhite, 0.35f), L.u(2.0f), 0, 1.0f);
            if (frac > 0.002f)
            {
                dl->AddRectFilled(ImVec2(tx0, cy - trackH * 0.5f), ImVec2(fillX, cy + trackH * 0.5f),
                                  u32(kCrimson), L.u(2.0f));
            }
            // Crisp vertical tick marker "|"
            dl->AddRectFilled(ImVec2(fillX - L.u(1.5f), cy - L.u(9.0f)),
                              ImVec2(fillX + L.u(1.5f), cy + L.u(9.0f)),
                              selected ? u32(kSelectText) : u32(kWhite));

            char buf[32];
            std::snprintf(buf, sizeof(buf), "%d%s", val, suffix ? suffix : "");
            ImGui::PushFont(fontRegular(), L.uf(23.0f));
            const ImVec2 ts = ImGui::CalcTextSize(buf);
            dl->AddText(ImVec2(rightEdge.x - ts.x, cy - ts.y * 0.5f),
                        selected ? u32(kSelectText) : u32(kWhite), buf);
            ImGui::PopFont();
            ImGui::PopID();
            return changed;
        }

        // The scroll position of a list on the thin track beside it: a crimson thumb, which the mouse can drag. ImGui's
        // own bar would lie over the rows' controls. Call it after the list's EndChild; `drag` carries the wanted
        // scroll to applyListScroll inside the list on the next frame (-1: none).
        void drawListTrack(ImDrawList *dl, const Layout &L, const char *id, float x, float y, float h, float scroll, float maxScroll,
                           float &drag, float alpha)
        {
            using namespace palette;
            const float half = L.u(1.5f);
            dl->AddRectFilled(ImVec2(x - half, y), ImVec2(x + half, y + h), u32(kHairline, 0.12f * alpha));
            drag = -1.0f;
            if (maxScroll < 1.0f)
                return;
            const float thumbH = std::max(L.u(40.0f), h * h / (h + maxScroll));
            const float ty = y + (h - thumbH) * std::clamp(scroll / maxScroll, 0.0f, 1.0f);
            ImGui::SetCursorScreenPos(ImVec2(x - L.u(9.0f), y));
            ImGui::InvisibleButton(id, ImVec2(L.u(18.0f), h));
            const bool held = ImGui::IsItemActive();
            if (held)
                drag = std::clamp((ImGui::GetIO().MousePos.y - y - thumbH * 0.5f) / std::max(1.0f, h - thumbH), 0.0f, 1.0f) * maxScroll;
            const float w = (held || ImGui::IsItemHovered()) ? L.u(3.0f) : half;
            dl->AddRectFilled(ImVec2(x - w, ty), ImVec2(x + w, ty + thumbH), u32(held ? kCrimsonHi : kCrimson, alpha));
        }

        void applyListScroll(float drag)
        {
            if (drag >= 0.0f)
                ImGui::SetScrollY(drag);
        }

        float g_cfgDrag = -1.0f, g_trainerDrag = -1.0f, g_briefDrag = -1.0f;

        // ---- Save settings to lcs.ini + lcs.conf + controls.ini ---------------------------------------------------
        void persistAllSettings()
        {
            lcs::settings::apply_live();
            lcs::settings::save("lcs.ini");
            auto &s = lcs::settings::get();
            lcs::core::save_config_setting("gtalcs/lcs.conf", "fullscreen", s.display_window == 0 ? "on" : "off");
            lcs::core::save_config_setting("gtalcs/lcs.conf", "vsync", s.display_vsync ? "on" : "off");
            lcs::core::save_config_setting("gtalcs/lcs.conf", "max_fps", std::to_string(s.display_fps));
            lcs::core::save_config_setting("gtalcs/lcs.conf", "brightness", std::to_string(s.brightness));
            lcs::core::save_config_setting("gtalcs/lcs.conf", "contrast", std::to_string(s.contrast));
            lcs::core::save_config_setting("gtalcs/lcs.conf", "saturation", std::to_string(s.saturation));
            lcs::input::PCControls::instance().save_profile();
        }

        // ---- Save / load slot list (GTA VI "JOGO / SALVAR"): list on the left, the slot's card on the right --------
        void drawGta6SlotScreen(ImDrawList *dl, const Layout &L, bool mouseMoved,
                                const char *eyebrow, const char *title,
                                const char *warning,
                                int maxSlots, const std::vector<lcs::game::SaveSlotInfo> &slots,
                                int &slotSel, const char *confirmVerb,
                                const std::function<void(int)> &onSelectSlot,
                                const std::function<void()> &onBack)
        {
            using namespace palette;
            drawBackdrop(dl, L);
            eyebrow = ui::loc::tx(eyebrow);
            title = ui::loc::tx(title);
            confirmVerb = ui::loc::tx(confirmVerb);

            const float slideOff = L.u(g_tabSlide);
            const float fadeA = std::clamp(g_tabFade, 0.0f, 1.0f);
            const float x0 = L.ux(32.0f) + slideOff;
            const float x1 = L.ux(975.0f) + slideOff;
            drawPageTitle(dl, L, x0, fadeA, eyebrow, title);

            const int prevSlotSel = slotSel;
            slotSel = std::clamp(slotSel, 0, maxSlots - 1);
            if (ImGui::IsKeyPressed(ImGuiKey_UpArrow) || ImGui::IsKeyPressed(ImGuiKey_W))
                slotSel = (slotSel - 1 + maxSlots) % maxSlots;
            if (ImGui::IsKeyPressed(ImGuiKey_DownArrow) || ImGui::IsKeyPressed(ImGuiKey_S))
                slotSel = (slotSel + 1) % maxSlots;
            if (slotSel != prevSlotSel)
                playMenuSfx(lcs::game::MenuSfx::Move);
            if (ImGui::IsKeyPressed(ImGuiKey_Enter, false) || ImGui::IsKeyPressed(ImGuiKey_KeypadEnter, false))
            {
                if (onSelectSlot)
                    onSelectSlot(slotSel);
            }

            auto slotName = [&](int i) -> std::string {
                const int st = (i < static_cast<int>(slots.size())) ? slots[i].state : 1;
                std::string name;
                if (st == 0 && !slots[i].name.empty()) name = slots[i].name;
                else if (st == 2) name = ui::loc::tx("Arquivo corrompido");
                else if (st == 3) name = ui::loc::tx("Compartimento indisponível");
                else name = ui::loc::tx("Compartimento vazio");
                if (i == 8 && st == 0) name = std::string("(") + ui::loc::tx("Salvamento automático") + ") " + name;
                return name;
            };

            const float listTop = L.u(175.0f);
            const float rowH = std::min(L.rf(64.0f), (L.u(860.0f) - listTop) / static_cast<float>(maxSlots));
            glideFloat(g_slotBarY, listTop + slotSel * rowH, 24.0f);
            drawSelectionFill(dl, ImVec2(x0, g_slotBarY), ImVec2(x1, g_slotBarY + rowH), fadeA);
            const float barMid = g_slotBarY + rowH * 0.5f;

            for (int i = 0; i < maxSlots; ++i)
            {
                const ImVec2 p0(x0, listTop + i * rowH);
                const ImVec2 p1(x1, p0.y + rowH);
                ImGui::SetCursorScreenPos(p0);
                if (ImGui::InvisibleButton((std::string("##slot_") + std::to_string(i)).c_str(), ImVec2(p1.x - p0.x, rowH)))
                {
                    slotSel = i;
                    if (onSelectSlot)
                        onSelectSlot(i);
                }
                if (ImGui::IsItemHovered() && mouseMoved && slotSel != i)
                {
                    slotSel = i;
                    playMenuSfx(lcs::game::MenuSfx::Move);
                }
                const bool onBar = barMid >= p0.y && barMid < p1.y;
                if (!onBar)
                    dl->AddLine(ImVec2(p0.x, p1.y), p1, u32(kHairline, 0.13f * fadeA), 1.0f);

                const int st = (i < static_cast<int>(slots.size())) ? slots[i].state : 1;
                const std::string name = slotName(i);
                const float midY = p0.y + rowH * 0.5f;
                const ImU32 col = onBar ? u32(kSelectText, fadeA) : (st == 0 ? u32(kWhite, fadeA) : u32(kDim, 0.80f * fadeA));
                ImGui::PushFont(fontRegular(), L.uf(24.0f));
                const ImVec2 nSz = ImGui::CalcTextSize(name.c_str());
                dl->AddText(ImVec2(p0.x + L.u(18.0f), midY - nSz.y * 0.5f), col, name.c_str());
                if (st == 0 && !slots[i].date.empty())
                {
                    const ImVec2 dSz = ImGui::CalcTextSize(slots[i].date.c_str());
                    dl->AddText(ImVec2(p1.x - L.u(22.0f) - dSz.x, midY - dSz.y * 0.5f), col, slots[i].date.c_str());
                }
                ImGui::PopFont();
            }
            drawCounter(dl, L, x0, L.u(880.0f), slotSel + 1, maxSlots, fadeA);
            if (warning && warning[0])
            {
                ImGui::PushFont(fontRegular(), L.uf(20.0f));
                dl->AddText(ImVec2(x0 + L.u(130.0f), L.u(882.0f)), u32(kCrimsonHi, fadeA), ui::loc::tx(warning));
                ImGui::PopFont();
            }

            // The selected slot's card: its name, the rule, a frame of the game's loading art, the date.
            const float cx0 = L.ux(1180.0f) + slideOff;
            const float cx1 = L.ux(1888.0f) + slideOff;
            const int sst = (slotSel < static_cast<int>(slots.size())) ? slots[slotSel].state : 1;
            const std::string head = upperUtf8(slotName(slotSel).c_str());
            ImGui::PushFont(fontCondensed(), L.uf(32.0f));
            dl->AddText(nullptr, 0.0f, ImVec2(cx0, L.u(178.0f)), u32(kWhite, fadeA), head.c_str(), nullptr, cx1 - cx0);
            ImGui::PopFont();
            drawHeaderRule(dl, L, cx0, cx1, L.u(226.0f), fadeA);
            float ty = L.u(246.0f);
            if (sst == 0)
            {
                // The scene saved with this slot (lcs_save_thumbs.cpp); without one, the game's loading art.
                const auto &shot = ui::assets::saveThumbTexture(slotSel);
                const auto &art = shot.valid() ? shot : ui::assets::loadingScreenTexture(slotSel);
                if (art.valid())
                {
                    // Shown 16:9: 4:3 art keeps the middle three quarters of its height, a cutscene frame
                    // (its cinema bars cut off, wider than 16:9) the middle of its width.
                    const float iw = cx1 - cx0, ih = iw * 9.0f / 16.0f;
                    const float ar = static_cast<float>(art.w) / static_cast<float>(std::max(1, art.h));
                    const float crop = std::clamp((1.0f - ar * 9.0f / 16.0f) * 0.5f, 0.0f, 0.4f);
                    const float cropX = std::clamp((1.0f - (16.0f / 9.0f) / ar) * 0.5f, 0.0f, 0.3f);
                    dl->AddImage(art.id, ImVec2(cx0, ty), ImVec2(cx1, ty + ih), ImVec2(cropX, crop),
                                 ImVec2(1.0f - cropX, 1.0f - crop), u32(kWhite, fadeA));
                    ty += ih + L.u(22.0f);
                }
                if (!slots[slotSel].date.empty())
                {
                    const std::string when = std::string(ui::loc::tx("Salvo em")) + " " + slots[slotSel].date + ".";
                    ImGui::PushFont(fontRegular(), L.uf(24.0f));
                    dl->AddText(nullptr, 0.0f, ImVec2(cx0, ty), u32(kDim, fadeA), when.c_str(), nullptr, cx1 - cx0);
                    ImGui::PopFont();
                }
            }
            else
            {
                ImGui::PushFont(fontRegular(), L.uf(24.0f));
                dl->AddText(nullptr, 0.0f, ImVec2(cx0, ty), u32(kDim, fadeA),
                            ui::loc::tx(sst == 1 ? "Nenhum jogo salvo neste compartimento." : "Este compartimento não pode ser lido."),
                            nullptr, cx1 - cx0);
                ImGui::PopFont();
            }

            bool back = ImGui::IsKeyPressed(ImGuiKey_Escape, false) || ImGui::IsKeyPressed(ImGuiKey_Backspace, false);
            float fx = L.sw - L.u(56.0f);
            const float fy = L.sh - L.u(43.0f);
            bool backBtn = false;
            fx = drawFooterPrompt(dl, L, fx, fy, "VOLTAR", "ESC", &backBtn);
            back = back || backBtn;
            bool act = false;
            drawFooterPrompt(dl, L, fx, fy, confirmVerb, "ENTER", &act);
            if (back)
            {
                playMenuSfx(lcs::game::MenuSfx::Back);
                if (onBack) onBack();
            }
            else if (act && onSelectSlot)
            {
                onSelectSlot(slotSel);
            }
        }

        // ---- Confirmation (GTA VI "INICIAR NOVO JOGO?"): the question over the backdrop beside a character. The
        // iPad portraits are cut along their left edge, so they stand against the screen's left edge.
        void drawGta6ConfirmScreen(ImDrawList *dl, const Layout &L, ui::assets::Character who, const char *question, const char *subtitle,
                                   const char *yesLabel, const char *noLabel,
                                   const std::function<void()> &onConfirm,
                                   const std::function<void()> &onCancel)
        {
            using namespace palette;
            drawBackdrop(dl, L);
            const float fadeA = std::clamp(g_tabFade, 0.0f, 1.0f);
            float artInner = 0.0f;
            const bool artRight = drawCharacterArt(dl, L, who, 0.94f, 0.56f, fadeA, L.u(g_tabSlide) * 0.5f, artInner);
            question = ui::loc::tx(question);
            subtitle = ui::loc::tx(subtitle);
            yesLabel = ui::loc::tx(yesLabel);
            noLabel = ui::loc::tx(noLabel);

            if (ImGui::IsKeyPressed(ImGuiKey_Enter, false) || ImGui::IsKeyPressed(ImGuiKey_KeypadEnter, false))
            {
                playMenuSfx(lcs::game::MenuSfx::Confirm);
                if (onConfirm) onConfirm();
                return;
            }

            // The question beside the figure, never over it.
            const float x0 = (artRight ? L.ux(180.0f) : std::clamp(artInner + L.u(56.0f), L.ux(760.0f), L.ux(1180.0f))) + L.u(g_tabSlide);
            const float x1 = artRight ? std::min(artInner - L.u(56.0f), L.ux(1100.0f)) : L.ux(1840.0f);
            const float midY = L.sh * 0.5f;
            const std::string q = upperUtf8(question);
            ImGui::PushFont(fontCondensed(), L.uf(64.0f));
            const ImVec2 qs = ImGui::CalcTextSize(q.c_str());
            dl->AddText(ImVec2(x0, midY - qs.y - L.u(4.0f)), u32(kWhite, fadeA), q.c_str());
            ImGui::PopFont();
            drawHeaderRule(dl, L, x0, std::max(x1, x0 + qs.x + L.u(60.0f)), midY + L.u(6.0f), fadeA);
            ImGui::PushFont(fontRegular(), L.uf(24.0f));
            dl->AddText(nullptr, 0.0f, ImVec2(x0, midY + L.u(30.0f)), u32(kDim, fadeA), subtitle, nullptr, x1 - x0);
            ImGui::PopFont();

            bool no = ImGui::IsKeyPressed(ImGuiKey_Escape, false) || ImGui::IsKeyPressed(ImGuiKey_Backspace, false);
            bool yes = false;
            float fx = L.sw - L.u(56.0f);
            const float fy = L.sh - L.u(43.0f);
            bool noBtn = false;
            fx = drawFooterPrompt(dl, L, fx, fy, noLabel, "ESC", &noBtn);
            no = no || noBtn;
            drawFooterPrompt(dl, L, fx, fy, yesLabel, "ENTER", &yes);
            if (yes)
            {
                playMenuSfx(lcs::game::MenuSfx::Confirm);
                if (onConfirm) onConfirm();
            }
            else if (no)
            {
                playMenuSfx(lcs::game::MenuSfx::Back);
                if (onCancel) onCancel();
            }
        }

        // ---- The left panel over the blurred game (GTA VI's pause hub and its "JOGO" panel) ------------------
        struct PanelItem
        {
            int icon; // -1 none, -2 the map glyph, else ui::assets::MenuIcon
            const char *label;
            std::function<void()> action;
        };

        float hubPanelWidth(const Layout &L) { return std::clamp(L.sw * 0.283f, L.u(440.0f), L.u(600.0f)); }

        // Draws the panel (backdrop tint, panel, header) and its items; returns after an item's action ran.
        void drawSidePanel(ImDrawList *dl, const Layout &L, bool mouseMoved, bool logoHeader, const char *title,
                           std::vector<PanelItem> &items, int &sel, float &barY, bool dividers, const char *footerLeft)
        {
            using namespace palette;
            const float fadeA = std::clamp(g_tabFade, 0.0f, 1.0f);
            const float panelW = hubPanelWidth(L);
            // The game shows through, blurred (the D3D12 menu blur pass), a touch darker.
            dl->AddRectFilled(ImVec2(0, 0), ImVec2(L.sw, L.sh), u32(kBgDeep, 0.22f));
            dl->AddRectFilled(ImVec2(0, 0), ImVec2(panelW, L.sh), u32(kHubPanel, 0.90f));

            const float x0 = L.u(32.0f);
            const float x1 = panelW - L.u(34.0f);
            if (logoHeader)
            {
                const auto &logo = ui::assets::logoTexture();
                if (logo.valid())
                {
                    const float h = L.u(150.0f);
                    const float w = h * static_cast<float>(logo.w) / static_cast<float>(std::max(1, logo.h));
                    dl->AddImage(logo.id, ImVec2(x0 - L.u(6.0f), L.u(26.0f)), ImVec2(x0 - L.u(6.0f) + w, L.u(26.0f) + h),
                                 ImVec2(0, 0), ImVec2(1, 1), u32(kWhite, fadeA));
                }
            }
            else if (title)
            {
                ImGui::PushFont(fontCondensed(), L.uf(42.0f));
                dl->AddText(ImVec2(x0, L.u(38.0f)), u32(kWhite, fadeA), title);
                ImGui::PopFont();
            }

            const int n = static_cast<int>(items.size());
            const int prev = sel;
            sel = std::clamp(sel, 0, n - 1);
            if (ImGui::IsKeyPressed(ImGuiKey_UpArrow) || ImGui::IsKeyPressed(ImGuiKey_W))
                sel = (sel - 1 + n) % n;
            if (ImGui::IsKeyPressed(ImGuiKey_DownArrow) || ImGui::IsKeyPressed(ImGuiKey_S))
                sel = (sel + 1) % n;
            if (sel != prev)
                playMenuSfx(lcs::game::MenuSfx::Move);
            if (ImGui::IsKeyPressed(ImGuiKey_Enter, false) || ImGui::IsKeyPressed(ImGuiKey_KeypadEnter, false))
            {
                items[sel].action();
                return;
            }

            const float startY = L.u(216.0f);
            const float pitch = dividers ? L.rf(64.0f) : L.rf(72.0f);
            const float barH = dividers ? pitch : L.rf(64.0f);
            glideFloat(barY, startY + sel * pitch, 26.0f);
            drawSelectionFill(dl, ImVec2(x0, barY), ImVec2(x1, barY + barH), fadeA);
            const float barMid = barY + barH * 0.5f;
            for (int i = 0; i < n; ++i)
            {
                const ImVec2 p0(x0, startY + i * pitch);
                const ImVec2 p1(x1, p0.y + barH);
                ImGui::SetCursorScreenPos(p0);
                if (ImGui::InvisibleButton((std::string("##panel_") + std::to_string(i)).c_str(), ImVec2(p1.x - p0.x, barH)))
                {
                    sel = i;
                    items[i].action();
                    return;
                }
                if (ImGui::IsItemHovered() && mouseMoved && sel != i)
                {
                    sel = i;
                    playMenuSfx(lcs::game::MenuSfx::Move);
                }
                const bool onBar = barMid >= p0.y && barMid < p1.y;
                if (dividers && !onBar)
                    dl->AddLine(ImVec2(p0.x, p1.y), p1, u32(kHairline, 0.12f * fadeA), 1.0f);
                const ImU32 col = onBar ? u32(kSelectText, fadeA) : u32(kWhite, fadeA);
                float tx = p0.x + L.u(18.0f);
                if (items[i].icon != -1)
                {
                    const ImVec2 ic(p0.x + L.u(32.0f), p0.y + barH * 0.5f);
                    const float sz = L.u(30.0f);
                    if (items[i].icon == -2)
                    {
                        drawMapGlyph(dl, ic, sz, col);
                    }
                    else
                    {
                        const auto &tex = ui::assets::menuIconTexture(static_cast<ui::assets::MenuIcon>(items[i].icon));
                        if (tex.valid())
                            dl->AddImage(tex.id, ImVec2(ic.x - sz * 0.5f, ic.y - sz * 0.5f), ImVec2(ic.x + sz * 0.5f, ic.y + sz * 0.5f),
                                         ImVec2(0, 0), ImVec2(1, 1), col);
                    }
                    tx = p0.x + L.u(60.0f);
                }
                ImGui::PushFont(fontRegular(), L.uf(25.0f));
                const ImVec2 ts = ImGui::CalcTextSize(items[i].label);
                dl->AddText(ImVec2(tx, p0.y + (barH - ts.y) * 0.5f), col, items[i].label);
                ImGui::PopFont();
            }

            if (footerLeft)
            {
                const float fy = L.sh - L.u(88.0f);
                dl->AddLine(ImVec2(x0, fy), ImVec2(x1, fy), u32(kHairline, 0.14f * fadeA), 1.0f);
                ImGui::PushFont(fontRegular(), L.uf(22.0f));
                dl->AddText(ImVec2(x0, fy + L.u(22.0f)), u32(kDim, 0.80f * fadeA), footerLeft);
                ImGui::PopFont();
            }
        }

        // ---- JOGO: the pause hub, its "JOGO" panel (save / load / new game) and their screens -----------------------
        // g_jogoSubView: 0 hub, 4 JOGO panel, 1 save, 2 load, 3 new game confirmation, 5 quit confirmation.
        int g_jogoPanelSel = 0;
        float g_jogoPanelBarY = -1.0f;

        void openJogoSub(int sub)
        {
            playMenuSfx(lcs::game::MenuSfx::Confirm);
            g_jogoSubView = sub;
            g_jogoSlotSel = 0;
            g_jogoConfirmSlot = -1;
            g_jogoConfirmBtn = 0;
            triggerViewTransition(1.0f);
        }

        void drawTabJogo(ImDrawList *dl, const Layout &L, bool mouseMoved)
        {
            using namespace palette;
            auto &trainer = lcs::game::LCSTrainer::instance();

            if (g_jogoSubView == 1 || g_jogoSubView == 2)
            {
                const bool isSave = (g_jogoSubView == 1);
                const auto snap = trainer.read_snapshot();
                const auto slots = trainer.read_save_slots();
                if (g_jogoConfirmSlot >= 0)
                {
                    char qTitle[96];
                    if (g_jogoConfirmSlot == 8)
                        std::snprintf(qTitle, sizeof(qTitle), "%s", ui::loc::tx("CARREGAR AUTOSAVE?"));
                    else
                        std::snprintf(qTitle, sizeof(qTitle), "%s %d?",
                                      ui::loc::tx(isSave ? "SOBRESCREVER SLOT" : "CARREGAR SLOT"),
                                      g_jogoConfirmSlot + 1);
                    drawGta6ConfirmScreen(
                        dl, L, isSave ? ui::assets::Character::Maria : ui::assets::Character::Toshiko, qTitle,
                        isSave ? "Qualquer progresso existente neste slot será substituído pelo estado atual."
                               : "Todo o progresso atual não salvo em Liberty City será perdido.",
                        isSave ? "SALVAR" : "CARREGAR", "CANCELAR",
                        [&]() {
                            if (isSave)
                            {
                                trainer.request_save_slot(g_jogoConfirmSlot, g_saveZone);
                                lcs::game::save_thumbs::commit(g_jogoConfirmSlot);
                            }
                            else
                            {
                                trainer.request_load_slot(g_jogoConfirmSlot);
                                closeGlobalMenu();
                            }
                            g_jogoConfirmSlot = -1;
                        },
                        [&]() { g_jogoConfirmSlot = -1; });
                }
                else
                {
                    const int maxSlots = isSave ? 8 : 9;
                    // The save pickup's script keeps the on-mission flag raised while its menu is open.
                    const bool missionBlocks = snap.in_mission && !g_saveZone;
                    drawGta6SlotScreen(
                        dl, L, mouseMoved, "JOGO /", isSave ? "SALVAR" : "CARREGAR",
                        (isSave && missionBlocks) ? "Não é possível salvar durante uma missão ativa." : nullptr,
                        maxSlots, slots, g_jogoSlotSel, isSave ? "SOBRESCREVER" : "CARREGAR",
                        [&](int idx) {
                            const int st = (idx < static_cast<int>(slots.size())) ? slots[idx].state : 1;
                            if (isSave)
                            {
                                if (!snap.attached || !snap.in_gameplay)
                                    trainer.push_notice(ui::loc::tx("Entre no gameplay para poder salvar."), 1);
                                else if (missionBlocks)
                                    trainer.push_notice(ui::loc::tx("Não é possível salvar durante uma missão!"), 1);
                                else
                                {
                                    g_jogoConfirmSlot = idx;
                                    g_jogoConfirmBtn = 0;
                                }
                            }
                            else if (st == 0)
                            {
                                g_jogoConfirmSlot = idx;
                                g_jogoConfirmBtn = 0;
                            }
                            else
                            {
                                trainer.push_notice(ui::loc::tx("Este slot está vazio ou corrompido."), 1);
                            }
                        },
                        [&]() {
                            if (g_saveZone) closeGlobalMenu();
                            else { g_jogoSubView = 4; triggerViewTransition(-1.0f); }
                        });
                }
                return;
            }

            if (g_jogoSubView == 3 || g_jogoSubView == 5)
            {
                const bool quit = (g_jogoSubView == 5);
                drawGta6ConfirmScreen(
                    dl, L, quit ? ui::assets::Character::Vincenzo : ui::assets::Character::Toni,
                    quit ? "SAIR DO JOGO?" : ui::loc::get(ui::loc::Text::ConfirmNewGameTitle),
                    quit ? "Todo progresso não salvo será perdido." : ui::loc::get(ui::loc::Text::ConfirmNewGameBody),
                    ui::loc::get(ui::loc::Text::ConfirmYes), ui::loc::get(ui::loc::Text::ConfirmNo),
                    [&]() {
                        g_jogoSubView = 0;
                        closeGlobalMenu();
                        if (quit) trainer.request_quit();
                        else trainer.request_new_game();
                    },
                    [&]() { g_jogoSubView = quit ? 0 : 4; triggerViewTransition(-1.0f); });
                return;
            }

            bool back = false;
            if (g_jogoSubView == 4)
            {
                std::vector<PanelItem> items = {
                    {-1, ui::loc::tx("Salvar jogo"), [&] { trainer.request_refresh_save_slots(); openJogoSub(1); }},
                    {-1, ui::loc::tx("Carregar um jogo"), [&] { trainer.request_refresh_save_slots(); openJogoSub(2); }},
                    {-1, ui::loc::tx("Iniciar um novo jogo"), [] { openJogoSub(3); }},
                };
                drawSidePanel(dl, L, mouseMoved, false, ui::loc::get(ui::loc::Text::TabGame), items, g_jogoPanelSel,
                              g_jogoPanelBarY, true, "Build 1.0.0");
            }
            else
            {
                auto toTab = [](GlobalTab t) {
                    playMenuSfx(lcs::game::MenuSfx::Confirm);
                    g_tab = t;
                    g_cfgRow = 0;
                    g_modsRow = 0;
                    g_trainerRow = 0;
                    triggerViewTransition(1.0f);
                };
                using MI = ui::assets::MenuIcon;
                std::vector<PanelItem> items = {
                    {-2, ui::loc::tx("Mapa"), [&] { toTab(GlobalTab::Mapa); }},
                    {static_cast<int>(MI::Save), ui::loc::tx("Jogo"), [] {
                         playMenuSfx(lcs::game::MenuSfx::Confirm);
                         g_jogoSubView = 4;
                         g_jogoPanelBarY = -1.0f;
                         triggerViewTransition(1.0f);
                     }},
                    {static_cast<int>(MI::Settings), ui::loc::tx("Configurações"), [&] { toTab(GlobalTab::Configuracoes); }},
                    {static_cast<int>(MI::Display), ui::loc::tx("Mods"), [&] { toTab(GlobalTab::Mods); }},
                    {static_cast<int>(MI::Cheats), ui::loc::tx("Trainer"), [&] { toTab(GlobalTab::Trainer); }},
                    {static_cast<int>(MI::Quit), ui::loc::tx("Sair do jogo"), [] { openJogoSub(5); }},
                };
                drawSidePanel(dl, L, mouseMoved, true, nullptr, items, g_hubSel, g_hubBarY, false, nullptr);
            }

            float rx = L.sw - L.u(56.0f);
            const float cy = L.sh - L.u(43.0f);
            rx = drawFooterPrompt(dl, L, rx, cy, ui::loc::get(ui::loc::Text::HintBack), "ESC", &back);
            drawFooterPrompt(dl, L, rx, cy, ui::loc::get(ui::loc::Text::HintSelect), "ENTER");
            if (back)
            {
                playMenuSfx(lcs::game::MenuSfx::Back);
                if (g_jogoSubView == 4) { g_jogoSubView = 0; triggerViewTransition(-1.0f); }
                else closeGlobalMenu();
            }
        }

        // ---- Screen 2: MAPA (Liberty City Fullscreen Interactive Map — Free Panning + Controller + Clamped Zoom Out)
        void drawTabMapa(ImDrawList *dl, const Layout &L)
        {
            using namespace palette;
            const auto snap = lcs::game::LCSTrainer::instance().read_snapshot();
            const float topY = L.rf(92.0f);
            const float availH = std::max(120.0f, L.sh - topY);
            // Measured opaque land pixels in 2000x2000 liberty_city_hd_map.png:
            // world X=[-1627.0..1705.8], Y=[-2187.6..1117.3], vertical land span = 2698.5.
            // Lock maximum zoom-out cleanly to fit the island, while keeping map panning completely free.
            constexpr float kPanMinX = -1750.0f, kPanMaxX = 1800.0f;
            constexpr float kPanMinY = -2250.0f, kPanMaxY = 1180.0f;
            const float minZoom = std::clamp((availH * 0.88f) / (2698.5f * 0.28f * L.unit), 0.90f, 1.35f);
            constexpr float maxZoom = 3.20f;

            if (!g_mapInit)
            {
                g_mapPanX = std::clamp(snap.pos[0], kPanMinX + 150.0f, kPanMaxX - 150.0f);
                g_mapPanY = std::clamp(snap.pos[1], kPanMinY + 150.0f, kPanMaxY - 150.0f);
                g_mapZoom = std::max(minZoom, 1.50f);
                g_mapInit = true;
            }
            g_mapZoom = std::clamp(g_mapZoom, minZoom, maxZoom);

            if (ImGui::IsKeyPressed(ImGuiKey_Tab, false) || ImGui::IsKeyPressed(ImGuiKey_GamepadFaceUp, false))
            {
                g_mapShowLegend = !g_mapShowLegend;
                playMenuSfx(lcs::game::MenuSfx::Move);
            }

            // Deep atmospheric Liberty City ocean background (dark slate-navy with subtle vignette; always opaque)
            // (from the top edge: the map runs on under the translucent tab bar, as in GTA VI, and the game
            // frame never shows through)
            dl->AddRectFilledMultiColor(ImVec2(0, 0), ImVec2(L.sw, L.sh),
                                        u32(0x0D151Eu), u32(0x101B26u),
                                        u32(0x140E12u), u32(0x0B121Au));

            // Interactive pan & zoom area
            ImGui::SetCursorScreenPos(ImVec2(0, topY));
            ImGui::InvisibleButton("##lcs_map_canvas", ImVec2(L.sw, L.sh - topY));
            const bool mapHov = ImGui::IsItemHovered();
            const ImGuiIO &io = ImGui::GetIO();
            if (mapHov && io.MouseWheel != 0.0f)
                g_mapZoom = std::clamp(g_mapZoom + io.MouseWheel * 0.16f, minZoom, maxZoom);
            if (ImGui::IsKeyPressed(ImGuiKey_Equal) || ImGui::IsKeyPressed(ImGuiKey_KeypadAdd))
                g_mapZoom = std::clamp(g_mapZoom + 0.16f, minZoom, maxZoom);
            if (ImGui::IsKeyPressed(ImGuiKey_Minus) || ImGui::IsKeyPressed(ImGuiKey_KeypadSubtract))
                g_mapZoom = std::clamp(g_mapZoom - 0.16f, minZoom, maxZoom);

            if (ImGui::IsItemActive() && ImGui::IsMouseDragging(ImGuiMouseButton_Left))
            {
                g_mapPanX -= io.MouseDelta.x / (0.28f * L.unit * g_mapZoom);
                g_mapPanY += io.MouseDelta.y / (0.28f * L.unit * g_mapZoom);
            }

            // Smooth continuous panning: WASD, Arrow keys, D-Pad, and Controller Left Stick
            const float panRate = (1180.0f / std::max(0.5f, g_mapZoom)) * g_uiDt;
            if (ImGui::IsKeyDown(ImGuiKey_LeftArrow) || ImGui::IsKeyDown(ImGuiKey_A) || ImGui::IsKeyDown(ImGuiKey_GamepadDpadLeft))
                g_mapPanX -= panRate;
            if (ImGui::IsKeyDown(ImGuiKey_RightArrow) || ImGui::IsKeyDown(ImGuiKey_D) || ImGui::IsKeyDown(ImGuiKey_GamepadDpadRight))
                g_mapPanX += panRate;
            if (ImGui::IsKeyDown(ImGuiKey_UpArrow) || ImGui::IsKeyDown(ImGuiKey_W) || ImGui::IsKeyDown(ImGuiKey_GamepadDpadUp))
                g_mapPanY += panRate;
            if (ImGui::IsKeyDown(ImGuiKey_DownArrow) || ImGui::IsKeyDown(ImGuiKey_S) || ImGui::IsKeyDown(ImGuiKey_GamepadDpadDown))
                g_mapPanY -= panRate;

            const auto &inp = lcs::input::InputSystem::instance();
            const float lsX = inp.get_joy_axis(0, 0);
            const float lsY = inp.get_joy_axis(0, 1);
            if (std::fabs(lsX) > 0.05f) g_mapPanX += lsX * panRate;
            if (std::fabs(lsY) > 0.05f) g_mapPanY -= lsY * panRate;

            // Controller zoom: RT/R2 zooms in, LT/L2 zooms out, Right Stick vertical zooms smoothly
            const float ltZoom = std::clamp(inp.get_joy_axis(0, 4), 0.0f, 1.0f);
            const float rtZoom = std::clamp(inp.get_joy_axis(0, 5), 0.0f, 1.0f);
            const float rsY = inp.get_joy_axis(0, 3);
            const float ctrlZoomDelta = (rtZoom - ltZoom) * 1.45f * g_uiDt
                                      + ((std::fabs(rsY) > 0.12f) ? (-rsY * 1.25f * g_uiDt) : 0.0f);
            if (ctrlZoomDelta != 0.0f)
                g_mapZoom = std::clamp(g_mapZoom + ctrlZoomDelta, minZoom, maxZoom);

            if (ImGui::IsKeyPressed(ImGuiKey_R, false) ||
                ImGui::IsKeyPressed(ImGuiKey_GamepadL3, false) ||
                ImGui::IsKeyPressed(ImGuiKey_GamepadR3, false))
            {
                g_mapPanX = snap.pos[0];
                g_mapPanY = snap.pos[1];
                g_mapZoom = std::max(minZoom, 1.50f);
                playMenuSfx(lcs::game::MenuSfx::Move);
            }

            // Free panning across the entire Liberty City map; only clamp to world limits
            g_mapPanX = std::clamp(g_mapPanX, kPanMinX, kPanMaxX);
            g_mapPanY = std::clamp(g_mapPanY, kPanMinY, kPanMaxY);
            const float pxPerUnit = 0.28f * L.unit * g_mapZoom;

            const float cx = L.sw * 0.5f;
            const float cy = topY + availH * 0.5f;
            auto worldToScreen = [&](float wx, float wy) -> ImVec2 {
                return ImVec2(cx + (wx - g_mapPanX) * pxPerUnit, cy - (wy - g_mapPanY) * pxPerUnit);
            };

            // Render HD Liberty City Map texture aligned 1:1 to Liberty City world coordinates
            const auto &mapTex = ui::assets::mapTexture();
            if (mapTex.valid())
            {
                const bool isHd2000 = (mapTex.w == 2000 && mapTex.h == 2000);
                const ImVec2 m0 = isHd2000 ? worldToScreen(-1627.0f, 1117.3f) : worldToScreen(-2000.0f, 2000.0f);
                const ImVec2 m1 = isHd2000 ? worldToScreen(1705.8f, -2187.6f) : worldToScreen(2000.0f, -2000.0f);
                dl->PushClipRect(ImVec2(0, 0), ImVec2(L.sw, L.sh), true);
                dl->AddImage(mapTex.id, m0, m1, ImVec2(0, 0), ImVec2(1, 1), IM_COL32(255, 255, 255, 255));
                dl->PopClipRect();
            }

            const int mapPlat = activePromptPreset();
            const bool hasCtrl = isControllerPromptPreset(mapPlat) &&
                                 (lcs::game::LCSPrompts::instance().active_device() != lcs::game::PromptDevice::KeyboardMouse);
            const ImVec2 hoverRef = (!hasCtrl && mapHov) ? io.MousePos : ImVec2(cx, cy);
            const float inspectWorldX = (!hasCtrl && mapHov) ? (g_mapPanX + (io.MousePos.x - cx) / pxPerUnit) : g_mapPanX;
            const float hoverRadius = (!hasCtrl && mapHov) ? L.u(24.0f) : L.u(36.0f);

            // Real live radar blips from CRadar::ms_RadarTrace with exact pRadarSprites icons
            const auto liveBlips = lcs::game::LCSTrainer::instance().read_radar_blips();
            std::string hoveredName = (inspectWorldX > 620.0f) ? "PORTLAND" : (inspectWorldX < -340.0f) ? "SHORESIDE VALE" : "STAUNTON ISLAND";
            if (snap.curr_area != 0)
                hoveredName += ui::loc::tx(" (INTERIOR)");
            std::string hoveredDesc = ui::loc::tx((snap.curr_area != 0)
                ? "Jogador dentro de um interior (posição mapeada na entrada)."
                : "Mapa em tempo real de Liberty City.");
            float bestHoverDist = hoverRadius;

            auto blipNameForSprite = [](uint16_t sp) -> const char * {
                switch (sp)
                {
                case 10: return "PHIL CASSIDY";
                case 16: return "AMMU-NATION";
                case 19: return ui::loc::tx("CASA SEGURA (SAFEHOUSE)");
                case 20: return ui::loc::tx("CLUBE / NIGHTCLUB");
                case 25: return ui::loc::tx("PROPRIEDADE");
                case 27: return "PAY 'N' SPRAY";
                case 28: return ui::loc::tx("TROCA DE ROUPA");
                case 30: return ui::loc::tx("TELEFONE PÚBLICO");
                case 31: return "8-BALL";
                case 32: return ui::loc::tx("CELULAR / PAGER");
                case 33: return "MA CIPRIANI";
                case 34: return "DONALD LOVE";
                case 35: return "JOSEPH DANIEL O'TOOLE";
                case 36: return "SALVATORE LEONE";
                case 37: return "MARIA";
                case 38: return "LEON MCAFFREY";
                case 39: return "TOSHIKO KASEN";
                case 40: return "VINCENZO CILLI";
                case 41: return ui::loc::tx("OFICINA DE BOMBAS (8-BALL)");
                case 42: return ui::loc::tx("LOJA DE ROUPAS");
                case 43: return ui::loc::tx("PROPRIEDADE");
                case 44: return ui::loc::tx("MISSÃO / OBJETIVO");
                case 45: return ui::loc::tx("BÔNUS / ITEM");
                case 47: return ui::loc::tx("CHECKPOINT");
                case 54: return ui::loc::tx("INDICADOR DE ALVO");
                case 62: return ui::loc::tx("ALVO DO JOGADOR");
                default: return ui::loc::tx("OBJETIVO / MISSÃO");
                }
            };
            auto legendLabelForSprite = [](uint16_t sp) -> const char * {
                switch (sp)
                {
                case 1:  return ui::loc::tx("Jogador");
                case 10: return "Phil Cassidy";
                case 16: return "Ammu-Nation";
                case 19: return ui::loc::tx("Casa Segura");
                case 20: return ui::loc::tx("Clube");
                case 25:
                case 43: return ui::loc::tx("Propriedade");
                case 27: return "Pay 'n' Spray";
                case 28:
                case 42: return ui::loc::tx("Roupas");
                case 30: return ui::loc::tx("Telefone Público");
                case 31: return "8-Ball";
                case 32: return ui::loc::tx("Pager");
                case 33: return "Ma Cipriani";
                case 34: return "Donald Love";
                case 35: return "JD O'Toole";
                case 36: return "Salvatore Leone";
                case 37: return "Maria";
                case 38: return "Leon McAffrey";
                case 39: return "Toshiko Kasen";
                case 40: return "Vincenzo Cilli";
                case 41: return ui::loc::tx("Bombas 8-Ball");
                case 44: return ui::loc::tx("Missão");
                case 45: return ui::loc::tx("Item Bônus");
                case 47: return ui::loc::tx("Checkpoint");
                default: return nullptr;
                }
            };

            struct LegendItem { uint16_t sprite; const char *label; ImU32 fallbackCol; };
            std::vector<LegendItem> legend;
            legend.push_back({1, ui::loc::tx("Jogador"), u32(kCrimson)});

            for (const auto &bl : liveBlips)
            {
                ImU32 col = u32(kCrimson);
                switch (bl.colour)
                {
                case 0: col = IM_COL32(229, 37, 30, 255); break;  // Red
                case 1: col = IM_COL32(46, 204, 113, 255); break; // Green
                case 2: col = IM_COL32(52, 152, 219, 255); break; // Blue
                case 3: col = IM_COL32(255, 255, 255, 255); break;// White
                case 4: col = IM_COL32(241, 196, 15, 255); break; // Yellow
                case 5: col = IM_COL32(155, 89, 182, 255); break; // Purple
                case 6: col = IM_COL32(26, 188, 156, 255); break; // Cyan
                default: col = IM_COL32(241, 196, 15, 255); break;
                }

                const char *ltxt = legendLabelForSprite(bl.sprite);
                if (ltxt)
                {
                    bool dup = false;
                    for (const auto &le : legend)
                    {
                        if (le.sprite == bl.sprite || std::strcmp(le.label, ltxt) == 0)
                        {
                            dup = true;
                            break;
                        }
                    }
                    if (!dup)
                        legend.push_back({bl.sprite, ltxt, col});
                }

                const ImVec2 sp = worldToScreen(bl.x, bl.y);
                if (sp.y < topY || sp.y > L.sh || sp.x < 0.0f || sp.x > L.sw) continue;

                const auto &sprTex = ui::assets::radarSprite(static_cast<int>(bl.sprite));
                const float half = L.u(16.0f);
                if (sprTex.valid())
                {
                    dl->AddImage(sprTex.id, ImVec2(sp.x - half, sp.y - half), ImVec2(sp.x + half, sp.y + half));
                }
                else
                {
                    dl->AddCircleFilled(sp, L.u(7.5f), col);
                    dl->AddCircle(sp, L.u(7.5f), u32(kTopBarBg), 0, L.u(2.0f));
                }

                const float dHover = std::hypot(sp.x - hoverRef.x, sp.y - hoverRef.y);
                if (dHover < bestHoverDist)
                {
                    bestHoverDist = dHover;
                    hoveredName = blipNameForSprite(bl.sprite);
                    hoveredDesc = ui::loc::tx((bl.x > 620.0f) ? "Portland, Liberty City" : (bl.x < -340.0f) ? "Shoreside Vale, Liberty City" : "Staunton Island, Liberty City");
                }
            }

            // Real player position marker using touch_fe/radar_player_centre.png
            const ImVec2 pp = worldToScreen(snap.pos[0], snap.pos[1]);
            const auto &playerSpr = ui::assets::radarSprite(1);
            if (playerSpr.valid())
            {
                const float ph = L.u(15.0f);
                dl->AddImage(playerSpr.id, ImVec2(pp.x - ph, pp.y - ph), ImVec2(pp.x + ph, pp.y + ph));
            }
            else
            {
                dl->AddCircleFilled(pp, L.u(9.0f), u32(kWhite));
                dl->AddCircleFilled(pp, L.u(5.0f), u32(kCrimson));
            }

            // Center crosshair ((▲)): visible ONLY when actively navigating with a controller
            if (hasCtrl)
            {
                dl->AddCircle(ImVec2(cx, cy), L.u(16.0f), u32(kWhite, 0.90f), 24, L.u(2.0f));
                dl->AddTriangleFilled(ImVec2(cx, cy - L.u(7.0f)), ImVec2(cx - L.u(6.0f), cy + L.u(5.0f)),
                                      ImVec2(cx + L.u(6.0f), cy + L.u(5.0f)), u32(kCrimson));
            }

            // Top-left GTA IV-style Optional Legend (toggled with TAB / Y / Triangle)
            if (g_mapShowLegend)
            {
                const float lx = L.u(36.0f);
                const float ly0 = topY + L.u(26.0f);
                const float rowH = L.rf(30.0f);
                const float maxRows = std::min<float>(static_cast<float>(legend.size()), 14.0f);
                const ImVec2 legBg0(lx - L.u(10.0f), ly0 - L.u(8.0f));
                const ImVec2 legBg1(lx + L.rf(256.0f), ly0 + maxRows * rowH + L.u(6.0f));
                drawTextPanel(dl, legBg0, legBg1, 1.0f);

                ImGui::PushFont(fontRegular(), L.uf(18.0f));
                const int drawCount = std::min<int>(static_cast<int>(legend.size()), 14);
                for (int i = 0; i < drawCount; ++i)
                {
                    const float ry = ly0 + i * rowH;
                    const float iconR = L.u(10.0f);
                    const ImVec2 ic(lx + L.u(12.0f), ry + rowH * 0.5f);
                    const auto &spr = ui::assets::radarSprite(static_cast<int>(legend[i].sprite));
                    if (spr.valid())
                        dl->AddImage(spr.id, ImVec2(ic.x - iconR, ic.y - iconR), ImVec2(ic.x + iconR, ic.y + iconR));
                    else
                        dl->AddCircleFilled(ic, L.u(6.0f), legend[i].fallbackCol);

                    const ImVec2 ts = ImGui::CalcTextSize(legend[i].label);
                    dl->AddText(ImVec2(lx + L.u(34.0f), ry + (rowH - ts.y) * 0.5f), u32(kWhite), legend[i].label);
                }
                ImGui::PopFont();
            }

            // Top-right player cash & hovered district/blip card
            char cashBuf[48];
            std::snprintf(cashBuf, sizeof(cashBuf), "$%d", snap.money);
            // Cash top-right in the HUD's Pricedown, as GTA VI shows the wallet on its map
            ImGui::PushFont(fontPricedown() ? fontPricedown() : fontCondensed(), L.uf(44.0f));
            const ImVec2 cs = ImGui::CalcTextSize(cashBuf);
            const ImVec2 cashPos(L.sw - cs.x - L.u(48.0f), topY + L.u(14.0f));
            dl->AddText(ImVec2(cashPos.x + L.u(2.0f), cashPos.y + L.u(2.0f)), u32(0x000000u, 0.75f), cashBuf);
            dl->AddText(cashPos, u32(kWhite), cashBuf);
            ImGui::PopFont();

            const float cardW = L.rf(362.0f);
            const ImVec2 card0(L.sw - L.u(48.0f) - cardW, topY + L.u(84.0f));
            ImGui::PushFont(fontRegular(), L.uf(18.0f));
            const float descH = ImGui::CalcTextSize(hoveredDesc.c_str(), nullptr, false, cardW - L.u(32.0f)).y;
            ImGui::PopFont();
            const ImVec2 card1(L.sw - L.u(48.0f), card0.y + L.rf(46.0f) + descH + L.u(16.0f));
            drawTextPanel(dl, card0, card1, 1.0f);
            ImGui::PushFont(fontCondensed(), L.uf(22.0f));
            dl->AddText(ImVec2(card0.x + L.u(16.0f), card0.y + L.u(14.0f)), u32(kWhite), hoveredName.c_str());
            ImGui::PopFont();
            ImGui::PushFont(fontRegular(), L.uf(18.0f));
            dl->AddText(nullptr, 0.0f, ImVec2(card0.x + L.u(16.0f), card0.y + L.rf(46.0f)),
                        u32(kDim), hoveredDesc.c_str(), nullptr, (card1.x - card0.x) - L.u(32.0f));
            ImGui::PopFont();

            // Bottom-right vertical command list using dynamic input prompts (deviceTokenForAction translates R/SCROLL/MOUSE/TAB/ESC)
            const char *legLabel = g_mapShowLegend ? "LEGENDA DESL." : "LEGENDA LIG.";
            const char *kCmds[][2] = {
                {"RECENTRALIZAR", "R"},
                {"ZOOM", "SCROLL"},
                {"MOVER", "MOUSE"},
                {legLabel, "TAB"},
                {"SAIR", "ESC"},
            };
            float cyCmd = L.sh - L.u(42.0f);
            for (int i = 4; i >= 0; --i)
            {
                drawFooterPrompt(dl, L, L.sw - L.u(48.0f), cyCmd, kCmds[i][0], kCmds[i][1], i == 4 ? &g_backRequested : nullptr);
                cyCmd -= L.rf(36.0f);
            }
        }

        void drawRichBriefHelpText(ImDrawList *dl, const Layout &L, float maxW, int plat, const std::string &tag,
                                   const std::string &gxtKey, const std::string &text, ImU32 tagCol, ImU32 txtCol)
        {
            const float fontSize = L.uf(20.5f);
            ImFont *font = fontRegular();
            const float lineH = fontSize * 1.38f;
            const float iconH = fontSize * 1.12f;
            ImVec2 cursor = ImGui::GetCursorScreenPos();
            float startX = cursor.x;
            float x = startX;
            float y = cursor.y;
            float totalH = lineH;

            ImGui::PushFont(fontSemibold(), fontSize);
            const ImVec2 tagSz = ImGui::CalcTextSize(tag.c_str());
            dl->AddText(ImVec2(x, y), tagCol, tag.c_str());
            ImGui::PopFont();
            x += tagSz.x + L.u(10.0f);

            ImGui::PushFont(font, fontSize);
            size_t pos = 0;
            while (pos < text.size())
            {
                if (text[pos] == '\n')
                {
                    x = startX;
                    y += lineH;
                    totalH += lineH;
                    ++pos;
                    continue;
                }
                if (text[pos] == ':' && pos + 1 < text.size() && text[pos + 1] == ':')
                {
                    const size_t close = text.find("::", pos + 2);
                    if (close != std::string::npos && close > pos + 2 && close - (pos + 2) <= 24)
                    {
                        const std::string tok = text.substr(pos + 2, close - (pos + 2));
                        const float a = static_cast<float>((txtCol >> IM_COL32_A_SHIFT) & 0xFFu) / 255.0f;
                        for (const std::string &key : lcs::subtitles::help_prompt_keys(plat, gxtKey, tok))
                        {
                            const auto &tex = ui::assets::inputPromptTexture(plat, key.c_str());
                            float iconW = iconH * (tex.valid() ? (static_cast<float>(tex.w) / std::max(1, tex.h)) : 1.35f);
                            if (x > startX + L.u(2.0f) && (x - startX) + iconW > maxW)
                            {
                                x = startX;
                                y += lineH;
                                totalH += lineH;
                            }
                            const float iy = y + (fontSize - iconH) * 0.5f;
                            if (tex.valid())
                            {
                                dl->AddImage(tex.id, ImVec2(x, iy), ImVec2(x + iconW, iy + iconH), ImVec2(0, 0), ImVec2(1, 1),
                                             palette::u32(palette::kWhite, a));
                            }
                            else
                            {
                                const char *lbl = key.c_str() + (key[0] == '=' ? 1 : 0);
                                const ImVec2 kw = ImGui::CalcTextSize(lbl);
                                iconW = kw.x + L.u(12.0f);
                                dl->AddRectFilled(ImVec2(x, iy), ImVec2(x + iconW, iy + iconH), palette::u32(palette::kSelectBar, 0.92f * a), L.u(4.0f));
                                dl->AddText(ImVec2(x + L.u(6.0f), y), palette::u32(palette::kSelectText, a), lbl);
                            }
                            x += iconW + L.u(3.0f);
                        }
                        pos = close + 2;
                        continue;
                    }
                }
                if (text[pos] == ' ')
                {
                    const float sw = ImGui::CalcTextSize(" ").x;
                    if (x > startX) x += sw;
                    ++pos;
                    continue;
                }
                size_t end = pos;
                while (end < text.size() && text[end] != ' ' && text[end] != '\n')
                {
                    if (text[end] == ':' && end + 1 < text.size() && text[end + 1] == ':') break;
                    ++end;
                }
                const std::string word = text.substr(pos, end - pos);
                const float ww = ImGui::CalcTextSize(word.c_str()).x;
                if (x > startX + L.u(2.0f) && (x - startX) + ww > maxW)
                {
                    x = startX;
                    y += lineH;
                    totalH += lineH;
                }
                dl->AddText(ImVec2(x, y), txtCol, word.c_str());
                x += ww;
                pos = end;
            }
            ImGui::PopFont();
            ImGui::Dummy(ImVec2(maxW, totalH));
        }

        // ---- Screen 3: RESUMO (Brief — Grouped Speaker Blocks, Inline Button Icons & Pure Objectives) ----------
        void drawTabRegistro(ImDrawList *dl, const Layout &L, bool mouseMoved)
        {
            using namespace palette;
            auto &trainer = lcs::game::LCSTrainer::instance();
            const float fadeA = std::clamp(g_tabFade, 0.0f, 1.0f);
            const float slideOff = L.u(g_tabSlide);

            if (!trainer.is_in_gameplay())
            {
                drawBackdrop(dl, L);
                drawFooterPrompt(dl, L, L.sw - L.u(56.0f), L.sh - L.u(43.0f), ui::loc::get(ui::loc::Text::HintBack), "ESC", &g_backRequested);
                return;
            }

            drawBackdrop(dl, L);


            const char *kFilters[] = {
                ui::loc::get(ui::loc::Text::BriefFilterAll),
                ui::loc::get(ui::loc::Text::BriefFilterDialogue),
                ui::loc::get(ui::loc::Text::BriefFilterHelp),
                ui::loc::get(ui::loc::Text::BriefFilterObjective),
            };
            const int prevFilter = g_briefFilter;
            if (ImGui::IsKeyPressed(ImGuiKey_UpArrow) || ImGui::IsKeyPressed(ImGuiKey_W))
                g_briefFilter = (g_briefFilter + 3) % 4;
            if (ImGui::IsKeyPressed(ImGuiKey_DownArrow) || ImGui::IsKeyPressed(ImGuiKey_S))
                g_briefFilter = (g_briefFilter + 1) % 4;

            const float fx0 = L.ux(32.0f) + slideOff;
            const float fx1 = L.ux(507.0f) + slideOff;
            const float fy0 = L.u(178.0f);
            const float rowH = L.rf(68.0f);

            // Gliding selection bar
            glideFloat(g_briefBarY, fy0 + g_briefFilter * rowH, 28.0f);
            drawSelectionFill(dl, ImVec2(fx0, g_briefBarY), ImVec2(fx1, g_briefBarY + rowH), fadeA);

            const float briefBarMid = g_briefBarY + rowH * 0.5f;
            for (int i = 0; i < 4; ++i)
            {
                const ImVec2 p0(fx0, fy0 + i * rowH);
                const ImVec2 p1(fx1, p0.y + rowH);
                ImGui::SetCursorScreenPos(p0);
                if (ImGui::InvisibleButton((std::string("##bf_") + std::to_string(i)).c_str(), ImVec2(p1.x - p0.x, p1.y - p0.y)))
                    g_briefFilter = i;
                if (ImGui::IsItemHovered() && mouseMoved)
                    g_briefFilter = i;

                const bool sel = (i == g_briefFilter);
                const bool barOnRow = (briefBarMid >= p0.y && briefBarMid < p1.y);
                if (!sel)
                    dl->AddLine(ImVec2(p0.x, p1.y), p1, u32(kHairline, 0.14f * fadeA), 1.0f);
                ImGui::PushFont(fontRegular(), L.uf(24.0f));
                const ImVec2 ts = ImGui::CalcTextSize(kFilters[i]);
                dl->AddText(ImVec2(p0.x + L.u(18.0f), p0.y + (rowH - ts.y) * 0.5f),
                            barOnRow ? u32(kSelectText, fadeA) : u32(kWhite, fadeA), kFilters[i]);
                ImGui::PopFont();
            }
            if (g_briefFilter != prevFilter)
                playMenuSfx(lcs::game::MenuSfx::Move);

            // Right column: Grouped speaker dialogue blocks, inline-icon help entries, and pure mission objectives
            const float rx0 = L.ux(918.0f) + slideOff;
            const float rw = L.ux(1888.0f) - L.ux(918.0f);
            const auto realBriefs = trainer.read_real_briefs();
            const int plat = activePromptPreset();

            ImGui::SetCursorScreenPos(ImVec2(rx0, fy0));
            ImGui::BeginChild("##BriefScroll", ImVec2(rw, L.sh - fy0 - L.u(100.0f)), false, ImGuiWindowFlags_NoScrollbar);
            applyListScroll(g_briefDrag);
            ImDrawList *childDl = ImGui::GetWindowDrawList();
            ImGui::PushFont(fontRegular(), L.uf(23.0f));

            int shownCount = 0;
            std::string activeSpeakerBlock;
            int lastRenderedCat = -1;

            for (const auto &rb : realBriefs)
            {
                if (g_briefFilter > 0 && rb.category != (g_briefFilter - 1))
                    continue;
                ++shownCount;

                if (rb.category == 0)
                {
                    if (lastRenderedCat != 0 || rb.speaker != activeSpeakerBlock)
                    {
                        if (lastRenderedCat != -1)
                            ImGui::Dummy(ImVec2(0.0f, L.rf(14.0f)));
                        activeSpeakerBlock = rb.speaker;
                        const std::string hdr = !rb.speaker.empty()
                            ? (rb.speaker + ":")
                            : std::string(ui::loc::get(ui::loc::Text::BriefTagDialogue));
                        ImGui::PushFont(fontSemibold(), L.uf(21.5f));
                        ImGui::PushStyleColor(ImGuiCol_Text, rgba(kCrimsonHi, fadeA));
                        ImGui::TextUnformatted(hdr.c_str());
                        ImGui::PopStyleColor();
                        ImGui::PopFont();
                        ImGui::Dummy(ImVec2(0.0f, L.rf(2.0f)));
                    }
                    ImGui::PushStyleColor(ImGuiCol_Text, rgba(kWhite, fadeA));
                    ImGui::TextWrapped("%s", rb.text.c_str());
                    ImGui::PopStyleColor();
                    ImGui::Dummy(ImVec2(0.0f, L.rf(3.0f)));
                }
                else if (rb.category == 1)
                {
                    if (lastRenderedCat != -1 && lastRenderedCat == 0)
                        ImGui::Dummy(ImVec2(0.0f, L.rf(10.0f)));
                    activeSpeakerBlock.clear();
                    drawRichBriefHelpText(childDl, L, rw - L.u(28.0f), plat,
                                          ui::loc::get(ui::loc::Text::BriefTagHelp), rb.key, rb.text,
                                          u32(kMuted, fadeA), u32(kDim, fadeA));
                    ImGui::Dummy(ImVec2(0.0f, L.rf(12.0f)));
                }
                else
                {
                    if (lastRenderedCat != -1 && lastRenderedCat == 0)
                        ImGui::Dummy(ImVec2(0.0f, L.rf(10.0f)));
                    activeSpeakerBlock.clear();
                    const char *tag = ui::loc::get(ui::loc::Text::BriefTagObjective);
                    ImGui::PushStyleColor(ImGuiCol_Text, rgba(kAmber, fadeA));
                    ImGui::TextUnformatted(tag);
                    ImGui::PopStyleColor();
                    ImGui::SameLine(0.0f, L.u(10.0f));
                    ImGui::PushStyleColor(ImGuiCol_Text, rgba(kWhite, fadeA));
                    ImGui::TextWrapped("%s", rb.text.c_str());
                    ImGui::PopStyleColor();
                    ImGui::Dummy(ImVec2(0.0f, L.rf(12.0f)));
                }
                lastRenderedCat = rb.category;
            }

            if (shownCount == 0)
            {
                ImGui::PushStyleColor(ImGuiCol_Text, rgba(kMuted, fadeA));
                ImGui::TextWrapped("%s", realBriefs.empty()
                    ? ui::loc::get(ui::loc::Text::BriefEmptyAll)
                    : ui::loc::get(ui::loc::Text::BriefEmptyFilter));
                ImGui::PopStyleColor();
            }

            ImGui::PopFont();
            const float briefScroll = ImGui::GetScrollY(), briefMax = ImGui::GetScrollMaxY();
            ImGui::EndChild();
            if (briefMax >= 1.0f)
                drawListTrack(dl, L, "##brief_track", rx0 + rw + L.u(8.0f), fy0, L.sh - fy0 - L.u(100.0f), briefScroll, briefMax, g_briefDrag, fadeA);
            else
                g_briefDrag = -1.0f;

            drawFooterPrompt(dl, L, L.sw - L.u(56.0f), L.sh - L.u(43.0f), ui::loc::get(ui::loc::Text::HintBack), "ESC", &g_backRequested);
        }

        // ---- Screen 4: PROGRESSO (Live CStats) ---------------------------------------------------------------------
        void drawTabProgresso(ImDrawList *dl, const Layout &L)
        {
            using namespace palette;
            drawBackdrop(dl, L);
            const float fadeA = std::clamp(g_tabFade, 0.0f, 1.0f);
            const float slideOff = L.u(g_tabSlide);

            const auto snap = lcs::game::LCSTrainer::instance().read_snapshot();
            const float topY = L.u(130.0f);
            ImGui::PushFont(fontCondensed(), L.uf(31.0f));
            dl->AddText(ImVec2(L.ux(32.0f) + slideOff, topY), u32(kWhite, fadeA), ui::loc::get(ui::loc::Text::StatsTitle));
            ImGui::PopFont();

            const float pct = (snap.total_progress > 0.0f)
                                  ? std::clamp((snap.progress_made / snap.total_progress) * 100.0f, 0.0f, 100.0f)
                                  : 0.0f;
            const float acc = (snap.rounds_fired > 0)
                                  ? std::clamp((static_cast<float>(snap.bullets_hit) / static_cast<float>(snap.rounds_fired)) * 100.0f, 0.0f, 100.0f)
                                  : 0.0f;

            auto fmtF = [](const char *fmt, float v) { char b[48]; std::snprintf(b, sizeof(b), fmt, v); return std::string(b); };
            std::vector<std::pair<std::string, std::string>> stats = {
                {"Progresso total da história", fmtF("%.1f%%", pct)},
                {"Missões concluídas", std::to_string(snap.missions_passed) + " / " + std::to_string(std::max(1, snap.total_missions))},
                {"Dinheiro atual", "$" + std::to_string(snap.money)},
                {"Dias passados em Liberty City", std::to_string(snap.days_passed)},
                {"Saltos únicos encontrados", std::to_string(snap.jumps_found) + " / " + std::to_string(std::max(1, snap.jumps_total))},
                {"Pessoas eliminadas", std::to_string(snap.people_killed)},
                {"Veículos destruídos", std::to_string(snap.cars_exploded)},
                {"Precisão com armas de fogo", fmtF("%.0f%%", acc)},
                {"Estrelas de procurado (atingidas / evadidas)", std::to_string(snap.stars_attained) + " / " + std::to_string(snap.stars_evaded)},
                {"Distância percorrida a pé", fmtF("%.1f km", snap.dist_foot / 1000.0f)},
                {"Distância percorrida de carro", fmtF("%.1f km", snap.dist_car / 1000.0f)},
                {"Hospitalizações / Prisões", std::to_string(snap.times_died) + " / " + std::to_string(snap.times_arrested)},
            };

            const float x0 = L.ux(32.0f) + slideOff;
            const float x1 = L.ux(975.0f) + slideOff;
            const float y0 = topY + L.rf(56.0f);
            const float rowH = std::min(L.rf(60.0f), (L.sh - y0 - L.u(96.0f)) / static_cast<float>(stats.size()));
            const float rowFont = std::min(L.uf(23.0f), rowH * 0.5f);

            for (size_t i = 0; i < stats.size(); ++i)
            {
                const float y = y0 + i * rowH;
                if (i == 0)
                {
                    drawSelectionFill(dl, ImVec2(x0, y), ImVec2(x1, y + rowH), fadeA);
                }
                else
                {
                    dl->AddLine(ImVec2(x0, y + rowH), ImVec2(x1, y + rowH), u32(kHairline, 0.14f * fadeA), 1.0f);
                }
                const ImU32 col = (i == 0) ? u32(kSelectText, fadeA) : u32(kWhite, fadeA);
                const char *statName = ui::loc::tx(stats[i].first.c_str());
                ImGui::PushFont(fontRegular(), rowFont);
                const ImVec2 ls = ImGui::CalcTextSize(statName);
                const ImVec2 vs = ImGui::CalcTextSize(stats[i].second.c_str());
                dl->AddText(ImVec2(x0 + L.u(18.0f), y + (rowH - ls.y) * 0.5f), col, statName);
                dl->AddText(ImVec2(x1 - vs.x - L.u(18.0f), y + (rowH - vs.y) * 0.5f), col, stats[i].second.c_str());
                ImGui::PopFont();
            }

            drawFooterPrompt(dl, L, L.sw - L.u(56.0f), L.sh - L.u(43.0f), ui::loc::get(ui::loc::Text::HintBack), "ESC", &g_backRequested);
        }

        // ---- Screen 5: CONFIGURAÇÕES (Reference Images 1-7) --------------------------------------------------------
        void drawTabConfiguracoes(ImDrawList *dl, const Layout &L, bool mouseMoved)
        {
            using namespace palette;
            drawBackdrop(dl, L);
            const float fadeA = std::clamp(g_tabFade, 0.0f, 1.0f);
            const float slideOff = L.u(g_tabSlide);

            drawPageTitle(dl, L, L.ux(32.0f) + slideOff, fadeA, nullptr, ui::loc::get(ui::loc::Text::SettingsTitle));

            const int uiLang = lcs::settings::get().game_language;
            const char *kSubTabs[] = {
                uiLang == 0 ? "KEYMAP" : uiLang == 4 ? "CONTROLES" : uiLang == 1 ? "COMMANDES" : uiLang == 2 ? "STEUERUNG" : uiLang == 3 ? "COMANDI" : uiLang == 5 ? "СХЕМА" : uiLang == 6 ? "キー配置" : "ESQUEMA DE CONTROLE",
                ui::loc::get(ui::loc::Text::CatControls),
                uiLang == 0 ? "GAMEPLAY" : uiLang == 4 ? "JUGABILIDAD" : uiLang == 1 ? "GAMEPLAY" : uiLang == 2 ? "GAMEPLAY" : uiLang == 3 ? "GAMEPLAY" : uiLang == 5 ? "ГЕЙМПЛЕЙ" : uiLang == 6 ? "ゲームプレイ" : "JOGABILIDADE",
                uiLang == 0 ? "DISPLAY" : uiLang == 4 ? "PANTALLA" : uiLang == 1 ? "AFFICHAGE" : uiLang == 2 ? "ANZEIGE" : uiLang == 3 ? "SCHERMO" : uiLang == 5 ? "ЭКРАН" : uiLang == 6 ? "画面" : "TELA",
                ui::loc::get(ui::loc::Text::CatDisplay),
                uiLang == 0 ? "INTERFACE" : uiLang == 4 ? "INTERFAZ" : uiLang == 1 ? "INTERFACE" : uiLang == 2 ? "OBERFLÄCHE" : uiLang == 3 ? "INTERFACCIA" : uiLang == 5 ? "ИНТЕРФЕЙС" : uiLang == 6 ? "インターフェース" : "INTERFACE",
                uiLang == 0 ? "CAMERA" : uiLang == 4 ? "CÁMARA" : uiLang == 1 ? "CAMÉRA" : uiLang == 2 ? "KAMERA" : uiLang == 3 ? "TELECAMERA" : uiLang == 5 ? "КАМЕРА" : uiLang == 6 ? "カメラ" : "CÂMERA",
                ui::loc::get(ui::loc::Text::CatAudio),
            };
            constexpr int kSubCount = 8;
            std::string subUp[kSubCount];
            for (int i = 0; i < kSubCount; ++i) subUp[i] = upperUtf8(kSubTabs[i]);

            // Q / E (LB / RB) as in GTA VI; Z / C, Page Up / Down and Tab as before.
            if (!g_bindCapture && (ImGui::IsKeyPressed(ImGuiKey_PageUp, false) || ImGui::IsKeyPressed(ImGuiKey_Z, false) ||
                ImGui::IsKeyPressed(ImGuiKey_Q, false)))
            {
                g_cfgSubTab = (g_cfgSubTab - 1 + kSubCount) % kSubCount;
                g_cfgRow = 0;
                triggerViewTransition(-1.0f);
                playMenuSfx(lcs::game::MenuSfx::Move);
            }
            if (!g_bindCapture && (ImGui::IsKeyPressed(ImGuiKey_PageDown, false) || ImGui::IsKeyPressed(ImGuiKey_C, false) ||
                ImGui::IsKeyPressed(ImGuiKey_Tab, false) || ImGui::IsKeyPressed(ImGuiKey_E, false)))
            {
                g_cfgSubTab = (g_cfgSubTab + 1) % kSubCount;
                g_cfgRow = 0;
                triggerViewTransition(1.0f);
                playMenuSfx(lcs::game::MenuSfx::Move);
            }

            const int plat = activePromptPreset();
            float pillFontSz = L.uf(22.0f);
            float px = L.ux(32.0f) + slideOff;
            const float pillY = L.u(80.0f);
            {
                const float prevCy = pillY + std::max(L.u(34.0f), pillFontSz + L.u(12.0f)) * 0.5f;
                const float bw = drawPromptCluster(dl, L, plat, deviceTokenForAction(plat, "Q"), px, prevCy, false, fadeA);
                px += bw + L.u(14.0f);
            }
            const float availPillW = std::max(200.0f, L.sw - px - L.u(116.0f));
            {
                ImGui::PushFont(fontCondensed(), pillFontSz);
                float totW = 0.0f;
                for (int i = 0; i < kSubCount; ++i)
                    totW += ImGui::CalcTextSize(subUp[i].c_str()).x + L.u(30.0f) + L.u(8.0f);
                ImGui::PopFont();
                if (totW > availPillW)
                    pillFontSz *= (availPillW / totW);
            }
            const float pillH = std::max(L.u(34.0f), pillFontSz + L.u(12.0f));
            ImGui::PushFont(fontCondensed(), pillFontSz);
            for (int i = 0; i < kSubCount; ++i)
            {
                const ImVec2 ts = ImGui::CalcTextSize(subUp[i].c_str());
                const float pw = ts.x + L.u(30.0f);
                const ImVec2 p0(px, pillY);
                const ImVec2 p1(px + pw, pillY + pillH);
                ImGui::SetCursorScreenPos(p0);
                if (ImGui::InvisibleButton((std::string("##cfgsub_") + std::to_string(i)).c_str(), ImVec2(pw, pillH)))
                {
                    if (g_cfgSubTab != i)
                    {
                        const float dir = (i > g_cfgSubTab) ? 1.0f : -1.0f;
                        g_cfgSubTab = i;
                        g_cfgRow = 0;
                        triggerViewTransition(dir);
                        playMenuSfx(lcs::game::MenuSfx::Move);
                    }
                }
                const bool active = (i == g_cfgSubTab);
                drawTabChip(dl, L, p0, p1, active, ImGui::IsItemHovered(), fadeA);
                dl->AddText(ImVec2(p0.x + (pw - ts.x) * 0.5f, p0.y + (pillH - ts.y) * 0.5f),
                            active ? u32(kSelectText, fadeA) : u32(kWhite, fadeA), subUp[i].c_str());
                px += pw + L.u(8.0f);
            }
            ImGui::PopFont();
            drawPromptCluster(dl, L, plat, deviceTokenForAction(plat, "E"), px + L.u(6.0f), pillY + pillH * 0.5f, false, fadeA);

            const float listTop = L.u(kListTop);
            const float listH = L.u(kListBottom) - listTop;

            // Special Sub-Tab 0: ESQUEMA DE CONTROLE (Reference Image 7)
            if (g_cfgSubTab == 0)
            {
                syncSchemeWithActiveDevice(false);

                const float colX0 = L.ux(32.0f) + slideOff;
                const float colX1 = L.ux(520.0f) + slideOff;
                const float divX = L.ux(546.0f) + slideOff;
                dl->AddLine(ImVec2(divX, listTop), ImVec2(divX, listTop + listH), u32(kHairline, 0.20f * fadeA), L.u(2.0f));

                const int prevPreview = g_schemePreview;
                if (ImGui::IsKeyPressed(ImGuiKey_UpArrow) || ImGui::IsKeyPressed(ImGuiKey_W))
                    g_schemePreview = (g_schemePreview + 3) % 4;
                if (ImGui::IsKeyPressed(ImGuiKey_DownArrow) || ImGui::IsKeyPressed(ImGuiKey_S))
                    g_schemePreview = (g_schemePreview + 1) % 4;

                int schemeIdx = g_schemePreset;
                if (ImGui::IsKeyPressed(ImGuiKey_LeftArrow) || ImGui::IsKeyPressed(ImGuiKey_A))
                    schemeIdx = (schemeIdx + 4) % 5;
                if (ImGui::IsKeyPressed(ImGuiKey_RightArrow) || ImGui::IsKeyPressed(ImGuiKey_D))
                    schemeIdx = (schemeIdx + 1) % 5;

                ImGui::PushFont(fontCondensed(), L.uf(24.0f));
                dl->AddText(ImVec2(colX0, listTop), u32(kWhite, fadeA), ui::loc::tx("ESQUEMA DE CONTROLE"));
                ImGui::PopFont();

                const ImVec2 s0(colX0, listTop + L.rf(36.0f));
                const ImVec2 s1(colX1, s0.y + L.rf(54.0f));
                drawSelectionFill(dl, s0, s1, fadeA);
                const char *kSchemes[5] = {
                    "Xbox", "PlayStation 5", "PlayStation 2", "Nintendo Switch", ui::loc::tx("Teclado & Mouse")};
                if (drawGta6Cycle(dl, L, "##scheme_cyc", ImVec2(s1.x - L.u(14.0f), s0.y), s1.y - s0.y, schemeIdx, kSchemes, 5, true) ||
                    schemeIdx != g_schemePreset)
                {
                    applyManualSchemePreset(schemeIdx);
                    persistAllSettings();
                    playMenuSfx(lcs::game::MenuSfx::Move);
                }

                ImGui::PushFont(fontCondensed(), L.uf(24.0f));
                dl->AddText(ImVec2(colX0, s1.y + L.rf(38.0f)), u32(kWhite, fadeA), ui::loc::tx("PRÉVIA"));
                ImGui::PopFont();

                static constexpr const char *kPreviews[] = {
                    "A pé", "Mira", "Corpo a corpo", "Veículos terrestres/aquáticos"};
                const float py0 = s1.y + L.rf(78.0f);
                const float prH = L.rf(54.0f);
                for (int i = 0; i < 4; ++i)
                {
                    const ImVec2 p0(colX0, py0 + i * prH);
                    const ImVec2 p1(colX1, p0.y + prH);
                    ImGui::SetCursorScreenPos(p0);
                    if (ImGui::InvisibleButton((std::string("##prev_") + std::to_string(i)).c_str(), ImVec2(p1.x - p0.x, prH)))
                        g_schemePreview = i;
                    if (ImGui::IsItemHovered() && mouseMoved)
                        g_schemePreview = i;
                    dl->AddLine(ImVec2(p0.x, p1.y), p1, u32(kHairline, 0.14f * fadeA), 1.0f);
                    ImGui::PushFont(fontRegular(), L.uf(21.0f));
                    const char *prevLbl = ui::loc::tx(kPreviews[i]);
                    const ImVec2 ts = ImGui::CalcTextSize(prevLbl);
                    dl->AddText(ImVec2(p0.x + L.u(12.0f), p0.y + (prH - ts.y) * 0.5f), u32(kWhite, fadeA), prevLbl);
                    ImGui::PopFont();

                    // Radio circle
                    const ImVec2 rc(p1.x - L.u(24.0f), p0.y + prH * 0.5f);
                    dl->AddCircle(rc, L.u(11.0f), u32(kWhite, 0.85f * fadeA), 20, L.u(1.8f));
                    if (i == g_schemePreview)
                        dl->AddCircleFilled(rc, L.u(6.0f), u32(kCrimson, fadeA));
                }
                if (g_schemePreview != prevPreview)
                    playMenuSfx(lcs::game::MenuSfx::Move);

                // Right REAL controller PNG from launcher/assets/controllers/ + live callouts
                const float dcx = L.ux(1260.0f) + slideOff;
                const float dcy = listTop + listH * 0.48f;
                ImGui::PushFont(fontCondensed(), L.uf(28.0f));
                const char *curPreviewLbl = ui::loc::tx(kPreviews[g_schemePreview]);
                const ImVec2 pTitle = ImGui::CalcTextSize(curPreviewLbl);
                dl->AddText(ImVec2(dcx - pTitle.x * 0.5f, listTop + L.u(16.0f)), u32(kWhite, fadeA), curPreviewLbl);
                ImGui::PopFont();
                dl->AddLine(ImVec2(dcx, listTop + L.u(56.0f)), ImVec2(dcx, dcy - L.u(130.0f)), u32(kWhite, 0.45f * fadeA), L.u(1.6f));

                const auto &ctrlTex = ui::assets::controllerTexture(g_schemePreset);
                if (ctrlTex.valid())
                {
                    const float cw = L.u(420.0f);
                    const float ch = cw * (static_cast<float>(ctrlTex.h) / static_cast<float>(std::max(1, ctrlTex.w)));
                    dl->AddImage(ctrlTex.id, ImVec2(dcx - cw * 0.5f, dcy - ch * 0.5f),
                                 ImVec2(dcx + cw * 0.5f, dcy + ch * 0.5f),
                                 ImVec2(0, 0), ImVec2(1, 1), u32(0xFFFFFFu, fadeA));
                }

                // Platform-specific AND context-specific callouts (Xbox / PS5 / PS2 / Nintendo Switch / KB+Mouse).
                // Every entry must match what the input path really does (pc_controls.cpp resolve_btn_mask,
                // InputSystem::remap_physical_pad, the CPad::UpdatePads hook in lcs_free_aim.cpp): the camera
                // cycles on Select / View / V (lcs_free_aim.cpp hook 1b);
                // weapons cycle on D-pad left/right; the controller has no direct map button (Start opens
                // the menu); L3 crouches on foot; in a vehicle the modern layout looks left / right on
                // L1 / R1, keeps radio on D-pad left / right, puts handbrake on Cross / A, and uses L3
                // for horn + sub-missions (CPad::GetOddJobTrigger).
                struct Callout { const char *lbl; const char *key; };
                struct PlatformKeys {
                    const char *map, *aim, *prevWep, *radio, *sprint, *move;
                    const char *pause, *shoot, *enterVeh, *jump, *lookBack, *look;
                    const char *brake, *accel, *handbrake, *horn, *drivebyL, *camera;
                    const char *carShoot, *subMission;
                };
                static constexpr PlatformKeys kPlat[5] = {
                    // 0: Xbox
                    {nullptr, "LT", "D-PAD", "D-PAD", "A", "LS",
                     "MENU", "RT", "Y", "X", "R3", "RS",
                     "LT", "RT", "A", "L3", "LB / RB", "VIEW",
                     "B", "L3"},
                    // 1: PlayStation 5
                    {nullptr, "L2", "D-PAD", "D-PAD", "X", "L",
                     "OPTIONS", "R2", "TRIANGLE", "SQUARE", "R3", "R",
                     "L2", "R2", "X", "L3", "L1 / R1", "TOUCHPAD",
                     "CIRCLE", "L3"},
                    // 2: PlayStation 2
                    {nullptr, "R1", "D-PAD", "D-PAD", "X", "L",
                     "START", "CIRCLE", "TRIANGLE", "SQUARE", "R3", "R",
                     "SQUARE", "X", "R1", "L3", "L2 / R2", "SELECT",
                     "CIRCLE", "L3"},
                    // 3: Nintendo Switch
                    {nullptr, "ZL", "D-PAD", "D-PAD", "B", "LS",
                     "PLUS", "ZR", "X", "Y", "R3", "RS",
                     "ZL", "ZR", "B", "L3", "L / R", "MINUS",
                     "A", "L3"},
                    // 4: Teclado & Mouse
                    {"M", "RMB", "SCROLL", "R", "SHIFT", "WASD",
                     "ESC", "LMB", "F", "SPACE", "MMB", "MOUSE",
                     "S", "W", "SPACE", "H", "Q / E", "V",
                     "LMB", "H"},
                };
                PlatformKeys pk = kPlat[std::clamp(g_schemePreset, 0, 4)];
                if (g_schemePreset != 4)
                {
                    // the layout of the triggers in use (pad.trigger_drive, pad.trigger_shoot) on this controller
                    static constexpr struct { const char *l2, *r2, *both, *l1r1, *r1, *south, *west, *east; } kBtn[4] = {
                        {"LT", "RT", "LT / RT", "LB / RB", "RB", "A", "X", "B"},
                        {"L2", "R2", "L2 / R2", "L1 / R1", "R1", "X", "SQUARE", "CIRCLE"},
                        {"L2", "R2", "L2 / R2", "L1 / R1", "R1", "X", "SQUARE", "CIRCLE"},
                        {"ZL", "ZR", "ZL / ZR", "L / R", "R", "B", "Y", "A"},
                    };
                    const auto &b = kBtn[std::clamp(g_schemePreset, 0, 3)];
                    const auto &s = lcs::settings::get();
                    pk.accel = s.pad_trigger_drive ? b.r2 : b.south;
                    pk.brake = s.pad_trigger_drive ? b.l2 : b.west;
                    pk.handbrake = s.pad_trigger_drive ? b.south : b.r1;
                    pk.drivebyL = s.pad_trigger_drive ? b.l1r1 : b.both;
                    pk.shoot = s.pad_trigger_shoot ? b.r2 : b.east;
                    pk.aim = s.pad_trigger_shoot ? b.l2 : b.r1;
                }
                const int calloutPlat = schemeIndexToPromptPreset(g_schemePreset);
                // On foot: the keyboard has a map key; on a controller that row shows the camera instead.
                const Callout mapOrCamera = pk.map ? Callout{"MAPA", pk.map} : Callout{"CÂMERA", pk.camera};
                const Callout cameraIfMap = pk.map ? Callout{"CÂMERA", pk.camera} : Callout{"AGACHAR", pk.horn}; // L3

                Callout leftCalls[6];
                Callout rightCalls[6];
                if (g_schemePreview == 3) // Veículos terrestres/aquáticos
                {
                    leftCalls[0]  = {"CÂMERA", pk.camera};
                    leftCalls[1]  = {"FREAR / RÉ", pk.brake};
                    leftCalls[2]  = {"OLHAR LATERAL", pk.drivebyL};
                    leftCalls[3]  = {"ESTAÇÃO DE RÁDIO", pk.radio};
                    leftCalls[4]  = {"BUZINA / SUB-MISSÃO", pk.horn};
                    leftCalls[5]  = {"DIREÇÃO", pk.move};

                    rightCalls[0] = {"PAUSAR", pk.pause};
                    rightCalls[1] = {"ACELERAR", pk.accel};
                    rightCalls[2] = {"SAIR DO VEÍCULO", pk.enterVeh};
                    rightCalls[3] = {"FREIO DE MÃO", pk.handbrake};
                    rightCalls[4] = {"OLHAR PARA TRÁS", pk.lookBack};
                    rightCalls[5] = {"ATIRAR DO VEÍCULO", pk.carShoot};
                }
                else if (g_schemePreview == 1) // Mira
                {
                    leftCalls[0]  = mapOrCamera;
                    leftCalls[1]  = {"MANTER MIRA (1:1)", pk.aim};
                    leftCalls[2]  = {"TROCAR ARMA", pk.prevWep};
                    leftCalls[3]  = cameraIfMap;
                    leftCalls[4]  = {"ESQUIVAR / CORRER", pk.sprint};
                    leftCalls[5]  = {"STRAFE (LATERAL)", pk.move};

                    rightCalls[0] = {"PAUSAR", pk.pause};
                    rightCalls[1] = {"DISPARAR", pk.shoot};
                    rightCalls[2] = {"ENTRAR VEÍCULO", pk.enterVeh};
                    rightCalls[3] = {"PULAR", pk.jump};
                    rightCalls[4] = {"OLHAR PARA TRÁS", pk.lookBack};
                    rightCalls[5] = {"MIRAR (PRECISÃO)", pk.look};
                }
                else if (g_schemePreview == 2) // Corpo a corpo
                {
                    leftCalls[0]  = mapOrCamera;
                    leftCalls[1]  = {"TRAVAR ALVO", pk.aim};
                    leftCalls[2]  = {"TROCAR ARMA", pk.prevWep};
                    leftCalls[3]  = cameraIfMap;
                    leftCalls[4]  = {"CORRER", pk.sprint};
                    leftCalls[5]  = {"MOVER-SE", pk.move};

                    rightCalls[0] = {"PAUSAR", pk.pause};
                    rightCalls[1] = {"GOLPE / SOCO", pk.shoot};
                    rightCalls[2] = {"ENTRAR VEÍCULO", pk.enterVeh};
                    rightCalls[3] = {"PULAR / ESQUIVAR", pk.jump};
                    rightCalls[4] = {"OLHAR PARA TRÁS", pk.lookBack};
                    rightCalls[5] = {"CÂMERA", pk.look};
                }
                else // A pé
                {
                    leftCalls[0]  = mapOrCamera;
                    leftCalls[1]  = {"MIRAR (FREE AIM)", pk.aim};
                    leftCalls[2]  = {"TROCAR ARMA", pk.prevWep};
                    leftCalls[3]  = cameraIfMap;
                    leftCalls[4]  = {"CORRER", pk.sprint};
                    leftCalls[5]  = {"MOVER-SE", pk.move};

                    rightCalls[0] = {"PAUSAR", pk.pause};
                    rightCalls[1] = {"ATIRAR", pk.shoot};
                    rightCalls[2] = {"ENTRAR VEÍCULO", pk.enterVeh};
                    rightCalls[3] = {"PULAR / ESCALAR", pk.jump};
                    rightCalls[4] = {"OLHAR PARA TRÁS", pk.lookBack};
                    rightCalls[5] = {"OLHAR / CÂMERA", pk.look};
                }

                const float calloutFontSz = std::min(L.uf(19.5f), L.u(23.5f));
                for (int i = 0; i < 6; ++i)
                {
                    const float cyRow = listTop + L.u(105.0f) + i * L.u(68.0f);
                    const char *leftTxt = leftCalls[i].lbl ? ui::loc::tx(leftCalls[i].lbl) : nullptr;
                    const char *rightTxt = ui::loc::tx(rightCalls[i].lbl);
                    // Left callout: right-aligned Kenney icon(s) + label to its left (empty rows are skipped)
                    if (leftTxt)
                    {
                        ImGui::PushFont(fontCondensed(), calloutFontSz);
                        const ImVec2 lls = ImGui::CalcTextSize(leftTxt);
                        ImGui::PopFont();
                        const float lbw = drawPromptCluster(dl, L, calloutPlat, leftCalls[i].key, dcx - L.u(235.0f), cyRow, true, fadeA);
                        ImGui::PushFont(fontCondensed(), calloutFontSz);
                        dl->AddText(ImVec2(dcx - L.u(235.0f) - lbw - L.u(12.0f) - lls.x, cyRow - lls.y * 0.5f),
                                    u32(kWhite, fadeA), leftTxt);
                        ImGui::PopFont();
                    }

                    // Right callout: left-aligned Kenney icon(s) + label to its right
                    const float rx0 = dcx + L.u(235.0f);
                    const float bw = drawPromptCluster(dl, L, calloutPlat, rightCalls[i].key, rx0, cyRow, false, fadeA);
                    ImGui::PushFont(fontCondensed(), calloutFontSz);
                    const ImVec2 ls = ImGui::CalcTextSize(rightTxt);
                    dl->AddText(ImVec2(rx0 + bw + L.u(12.0f), cyRow - ls.y * 0.5f), u32(kWhite, fadeA), rightTxt);
                    ImGui::PopFont();
                }

                drawFooterPrompt(dl, L, L.sw - L.u(56.0f), L.sh - L.u(43.0f), "VOLTAR", "ESC", &g_backRequested);
                return;
            }

            // Standard 2-column Settings layout (Reference Images 1-6)
            const float leftX = L.ux(32.0f) + slideOff;
            const float leftW = L.u(936.0f);
            const float divX = leftX + leftW + L.u(14.0f);
            const float descX = L.ux(1181.0f) + slideOff;
            const float descW = L.ux(1887.0f) - L.ux(1181.0f);

            // A key being rebound takes the next key or mouse button (Esc cancels); meanwhile the list
            // ignores navigation so W/S/arrows/Enter can be bound too.
            const bool capturing = (g_bindCapture != nullptr);
            if (capturing)
            {
                const int vk = pollCapturedVk();
                if (vk == 27)
                {
                    g_bindCapture = nullptr;
                    playMenuSfx(lcs::game::MenuSfx::Back);
                }
                else if (vk != 0)
                {
                    *g_bindCapture = vk;
                    g_bindCapture = nullptr;
                    lcs::input::PCControls::instance().save_profile();
                    playMenuSfx(lcs::game::MenuSfx::Move);
                }
            }

            // Keyboard & Controller D-Pad navigation
            const int prevRow = g_cfgRow;
            bool navMoved = false;
            if (g_cfgLastRows > 0 && !capturing)
            {
                if (ImGui::IsKeyPressed(ImGuiKey_UpArrow) || ImGui::IsKeyPressed(ImGuiKey_W))
                {
                    g_cfgRow = (g_cfgRow - 1 + g_cfgLastRows) % g_cfgLastRows;
                    navMoved = true;
                }
                if (ImGui::IsKeyPressed(ImGuiKey_DownArrow) || ImGui::IsKeyPressed(ImGuiKey_S))
                {
                    g_cfgRow = (g_cfgRow + 1) % g_cfgLastRows;
                    navMoved = true;
                }
                g_cfgRow = std::clamp(g_cfgRow, 0, g_cfgLastRows - 1);
            }
            const int kbStep = capturing ? 0 :
                (ImGui::IsKeyPressed(ImGuiKey_LeftArrow) || ImGui::IsKeyPressed(ImGuiKey_A)) ? -1 :
                (ImGui::IsKeyPressed(ImGuiKey_RightArrow) || ImGui::IsKeyPressed(ImGuiKey_D)) ? 1 : 0;
            const bool kbAct = !capturing &&
                (ImGui::IsKeyPressed(ImGuiKey_Enter, false) || ImGui::IsKeyPressed(ImGuiKey_Space, false));

            ImGui::SetCursorScreenPos(ImVec2(leftX, listTop));
            ImGui::BeginChild("##Gta6CfgList", ImVec2(leftW, listH), false, ImGuiWindowFlags_NoScrollbar);
            applyListScroll(g_cfgDrag);
            ImDrawList *childDl = ImGui::GetWindowDrawList();
            childDl->ChannelsSplit(2);
            const float prevCfgBarY = g_cfgBarY;

            auto &cfg = lcs::settings::get();
            bool dirty = false;
            int rowIdx = 0;
            const float rowH = L.rf(kListRow);
            std::string activeTitle = ui::loc::tx("CONFIGURAÇÕES");
            std::string activeDesc = ui::loc::tx("Use as setas ou o mouse para ajustar. Alterações são salvas automaticamente.");

            auto section = [&](const char *rawName) {
                const std::string nameUp = upperUtf8(ui::loc::tx(rawName));
                const char *name = nameUp.c_str();
                childDl->ChannelsSetCurrent(1);
                if (rowIdx > 0) ImGui::Dummy(ImVec2(leftW, L.rf(18.0f)));
                const ImVec2 p0 = ImGui::GetCursorScreenPos();
                ImGui::PushFont(fontCondensed(), L.uf(31.0f));
                childDl->AddText(ImVec2(p0.x, p0.y), u32(kWhite, fadeA), name);
                ImGui::PopFont();
                ImGui::Dummy(ImVec2(leftW, L.rf(48.0f)));
            };

            auto beginRow = [&](const char *label, const char *descTitle, const char *descBody, ImVec2 &outP0, ImVec2 &outP1, bool &outBarOnRow) -> bool {
                label = ui::loc::tx(label);
                descTitle = ui::loc::tx(descTitle);
                descBody = ui::loc::tx(descBody);
                const int idx = rowIdx++;
                outP0 = ImGui::GetCursorScreenPos();
                outP1 = ImVec2(outP0.x + leftW, outP0.y + rowH);
                const bool hov = ImGui::IsMouseHoveringRect(outP0, outP1);
                if (hov && mouseMoved) g_cfgRow = idx;
                const bool sel = (idx == g_cfgRow);
                if (sel)
                {
                    activeTitle = descTitle;
                    activeDesc = descBody;
                    if (navMoved || g_cfgReveal > 0)
                    {
                        ImGui::SetScrollHereY(0.5f);
                        g_cfgReveal = std::max(0, g_cfgReveal - 1);
                    }
                }

                // Channel 0: hairlines & smooth gliding selection bar
                childDl->ChannelsSetCurrent(0);
                const float winY = ImGui::GetWindowPos().y;
                const float localY = outP0.y - winY;
                const float effectiveBarY = (prevCfgBarY >= 0.0f) ? prevCfgBarY : (sel ? localY : -9999.0f);
                if (sel)
                {
                    if (prevCfgBarY < 0.0f)
                        g_cfgBarY = localY;
                    else
                        glideFloat(g_cfgBarY, localY, 30.0f);
                    const ImVec2 barP0(outP0.x, winY + effectiveBarY);
                    const ImVec2 barP1(outP1.x, barP0.y + rowH);
                    drawSelectionFill(childDl, barP0, barP1, fadeA);
                }
                else
                {
                    childDl->AddLine(ImVec2(outP0.x, outP1.y), outP1, u32(kHairline, 0.14f * fadeA), 1.0f);
                }

                // Channel 1: label text & interactive widgets (dark text tracks exact drawn white bar position)
                const float barMid = (effectiveBarY > -9000.0f) ? (effectiveBarY + rowH * 0.5f) : -9999.0f;
                outBarOnRow = (barMid >= localY && barMid < localY + rowH);
                childDl->ChannelsSetCurrent(1);
                ImGui::PushFont(fontRegular(), L.uf(24.0f));
                const ImVec2 ts = ImGui::CalcTextSize(label);
                childDl->AddText(ImVec2(outP0.x + L.u(18.0f), outP0.y + (rowH - ts.y) * 0.5f),
                                 outBarOnRow ? u32(kSelectText, fadeA) : u32(kWhite, fadeA), label);
                ImGui::PopFont();
                return sel;
            };

            auto toggleRow = [&](const char *id, const char *label, int &val, const char *dTitle, const char *dBody) {
                ImVec2 p0, p1;
                bool barOnRow = false;
                const bool sel = beginRow(label, dTitle, dBody, p0, p1, barOnRow);
                bool b = (val != 0);
                if (sel && (kbAct || kbStep != 0)) { b = !b; val = b ? 1 : 0; dirty = true; }
                if (drawGta6Toggle(childDl, L, id, ImVec2(p1.x - L.u(18.0f), p0.y), rowH, b, barOnRow))
                {
                    g_cfgRow = rowIdx - 1;
                    val = b ? 1 : 0;
                    dirty = true;
                }
                ImGui::SetCursorScreenPos(ImVec2(p0.x, p1.y));
            };

            auto sliderRow = [&](const char *id, const char *label, int &val, int mn, int mx, int step, const char *suf, const char *dTitle, const char *dBody) {
                ImVec2 p0, p1;
                bool barOnRow = false;
                const bool sel = beginRow(label, dTitle, dBody, p0, p1, barOnRow);
                if (sel && kbStep != 0) { val = std::clamp(val + kbStep * step, mn, mx); dirty = true; }
                if (drawGta6Slider(childDl, L, id, ImVec2(p1.x - L.u(18.0f), p0.y), rowH, val, mn, mx, step, suf, barOnRow))
                {
                    g_cfgRow = rowIdx - 1;
                    dirty = true;
                }
                ImGui::SetCursorScreenPos(ImVec2(p0.x, p1.y));
            };

            auto cycleRow = [&](const char *id, const char *label, int &val, const char *const *opts, const int *vals, int n, const char *dTitle, const char *dBody) {
                ImVec2 p0, p1;
                bool barOnRow = false;
                const bool sel = beginRow(label, dTitle, dBody, p0, p1, barOnRow);
                int idx = 0;
                for (int i = 0; i < n; ++i) if (vals[i] == val) idx = i;
                if (sel && (kbStep != 0 || kbAct))
                {
                    idx = (idx + (kbStep != 0 ? kbStep : 1) + n) % n;
                    val = vals[idx];
                    dirty = true;
                }
                if (drawGta6Cycle(childDl, L, id, ImVec2(p1.x - L.u(14.0f), p0.y), rowH, idx, opts, n, barOnRow))
                {
                    g_cfgRow = rowIdx - 1;
                    val = vals[idx];
                    dirty = true;
                }
                ImGui::SetCursorScreenPos(ImVec2(p0.x, p1.y));
            };

            // Keyboard / mouse bind: Enter or a click starts the capture of the next key (see above).
            auto keyRow = [&](const char *label, int &bind) {
                ImVec2 p0, p1;
                bool barOnRow = false;
                const bool sel = beginRow(label, "TECLA",
                                          "Enter ou clique para trocar; depois pressione a nova tecla ou botão do mouse. Esc cancela.",
                                          p0, p1, barOnRow);
                const bool clicked = !capturing && ImGui::IsMouseHoveringRect(p0, p1) && ImGui::IsMouseClicked(ImGuiMouseButton_Left);
                if (!capturing && ((sel && kbAct) || clicked))
                {
                    g_bindCapture = &bind;
                    g_bindCaptureArmed = false;
                    g_cfgRow = rowIdx - 1;
                    playMenuSfx(lcs::game::MenuSfx::Confirm);
                }
                const bool waiting = (g_bindCapture == &bind);
                const std::string txt = waiting ? std::string(ui::loc::tx("PRESSIONE UMA TECLA...")) : std::string(ui::loc::tx(vkDisplayName(bind).c_str()));
                ImGui::PushFont(fontSemibold(), L.uf(20.0f));
                const ImVec2 ts = ImGui::CalcTextSize(txt.c_str());
                childDl->AddText(ImVec2(p1.x - L.u(18.0f) - ts.x, p0.y + (rowH - ts.y) * 0.5f),
                                 waiting ? u32(kCrimson, fadeA) : (barOnRow ? u32(kSelectText, fadeA) : u32(kWhite, fadeA)),
                                 txt.c_str());
                ImGui::PopFont();
                ImGui::SetCursorScreenPos(ImVec2(p0.x, p1.y));
            };

            switch (g_cfgSubTab)
            {
            case 1: // CONTROLE
                section("SENSIBILIDADE DE MIRA E VISÃO");
                sliderRow("##msens", "Sensibilidade do mouse", cfg.mouse_sensitivity, 10, 400, 5, "%",
                          "SENSIBILIDADE DO MOUSE", "Velocidade da câmera e mira 1:1 ao mover o mouse.");
                toggleRow("##minv", "Inverter eixo Y do mouse", cfg.mouse_invert_y,
                          "INVERTER EIXO Y", "Inverte o movimento vertical da câmera ao olhar para cima e para baixo.");
                toggleRow("##camera", "Mover a câmera com o mouse", cfg.mouse_camera,
                          "MOVER A CÂMERA COM O MOUSE", "Ligado: o mouse gira a câmera em volta do personagem e do veículo. Desligado: a câmera segue o personagem como no jogo original, e o mouse só mira.");
                toggleRow("##wheel", "Roda do mouse troca arma e rádio", cfg.mouse_wheel,
                          "RODA DO MOUSE", "A roda troca de arma a pé e de estação de rádio no veículo. Desligada, ela só muda o zoom das miras telescópicas.");
                section("CONTROLE (XBOX / DUALSENSE)");
                {
                    static const char *kPre[] = {"Personalizado", "Original (PS2)", "Moderno"};
                    static const int kPreV[] = {0, 1, 2};
                    const int before = cfg.pad_preset;
                    cycleRow("##preset", "Esquema do controle", cfg.pad_preset, kPre, kPreV, 3,
                             "ESQUEMA DO CONTROLE", "Moderno: gatilhos para dirigir e atirar, com mira livre. Original: os botões do PlayStation 2, com mira travada no alvo. Mudar uma das opções abaixo torna o esquema personalizado.");
                    toggleRow("##tdrive", "Gatilhos aceleram e freiam", cfg.pad_trigger_drive,
                              "GATILHOS AO DIRIGIR", "Ligado: R2 acelera e L2 freia. Desligado: Cruz acelera e Quadrado freia (A e X no Xbox), e os gatilhos olham para os lados.");
                    toggleRow("##tshoot", "Gatilhos atiram e miram", cfg.pad_trigger_shoot,
                              "GATILHOS AO ATIRAR", "Ligado: a pé, R2 atira e L2 mira. Desligado: Círculo atira e R1 mira (B e RB no Xbox).");
                    toggleRow("##pfa", "Mira livre no controle", cfg.pad_free_aim,
                              "MIRA LIVRE NO CONTROLE", "Ligada: o analógico direito move a mira para qualquer lugar. Desligada: a mira trava no alvo mais próximo.");
                    toggleRow("##assist", "Assistência de mira", cfg.pad_aim_assist,
                              "ASSISTÊNCIA DE MIRA", "Com a mira livre ligada: a mira primeiro trava no alvo, e mover o analógico direito a solta até você parar de mirar.");
                    lcs::settings::settle_pad_preset(cfg, before);
                    if (g_schemePreset == 1 || g_schemePreset == 2)
                        g_schemePreset = triggersAsPs2() ? 2 : 1;
                }
                sliderRow("##pspd", "Velocidade da câmera no controle", cfg.pad_camera_speed, 10, 400, 5, "%",
                          "VELOCIDADE DA CÂMERA NO CONTROLE", "Velocidade da câmera e da mira com o analógico direito.");
                toggleRow("##pinv", "Inverter eixo Y do controle", cfg.pad_invert_y,
                          "INVERTER EIXO Y DO CONTROLE", "Inverte o movimento vertical do analógico direito ao olhar e mirar.");
                sliderRow("##dzl", "Zona morta do analógico esquerdo", cfg.pad_deadzone_left, 0, 40, 1, "%",
                          "ZONA MORTA ESQUERDA", "Quanto o analógico esquerdo precisa sair do centro para valer. Aumente se o personagem andar sozinho.");
                sliderRow("##dzr", "Zona morta do analógico direito", cfg.pad_deadzone_right, 0, 40, 1, "%",
                          "ZONA MORTA DIREITA", "Quanto o analógico direito precisa sair do centro para valer. Aumente se a câmera girar sozinha.");
                sliderRow("##vib", "Vibração do controle", cfg.pad_vibration, 0, 200, 10, "%",
                          "VIBRAÇÃO", "Força de toda a vibração do controle: batidas, tiros e explosões. Em 0% o controle não vibra.");
                section("DUALSENSE (PS5)");
                toggleRow("##dstrig", "Gatilhos adaptativos DualSense", cfg.ds_triggers,
                          "GATILHOS ADAPTATIVOS", "Os gatilhos L2 e R2 do DualSense oferecem resistência ao acelerar, frear, mirar e atirar, por USB ou Bluetooth.");
                {
                    static const char *kStr[] = {"Desligado", "Fraca", "Média", "Forte"};
                    static const int kStrV[] = {0, 1, 2, 3};
                    cycleRow("##dstrigstr", "Intensidade dos gatilhos", cfg.ds_trigger_strength, kStr, kStrV, 4,
                             "INTENSIDADE DOS GATILHOS", "Quanta força os gatilhos L2 e R2 fazem contra os dedos. Muda assim que você volta ao jogo.");
                }
                {
                    static const char *kLed[] = {"Dinâmica", "Fixa", "Desligada"};
                    static const int kLedV[] = {0, 1, 2};
                    cycleRow("##dsled", "Barra de luz LED", cfg.ds_lightbar, kLed, kLedV, 3,
                             "BARRA DE LUZ DUALSENSE", "Controla ao vivo a barra de luz LED: efeitos dinâmicos (polícia, dano, vida baixa, veículo), cor fixa ou desligada.");
                }
                toggleRow("##pol", "Luzes da polícia na barra de luz", cfg.ds_police,
                          "LUZES DA POLÍCIA", "Com a barra de luz dinâmica: ela pisca em vermelho e azul enquanto você é procurado.");
                toggleRow("##dshap", "Vibração detalhada", cfg.ds_haptics,
                          "VIBRAÇÃO DETALHADA", "O corpo do DualSense vibra junto com os sons do jogo, como batidas, tiros e explosões. Motores ficam bem leves; música e rádio não vibram.");
                sliderRow("##dshapg", "Força da vibração detalhada", cfg.ds_haptics_strength, 0, 100, 5, "%",
                          "FORÇA DA VIBRAÇÃO DETALHADA", "Quanto o corpo do DualSense vibra com os sons do jogo. 0% desliga, 50% é o padrão.");
                {
                    static const char *kSpkO[] = {"Desligado", "Todo o som", "Só a rádio da polícia"};
                    static const int kSpkV[] = {0, 1, 2};
                    cycleRow("##dsspk", "Áudio no alto-falante do controle", cfg.ds_speaker, kSpkO, kSpkV, 3,
                             "ALTO-FALANTE DO CONTROLE", "Toca no alto-falante do DualSense, por USB ou Bluetooth, todo o som do jogo ou só a central da polícia. Esse som deixa de sair na saída normal.");
                }
                {
                    auto &kb = lcs::input::PCControls::instance().keybinds_mut();
                    section("TECLADO & MOUSE — A PÉ");
                    keyRow("Andar para frente", kb.move_forward);
                    keyRow("Andar para trás", kb.move_backward);
                    keyRow("Esquerda", kb.move_left);
                    keyRow("Direita", kb.move_right);
                    keyRow("Correr", kb.sprint);
                    keyRow("Andar devagar", kb.walk);
                    keyRow("Pular (freio de mão no veículo)", kb.jump);
                    keyRow("Agachar", kb.crouch);
                    keyRow("Entrar / sair do veículo", kb.enter_vehicle);
                    keyRow("Atirar", kb.fire);
                    keyRow("Mirar", kb.aim);
                    keyRow("Arma anterior", kb.prev_weapon);
                    keyRow("Próxima arma", kb.next_weapon);
                    keyRow("Olhar para trás", kb.look_behind);
                    keyRow("Trocar câmera", kb.camera_mode);
                    keyRow("Mapa", kb.map);
                    section("TECLADO & MOUSE — VEÍCULO");
                    keyRow("Olhar para a esquerda", kb.look_left);
                    keyRow("Olhar para a direita", kb.look_right);
                    keyRow("Buzina / sub-missão", kb.horn);
                    keyRow("Próxima estação de rádio", kb.radio_next);
                    keyRow("Inclinar para frente (moto)", kb.lean_forward);
                    keyRow("Empinar (moto)", kb.lean_back);
                    keyRow("Sub-missão", kb.sub_mission);
                    {
                        ImVec2 p0, p1;
                        bool barOnRow = false;
                        const bool sel = beginRow("Restaurar teclas padrão", "RESTAURAR PADRÃO",
                                                  "Volta todas as teclas do teclado e do mouse para o padrão.", p0, p1, barOnRow);
                        const bool clicked = !capturing && ImGui::IsMouseHoveringRect(p0, p1) && ImGui::IsMouseClicked(ImGuiMouseButton_Left);
                        if ((sel && kbAct) || clicked)
                        {
                            lcs::input::PCControls::instance().reset_keybinds();
                            lcs::input::PCControls::instance().save_profile();
                            playMenuSfx(lcs::game::MenuSfx::Confirm);
                        }
                        ImGui::SetCursorScreenPos(ImVec2(p0.x, p1.y));
                    }
                }
                break;

            case 2: // JOGABILIDADE
                section("COMBATE & MIRA");
                {
                    // Mouse and controller together; the Controls page has one for the controller alone.
                    const int before = cfg.mouse_free_aim, preset = cfg.pad_preset;
                    toggleRow("##mfa", "Mira livre", cfg.mouse_free_aim,
                              "MIRA LIVRE", "A pé, com o mouse ou com o controle, a mira vai para onde você apontar. Desligada, ela trava no alvo mais próximo, como no original.");
                    if (cfg.mouse_free_aim != before) {
                        cfg.pad_free_aim = cfg.mouse_free_aim;
                        lcs::settings::settle_pad_preset(cfg, preset);
                    }
                }
                {
                    static const char *kDrvO[] = {"Original (PS2)", "Real da arma"};
                    static const int kDrvV[] = {0, 1};
                    cycleRow("##drv", "Cadência de tiro em veículos", cfg.driveby_rate, kDrvO, kDrvV, 2,
                             "CADÊNCIA DE TIRO EM VEÍCULOS", "Cadência das armas ao atirar de um veículo. Original: o ritmo do PlayStation 2, que rodava a 30 quadros por segundo. Real da arma: a cadência da própria arma, um pouco mais rápida.");
                }
                toggleRow("##gore", "Desmembramento", cfg.dismemberment,
                          "DESMEMBRAMENTO", "Cabeças e membros são arrancados por vários tiros no mesmo lugar, uma lâmina ou uma explosão, e ficam onde caírem. Desligado: como no jogo original, em que só as cabeças somem.");
                toggleRow("##dents", "Lataria amassada", cfg.car_dents,
                          "LATARIA AMASSADA", "As batidas e as explosões amassam a lataria no lugar atingido, em cada carro. Some na oficina e não vai para o save. Em teste. Desligado: como no jogo original, que só troca peças prontas.");
                if (lcs::game::execution::installed())
                    toggleRow("##exec", "Execuções", cfg.executions,
                              "EXECUÇÕES", "Por trás de alguém desprevenido, segure a mira nessa pessoa e aperte atacar, de perto, para executá-la. Quanto mais tempo mirando, mais violento: a partir de 2 e de 5 segundos. Sem mirar, o ataque é o normal.");
                else {
                    static const char *kExeO[] = {"Mod não instalado"};
                    const int kExeV[] = {cfg.executions};
                    cycleRow("##exec", "Execuções", cfg.executions, kExeO, kExeV, 1, "EXECUÇÕES", "As execuções vêm do mod Ultra Violence, que não acompanha o jogo. No launcher, abra MODS e escolha Baixar: ele instala sozinho quando o download terminar.");
                }
                toggleRow("##aimwalk", "Andar mirando", cfg.aim_walk,
                          "ANDAR MIRANDO", "Com a mira livre, o personagem anda para todos os lados sem deixar de olhar para a mira. Desligado: fica parado enquanto mira, como no jogo original.");
                toggleRow("##aimhealth", "Vida de quem está na mira", cfg.aim_health,
                          "VIDA DE QUEM ESTÁ NA MIRA", "Com a mira livre, uma seta sobre a cabeça da pessoa mirada mostra a vida: verde quando cheia, vermelha perto do fim.");
                section("INICIALIZAÇÃO");
                toggleRow("##skip", "Pular vídeos de introdução", cfg.skip_intro,
                          "PULAR INTRODUÇÃO", "Inicia o jogo diretamente na tela principal sem exibir os vídeos de abertura.");
                break;

            case 3: // TELA
            {
                section("TELA");
                static const char *kWinO[] = {"Tela cheia sem borda", "Janela"};
                static const int kWinV[] = {0, 1};
                cycleRow("##win", "Modo de exibição", cfg.display_window, kWinO, kWinV, 2,
                         "MODO DE EXIBIÇÃO", "Alterna instantaneamente entre Tela Cheia sem borda (Alt+Enter) e Janela.");
                static const char *kFpsO[] = {"30 FPS", "60 FPS", "120 FPS", "144 FPS", "240 FPS", "Ilimitado"};
                static const int kFpsV[] = {30, 60, 120, 144, 240, 0};
                cycleRow("##fps", "Limite de FPS", cfg.display_fps, kFpsO, kFpsV, 6,
                         "LIMITE DE FPS", "Define a taxa máxima de quadros por segundo do jogo em tempo real.");
                toggleRow("##vsy", "Sincronização vertical (V-Sync)", cfg.display_vsync,
                          "SINCRONIZAÇÃO VERTICAL", "Sincroniza a apresentação de quadros com o monitor para evitar screen tearing.");
                static const char *kTimeO[] = {"Independente", "Original (30 FPS)"};
                static const int kTimeV[] = {1, 0};
                cycleRow("##time", "Ritmo do jogo", cfg.display_timing, kTimeO, kTimeV, 2,
                         "RITMO DO JOGO", "Independente: o jogo segue o limite de FPS. Original (30 FPS): roda a 30 quadros por segundo, como no PlayStation 2.");
                toggleRow("##bars", "Barras pretas nas cutscenes", cfg.cutscene_bars,
                          "BARRAS NAS CUTSCENES", "Mostra barras pretas em cima e embaixo durante as cutscenes, como no PlayStation 2.");
                static const char *kBgO[] = {"Continua", "Continua sem som", "Pausa"};
                static const int kBgV[] = {0, 1, 2};
                cycleRow("##bg", "Jogo em segundo plano", cfg.background, kBgO, kBgV, 3,
                         "JOGO EM SEGUNDO PLANO", "O que acontece quando você usa outra janela: o jogo continua, continua sem som ou pausa.");
                section("CALIBRAGEM DE COR (IPAD RETINA)");
                sliderRow("##exp", "Exposição", cfg.exposure, 0, 200, 5, "%",
                          "EXPOSIÇÃO", "Quantidade de luz na imagem: 0% é metade, 100% é a do jogo e 200% é o dobro. Não depende do Color Grading.");
                toggleRow("##cg", "Color Grading iPad Retina", cfg.color_grading,
                          "COLOR GRADING IPAD", "Aplica o contraste e as cores da versão de iPad.");
                sliderRow("##bri", "Calibragem do brilho", cfg.brightness, 0, 100, 2, "%",
                          "CALIBRAGEM DO BRILHO", "Ajusta o brilho geral da imagem em tempo real.");
                sliderRow("##con", "Contraste", cfg.contrast, 0, 100, 2, "%",
                          "CONTRASTE", "Ajusta o contraste entre sombras noturnas e luzes de Liberty City.");
                sliderRow("##sat", "Saturação", cfg.saturation, 0, 100, 2, "%",
                          "SATURAÇÃO", "Ajusta a intensidade das cores da cena.");
                break;
            }
            case 4: // GRÁFICOS & MUNDO
            {
                section("RENDERIZADOR & QUALIDADE");
                // Linux builds have Vulkan alone; whatever is saved, the game falls back to a renderer that starts
#if defined(LCS_PLATFORM_WINDOWS)
                static const char *kRenO[] = {"Direct3D 12", "Vulkan (experimental)"};
                static const int kRenV[] = {0, 1};
#else
                static const char *kRenO[] = {"Vulkan"};
                static const int kRenV[] = {1};
#endif
                cycleRow("##ren", "API gráfica", cfg.display_renderer, kRenO, kRenV, static_cast<int>(std::size(kRenV)),
                         "API GRÁFICA", "Qual API desenha o jogo. A imagem é a mesma nas duas; troque se uma delas falhar ou travar no seu computador. Vale na próxima vez que o jogo abrir.");
                // An option that has no effect now shows why in the place of its value.
                auto fixedRow = [&](const char *id, const char *label, const char *shown, const char *dTitle, const char *dBody) {
                    int none = 0;
                    static const int kNone[] = {0};
                    const bool was = dirty;
                    cycleRow(id, label, none, &shown, kNone, 1, dTitle, dBody);
                    dirty = was;
                };
                const bool fsr3 = lcs::graphics::gfx::upscaler_available(3), fsr4 = lcs::graphics::gfx::upscaler_available(4);
                const bool upscaled = (cfg.display_upscaler == 3 && fsr3) || (cfg.display_upscaler == 4 && fsr4);
                if (fsr3 || fsr4)
                {
                    const char *names[3] = {"Desligado"};
                    int values[3] = {0}, count = 1;
                    if (fsr3) { names[count] = "FSR 3.1"; values[count++] = 3; }
                    if (fsr4) { names[count] = "FSR 4.1"; values[count++] = 4; }
                    const std::string without_fsr4 = std::string(loc::tx("Desenha a cidade menor que a janela e reconstrói a imagem com os quadros anteriores: mais quadros por segundo quando a placa de vídeo é o limite, e bordas suaves. O FSR 4.1 tem a melhor imagem e custa mais. Substitui o MSAA e a resolução interna.")) + " " + loc::tx("O FSR 4.1 não aparece porque esta placa de vídeo ou o driver não o oferece.");
                    cycleRow("##ups", "Upscaler (AMD FSR)", cfg.display_upscaler, names, values, count, "UPSCALER",
                             fsr4 ? "Desenha a cidade menor que a janela e reconstrói a imagem com os quadros anteriores: mais quadros por segundo quando a placa de vídeo é o limite, e bordas suaves. O FSR 4.1 tem a melhor imagem e custa mais. Substitui o MSAA e a resolução interna." : without_fsr4.c_str());
                }
                else
                {
                    fixedRow("##ups", "Upscaler (AMD FSR)", "Indisponível", "UPSCALER", "A biblioteca da AMD não foi encontrada ao lado do jogo, ou a placa de vídeo não é compatível.");
                }
                if (upscaled)
                {
                    static const char *kUpqO[] = {"AA nativo", "Qualidade", "Equilibrado", "Desempenho", "Ultradesempenho"};
                    static const int kUpqV[] = {0, 1, 2, 3, 4};
                    cycleRow("##upq", "Qualidade do upscaler", cfg.upscale_quality, kUpqO, kUpqV, 5, "QUALIDADE DO UPSCALER", "Quanto menor que a janela a cidade é desenhada. AA nativo: do mesmo tamanho, só para suavizar as bordas. Ultradesempenho: um terço da largura e da altura.");
                    sliderRow("##upn", "Nitidez do upscaler", cfg.upscale_sharpness, 0, 100, 5, "%", "NITIDEZ DO UPSCALER", "Realça os detalhes depois do upscaler. 0% desliga.");
                    fixedRow("##msaa", "Antisserrilhamento (MSAA)", "Pelo FSR", "ANTISSERRILHAMENTO", "O FSR suaviza as bordas e define a resolução: esta opção só vale com o upscaler desligado.");
                    fixedRow("##sca", "Resolução interna", "Pelo FSR", "RESOLUÇÃO INTERNA", "O FSR suaviza as bordas e define a resolução: esta opção só vale com o upscaler desligado.");
                }
                else
                {
                    fixedRow("##upq", "Qualidade do upscaler", "Só com o FSR", "QUALIDADE DO UPSCALER", "Só tem efeito com o FSR ligado.");
                    fixedRow("##upn", "Nitidez do upscaler", "Só com o FSR", "NITIDEZ DO UPSCALER", "Só tem efeito com o FSR ligado.");
                    static const char *kMsaaO[] = {"Desligado", "2x MSAA", "4x MSAA", "8x MSAA"};
                    static const int kMsaaV[] = {1, 2, 4, 8};
                    cycleRow("##msaa", "Antisserrilhamento (MSAA)", cfg.display_msaa, kMsaaO, kMsaaV, 4,
                             "ANTISSERRILHAMENTO", "Suaviza bordas serrilhadas em veículos, prédios e postes.");
                    static const char *kScaO[] = {"Da janela", "2x", "3x", "4x"};
                    static const int kScaV[] = {0, 2, 3, 4};
                    cycleRow("##sca", "Resolução interna", cfg.display_scale, kScaO, kScaV, 4,
                             "RESOLUÇÃO INTERNA", "Desenha a cidade em resolução maior que a da janela e reduz: imagem mais nítida, com mais trabalho para a placa de vídeo.");
                }
                static const char *kAniO[] = {"Desligado", "2x", "4x", "8x", "16x"};
                static const int kAniV[] = {0, 2, 4, 8, 16};
                cycleRow("##ani", "Filtro anisotrópico", cfg.display_aniso, kAniO, kAniV, 5,
                         "FILTRO ANISOTRÓPICO", "Mantém asfalto e fachadas nítidos em ângulos inclinados.");
                toggleRow("##sdw", "Sombras dinâmicas", cfg.ipad_shadows,
                          "SOMBRAS DINÂMICAS", "Ativa o mapa de sombras em tempo real portado da versão iPad Retina.");
                static const char *kStoO[] = {"Desligado", "SkyGfx", "Contraste preservado"};
                static const int kStoV[] = {0, 1, 2};
                cycleRow("##sto", "Texturas estocásticas", cfg.stochastic_textures, kStoO, kStoV, 3,
                         "TEXTURAS ESTOCÁSTICAS", "Quebra a repetição de grama, concreto e terra: amostra a textura em três posições aleatórias e mistura (técnica do SkyGfx). \"Contraste preservado\" deixa as transições mais curtas.");

                section("MUNDO & DISTÂNCIAS (PC)");
                sliderRow("##vd", "Distância de visão", cfg.view_distance, 0, 100, 5, "%",
                          "DISTÂNCIA DE VISÃO", "Até que distância os edifícios e veículos de Liberty City aparecem.");
                sliderRow("##fd", "Distância da neblina", cfg.fog_distance, 10, 100, 5, "%",
                          "DISTÂNCIA DA NEBLINA", "Controla onde a neblina atmosférica encerra a visibilidade sem cortar os prédios distantes.");
                sliderRow("##fs", "Início da neblina", cfg.fog_start, 0, 300, 5, "%",
                          "INÍCIO DA NEBLINA", "Define a distância em que a neblina atmosférica começa a surgir no horizonte.");
                static const char *kHdRadO[] = {
                    "Original (Desligado)",
                    "Próximo (Anel 1 — 7 células)",
                    "Estendido (Anel 2 — 19 células)",
                    "Horizonte Total (Anel 3 — 37 células)"
                };
                static const int kHdRadV[] = {0, 1, 2, 3};
                cycleRow("##hdrad", "Raio de cidade HD", cfg.world_hd_radius, kHdRadO, kHdRadV, 4,
                         "RAIO DE CIDADE HD", "Mantém múltiplas células hexadecimais de geometria HD carregadas ao redor da câmera via Models/<ilha>.img.");
                sliderRow("##dd", "Distância de detalhe", cfg.detail_distance, 0, 100, 5, "%",
                          "DISTÂNCIA DE DETALHE", "Controla a distância em que edifícios de alta definição substituem os modelos distantes.");
                sliderRow("##pd", "Distância da população", cfg.population_distance, 0, 100, 5, "%",
                          "DISTÂNCIA DA POPULAÇÃO", "Amplia o raio de surgimento e visibilidade de pedestres e veículos ao redor do jogador.");
                sliderRow("##td", "Densidade de tráfego", cfg.traffic_density, 0, 100, 5, "%",
                          "DENSIDADE DE TRÁFEGO", "Ajusta a quantidade de carros e motos circulando pelas ruas de Liberty City.");
                sliderRow("##pedd", "Densidade de pedestres", cfg.ped_density, 0, 100, 5, "%",
                          "DENSIDADE DE PEDESTRES", "Ajusta a quantidade de pedestres caminhando pelas calçadas de Liberty City.");
                static const char *kFtO[] = {"Desligado", "30 FPS", "45 FPS", "60 FPS", "75 FPS", "90 FPS", "120 FPS", "144 FPS"};
                static const int kFtV[] = {0, 30, 45, 60, 75, 90, 120, 144};
                cycleRow("##ftgt", "Meta de quadros por segundo", cfg.fps_target, kFtO, kFtV, 8,
                         "META DE QUADROS POR SEGUNDO", "Abaixo desta taxa, o jogo reduz aos poucos a distância de visão, o detalhe, o tráfego e os pedestres; com folga, devolve os valores escolhidos acima.");
                static const char *kSmemO[] = {
                    "64 MB (Mobile)",
                    "128 MB (PC Padrão)",
                    "256 MB (Alto)",
                    "384 MB (Ultra)",
                    "512 MB (Máximo)"
                };
                static const int kSmemV[] = {64, 128, 256, 384, 512};
                cycleRow("##smem", "Memória de streaming", cfg.streaming_memory, kSmemO, kSmemV, 5,
                         "MEMÓRIA DE STREAMING", "Reserva memória RAM adicional para manter modelos e texturas do mapa carregados sem engasgos.");

                section("EFEITOS VISUAIS DO PLAYSTATION 2");
                toggleRow("##ps2_pipe", "Efeitos visuais do PS2", cfg.ps2_pipeline,
                          "EFEITOS VISUAIS DO PS2", "Dá à imagem os efeitos da versão de PlayStation 2: brilho das luzes, filtro de cor e rastros de movimento. As opções abaixo ajustam cada um.");
                static const char *kPs2TcO[] = {"Recomp (Padrão PC)", "PS2 Original", "Híbrido (PS2 + Recomp)"};
                static const int kPs2TcV[] = {0, 1, 2};
                cycleRow("##ps2_tc", "Cores do dia e do clima", cfg.ps2_timecycle, kPs2TcO, kPs2TcV, 3,
                         "CORES DO DIA E DO CLIMA", "Escolhe as cores do céu, da luz e da neblina: as do PC, as do PlayStation 2 ou uma mistura das duas.");
                toggleRow("##ps2_rad", "Brilho das luzes PS2", cfg.ps2_radiosity,
                          "BRILHO DAS LUZES PS2", "O céu, os faróis e as superfícies claras espalham luz em volta, como no PlayStation 2.");
                sliderRow("##ps2_radi", "Intensidade do brilho das luzes", cfg.ps2_radiosity_intensity, 0, 200, 10, "%",
                          "INTENSIDADE DO BRILHO DAS LUZES", "Força da luz espalhada em volta do céu, dos faróis e das superfícies claras.");
                toggleRow("##ps2_cf", "Filtro de cor PS2", cfg.ps2_color_filter,
                          "FILTRO DE COR PS2", "Tinge a imagem conforme a hora e o clima, com as cores do PlayStation 2.");
                sliderRow("##ps2_cfi", "Intensidade do Filtro de Cor PS2", cfg.ps2_color_filter_intensity, 0, 200, 10, "%",
                          "INTENSIDADE DO FILTRO DE COR", "Ajusta o equilíbrio de contraste quente (amanhecer/entardecer/noite) do filtro de cor do PS2.");
                toggleRow("##ps2_tr", "Rastros de movimento PS2", cfg.ps2_trails,
                          "RASTROS DE MOVIMENTO PS2", "O que se move deixa um rastro leve, como no PlayStation 2, igual em qualquer taxa de quadros.");
                sliderRow("##ps2_tri", "Intensidade dos rastros", cfg.ps2_trails_intensity, 0, 200, 10, "%",
                          "INTENSIDADE DOS RASTROS", "Controla a persistência temporal dos rastros de luz e movimento (100% = calibração original do PS2).");
                toggleRow("##ps2_spd", "Motion Blur de Alta Velocidade PS2", cfg.ps2_speed_blur,
                          "MOTION BLUR DE VELOCIDADE", "Adiciona desfoque radial periférico progressivo ao dirigir veículos em alta velocidade.");
                toggleRow("##cam_spdfx", "Câmera de Alta Velocidade", cfg.camera_speed_fx,
                          "CÂMERA DE ALTA VELOCIDADE", "Como no GTA San Andreas e no Vice City Stories: em alta velocidade a câmera abre o campo de visão e treme levemente.");
                break;
            }
            case 5: // INTERFACE
            {
                section(ui::loc::get(ui::loc::Text::CatLanguage));
                static const char *kLangO[] = {
                    "English", "Français", "Deutsch", "Italiano", "Español", "Русский", "日本語", "Português (Brasil)"
                };
                // Without its text file, Portuguese covers the menus and the game's own text stays in English
                static const bool ptText = lcs::vfs::portuguese_text_path() != nullptr;
                if (!ptText) kLangO[7] = "Português (só menus)";
                static const int kLangV[] = {0, 1, 2, 3, 4, 5, 6, 7};
                const int prevLang = cfg.game_language;
                cycleRow("##lang", ui::loc::get(ui::loc::Text::OptLanguageLabel), cfg.game_language, kLangO, kLangV, 8,
                         ui::loc::get(ui::loc::Text::OptLanguageLabel), ui::loc::get(ui::loc::Text::OptLanguageDesc));
                if (cfg.game_language != prevLang)
                {
                    lcs::settings::save();
                    lcs::game::LCSTrainer::instance().set_game_language(cfg.game_language);
                }

                section(ui::loc::get(ui::loc::Text::CatSubtitles));
                const char *kSubFontO[] = {
                    ui::loc::get(ui::loc::Text::OptSubtitleFontOriginal),
                    ui::loc::get(ui::loc::Text::OptSubtitleFontOswald),
                };
                static const int kSubFontV[] = {0, 1};
                cycleRow("##sub_fnt", ui::loc::get(ui::loc::Text::OptSubtitleFont), cfg.subtitle_font, kSubFontO, kSubFontV, 2,
                         ui::loc::get(ui::loc::Text::OptSubtitleFont), ui::loc::get(ui::loc::Text::OptSubtitleDesc));
                sliderRow("##sub_out", ui::loc::get(ui::loc::Text::OptSubtitleOutline), cfg.subtitle_outline, 0, 100, 10, "%",
                          ui::loc::get(ui::loc::Text::OptSubtitleOutline), ui::loc::get(ui::loc::Text::OptSubtitleDesc));
                sliderRow("##sub_sz", ui::loc::get(ui::loc::Text::OptSubtitleSize), cfg.subtitle_size, 80, 150, 5, "%",
                          ui::loc::get(ui::loc::Text::OptSubtitleSize), ui::loc::get(ui::loc::Text::OptSubtitleDesc));
                toggleRow("##sub_sh", ui::loc::get(ui::loc::Text::OptSubtitleShadow), cfg.subtitle_shadow,
                          ui::loc::get(ui::loc::Text::OptSubtitleShadow), ui::loc::get(ui::loc::Text::OptSubtitleDesc));
                const char *kSubBgO[] = {
                    ui::loc::get(ui::loc::Text::OptSubtitleBgOff),
                    ui::loc::get(ui::loc::Text::OptSubtitleBgLight),
                    ui::loc::get(ui::loc::Text::OptSubtitleBgMed),
                    ui::loc::get(ui::loc::Text::OptSubtitleBgDark),
                };
                static const int kSubBgV[] = {0, 25, 50, 75};
                cycleRow("##sub_bg", ui::loc::get(ui::loc::Text::OptSubtitleBg), cfg.subtitle_background, kSubBgO, kSubBgV, 4,
                         ui::loc::get(ui::loc::Text::OptSubtitleBg), ui::loc::get(ui::loc::Text::OptSubtitleDesc));
                const char *kSubColO[] = {
                    ui::loc::get(ui::loc::Text::OptSubtitleColourGame),
                    ui::loc::get(ui::loc::Text::OptSubtitleColourWhite),
                };
                static const int kSubColV[] = {0, 1};
                cycleRow("##sub_col", ui::loc::get(ui::loc::Text::OptSubtitleColour), cfg.subtitle_colour, kSubColO, kSubColV, 2,
                         ui::loc::get(ui::loc::Text::OptSubtitleColour), ui::loc::get(ui::loc::Text::OptSubtitleDesc));
                section("TAMANHO E LEGIBILIDADE");
                static const char *kFntO[] = {"Compacta (90%)", "Padrão (100%)", "Grande (110%)", "Extra Grande (120%)", "Máxima (130%)", "Acessibilidade (140%)"};
                static const int kFntV[] = {90, 100, 110, 120, 130, 140};
                cycleRow("##fnt", "Tamanho das fontes", cfg.ui_font_scale, kFntO, kFntV, 6,
                         "TAMANHO DAS FONTES", "Acessibilidade: ajusta a escala de textos, listas e avisos em todos os menus.");
                static const char *kAspO[] = {"Automático", "16:9", "21:9", "4:3"};
                static const int kAspV[] = {0, 169, 219, 43};
                cycleRow("##asp", "Proporção da tela", cfg.display_aspect, kAspO, kAspV, 4,
                         "PROPORÇÃO DA TELA", "Define a proporção de exibição do viewport.");
                static const char *kHudO[] = {"Esticado", "Centralizado 4:3", "Widescreen"};
                static const int kHudV[] = {0, 1, 2};
                cycleRow("##hud", "Layout do HUD", cfg.display_hud, kHudO, kHudV, 3,
                         "LAYOUT DO HUD", "Widescreen mantém radar, dinheiro e armas perfeitamente proporcionais.");
                static const char *kPrmO[] = {"Automático", "PlayStation", "Xbox", "Teclado"};
                static const int kPrmV[] = {1, 2, 3, 4};
                cycleRow("##prm", "Ícones de botões", cfg.button_prompts, kPrmO, kPrmV, 4,
                         "ÍCONES DE BOTÕES", "Escolhe qual família de ícones de botão aparece na interface.");
                static const char *kPstO[] = {"Kenney", "Clássico"};
                static const int kPstV[] = {0, 1};
                cycleRow("##pst", "Estilo dos ícones", cfg.prompt_style, kPstO, kPstV, 2,
                         "ESTILO DOS ÍCONES", "Kenney: ícones modernos e coloridos para cada controle e tecla. Clássico: os botões desenhados no estilo do próprio jogo.");
                static const char *kCntO[] = {"Desligado", "Simples", "Detalhado"};
                static const int kCntV[] = {0, 1, 2};
                cycleRow("##fpsc", "Contador de FPS", cfg.display_fps_counter, kCntO, kCntV, 3,
                         "CONTADOR DE FPS", "Exibe a taxa de quadros e tempo de frame no canto superior direito.");
                break;
            }
            case 6: // CÂMERA
                section("VEÍCULO");
                toggleRow("##cam_recenter", "Recentralizar câmera do veículo", cfg.camera_vehicle_recenter,
                          "RECENTRALIZAR CÂMERA DO VEÍCULO",
                          "Ligado: como no jogo, a câmera volta para trás do veículo pouco depois de você parar de mexer o mouse. Desligado: sem mola, a câmera fica apontada para onde está e não gira junto com o veículo; só o mouse a move. Olhar para trás ou sair do veículo a solta.");
                section("CÂMERA LIVRE (F6)");
                sliderRow("##fcs", "Velocidade da câmera livre", cfg.free_cam_speed, 25, 400, 25, "%",
                          "VELOCIDADE DA CÂMERA LIVRE", "Multiplicador de velocidade de deslocamento quando a Câmera Livre (F6) está ativa.");
                break;

            case 7: // ÁUDIO
                section("VOLUME");
                sliderRow("##vol", "Volume geral", cfg.audio_volume, 0, 100, 5, "%",
                          "VOLUME GERAL", "Volume geral do jogo.");
                sliderRow("##mus", "Música e estações de rádio", cfg.audio_music, 0, 100, 5, "%",
                          "MÚSICA E RÁDIO", "Volume das rádios e das cenas de vídeo.");
                sliderRow("##sfx", "Efeitos sonoros", cfg.audio_sfx, 0, 100, 5, "%",
                          "EFEITOS SONOROS", "Controla o volume de tiros, motores, sirenes e diálogos.");
                {
                    static const char *kOutO[] = {"Estéreo", "Mono", "Lados trocados"};
                    static const int kOutV[] = {0, 1, 2};
                    cycleRow("##out", "Saída de som", cfg.audio_output, kOutO, kOutV, 3,
                             "SAÍDA DE SOM", "Estéreo, mono (o mesmo som nos dois lados) ou estéreo com os lados trocados.");
                }
                break;
            }

            // Required by Dear ImGui 1.92+ after SetCursorScreenPos() to commit content bounds with zero warnings!
            childDl->ChannelsMerge();
            ImGui::Dummy(ImVec2(0.0f, 0.0f));
            g_cfgLastRows = rowIdx;
            if (g_cfgRow != prevRow)
                playMenuSfx(lcs::game::MenuSfx::Move);
            if (dirty)
            {
                playMenuSfx(lcs::game::MenuSfx::Move);
                persistAllSettings();
            }
            const float listScroll = ImGui::GetScrollY(), listMax = ImGui::GetScrollMaxY();
            ImGui::EndChild();
            // The thin track beside the list, as GTA VI has it
            drawListTrack(dl, L, "##cfg_track", divX, listTop, listH, listScroll, listMax, g_cfgDrag, fadeA);

            // Restore defaults hotkey (X)
            if (ImGui::IsKeyPressed(ImGuiKey_X, false))
            {
                cfg = lcs::settings::RuntimeSettings{};
                persistAllSettings();
                playMenuSfx(lcs::game::MenuSfx::Confirm);
                lcs::game::LCSTrainer::instance().push_notice(ui::loc::tx("Configuracoes restauradas para o padrao"), 1);
            }

            // Bottom-left row counter ("1  /  7")
            if (g_cfgLastRows > 0)
                drawCounter(dl, L, leftX, L.u(kListBottom + 24.0f), std::clamp(g_cfgRow + 1, 1, g_cfgLastRows), g_cfgLastRows, fadeA);

            // Right: the selected row's title over a crimson rule, and its description
            ImGui::PushFont(fontCondensed(), L.uf(32.0f));
            dl->AddText(nullptr, 0.0f, ImVec2(descX, listTop), u32(kWhite, fadeA), upperUtf8(activeTitle.c_str()).c_str(), nullptr, descW);
            ImGui::PopFont();
            drawHeaderRule(dl, L, descX, descX + descW, listTop + L.rf(48.0f), fadeA);
            ImGui::PushFont(fontRegular(), L.uf(24.0f));
            dl->AddText(nullptr, 0.0f, ImVec2(descX, listTop + L.rf(72.0f)),
                        u32(kDim, fadeA), activeDesc.c_str(), nullptr, descW);
            ImGui::PopFont();

            // Global bottom-right footer prompts
            float rx = L.sw - L.u(56.0f);
            const float fy = L.sh - L.u(43.0f);
            rx = drawFooterPrompt(dl, L, rx, fy, "VOLTAR", "ESC", &g_backRequested);
            drawFooterPrompt(dl, L, rx, fy, "RESTAURAR PADRÃO", "X");
        }

        // ---- Screen 6: MODS ----------------------------------------------------------------------------------------
        void drawTabMods(ImDrawList *dl, const Layout &L, bool mouseMoved)
        {
            using namespace palette;
            drawBackdrop(dl, L);
            const float fadeA = std::clamp(g_tabFade, 0.0f, 1.0f);
            const float slideOff = L.u(g_tabSlide);

            drawPageTitle(dl, L, L.ux(32.0f) + slideOff, fadeA, nullptr, ui::loc::get(ui::loc::Text::ModsTitle));

            auto &cfg = lcs::settings::get();
            bool dirty = false;
            const float x0 = L.ux(32.0f) + slideOff;
            const float leftW = L.u(936.0f);
            const float y0 = L.u(196.0f);
            const float rowH = L.rf(64.0f);

            const int prevRow = g_modsRow;
            if (ImGui::IsKeyPressed(ImGuiKey_UpArrow) || ImGui::IsKeyPressed(ImGuiKey_W)) g_modsRow = (g_modsRow + 1) % 2;
            if (ImGui::IsKeyPressed(ImGuiKey_DownArrow) || ImGui::IsKeyPressed(ImGuiKey_S)) g_modsRow = (g_modsRow + 1) % 2;
            const bool kbAct = ImGui::IsKeyPressed(ImGuiKey_Enter, false) || ImGui::IsKeyPressed(ImGuiKey_LeftArrow) || ImGui::IsKeyPressed(ImGuiKey_RightArrow);

            struct ModOpt { const char *id; const char *lbl; int *val; };
            ModOpt opts[2] = {
                {"##m_en", "Ativar Mod Loader (modloader/)", &cfg.mods_enabled},
                {"##m_tx", "Texturas dos mods", &cfg.texture_replacements},
            };

            // Handle hover & glide bar behind text
            for (int i = 0; i < 2; ++i)
            {
                const ImVec2 p0(x0, y0 + i * rowH);
                const ImVec2 p1(x0 + leftW, p0.y + rowH);
                if (ImGui::IsMouseHoveringRect(p0, p1) && mouseMoved) g_modsRow = i;
            }
            glideFloat(g_modsBarY, y0 + g_modsRow * rowH, 30.0f);
            drawSelectionFill(dl, ImVec2(x0, g_modsBarY), ImVec2(x0 + leftW, g_modsBarY + rowH), fadeA);

            const float modsBarMid = g_modsBarY + rowH * 0.5f;
            for (int i = 0; i < 2; ++i)
            {
                const ImVec2 p0(x0, y0 + i * rowH);
                const ImVec2 p1(x0 + leftW, p0.y + rowH);
                const bool sel = (i == g_modsRow);
                const bool barOnRow = (modsBarMid >= p0.y && modsBarMid < p1.y);
                if (!sel)
                    dl->AddLine(ImVec2(p0.x, p1.y), p1, u32(kHairline, 0.14f * fadeA), 1.0f);
                ImGui::PushFont(fontRegular(), L.uf(24.0f));
                const char *modLbl = ui::loc::tx(opts[i].lbl);
                const ImVec2 ts = ImGui::CalcTextSize(modLbl);
                dl->AddText(ImVec2(p0.x + L.u(18.0f), p0.y + (rowH - ts.y) * 0.5f),
                            barOnRow ? u32(kSelectText, fadeA) : u32(kWhite, fadeA), modLbl);
                ImGui::PopFont();

                bool b = (*opts[i].val != 0);
                if (sel && kbAct) { b = !b; *opts[i].val = b ? 1 : 0; dirty = true; }
                if (drawGta6Toggle(dl, L, opts[i].id, ImVec2(p1.x - L.u(18.0f), p0.y), rowH, b, barOnRow))
                {
                    g_modsRow = i;
                    *opts[i].val = b ? 1 : 0;
                    dirty = true;
                }
            }
            if (g_modsRow != prevRow)
                playMenuSfx(lcs::game::MenuSfx::Move);
            if (dirty)
            {
                playMenuSfx(lcs::game::MenuSfx::Move);
                persistAllSettings();
            }

            // Right column: Live LogicalFS stats & detected files in modloader/
            const float rx0 = L.ux(1181.0f) + slideOff;
            ImGui::PushFont(fontCondensed(), L.uf(32.0f));
            dl->AddText(ImVec2(rx0, y0), u32(kWhite, fadeA), ui::loc::tx("STATUS DO SISTEMA DE ARQUIVOS"));
            ImGui::PopFont();
            drawHeaderRule(dl, L, rx0, L.ux(1887.0f) + slideOff, y0 + L.rf(48.0f), fadeA);

            char fsBuf[320];
            std::snprintf(fsBuf, sizeof(fsBuf),
                          ui::loc::tx("Assets carregados de modloader/: %llu\nAssets carregados de iPad Retina: %llu\n\nCada mod é uma pasta dentro de modloader/, com arquivos de mesmo caminho e nome que os do jogo."),
                          static_cast<unsigned long long>(lcs::vfs::LogicalFS::instance().mod_hit_count()),
                          static_cast<unsigned long long>(lcs::vfs::LogicalFS::instance().ipad_hit_count()));
            ImGui::PushFont(fontRegular(), L.uf(24.0f));
            dl->AddText(nullptr, 0.0f, ImVec2(rx0, y0 + L.rf(72.0f)), u32(kDim, fadeA), fsBuf, nullptr, L.u(706.0f));
            ImGui::PopFont();

            drawFooterPrompt(dl, L, L.sw - L.u(56.0f), L.sh - L.u(43.0f), "VOLTAR", "ESC", &g_backRequested);
        }

        // ---- Screen 7: TRAINER (Unified Ex-F5 in GTA 6 x LCS Style) ------------------------------------------------
        void drawTabTrainer(ImDrawList *dl, const Layout &L, bool mouseMoved)
        {
            using namespace palette;
            drawBackdrop(dl, L);
            const float fadeA = std::clamp(g_tabFade, 0.0f, 1.0f);
            const float slideOff = L.u(g_tabSlide);

            drawPageTitle(dl, L, L.ux(32.0f) + slideOff, fadeA, nullptr, "TRAINER");

            static constexpr const char *kCats[] = {"JOGADOR", "ARMAS", "VEÍCULOS", "TELEPORTE", "CÂMERA", "MUNDO"};
            constexpr int kCatCount = 6;
            if (ImGui::IsKeyPressed(ImGuiKey_PageUp, false) || ImGui::IsKeyPressed(ImGuiKey_Z, false) ||
                ImGui::IsKeyPressed(ImGuiKey_Q, false))
            {
                g_trainerCat = (g_trainerCat - 1 + kCatCount) % kCatCount;
                g_trainerRow = 0;
                triggerViewTransition(-1.0f);
                playMenuSfx(lcs::game::MenuSfx::Move);
            }
            if (ImGui::IsKeyPressed(ImGuiKey_PageDown, false) || ImGui::IsKeyPressed(ImGuiKey_C, false) ||
                ImGui::IsKeyPressed(ImGuiKey_Tab, false) || ImGui::IsKeyPressed(ImGuiKey_E, false))
            {
                g_trainerCat = (g_trainerCat + 1) % kCatCount;
                g_trainerRow = 0;
                triggerViewTransition(1.0f);
                playMenuSfx(lcs::game::MenuSfx::Move);
            }

            const int plat = activePromptPreset();
            float pillFontSz = L.uf(22.0f);
            float px = L.ux(32.0f) + slideOff;
            const float pillY = L.u(80.0f);
            {
                const float prevCy = pillY + std::max(L.u(34.0f), pillFontSz + L.u(12.0f)) * 0.5f;
                const float bw = drawPromptCluster(dl, L, plat, deviceTokenForAction(plat, "Q"), px, prevCy, false, fadeA);
                px += bw + L.u(14.0f);
            }
            const float availPillW = std::max(200.0f, L.sw - px - L.u(116.0f));
            {
                ImGui::PushFont(fontCondensed(), pillFontSz);
                float totW = 0.0f;
                for (int i = 0; i < kCatCount; ++i)
                    totW += ImGui::CalcTextSize(upperUtf8(ui::loc::tx(kCats[i])).c_str()).x + L.u(28.0f) + L.u(8.0f);
                ImGui::PopFont();
                if (totW > availPillW)
                    pillFontSz *= (availPillW / totW);
            }
            const float pillH = std::max(L.u(34.0f), pillFontSz + L.u(14.0f));
            ImGui::PushFont(fontCondensed(), pillFontSz);
            for (int i = 0; i < kCatCount; ++i)
            {
                const std::string catUp = upperUtf8(ui::loc::tx(kCats[i]));
                const char *catLbl = catUp.c_str();
                const ImVec2 ts = ImGui::CalcTextSize(catLbl);
                const float pw = ts.x + L.u(28.0f);
                const ImVec2 p0(px, pillY);
                const ImVec2 p1(px + pw, pillY + pillH);
                ImGui::SetCursorScreenPos(p0);
                if (ImGui::InvisibleButton((std::string("##trcat_") + std::to_string(i)).c_str(), ImVec2(pw, pillH)))
                {
                    if (g_trainerCat != i)
                    {
                        const float dir = (i > g_trainerCat) ? 1.0f : -1.0f;
                        g_trainerCat = i;
                        g_trainerRow = 0;
                        triggerViewTransition(dir);
                        playMenuSfx(lcs::game::MenuSfx::Move);
                    }
                }
                const bool active = (i == g_trainerCat);
                drawTabChip(dl, L, p0, p1, active, ImGui::IsItemHovered(), fadeA);
                dl->AddText(ImVec2(p0.x + (pw - ts.x) * 0.5f, p0.y + (pillH - ts.y) * 0.5f),
                            active ? u32(kSelectText, fadeA) : u32(kWhite, fadeA), catLbl);
                px += pw + L.u(8.0f);
            }
            ImGui::PopFont();
            drawPromptCluster(dl, L, plat, deviceTokenForAction(plat, "E"), px + L.u(6.0f), pillY + pillH * 0.5f, false, fadeA);

            const float listTop = L.u(kListTop);
            const float listH = L.u(kListBottom) - listTop;
            const float leftX = L.ux(32.0f) + slideOff;
            const float leftW = L.u(936.0f);
            const float divX = leftX + leftW + L.u(14.0f);
            const float descX = L.ux(1181.0f) + slideOff;
            const float descW = L.ux(1887.0f) - L.ux(1181.0f);

            const int prevRow = g_trainerRow;
            bool navMoved = false;
            if (g_trainerLastRows > 0)
            {
                if (ImGui::IsKeyPressed(ImGuiKey_UpArrow) || ImGui::IsKeyPressed(ImGuiKey_W))
                {
                    g_trainerRow = (g_trainerRow - 1 + g_trainerLastRows) % g_trainerLastRows;
                    navMoved = true;
                }
                if (ImGui::IsKeyPressed(ImGuiKey_DownArrow) || ImGui::IsKeyPressed(ImGuiKey_S))
                {
                    g_trainerRow = (g_trainerRow + 1) % g_trainerLastRows;
                    navMoved = true;
                }
                g_trainerRow = std::clamp(g_trainerRow, 0, g_trainerLastRows - 1);
            }
            const int kbStep =
                (ImGui::IsKeyPressed(ImGuiKey_LeftArrow) || ImGui::IsKeyPressed(ImGuiKey_A)) ? -1 :
                (ImGui::IsKeyPressed(ImGuiKey_RightArrow) || ImGui::IsKeyPressed(ImGuiKey_D)) ? 1 : 0;
            const bool kbAct = ImGui::IsKeyPressed(ImGuiKey_Enter, false) || ImGui::IsKeyPressed(ImGuiKey_Space, false);

            ImGui::SetCursorScreenPos(ImVec2(leftX, listTop));
            ImGui::BeginChild("##Gta6TrainerList", ImVec2(leftW, listH), false, ImGuiWindowFlags_NoScrollbar);
            applyListScroll(g_trainerDrag);
            ImDrawList *childDl = ImGui::GetWindowDrawList();
            childDl->ChannelsSplit(2);
            const float prevTrainerBarY = g_trainerBarY;

            auto &tr = lcs::game::LCSTrainer::instance();
            int rowIdx = 0;
            const float rowH = L.rf(kListRow);
            std::string activeTitle = "LCS TRAINER";
            std::string activeDesc = ui::loc::tx("Os códigos do jogo original, sem digitar.");

            auto beginRow = [&](const char *label, const char *dTitle, const char *dBody, ImVec2 &p0, ImVec2 &p1, bool &outBarOnRow) -> bool {
                label = ui::loc::tx(label);
                dTitle = ui::loc::tx(dTitle);
                dBody = ui::loc::tx(dBody);
                const int idx = rowIdx++;
                p0 = ImGui::GetCursorScreenPos();
                p1 = ImVec2(p0.x + leftW, p0.y + rowH);
                if (ImGui::IsMouseHoveringRect(p0, p1) && mouseMoved) g_trainerRow = idx;
                const bool sel = (idx == g_trainerRow);
                if (sel)
                {
                    activeTitle = dTitle;
                    activeDesc = dBody;
                    if (navMoved)
                        ImGui::SetScrollHereY(0.5f);
                }
                childDl->ChannelsSetCurrent(0);
                const float winY = ImGui::GetWindowPos().y;
                const float localY = p0.y - winY;
                const float effectiveBarY = (prevTrainerBarY >= 0.0f) ? prevTrainerBarY : (sel ? localY : -9999.0f);
                if (sel)
                {
                    if (prevTrainerBarY < 0.0f)
                        g_trainerBarY = localY;
                    else
                        glideFloat(g_trainerBarY, localY, 30.0f);
                    const ImVec2 barP0(p0.x, winY + effectiveBarY);
                    const ImVec2 barP1(p1.x, barP0.y + rowH);
                    drawSelectionFill(childDl, barP0, barP1, fadeA);
                }
                else
                {
                    childDl->AddLine(ImVec2(p0.x, p1.y), p1, u32(kHairline, 0.14f * fadeA), 1.0f);
                }
                const float barMid = (effectiveBarY > -9000.0f) ? (effectiveBarY + rowH * 0.5f) : -9999.0f;
                outBarOnRow = (barMid >= localY && barMid < localY + rowH);
                childDl->ChannelsSetCurrent(1);
                ImGui::PushFont(fontRegular(), L.uf(24.0f));
                const ImVec2 ts = ImGui::CalcTextSize(label);
                childDl->AddText(ImVec2(p0.x + L.u(18.0f), p0.y + (rowH - ts.y) * 0.5f),
                                 outBarOnRow ? u32(kSelectText, fadeA) : u32(kWhite, fadeA), label);
                ImGui::PopFont();
                return sel;
            };

            auto trToggle = [&](const char *id, const char *label, bool &flag, const char *dTitle, const char *dBody) {
                ImVec2 p0, p1;
                bool barOnRow = false;
                const bool sel = beginRow(label, dTitle, dBody, p0, p1, barOnRow);
                const char *locLbl = ui::loc::tx(label);
                if (sel && (kbAct || kbStep != 0))
                {
                    flag = !flag;
                    playMenuSfx(lcs::game::MenuSfx::Confirm);
                    tr.push_notice(std::string(locLbl) + ui::loc::tx(flag ? ": ON" : ": OFF"));
                }
                if (drawGta6Toggle(childDl, L, id, ImVec2(p1.x - L.u(18.0f), p0.y), rowH, flag, barOnRow))
                {
                    g_trainerRow = rowIdx - 1;
                    playMenuSfx(lcs::game::MenuSfx::Confirm);
                    tr.push_notice(std::string(locLbl) + ui::loc::tx(flag ? ": ON" : ": OFF"));
                }
                ImGui::SetCursorScreenPos(ImVec2(p0.x, p1.y));
            };

            auto trAction = [&](const char *id, const char *label, const char *badge, std::function<void()> fn, const char *dTitle, const char *dBody) {
                ImVec2 p0, p1;
                bool barOnRow = false;
                const bool sel = beginRow(label, dTitle, dBody, p0, p1, barOnRow);
                badge = ui::loc::tx(badge);
                ImGui::SetCursorScreenPos(p0);
                const bool clicked = ImGui::InvisibleButton(id, ImVec2(leftW, rowH));
                if (clicked || (sel && kbAct))
                {
                    g_trainerRow = rowIdx - 1;
                    playMenuSfx(lcs::game::MenuSfx::Confirm);
                    fn();
                }
                ImGui::PushFont(fontCondensed(), L.uf(19.0f));
                const ImVec2 bs = ImGui::CalcTextSize(badge);
                childDl->AddText(ImVec2(p1.x - bs.x - L.u(20.0f), p0.y + (rowH - bs.y) * 0.5f),
                                 barOnRow ? u32(kCrimson, fadeA) : u32(kDim, fadeA), badge);
                ImGui::PopFont();
                ImGui::SetCursorScreenPos(ImVec2(p0.x, p1.y));
            };

            auto trCycleAction = [&](const char *id, const char *label, int &idx, const char *const *opts, int count,
                                     std::function<void(int)> onApply, bool applyOnStep, const char *dTitle, const char *dBody) {
                ImVec2 p0, p1;
                bool barOnRow = false;
                const bool sel = beginRow(label, dTitle, dBody, p0, p1, barOnRow);
                if (sel && kbStep != 0)
                {
                    idx = (idx + kbStep + count) % count;
                    playMenuSfx(lcs::game::MenuSfx::Move);
                    if (applyOnStep) onApply(idx);
                }
                if (sel && kbAct)
                {
                    playMenuSfx(lcs::game::MenuSfx::Confirm);
                    onApply(idx);
                }
                if (drawGta6Cycle(childDl, L, id, ImVec2(p1.x - L.u(14.0f), p0.y), rowH, idx, opts, count, barOnRow))
                {
                    g_trainerRow = rowIdx - 1;
                    playMenuSfx(lcs::game::MenuSfx::Move);
                    if (applyOnStep) onApply(idx);
                }
                // Click on left label area also applies the action!
                ImGui::SetCursorScreenPos(p0);
                if (ImGui::InvisibleButton((std::string(id) + "_lbl").c_str(), ImVec2(leftW * 0.55f, rowH)))
                {
                    g_trainerRow = rowIdx - 1;
                    playMenuSfx(lcs::game::MenuSfx::Confirm);
                    onApply(idx);
                }
                ImGui::SetCursorScreenPos(ImVec2(p0.x, p1.y));
            };

            switch (g_trainerCat)
            {
            case 0: // JOGADOR
            {
                trToggle("##tg_god", "Modo Deus (Vida e Colete infinitos)", tr.god_mode,
                         "MODO DEUS", "Mantém a vida e o colete de Toni Cipriani travados em 100% continuamente.");
                trAction("##ta_heal", "Curar jogador (100% Vida + Colete)", "APLICAR", [&] { tr.heal_player(); },
                         "CURAR JOGADOR", "Restaura imediatamente toda a vida e o colete.");
                trToggle("##tg_nw", "Nunca Procurado", tr.never_wanted,
                         "NUNCA PROCURADO", "Zera continuamente o nível de procurado da polícia de Liberty City.");
                static const char *kStars[] = {"0 Estrelas", "1 Estrela", "2 Estrelas", "3 Estrelas", "4 Estrelas", "5 Estrelas", "6 Estrelas"};
                trCycleAction("##tc_wan", "Definir nível de procurado", g_wantedLevel, kStars, 7,
                              [&](int s) { tr.set_wanted_level(s); }, true,
                              "NÍVEL DE PROCURADO", "Use Esquerda/Direita ou clique nos chevrons para ajustar de 0 a 6 estrelas.");
                static const char *kMonLbl[] = {"+$1.000", "+$10.000", "+$100.000", "+$1.000.000"};
                static constexpr int kMonVal[] = {1000, 10000, 100000, 1000000};
                trCycleAction("##tc_mon", "Adicionar dinheiro (Enter / Clique)", g_moneyIdx, kMonLbl, 4,
                              [&](int i) { tr.add_money(kMonVal[i]); }, false,
                              "ADICIONAR DINHEIRO", "Escolha o valor com Esquerda/Direita e pressione Enter ou clique no nome para depositar.");
                trToggle("##tg_spr", "Sprint infinito", tr.infinite_sprint,
                         "SPRINT INFINITO", "Toni nunca perde fôlego ao correr pelas ruas de Liberty City.");
                break;
            }
            case 1: // ARMAS
            {
                static const char *kWepLbl[] = {
                    "Pistola 9mm", "Python .357", "Escopeta Pump", "Escopeta SPAS-12", "Stubby",
                    "Tec-9", "Micro Uzi", "Ingram Silenciada", "MP5", "Carabina M4",
                    "Ruger", "Rifle Sniper", "Sniper Laser", "Lança-Foguetes", "Lança-Chamas",
                    "M60", "Minigun"
                };
                static constexpr int kWepId[] = {17, 18, 19, 20, 21, 22, 23, 24, 25, 26, 27, 28, 29, 30, 31, 32, 33};
                trCycleAction("##tc_wep", "Dar arma (Enter / Clique)", g_weaponIdx, kWepLbl,
                              static_cast<int>(std::size(kWepLbl)),
                              [&](int i) { tr.give_weapon(kWepId[i], 500); }, false,
                              "DAR ARMA", "Escolhe qualquer arma do jogo e a entrega com 500 munições.");
                trAction("##ta_ars", "Arsenal completo", "APLICAR", [&] { tr.give_full_loadout(); },
                         "ARSENAL COMPLETO", "Concede o pacote completo de armas pesadas do GTA: Liberty City Stories.");
                trToggle("##tg_amo", "Munição infinita", tr.unlimited_ammo,
                         "MUNIÇÃO INFINITA", "Os disparos de Toni não gastam munição: o pente nunca esvazia e não há recarga. Inimigos não são afetados.");
                trToggle("##tg_nrl", "Sem recarga", tr.no_reload,
                         "SEM RECARGA", "Mantém o pente sempre cheio durante disparos contínuos.");
                break;
            }
            case 2: // VEÍCULOS
            {
                // Model names from DEFAULT.IDE, resolved in the game; ids are only the fallback.
                static const char *kVehLbl[] = {"Infernus", "Cheetah", "Banshee", "Stinger", "Kuruma", "Stallion",
                                                "Sentinel", "Táxi", "Viatura LCPD", "Tanque Rhino", "PCJ-600",
                                                "Freeway", "Sanchez", "Maverick"};
                static const char *kVehModel[] = {"infernus", "cheetah", "banshee", "stinger", "kuruma", "stallion",
                                                  "sentinel", "taxi", "police", "rhino", "pcj600",
                                                  "freeway", "sanchez", "maverick"};
                static constexpr int kVehId[] = {142, 146, 160, 133, 152, 167, 136, 151, 157, 162, 205, 207, 210, 214};
                static_assert(std::size(kVehModel) == std::size(kVehId));
                trCycleAction("##tc_veh", "Spawnar veículo (Enter / Clique)", g_vehicleIdx, kVehLbl,
                              static_cast<int>(std::size(kVehLbl)),
                              [&](int i) { tr.spawn_vehicle(kVehModel[i], kVehId[i]); }, false,
                              "SPAWNAR VEÍCULO", "Gera o veículo selecionado diretamente à frente do jogador.");
                trAction("##ta_rep", "Consertar veículo atual", "APLICAR", [&] { tr.repair_vehicle(); },
                         "CONSERTAR VEÍCULO", "Conserta toda a lataria e o motor do veículo.");
                trAction("##ta_flp", "Desvirar veículo", "APLICAR", [&] { tr.flip_vehicle_upright(); },
                         "DESVIRAR VEÍCULO", "Coloca um veículo capotado novamente sobre as 4 rodas.");
                trToggle("##tg_vinv", "Veículo invencível", tr.vehicle_invincible,
                         "VEÍCULO INVENCÍVEL", "Impede que o veículo atual sofra danos ou pegue fogo.");
                trAction("##ta_bst", "Turbo instantâneo", "APLICAR", [&] { tr.boost_vehicle(); },
                         "TURBO", "Aplica um impulso de velocidade para frente no veículo atual.");
                break;
            }
            case 3: // TELEPORTE
                trAction("##ta_sv", "Salvar posição atual", "SALVAR", [&] { tr.save_position(); },
                         "SALVAR POSIÇÃO", "Memoriza as coordenadas atuais de Toni para retornar depois.");
                trAction("##ta_rt", "Voltar para posição salva", tr.has_saved_position() ? "IR" : "VAZIO",
                         [&] { tr.return_to_saved_position(); },
                         "RETORNAR", "Teleporta de volta para a posição salva anteriormente.");
                for (size_t i = 0; i < lcs::game::LCSTrainer::landmarks().size(); ++i)
                {
                    const auto &lm = lcs::game::LCSTrainer::landmarks()[i];
                    const std::string lbl = std::string(lm.island) + "  •  " + lm.name;
                    const std::string id = "##tp_" + std::to_string(i);
                    trAction(id.c_str(), lbl.c_str(), "TELEPORTAR",
                             [&, lm] { tr.teleport_to(lm.x, lm.y, lm.z, lm.name); },
                             lm.name, "Teleporta Toni (ou seu veículo) diretamente para este ponto de Liberty City.");
                }
                break;

            case 4: // CÂMERA
                trToggle("##tg_fc", "Câmera Livre (F6)", tr.free_camera,
                         "CÂMERA LIVRE", "Solta a câmera do personagem para explorar Liberty City livremente.");
                trToggle("##tg_hud", "Ocultar HUD", tr.hide_hud,
                         "OCULTAR HUD", "Esconde radar, dinheiro, vida e armas para capturas limpas.");
                break;

            case 5: // MUNDO
            {
                static const char *kHours[24] = {
                    "00:00","01:00","02:00","03:00","04:00","05:00","06:00","07:00",
                    "08:00","09:00","10:00","11:00","12:00","13:00","14:00","15:00",
                    "16:00","17:00","18:00","19:00","20:00","21:00","22:00","23:00"};
                trCycleAction("##tc_hr", "Hora do dia", g_timeHour, kHours, 24,
                              [&](int h) { tr.set_time_of_day(h); }, true,
                              "HORA DO DIA", "Muda a hora do jogo na mesma hora.");
                trToggle("##tg_ft", "Congelar relógio", tr.freeze_time,
                         "CONGELAR RELÓGIO", "Trava o horário atual do dia para manter a iluminação desejada.");
                static const char *kWea[] = {"Ensolarado", "Nublado", "Chuva", "Neblina", "Sol Forte", "Tempestade"};
                trCycleAction("##tc_wea", "Clima", g_weatherIdx, kWea, 6,
                              [&](int w) { tr.set_weather(w); }, true,
                              "CLIMA", "Muda o clima na mesma hora.");
                static const char *kSpdLbl[] = {"0.25x", "0.50x", "0.75x", "1.00x (Normal)", "1.25x", "1.50x", "2.00x"};
                static constexpr float kSpdVal[] = {0.25f, 0.50f, 0.75f, 1.00f, 1.25f, 1.50f, 2.00f};
                int spdIdx = 3;
                for (int i = 0; i < 7; ++i)
                    if (std::fabs(tr.game_speed - kSpdVal[i]) < 0.1f) spdIdx = i;
                trCycleAction("##tc_spd", "Velocidade do jogo", spdIdx, kSpdLbl, 7,
                              [&](int i) { tr.set_game_speed(kSpdVal[i]); }, true,
                              "VELOCIDADE DO JOGO", "Deixa o jogo em câmera lenta ou acelerado.");
                break;
            }
            }

            childDl->ChannelsMerge();
            ImGui::Dummy(ImVec2(0.0f, 0.0f));
            g_trainerLastRows = rowIdx;
            if (g_trainerRow != prevRow)
                playMenuSfx(lcs::game::MenuSfx::Move);
            const float listScroll = ImGui::GetScrollY(), listMax = ImGui::GetScrollMaxY();
            ImGui::EndChild();
            drawListTrack(dl, L, "##trainer_track", divX, listTop, listH, listScroll, listMax, g_trainerDrag, fadeA);

            if (g_trainerLastRows > 0)
                drawCounter(dl, L, leftX, L.u(kListBottom + 24.0f), std::clamp(g_trainerRow + 1, 1, g_trainerLastRows), g_trainerLastRows, fadeA);

            ImGui::PushFont(fontCondensed(), L.uf(32.0f));
            dl->AddText(nullptr, 0.0f, ImVec2(descX, listTop), u32(kWhite, fadeA), upperUtf8(activeTitle.c_str()).c_str(), nullptr, descW);
            ImGui::PopFont();
            drawHeaderRule(dl, L, descX, descX + descW, listTop + L.rf(48.0f), fadeA);
            ImGui::PushFont(fontRegular(), L.uf(24.0f));
            dl->AddText(nullptr, 0.0f, ImVec2(descX, listTop + L.rf(72.0f)),
                        u32(kDim, fadeA), activeDesc.c_str(), nullptr, descW);
            ImGui::PopFont();

            float rx = L.sw - L.u(56.0f);
            const float fy = L.sh - L.u(43.0f);
            rx = drawFooterPrompt(dl, L, rx, fy, "VOLTAR", "ESC", &g_backRequested);
            drawFooterPrompt(dl, L, rx, fy, "APLICAR", "ENTER");
        }
    } // namespace

    void drawMainMenu()
    {
        using namespace palette;
        ImGuiIO &io = ImGui::GetIO();
        if (io.DisplaySize.x < 100.0f || io.DisplaySize.y < 100.0f)
            return;

        if (!g_open)
        {
            g_uiDt = std::clamp(io.DeltaTime, 0.001f, 0.05f);
            g_menuGlowTime += g_uiDt;
            g_tabFade = std::min(1.0f, g_tabFade + smoothStepFactor(12.0f));
            g_tabSlide *= (1.0f - smoothStepFactor(14.0f));
        }

        const Layout L = computeLayout(io);
        const bool mouseMoved = (io.MouseDelta.x != 0.0f || io.MouseDelta.y != 0.0f);
        g_mmAnimTime += std::clamp(io.DeltaTime, 0.0f, 0.1f);
        const float fadeIn = std::clamp(g_mmAnimTime / 0.35f, 0.0f, 1.0f);

        auto &trainer = lcs::game::LCSTrainer::instance();
        const auto slots = trainer.read_save_slots();
        const int recentSlot = trainer.get_recent_save_slot();
        bool anyValidSave = (recentSlot >= 0);
        if (!anyValidSave)
        {
            for (const auto &s : slots)
            {
                if (s.state == 0) { anyValidSave = true; break; }
            }
        }

        ImGui::SetNextWindowPos(ImVec2(0, 0), ImGuiCond_Always);
        ImGui::SetNextWindowSize(ImVec2(L.sw, L.sh), ImGuiCond_Always);
        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0, 0));
        ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 0.0f);
        ImGui::PushStyleColor(ImGuiCol_WindowBg, ImVec4(0, 0, 0, 0));

        const ImGuiWindowFlags flags = ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize |
                                       ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoCollapse |
                                       ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoBringToFrontOnFocus;
        if (ImGui::Begin("##LCSMainMenu", nullptr, flags))
        {
            ImDrawList *dl = ImGui::GetWindowDrawList();
            if (g_mmSubView == 1)
            {
                if (g_mmConfirmSlot >= 0)
                {
                    char qTitle[96];
                    if (g_mmConfirmSlot == 8)
                        std::snprintf(qTitle, sizeof(qTitle), "%s", ui::loc::tx("CARREGAR AUTOSAVE?"));
                    else
                        std::snprintf(qTitle, sizeof(qTitle), "%s %d?", ui::loc::tx("CARREGAR SLOT"), g_mmConfirmSlot + 1);
                    drawGta6ConfirmScreen(
                        dl, L, ui::assets::Character::Toshiko, qTitle,
                        "Todo o progresso atual não salvo em Liberty City será perdido.",
                        "CARREGAR", "CANCELAR",
                        [&]() {
                            playMenuSfx(lcs::game::MenuSfx::Confirm);
                            trainer.request_load_slot(g_mmConfirmSlot);
                            g_mmConfirmSlot = -1;
                            g_mmSubView = 0;
                        },
                        [&]() {
                            triggerViewTransition(-1.0f);
                            g_mmConfirmSlot = -1;
                        });
                }
                else
                {
                    drawGta6SlotScreen(
                        dl, L, mouseMoved, "JOGO /", "CARREGAR", nullptr, 9, slots, g_mmSlotSel, "CARREGAR",
                        [&](int idx) {
                            if (idx < static_cast<int>(slots.size()) && slots[idx].state == 0)
                            {
                                playMenuSfx(lcs::game::MenuSfx::Confirm);
                                triggerViewTransition(1.0f);
                                g_mmConfirmSlot = idx;
                                g_mmConfirmBtn = 0;
                            }
                            else
                            {
                                playMenuSfx(lcs::game::MenuSfx::Error);
                                trainer.push_notice(ui::loc::tx("Este slot está vazio ou corrompido."), 1);
                            }
                        },
                        [&]() {
                            triggerViewTransition(-1.0f);
                            g_mmSubView = 0;
                        });
                }
            }
            else if (g_mmSubView == 2 || g_mmSubView == 3)
            {
                const bool isQuitConfirm = (g_mmSubView == 3);
                drawGta6ConfirmScreen(
                    dl, L, isQuitConfirm ? ui::assets::Character::Vincenzo : ui::assets::Character::Toni,
                    isQuitConfirm ? "SAIR DO JOGO?" : "INICIAR NOVO JOGO?",
                    isQuitConfirm ? "Deseja encerrar GTA: Liberty City Stories e voltar ao Windows?"
                                  : "Seus progressos em slots existentes serão mantidos. Iniciar campanha do começo?",
                    isQuitConfirm ? "SAIR" : "NOVO JOGO", "CANCELAR",
                    [&]() {
                        playMenuSfx(lcs::game::MenuSfx::Confirm);
                        g_mmSubView = 0;
                        if (isQuitConfirm)
                            trainer.request_quit();
                        else
                            trainer.request_new_game();
                    },
                    [&]() {
                        playMenuSfx(lcs::game::MenuSfx::Back);
                        triggerViewTransition(-1.0f);
                        g_mmSubView = 0;
                    });
            }
            else
            {
                const float barH = std::clamp(L.sh * 0.105f, L.u(86.0f), L.u(122.0f));
                const float stageH = L.sh - barH;

                // Pure black full canvas
                dl->AddRectFilled(ImVec2(0, 0), ImVec2(L.sw, L.sh), IM_COL32(0, 0, 0, 255));

                // Subtle cursor parallax (-1..1)
                const float mx = std::clamp((io.MousePos.x - L.sw * 0.5f) / std::max(1.0f, L.sw * 0.5f), -1.0f, 1.0f);
                const float my = std::clamp((io.MousePos.y - L.sh * 0.5f) / std::max(1.0f, L.sh * 0.5f), -1.0f, 1.0f);

                dl->PushClipRect(ImVec2(0, 0), ImVec2(L.sw, stageH), true);

                // 1. LCS Comic Panels Background (cover fill + subtle ambient Ken Burns zoom)
                const auto &bgTex = ui::assets::mainMenuBgTexture();
                if (bgTex.valid())
                {
                    const float zoom = 1.095f + 0.015f * std::sin(g_mmAnimTime * 0.30f);
                    const float scale = std::max(L.sw / static_cast<float>(bgTex.w),
                                                 stageH / static_cast<float>(bgTex.h)) * zoom;
                    const float bw = static_cast<float>(bgTex.w) * scale;
                    const float bh = static_cast<float>(bgTex.h) * scale;
                    const float bx = (L.sw - bw) * 0.5f - mx * L.u(8.0f);
                    const float by = (stageH - bh) * 0.5f - my * L.u(4.0f);
                    const ImU32 bgCol = IM_COL32(255, 255, 255, static_cast<int>(255 * fadeIn));
                    dl->AddImage(bgTex.id, ImVec2(bx, by), ImVec2(bx + bw, by + bh), ImVec2(0, 0), ImVec2(1, 1), bgCol);
                }

                // Atmospheric top/bottom vignette for sharp foreground pop
                dl->AddRectFilledMultiColor(ImVec2(0, 0), ImVec2(L.sw, stageH),
                                            IM_COL32(0, 0, 0, 95), IM_COL32(0, 0, 0, 80),
                                            IM_COL32(0, 0, 0, 145), IM_COL32(0, 0, 0, 130));

                // 2. Toni Cipriani AK-47 Foreground Art (anchored on left, bottom torso cut flush onto black bar)
                const auto &toniTex = ui::assets::mainMenuToniTexture();
                if (toniTex.valid())
                {
                    const float tAspect = static_cast<float>(toniTex.w) / static_cast<float>(std::max(1, toniTex.h));
                    const float th = L.sh;
                    const float tw = th * tAspect;
                    const float tx = L.ox - L.u(12.0f) - mx * L.u(16.0f);
                    const float ty = L.u(10.0f) - my * L.u(6.0f);
                    const ImU32 toniCol = IM_COL32(255, 255, 255, static_cast<int>(255 * fadeIn));
                    dl->AddImage(toniTex.id, ImVec2(tx, ty), ImVec2(tx + tw, ty + th), ImVec2(0, 0), ImVec2(1, 1), toniCol);
                }

                // 3. Stacked Grand Theft Auto: Liberty City Stories Logo on right half
                const auto &logoTex = ui::assets::mainMenuLogoTexture();
                if (logoTex.valid())
                {
                    const float lAspect = static_cast<float>(logoTex.w) / static_cast<float>(std::max(1, logoTex.h));
                    const ImU32 logoCol = IM_COL32(255, 255, 255, static_cast<int>(255 * fadeIn));
                    if (lAspect > 1.5f)
                    {
                        // Full 16:9 transparent plate aligned flush with Toni Cipriani's foreground stage
                        const float lh = stageH;
                        const float lw = lh * lAspect;
                        const float lx = L.ox - mx * L.u(10.0f);
                        const float ly = -my * L.u(4.0f);
                        dl->AddImage(logoTex.id, ImVec2(lx, ly), ImVec2(lx + lw, ly + lh), ImVec2(0, 0), ImVec2(1, 1), logoCol);
                    }
                    else
                    {
                        const float lw = L.contentW * 0.72f;
                        const float lh = lw / lAspect;
                        const float lcx = L.ox + L.contentW * 0.71f - mx * L.u(10.0f);
                        const float lcy = stageH * 0.47f - my * L.u(4.0f);
                        dl->AddImage(logoTex.id,
                                     ImVec2(lcx - lw * 0.5f, lcy - lh * 0.5f),
                                     ImVec2(lcx + lw * 0.5f, lcy + lh * 0.5f),
                                     ImVec2(0, 0), ImVec2(1, 1), logoCol);
                    }
                }

                dl->PopClipRect();

                // Build GTA IV-inspired horizontal action list
                struct MainItem { const char *label; std::function<void()> action; };
                std::vector<MainItem> items;
                if (recentSlot >= 0)
                {
                    items.push_back({ui::loc::get(ui::loc::Text::ResumeGame), [&, recentSlot] {
                        playMenuSfx(lcs::game::MenuSfx::Confirm);
                        trainer.request_load_slot(recentSlot);
                    }});
                }
                items.push_back({ui::loc::get(ui::loc::Text::StartNewGame), [&] {
                    playMenuSfx(lcs::game::MenuSfx::Confirm);
                    if (anyValidSave)
                    {
                        triggerViewTransition(1.0f);
                        g_mmSubView = 2;
                        g_mmConfirmBtn = 0;
                    }
                    else
                    {
                        trainer.request_new_game();
                    }
                }});
                if (anyValidSave)
                {
                    items.push_back({ui::loc::get(ui::loc::Text::LoadGame), [&] {
                        playMenuSfx(lcs::game::MenuSfx::Confirm);
                        triggerViewTransition(1.0f);
                        trainer.request_refresh_save_slots();
                        g_mmSubView = 1;
                        g_mmSlotSel = std::max(0, recentSlot);
                        g_mmConfirmSlot = -1;
                        g_mmConfirmBtn = 0;
                    }});
                }
                items.push_back({ui::loc::get(ui::loc::Text::Options), [] {
                    openGlobalMenu(GlobalTab::Configuracoes);
                }});
                items.push_back({ui::loc::tx("Mods"), [] {
                    openGlobalMenu(GlobalTab::Mods);
                }});
                items.push_back({ui::loc::get(ui::loc::Text::QuitGame), [&] {
                    playMenuSfx(lcs::game::MenuSfx::Confirm);
                    triggerViewTransition(1.0f);
                    g_mmSubView = 3;
                    g_mmConfirmBtn = 0;
                }});

                const int nItems = static_cast<int>(items.size());
                g_mmSel = std::clamp(g_mmSel, 0, std::max(0, nItems - 1));
                const int prevMmSel = g_mmSel;

                // 4. Bottom Solid Black GTA IV Strip
                dl->AddRectFilled(ImVec2(0, stageH), ImVec2(L.sw, L.sh), IM_COL32(0, 0, 0, 255));
                dl->AddLine(ImVec2(0, stageH), ImVec2(L.sw, stageH), IM_COL32(255, 255, 255, 22), 1.0f);

                if (ImGui::IsKeyPressed(ImGuiKey_LeftArrow, false) || ImGui::IsKeyPressed(ImGuiKey_A, false) ||
                    ImGui::IsKeyPressed(ImGuiKey_Q, false))
                    g_mmSel = (g_mmSel - 1 + nItems) % nItems;
                if (ImGui::IsKeyPressed(ImGuiKey_RightArrow, false) || ImGui::IsKeyPressed(ImGuiKey_D, false) ||
                    ImGui::IsKeyPressed(ImGuiKey_E, false))
                    g_mmSel = (g_mmSel + 1) % nItems;
                if (ImGui::IsKeyPressed(ImGuiKey_Enter, false) || ImGui::IsKeyPressed(ImGuiKey_KeypadEnter, false) ||
                    ImGui::IsKeyPressed(ImGuiKey_Space, false))
                {
                    items[g_mmSel].action();
                }
                else if (!g_justClosedToMain && !g_bindCapture && (ImGui::IsKeyPressed(ImGuiKey_Escape, false) || ImGui::IsKeyPressed(ImGuiKey_Backspace, false)))
                {
                    playMenuSfx(lcs::game::MenuSfx::Back);
                    triggerViewTransition(1.0f);
                    g_mmSubView = 3;
                    g_mmConfirmBtn = 0;
                }
                g_justClosedToMain = false;

                const float itemCy = stageH + barH * 0.48f;
                float itemX = L.ux(68.0f);
                const float gap = L.u(34.0f);
                float mmFont = L.uf(27.0f);
                {
                    const float maxItemsW = std::max(300.0f, L.sw - itemX - L.u(360.0f));
                    ImGui::PushFont(fontSemibold(), mmFont);
                    float sumW = 0.0f;
                    for (int i = 0; i < nItems; ++i)
                        sumW += ImGui::CalcTextSize(items[i].label).x + gap;
                    ImGui::PopFont();
                    if (sumW > maxItemsW)
                        mmFont *= (maxItemsW / sumW);
                }

                float targetMmX = itemX;
                float targetMmW = L.u(80.0f);
                ImGui::PushFont(fontSemibold(), mmFont);
                for (int i = 0; i < nItems; ++i)
                {
                    const ImVec2 ts = ImGui::CalcTextSize(items[i].label);
                    const ImVec2 hit0(itemX - L.u(8.0f), stageH);
                    const ImVec2 hit1(itemX + ts.x + L.u(8.0f), L.sh);

                    ImGui::SetCursorScreenPos(hit0);
                    if (ImGui::InvisibleButton((std::string("##mm_") + std::to_string(i)).c_str(),
                                               ImVec2(hit1.x - hit0.x, hit1.y - hit0.y)))
                    {
                        g_mmSel = i;
                        items[i].action();
                    }
                    if (ImGui::IsItemHovered() && mouseMoved)
                        g_mmSel = i;

                    const bool active = (i == g_mmSel);
                    const bool hov = ImGui::IsItemHovered();
                    const ImU32 col = active ? u32(kCrimson) : (hov ? u32(kWhite) : IM_COL32(142, 145, 152, 255));
                    dl->AddText(ImVec2(itemX, itemCy - ts.y * 0.5f), col, items[i].label);
                    if (active)
                    {
                        targetMmX = itemX;
                        targetMmW = ts.x;
                    }
                    itemX += ts.x + gap;
                }
                ImGui::PopFont();

                if (g_mmSel != prevMmSel)
                    playMenuSfx(lcs::game::MenuSfx::Move);

                glideFloat(g_mmBarX, targetMmX, 24.0f);
                glideFloat(g_mmBarW, targetMmW, 24.0f);
                const float pulseA = 0.78f + 0.22f * std::sin(g_menuGlowTime * 4.2f);
                dl->AddRectFilled(ImVec2(g_mmBarX, L.sh - L.u(4.5f)),
                                  ImVec2(g_mmBarX + g_mmBarW, L.sh),
                                  u32(kCrimson, pulseA));

                // Active "Continuar" save subtitle & right-aligned dynamic input prompts inside the bottom bar
                if (recentSlot >= 0 && g_mmSel == 0 && recentSlot < static_cast<int>(slots.size()) && slots[recentSlot].state == 0)
                {
                    const auto &rs = slots[recentSlot];
                    std::string info = rs.name.empty() ? "AutoSave" : rs.name;
                    if (!rs.date.empty()) info += "  •  " + rs.date;
                    ImGui::PushFont(fontRegular(), L.uf(16.5f));
                    const ImVec2 isz = ImGui::CalcTextSize(info.c_str());
                    dl->AddText(ImVec2(L.sw - L.u(56.0f) - isz.x, stageH - isz.y - L.u(14.0f)),
                                IM_COL32(220, 222, 228, 220), info.c_str());
                    ImGui::PopFont();
                }

                float rx = L.sw - L.u(56.0f);
                rx = drawFooterPrompt(dl, L, rx, itemCy, "SAIR", "ESC");
                drawFooterPrompt(dl, L, rx, itemCy, "SELECIONAR", "ENTER");
            }
        }
        ImGui::End();
        ImGui::PopStyleColor(1);
        ImGui::PopStyleVar(2);
    }

    void openGlobalMenu(GlobalTab tab)
    {
        const bool wasOpen = g_open;
        g_open = true;
        if (!wasOpen) g_blurAmount = 0.0f;
        g_justOpened = true;
        const bool inGameplay = lcs::game::LCSTrainer::instance().is_in_gameplay();
        if (!inGameplay && tab != GlobalTab::Configuracoes && tab != GlobalTab::Mods)
            tab = GlobalTab::Configuracoes;
        g_tab = tab;
        g_jogoSubView = 0;
        g_jogoSlotSel = 0;
        g_jogoConfirmSlot = -1;
        g_cfgRow = 0;
        g_trainerRow = 0;
        g_mapInit = false;
        triggerViewTransition(1.0f);
        lcs::game::LCSTrainer::instance().set_user_pause(inGameplay);  // before the menu's sound: it holds what plays now
        if (!wasOpen)
            playMenuSfx(lcs::game::MenuSfx::Confirm);
    }

    void debugShowConfigSubTab(int sub_tab, int row)
    {
        g_tab = GlobalTab::Configuracoes;
        g_cfgSubTab = std::clamp(sub_tab, 0, 7);
        g_cfgRow = std::max(0, row);
        g_cfgReveal = 3;
    }

    void debugShowJogoSubView(int sub_view)
    {
        g_tab = GlobalTab::Jogo;
        g_jogoSubView = std::clamp(sub_view, 0, 5);
        g_jogoSlotSel = 0;
        g_jogoConfirmSlot = -1;
    }

    void debugShowMainMenuSubView(int sub_view, int confirm_slot)
    {
        g_mmSubView = std::clamp(sub_view, 0, 3);
        g_mmConfirmSlot = confirm_slot;
        g_mmSlotSel = 0;
    }

    int debugMainMenuSubView()
    {
        return g_mmSubView;
    }

    int debugMainMenuConfirmSlot()
    {
        return g_mmConfirmSlot;
    }

    std::string keyDisplayName(int vk)
    {
        return vkDisplayName(vk);
    }

    void closeGlobalMenu()
    {
        const bool wasOpen = g_open;
        g_open = false;
        g_bindCapture = nullptr;
        g_justClosedToMain = true;
        g_jogoSubView = 0;
        g_jogoConfirmSlot = -1;
        if (g_saveZone)
        {
            g_saveZone = false;
            if (auto cb = std::exchange(g_saveZoneOnClose, nullptr)) cb();
        }
        if (wasOpen)
            playMenuSfx(lcs::game::MenuSfx::Back);
        if (lcs::game::LCSTrainer::instance().is_in_gameplay())
            lcs::game::LCSTrainer::instance().set_user_pause(false);
        else
            g_mmAnimTime = std::max(g_mmAnimTime, 0.35f);
    }

    void openSaveZoneMenu(void (*on_close)())
    {
        openGlobalMenu(GlobalTab::Jogo);
        lcs::game::LCSTrainer::instance().request_refresh_save_slots();
        g_jogoSubView = 1;
        g_jogoSlotSel = 0;
        g_jogoConfirmSlot = -1;
        g_jogoConfirmBtn = 0;
        g_saveZone = true;
        g_saveZoneOnClose = on_close;
    }

    bool saveZoneMenuOpen() { return g_open && g_saveZone; }

    void toggleGlobalMenu(GlobalTab tab)
    {
        if (g_open && g_tab == tab)
            closeGlobalMenu();
        else
            openGlobalMenu(tab);
    }

    bool globalMenuOpen() { return g_open; }
    float globalMenuBackdropBlur() { return g_open ? std::clamp(g_blurAmount, 0.0f, 1.0f) : 0.0f; }
    bool globalMenuBlocksInput() { return g_open; }
    GlobalTab globalMenuActiveTab() { return g_tab; }

    void drawGlobalMenu()
    {
        if (!g_open)
            return;

        ImGuiIO &io = ImGui::GetIO();
        if (io.DisplaySize.x < 100.0f || io.DisplaySize.y < 100.0f)
            return;

        g_uiDt = std::clamp(io.DeltaTime, 0.001f, 0.05f);
        {
            const bool wantsBlur = g_tab == GlobalTab::Jogo && (g_jogoSubView == 0 || g_jogoSubView == 4);
            g_blurAmount += ((wantsBlur ? 1.0f : 0.0f) - g_blurAmount) * smoothStepFactor(9.0f);
        }
        g_menuGlowTime += g_uiDt;
        g_tabFade = std::min(1.0f, g_tabFade + smoothStepFactor(12.0f));
        g_tabSlide *= (1.0f - smoothStepFactor(14.0f));

        const bool inGameplay = lcs::game::LCSTrainer::instance().is_in_gameplay();
        if (!inGameplay && g_tab != GlobalTab::Configuracoes && g_tab != GlobalTab::Mods)
            g_tab = GlobalTab::Configuracoes;

        // Ignore Escape/Backspace on the opening frame so stale keys never close the menu instantly
        const bool backClicked = std::exchange(g_backRequested, false);
        if (!g_justOpened && !g_bindCapture &&
            (backClicked || ImGui::IsKeyPressed(ImGuiKey_Escape, false) || ImGui::IsKeyPressed(ImGuiKey_Backspace, false)))
        {
            if (!inGameplay)
            {
                closeGlobalMenu();
                return;
            }
            // Back: a confirmation to its list, save / load / new game to the JOGO panel, the panel and every
            // other screen to the hub, the hub closes the menu (the save pickup's menu closes from SALVAR).
            if (g_tab == GlobalTab::Jogo)
            {
                int to = -1;
                if (g_jogoConfirmSlot >= 0)
                    g_jogoConfirmSlot = -1;
                else if (g_jogoSubView == 1 || g_jogoSubView == 2 || g_jogoSubView == 3)
                    to = g_saveZone ? -2 : 4;
                else if (g_jogoSubView == 4 || g_jogoSubView == 5)
                    to = 0;
                else
                    to = -2;
                if (to == -2)
                {
                    closeGlobalMenu();
                    return;
                }
                if (to >= 0)
                    g_jogoSubView = to;
                playMenuSfx(lcs::game::MenuSfx::Back);
                triggerViewTransition(-1.0f);
                return;
            }
            g_tab = GlobalTab::Jogo;
            g_jogoSubView = 0;
            playMenuSfx(lcs::game::MenuSfx::Back);
            triggerViewTransition(-1.0f);
            return;
        }
        g_justOpened = false;

        // Q / E (LB / RB) step through MAPA / REGISTRO / PROGRESSO, as in GTA VI; in CONFIGURAÇÕES they
        // step through its sub-tabs (drawTabConfiguracoes).
        if (!g_bindCapture && inGameplay && isMapGroup(g_tab))
        {
            static constexpr GlobalTab kGroup[3] = {GlobalTab::Mapa, GlobalTab::Registro, GlobalTab::Progresso};
            int i = g_tab == GlobalTab::Mapa ? 0 : (g_tab == GlobalTab::Registro ? 1 : 2);
            const int step = ImGui::IsKeyPressed(ImGuiKey_Q, false) ? -1 : (ImGui::IsKeyPressed(ImGuiKey_E, false) ? 1 : 0);
            if (step != 0)
            {
                i = (i + step + 3) % 3;
                g_tab = kGroup[i];
                triggerViewTransition(static_cast<float>(step));
                playMenuSfx(lcs::game::MenuSfx::Move);
            }
        }

        const Layout L = computeLayout(io);
        const bool mouseMoved = (io.MouseDelta.x != 0.0f || io.MouseDelta.y != 0.0f);

        ImGui::SetNextWindowPos(ImVec2(0, 0), ImGuiCond_Always);
        ImGui::SetNextWindowSize(ImVec2(L.sw, L.sh), ImGuiCond_Always);
        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0, 0));
        ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 0.0f);
        ImGui::PushStyleColor(ImGuiCol_WindowBg, ImVec4(0, 0, 0, 0));

        const ImGuiWindowFlags flags = ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize |
                                       ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoCollapse |
                                       ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoBringToFrontOnFocus;
        if (ImGui::Begin("##LCSGlobalMenu", nullptr, flags))
        {
            ImDrawList *dl = ImGui::GetWindowDrawList();
            switch (g_tab)
            {
            case GlobalTab::Jogo:          drawTabJogo(dl, L, mouseMoved); break;
            case GlobalTab::Mapa:          drawTabMapa(dl, L); break;
            case GlobalTab::Registro:      drawTabRegistro(dl, L, mouseMoved); break;
            case GlobalTab::Progresso:     drawTabProgresso(dl, L); break;
            case GlobalTab::Configuracoes: drawTabConfiguracoes(dl, L, mouseMoved); break;
            case GlobalTab::Mods:          drawTabMods(dl, L, mouseMoved); break;
            case GlobalTab::Trainer:       drawTabTrainer(dl, L, mouseMoved); break;
            default: break;
            }

            // MAPA / REGISTRO / PROGRESSO share GTA VI's tab bar; the other screens have their own titles.
            if (isMapGroup(g_tab))
            {
                drawGlobalTopBar(dl, L);
                // On MAPA, draw the real in-game clock ON TOP of the top bar (top-left, crisp white)
                if (g_tab == GlobalTab::Mapa)
                {
                    const auto snap = lcs::game::LCSTrainer::instance().read_snapshot();
                    char clkBuf[32];
                    std::snprintf(clkBuf, sizeof(clkBuf), "%02d:%02d", snap.clock_hour, snap.clock_minute);
                    ImGui::PushFont(fontRegular(), L.uf(26.0f));
                    dl->AddText(ImVec2(L.u(36.0f), L.rf(46.0f) - ImGui::GetFontSize() * 0.5f), palette::u32(palette::kWhite), clkBuf);
                    ImGui::PopFont();
                }
            }
        }
        ImGui::End();
        ImGui::PopStyleColor(1);
        ImGui::PopStyleVar(2);
    }

    void drawNotices()
    {
        using namespace palette;
        const auto &notices = lcs::game::LCSTrainer::instance().notices();
        if (notices.empty())
            return;

        ImGuiIO &io = ImGui::GetIO();
        ImDrawList *dl = ImGui::GetForegroundDrawList();
        const float s = std::clamp(io.DisplaySize.y / 900.0f, 0.85f, 2.0f);
        const float fs = std::clamp(static_cast<float>(lcs::settings::get().ui_font_scale) / 100.0f, 0.90f, 1.40f);
        const float sw = io.DisplaySize.x;
        const float sh = io.DisplaySize.y;
        float y = sh - 92.0f * s;

        ImGui::PushFont(fontSemibold(), 17.0f * s * fs);
        for (int i = static_cast<int>(notices.size()) - 1; i >= 0; --i)
        {
            const std::string &txt = notices[i].text;
            const ImVec2 ts = ImGui::CalcTextSize(txt.c_str());
            const float bw = ts.x + 34.0f * s;
            const float bh = std::max(36.0f * s, ts.y + 14.0f * s);
            const ImVec2 p0(sw - bw - 28.0f * s, y - bh);
            const ImVec2 p1(sw - 28.0f * s, y);
            drawTextPanel(dl, p0, p1, 1.0f);
            dl->AddText(ImVec2(p0.x + 17.0f * s, p0.y + (bh - ts.y) * 0.5f), u32(kWhite), txt.c_str());
            y -= (bh + 8.0f * s);
        }
        ImGui::PopFont();
    }
}
