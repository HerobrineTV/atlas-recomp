/* smo_online.c - PC port: the online menu (server browser, hosting, the running session). docs/MULTIPLAYER.md.
 *
 * Opened with F4, or with X on the title screen (where a line in the corner says so: debug_menu.c dbg_hint). Drawn like
 * the amiibo menu (smo_amiibo.c, the game's pause menu look, from the game's own textures and fonts) and run the same
 * way: after a presented frame (nvn_gl.c queue_present), the game held until it closes.
 *
 * Pages:
 *   games    "Host an online game", "Refresh", then the games one can join: invitations, friends' games (their
 *            friends-only lobbies too), public lobbies, LAN games. A game with a password asks for it (the text dialog of
 *            nnapplet.c kbd_ask). The list is filled by coop_net.c and refreshed every two seconds while open.
 *   host     lobby type (friends only / public / private: invite only / LAN without Steam), password, players, game
 *            mode (the co-op playthrough; hide and seek, tag and free roam are listed as coming), follow the host to
 *            other kingdoms; "Open the game" opens it and closes the menu: the host then chooses the save file in the
 *            game's own title menu as always (the save that gets loaded is the session's: stage 2).
 *   session  while hosting or joined: the players, Steam invite (host), the follow setting (host), leave / end.
 * The session's news (joined, left, refused, ...) come as pop-ups in the corner (dbg_toast) while the game runs. */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <windows.h>
#include "runtime.h"
#include "smo_ui.h"
#include "coop.h"

long long nvn_front_frame_next(void);
int nvn_menu_job(UiMenuJob *m);
uint64_t hid_menu_buttons(void);
void hid_menu_closed(void);
int hid_menu_key(int which);
void display_menu_hold(int on);
void display_menu_wait(void);
int display_closing(void);
long long nerve_watch2_set(const char *name);   /* smo_nerve.c: the frame the nerve last ran in */
long long nvn_front_frame_next(void);
void dbg_hint(const char *text);
void dbg_toast(const char *heading, const char *title, const char *text);
int kbd_ask(const wchar_t *header, const wchar_t *guide, int password, int max_len, char *out, int cap);
void coop_browse_begin(void);

enum { B_A = 0, B_B = 1, B_X = 2, B_L = 6, B_R = 7, B_ZL = 8, B_ZR = 9, B_LEFT = 12, B_UP = 13, B_RIGHT = 14, B_DOWN = 15,
       B_SL_LEFT = 16, B_SL_UP = 17, B_SL_RIGHT = 18, B_SL_DOWN = 19 };
#define BIT(b) (1ull << (b))

/* ---------------------------------------------------------------- the game's files */
static struct {
    int tried, ok;
    UiFont *title, *msg, *dev;
    UiImage cursor, corner, corner_sh, arrow, circle;
    uint16_t footer[256];
    float sel_scale, row_scale, msg_scale, msg_per_title;
    UiImage bg, frame;
} A;
static int assets(void) {
    if (A.tried) return A.ok;
    A.tried = 1;
    size_t sn = 0, fn = 0, foot_n = 0;
    uint8_t *sys = ui_menu_lang_arc("MessageData/SystemMessage.szs", &sn), *fonts = ui_menu_lang_arc("LayoutData/FontData.szs", &fn);
    const uint8_t *foot = sys ? ui_sarc(sys, sn, "Footer.msbt", &foot_n) : NULL;
    UiMsbt *mf = foot ? ui_msbt(foot, foot_n) : NULL;
    if (fonts) { A.title = ui_menu_font(fonts, fn, "TitleFont60.bffnt"); A.msg = ui_menu_font(fonts, fn, "MessageFont38.bffnt"); A.dev = ui_menu_font(fonts, fn, "DeviceFont80.bffnt"); }
    const uint16_t *f = ui_msbt_text(mf, "Choice_Back_Decide");
    int i = 0; for (; f && f[i] && i < 255; i++) A.footer[i] = f[i]; A.footer[i] = 0;
    A.ok = A.title && A.msg && A.dev && ui_menu_layout_tex("CursorParts", "CmCursor00^w", &A.cursor) &&
           ui_menu_layout_tex("SelectMenuParts", "CmSelectCorner^s", &A.corner) && ui_menu_layout_tex("SelectMenuParts", "CmSelectCornerSh^s", &A.corner_sh) &&
           ui_menu_layout_tex("CursorArrowParts", "CmArrow^s", &A.arrow) && ui_menu_layout_tex("CursorArrowParts", "CmCircle24^s", &A.circle);
    if (A.ok) {
        UiFontInfo t, s; ui_font_info(A.title, &t); ui_font_info(A.msg, &s);
        A.sel_scale = 29.3f / 46.0f; A.row_scale = 21.3f / 46.0f; A.msg_scale = 16.8f / 32.0f;
        A.msg_per_title = (float)t.cell_h / (float)s.cell_h;
    }
    printf("online menu: %s\n", A.ok ? "ready" : "NOT available (files of the game missing, see above)");
    ui_msbt_free(mf); free(sys); free(fonts);
    return A.ok;
}

/* ---------------------------------------------------------------- the rows */
enum { PG_GAMES, PG_HOST, PG_SESSION };
enum { R_ACTION, R_HEAD, R_GAME, R_OPTION, R_INFO };
enum { ACT_HOST = 1, ACT_REFRESH, ACT_OPEN, ACT_BACK, ACT_INVITE, ACT_LEAVE, ACT_CLOSE, OPT_LOBBY, OPT_PASSWORD, OPT_PLAYERS, OPT_MODE, OPT_FOLLOW };
typedef struct { int kind, id, game, dim; char text[96], value[64]; } Row;
static struct {
    int page, sel, top, open;
    Row rows[96]; int n;
    CoopGame games[48]; int ngames;
    int lobby, players, mode, follow;                     /* the host page's choices */
    char password[32];
    char sig[4096];                                       /* what was drawn last: redrawn when it changes */
} O = {PG_GAMES, 0, 0, 0, {{0}}, 0, {{0}}, 0, COOP_LOBBY_FRIENDS, 4, COOP_MODE_COOP, 1, "", ""};
static volatile LONG g_request;

