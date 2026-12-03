# Code mods (DLL)

A code mod is a Windows DLL (x64) named `plugin.dll` in a mod folder. The game loads it at start and calls its exported function `smo_mod_init`, which hands the mod the **SmoApi**: hook or call game functions, read and write memory, change input, run code every frame.

## The smallest code mod

`mods\hello\main.c`:

```c
#include "smo_modapi.h"

SMO_MOD_EXPORT int smo_mod_init(const SmoApi *api, const SmoModInfo *mod) {
    api->log(mod, "Hello from %s (API %u, game %s)", mod->name, api->version, api->game_version);
    return 0;                 /* 0 = ready; anything else = failed */
}
```

`mods\hello\mod.json`:

```json
{ "id": "hello", "name": "Hello World", "version": "1.0.0", "author": "Me", "api": 1 }
```

Build it:

```bat
modding\build_mod.cmd mods\hello
```

After a start, the log `build\run\play.log` says:

```
[mod hello] Hello from Hello World (API 1, game 1.0.0)
modapi: hello "Hello World" 1.0.0: loaded
```

## Building

`modding\build_mod.cmd <folder>` compiles every `.c`/`.cpp` in the folder (and in `src\`) into `<folder>\plugin.dll`, with the game's own clang 9. The header is in `modding\include`.

Any other x64 Windows compiler works too:

```bat
rem Visual Studio (x64 developer command prompt)
cl /LD /O2 /I modding\include mods\hello\main.c /Fe:mods\hello\plugin.dll

rem MinGW-w64
x86_64-w64-mingw32-gcc -shared -O2 -I modding/include mods/hello/main.c -o mods/hello/plugin.dll
```

Important:

- **64-bit** (x64), not x86.
- The function must be exported: `SMO_MOD_EXPORT` does that (`__declspec(dllexport)`); in C++ the header puts it in `extern "C"`.
- Other DLLs your mod needs go next to `plugin.dll`; the game looks for them in the mod folder.

## Life cycle

1. **Load**: before the first game code (after the game is loaded, before `nninitStartup`), in the order of the launcher's list.
2. **`smo_mod_init(api, mod)`**: install hooks and callbacks **only here**. Later, `hook()` refuses with `-2`.
3. **The game runs**: hooks run on the thread that calls the function; `on_frame`/`on_input` run on the game's main thread.
4. **End**: `on_exit` callbacks when the game ends normally (window closed). Nothing is called on a crash or when the process is killed, so save important data early.

If `smo_mod_init` does not return 0, the log reports an error. Hooks already installed stay active, so check everything first and install the hooks **last**.

## The mod's data

`mod->dir` is the absolute path of the mod folder. The mod may read and write configs there:

```c
char path[512];
snprintf(path, sizeof path, "%s\\config.ini", mod->dir);
```

## Debugging

- **Log**: `api->log(mod, ...)` writes to `build\run\play.log`.
- **On-screen message**: `api->notify(mod, "text", 3.0f)` shows text in the title bar (visible in window mode) and in the log.
- **F1 debug menu**: FPS, frame times and memory while the mod runs.
- **Debugger**: Visual Studio → *Debug → Attach to Process* → `smo_native.exe`. Mods built with `-g -gcodeview` (clang) or `/Zi` (cl) have symbols; breakpoints in hooks work as usual.
- **Crash in a hook**: the log ends with a host stack trace. If `plugin.dll` is in it, the mod is at fault; usually a pointer that was not checked (`api->readable`).

## What a code mod may and may not do

- ✅ Hook game functions, change arguments and results, skip functions
- ✅ Read and write game memory (guest pointer = host pointer)
- ✅ Call game functions (`api->call`) from a hook or callback
- ✅ Use Windows APIs (files, network, own windows, keys via `GetAsyncKeyState`)
- ⚠️ No threads of your own that change game memory while the game runs: race conditions. Use `on_frame`.
- ⚠️ Keep hooks short: they run in the middle of a frame.
- ❌ Install hooks after `smo_mod_init`
- ❌ Make a `SmoCtx` yourself or copy one by value: it holds the game thread's stack.

Next: [API reference](api-reference.md) · [Hooks & game code](hooking-guide.md) · [Examples](examples.md)
