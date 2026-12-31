<div align="center">

<img src="docs/assets/lcs-logo.png" alt="GTA Liberty City Stories: Franken'Liberty" width="320" />

### GTA Liberty City Stories — Native PC Port (Android 2.4.379 + iPad)

[![Latest Release](https://img.shields.io/github/v/release/willzmkv/gta-lcs-recomp?style=for-the-badge&color=d42a3f&labelColor=161014&logo=github)](https://github.com/willzmkv/gta-lcs-recomp/releases/latest)
[![Platform](https://img.shields.io/badge/Windows_10%2F11_%7C_Linux-8f1d2c?style=for-the-badge&labelColor=161014&logo=windows&logoColor=white)](https://github.com/willzmkv/gta-lcs-recomp/releases/latest)
[![Renderer](https://img.shields.io/badge/D3D12_%7C_Vulkan-b5483a?style=for-the-badge&labelColor=161014)](docs/ARQUITETURA.md)
[![License: GPL-3.0](https://img.shields.io/badge/License-GPL--3.0-f59e0b?style=for-the-badge&labelColor=161014)](LICENSE)
[![Support via LivePix](https://img.shields.io/badge/LivePix-Support_the_Project-32bcad?style=for-the-badge&labelColor=161014&logo=pix&logoColor=white)](https://livepix.gg/willzmkv)

<br />

<img src="docs/assets/lcs-banner.jpg" alt="Toni Cipriani in front of Liberty City" width="100%" />

<br />

[Download & Play](#-download-and-play) ·
[What the Port Adds](#-what-the-port-adds) ·
[Mods](#-mods--mod-loader) ·
[Core Features](#-core-features) ·
[Controls & Keys](#-controls-and-shortcuts) ·
[Troubleshooting](#-troubleshooting) ·
[Build from Source](#-building-from-source)

**[Como instalar, em português](docs/JOGADOR.md)** · **[How to install](docs/PLAYER.md)**

</div>

---

**LCS Recomp** is a fan-made PC port of **Grand Theft Auto: Liberty City Stories**. It runs the original 64-bit Android game code through an ARM64 → x86-64 recompiler (Dynarmic) and replaces everything around it with native PC code: a **Direct3D 12 / Vulkan** renderer, audio, input, streaming, menus and a launcher.

The logo says *Franken'Liberty* because the game is stitched together from three versions: the **Android** code, the **iPad** high-resolution art and interface, and the **PlayStation 2** colours and effects.

> [!IMPORTANT]
> **No game code or copyrighted game data is included in this repository or in the downloads.**
> You supply your own copies: the **Android** game, version **2.4.379** (arm64-v8a), and the iOS `.ipa`, version **1.14** (build 1.21). The launcher builds the port and puts the game together locally on your PC.

---

## 🚀 Download and Play

### Requirements
| Component | Requirement |
|---|---|
| **OS** | Windows 10 or 11 (64-bit), or a Linux distribution from 2024 or newer |
| **CPU** | Any 64-bit processor with **SSE4** |
| **RAM** | 8 GB or more |
| **GPU** | Direct3D 12 or **Vulkan 1.3**, with an up-to-date driver (Linux: Vulkan only) |
| **Storage** | About 6 GB for the game, plus 8 GB on the Windows drive if Microsoft's compiler isn't installed yet |
| **Game** | Android **2.4.379** arm64-v8a (`.apk`, `.apks`, `.apkm` or `.xapk`) **and** the iOS `.ipa`, version **1.14** (build **1.21**, `com.rockstargames.gtalcs`, minimum iOS 8.0). It is one app for iPhone and iPad |

### Quick Start
1. Download the port from [**Releases**](https://github.com/willzmkv/gta-lcs-recomp/releases/latest):
   - **Windows:** `LCS-Recomp-<version>.exe` (one file) or `LCS-Recomp-<version>-windows.zip`.
   - **Linux:** `LCS-Recomp-<version>-x86_64.AppImage` or `LCS-Recomp-<version>-linux.zip`.
2. Open the launcher and follow the steps:
   - **Your copies of the game**: drop the Android file and the `.ipa` on the window, or click *Choose*.
   - **Build tools**: installs the compiler if it is missing.
   - **Build the game**: only the first time is slow; later, only what changed is redone.
3. Press **Play**.

> [!TIP]
> Saves are in `gtalcs/userdata`. The launcher backs them up when you ask (**Backup now**).

> [!NOTE]
> The Windows version was tested on Linux through Proton, and not on a Windows PC yet.

---

## ✨ What the Port Adds

Almost every enhancement can be changed or turned off in the game's own menu (**F2**).

<table>
<tr>
<td width="50%" valign="top">

### 🏙️ HD World & Population
- **HD city up to about 500 m:** full-detail buildings where the original shows low-detail ones.
- **Sliders** for view distance, detail, fog, traffic and pedestrians.
- **Pedestrians by neighbourhood:** the crowd limit follows how busy each zone is at each hour.
- **Frame-rate target:** optionally trims distance and population to hold the FPS you choose.
- **Streaming memory** from 64 to 512 MB.

</td>
<td width="50%" valign="top">

### 🎨 Graphics
- **AMD FSR 3.1 and FSR 4.1**, from native AA to ultra performance, switched while you play.
- **MSAA up to 8×**, internal resolution up to **4×**, **16×** anisotropic filtering.
- **PlayStation 2 look:** time-of-day colours, light glow, colour filter, motion trails and speed blur, each one optional.
- **iPad look:** Retina textures and interface, dynamic shadows and colour grading.
- **Stochastic texturing** to hide repetition on the ground, and seams on roads and characters fixed.

</td>
</tr>
<tr>
<td width="50%" valign="top">

### 🎯 Combat
- **Free aim** with mouse or right stick, walking in every direction while you aim, and an arrow with the target's health.
- **Crouching:** walk, roll, aim and shoot while crouched.
- **Dismemberment** by blades, explosions and repeated shots to the same place.
- **Executions** from behind, with the *Ultra Violence* mod (you download it; see [Mods](#-mods--mod-loader)).
- **Bullets that reach what you see:** tyres burst, people in cars are hit through the glass, and helicopters can be shot down.

</td>
<td width="50%" valign="top">

### 🚗 Driving & Camera
- **Mouse and right-stick camera** on foot and in vehicles, which keeps out of walls.
- **Smooth transitions** in and out of aiming.
- **Camera mode is remembered**, on foot and in vehicles.
- **Quick left/right steering** registers every tap.
- **High-speed camera** with a wider view, and round wheels and hubcaps.
- **Free camera (F6)** for screenshots.

</td>
</tr>
<tr>
<td width="50%" valign="top">

### 🖥️ Menus, Subtitles & Prompts
- **One menu for everything:** settings, map, progress, mods and trainer.
- **Oswald subtitles** with size, outline, shadow, background and colour.
- **Button icons that follow your controller:** PlayStation, Xbox, Nintendo Switch or keyboard.
- **8 languages:** English, French, German, Italian, Spanish, Russian, Japanese and Brazilian Portuguese.

</td>
<td width="50%" valign="top">

### 🎮 Launcher
- Setup, build, updates, play, controls, mods and save backups in one window.
- **Performance estimate** for your PC as you change the settings.
- **Shader warm-up** to reduce the stutter of the first run.
- **Problem report** that gathers logs without your saves or any game file.

</td>
</tr>
</table>

---

## 📦 Mods & Mod Loader

Give each mod its own folder inside `modloader/`. The game's own files are never changed. Turn mods on and off, and set their priority, in the launcher ([modloader/README.md](modloader/README.md)).

- **Textures:** `.png`, `.dds` (DXT1/3/5, BC4, BC7 or uncompressed) and `.pvr`, up to 8192 pixels on each side. Matching the game's texture name is enough.
- **Models, sounds and data files:** keep the game's folder paths, such as `Models/`, `AUDIO/` and `Data/`.

### Executions (Ultra Violence)
Executions use the animations and sounds of the San Andreas mod *Ultra Violence*, which **does not come with the port**. In the launcher, open **Mods** and choose **Download**: the mod's page opens, and the launcher installs the file by itself once it reaches your Downloads folder. In the game, aim at someone unaware from behind and attack up close. The longer you aim first, the more violent it gets.

---

## 🎮 Core Features

- **High frame rates:** the game follows the FPS limit you choose, or runs uncapped, with V-Sync. The original 30 FPS pace is one option away.
- **Widescreen & ultrawide:** 16:9, 21:9, 4:3 or the window's own shape, and three HUD layouts (widescreen, centred 4:3, stretched).
- **Keyboard, mouse and controller together**, with every key remappable, PS2 or modern controller layouts, dead zones and vibration strength.
- **DualSense:** adaptive triggers, detailed vibration, light bar with police lights, and sound from the controller's speaker.
- **Audio:** separate volumes for music and effects; stereo, mono or swapped output; mute or pause in the background.
- **Weapon rate in vehicles:** the PS2 pace or the weapon's own.
- **Cutscenes** with or without black bars.

---

## 🔠 Controls and Shortcuts

| Key | Action |
|---|---|
| **Esc** | Game menu |
| **F2** | Settings (saved in `lcs.ini`) |
| **F3** | Performance and game-state panel |
| **F5** | Trainer: god mode, wanted level, money, weapons, vehicles, teleport, time and weather |
| **F6** | Free camera |
| **F11** or **Alt + Enter** | Full screen / window |
| **M** | Map |
| **V** | Camera mode |
| **C** *(L3 on a controller)* | Crouch on foot; look behind in a vehicle |

All other keys are listed, and can be changed, in **Settings → Controls**.

---

## 🔧 Troubleshooting

<details>
<summary><b>Click to expand common issues & fixes</b></summary>

<br />

| Symptom | Fix |
|---|---|
| The launcher refuses the Android file | Only version **2.4.379**, 64-bit (`arm64-v8a`), works. |
| The launcher refuses the `.ipa` | Use version **1.14** (build **1.21**), complete and unmodified, about 2 GB. The app is the same for iPhone and iPad. If it is still refused, report the exact message. |
| "Windows protected your PC" | The launcher has no paid signature. Check that the file came from this page (its SHA-256 is next to the download), then use *More info → Run anyway*. |
| FSR shows as unavailable | AMD's library is downloaded during the build: build again with internet. FSR 4.1 only exists on some AMD cards. |
| Executions show "mod not installed" | Install *Ultra Violence* from the launcher's **Mods** screen, then open the game again. |
| Stutter on the first run or when changing islands | Use the shader warm-up in the launcher. Some stutter when changing islands is a known issue. |
| No videos on Linux | Install `ffmpeg`. |

The launcher's **problem report** gathers the logs in one file. Read it before you send it, then open an issue in [**Issues**](https://github.com/willzmkv/gta-lcs-recomp/issues).

</details>

---

## 🔨 Building from Source

<details>
<summary><b>Click to expand build instructions & developer documents</b></summary>

<br />

Requires **Python 3**, **CMake** and a C++20 compiler (Visual Studio with C++ on Windows). Every library is in `third_party/` and is compiled by the build, which also downloads AMD's signed FSR library and checks its SHA-256.

```bash
git clone https://github.com/willzmkv/gta-lcs-recomp.git
cd gta-lcs-recomp
python tools/doctor.py             # environment and game files
python tools/build.py              # the game: Release + LTO
python tools/build.py --quick      # without LTO, for development
python tools/build.py --launcher   # the launcher
python tools/release.py            # player packages, without the built game or any game file
```

The game's files are never committed: Android goes to `gtalcs/gamefiles/` and the extracted iPad app to `assets/ipad/`. The launcher does this for you.

| Document (Portuguese) | Contents |
|---|---|
| [docs/HANDOFF.md](docs/HANDOFF.md) | **Agents and developers start here:** current state, open problems, next steps |
| [AGENTS.md](AGENTS.md) | Architecture rules and code standards |
| [docs/ARQUITETURA.md](docs/ARQUITETURA.md) | Boot, JIT, threads, hooks, rendering, file system, module map |
| [docs/HD_WORLD.md](docs/HD_WORLD.md) | HD cell streaming, distances, LOD, population |
| [docs/PERFORMANCE.md](docs/PERFORMANCE.md) | Measurements and causes of stutter |
| [docs/DIAGNOSTICO.md](docs/DIAGNOSTICO.md) | Diagnostic variables and test rigs |
| [docs/CONFIGURACAO.md](docs/CONFIGURACAO.md) | Every key of `lcs.ini` |

</details>

---

## ☕ Support the Project

This port is developed and maintained in free time. If it brought you good memories and you'd like to support future updates, you can contribute via **LivePix**:

<div align="center">

[![Support via LivePix](https://img.shields.io/badge/Support_via_LivePix-PIX-32bcad?style=for-the-badge&logo=pix&logoColor=white)](https://livepix.gg/willzmkv)

<br />

<a href="https://livepix.gg/willzmkv">
  <img src="docs/assets/livepix-qr.png" alt="LivePix QR Code" width="160" />
</a>

*Scan the QR code or click the button above to support via LivePix.*

</div>

---

## 💖 Credits & License

- **Port, launcher and HD World:** [willzmkv](https://github.com/willzmkv)
- **ARM64 recompiler:** [Dynarmic](third_party/dynarmic)
- **Portuguese game text:** "Tradução Definitiva GTA LCS Android", made by the community
- **Button icons:** [Kenney Input Prompts](https://kenney.nl/assets/input-prompts) (CC0)
- **Upscaling:** AMD FidelityFX Super Resolution
- **Other libraries:** SDL3, Dear ImGui, glslang, Vulkan Memory Allocator, volk, Opus, Boost, stb and bcdec
- **License:** [GPL-3.0](LICENSE)

*Grand Theft Auto, Liberty City Stories, and all game assets are trademarks and property of Rockstar Games / Take-Two Interactive. This project is not connected to them and contains no copyrighted game files. Buy the game.*

<br />

<div align="center">
  <img src="docs/assets/wmkv-logo.png" alt="W.mkv" width="180" />
</div>
