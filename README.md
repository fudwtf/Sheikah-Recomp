<p align="center"><img src="docs/banner.png" alt="Sheikah Recomp" width="800"></p>

<p align="center"><a href="https://recomplauncher.com"><picture><source media="(prefers-color-scheme: dark)" srcset="https://recomplauncher.com/assets/press/launcher/badge-light.svg"><img alt="Get it on RecompLauncher" src="https://recomplauncher.com/assets/press/launcher/badge-dark.svg" height="48"></picture></a></p>

Play the Wii U version of **The Legend of Zelda: Breath of the Wild** as a normal Windows program. There are also
experimental versions for Linux and macOS.

The game's code is translated to C++ once, on your PC and from your own copy, and compiled like any other program. Cemu's
graphics code draws the picture with Vulkan.

> **Bring your own game.** You need the base game and the **v1.5.0 update (v208)**, dumped and extracted. The DLC is
> optional. No game files or game code are included. Never share the finished game program: it is made from your copy.

## Progress

<!-- progress -->
| Area | Built |
|---|---|
| Gameplay | ![100%](docs/bars/gameplay.svg) |
| Hardware | ![100%](docs/bars/hardware.svg) |
| Performance | ![100%](docs/bars/performance.svg) |
| Graphics | ![100%](docs/bars/graphics.svg) |
| Features | ![100%](docs/bars/features.svg) |
| Mods | ![100%](docs/bars/mods.svg) |
| **Total** | ![100%](docs/bars/all.svg) |
<!-- /progress -->

The table shows what is built, not what has been tested. The open world, the bosses and the ending have been seen in the game. Every
shrine and the four Divine Beasts were loaded and checked at the entrance, not played through. Not tested yet: the whole story in one
go, real EUR and JPN copies, AMD and Intel graphics cards, real controllers, HDR monitors, Linux on a real graphics card, macOS
on any Mac, and a comparison with a real Wii U.

## Features

- **Graphics:** any frame rate from 30 up, 50 to 200% resolution, wide screens, field of view, HDR, and presets from Low to Extreme
- **Upscaling:** DLSS, FSR 3, FSR 1 and XeSS, with frame generation
- **Controls:** keyboard and mouse like in a PC game, controllers with rumble, motion aiming, and button icons that match your controller
- **Gameplay:** quick menus, HUD options, a free camera, and cheats that stay off until you want them
- **Mods:** drop them on the window; several can run together, including BCML and UKMM packages
- **Saves:** profiles, backups, and import from Cemu or a Wii U
- **Shaders** are made on the loading screen, not while you play

## Installing

| System | Download |
|---|---|
| Windows 10 and 11 | `SheikahRecomp-…-windows-x64.zip` |
| Linux, experimental | `SheikahRecomp-…-linux-x86_64.AppImage` or `SheikahRecomp-…-linux-x64.tar.gz` |
| macOS 15 or newer on Apple Silicon, experimental | `SheikahRecomp-…-macos-arm64.dmg` |

On Windows and Linux you need a processor with SSE 4.2 and a graphics card with Vulkan. Linux also needs glibc 2.39 or newer.

### Windows

1. Unpack the zip and run `SheikahBuilder.exe`.
2. Check the game folders it found, or pick them yourself with **Browse**.
3. Press **Build**. This takes 15 to 30 minutes and about 1 GB of memory per processor thread. With less memory, lower **CPU threads**.
4. Press **Play**. From then on, start `SheikahRecomp.exe`.

### Linux

1. Make the AppImage executable and run it, or unpack the `.tar.gz` and run `SheikahRecomp`.
2. Sheikah Builder opens the first time. Follow steps 2 to 4 above.

### macOS

1. Open the `.dmg` and drag the app to Applications.
2. Open it once. Apple has not checked it, so macOS stops it: allow it under **System Settings → Privacy & Security → Open Anyway**.
3. Sheikah Builder opens the first time. Follow steps 2 to 4 above.

DLSS, FSR 3, XeSS and frame generation are Windows only.

### Your game folders

They can be anywhere and can have any name. Each one is a folder with `code`, `content` and `meta` inside:

```
<base game>/     code/  content/  meta/
<update v208>/   code/  content/  meta/
<DLC>/           code/  content/  meta/     optional
```

Sheikah Builder looks in Downloads, Documents, on the desktop, in Cemu's folder, and in folders such as `Games`, `Roms` or `Wii U` on
every drive (on Linux and macOS, in your home folder and on mounted drives). Your files are only read, never changed.

## Playing

