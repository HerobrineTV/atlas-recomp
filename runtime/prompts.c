/* PC port: the game's button prompts follow what the player plays with. The prompts are glyphs of the font DeviceFont80;
 * tools/port/keyfont.py makes a copy of it with the player's keys (SMO_KEYFONT, read by nnfs.c in place of the game's) and
 * prompts.bin beside it: that font and the pixels of the same font with the controller's buttons. Both have the same widths, so
 * exchanging the pixels of the font the game has loaded is all it takes, at any time: nothing is laid out again.
 * SMO_PROMPTS=keyboard / controller: always these; auto (the default): what was used last (nnhid.c). */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <windows.h>
#include "runtime.h"
#include "smo_ui.h"

int modapi_hook_name(const char *name, void (*fn)(Ctx *c, void (*original)(Ctx *c)));   /* modapi.c */
void nvn_gl_memory_written(uint64_t addr, uint64_t size);
int hid_pad_used(void);                                     /* nnhid.c */

static uint8_t *g_bin;                                      /* 16 bytes head, the keyboard font, the controller's pixels */
static uint32_t g_size, g_off, g_len;
static uint8_t *g_loaded[4];                                /* the fonts in the game's memory */
static int g_nloaded, g_shown = 1;                          /* g_shown: 1 = the keys are in them */
static int mode(void) {
    static int m = -1;
    if (m < 0) { const char *e = getenv("SMO_PROMPTS"); m = e && !_stricmp(e, "keyboard") ? 1 : e && !_stricmp(e, "controller") ? 2 : 0; }
    return m;
}
static int load(void) {
    static int tried;
    if (tried) return g_bin != NULL;
    tried = 1;
    const char *dir = getenv("SMO_KEYFONT"); char p[MAX_PATH];
    if (!dir || !dir[0]) return 0;
    snprintf(p, sizeof p, "%s\\prompts.bin", dir);
    FILE *f = fopen(p, "rb");
    if (!f) return 0;
    fseek(f, 0, SEEK_END); long n = ftell(f); fseek(f, 0, SEEK_SET);
    uint8_t *b = n > 16 ? malloc((size_t)n) : NULL;
    if (b && fread(b, 1, (size_t)n, f) == (size_t)n && !memcmp(b, "APF1", 4)) {
        memcpy(&g_size, b + 4, 4); memcpy(&g_off, b + 8, 4); memcpy(&g_len, b + 12, 4);
        if ((uint64_t)g_off + g_len <= g_size && (uint64_t)16 + g_size + g_len == (uint64_t)n) g_bin = b;
    }
    fclose(f);
    if (!g_bin) { free(b); printf("prompts: %s is not as expected\n", p); }
    return g_bin != NULL;
}
int prompts_live(void) { return mode() == 0 && load(); }     /* nnfs.c: the font with the keys is read whatever is used at the start */
int prompts_keyboard(void) {
    static int flip = -1;                                    /* TEST AID: SMO_PROMPTS_FLIP=<s>: exchanged that often */
    if (flip < 0) { const char *e = getenv("SMO_PROMPTS_FLIP"); flip = e ? atoi(e) : 0; }
    if (flip > 0) return (int)(GetTickCount64() / 1000 / (ULONGLONG)flip & 1);
    return mode() == 1 || (mode() == 0 && !hid_pad_used());
}
static const uint8_t *pixels(int keys) { return keys ? g_bin + 16 + g_off : g_bin + 16 + g_size; }

