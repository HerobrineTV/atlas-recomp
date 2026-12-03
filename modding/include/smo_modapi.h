/* smo_modapi.h - the modding API of Atlas Recomp (a PC recompilation; game version 1.0.0).
 *
 * A code mod is a Windows DLL (x64) in a mod folder (mods/<id>/plugin.dll, see docs/modding/README.md). The game loads it
 * before the game's own code starts and calls its exported function
 *
 *     SMO_MOD_EXPORT int smo_mod_init(const SmoApi *api, const SmoModInfo *mod);
 *
 * once. Return 0 when the mod is ready; anything else unloads it again (the log says so). Everything a mod does goes
 * through the SmoApi table it is given here: keep the pointer, it stays valid until the game ends.
 *
 * THE GAME'S CODE. Every function of the game exists as a lifted C function `void f(SmoCtx *c)` that works on the
 * console's registers (c->x[0..30], c->v[0..31], c->x[31] = stack pointer) and on the console's memory, which is mapped
 * at its real addresses: a guest pointer IS a host pointer (smo_rd32 / smo_wr32 below, or plain pointer casts).
 * Arguments come in x0..x7 (integers, pointers, `this` first) and v0..v7 (floats: v[n].f[0]), the result goes to x0 / v0,
 * as the ARM64 procedure call standard says. Function names are the game's own mangled C++ names (1.0.0 keeps its symbol
 * table): api->symbol("_ZN16GameDataFunction7addCoinE20GameDataHolderWriteri") gives the guest address to hook or call.
 *
 * THREADS. Hooks run on whatever game thread calls the function (mostly the main thread). on_frame and on_input run
 * on the main game thread once per frame / poll. Keep hooks short: they run inside the game's frame.
 *
 * ABI: C, x64 Windows calling convention, the structs below are stable within an API version (SMO_MODAPI_VERSION).
 * Check api->version >= the version you need; fields are only ever added at the end of SmoApi.
 */
#ifndef SMO_MODAPI_H
#define SMO_MODAPI_H

#include <stdint.h>
#include <stddef.h>
#include <string.h>

