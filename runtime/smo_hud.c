/* smo_hud.c - PC port: the look of the runtime's own pop-ups and boxes, after the game's own (see smo_hud.h).
 *
 * The pieces are the game's, read at run time from the RomFS (smo_ui.c), never stored by this project:
 *   the info balloon of Cappy's hints   TalkMessageInfo: MyTalkMessageInfoWindow^s (a pill, white, drawn tinted), NyImageCap00^w
 *   the confirm window                  WindowConfirm: CmWindow8x8^s (its rounded corner)
 *   the pause menu's chosen row         SelectMenuParts: CmSelectCorner^s / CmSelectCornerSh^s; CursorParts: CmCursor00^w (the cap)
 *   the list arrows                     CursorArrowParts: CmArrow^s
 *   the save icon                       SaveMessage: MyIconSave^s
 *   the letters                         FontData: TitleFont60 (headings, names), MessageFont38 (the rest), DeviceFont80 (buttons)
 * Everything is drawn in host memory into an RGBA picture with premultiplied alpha (pixel coordinates, y down), which the
 * Vulkan back end blends over the frame. Any thread: each has its own picture. */
#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <windows.h>
#include "smo_ui.h"
#include "smo_hud.h"

static struct {
    int tried, ok;
    UiFont *title, *msg, *dev;
    UiImage pill, cappy, corner8, sel, sel_sh, cursor, arrow, save;
    float pill_x0, pill_x1, pill_y0, pill_y1;     /* where the pill is inside its texture (texels) */
} A;
/* the picture being made: one per thread (the overlay is made on a thread of its own, the name tags and the shader panel
 * on the render thread) */
static __declspec(thread) UiImage g_cv;
static __declspec(thread) size_t g_cv_cap;
static __declspec(thread) UiXf g_xf;              /* pixels, y down -> the picture */

static void bbox(const UiImage *im, float *x0, float *x1, float *y0, float *y1) {
    int a = im->w, b = -1, c = im->h, d = -1;
    for (int y = 0; y < im->h; y++) for (int x = 0; x < im->w; x++) if (im->px[((size_t)y * im->w + x) * 4 + 3] > 127) {
        if (x < a) a = x; if (x > b) b = x; if (y < c) c = y; if (y > d) d = y; }
    if (b < 0) { a = 0; b = im->w - 1; c = 0; d = im->h - 1; }
    *x0 = (float)a; *x1 = (float)b + 1; *y0 = (float)c; *y1 = (float)d + 1;
}
/* Cappy's picture is opaque on a flat grey (the layout masks it): the grey that touches the border made clear, with a soft
 * edge (a flood fill from the border, then the edge pixels half clear) */
