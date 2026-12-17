/* debug_menu.c - PC port: the F1 debug menu and the performance overlay.
 *
 * F1 (display.c's window procedure) opens and closes a menu in the top-left corner of the game window. Up / Down pick an
 * entry, Left / Right change it, Enter runs an action, Esc or F1 closes it; the mouse works as well (click an entry, click
 * its left or right half to step a value back or forth). While the menu is open the keyboard does not reach the game and
 * the mouse is not the camera (nnhid.c asks dbg_menu_open); the game itself keeps running.
 *
 * The performance overlay (off / FPS / detailed) is drawn in a corner of the window on every frame: frames per second,
 * frame time (average, worst, 1% low) with a graph of the last 120 frames, draws per frame, shader and pipeline jobs
 * still being compiled, Vulkan memory and the process's memory.
 *
 * Live settings: the overlay, vsync (the swapchain is made again), what a draw does when its shader is not ready yet,
 * anisotropic filtering (textures made from then on), volume, mouse camera / sensitivity / invert, fullscreen. The
 * internal resolution scale is written to graphics.ini and applies from the next start. "Save settings" writes everything
 * to config\graphics.ini and config\controllers.ini so the next start has it too.
 *
 * Threads: keys and mouse arrive on the window thread, the picture is made on the render thread (dbg_render, called
 * by nvn_vk_draw.c's overlay_draw); g_cs guards the shared state.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include <stdarg.h>
#include <windows.h>
#include <psapi.h>
#include "gfx_options.h"
#include "smo_hud.h"

int coop_join_screen(char *head, size_t hc, char *l1, size_t c1, char *l2, size_t c2, float *prog);   /* coop_save.c */

void display_toggle_fullscreen(void);                         /* display.c, window thread */
void smo_capture_request(void);                               /* nvn_vk_draw.c */
void nvn_vk_set_present(int present);                         /* nvn_vk.c: 0 clock, 1 vsync, 2 off, 3 mailbox */
void smo_audio_set_volume(int percent);                       /* smo_audio.c */
void nnpad_mouse_set(int camera, float sensitivity, int invert);   /* nnpad_sdl.c */
int nnpad_mouse_camera(void); float nnpad_mouse_sensitivity(void); int nnpad_mouse_invert(void);

static CRITICAL_SECTION g_cs;
static volatile LONG g_cs_ready;
static void lock(void) { if (!g_cs_ready) { static volatile LONG once; if (!InterlockedExchange(&once, 1)) { InitializeCriticalSection(&g_cs); g_cs_ready = 1; } else while (!g_cs_ready) Sleep(0); } EnterCriticalSection(&g_cs); }
static void unlock(void) { LeaveCriticalSection(&g_cs); }
static int trylock(void) { if (!g_cs_ready) { lock(); return 1; } return TryEnterCriticalSection(&g_cs) != 0; }

static volatile LONG g_open;            /* the menu is shown */
static int g_overlay = -1;              /* 0 off, 1 FPS, 2 detailed; -1 = not read from graphics.ini yet */
static int g_corner;                    /* 0 top left, 1 top right, 2 bottom left, 3 bottom right */
static int g_sel;                       /* selected entry */
static int g_volume = -1;               /* percent */
static char g_note[160];                /* a line under the menu ("Saved", "Applies after a restart") */
static ULONGLONG g_note_until;
static volatile LONG g_dirty = 1;       /* the picture must be made again */

/* ---------------------------------------------------------------- frame statistics (render thread) */
#define NHIST 300
static double g_hist[NHIST];            /* ms between presented frames, newest at g_hpos - 1 */
static int g_hpos, g_hcount;
static LONG64 g_last_tick;
static double g_fps, g_avg, g_worst, g_low1, g_shown_fps;
static volatile LONG64 g_shown, g_shown_at;             /* pictures the frame interpolation's presenter showed (dbg_note_shown) */
static LONG64 g_shown_t0;
void dbg_note_shown(void) { InterlockedIncrement64(&g_shown); }
static ULONGLONG g_stat_at;

void dbg_frame_tick(void) {
    LARGE_INTEGER now, fq;
    QueryPerformanceCounter(&now); QueryPerformanceFrequency(&fq);
    if (g_last_tick) {
        double ms = (double)(now.QuadPart - g_last_tick) * 1000.0 / (double)fq.QuadPart;
        if (ms > 0 && ms < 2000) { g_hist[g_hpos] = ms; g_hpos = (g_hpos + 1) % NHIST; if (g_hcount < NHIST) g_hcount++; }
    }
    g_last_tick = now.QuadPart;
    ULONGLONG t = GetTickCount64();
    if (t - g_stat_at >= 250 && g_hcount) {                    /* the numbers change four times a second */
        g_stat_at = t;
        int n = g_hcount < 60 ? g_hcount : 60;
        double sum = 0, worst = 0;
        for (int i = 0; i < n; i++) { double v = g_hist[(g_hpos - 1 - i + NHIST) % NHIST]; sum += v; if (v > worst) worst = v; }
        g_avg = sum / n; g_worst = worst; g_fps = g_avg > 0 ? 1000.0 / g_avg : 0;
        double sorted[NHIST]; int m = g_hcount;                /* 1% low: the frame rate of the slowest 1% of the last 300 frames */
        for (int i = 0; i < m; i++) sorted[i] = g_hist[i];
        for (int i = 1; i < m; i++) { double v = sorted[i]; int j = i - 1; while (j >= 0 && sorted[j] < v) { sorted[j + 1] = sorted[j]; j--; } sorted[j + 1] = v; }
        int k = m / 100 > 0 ? m / 100 : 1; double s1 = 0;
        for (int i = 0; i < k; i++) s1 += sorted[i];
        g_low1 = s1 > 0 ? 1000.0 / (s1 / k) : 0;
        {   LONG64 sh = g_shown;
            if (g_shown_t0) g_shown_fps = (double)(sh - g_shown_at) * 1000.0 / (double)(t - (ULONGLONG)g_shown_t0);
            g_shown_at = sh; g_shown_t0 = (LONG64)t;
        }
        InterlockedExchange(&g_dirty, 1);
    }
}

/* ---------------------------------------------------------------- settings */
static char g_cfg_dir[MAX_PATH];
static const char *cfg_path(const char *name, char *out, size_t cap) {
    if (!g_cfg_dir[0]) {
        const GfxOptions *go = gfx_options();
        snprintf(g_cfg_dir, sizeof g_cfg_dir, "%s", go->path);
        char *s = strrchr(g_cfg_dir, '\\'); if (!s) s = strrchr(g_cfg_dir, '/');
        if (s) *s = 0; else snprintf(g_cfg_dir, sizeof g_cfg_dir, "..\\config");
    }
    snprintf(out, cap, "%s\\%s", g_cfg_dir, name);
    return out;
}
/* key = value in a section ("" = before any section) of an .ini file: replaced in place, or added at the section's end */
static void ini_set(const char *path, const char *section, const char *key, const char *value) {
    FILE *f = fopen(path, "rb");
    char *text = NULL; size_t n = 0;
    if (f) { fseek(f, 0, SEEK_END); n = (size_t)ftell(f); fseek(f, 0, SEEK_SET); text = malloc(n + 1); n = fread(text, 1, n, f); text[n] = 0; fclose(f); }
    else { text = calloc(1, 1); }
    size_t cap = n + 512;
    char *out = malloc(cap), cur[64] = "";
    size_t o = 0;
    int done = 0, in_sect = section[0] == 0, inserted_at_end = 0;
    char *line = text;
    #define EMIT(s, len) do { if (o + (len) + 4 > cap) { cap = (cap + (len)) * 2; out = realloc(out, cap); } memcpy(out + o, s, len); o += len; } while (0)
    char add[200]; int addn = snprintf(add, sizeof add, "%s = %s\r\n", key, value);
    while (*line) {
        char *e = strchr(line, '\n'); size_t len = e ? (size_t)(e - line + 1) : strlen(line);
        char t[512]; size_t tl = len < sizeof t - 1 ? len : sizeof t - 1; memcpy(t, line, tl); t[tl] = 0;
        char *p = t; while (*p == ' ' || *p == '\t') p++;
        if (*p == '[') {
            if (in_sect && !done && section[0]) { EMIT(add, (size_t)addn); done = 1; }
            char *q = strchr(p, ']'); if (q) *q = 0;
            snprintf(cur, sizeof cur, "%s", p + 1);
            in_sect = !_stricmp(cur, section);
        } else if (in_sect && !done && *p && *p != ';' && *p != '#') {
            char *eq = strchr(p, '=');
            if (eq) {
                char k[64]; size_t kl = (size_t)(eq - p); while (kl && (p[kl - 1] == ' ' || p[kl - 1] == '\t')) kl--;
                if (kl < sizeof k) { memcpy(k, p, kl); k[kl] = 0; if (!_stricmp(k, key)) { EMIT(add, (size_t)addn); done = 1; line += len; continue; } }
            }
        }
        EMIT(line, len);
        line += len;
    }
    if (!done) {
        if (section[0] && !in_sect) { char h[80]; int hn = snprintf(h, sizeof h, "\r\n[%s]\r\n", section); EMIT(h, (size_t)hn); }
        EMIT(add, (size_t)addn); inserted_at_end = 1;
    }
    (void)inserted_at_end;
    #undef EMIT
    f = fopen(path, "wb");
    if (f) { fwrite(out, 1, o, f); fclose(f); }
    free(text); free(out);
}
static void ini_get(const char *path, const char *key, char *out, size_t cap) {   /* the first "key = value" of the file (graphics.ini has no sections) */
    FILE *f = fopen(path, "rb");
    out[0] = 0;
    if (!f) return;
    char line[512];
    while (fgets(line, sizeof line, f)) {
        char *p = line; while (*p == ' ' || *p == '\t') p++;
        if (*p == ';' || *p == '#' || *p == '[') continue;
        char *eq = strchr(p, '='); if (!eq) continue;
        char *k = p, *ke = eq; while (ke > k && (ke[-1] == ' ' || ke[-1] == '\t')) ke--;
        if ((size_t)(ke - k) != strlen(key) || _strnicmp(k, key, strlen(key))) continue;
        char *v = eq + 1; while (*v == ' ' || *v == '\t') v++;
        size_t vl = strcspn(v, "\r\n;"); while (vl && (v[vl - 1] == ' ' || v[vl - 1] == '\t')) vl--;
        snprintf(out, cap, "%.*s", (int)vl, v);
        break;
    }
    fclose(f);
}
static void settings_init(void) {
    if (g_overlay >= 0) return;
    char p[MAX_PATH], v[64];
    cfg_path("graphics.ini", p, sizeof p);
    ini_get(p, "performance_overlay", v, sizeof v);
    g_overlay = !_stricmp(v, "fps") ? 1 : !_stricmp(v, "detailed") ? 2 : 0;
    if (getenv("SMO_DBG_OPEN") && atoi(getenv("SMO_DBG_OPEN"))) g_open = 1;      /* TEST: the menu open from the start */
    ini_get(p, "overlay_corner", v, sizeof v);
    g_corner = !_stricmp(v, "top_right") ? 1 : !_stricmp(v, "bottom_left") ? 2 : !_stricmp(v, "bottom_right") ? 3 : 0;
    const char *vol = getenv("SMO_VOLUME");
    g_volume = vol ? atoi(vol) : 100;
    if (g_volume < 0) g_volume = 0;
    if (g_volume > 100) g_volume = 100;
}
/* PC port: achievement pop-ups. launcher/achievements.py (started with the game by scripts/run.py) appends
 * "title<TAB>description" lines to <userdata>\achievements\popups.txt; they are taken from there and shown one after the
 * other for five seconds, centred at the top. graphics.ini achievement_popups = off: taken and dropped. */