static Row *add(int kind, int id, const char *text) {
    if (O.n >= 96) return &O.rows[95];
    Row *r = &O.rows[O.n++];
    memset(r, 0, sizeof *r);
    r->kind = kind; r->id = id; r->game = -1;
    snprintf(r->text, sizeof r->text, "%s", text);
    return r;
}
static const char *const k_lobby[] = {"Friends only", "Public", "Private (invite only)", "LAN (no Steam)"};
static const char *const k_section[] = {"Invitations", "Friends' games", "Public games", "LAN games"};

static void build(void) {
    O.n = 0;
    int st = coop_state();
    if (st != 0 && O.page != PG_SESSION) O.page = PG_SESSION;
    if (st == 0 && O.page == PG_SESSION) O.page = PG_GAMES;
    if (O.page == PG_GAMES) {
        add(R_ACTION, ACT_HOST, "Host an online game");
        add(R_ACTION, ACT_REFRESH, "Refresh the list");
        O.ngames = net_browse(O.games, 48);
        int last = -1;
        for (int i = 0; i < O.ngames; i++) {
            if (O.games[i].kind != last) { last = O.games[i].kind; add(R_HEAD, 0, k_section[last]); }
            char t[96]; snprintf(t, sizeof t, "%s%s", O.games[i].pw ? "[locked] " : "", O.games[i].host);
            Row *r = add(R_GAME, 0, t);
            r->game = i;
            snprintf(r->value, sizeof r->value, "%d/%d", O.games[i].players, O.games[i].max ? O.games[i].max : COOP_MAX_PLAYERS);
            r->dim = !coop_mode_available(O.games[i].mode) || O.games[i].other;
        }
        if (!O.ngames) add(R_INFO, 0, "No games found yet");
    } else if (O.page == PG_HOST) {
        snprintf(add(R_OPTION, OPT_LOBBY, "Lobby")->value, 64, "%s", k_lobby[O.lobby]);
        snprintf(add(R_OPTION, OPT_PASSWORD, "Password")->value, 64, "%s", O.password[0] ? "set" : "none");
        snprintf(add(R_OPTION, OPT_PLAYERS, "Players")->value, 64, "up to %d", O.players);
        Row *m = add(R_OPTION, OPT_MODE, "Game mode");
        snprintf(m->value, 64, "%s%s", coop_mode_name(O.mode), coop_mode_available(O.mode) ? "" : " (coming)");
        snprintf(add(R_OPTION, OPT_FOLLOW, "Follow the host")->value, 64, "%s", O.follow ? "on" : "off");
        add(R_ACTION, ACT_OPEN, "Open the game");
        add(R_ACTION, ACT_BACK, "Back");
    } else {
        const CoopSettings *s = coop_settings();
        CoopPlayer pl[COOP_MAX_PLAYERS];
        int np = coop_players(pl, COOP_MAX_PLAYERS);
        add(R_HEAD, 0, st == 1 ? "Opening the game ..." : st == 3 ? "Joining ..." : st == 2 ? "Your online game" : "Online game");
        for (int i = 0; i < np; i++) {
            Row *r = add(R_INFO, 0, pl[i].name);
            int you = pl[i].id == net_self();
            if (i == 0) snprintf(r->value, sizeof r->value, "%s", you ? "host, you" : "host");
            else if (you) snprintf(r->value, sizeof r->value, "you");
            else snprintf(r->value, sizeof r->value, "%u ms", pl[i].ping_ms);
        }
        if (st == 2 && net_kind() == NET_STEAM) add(R_ACTION, ACT_INVITE, "Invite friends (Steam)");
        if (st == 2) snprintf(add(R_OPTION, OPT_FOLLOW, "Follow the host")->value, 64, "%s", s->follow_host_world ? "on" : "off");
        else if (st == 4) snprintf(add(R_INFO, 0, "Follow the host")->value, 64, "%s", s->follow_host_world ? "on" : "off");
        add(R_ACTION, ACT_LEAVE, st == 2 ? "End the online game" : "Leave the online game");
        add(R_ACTION, ACT_CLOSE, "Close");
    }
    if (O.sel >= O.n) O.sel = O.n - 1;
    if (O.sel < 0) O.sel = 0;
    for (int k = 0; k < O.n && (O.rows[O.sel].kind == R_HEAD || O.rows[O.sel].kind == R_INFO); k++) O.sel = (O.sel + 1) % O.n;
}

