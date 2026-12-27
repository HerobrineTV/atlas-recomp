# Atlas Recomp

[![Listed on Decomp Buddy](https://decompbuddy.com/badge.svg)](https://decompbuddy.com/games/super-mario-odyssey-atlas-recomp-nintendo-switch)

[![Install With Decomp Buddy](https://decompbuddy.com/install-button.svg)](https://decompbuddy.com/games/super-mario-odyssey-atlas-recomp-nintendo-switch?install)

An unofficial fan project: a **static recompilation** of *Super Mario Odyssey* (version 1.0.0, and its 1.4.1 update)
for **Windows and Linux (SteamOS too)**, with **online multiplayer over Steam**, **mod support** and a **modding API**.

It is **not an emulator**: there is no CPU interpreter and no JIT. The game's AArch64 machine code is translated to C
ahead of time and compiled for the PC; the console's system libraries, graphics API, audio, video, input and file
system are re-implemented by this project's runtime, with a Vulkan renderer.

> **This repository contains no game code, no game assets, no keys and no firmware, and it decrypts nothing.**
> You need one thing of your own: a folder with your legally obtained copy of the game, version 1.0.0, as already
> decrypted game files.
> Everything derived from them is generated on your PC, from your files, under `build/`, and never leaves it.
>
> Unofficial fan project, not affiliated with or endorsed by Nintendo. *Super Mario Odyssey* is named only to say which
> game this works with: bring your own copy.

![Two players in co-op, the other one with the name above them](docs/screenshots/coop-cap-kingdom.jpg)

**Contents:** [Features](#features) · [Install](#install) · [Multiplayer](#multiplayer) · [Mods and the modding API](#mods-and-the-modding-api) · [Status](#status-december-2026) · [How it works](#how-it-works) · [Building by hand](#building-by-hand)

## Features

- **Online multiplayer over Steam:** co-op in the same level with a shared save, and the game modes hide and seek,
  prop hunt, tag and free roam. It also works on the local network without Steam. See [Multiplayer](#multiplayer).
- **Mod support:** a mod browser for GameBanana in the launcher, mods that replace game files (RomFS) and Switch code
  mods converted for the PC. See [Mods and the modding API](#mods-and-the-modding-api).
- **A modding API:** write your own code mods in C or C++ that hook the game's functions, read input and run every frame.
- **60 fps** paced like the console, more pictures a second with frame generation (NVIDIA RTX 30 and later) or the
  experimental engine interpolation, higher render resolutions, a window or fullscreen.
- **Controls:** keyboard and mouse (every key can be changed) or any pad, with rumble and gyro. The mouse also works in
  the menus: point at an entry, click to choose it, right click to go back, the wheel to move (Shift + wheel: left / right).
- **A launcher** that installs what the build needs, builds the game once, updates itself from this repository's
  releases, and has a save editor with backups and all settings.
- **Overlays in the game's own style:** pop-ups, the F1 menu (amiibo, performance, settings), the key overview and
  name tags, drawn at run time from the game's own textures, fonts and menu sounds read from your files.

## Install

### What you need

| | |
|---|---|
| **System** | Windows 10/11 x64, or Linux x64 / SteamOS with Wine 9+ or Proton |
| **Graphics card** | Vulkan 1.3 (developed on NVIDIA; also tested on the Steam Machine's AMD graphics) |
| **Free space** | about 10 GB for the program, its tools and the built game (measured on the Steam Machine with 1.0.0), besides your game files |
| **Internet** | for the installer, which downloads the build tools |
| **Your game files** | **one folder**: your own, already decrypted copy of *Super Mario Odyssey* **1.0.0**, laid out as below. Nothing else |

You choose this one folder in the launcher's folder picker. It can have any name and be anywhere. Inside it:

```
My game files/
  ExeFS/      the files main, sdk and subsdk0
  RomFS/      the folders ObjectData, StageData, SystemData, ...
```

That is all: no second game version, no update, no keys, no firmware, no BIOS and no other system file. (`sdk` and
`subsdk0` are part of the game's own ExeFS.) If you would like to play the 1.4.1 update as well, see
[The 1.4.1 update](#the-141-update).

### Windows

1. Download the Windows zip from the [latest release](https://github.com/HerobrineTV/atlas-recomp/releases/latest):
   `AtlasRecomp-windows.zip`. Unpack all of it into a folder you can write to, not into `Program Files`.
2. Run **`Installieren.cmd`** in the unpacked `AtlasRecomp` folder. It installs the build tools and asks once how to get
   Microsoft's C library: press **1** (about 70 MB; you accept Microsoft's licence with it). Click "Yes" when Windows
   asks for admin rights.
3. The launcher **`Atlas Recomp.exe`** opens. Choose the folder with your game files and press **Check and build**. This happens
   once and takes about 4 to 5 minutes on a 16-thread PC, longer with fewer cores.
4. Press **LET'S GO**. From now on just start `Atlas Recomp.exe`.

### Linux

1. Install Python 3.10+ (with `venv`), Wine 9+ (or umu-launcher, or Proton from Steam), curl, xz, unzip and a Vulkan
   driver with your package manager.
2. Download `AtlasRecomp-linux.zip` from the
   [latest release](https://github.com/HerobrineTV/atlas-recomp/releases/latest) and unpack it.
3. Run **`sh Installieren.sh`** in the unpacked `AtlasRecomp` folder. It fetches the build tools and
   asks you to accept Microsoft's licence for its C library.
4. The launcher **`Atlas Recomp`** opens. Choose the folder with your game files, press **Check and build** (once), then
   **LET'S GO**. From now on just start `Atlas Recomp`.

### SteamOS (Steam Machine, Steam Deck)

1. In Steam: Library, Tools, install "Proton Experimental" or a numbered Proton.
2. Switch to the desktop mode, download `AtlasRecomp-linux.zip` from the
   [latest release](https://github.com/HerobrineTV/atlas-recomp/releases/latest) and unpack it into your home folder.
3. Open **`Installieren.desktop`** in the unpacked `AtlasRecomp` folder. It asks for Microsoft's licence and whether to
   add the launcher to your Steam library.
4. In the launcher choose the folder with your game files, press **Check and build** (once), then **LET'S GO**. The first
   start of the game takes several minutes, because its shaders are prepared.

Tested on a Steam Machine in the desktop mode, on a Steam Deck not yet. More in
[`BUILDING.md`](BUILDING.md#steamos-and-the-steam-deck).

### Updates

At its start the launcher looks for a new release and offers "Update now". Your saves, settings, mods and the built
game's settings stay. After an update the launcher offers to build the game again when its code has changed.

## Multiplayer

Host or join over Steam or the local network, from **Online** in the title menu or F4:

- **Co-op:** everyone plays their own character in the same level, with the host's save shared and your own kept safe.
  The story, moons, coins (purple and gold), broken objects, checkpoint flags and the Odyssey are shared; everyone
  follows the host to another kingdom.
- **Game modes:** hide and seek, prop hunt, tag and free roam, with a host menu in the game.
- **Steam:** invite friends, open a public or a private game, with a password if you like. Windows and SteamOS play
  together (tested both ways). On Linux, Steam games need Proton with Steam running.
- Everyone needs the same version of Atlas Recomp and of the game, and the same mods; the game says what differs.

Multiplayer uses Valve's public Steamworks test app (AppID 480, "Spacewar") for lobbies and
networking. This project has no Steam app of its own and is not affiliated with or endorsed by Valve. Steam will show
you as playing "Spacewar". This will be removed upon request by Valve. See [docs/MULTIPLAYER.md](docs/MULTIPLAYER.md).

## Mods and the modding API

| Kind | What it changes | How |
|---|---|---|
| **File mods (RomFS)** | models, textures, levels, texts, interface, sounds | install from GameBanana in the launcher (Mods), or put a folder into `mods/`; see [content mods](docs/modding/content-mods.md) |
| **Switch code mods (exefs)** | the game's code | converted for the PC when you install them; not every mod works, see [Switch code mods](docs/modding/switch-code-mods.md) |
| **Your own code mods (DLL)** | game logic, input, new features | the modding API: one header, [`smo_modapi.h`](modding/include/smo_modapi.h), and `modding\build_mod.cmd` |

The launcher switches mods on and off and sets their order. With the API a mod hooks or calls any function of the game,
by address or by name, gets a callback every frame and for every controller poll, and shows messages in the game. Start
with the [modding guide](docs/modding/README.md), the [API reference](docs/modding/api-reference.md) and the
[examples](docs/modding/examples.md).

## The launcher

The pictures show only the project's own window:

| | |
|---|---|
| ![The launcher's start page](docs/screenshots/launcher-start.jpg) | ![Choosing the folder with your own game files](docs/screenshots/launcher-game-files.jpg) |
| **Start:** play, the news of each release, play time, mods and the shader cache at a glance | **First start:** choose the folder with your own decrypted game files; the game is built from them on your PC |
| ![Display settings](docs/screenshots/launcher-display.jpg) | ![Graphics settings](docs/screenshots/launcher-graphics.jpg) |
| **Display:** window or fullscreen, render resolution, VSync, frame generation, engine interpolation, the performance overlay | **Graphics:** renderer, texture filtering, shader handling, a profile for weak GPUs, the graphics card |

## Status (December 2026)

The game is playable: all 17 kingdoms load and run, and the story's states from the Cap Kingdom to the Darker Side were
gone through in co-op tests with test tools that jump from one to the next. **Nobody has played it from start to finish
in one go yet**, so expect bugs; reports are welcome.
What is written here was measured on the development PC (Windows 11, RTX 4090); where something was not checked, it
says so. The table is version 1.0.0; the 1.4.1 update builds and runs too, and what was checked on it is listed
[below](#the-141-update).

| Area | State |
|---|---|
| Boot → title screen → file select | works |
| New game → prologue → Cap Kingdom → Bonneton → into Top-Hat Tower, up to Mario's first capture (a frog) | plays with scripted input: `tests/run_cap_kingdom.py` checks 13 checkpoints against the game's own state, from an empty save, without a crash (5 of 5 runs passed; 42,409 frames in the last) |
| Cap Kingdom → Cascade Kingdom, up to its first checkpoint | played by hand with an Xbox One controller; no scripted check yet |
| Kingdoms | all 17 load and run. Average with the frame limit raised to 180 fps, at the start point with a turning camera, 1920x1080: 72 (Moon Kingdom) to 174 fps (Cloud Kingdom), the heaviest spot 54 fps (Lost Kingdom). At the normal 60 fps target the three heaviest hold 59.7 (Metro), 58.9 (Moon) and 56.5 fps (Lost). Not played from start to finish by hand |
| Steam Machine | about 60 fps in Cascade, Sand and Metro Kingdom (SteamOS, Proton) |
| Renderer | Vulkan. **Every shader stage in the game's shader archives translates and compiles** (Maxwell machine code → GLSL → SPIR-V), checked offline by `tests/check_all_shaders.py`: 27,228 of 27,228 distinct stages (7,292 vertex, 19,865 fragment, 3 geometry, 68 compute). The structured control flow of the translator was checked against its reference form on the GPU: 1,519 of 1,519 stages equal over 6.2 million invocations. 0 Vulkan call failures and 0 dropped command lists in the scripted run. No single-frame flashes: 0 frames with a flash in captures of every frame while the camera pans in Cascade Kingdom (2 to 9 in 361 before the fix: draws that read vertices past the range the game declared) |
| Geometry stages | the Ruined Kingdom's lightning: 657 draws in a run. Measured on the GPU: each draw's 31 line segments become 392-507 line primitives; read back from the scene buffer, a bolt adds 3 to 85 (peaks up to 752) to the brightness of about 3,000 pixels, over 1.7 behind it, before the game draws its clouds over it |
| Compute images, indirect draws and dispatches | implemented (image loads, stores and atomics, `nvnCommandBufferBindImage`; `DrawElementsIndirect`, `DispatchComputeIndirect`); no scene tried so far uses them, so they are not checked in play |
| Operations the renderer lacks | reported once in the log, counted and skipped: the game keeps running (`SMO_VK_MISSING=exit` stops at the first instead). One met so far, by the stage stress test (1.4.1, below): quads, in a Sand Kingdom room; they are now drawn as two triangles each. None left in that test |
| Graphics memory | fixed: when the game makes a texture again (its render targets, every few frames in some places), the image of the one it gave up is now freed once nothing names it any more. Measured with the 1.4.1 update: 1.5 GB at the end of the 12-minute scripted Cap Kingdom run (8.8 GB before), 2.0 GB in the Cookatiel rematch (12.9 GB before after 25 s); the Cap Kingdom run still passes with the same pictures, and the 60 fps bench holds on both versions. A test game also takes about 1.1 GB less memory of the PC than before |
| Audio | the game's own audio renderer runs (lifted from its system library); the final mix plays through the Windows audio device (6 → 2 channel downmix, 48 kHz): 0 dropped samples, 0 underruns in the scripted run |
| Video | H.264 through Windows Media Foundation; the tutorial videos play with their picture (checked in the scripted run's captures) |
| Help (the pause menu's Action Guide) | opens inside the game window, from the game's manual when your build has it (`build\manual`; the decrypted ExeFS / RomFS do not contain it) (Microsoft Edge WebView2, part of Windows 11), and the game waits while it is open, as on the console. Pad: stick or d-pad and A to choose and open, L / R to turn, B to go back and to close; keyboard: arrows, Enter, Q / E, Escape. Checked on both versions with scripted input: opened from the pause menu, an entry chosen and opened, a page turned, back, closed, the game going on where it was. Without WebView2 it opens in your web browser |
| Window | a borderless window by default (`graphics.ini`: size, mode), dragged anywhere to move it; F11 switches to borderless fullscreen and back, a double-click on the window switches to fullscreen (clicking in fullscreen never leaves it). Checked by reading the window's style and size and sending F11 and double-clicks: 1280x720 centred, then the whole 2560x1440 monitor and back, the picture rebuilt at the new size each time |
| Capture button | F12 or a pad's share button saves the frame as a BMP in the save folder's `album` (the saving checked through `SMO_CAPTURE_AT`, which presses the same button; the turn for the game's portrait setting is not checked against a console) |
| System calls | every system call the game made in the tested scenes is implemented (321 of 321 in the scripted Cap Kingdom run, 294 of 294 in the Ruined Kingdom); `SMO_IMPORT_SELFTEST=1` checks the implementations added from a list of the game's imports rather than from play (0 failures) |
| Controllers | keyboard, XInput, and any pad through SDL3 (hot-plug, 8 players, remapping file, rumble, gyro): passes its automated tests with virtual devices (51 of 51); played by hand with an Xbox One controller; other physical pads not tried |
| Save data | journalled like the console's (two-phase commit); the game's autosave and Resume work |
| Speed | How many frames the PC could make: the Cascade Kingdom benchmark of [docs/PERFORMANCE.md](docs/PERFORMANCE.md) runs the game at double speed and reaches about 114 fps on average, the heaviest view about 94-102 fps (development PC). In play: 60 fps, paced to a 60 Hz clock. At Cascade Kingdom's first checkpoint 59.8-60.0 fps in every 300-frame window for two minutes (1% lows 52.7-57.4 fps), also while a web browser keeps most of a CPU core busy and two or four more processes each keep one busy (`tools/dev/cpuload.py`); before, the browser alone brought it to 56.4-59.8 fps per window. Scripted Cap Kingdom run, with a screenshot every 300 frames: 59.5 fps on average once play begins, 59.4-59.7 in Bonneton, 59.0-59.6 in Top-Hat Tower; lowest 48.6 while the tower stage loads (before: 26-42 fps until Cappy joins, then about 13). Measured on the development PC only |
| Online | multiplayer over Steam and the local network ([docs/MULTIPLAYER.md](docs/MULTIPLAYER.md)). The game's own online services are not available (they answer as an offline console) |
| amiibo | F1, or both stick buttons on a pad (`controllers.ini` `[hotkeys]`), opens a menu drawn like the game's pause menu, from the game's own layout textures, fonts and texts: the 91 amiibo the game has names for, in its language. The game waits while it is open; A puts the chosen amiibo on a virtual NFC reader, and if the game is waiting for one (its amiibo mode, the amiibo NPC's prompt) → is held for you until it has read it. Checked in Cascade Kingdom with scripted input: Mario (the game runs its invincibility help), Peach (a Life-Up Heart), Bowser (its coin help), Luigi (coins); chosen in the game's own pause menu, the amiibo waits on the reader until → is held. The amiibo NPC's prompt was not tried |

### The 1.4.1 update

Optional, not needed to play. With the update's files the same sources build the game as the update leaves it, beside
1.0.0, which that build needs too: put both into your one folder, as `1_0_0/ExeFS`, `1_0_0/RomFS`, `1_4_1/ExeFS` and
`1_4_1/RomFS`, and the launcher builds both (by hand: `--target 1.4.1`).
Checked on 1.4.1 so far:

| Area | State |
|---|---|
| Game files | the update's RomFS is a patch of the base's; the extraction applies it (336 files added, 246 changed), and `tools/extract/romfs.py --update --verify` checks every block against the update's own hash tree: 346,568 blocks and the levels above them, 0 wrong |
| Boot, new game, a 1.0.0 save | a new game starts at the mode select; a 1.0.0 save made at Cascade Kingdom's first checkpoint loads after the game's update notifications, and play resumes there |
| Scripted Cap Kingdom run | `tests/run_cap_kingdom.py` passes: 13 of 13 checkpoints from an empty save to the frog capture, 0 host exceptions, 0 Vulkan call failures, 0 operations not implemented (5 of 5 runs passed; 42,276 frames in the last) |
| Speed | Cascade Kingdom's first checkpoint: 60.0 fps in all 24 windows of 300 frames (1% lows 52.7-57.0), with the fast path for the game's sampler list that 1.0.0 uses too (without it 59.88 fps on average, 1% lows down to 43.6). Scripted Cap Kingdom run, with a screenshot every 300 frames: 59.4 fps on average once play begins, lowest 48.3 while the tower stage loads |
| Shaders | every stage in the game's shader files translates and compiles, the update's new ones included: 27,888 of 27,888 distinct stages (7,381 vertex, 20,436 fragment, 3 geometry, 68 compute). Among them the primitive drawer's textured quad (`SystemData/primitive_drawer_nvn_shader.bin`), whose texture handle the game keeps in a uniform buffer: the renderer now reads it there at each draw (before, those draws were left out: 1,404 in 25 minutes of play). The stage stress test met it in the Mushroom Kingdom's boss rematches (an untextured draw) |
| Every stage and scenario | `tests/stress_stages.py` started every stage the game plays as a stage scene (176; cutscenes, the Labo VR stages and the world map are played by scenes of their own and were not started this way) and every scenario of every kingdom (100, most at a checkpoint flag), each from a copy of a Sand Kingdom save made to start there, played for a few seconds at 4x speed with two games side by side: 276 runs, 2.1 million frames, 0 Vulkan call failures, 0 operations not implemented, 0 freezes, 0 audio drops. Found and fixed: quads (above); a crash entering two places with many small animated objects (a Cascade Kingdom room, Bonneton in Cap Kingdom's second scenario: more than 256 buffers written by compute in one frame); a rare crash going from the title menu into a stage (2 in 91 runs before, 0 in 276 after: a thread priority). Not faults of the game or the port: the Cookatiel rematch stopped when it restarted after Mario lost, because the test started the rematch directly at 4x speed and the restart then needs data the game loads beforehand in the painting room that leads to it; the test now enters every rematch from its painting room, as the game does, and the restart went through in 10 of 10 runs (directly: stopped in 5 of 7); the Mushroom Kingdom's Crazy Cap shop, started in the kingdom's first scenario, in which the game has no door to it, is lit by the game's own placeholder data for that scenario and looks washed out; in the second scenario it is drawn like the other shops. Luigi's Balloon World and the Koopa races cannot be started from a save (their characters start them) |
| Sound | the game's audio renderer runs on the update's newer system library, whose commands are laid out differently; both layouts are read: 141,972 audio frames in the scripted run, 0 dropped samples, 0 underruns |
| System calls | the ones 1.4.1 adds are implemented: 333 of 333 reached in the scripted run; `SMO_IMPORT_SELFTEST=1` 0 failures |
| Not tried yet | what the update adds (Balloon World, the new Snapshot Mode filters and the rest its notification screens list, the Labo VR mode), the amiibo menu |

## How it works

- **Import** (`tools/port/import_decrypted.py`): reads your decrypted ExeFS and RomFS, turns the code modules (NSO) into ELF images and links the RomFS into `build/`. No keys, no decryption.
- **Function boundaries** come from the executable's `.eh_frame` unwind data and its own symbol table, never from guesses: 74,822 functions in `main`.
- **Lifter** (`tools/lifter/recomp.py`): translates each AArch64 function into one C function operating on a register context. The output is compiled with clang into a game DLL; nothing is interpreted at run time.
- **Differential testing** (`tools/lifter/difftest.py`): sampled instruction shapes run both as lifted C and in the Unicorn CPU emulator, over random, special floating-point, branch and trap inputs; any difference is a failure (1.0.0: 23,069 of 23,069 equal; 1.4.1: 23,194 of 23,194). A mutation test checks that the harness catches planted bugs.
- **System-library lifting** (`tools/lifter/sdklift.py`): parts of the game's own SDK, such as the audio renderer and its DSP, are lifted the same way, so the host only provides the bottom layer (timers, events, memory, the audio device).
- **Game versions** (`tools/target.py`): 1.0.0, or with the update package 1.4.1, each built in a folder of its own (`build\` and `build\1.4.1\`). The update's RomFS comes already applied on top of the base game's. Its executable keeps almost no symbols: the game's state names come from its RTTI, and the functions the runtime replaces with host code are found by matching them with 1.0.0's. Where its newer system library lays data out differently (the audio commands), the runtime reads it per version.
- **Host runtime** (`runtime/`), adapted from [ssbu-recomp](https://github.com/Denkishi/ssbu-recomp):
  - Horizon OS services: `nn::os` threads and events, `nn::fs` with save-data journalling, hid, settings, an offline network stack.
  - An NVN → Vulkan graphics back end. Command lists are recorded on the game's threads and replayed on a render thread; a recorded list lives until the game finalizes it or records over its memory, as on the console.
  - A Maxwell shader → GLSL → SPIR-V translator (`mx_translate.c`) with structured control flow.
  - Texture de-swizzling, checked against all 19,325 textures in the RomFS.
  - Movie playback on Windows Media Foundation.
  - Menus of its own (the amiibo menu) drawn in software from the game's layout textures (BNTX), fonts (BFFNT) and
    message files (MSBT), read from your RomFS at run time.
- **Scripted runs** (`runtime/smo_nerve.c`, `runtime/nnhid.c`, `tests/`): the runtime can report which state each of the game's state machines is in. Input sequences wait for those states and steer Mario to map coordinates through the game's camera, so a run does not depend on frame rate or loading times. See [`docs/SCRIPTED_RUNS.md`](docs/SCRIPTED_RUNS.md).
- **Strict audit:** every unimplemented system call is logged with its name and call count; `SMO_STRICT=report` lists every call to a placeholder handler.

## Plans

- Speed on slower CPUs and GPUs; shorter stalls while a stage loads (the first seconds in a kingdom never visited before
  run at 40-55 fps while its textures and shaders are made).
- Scripted runs further through the game: the rest of Cap Kingdom, then kingdom by kingdom.
- Checks on real hardware for the few shader instructions translated from documentation only (`SHFL`, `AL2P`, indexed `IPA`).
- Play with other physical controllers (PlayStation, Switch Pro), other GPUs (AMD, Intel).
- 1.4.1: checks of what the update adds (Balloon World, the Snapshot Mode filters, the Labo VR mode) and of the amiibo
  menu.
- A map editor in the launcher ([issue 1](https://github.com/HerobrineTV/atlas-recomp/issues/1)).
- Engine interpolation as a third choice next to frame generation: more than 60 really rendered pictures with the
  logic at 60, so the game's speed is unchanged ([docs/INTERPOLATION.md](docs/INTERPOLATION.md): the analysis and the plan).
- Switch code mods: exlaunch mods, mods with several modules, other game versions.

## Building by hand

The installer ([Install](#install)) does all of this for you. It gets every tool from its official source and checks every
direct download against its SHA-256: [LLVM/clang 9.0.0](https://releases.llvm.org/), Microsoft's C runtime and Windows SDK 10.0.19041 (through
[xwin](https://github.com/Jake-Shadle/xwin), about 70 MB, or the Visual Studio 2019 Build Tools), the
[Vulkan SDK](https://vulkan.lunarg.com/) 1.4 (on Linux its headers and shaderc), [SDL3](https://github.com/libsdl-org/SDL) 3.4.18, the
[WebView2 SDK](https://www.nuget.org/packages/Microsoft.Web.WebView2) (for Help in the game window; the WebView2 Runtime is
part of Windows 11) and Python 3.13 (on Linux your system's Python 3.10+).

The game is always built as a Windows program; on Linux it is cross-compiled and runs with Wine or Proton
([`BUILDING.md`](BUILDING.md#linux-wine--proton)). The renderer uses `VK_EXT_graphics_pipeline_library`,
`VK_EXT_extended_dynamic_state3`, `VK_EXT_vertex_input_dynamic_state` and `VK_EXT_depth_clip_control`. A Windows font
stands in for the console's system fonts (the game draws its own texts with its own fonts). The launcher is
`launcher/app` (built with `launcher\app\publish.cmd` and the .NET 10 SDK); its work is done by `launcher/backend.py`.

**Updates:** at its start the launcher asks this repository's GitHub Releases for the newest version (Settings → Info
turns that off; "Check for updates" there looks at any time). A newer one is shown with its release notes; "Update now"
downloads the release zip, checks it (SHA-256, the zip's entries, the version inside) and only then replaces the
program's own files, then restarts. A file it could not write brings every replaced one back. Your saves,
`build/config/graphics.ini` and the rest of `build/`, the launcher's settings in `launcher/data/`, installed mods,
`.venv/` and `deps/` are never touched, and a release holds no game data. Without internet the launcher simply starts.
In a git checkout the launcher does not update itself: use `git pull`. For a release, `launcher/version.txt` must name
the tag's version and the zips come from `tools/dev/pack.py` (`--linux` for Linux); `python tests/updater_check.py`
checks the updater (`--live` also against the newest real release, on a copy).

[`BUILDING.md`](BUILDING.md) has the details. By hand, from a fresh clone:

```bat
py -3.13 -m venv .venv
.venv\Scripts\python -m pip install lz4 zstandard capstone unicorn numpy Pillow pyyaml
.venv\Scripts\python scripts\setup.py --decrypted <folder with your ExeFS and RomFS>
.venv\Scripts\python scripts\run.py first --seconds 300
```

For 1.4.1, put its ExeFS and RomFS in the same folder (e.g. `1_0_0\` and `1_4_1\`) and add `--target 1.4.1` to the last two commands. That build lives in
`build\1.4.1\`, beside the 1.0.0 one, with saves of its own in `build\1.4.1\userdata`; copy `build\userdata\save` there
to continue a 1.0.0 save.

Debugging aids (frame and per-pass captures, shader dumps, guest call stacks on crashes, heap write watches, state
logs) are described in [`docs/DEBUGGING.md`](docs/DEBUGGING.md).

## Repository layout

```
runtime/         host runtime: OS services, NVN -> Vulkan, shader translator, audio, input, movies, state tracker
scripts/         setup.py (from your game files to a build) and run.py (start the game, play an input sequence)
tools/target.py  which game version a build is for (1.0.0, or the 1.4.1 update) and where its files go
tools/extract/   function list (exact boundaries from .eh_frame and the symbol table), its spot check
tools/port/      import of your decrypted files (NSO -> ELF), version porting, keyboard prompts, runtime adaptation
tools/lifter/    AArch64 -> C lifter, system-library lifter, differential test, build steps
tools/dev/       disassembler, caller finder, SARC and stage-placement listers, Maxwell instruction namer
tests/           scripted Cap Kingdom run, every shader stage of the game offline, shader translator equivalence harness,
                 texture layout check, fast-path checks
docs/            debugging aids, scripted runs
```

## Related work

- [ssbu-recomp](https://github.com/Denkishi/ssbu-recomp): the static recompilation of *Super Smash Bros. Ultimate* this project is built on; its design, lifter and runtime were adapted here (GPL-3.0).
- [OdysseyDecomp](https://github.com/MonsterDruide1/OdysseyDecomp): the decompilation project of *Super Mario Odyssey*, read as a reference only; none of its code is included.
- yuzu/suyu and Ryujinx: documentation and sources consulted for console behaviour (cited where used).

## How this was made

Most of the code was written by AI coding agents (Claude) working under the maintainer's direction, starting from
ssbu-recomp's design. Two rules kept it honest: every claim comes from a test or a measurement (this README says what
was measured and what was not), and nothing derived from the game goes into the repository. Expect rough edges.

## Contributing

Testers with other GPUs and controllers, and people who know the game's internals, are welcome. Read
[CONTRIBUTING.md](CONTRIBUTING.md) first: three rules (nothing derived from the game in the repository, clean sources
only, every claim measured) apply to every contribution.

## Legal

This project is not affiliated with, endorsed or sponsored by Nintendo. *Super Mario Odyssey* and *Nintendo Switch*
are trademarks of Nintendo and are named only to say what the software works with. The repository contains only
original source code and documentation (GPL-3.0-or-later, see [LICENSE](LICENSE)): no game code, game binaries,
assets, console keys or firmware, and it does not help anyone obtain them. The only binaries are the launcher
`Atlas Recomp.exe` (built from `launcher/app`; the licences of the libraries in it are in
[third_party/licenses](third_party/licenses/README.md)) and Valve's `steam_api64.dll` ([third_party/steamworks](third_party/steamworks/README.md)). Function names and addresses in comments identify
locations in the game's own executable, for interoperability; they are not game code. You must own the game and bring
its decrypted files yourself.

## Credits

Atlas Recomp is made by HerobrineTVv. It would not exist without:

- [smo-recomp](https://github.com/Coz-0/smo-recomp) by Coz-0: the static recompilation of *Super Mario Odyssey* this
  project is a fork of (lifter, runtime, renderer; GPL-3.0). Its history is kept in this repository.
- [nmqx/smo-recomp](https://github.com/nmqx/smo-recomp) by nmqx: frame generation with the GPU's optical flow
  (`runtime/nvn_vk_interp.c`, GPL-3.0).
- [ssbu-recomp](https://github.com/Denkishi/ssbu-recomp) by Denkishi: the design and runtime this project builds on.
- [Unicorn](https://www.unicorn-engine.org/) and [Capstone](https://www.capstone-engine.org/): reference CPU emulation and disassembly.
- [SDL3](https://github.com/libsdl-org/SDL), [glslang/shaderc](https://github.com/KhronosGroup/glslang), the Vulkan SDK.
- [Avalonia](https://avaloniaui.net/) and .NET: the launcher window ([licences of what it contains](third_party/licenses/README.md)).
- [xwin](https://github.com/Jake-Shadle/xwin) by Jake Shadle: Microsoft's C runtime and Windows SDK without the Visual Studio installer.