const char *fs_user_root(void);                    /* nnfs.c */
static struct { char t[160], d[224], h[48]; } g_pop[16];       /* h: the heading ("" = an achievement) */
static char g_hint[96];                                    /* a line in the corner (the online menu's key on the title screen) */
static int g_npop, g_pop_on = -1;
static ULONGLONG g_pop_until, g_pop_polled;
static void popup_poll(void) {
    ULONGLONG now = GetTickCount64();
    if (g_pop_until && now >= g_pop_until) {           /* the shown one is done: the next one */
        g_pop_until = 0;
        if (g_npop) { memmove(g_pop, g_pop + 1, sizeof g_pop[0] * (size_t)(g_npop - 1)); g_npop--; }
        InterlockedExchange(&g_dirty, 1);
    }
    if (g_npop && !g_pop_until) { g_pop_until = now + 5000; InterlockedExchange(&g_dirty, 1); }
    if (now - g_pop_polled < 500) return;
    g_pop_polled = now;
    if (g_pop_on < 0) { char p[MAX_PATH], v[16]; cfg_path("graphics.ini", p, sizeof p); ini_get(p, "achievement_popups", v, sizeof v); g_pop_on = _stricmp(v, "off") != 0; }
    char q[MAX_PATH], r[MAX_PATH];
    snprintf(q, sizeof q, "%s\\achievements\\popups.txt", fs_user_root());
    snprintf(r, sizeof r, "%s\\achievements\\popups.reading", fs_user_root());
    if (GetFileAttributesA(q) == INVALID_FILE_ATTRIBUTES || !MoveFileExA(q, r, MOVEFILE_REPLACE_EXISTING)) return;
    FILE *f = fopen(r, "rb");
    char line[512];
    while (f && fgets(line, sizeof line, f)) {
        line[strcspn(line, "\r\n")] = 0;
        char *tab = strchr(line, '\t');
        if (tab) *tab = 0;
        { void coop_save_popup(const char *title, const char *text); if (line[0]) coop_save_popup(line, tab ? tab + 1 : ""); }   /* coop_save.c: the host's go to everyone */
        if (!line[0] || !g_pop_on || g_npop >= 16) continue;
        snprintf(g_pop[g_npop].t, sizeof g_pop[0].t, "%s", line);
        snprintf(g_pop[g_npop].d, sizeof g_pop[0].d, "%s", tab ? tab + 1 : "");
        g_pop[g_npop].h[0] = 0;
        g_npop++;
    }
    if (f) fclose(f);
    DeleteFileA(r);
}
static void textu(HDC dc, int x, int y, COLORREF c, const char *utf8) {      /* UTF-8 text (umlauts of the pop-ups) */
    WCHAR w[256];
    int n = MultiByteToWideChar(CP_UTF8, 0, utf8, -1, w, 256);
    SetTextColor(dc, c); if (n > 1) TextOutW(dc, x, y, w, n - 1);
}
static void note(const char *s) { snprintf(g_note, sizeof g_note, "%s", s); g_note_until = GetTickCount64() + 3500; InterlockedExchange(&g_dirty, 1); }

static GfxOptions *opts(void) { return (GfxOptions *)gfx_options(); }     /* a static struct in gfx_options.c: changed in place */
static const char *const k_overlay[] = {"Off", "FPS", "Detailed"};
static const char *const k_corner[] = {"Top left", "Top right", "Bottom left", "Bottom right"};
static const char *const k_vsync[] = {"Clock (lowest latency)", "On", "Off", "Mailbox"};
static const char *const k_wait[] = {"Wait (correct picture)", "Skip (no stutter)"};
static const int k_aniso[] = {0, 2, 4, 8, 16};
static const float k_scale[] = {0.25f, 0.5f, 0.75f, 1.0f};
static const char *const k_unf[] = {"Keep running", "Pause game", "Run muted"};

enum { E_OVERLAY, E_CORNER, E_VSYNC, E_WAIT, E_ANISO, E_SCALE, E_VOLUME, E_UNF, E_MCAM, E_MSENS, E_MINV, E_PAD, E_FULL, E_SHOT, E_SAVE, E_CLOSE, E_COUNT };
static const char *const k_label[E_COUNT] = {"Performance overlay", "Overlay position", "VSync", "Missing shader", "Anisotropic filtering",
    "Resolution scale", "Volume", "When in background", "Mouse camera", "Mouse sensitivity", "Invert mouse Y", "Controller (player 1)",
    "Toggle fullscreen (F11)", "Screenshot (F12)", "Save settings", "Close"};
static const char *const k_group[E_COUNT] = {"PERFORMANCE", NULL, "GRAPHICS", NULL, NULL, NULL, "AUDIO & INPUT", NULL, NULL, NULL, NULL, NULL, "TOOLS", NULL, NULL, NULL};
/* PC port: which pad is player 1 (controllers.ini [players] player1 = <GUID> | auto); nnpad_sdl.c reloads the file within a
 * second and hands the slot over. Automatic = the first pad that comes (shared with the keyboard). */
int nnpad_devices(char (*names)[80], char (*guids)[40], int max);
const char *nnpad_player_guid(int p);
static char g_pad_choice[40];                /* what was chosen last ("" = automatic): shown until the file is read again */
static int g_pad_chosen;
static void pad_value(char *out, size_t cap) {
    char names[8][80], guids[8][40];
    int n = nnpad_devices(names, guids, 8);
    const char *cur = g_pad_chosen ? g_pad_choice : nnpad_player_guid(0);
    if (!cur[0]) { snprintf(out, cap, n ? "Automatic" : "Automatic (none connected)"); return; }
    for (int i = 0; i < n; i++) if (!_stricmp(guids[i], cur)) { snprintf(out, cap, "%.40s", names[i]); return; }
    snprintf(out, cap, "Not connected");
}
static void pad_step(int dir) {
    char names[8][80], guids[8][40], p[MAX_PATH];
    int n = nnpad_devices(names, guids, 8), at = 0;
    const char *cur = g_pad_chosen ? g_pad_choice : nnpad_player_guid(0);
    for (int i = 0; i < n; i++) if (cur[0] && !_stricmp(guids[i], cur)) at = i + 1;
    at = (at + dir + n + 1) % (n + 1);
    snprintf(g_pad_choice, sizeof g_pad_choice, "%s", at ? guids[at - 1] : ""); g_pad_chosen = 1;
    ini_set(cfg_path("controllers.ini", p, sizeof p), "players", "player1", at ? guids[at - 1] : "auto");
    note(at ? "Player 1 uses this controller (saved)" : "Player 1: the first controller that comes (saved)");
}

