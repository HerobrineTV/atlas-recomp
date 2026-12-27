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
 *            mode (the co-op playthrough, hide and seek, tag, free roam) with its own options (time to hide, length of a
 *            round, seekers), in co-op whether everyone follows the host to other kingdoms; "Open the game" opens it and closes the menu: the host then chooses the save file in the
 *            game's own title menu as always (the save that gets loaded is the session's: stage 2).
 *   session  while hosting or joined, three tabs (L / R): the players and their roles, Steam invite, leave / end; the game
 *            mode with its options, start / stop a round (host); the kingdoms: everyone goes to the chosen one (host).
 * The session's news (joined, left, refused, ...) come as pop-ups in the corner (dbg_toast) while the game runs. */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <windows.h>
#include "runtime.h"
#include "smo_ui.h"
#include "coop.h"
#include "smo_lang.h"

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
enum { ACT_HOST = 1, ACT_REFRESH, ACT_OPEN, ACT_BACK, ACT_INVITE, ACT_LEAVE, ACT_CLOSE, OPT_LOBBY, OPT_PASSWORD, OPT_PLAYERS, OPT_MODE, OPT_FOLLOW,
       ACT_START, ACT_STOP, OPT_HIDE, OPT_ROUND, OPT_SEEKERS, OPT_TIMER, OPT_FOUND, OPT_GONE, OPT_ROLES, OPT_WISH, OPT_REROLLS, OPT_CAPCOLORS, ACT_WARP = 100 /* + the kingdom */ };
enum { TAB_PLAYERS, TAB_MODE, TAB_WORLDS, TABS };
typedef struct { int kind, id, game, dim; char text[96], value[64]; } Row;
static struct {
    int page, sel, top, open;
    Row rows[96]; int n;
    CoopGame games[48]; int ngames;
    int lobby, players;                                   /* the host page's choices */
    CoopSettings set;                                     /*   the mode and its options */
    int tab, sure; DWORD sure_at;                         /* the session page's; sure: a kingdom not reached yet, chosen once */
    char password[32];
    char sig[4096];                                       /* what was drawn last: redrawn when it changes */
} O = {.page = PG_GAMES, .lobby = COOP_LOBBY_FRIENDS, .players = 4, .sure = -1,
     .set = {.mode = COOP_MODE_COOP, .follow_host_world = 1, .hns_hide_seconds = 60, .hns_round_seconds = 600, .hns_seekers = 1, .hns_rerolls = 3, .cap_colors = 1}};
static volatile LONG g_request;
static ULONGLONG g_resume;                                 /* the pause menu is closed until then (a round starts) */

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

static const char *tr(const char *en) {                   /* in the game's language; a few of them live at a time */
    static char b[8][160]; static int k; k = (k + 1) & 7;
    return ui_tr(en, b[k], sizeof b[k]);
}
/* the options of a mode played in rounds: the host page's own choices, or the running game's */
static const int k_hide[] = {15, 30, 45, 60, 90, 120, 180, 300}, k_round[] = {120, 180, 300, 600, 900, 1200, 1800, 0};
static void mode_rows(const CoopSettings *s) {
    int mode = s->mode, hide = s->hns_hide_seconds, round = s->hns_round_seconds, hides = coop_mode_hides(mode);
    if (mode == COOP_MODE_COOP) snprintf(add(R_OPTION, OPT_FOLLOW, "Follow the host")->value, 64, "%s", s->follow_host_world ? "on" : "off");
    snprintf(add(R_OPTION, OPT_CAPCOLORS, "Cappy colours")->value, 64, "%s", s->cap_colors ? "on" : "off");
    if (!coop_mode_rounds(mode)) return;
    if (hides) {
        if (hide < 60 || hide % 60) snprintf(add(R_OPTION, OPT_HIDE, "Time to hide")->value, 64, "%d s", hide);
        else snprintf(add(R_OPTION, OPT_HIDE, "Time to hide")->value, 64, "%d min", hide / 60);
    }
    if (hides) snprintf(add(R_OPTION, OPT_TIMER, "Timer")->value, 64, "%s", s->hns_count_up ? "counts up" : "counts down");
    Row *r = hides && s->hns_count_up ? NULL : add(R_OPTION, OPT_ROUND, "Length of a round");
    if (!r) {} else if (!round) snprintf(r->value, 64, "no limit"); else if (round % 60) snprintf(r->value, 64, "%d s", round); else snprintf(r->value, 64, "%d min", round / 60);
    snprintf(add(R_OPTION, OPT_ROLES, "Choosing roles")->value, 64, "%s", s->hns_roles ? "allowed" : "off");
    if (!hides) return;
    if (s->mode == COOP_MODE_PROP_HUNT) {
        Row *o = add(R_OPTION, OPT_REROLLS, "Other objects");
        if (s->hns_rerolls == COOP_REROLLS_ANY) snprintf(o->value, 64, "no limit"); else if (!s->hns_rerolls) snprintf(o->value, 64, "off"); else snprintf(o->value, 64, "%d", s->hns_rerolls);
    }
    snprintf(add(R_OPTION, OPT_FOUND, "Found players")->value, 64, "%s", s->hns_found ? "watch" : "seek too");
    snprintf(add(R_OPTION, OPT_GONE, "Players who are gone")->value, 64, "%s", s->hns_gone ? "count as found" : "stay hidden");
    snprintf(add(R_OPTION, OPT_SEEKERS, "Seekers at the start")->value, 64, "%d", s->hns_seekers);
}
static int step(const int *list, int n, int now, int dir) {   /* the next value of a list */
    int at = 0; for (int i = 0; i < n; i++) if (list[i] == now) at = i;
    return list[(at + n + dir) % n];
}
static const char *role_name(int role) {
    static const char *const k[] = {"", "hider", "seeker", "it", "watching"};
    return role >= 0 && role < 5 ? k[role] : "";
}

