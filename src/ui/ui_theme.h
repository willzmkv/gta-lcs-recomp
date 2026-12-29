// Shared visual theme of the pause menu: GTA VI's layout in GTA: Liberty City Stories' colours.
#pragma once

#include "imgui.h"

#include <cstdint>
#include <string>

namespace ui
{
    namespace palette
    {
        // GTA VI's pause menu layout in Liberty City Stories' colours: a dusk over Liberty City in the
        // game's crimson. The screens sit on a diagonal gradient (dark wine bottom-left, warm crimson
        // glow top-right) with the city's skyline as a darker silhouette along the bottom.
        constexpr uint32_t kBgDeep = 0x1B0B10u;      // gradient, bottom-left
        constexpr uint32_t kBgMid = 0x3C1520u;       // gradient, top-left / bottom-right
        constexpr uint32_t kBgWarm = 0x7E2A34u;      // gradient, top-right glow
        constexpr uint32_t kSkyline = 0x13070Au;     // skyline silhouette (alpha ~0.6)
        constexpr uint32_t kHubPanel = 0x150B10u;    // hub panel over the blurred game
        constexpr uint32_t kBgTopLeft = kBgDeep;     // older names, same world
        constexpr uint32_t kBgBotRight = kBgWarm;
        constexpr uint32_t kTopBarBg = 0x12080Cu;    // tab bar, cards
        constexpr uint32_t kPanelGlass = kHubPanel;
        constexpr uint32_t kSilhouette = kSkyline;

        constexpr uint32_t kSelectBar = 0xFFFFFFu;   // selection: white fading to the backdrop
        constexpr uint32_t kSelectText = 0x1A0C11u;  // ink on the selection
        constexpr uint32_t kSelectDim = 0x4A2F37u;   // secondary ink on the selection (counters)
        constexpr uint32_t kSelectTrack = 0x8A6A72u; // toggle / slider track on the selection
        constexpr uint32_t kCrimson = 0xE5251Eu;     // LCS crimson: active tab, toggles, sliders, rules
        constexpr uint32_t kCrimsonHi = 0xFF4B3Eu;   // hover / emphasis
        constexpr uint32_t kCrimsonDark = 0x9E110Cu;

        constexpr uint32_t kWhite = 0xFFFFFFu;
        constexpr uint32_t kDim = 0xEDDADDu;         // secondary text, tinted from the backdrop
        constexpr uint32_t kMuted = 0xCDB0B6u;       // tertiary text, counters' totals
        constexpr uint32_t kHairline = 0xFFFFFFu;    // dividers (alpha 0.12..0.18)

        constexpr uint32_t kPillOff = 0x4A2A32u;     // toggle track, off
        constexpr uint32_t kStateOn = 0x2ECC71u;
        constexpr uint32_t kAmber = 0xF5B342u;

        // Legacy aliases for shared helpers (FPS counter, notices)
        constexpr uint32_t kHeaderBg = kTopBarBg;
        constexpr uint32_t kPink = kCrimson;
        constexpr uint32_t kTealDark = kWhite;

        inline ImVec4 rgba(uint32_t hex, float a = 1.0f)
        {
            return ImVec4(((hex >> 16) & 0xFFu) / 255.0f, ((hex >> 8) & 0xFFu) / 255.0f, (hex & 0xFFu) / 255.0f, a);
        }

        inline ImU32 u32(uint32_t hex, float a = 1.0f)
        {
            const int alpha = a <= 0.0f ? 0 : (a >= 1.0f ? 255 : static_cast<int>(a * 255.0f + 0.5f));
            return IM_COL32((hex >> 16) & 0xFFu, (hex >> 8) & 0xFFu, hex & 0xFFu, alpha);
        }
    }

    void initTheme();
    float uiScale();
    ImFont *fontRegular();
    ImFont *fontSemibold();
    ImFont *fontCondensed();
    ImFont *fontOswald();
    // Pricedown Bl.otf from fonts/ when present (nullptr otherwise): HD stand-in for the game's
    // Pricedown bitmap font.
    ImFont *fontPricedown();
    // The box behind the texts drawn over the game (help boxes, notices, the map's card, the FPS counter): plain
    // translucent black, as the game's own.
    void drawTextPanel(ImDrawList *dl, ImVec2 p0, ImVec2 p1, float alpha);
    // A band behind subtitles: solid from x0 to x1, faded out over `feather` on both sides.
    void drawSoftBand(ImDrawList *dl, ImVec2 p0, ImVec2 p1, float feather, float alpha);
    void drawChevron(ImDrawList *dl, ImVec2 center, bool rightDir, float scale, ImU32 col);
}