static int idx_of_aniso(int a) { for (int i = 0; i < 5; i++) if (k_aniso[i] == a) return i; return 0; }
static int idx_of_scale(float s) { int b = 3; for (int i = 0; i < 4; i++) if (fabsf(k_scale[i] - s) < 0.01f) b = i; return b; }
static void value_text(int e, char *out, size_t cap) {
    const GfxOptions *go = gfx_options();
    switch (e) {
    case E_OVERLAY: snprintf(out, cap, "%s", k_overlay[g_overlay]); break;
    case E_CORNER: snprintf(out, cap, "%s", k_corner[g_corner]); break;
    case E_VSYNC: snprintf(out, cap, "%s", k_vsync[go->present & 3]); break;
    case E_WAIT: snprintf(out, cap, "%s", k_wait[go->shader_skip ? 1 : 0]); break;
    case E_ANISO: if (go->aniso) snprintf(out, cap, "%dx", go->aniso); else snprintf(out, cap, "Game default"); break;
    case E_SCALE: snprintf(out, cap, "%d%%  (restart)", (int)(go->scale * 100 + 0.5f)); break;
    case E_VOLUME: snprintf(out, cap, "%d%%", g_volume); break;
    case E_UNF: snprintf(out, cap, "%s", k_unf[go->unfocused % 3]); break;
    case E_MCAM: snprintf(out, cap, "%s", nnpad_mouse_camera() ? "On" : "Off"); break;
    case E_MSENS: snprintf(out, cap, "%.1f", nnpad_mouse_sensitivity()); break;
    case E_MINV: snprintf(out, cap, "%s", nnpad_mouse_invert() ? "On" : "Off"); break;
    case E_PAD: pad_value(out, cap); break;
    default: out[0] = 0;
    }
}
static void change(int e, int dir) {      /* window thread */
    GfxOptions *go = opts();
    switch (e) {
    case E_OVERLAY: g_overlay = (g_overlay + 3 + dir) % 3; break;
    case E_CORNER: g_corner = (g_corner + 4 + dir) % 4; break;
    case E_VSYNC: go->present = (go->present + 4 + dir) & 3; nvn_vk_set_present(go->present); break;
    case E_WAIT: go->shader_skip = !go->shader_skip; break;
    case E_ANISO: { int i = idx_of_aniso(go->aniso); i = (i + 5 + dir) % 5; go->aniso = k_aniso[i]; note("Applies to textures loaded from now on"); break; }
    case E_SCALE: { int i = idx_of_scale(go->scale); i += dir; if (i < 0) i = 0; if (i > 3) i = 3; go->scale = k_scale[i]; note("Resolution scale: saved, applies after a restart"); {
        char p[MAX_PATH], v[16]; snprintf(v, sizeof v, "%.2f", go->scale); ini_set(cfg_path("graphics.ini", p, sizeof p), "", "resolution_scale", v); } break; }
    case E_VOLUME: g_volume += dir * 10; if (g_volume < 0) g_volume = 0; if (g_volume > 100) g_volume = 100; smo_audio_set_volume(g_volume); break;
    case E_UNF: go->unfocused = (go->unfocused + 3 + dir) % 3; break;
    case E_MCAM: nnpad_mouse_set(!nnpad_mouse_camera(), nnpad_mouse_sensitivity(), nnpad_mouse_invert()); break;
    case E_MSENS: { float s = nnpad_mouse_sensitivity() + 0.1f * (float)dir; if (s < 0.1f) s = 0.1f; if (s > 10.0f) s = 10.0f; nnpad_mouse_set(nnpad_mouse_camera(), s, nnpad_mouse_invert()); break; }
    case E_MINV: nnpad_mouse_set(nnpad_mouse_camera(), nnpad_mouse_sensitivity(), !nnpad_mouse_invert()); break;
    case E_PAD: pad_step(dir); break;
    default: break;
    }
    InterlockedExchange(&g_dirty, 1);
}
static void save_all(void) {
    const GfxOptions *go = gfx_options();
    char p[MAX_PATH], v[32];
    static const char *const vs[4] = {"clock", "on", "off", "mailbox"}, *const ov[3] = {"off", "fps", "detailed"}, *const cn[4] = {"top_left", "top_right", "bottom_left", "bottom_right"};
    cfg_path("graphics.ini", p, sizeof p);
    ini_set(p, "", "vsync", vs[go->present & 3]);
    ini_set(p, "", "shader_wait", go->shader_skip ? "skip" : "hold");
    ini_set(p, "", "unfocused", go->unfocused == 1 ? "pause" : go->unfocused == 2 ? "run_muted" : "run");
    if (go->aniso) snprintf(v, sizeof v, "%d", go->aniso); else snprintf(v, sizeof v, "game");
    ini_set(p, "", "anisotropic_filtering", v);
    snprintf(v, sizeof v, "%.2f", go->scale); ini_set(p, "", "resolution_scale", v);
    ini_set(p, "", "performance_overlay", ov[g_overlay]);
    ini_set(p, "", "overlay_corner", cn[g_corner]);
    cfg_path("controllers.ini", p, sizeof p);
    ini_set(p, "mouse", "camera", nnpad_mouse_camera() ? "on" : "off");
    snprintf(v, sizeof v, "%.1f", nnpad_mouse_sensitivity()); ini_set(p, "mouse", "sensitivity", v);
    ini_set(p, "mouse", "invert_y", nnpad_mouse_invert() ? "on" : "off");
    note("Saved to config\\graphics.ini and controllers.ini");
}
static void activate(int e) {             /* window thread */
    switch (e) {
    case E_FULL: display_toggle_fullscreen(); break;
    case E_SHOT: smo_capture_request(); note("Screenshot saved to the album folder"); break;
    case E_SAVE: save_all(); break;
    case E_CLOSE: InterlockedExchange(&g_open, 0); break;
    default: change(e, 1); break;
    }
    InterlockedExchange(&g_dirty, 1);
}

/* ---------------------------------------------------------------- input (window thread) */
/* PC port: the key overview (controllers.ini [hotkeys] keys_overlay, F3): every binding of the keyboard, the shortcuts
 * and the buttons of a converted Switch code mod (exefs.c, keybinds.ini). Shown while the menu is closed. */
static volatile LONG g_keys;
int nnpad_kb_vk(int idx);
int nnpad_hotkey_vk(int which);
int exefs_keybind_lines(const char **out, int max);
static const char *const k_key_label[26] = {"Jump / confirm (A)", "Back (B)", "Cap (X)", "Cap throw (Y)", "Left stick press", "Right stick press",
    "Camera behind (L)", "R", "Crouch / roll (ZL)", "Crouch (ZR)", "Pause (+)", "Map (-)", "D-pad left", "D-pad up", "D-pad right",
    "D-pad down", "Move left", "Move forward", "Move right", "Move back", "Camera left", "Camera up", "Camera right", "Camera down",
    "Shake (motion)", "Spin throw"};
static void vk_name(int vk, char *out, size_t cap) {
    if (!vk) { snprintf(out, cap, "-"); return; }
    switch (vk) {
    case VK_LBUTTON: snprintf(out, cap, "Left mouse"); return;
    case VK_RBUTTON: snprintf(out, cap, "Right mouse"); return;
    case VK_MBUTTON: snprintf(out, cap, "Middle mouse"); return;
    case VK_XBUTTON1: snprintf(out, cap, "Mouse 4"); return;
    case VK_XBUTTON2: snprintf(out, cap, "Mouse 5"); return;
    }
    static const struct { int vk; const char *n; } en[] = {        /* English, as the rest of the overlay (GetKeyNameText follows the keyboard's language) */
        {VK_SPACE, "Space"}, {VK_SHIFT, "Shift"}, {VK_LSHIFT, "Left Shift"}, {VK_RSHIFT, "Right Shift"}, {VK_CONTROL, "Ctrl"},
        {VK_LCONTROL, "Left Ctrl"}, {VK_RCONTROL, "Right Ctrl"}, {VK_MENU, "Alt"}, {VK_TAB, "Tab"}, {VK_ESCAPE, "Esc"},
        {VK_RETURN, "Enter"}, {VK_BACK, "Backspace"}, {VK_LEFT, "Left"}, {VK_RIGHT, "Right"}, {VK_UP, "Up"}, {VK_DOWN, "Down"},
        {VK_INSERT, "Insert"}, {VK_DELETE, "Delete"}, {VK_HOME, "Home"}, {VK_END, "End"}, {VK_PRIOR, "Page Up"}, {VK_NEXT, "Page Down"},
        {VK_CAPITAL, "Caps Lock"},
    };
    for (size_t i = 0; i < sizeof en / sizeof en[0]; i++) if (en[i].vk == vk) { snprintf(out, cap, "%s", en[i].n); return; }
    if (vk >= VK_F1 && vk <= VK_F24) { snprintf(out, cap, "F%d", vk - VK_F1 + 1); return; }
    UINT sc = MapVirtualKeyA((UINT)vk, MAPVK_VK_TO_VSC);
    LONG l = (LONG)(sc << 16);
    if (vk == VK_LEFT || vk == VK_RIGHT || vk == VK_UP || vk == VK_DOWN || vk == VK_INSERT || vk == VK_DELETE || vk == VK_HOME ||
        vk == VK_END || vk == VK_PRIOR || vk == VK_NEXT || vk == VK_RCONTROL || vk == VK_RMENU || vk == VK_DIVIDE) l |= 1 << 24;
    if (!sc || !GetKeyNameTextA(l, out, (int)cap)) snprintf(out, cap, "0x%02x", vk);
}
int dbg_menu_open(void) { return g_open; }
void dbg_toggle_keys(void) { InterlockedExchange(&g_keys, !g_keys); InterlockedExchange(&g_dirty, 1); }      /* console.c */
void dbg_set_overlay(int mode) { settings_init(); g_overlay = mode; InterlockedExchange(&g_dirty, 1); }
double dbg_current_fps(void) { return g_shown_fps > 1 ? g_shown_fps : g_fps; }
int dbg_overlay_mode(void) { settings_init(); return g_overlay; }
static RECT g_item_rc[E_COUNT];           /* client coordinates of each entry, from the last picture */
static RECT g_panel_rc;
int dbg_on_key(int vk) {
    settings_init();
    {   int nnpad_hotkey_vk(int which); int hk = nnpad_hotkey_vk(1);         /* controllers.ini [hotkeys] debug_menu (F1 by default) */
        if (hk && vk == hk) { InterlockedExchange(&g_open, !g_open); InterlockedExchange(&g_dirty, 1); return 1; }
        int ck = nnpad_hotkey_vk(3);                                         /* console (F9): console.c */
        if (ck && vk == ck) { void console_toggle(void); console_toggle(); return 1; }
        int kk = nnpad_hotkey_vk(2);                                         /* keys_overlay (F3) */
        if (kk && vk == kk) { InterlockedExchange(&g_keys, !g_keys); InterlockedExchange(&g_dirty, 1); return 1; } }
    if (!g_open) return 0;
    lock();
    switch (vk) {
    case VK_UP: g_sel = (g_sel + E_COUNT - 1) % E_COUNT; break;
    case VK_DOWN: g_sel = (g_sel + 1) % E_COUNT; break;
    case VK_LEFT: if (g_sel < E_FULL) change(g_sel, -1); break;
    case VK_RIGHT: if (g_sel < E_FULL) change(g_sel, 1); break;
    case VK_RETURN: case VK_SPACE: activate(g_sel); break;
    case VK_ESCAPE: InterlockedExchange(&g_open, 0); break;
    default: unlock(); return 0;      /* other keys (F11, F12, ...) go on as usual */
    }
    InterlockedExchange(&g_dirty, 1);
    unlock();
    return 1;
}
int dbg_on_mouse(int msg, int x, int y) {
    if (!g_open) return 0;
    POINT pt = {x, y};
    if (!PtInRect(&g_panel_rc, pt)) return 0;
    lock();
    for (int e = 0; e < E_COUNT; e++) {
        if (!PtInRect(&g_item_rc[e], pt)) continue;
        if (msg == WM_MOUSEMOVE) { if (g_sel != e) { g_sel = e; InterlockedExchange(&g_dirty, 1); } }
        else if (msg == WM_LBUTTONDOWN) {
            g_sel = e;
            if (e < E_FULL) { int mid = (g_item_rc[e].left + g_item_rc[e].right) / 2; change(e, x < mid + (g_item_rc[e].right - g_item_rc[e].left) / 6 && x > mid ? -1 : 1); }
            else activate(e);
        } else if (msg == WM_RBUTTONDOWN && e < E_FULL) { g_sel = e; change(e, -1); }
        break;
    }
    unlock();
    return 1;
}

/* ---------------------------------------------------------------- the picture (render thread) */
typedef struct { long long draws, jobs, vk_mem_mb; int width, height; } DbgInfo;
static void fill(HDC dc, int x, int y, int w, int h, COLORREF c) { RECT r = {x, y, x + w, y + h}; HBRUSH b = CreateSolidBrush(c); FillRect(dc, &r, b); DeleteObject(b); }
static void text(HDC dc, int x, int y, COLORREF c, const char *fmt, ...) {
    char buf[256]; va_list ap; va_start(ap, fmt); vsnprintf(buf, sizeof buf, fmt, ap); va_end(ap);
    SetTextColor(dc, c); TextOutA(dc, x, y, buf, (int)strlen(buf));
}
/* the boxes' look, after the game's own menus: a night-blue to violet panel, a gold frame with a thin inner line and
 * small gold corner diamonds */
