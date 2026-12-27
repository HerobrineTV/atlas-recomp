/* mouse_menu.c - PC port: the mouse in menus, the game's own and this port's (online menu, amiibo menu).
 *
 * The game's menus ask a handful of functions what the player pressed: rs::isTriggerUiDecide / ...Cancel for A and B,
 * rs::isTriggerUiUp / isRepeatUiUp / isHoldUiUp (and Down, Left, Right) for the cursor. Hooked here, they also answer
 * for the mouse:
 *   - left click = decide, right click = back, the wheel = up / down (one step a notch), Shift + wheel or the wheel tilted =
 *     left / right (an option's value, a page).
 *   - pointing: in the lists the game builds from rows (MenuSelectParts: the title and pause menu; CommonSelectParts: the
 *     yes / no windows and other small lists; CommonVerticalList: the options and the save files) the row under the
 *     pointer becomes the chosen one, walked to by the same up / down answers the game reads (one step every second frame,
 *     so each row's own animation and sound play); a click on a row chooses it and then decides. A click beside the rows
 *     does nothing there; where the game shows no such list (a talk, a message, the map) a click anywhere decides.
 *   - while a menu asks for input (a decide was asked for in the last quarter second), the mouse is no camera: the pointer
 *     is free and shown once it moves (nnhid.c mouse_look, display.c), and the mouse buttons are not the pad's buttons
 *     (left click is no cap throw there).
 * Calls from the game's play itself are left alone: InputSeparator::update (two players on one console) and
 * rs::checkTriggerDecideWithRequestIcon (the "A" over an object in the world).
 * This port's own menus (smo_online.c, smo_amiibo.c) read the pointer and the clicks with mouse_menu_take and
 * mouse_menu_screen; the F1 menu (debug_menu.c) and the Help page (smo_guide.c, a web page) have the mouse already.
 * TEST AIDS: SMO_MOUSE_TEST="<frame>:<x>,<y>[:<what>] ..." moves the pointer to (x, y) of the 1280x720 picture at that
 * presented frame, counted from the first frame a list of rows was seen (the title menu); what = L (left click), R (right click), U / D (a wheel notch up / down). SMO_MOUSE_LOG=1 says what the
 * lists' rows are and where the pointer chose. */
#include <windows.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include "coop_guest.h"

long long nvn_front_frame_next(void);                         /* nvn_gl.c */
int display_menu_held(void);                                  /* display.c: one of this port's menus holds the game */
int dbg_menu_open(void);                                      /* debug_menu.c */

/* ---------------------------------------------------------------- the window's side (display.c wndproc) */
static volatile LONG g_sx = -1, g_sy = -1;                    /* the pointer in the 1280x720 picture, 1/16 pixel */
static volatile LONG g_move_seq, g_lclick, g_rclick, g_wheel, g_hwheel;
static volatile ULONGLONG g_ui_seen;                          /* when the game last asked for a menu's decide */
static volatile LONG g_shown;                                 /* the pointer moved since the menu wanted it: shown */
static int g_log = -1;
static int logging(void) { if (g_log < 0) { const char *e = getenv("SMO_MOUSE_LOG"); g_log = e ? atoi(e) : 0; } return g_log; }

