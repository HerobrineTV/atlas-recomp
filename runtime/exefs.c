/* exefs.c - PC port: converted exefs mods (Starlight-style: an extra module subsdkN plus an IPS patch of main), made by
 * tools/exefs/convert.py into <mod>\exefs\: exefs.dll (the module lifted to C at its console address, and the game
 * functions the patch changed, lifted again from the patched main), module.elf (the module's image) and, when the patch
 * also changes bytes outside functions, main_patches.bin.
 *
 * SMO_EXEFS = "<id>|<folder>;..." (the launcher sets it for the enabled converted mods). At start (boot.c, before the
 * code mods):
 *   1. exefs.dll is loaded and bound (exefs_shim.c): it gets the runtime's call_indirect, host_import, import_lookup ...
 *   2. module.elf's loadable segments are mapped at the module's console address (right after main and subsdk0 for
 *      subsdk1: 0x7102c63000 on 1.0.0), the rest of its last segment zeroed (.bss)
 *   3. its relocations are applied: RELATIVE = base + addend; a symbol of the module itself = base + value; a symbol of
 *      the game = its guest address (resolved by the converter from main's symbols); anything else = a host function
 *      address (HOSTFN_BASE) for the runtime's import handler of that name
 *   4. call_indirect sends addresses inside the module to its lifted functions (exefs_call_indirect)
 *   5. every game function the patch changed is replaced by its lifted patched copy (modapi_replace: direct, tail and
 *      indirect calls)
 * After main's static constructors (boot.c), the module's own initialisers run (DT_INIT, then DT_INIT_ARRAY), as the
 * console's loader runs them before the game's main function. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <windows.h>
#include "runtime.h"
#include "hostrt.h"
#include "sdklift.h"

typedef void (*ExImportFn)(Ctx *);
typedef struct {
    void (*call_indirect)(Ctx *, uint64_t);
    void (*host_import)(Ctx *, int);
    void (*guest_trap)(const char *, uint64_t);
    void (*guest_unimpl)(uint64_t, uint32_t, const char *);
    void (*guest_svc)(Ctx *, uint32_t);
    void (*stx_diag)(Ctx *, uint64_t, uint64_t, uint64_t, uint64_t, int);
    ExImportFn (*import_lookup)(const char *name);
} ExefsHost;
typedef struct {
    uint64_t base;
    const FnEntry *sub_fns; int sub_count;
    const DynSym *sub_syms; int sub_sym_count;
    const uint64_t *sub_sym_addr;
    const FnEntry *pm_fns; int pm_count;
} ExefsInfo;
typedef void (*ExefsBindFn)(const ExefsHost *, ExefsInfo *);

int modapi_replace(uint64_t addr, void (*fn)(Ctx *));      /* modapi.c */
void modapi_begin_install(void);

#define MAXMODS 8
static struct { char id[64]; ExefsInfo in; uint64_t size; uint64_t init, init_array, init_array_n; } g_mods[MAXMODS];
static int g_nmods;

/* A mod imports what its SDK headers name, which is not always what the game imports: look in every table the
 * runtime registered (not only the game's imports), then under the name the runtime knows the same function by. */
static ExImportFn exefs_lookup(const char *name) {
    static const char *const alias[][2] = {
        {"_ZdlPvm", "_ZdlPv"}, {"_ZdaPvm", "_ZdaPv"},                                 /* sized delete: the size is a hint */
        {"_ZN2nn6socket8InetAtonEPKcP7in_addr", "_ZN2nn6socket8InetAtonEPKcPNS0_6InAddrE"},
        {"_ZN2nn6socket8InetNtoaE7in_addr", "_ZN2nn6socket8InetNtoaENS0_6InAddrE"},
    };
    ExImportFn f = import_lookup(name);
    if (!f) f = handler_by_name(name);
    for (size_t i = 0; !f && i < sizeof alias / sizeof alias[0]; i++)
        if (!strcmp(name, alias[i][0])) { f = import_lookup(alias[i][1]); if (!f) f = handler_by_name(alias[i][1]); }
    return f;
}