static void odyssey_frame(HDC dc, int pw, int ph, double k) {
    for (int y = 0; y < ph; y++) {                               /* top: deep night blue, bottom: violet */
        float t = ph > 1 ? (float)y / (float)(ph - 1) : 0;
        fill(dc, 0, y, pw, 1, RGB((int)(16 + 26 * t), (int)(18 + 6 * t), (int)(46 + 30 * t)));
    }
    int b = (int)(3 * k) > 2 ? (int)(3 * k) : 2, in = b + (int)(3 * k) + 1;
    COLORREF gold = RGB(246, 185, 59), pale = RGB(150, 120, 70);
    fill(dc, 0, 0, pw, b, gold); fill(dc, 0, ph - b, pw, b, gold); fill(dc, 0, 0, b, ph, gold); fill(dc, pw - b, 0, b, ph, gold);
    fill(dc, in, in, pw - 2 * in, 1, pale); fill(dc, in, ph - in - 1, pw - 2 * in, 1, pale);
    fill(dc, in, in, 1, ph - 2 * in, pale); fill(dc, pw - in - 1, in, 1, ph - 2 * in, pale);
    int d = (int)(5 * k) > 3 ? (int)(5 * k) : 3;
    int cx[4] = { in, pw - in - 1, in, pw - in - 1 }, cy[4] = { in, in, ph - in - 1, ph - in - 1 };
    for (int i = 0; i < 4; i++) for (int r = -d; r <= d; r++) { int half = d - (r < 0 ? -r : r); fill(dc, cx[i] - half, cy[i] + r, 2 * half + 1, 1, gold); }
}
static HFONT heading_font(int px) {                             /* round and heavy, as the game's titles; Segoe UI where it is missing */
    HFONT f = CreateFontA(-px, 0, 0, 0, FW_BOLD, 0, 0, 0, DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY, 0, "Arial Rounded MT Bold");
    char face[64] = ""; HDC dc = CreateCompatibleDC(NULL);
    if (f && dc) { HGDIOBJ o = SelectObject(dc, f); GetTextFaceA(dc, sizeof face, face); SelectObject(dc, o); }
    if (dc) DeleteDC(dc);
    if (f && !_stricmp(face, "Arial Rounded MT Bold")) return f;
    if (f) DeleteObject(f);
    return CreateFontA(-px, 0, 0, 0, FW_BLACK, 0, 0, 0, DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY, 0, "Segoe UI");
}
static void graph(HDC dc, int x, int y, int w, int h) {
    fill(dc, x, y, w, h, RGB(24, 28, 52));
    HPEN line16 = CreatePen(PS_DOT, 1, RGB(80, 90, 140));
    HGDIOBJ old = SelectObject(dc, line16);
    int y16 = y + h - (int)(16.67 / 50.0 * h), y33 = y + h - (int)(33.3 / 50.0 * h);
    MoveToEx(dc, x, y16, NULL); LineTo(dc, x + w, y16);
    MoveToEx(dc, x, y33, NULL); LineTo(dc, x + w, y33);
    int n = g_hcount < 120 ? g_hcount : 120;
    for (int i = 0; i < n; i++) {
        double v = g_hist[(g_hpos - n + i + NHIST) % NHIST];
        int bh = (int)(v / 50.0 * h); if (bh > h) bh = h; if (bh < 1) bh = 1;
        int bx = x + w - (n - i) * w / 120;
        COLORREF c = v < 18.0 ? RGB(110, 220, 150) : v < 34.0 ? RGB(246, 185, 59) : RGB(235, 80, 90);
        fill(dc, bx, y + h - bh, w / 120 > 1 ? w / 120 : 1, bh, c);
    }
    SelectObject(dc, old); DeleteObject(line16);
}
/* ---------------------------------------------------------------- the pictures in the game's look (smo_hud.c) */
void dbg_toast(const char *heading, const char *title, const char *text);
void dbg_hint(const char *text);
/* SMO_HUD_DEMO=toast|join|keys|menu|perf|hint (test aid): shows that picture by itself, to look at it */
static const char *hud_demo(void) {      /* "cycle": each of them in turn, six seconds each */
    static const char *d; static int read;
    if (!read) { read = 1; d = getenv("SMO_HUD_DEMO"); }
    static const char *const all[6] = {"toast", "join", "keys", "menu", "perf", "hint"};
    if (d && !_stricmp(d, "cycle")) return all[(GetTickCount64() / 6000) % 6];
    return d;
}
static int demo_is(const char *w) { const char *d = hud_demo(); return d && !_stricmp(d, w); }
#define C_WHITE 0xfffcf4ffu
#define C_DIM   0xd2d2dcffu
#define C_GOLD  0xffd24affu
#define C_DARK  0x4d4241ffu
#define C_PANEL 0x0c0c16dcu
static uint32_t fps_colour(double f) { return f >= 57 ? 0x78e6a0ffu : f >= 45 ? 0xf6b93bffu : 0xf05a64ffu; }
static void hud_graph(float x, float y, float w, float h, float k) {
    hud_panel(x, y, w, h, 6 * k, 0xffffff18u, 0);
    float y16 = y + h - (float)(16.67 / 50.0) * h, y33 = y + h - (float)(33.3 / 50.0) * h;
    hud_rect(x + 4 * k, y16, w - 8 * k, 1, 0xffffff30u); hud_rect(x + 4 * k, y33, w - 8 * k, 1, 0xffffff20u);
    int n = g_hcount < 120 ? g_hcount : 120;
    float bw = (w - 8 * k) / 120.0f;
    for (int i = 0; i < n; i++) {
        double v = g_hist[(g_hpos - n + i + NHIST) % NHIST];
        float bh = (float)(v / 50.0) * (h - 6 * k); if (bh > h - 6 * k) bh = h - 6 * k; if (bh < 1) bh = 1;
        hud_rect(x + 4 * k + (float)(120 - n + i) * bw, y + h - 3 * k - bh, bw > 1.5f ? bw - 0.5f : bw, bh, v < 18.0 ? 0x78e6a0ffu : v < 34.0 ? 0xf6b93bffu : 0xf05a64ffu);
    }
}
/* the FPS line and the numbers under it (overlay "Detailed" and the top of the F1 menu); returns the height used */
static float hud_stats(float x, float y, float w, float k, const DbgInfo *in, int compact) {
    float cy = y;
    double f = g_shown_fps > 1 ? g_shown_fps : g_fps;
    float fw = hud_text(x, cy, 30 * k, g_shown_fps > 1 ? 0x78e6a0ffu : fps_colour(g_fps), HUD_TITLE | HUD_SHADOW, "%.0f FPS", f);
    if (g_shown_fps > 1) hud_text(x + fw + 14 * k, cy + 9 * k, 19 * k, C_WHITE, HUD_SHADOW, "game %.0f fps   %.2f ms   1%% low %.0f", g_fps, g_avg, g_low1);
    else hud_text(x + fw + 14 * k, cy + 9 * k, 19 * k, C_WHITE, HUD_SHADOW, "%.2f ms   worst %.1f   1%% low %.0f", g_avg, g_worst, g_low1);
    cy += 40 * k;
    if (compact) return cy - y;                          /* a low window: the F1 menu without the graph and the numbers */
    hud_graph(x, cy, w, 56 * k, k); cy += 66 * k;
    PROCESS_MEMORY_COUNTERS_EX pm; memset(&pm, 0, sizeof pm); pm.cb = sizeof pm;
    K32GetProcessMemoryInfo(GetCurrentProcess(), (PROCESS_MEMORY_COUNTERS *)&pm, sizeof pm);
    float lh = 26 * k, px = 18 * k;
    hud_text(x, cy, px, C_DIM, HUD_SHADOW, "Draws %lld   Shader jobs %lld", in->draws, in->jobs); cy += lh;
    hud_text(x, cy, px, C_DIM, HUD_SHADOW, "RAM %llu MB   VRAM %lld MB", (unsigned long long)(pm.WorkingSetSize >> 20), in->vk_mem_mb); cy += lh;
    {   int interp = gfx_options()->interp, mult = gfx_options()->interp_mult;
        if (interp) { hud_text(x, cy, px, C_DIM, HUD_SHADOW, "Frame generation %s%s", mult ? "x" : "display", mult ? (const char *[]){"", "", "2", "3", "4", "5", "6"}[mult < 7 ? mult : 2] : ""); cy += lh; } }
    hud_text(x, cy, px, C_DIM, HUD_SHADOW, "%dx%d   scale %d%%   vsync %s", in->width, in->height, (int)(gfx_options()->scale * 100 + .5f), (gfx_options()->present & 3) == 1 ? "on" : (gfx_options()->present & 3) == 2 ? "off" : (gfx_options()->present & 3) == 3 ? "mailbox" : "clock");
    cy += lh;
    return cy - y;
}
static int stats_lines(void) { return 3 + (gfx_options()->interp ? 1 : 0); }
static void key_cap(float x, float y, float h, float k, const char *name) {    /* a key's name on a small white key */
    float px = 17 * k, tw = hud_text_width(name, px, 0), w = tw + 16 * k;
    if (w < h * 1.4f) w = h * 1.4f;
    hud_panel(x, y, w, h, 6 * k, 0xf8f6f0ffu, 0);
    hud_rect(x + 3 * k, y + h - 3 * k, w - 6 * k, 2 * k, 0x00000018u);
    hud_text(x + w * 0.5f, y + (h - px * 1.2f) * 0.5f, px, 0x2a2a30ffu, HUD_CENTRE, "%s", name);
}
/* the picture for dbg_render in the game's look; -1 = the game's pieces are not there (the plain picture then) */
static int hud_picture(unsigned char *bgra, int maxw, int maxh, int win_w, int win_h, const DbgInfo *in, int *w, int *h, int *x, int *y,
                       int open, int mode, int keys, int join, int pop, int hint, const char *jh, const char *j1, const char *j2, float jp,
                       const char **modl, int nmod) {
    if (!hud_ready()) return -1;
    float k = (float)(win_h / 1080.0); if (k < 0.7f) k = 0.7f; if (k > 2.0f) k = 2.0f;
    int compact = 0;
    {   /* the tall boxes made smaller where the window is low (their heights at k = 1, the margins with them) */
        float u = 0;
        if (keys && !pop && !join) u = 22 + 46 + 13 * 34 + 12 + 34 + 2 * 34 + 30 + (nmod ? 12 + 34 + (float)((nmod + 1) / 2) * 34 : 0) + 22 + 28 + 28;
        else if (open) { int groups = 0; for (int e = 0; e < E_COUNT; e++) if (k_group[e]) groups++;
            u = 22 + 50 + 40 + 66 + 26 * (float)stats_lines() + 6 + (float)groups * 40 + (float)E_COUNT * 36 + (g_note[0] ? 32 : 0) + 40 + 22 + 28 + 28;
            if (u * k > (float)maxh) {                   /* too high: first without the graph and with closer rows (the letters stay as large) */
                compact = 1;
                u = 22 + 50 + 40 + 6 + (float)groups * 34 + (float)E_COUNT * 30 + (g_note[0] ? 32 : 0) + 40 + 22 + 28 + 28;
            } }
        if (u > 0 && u * k > (float)maxh) k = (float)maxh / u;
    }
    float S = 14 * k, m = 14 * k, pad = 22 * k;
    float pw = 0, ph = 0;
    if (pop) {
        const char *hd = g_pop[0].h[0] ? g_pop[0].h : "ACHIEVEMENT UNLOCKED";
        int desc = g_pop[0].d[0] != 0;
        float hh = (desc ? 118 : 92) * k, cs = hh * 1.3f, tx0 = S + cs * 0.92f;
        if (!hud_begin(8, 8)) return -1;
        float tw = hud_text_width(g_pop[0].t, 30 * k, HUD_TITLE), t2 = hud_text_width(hd, 19 * k, HUD_TITLE), t3 = desc ? hud_text_width(g_pop[0].d, 21 * k, 0) : 0;
        if (t2 > tw) tw = t2; if (t3 > tw) tw = t3;
        if (tw < 300 * k) tw = 300 * k;
        float px0 = S + cs * 0.42f;
        pw = tx0 + tw + hh * 0.5f + S; ph = cs + 2 * S;
        if (pw > maxw) pw = (float)maxw; if (ph > maxh) ph = (float)maxh;
        if (!hud_begin((int)pw, (int)ph)) return -1;
        float py = S + (cs - hh) * 0.5f;
        hud_pill(px0 + 2 * k, py + 4 * k, pw - S - px0, hh, 0x00000040u);      /* a soft shadow */
        hud_pill(px0, py, pw - S - px0, hh, 0x0c0c18c8u);
        hud_cappy(S, S, cs);
        float cy = py + (hh - (desc ? 88 : 62) * k) * 0.5f;
        hud_text(tx0, cy, 19 * k, C_GOLD, HUD_TITLE | HUD_SHADOW, "%s", hd); cy += 25 * k;
        hud_text(tx0, cy, 30 * k, C_WHITE, HUD_TITLE | HUD_SHADOW, "%s", g_pop[0].t); cy += 37 * k;
        if (desc) hud_text(tx0, cy, 21 * k, C_DIM, HUD_SHADOW, "%s", g_pop[0].d);
        *x = (int)((win_w - pw) / 2); *y = (int)(m * 2 - S);
    } else if (join) {
        float ww = 700 * k, wh = 230 * k;
        pw = ww + 2 * S; ph = wh + 2 * S;
        if (pw > maxw) pw = (float)maxw; if (ph > maxh) ph = (float)maxh;
        if (!hud_begin((int)pw, (int)ph)) return -1;
        hud_panel(S, S, ww, wh, 22 * k, 0xffffffffu, 1);
        float tx = S + 40 * k, cy = S + 30 * k, bw = ww - 80 * k, bh = 20 * k;
        hud_text(tx, cy, 34 * k, 0x1e1e23ffu, HUD_TITLE, "%s", jh); cy += 52 * k;
        hud_text(tx, cy, 23 * k, 0x3c3c44ffu, 0, "%s", j1); cy += 44 * k;
        hud_pill(tx, cy, bw, bh, 0xdcdad4ffu);
        if (jp >= 0) { float f = jp > 1 ? 1 : jp; if (f * bw > bh) hud_pill(tx, cy, f * bw, bh, 0xf2be1effu); else if (f > 0) hud_pill(tx, cy, bh, bh, 0xf2be1effu); }
        else {                                            /* no progress known: a piece running to and fro */
            float t = (float)(GetTickCount64() % 1600) / 1600.0f, u = t < 0.5f ? t * 2 : 2 - t * 2, sw = bw * 0.25f;
            hud_pill(tx + (bw - sw) * u, cy, sw, bh, 0xf2be1effu);
        }
        hud_save_icon(S + ww - 50 * k, S + 46 * k, 40 * k, -(float)(GetTickCount64() % 1000) * 0.36f, 0xf2be1effu);
        cy += bh + 20 * k;
        hud_text(tx, cy, 19 * k, 0x6e6e78ffu, 0, "%s", j2);
        *x = (int)((win_w - pw) / 2); *y = (int)(win_h * 2 / 3 - ph / 2);
    } else if (hint) {
        float px = 22 * k, hh = 50 * k;
        if (!hud_begin(8, 8)) return -1;
        float tw = hud_text_width(g_hint, px, HUD_TITLE);
        pw = tw + hh + 2 * S; ph = hh + 2 * S;
        if (pw > maxw) pw = (float)maxw;
        if (!hud_begin((int)pw, (int)ph)) return -1;
        hud_pill(S, S, pw - 2 * S, hh, 0x0c0c18b4u);
        hud_text(S + hh * 0.5f, S + (hh - px * 1.25f) * 0.5f, px, C_WHITE, HUD_TITLE | HUD_SHADOW, "%s", g_hint);
        *x = (g_corner & 1) ? (int)(win_w - pw - m + S) : (int)(m - S); *y = (g_corner & 2) ? (int)(win_h - ph - m + S) : (int)(m - S);
    } else if (keys) {
        float ww = 700 * k, lh = 34 * k, colw = (ww - 2 * pad) / 2;
        float wh = pad + 46 * k + 13 * lh + 12 * k + 34 * k + 2 * lh + 30 * k + (nmod ? 12 * k + 34 * k + (float)((nmod + 1) / 2) * lh : 0) + pad;
        pw = ww + 2 * S; ph = wh + 2 * S;
        if (pw > maxw) pw = (float)maxw; if (ph > maxh) ph = (float)maxh;
        if (!hud_begin((int)pw, (int)ph)) return -1;
        hud_panel(S, S, ww, wh, 22 * k, C_PANEL, 1);
        float x0 = S + pad, cy = S + pad;
        hud_text(x0, cy, 32 * k, C_WHITE, HUD_TITLE | HUD_SHADOW, "Keys");
        { char hn[32]; vk_name(nnpad_hotkey_vk(2), hn, sizeof hn); hud_text(S + ww - pad, cy + 10 * k, 18 * k, C_DIM, HUD_RIGHT | HUD_SHADOW, "%s closes", hn); }
        cy += 40 * k; hud_rect(x0, cy, ww - 2 * pad, 2 * k, 0xd8b43cc0u); cy += 6 * k;
        for (int i = 0; i < 26; i++) {
            char kn[40]; vk_name(nnpad_kb_vk(i), kn, sizeof kn);
            float cx = x0 + (float)(i / 13) * colw, ry = cy + (float)(i % 13) * lh;
            hud_text(cx, ry + 6 * k, 19 * k, C_WHITE, HUD_SHADOW, "%s", k_key_label[i]);
            key_cap(cx + colw * 0.6f, ry + 3 * k, lh - 7 * k, k, kn);
        }
        cy += 13 * lh + 12 * k;
        hud_text(x0, cy, 22 * k, C_GOLD, HUD_TITLE | HUD_SHADOW, "Shortcuts"); cy += 34 * k;
        {   static const char *const hl[4] = {"amiibo menu", "Debug menu", "This overview", "Console"};
            for (int i = 0; i < 4; i++) { char kn[40]; vk_name(nnpad_hotkey_vk(i), kn, sizeof kn); float cx = x0 + (float)(i / 2) * colw, ry = cy + (float)(i % 2) * lh;
                hud_text(cx, ry + 6 * k, 19 * k, C_WHITE, HUD_SHADOW, "%s", hl[i]); key_cap(cx + colw * 0.6f, ry + 3 * k, lh - 7 * k, k, kn); }
            cy += 2 * lh; }
        hud_text(x0, cy + 4 * k, 18 * k, C_DIM, HUD_SHADOW, "F11 fullscreen   F12 screenshot   Alt frees the mouse"); cy += 30 * k;
        if (nmod) {
            cy += 12 * k; hud_text(x0, cy, 22 * k, C_GOLD, HUD_TITLE | HUD_SHADOW, "Mod buttons"); hud_text(S + ww - pad, cy + 4 * k, 17 * k, C_DIM, HUD_RIGHT | HUD_SHADOW, "keybinds.ini, launcher: Controls"); cy += 34 * k;
            for (int i = 0; i < nmod; i++) hud_text(x0 + (float)(i & 1) * colw, cy + (float)(i / 2) * lh + 6 * k, 19 * k, C_WHITE, HUD_SHADOW, "%s", modl[i]);
        }
        *x = (int)((win_w - pw) / 2); *y = (int)((win_h - ph) / 2);
    } else if (!open && mode == 1) {
        if (!hud_begin(8, 8)) return -1;
        double f = g_shown_fps > 1 ? g_shown_fps : g_fps;
        char a[32], b[32]; snprintf(a, sizeof a, "%.0f FPS", f);
        if (g_shown_fps > 1) snprintf(b, sizeof b, "game %.0f", g_fps); else snprintf(b, sizeof b, "%.2f ms", g_avg);
        float aw = hud_text_width(a, 28 * k, HUD_TITLE), bw = hud_text_width(b, 18 * k, 0), hh = 50 * k;
        pw = aw + bw + 14 * k + hh + 2 * S; ph = hh + 2 * S;
        if (!hud_begin((int)pw, (int)ph)) return -1;
        hud_pill(S, S, pw - 2 * S, hh, 0x0c0c18b4u);
        hud_text(S + hh * 0.5f, S + 9 * k, 28 * k, g_shown_fps > 1 ? 0x78e6a0ffu : fps_colour(g_fps), HUD_TITLE | HUD_SHADOW, "%s", a);
        hud_text(S + hh * 0.5f + aw + 14 * k, S + 17 * k, 18 * k, C_DIM, HUD_SHADOW, "%s", b);
        *x = (g_corner & 1) ? (int)(win_w - pw - m + S) : (int)(m - S); *y = (g_corner & 2) ? (int)(win_h - ph - m + S) : (int)(m - S);
    } else {
        int groups = 0; for (int e = 0; e < E_COUNT; e++) if (k_group[e]) groups++;
        float ww = 520 * k, lh = (compact ? 30 : 36) * k, gh = (compact ? 34 : 40) * k;
        float wh = pad + (open ? 50 * k : 0) + 40 * k + (compact ? 0 : 66 * k + 26 * k * (float)stats_lines()) + 6 * k;
        if (open) wh += (float)groups * gh + (float)E_COUNT * lh + (g_note[0] ? 32 * k : 0) + 40 * k;
        wh += pad;
        pw = ww + 2 * S; ph = wh + 2 * S;
        if (pw > maxw) pw = (float)maxw; if (ph > maxh) ph = (float)maxh;
        if (!hud_begin((int)pw, (int)ph)) return -1;
        hud_panel(S, S, ww, wh, 22 * k, C_PANEL, 1);
        float x0 = S + pad, cy = S + pad, iw = ww - 2 * pad;
        if (open) {
            hud_text(x0, cy, 32 * k, C_WHITE, HUD_TITLE | HUD_SHADOW, "Debug menu");
            hud_text(S + ww - pad, cy + 10 * k, 18 * k, C_DIM, HUD_RIGHT | HUD_SHADOW, "Esc close");
            cy += 42 * k; hud_rect(x0, cy, iw, 2 * k, 0xd8b43cc0u); cy += 8 * k;
        }
        cy += hud_stats(x0, cy, iw, k, in, compact) + 6 * k;
        if (open) {
            float ox = (float)m - S, oy = (float)m - S;            /* where the picture goes: the rows' mouse rectangles */
            lock();
            for (int e = 0; e < E_COUNT; e++) {
                if (k_group[e]) { cy += gh - 32 * k; hud_text(x0, cy, 20 * k, C_GOLD, HUD_TITLE | HUD_SHADOW, "%s", k_group[e]); cy += 32 * k; }
                float rx = x0 - 8 * k, rw = iw + 16 * k, rh = lh - 4 * k;
                char v[64]; value_text(e, v, sizeof v);
                if (e == g_sel) {
                    hud_bar(rx, cy, rw, rh, 10 * k);
                    hud_cursor(rx + 4 * k, cy - 3 * k, 36 * k);
                    hud_text(x0 + 38 * k, cy + (lh - 4 * k - 22 * k) * 0.5f, 20 * k, C_DARK, 0, "%s", k_label[e]);
                    if (v[0]) {
                        float vx = x0 + iw - 26 * k;
                        float vw = hud_text(vx, cy + (lh - 4 * k - 22 * k) * 0.5f, 20 * k, C_DARK, HUD_RIGHT, "%s", v);
                        if (e < E_FULL) { hud_arrow(vx - vw - 14 * k, cy + rh * 0.5f, 18 * k, 1, C_DARK); hud_arrow(x0 + iw - 8 * k, cy + rh * 0.5f, 18 * k, 0, C_DARK); }
                    }
                } else {
                    hud_text(x0 + 8 * k, cy + (lh - 4 * k - 22 * k) * 0.5f, 20 * k, C_WHITE, HUD_SHADOW, "%s", k_label[e]);
                    if (v[0]) hud_text(x0 + iw - 26 * k, cy + (lh - 4 * k - 22 * k) * 0.5f, 20 * k, 0xffe58cffu, HUD_RIGHT | HUD_SHADOW, "%s", v);
                }
                g_item_rc[e].left = (LONG)(ox + rx); g_item_rc[e].top = (LONG)(oy + cy); g_item_rc[e].right = (LONG)(ox + rx + rw); g_item_rc[e].bottom = (LONG)(oy + cy + lh);
                cy += lh;
            }
            g_panel_rc.left = (LONG)(ox + S); g_panel_rc.top = (LONG)(oy + S); g_panel_rc.right = (LONG)(ox + S + ww); g_panel_rc.bottom = (LONG)(oy + S + wh);
            unlock();
            if (g_note[0]) { cy += 6 * k; hud_text(x0, cy, 19 * k, C_GOLD, HUD_SHADOW, "%s", g_note); cy += 26 * k; }
            cy += 10 * k;
            hud_text(x0, cy, 17 * k, C_DIM, HUD_SHADOW, "Up/Down select   Left/Right change   Enter run");
            *x = (int)ox; *y = (int)oy;
        } else {
            *x = (g_corner & 1) ? (int)(win_w - pw - m + S) : (int)(m - S); *y = (g_corner & 2) ? (int)(win_h - ph - m + S) : (int)(m - S);
        }
    }
    hud_end(bgra, (int)pw);
    *w = (int)pw; *h = (int)ph;
    if (*x < 0) *x = 0; if (*y < 0) *y = 0;
    return 1;
}
/* Makes the picture into bgra (at most maxw x maxh); *w / *h get its size, *x / *y where it goes in the window (client
 * pixels). Returns 0 when nothing is to be shown. */
