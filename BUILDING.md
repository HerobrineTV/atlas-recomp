# Building from a fresh clone

Everything the build makes from the game is derived from **your own copy of the game** on **your own PC**, into
`build/` (ignored by git). The build works with game files that are **already decrypted**: Atlas Recomp decrypts
nothing and reads no keys. One script does all of it, in resumable steps:

```bat
.venv\Scripts\python scripts\setup.py --decrypted <folder with your ExeFS and RomFS>
```

## What you need

- Windows 10/11 x64 and a GPU with Vulkan 1.3 (developed on NVIDIA). The renderer uses
  `VK_EXT_graphics_pipeline_library`, `VK_EXT_extended_dynamic_state3`, `VK_EXT_vertex_input_dynamic_state` and
  `VK_EXT_depth_clip_control`.
- **Python 3.13** in a virtual environment in the repository:
  ```bat
  py -3.13 -m venv .venv
  .venv\Scripts\python -m pip install lz4 zstandard capstone unicorn numpy Pillow pyyaml
  ```
- **LLVM/clang 9.0.0** (the lifted code is compiled with it): unpack it to `C:\llvm-9.0.0` or point `LLVM_ROOT` at it.
- Microsoft's **C runtime (MSVC 14.29) and Windows SDK 10.0.19041**, which clang compiles and links against, in one of
  two ways (both under Microsoft's licence, which you accept yourself):
  - [xwin](https://github.com/Jake-Shadle/xwin) 0.10.0 fetches only these files (about 70 MB) into `deps\xwin`:
    `xwin --manifest-version 16 --sdk-version 10.0.19041 --arch x86_64 --variant desktop splat --use-winsysroot-style
    --preserve-ms-arch-notation --disable-symlinks --output deps\xwin` (what `Installieren.cmd` does on choice 1).
    `scripts\xwin_env.cmd` then sets `INCLUDE` / `LIB` and `SMO_LINKER=lld`, so LLVM's `lld-link` links instead of
    `link.exe`; every build script uses it when `deps\xwin` is there.
  - or the **Visual Studio 2019 Build Tools** (16.11) with that Windows SDK (`vcvars64.bat`, `VSVARS` in `local.cmd`).
- The **Vulkan SDK** 1.4: its headers and `vulkan-1.lib`, and its `shaderc_shared.dll`, which `smo_glslang.dll` (built
  from `runtime/vk_shaderc_shim.c`) uses to turn GLSL into SPIR-V. `VULKAN_HEADERS` overrides the header folder.
- **SDL3** 3.4.18 (the development package for Visual C++) in `deps\SDL3-3.4.18`, or `SDL3_ROOT` pointing at it.
- The **WebView2 SDK** (Microsoft's NuGet package `Microsoft.Web.WebView2`, developed with 1.0.2903.40; a `.nupkg` is
  a zip file): its `build\native\include` and `build\native\x64` folders in `deps\webview2-<version>\build\native\`, or
  `WEBVIEW2_ROOT` pointing at the unpacked package. The build copies its `WebView2Loader.dll` next to the exe. The game's
  Help (its Action Guide) is shown in the game window with it; the **WebView2 Runtime** it needs is part of Windows 11
  (on Windows 10, install Microsoft's Evergreen WebView2 Runtime). Without the runtime, Help opens in your web browser.

`scripts\setup.py` checks for each of these first and names what is missing.

## Linux (Wine / Proton)

The game is a Windows program on Linux too: clang 9 cross-compiles it (`--target=x86_64-pc-windows-msvc`) against the
same Microsoft C runtime and Windows SDK from xwin, LLVM's `lld-link` links it, and it runs with Wine or Proton.
`tools/toolchain.py` sets this up for every build step, `tools/wine.py` starts the game. This is new and has seen little
testing: reports are welcome.

- `sh Installieren.sh` (or `scripts/install.sh`) puts everything in `deps/`: LLVM 9.0.0 for Linux (`deps/llvm-9.0.0`;
  on systems without `libtinfo.so.5` the one from Debian's `libtinfo5` package in `deps/llvm-9.0.0/compat`), xwin's files (with
  symlinks, for the headers' other spellings), what the build takes from the Vulkan SDK on Windows from its own
  sources (the headers from Khronos' Vulkan-Headers 1.4.363 in `deps/Vulkan-Headers-1.4.363`; `shaderc_shared.dll` for
  Windows, Google's shaderc as built by Silk.NET, NuGet `Silk.NET.Shaderc.Native` 2.23.0, in `deps/shaderc/bin`; LunarG's
  SDK installer does not run under Wine), SDL3 and WebView2. It asks you to accept Microsoft's licence
  (`ATLAS_ACCEPT_LICENCES=1` if you already have), checks every download's SHA-256, and makes `.venv` with your
  system's Python 3.10+. Your package manager brings Python (with `venv`), Wine 9+ (or umu-launcher, or Proton from
  Steam), curl, xz, unzip and a Vulkan driver (Mesa or NVIDIA); `libSDL3` is optional (a controller in the launcher;
  Steam's own copy is used when the system has none).
- Building by hand: `.venv/bin/python scripts/setup.py --decrypted <folder with your ExeFS and RomFS>`, as on Windows.
- The runner: `SMO_WINE` (e.g. `wine`, `umu-run` or a full path), else `umu-run` when it is installed (Proton outside
  Steam; it fetches GE-Proton on its first start), else `wine`, else the newest Proton Steam has installed, in any of
  its libraries (`SMO_WINE=proton` takes it even when Wine is there), inside the Steam runtime it was made for when
  that is installed. The prefix: `SMO_WINEPREFIX`, else `WINEPREFIX`, else `~/.local/share/atlas-recomp/prefix`
  (Proton: `~/.local/share/atlas-recomp/proton`). `python tools/wine.py <program.exe> [args]` runs any Windows program
  that way, `--runner` prints what it would use; `python3 tests/proton_check.py` checks the search.
- Co-op over Steam needs Proton, with Steam running: plain Wine has no Steam client in its prefix. Tested
  between Windows and SteamOS, both ways; games on the local network do not need it.
- The launcher for Linux: `launcher/app/publish.sh` (or `publish.cmd linux` on Windows) with the .NET 10 SDK makes
  `Atlas Recomp`; `tools/dev/pack.py --linux` packs `AtlasRecomp-linux.zip`, which the updater picks on Linux.

### SteamOS and the Steam Deck

Nothing is installed into the system, which SteamOS keeps read-only: all of it lives in the project's folder, the
prefix and the downloads in your home folder. Tested on a Steam Machine (SteamOS 3.9, AMD graphics, Proton 11) in the
desktop mode: installing, building and playing. **Not tested on a Steam Deck yet**: reports are welcome.

1. In Steam: Library, Tools, install "Proton Experimental" or a numbered Proton.
2. Switch to the desktop mode, unpack `AtlasRecomp-linux.zip`, for example into your home folder, and open
   `Installieren.desktop` (or run `sh Installieren.sh` in Konsole). It asks for Microsoft's licence, and whether to add
   the launcher to your Steam library, so that the game mode shows it. Leave the launcher's own compatibility setting
   in Steam off: it is a Linux program and starts Proton by itself.
3. In the launcher choose your game files and let it build the game; the first build takes a while, keep the charger
   connected.

On its first start on SteamOS the launcher sets the game to cover the whole screen; on a Steam Deck also the resolution
scale to 75 % (1440x810, more than its screen shows). Settings has both. In the launcher the controls work like a
controller, when Steam gives them to it as one (controller layout "Gamepad").

Without a graphics card's driver (a virtual machine, WSL) Vulkan falls back to Mesa's software driver, llvmpipe. The game
runs there, for tests only: it takes seconds per frame, and some shadows are wrong (dark areas with straight edges, where a
shadow's box reaches behind the camera). The same draw is right on an NVIDIA card under Windows and on an AMD card under
SteamOS.

## Your game files

Your own copy of *Super Mario Odyssey*, as decrypted files:

| What | Used for |
|---|---|
| an `ExeFS` folder: `main`, `sdk`, `subsdk0` (the modules as stored, NSO files) | the executable and the system library it ships |
| a `RomFS` folder beside it (`ObjectData`, `StageData`, `SystemData`, ...) | the game's data |

One folder may hold several versions, for example `Game\1_0_0\{ExeFS,RomFS}` and `Game\1_4_1\{ExeFS,RomFS}` (for 1.4.1
the RomFS is the update's, applied on top of the base game's). The version is recognised from the build id of `main`;
1.0.0 and 1.4.1 are supported. Nothing is copied out of them except what the build derives, into `build/`
(`tools/port/import_decrypted.py`; RomFS files are hard-linked where the drive allows it).

Not needed: keys, firmware, the package files. The console's system fonts are replaced by a Windows font
(`runtime/nnpl.c`); if you have your own, put them as `build\sysdata\fonts\nintendo_*.ttf`. The game's Help pages live
in a package of their own that the decrypted ExeFS / RomFS do not contain, so a build made this way has no Help pages.

**Optional:** a local clone of [OdysseyDecomp](https://github.com/MonsterDruide1/OdysseyDecomp), given as
`--decomp <folder>`. Its function list adds names to `build/functions` (for the debugging tools) and checks that your
`main` is the 1.0.0 executable; the state names the scripted runs wait for also come from the game's own RTTI, without
it. Nothing of it is copied into the repository.

## The steps

```
deps       check Python packages, clang, the Vulkan SDK and SDL3
extract    your ExeFS -> main.elf / sdk.elf, version.json              tools/port/import_decrypted.py
romfs      your RomFS -> build/romfs (hard links on one drive; from    tools/port/import_decrypted.py
           another drive read in place through a link, no copy; only
           from a hard disk onto a faster drive copied once, 5.1 GB)
fonts      an update: the system fonts of the 1.0.0 build, if any
functions  every function of main, with exact boundaries                tools/extract/functions.py
lift       AArch64 -> C for every function -> build/lift/main          tools/lifter/recomp.py
compile    the lifted C -> objects (clang -O1, incremental)            tools/lifter/build_main.py
tables     generated headers and tables                                 tools/lifter/gen_tables.py, gen_sdktest.py
sdk        the system-library functions that are lifted too             tools/lifter/sdklift.py
link       host runtime + game library -> build/bin/smo_native.exe      tools/lifter/build_exe.py
check      differential test against Unicorn, link check (on demand)   tools/lifter/difftest.py, linkcheck.py
```

A step whose output exists is skipped, so an interrupted setup resumes where it stopped. `compile`, `tables` and `link`
always run and only rebuild what changed. `--status` shows what is done, `--only <step>` runs one step, `--redo <step>`
repeats one, `--from <step>` repeats it and everything after it, `--check` adds the check step (minutes). After a change
to `tools/lifter/sdklift_rules.txt` run `--redo sdk`; after a change to the runtime, `--only link` is enough.
`build-vs.cmd` runs it with `SMO_GAME_FILES` from your `local.cmd` (copy `local.example.cmd`).

## The update (1.4.1)

With the 1.4.1 files in the folder too, `--target` builds the game as the update leaves it, beside 1.0.0:

```bat
.venv\Scripts\python scripts\setup.py --decrypted <folder> --target 1.4.1
.venv\Scripts\python scripts\run.py <run name> --target 1.4.1 --seconds 300
```

- Everything goes to `build\1.4.1\`, laid out as `build\` is; the imported modules in `build\dump` are shared.
- The update's `main` has almost no symbols; the function list names the game's states from its RTTI instead, and the
  few functions the runtime replaces with host code are found by matching them with the base executable's.
- An update takes its system fonts from the 1.0.0 build.

The launcher does the same on its first start: it asks for the folder and builds every version it finds there.

## Running

```bat
.venv\Scripts\python scripts\run.py <run name> --seconds 300
```

- The game runs from `build\bin` for the given time; everything it prints goes to `build\run\<run name>.log`, and a
  summary (boot stages reached, unimplemented system calls, frames presented, a crash with its host frames named) is
  printed when it ends.
- Only `smo_native.exe` and `smo_user.exe` open a visible window and play sound (`--exe smo_native.exe` to play);
  other names, used for tests, keep the window hidden (`SMO_SHOW=1` shows it) and silent.
- A test run first waits while `SMO_MAX_GAMES` test games started this way run on the PC (default: one per 12 GB of
  memory, 2 on a 32 GB PC; `0` = no limit). A game in a stage takes 4-7 GB; more games than fit make the PC page,
  which slows every one of them and can make graphics memory allocations fail.
- `--userdata <folder>` gives the run its own save folder: a new, empty folder starts a new game, a copy of an earlier
  run's folder continues from there. Without it saves go to `build\userdata\save`.
- `--seq <file>` plays an input sequence (see [`docs/SCRIPTED_RUNS.md`](docs/SCRIPTED_RUNS.md)); `--env NAME=VALUE`
  sets one of the runtime's switches (see [`docs/DEBUGGING.md`](docs/DEBUGGING.md)).
- Graphics and controller settings live in `build\config\graphics.ini` and `build\config\controllers.ini` (written
  with documented defaults on the first run; `controllers.ini` is read again when you edit it while the game runs).
- The window: by default a borderless window of the size in `graphics.ini`, centred (drag it anywhere to move it). F11,
  or a double-click on it, switches between that and borderless fullscreen; `window = borderless_fullscreen` starts that
  way, and `windowed` (with a title bar) and `fullscreen` (on top) are there too.
- Help (the pause menu's Action Guide) opens inside the game window and the game waits while it is open, as on the
  console: stick or d-pad and A to choose and open, L / R to turn pages, B to go back and to close (keyboard: arrows,
  Enter, Q / E, Escape).
- amiibo: press F1, or both stick buttons of a pad, while you play. The game waits and a menu like its pause menu lists
  the amiibo it knows; up / down (L / R: a page) to choose, A to scan, B (or F1 again) to close. When the game is
  waiting for an amiibo, → is held for you until it has read it; otherwise hold → yourself (the game's amiibo mode)
  and it reads the one you chose. The key and the buttons are set in `controllers.ini`, section `[hotkeys]` (a file
  written before this section existed keeps working with these defaults).
- The window's icon is Cappy, read at start from your own game files (`NyImageCap00^w` in
  `LayoutData/TalkMessageInfo.szs`, `runtime/game_icon.c`): nothing of it is shipped. `SMO_ICON_TEXTURE=<name>` picks
  another texture of that archive, `SMO_ICON_DUMP=<file.bmp>` saves the icon made. The exe's own icon (Explorer, before
  the window opens) is Atlas Recomp's, `launcher/web/img/icon.ico`.
- Translated shaders are cached in `build\cache\vk`. The first run compiles them as the game meets them and is slower;
  later runs reuse them.

The scripted Cap Kingdom run, which checks the game from a new save up to Mario's first capture:

```bat
.venv\Scripts\python tests\run_cap_kingdom.py <new run name>
```

It takes about 12 minutes with a warm shader cache (give a first run a larger `--seconds`, e.g. 1500) and exits with
code 0 when every checkpoint was reached and every health counter is zero.

## Troubleshooting

- **A tool is missing:** the `deps` step names it; install it or set the variable it names (`LLVM_ROOT`,
  `VULKAN_HEADERS`, `SDL3_ROOT`).
- **"version ... is not in this folder" / "not supported":** the folder needs an `ExeFS` with `main` of 1.0.0 or
  1.4.1 and a `RomFS` beside it; `.venv\Scripts\python tools\port\import_decrypted.py <folder> --check` lists what it finds.
- **The first minutes are slow, or loading screens pause:** shaders are being translated and compiled; the cache in
  `build\cache\vk` makes the next run faster.
- **"NOT IMPLEMENTED in the Vulkan back end, skipped" in the log:** an NVN feature the renderer does not have yet; the
  game keeps running, but that part of the picture is not the game's. Please report it with the log.
- **A crash:** the log has a `HOST EXCEPTION` block with the guest function, the registers and the host call stack
  (named from the linker map); `SMO_CRASH_DUMP` and `SMO_WATCH` give more (see `docs/DEBUGGING.md`).
- **No new frame for 5 seconds:** a watchdog writes every thread's state to the log and to `<exe name>_freeze.txt`.