/* ---------------------------------------------------------------- the picture */
#define VIS 8
#define ROW_STEP 50.0f
#define ROW0 150.0f
#define LIST_X (-590.0f)
#define LIST_Y (-19.0f)
#define ITEM_X 4.0f
static void u16(const char *utf8, uint16_t *out, int cap) {     /* UTF-8 -> the game's UTF-16 */
    wchar_t w[256], k[256];
    int n = MultiByteToWideChar(CP_UTF8, 0, utf8, -1, w, 256);
    /* Steam names in fancy letters (math alphabets, sub- and superscripts, full width: "ℒℴℛℯ") have no glyphs in the
     * game's fonts; Unicode's compatibility form (NFKC) turns them into the plain letters they look like ("LoRe") */
    static int (WINAPI *nfkc)(int, const wchar_t *, int, wchar_t *, int);
    static int looked;
    if (!looked) { looked = 1; *(FARPROC *)&nfkc = GetProcAddress(GetModuleHandleA("kernel32.dll"), "NormalizeString"); }
    if (nfkc && n > 1) { int m = nfkc(5 /* NormalizationKC */, w, -1, k, 256); if (m > 0) { memcpy(w, k, sizeof k); n = m; } }
    int i = 0; for (; i < n - 1 && w[i] && i < cap - 1; i++) out[i] = (uint16_t)w[i];
    out[i] = 0;
}
static const UiFont *font_for(const uint16_t *s, float *scale) {     /* the title font where it has the characters */
    if (ui_menu_has_glyphs(A.title, s)) return A.title;
    *scale *= A.msg_per_title;
    return A.msg;
}
static void say(UiImage *d, UiXf xf, const char *utf8, float x, float y, float sc, uint32_t rgba, int shadow, int right) {
    uint16_t s[160]; u16(utf8, s, 160);
    const UiFont *f = font_for(s, &sc);
    UiFontInfo fi; ui_font_info(f, &fi);
    float base = y + 4.0f - (float)fi.ascent * 0.33f * sc;
    if (right) x -= ui_text(NULL, xf, f, NULL, s, -1, 0, 0, sc, 0);
    if (shadow) ui_menu_shadow_text(d, xf, f, NULL, s, x, base, sc, rgba);
    else ui_text(d, xf, f, NULL, s, -1, x, base, sc, rgba);
}
static float width(const char *utf8, float sc) {
    uint16_t s[160]; u16(utf8, s, 160);
    const UiFont *f = font_for(s, &sc);
    return ui_text(NULL, ui_xf_screen(A.bg.w, A.bg.h), f, NULL, s, -1, 0, 0, sc, 0);
}
static void arrow(UiImage *d, UiXf lx, float x, float y, int left) {   /* the game's list arrow, pointing left or right */
    UiXf xf = ui_xf_mul(lx, ui_xf_mul(ui_xf_move(x, y), ui_xf_rotate(left ? 180.0f : 0.0f)));
    ui_draw(d, xf, -9.0f, -9.0f, 9.0f, 9.0f, &A.arrow, 0, 0, (float)A.arrow.w, (float)A.arrow.h, 0x4d4241ff);
}
static void keep_visible(void) {
    if (O.sel - 1 < O.top) O.top = O.sel - 1;
    if (O.sel + 1 >= O.top + VIS) O.top = O.sel + 2 - VIS;
    if (O.top > O.n - VIS) O.top = O.n - VIS > 0 ? O.n - VIS : 0;
    if (O.top < 0) O.top = 0;
}
static void draw(void) {
    UiImage *d = &A.frame;
    if (d->w != A.bg.w || d->h != A.bg.h || !d->px) { ui_image_free(d); d->w = A.bg.w; d->h = A.bg.h; d->ch = 4; d->px = malloc((size_t)d->w * d->h * 4); }
    if (!d->px || !A.bg.px) return;
    memcpy(d->px, A.bg.px, (size_t)d->w * d->h * 4);
    UiXf scr = ui_xf_screen(d->w, d->h);
    const char *head = O.page == PG_HOST ? "Host an online game" : O.page == PG_SESSION ? "Online game" : "Online games";
    say(d, scr, head, -600.0f, 285.0f, 0.85f, 0xffffffff, 1, 0);
    /* the list, turned as the pause menu's */
    UiXf lx = ui_xf_mul(scr, ui_xf_mul(ui_xf_move(LIST_X, LIST_Y), ui_xf_rotate(3.0f)));
    for (int r = 0; r < VIS && O.top + r < O.n; r++) {
        const Row *w = &O.rows[O.top + r];
        int chosen = O.top + r == O.sel;
        float cy = ROW0 - ROW_STEP * (float)r, tx = ITEM_X + 74.0f;
        char line[160];
        if (w->kind == R_OPTION) snprintf(line, sizeof line, "%s:  %s%s", w->text, chosen ? "    " : "", w->value);
        else snprintf(line, sizeof line, "%s", w->text);
        if (w->kind == R_HEAD) { say(d, lx, w->text, ITEM_X + 20.0f, cy, A.row_scale * 0.9f, 0xf6b93bff, 1, 0); continue; }
        if (chosen) {
            ui_menu_window(d, lx, ITEM_X + 2.0f, cy - 25.0f - 5.0f, ITEM_X + 560.0f + 3.0f, cy + 25.0f - 3.0f, &A.corner_sh, 12.0f, 0x00000050);
            ui_menu_window(d, lx, ITEM_X, cy - 25.0f, ITEM_X + 560.0f, cy + 25.0f, &A.corner, 6.0f, 0xffffffff);
            float cw = (float)A.cursor.w * 0.7f, ch = (float)A.cursor.h * 0.7f, ccx = ITEM_X + 37.0f, ccy = cy - 2.0f;
            ui_draw(d, lx, ccx - cw * 0.5f, ccy - ch * 0.5f, ccx + cw * 0.5f, ccy + ch * 0.5f, &A.cursor, 0, 0, (float)A.cursor.w, (float)A.cursor.h, 0xffffffff);
            say(d, lx, line, tx, cy, A.sel_scale * 0.92f, w->dim ? 0x8d8281ff : 0x4d4241ff, 0, 0);
            if (w->kind == R_GAME) say(d, lx, w->value, ITEM_X + 540.0f, cy, A.row_scale, 0x4d4241ff, 0, 1);
            if (w->kind == R_OPTION) {                     /* left / right change it */
                char pre[160]; snprintf(pre, sizeof pre, "%s:  ", w->text);
                float sc = A.sel_scale * 0.92f, x0 = tx + width(pre, sc), x1 = tx + width(line, sc);
                arrow(d, lx, x0 + 14.0f, cy, 1);
                arrow(d, lx, x1 + 20.0f, cy, 0);
            }
        } else {
            say(d, lx, line, tx, cy, A.row_scale, w->kind == R_INFO || w->dim ? 0xc8c8c8ff : 0xffffffff, 1, 0);
            if ((w->kind == R_GAME || w->kind == R_INFO) && w->value[0]) say(d, lx, w->value, ITEM_X + 540.0f, cy, A.row_scale * 0.9f, 0xc8c8c8ff, 1, 1);
        }
    }
    /* the details of the chosen row */
    const Row *c = O.n ? &O.rows[O.sel] : NULL;
    char l1[128] = "", l2[128] = "", l3[128] = "", l4[128] = "", l5[128] = "";
    if (c && c->kind == R_GAME) {
        const CoopGame *g = &O.games[c->game];
        snprintf(l1, sizeof l1, "%s", g->host);
        snprintf(l2, sizeof l2, "%s, %d/%d%s", coop_mode_name(g->mode), g->players, g->max ? g->max : COOP_MAX_PLAYERS, g->pw ? ", password" : "");
        snprintf(l3, sizeof l3, "%s", g->kind == GAME_INVITE ? "invited you" : g->kind == GAME_FRIEND ? "a friend's game" : g->kind == GAME_LAN ? g->addr : "public");
        if (g->other) snprintf(l4, sizeof l4, "Other version: %s, Atlas %s", g->game[0] ? g->game : "?", g->app[0] ? g->app : "older");
        else snprintf(l4, sizeof l4, "Version %s, Atlas %s", g->game[0] ? g->game : coop_game_version(), g->app[0] ? g->app : "?");
        const char *mine = coop_mods_text();
        if (!g->mods[0]) snprintf(l5, sizeof l5, "%s", mine[0] ? "No mods (you have mods)" : "No mods");
        else snprintf(l5, sizeof l5, "%s%.18s%s", strcmp(g->mods, mine) ? "Other mods: " : "Mods: ", g->mods, strlen(g->mods) > 18 ? "..." : "");
    } else if (c && c->id == ACT_HOST) { snprintf(l1, sizeof l1, "Your own game"); snprintf(l2, sizeof l2, "Friends join you, and"); snprintf(l3, sizeof l3, "you choose the save file"); snprintf(l4, sizeof l4, "in the title menu after"); }
    else if (c && c->id == OPT_FOLLOW) { snprintf(l1, sizeof l1, "Follow the host"); snprintf(l2, sizeof l2, "on: everyone travels with"); snprintf(l3, sizeof l3, "the host. off: moons are shared"); snprintf(l4, sizeof l4, "only within a kingdom"); }
    else if (c && c->id == OPT_LOBBY) { snprintf(l1, sizeof l1, "Who can join"); snprintf(l2, sizeof l2, "Friends only: your Steam friends"); snprintf(l3, sizeof l3, "Private: only who you invite"); snprintf(l4, sizeof l4, "LAN: this network, no Steam"); }
    else if (c && c->id == OPT_MODE) { snprintf(l1, sizeof l1, "Game mode"); snprintf(l2, sizeof l2, "Co-op: the story together"); snprintf(l3, sizeof l3, "Hide and seek, tag, free roam:"); snprintf(l4, sizeof l4, "coming"); }
    if (l1[0]) {
        ui_menu_window(d, scr, 150.0f + 3.0f, -150.0f - 5.0f, 610.0f + 3.0f, 150.0f - 3.0f, &A.corner_sh, 12.0f, 0x00000050);
        ui_menu_window(d, scr, 150.0f, -150.0f, 610.0f, 150.0f, &A.corner, 6.0f, 0xffffffffu);
        say(d, scr, l1, 180.0f, 105.0f, A.sel_scale, 0x4d4241ff, 0, 0);
        float ly = l5[0] ? 55.0f : 45.0f, step = l5[0] ? 40.0f : 45.0f;
        say(d, scr, l2, 180.0f, ly, A.row_scale * 0.85f, 0x4d4241ff, 0, 0);
        say(d, scr, l3, 180.0f, ly - step, A.row_scale * 0.85f, 0x4d4241ff, 0, 0);
        say(d, scr, l4, 180.0f, ly - 2 * step, A.row_scale * 0.85f, 0x4d4241ff, 0, 0);
        if (l5[0]) say(d, scr, l5, 180.0f, ly - 3 * step, A.row_scale * 0.85f, 0x4d4241ff, 0, 0);
    }
    /* the session's last news */
    uint32_t at = 0; const char *nt = coop_note(&at);
    if (nt && nt[0] && GetTickCount() - at < 10000) say(d, scr, nt, -600.0f, -268.0f, A.row_scale * 0.8f, 0xf6b93bff, 1, 0);
    /* the footer, as the amiibo menu's */
    ui_draw(d, scr, -640.0f, -360.0f, 640.0f, -302.0f, NULL, 0, 0, 0, 0, 0xffffffff);
    ui_draw(d, scr, -640.0f, -306.0f, 640.0f, -302.0f, NULL, 0, 0, 0, 0, 0xbaa000ff);
    float fw = ui_text(NULL, scr, A.msg, A.dev, A.footer, -1, 0, 0, A.msg_scale, 0);
    ui_text(d, scr, A.msg, A.dev, A.footer, -1, 578.0f - fw, -339.0f, A.msg_scale, 0xbaa000ff);
    if (O.page == PG_GAMES) {
        uint16_t xr[32]; u16("X  Refresh", xr, 32); ui_text(d, scr, A.msg, A.dev, xr, -1, -600.0f, -339.0f, A.msg_scale, 0xbaa000ff); }
}

