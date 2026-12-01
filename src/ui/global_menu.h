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
    // Display name of a Win32 virtual key / mouse button as the key rebinding rows show it.
    std::string keyDisplayName(int vk);
    GlobalTab globalMenuActiveTab();

    void drawMainMenu();
    void drawGlobalMenu();
    void drawNotices();
}
