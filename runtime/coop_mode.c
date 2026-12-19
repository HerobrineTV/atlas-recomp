/* coop_mode.c - PC port: the rounds of the game modes hide and seek, prop hunt and tag (docs/MULTIPLAYER.md, "Game modes").
 *
 * The host runs the round, on the session's network thread (coop_mode_tick): it knows where everyone is (coop_player.c),
 * also while its own game loads a stage. It deals out the roles (they travel in the player list), keeps the time, sees who
 * touches whom and tells everyone what happened. The other games only show it: the line at the bottom of the picture, the
 * pop-ups, the name tags, and a seeker's Mario held on the way to the Odyssey while the others hide.
 *
 *   hide and seek: hide (the seekers wait inside the Odyssey, coop_world.c, and do not see the others) -> seek (a seeker who touches a hider finds
 *                  them; the found one seeks too) -> over: everyone found (seekers win) or the time is up (hiders win)
 *   prop hunt:     the same, but the hiders are objects of the kingdom (coop_prop.c), and only Cappy thrown at one finds
 *                  them. The round begins once everyone is in a stage made with the objects (else all go there first)
 *   Both: the time can also run up; then the round goes on until the last one is found, who wins. Found players seek
 *   too or watch the ones still hidden, as the host chose.
 *   tag:           one is it; whoever it touches is it next (nobody can be touched for 3 s after) -> over when the time is
 *                  up: who is it then loses
 *
 * Whoever joins during a round plays along: a hider while the others still hide, else a seeker; in tag not it.
 * Free roam has no rounds: coop_save.c and coop_world.c leave everyone their own save and their own way. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <windows.h>
#include "coop.h"
#include "smo_lang.h"

void dbg_toast(const char *heading, const char *title, const char *text);
void dbg_toast_now(const char *heading, const char *title, const char *text);

#define TOUCH_XZ      170.0f                                /* Mario is about 160 high: an arm's length */
#define TOUCH_Y       200.0f
#define CAPTURE_MORE  110.0f                                /* a captured enemy is bigger than Mario */
#define TOUCH_AGE     1000                                  /* ms: a position older than this touches nobody */
#define AWAY_AGE      30000                                 /* ms without a position: on the title screen, not loading */
#define TAG_PAUSE     3000
#define RESULT_MS     10000
#define NO_LIMIT      0xffffffffu

enum { EV_START = 1, EV_GO, EV_FOUND, EV_TAG, EV_NEW_IT, EV_END, EV_GATHER };
enum { END_FOUND = 1, END_TIME, END_STOPPED, END_PLAYERS, END_LONGEST };
#pragma pack(push, 1)
typedef struct { uint8_t phase, mode, up, pad; uint32_t left_ms; } RoundMsg;         /* COOP_MSG_MODE_FIRST, every second; up: left_ms is the time gone by */
typedef struct { uint8_t ev, arg, pad[2]; uint32_t seconds; uint64_t a, b; } EventMsg;   /* COOP_MSG_MODE_FIRST + 1 */
#pragma pack(pop)
enum { MSG_ROUND = COOP_MSG_MODE_FIRST, MSG_EVENT, MSG_HIT /* a seeker's Cappy hit the object this player is: uint64 id */ };

static CRITICAL_SECTION g_m;
static volatile LONG g_inited, g_phase;                     /* COOP_ROUND_* */
static int g_mode;                                          /* the mode of the round */
static ULONGLONG g_ends;                                    /* 0: no limit */
static ULONGLONG g_began;                                   /* the time runs up from here (0: it runs down) */
static volatile LONG g_want_start, g_want_stop;
static volatile LONG g_drawn, g_rerolls;                    /* prop hunt, this round: the object was drawn; others taken since */
static volatile ULONGLONG g_round_at;
static void phase_comes(int ph) {                           /* before g_phase is set: does a new round begin with it? */
    if ((ph != COOP_ROUND_HIDE && ph != COOP_ROUND_RUN) || g_phase == COOP_ROUND_HIDE || g_phase == COOP_ROUND_RUN) return;
    g_round_at = GetTickCount64();
    InterlockedExchange(&g_drawn, 0); InterlockedExchange(&g_rerolls, 0);
}
/* the host's */
static ULONGLONG g_told, g_safe_until, g_run_at;            /* g_run_at: when the search began */
static struct { uint64_t by, who; } g_hits[16]; static int g_nhits;   /* under g_m */
static uint64_t g_last; static unsigned g_last_s;           /* who was found last, hidden for how long */
static ULONGLONG g_gather;                                  /* prop hunt: everyone is on the way to the stage since then */
static uint8_t g_gather_made[COOP_MAX_PLAYERS]; static uint64_t g_gather_id[COOP_MAX_PLAYERS];
static struct { uint64_t id; int seeks; } g_past[16];       /* how often someone began as seeker / it: the others first */