static void missing_import(Ctx *c) { guest_trap(c->in_import ? c->in_import : "exefs mod: a function the runtime does not have", c->x[30]); }

int exefs_call_indirect(Ctx *c, uint64_t addr) {
    for (int m = 0; m < g_nmods; m++) {
        ExefsInfo *in = &g_mods[m].in;
        if (addr - in->base >= g_mods[m].size) continue;
        int lo = 0, hi = in->sub_count - 1;
        while (lo <= hi) {
            int mid = (lo + hi) / 2;
            if (in->sub_fns[mid].addr == addr) { in->sub_fns[mid].fn(c); return 1; }
            if (in->sub_fns[mid].addr < addr) lo = mid + 1; else hi = mid - 1;
        }
        guest_trap("exefs mod: indirect call into the mod's module where no function starts", addr);
        return 1;
    }
    return 0;
}

static unsigned char *read_file(const char *path, size_t *n) {
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;
    fseek(f, 0, SEEK_END); *n = (size_t)ftell(f); fseek(f, 0, SEEK_SET);
    unsigned char *d = malloc(*n ? *n : 1);
    if (d && fread(d, 1, *n, f) != *n) { free(d); d = NULL; }
    fclose(f);
    return d;
}

/* maps module.elf at in->base and applies its relocations; 0 on success */
static int map_module(int m, const char *dir) {
    ExefsInfo *in = &g_mods[m].in;
    char path[MAX_PATH];
    snprintf(path, sizeof path, "%s\\module.elf", dir);
    size_t n = 0;
    unsigned char *e = read_file(path, &n);
    if (!e || n < 64 || memcmp(e, "\x7f" "ELF", 4)) { printf("exefs: %s: module.elf missing or not an ELF\n", g_mods[m].id); free(e); return -1; }
    uint64_t phoff; uint16_t phnum;
    memcpy(&phoff, e + 0x20, 8); memcpy(&phnum, e + 0x38, 2);
    uint64_t top = 0, dyn = 0;
    for (int i = 0; i < phnum; i++) {
        const unsigned char *ph = e + phoff + (size_t)i * 56;
        uint32_t type; uint64_t off, vaddr, filesz, memsz;
        memcpy(&type, ph, 4); memcpy(&off, ph + 8, 8); memcpy(&vaddr, ph + 16, 8); memcpy(&filesz, ph + 32, 8); memcpy(&memsz, ph + 40, 8);
        if (type == 1 && vaddr + memsz > top) top = vaddr + memsz;
        if (type == 2) dyn = vaddr;
    }
    uint64_t size = (top + 0xfff) & ~0xfffull;
    /* a reservation starts on a 64 KB boundary (the module's base is only page aligned: 0x...c63000), so reserve from
     * there; the few pages below the module stay unused */
    uint64_t lo = in->base & ~0xffffull;
    void *mem = VirtualAlloc((void *)(uintptr_t)lo, (SIZE_T)(in->base - lo + size), MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
    if (mem != (void *)(uintptr_t)lo) {
        MEMORY_BASIC_INFORMATION mi;
        if (VirtualQuery((void *)(uintptr_t)in->base, &mi, sizeof mi))
            printf("exefs: %llx: region %p+%llx state %lx type %lx, allocation base %p (main image ends %llx)\n",
                   (unsigned long long)in->base, mi.BaseAddress, (unsigned long long)mi.RegionSize, mi.State, mi.Type,
                   mi.AllocationBase, (unsigned long long)(GUEST_BASE + GUEST_IMAGE_SIZE));
        printf("exefs: %s: cannot map the module at %llx (%llu KB taken?)\n", g_mods[m].id, (unsigned long long)in->base, (unsigned long long)(size >> 10)); free(e); return -1; }
    for (int i = 0; i < phnum; i++) {
        const unsigned char *ph = e + phoff + (size_t)i * 56;
        uint32_t type; uint64_t off, vaddr, filesz;
        memcpy(&type, ph, 4); memcpy(&off, ph + 8, 8); memcpy(&vaddr, ph + 16, 8); memcpy(&filesz, ph + 32, 8);
        if (type == 1 && off + filesz <= n) memcpy((void *)(uintptr_t)(in->base + vaddr), e + off, (size_t)filesz);
    }
    free(e);
    g_mods[m].size = size;
    /* the dynamic section, read from the mapped image */
    uint64_t rela = 0, relasz = 0, jmprel = 0, pltrelsz = 0, symtab = 0, strtab = 0;
    for (uint64_t p = in->base + dyn; dyn; p += 16) {
        int64_t tag = (int64_t)rd64(p); uint64_t val = rd64(p + 8);
        if (tag == 0) break;
        switch (tag) {
        case 7: rela = val; break;  case 8: relasz = val; break;  case 23: jmprel = val; break;  case 2: pltrelsz = val; break;
        case 6: symtab = val; break;  case 5: strtab = val; break;  case 12: g_mods[m].init = val; break;
        case 25: g_mods[m].init_array = val; break;  case 27: g_mods[m].init_array_n = val / 8; break;
        }
    }
    int rel = 0, game = 0, host = 0, own = 0, unknown = 0;
    for (int pass = 0; pass < 2; pass++) {
        uint64_t tab = pass ? jmprel : rela, sz = pass ? pltrelsz : relasz;
        for (uint64_t o = 0; tab && o + 24 <= sz; o += 24) {
            uint64_t off = rd64(in->base + tab + o), info = rd64(in->base + tab + o + 8);
            int64_t add = (int64_t)rd64(in->base + tab + o + 16);
            uint32_t type = (uint32_t)info, sym = (uint32_t)(info >> 32);
            uint64_t at = in->base + off;
            if (type == 1027) { wr64(at, in->base + (uint64_t)add); rel++; continue; }       /* R_AARCH64_RELATIVE */
            if (type != 1025 && type != 1026 && type != 257) { unknown++; continue; }           /* GLOB_DAT, JUMP_SLOT, ABS64 */
            uint64_t s = symtab + (uint64_t)sym * 24, value = rd64(in->base + s + 8);
            uint16_t shndx = rd16(in->base + s + 6);
            const char *name = (const char *)(uintptr_t)(in->base + strtab + rd32(in->base + s));
            uint64_t v;
            if (shndx) { v = in->base + value; own++; }
            else if ((int)sym < in->sub_sym_count && in->sub_sym_addr[sym]) { v = in->sub_sym_addr[sym]; game++; }
            else {
                ExImportFn f = exefs_lookup(name);
                uint64_t sdk = f ? 0 : sdk_symbol(name);           /* the SDK's own (lifted) code, e.g. nn::swkbd's config */
                if (sdk) {
                    if ((int)sym < in->sub_sym_count) ((uint64_t *)in->sub_sym_addr)[sym] = sdk;   /* calls through host_import too */
                    wr64(at, sdk + (type == 257 ? (uint64_t)add : 0)); game++;
                    continue;
                }
                if (!f) printf("exefs: %s: \"%s\" is neither in the game nor in the runtime (calling it stops the game)\n", g_mods[m].id, name);
                v = hostfn_address(name, f ? f : missing_import); host++;
            }
            wr64(at, v + (type == 257 ? (uint64_t)add : 0));
        }
    }
    printf("exefs: %s: module at %llx (%llu KB), %d functions; relocations: %d relative, %d own, %d game, %d host%s\n", g_mods[m].id,
           (unsigned long long)in->base, (unsigned long long)(size >> 10), in->sub_count, rel, own, game, host, unknown ? " (some of an unknown type, left alone)" : "");
    return 0;
}

/* main_patches.bin: (u32 offset in main, u32 length, bytes)... the IPS bytes, also written into the game's image */
static void apply_main_patches(int m, const char *dir) {
    char path[MAX_PATH];
    snprintf(path, sizeof path, "%s\\main_patches.bin", dir);
    size_t n = 0;
    unsigned char *d = read_file(path, &n);
    if (!d) return;
    int count = 0;
    for (size_t p = 0; p + 8 <= n; ) {
        uint32_t off, len; memcpy(&off, d + p, 4); memcpy(&len, d + p + 4, 4); p += 8;
        if (p + len > n) break;
        void *at = (void *)(uintptr_t)(GUEST_BASE + off);
        DWORD old;
        if (VirtualProtect(at, len, PAGE_READWRITE, &old)) { memcpy(at, d + p, len); VirtualProtect(at, len, old, &old); count++; }
        p += len;
    }
    free(d);
    printf("exefs: %s: %d patch(es) written into the game's image\n", g_mods[m].id, count);
}

/* ---------------------------------------------------------------- the mod's buttons (keybinds.ini)
 * A Switch mod reads buttons through the game's al::isPad{Hold,Trigger,Release}<Button>(int port). tools/exefs/convert.py
 * lists the ones it uses in exefs/keybinds.ini, [keybinds] <BUTTON> = <what it reads instead>:
 *   another Pro Controller button (A B X Y L R ZL ZR PLUS MINUS UP DOWN LEFT RIGHT STICK_L STICK_R): the game's
 *   function for that button; key:<KEY> (a key as in controllers.ini): the keyboard key, held / pressed / let go.
 * Applied by rewriting the module's import table before its relocations, so its PLT and GOT get the new targets. */
int hid_keyboard_key_down(int vk);                 /* nnhid.c */
int nnpad_parse_key(const char *name);             /* nnpad_sdl.c */
static const char *const k_btn_pro[] = {"A", "B", "X", "Y", "L", "R", "ZL", "ZR", "PLUS", "MINUS", "UP", "DOWN", "LEFT", "RIGHT", "STICK_L", "STICK_R"};
static const char *const k_btn_game[] = {"A", "B", "X", "Y", "L", "R", "ZL", "ZR", "Plus", "Minus", "Up", "Down", "Left", "Right", "PressLeftStick", "PressRightStick"};
#define MAXKEYSLOTS 32
static struct { int vk, kind, cur, prev; ULONGLONG at; } g_keyslot[MAXKEYSLOTS];      /* kind 0 hold, 1 trigger, 2 release */
static int g_nkeyslots;
static char g_bind_text[MAXMODS * 16][72];         /* "mod: BUTTON -> key E" lines for the F3 key overview */
static int g_nbind_text;
static void keyslot_run(Ctx *c, int i) {
    ULONGLONG now = GetTickCount64();
    if (now - g_keyslot[i].at >= 4) { g_keyslot[i].prev = g_keyslot[i].cur; g_keyslot[i].cur = hid_keyboard_key_down(g_keyslot[i].vk); g_keyslot[i].at = now; }
    int k = g_keyslot[i].kind, cur = g_keyslot[i].cur, prev = g_keyslot[i].prev;
    c->x[0] = k == 0 ? cur : k == 1 ? (cur && !prev) : (!cur && prev);
}
#define KS(n) static void keyslot_##n(Ctx *c) { keyslot_run(c, n); }
KS(0) KS(1) KS(2) KS(3) KS(4) KS(5) KS(6) KS(7) KS(8) KS(9) KS(10) KS(11) KS(12) KS(13) KS(14) KS(15)
KS(16) KS(17) KS(18) KS(19) KS(20) KS(21) KS(22) KS(23) KS(24) KS(25) KS(26) KS(27) KS(28) KS(29) KS(30) KS(31)
static void (*const k_keyslot_fn[MAXKEYSLOTS])(Ctx *) = {keyslot_0, keyslot_1, keyslot_2, keyslot_3, keyslot_4, keyslot_5, keyslot_6, keyslot_7,
    keyslot_8, keyslot_9, keyslot_10, keyslot_11, keyslot_12, keyslot_13, keyslot_14, keyslot_15, keyslot_16, keyslot_17, keyslot_18,
    keyslot_19, keyslot_20, keyslot_21, keyslot_22, keyslot_23, keyslot_24, keyslot_25, keyslot_26, keyslot_27, keyslot_28, keyslot_29,
    keyslot_30, keyslot_31};

static uint64_t main_symbol(const char *name) {
    for (int i = 0; i < dyn_sym_count; i++)
        if (dyn_syms[i].defined && !strcmp(dyn_syms[i].name, name)) return GUEST_BASE + dyn_syms[i].value;
    return 0;
}
static const char *ini_value(const char *ini, const char *key, char *out, size_t cap) {
    const char *p = ini;
    size_t kl = strlen(key);
    while (p && *p) {
        while (*p == ' ' || *p == '\t') p++;
        if (!_strnicmp(p, key, kl) && (p[kl] == ' ' || p[kl] == '=' || p[kl] == '\t')) {
            const char *v = strchr(p, '=');
            const char *eol = strpbrk(p, "\r\n;");
            if (v && (!eol || v < eol)) {
                v++; while (*v == ' ' || *v == '\t') v++;
                size_t n = eol ? (size_t)(eol - v) : strlen(v);
                while (n && (v[n - 1] == ' ' || v[n - 1] == '\t')) n--;
                if (n >= cap) n = cap - 1;
                memcpy(out, v, n); out[n] = 0;
                return out;
            }
        }
        p = strchr(p, '\n'); if (p) p++;
    }
    return NULL;
}
static void apply_keybinds(int m, const char *dir) {
    char path[MAX_PATH];
    snprintf(path, sizeof path, "%s\\keybinds.ini", dir);
    size_t n = 0;
    char *ini = (char *)read_file(path, &n);
    if (!ini) return;
    ini = realloc(ini, n + 1); ini[n] = 0;
    ExefsInfo *in = &g_mods[m].in;
    uint64_t *addr = (uint64_t *)in->sub_sym_addr;
    int changed = 0;
    for (int s = 0; s < in->sub_sym_count; s++) {
        const char *name = in->sub_syms[s].name;
        int len, kind;
        char what[24];
        if (!name || sscanf(name, "_ZN2al%disPad%23[A-Za-z]", &len, what) != 2) continue;
        kind = !strncmp(what, "Hold", 4) ? 0 : !strncmp(what, "Trigger", 7) ? 1 : !strncmp(what, "Release", 7) ? 2 : -1;
        if (kind < 0) continue;
        const char *btn = what + (kind == 0 ? 4 : 7);
        size_t bl = strlen(btn);
        if (bl < 2 || strcmp(btn + bl - 2, "Ei")) continue;               /* the (int port) overload only */
        char gb[24]; snprintf(gb, sizeof gb, "%.*s", (int)(bl - 2), btn);
        int b = -1;
        for (int i = 0; i < 16; i++) if (!strcmp(gb, k_btn_game[i])) b = i;
        if (b < 0) continue;
        char val[48];
        if (!ini_value(ini, k_btn_pro[b], val, sizeof val) || !_stricmp(val, k_btn_pro[b])) continue;
        static const char *const kn[] = {"Hold", "Trigger", "Release"};
        if (!_strnicmp(val, "key:", 4)) {
            int vk = nnpad_parse_key(val + 4);
            if (!vk || g_nkeyslots >= MAXKEYSLOTS) { printf("exefs: %s: keybinds.ini %s = %s: unknown key\n", g_mods[m].id, k_btn_pro[b], val); continue; }
            int k = g_nkeyslots++;
            g_keyslot[k].vk = vk; g_keyslot[k].kind = kind;
            addr[s] = hostfn_address(name, k_keyslot_fn[k]);
            changed++;
        } else {
            int t = -1;
            for (int i = 0; i < 16; i++) if (!_stricmp(val, k_btn_pro[i])) t = i;
            char other[96];
            snprintf(other, sizeof other, "isPad%s%s", kn[kind], k_btn_game[t < 0 ? 0 : t]);
            char full[128]; snprintf(full, sizeof full, "_ZN2al%d%sEi", (int)strlen(other), other);
            uint64_t a = t >= 0 ? main_symbol(full) : 0;
            if (!a) { printf("exefs: %s: keybinds.ini %s = %s: the game has no %s\n", g_mods[m].id, k_btn_pro[b], val, t < 0 ? "such button" : full); continue; }
            addr[s] = a;
            changed++;
        }
    }
    for (int i = 0; i < 16; i++) {                                         /* every line, for the F3 key overview */
        char val[48];
        if (ini_value(ini, k_btn_pro[i], val, sizeof val) && g_nbind_text < (int)(sizeof g_bind_text / sizeof g_bind_text[0]))
            snprintf(g_bind_text[g_nbind_text++], sizeof g_bind_text[0], "%s: %s -> %s", g_mods[m].id, k_btn_pro[i], val);
    }
    if (changed) printf("exefs: %s: %d button read(s) bound anew (keybinds.ini)\n", g_mods[m].id, changed);
    free(ini);
}
int exefs_keybind_lines(const char **out, int max) {
    int n = 0;
    for (int i = 0; i < g_nbind_text && n < max; i++) out[n++] = g_bind_text[i];
    return n;
}

void exefs_load(void) {
    const char *e = getenv("SMO_EXEFS");
    if (!e || !e[0]) return;
    static const ExefsHost host = {call_indirect, host_import, guest_trap, guest_unimpl, guest_svc, stx_diag, exefs_lookup};
    char *list = _strdup(e);
    modapi_begin_install();
    for (char *tok = strtok(list, ";"); tok && g_nmods < MAXMODS; tok = strtok(NULL, ";")) {
        char *bar = strchr(tok, '|');
        if (!bar) continue;
        *bar = 0;
        int m = g_nmods;
        memset(&g_mods[m], 0, sizeof g_mods[m]);
        snprintf(g_mods[m].id, sizeof g_mods[m].id, "%s", tok);
        char dir[MAX_PATH], path[MAX_PATH];
        snprintf(dir, sizeof dir, "%s\\exefs", bar + 1);
        snprintf(path, sizeof path, "%s\\exefs.dll", dir);
        HMODULE dll = LoadLibraryA(path);
        ExefsBindFn bind = dll ? (ExefsBindFn)(void *)GetProcAddress(dll, "exefs_bind") : NULL;
        if (!bind) { printf("exefs: %s: %s cannot be loaded (error %lu)\n", g_mods[m].id, path, GetLastError()); continue; }
        bind(&host, &g_mods[m].in);
        apply_keybinds(m, dir);                    /* before the relocations: they read the import table */
        if (map_module(m, dir)) continue;
        g_nmods++;
        apply_main_patches(m, dir);
        int replaced = 0, failed = 0;
        for (int i = 0; i < g_mods[m].in.pm_count; i++) {
            if (modapi_replace(g_mods[m].in.pm_fns[i].addr, g_mods[m].in.pm_fns[i].fn) == 0) replaced++;
            else { failed++; printf("exefs: %s: the game function at %llx could not be replaced\n", g_mods[m].id, (unsigned long long)g_mods[m].in.pm_fns[i].addr); }
        }
        printf("exefs: %s: %d game function(s) replaced by their patched copies%s\n", g_mods[m].id, replaced, failed ? " (some failed, see above)" : "");
    }
    free(list);
}

/* boot.c, after the game's static constructors: the modules' own initialisers */
void exefs_init(Ctx *c) {
    for (int m = 0; m < g_nmods; m++) {
        uint64_t b = g_mods[m].in.base;
        if (g_mods[m].init) { printf("exefs: %s: DT_INIT %llx\n", g_mods[m].id, (unsigned long long)(b + g_mods[m].init)); call_indirect(c, b + g_mods[m].init); }
        for (uint64_t i = 0; i < g_mods[m].init_array_n; i++) {
            uint64_t fn = rd64(b + g_mods[m].init_array + i * 8);
            if (fn) call_indirect(c, fn);
        }
        printf("exefs: %s: %llu initialiser(s) run\n", g_mods[m].id, (unsigned long long)g_mods[m].init_array_n + (g_mods[m].init ? 1 : 0));
    }
}
