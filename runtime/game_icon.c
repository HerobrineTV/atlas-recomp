/* game_icon.c - the game window's icon: Cappy, read at run time from YOUR game files (the picture the game shows when
 * Cappy talks: LayoutData/TalkMessageInfo.szs, texture NyImageCap00 in its layout archive), so nothing of the game is
 * shipped for it. Without it (another RomFS, a missing file) the window keeps the exe's own icon (Atlas Recomp's,
 * runtime/smo_native.rc). display.c calls game_icon_apply once its window exists.
 *
 *   SMO_ICON_TEXTURE=<name>   another texture of that archive (e.g. NyImageCap01^w)
 *   SMO_ICON_DUMP=<file.bmp>  also writes the picture used, as a 32-bit BMP (to check it)
 */
#include <windows.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "smo_ui.h"

static int load_texture(const char *arcpath, const char *tex, UiImage *out) {
    size_t n = 0, ln = 0, bn = 0;
    uint8_t *arc = ui_arc(arcpath, &n);
    if (!arc) return 0;
    const uint8_t *ly = ui_sarc(arc, n, "layout.lyarc", &ln);
    const uint8_t *b = ly ? ui_sarc(ly, ln, "timg/__Combined.bntx", &bn) : NULL;
    int ok = b && ui_bntx(b, bn, tex, out);
    free(arc);
    return ok;
}

/* The talk picture is opaque: Cappy on a flat grey ground inside a thin frame (the game shows it behind a round mask).
 * The ground is made transparent: flood fill from just inside the frame over every pixel close to the ground's colour,
 * the frame itself dropped, and a soft edge where the colour moves away from the ground. Pictures that have alpha of
 * their own are left as they are. */
static void key_background(UiImage *im) {
    const int w = im->w, h = im->h, M = 5, TOL = 26, SOFT = 64;
    if (w < 4 * M || h < 4 * M) return;
    const uint8_t *bg = im->px + ((size_t)(M + 1) * w + M + 1) * 4;
    if (bg[3] < 250) return;
    uint8_t g[3] = {bg[0], bg[1], bg[2]};
    #define DIST(p) ({ int d0 = abs((p)[0] - g[0]), d1 = abs((p)[1] - g[1]), d2 = abs((p)[2] - g[2]); \
                       d0 > d1 ? (d0 > d2 ? d0 : d2) : (d1 > d2 ? d1 : d2); })
    uint8_t *mark = calloc((size_t)w * h, 1);
    int *stack = malloc(sizeof(int) * (size_t)w * h);
    if (!mark || !stack) { free(mark); free(stack); return; }
    int sp = 0;
    for (int y = 0; y < h; y++)
        for (int x = 0; x < w; x++) {
            int i = y * w + x;
            if (x < M || y < M || x >= w - M || y >= h - M) { mark[i] = 2; continue; }      /* the frame */
            if ((x == M || y == M || x == w - M - 1 || y == h - M - 1) && DIST(im->px + (size_t)i * 4) <= TOL) {
                mark[i] = 1; stack[sp++] = i;
            }
        }
    while (sp) {
        int i = stack[--sp], x = i % w, y = i / w;
        const int nb[4] = {x > 0 ? i - 1 : -1, x < w - 1 ? i + 1 : -1, y > 0 ? i - w : -1, y < h - 1 ? i + w : -1};
        for (int k = 0; k < 4; k++)
            if (nb[k] >= 0 && !mark[nb[k]] && DIST(im->px + (size_t)nb[k] * 4) <= TOL) { mark[nb[k]] = 1; stack[sp++] = nb[k]; }
    }
    for (int i = 0; i < w * h; i++) {
        uint8_t *p = im->px + (size_t)i * 4;
        if (mark[i]) { p[0] = p[1] = p[2] = p[3] = 0; continue; }
        int x = i % w, y = i / w, edge = 0;                  /* next to the ground: a soft edge */
        for (int dy = -1; dy <= 1 && !edge; dy++)
            for (int dx = -1; dx <= 1; dx++) {
                int xx = x + dx, yy = y + dy;
                if (xx >= 0 && yy >= 0 && xx < w && yy < h && mark[yy * w + xx] == 1) { edge = 1; break; }
            }
        int d = DIST(p);
        if (edge && d < SOFT) {
            int a = (d - TOL) * 255 / (SOFT - TOL);
            if (a < 0) a = 0;
            for (int k = 0; k < 4; k++) p[k] = (uint8_t)(p[k] * a / 255);      /* premultiplied, as ui_bntx gives it */
        }
    }
    #undef DIST
    free(mark);
    free(stack);
}

/* the picture cut to what is not transparent, as a square (centred), straight (not premultiplied) RGBA */
static uint8_t *square(const UiImage *im, int *side) {
    int x0 = im->w, y0 = im->h, x1 = -1, y1 = -1;
    for (int y = 0; y < im->h; y++)
        for (int x = 0; x < im->w; x++)
            if (im->px[((size_t)y * im->w + x) * 4 + 3] > 8) {
                if (x < x0) x0 = x;
                if (x > x1) x1 = x;
                if (y < y0) y0 = y;
                if (y > y1) y1 = y;
            }
    if (x1 < 0) return NULL;
    int w = x1 - x0 + 1, h = y1 - y0 + 1, s = (w > h ? w : h) + 2;
    uint8_t *q = calloc((size_t)s * s, 4);
    if (!q) return NULL;
    int ox = (s - w) / 2, oy = (s - h) / 2;
    for (int y = 0; y < h; y++)
        for (int x = 0; x < w; x++) {
            const uint8_t *p = im->px + ((size_t)(y0 + y) * im->w + x0 + x) * 4;
            uint8_t *d = q + ((size_t)(oy + y) * s + ox + x) * 4;
            for (int k = 0; k < 3; k++) d[k] = p[3] ? (uint8_t)((p[k] * 255 + p[3] / 2) / p[3]) : 0;
            d[3] = p[3];
        }
    *side = s;
    return q;
}

