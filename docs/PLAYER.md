GTA: LIBERTY CITY STORIES ON PC: HOW TO INSTALL

This is a port made by fans. It brings nothing of the game: you hand over your own copies of the Android and
iPad versions, and the launcher puts the game together on your computer.


WHAT YOU NEED

- Windows 10 or 11, 64-bit.
- A 64-bit processor with SSE4.
- A graphics card with Direct3D 12 or Vulkan 1.3, and an up-to-date driver.
- 8 GB of memory.
- About 6 GB free on the game's drive, and 8 GB more on the Windows drive if Microsoft's compiler isn't
  installed yet.
- Internet the first time, to download the compiler and the FSR library.
- The game's Android file, version 2.4.379, 64-bit (arm64-v8a): .apk, .apks, .apkm or .xapk.
- The game's .ipa file for iOS, version 1.14 (build 1.21, minimum iOS 8.0), complete and unmodified: about 2 GB.
  It is one app for iPhone and iPad.

Python is included. The C++ compiler isn't: it is free, but Microsoft is who distributes it. The launcher
downloads the official installer and opens it with the right options; Windows asks for your permission.


STEP BY STEP

1. Extract the whole .zip to a folder of yours, such as Documents or Games. Don't use "Program Files", and don't
   open the launcher from inside the .zip. (With the single .exe, just open it: it extracts itself next to it.)
2. Open LCSLauncher.exe.
3. YOUR COPIES OF THE GAME: drop the Android file and the .ipa on the window, or click "Choose".
4. BUILD TOOLS: if the compiler is missing, click "Install build tools".
5. BUILD THE GAME: click "Build the game". Only the first time is slow; later, only what changes is redone.
6. Play.


ON LINUX

Download the .AppImage, allow it to run (the file's properties, or chmod +x) and open it. It needs a system from 2024 or
newer (glibc 2.39), Python 3 and a graphics card with Vulkan 1.3; steps 3 to 6 are the same. The compiler comes from your
distribution's packages: the launcher installs them with your password. The game is put together in
~/.local/share/LCSRecomp/install. To see the game's videos, have ffmpeg installed.


IF WINDOWS SAYS "WINDOWS PROTECTED YOUR PC"

The launcher has no paid digital signature, so SmartScreen warns about it. Check that the file came from the
official page (its SHA-256 is next to the download), then use "More info" and "Run anyway". Don't turn your
antivirus off.


IN THE GAME

- Esc opens the menu: video, graphics, controls and sound.
- Mods: make a folder for each one inside "modloader" (see modloader/README.md).
- Your saves are in gtalcs/userdata. The launcher backs them up when you ask ("Backup now").
- To move the game, move the whole folder.


WHAT WE KNOW

- Keep copies of your saves: nobody has played the story from start to finish on this version yet.
- The Windows version was tested on Linux, through Proton, and not on a Windows PC yet.
- FSR 3.1 and 4.1 (Graphics menu) use a library from AMD that is downloaded while the game is being built. With no
  internet at that point the rest works and the option shows as unavailable. FSR 4.1 only exists on some AMD cards.
- Other versions of the game don't work: the port was made for 2.4.379 on Android and 1.14 on iOS.
- The first time you play, the game may stutter a little while it prepares the effects for your graphics card.


IF SOMETHING GOES WRONG

The launcher has a problem report: it gathers the logs and the state of the computer in one file, without the
game's files and without your saves. Read it before you send it, and attach it at
https://github.com/willzmkv/gta-lcs-recomp/issues


CREDITS

- Portuguese game text: "Tradução Definitiva GTA LCS Android", made by the community.
- Button icons: Kenney (www.kenney.nl), CC0.
- Libraries used: THIRD_PARTY_LICENSES.txt.


This project is not connected to Rockstar Games or Take-Two. Buy the game.