static void key_out_border(UiImage *im) {
    int w = im->w, h = im->h;
    uint8_t *px = im->px, *out = calloc((size_t)w * h, 1);
    int *st = malloc(sizeof(int) * (size_t)w * h * 2);
    if (!out || !st) { free(out); free(st); return; }
    int r0 = px[0], g0 = px[1], b0 = px[2], n = 0;
    #define NEAR(i) (abs(px[(i) * 4] - r0) + abs(px[(i) * 4 + 1] - g0) + abs(px[(i) * 4 + 2] - b0) < 30)
    for (int x = 0; x < w; x++) { st[n++] = x; st[n++] = (h - 1) * w + x; }
    for (int y = 0; y < h; y++) { st[n++] = y * w; st[n++] = y * w + w - 1; }
    while (n) {
        int i = st[--n];
        if (out[i] || !NEAR(i)) continue;
        out[i] = 1;
        int x = i % w, y = i / w;
        if (x > 0) st[n++] = i - 1; if (x < w - 1) st[n++] = i + 1; if (y > 0) st[n++] = i - w; if (y < h - 1) st[n++] = i + w;
    }
    #undef NEAR
    for (int y = 0; y < h; y++)
        for (int x = 0; x < w; x++) {
            int i = y * w + x; float a;
            if (out[i]) a = 0;
            else { int c = 0; for (int dy = -1; dy <= 1; dy++) for (int dx = -1; dx <= 1; dx++) { int xx = x + dx, yy = y + dy; if (xx >= 0 && yy >= 0 && xx < w && yy < h && out[yy * w + xx]) c++; } a = 1.0f - (float)c / 12.0f; }
            for (int k = 0; k < 4; k++) px[i * 4 + k] = (uint8_t)(px[i * 4 + k] * a + 0.5f);     /* premultiplied */
        }
    free(out); free(st);
}
static int load(void);
int hud_ready(void) {                             /* any thread: the game's pieces are read once */
    static SRWLOCK once = SRWLOCK_INIT;
    static volatile LONG done;
    if (done) return A.ok;
    AcquireSRWLockExclusive(&once);
    if (!done) { load(); InterlockedExchange(&done, 1); }
    ReleaseSRWLockExclusive(&once);
    return A.ok;
}
static int load(void) {
    A.tried = 1;
    if (getenv("SMO_HUD") && !atoi(getenv("SMO_HUD"))) { printf("hud: the game's look is off (SMO_HUD=0)\n"); return 0; }
    DWORD t0 = GetTickCount();
    size_t fn = 0;
    int ui_german(void);                                  /* smo_lang.c: the overlay's texts in German (the US fonts have no umlauts) */
    uint8_t *fonts = ui_german() ? ui_arc("LocalizedData/EUde/LayoutData/FontData.szs", &fn) : NULL;
    if (!fonts) fonts = ui_menu_lang_arc("LayoutData/FontData.szs", &fn);
    if (fonts) { A.title = ui_menu_font(fonts, fn, "TitleFont60.bffnt"); A.msg = ui_menu_font(fonts, fn, "MessageFont38.bffnt"); A.dev = ui_menu_font(fonts, fn, "DeviceFont80.bffnt"); }
    free(fonts);
    A.ok = A.title && A.msg && A.dev &&
           ui_menu_layout_tex("TalkMessageInfo", "MyTalkMessageInfoWindow^s", &A.pill) && ui_menu_layout_tex("TalkMessageInfo", "NyImageCap00^w", &A.cappy) &&
           ui_menu_layout_tex("WindowConfirm", "CmWindow8x8^s", &A.corner8) &&
           ui_menu_layout_tex("SelectMenuParts", "CmSelectCorner^s", &A.sel) && ui_menu_layout_tex("SelectMenuParts", "CmSelectCornerSh^s", &A.sel_sh) &&
           ui_menu_layout_tex("CursorParts", "CmCursor00^w", &A.cursor) && ui_menu_layout_tex("CursorArrowParts", "CmArrow^s", &A.arrow) &&
           ui_menu_layout_tex("SaveMessage", "MyIconSave^s", &A.save) && A.pill.ch == 4;
    if (A.ok) { bbox(&A.pill, &A.pill_x0, &A.pill_x1, &A.pill_y0, &A.pill_y1); if (A.cappy.ch == 4 && A.cappy.px[3] == 255) key_out_border(&A.cappy); }
    printf("hud: %s (%lu ms)\n", A.ok ? "pop-ups and boxes in the game's look" : "the game's files for the look are missing: plain boxes", GetTickCount() - t0);
    return A.ok;
}

/* ---------------------------------------------------------------- the picture */
int hud_begin(int w, int h) {
    if (!hud_ready() || w <= 0 || h <= 0) return 0;
    if (g_cv_cap < (size_t)w * h) { free(g_cv.px); g_cv_cap = (size_t)w * h; g_cv.px = malloc(g_cv_cap * 4); if (!g_cv.px) { g_cv_cap = 0; g_cv.w = g_cv.h = 0; return 0; } }
    g_cv.w = w; g_cv.h = h; g_cv.ch = 4;
    memset(g_cv.px, 0, (size_t)w * h * 4);
    UiXf xf = {1, 0, 0, 0, -1, (float)h};
    g_xf = xf;
    return 1;
}
void hud_end(unsigned char *bgra, int stride_px) {
    for (int y = 0; y < g_cv.h; y++) {
        const uint8_t *s = g_cv.px + (size_t)y * g_cv.w * 4;
        unsigned char *d = bgra + (size_t)y * stride_px * 4;
        for (int x = 0; x < g_cv.w; x++, s += 4, d += 4) { d[0] = s[2]; d[1] = s[1]; d[2] = s[0]; d[3] = s[3]; }
    }
}
/* y down (pixels) -> the y-up rectangle ui_draw takes */
#define Y0(Y_, H_) ((float)g_cv.h - (Y_) - (H_))
#define Y1(Y_) ((float)g_cv.h - (Y_))

