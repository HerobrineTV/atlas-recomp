/* modapi.c - PC port: code mods (modding/include/smo_modapi.h, docs/modding/).
 *
 * LOADING. The launcher puts the enabled code mods into SMO_MODS, "<id>|<folder>;<id>|<folder>;..." in load order. Before
 * the game's code runs (boot.c, after smo_fast_install) each <folder>\plugin.dll is loaded and its smo_mod_init(api, mod)
 * is called; hooks can only be installed then.
 *
 * HOOKS. A game function is the lifted C function f (fn_table). Lifted functions reach each other three ways: a direct
 * `call rel32`, a tail call `jmp rel32` (both inside the game DLL's code) and call_indirect (virtual calls, function
 * pointers: hostrt.c's hash table). The first hook on f
 *   - makes an ENTRY stub within 2 GB of the game DLL: `jmp [rip]` + an 8-byte target, at first f;
 *   - points every call rel32 / jmp rel32 whose target is f (found inside the functions the DLL's unwind table lists) at
 *     the entry stub, and the hash table's entry of f's guest address at it as well.
 * Every hook adds a THUNK `mov rdx, <previous target>; mov rax, <hook>; jmp rax` and makes it the entry stub's target:
 * the hook gets (c, original) with original = the previous target (f itself for the first hook). f stays untouched, so
 * `original` always runs the game's own code at the end of the chain. The stub and thunk pages are made read + execute
 * once loading is done.
 *
 * SYMBOLS. build/functions/main_functions.tsv (tools/extract/functions.py: start, end, ..., symbol) relative to the exe
 * (..\functions\), the game's own mangled names; main is mapped at GUEST_BASE.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdarg.h>
#include <stddef.h>
#include <windows.h>
#include "runtime.h"
#include "hostrt.h"
#include "../modding/include/smo_modapi.h"

_Static_assert(offsetof(Ctx, x) == offsetof(SmoCtx, x), "SmoCtx.x must match Ctx.x");
_Static_assert(offsetof(Ctx, v) == offsetof(SmoCtx, v), "SmoCtx.v must match Ctx.v");
_Static_assert(offsetof(Ctx, N) == offsetof(SmoCtx, N), "SmoCtx.N must match Ctx.N");
_Static_assert(offsetof(Ctx, tpidr) == offsetof(SmoCtx, tpidr), "SmoCtx.tpidr must match Ctx.tpidr");

int hostrt_redirect_guest_fn(uint64_t addr, void (*fn)(Ctx *));    /* hostrt.c */
void (*hostrt_lifted_fn(uint64_t addr))(Ctx *);                     /* hostrt.c */
void *display_hwnd(void);                                           /* display.c */
long long display_frames(void);                                     /* display.c */

#define MAXMODS 64
#define MAXHOOKS 512
#define MAXCB 128

typedef struct { SmoModInfo info; char id[64], name[128], version[32], dir[MAX_PATH]; HMODULE dll; int ok; } Mod;
static Mod g_mods[MAXMODS];
static int g_nmods, g_installing;