| Key | Action |
|---|---|
| F1 (controller: Guide, or hold − and +) | settings menu |
| Home (controller: both sticks pressed) | free camera |
| F2 | free or catch the mouse |
| F10 | performance overlay |
| F11 or Alt+Enter | fullscreen |
| F12 | screenshot |

| Wii U GamePad | Keyboard and mouse |
|---|---|
| Left stick | W A S D |
| Right stick (camera) | mouse |
| A (interact) | E |
| B (run, cancel) | Left Shift |
| X (jump) | Space |
| Y (attack) | left click |
| ZL (shield, lock on) / ZR (bow) | right click / F |
| L (rune) / R (throw) | Q / R |
| + / − | Tab or Esc / M |
| D-pad | arrows or 1 to 4 |
| L3 (crouch) / R3 (scope) | Left Ctrl / middle click |

All keys can be changed under **Controls**. The search box in the menu finds any setting, and the text at the bottom explains it.

### DLSS, FSR 3 and XeSS

AMD FSR 3 and its frame generation work on any card and need nothing else. The others need a file from the maker, placed beside
`SheikahRecomp.exe`. RecompLauncher can fetch both DLSS files while it sets the game up:

| Option | File | From |
|---|---|---|
| DLSS and DLAA (GeForce RTX) | `nvngx_dlss.dll` | [NVIDIA/DLSS](https://github.com/NVIDIA/DLSS) |
| DLSS Frame Generation (GeForce RTX 40 or newer) | `nvngx_dlssg.dll` | [NVIDIA/DLSS](https://github.com/NVIDIA/DLSS) |
| XeSS | `libxess.dll` | [XeSS](https://github.com/intel/xess) |

### Mods

Open **F1 → Mods → Add Mod**, or drop a `.zip`, `.7z`, `.rar` or `.bnp` file on the game window. Mods for Cemu, BCML and UKMM work; mods
for the Switch version do not.

When two mods change the same file, the changes are combined. Where they disagree, the mod lower in the list wins. Mods are used the next
time the game loads; **Load Now** does that right away.

### Saves

**Saves → Import Save** takes a Cemu save folder or a SaveMii dump. Your current save is backed up first.

### Where things are

| | Windows | Linux | macOS |
|---|---|---|---|
| Settings, saves, screenshots, logs | `%APPDATA%\SheikahRecomp` | `~/.local/share/SheikahRecomp` | `~/Library/Application Support/SheikahRecomp` |
| Mods | `mods` beside the program | `~/.local/share/SheikahRecomp/mods` | `mods` in the same folder |

With RecompLauncher, all of this is in the `recompdata` folder inside the game's folder.
Started from it, the game also reports achievements to the launcher, and to nobody else. Cheats make them casual.

If something goes wrong, **Tools → Create Bug Report** collects the logs. `SheikahRecomp --help` lists the command line options.

## Building it yourself

`.github/workflows/release.yml` has the full list of packages and every step for all three systems.

**Windows**, with [MSYS2](https://www.msys2.org/) in the UCRT64 shell:

```sh
powershell -ExecutionPolicy Bypass -File tools/fetch.ps1
python tools/recompile.py "<update folder>/code/U-King.rpx" generated
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=RelWithDebInfo -DCMAKE_C_COMPILER=clang -DCMAKE_CXX_COMPILER=clang++ -DCMAKE_EXE_LINKER_FLAGS=-fuse-ld=lld
cmake --build build
```

**Linux**, on Ubuntu 24.04:

```sh
bash tools/linux_libs.sh libs
bash tools/fetch.sh
python3 tools/recompile.py "<update folder>/code/U-King.rpx" generated
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=RelWithDebInfo -DCMAKE_C_COMPILER=clang-23 -DCMAKE_CXX_COMPILER=clang++-23 -DCMAKE_EXE_LINKER_FLAGS=-fuse-ld=lld -DCMAKE_PREFIX_PATH="$PWD/libs"
cmake --build build
```

Never commit or share `generated/`: it is made from your copy of the game.

**Releases:** raise `VERSION` in `CMakeLists.txt`, push, then run **Actions → Release** on GitHub.

## Credits and licences

GPU emulation, the reader for code mods and the PowerPC interpreter are Cemu's code (MPL-2.0). Many picture options and patches are based on
work by the authors of [cemu_graphic_packs](https://github.com/cemu-project/cemu_graphic_packs).
[THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md) lists everything used.

The Legend of Zelda: Breath of the Wild is © Nintendo. This project is not affiliated with or endorsed by Nintendo.