void hud_rect(float x, float y, float w, float h, uint32_t rgba) {
    ui_draw(&g_cv, g_xf, x, Y0(y, h), x + w, Y1(y), NULL, 0, 0, 0, 0, rgba);
}
void hud_panel(float x, float y, float w, float h, float r, uint32_t rgba, int shadow) {
    if (shadow) {                                         /* soft, a little down: the pause menu's shadow corner */
        float s = r * 0.35f;
        ui_menu_window(&g_cv, g_xf, x + s * 0.3f, Y0(y + s, h), x + w + s * 0.3f, Y1(y + s), &A.sel_sh, r * 2.0f, 0x00000060);
    }
    ui_menu_window(&g_cv, g_xf, x, Y0(y, h), x + w, Y1(y), &A.corner8, r, rgba);
}
void hud_bar(float x, float y, float w, float h, float r) {
    ui_menu_window(&g_cv, g_xf, x + 2, Y0(y + 4, h), x + w + 2, Y1(y + 4), &A.sel_sh, r * 2.0f, 0x00000050);
    ui_menu_window(&g_cv, g_xf, x, Y0(y, h), x + w, Y1(y), &A.sel, r, 0xffffffff);
}
void hud_pill(float x, float y, float w, float h, uint32_t rgba) {
    /* three pieces: the round ends as they are, the middle stretched */
    float th = A.pill_y1 - A.pill_y0, cap = th * 0.5f, k = h / th, c = cap * k;
    if (w < 2 * c) w = 2 * c;
    enum { L = UI_EDGE_LEFT, R = UI_EDGE_RIGHT, B = UI_EDGE_BOTTOM, T = UI_EDGE_TOP };
    ui_draw_edges(&g_cv, g_xf, x, Y0(y, h), x + c, Y1(y), &A.pill, A.pill_x0, A.pill_y0, A.pill_x0 + cap, A.pill_y1, rgba, L | B | T);
    ui_draw_edges(&g_cv, g_xf, x + c, Y0(y, h), x + w - c, Y1(y), &A.pill, A.pill_x0 + cap, A.pill_y0, A.pill_x1 - cap, A.pill_y1, rgba, B | T);
    ui_draw_edges(&g_cv, g_xf, x + w - c, Y0(y, h), x + w, Y1(y), &A.pill, A.pill_x1 - cap, A.pill_y0, A.pill_x1, A.pill_y1, rgba, R | B | T);
}
void hud_cappy(float x, float y, float size) {
    ui_draw(&g_cv, g_xf, x, Y0(y, size), x + size, Y1(y), &A.cappy, 0, 0, (float)A.cappy.w, (float)A.cappy.h, 0xffffffff);
}
void hud_cursor(float x, float y, float size) {
    float h = size * (float)A.cursor.h / (float)A.cursor.w;
    ui_draw(&g_cv, g_xf, x, Y0(y, h), x + size, Y1(y), &A.cursor, 0, 0, (float)A.cursor.w, (float)A.cursor.h, 0xffffffff);
}
static void turned(const UiImage *im, float cx, float cy, float size, float deg, uint32_t rgba) {
    UiXf xf = ui_xf_mul(g_xf, ui_xf_mul(ui_xf_move(cx, (float)g_cv.h - cy), ui_xf_rotate(deg)));
    float s = size * 0.5f;
    ui_draw(&g_cv, xf, -s, -s, s, s, im, 0, 0, (float)im->w, (float)im->h, rgba);
}
void hud_arrow(float cx, float cy, float size, int left, uint32_t rgba) { turned(&A.arrow, cx, cy, size, left ? 180.0f : 0.0f, rgba); }
void hud_save_icon(float cx, float cy, float size, float deg, uint32_t rgba) { turned(&A.save, cx, cy, size, deg, rgba); }

