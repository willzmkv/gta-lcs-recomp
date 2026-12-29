// Real game & launcher texture assets uploaded to D3D12 SRV heap for the Global Menu
// Uses authentic game/launcher PNGs (liberty_city_hd_map, menu_sub_1..4, menu_LCSLogo,
// radar sprites from touch_fe/hud, controller PNGs, and Kenney 1.5 input prompt PNGs).
#pragma once

#include "imgui.h"

#include <string>

namespace ui::assets
{
    struct RealTexture
    {
        ImTextureID id = 0;
        int w = 0;
        int h = 0;
        bool valid() const { return id != 0 && w > 0 && h > 0; }
    };

    const RealTexture &mapTexture();              // Real 2000x2000 HD Liberty City map
    const RealTexture &characterTexture(int idx); // 0..3 -> menu_sub_1..4.png
    const RealTexture &controllerTexture(int idx);// 0=xbox, 1=ps5, 2=ps2, 3=switch, 4=kb_mouse
    const RealTexture &logoTexture();             // menu_LCSLogo.png
    const RealTexture &mainMenuBgTexture();       // GTA IV-style LCS main menu background comic grid
    const RealTexture &mainMenuToniTexture();     // Toni Cipriani AK-47 transparent foreground art
    const RealTexture &mainMenuLogoTexture();     // GTA Liberty City Stories full title logo PNG
    const RealTexture &radarSprite(int spriteId); // Real 1-indexed CRadar::RadarSprites PNGs (touch_fe + hud)
    // Liberty City skyline from the iPad sub-menu background (menu/Sub_menu_background.png) as a
    // white mask: alpha 1 on the buildings, 0 on the sky; the top half holds the skyline.
    const RealTexture &skylineTexture();
    const RealTexture &loadingScreenTexture(int idx); // 0..3 -> menu/Loading_Screen_1..4.png (4:3 art)
    // The iPad menu's own glyphs (menu/menu_<name>.png) recoloured white, alpha kept.
    enum class MenuIcon { Save, Load, Settings, Stats, Brief, Quit, Cheats, Display, StartGame, Count };
    const RealTexture &menuIconTexture(MenuIcon icon);
    // A character cut out of an official LCS artwork (launcher/assets/characters/art_<name>.png, made
    // from the user's upscaled artworks), falling back to the iPad portraits (menu_sub_N.png). The
    // cut flags say which edges of the art the figure is cut along, so it can stand against that
    // edge of the screen. Loaded on first use.
    struct CharacterArt
    {
        RealTexture tex;
        bool cutLeft = false, cutRight = false, cutBottom = false;
    };
    enum class Character { Toni, Maria, Vincenzo, Toshiko, McRay, Casa, Mickey, Bouncer, Hopper, Count };
    const CharacterArt &characterArt(Character who);
    // The picture saved with a slot's save (thumbs/slot_<n>.bmp, lcs_save_thumbs.cpp), reloaded when
    // the file changes; invalid when there is none.
    const RealTexture &saveThumbTexture(int slot);
    // 0=Xbox, 1=PS5, 2=PS2, 3=Keyboard & Mouse, 4=Nintendo Switch -> Kenney PNG for token
    const RealTexture &inputPromptTexture(int platformPreset, const char *token);
    // The key / button a GXT ::TOKEN:: (or a plain key name) stands for on that platform, for the
    // current context (on foot / vehicle, pad layout) and keyboard bindings: a Kenney PNG name
    // ("H", "RMB", "LB", "D-PAD") or, for keys without one, the key's name.
    // Where the player does what the text asks: where they are now (menus included), in the game, or on foot.
    enum class PromptPlace { Current, Gameplay, OnFoot };
    std::string promptKeyForToken(int platformPreset, const char *token, PromptPlace place = PromptPlace::Current);
    // The prompt name of a Win32 virtual key (W, SHIFT, LMB...), usable as a "=NAME" token.
    std::string promptKeyForVk(int vk);
}
