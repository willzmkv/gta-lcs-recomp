# Product

<!-- impeccable:product-schema 1 -->

## Platform

desktop: a native Windows (D3D11) and Linux (Vulkan) launcher, LCSLauncher, with its own renderer and UI kit (`launcher/`); and the game's in-game menus, drawn with Dear ImGui over the game frame (`src/ui/`). Not a web product.

## Users

Players who download the release from GitHub and own legal copies of GTA: Liberty City Stories for Android (`base.apk` / `libGame.so` / `data_main.wad` / `data_music.wad`) and iPad (`GTALcs.ipa`). They are not developers: the launcher has to take them from "downloaded the release" to playing without a terminal, and to explain itself.

## Product Purpose

gta-lcs-recomp runs the unmodified Android `libGame.so` in an ARM64 JIT on PC, with the iPad's Retina assets, PS2 effects, an HD world, free aim, subtitles and its own menus. The launcher is the front door: first-run setup (the player points at their game files, the port is compiled on their machine), then playing, mods, controls, settings and about.

Success: a player with the two game copies gets from the download to the game on their own, and comes back to the launcher to play, change settings and manage mods.

## Positioning

A native PC version of Liberty City Stories built from the player's own Android and iPad copies, compiled on their machine. Nothing of the game ships with the release.

## Operating Context

- First run: choose the game files (Android + iPad), check them, compile the port (`tools/build.py`, Python and a C++ toolchain), then play.
- Later runs: Play, Mods (modloader folder priorities), Controls (keyboard / mouse and controllers), Settings (display, graphics, world, population, audio and game; written to `lcs.ini`), About.
- The launcher keeps a library sidebar ("Meus jogos") meant to hold more than one game: the plan is to bring Vice City Stories (gta-vcs-recomp) and Liberty City Stories together in one launcher.
- Languages: Brazilian Portuguese and English (PT-BR / ENGLISH switch).
- Test and documentation captures: `LCSLauncher.exe --screenshot F.png --screen S` renders offscreen without a window.

## Capabilities and Constraints

- Never commit game assets or binaries: art, sounds and logos of Liberty City Stories are read at runtime from the player's own files (`assets/ipad/...`, `gtalcs/gamefiles/...`). Before setup has found them, the launcher has to look and sound right without them.
- The original menu sounds are in the iPad SFX bank: `assets/ipad/AUDIO/NonPedBankLUT.dat` (16-byte entries: offset, size, sample rate, loop start) and `NonPedBank.RAW` (16-bit PCM). The frontend sounds the game plays (cAudioManager::ProcessFrontEnd) are samples 5522 (navigate, 0xC3), 5518 (confirm, 0xC4) and 5515 (back, 0xC5), 25 kHz.
- Dependencies only in `third_party/`; tools in `tools/` use the Python standard library.
- The release builds the port on the player's PC, so the build flow (folder, game files, build tools, game) is part of the product, not a developer tool.

## Brand Commitments

- The port and its launcher belong to Liberty City Stories: the current launcher still carries Vice City Stories art, logo and icon (copied from gta-vcs-recomp), which is wrong.
- The author's signature "W.mkv" (`launcher/assets/minha_logo.png`) stays.
- The in-game menus were redesigned in the project's own GTA VI style in Liberty City Stories' colours; the launcher is to share that identity.

## Evidence on Hand

- At runtime, from the player's files: the LCS logo, the iPad menu art (`Sub_menu_background.png`, `menu_sub_N`, loading screens), the main menu's Toni (`launcher/assets/mainmenu/toni_main.png`, made from the player's files), character cut-outs from the user's upscaled official artworks (`launcher/assets/characters/`, gitignored).
- No screenshots, quotes, download counts or press for the project exist; none may be invented.

## Product Principles

1. From download to playing without a terminal: every step says what it needs and why.
2. The player's own copies are the source of everything Liberty City Stories; the release ships only code.
3. One identity with the game: the launcher and the in-game menus speak the same language.
4. Honest status: numbers and states shown are measured or read, never decorative.