int coop_round_phase(void) { return (int)g_phase; }
int coop_mode_hides(int mode) { return mode == COOP_MODE_HIDE_AND_SEEK || mode == COOP_MODE_PROP_HUNT; }
int coop_mode_rounds(int mode) { return coop_mode_hides(mode) || mode == COOP_MODE_TAG; }
void coop_round_start(void) { InterlockedExchange(&g_want_start, 1); }
void coop_round_stop(void) { InterlockedExchange(&g_want_stop, 1); }

static const CoopPlayer *by_id(const CoopPlayer *p, int n, uint64_t id) { for (int i = 0; i < n; i++) if (p[i].id == id) return &p[i]; return NULL; }
int coop_role_of(uint64_t id) {
    CoopPlayer p[COOP_MAX_PLAYERS]; int n = coop_players(p, COOP_MAX_PLAYERS);
    const CoopPlayer *w = by_id(p, n, id);
    return w ? w->role : COOP_ROLE_PLAYER;
}
static int count(const CoopPlayer *p, int n, int role) { int k = 0; for (int i = 0; i < n; i++) k += p[i].role == role; return k; }

/* ---- what a game shows */
static const char *heading(int mode) { return mode == COOP_MODE_TAG ? "TAG" : mode == COOP_MODE_PROP_HUNT ? "PROP HUNT" : "HIDE AND SEEK"; }
static void clock_text(char *out, size_t cap, unsigned s) { snprintf(out, cap, "%u:%02u", s / 60, s % 60); }
static void show_event(const EventMsg *e, int mode) {
    CoopPlayer p[COOP_MAX_PLAYERS]; int n = coop_players(p, COOP_MAX_PLAYERS);
    const CoopPlayer *a = by_id(p, n, e->a), *b = by_id(p, n, e->b);
    uint64_t me = net_self();
    const char *an = a ? a->name : "Someone", *bn = b ? b->name : "Someone", *h = heading(mode);
    int role = COOP_ROLE_PLAYER; for (int i = 0; i < n; i++) if (p[i].id == me) role = p[i].role;
    int hidden = count(p, n, COOP_ROLE_HIDER);
    char t[128] = "", d[160] = "", ck[16];
    int prop = mode == COOP_MODE_PROP_HUNT, up = coop_settings()->hns_count_up, watch = coop_settings()->hns_found;
    switch (e->ev) {
    case EV_GATHER: snprintf(t, sizeof t, "Everyone gathers"); snprintf(d, sizeof d, "The round begins once all are there"); break;
    case EV_START:
        if (mode == COOP_MODE_TAG) {
            if (e->a == me) { snprintf(t, sizeof t, "You are it!"); snprintf(d, sizeof d, "Touch someone to pass it on"); }
            else { snprintf(t, sizeof t, "%s is it!", an); snprintf(d, sizeof d, "Do not let them touch you"); }
        } else if (role == COOP_ROLE_SEEKER) { snprintf(t, sizeof t, "You seek!"); snprintf(d, sizeof d, "Wait in the Odyssey for %u seconds", e->seconds); }
        else { snprintf(t, sizeof t, "Hide!"); snprintf(d, sizeof d, prop ? "You have %u seconds as an object" : "You have %u seconds. A captured enemy is a good disguise", e->seconds); }
        break;
    case EV_GO:
        snprintf(t, sizeof t, role == COOP_ROLE_SEEKER ? "Go and find them!" : "The seekers are on their way!");
        snprintf(d, sizeof d, role == COOP_ROLE_SEEKER ? prop ? "Throw Cappy at suspicious objects" : "Touch a hidden player to find them" : up ? "Stay hidden longer than the others" : "Stay hidden until the time is up");
        break;
    case EV_FOUND:
        if (e->b == me) { snprintf(t, sizeof t, "%s found you!", an); snprintf(d, sizeof d, !hidden ? "Nobody is hidden any more" : watch ? "Now you watch the others" : "Now you seek too"); }
        else {
            if (e->a == me) snprintf(t, sizeof t, "You found %s!", bn); else snprintf(t, sizeof t, "%s found %s", an, bn);
            if (hidden) snprintf(d, sizeof d, "Still hidden: %d", hidden); else snprintf(d, sizeof d, "Nobody is hidden any more");
        }
        break;
    case EV_TAG:
        if (e->b == me) { snprintf(t, sizeof t, "You are it!"); snprintf(d, sizeof d, "%s touched you", an); }
        else if (e->a == me) { snprintf(t, sizeof t, "%s is it now!", bn); snprintf(d, sizeof d, "Run!"); }
        else { snprintf(t, sizeof t, "%s is it now!", bn); snprintf(d, sizeof d, "%s passed it on", an); }
        break;
    case EV_NEW_IT:
        if (e->a == me) snprintf(t, sizeof t, "You are it!"); else snprintf(t, sizeof t, "%s is it now!", an);
        break;
    case EV_END:
        if (e->arg == END_STOPPED) snprintf(t, sizeof t, "The host ended the round");
        else if (e->arg == END_LONGEST) {
            clock_text(ck, sizeof ck, e->seconds);
            if (e->a == me) snprintf(t, sizeof t, "You win!"); else snprintf(t, sizeof t, "%s wins!", an);
            snprintf(d, sizeof d, "Hidden the longest: %s", ck);
        } else if (e->arg == END_PLAYERS) { snprintf(t, sizeof t, "The round is over"); snprintf(d, sizeof d, "Not enough players are left"); }
        else if (mode == COOP_MODE_TAG) {
            snprintf(t, sizeof t, "Time is up!");
            if (e->a == me) snprintf(d, sizeof d, "You were it last: you lose"); else snprintf(d, sizeof d, "%s was it last and loses", an);
        } else if (e->arg == END_FOUND) { snprintf(t, sizeof t, "The seekers win!"); snprintf(d, sizeof d, "Everyone was found"); }
        else { snprintf(t, sizeof t, "The hiders win!"); snprintf(d, sizeof d, "Still hidden: %d", e->seconds); }
        break;
    default: return;
    }
    printf("coop: round: %s%s%s\n", t, d[0] ? " - " : "", d);
    dbg_toast_now(h, t, d);
}
/* nvn_vk_draw.c, render thread: the line at the bottom of the picture while a round runs; 0 = none */
int coop_mode_line(char *out, size_t cap) {
    if (!g_inited || !g_phase || !coop_active() || !coop_player_playing(2000)) return 0;
    CoopPlayer p[COOP_MAX_PLAYERS]; int n = coop_players(p, COOP_MAX_PLAYERS);
    EnterCriticalSection(&g_m);
    int ph = (int)g_phase, mode = g_mode; ULONGLONG ends = g_ends, began = g_began;
    LeaveCriticalSection(&g_m);
    uint64_t me = net_self(); int role = COOP_ROLE_PLAYER; const char *it = NULL;
    for (int i = 0; i < n; i++) { if (p[i].id == me) role = p[i].role; if (p[i].role == COOP_ROLE_IT) it = p[i].name; }
    ULONGLONG now = GetTickCount64();
    unsigned s = ends > now ? (unsigned)((ends - now + 999) / 1000) : 0;
    char tm[24] = "", en[96], tb[96];
    if (began) s = now > began ? (unsigned)((now - began) / 1000) : 0;
    if (ends || began) snprintf(tm, sizeof tm, "   %u:%02u", s / 60, s % 60);
    char who[COOP_NAME_MAX];
    if (ph == COOP_ROUND_RESULT) snprintf(en, sizeof en, "Round over");
    else if (ph == COOP_ROUND_HIDE) snprintf(en, sizeof en, role == COOP_ROLE_SEEKER ? "You seek in" : "Hide!");
    else if (mode == COOP_MODE_TAG) { if (role == COOP_ROLE_IT) snprintf(en, sizeof en, "You are it!"); else snprintf(en, sizeof en, "It: %.31s", it ? it : "?"); }
    else if (coop_watch_name(who, sizeof who)) snprintf(en, sizeof en, "Watching %.31s   A: next", who);
    else snprintf(en, sizeof en, role == COOP_ROLE_SEEKER ? "Seeker   Hidden: %d" : role == COOP_ROLE_HIDER ? "Stay hidden   Hidden: %d" : "Watching   Hidden: %d", count(p, n, COOP_ROLE_HIDER));
    snprintf(out, cap, "%s%s", ui_tr(en, tb, sizeof tb), ph == COOP_ROUND_RESULT ? "" : tm);
    return 1;
}
/* Prop hunt: the object is drawn once, when the seekers are in the Odyssey (or after 12 s without them), so none of them
 * sees it; then the hider may take another one with a button of their own ([hotkeys] prop_change, prop_change_pad), as
 * often as the host's setting says, until the round ends. */