/* an icon of size x size from the square picture (box filter down, premultiplied while averaging) */
static HICON make_icon(const uint8_t *src, int s, int size) {
    BITMAPV5HEADER bi;
    memset(&bi, 0, sizeof bi);
    bi.bV5Size = sizeof bi; bi.bV5Width = size; bi.bV5Height = -size; bi.bV5Planes = 1; bi.bV5BitCount = 32;
    bi.bV5Compression = BI_BITFIELDS;
    bi.bV5RedMask = 0x00FF0000; bi.bV5GreenMask = 0x0000FF00; bi.bV5BlueMask = 0x000000FF; bi.bV5AlphaMask = 0xFF000000;
    void *bits = NULL;
    HDC dc = GetDC(NULL);
    HBITMAP color = CreateDIBSection(dc, (BITMAPINFO *)&bi, DIB_RGB_COLORS, &bits, NULL, 0);
    ReleaseDC(NULL, dc);
    if (!color) return NULL;
    uint8_t *out = bits;
    for (int y = 0; y < size; y++)
        for (int x = 0; x < size; x++) {
            int sx0 = x * s / size, sx1 = (x + 1) * s / size, sy0 = y * s / size, sy1 = (y + 1) * s / size;
            if (sx1 <= sx0) sx1 = sx0 + 1;
            if (sy1 <= sy0) sy1 = sy0 + 1;
            double acc[4] = {0, 0, 0, 0};
            int cnt = 0;
            for (int yy = sy0; yy < sy1 && yy < s; yy++)
                for (int xx = sx0; xx < sx1 && xx < s; xx++, cnt++) {
                    const uint8_t *p = src + ((size_t)yy * s + xx) * 4;
                    for (int k = 0; k < 3; k++) acc[k] += p[k] * (p[3] / 255.0);
                    acc[3] += p[3];
                }
            uint8_t *d = out + ((size_t)y * size + x) * 4;
            double a = cnt ? acc[3] / cnt : 0;
            for (int k = 0; k < 3; k++) {       /* BGRA, straight alpha */
                double v = (cnt && a > 0) ? acc[k] / cnt * 255.0 / a : 0;
                d[2 - k] = (uint8_t)(v > 255 ? 255 : v);
            }
            d[3] = (uint8_t)(a + 0.5);
        }
    HBITMAP mask = CreateBitmap(size, size, 1, 1, NULL);
    ICONINFO ii = {TRUE, 0, 0, mask, color};
    HICON ic = CreateIconIndirect(&ii);
    DeleteObject(color);
    DeleteObject(mask);
    return ic;
}

static void dump_bmp(const char *path, const uint8_t *px, int s) {
    FILE *f = fopen(path, "wb");
    if (!f) return;
    BITMAPFILEHEADER fh = {0x4D42, (DWORD)(sizeof(BITMAPFILEHEADER) + sizeof(BITMAPINFOHEADER) + (size_t)s * s * 4), 0, 0,
                           sizeof(BITMAPFILEHEADER) + sizeof(BITMAPINFOHEADER)};
    BITMAPINFOHEADER ih = {sizeof ih, s, -s, 1, 32, BI_RGB, 0, 0, 0, 0, 0};
    fwrite(&fh, sizeof fh, 1, f);
    fwrite(&ih, sizeof ih, 1, f);
    for (size_t i = 0; i < (size_t)s * s; i++) {
        uint8_t b[4] = {px[i * 4 + 2], px[i * 4 + 1], px[i * 4], px[i * 4 + 3]};
        fwrite(b, 4, 1, f);
    }
    fclose(f);
}

void game_icon_apply(HWND hwnd) {
    const char *tex = getenv("SMO_ICON_TEXTURE") ? getenv("SMO_ICON_TEXTURE") : "NyImageCap00^w";
    UiImage im;
    if (!hwnd || !load_texture("LayoutData/TalkMessageInfo.szs", tex, &im)) {
        printf("game icon: %s not found in your game files: the window keeps the exe's icon\n", tex);
        return;
    }
    key_background(&im);
    int s = 0;
    uint8_t *sq = square(&im, &s);
    ui_image_free(&im);
    if (!sq) return;
    if (getenv("SMO_ICON_DUMP")) dump_bmp(getenv("SMO_ICON_DUMP"), sq, s);
    int sm_px = GetSystemMetrics(SM_CXSMICON), big_px = GetSystemMetrics(SM_CXICON);
    HICON hs = make_icon(sq, s, sm_px > 0 ? sm_px : 16), hb = make_icon(sq, s, (big_px > 0 ? big_px : 32) * 2);
    free(sq);
    if (hs) SendMessageA(hwnd, WM_SETICON, ICON_SMALL, (LPARAM)hs);
    if (hb) SendMessageA(hwnd, WM_SETICON, ICON_BIG, (LPARAM)hb);
    printf("game icon: %s from your game files (%dx%d)\n", tex, s, s);
}