static int game_menu(void) { return GetTickCount64() - g_ui_seen < 250; }
int mouse_menu_pointer(void) {                                /* nnhid.c, display.c: the pointer is free (no mouse camera) */
    int on = game_menu() || display_menu_held() || dbg_menu_open();
    if (!on && g_shown) InterlockedExchange(&g_shown, 0);
    return on;
}
int mouse_menu_shown(void) { return g_shown; }
int mouse_menu_on_message(void *hwnd, unsigned m, uintptr_t w, intptr_t l, intptr_t *ret) {   /* 1 = handled, *ret the answer */
    HWND h = (HWND)hwnd;
    if (m == WM_MOUSEMOVE) {
        RECT rc; GetClientRect(h, &rc);
        int cw = rc.right > 0 ? rc.right : 1280, ch = rc.bottom > 0 ? rc.bottom : 720;
        LONG x = (LONG)((short)LOWORD(l)) * 1280 * 16 / cw, y = (LONG)((short)HIWORD(l)) * 720 * 16 / ch;
        if (x != g_sx || y != g_sy) { InterlockedExchange(&g_sx, x); InterlockedExchange(&g_sy, y); InterlockedIncrement(&g_move_seq); if (mouse_menu_pointer() && !g_shown) InterlockedExchange(&g_shown, 1); }
        return 0;
    }
    if (!mouse_menu_pointer() || dbg_menu_open()) return 0;  /* the F1 menu handles its own mouse */
    switch (m) {
    case WM_LBUTTONDOWN: InterlockedIncrement(&g_lclick); InterlockedExchange(&g_shown, 1); return 0;
    case WM_RBUTTONDOWN: InterlockedIncrement(&g_rclick); InterlockedExchange(&g_shown, 1); return 0;
    case WM_MOUSEWHEEL: {
        int d = GET_WHEEL_DELTA_WPARAM(w);
        if (GetKeyState(VK_SHIFT) & 0x8000) InterlockedExchangeAdd(&g_hwheel, -d); else InterlockedExchangeAdd(&g_wheel, d);
        *ret = 0; return 1; }
    case WM_MOUSEHWHEEL: InterlockedExchangeAdd(&g_hwheel, GET_WHEEL_DELTA_WPARAM(w)); *ret = 0; return 1;
    case WM_NCHITTEST: *ret = HTCLIENT; return 1;             /* no dragging of a borderless window by a click in a menu */
    case WM_SETCURSOR: if (LOWORD(l) == HTCLIENT) { SetCursor(g_shown ? LoadCursor(NULL, IDC_ARROW) : NULL); *ret = TRUE; return 1; } return 0;
    }
    return 0;
}

/* ---------------------------------------------------------------- this port's menus */
/* clicks and wheel notches since the last call (wheel: + = up), the pointer in the 1280x720 picture (0 = never moved) */
void mouse_menu_take(int *left, int *right, int *wheel, int *hwheel) {
    if (left) *left = (int)InterlockedExchange(&g_lclick, 0);
    if (right) *right = (int)InterlockedExchange(&g_rclick, 0);
    LONG wv = g_wheel, hv = g_hwheel;
    int nw = (int)(wv / 120), nh = (int)(hv / 120);
    if (nw) InterlockedExchangeAdd(&g_wheel, -nw * 120);
    if (nh) InterlockedExchangeAdd(&g_hwheel, -nh * 120);
    if (wheel) *wheel = nw;
    if (hwheel) *hwheel = nh;
}
int mouse_menu_screen(float *x, float *y, unsigned *seq) {    /* seq: changes when the pointer moved */
    if (g_sx < 0) return 0;
    *x = (float)g_sx / 16.0f; *y = (float)g_sy / 16.0f;
    if (seq) *seq = (unsigned)g_move_seq;
    return 1;
}

/* ---------------------------------------------------------------- test aid: a pointer and clicks by frame */
static struct { long long frame; float x, y; char what; } g_test[64];
static int g_test_n = -1, g_test_at;
static long long g_test_base = -1;                            /* the first frame a list answered */
static void test_events(long long f) {
    if (g_test_n < 0) {
        g_test_n = 0;
        const char *s = getenv("SMO_MOUSE_TEST");
        while (s && *s && g_test_n < 64) {
            long long fr; float x, y; char w = 0; int used = 0;
            if (sscanf(s, " %lld:%f,%f%n", &fr, &x, &y, &used) < 3) break;
            s += used;
            if (*s == ':') { w = s[1]; s += 2; }
            g_test[g_test_n].frame = fr; g_test[g_test_n].x = x; g_test[g_test_n].y = y; g_test[g_test_n].what = w; g_test_n++;
            while (*s == ' ') s++;
        }
        if (g_test_n) printf("mouse: %d test events (SMO_MOUSE_TEST)\n", g_test_n);
    }
    if (g_test_base < 0) return;
    f -= g_test_base;
    while (g_test_at < g_test_n && f >= g_test[g_test_at].frame) {
        int i = g_test_at++;
        InterlockedExchange(&g_sx, (LONG)(g_test[i].x * 16)); InterlockedExchange(&g_sy, (LONG)(g_test[i].y * 16)); InterlockedIncrement(&g_move_seq); InterlockedExchange(&g_shown, 1);
        switch (g_test[i].what) {
        case 'L': InterlockedIncrement(&g_lclick); break;
        case 'R': InterlockedIncrement(&g_rclick); break;
        case 'U': InterlockedExchangeAdd(&g_wheel, 120); break;
        case 'D': InterlockedExchangeAdd(&g_wheel, -120); break;
        }
        printf("mouse: test frame %lld: pointer %.0f,%.0f%s%c\n", f, g_test[i].x, g_test[i].y, g_test[i].what ? " " : "", g_test[i].what ? g_test[i].what : ' ');
    }
}