/* TEST: SMO_DBG_DUMP=<file.bmp> writes the picture once, after 40 pictures (about 10 s) */
static void dbg_dump(const unsigned char *bgra, int pw, int ph, int pop) {
    static int dumped; static long frames; const char *dp = getenv("SMO_DBG_DUMP");
    const char *dw = getenv("SMO_DBG_DUMP_WHAT");                 /* "popup": only a picture with an achievement pop-up counts */
    if (dp && !dumped && (!dw || _stricmp(dw, "popup") || pop) && ++frames > (dw ? 3 : 40)) {
        FILE *df = fopen(dp, "wb");
        if (df) {
            unsigned int sz = (unsigned int)(pw * ph * 4), hdr[13] = {0}; unsigned short bmk = 0x4d42;
            hdr[0] = 54 + sz; hdr[2] = 54; hdr[3] = 40; hdr[4] = (unsigned int)pw; hdr[5] = (unsigned int)-ph; hdr[6] = 1u | (32u << 16); hdr[8] = sz;
            fwrite(&bmk, 2, 1, df); fwrite(hdr, 4, 13, df); fwrite(bgra, 1, sz, df); fclose(df); dumped = 1;
        }
    }
}
static int render_locked(unsigned char *bgra, int maxw, int maxh, int win_w, int win_h, const DbgInfo *in, int *w, int *h, int *x, int *y);
/* the Vulkan back end's picture thread (nvn_vk_draw.c): the whole picture under the lock (the key and mouse handlers, the
 * pop-ups of other threads wait the few milliseconds); a change made while it is drawn marks the next one */