/* ---------------------------------------------------------------- symbols */
typedef struct { uint64_t addr, end; char *name; } Sym;
static Sym *g_sym_by_name, *g_sym_by_addr;
static int g_nsym, g_sym_loaded;
static int cmp_name(const void *a, const void *b) { return strcmp(((const Sym *)a)->name, ((const Sym *)b)->name); }
static int cmp_addr(const void *a, const void *b) { uint64_t x = ((const Sym *)a)->addr, y = ((const Sym *)b)->addr; return x < y ? -1 : x > y; }
static void sym_load(void) {
    if (g_sym_loaded) return;
    g_sym_loaded = 1;
    char exe[MAX_PATH], path[MAX_PATH];
    GetModuleFileNameA(NULL, exe, sizeof exe);
    char *s = strrchr(exe, '\\'); if (s) *s = 0;
    snprintf(path, sizeof path, "%s\\..\\functions\\main_functions.tsv", exe);
    FILE *f = fopen(path, "rb");
    if (!f) { printf("modapi: %s not found: symbol names cannot be looked up (hooks by address still work)\n", path); return; }
    int cap = 1 << 17;
    g_sym_by_name = malloc(sizeof(Sym) * cap);
    char line[2048];
    int first = 1;
    while (fgets(line, sizeof line, f)) {
        if (first) { first = 0; continue; }                         /* the header line */
        char *col[9] = {0}; int n = 0;
        for (char *p = line; n < 9; ) { col[n++] = p; char *t = strchr(p, '\t'); if (!t) break; *t = 0; p = t + 1; }
        if (n < 6) continue;
        char *name = col[5];                                 /* else the name from the class info (nerve execute functions) */
        if ((!name[0] || name[0] == '\r' || name[0] == '\n') && n >= 9) name = col[8];
        for (char *p = name; *p; p++) if (*p == '\r' || *p == '\n') { *p = 0; break; }
        if (!name[0]) continue;
        for (char *nm = name; nm; ) {                     /* "C1name|C2name": one function, every name finds it */
            char *bar = strchr(nm, '|'); if (bar) *bar = 0;
            if (g_nsym == cap) { cap *= 2; g_sym_by_name = realloc(g_sym_by_name, sizeof(Sym) * cap); }
            g_sym_by_name[g_nsym].addr = GUEST_BASE + strtoull(col[0], NULL, 16);
            g_sym_by_name[g_nsym].end = GUEST_BASE + strtoull(col[1], NULL, 16);
            g_sym_by_name[g_nsym].name = _strdup(nm);
            g_nsym++;
            nm = bar ? bar + 1 : NULL;
        }
    }
    fclose(f);
    g_sym_by_addr = malloc(sizeof(Sym) * (g_nsym ? g_nsym : 1));
    memcpy(g_sym_by_addr, g_sym_by_name, sizeof(Sym) * g_nsym);
    qsort(g_sym_by_name, g_nsym, sizeof(Sym), cmp_name);
    qsort(g_sym_by_addr, g_nsym, sizeof(Sym), cmp_addr);
    printf("modapi: %d function names of the game loaded\n", g_nsym);
}
static uint64_t api_symbol(const char *name) {
    sym_load();
    if (!name || !g_nsym) return 0;
    Sym key = {0, 0, (char *)name};
    Sym *r = bsearch(&key, g_sym_by_name, g_nsym, sizeof(Sym), cmp_name);
    return r ? r->addr : 0;
}
static const char *api_symbol_at(uint64_t a, uint64_t *off) {
    sym_load();
    int lo = 0, hi = g_nsym - 1, best = -1;
    while (lo <= hi) { int mid = (lo + hi) / 2; if (g_sym_by_addr[mid].addr <= a) { best = mid; lo = mid + 1; } else hi = mid - 1; }
    if (best < 0 || a >= g_sym_by_addr[best].end) { if (off) *off = 0; return NULL; }
    if (off) *off = a - g_sym_by_addr[best].addr;
    return g_sym_by_addr[best].name;
}

/* ---------------------------------------------------------------- logging, notify */
static void api_log(const SmoModInfo *mod, const char *fmt, ...) {
    char buf[2048];
    va_list ap; va_start(ap, fmt); vsnprintf(buf, sizeof buf, fmt, ap); va_end(ap);
    size_t n = strlen(buf); while (n && (buf[n - 1] == '\n' || buf[n - 1] == '\r')) buf[--n] = 0;
    printf("[mod %s] %s\n", mod && mod->id ? mod->id : "?", buf);
    fflush(stdout);
}
static volatile LONG64 g_notify_until;
static void api_notify(const SmoModInfo *mod, const char *text, float seconds) {
    api_log(mod, "%s", text ? text : "");
    HWND h = (HWND)display_hwnd();
    if (!h || !text) return;
    wchar_t w[512]; char full[600];
    snprintf(full, sizeof full, "Atlas Recomp  -  %s", text);
    MultiByteToWideChar(CP_UTF8, 0, full, -1, w, 512);
    SetWindowTextW(h, w);
    g_notify_until = (LONG64)GetTickCount64() + (LONG64)(seconds > 0 ? seconds * 1000.0f : 3000.0f);
}