static const char *wish_name(uint32_t w, int tag) { return w == COOP_WISH_SEEK ? tag ? "be it" : "seek" : w == COOP_WISH_HIDE ? tag ? "run" : "hide" : "any"; }
static void build_rows(void);
static void build(void) {                                 /* the rows, in the game's language (names stay as they are) */
    build_rows();
    for (int i = 0; i < O.n; i++) {
        Row *r = &O.rows[i]; char b[160]; const char *t;
        if (r->kind == R_GAME || r->game == -2) continue;
        if ((t = ui_tr(r->text, b, sizeof b)) != r->text) snprintf(r->text, sizeof r->text, "%s", t);
        if ((t = ui_tr(r->value, b, sizeof b)) != r->value) snprintf(r->value, sizeof r->value, "%s", t);
    }
}
static void build_rows(void) {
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
        snprintf(m->value, 64, "%s", coop_mode_name(O.set.mode));
        mode_rows(&O.set);
        add(R_ACTION, ACT_OPEN, "Open the game");
        add(R_ACTION, ACT_BACK, "Back");
    } else {
        const CoopSettings *s = coop_settings();
        CoopPlayer pl[COOP_MAX_PLAYERS];
        int np = coop_players(pl, COOP_MAX_PLAYERS), round = coop_round_phase(), running = round == COOP_ROUND_HIDE || round == COOP_ROUND_RUN;
        if (O.tab == TAB_WORLDS && st == 2) {
            for (int i = 0; i < coop_world_count(); i++) {
                Row *r = add(R_ACTION, ACT_WARP + i, coop_world_name(i));
                r->dim = !coop_world_open(i);
                if (i == coop_world_here()) snprintf(r->value, sizeof r->value, "here");
            }
            goto done;
        }
        if (O.tab == TAB_MODE && (st == 2 || st == 4)) {
            if (st == 2 && coop_mode_rounds(s->mode)) add(R_ACTION, running ? ACT_STOP : ACT_START, running ? "End the round" : "Start a round");
            snprintf(add(R_OPTION, OPT_MODE, "Game mode")->value, 64, "%s", coop_mode_name(s->mode));
            mode_rows(s);
            if (st != 2 || running) for (int i = 0; i < O.n; i++) if (O.rows[i].kind == R_OPTION) O.rows[i].kind = R_INFO;   /* only shown */
            add(R_ACTION, ACT_CLOSE, "Close");
            goto done;
        }
        add(R_HEAD, 0, st == 1 ? "Opening the game ..." : st == 3 ? "Joining ..." : st == 2 ? "Your online game" : "Online game");
        for (int i = 0; i < np; i++) {
            Row *r = add(R_INFO, 0, pl[i].name);
            int you = pl[i].id == net_self();
            const char *role = round ? role_name(pl[i].role) : "";
            r->game = -2;                                  /* a name: not translated */
            if (i && !you) snprintf(r->value, sizeof r->value, "%u ms", pl[i].ping_ms);
            else snprintf(r->value, sizeof r->value, "%s", tr(i ? "you" : you ? "host, you" : "host"));
            if (!role[0] && s->hns_roles && coop_mode_rounds(s->mode) && pl[i].wish) role = wish_name(pl[i].wish, s->mode == COOP_MODE_TAG);
            if (role[0]) { size_t k = strlen(r->value); snprintf(r->value + k, sizeof r->value - k, ", %s", tr(role)); }
        }
        if ((st == 2 || st == 4) && s->hns_roles && coop_mode_rounds(s->mode))
            for (int i = 0; i < np; i++) if (pl[i].id == net_self()) snprintf(add(R_OPTION, OPT_WISH, "My role")->value, 64, "%s", wish_name(pl[i].wish, s->mode == COOP_MODE_TAG));
        if (st == 2 && net_kind() == NET_STEAM) add(R_ACTION, ACT_INVITE, "Invite friends (Steam)");
        if (st == 2 && coop_mode_rounds(s->mode)) add(R_ACTION, running ? ACT_STOP : ACT_START, running ? "End the round" : "Start a round");
        add(R_ACTION, ACT_LEAVE, st == 2 ? "End the online game" : "Leave the online game");
        add(R_ACTION, ACT_CLOSE, "Close");
    }