/* ---------------------------------------------------------------- letters */
static int u16(const char *utf8, uint16_t *out, int cap) {
    wchar_t w[256];
    int n = MultiByteToWideChar(CP_UTF8, 0, utf8, -1, w, 256);
    if (n <= 0) { out[0] = 0; return 0; }
    int i = 0;
    for (; i < n - 1 && w[i] && i < cap - 1; i++) out[i] = (uint16_t)w[i];
    out[i] = 0;
    return i;
}
static const UiFont *font_of(int title, const uint16_t *s) {
    if (title && ui_menu_has_glyphs(A.title, s)) return A.title;
    return A.msg;
}
int hud_has_glyphs(const char *utf8) {
    uint16_t s[256];
    u16(utf8, s, 256);
    return hud_ready() && (ui_menu_has_glyphs(A.title, s) || ui_menu_has_glyphs(A.msg, s));
}
/* small letters drawn a little larger than asked (up to a fifth at 12 px and below, none from 26 px on): on low windows
 * the boxes shrink with the window, and the game's fonts are hard to read below about 14 px */
static float legible(float px) {
    float t = (26.0f - px) / 14.0f;
    if (t <= 0) return px;
    if (t > 1) t = 1;
    return px * (1.0f + 0.2f * t);
}
float hud_text_width(const char *utf8, float px, int flags) {
    px = legible(px);
    uint16_t s[256];
    u16(utf8, s, 256);
    const UiFont *f = font_of(flags & HUD_TITLE, s);
    UiFontInfo fi; ui_font_info(f, &fi);
    return ui_text(NULL, g_xf, f, A.dev, s, -1, 0, 0, px / (float)fi.height, 0);
}
/* one line; (x, y) the top left of its line (px high), or the top right with HUD_RIGHT, or the middle with HUD_CENTRE */
float hud_text(float x, float y, float px, uint32_t rgba, int flags, const char *fmt, ...) {
    float big = legible(px);
    y -= (big - px) * 0.5f;                               /* grown about the middle of its line */
    px = big;
    char buf[512];
    va_list ap; va_start(ap, fmt); vsnprintf(buf, sizeof buf, fmt, ap); va_end(ap);
    uint16_t s[256];
    u16(buf, s, 256);
    const UiFont *f = font_of(flags & HUD_TITLE, s);
    UiFontInfo fi; ui_font_info(f, &fi);
    float sc = px / (float)fi.height, wdt = ui_text(NULL, g_xf, f, A.dev, s, -1, 0, 0, sc, 0);
    if (flags & HUD_RIGHT) x -= wdt;
    else if (flags & HUD_CENTRE) x -= wdt * 0.5f;
    float base = (float)g_cv.h - (y + (float)fi.ascent * sc);
    if (flags & HUD_OUTLINE) {                            /* a dark rim all round (the name tags) */
        float o = px * 0.085f; if (o < 1.2f) o = 1.2f;
        for (int k = 0; k < 8; k++) { float a = (float)k * 0.7854f; ui_text(&g_cv, g_xf, f, A.dev, s, -1, x + cosf(a) * o, base + sinf(a) * o - o * 0.6f, sc, 0x101018d0); }
    }
    if (flags & HUD_SHADOW) {                             /* the soft shadow of the game's white letters */
        float d = px / 22.0f;
        static const float off[2][2] = {{1.2f, -1.6f}, {2.0f, -2.6f}};       /* two passes: cheap (the picture is made again 4 times a second) */
        for (int k = 0; k < 2; k++) ui_text(&g_cv, g_xf, f, A.dev, s, -1, x + off[k][0] * d, base + off[k][1] * d, sc, 0x00000050);
    }
    ui_text(&g_cv, g_xf, f, A.dev, s, -1, x, base, sc, rgba);
    return wdt;
}