/* ---------------------------------------------------------------- memory */
static int api_readable(uint64_t a, size_t size) {
    while (size) {
        MEMORY_BASIC_INFORMATION mi;
        if (!VirtualQuery((void *)(uintptr_t)a, &mi, sizeof mi) || mi.State != MEM_COMMIT) return 0;
        if (mi.Protect & (PAGE_NOACCESS | PAGE_GUARD)) return 0;
        if (!(mi.Protect & (PAGE_READONLY | PAGE_READWRITE | PAGE_WRITECOPY | PAGE_EXECUTE_READ | PAGE_EXECUTE_READWRITE | PAGE_EXECUTE_WRITECOPY))) return 0;
        uint64_t end = (uint64_t)(uintptr_t)mi.BaseAddress + mi.RegionSize;
        if (end - a >= size) return 1;
        size -= (size_t)(end - a); a = end;
    }
    return 1;
}

/* ---------------------------------------------------------------- hooks */
typedef struct { uint64_t addr; void (*lifted)(Ctx *); uint8_t *entry; void *top; int sites; } Hook;
static Hook g_hooks[MAXHOOKS];
static int g_nhooks;
static uint8_t *g_near, *g_far;          /* stub pages: near the game DLL (entries), anywhere (thunks) */
static size_t g_near_used, g_far_used;
#define POOL 0x10000