done:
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
static const UiFont *dev(void) {                             /* the button pictures (the characters G_*): keys or a controller's */
    UiFont *prompts_font(int keys); int prompts_keyboard(void);
    UiFont *f = prompts_font(prompts_keyboard());
    return f ? f : A.dev;
}
#define G_A "\xee\x83\xa0"
#define G_X "\xee\x83\xa2"
#define G_L "\xee\x83\xa4"
#define G_R "\xee\x83\xa5"
static void say(UiImage *d, UiXf xf, const char *utf8, float x, float y, float sc, uint32_t rgba, int shadow, int right) {
    uint16_t s[160]; u16(utf8, s, 160);
    const UiFont *f = font_for(s, &sc);
    UiFontInfo fi; ui_font_info(f, &fi);
    float base = y + 4.0f - (float)fi.ascent * 0.33f * sc;
    if (right) x -= ui_text(NULL, xf, f, dev(), s, -1, 0, 0, sc, 0);
    if (shadow) ui_menu_shadow_text(d, xf, f, dev(), s, x, base, sc, rgba);
    else ui_text(d, xf, f, dev(), s, -1, x, base, sc, rgba);
}
static float width(const char *utf8, float sc) {
    uint16_t s[160]; u16(utf8, s, 160);
    const UiFont *f = font_for(s, &sc);
    return ui_text(NULL, ui_xf_screen(A.bg.w, A.bg.h), f, dev(), s, -1, 0, 0, sc, 0);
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
static float g_tab_x0[8], g_tab_x1[8];                    /* the tabs as drawn last, in layout space (x; y 196..240) */
static int tabs(void) { int st = coop_state(); return st == 2 ? TABS : st == 4 ? TAB_WORLDS : 1; }   /* kingdoms: the host's */
static void draw(void) {
    UiImage *d = &A.frame;
    if (d->w != A.bg.w || d->h != A.bg.h || !d->px) { ui_image_free(d); d->w = A.bg.w; d->h = A.bg.h; d->ch = 4; d->px = malloc((size_t)d->w * d->h * 4); }
    if (!d->px || !A.bg.px) return;
    memcpy(d->px, A.bg.px, (size_t)d->w * d->h * 4);
    UiXf scr = ui_xf_screen(d->w, d->h);
    const char *head = O.page == PG_HOST ? "Host an online game" : O.page == PG_SESSION ? "Online game" : "Online games";
    say(d, scr, tr(head), -600.0f, 285.0f, 0.85f, 0xffffffff, 1, 0);
    if (O.page == PG_SESSION && tabs() > 1) {              /* L  Players  Game mode  Kingdoms  R */
        static const char *const k_tab[TABS] = {"Players", "Game mode", "Kingdoms"};
        float x = -600.0f;
        say(d, scr, G_L, x, 218.0f, A.row_scale, 0xf6b93bff, 1, 0); x += width(G_L, A.row_scale) + 14.0f;
        for (int i = 0; i < tabs(); i++) {
            const char *t = tr(k_tab[i]); float w = width(t, A.row_scale);
            g_tab_x0[i] = x - 4.0f; g_tab_x1[i] = x + w + 28.0f;  /* where a click picks it (mouse_hit) */
            if (i == O.tab) ui_menu_window(d, scr, x - 4.0f, 218.0f - 22.0f, x + w + 28.0f, 218.0f + 22.0f, &A.corner, 6.0f, 0xffffffff);
            say(d, scr, t, x + 12.0f, 218.0f, A.row_scale, i == O.tab ? 0x4d4241ff : 0xffffffff, i != O.tab, 0);
            x += w + 44.0f;
        }
        say(d, scr, G_R, x, 218.0f, A.row_scale, 0xf6b93bff, 1, 0);
    }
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
            float sc = A.sel_scale * 0.92f, room = ITEM_X + 560.0f - tx - (w->kind == R_OPTION ? 34.0f : w->kind == R_GAME ? 70.0f : 12.0f), lw = width(line, sc);
            if (lw > room) sc *= room / lw;                /* a long line stays on its bar */
            say(d, lx, line, tx, cy, sc, w->dim ? 0x8d8281ff : 0x4d4241ff, 0, 0);
            if (w->kind == R_GAME || (w->kind == R_ACTION && w->value[0])) say(d, lx, w->value, ITEM_X + 540.0f, cy, A.row_scale, 0x4d4241ff, 0, 1);
            if (w->kind == R_OPTION) {                     /* left / right change it */
                char pre[160]; snprintf(pre, sizeof pre, "%s:  ", w->text);
                float x0 = tx + width(pre, sc), x1 = tx + width(line, sc);
                arrow(d, lx, x0 + 14.0f, cy, 1);
                arrow(d, lx, x1 + 20.0f, cy, 0);
            }
        } else {
            say(d, lx, line, tx, cy, A.row_scale, w->kind == R_INFO || w->dim ? 0xc8c8c8ff : 0xffffffff, 1, 0);
            if (w->kind != R_OPTION && w->value[0]) say(d, lx, w->value, ITEM_X + 540.0f, cy, A.row_scale * 0.9f, 0xc8c8c8ff, 1, 1);
        }
    }
    /* the details of the chosen row */
    const Row *c = O.n ? &O.rows[O.sel] : NULL;
    char l1[128] = "", l2[128] = "", l3[128] = "", l4[128] = "", l5[128] = "";
    if (c && c->kind == R_GAME) {
        const CoopGame *g = &O.games[c->game];
        snprintf(l1, sizeof l1, "%s", g->host);
        snprintf(l2, sizeof l2, "%s, %d/%d%s", tr(coop_mode_name(g->mode)), g->players, g->max ? g->max : COOP_MAX_PLAYERS, g->pw ? tr(", password") : "");
        snprintf(l3, sizeof l3, "%s", g->kind == GAME_INVITE ? "invited you" : g->kind == GAME_FRIEND ? "a friend's game" : g->kind == GAME_LAN ? g->addr : "public");
        if (g->other) snprintf(l4, sizeof l4, "Other version: %s, Atlas %s", g->game[0] ? g->game : "?", g->app[0] ? g->app : "older");
        else snprintf(l4, sizeof l4, "Version %s, Atlas %s", g->game[0] ? g->game : coop_game_version(), g->app[0] ? g->app : "?");
        const char *mine = coop_mods_text();
        if (!g->mods[0]) snprintf(l5, sizeof l5, "%s", mine[0] ? "No mods (you have mods)" : "No mods");
        else snprintf(l5, sizeof l5, "%s%.18s%s", strcmp(g->mods, mine) ? "Other mods: " : "Mods: ", g->mods, strlen(g->mods) > 18 ? "..." : "");
    } else if (c && c->id == ACT_HOST) { snprintf(l1, sizeof l1, "Your own game"); snprintf(l2, sizeof l2, "Friends join you, and"); snprintf(l3, sizeof l3, "you choose the save file"); snprintf(l4, sizeof l4, "in the title menu after"); }
    else if (c && c->id == OPT_FOLLOW) { snprintf(l1, sizeof l1, "Follow the host"); snprintf(l2, sizeof l2, "on: everyone travels with"); snprintf(l3, sizeof l3, "the host. off: moons are shared"); snprintf(l4, sizeof l4, "only within a kingdom"); }
    else if (c && c->id == OPT_CAPCOLORS) { snprintf(l1, sizeof l1, "Cappy colours"); snprintf(l2, sizeof l2, "on: who wears the usual cap"); snprintf(l3, sizeof l3, "gets one of another colour,"); snprintf(l4, sizeof l4, "from the next stage on"); }
    else if (c && c->id == OPT_LOBBY) { snprintf(l1, sizeof l1, "Who can join"); snprintf(l2, sizeof l2, "Friends only: your Steam friends"); snprintf(l3, sizeof l3, "Private: only who you invite"); snprintf(l4, sizeof l4, "LAN: this network, no Steam"); }
    else if (c && c->id == OPT_MODE) { snprintf(l1, sizeof l1, "Game mode");
        int m = O.page == PG_SESSION ? coop_settings()->mode : O.set.mode;
        static const char *const k[COOP_MODE_COUNT][4] = {
            {"Co-op playthrough", "The story together on the", "host's save: moons, coins", "and enemies are shared"},
            {"Hide and seek", "Some seek, the others hide.", "Whoever is touched seeks too.", "Captured enemies are a disguise"},
            {"Tag", "One player is it. Whoever", "they touch is it next. Who is", "it at the end loses"},
            {"Free roam", "Everyone on their own save,", "in any kingdom. You see each", "other, progress stays your own"},
            {"Prop hunt", "Hide as an object of the", "kingdom. The seekers throw", "Cappy to find you"}};
        snprintf(l1, sizeof l1, "%s", k[m][0]); snprintf(l2, sizeof l2, "%s", k[m][1]); snprintf(l3, sizeof l3, "%s", k[m][2]); snprintf(l4, sizeof l4, "%s", k[m][3]); }
    else if (c && c->id == ACT_START) { snprintf(l1, sizeof l1, "Start a round"); snprintf(l2, sizeof l2, "Roles are dealt out, the time"); snprintf(l3, sizeof l3, "runs at once. At least two"); snprintf(l4, sizeof l4, "players must be in the game"); }
    else if (c && c->id == OPT_HIDE) { snprintf(l1, sizeof l1, "Time to hide"); snprintf(l2, sizeof l2, "Meanwhile the seekers wait"); snprintf(l3, sizeof l3, "in the Odyssey and cannot"); snprintf(l4, sizeof l4, "come out"); }
    else if (c && c->id >= ACT_WARP) {
        snprintf(l1, sizeof l1, "%s", coop_world_name(c->id - ACT_WARP));
        if (coop_world_open(c->id - ACT_WARP)) { snprintf(l2, sizeof l2, "All players go there"); }
        else {
            snprintf(l2, sizeof l2, "Not reached in this save yet:"); snprintf(l3, sizeof l3, "going there can mix up the story.");
            snprintf(l4, sizeof l4, "%s", O.sure == c->id - ACT_WARP ? "Press \1 again to go" : "Press \1 twice to go"); } }
    else if (c && c->id == OPT_TIMER) { snprintf(l1, sizeof l1, "Timer"); snprintf(l2, sizeof l2, "down: hidden until the end wins"); snprintf(l3, sizeof l3, "up: until all are found, who hid"); snprintf(l4, sizeof l4, "the longest wins"); }
    else if (c && c->id == OPT_FOUND) { snprintf(l1, sizeof l1, "Found players"); snprintf(l2, sizeof l2, "seek too: they join the seekers"); snprintf(l3, sizeof l3, "watch: they follow the ones"); snprintf(l4, sizeof l4, "still hidden"); }
    else if (c && c->id == OPT_GONE) { snprintf(l1, sizeof l1, "Players who are gone"); snprintf(l2, sizeof l2, "A hider crashed or lost the"); snprintf(l3, sizeof l3, "connection: still hidden, or"); snprintf(l4, sizeof l4, "found. They can come back"); }
    else if (c && c->id == OPT_ROUND) { snprintf(l1, sizeof l1, "Length of a round"); snprintf(l2, sizeof l2, "When the time is up, the round"); snprintf(l3, sizeof l3, "is decided"); }
    else if (c && c->id == OPT_REROLLS) { snprintf(l1, sizeof l1, "Other objects"); snprintf(l2, sizeof l2, "How often a hider may change"); snprintf(l3, sizeof l3, "their object in a round, with"); snprintf(l4, sizeof l4, "the button shown on screen"); }
    else if (c && c->id == OPT_ROLES) { snprintf(l1, sizeof l1, "Choosing roles"); snprintf(l2, sizeof l2, "allowed: everyone says in the"); snprintf(l3, sizeof l3, "menu which role they want"); }
    else if (c && c->id == OPT_WISH) { snprintf(l1, sizeof l1, "My role"); snprintf(l2, sizeof l2, "For the next rounds. If too"); snprintf(l3, sizeof l3, "many want the same role, it"); snprintf(l4, sizeof l4, "is drawn by lot"); }
    else if (c && c->id == OPT_SEEKERS) { snprintf(l1, sizeof l1, "Seekers at the start"); snprintf(l2, sizeof l2, "Drawn by lot, each player"); snprintf(l3, sizeof l3, "gets a turn"); }
    if (l1[0]) {
        ui_menu_window(d, scr, 150.0f + 3.0f, -150.0f - 5.0f, 610.0f + 3.0f, 150.0f - 3.0f, &A.corner_sh, 12.0f, 0x00000050);
        ui_menu_window(d, scr, 150.0f, -150.0f, 610.0f, 150.0f, &A.corner, 6.0f, 0xffffffffu);
        say(d, scr, tr(l1), 180.0f, 105.0f, A.sel_scale, 0x4d4241ff, 0, 0);
        float ly = l5[0] ? 55.0f : 45.0f, step = l5[0] ? 40.0f : 45.0f;
        say(d, scr, tr(l2), 180.0f, ly, A.row_scale * 0.85f, 0x4d4241ff, 0, 0);
        say(d, scr, tr(l3), 180.0f, ly - step, A.row_scale * 0.85f, 0x4d4241ff, 0, 0);
        char t4[160]; snprintf(t4, sizeof t4, "%s", tr(l4)); char *ab = strchr(t4, 1);   /* the button of "press A" */
        if (ab) { char rest[160]; snprintf(rest, sizeof rest, "%s", ab + 1); snprintf(ab, sizeof t4 - (size_t)(ab - t4), G_A "%s", rest); }
        say(d, scr, t4, 180.0f, ly - 2 * step, A.row_scale * 0.85f, 0x4d4241ff, 0, 0);
        if (l5[0]) say(d, scr, tr(l5), 180.0f, ly - 3 * step, A.row_scale * 0.85f, 0x4d4241ff, 0, 0);
    }
    /* the session's last news */
    uint32_t at = 0; const char *nt = coop_note(&at);
    if (nt && nt[0] && GetTickCount() - at < 10000) say(d, scr, tr(nt), -600.0f, -268.0f, A.row_scale * 0.8f, 0xf6b93bff, 1, 0);
    /* the footer, as the amiibo menu's */
    ui_draw(d, scr, -640.0f, -360.0f, 640.0f, -302.0f, NULL, 0, 0, 0, 0, 0xffffffff);
    ui_draw(d, scr, -640.0f, -306.0f, 640.0f, -302.0f, NULL, 0, 0, 0, 0, 0xbaa000ff);
    float fw = ui_text(NULL, scr, A.msg, dev(), A.footer, -1, 0, 0, A.msg_scale, 0);
    ui_text(d, scr, A.msg, dev(), A.footer, -1, 578.0f - fw, -339.0f, A.msg_scale, 0xbaa000ff);
    if (O.page == PG_GAMES) {
        uint16_t xr[32]; char xt[64]; snprintf(xt, sizeof xt, G_X " %s", tr("Refresh")); u16(xt, xr, 32); ui_text(d, scr, A.msg, dev(), xr, -1, -600.0f, -339.0f, A.msg_scale, 0xbaa000ff); }
}