/* ---------------------------------------------------------------- a name tag: the letters only, white with a dark rim */
/* a key's picture, size x size at (x, y), with a dark rim; 0: there is none */
int hud_keycap(float x, float y, float size, int vk) {
    const UiImage *prompts_keycap(int vk), *im = prompts_keycap(vk);
    if (!im) return 0;
    float c = x + size * 0.5f, cy = y + size * 0.5f, o = size * 0.05f;
    for (int i = 0; i < 8; i++) turned(im, c + cosf((float)i * 0.7854f) * o, cy + sinf((float)i * 0.7854f) * o, size, 0, 0x101018d0u);
    turned(im, c, cy, size, 0, 0xffffffffu);
    return 1;
}
int hud_tag(const char *utf8, unsigned char *bgra, int maxw, int maxh, int win_h, int *w, int *h, int px) {
    /* in front, a key (\\1 its code in two hex digits, its name \\2: its keycap, or drawn with the name) or the game's pictures of buttons (\\3 glyphs \\2): nnhid.c hid_prop_key_name */
    char front[40] = ""; int kind = utf8[0] == 1 || utf8[0] == 3 ? utf8[0] : 0;
    if (kind) {
        const char *e = strchr(utf8, 2);
        if (!e || e - utf8 - 1 >= (int)sizeof front) return 0;
        memcpy(front, utf8 + 1, (size_t)(e - utf8 - 1)); front[e - utf8 - 1] = 0; utf8 = e + 1;
    }
    const UiImage *prompts_keycap(int vk), *icon = NULL; int vk = 0;
    if (kind == 1 && strlen(front) > 2) {
        sscanf(front, "%2x", (unsigned *)&vk);
        icon = prompts_keycap(vk); memmove(front, front + 2, strlen(front) - 1);
    }
    if (!hud_ready() || !hud_has_glyphs(utf8)) return 0;
    double k = win_h / 1080.0; if (k < 0.6) k = 0.6; if (k > 2.5) k = 2.5;
    float p = (float)(px * k), pad = p * 0.3f + 3;
    if (!hud_begin(8, 8)) return 0;
    float tw = hud_text_width(utf8, p, HUD_TITLE), fw = 0, kh = p * 1.25f, kp = p * 0.8f;
    if (icon) fw = kh = p * 1.4f;
    else if (kind == 1) { fw = hud_text_width(front, kp, 0) + p * 0.6f; if (fw < kh) fw = kh; }
    else if (kind) fw = hud_text_width(front, p * 1.15f, 0);
    if (fw > 0) tw += fw + p * 0.12f;
    int pw = (int)(tw + 2 * pad + 1), ph = (int)(p * 1.45f + 2 * pad);
    if (pw > maxw) pw = maxw;
    if (ph > maxh) ph = maxh;
    if (!hud_begin(pw, ph)) return 0;
    if (icon) {                                           /* launcher/web/img/keycaps, with the dark rim of the letters */
        hud_keycap(pad, pad - p * 0.06f, fw, vk);
    } else if (kind == 1) {
        hud_panel(pad - 1, pad - 1, fw + 2, kh + 2, p * 0.24f, 0x101018d0u, 0);
        hud_panel(pad, pad, fw, kh, p * 0.22f, 0xf8f6f0ffu, 0);
        hud_rect(pad + p * 0.12f, pad + kh - p * 0.12f, fw - p * 0.24f, p * 0.07f, 0x00000030u);
        hud_text(pad + fw * 0.5f, pad + (kh - kp * 1.2f) * 0.5f, kp, 0x2a2a30ffu, HUD_CENTRE, "%s", front);
    } else if (kind) hud_text(pad, pad, p * 1.15f, 0xfffaf0ff, HUD_OUTLINE | HUD_SHADOW, "%s", front);
    hud_text(pad + (fw > 0 ? fw + p * 0.12f : 0), pad, p, 0xfffaf0ff, HUD_TITLE | HUD_OUTLINE | HUD_SHADOW, "%s", utf8);
    hud_end(bgra, maxw);
    *w = pw; *h = ph;
    return 1;
}
