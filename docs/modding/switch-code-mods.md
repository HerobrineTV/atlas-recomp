# Switch code mods (exefs)

Many Odyssey mods change the game's code, not only its files. On the Switch they ship as an `exefs` folder with an
extra code module (`subsdk1`, usually built with **Starlight**) plus an **IPS patch** in
`atmosphere/exefs_patches/<name>/<build id>.ips`. The patch rewrites a few instructions of the game so that they jump
into the module.

The recompilation can't run ARM code directly, so the launcher **converts** such mods when you install them. This is
the same static recompilation the game itself goes through.

## What the converter does

`tools/exefs/convert.py <mod folder> <output mod folder>`. The launcher runs it on install; you can run it by hand:

1. **Checks the version.** The IPS file is named after the build id of the game it patches. Only patches for the
   build you have (1.0.0: `3CA12DFAAF9C82DA064D1698DF79CDA1`) are accepted.
2. **Lifts the module.** The NSO is turned into an ELF and its functions are found. Mod modules have no unwind table,
   so starts are also taken from code pointers and from code after padding. Every function is translated to C,
   at the address the module has on the console (right after the game's `subsdk0`).
3. **Applies the patch** to a copy of the game's code and lifts the changed game functions again. At run time
   these copies replace the originals.
4. **Resolves imports.** Symbols the module takes from the game get the game's addresses. SDK functions
   (sockets, time, account, …) come from the runtime.
5. **Compiles** everything into `exefs/exefs.dll`, next to `module.elf`, `main_patches.bin` and `convert.json`.

At start the runtime (`runtime/exefs.c`, `SMO_EXEFS=<id>|<folder>`) does the following:
- maps the module at its console address and applies its relocations;
- writes the patch into the game's memory;
- swaps in the patched functions;
- runs the module's initialisers before the game starts.

## Buttons of a mod

Switch mods read buttons through the game's `al::isPadHold/Trigger/Release<Button>` functions. The converter lists the
buttons a mod uses in `exefs/keybinds.ini`. Each line names the button the mod asks for, followed by what it gets
instead:

```ini
[keybinds]
R = key:E        ; the mod's R is now the E key (the game keeps R for itself)
A = ZR           ; or another controller button
```

You can also change these under *Settings → Controls → Mod buttons* in the launcher. In the game, **F3** shows every
binding, including the mod's. Buttons a mod reads straight from the controller are not listed and can't be changed.

## What GameBanana shows

The launcher reads each download's file list from GameBanana before downloading anything, and marks it:

| Tag | Meaning |
| --- | --- |
| Game files: any game version | RomFS only, installs as before |
| Switch code for 1.0.0: converted on install | Starlight module + IPS for your build |
| Switch code for another game version | the IPS is for another build: not installable yet |
| Switch code without a patch (exlaunch) | exlaunch mods hook the game while it runs: not supported yet |

## Limits (for now)

- One converted code mod at a time (they all load at the same address).
- Only `subsdk1` modules with an IPS patch. exlaunch mods, several modules, and mods that replace `main` are refused
  with a message.
- Only game version 1.0.0 so far.
- **Internet:** converted mods only reach this PC by default. Mods that open connections (SMO Online, and also the
  debug logger many Starlight mods include) get an **Internet: off / on** switch under *Installed*. Turn it on only for
  mods that need it (online play). The runtime switch behind it is `SMO_NETWORK=1`.
- A function the module imports that neither the game nor the runtime has is listed in the log
  (`exefs: <mod>: "<name>" is neither in the game nor in the runtime`). Calling it stops the game with that name.