/* ---------------------------------------------------------------- the game's side: one answer per frame */
static struct { long long frame; uint64_t list; int cur, hover, target, pending; } g_nav = {-10, 0, -1, -1, -1, -1};
static long long g_frame = -1;
static int g_decide, g_decide_next, g_click, g_cancel, g_vdir, g_hdir, g_vprev, g_hprev, g_pending_age;
static LONG g_seq_seen;
static int g_moved;
static void latch(void) {
    long long f = nvn_front_frame_next();
    if (f == g_frame) return;
    g_frame = f;
    test_events(f);
    g_decide = g_decide_next; g_decide_next = 0; g_cancel = 0;
    LONG s = g_move_seq; g_moved = s != g_seq_seen; g_seq_seen = s;
    if (!game_menu() || display_menu_held()) { g_vdir = g_hdir = g_vprev = g_hprev = 0; return; }
    int nav = g_nav.frame >= f - 3;                           /* a list of rows answered lately */
    int l = (int)InterlockedExchange(&g_lclick, 0) > 0, r = (int)InterlockedExchange(&g_rclick, 0) > 0;
    if (r) g_cancel = 1;
    if (l && !nav) g_decide = 1;                              /* a talk, a message: anywhere */
    else if (l) g_click = 1;                                  /* a list: where it hit is known once its rows were measured (nav_set) */
    if (nav && g_nav.pending >= 0 && g_nav.cur != g_nav.pending && ++g_pending_age > 40) g_nav.pending = -1;   /* cannot be reached (disabled) */
    int v = 0;
    if (!g_vprev) {                                           /* every second frame: a press the game sees as new */
        LONG wv = g_wheel;
        if (wv >= 120) { v = -1; InterlockedExchangeAdd(&g_wheel, -120); }
        else if (wv <= -120) { v = 1; InterlockedExchangeAdd(&g_wheel, 120); }
        else if (nav && g_nav.target >= 0 && g_nav.cur >= 0 && g_nav.target != g_nav.cur) v = g_nav.target < g_nav.cur ? -1 : 1;
    }
    g_vprev = v != 0; g_vdir = v;
    int hd = 0;
    if (!g_hprev) {
        LONG hv = g_hwheel;
        if (hv >= 120) { hd = 1; InterlockedExchangeAdd(&g_hwheel, -120); }
        else if (hv <= -120) { hd = -1; InterlockedExchangeAdd(&g_hwheel, 120); }
    }
    g_hprev = hd != 0; g_hdir = hd;
    if (logging() && (g_decide || g_cancel || g_click)) printf("mouse: frame %lld: %s\n", f - (g_test_base > 0 ? g_test_base : 0), g_decide ? "decide" : g_click ? "click on a list" : "back");
}

static uint64_t g_skip[2][2];                                 /* [i] = {start, end} of the play's own callers */
static int skipped(Ctx *c) {
    uint64_t lr = c->x[30];
    for (int i = 0; i < 2; i++) if (lr >= g_skip[i][0] && lr < g_skip[i][1]) return 1;
    return 0;
}
static void answer(Ctx *c, void (*original)(Ctx *c), int mine) {
    int skip = skipped(c);
    original(c);
    if (skip) return;
    latch();
    if (mine) c->x[0] = 1;
}
static void decide_hook(Ctx *c, void (*original)(Ctx *c)) {
    if (!skipped(c)) g_ui_seen = GetTickCount64();
    answer(c, original, 0);
    if (!skipped(c) && g_decide) c->x[0] = 1;
}
static void cancel_hook(Ctx *c, void (*original)(Ctx *c)) { answer(c, original, 0); if (!skipped(c) && g_cancel) c->x[0] = 1; }
static void up_hook(Ctx *c, void (*original)(Ctx *c)) { answer(c, original, 0); if (!skipped(c) && g_vdir < 0) c->x[0] = 1; }
static void down_hook(Ctx *c, void (*original)(Ctx *c)) { answer(c, original, 0); if (!skipped(c) && g_vdir > 0) c->x[0] = 1; }
static void left_hook(Ctx *c, void (*original)(Ctx *c)) { answer(c, original, 0); if (!skipped(c) && g_hdir < 0) c->x[0] = 1; }
static void right_hook(Ctx *c, void (*original)(Ctx *c)) { answer(c, original, 0); if (!skipped(c) && g_hdir > 0) c->x[0] = 1; }