static uint8_t *alloc_near(const void *where) {
    uintptr_t base = (uintptr_t)where & ~(uintptr_t)0xFFFF;
    for (uintptr_t d = 0x10000; d < 0x7ff00000; d += 0x10000)
        for (int s = 0; s < 2; s++) {
            uintptr_t a = s ? base + d : base - d;
            if (!s && base < d) continue;
            void *m = VirtualAlloc((void *)a, POOL, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
            if (m) return m;
        }
    return NULL;
}
/* Points every call rel32 (E8) / jmp rel32 (E9) whose target is `from`, in the module's code, at `to`. Returns how
 * many. */
static int retarget_range(uint8_t *b, uint8_t *e, const uint8_t *from, const uint8_t *to) {
    int n = 0;
    for (uint8_t *q = b; q + 5 <= e; q++) {
        if (q[0] != 0xE8 && q[0] != 0xE9) continue;
        int32_t rel; memcpy(&rel, q + 1, 4);
        if (q + 5 + rel != from) continue;
        int64_t nrel = to - (q + 5);
        if (nrel != (int32_t)nrel) continue;
        DWORD old;
        if (!VirtualProtect(q + 1, 4, PAGE_EXECUTE_READWRITE, &old)) continue;
        int32_t r32 = (int32_t)nrel; memcpy(q + 1, &r32, 4);
        VirtualProtect(q + 1, 4, old, &old);
        n++;
    }
    return n;
}
/* The exception directory lists the functions with a stack frame. A small one that only sets a register and jumps on
 * (GameDataFunction::addCoinCollect -> GameDataFile::addCoinCollect) is not in it: it lies in the gap before the next. */
static int retarget_calls(const uint8_t *from, const uint8_t *to) {
    HMODULE m = NULL;
    if (!GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT, (LPCSTR)from, &m) || !m) return 0;
    uint8_t *img = (uint8_t *)m;
    IMAGE_NT_HEADERS64 *nt = (IMAGE_NT_HEADERS64 *)(img + ((IMAGE_DOS_HEADER *)img)->e_lfanew);
    IMAGE_DATA_DIRECTORY ex = nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_EXCEPTION];
    RUNTIME_FUNCTION *rf = (RUNTIME_FUNCTION *)(img + ex.VirtualAddress);
    int nrf = (int)(ex.Size / sizeof *rf), n = 0;
    IMAGE_SECTION_HEADER *sc = IMAGE_FIRST_SECTION(nt);
    for (int k = 0; k < nt->FileHeader.NumberOfSections; k++) {
        if (!(sc[k].Characteristics & IMAGE_SCN_MEM_EXECUTE)) continue;
        uint32_t at = sc[k].VirtualAddress, end = at + sc[k].Misc.VirtualSize;
        for (int i = 0; i < nrf; i++) {                     /* sorted by address */
            uint32_t b = rf[i].BeginAddress, e = rf[i].EndAddress;
            if (b < sc[k].VirtualAddress || b >= end) continue;
            if (b > at) n += retarget_range(img + at, img + b, from, to);
            n += retarget_range(img + b, img + e, from, to);
            if (e > at) at = e;
        }
        if (at < end) n += retarget_range(img + at, img + end, from, to);
    }
    FlushInstructionCache(GetCurrentProcess(), NULL, 0);
    return n;
}
static int api_hook(const SmoModInfo *mod, uint64_t addr, SmoHookFn fn) {
    if (!g_installing) { api_log(mod, "hook %llx: too late, hooks are only installed in smo_mod_init", (unsigned long long)addr); return -2; }
    void (*lifted)(Ctx *) = hostrt_lifted_fn(addr);
    if (!lifted || !fn) { api_log(mod, "hook %llx: no game function starts there", (unsigned long long)addr); return -1; }
    Hook *h = NULL;
    for (int i = 0; i < g_nhooks; i++) if (g_hooks[i].addr == addr) h = &g_hooks[i];
    if (!h) {
        if (g_nhooks == MAXHOOKS) return -3;
        if (!g_near) g_near = alloc_near((const void *)lifted);
        if (!g_far) g_far = VirtualAlloc(NULL, POOL, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
        if (!g_near || !g_far || g_near_used + 16 > POOL) { api_log(mod, "hook %llx: no memory for the jump", (unsigned long long)addr); return -3; }
        h = &g_hooks[g_nhooks++];
        h->addr = addr; h->lifted = lifted; h->top = (void *)lifted;
        h->entry = g_near + g_near_used; g_near_used += 16;
        static const uint8_t jmp_abs[6] = {0xFF, 0x25, 0, 0, 0, 0};          /* jmp [rip + 0], the 8-byte target follows */
        memcpy(h->entry, jmp_abs, 6); memcpy(h->entry + 6, &h->top, 8);
        h->sites = retarget_calls((const uint8_t *)lifted, h->entry);
        hostrt_redirect_guest_fn(addr, (void (*)(Ctx *))h->entry);
    }
    if (g_far_used + 32 > POOL) return -3;
    uint8_t *t = g_far + g_far_used; g_far_used += 32;
    void *prev = h->top, *cb = (void *)fn;
    t[0] = 0x48; t[1] = 0xBA; memcpy(t + 2, &prev, 8);                  /* mov rdx, prev */
    t[10] = 0x48; t[11] = 0xB8; memcpy(t + 12, &cb, 8);                 /* mov rax, hook */
    t[20] = 0xFF; t[21] = 0xE0;                                         /* jmp rax */
    h->top = t;
    memcpy(h->entry + 6, &h->top, 8);
    uint64_t off; const char *nm = api_symbol_at(addr, &off);
    api_log(mod, "hooked %s (%llx): %d direct call sites, indirect calls too", nm ? nm : "?", (unsigned long long)addr, h->sites);
    return 0;
}
/* exefs.c: a game function replaced as a whole by another lifted function (a converted exefs mod's patched copy of it):
 * every caller goes to fn, which does not chain to the original. Only while code mods are being installed. */
int modapi_replace(uint64_t addr, void (*fn)(Ctx *)) {
    if (!g_installing) return -2;
    void (*lifted)(Ctx *) = hostrt_lifted_fn(addr);
    if (!lifted || !fn) return -1;
    Hook *h = NULL;
    for (int i = 0; i < g_nhooks; i++) if (g_hooks[i].addr == addr) h = &g_hooks[i];
    if (!h) {
        if (g_nhooks == MAXHOOKS) return -3;
        if (!g_near) g_near = alloc_near((const void *)lifted);
        if (!g_near || g_near_used + 16 > POOL) return -3;
        h = &g_hooks[g_nhooks++];
        h->addr = addr; h->lifted = lifted;
        h->entry = g_near + g_near_used; g_near_used += 16;
        static const uint8_t jmp_abs[6] = {0xFF, 0x25, 0, 0, 0, 0};
        memcpy(h->entry, jmp_abs, 6);
        h->top = (void *)fn; memcpy(h->entry + 6, &h->top, 8);
        h->sites = retarget_calls((const uint8_t *)lifted, h->entry);
        hostrt_redirect_guest_fn(addr, (void (*)(Ctx *))h->entry);
    } else { h->top = (void *)fn; memcpy(h->entry + 6, &h->top, 8); }        /* hooks on it before: replaced (exefs mods load first) */
    return 0;
}
void modapi_begin_install(void) { g_installing = 1; }      /* exefs.c loads before the code mods; modapi_load ends the installing */
static int api_hook_symbol(const SmoModInfo *mod, const char *name, SmoHookFn fn) {
    uint64_t a = api_symbol(name);
    if (!a) { api_log(mod, "hook: no game function named %s", name ? name : "(null)"); return -1; }
    return api_hook(mod, a, fn);
}
static void api_call(SmoCtx *c, uint64_t addr) { call_indirect((Ctx *)c, addr); }

/* ---------------------------------------------------------------- callbacks */
typedef struct { const SmoModInfo *mod; void *fn; void *user; } Cb;
static Cb g_frame_cb[MAXCB], g_input_cb[MAXCB], g_exit_cb[MAXCB];
static int g_nframe, g_ninput, g_nexit;
static int add_cb(Cb *list, int *n, const SmoModInfo *mod, void *fn, void *user) {
    if (!fn || *n >= MAXCB) return -1;
    list[*n].mod = mod; list[*n].fn = fn; list[*n].user = user; (*n)++;
    return 0;
}
static int api_on_frame(const SmoModInfo *m, void (*cb)(uint64_t, void *), void *u) { return add_cb(g_frame_cb, &g_nframe, m, (void *)cb, u); }
static int api_on_input(const SmoModInfo *m, void (*cb)(int, SmoPad *, void *), void *u) { return add_cb(g_input_cb, &g_ninput, m, (void *)cb, u); }
static int api_on_exit(const SmoModInfo *m, void (*cb)(void *), void *u) { return add_cb(g_exit_cb, &g_nexit, m, (void *)cb, u); }

void modapi_frame_tick(void) {
    static long long last = -1;
    if (g_notify_until && (LONG64)GetTickCount64() > g_notify_until) {
        g_notify_until = 0;
        HWND h = (HWND)display_hwnd();
        if (h) SetWindowTextW(h, L"Super Mario Odyssey");
    }
    if (!g_nframe) return;
    long long f = display_frames();
    if (f == last) return;
    last = f;
    for (int i = 0; i < g_nframe; i++) ((void (*)(uint64_t, void *))g_frame_cb[i].fn)((uint64_t)f, g_frame_cb[i].user);
}
int modapi_input(int player, uint64_t *buttons, int *lx, int *ly, int *rx, int *ry) {
    if (!g_ninput) return 0;
    SmoPad p;
    p.buttons = *buttons & 0xFFFF; p.lx = *lx; p.ly = *ly; p.rx = *rx; p.ry = *ry;
    for (int i = 0; i < g_ninput; i++) ((void (*)(int, SmoPad *, void *))g_input_cb[i].fn)(player, &p, g_input_cb[i].user);
    *buttons = (*buttons & ~0xFFFFull) | (p.buttons & 0xFFFF);
    #define CL(v) ((v) > SMO_STICK_MAX ? SMO_STICK_MAX : (v) < -SMO_STICK_MAX ? -SMO_STICK_MAX : (v))
    *lx = CL(p.lx); *ly = CL(p.ly); *rx = CL(p.rx); *ry = CL(p.ry);
    #undef CL
    return 1;
}
void modapi_exit(void) {
    static LONG done;
    if (InterlockedExchange(&done, 1)) return;
    for (int i = 0; i < g_nexit; i++) ((void (*)(void *))g_exit_cb[i].fn)(g_exit_cb[i].user);
}

/* ---------------------------------------------------------------- loading */
static const SmoApi g_api = {
    SMO_MODAPI_VERSION, sizeof(SmoApi), "1.0.0", GUEST_BASE,
    api_log, api_symbol, api_symbol_at, api_hook, api_hook_symbol, api_call,
    api_on_frame, api_on_input, api_on_exit, api_readable, api_notify,
};
static void json_str(const char *text, const char *key, char *out, size_t cap) {      /* "key": "value" of a small mod.json */
    char pat[64]; snprintf(pat, sizeof pat, "\"%s\"", key);
    const char *p = strstr(text, pat);
    if (!p) return;
    p = strchr(p + strlen(pat), ':'); if (!p) return;
    p = strchr(p, '"'); if (!p) return;
    p++;
    size_t i = 0;
    for (; *p && *p != '"' && i + 1 < cap; p++) { if (*p == '\\' && p[1]) p++; out[i++] = *p; }
    out[i] = 0;
}
static void install_end(void) {                   /* the hook pages become read + execute */
    DWORD old;
    g_installing = 0;
    if (g_near) VirtualProtect(g_near, POOL, PAGE_EXECUTE_READ, &old);
    if (g_far) VirtualProtect(g_far, POOL, PAGE_EXECUTE_READ, &old);
    FlushInstructionCache(GetCurrentProcess(), NULL, 0);
}
void modapi_load(void) {
    const char *e = getenv("SMO_MODS");
    if (!e || !e[0]) { install_end(); return; }        /* converted exefs mods (exefs.c) may have installed replacements */
    char *list = _strdup(e);
    g_installing = 1;
    for (char *tok = strtok(list, ";"); tok && g_nmods < MAXMODS; tok = strtok(NULL, ";")) {
        char *bar = strchr(tok, '|');
        if (!bar) continue;
        *bar = 0;
        Mod *m = &g_mods[g_nmods];
        memset(m, 0, sizeof *m);
        snprintf(m->id, sizeof m->id, "%s", tok);
        snprintf(m->dir, sizeof m->dir, "%s", bar + 1);
        snprintf(m->name, sizeof m->name, "%s", m->id);
        snprintf(m->version, sizeof m->version, "?");
        char path[MAX_PATH];
        snprintf(path, sizeof path, "%s\\mod.json", m->dir);
        FILE *f = fopen(path, "rb");
        if (f) { char buf[8192]; size_t n = fread(buf, 1, sizeof buf - 1, f); buf[n] = 0; fclose(f); json_str(buf, "name", m->name, sizeof m->name); json_str(buf, "version", m->version, sizeof m->version); }
        m->info.id = m->id; m->info.name = m->name; m->info.version = m->version; m->info.dir = m->dir;
        snprintf(path, sizeof path, "%s\\plugin.dll", m->dir);
        if (GetFileAttributesA(path) == INVALID_FILE_ATTRIBUTES) continue;      /* a content-only mod: nothing to load */
        g_nmods++;
        SetDllDirectoryA(m->dir);                                               /* the plugin's own DLLs beside it */
        m->dll = LoadLibraryA(path);
        SetDllDirectoryA(NULL);
        if (!m->dll) { printf("modapi: %s: plugin.dll cannot be loaded (error %lu)\n", m->id, GetLastError()); continue; }
        SmoModInitFn init = (SmoModInitFn)(void *)GetProcAddress(m->dll, "smo_mod_init");
        if (!init) { printf("modapi: %s: plugin.dll has no smo_mod_init export\n", m->id); FreeLibrary(m->dll); m->dll = NULL; continue; }
        int hooks_before = g_nhooks;
        int r = init(&g_api, &m->info);
        m->ok = r == 0;
        printf("modapi: %s \"%s\" %s: %s\n", m->id, m->name, m->version, m->ok ? "loaded" : "smo_mod_init failed (its hooks, if any, stay)");
        (void)hooks_before;
    }
    install_end();
    printf("modapi: %d code mod(s), %d game function(s) hooked\n", g_nmods, g_nhooks);
    free(list);
}

/* coop_save.c and other parts of the runtime: a chaining hook on a game function by its name, as a code mod's
 * hook_symbol (fn gets the original to call). Only while hooks are installed (boot, before modapi_load). */
int modapi_hook_name(const char *name, void (*fn)(Ctx *c, void (*original)(Ctx *c))) {
    uint64_t a = api_symbol(name);
    if (!a) { printf("hook: no game function named %s\n", name); return -1; }
    return api_hook(NULL, a, (SmoHookFn)fn);
}
uint64_t modapi_symbol(const char *name) { return api_symbol(name); }      /* a game function's address by its name */