static void set_resource_hook(Ctx *c, void (*original)(Ctx *c)) {   /* nn::font::ResFont::SetResource(device, data, pool, offset, size) */
    uint8_t *d = (uint8_t *)(uintptr_t)c->x[2];
    uint32_t n = 0;
    if (prompts_live() && d && !memcmp(d, "FFNT", 4)) memcpy(&n, d + 12, 4);
    if (n && n == *(const uint32_t *)(g_bin + 16 + 12)) {
        int keys = !memcmp(d + g_off, pixels(1), g_len);
        if (keys || !memcmp(d + g_off, pixels(0), g_len)) {
            int i = 0; while (i < g_nloaded && g_loaded[i] != d) i++;
            if (i == g_nloaded && i < 4) { g_loaded[i] = d; g_nloaded++; }
            if (keys != g_shown) memcpy(d + g_off, pixels(g_shown), g_len);
        }
    }
    original(c);
}
void prompts_tick(void) {                                    /* smo_online.c online_frame: the game's main thread, every frame */
    if (!g_nloaded) return;
    int keys = prompts_keyboard();
    if (keys == g_shown) return;
    for (int i = 0; i < g_nloaded; i++) {
        uint8_t *d = g_loaded[i];
        if (IsBadReadPtr(d, 16) || memcmp(d, "FFNT", 4) || memcmp(d + g_off, pixels(g_shown), 256) || memcmp(d + g_off, pixels(g_shown), g_len)) continue;   /* not that font any more */
        memcpy(d + g_off, pixels(keys), g_len);
        nvn_gl_memory_written((uint64_t)(uintptr_t)(d + g_off), g_len);
    }
    g_shown = keys;
    printf("prompts: %s\n", keys ? "keyboard" : "controller");
}
/* the button font for the runtime's own menus; NULL: the game's, as it is */
UiFont *prompts_font(int keys) {
    static UiFont *f[2]; static int tried[2];
    keys = keys != 0;
    if (tried[keys]) return f[keys];
    tried[keys] = 1;
    if (!load()) return NULL;
    uint8_t *b = malloc(g_size);                             /* kept: the font may point into it */
    if (!b) return NULL;
    memcpy(b, g_bin + 16, g_size); memcpy(b + g_off, pixels(keys), g_len);
    return f[keys] = ui_font(b, g_size);
}
/* the picture of a key (launcher/web/img/keycaps, keycaps.bin of tools/port/keyfont.py); NULL: there is none */
const UiImage *prompts_keycap(int vk) {
    static const struct { int vk; const char *n; } k[] = {
        {VK_LBUTTON, "MOUSE1"}, {VK_RBUTTON, "MOUSE2"}, {VK_MBUTTON, "MOUSE3"}, {VK_XBUTTON1, "MOUSE4"}, {VK_XBUTTON2, "MOUSE5"},
        {VK_SPACE, "SPACE"}, {VK_SHIFT, "SHIFT"}, {VK_LSHIFT, "SHIFT"}, {VK_RSHIFT, "SHIFT"}, {VK_CONTROL, "CTRL"}, {VK_LCONTROL, "CTRL"},
        {VK_RCONTROL, "CTRL"}, {VK_MENU, "ALT"}, {VK_LMENU, "ALT"}, {VK_RMENU, "ALT"}, {VK_TAB, "TAB"}, {VK_ESCAPE, "ESC"}, {VK_RETURN, "ENTER"},
        {VK_BACK, "BACKSPACE"}, {VK_LEFT, "LEFT"}, {VK_RIGHT, "RIGHT"}, {VK_UP, "UP"}, {VK_DOWN, "DOWN"}, {VK_INSERT, "INSERT"},
        {VK_DELETE, "DELETE"}, {VK_HOME, "HOME"}, {VK_END, "END"}, {VK_PRIOR, "PAGEUP"}, {VK_NEXT, "PAGEDOWN"}, {VK_CAPITAL, "CAPSLOCK"},
    };
    static UiImage img; static int last = -1, ok;           /* one at a time: the modes show one key */
    if (vk == last) return ok ? &img : NULL;
    last = vk; ok = 0;
    char name[16] = "", p[MAX_PATH], head[12], rec[16]; const char *dir = getenv("SMO_KEYFONT"); uint32_t n, s;
    for (size_t i = 0; i < sizeof k / sizeof k[0]; i++) if (k[i].vk == vk) snprintf(name, sizeof name, "%s", k[i].n);
    if (vk >= VK_F1 && vk <= VK_F12) snprintf(name, sizeof name, "F%d", vk - VK_F1 + 1);
    if ((vk >= 'A' && vk <= 'Z') || (vk >= '0' && vk <= '9')) snprintf(name, sizeof name, "%c", vk);
    if (!name[0] || !dir || !dir[0]) return NULL;
    snprintf(p, sizeof p, "%s\\keycaps.bin", dir);
    FILE *f = fopen(p, "rb");
    if (!f) return NULL;
    if (fread(head, 1, 12, f) == 12 && !memcmp(head, "AKC1", 4)) {
        memcpy(&n, head + 4, 4); memcpy(&s, head + 8, 4);
        if (s && s <= 256 && (img.px || (img.px = malloc((size_t)256 * 256)) != NULL)) {
            img.w = img.h = (int)s; img.ch = 1;                /* coverage: white where the key is */
            for (uint32_t i = 0; i < n && !ok && fread(rec, 1, 16, f) == 16; i++) {
                if (strncmp(rec, name, 16)) { fseek(f, (long)(s * s), SEEK_CUR); continue; }
                if (fread(img.px, 1, (size_t)s * s, f) != (size_t)s * s) break;
                ok = 1;
            }
        }
    }
    fclose(f);
    return ok ? &img : NULL;
}
void prompts_install(void) {                                 /* boot.c, while hooks go in */
    if (prompts_live()) modapi_hook_name("_ZN2nn4font7ResFont11SetResourceEPNS_3gfx7TDeviceINS2_12ApiVariationINS2_7ApiTypeILi4EEENS2_10ApiVersionILi8EEEEEEEPvPNS2_11TMemoryPoolIS9_EElm", set_resource_hook);
}