/* ---------------------------------------------------------------- the lists: which row is under the pointer */
static struct { uint64_t trans, exist, size, contain, parts_index; } F;
/* a row's bar: the parts layouts of the game's lists (SelectMenuParts, SelectMenuMiniParts, SelectCommonParts, ...) have
 * a window pane WinSelect (the white bar of the chosen row) or WinDeactive; a parts layout's root carries the parts pane's
 * name, so "RootPane" is no help */
static const char *const k_bar[] = {"WinSelect", "PicSelect", "WinDeactive", "WinBase", "All"};
typedef struct { float x, y, w, h; int ok, in; } Box;   /* in: the pointer is inside it (nn::ui2d::IsContain) */
static float g_px, g_py; static int g_pin;                /* the pointer in layout space this frame, g_pin = known */
static int pointer_layout(float *px, float *py) {             /* al::calcLayoutPosFromScreenPos: x - 640, 360 - y */
    if (g_sx < 0) return 0;
    *px = (float)g_sx / 16.0f - 640.0f; *py = 360.0f - (float)g_sy / 16.0f;
    return 1;
}
static Box row_box(Ctx *c, uint64_t actor) {                  /* a row (a LayoutActor of a parts pane) */
    Box b = {0};
    if (!actor) return b;
    uint64_t lay = actor + 8;                                 /* al::LayoutActor's IUseLayout */
    for (size_t i = 0; i < sizeof k_bar / sizeof k_bar[0]; i++) {
        const char *nm = k_bar[i];
        if (!(gcall(c, F.exist, lay, (uint64_t)(uintptr_t)nm, 0, 0) & 1)) continue;
        float t[2] = {0}, s[3] = {0};
        gcall(c, F.trans, (uint64_t)(uintptr_t)t, lay, (uint64_t)(uintptr_t)nm, 0);
        gcall(c, F.size, (uint64_t)(uintptr_t)s, lay, (uint64_t)(uintptr_t)nm, 0);
        b.x = t[0]; b.y = t[1]; b.w = s[0]; b.h = s[1]; b.ok = 1 + (int)i;
        if (g_pin && F.contain) { float p[2] = {g_px, g_py}; b.in = (int)(gcall(c, F.contain, lay, (uint64_t)(uintptr_t)nm, (uint64_t)(uintptr_t)p, 0) & 1); }
        if (b.w > 8.0f && b.h > 8.0f) break;                  /* else the next name, keeping this one's place */
    }
    return b;
}
/* boxes[i] of n rows (index i = the list's own index): the one under the pointer, -1 none. Rows are laid out one under
 * the other; a root pane often has no size of its own, then a row reaches half way to its neighbours. */
