# Third-party notices

Sheikah Recomp includes or is built with the following. Full licence texts are in
`licenses/` (release packages also carry the licences of the bundled DLLs there).

| Component | Use | Licence |
|---|---|---|
| [Cemu](https://github.com/cemu-project/Cemu) (commit `a53cf0e`) | Latte GPU layer, GX2 library, snd_core (audio mixing), h264 (movie decoding), nn_nfp (amiibo), the reader for code mods (rules.txt), PowerPC interpreter for patched functions; modifications in `patches/` | MPL-2.0 (`licenses/Cemu-MPL-2.0.txt`). The source of the Cemu files used, with the modifications, is the pinned commit plus `patches/`. |
| [libavc ih264d](https://android.googlesource.com/platform/external/libavc) (Android Open Source Project, Ittiam Systems), as vendored by Cemu | H.264 decoder for the in-game movies | Apache-2.0 (`licenses/libavc-ih264d-Apache-2.0.txt`) |
| [Dear ImGui](https://github.com/ocornut/imgui) v1.91.5 | overlay, settings menu | MIT (`licenses/DearImGui-MIT.txt`) |
| [SMAA](https://github.com/iryoku/smaa) (Jorge Jimenez et al.) | `third_party/smaa`: the SMAA 1x anti-aliasing shader and its area and search textures | MIT (`licenses/SMAA-MIT.txt`) |
| [AMD FidelityFX](https://github.com/GPUOpen-LibrariesAndSDKs/FidelityFX-SDK) FSR 1 and CAS | re-implemented in the output shaders (`patches/cemu-sheikah.patch`) | MIT (`licenses/AMD-FidelityFX-MIT.txt`) |
| [Oklab](https://bottosson.github.io/posts/oklab/) (Björn Ottosson) | the colour space of the HDR tone mapper, `runtime/picture/tone.h` | public domain |
| [Fira Sans SemiBold](https://github.com/mozilla/Fira) (The Mozilla Foundation, Telefonica S.A.) | button icons | OFL-1.1 (`licenses/FiraSans-OFL.txt`) |
| The Wild Breath of Zelda, by [Chequered Ink](https://chequered.ink) (2017) | `fonts/`: the titles on the start and loading screens | © Chequered Ink, all rights reserved; not covered by a free licence |
| [FreshLUTs](https://freshluts.com) colour LUTs: [CINEMA 3](https://freshluts.com/luts/219) and [CARIBE](https://freshluts.com/luts/217) by Andy, [powerful cold](https://freshluts.com/luts/107) by sagi hershkovich | `Extreme.cube`, `Shore.cube` and `Frost.cube` in `colour-luts/`, unchanged except for their names | [CC0-1.0](https://creativecommons.org/publicdomain/zero/1.0/) |
| [AMD FidelityFX SDK](https://github.com/GPUOpen-LibrariesAndSDKs/FidelityFX-SDK) FSR 3 | `amd_fidelityfx_vk.dll`, AMD's own unchanged build, is in the Windows package and loaded at run time | MIT (`licenses/AMD-FidelityFX-MIT.txt`) |
| [Intel XeSS](https://github.com/intel/xess) | optional, not in this repository: `libxess.dll` is loaded at run time. Copyright (C) 2025 Intel Corporation | Intel Simplified Software License (`licenses/Intel-XeSS.txt`) |
| [NVIDIA DLSS](https://github.com/NVIDIA/DLSS) v310.9.16 | optional, not in this repository: the headers are fetched by `tools/fetch.ps1`, and `nvngx_dlss.dll` and `nvngx_dlssg.dll` are loaded at run time | NVIDIA RTX SDKs License (`third_party/dlss/LICENSE.txt`). Read its distribution and attribution terms before sharing a build that contains the DLLs. |
| [SDL3](https://libsdl.org) | window, input, controllers, audio output, file dialog | zlib |
| [glslang](https://github.com/KhronosGroup/glslang), SPIRV-Tools | shader compilation | BSD-3-Clause / Apache-2.0 and others |
| [Vulkan headers](https://github.com/KhronosGroup/Vulkan-Headers) | Vulkan | Apache-2.0 / MIT |
| [fmt](https://github.com/fmtlib/fmt), [GLM](https://github.com/g-truc/glm), [zstd](https://github.com/facebook/zstd), [zlib](https://zlib.net), [OpenSSL](https://www.openssl.org), Boost, libiconv, winpthreads | support libraries (MSYS2 UCRT64 builds) | MIT / MIT / BSD / zlib / Apache-2.0 / BSL-1.0 / LGPL-2.1 / MIT and ZPL |
| [cemu_graphic_packs](https://github.com/cemu-project/cemu_graphic_packs) | the game addresses, patches, texture lists and shaders that the options in `runtime/game/tweaks.cpp`, `runtime/game/hud_shape.h`, `runtime/picture/scene.cpp` and `runtime/shaders/` are based on. Resolution, shadows and anti-aliasing by Kiri, Skalfate, rajkosto and NAVras; any frame rate (FPS++) by Xalphenos, rajkosto, epigramx, Crementif, leoetlino, Pig and Exzap; dragon speed at any frame rate by mjatkin; turning objects in the Divine Beasts by PhillM1988; view distance by Crementif; haze by Skalfate; menu speed by Exzap; gear wear by Nopt; other cheats by C313571N and Xalphenos; picture effects by Kiri, Jamie, M&&M, Pig and Skyth | see the repository |
| [GCC](https://gcc.gnu.org), [binutils](https://www.gnu.org/software/binutils/), [MinGW-w64](https://www.mingw-w64.org) (MSYS2 UCRT64 builds) | `builder/toolchain`, used by Sheikah Builder to compile the game code on the player's PC | GPL-3.0 with the GCC Runtime Library Exception / GPL-3.0 / ZPL and others (`licenses/builder/`); the sources are those of the MSYS2 packages |
| [LLVM, Clang and LLD](https://llvm.org) (builds of MSYS2 UCRT64 on Windows, of apt.llvm.org on Linux, of Homebrew on macOS) | `builder/toolchain`, when the release was built with Clang | Apache-2.0 with LLVM Exceptions (`licenses/builder/`) |
| [Python](https://www.python.org) (builds of MSYS2 UCRT64 on Windows, of [python-build-standalone](https://github.com/astral-sh/python-build-standalone) on Linux and macOS) | `builder/python`, runs the recompiler in Sheikah Builder | PSF-2.0 (`licenses/builder/`) |
| [libjpeg-turbo](https://libjpeg-turbo.org) | Linux and macOS: reads the pictures of saves | IJG and BSD-3-Clause |
| [libarchive](https://www.libarchive.org) | Linux: `bsdtar` unpacks mods | BSD-2-Clause |
| [MoltenVK](https://github.com/KhronosGroup/MoltenVK) | macOS: Vulkan on Metal | Apache-2.0 |
| [AppImage type2-runtime](https://github.com/AppImage/type2-runtime) | Linux: the start part of the AppImage | MIT and others |

The Legend of Zelda: Breath of the Wild is © Nintendo. The pictures in `images/` and
`docs/banner.png` show the game and belong to their owners. Sheikah Recomp contains no game code and no files of the
game, and is not affiliated with or endorsed by Nintendo.