int dbg_render(unsigned char *bgra, int maxw, int maxh, int win_w, int win_h, const DbgInfo *in, int *w, int *h, int *x, int *y) {
    lock();
    InterlockedExchange(&g_dirty, 0);
    int r = render_locked(bgra, maxw, maxh, win_w, win_h, in, w, h, x, y);
    unlock();
    return r;
}
static int render_locked(unsigned char *bgra, int maxw, int maxh, int win_w, int win_h, const DbgInfo *in, int *w, int *h, int *x, int *y) {
    settings_init();
    int open = g_open, mode = g_overlay, keys = g_keys && !g_open;
    char jh[96], j1[160], j2[160]; float jp = -1;
    int join = !open && !keys && coop_join_screen(jh, sizeof jh, j1, sizeof j1, j2, sizeof j2, &jp);   /* the joining screen */
    int pop = !open && !keys && !join && g_pop_until && g_npop;          /* an achievement pop-up: instead of the overlay for five seconds */
    if (demo_is("menu")) open = 1;
    if (demo_is("keys")) keys = 1;
    if (demo_is("perf")) mode = 2;
    if (hud_demo()) dbg_hint(demo_is("hint") ? "ONLINE GAMES   F4 / X" : NULL);
    if (demo_is("join")) {
        join = 1; float t = (float)(GetTickCount64() % 9000) / 9000.0f;
        snprintf(jh, sizeof jh, "Joining Player 1's game"); snprintf(j1, sizeof j1, t < 0.3f ? "Connecting ..." : "Receiving the host's save");
        snprintf(j2, sizeof j2, "File 1   %d of 2098 KB", (int)(t * 2098)); jp = t < 0.3f ? -1.0f : (t - 0.3f) / 0.7f;
    }
    int hint = !open && !keys && !pop && !join && !mode && g_hint[0];
    if (pop || join) mode = 0;
    if (!open && !mode && !keys && !pop && !hint && !join) return 0;
    const char *modl[24]; int nmod = keys ? exefs_keybind_lines(modl, 24) : 0;
    if (g_note_until && GetTickCount64() > g_note_until) { g_note_until = 0; g_note[0] = 0; }
    {   int r = hud_picture(bgra, maxw, maxh, win_w, win_h, in, w, h, x, y, open, mode, keys, join, pop, hint, jh, j1, j2, jp, modl, nmod);
        if (r > 0) dbg_dump(bgra, *w, *h, pop);
        if (r >= 0) return r; }
    double k = win_h / 1080.0; if (k < 0.7) k = 0.7; if (k > 2.0) k = 2.0;
    int fs = (int)(17 * k), lh = (int)(23 * k), pad = (int)(12 * k);
    int pw, ph;
    if (open) {                     /* the same steps as the drawing below: title, FPS line, graph, three lines, four group heads, the entries, note, hint */
        int groups = 0; for (int e = 0; e < E_COUNT; e++) if (k_group[e]) groups++;
        pw = (int)(470 * k);
        ph = pad + (lh + (int)(4 * k)) * 2 + (int)(60 * k) + lh * (3 + (gfx_options()->interp ? 1 : 0)) + groups * (lh + (int)(6 * k)) + lh * E_COUNT + (g_note[0] ? lh + (int)(4 * k) : 0) + lh * 2 + pad;
    }
    else if (join) { pw = (int)(620 * k); ph = pad * 3 + (int)(lh * 1.6) + lh + (int)(18 * k) + lh + (int)(14 * k); }
    else if (pop) { pw = (int)(480 * k); ph = pad * 2 + lh * 3 + (int)(10 * k); }
    else if (keys) { pw = (int)(640 * k); ph = pad * 2 + lh * (2 + 13 + 1 + 3 + (nmod ? 1 + (nmod + 1) / 2 : 0)) + (int)(20 * k); }
    else if (hint) { pw = (int)(330 * k); ph = pad * 2 + lh; }
    else if (mode == 1) { pw = (int)(190 * k); ph = pad * 2 + lh; }
    else { pw = (int)(440 * k); ph = pad * 2 + lh * (5 + (gfx_options()->interp ? 1 : 0)) + (int)(56 * k); }
    if (pw > maxw) pw = maxw;
    if (ph > maxh) ph = maxh;
    BITMAPINFO bi; void *bits = NULL;
    memset(&bi, 0, sizeof bi);
    bi.bmiHeader.biSize = sizeof bi.bmiHeader; bi.bmiHeader.biWidth = pw; bi.bmiHeader.biHeight = -ph; bi.bmiHeader.biPlanes = 1; bi.bmiHeader.biBitCount = 32;
    HDC dc = CreateCompatibleDC(NULL);
    HBITMAP bm = dc ? CreateDIBSection(dc, &bi, DIB_RGB_COLORS, &bits, NULL, 0) : NULL;
    if (!bm) { if (dc) DeleteDC(dc); return 0; }
    HGDIOBJ oldbm = SelectObject(dc, bm);
    HFONT f = CreateFontA(-fs, 0, 0, 0, FW_SEMIBOLD, 0, 0, 0, DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY, 0, "Segoe UI");
    HFONT fb = heading_font((int)(fs * 1.15));
    HGDIOBJ oldf = SelectObject(dc, f);
    SetBkMode(dc, TRANSPARENT);
    odyssey_frame(dc, pw, ph, k);
    COLORREF white = RGB(245, 240, 228), dim = RGB(170, 175, 205), gold = RGB(246, 185, 59), green = RGB(110, 220, 150), red = RGB(235, 90, 100);
    COLORREF fpsc = g_fps >= 57 ? green : g_fps >= 45 ? gold : red;
    int cy = pad;
    if (hint) {
        textu(dc, pad + (int)(8 * k), cy, white, g_hint);
    } else if (join) {
        HFONT fh = heading_font((int)(fs * 1.6));
        int tx = pad + (int)(10 * k), bw = pw - 2 * tx, bh = (int)(14 * k);
        SelectObject(dc, fh); textu(dc, tx, cy, gold, jh); cy += (int)(lh * 1.6) + (int)(4 * k);
        SelectObject(dc, fb); textu(dc, tx, cy, white, j1); cy += lh + (int)(10 * k);
        if (jp >= 0) {                                           /* the progress bar: gold in a dark groove */
            if (jp > 1) jp = 1;
            fill(dc, tx, cy, bw, bh, RGB(10, 10, 30)); fill(dc, tx, cy, bw, 1, RGB(150, 120, 70)); fill(dc, tx, cy + bh - 1, bw, 1, RGB(150, 120, 70));
            int fw = (int)((bw - 4) * jp);
            if (fw > 0) { fill(dc, tx + 2, cy + 2, fw, bh - 4, gold); fill(dc, tx + 2, cy + 2, fw, (bh - 4) / 3, RGB(255, 225, 140)); }
        } else {                                                 /* no progress known: a gold dot running along */
            int dots = 12, on = (int)((GetTickCount64() / 120) % dots), step = bw / dots;
            for (int i = 0; i < dots; i++) fill(dc, tx + i * step + step / 3, cy + bh / 3, bh / 2, bh / 2, i == on ? gold : RGB(70, 60, 90));
        }
        cy += bh + (int)(8 * k);
        SelectObject(dc, f); textu(dc, tx, cy, dim, j2);
        SelectObject(dc, fb);
        DeleteObject(fh);
    } else if (pop) {
        SelectObject(dc, f); textu(dc, pad + (int)(8 * k), cy, gold, g_pop[0].h[0] ? g_pop[0].h : "ACHIEVEMENT UNLOCKED"); cy += lh + (int)(2 * k);
        SelectObject(dc, fb); textu(dc, pad + (int)(8 * k), cy, white, g_pop[0].t); cy += lh + (int)(4 * k);
        SelectObject(dc, f); textu(dc, pad + (int)(8 * k), cy, dim, g_pop[0].d);
    } else if (keys) {
        SelectObject(dc, fb); text(dc, pad, cy, gold, "KEYS"); SelectObject(dc, f);
        {   char hn[32]; vk_name(nnpad_hotkey_vk(2), hn, sizeof hn); text(dc, pw - pad - (int)(160 * k), cy + (int)(2 * k), dim, "%s closes", hn); }
        cy += lh + (int)(6 * k);
        int colw = (pw - 2 * pad) / 2, y0 = cy;
        for (int i = 0; i < 26; i++) {
            char kn[40]; vk_name(nnpad_kb_vk(i), kn, sizeof kn);
            int cx = pad + (i / 13) * colw, ry = y0 + (i % 13) * lh;
            text(dc, cx, ry, white, "%s", k_key_label[i]);
            text(dc, cx + (int)(colw * 0.58), ry, green, "%s", kn);
        }
        cy = y0 + 13 * lh + (int)(8 * k);
        text(dc, pad, cy, gold, "SHORTCUTS"); cy += lh;
        {   static const char *const hl[4] = {"amiibo menu", "Debug menu", "This overview", "Console"};
            for (int i = 0; i < 4; i++) { char kn[40]; vk_name(nnpad_hotkey_vk(i), kn, sizeof kn); int cx = pad + (i / 2) * colw, ry = cy + (i % 2) * lh;
                text(dc, cx, ry, white, "%s", hl[i]); text(dc, cx + (int)(colw * 0.58), ry, green, "%s", kn); }
            cy += 2 * lh; }
        text(dc, pad, cy, dim, "F11 fullscreen   F12 screenshot   Alt frees the mouse"); cy += lh;
        if (nmod) {
            cy += (int)(6 * k); text(dc, pad, cy, gold, "MOD BUTTONS (keybinds.ini, launcher: Controls)"); cy += lh;
            for (int i = 0; i < nmod; i++) text(dc, pad + (i & 1) * colw, cy + (i / 2) * lh, white, "%s", modl[i]);
        }
    } else if (!open && mode == 1) {
        SelectObject(dc, fb); text(dc, pad, cy, fpsc, "%.0f FPS", g_shown_fps > 1 ? g_shown_fps : g_fps);
        SelectObject(dc, f); text(dc, pad + (int)(80 * k), cy + (int)(2 * k), dim, g_shown_fps > 1 ? "game %.0f" : "%.2f ms", g_shown_fps > 1 ? g_fps : g_avg);
    } else {
        if (open) { SelectObject(dc, fb); text(dc, pad, cy, gold, "DEBUG MENU"); SelectObject(dc, f); text(dc, pw - pad - (int)(130 * k), cy + (int)(2 * k), dim, "Esc close"); cy += lh + (int)(4 * k); }
        SelectObject(dc, fb); text(dc, pad, cy, g_shown_fps > 1 ? green : fpsc, "%.0f FPS", g_shown_fps > 1 ? g_shown_fps : g_fps);
        SelectObject(dc, f);
        if (g_shown_fps > 1) text(dc, pad + (int)(90 * k), cy + (int)(2 * k), white, "game %.0f fps   %.2f ms   1%% low %.0f", g_fps, g_avg, g_low1);
        else text(dc, pad + (int)(90 * k), cy + (int)(2 * k), white, "%.2f ms   worst %.1f   1%% low %.0f", g_avg, g_worst, g_low1);
        cy += lh + (int)(4 * k);
        graph(dc, pad, cy, pw - 2 * pad, (int)(52 * k)); cy += (int)(60 * k);
        PROCESS_MEMORY_COUNTERS_EX pm; memset(&pm, 0, sizeof pm); pm.cb = sizeof pm;
        K32GetProcessMemoryInfo(GetCurrentProcess(), (PROCESS_MEMORY_COUNTERS *)&pm, sizeof pm);
        text(dc, pad, cy, dim, "Draws %lld   Shader jobs %lld", in->draws, in->jobs); cy += lh;
        text(dc, pad, cy, dim, "RAM %llu MB   VRAM %lld MB", (unsigned long long)(pm.WorkingSetSize >> 20), in->vk_mem_mb); cy += lh;
        {   int interp = gfx_options()->interp, mult = gfx_options()->interp_mult;
            if (interp) { text(dc, pad, cy, dim, "Frame generation %s%s", mult ? "x" : "display", mult ? (const char *[]){"", "", "2", "3", "4", "5", "6"}[mult < 7 ? mult : 2] : ""); cy += lh; }
        }
        text(dc, pad, cy, dim, "%dx%d   scale %d%%   vsync %s", in->width, in->height, (int)(gfx_options()->scale * 100 + .5f), (gfx_options()->present & 3) == 1 ? "on" : (gfx_options()->present & 3) == 2 ? "off" : (gfx_options()->present & 3) == 3 ? "mailbox" : "clock");
        cy += lh;
        if (open) {
            int ox = 0, oy = 0;   /* where the panel will go: needed for the mouse rectangles */
            ox = pad; oy = pad;
            lock();
            for (int e = 0; e < E_COUNT; e++) {
                if (k_group[e]) { cy += (int)(6 * k); text(dc, pad, cy, gold, "%s", k_group[e]); cy += lh; }
                RECT r = {pad / 2, cy - (int)(2 * k), pw - pad / 2, cy + lh - (int)(2 * k)};
                if (e == g_sel) { fill(dc, r.left, r.top, r.right - r.left, r.bottom - r.top, RGB(52, 58, 110)); fill(dc, r.left, r.top, (int)(4 * k), r.bottom - r.top, gold); }
                text(dc, pad + (int)(6 * k), cy, white, "%s", k_label[e]);
                char v[64]; value_text(e, v, sizeof v);
                if (v[0]) {
                    SIZE sz; GetTextExtentPoint32A(dc, v, (int)strlen(v), &sz);
                    int vx = pw - pad - sz.cx - (e == g_sel ? (int)(18 * k) : 0);
                    if (e == g_sel) { text(dc, vx - (int)(16 * k), cy, gold, "<"); text(dc, pw - pad - (int)(10 * k), cy, gold, ">"); }
                    text(dc, vx, cy, e == g_sel ? gold : green, "%s", v);
                }
                g_item_rc[e].left = ox + r.left; g_item_rc[e].top = oy + r.top; g_item_rc[e].right = ox + r.right; g_item_rc[e].bottom = oy + r.bottom;
                cy += lh;
            }
            g_panel_rc.left = ox; g_panel_rc.top = oy; g_panel_rc.right = ox + pw; g_panel_rc.bottom = oy + ph;
            unlock();
            if (g_note[0]) { cy += (int)(4 * k); text(dc, pad, cy, gold, "%s", g_note); }
            cy += lh;
            text(dc, pad, cy, dim, "Up/Down select   Left/Right change   Enter run");
        }
    }
    GdiFlush();
    int stride = pw * 4;
    for (int yy = 0; yy < ph; yy++) { unsigned char *s = (unsigned char *)bits + (size_t)yy * stride, *d = bgra + (size_t)yy * stride; for (int i = 0; i < pw; i++) { d[i * 4] = s[i * 4]; d[i * 4 + 1] = s[i * 4 + 1]; d[i * 4 + 2] = s[i * 4 + 2]; d[i * 4 + 3] = 255; } }
    SelectObject(dc, oldf); SelectObject(dc, oldbm);
    DeleteObject(f); DeleteObject(fb); DeleteObject(bm); DeleteDC(dc);
    int m = (int)(14 * k);
    *w = pw; *h = ph;
    if (open) { *x = m; *y = m; }               /* the menu always top left (the mouse rectangles above assume it) */
    else if (keys) { *x = (win_w - pw) / 2; *y = (win_h - ph) / 2; }
    else if (pop) { *x = (win_w - pw) / 2; *y = m * 2; }
    else if (join) { *x = (win_w - pw) / 2; *y = win_h * 2 / 3 - ph / 2; }   /* the joining screen: centred, below the middle */
    else { *x = (g_corner & 1) ? win_w - pw - m : m; *y = (g_corner & 2) ? win_h - ph - m : m; }
    if (open) { OffsetRect(&g_panel_rc, m - pad, m - pad); for (int e = 0; e < E_COUNT; e++) OffsetRect(&g_item_rc[e], m - pad, m - pad); }
    dbg_dump(bgra, pw, ph, pop);
    return 1;
}
/* nvn_vk_draw.c: a player's name tag (UTF-8) into bgra (rows of maxw pixels, premultiplied alpha): white letters with a
 * dark rim and a soft shadow, nothing around them; *w / *h the part used */
