# Chrome64

[![Build & Release Chrome64](https://github.com/mkru37/chrome-64/actions/workflows/release.yml/badge.svg)](https://github.com/mkru37/chrome-64/actions/workflows/release.yml)

A native **64-bit C++20 + Vulkan + SDL3** reimplementation of the **`ChromeEngine2.dll`** runtime for Techland's **Chrome (2003)** — built to run the original game's unmodified `code.pak` bytecode on a modern 64-bit JVM with zero gameplay rewrites.

> **Disclaimer:** This repository contains **only** the open-source native engine reimplementation. **No copyrighted game assets, textures, levels, sounds, or bytecode (`code.pak`) are included.** You must own a legal copy of *Chrome (2003)* to play.

---

## Highlights

- **True Core Engine Architecture (100% Original Gameplay Logic):** Runs the original compiled `code.pak` (1,755 classes, 1,616 registered JNI native methods across 20 engine classes) directly on a 64-bit OpenJDK 21 runtime — preserving original missions, AI, weapons, vehicles, inventory, dialogues, cutscenes, and save/load compatibility.
- **Dual-Path Vulkan Renderer (`F11` live toggle):**
  | Feature | **Classic Mode** (`Static` — DX8 1:1) | **Modern Mode** (`Dynamic` — `F11` Graphics Studio) |
  |---|---|---|
  | **Lighting** | Original baked `lmaps.zip` lightmaps + DX8 dynamic lights | S-curve lightmap de-lighting + full dynamic `Directional`/`Omni`/`Spot` lights |
  | **Shadows** | Original baked shadows | **4-cascade Sun CSM** (`2048²`) + **Local Omni/Spot Shadow Atlas** (`3072×2048`) |
  | **Materials & Specular** | Authentic DX8 multi-pass `.mat`/`.mtt`/`.psh` & `AlphaSi*` | Full **`SpecularMask`** highlights + HDR emissives |
  | **Global Illumination & Post-FX** | Direct classic output | **GTAO + SSGI** (16-tap Vogel + 5-pass À-Trous denoiser), **HDR Bloom**, **ACES Tone Mapping**, `GammaRamp` |
  | **Live Tuning** | — | Built-in ReShade-style **`F11` Graphics Studio** (9 debug views, Split-Screen A/B, live sliders, `chrome64_graphics.ini`) |
- **Modern Widescreen & Reversed-Z:** Hor+ 4:3 FOV and aspect-preserving 2D HUD/menus on 16:9 / 16:10 / 21:9 displays, Reversed-Z depth buffer (no skybox/planet Z-fighting), mipmaps with up to 8× anisotropic filtering.
- **Real 64-bit Physics & Audio:** Native **ODE 0.16.6 (`dDOUBLE`)** for player movement (`CODEGravityWalk`), vehicles (`C4WheelPhysics`), and ragdolls (`CODEBiped`); SDL3 48-voice 3D audio mixer (WAV + OGG via `stb_vorbis`); Windows Media Foundation AVI video playback; full QuickSave (`F5`) / QuickLoad (`F8`).
- **Plug-and-Play Releases:** Prebuilt release packages bundle a stripped minimal 64-bit OpenJDK 21 runtime (`jre64/`), so players do not need to install Java separately.

---

## Quick Install (Copy & Paste)

1. Download the latest **`Chrome64-*-win64.zip`** from the [**Releases**](https://github.com/mkru37/chrome-64/releases) page (or from the latest green run in [**Actions**](https://github.com/mkru37/chrome-64/actions)).
2. Open your original **Chrome (2003)** installation folder (the folder containing `game.ini`, `code.pak`, `code_inf.pak`, and `Data\`).
3. Extract everything from the ZIP directly into that folder:
   ```text
   YourChromeFolder\
   ├── Chrome64.exe        <-- new
   ├── SDL3.dll            <-- new
   ├── jre64\              <-- new (bundled minimal Java 21 x64 runtime)
   ├── game.ini            (original)
   ├── code.pak            (original)
   ├── code_inf.pak        (original)
   └── Data\               (original)
   ```
4. Launch **`Chrome64.exe`**! Your original `Chrome.exe` and `ChromeEngine2.dll` remain untouched.

### Requirements
- **OS:** Windows 10 / 11 (64-bit)
- **GPU:** Any Vulkan 1.0+ capable GPU with current drivers
- **Runtime:** [Microsoft Visual C++ 2015–2022 Redistributable (x64)](https://aka.ms/vs/17/release/vc_redist.x64.exe)
- **Game:** A legal installation of *Chrome (2003)*

---

## Controls & Command-Line Options

| Key / Flag | Action |
|---|---|
| `F11` | Toggle **Classic DX8 1:1** vs **Dynamic Vulkan** mode & open/close **Graphics Studio** |
| `F12` | Capture PNG screenshot + scene diagnostic report into `captures\` |
| `Alt + Enter` | Toggle fullscreen / windowed mode |
| `F5` / `F8` | QuickSave / QuickLoad |
| `-windowed` | Start in windowed mode |
| `--lighting=static` / `--lighting=dynamic` | Start directly in Classic or Dynamic Vulkan mode |
| `-nointro` | Skip intro movies |
| `--game-dir=<path>` | Override the game data directory |

Runtime logs are written to `logs\chrome64.log`.

---

## Building from Source (Windows x64)

### Prerequisites
- Visual Studio 2022 (Desktop development with C++ / MSVC x64) + **CMake 3.20+** + **Ninja**
- **64-bit JDK 21** (e.g., Eclipse Temurin 21, with `JAVA_HOME` set) — needed only for JNI headers (`jni.h`) at compile time
- **SDL3 3.2.8 VC devel** unpacked to `third_party/SDL3-3.2.8/` ([official release](https://github.com/libsdl-org/SDL/releases/download/release-3.2.8/SDL3-devel-3.2.8-VC.zip))
- **ODE 0.16.6** source unpacked to `third_party/ode/` ([official archive](https://bitbucket.org/odedevs/ode/downloads/ode-0.16.6.tar.gz))

### Compile
From an **x64 Native Tools Command Prompt for VS 2022**:

```bat
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release -DCMAKE_POLICY_VERSION_MINIMUM=3.5
cmake --build build --target Chrome64
```

This produces `build\Chrome64.exe` and `build\SDL3.dll`.

*(Optional)* To rebuild precompiled SPIR-V shaders from Python without installing the Vulkan SDK:
```bat
python scripts/build_shaders_spv.py
```

---

## Current Status & Known Scope

- **Single-Player Campaign:** Playable end-to-end (menus, intro/pre-mission cutscenes, tutorials, FPP weapons, AI, vehicles, ragdolls, hacking terminals, turrets, elevators, save/load).
- **Planned:** Planar water reflections (`Water.psh`) & dynamic environment cubemaps, plus final campaign bugfixes as reported by testers.
- **Out of Scope:** Legacy 2003 multiplayer/ASE networking, CD-Audio, hardware EAX, and ChromEd editor tools.

---

## License & Third-Party Notices

See [THIRD_PARTY_LICENSES.txt](THIRD_PARTY_LICENSES.txt) for licenses of SDL3 (zlib), ODE 0.16.6 (BSD-3-Clause), `stb_vorbis` (Public Domain / MIT), Vulkan-Headers (Apache-2.0), and Eclipse Temurin OpenJDK (GPLv2+CE).
