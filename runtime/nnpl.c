/* nn::pl: the system's shared fonts, read from plain TrueType files on the host.
 *
 * The files come from the user's own firmware dump (extract-tools/fw_fonts.py) and are looked up in
 * %SMO_FONTS% or ..\sysdata\fonts. A font that is missing reports size 0 but still "loaded", so the
 * game does not wait for it forever.
 *
 * SharedFontType: 0 Standard, 1 ChineseSimple, 2 ChineseSimpleExtension, 3 ChineseTraditional,
 *                 4 Korean, 5 NintendoExtension. SharedFontLoadState: 0 Loading, 1 Loaded. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <windows.h>
#include "runtime.h"
#include "hostrt.h"

#define A0 (c->x[0])
#define RET(v) (c->x[0] = (uint64_t)(v))
#define FONT_TYPES 7

static const char *const font_files[FONT_TYPES] = {
    "nintendo_udsg-r_std_003.ttf", "nintendo_udsg-r_org_zh-cn_003.ttf", "nintendo_udsg-r_ext_zh-cn_003.ttf",
    "nintendo_udjxh-db_zh-tw_003.ttf", "nintendo_udsg-r_ko_003.ttf", "nintendo_ext_003.ttf", "nintendo_ext2_003.ttf",
};
static struct { void *data; size_t size; int tried; } g_fonts[FONT_TYPES];
static CRITICAL_SECTION g_lock;

static void load_font(unsigned type) {
    if (type >= FONT_TYPES) return;
    EnterCriticalSection(&g_lock);
    if (!g_fonts[type].tried) {
        g_fonts[type].tried = 1;
        char path[MAX_PATH];
        const char *dir = getenv("SMO_FONTS");
        snprintf(path, sizeof path, "%s\\%s", dir ? dir : "..\\sysdata\\fonts", font_files[type]);
        FILE *f = fopen(path, "rb");
        if (f) {
            fseek(f, 0, SEEK_END);
            long size = ftell(f);
            fseek(f, 0, SEEK_SET);
            void *data = _aligned_malloc((size_t)size + 16, 4096);
            if (data && fread(data, 1, (size_t)size, f) == (size_t)size) { g_fonts[type].data = data; g_fonts[type].size = (size_t)size; }
            fclose(f);
        }
        printf("nn::pl: shared font %u %s (%s, %zu bytes)\n", type, g_fonts[type].data ? "loaded" : "NOT FOUND", path, g_fonts[type].size);
        if (!g_fonts[type].data) {                        /* close4: a console always has its system fonts; "loaded, size 0" was a made-up state */
            /* Without the firmware's fonts (only the game files were given) a font of Windows stands in: the game draws
             * its texts and button icons with its own fonts (checked: title, menus, Cascade Kingdom look the same), the
             * system fonts are a fallback it loads at start. SMO_FONTS_STRICT=1 stops instead, as before.
             * Under Wine (Linux) the prefix has no Arial: a Linux font is read through Wine's drive Z: (Liberation
             * Sans has Arial's metrics; DejaVu Sans is on nearly every system). */
            static const char *const linux_fonts[] = {
                "Z:\\usr\\share\\fonts\\truetype\\liberation\\LiberationSans-Regular.ttf",      /* Debian, Ubuntu */
                "Z:\\usr\\share\\fonts\\liberation-sans\\LiberationSans-Regular.ttf",           /* Fedora */
                "Z:\\usr\\share\\fonts\\liberation-sans-fonts\\LiberationSans-Regular.ttf",
                "Z:\\usr\\share\\fonts\\TTF\\LiberationSans-Regular.ttf",                       /* Arch, SteamOS */
                "Z:\\usr\\share\\fonts\\truetype\\dejavu\\DejaVuSans.ttf",
                "Z:\\usr\\share\\fonts\\dejavu-sans-fonts\\DejaVuSans.ttf",
                "Z:\\usr\\share\\fonts\\TTF\\DejaVuSans.ttf",
            };
            const char *strict = getenv("SMO_FONTS_STRICT");
            char win[MAX_PATH];
            FILE *w = NULL;
            for (int k = -2; k < (int)(sizeof linux_fonts / sizeof *linux_fonts) && !w && !(strict && atoi(strict)); k++) {
                if (k < 0) {
                    UINT n = GetWindowsDirectoryA(win, MAX_PATH - 20);
                    snprintf(win + (n < MAX_PATH - 20 ? n : 0), 20, k == -2 ? "\\Fonts\\arial.ttf" : "\\Fonts\\segoeui.ttf");
                } else snprintf(win, sizeof win, "%s", linux_fonts[k]);
                w = fopen(win, "rb");
            }
            if (w) {
                fseek(w, 0, SEEK_END);
                long size = ftell(w);
                fseek(w, 0, SEEK_SET);
                void *data = _aligned_malloc((size_t)size + 16, 4096);
                if (data && fread(data, 1, (size_t)size, w) == (size_t)size) { g_fonts[type].data = data; g_fonts[type].size = (size_t)size; }
                fclose(w);
            }
            if (g_fonts[type].data) printf("nn::pl: shared font %u: the firmware's font is missing, %s stands in (SMO_FONTS_STRICT=1: stop instead)\n", type, win);
            else {
                printf("nn::pl: the system font file is a required input (extract-tools/fw_fonts.py from your own firmware dump, or SMO_FONTS=<folder>): stopping\n");
                fflush(stdout);
                report_and_exit(7);
            }
        }
    }
    LeaveCriticalSection(&g_lock);
}

static void pl_RequestSharedFontLoad(Ctx *c) { load_font((unsigned)A0); }
static void pl_GetSharedFontLoadState(Ctx *c) { load_font((unsigned)A0); RET(1); }
static void pl_GetSharedFontAddress(Ctx *c) { unsigned t = (unsigned)A0; load_font(t); RET(t < FONT_TYPES ? (uint64_t)(uintptr_t)g_fonts[t].data : 0); }
static void pl_GetSharedFontSize(Ctx *c) { unsigned t = (unsigned)A0; load_font(t); RET(t < FONT_TYPES ? g_fonts[t].size : 0); }
static void pl_IsVrMode(Ctx *c) { RET(0); }
static void nothing(Ctx *c) { (void)c; }

static const ImportDef pl_imports[] = {
    {"_ZN2nn2pl21RequestSharedFontLoadENS0_14SharedFontTypeE", pl_RequestSharedFontLoad},
    {"_ZN2nn2pl22GetSharedFontLoadStateENS0_14SharedFontTypeE", pl_GetSharedFontLoadState},
    {"_ZN2nn2pl20GetSharedFontAddressENS0_14SharedFontTypeE", pl_GetSharedFontAddress},
    {"_ZN2nn2pl17GetSharedFontSizeENS0_14SharedFontTypeE", pl_GetSharedFontSize},
    {"_ZN2nn2pl8IsVrModeEv", pl_IsVrMode}, {"_ZN2nn2pl11BeginVrModeEv", nothing}, {"_ZN2nn2pl9EndVrModeEv", nothing},
};

void register_pl_imports(void) {
    InitializeCriticalSection(&g_lock);
    register_imports(pl_imports, (int)(sizeof pl_imports / sizeof pl_imports[0]));
}