/* ---------------------------------------------------------------- acting */
static int ask_password(const wchar_t *header, char *out, int cap) {   /* a dialog window of its own; the game stays held */
    return kbd_ask(header, L"The password of the online game", 1, 31, out, cap);
}
static void change(const Row *r, int dir) {               /* left / right on an option; A steps forward */
    switch (r->id) {
    case OPT_LOBBY: O.lobby = (O.lobby + 4 + dir) % 4; break;
    case OPT_PLAYERS: O.players += dir; if (O.players < 2) O.players = COOP_MAX_PLAYERS; if (O.players > COOP_MAX_PLAYERS) O.players = 2; break;
    case OPT_MODE: O.mode = (O.mode + COOP_MODE_COUNT + dir) % COOP_MODE_COUNT; break;
    case OPT_FOLLOW:
        if (O.page == PG_SESSION) { char a[32]; snprintf(a, sizeof a, "follow %s", coop_settings()->follow_host_world ? "off" : "on"); coop_command(a); }
        else O.follow = !O.follow;
        break;
    case OPT_PASSWORD: { char p[32]; if (ask_password(L"Password for your online game (empty: none)", p, sizeof p)) snprintf(O.password, sizeof O.password, "%s", p); break; }
    }
}
static int activate(const Row *r) {                       /* 1 = close the menu */
    if (r->kind == R_OPTION) { change(r, 1); return 0; }
    if (r->kind == R_GAME) {
        const CoopGame *g = &O.games[r->game];
        if (g->other) {                                   /* it would be refused: say why at once */
            char t[160]; snprintf(t, sizeof t, "The host has %s with Atlas Recomp %s, you have %s with %s", g->game[0] ? g->game : "another build",
                                  g->app[0] ? g->app : "an older one", coop_game_version(), coop_app_version()[0] ? coop_app_version() : "?");
            dbg_toast("ONLINE", "This game is another version", t);
            return 0;
        }
        if (!coop_mode_available(g->mode)) return 0;
        char pw[32] = "";
        if (g->pw && !ask_password(L"This online game has a password", pw, sizeof pw)) return 0;
        coop_join_game(g, pw);
        O.page = PG_SESSION; O.sel = 0;
        return 0;
    }
    switch (r->id) {
    case ACT_HOST: O.page = PG_HOST; O.sel = 0; O.top = 0; return 0;
    case ACT_REFRESH: coop_browse_begin(); return 0;
    case ACT_BACK: O.page = PG_GAMES; O.sel = 0; O.top = 0; return 0;
    case ACT_OPEN:
        if (!coop_mode_available(O.mode)) return 0;
        if (coop_host_game(O.lobby, O.password, O.players, O.mode, O.follow)) {
            dbg_toast("ONLINE", "Your online game is open", "Now choose your save file in the title menu");
            O.page = PG_SESSION;
            return 1;
        }
        return 0;
    case ACT_INVITE: coop_invite(); return 0;
    case ACT_LEAVE: coop_leave(); O.page = PG_GAMES; O.sel = 0; O.top = 0; return 0;
    case ACT_CLOSE: return 1;
    }
    return 0;
}