static void tag_mask(HDC dc, const WCHAR *wt, int n, int x, int y, int pw, int ph, const unsigned char *bits, unsigned char *out) {
    RECT r = {0, 0, pw, ph};
    FillRect(dc, &r, (HBRUSH)GetStockObject(BLACK_BRUSH));
    SetTextColor(dc, RGB(255, 255, 255)); TextOutW(dc, x, y, wt, n);
    GdiFlush();
    for (int i = 0; i < pw * ph; i++) out[i] = bits[i * 4 + 1];             /* grey: any channel */
}
int tag_render(const char *utf8, unsigned char *bgra, int maxw, int maxh, int win_h, int *w, int *h, int px) {   /* px: letter height at 1080 lines */
    if (hud_tag(utf8, bgra, maxw, maxh, win_h, w, h, px)) return 1;     /* the game's own title letters (smo_hud.c) */
    double k = win_h / 1080.0; if (k < 0.6) k = 0.6; if (k > 2.5) k = 2.5;
    int fs = (int)(px * k), rim = (int)(3 * k) > 1 ? (int)(3 * k) : 2, pad = rim + (int)(4 * k);
    WCHAR wt[64];
    int n = MultiByteToWideChar(CP_UTF8, 0, utf8, -1, wt, 64) - 1;
    if (n <= 0) return 0;
    HDC dc = CreateCompatibleDC(NULL);
    if (!dc) return 0;
    /* a round, heavy face as the game's own lettering; the first one Windows has */
    static const char *const faces[] = {"Arial Rounded MT Bold", "Nunito Black", "Segoe UI Black", "Arial Black"};
    HFONT f = NULL;
    for (int i = 0; i < 4 && !f; i++) {
        HFONT t = CreateFontA(-fs, 0, 0, 0, FW_HEAVY, 0, 0, 0, DEFAULT_CHARSET, 0, 0, ANTIALIASED_QUALITY, 0, faces[i]);
        HGDIOBJ o = SelectObject(dc, t); char got[64] = {0}; GetTextFaceA(dc, sizeof got, got); SelectObject(dc, o);
        if (!_stricmp(got, faces[i]) || i == 3) f = t; else DeleteObject(t);
    }
    HGDIOBJ oldf = SelectObject(dc, f);
    SIZE sz; GetTextExtentPoint32W(dc, wt, n, &sz);
    int pw = sz.cx + 2 * pad, ph = sz.cy + 2 * pad;
    if (pw > maxw) pw = maxw;
    if (ph > maxh) ph = maxh;
    BITMAPINFO bi; void *bits = NULL;
    memset(&bi, 0, sizeof bi);
    bi.bmiHeader.biSize = sizeof bi.bmiHeader; bi.bmiHeader.biWidth = pw; bi.bmiHeader.biHeight = -ph; bi.bmiHeader.biPlanes = 1; bi.bmiHeader.biBitCount = 32;
    HBITMAP bm = CreateDIBSection(dc, &bi, DIB_RGB_COLORS, &bits, NULL, 0);
    unsigned char *text = malloc((size_t)pw * ph), *edge = malloc((size_t)pw * ph);
    if (!bm || !text || !edge) { free(text); free(edge); if (bm) DeleteObject(bm); SelectObject(dc, oldf); DeleteObject(f); DeleteDC(dc); return 0; }
    HGDIOBJ oldbm = SelectObject(dc, bm);
    SetBkMode(dc, TRANSPARENT);
    tag_mask(dc, wt, n, pad, pad, pw, ph, bits, text);
    /* the rim: the letters grown by rim pixels (the largest cover within a disc), the shadow one rim lower */
    for (int y = 0; y < ph; y++)
        for (int x = 0; x < pw; x++) {
            int m = 0;
            for (int dy = -rim; dy <= rim; dy++) {
                int yy = y + dy - rim / 2; if (yy < 0 || yy >= ph) continue;
                for (int dx = -rim; dx <= rim; dx++) {
                    if (dx * dx + dy * dy > rim * rim + rim) continue;
                    int xx = x + dx; if (xx < 0 || xx >= pw) continue;
                    int v = text[yy * pw + xx]; if (v > m) m = v;
                }
            }
            edge[y * pw + x] = (unsigned char)m;
        }
    for (int y = 0; y < ph; y++)
        for (int x = 0; x < pw; x++) {
            float t = text[y * pw + x] / 255.0f, e = edge[y * pw + x] / 255.0f * 0.85f;
            float al = t + e * (1 - t);                     /* white letters over a dark rim */
            float col = t * 1.0f + e * (1 - t) * 0.08f;     /* premultiplied */
            unsigned char *p = bgra + ((size_t)y * maxw + x) * 4;
            p[0] = p[1] = p[2] = (unsigned char)(col * 255 + 0.5f); p[3] = (unsigned char)(al * 255 + 0.5f);
            p[0] = (unsigned char)(col * 255 * 0.98f + 0.5f);   /* a touch warm, as the game's white */
        }
    free(text); free(edge);
    SelectObject(dc, oldbm); DeleteObject(bm); SelectObject(dc, oldf); DeleteObject(f); DeleteDC(dc);
    *w = pw; *h = ph;
    return 1;
}
/* nvn_vk_draw.c: the line in the bottom right corner of the title screen, "Atlas Recomp v<version>" (launcher\version.txt,
 * the one file every build and release carries: found from the exe's folder upwards, build\bin or build\<target>\bin);
 * NULL when the title screen is not shown or no version is known */