#ifdef __cplusplus
extern "C" {
#endif

#define SMO_MODAPI_VERSION 1
#define SMO_MOD_EXPORT __declspec(dllexport)

/* ---------------------------------------------------------------- the guest CPU state */
typedef union {
    uint8_t b[16]; uint16_t h[8]; uint32_t w[4]; uint64_t d[2]; float f[4]; double df[2];
} SmoV128;

typedef struct SmoCtx {
    uint64_t x[32];          /* x0..x30, x[31] = SP. x0..x7 arguments, x0 the result, x30 the return address */
    SmoV128 v[32];           /* v0..v7 float / vector arguments, v0 the result */
    uint32_t N, Z, C, V;     /* condition flags */
    uint64_t tpidr;          /* thread pointer */
    /* more fields follow that belong to the runtime: never copy a SmoCtx by value, only use the pointer you get */
} SmoCtx;

typedef void (*SmoGuestFn)(SmoCtx *c);
/* A hook replaces a game function. `original` runs the game's own code (or the next hook in the chain) with the
 * registers as they are in c: change c->x[n] before calling it to change the arguments, change c->x[0] after it to
 * change the result, or do not call it at all to skip the game's code. */
typedef void (*SmoHookFn)(SmoCtx *c, SmoGuestFn original);

/* ---------------------------------------------------------------- controller input */
enum {
    SMO_BTN_A = 1u << 0, SMO_BTN_B = 1u << 1, SMO_BTN_X = 1u << 2, SMO_BTN_Y = 1u << 3,
    SMO_BTN_STICK_L = 1u << 4, SMO_BTN_STICK_R = 1u << 5, SMO_BTN_L = 1u << 6, SMO_BTN_R = 1u << 7,
    SMO_BTN_ZL = 1u << 8, SMO_BTN_ZR = 1u << 9, SMO_BTN_PLUS = 1u << 10, SMO_BTN_MINUS = 1u << 11,
    SMO_BTN_LEFT = 1u << 12, SMO_BTN_UP = 1u << 13, SMO_BTN_RIGHT = 1u << 14, SMO_BTN_DOWN = 1u << 15,
};
#define SMO_STICK_MAX 32767
typedef struct SmoPad {
    uint64_t buttons;        /* SMO_BTN_* bits (Pro Controller layout) */
    int32_t lx, ly, rx, ry;  /* sticks, -32767..32767, up = positive */
} SmoPad;

/* ---------------------------------------------------------------- the mod itself */
typedef struct SmoModInfo {
    const char *id;          /* the mod folder's name, e.g. "coin-doubler" */
    const char *name;        /* mod.json "name" */
    const char *version;     /* mod.json "version" */
    const char *dir;         /* absolute path of the mod folder (no trailing slash): config files, assets */
} SmoModInfo;

/* ---------------------------------------------------------------- the API table */
typedef struct SmoApi {
    uint32_t version;        /* SMO_MODAPI_VERSION of the game */
    uint32_t size;           /* sizeof(SmoApi) of the game */
    const char *game_version;    /* "1.0.0" */
    uint64_t main_base;      /* guest address of the game's main module (symbol addresses are main_base + offset) */

    /* Logging: one line in the game's log (build/run/<run>.log), prefixed with the mod's id. printf format. */
    void (*log)(const SmoModInfo *mod, const char *fmt, ...);

    /* Symbols of the game's main module (mangled names, as in build/functions/main_functions.tsv).
     * symbol: the guest address of a function, 0 if there is none of that name.
     * symbol_at: the name of the function containing a guest address (NULL if unknown), *offset = how far into it. */
    uint64_t (*symbol)(const char *mangled_name);
    const char *(*symbol_at)(uint64_t guest_addr, uint64_t *offset);

    /* Hooks. Replaces the game function at guest_addr (the start of a function) for every caller: direct calls,
     * virtual / indirect calls and tail calls. Several mods may hook the same function: the last one installed runs
     * first, its `original` is the previous one. Only during smo_mod_init (before the game's code runs).
     * Returns 0 on success, -1 unknown address, -2 too late (the game runs), -3 the code could not be patched. */
    int (*hook)(const SmoModInfo *mod, uint64_t guest_addr, SmoHookFn fn);
    /* The same by name: hook(mod, symbol(name), fn). */
    int (*hook_symbol)(const SmoModInfo *mod, const char *mangled_name, SmoHookFn fn);

    /* Calls a game function with the registers in c (set c->x[0..7] / c->v[0..7] first; the result is in c->x[0] /
     * c->v[0] afterwards). Only from inside a hook or callback that has a SmoCtx from the game (never invent one: it
     * carries the thread's stack). Callee-saved registers are the callee's business, as on the console. */
    void (*call)(SmoCtx *c, uint64_t guest_addr);

    /* Callbacks, registered during smo_mod_init. user is handed back unchanged. Return 0 on success.
     * on_frame: once per game frame on the main game thread (frame = frames presented so far).
     * on_input: whenever the game reads a controller (player 0..7, as the game numbers them: 0 = player 1); change *pad
     *           to change what the game sees (buttons from the keyboard, the mouse camera and pads are already in it).
     * on_exit:  when the game ends normally (window closed). */
    int (*on_frame)(const SmoModInfo *mod, void (*cb)(uint64_t frame, void *user), void *user);
    int (*on_input)(const SmoModInfo *mod, void (*cb)(int player, SmoPad *pad, void *user), void *user);
    int (*on_exit)(const SmoModInfo *mod, void (*cb)(void *user), void *user);

    /* Is [guest_addr, guest_addr + size) mapped guest memory that may be read (a check before following a pointer
     * the mod is not sure of)? 1 yes, 0 no. */
    int (*readable)(uint64_t guest_addr, size_t size);

    /* Shows a short message on screen for `seconds` (in the window's title bar while the game runs windowed, and in the
     * log). Text in UTF-8. */
    void (*notify)(const SmoModInfo *mod, const char *text, float seconds);
} SmoApi;

/* The function every code mod exports. */
typedef int (*SmoModInitFn)(const SmoApi *api, const SmoModInfo *mod);

/* ---------------------------------------------------------------- guest memory helpers (guest pointer = host pointer) */
static inline uint8_t  smo_rd8 (uint64_t a) { uint8_t  v; memcpy(&v, (const void *)(uintptr_t)a, 1); return v; }
static inline uint16_t smo_rd16(uint64_t a) { uint16_t v; memcpy(&v, (const void *)(uintptr_t)a, 2); return v; }
static inline uint32_t smo_rd32(uint64_t a) { uint32_t v; memcpy(&v, (const void *)(uintptr_t)a, 4); return v; }
static inline uint64_t smo_rd64(uint64_t a) { uint64_t v; memcpy(&v, (const void *)(uintptr_t)a, 8); return v; }
static inline float    smo_rdf (uint64_t a) { float    v; memcpy(&v, (const void *)(uintptr_t)a, 4); return v; }
static inline void smo_wr8 (uint64_t a, uint8_t  v) { memcpy((void *)(uintptr_t)a, &v, 1); }
static inline void smo_wr16(uint64_t a, uint16_t v) { memcpy((void *)(uintptr_t)a, &v, 2); }
static inline void smo_wr32(uint64_t a, uint32_t v) { memcpy((void *)(uintptr_t)a, &v, 4); }
static inline void smo_wr64(uint64_t a, uint64_t v) { memcpy((void *)(uintptr_t)a, &v, 8); }
static inline void smo_wrf (uint64_t a, float    v) { memcpy((void *)(uintptr_t)a, &v, 4); }
/* A NUL-terminated guest string (char *) copied into buf (at most size-1 bytes). Returns buf. */
static inline char *smo_rdstr(uint64_t a, char *buf, size_t size) {
    size_t i = 0;
    if (size == 0) return buf;
    for (; a && i + 1 < size; i++) { buf[i] = (char)smo_rd8(a + i); if (!buf[i]) break; }
    buf[i < size ? i : size - 1] = 0;
    return buf;
}

#ifdef __cplusplus
}
#endif
#endif
