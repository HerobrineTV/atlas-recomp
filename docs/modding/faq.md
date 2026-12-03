# FAQ & problems

**Do mods from GameBanana work?**
File mods (skins, levels, interface, sounds): yes. Switch code mods (`exefs`, e.g. SMO Online, F.L.U.D.D.): Starlight mods with an IPS patch for your game version are converted for the PC on install ([Switch code mods](switch-code-mods.md)). The mod details in the launcher show for each download whether it fits.

**My code mod is not loaded.**
Is there a line `modapi: <id> ...` in the log `build\run\play.log`?
- `plugin.dll cannot be loaded (error 193)`: the DLL is 32-bit; it must be built for x64.
- `error 126`: a DLL your mod depends on is missing; put it next to `plugin.dll`.
- `has no smo_mod_init export`: the export is missing; use `SMO_MOD_EXPORT` (in C++ inside `extern "C"`).
- No line at all: is the mod switched on in the launcher? Is `plugin.dll` directly in the mod folder?

**`hook` returns -1.**
The name is misspelled (mangled names are exact), or the address is not the start of a function. Check with `findstr` in `build\functions\main_functions.tsv`.

**My hook is never called.**
The function is inlined in its caller or not used in your situation. Hook the caller, or check with a logging hook which functions run.

**The game crashes in my hook.**
Usually a pointer: check pointers from the game with `api->readable(addr, size)`. Call `original(c)` with the registers the function expects; when you overwrite registers for `api->call`, restore them first.

**Can a mod switch hooks on and off later?**
Hooks are only installed in `smo_mod_init`. For "on/off", always install the hook and decide inside it, with a variable, whether it changes anything.

**Can mods damage my save?**
File mods do not touch saves. Code mods can change them (e.g. when they set coins and the game then saves). The save editor makes backups (launcher → Save file → Backups).

**How do I share my mod?**
Pack the mod folder (`mod.json`, `plugin.dll` and/or `romfs\`) as a ZIP; users unpack it into `mods\`. For code mods, include the source so others can check and rebuild it.

**What licence do the examples have?**
MIT: use them freely as a template.