static int seekers_away(void) {
    if (g_drawn) return 1;
    if (g_phase != COOP_ROUND_HIDE) { InterlockedExchange(&g_drawn, 1); return 1; }
    CoopPlayer p[COOP_MAX_PLAYERS]; int n = coop_players(p, COOP_MAX_PLAYERS), out = 0;
    for (int i = 0; i < n; i++) {
        CoopWhere w;
        if (p[i].role == COOP_ROLE_SEEKER && coop_player_where(p[i].id, &w) && strcmp(w.stage, "HomeShipInsideStage")) out++;
    }
    if (out && GetTickCount64() - g_round_at < 12000) return 0;
    InterlockedExchange(&g_drawn, 1);
    return 1;
}
static int hides_as_prop(void) { return g_inited && (g_phase == COOP_ROUND_HIDE || g_phase == COOP_ROUND_RUN) && g_mode == COOP_MODE_PROP_HUNT && coop_active() && coop_role_of(net_self()) == COOP_ROLE_HIDER; }
int coop_mode_disguised(void) { return hides_as_prop() && seekers_away(); }
static int rerolls_left(void) { int most = coop_settings()->hns_rerolls; return most == COOP_REROLLS_ANY ? 1 << 20 : most > g_rerolls ? most - (int)g_rerolls : 0; }
void coop_mode_reroll(void) {
    if (!g_inited || !hides_as_prop() || !g_drawn || coop_prop_kinds() < 2 || !coop_player_playing(300) || rerolls_left() <= 0) return;
    InterlockedIncrement(&g_rerolls);
    coop_prop_again();
}
int coop_mode_hint(char *out, size_t cap) {
    void hid_prop_key_name(char *out, size_t cap);          /* nnhid.c: the key or the button, as the player plays now */
    if (!g_inited || !hides_as_prop() || !coop_player_playing(2000)) return 0;
    char key[24], en[96], tb[96]; int left = rerolls_left();
    hid_prop_key_name(key, sizeof key);
    if (!g_drawn) snprintf(en, sizeof en, "Your object is drawn in a moment");
    else if (!coop_settings()->hns_rerolls || coop_prop_kinds() < 2) return 0;
    else if (!key[0]) return 0;
    else if (left >= 1 << 20) snprintf(en, sizeof en, "%s: another object", key);
    else if (left) snprintf(en, sizeof en, "%s: another object   (%d left)", key, left);
    else snprintf(en, sizeof en, "No other object in this round");
    snprintf(out, cap, "%s", ui_tr(en, tb, sizeof tb));
    return 1;
}
/* coop_player.c: the name tag of a player: 0 = none, 1 = the name, 2 = "it" in front of it */
int coop_mode_tag(int role) {
    if (!g_inited || !g_phase || g_phase == COOP_ROUND_RESULT) return 1;
    if (g_mode == COOP_MODE_TAG) return role == COOP_ROLE_IT ? 2 : 1;
    return role == COOP_ROLE_SEEKER;                        /* a hider is found by looking */
}
/* coop_player.c: the others are not shown to a seeker while they hide */
int coop_mode_unseen(void) { return g_inited && g_phase == COOP_ROUND_HIDE && coop_active() && coop_role_of(net_self()) == COOP_ROLE_SEEKER; }
int coop_mode_watch_test(void) { static int t = -1; if (t < 0) t = getenv("SMO_COOP_WATCH") && getenv("SMO_COOP_WATCH")[0] == '1'; return t; }   /* TEST AID: the seeker watches (two players are enough) */
int coop_mode_watches(void) {
    if (coop_mode_watch_test() && g_phase == COOP_ROUND_RUN && coop_role_of(net_self()) == COOP_ROLE_SEEKER) return 1;
    return g_inited && g_phase == COOP_ROUND_RUN && coop_mode_hides(g_mode) && coop_settings()->hns_found && coop_active() && coop_role_of(net_self()) == COOP_ROLE_SPECTATOR; }