/* ---------------------------------------------------------------- the menu */
/* In a stage, the own save (or the host's, while hosting) is saved first and the menu opens once it is on disk (or
 * after 5 s): what one does there next (join someone, host) starts from the game as it is now. */
int coop_save_request(void); int coop_save_fresh(void);    /* coop_save.c */
void online_menu_request(void) {
    if (g_request) return;
    printf("online menu: asked for\n");
    if (coop_save_request()) { InterlockedExchange(&g_request, 2); dbg_toast("ONLINE", "Saving ...", "The online menu opens once your game is saved"); }
    else InterlockedExchange(&g_request, 1);
}
int online_menu_wanted(void) {
    if (g_request == 2 && coop_save_fresh()) InterlockedExchange(&g_request, 1);
    return g_request == 1;
}

static void signature(char *out, size_t cap) {
    size_t k = (size_t)snprintf(out, cap, "%d %d %d|", O.page, O.sel, O.top);
    for (int i = 0; i < O.n && k + 200 < cap; i++) k += (size_t)snprintf(out + k, cap - k, "%d%s%s|", O.rows[i].kind, O.rows[i].text, O.rows[i].value);
    uint32_t at = 0; const char *nt = coop_note(&at);
    snprintf(out + k, cap - k, "%u%s", GetTickCount() - at < 10000 ? at : 0, nt ? nt : "");
}
static void move(int dir) {
    for (int k = 0; k < O.n; k++) {
        O.sel = (O.sel + dir + O.n) % O.n;
        if (O.rows[O.sel].kind != R_HEAD && O.rows[O.sel].kind != R_INFO) break;
    }
}

int tex_write_png(const char *path, const uint8_t *rgba, int w, int h);
static void shot(const char *dir, const char *name) {
    char p[400]; snprintf(p, sizeof p, "%s\\online_menu_%s.png", dir, name);
    if (tex_write_png(p, A.frame.px, A.frame.w, A.frame.h) == 0) printf("online menu: picture saved to %s\n", p);
}
void online_menu_run(void *pj) {
    InterlockedExchange(&g_request, 0);
    const char *shot_dir = getenv("SMO_ONLINE_SHOT_DIR");  /* TEST AID: two pictures, then closed */
    if (!assets()) return;
    UiMenuJob job; memset(&job, 0, sizeof job);
    job.present = pj; job.op = UI_MENU_READ;
    if (!nvn_menu_job(&job) || !job.out) { printf("online menu: the frame could not be read back (the menu needs the Vulkan renderer)\n"); return; }
    ui_menu_blur(job.out, job.out_w, job.out_h, &A.bg);
    free(job.out);
    if (coop_state() == 0) coop_browse_begin();
    O.page = coop_state() ? PG_SESSION : PG_GAMES; O.sel = 0; O.top = 0;
    display_menu_hold(1);
    printf("online menu: open at frame %lld\n", nvn_front_frame_next());
    uint64_t prev = hid_menu_buttons();
    hid_menu_key(0); hid_menu_key(1);
    int held = 0, repeat = 0, tick = 0;
    char sig[4096];
    O.sig[0] = 0;
    for (;;) {
        if (display_closing()) break;
        if (tick++ % 120 == 0 && coop_state() == 0 && O.page == PG_GAMES && tick > 1) coop_browse_begin();   /* every two seconds */
        build();
        uint64_t b = hid_menu_buttons(), press = b & ~prev;
        prev = b;
        int dir = (b & (BIT(B_UP) | BIT(B_SL_UP))) ? -1 : (b & (BIT(B_DOWN) | BIT(B_SL_DOWN))) ? 1 : 0;
        if (dir && (press & (BIT(B_UP) | BIT(B_SL_UP) | BIT(B_DOWN) | BIT(B_SL_DOWN)))) { move(dir); held = repeat = 0; }
        else if (dir && ++held >= 30 && ++repeat % 5 == 1) move(dir);
        if (!dir) held = repeat = 0;
        int lr = (press & (BIT(B_LEFT) | BIT(B_SL_LEFT))) ? -1 : (press & (BIT(B_RIGHT) | BIT(B_SL_RIGHT))) ? 1 : 0;
        if (lr && O.n && O.rows[O.sel].kind == R_OPTION && O.rows[O.sel].id != OPT_PASSWORD) change(&O.rows[O.sel], lr);
        if ((press & BIT(B_X)) && O.page == PG_GAMES) coop_browse_begin();
        if ((press & BIT(B_A)) || hid_menu_key(1)) { if (O.n && activate(&O.rows[O.sel])) break; prev = hid_menu_buttons(); }
        if ((press & BIT(B_B)) || hid_menu_key(0) || g_request) {
            InterlockedExchange(&g_request, 0);
            if (O.page == PG_HOST) { O.page = PG_GAMES; O.sel = 0; O.top = 0; }
            else break;
        }
        build();
        keep_visible();
        signature(sig, sizeof sig);
        int changed = strcmp(sig, O.sig) != 0;
        if (changed) { draw(); snprintf(O.sig, sizeof O.sig, "%s", sig); }
        if (shot_dir && tick == 150) {                     /* TEST AID: the games page after the list had time to fill, then the host page */
            shot(shot_dir, "games");
            for (int i = 0; i < O.n; i++) if (O.rows[i].kind == R_GAME) { O.sel = i; keep_visible(); draw(); shot(shot_dir, "game"); break; }   /* a game's details */
            O.page = PG_HOST; O.sel = 0; O.top = 0; build(); keep_visible(); draw(); shot(shot_dir, "host");
            O.page = PG_GAMES; O.sel = 0; O.top = 0; O.sig[0] = 0;
            if (!getenv("SMO_ONLINE_SHOT_JOIN")) break;     /* TEST AID: also join the first game listed, then the session page */
            build();
            for (int k = 0; k < O.n; k++) if (O.rows[k].kind == R_GAME) { O.sel = k; activate(&O.rows[k]); break; }
        }
        if (shot_dir && tick == 400) { build(); keep_visible(); draw(); shot(shot_dir, "session"); break; }
        job.op = UI_MENU_SHOW; job.rgba = A.frame.px; job.w = A.frame.w; job.h = A.frame.h; job.changed = changed;
        if (!nvn_menu_job(&job)) { printf("online menu: the picture could not be shown (%p %dx%d, present %p); closed\n", (void *)job.rgba, job.w, job.h, job.present); break; }
        display_menu_wait();
    }
    job.op = UI_MENU_END;
    nvn_menu_job(&job);
    display_menu_hold(0);
    hid_menu_closed();
    printf("online menu: closed at frame %lld\n", nvn_front_frame_next());
}