static int pick(Box *bx, int n, float px, float py) {
    float step = 0; int k = 0;
    for (int i = 0; i < n; i++) for (int j = i + 1; j < n; j++) if (bx[i].ok && bx[j].ok) {
        float d = fabsf(bx[i].y - bx[j].y);
        if (d > 4.0f && (step == 0 || d < step)) step = d;
        k++;
    }
    if (step == 0) step = 60.0f;
    for (int i = 0; i < n; i++) if (bx[i].in) return i;      /* the game's own test of the bar */
    int best = -1; float bd = 1e9f;
    for (int i = 0; i < n; i++) {
        if (bx[i].w > 8.0f && bx[i].h > 8.0f) continue;       /* a bar with a size: its own test said no */
        if (!bx[i].ok) continue;
        float hh = bx[i].h > 8.0f && bx[i].h < step * 1.5f ? bx[i].h * 0.5f : step * 0.5f;
        float hw = bx[i].w > 40.0f && bx[i].w < 1300.0f ? bx[i].w * 0.5f : 340.0f;
        float dy = fabsf(py - bx[i].y), dx = fabsf(px - bx[i].x);
        if (dy <= hh && dx <= hw && dy < bd) { bd = dy; best = i; }
    }
    (void)k;
    return best;
}
static void nav_set(Ctx *c, uint64_t list, int cur, Box *bx, int n, int base, const char *what) {
    (void)c;
    latch();
    if (g_test_base < 0) g_test_base = g_frame;
    float px, py;
    int hover = -1;
    if (g_shown && pointer_layout(&px, &py)) { int i = pick(bx, n, px, py); if (i >= 0) hover = base + i; }
    if (g_nav.list != list || (logging() > 1 && g_moved)) {
        if (g_nav.list != list) { g_nav.list = list; g_nav.target = g_nav.pending = -1; }
        if (logging()) {
            printf("mouse: %s %#llx, %d rows, chosen %d:", what, (unsigned long long)list, n, cur);
            for (int i = 0; i < n; i++) printf(" [%d %s %.0f,%.0f %.0fx%.0f]", base + i, bx[i].ok ? k_bar[bx[i].ok - 1] : "no pane", bx[i].x, bx[i].y, bx[i].w, bx[i].h);
            printf("\n");
        }
    }
    if (g_click) {                                            /* a click on a row: chosen and decided (next frame), beside the rows: nothing */
        g_click = 0;
        if (hover >= 0 && hover == cur) g_decide_next = 1;
        else if (hover >= 0) { g_nav.target = g_nav.pending = hover; g_pending_age = 0; }
    }
    if (g_nav.pending >= 0 && g_nav.pending == cur) { g_decide_next = 1; g_nav.pending = -1; }
    if (g_moved && hover >= 0 && hover != g_nav.target && hover != cur) { g_nav.target = hover; if (logging()) printf("mouse: pointer on row %d (chosen %d)\n", hover, cur); }
    if (g_nav.target == cur && g_nav.pending < 0) g_nav.target = -1;
    if (logging() && cur != g_nav.cur) printf("mouse: frame %lld: chosen row %d\n", g_frame - g_test_base, cur);
    g_nav.frame = g_frame; g_nav.cur = cur; g_nav.hover = hover;
}
#define MAXROWS 24
static void select_parts(Ctx *c, uint64_t self, int map, const char *what) {   /* MenuSelectParts, CommonSelectParts */
    int n = *(int32_t *)(uintptr_t)(self + 24), cur = *(int32_t *)(uintptr_t)(self + 28);
    uint64_t rows = *(uint64_t *)(uintptr_t)(self + 40);
    if (n <= 0 || n > MAXROWS || !rows) return;
    latch();                                                  /* this frame's pointer (and test events) before the rows are measured */
    g_pin = g_shown && pointer_layout(&g_px, &g_py);
    Box bx[MAXROWS];
    for (int i = 0; i < n; i++) {
        int k = map && F.parts_index ? (int)(int32_t)gcall(c, F.parts_index, self, (uint64_t)i, 0, 0) : i;
        bx[i] = k >= 0 && k < 8 ? row_box(c, *(uint64_t *)(uintptr_t)(rows + 8 * (uint64_t)k)) : (Box){0};
    }
    nav_set(c, self, cur, bx, n, 0, what);
}
static void menu_select_hook(Ctx *c, void (*original)(Ctx *c)) { select_parts(c, c->x[0], 1, "MenuSelectParts"); original(c); }
static void common_select_hook(Ctx *c, void (*original)(Ctx *c)) { select_parts(c, c->x[0], 0, "CommonSelectParts"); original(c); }
static void vlist_hook(Ctx *c, void (*original)(Ctx *c)) {     /* CommonVerticalList::update, every frame its owner shows it */
    uint64_t self = c->x[0];
    int parts = *(int32_t *)(uintptr_t)(self + 24), vis = *(int32_t *)(uintptr_t)(self + 56) - 1;
    int cur = *(int32_t *)(uintptr_t)(self + 60), top = *(int32_t *)(uintptr_t)(self + 104), count = *(int32_t *)(uintptr_t)(self + 156);   /* initData(n) */
    uint64_t arr = *(uint64_t *)(uintptr_t)(self + 32);
    { static uint64_t said; static int said_n; if (logging() && (said != self || said_n != count)) { said = self; said_n = count; printf("mouse: CommonVerticalList %#llx: parts %d, shown %d, chosen %d, top %d, entries %d\n", (unsigned long long)self, parts, vis, cur, top, count); } }
    if (vis > 0 && vis <= MAXROWS && vis < parts && arr && count > 0) {
        Box bx[MAXROWS]; int n = vis < count - top ? vis : count - top;
        latch();
        g_pin = g_shown && pointer_layout(&g_px, &g_py);
        if (n > 0) {
            for (int i = 0; i < n; i++) bx[i] = row_box(c, *(uint64_t *)(uintptr_t)(arr + 8 * (uint64_t)(i + 1)));
            nav_set(c, self, cur, bx, n, top, "CommonVerticalList");
        }
    }
    original(c);
}