int online_title_screen(void);                                  /* smo_online.c */
const char *title_version_line(void) {
    static char line[40]; static int done;
    if (!done) {
        done = 1;
        char dir[MAX_PATH]; DWORD n = GetModuleFileNameA(NULL, dir, MAX_PATH);
        for (int up = 0; n && n < MAX_PATH && up < 5 && !line[0]; up++) {
            char *sl = strrchr(dir, '\\'); if (!sl) break;
            *sl = 0;
            char p[MAX_PATH + 32]; snprintf(p, sizeof p, "%s\\launcher\\version.txt", dir);
            FILE *f = fopen(p, "rb");
            if (!f) continue;
            char v[24] = {0}; size_t r = fread(v, 1, sizeof v - 1, f); fclose(f);
            v[r] = 0; v[strcspn(v, "\r\n \t")] = 0;
            if (v[0]) snprintf(line, sizeof line, "Atlas Recomp v%s", v);
        }
        if (getenv("SMO_TITLE_VERSION") && !atoi(getenv("SMO_TITLE_VERSION"))) line[0] = 0;    /* off: SMO_TITLE_VERSION=0 */
        printf("title screen: version line %s%s\n", line[0] ? "" : "off", line);
    }
    return line[0] && online_title_screen() ? line : NULL;
}
/* the joining screen changes on its own (its progress, its running dot): drawn again every tenth of a second */
static int join_shown(void) {
    char a[96], b[160], c[160]; float p;
    return !g_open && !g_keys && (demo_is("join") || coop_join_screen(a, sizeof a, b, sizeof b, c, sizeof c, &p));
}
int dbg_dirty(void) {
    static ULONGLONG last;
    if (g_dirty) return 1;
    ULONGLONG now = GetTickCount64();
    if (now - last >= 100 && (join_shown() || hud_demo())) { last = now; return 1; }
    return 0;
}
/* render thread: never waits for the picture thread; while it draws, the answer of the last call stands */
int dbg_visible(void) {
    static volatile LONG last;
    if (!trylock()) return last;
    settings_init(); popup_poll();
    if (demo_is("toast") && !g_npop) dbg_toast("ONLINE", "Player 2 joined your game", "2 players are playing now");
    int v = hud_demo() ? 1 : g_open || g_overlay || g_keys || (g_pop_until && g_npop) || g_hint[0] || join_shown();
    unlock();
    InterlockedExchange(&last, v);
    return v;
}
/* coop.c / smo_online.c: a pop-up of the session (someone joined, left, ...): five seconds, as an achievement's */
void dbg_toast(const char *heading, const char *title, const char *text) {
    lock();
    if (g_npop < 16) {
        snprintf(g_pop[g_npop].h, sizeof g_pop[0].h, "%s", heading ? heading : "");
        snprintf(g_pop[g_npop].t, sizeof g_pop[0].t, "%s", title ? title : "");
        snprintf(g_pop[g_npop].d, sizeof g_pop[0].d, "%s", text ? text : "");
        g_npop++;
    }
    unlock();
    InterlockedExchange(&g_dirty, 1);
}
/* smo_online.c: the line in the corner while the title screen is shown; NULL or "" hides it */
void dbg_hint(const char *text) {
    lock();
    if (strcmp(g_hint, text ? text : "")) { snprintf(g_hint, sizeof g_hint, "%s", text ? text : ""); InterlockedExchange(&g_dirty, 1); }
    unlock();
}