/* nvn_gl.c queue_present, every frame on the game's main thread: the hint on the title screen, X there opens the menu,
 * the session's news as pop-ups */
static volatile LONG g_title;
static volatile ULONGLONG g_pause_at;                       /* the pause menu of a stage waited for a choice then */
static int paused(void) { return g_title != 1 && GetTickCount64() - g_pause_at < 300; }   /* the title menu is a pause menu too */
int online_title_shown(void) { return g_title == 1 || paused(); }   /* nnhid.c: X there (and in the pause menu) opens the menu */
int online_title_screen(void) { return g_title == 1; }        /* debug_menu.c: the version line, only on the title screen */
void online_frame(void) {
    static int title_was = -1;
    static uint32_t note_seen;
    static long long next_check;
    long long fr = nvn_front_frame_next();
    if (fr >= next_check) {                                 /* the title menu's state, a few times a second */
        next_check = fr + 10;
        int title = nerve_watch2_set("TitleMenuSceneNrvMenu") >= nvn_front_frame_next() - 20;   /* presents outnumber logic steps */
        static int test_opened;
        if (title && !test_opened && getenv("SMO_ONLINE_SHOT_DIR")) { test_opened = 1; online_menu_request(); }   /* TEST AID */
        int shown = title ? 1 : paused() ? 2 : 0;          /* the hint: on the title screen and in the pause menu */
        InterlockedExchange(&g_title, title);
        if (shown != title_was) { title_was = shown; dbg_hint(shown ? (coop_state() ? "ONLINE GAME OPEN   F4 / X: online menu" : "ONLINE GAMES   F4 / X") : NULL); }
    }
    uint32_t at = 0; const char *nt = coop_note(&at);
    if (at != note_seen) { note_seen = at; if (nt && nt[0]) dbg_toast("ONLINE", nt, coop_note_detail()); }
}

/* ---------------------------------------------------------------- the title menu's own "Online" row
 * The title menu is StageSceneStatePauseMenu after StageSceneStatePauseMenu::setAfterTitle; the pause menu in a stage is
 * the same object. Its MenuSelectParts has six rows (Menu.bflyt ParList00..05) and maps each choice to a row through one
 * of two tables (MenuSelectParts::calcPartsIndex and the others): title {0,1,2,3,5}, in a stage {0,1,3,4,5}, one after
 * the other in the game's data. Row 4 (the stage's "Save") is free on the title screen. A sixth title choice reads the
 * entry after the title table, which is the stage table's first one: while the title menu is set up and shown it is 4,
 * before the pause menu of a stage appears it is 0 again (the two menus are never shown together). The sixth choice
 * says "Online" and opens the online menu instead of being decided. Off with SMO_TITLE_ROW=0 (a mod that changes the
 * title menu); F4 and X on the title screen open the online menu whatever a mod does there. */