void coop_mode_press(uint64_t pressed) {
    if ((pressed & 1) && coop_watching()) coop_watch_next();
}
static void hit(uint64_t by, uint64_t who) {
    EnterCriticalSection(&g_m);
    if (g_nhits < 16) { g_hits[g_nhits].by = by; g_hits[g_nhits++].who = who; }
    LeaveCriticalSection(&g_m);
}
void coop_mode_hit(uint64_t who) {                           /* coop_player.c, game thread */
    if (g_phase != COOP_ROUND_RUN || g_mode != COOP_MODE_PROP_HUNT || coop_role_of(net_self()) != COOP_ROLE_SEEKER) return;
    printf("coop: Cappy hit an object that is a player\n");
    if (coop_is_host()) hit(net_self(), who);
    else { CoopPlayer h; if (coop_players(&h, 1) == 1) coop_send(h.id, MSG_HIT, &who, sizeof who, 1); }
}
/* nnhid.c: a seeker on the way to the Odyssey stands still (inside they can walk; the camera, the pause menu and the map work), so does who watches */
int coop_mode_waits(void) { return g_inited && g_phase == COOP_ROUND_HIDE && coop_active() && coop_role_of(net_self()) == COOP_ROLE_SEEKER; }
int coop_mode_hiding(void) { return g_inited && g_phase == COOP_ROUND_HIDE && coop_active() && coop_role_of(net_self()) == COOP_ROLE_HIDER; }
int coop_mode_hold(void) { if (coop_watching()) return 1; if (coop_world_inside()) return 0; return g_inited && g_phase == COOP_ROUND_HIDE && coop_active() && coop_player_playing(250) && coop_role_of(net_self()) == COOP_ROLE_SEEKER; }

