// Unified GTA 6-style Global In-Game Menu for GTA: Liberty City Stories (PC)
// Unifies: JOGO (Hub), MAPA, REGISTRO, PROGRESSO, CONFIGURACOES, MODS, and TRAINER.
#pragma once

#include <string>

namespace ui
{
    enum class GlobalTab
    {
        Jogo = 0,
        Mapa,
        Registro,
        Progresso,
        Configuracoes,
        Mods,
        Trainer,
        Count
    };

    void openGlobalMenu(GlobalTab tab = GlobalTab::Jogo);
    void closeGlobalMenu();
    void toggleGlobalMenu(GlobalTab tab = GlobalTab::Jogo);
    bool globalMenuOpen();
    // The save pickup's menu: the global menu opened on SALVAR, where going back closes it. While it
    // is open the game's own save request stays raised (the pickup script waits for it); on close
    // `on_close` runs once (it clears that request).
    void openSaveZoneMenu(void (*on_close)());
    bool saveZoneMenuOpen();
    bool globalMenuBlocksInput();
    // Diagnostics (rig captures): select a Settings sub-tab and row directly.
    void debugShowConfigSubTab(int sub_tab, int row);
    // Diagnostics: show a JOGO sub-view (0 hub, 1 save, 2 load, 3 new game confirmation).
    void debugShowJogoSubView(int sub_view);
    // Diagnostics: inspect or set Main Menu sub-view (0 main, 1 load save, 2 new game confirm, 3 quit confirm).
    void debugShowMainMenuSubView(int sub_view, int confirm_slot = -1);
    int debugMainMenuSubView();
    int debugMainMenuConfirmSlot();
    // Display name of a Win32 virtual key / mouse button as the key rebinding rows show it.
    std::string keyDisplayName(int vk);
    GlobalTab globalMenuActiveTab();
    // 0..1: how much the game behind the menu is blurred (the hub and its JOGO panel show it, eased).
    float globalMenuBackdropBlur();

    void drawMainMenu();
    void drawGlobalMenu();
    void drawNotices();
}
