#pragma once

#include <filesystem>

namespace sound
{
    enum class Sfx
    {
        Nav,   // moving between options: Liberty City Stories' menu move sound
        Back,  // going back: its back sound
        Play,  // playing and confirming: its confirm sound
    };

    // the game's own menu sounds from the player's iPad copy (assets/ipad/AUDIO), soft stand-ins until it is set up
    void init(const std::filesystem::path &assetsDir);
    void play(Sfx sfx);
    void shutdown();
}