/* ---- the host's round */
static void set_phase(int ph, uint32_t ms) {
    EnterCriticalSection(&g_m);
    int up = ph == COOP_ROUND_RUN && coop_mode_hides(coop_settings()->mode) && coop_settings()->hns_count_up;
    g_mode = coop_settings()->mode; g_ends = ms == NO_LIMIT || up ? 0 : GetTickCount64() + ms; g_began = up ? GetTickCount64() : 0;
    g_nhits = 0;
    phase_comes(ph);
    InterlockedExchange(&g_phase, ph);
    LeaveCriticalSection(&g_m);
    g_told = 0;                                             /* told to everyone with this tick */
}
static void tell_round(void) {
    ULONGLONG now = GetTickCount64();
    if (g_told && now - g_told < 1000) return;
    g_told = now;
    RoundMsg m = {(uint8_t)g_phase, (uint8_t)g_mode, g_began != 0, 0, g_began ? (uint32_t)(now - g_began) : g_ends ? (uint32_t)(g_ends > now ? g_ends - now : 0) : NO_LIMIT};
    coop_send(0, MSG_ROUND, &m, sizeof m, 1);
}
static void tell(int ev, int arg, uint32_t seconds, uint64_t a, uint64_t b) {
    EventMsg e = {(uint8_t)ev, (uint8_t)arg, {0}, seconds, a, b};
    g_told = 0; tell_round();                               /* the phase first */
    coop_send(0, MSG_EVENT, &e, sizeof e, 1);
    show_event(&e, g_mode);
}
static int *past(uint64_t id) {
    int f = -1;
    for (int i = 0; i < 16; i++) { if (g_past[i].id == id) return &g_past[i].seeks; if (!g_past[i].id && f < 0) f = i; }
    if (f < 0) { memset(g_past, 0, sizeof g_past); f = 0; }
    g_past[f].id = id; g_past[f].seeks = 0;
    return &g_past[f].seeks;
}
static int pick_of(const CoopPlayer *p, const int *here_all, int n, int not_role, int wish) {   /* someone who plays, who had the turn least often */
    int least = 1 << 30, k = 0, c[COOP_MAX_PLAYERS], here[COOP_MAX_PLAYERS];
    for (int i = 0; i < n; i++) here[i] = here_all[i] && (wish < 0 || p[i].wish == (uint32_t)wish);
    for (int i = 0; i < n; i++) if (here[i] && p[i].role != not_role && *past(p[i].id) < least) least = *past(p[i].id);
    for (int i = 0; i < n; i++) if (here[i] && p[i].role != not_role && *past(p[i].id) == least) c[k++] = i;
    if (!k) return -1;
    static int seeded; if (!seeded) { LARGE_INTEGER q; QueryPerformanceCounter(&q); srand((unsigned)q.QuadPart ^ GetCurrentProcessId()); seeded = 1; }
    int i = c[(rand() >> 3) % k];
    const char *t = getenv("SMO_COOP_FIRST");               /* TEST AID: the player with this index begins as seeker / it */
    if (t && t[0]) for (int j = 0; j < n; j++) if (here[j] && p[j].role != not_role && p[j].index == atoi(t)) i = j;
    (*past(p[i].id))++;
    return i;
}
static int pick(const CoopPlayer *p, const int *here, int n, int not_role) {
    if (!coop_settings()->hns_roles) return pick_of(p, here, n, not_role, -1);
    int i = pick_of(p, here, n, not_role, COOP_WISH_SEEK);  /* who wants to, then who does not mind, then anyone */
    if (i < 0) i = pick_of(p, here, n, not_role, COOP_WISH_ANY);
    return i < 0 ? pick_of(p, here, n, not_role, COOP_WISH_HIDE) : i;
}
static void finish(int why, uint32_t hidden, uint64_t a) {
    set_phase(COOP_ROUND_RESULT, RESULT_MS);
    tell(EV_END, why, hidden, a, 0);
}
static int touches(const CoopWhere *a, const CoopWhere *b) {
    if (a->age > TOUCH_AGE || b->age > TOUCH_AGE || !a->stage[0] || strcmp(a->stage, b->stage)) return 0;
    float more = (a->captured ? CAPTURE_MORE : 0) + (b->captured ? CAPTURE_MORE : 0);
    float dx = a->pos[0] - b->pos[0], dy = a->pos[1] - b->pos[1], dz = a->pos[2] - b->pos[2], r = TOUCH_XZ + more;
    return dx * dx + dz * dz < r * r && dy < TOUCH_Y + more && dy > -TOUCH_Y - more;
}
static void host_tick(void) {
    CoopPlayer p[COOP_MAX_PLAYERS]; int n = coop_players(p, COOP_MAX_PLAYERS);
    CoopWhere w[COOP_MAX_PLAYERS]; int here[COOP_MAX_PLAYERS], nh = 0, dirty = 0;
    const CoopSettings *s = coop_settings();
    ULONGLONG now = GetTickCount64();
    for (int i = 0; i < n; i++) { here[i] = coop_player_where(p[i].id, &w[i]) && w[i].age < AWAY_AGE; nh += here[i]; }
    int start = InterlockedExchange(&g_want_start, 0), stop = InterlockedExchange(&g_want_stop, 0);
    {   static ULONGLONG since; static int done; const char *e = getenv("SMO_COOP_ROUND");   /* TEST AID: "<s>": a round begins s seconds after two play */
        if (e && e[0] && !done) { if (nh < 2) since = 0; else if (!since) since = now; else if (now - since > 1000ull * (unsigned)atoi(e)) { done = 1; start = 1; } } }
    {   static int two;                                     /* the host is told once how it goes on */
        if (nh < 2) two = 0;
        else if (!two && g_phase == COOP_ROUND_NONE && coop_mode_rounds(s->mode)) { two = 1; if (!start) dbg_toast(heading(s->mode), "Ready to play", "Start the round in the online menu (F4)"); } }
    if (g_phase == COOP_ROUND_NONE || g_phase == COOP_ROUND_RESULT) {
        if (g_gather) {                                     /* prop hunt: is everyone in a stage with objects? */
            int ready = 0, none = 0;
            for (int i = 0; i < n; i++) {
                int same = 0; for (int k = 0; k < COOP_MAX_PLAYERS; k++) if (g_gather_id[k] == p[i].id && g_gather_made[k] == w[i].made) same = 1;
                if (here[i] && !same && w[i].age < TOUCH_AGE && w[i].room >= n - 1 && !strcmp(w[i].stage, w[0].stage)) { ready++; none += !w[i].kinds; }
            }
            if (s->mode != COOP_MODE_PROP_HUNT || stop) g_gather = 0;
            else if (ready == n || (now - g_gather > 90000 && ready >= 2 && here[0])) {
                g_gather = 0;
                if (none) dbg_toast(heading(s->mode), "Nothing to hide as here", "Choose another kingdom in the online menu");
                else start = 2;
            } else if (now - g_gather > 90000) { g_gather = 0; dbg_toast(heading(s->mode), "Not everyone arrived", "Start the round again"); }
        }
        if (start == 1 && s->mode == COOP_MODE_PROP_HUNT && nh >= 2) {
            int ready = here[0]; for (int i = 0; i < n; i++) if (!here[i] || w[i].room < n - 1 || !w[i].kinds || strcmp(w[i].stage, w[0].stage)) ready = 0;
            if (!ready) {                                   /* all to the host's kingdom, its stage made anew with the objects */
                memset(g_gather_id, 0, sizeof g_gather_id);
                for (int i = 0; i < n; i++) { g_gather_id[i] = here[i] ? p[i].id : 0; g_gather_made[i] = (uint8_t)w[i].made; }
                g_gather = now; start = 0;
                coop_warp_home();
                tell(EV_GATHER, 0, 0, 0, 0);
            }
        }
        if (start && coop_mode_rounds(s->mode)) {
            if (nh < 2) { dbg_toast(heading(s->mode), "A round needs two players", "Everyone must be in a kingdom"); start = 0; }
            else {
                int tag = s->mode == COOP_MODE_TAG, want = tag ? 1 : s->hns_seekers < 1 ? 1 : s->hns_seekers;
                if (want > nh - 1) want = nh - 1;
                for (int i = 0; i < n; i++) p[i].role = !here[i] ? COOP_ROLE_SPECTATOR : tag ? COOP_ROLE_PLAYER : COOP_ROLE_HIDER;
                uint64_t first = 0;
                for (int k = 0; k < want; k++) { int i = pick(p, here, n, COOP_ROLE_SEEKER); if (i < 0) break; p[i].role = tag ? COOP_ROLE_IT : COOP_ROLE_SEEKER; first = p[i].id; }
                coop_set_roles(p, n);
                uint32_t round = s->hns_round_seconds ? s->hns_round_seconds * 1000u : NO_LIMIT;
                set_phase(tag ? COOP_ROUND_RUN : COOP_ROUND_HIDE, tag ? round : s->hns_hide_seconds * 1000u);
                g_safe_until = now + TAG_PAUSE;
                tell(EV_START, 0, s->hns_hide_seconds, first, 0);
                return;
            }
        }
        if (g_phase == COOP_ROUND_RESULT && now >= g_ends) {
            for (int i = 0; i < n; i++) p[i].role = COOP_ROLE_PLAYER;
            coop_set_roles(p, n);
            set_phase(COOP_ROUND_NONE, NO_LIMIT);
            tell_round();
        } else if (g_phase) tell_round();
        return;
    }
    int tag = g_mode == COOP_MODE_TAG;
    if (stop || s->mode != g_mode) { finish(END_STOPPED, 0, 0); return; }
    for (int i = 0; i < n; i++) {                           /* who came, who is gone to the title screen */
        int r = p[i].role;
        if (!here[i]) r = COOP_ROLE_SPECTATOR;
        else if (tag) { if (r != COOP_ROLE_IT) r = COOP_ROLE_PLAYER; }
        else if (r != COOP_ROLE_HIDER && r != COOP_ROLE_SEEKER) r = g_phase == COOP_ROUND_HIDE ? COOP_ROLE_HIDER : s->hns_found ? COOP_ROLE_SPECTATOR : COOP_ROLE_SEEKER;
        if (r != p[i].role) { p[i].role = (uint8_t)r; dirty = 1; }
    }
    if (nh < 2) { if (dirty) coop_set_roles(p, n); finish(END_PLAYERS, 0, 0); return; }
    if (tag) {
        int it = -1; for (int i = 0; i < n; i++) if (p[i].role == COOP_ROLE_IT) it = i;
        if (it < 0) {                                       /* it left the game: another one */
            it = pick(p, here, n, COOP_ROLE_SPECTATOR);
            if (it >= 0) { p[it].role = COOP_ROLE_IT; coop_set_roles(p, n); g_safe_until = now + TAG_PAUSE; tell(EV_NEW_IT, 0, 0, p[it].id, 0); return; }
        }
        if (g_ends && now >= g_ends) { if (dirty) coop_set_roles(p, n); finish(END_TIME, 0, it >= 0 ? p[it].id : 0); return; }
        if (it >= 0 && now >= g_safe_until)
            for (int i = 0; i < n; i++)
                if (i != it && here[i] && touches(&w[it], &w[i])) {
                    p[it].role = COOP_ROLE_PLAYER; p[i].role = COOP_ROLE_IT; coop_set_roles(p, n);
                    g_safe_until = now + TAG_PAUSE;
                    tell(EV_TAG, 0, 0, p[it].id, p[i].id);
                    return;
                }
    } else {
        if (!count(p, n, COOP_ROLE_SEEKER)) {               /* the only seeker left the game: a hider seeks */
            int i = pick(p, here, n, COOP_ROLE_SPECTATOR);
            if (i >= 0) { p[i].role = COOP_ROLE_SEEKER; dirty = 1; }
        }
        if (g_phase == COOP_ROUND_HIDE) {
            if (now >= g_ends) {
                if (dirty) coop_set_roles(p, n);
                set_phase(COOP_ROUND_RUN, s->hns_round_seconds ? s->hns_round_seconds * 1000u : NO_LIMIT);
                g_run_at = now; g_last = 0;
                tell(EV_GO, 0, 0, 0, 0);
                return;
            }
        } else {
            struct { uint64_t by, who; } h[16]; int nhit;
            EnterCriticalSection(&g_m); memcpy(h, g_hits, sizeof h); nhit = g_nhits; g_nhits = 0; LeaveCriticalSection(&g_m);
            uint8_t was[COOP_MAX_PLAYERS]; for (int i = 0; i < n; i++) was[i] = p[i].role;   /* a found one finds from the next tick on */
            for (int i = 0; i < n; i++)
                for (int k = 0; was[i] == COOP_ROLE_SEEKER && here[i] && k < n; k++) {
                    if (p[k].role != COOP_ROLE_HIDER || !here[k]) continue;
                    int found = 0;
                    if (g_mode == COOP_MODE_PROP_HUNT) { for (int j = 0; j < nhit; j++) if (h[j].by == p[i].id && h[j].who == p[k].id) found = 1; }
                    else found = touches(&w[i], &w[k]);
                    if (!found) continue;
                    p[k].role = s->hns_found ? COOP_ROLE_SPECTATOR : COOP_ROLE_SEEKER; coop_set_roles(p, n); dirty = 0;
                    g_last = p[k].id; g_last_s = (unsigned)((now - g_run_at) / 1000);
                    tell(EV_FOUND, 0, g_last_s, p[i].id, p[k].id);
                }
            int hidden = count(p, n, COOP_ROLE_HIDER);
            if (!hidden) { if (dirty) coop_set_roles(p, n); finish(s->hns_count_up && g_last ? END_LONGEST : END_FOUND, s->hns_count_up ? g_last_s : 0, g_last); return; }
            if (g_ends && now >= g_ends) { if (dirty) coop_set_roles(p, n); finish(END_TIME, (uint32_t)hidden, 0); return; }
        }
    }
    if (dirty) coop_set_roles(p, n);
    tell_round();
}
void coop_mode_tick(void) {                                  /* coop.c's network thread */
    static ULONGLONG last;
    ULONGLONG now = GetTickCount64();
    if (!g_inited || now - last < 30) return;
    last = now;
    if (!coop_active()) {
        g_want_start = g_want_stop = 0; g_gather = 0;
        if (g_phase) { InterlockedExchange(&g_phase, COOP_ROUND_NONE); g_ends = g_began = 0; }
        return;
    }
    if (coop_is_host()) host_tick();
}
static void on_mode(uint64_t from, int type, const uint8_t *d, uint32_t size) {   /* the network thread */
    CoopPlayer h;
    if (type == MSG_HIT) { uint64_t who; if (coop_is_host() && size >= sizeof who) { memcpy(&who, d, sizeof who); hit(from, who); } return; }
    if (coop_is_host() || coop_players(&h, 1) < 1 || h.id != from) return;        /* only the host runs the round */
    if (type == MSG_ROUND && size >= sizeof(RoundMsg)) {
        RoundMsg m; memcpy(&m, d, sizeof m);
        if (m.phase > COOP_ROUND_RESULT) return;
        EnterCriticalSection(&g_m);
        g_mode = m.mode; g_ends = m.left_ms == NO_LIMIT || m.up ? 0 : GetTickCount64() + m.left_ms; g_began = m.up ? GetTickCount64() - m.left_ms : 0;
        phase_comes(m.phase);
        InterlockedExchange(&g_phase, m.phase);
        LeaveCriticalSection(&g_m);
    } else if (type == MSG_EVENT && size >= sizeof(EventMsg)) {
        EventMsg e; memcpy(&e, d, sizeof e);
        show_event(&e, g_mode);
    }
}
void coop_mode_install(void) {                               /* coop_init */
    InitializeCriticalSection(&g_m);
    coop_set_handler(COOP_MSG_MODE_FIRST, on_mode);
    InterlockedExchange(&g_inited, 1);
}