/* ---------------------------------------------------------------- acting */
static int ask_password(const wchar_t *header, char *out, int cap) {   /* a dialog window of its own; the game stays held */
    return kbd_ask(header, L"The password of the online game", 1, 31, out, cap);
}
static void change(const Row *r, int dir) {               /* left / right on an option; A steps forward */
    const int id = r->id;
    switch (id) {
    case OPT_LOBBY: O.lobby = (O.lobby + 4 + dir) % 4; break;
    case OPT_WISH: {
        CoopPlayer pl[COOP_MAX_PLAYERS]; int np = coop_players(pl, COOP_MAX_PLAYERS);
        for (int i = 0; i < np; i++) if (pl[i].id == net_self()) coop_set_wish((pl[i].wish + 3 + (uint32_t)dir) % 3);
        break; }
    case OPT_PLAYERS: O.players += dir; if (O.players < 2) O.players = COOP_MAX_PLAYERS; if (O.players > COOP_MAX_PLAYERS) O.players = 2; break;
    case OPT_MODE: case OPT_HIDE: case OPT_ROUND: case OPT_SEEKERS: case OPT_TIMER: case OPT_FOUND: case OPT_GONE: case OPT_ROLES: case OPT_REROLLS: case OPT_FOLLOW: case OPT_CAPCOLORS: {
        const CoopSettings *s = coop_settings(); int live = O.page == PG_SESSION;
        CoopSettings n = live ? *s : O.set;
        if (r->id == OPT_HIDE) n.hns_hide_seconds = (uint16_t)step(k_hide, 8, n.hns_hide_seconds, dir);
        else if (r->id == OPT_ROUND) n.hns_round_seconds = (uint16_t)step(k_round, 8, n.hns_round_seconds, dir);
        else if (r->id == OPT_TIMER) n.hns_count_up = !n.hns_count_up;
        else if (r->id == OPT_FOUND) n.hns_found = !n.hns_found;
        else if (r->id == OPT_GONE) n.hns_gone = !n.hns_gone;
        else if (r->id == OPT_REROLLS) { static const int k[] = {0, 1, 2, 3, 5, 10, 20, COOP_REROLLS_ANY}; n.hns_rerolls = (uint8_t)step(k, 8, n.hns_rerolls, dir); }
        else if (r->id == OPT_ROLES) n.hns_roles = !n.hns_roles;
        else if (r->id == OPT_FOLLOW) n.follow_host_world = !n.follow_host_world;
        else if (r->id == OPT_CAPCOLORS) n.cap_colors = !n.cap_colors;
        else if (r->id == OPT_SEEKERS) { int most = (live ? s->max_players : O.players) - 1, seek = n.hns_seekers + dir; n.hns_seekers = (uint8_t)(seek < 1 ? most : seek > most ? 1 : seek); }
        else {
            static const int k[COOP_MODE_COUNT] = {COOP_MODE_COOP, COOP_MODE_HIDE_AND_SEEK, COOP_MODE_PROP_HUNT, COOP_MODE_TAG, COOP_MODE_FREEROAM};
            int was = n.mode;
            do n.mode = (uint8_t)step(k, COOP_MODE_COUNT, n.mode, dir); while (live && n.mode != was && !coop_change_settings(&n));   /* free roam only while alone */
        }
        if (live) coop_change_settings(&n); else O.set = n;
        break; }
    case OPT_PASSWORD: { char p[32]; if (ask_password(L"Password for your online game (empty: none)", p, sizeof p)) snprintf(O.password, sizeof O.password, "%s", p); break; }
    }
    build();                                               /* another mode has other rows: stay on this one */
    for (int i = 0; i < O.n; i++) if (O.rows[i].kind == R_OPTION && O.rows[i].id == id) { O.sel = i; break; }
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
    if (r->id >= ACT_WARP) {
        int w = r->id - ACT_WARP;
        if (!coop_world_open(w) && (O.sure != w || GetTickCount() - O.sure_at > 10000)) { O.sure = w; O.sure_at = GetTickCount(); return 0; }
        O.sure = -1;
        if (coop_round_phase() == COOP_ROUND_HIDE || coop_round_phase() == COOP_ROUND_RUN) coop_round_stop();
        coop_warp_all(w);
        return 1;                                          /* the pause menu closes by itself: online_frame */
    }
    switch (r->id) {
    case ACT_HOST: O.page = PG_HOST; O.sel = 0; O.top = 0; return 0;
    case ACT_REFRESH: coop_browse_begin(); return 0;
    case ACT_BACK: O.page = PG_GAMES; O.sel = 0; O.top = 0; return 0;
    case ACT_OPEN:
        if (O.set.hns_seekers > O.players - 1) O.set.hns_seekers = (uint8_t)(O.players - 1);
        coop_change_settings(&O.set);
        if (coop_host_game(O.lobby, O.password, O.players, O.set.mode, O.set.follow_host_world)) {
            dbg_toast("ONLINE", "Your online game is open", "Now choose your save file in the title menu");
            O.page = PG_SESSION;
            return 1;
        }
        return 0;
    case ACT_INVITE: coop_invite(); return 0;
    case ACT_START: coop_round_start(); g_resume = GetTickCount64() + 2500; return 1;
    case ACT_STOP: coop_round_stop(); return 1;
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
    size_t k = (size_t)snprintf(out, cap, "%d %d %d %d %d|", O.page, O.sel, O.top, O.tab, O.sure);
    for (int i = 0; i < O.n && k + 200 < cap; i++) k += (size_t)snprintf(out + k, cap - k, "%d%s%s|", O.rows[i].kind, O.rows[i].text, O.rows[i].value);
    uint32_t at = 0; const char *nt = coop_note(&at);
    snprintf(out + k, cap - k, "%u%s", GetTickCount() - at < 10000 ? at : 0, nt ? nt : "");
}
static void set_tab(int t) {
    O.tab = t; O.sel = O.top = 0; O.sure = -1;
    build();
    if (t == TAB_WORLDS && coop_world_here() >= 0 && coop_world_here() < O.n) O.sel = coop_world_here();
}
/* PC port: the mouse (mouse_menu.c). The row (or the tab) under the pointer at (sx, sy) of the 1280x720 picture: the list
 * is drawn turned by 3 degrees around (LIST_X, LIST_Y), so the pointer is turned back into the list's space first. */
static int mouse_row(float sx, float sy) {
    float px = sx - 640.0f - LIST_X, py = 360.0f - sy - LIST_Y;
    float sn = sinf(3.0f * 3.14159265f / 180.0f), cs = cosf(3.0f * 3.14159265f / 180.0f);
    float qx = cs * px + sn * py, qy = -sn * px + cs * py;
    if (qx < ITEM_X || qx > ITEM_X + 560.0f) return -1;
    for (int r = 0; r < VIS && O.top + r < O.n; r++) {
        float cy = ROW0 - ROW_STEP * (float)r;
        int k = O.rows[O.top + r].kind;
        if (fabsf(qy - cy) <= ROW_STEP * 0.5f) return k == R_HEAD || k == R_INFO ? -1 : O.top + r;
    }
    return -1;
}
static int mouse_tab(float sx, float sy) {
    float x = sx - 640.0f, y = 360.0f - sy;
    if (O.page != PG_SESSION || tabs() < 2 || y < 196.0f || y > 240.0f) return -1;
    for (int i = 0; i < tabs(); i++) if (x >= g_tab_x0[i] && x <= g_tab_x1[i]) return i;
    return -1;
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
static volatile LONG g_want_mode;                          /* opened from the pause menu's row: the page with the settings of the game */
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
    O.page = coop_state() ? PG_SESSION : PG_GAMES; O.sel = 0; O.top = 0; O.sure = -1;
    if (O.tab >= tabs()) O.tab = 0;
    if (InterlockedExchange(&g_want_mode, 0) && O.page == PG_SESSION && tabs() > 1) O.tab = 1;   /* the pause menu's row: the game mode and its settings */
    display_menu_hold(1);
    printf("online menu: open at frame %lld\n", nvn_front_frame_next());
    uint64_t prev = hid_menu_buttons();
    hid_menu_key(0); hid_menu_key(1);
    { void mouse_menu_take(int *l, int *r, int *w, int *h); mouse_menu_take(NULL, NULL, NULL, NULL); }   /* clicks from before it opened do not count */
    int held = 0, repeat = 0, tick = 0;
    char sig[4096];
    O.sig[0] = 0;
    for (;;) {
        if (display_closing()) break;
        if (tick++ % 120 == 0 && coop_state() == 0 && O.page == PG_GAMES && tick > 1) coop_browse_begin();   /* every two seconds */
        build();
        uint64_t b = hid_menu_buttons();
        static const char *keys; static int keys_read;     /* TEST AID: SMO_ONLINE_KEYS=<u d l r A B L R>, one every 20 pictures, in a running game */
        if (!keys_read) { keys_read = 1; keys = getenv("SMO_ONLINE_KEYS"); }
        if (keys && *keys && O.page == PG_SESSION && tick % 20 == 10) {
            static const struct { char c; int bit; } k[] = {{'u', B_UP}, {'d', B_DOWN}, {'l', B_LEFT}, {'r', B_RIGHT}, {'A', B_A}, {'B', B_B}, {'L', B_L}, {'R', B_R}};
            printf("online menu: key %c on \"%s\" %s\n", *keys, O.n ? O.rows[O.sel].text : "", O.n ? O.rows[O.sel].value : "");
            for (int i = 0; i < 8; i++) if (k[i].c == *keys) b |= BIT(k[i].bit);
            keys++;
        }
        uint64_t press = b & ~prev;
        prev = b;
        int dir = (b & (BIT(B_UP) | BIT(B_SL_UP))) ? -1 : (b & (BIT(B_DOWN) | BIT(B_SL_DOWN))) ? 1 : 0;
        if (dir && (press & (BIT(B_UP) | BIT(B_SL_UP) | BIT(B_DOWN) | BIT(B_SL_DOWN)))) { move(dir); held = repeat = 0; }
        else if (dir && ++held >= 30 && ++repeat % 5 == 1) move(dir);
        if (!dir) held = repeat = 0;
        int lr = (press & (BIT(B_LEFT) | BIT(B_SL_LEFT))) ? -1 : (press & (BIT(B_RIGHT) | BIT(B_SL_RIGHT))) ? 1 : 0;
        if (lr && O.n && O.rows[O.sel].kind == R_OPTION && O.rows[O.sel].id != OPT_PASSWORD) change(&O.rows[O.sel], lr);
        if ((press & BIT(B_X)) && O.page == PG_GAMES) coop_browse_begin();
        if ((press & (BIT(B_L) | BIT(B_R) | BIT(B_ZL) | BIT(B_ZR))) && O.page == PG_SESSION && tabs() > 1) set_tab((O.tab + tabs() + (press & (BIT(B_L) | BIT(B_ZL)) ? -1 : 1)) % tabs());
        if ((press & BIT(B_A)) || hid_menu_key(1)) { if (O.n && activate(&O.rows[O.sel])) break; prev = hid_menu_buttons(); }
        int mouse_back = 0;
        {   /* PC port: the mouse (mouse_menu.c): pointing chooses a row, a click activates it (or picks a tab), right click is
             * back, the wheel moves the choice, Shift + wheel changes an option's value */
            void mouse_menu_take(int *left, int *right, int *wheel, int *hwheel);
            int mouse_menu_screen(float *x, float *y, unsigned *seq);
            static unsigned mseq; int ml, mr, mw, mh, hit = -1, tab = -1; float sx, sy; unsigned seq;
            mouse_menu_take(&ml, &mr, &mw, &mh);
            if (mouse_menu_screen(&sx, &sy, &seq)) {
                hit = mouse_row(sx, sy); tab = mouse_tab(sx, sy);
                if (seq != mseq) { mseq = seq; if (hit >= 0 && hit != O.sel) O.sel = hit; }
            }
            for (; mw > 0; mw--) move(-1);
            for (; mw < 0; mw++) move(1);
            if (mh && O.n && O.rows[O.sel].kind == R_OPTION && O.rows[O.sel].id != OPT_PASSWORD) change(&O.rows[O.sel], mh > 0 ? 1 : -1);
            if (ml && tab >= 0) set_tab(tab);
            else if (ml && hit >= 0) { O.sel = hit; if (activate(&O.rows[O.sel])) break; prev = hid_menu_buttons(); }
            mouse_back = mr > 0;
        }
        if ((press & BIT(B_B)) || hid_menu_key(0) || g_request || mouse_back) {
            InterlockedExchange(&g_request, 0);
            if (O.page == PG_HOST) { O.page = PG_GAMES; O.sel = 0; O.top = 0; }
            else break;
        }
        build();
        keep_visible();
        signature(sig, sizeof sig);
        { int prompts_keyboard(void); static int keys_was = -1; int kn = prompts_keyboard(); if (kn != keys_was) { keys_was = kn; O.sig[0] = 0; } }   /* the footer's buttons */
        int changed = strcmp(sig, O.sig) != 0;
        if (changed) { draw(); snprintf(O.sig, sizeof O.sig, "%s", sig); }
        if (shot_dir && tick == 150 && O.page == PG_SESSION) {   /* opened in a running game */
            static int num; char nm[32];
            for (int i = 0; i < O.n; i++) if (O.rows[i].id == ACT_START) O.sel = i;
            snprintf(nm, sizeof nm, "running%d", num); keep_visible(); draw(); shot(shot_dir, nm);
            for (int t = 1; t < tabs(); t++) { set_tab(t); keep_visible(); draw(); snprintf(nm, sizeof nm, "running%d_tab%d", num, t); shot(shot_dir, nm); }
            O.tab = 0; num++;
            break; }
        if (shot_dir && tick == 150) {                     /* TEST AID: the games page after the list had time to fill, then the host page */
            shot(shot_dir, "games");
            for (int i = 0; i < O.n; i++) if (O.rows[i].kind == R_GAME) { O.sel = i; keep_visible(); draw(); shot(shot_dir, "game"); break; }   /* a game's details */
            O.page = PG_HOST; O.sel = 0; O.top = 0; build(); keep_visible(); draw(); shot(shot_dir, "host");
            for (int m = 1; m < COOP_MODE_COUNT; m++) { char nm[16]; O.set.mode = (uint8_t)m; O.set.hns_count_up = m == COOP_MODE_PROP_HUNT; O.sel = 3; build(); keep_visible(); draw(); snprintf(nm, sizeof nm, "mode%d", m); shot(shot_dir, nm); }
            O.set.mode = COOP_MODE_COOP; O.set.hns_count_up = 0;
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
void online_hint(int shown) {                                /* the line in the corner, with the button that opens the menu (1: F4's keycap) */
    int prompts_keyboard(void); char t[96];
    static int was = -1; int now = shown ? 1 + (coop_state() != 0) * 2 + prompts_keyboard() : 0;
    if (now == was) return;
    was = now;
    if (shown) snprintf(t, sizeof t, "%s   %s", tr(coop_state() ? "ONLINE GAME OPEN" : "ONLINE GAMES"), prompts_keyboard() ? "\1F4" : G_X);
    dbg_hint(shown ? t : NULL);
}
void online_frame(void) {
    { void prompts_tick(void); prompts_tick(); }            /* prompts.c: the buttons in the game's prompts */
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
        online_hint(shown);
    }
    {   void hid_press_back(void);                          /* nnhid.c: a round starts, everyone travels: the game must run */
        if (paused() && (coop_warp_waiting() || g_resume > GetTickCount64())) hid_press_back(); }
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
static volatile LONG g_pause_row;                          /* the pause menu of a stage has the row too */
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
    uint64_t parts = c->x[0]; int row = 0;
    if (g_after_title && g_row_shown && (int)c->x[1] == 5) c->x[1] = 6;
    else if (!g_after_title && g_pause_row && (int)c->x[1] == 5) { stage_first(0); c->x[1] = 6; row = 1; }
    else stage_first(0);                                   /* the pause menu of a stage: its own table as the game has it */
    original(c);
    if (!row) return;
    Ctx keep; memcpy(&keep, c, sizeof keep);
    c->x[0] = parts; c->x[1] = 5; c->x[2] = (uint64_t)(uintptr_t)k_multiplayer;
    call_guest(c, g_set_message);
    memcpy(c, &keep, sizeof keep);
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
static uint8_t *title_anim_with_row(const uint8_t *src, uint32_t size, const char *row, uint32_t *out_size) {   /* row: the hidden pane that is shown */
    if (size < 0x14 || memcmp(src, "FLAN", 4) || le32(src + 12) != size) return NULL;
    uint32_t pai = le16(src + 6);
    while (pai + 8 <= size && memcmp(src + pai, "pai1", 4)) { uint32_t n = le32(src + pai + 4); if (!n) return NULL; pai += n; }
    if (pai + 0x14 > size) return NULL;
    const uint8_t *P = src + pai; uint32_t S = le32(P + 4), table = le32(P + 16); uint16_t n = le16(P + 14);
    if (pai + S > size || table + 4u * n > S) return NULL;
    uint32_t e4, l4, e5, l5;
    int i4 = anim_entry(P, S, row, &e4, &l4), i5 = anim_entry(P, S, "ParList05", &e5, &l5);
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
static int g_decide_new;                                    /* the pause menu's row can be there: its table and its decision are ours */
static void find_anim_hook(Ctx *c, void (*original)(Ctx *c)) {   /* eui::LayoutEx::GetAnimResourceData(name): a layout's animation */
    const char *name = (const char *)(uintptr_t)c->x[1];
    original(c);
    if (c->x[0] && name && !strcmp(name, "SelectPause") && g_decide_new) {   /* the stage's: row 2 (the title's New Game) below Options */
        static const uint8_t *from, *no; static uint8_t *with;
        const uint8_t *p = (const uint8_t *)(uintptr_t)c->x[0]; uint32_t size;
        if (p != from && p != no) {
            uint8_t *a = memcmp(p, "FLAN", 4) ? NULL : title_anim_with_row(p, le32(p + 12), "ParList02", &size);
            if (a) { from = p; with = a; } else { no = p; printf("online: the pause menu's animation is not as expected: no Online row there\n"); }
        }
        InterlockedExchange(&g_pause_row, p == from);
        if (p == from) c->x[0] = (uint64_t)(uintptr_t)with;
        return;
    }
    if (!c->x[0] || !name || strcmp(name, "SelectTitle")) return;
    static const uint8_t *src, *skip;                       /* the game's file last seen (each title scene loads it anew) */
    const uint8_t *d = (const uint8_t *)(uintptr_t)c->x[0];
    if (d == skip) { InterlockedExchange(&g_row_shown, 0); return; }
    if (d != src) {                                         /* a copy of the old one may still be in use: kept (820 bytes) */
        uint32_t size;
        uint8_t *a = memcmp(d, "FLAN", 4) ? NULL : title_anim_with_row(d, le32(d + 12), "ParList04", &size);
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

static void decide_new_hook(Ctx *c, void (*original)(Ctx *c)) {     /* MenuSelectParts::isDecideNewGame() const: in a stage that row is ours */
    uint64_t parts = c->x[0];
    original(c);
    if (!(c->x[0] & 1) || *(uint8_t *)(uintptr_t)(parts + 88)) return;   /* the title menu's own New Game */
    Ctx keep; memcpy(&keep, c, sizeof keep);
    c->x[0] = parts; call_guest(c, g_appear_wait);
    memcpy(c, &keep, sizeof keep);
    c->x[0] = 0;
    InterlockedExchange(&g_want_mode, 1);
    online_menu_request();
}
static int pause_row_install(void) {                       /* the stage table's sixth entry: nothing is stored there (0, read by nobody) */
    DWORD old;
    if (g_stage_table[5] != 0 || g_stage_table[6] != 0 || !VirtualProtect(g_stage_table + 5, 4, PAGE_READWRITE, &old)) return 0;
    g_stage_table[5] = 2; VirtualProtect(g_stage_table + 5, 4, old, &old);
    return modapi_hook_name("_ZNK15MenuSelectParts15isDecideNewGameEv", decide_new_hook) >= 0;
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
    g_decide_new = pause_row_install();
    modapi_hook_name("_ZN15MenuSelectParts6appearEi", menu_appear_hook);
    modapi_hook_name("_ZN24StageSceneStatePauseMenu13setAfterTitleEv", after_title_hook);
    modapi_hook_name("_ZN3eui8LayoutEx19GetAnimResourceDataEPKc", find_anim_hook);
    modapi_hook_name("_ZNK15MenuSelectParts12isDecideSaveEv", decide_save_hook);
}
