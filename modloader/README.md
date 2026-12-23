# Mod Loader for GTA: Liberty City Stories PC

This directory works like the Mod Loader in [willzmkv/gta-vcs-recomp](https://github.com/willzmkv/gta-vcs-recomp) and the traditional PC GTA mod loaders. The game's own files are never changed.

## How to use
1. Create a folder inside `modloader/` for your mod (e.g. `modloader/HD_Cars/` or `modloader/Realistic_Audio/`).
2. Place the modified files inside that folder, keeping the game's original folder paths:
   - `Textures_PVR/<folder>/<texture>.png` (world, vehicles, people)
   - `Textures_Shared/<folder>/<texture>.png` (menus and HUD)
   - `Data/WEAPON.DAT`
   - `AUDIO/<sound>.mp3`
   - `Models/<model>.dff`
3. Start the game: files from `modloader/` come before the game's.

## Textures
- `.png`, `.dds` (DXT1, DXT3, DXT5, BC4, BC7 or without compression) and the game's own `.pvr` (world, vehicles, people), up to 8192 pixels on each side.
- A texture can also be loose in the mod's folder (`modloader/HD_Cars/<texture>.png`): the name alone has to match the game's.
- The first use of a PNG or DDS texture converts it into `build/textures/`, so the first visit to each place loads more slowly. Copies of textures that you change or remove are deleted at the next start.
- A file that cannot be used is named in the log, with the reason.

## Priority
When more than one mod has the same file, the mod with the higher priority wins (1 to 100, 50 if nothing is set). Set it in the launcher, which keeps it in `modloader/modloader.ini`, or in a `priority.txt` inside the mod's folder with just the number. With equal priorities, the last folder in alphabetical order wins.

A mod can be switched off in the launcher, or by starting its folder's name with a dot.
