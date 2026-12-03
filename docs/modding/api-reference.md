# API reference (version 1)

Everything is in `modding\include\smo_modapi.h`. A mod exports exactly one function:

```c
SMO_MOD_EXPORT int smo_mod_init(const SmoApi *api, const SmoModInfo *mod);
```

The mod may (and should) keep the pointer `api`; it stays valid until the game ends. The same holds for `mod`.

## Types

### SmoModInfo

| Field | Type | Meaning |
|---|---|---|
| `id` | `const char *` | the mod's folder name, e.g. `coin-doubler` |
| `name` | `const char *` | `name` from `mod.json` |
| `version` | `const char *` | `version` from `mod.json` |
| `dir` | `const char *` | absolute path of the mod folder, without a trailing `\` |

### SmoCtx – the game's registers

| Field | Meaning |
|---|---|
| `x[0..30]` | General registers. `x[0..7]` = arguments, `x[0]` = result, `x[30]` = return address |
| `x[31]` | Stack pointer (SP) |
| `v[0..31]` | SIMD/float registers (`SmoV128`). `v[0..7]` = float arguments, `v[0]` = float result. `v[n].f[0]` = float, `v[n].df[0]` = double |
| `N, Z, C, V` | Condition flags |
| `tpidr` | Thread pointer |

32-bit values (`int`, `bool`, `w` registers) are in the low 32 bits: `(int)(uint32_t)c->x[1]`. To write one: `c->x[1] = (uint32_t)value;`.

### SmoGuestFn, SmoHookFn

```c
typedef void (*SmoGuestFn)(SmoCtx *c);
typedef void (*SmoHookFn)(SmoCtx *c, SmoGuestFn original);
```

### SmoPad

| Field | Meaning |
|---|---|
| `buttons` | Bits `SMO_BTN_A`, `_B`, `_X`, `_Y`, `_STICK_L`, `_STICK_R`, `_L`, `_R`, `_ZL`, `_ZR`, `_PLUS`, `_MINUS`, `_LEFT`, `_UP`, `_RIGHT`, `_DOWN` |
| `lx, ly, rx, ry` | Sticks, −32767 … 32767 (`SMO_STICK_MAX`), up/right = positive |

## SmoApi

### Header

| Field | Meaning |
|---|---|
| `uint32_t version` | API version of the game (`SMO_MODAPI_VERSION`). Check `api->version >= 1`. |
| `uint32_t size` | `sizeof(SmoApi)` in the game |
| `const char *game_version` | `"1.0.0"` |
| `uint64_t main_base` | Guest address of the main module (`0x7100000000`). Offsets from `main_functions.tsv` + `main_base` = address. |

### log

```c
void log(const SmoModInfo *mod, const char *fmt, ...);
```

One line in the log, prefixed with `[mod <id>]`, format as `printf`. No newline needed at the end.

### symbol, symbol_at

```c
uint64_t    symbol(const char *mangled_name);
const char *symbol_at(uint64_t guest_addr, uint64_t *offset);
```

`symbol` gives the guest address of a game function from its **mangled** C++ name (e.g. `_ZN10StageScene4initERKN2al13SceneInitInfoE`), or 0. `symbol_at` gives the name of the function containing an address (or `NULL`) and, in `*offset`, how far into it. Useful for logs: `api->symbol_at(c->x[30], &off)` shows who called the hooked function.

The names come from `build\functions\main_functions.tsv`, column `symbol`; 1.0.0 has **66,148** named functions. `llvm-cxxfilt` (comes with clang) makes them readable.

### hook, hook_symbol

```c
int hook(const SmoModInfo *mod, uint64_t guest_addr, SmoHookFn fn);
int hook_symbol(const SmoModInfo *mod, const char *mangled_name, SmoHookFn fn);
```

Replaces a game function for **every** caller: direct calls, virtual and indirect calls, and tail calls. `fn` gets the registers and `original`:

```c
static void my_hook(SmoCtx *c, SmoGuestFn original) {
    /* before: read / change the arguments (c->x[0..7], c->v[0..7]) */
    original(c);            /* run the game's code (leave it out = skip the function) */
    /* after: read / change the result (c->x[0] / c->v[0]) */
}
```

| Result | Meaning |
|---|---|
| `0` | The hook is active |
| `-1` | No game function starts at this address (or the name is unknown) |
| `-2` | Too late: hooks are only installed in `smo_mod_init` |
| `-3` | No memory for more hooks (limit: 512 functions, ~2000 hooks) |

**Several hooks on one function** form a chain: the mod loaded last runs first, its `original` is the hook before it, and the game's code is at the end. A hook that does not call `original` also switches off the hooks behind it.

**Inlining**: the Switch compiler copied some very small functions into their callers; a hook does not reach those places. If a hook is never called, hook the caller.

### call

```c
void call(SmoCtx *c, uint64_t guest_addr);
```

Calls a game function with the registers in `c`. Set the arguments first; afterwards the result is in `c->x[0]` / `c->v[0]`. **Only** with a `SmoCtx` you got from the game (in a hook). Save the registers you still need afterwards:

```c
uint64_t save0 = c->x[0], save1 = c->x[1];
c->x[0] = something;
api->call(c, api->symbol("_ZN..."));
uint64_t result = c->x[0];
c->x[0] = save0; c->x[1] = save1;
```

### on_frame, on_input, on_exit

```c
int on_frame(const SmoModInfo *mod, void (*cb)(uint64_t frame, void *user), void *user);
int on_input(const SmoModInfo *mod, void (*cb)(int player, SmoPad *pad, void *user), void *user);
int on_exit (const SmoModInfo *mod, void (*cb)(void *user), void *user);
```

Register them only in `smo_mod_init`. `user` comes back unchanged. Result 0 = OK, -1 = full (128 per kind).

- **on_frame**: once per frame on the game's main thread. `frame` = pictures shown since the start (60 per second).
- **on_input**: every time the game reads a controller (`player` 0 = player 1). Keyboard, mouse camera and pads are already in it. Change `*pad` to change what the game sees.
- **on_exit**: when the game ends normally.

### readable

```c
int readable(uint64_t guest_addr, size_t size);
```

1 if the range is readable memory, otherwise 0. Use it before following a pointer from the game you are not sure of.

### notify

```c
void notify(const SmoModInfo *mod, const char *text, float seconds);
```

Shows `text` (UTF-8) for `seconds` seconds in the game window's title bar and writes it to the log. The title bar is only visible in window mode.

## Memory helpers (inline in the header)

| Function | Meaning |
|---|---|
| `smo_rd8/16/32/64(addr)`, `smo_rdf(addr)` | Read a value at a guest address |
| `smo_wr8/16/32/64(addr, v)`, `smo_wrf(addr, v)` | Write a value |
| `smo_rdstr(addr, buf, size)` | Copy a C string from the game into `buf` |

Guest addresses **are** host addresses; `(float *)(uintptr_t)addr` works as well. The helpers only avoid alignment trouble.