static void confirm_hook(Ctx *c, void (*original)(Ctx *c)) {   /* al::WindowConfirm::exeWait: yes / no windows of the system */
    uint64_t self = c->x[0];
    int n = *(int32_t *)(uintptr_t)(self + 304), cur = *(int32_t *)(uintptr_t)(self + 308), parts = *(int32_t *)(uintptr_t)(self + 328);
    uint64_t arr = *(uint64_t *)(uintptr_t)(self + 336);
    if (n > 0 && n <= parts && n <= MAXROWS && arr) {
        latch();
        g_pin = g_shown && pointer_layout(&g_px, &g_py);
        Box bx[MAXROWS];
        for (int i = 0; i < n; i++) bx[i] = row_box(c, *(uint64_t *)(uintptr_t)(arr + 8 * (uint64_t)i));
        nav_set(c, self, cur, bx, n, 0, "WindowConfirm");
    }
    original(c);
}

void mouse_menu_install(void) {                               /* boot.c, while hooks go in */
    void modapi_begin_install(void);
    modapi_begin_install();
    static const struct { const char *name; uint32_t size; } skip[2] = {
        {"_ZN14InputSeparator6updateEv", 192}, {"_ZN2rs33checkTriggerDecideWithRequestIconEPN2al9LiveActorERKN4sead7Vector3IfEEf", 220}};
    for (int i = 0; i < 2; i++) { uint64_t a = modapi_symbol(skip[i].name); if (a) { g_skip[i][0] = a; g_skip[i][1] = a + skip[i].size; } }
    F.trans = modapi_symbol("_ZN2al13calcPaneTransEPN4sead7Vector2IfEEPKNS_10IUseLayoutEPKc");
    F.exist = modapi_symbol("_ZN2al11isExistPaneEPKNS_10IUseLayoutEPKc");
    F.size = modapi_symbol("_ZN2al12calcPaneSizeEPN4sead7Vector3IfEEPKNS_10IUseLayoutEPKc");
    F.contain = modapi_symbol("_ZN2al18isContainPointPaneEPKNS_10IUseLayoutEPKcRKN4sead7Vector2IfEE");
    F.parts_index = modapi_symbol("_ZNK15MenuSelectParts14calcPartsIndexEi");
    static const struct { const char *name; void (*fn)(Ctx *, void (*)(Ctx *)); } h[] = {
        {"_ZN2rs17isTriggerUiDecideEPKN2al18IUseSceneObjHolderE", decide_hook},
        {"_ZN2rs17isTriggerUiDecideEPK14GameDataHolder", decide_hook},
        {"_ZN2rs17isTriggerUiCancelEPKN2al18IUseSceneObjHolderE", cancel_hook},
        {"_ZN2rs13isTriggerUiUpEPKN2al18IUseSceneObjHolderE", up_hook},
        {"_ZN2rs12isRepeatUiUpEPKN2al18IUseSceneObjHolderE", up_hook},
        {"_ZN2rs10isHoldUiUpEPKN2al18IUseSceneObjHolderE", up_hook},
        {"_ZN2rs15isTriggerUiDownEPKN2al18IUseSceneObjHolderE", down_hook},
        {"_ZN2rs14isRepeatUiDownEPKN2al18IUseSceneObjHolderE", down_hook},
        {"_ZN2rs12isHoldUiDownEPKN2al18IUseSceneObjHolderE", down_hook},
        {"_ZN2rs15isTriggerUiLeftEPKN2al18IUseSceneObjHolderE", left_hook},
        {"_ZN2rs14isRepeatUiLeftEPKN2al18IUseSceneObjHolderE", left_hook},
        {"_ZN2rs12isHoldUiLeftEPKN2al18IUseSceneObjHolderE", left_hook},
        {"_ZN2rs16isTriggerUiRightEPKN2al18IUseSceneObjHolderE", right_hook},
        {"_ZN2rs15isRepeatUiRightEPKN2al18IUseSceneObjHolderE", right_hook},
        {"_ZN2rs13isHoldUiRightEPKN2al18IUseSceneObjHolderE", right_hook},
        {"_ZN15MenuSelectParts9exeSelectEv", menu_select_hook},
        {"_ZN17CommonSelectParts9exeSelectEv", common_select_hook},
        {"_ZN18CommonVerticalList6updateEv", vlist_hook},
        {"_ZN2al13WindowConfirm7exeWaitEv", confirm_hook},
    };
    int bad = 0;
    if (!F.trans || !F.exist || !F.size) bad++;
    for (size_t i = 0; i < sizeof h / sizeof h[0]; i++) if (modapi_hook_name(h[i].name, h[i].fn)) { bad++; printf("mouse: %s not found\n", h[i].name); }
    if (bad) printf("mouse: the menus' mouse is incomplete (%d functions not found)\n", bad);
}