int modapi_hook_name(const char *name, void (*fn)(Ctx *c, void (*original)(Ctx *c)));   /* modapi.c */
uint64_t modapi_symbol(const char *name);
void call_guest(Ctx *c, uint64_t addr);
static int32_t *g_stage_table;                              /* its [0] is also the title table's [5] */
static volatile LONG g_after_title, g_row_shown;           /* g_row_shown: the title layout's animation shows the row */
static uint64_t g_set_message;
/* the row's text box holds 9 characters (its size is the game's: the layout's, or its first message's when longer) */
static const uint16_t k_multiplayer[] = {'O','n','l','i','n','e',0};
static uint64_t adr(uint64_t pc, uint32_t adrp, uint32_t add) {   /* an ADRP + ADD pair's address */
    int64_t imm = (int64_t)((((adrp >> 5) & 0x7ffff) << 2) | ((adrp >> 29) & 3));
    if (imm & (1 << 20)) imm -= 1 << 21;
    return (pc & ~0xfffull) + (uint64_t)(imm << 12) + ((add >> 10) & 0xfff);
}
static int find_tables(void) {
    uint64_t f = modapi_symbol("_ZNK15MenuSelectParts14calcPartsIndexEi");
    if (!f) return 0;
    const uint32_t *i = (const uint32_t *)(uintptr_t)f;    /* ldrb w8,[x0,#88]; adrp x9; adrp x10; add x9; add x10 */
    if ((i[1] & 0x9f000000) != 0x90000000 || (i[2] & 0x9f000000) != 0x90000000 || (i[3] & 0xff800000) != 0x91000000 || (i[4] & 0xff800000) != 0x91000000) return 0;
    int32_t *title = (int32_t *)(uintptr_t)adr(f + 4, i[1], i[3]), *stage = (int32_t *)(uintptr_t)adr(f + 8, i[2], i[4]);
    static const int32_t want_title[5] = {0, 1, 2, 3, 5}, want_stage[5] = {0, 1, 3, 4, 5};
    if (stage != title + 5 || memcmp(title, want_title, sizeof want_title) || memcmp(stage, want_stage, sizeof want_stage)) return 0;
    g_stage_table = stage;
    return 1;
}
static void stage_first(int32_t v) {                       /* the stage table's [0] = the title table's [5] */
    if (g_stage_table[0] == v) return;
    DWORD old;
    if (VirtualProtect(g_stage_table, 4, PAGE_READWRITE, &old)) { g_stage_table[0] = v; VirtualProtect(g_stage_table, 4, old, &old); }
}
static void menu_appear_hook(Ctx *c, void (*original)(Ctx *c)) {   /* MenuSelectParts::appear(int) */
    if (g_after_title && g_row_shown && (int)c->x[1] == 5) c->x[1] = 6;
    else stage_first(0);                                   /* the pause menu of a stage: its own table as the game has it */
    original(c);
}
static void after_title_hook(Ctx *c, void (*original)(Ctx *c)) {   /* StageSceneStatePauseMenu::setAfterTitle() */
    uint64_t self = c->x[0];
    stage_first(4);
    InterlockedExchange(&g_after_title, 1);
    original(c);
    InterlockedExchange(&g_after_title, 0);
    uint64_t parts = *(uint64_t *)(uintptr_t)(self + 64);
    if (!parts || !g_row_shown) return;
    Ctx keep; memcpy(&keep, c, sizeof keep);
    c->x[0] = parts; c->x[1] = 5; c->x[2] = (uint64_t)(uintptr_t)k_multiplayer;
    call_guest(c, g_set_message);
    memcpy(c, &keep, sizeof keep);
}
/* The row on screen. The menu layout's "SelectTitle" animation hides row 4 (the stage's Save) and places the title rows;
 * the copy the game gets here shows row 4 too, one row below Options. Built from the game's own file when it is loaded
 * (an animation entry for the pane ParList04 gets a position track, copied from ParList05's, and its visibility key 1). */
