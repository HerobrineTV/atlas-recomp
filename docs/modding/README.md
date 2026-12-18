# Modding – overview

The PC version of Super Mario Odyssey (recompilation, game version **1.0.0**) can be changed in two ways:

| Kind | What it changes | What you need | Docs |
|---|---|---|---|
| **File mod (RomFS)** | Models, textures, levels, texts, interface, sounds, effects | Only files, no programming | [File mods](content-mods.md) |
| **Code mod (DLL)** | Game logic: replace or extend the game's functions, input, new features | C or C++, a compiler | [Code mods](code-mods.md) |

A mod can be both: one folder with `romfs\` **and** `plugin.dll`.

## Where mods live

Every mod is a folder of its own under `mods\` in the project folder:

```
smo-recomp\
  mods\
    my-mod\
      mod.json          name, version, author, description (needed for the launcher's list)
      romfs\            files that replace game files (optional)
      plugin.dll        code mod (optional)
      ...               anything else belongs to the mod (configs, pictures)
```

The launcher shows every folder under **Mods → Installed**. There mods are switched on and off, ordered (further down = higher priority) and deleted. Changes apply at the next start of the game.

## What happens at start

1. The launcher builds `build\romfs_mods` from every enabled file mod: only the files the mods bring (hard links, so it costs almost no space). The game looks there first and then in its own RomFS (`SMO_ROMFS_OVERLAY`, `runtime/nnfs.c`), so the game's RomFS is never copied for mods.
2. Every enabled code mod goes into `SMO_MODS`. The game loads each `plugin.dll` **before** any game code runs and calls `smo_mod_init()`, where the mod installs its hooks and callbacks.
3. The names and versions of all enabled mods go into `SMO_MOD_LIST` (from each `mod.json`). In an online game everyone needs the same mods in the same versions: the host refuses a player whose list differs and both get a message that names the mods (`docs/MULTIPLAYER.md`). Raise `version` in `mod.json` when a change matters for online play.
4. The game runs. Hooks are called whenever the game calls the hooked function, callbacks once per frame or per controller poll.

Everything a code mod prints goes to the log `build\run\play.log` (lines start with `[mod <id>]`).

## Quick start: a code mod

```bat
xcopy /E /I modding\examples\coin-doubler mods\coin-doubler
modding\build_mod.cmd mods\coin-doubler
```

Then check under **Installed** in the launcher that "Coin Doubler" is on, and press **Let's go**: every coin now counts twice.

## Contents

- [File mods (RomFS)](content-mods.md): layout, priorities, GameBanana mods, what does not work
- [Code mods (DLL)](code-mods.md): create a project, build, load, debug
- [Switch code mods (exefs)](switch-code-mods.md): how Starlight mods are converted for the PC, limits, internet switch
- [API reference](api-reference.md): every function of `SmoApi` with parameters and results
- [Hooks & game code](hooking-guide.md): what the game code looks like, registers, arguments, finding functions
- [Examples](examples.md): the included mods line by line
- [FAQ & problems](faq.md)

## SDK files

| File | Contents |
|---|---|
| `modding\include\smo_modapi.h` | The only header a code mod needs |
| `modding\build_mod.cmd` | Builds every `.c`/`.cpp` of a mod folder into `plugin.dll` |
| `modding\examples\` | Example mods (`coin-doubler`, `stage-logger`) |
| `build\functions\main_functions.tsv` | Every function of the game with address and name (made by the build) |
| `runtime\modapi.c` | The API's implementation in the game (to read) |

> The API has a version number (`SMO_MODAPI_VERSION`, now **1**). New functions are only ever added at the end of `SmoApi`, so a mod for version 1 keeps working with later versions.