#define ROW_STEP 44.0f                                      /* the title's Action Guide -> Options distance */
static uint8_t *g_title_anim;
static uint32_t g_title_anim_size;
static uint32_t le32(const uint8_t *p) { return p[0] | p[1] << 8 | p[2] << 16 | (uint32_t)p[3] << 24; }
static uint16_t le16(const uint8_t *p) { return (uint16_t)(p[0] | p[1] << 8); }
static void put32(uint8_t *p, uint32_t v) { memcpy(p, &v, 4); }
static int anim_entry(const uint8_t *pai, uint32_t pai_size, const char *pane, uint32_t *at, uint32_t *len) {
    uint16_t n = le16(pai + 14); uint32_t table = le32(pai + 16);
    for (int i = 0; i < n; i++) {
        uint32_t e = le32(pai + table + 4 * i), end = pai_size;
        for (int j = 0; j < n; j++) { uint32_t o = le32(pai + table + 4 * j); if (o > e && o < end) end = o; }
        if (e + 32 <= end && !strncmp((const char *)pai + e, pane, 28)) { *at = e; *len = end - e; return i; }
    }
    return -1;
}
/* every key of one tag's first curve set to v (float keys: frame, value, slope; step keys: frame, u16 value) */
static int set_keys(uint8_t *tag, uint32_t tag_len, const char *magic, float v) {
    if (memcmp(tag, magic, 4) || tag[4] < 1) return 0;
    uint32_t k = le32(tag + 8);
    if (k + 12 > tag_len) return 0;
    uint8_t type = tag[k + 2]; uint16_t keys = le16(tag + k + 4); uint32_t at = k + le32(tag + k + 8);
    uint32_t step = type == 2 ? 12 : 8;
    if (at + keys * step > tag_len) return 0;
    for (int i = 0; i < keys; i++) {
        if (type == 2) memcpy(tag + at + i * step + 4, &v, 4);
        else { uint16_t u = (uint16_t)v; memcpy(tag + at + i * step + 4, &u, 2); }
    }
    return 1;
}
static uint8_t *title_anim_with_row(const uint8_t *src, uint32_t size, uint32_t *out_size) {
    if (size < 0x14 || memcmp(src, "FLAN", 4) || le32(src + 12) != size) return NULL;
    uint32_t pai = le16(src + 6);
    while (pai + 8 <= size && memcmp(src + pai, "pai1", 4)) { uint32_t n = le32(src + pai + 4); if (!n) return NULL; pai += n; }
    if (pai + 0x14 > size) return NULL;
    const uint8_t *P = src + pai; uint32_t S = le32(P + 4), table = le32(P + 16); uint16_t n = le16(P + 14);
    if (pai + S > size || table + 4u * n > S) return NULL;
    uint32_t e4, l4, e5, l5;
    int i4 = anim_entry(P, S, "ParList04", &e4, &l4), i5 = anim_entry(P, S, "ParList05", &e5, &l5);
    if (i4 < 0 || i5 < 0 || P[e4 + 28] != 1 || P[e5 + 28] != 1) return NULL;
    uint32_t vis_at = le32(P + e4 + 32), pos_at = le32(P + e5 + 32);       /* each entry's single tag */
    if (vis_at < 36 || vis_at >= l4 || pos_at < 36 || pos_at >= l5) return NULL;
    uint32_t vis_len = l4 - vis_at, pos_len = l5 - pos_at;
    float y5 = 0; {                                         /* Options' place on the title */
        const uint8_t *t = P + e5 + pos_at; uint32_t k = le32(t + 8);
        if (memcmp(t, "FLPA", 4) || t[k + 1] != 1 || t[k + 2] != 2 || !le16(t + k + 4)) return NULL;
        memcpy(&y5, t + k + le32(t + k + 8) + 4, 4);
    }
    uint32_t new4 = 40 + pos_len + vis_len, grow = new4 - l4;
    uint8_t *out = calloc(1, size + grow);
    if (!out) return NULL;
    uint32_t o = pai + table + 4 * n;                       /* everything up to the entries, then the entries in order */
    memcpy(out, src, o);
    for (int i = 0; i < n; i++) {
        uint32_t e = le32(P + table + 4 * i), len;
        char name[29] = {0}; memcpy(name, P + e, 28);
        anim_entry(P, S, name, &e, &len);
        put32(out + pai + table + 4 * i, o - pai);
        if (i == i4) {
            uint8_t *d = out + o;
            memcpy(d, P + e4, 32); d[28] = 2;
            put32(d + 32, 40); put32(d + 36, 40 + pos_len);
            memcpy(d + 40, P + e5 + pos_at, pos_len);
            memcpy(d + 40 + pos_len, P + e4 + vis_at, vis_len);
            if (!set_keys(d + 40, pos_len, "FLPA", y5 - ROW_STEP) || !set_keys(d + 40 + pos_len, vis_len, "FLVI", 1)) { free(out); return NULL; }
            o += new4;
        } else { memcpy(out + o, P + e, len); o += len; }
    }
    if (o != pai + S + grow) { free(out); return NULL; }
    memcpy(out + o, src + pai + S, size - pai - S);
    put32(out + pai + 4, S + grow);
    put32(out + 12, size + grow);
    *out_size = size + grow;
    return out;
}
static void find_anim_hook(Ctx *c, void (*original)(Ctx *c)) {   /* eui::LayoutEx::GetAnimResourceData(name): a layout's animation */
    const char *name = (const char *)(uintptr_t)c->x[1];
    original(c);
    if (!c->x[0] || !name || strcmp(name, "SelectTitle")) return;
    static const uint8_t *src, *skip;                       /* the game's file last seen (each title scene loads it anew) */
    const uint8_t *d = (const uint8_t *)(uintptr_t)c->x[0];
    if (d == skip) { InterlockedExchange(&g_row_shown, 0); return; }
    if (d != src) {                                         /* a copy of the old one may still be in use: kept (820 bytes) */
        uint32_t size;
        uint8_t *a = memcmp(d, "FLAN", 4) ? NULL : title_anim_with_row(d, le32(d + 12), &size);
        if (!a) { skip = d; InterlockedExchange(&g_row_shown, 0); printf("online: the title menu's animation is not as expected: no Online row (F4 opens the online menu)\n"); return; }
        src = d; g_title_anim = a; g_title_anim_size = size;
    }
    c->x[0] = (uint64_t)(uintptr_t)g_title_anim;
    InterlockedExchange(&g_row_shown, 1);
}

/* Deciding the row: on the title, row 4 decided would be the stage's Save (the game saves and comes back). Whoever asks
 * MenuSelectParts::isDecideSave there hears "no"; the row goes back to being selectable and the online menu opens. */
static uint64_t g_appear_wait;
static void decide_save_hook(Ctx *c, void (*original)(Ctx *c)) {    /* MenuSelectParts::isDecideSave() const */
    uint64_t parts = c->x[0];
    original(c);
    if (!(c->x[0] & 1) || !g_row_shown || *(uint8_t *)(uintptr_t)(parts + 88) != 1 || g_stage_table[0] != 4) return;   /* not the title menu */
    Ctx keep; memcpy(&keep, c, sizeof keep);
    c->x[0] = parts; call_guest(c, g_appear_wait);
    memcpy(c, &keep, sizeof keep);
    c->x[0] = 0;
    online_menu_request();
}

static void pause_wait_hook(Ctx *c, void (*original)(Ctx *c)) {    /* StageSceneStatePauseMenu: waiting for a choice */
    original(c);
    if (GetTickCount64() - g_pause_at > 2000) printf("online: the pause menu is open (X / F4: online menu)\n");
    g_pause_at = GetTickCount64();
}
void online_install(void) {
    modapi_hook_name("_ZNK12_GLOBAL__N_131StageSceneStatePauseMenuNrvWait7executeEPN2al11NerveKeeperE", pause_wait_hook);
    const char *on = getenv("SMO_TITLE_ROW");
    if (on && on[0] == '0') return;
    if (!find_tables()) { printf("online: the title menu's rows are not as expected: no Online row (F4 opens the online menu)\n"); return; }
    g_set_message = modapi_symbol("_ZN15MenuSelectParts16setSelectMessageEiPKDs");
    g_appear_wait = modapi_symbol("_ZN15MenuSelectParts10appearWaitEv");
    if (!g_set_message || !g_appear_wait) { printf("online: no Online row (F4 opens the online menu)\n"); return; }
    modapi_hook_name("_ZN15MenuSelectParts6appearEi", menu_appear_hook);
    modapi_hook_name("_ZN24StageSceneStatePauseMenu13setAfterTitleEv", after_title_hook);
    modapi_hook_name("_ZN3eui8LayoutEx19GetAnimResourceDataEPKc", find_anim_hook);
    modapi_hook_name("_ZNK15MenuSelectParts12isDecideSaveEv", decide_save_hook);
}
