/* coop.c - PC port: the multiplayer session (coop.h, docs/MULTIPLAYER.md).
 *
 * One player hosts (a Steam lobby, or a UDP port), the others join. Every message starts with a header (magic, protocol,
 * type, size, origin, destination); clients send only to the host, and the host passes on what is meant for others
 * (destination 0 = everyone), so every player needs a route to the host only.
 *
 * Joining: the client sends HELLO (name, version key = net protocol + game id); the host answers WELCOME (the client's
 * index, the settings, the players) or REJECT (other version, full, a mode that is not open to joiners). The version
 * key is also the Steam lobby's metadata, so lobbies of another version are not even listed.
 *
 * The host's settings (CoopSettings: game mode, follow the host's world, mode options) travel with WELCOME and with
 * SETTINGS whenever the host changes them; only the host may change them (console commands marked [host only]).
 *
 * A network thread polls the transport every 2 ms, pings every second, and drops a player silent for 15 s (a client
 * whose host is silent leaves). Later stages register handlers for their message range (coop_set_handler). */
#include <windows.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <ctype.h>
#include <stdarg.h>
#include "coop.h"
#include "steam_config.h"
#include "runtime.h"
#include "hostrt.h"

#define MAGIC 0x434f4d53u                                   /* "SMOC" */
#pragma pack(push, 1)
typedef struct { uint32_t magic; uint16_t proto; uint16_t type; uint32_t size; uint64_t origin, dest; } Hdr;
typedef struct { char name[COOP_NAME_MAX]; char version[64]; char password[32]; } Hello;
typedef struct { char game[16]; char app[16]; char mods[1024]; } HelloMore;    /* after Hello (protocol 2 on) */
typedef struct { uint64_t key, run; } HelloId;              /* after HelloMore: who this is also after a restart (userdata\\coop_id.txt), and which run */
typedef struct { uint8_t kind; char name[COOP_NAME_MAX]; } News;   /* COOP_MSG_NEWS */
#pragma pack(pop)
enum { NEWS_JOINED = 1, NEWS_LEFT, NEWS_LOST, NEWS_BACK, NEWS_LEFT_FOUND, NEWS_LOST_FOUND };

enum { ST_IDLE, ST_HOST_OPENING, ST_HOSTING, ST_JOINING, ST_JOINED };
static const char *const st_name[] = {"not in a session", "opening a session", "hosting", "joining", "joined"};

static CRITICAL_SECTION g_cs;
static int g_state;
static uint64_t g_host;                                     /* the host's id (0 over UDP until it answered) */
static CoopSettings g_set;
static CoopPlayer g_pl[COOP_MAX_PLAYERS];
static int g_npl;
static DWORD g_heard[COOP_MAX_PLAYERS], g_ping_sent;
static HelloId g_who[COOP_MAX_PLAYERS];                     /* host: beside g_pl */
static HelloId g_me;
static int g_crashed;                                       /* the goodbye of a game that crashed */
static DWORD g_host_heard;
static HANDLE g_thread;
static int g_udp_port = 27031;
static volatile LONG g_run, g_thread_claimed;
static volatile LONG g_inited;
static int g_steam_early;                                   /* coop_steam_early opened Steam (or tried) */
static char g_version[64];
static CoopHandler g_handlers[16];
static char g_pending_join[32];                             /* a Steam "Join game" that came while busy */
static char g_password[32];                                 /* host: asked of every joiner ("" = none); client: what it sends */
static int g_lobby_kind;                                    /* host: COOP_LOBBY_* */
static char g_note[160];                                    /* the last message for the player (the online menu shows it) */
static char g_note_detail[224];                             /* its second line ("" = none) */
static DWORD g_note_at;
static void note(const char *fmt, ...) {
    va_list ap; va_start(ap, fmt); vsnprintf(g_note, sizeof g_note, fmt, ap); va_end(ap);
    g_note_detail[0] = 0;
    g_note_at = GetTickCount();
    printf("coop: %s\n", g_note);
}
static void note2(const char *title, const char *detail) {  /* a message with a second line: what differs */
    snprintf(g_note, sizeof g_note, "%s", title);
    snprintf(g_note_detail, sizeof g_note_detail, "%s", detail);
    if (strlen(detail) >= sizeof g_note_detail) memcpy(g_note_detail + sizeof g_note_detail - 4, "...", 4);
    g_note_at = GetTickCount();
    printf("coop: %s: %s\n", title, detail);
}
const char *coop_note(uint32_t *when) { if (when) *when = g_note_at; return g_note; }
const char *coop_note_detail(void) { return g_note_detail; }

/* ---- what this game brings: its versions and its mods (SMO_MOD_LIST: "name|version;name|version", from the launcher) */
static char g_mods[1024];                                   /* sorted, "name|version;..." : what is compared */
static char g_mods_text[200];                               /* "Name 1.2, Other" : what is shown */
const char *atlas_version(void);                            /* debug_menu.c */
const char *coop_game_version(void) { return GAME_VERSION; }
const char *coop_app_version(void) { return atlas_version(); }
const char *coop_mods_text(void) { return g_mods_text; }
static int mods_split(const char *s, char items[][96], int max) {   /* the entries of a "name|version;..." list */
    int n = 0;
    while (s && *s && n < max) {
        const char *e = strchr(s, ';'); size_t k = e ? (size_t)(e - s) : strlen(s);
        if (k && k < 96) { memcpy(items[n], s, k); items[n][k] = 0; n++; }
        s = e ? e + 1 : NULL;
    }
    return n;
}
static int cmp_item(const void *a, const void *b) { return _stricmp((const char *)a, (const char *)b); }
static void mods_text(const char *list, char *out, size_t cap) {    /* "name|1.2;other|" -> "name 1.2, other" */
    static char it[48][96]; int n = mods_split(list, it, 48);
    size_t k = 0; out[0] = 0;
    for (int i = 0; i < n && k + 4 < cap; i++) {
        char *bar = strchr(it[i], '|'); if (bar) *bar = 0;
        k += (size_t)snprintf(out + k, cap - k, "%s%s%s%s", i ? ", " : "", it[i], bar && bar[1] ? " " : "", bar && bar[1] ? bar + 1 : "");
    }
    if (k >= cap && cap > 4) memcpy(out + cap - 4, "...", 4);
}
static void mods_init(void) {
    static char it[48][96];
    int n = mods_split(getenv("SMO_MOD_LIST"), it, 48);
    qsort(it, (size_t)n, sizeof it[0], cmp_item);
    size_t k = 0;
    for (int i = 0; i < n && k + 100 < sizeof g_mods; i++) k += (size_t)snprintf(g_mods + k, sizeof g_mods - k, "%s%s", i ? ";" : "", it[i]);
    mods_text(g_mods, g_mods_text, sizeof g_mods_text);
    printf("coop: this game: %s, Atlas Recomp %s, %s%s\n", GAME_VERSION, atlas_version()[0] ? atlas_version() : "(version not known)",
           g_mods_text[0] ? "mods: " : "no mods", g_mods_text);
}
/* What differs between two mod lists, said to one side: "you lack A 1.2; they lack B; C: you 1.0, they 1.1" ("" = none) */
static void mods_diff(const char *mine, const char *theirs, const char *they, char *out, size_t cap) {
    static char a[48][96], b[48][96];
    int na = mods_split(mine, a, 48), nb = mods_split(theirs, b, 48);
    char lack[400] = "", more[400] = "", diff[400] = "";
    for (int i = 0; i < na; i++) {                          /* mine: the other one lacks it, or has another version */
        char *ba = strchr(a[i], '|'); size_t ln = ba ? (size_t)(ba - a[i]) : strlen(a[i]);
        int found = -1;
        for (int j = 0; j < nb; j++) { char *bb = strchr(b[j], '|'); size_t lj = bb ? (size_t)(bb - b[j]) : strlen(b[j]); if (lj == ln && !_strnicmp(a[i], b[j], ln)) { found = j; break; } }
        char t[120];
        if (found < 0) { mods_text(a[i], t, sizeof t); snprintf(more + strlen(more), sizeof more - strlen(more), "%s%s", more[0] ? ", " : "", t); }
        else if (_stricmp(a[i], b[found])) {
            const char *vb = strchr(b[found], '|');
            snprintf(diff + strlen(diff), sizeof diff - strlen(diff), "%s%.*s: you %s, %s %s", diff[0] ? "; " : "", (int)ln, a[i],
                     ba && ba[1] ? ba + 1 : "?", they, vb && vb[1] ? vb + 1 : "?");
        }
    }
    for (int j = 0; j < nb; j++) {                          /* theirs that I lack */
        char *bb = strchr(b[j], '|'); size_t lj = bb ? (size_t)(bb - b[j]) : strlen(b[j]);
        int found = 0;
        for (int i = 0; i < na; i++) { char *ba = strchr(a[i], '|'); size_t ln = ba ? (size_t)(ba - a[i]) : strlen(a[i]); if (lj == ln && !_strnicmp(a[i], b[j], ln)) found = 1; }
        if (!found) { char t[120]; mods_text(b[j], t, sizeof t); snprintf(lack + strlen(lack), sizeof lack - strlen(lack), "%s%s", lack[0] ? ", " : "", t); }
    }
    snprintf(out, cap, "%s%s%s%s%s%s%s%s%s%s", lack[0] ? "you lack " : "", lack, lack[0] && (more[0] || diff[0]) ? "; " : "",
             more[0] ? they : "", more[0] ? (strcmp(they, "they") ? " lacks " : " lack ") : "", more, more[0] && diff[0] ? "; " : "", diff, "", "");
}
int coop_state(void) { return g_state; }
static void lobby_info(void) {                              /* host: what the browser shows of this session */
    char n[8]; snprintf(n, sizeof n, "%d", g_npl);
    net_set_lobby_data("smorc_n", n);
    net_set_lobby_data("smorc_pw", g_password[0] ? "1" : "0");
    net_set_lobby_data("smorc_game", GAME_VERSION);         /* the browser shows them (coop_net.c game_from_lobby) */
    net_set_lobby_data("smorc_app", atlas_version());
    net_set_lobby_data("smorc_mods", g_mods_text);
}

static const char *const mode_names[COOP_MODE_COUNT] = {"coop", "hideandseek", "tag", "freeroam", "prophunt"};
static const char *const mode_titles[COOP_MODE_COUNT] = {"co-op playthrough", "hide and seek", "tag", "free roam", "prop hunt"};
const char *coop_mode_name(int m) { return m >= 0 && m < COOP_MODE_COUNT ? mode_titles[m] : "?"; }
int coop_mode_available(int m) { return m >= 0 && m < COOP_MODE_COUNT; }

static void defaults(void) {
    memset(&g_set, 0, sizeof g_set);
    g_set.mode = COOP_MODE_COOP;
    g_set.follow_host_world = 1;
    g_set.max_players = COOP_MAX_PLAYERS;
    g_set.hns_hide_seconds = 60;
    g_set.hns_round_seconds = 600;
    g_set.hns_seekers = 1; g_set.hns_rerolls = 3; g_set.cap_colors = 1;
    const char *e = getenv("SMO_COOP_MODE");               /* tests: the mode of a game hosted by SMO_COOP, and its times */
    for (int i = 0; e && i < COOP_MODE_COUNT; i++) if (!_stricmp(e, mode_names[i])) g_set.mode = (uint8_t)i;
    if ((e = getenv("SMO_COOP_FOLLOW")) && e[0]) g_set.follow_host_world = e[0] == '1';
    if ((e = getenv("SMO_COOP_HIDE")) && e[0]) g_set.hns_hide_seconds = (uint16_t)atoi(e);
    if ((e = getenv("SMO_COOP_TIME")) && e[0]) g_set.hns_round_seconds = (uint16_t)atoi(e);
    if ((e = getenv("SMO_COOP_TIMER"))) g_set.hns_count_up = !_stricmp(e, "up");
    if ((e = getenv("SMO_COOP_GONE"))) g_set.hns_gone = !_stricmp(e, "found");
    if ((e = getenv("SMO_COOP_FOUND"))) g_set.hns_found = !_stricmp(e, "watch");
    if ((e = getenv("SMO_COOP_REROLLS"))) g_set.hns_rerolls = (uint8_t)(atoi(e) < 0 || atoi(e) > 254 ? COOP_REROLLS_ANY : atoi(e));
    if ((e = getenv("SMO_COOP_ROLES"))) g_set.hns_roles = e[0] == '1';
    if ((e = getenv("SMO_COOP_CAPCOLORS"))) g_set.cap_colors = e[0] == '1';
}
int coop_follow(void) { return coop_mode_rounds(g_set.mode) ? 1 : g_set.mode == COOP_MODE_FREEROAM ? 0 : g_set.follow_host_world; }
static const char *travel(void) { return coop_follow() ? "everyone follows the host's kingdom" : "everyone travels alone"; }

int coop_active(void) { return g_state == ST_HOSTING || g_state == ST_JOINED; }
int coop_is_host(void) { return g_state != ST_JOINED && g_state != ST_JOINING; }
const CoopSettings *coop_settings(void) { return &g_set; }
int coop_players(CoopPlayer *out, int max) {
    EnterCriticalSection(&g_cs);
    int n = g_npl < max ? g_npl : max;
    memcpy(out, g_pl, sizeof g_pl[0] * (size_t)n);
    LeaveCriticalSection(&g_cs);
    return n;
}
void coop_set_handler(int first, CoopHandler h) { int r = first >> 8; if (r > 0 && r < 16) g_handlers[r] = h; }

static int find(uint64_t id) { for (int i = 0; i < g_npl; i++) if (g_pl[i].id == id) return i; return -1; }

/* ---- sending */
static int raw(uint64_t to, uint64_t origin, uint64_t dest, int type, const void *data, uint32_t size, int reliable) {
    uint8_t stack[2048], *b = size + sizeof(Hdr) <= sizeof stack ? stack : malloc(size + sizeof(Hdr));
    Hdr h = {MAGIC, STEAM_NET_PROTOCOL, (uint16_t)type, size, origin, dest};
    memcpy(b, &h, sizeof h);
    if (size) memcpy(b + sizeof h, data, size);
    int r = net_send(to, b, size + (uint32_t)sizeof h, reliable);
    if (b != stack) free(b);
    return r;
}
static void to_all(int type, const void *data, uint32_t size, int reliable, uint64_t except, uint64_t origin) {   /* host */
    for (int i = 1; i < g_npl; i++) if (g_pl[i].id != except) raw(g_pl[i].id, origin, 0, type, data, size, reliable);
}
int coop_send(uint64_t to, int type, const void *data, uint32_t size, int reliable) {
    if (!coop_active()) return 0;
    uint64_t self = net_self();
    if (g_state == ST_JOINED) return raw(g_host, self, to, type, data, size, reliable);
    if (to) return raw(to, self, to, type, data, size, reliable);
    to_all(type, data, size, reliable, 0, self);
    return 1;
}

static void send_players(void) {                            /* host */
    uint8_t b[1 + sizeof g_pl];
    b[0] = (uint8_t)g_npl; memcpy(b + 1, g_pl, sizeof g_pl[0] * (size_t)g_npl);
    to_all(COOP_MSG_PLAYERS, b, 1 + (uint32_t)(sizeof g_pl[0] * (size_t)g_npl), 1, 0, net_self());
    lobby_info();
}
static void send_settings(void) {
    to_all(COOP_MSG_SETTINGS, &g_set, sizeof g_set, 1, 0, net_self());
    net_set_lobby_data("smorc_mode", mode_names[g_set.mode]);
}

void coop_set_roles(const CoopPlayer *p, int n) {            /* coop_mode.c */
    EnterCriticalSection(&g_cs);
    if (g_state == ST_HOSTING) {
        for (int i = 0; i < n; i++) { int k = find(p[i].id); if (k >= 0) g_pl[k].role = p[i].role; }
        send_players();
    }
    LeaveCriticalSection(&g_cs);
}
void coop_set_wish(uint32_t wish) {                          /* the online menu, the console */
    if (wish > COOP_WISH_SEEK) return;
    EnterCriticalSection(&g_cs);
    int k = find(net_self());
    if (k >= 0) g_pl[k].wish = wish;                        /* a client's is told by the host's next list */
    if (g_state == ST_HOSTING) send_players();
    else if (g_state == ST_JOINED) raw(g_host, net_self(), 0, COOP_MSG_WISH, &wish, sizeof wish, 1);
    LeaveCriticalSection(&g_cs);
}
int coop_change_settings(const CoopSettings *s) {
    int mode = s->mode;
    if (g_state != ST_IDLE && g_state != ST_HOSTING) return 0;
    if (!coop_mode_available(mode)) return 0;
    if (g_state == ST_HOSTING && mode != g_set.mode && (mode == COOP_MODE_FREEROAM || g_set.mode == COOP_MODE_FREEROAM) && g_npl > 1) return 0;
    EnterCriticalSection(&g_cs);
    g_set.mode = (uint8_t)mode; g_set.hns_hide_seconds = s->hns_hide_seconds; g_set.hns_round_seconds = s->hns_round_seconds;
    g_set.hns_seekers = s->hns_seekers < 1 ? 1 : s->hns_seekers;
    g_set.hns_found = s->hns_found; g_set.hns_gone = s->hns_gone; g_set.hns_count_up = s->hns_count_up; g_set.hns_roles = s->hns_roles; g_set.hns_rerolls = s->hns_rerolls; g_set.follow_host_world = s->follow_host_world;
    g_set.cap_colors = s->cap_colors;
    if (g_state == ST_HOSTING) send_settings();
    LeaveCriticalSection(&g_cs);
    return 1;
}

static void list_players(void) {
    EnterCriticalSection(&g_cs);
    for (int i = 0; i < g_npl; i++)
        printf("coop:   %d %-24s %s%s  %u ms\n", g_pl[i].index, g_pl[i].name, i == 0 ? "host" : "player", g_pl[i].id == net_self() ? " (you)" : "", g_pl[i].ping_ms);
    LeaveCriticalSection(&g_cs);
}

/* ---- who comes and goes: told to everyone */
static void news_note(int kind, const char *name) {
    char t[160];
    if (kind == NEWS_JOINED) note("%s connected (player %d of %d)", name, g_npl, g_set.max_players);
    else if (kind == NEWS_LEFT) note("%s disconnected", name);
    else if (kind == NEWS_LOST) { snprintf(t, sizeof t, "%s lost the connection", name); note2(t, "They go on where they were when they join again"); }
    else if (kind == NEWS_LEFT_FOUND) { snprintf(t, sizeof t, "%s disconnected", name); note2(t, "They count as found"); }
    else if (kind == NEWS_LOST_FOUND) { snprintf(t, sizeof t, "%s lost the connection", name); note2(t, "They count as found"); }
    else if (kind == NEWS_BACK) { snprintf(t, sizeof t, "%s is back", name); note2(t, "They go on where they were"); }
}
static void news(int kind, const char *name, uint64_t except) {   /* host, after send_players */
    News m; memset(&m, 0, sizeof m); m.kind = (uint8_t)kind; snprintf(m.name, sizeof m.name, "%s", name);
    to_all(COOP_MSG_NEWS, &m, sizeof m, 1, except, net_self());
    news_note(kind, m.name);
}
static void drop(int i, int lost) {                         /* host, under g_cs: player i is gone */
    CoopPlayer p = g_pl[i];
    int found = coop_mode_gone(&p, g_who[i].key, lost);
    coop_player_forget(p.id);
    g_npl--; g_pl[i] = g_pl[g_npl]; g_heard[i] = g_heard[g_npl]; g_who[i] = g_who[g_npl];
    send_players();
    news(lost ? found ? NEWS_LOST_FOUND : NEWS_LOST : found ? NEWS_LEFT_FOUND : NEWS_LEFT, p.name, 0);
}
static void me_init(void) {                                 /* a random number of this game's folder: told to the host only */
    const char *fs_user_root(void); char path[MAX_PATH];
    LARGE_INTEGER q; QueryPerformanceCounter(&q);
    FILETIME ft; GetSystemTimeAsFileTime(&ft);
    uint64_t x = (uint64_t)q.QuadPart ^ ((uint64_t)ft.dwHighDateTime << 32 | ft.dwLowDateTime) ^ (uint64_t)GetCurrentProcessId() << 40;
    for (int i = 0; i < 4; i++) { x ^= x >> 30; x *= 0xbf58476d1ce4e5b9ull; x ^= x >> 27; x *= 0x94d049bb133111ebull; x ^= x >> 31; }
    g_me.run = x | 1;
    snprintf(path, sizeof path, "%s\\coop_id.txt", fs_user_root());
    FILE *f = fopen(path, "r"); unsigned long long k = 0;
    if (f) { if (fscanf(f, "%llx", &k) != 1) k = 0; fclose(f); }
    if (!k) {
        k = (x * 0x9e3779b97f4a7c15ull) | 1;
        if ((f = fopen(path, "w"))) { fprintf(f, "%016llx\n", k); fclose(f); }
    }
    g_me.key = k;
}

/* ---- leaving */
static void session_end(const char *why) {
    if (g_state == ST_IDLE) return;
    coop_player_forget(0);                                  /* coop_player.c: the other players' Marios go */
    if (coop_active()) {
        uint8_t cr = (uint8_t)g_crashed;
        if (g_state == ST_HOSTING) to_all(COOP_MSG_BYE, &cr, 1, 1, 0, net_self());
        else raw(g_host, net_self(), 0, COOP_MSG_BYE, &cr, 1, 1);
        Sleep(50);                                          /* the goodbye leaves before the socket / lobby closes */
    }
    net_close();
    EnterCriticalSection(&g_cs);
    g_state = ST_IDLE; g_npl = 0; g_host = 0;
    LeaveCriticalSection(&g_cs);
    coop_save_event(COOP_EV_ENDED, 0);
    note("session ended%s%s", why ? ": " : "", why ? why : "");
}

/* ---- receiving (the network thread) */
static void on_msg(uint64_t from, const uint8_t *d, uint32_t n) {
    if (n < sizeof(Hdr)) return;
    Hdr h; memcpy(&h, d, sizeof h);
    if (h.magic != MAGIC || h.size != n - sizeof h) return;
    if (h.proto != STEAM_NET_PROTOCOL) {                    /* another protocol: only the refusal is understood, both ways */
        if (h.type == COOP_MSG_HELLO && g_state == ST_HOSTING) {
            uint8_t b[sizeof(Hdr) + 96];                    /* sent in the joiner's protocol, so that it reads it */
            int tn = snprintf((char *)b + sizeof(Hdr), 96, "another Atlas Recomp version (the host has %s)", atlas_version()[0] ? atlas_version() : "another one");
            Hdr r = {MAGIC, h.proto, COOP_MSG_REJECT, (uint32_t)tn + 1, net_self(), 0}; memcpy(b, &r, sizeof r);
            net_send(from, b, (uint32_t)(sizeof(Hdr) + (size_t)tn + 1), 1);
            note("someone with another Atlas Recomp version could not join");
        } else if (h.type == COOP_MSG_REJECT && g_state == ST_JOINING && (!g_host || from == g_host)) {
            char t[160]; snprintf(t, sizeof t, "%.*s", (int)(h.size < 150 ? h.size : 150), (const char *)(d + sizeof h));
            if (h.proto < STEAM_NET_PROTOCOL) snprintf(t, sizeof t, "the host has an older version");   /* 0.9.1 and before name only the protocol */
            session_end(NULL);
            note2("You cannot join: another Atlas Recomp version", t[0] ? t : "the host has another version");
        }
        return;
    }
    const uint8_t *p = d + sizeof h;
    DWORD now = GetTickCount();
    EnterCriticalSection(&g_cs);
    if (g_state == ST_HOSTING) {
        int i = find(from);
        if (i >= 0) g_heard[i] = now;
        if (h.type == COOP_MSG_HELLO && h.size >= sizeof(Hello)) {
            Hello hi; memcpy(&hi, p, sizeof hi); hi.name[COOP_NAME_MAX - 1] = 0; hi.version[63] = 0;
            hi.password[31] = 0;
            HelloMore more; memset(&more, 0, sizeof more);
            int has_more = h.size >= sizeof(Hello) + sizeof(HelloMore);
            if (has_more) { memcpy(&more, p + sizeof(Hello), sizeof more); more.game[15] = more.app[15] = 0; more.mods[sizeof more.mods - 1] = 0; }
            char vwhy[200] = "", vhost[200] = "", mwhy[300] = "", mhost[300] = "";
            if (strcmp(hi.version, g_version) || (has_more && strcmp(more.app, atlas_version()))) {   /* the build, the protocol, Atlas Recomp */
                const char *ha = atlas_version()[0] ? atlas_version() : "?", *cg = has_more && more.game[0] ? more.game : "another build",
                           *ca = has_more && more.app[0] ? more.app : "an older one";
                snprintf(vwhy, sizeof vwhy, "the host has %s with Atlas Recomp %s, you have %s with Atlas Recomp %s", GAME_VERSION, ha, cg, ca);
                snprintf(vhost, sizeof vhost, "you have %s with Atlas Recomp %s, they have %s with Atlas Recomp %s", GAME_VERSION, ha, cg, ca);
                if (has_more && !strcmp(more.game, GAME_VERSION) && !strcmp(more.app, atlas_version())) {   /* the same names, another build of them */
                    snprintf(vwhy, sizeof vwhy, "both have the same version, but not the same build of it");
                    snprintf(vhost, sizeof vhost, "%s", vwhy);
                }
            } else if (has_more) {                            /* the same game, other mods: the game would not stay in step */
                mods_diff(more.mods, g_mods, "the host", mwhy, sizeof mwhy);
                mods_diff(g_mods, more.mods, "they", mhost, sizeof mhost);
            }
            HelloId who; memset(&who, 0, sizeof who);
            if (h.size >= sizeof(Hello) + sizeof(HelloMore) + sizeof who) memcpy(&who, p + sizeof(Hello) + sizeof(HelloMore), sizeof who);
            if (who.run && !vwhy[0] && !mwhy[0] && (!g_password[0] || !strcmp(hi.password, g_password)))
                for (int k = g_npl - 1; k > 0; k--)          /* their game of before, not missed yet: this is the same player, started again */
                    if (g_who[k].run && g_who[k].run != who.run && (g_pl[k].id == from || (g_who[k].key == who.key && now - g_heard[k] > 3000))) drop(k, 1);
            i = find(from);
            const char *why = vwhy[0] ? NULL : mwhy[0] ? NULL : !coop_mode_available(g_set.mode) ? "the host's game mode is not playable yet"
                            : (g_password[0] && strcmp(hi.password, g_password)) ? "wrong password"
                            : (i < 0 && g_npl >= g_set.max_players) ? "the session is full" : NULL;
            if (vwhy[0] || mwhy[0]) {                       /* REJECT "<kind>\n<what differs>": both sides are told what differs */
                char t[520]; int tn = snprintf(t, sizeof t, "%s\n%s", vwhy[0] ? "another version" : "other mods", vwhy[0] ? vwhy : mwhy);
                raw(from, net_self(), 0, COOP_MSG_REJECT, t, (uint32_t)(tn < (int)sizeof t ? tn : (int)sizeof t - 1) + 1, 1);
                char tt[160]; snprintf(tt, sizeof tt, "%s cannot join: %s", hi.name, vwhy[0] ? "another version" : "other mods");
                note2(tt, vwhy[0] ? vhost : mhost);
                LeaveCriticalSection(&g_cs); return;
            }
            if (why) { raw(from, net_self(), 0, COOP_MSG_REJECT, why, (uint32_t)strlen(why) + 1, 1); note("%s refused: %s", hi.name, why); LeaveCriticalSection(&g_cs); return; }
            int fresh = i < 0;
            if (i < 0) {
                i = g_npl++;
                memset(&g_pl[i], 0, sizeof g_pl[i]);
                g_pl[i].id = from;
                uint8_t idx = 1; for (int k = 1; k < i; k++) if (g_pl[k].index >= idx) idx = (uint8_t)(g_pl[k].index + 1);
                g_pl[i].index = idx; g_pl[i].role = COOP_ROLE_PLAYER; g_heard[i] = now; g_who[i] = who;
            }
            const char *sn = net_peer_name(from);
            snprintf(g_pl[i].name, COOP_NAME_MAX, "%s", sn && sn[0] ? sn : hi.name);
            uint8_t w[1 + sizeof g_set + 1 + sizeof g_pl];
            w[0] = g_pl[i].index; memcpy(w + 1, &g_set, sizeof g_set); w[1 + sizeof g_set] = (uint8_t)g_npl;
            memcpy(w + 2 + sizeof g_set, g_pl, sizeof g_pl[0] * (size_t)g_npl);
            raw(from, net_self(), from, COOP_MSG_WELCOME, w, (uint32_t)(2 + sizeof g_set + sizeof g_pl[0] * (size_t)g_npl), 1);
            int back = fresh && coop_mode_back(from, who.key);
            send_players();
            if (fresh) { news(back ? NEWS_BACK : NEWS_JOINED, g_pl[i].name, from); coop_save_event(COOP_EV_PLAYER_NEW, from); }
        } else if (i < 0) {
        } else if (h.type == COOP_MSG_PONG && h.size >= 4) {
            uint32_t t; memcpy(&t, p, 4); g_pl[i].ping_ms = (uint16_t)(now - t > 65535 ? 65535 : now - t);
        } else if (h.type == COOP_MSG_PING) {
            raw(from, net_self(), from, COOP_MSG_PONG, p, h.size, 0);
        } else if (h.type == COOP_MSG_WISH && h.size >= 4) {
            uint32_t w; memcpy(&w, p, 4);
            if (w <= COOP_WISH_SEEK) { g_pl[i].wish = w; printf("coop: %s wants %s\n", g_pl[i].name, w == COOP_WISH_SEEK ? "to seek" : w ? "to hide" : "any role"); send_players(); }
        } else if (h.type == COOP_MSG_BYE) {
            drop(i, h.size && p[0]);
        } else if (h.type == COOP_MSG_CHAT) {
            char t[256]; snprintf(t, sizeof t, "%s: %.*s", g_pl[i].name, (int)(h.size < 200 ? h.size : 200), (const char *)p);
            printf("coop: %s\n", t);
            to_all(COOP_MSG_CHAT, t, (uint32_t)strlen(t) + 1, 1, 0, from);
        } else if (h.type >= 0x100) {                       /* a later stage's message: to us, passed on, or both */
            if (h.dest != net_self()) for (int k = 1; k < g_npl; k++) if (g_pl[k].id != from && (!h.dest || g_pl[k].id == h.dest)) raw(g_pl[k].id, from, h.dest, h.type, p, h.size, h.type != COOP_MSG_PLAYER_STATE && h.type != COOP_MSG_ENEMY_STATE);
            CoopHandler f = g_handlers[(h.type >> 8) & 15];
            LeaveCriticalSection(&g_cs);
            if (f && (!h.dest || h.dest == net_self())) f(from, h.type, p, h.size);
            return;
        }
    } else if (g_state == ST_JOINING || g_state == ST_JOINED) {
        if (!g_host || from == g_host) { g_host = from; g_host_heard = now; }
        else { LeaveCriticalSection(&g_cs); return; }    /* clients hear only the host */
        if (h.type == COOP_MSG_WELCOME && h.size >= 2 + sizeof g_set && g_state == ST_JOINING) {
            memcpy(&g_set, p + 1, sizeof g_set);
            int k = p[1 + sizeof g_set]; if (k > COOP_MAX_PLAYERS) k = COOP_MAX_PLAYERS;
            if (h.size >= 2 + sizeof g_set + sizeof g_pl[0] * (size_t)k) { g_npl = k; memcpy(g_pl, p + 2 + sizeof g_set, sizeof g_pl[0] * (size_t)k); }
            g_state = ST_JOINED;
            coop_save_event(COOP_EV_JOINED, from);
            note("joined %s's game as player %d: %s, %s", g_npl ? g_pl[0].name : "the host", p[0] + 1, coop_mode_name(g_set.mode), travel());
        } else if (h.type == COOP_MSG_REJECT) {
            char t[520]; snprintf(t, sizeof t, "%.*s", (int)(h.size < 512 ? h.size : 512), (const char *)p);
            char *nl = strchr(t, '\n');
            LeaveCriticalSection(&g_cs);
            if (nl) {                                       /* "<kind>\n<what differs>": the versions or the mods */
                *nl = 0;
                session_end(NULL);
                char tt[160]; snprintf(tt, sizeof tt, "You cannot join: %s", t);
                note2(tt, nl + 1);
                return;
            }
            char why[160]; snprintf(why, sizeof why, "the host refused: %s", t);
            session_end(why);
            return;
        } else if (h.type == COOP_MSG_PLAYERS && h.size >= 1) {
            int k = p[0]; if (k > COOP_MAX_PLAYERS) k = COOP_MAX_PLAYERS;
            if (h.size >= 1 + sizeof g_pl[0] * (size_t)k) {
                for (int a = 0; a < g_npl; a++) { int in = 0; for (int b = 0; b < k; b++) { uint64_t id; memcpy(&id, p + 1 + sizeof g_pl[0] * (size_t)b + offsetof(CoopPlayer, id), 8); in |= id == g_pl[a].id; } if (!in) coop_player_forget(g_pl[a].id); }
                g_npl = k; memcpy(g_pl, p + 1, sizeof g_pl[0] * (size_t)k); }
        } else if (h.type == COOP_MSG_NEWS && h.size >= sizeof(News)) {
            News m; memcpy(&m, p, sizeof m); m.name[sizeof m.name - 1] = 0;
            news_note(m.kind, m.name);
        } else if (h.type == COOP_MSG_SETTINGS && h.size >= sizeof g_set) {
            if (p[offsetof(CoopSettings, hns_roles)] && !g_set.hns_roles) note2("The host lets you choose your role", "Pause menu, Online");
            memcpy(&g_set, p, sizeof g_set);
            printf("coop: the host set: %s, %s\n", coop_mode_name(g_set.mode), travel());
        } else if (h.type == COOP_MSG_PING) {
            raw(from, net_self(), from, COOP_MSG_PONG, p, h.size, 0);
        } else if (h.type == COOP_MSG_BYE) {
            LeaveCriticalSection(&g_cs);
            session_end("the host ended it");
            return;
        } else if (h.type == COOP_MSG_CHAT) {
            printf("coop: %.*s\n", (int)(h.size < 250 ? h.size : 250), (const char *)p);
        } else if (h.type >= 0x100) {
            CoopHandler f = g_handlers[(h.type >> 8) & 15];
            LeaveCriticalSection(&g_cs);
            if (f) f(h.origin ? h.origin : from, h.type, p, h.size);
            return;
        }
    }
    LeaveCriticalSection(&g_cs);
}

static void send_hello(void) {
    Hello hi; memset(&hi, 0, sizeof hi);
    snprintf(hi.name, sizeof hi.name, "%s", net_self_name());
    snprintf(hi.version, sizeof hi.version, "%s", g_version);
    snprintf(hi.password, sizeof hi.password, "%s", g_password);
    uint8_t b[sizeof(Hello) + sizeof(HelloMore) + sizeof(HelloId)]; HelloMore more; memset(&more, 0, sizeof more);
    snprintf(more.game, sizeof more.game, "%s", GAME_VERSION);
    snprintf(more.app, sizeof more.app, "%s", atlas_version());
    snprintf(more.mods, sizeof more.mods, "%s", g_mods);
    memcpy(b, &hi, sizeof hi); memcpy(b + sizeof hi, &more, sizeof more); memcpy(b + sizeof hi + sizeof more, &g_me, sizeof g_me);
    raw(g_host, net_self(), g_host, COOP_MSG_HELLO, b, sizeof b, 1);
}

static void on_event(int ev, uint64_t who, const char *text) {
    switch (ev) {
    case NET_EV_HOSTING:
        EnterCriticalSection(&g_cs);
        g_state = ST_HOSTING; g_npl = 1;
        memset(&g_pl[0], 0, sizeof g_pl[0]);
        g_pl[0].id = net_self(); g_pl[0].index = 0; snprintf(g_pl[0].name, COOP_NAME_MAX, "%s", net_self_name());
        LeaveCriticalSection(&g_cs);
        net_set_lobby_data("smorc_mode", mode_names[g_set.mode]);
        lobby_info();
        if (net_kind() == NET_STEAM) printf("coop: hosting (lobby %llu): coop invite opens Steam's invite dialog; friends can also use \"Join game\" in Steam\n", (unsigned long long)who);
        else printf("coop: hosting on UDP port %llu: the others type  coop join udp <this PC's address>:%llu\n", (unsigned long long)who, (unsigned long long)who);
        break;
    case NET_EV_JOINED:
        EnterCriticalSection(&g_cs);
        g_host = who; g_state = ST_JOINING; g_host_heard = g_ping_sent = GetTickCount();
        LeaveCriticalSection(&g_cs);
        printf("coop: connected, saying hello to the host ...\n");
        send_hello();
        break;
    case NET_EV_PEER_GONE:
        if (g_state == ST_HOSTING) {
            EnterCriticalSection(&g_cs);
            int i = find(who);
            if (i > 0) drop(i, 1);
            LeaveCriticalSection(&g_cs);
        } else if (who == g_host) session_end("the host is gone");
        break;
    case NET_EV_JOIN_REQUEST:
        if (g_state == ST_IDLE) { printf("coop: joining a friend's game (Steam)\n"); g_state = ST_JOINING; net_join(text); }
        else { snprintf(g_pending_join, sizeof g_pending_join, "%s", text); printf("coop: a Steam invite came while in a session: coop leave, then coop join %s\n", text); }
        break;
    case NET_EV_ERROR:
        note("%s", text ? text : "error");
        if (g_state == ST_HOST_OPENING || g_state == ST_JOINING) { net_close(); g_state = ST_IDLE; }
        break;
    case NET_EV_INFO: note("%s", text ? text : ""); if (who) coop_save_peer_failed(who); break;   /* who: a peer whose connection failed */
    }
}

static DWORD WINAPI net_thread(LPVOID a) {
    (void)a;
    while (g_run) {
        net_poll();
        if (!g_inited) { Sleep(2); continue; }               /* started early for Steam (coop_steam_early): only the network until coop_init */
        coop_save_tick();
        coop_player_idle();
        coop_mode_tick();
        DWORD now = GetTickCount();
        if (coop_active() && now - g_ping_sent >= 1000) {
            g_ping_sent = now;
            if (g_state == ST_HOSTING) {
                EnterCriticalSection(&g_cs);
                to_all(COOP_MSG_PING, &now, 4, 0, 0, net_self());
                for (int i = 1; i < g_npl; i++)
                    if (now - g_heard[i] > 15000) { drop(i, 1); i--; }
                if ((now / 1000) % 5 == 0) send_players();      /* pings for everyone's list */
                if (net_kind() == NET_UDP && g_lobby_kind == COOP_LOBBY_LAN)
                    net_lan_beacon(net_self_name(), g_set.mode, g_npl, g_set.max_players, g_password[0] != 0, g_udp_port);
                LeaveCriticalSection(&g_cs);
            } else {
                raw(g_host, net_self(), g_host, COOP_MSG_PING, &now, 4, 0);
                if (now - g_host_heard > 15000) session_end("the host is silent for 15 s");
            }
        } else if (g_state == ST_JOINING && net_kind() == NET_UDP && now - g_ping_sent >= 1000) {
            g_ping_sent = now;
            if (now - g_host_heard > 10000) session_end("no answer from that address (is a session hosted there, is the port open?)");
            else send_hello();                              /* over UDP the first hello may meet a host not listening yet */
        }
        Sleep(2);
    }
    return 0;
}

static void thread_start(void);
static int open_net(int kind) {
    if (!net_open(kind, on_msg, on_event)) return 0;
    thread_start();
    return 1;
}

/* ---- console */
static void status(void) {
    printf("coop: %s%s%s\n", st_name[g_state], net_kind() == NET_STEAM ? " (Steam)" : net_kind() == NET_UDP ? " (UDP)" : "", coop_is_host() && coop_active() ? ", you are the host" : "");
    if (coop_active()) {
        printf("coop: mode %s, %s, up to %d players\n", coop_mode_name(g_set.mode), travel(), g_set.max_players);
        list_players();
    }
}
static void usage(void) {
    printf("coop: commands:\n"
           "coop:   coop status                      who is in the session, mode and settings\n"
           "coop:   coop host [friends|public|private]  open a Steam lobby (friends-only by default)\n"
           "coop:   coop host udp [port]             open a session on this PC's UDP port (default 27031; LAN / tests)\n"
           "coop:   coop invite                      Steam's invite dialog for the lobby\n"
           "coop:   coop list                        open public lobbies of this game version\n"
           "coop:   coop join <lobby>                join a Steam lobby (a Steam invite joins by itself)\n"
           "coop:   coop join udp <address[:port]>   join a UDP session\n"
           "coop:   coop leave                       leave (host: end the session)\n"
           "coop:   coop password <text>|off         host: asked of joiners; client: sent when joining\n"
           "coop:   coop say <text>                  a line to everyone\n"
           "coop:   coop mode coop|hideandseek|prophunt|tag|freeroam   [host] the game mode\n"
           "coop:   coop follow on|off               [host] everyone follows the host to other kingdoms\n"
           "coop:   coop round start|stop            [host] a round of hide and seek or tag\n"
           "coop:   coop round <hide s> <round s> [seekers]   [host] its times (0 = no limit)\n"
           "coop:   coop round up|down|seek|watch    [host] the time runs up or down; found players seek too or watch\n"
           "coop:   coop round roles on|off          [host] everyone may choose their role\n"
           "coop:   coop round rerolls <n>|any       [host] prop hunt: how often a hider may take another object\n"
           "coop:   coop role any|hide|seek          the role you want, when the host allows it\n"
           "coop:   coop warp <number>               [host] everyone to a kingdom (without a number: the list)\n");
}
void coop_command(const char *args) {
    char a[256]; snprintf(a, sizeof a, "%s", args ? args : "");
    char *sub = strtok(a, " "), *rest = strtok(NULL, "");
    while (rest && *rest == ' ') rest++;
    if (!sub || !_stricmp(sub, "status")) { status(); return; }
    if (!_stricmp(sub, "help")) { usage(); return; }
    if (!_stricmp(sub, "host")) {
        if (g_state != ST_IDLE) { printf("coop: already %s (coop leave first)\n", st_name[g_state]); return; }
        int udp = rest && !_strnicmp(rest, "udp", 3);
        if (!open_net(udp ? NET_UDP : NET_STEAM)) return;
        g_state = ST_HOST_OPENING;
        g_lobby_kind = udp ? COOP_LOBBY_LAN : COOP_LOBBY_FRIENDS;
        if (udp && rest[3]) g_udp_port = atoi(rest + 4) ? atoi(rest + 4) : g_udp_port;
        if (!net_host(udp ? (rest[3] ? rest + 4 : "") : rest)) { net_close(); g_state = ST_IDLE; }
        return;
    }
    if (!_stricmp(sub, "join")) {
        if (g_state != ST_IDLE) { printf("coop: already %s (coop leave first)\n", st_name[g_state]); return; }
        int udp = rest && !_strnicmp(rest, "udp", 3);
        if (!open_net(udp ? NET_UDP : NET_STEAM)) return;
        g_state = ST_JOINING; g_host = 0; g_host_heard = GetTickCount();
        if (!net_join(udp ? (rest[3] ? rest + 4 : "") : (rest ? rest : g_pending_join))) { net_close(); g_state = ST_IDLE; }
        return;
    }
    if (!_stricmp(sub, "password")) {
        if (!rest || !*rest) { printf("coop: coop password <text> | off   (host: asked of every joiner; client: sent when joining)\n"); return; }
        snprintf(g_password, sizeof g_password, "%s", _stricmp(rest, "off") ? rest : "");
        if (g_state == ST_HOSTING) { EnterCriticalSection(&g_cs); lobby_info(); LeaveCriticalSection(&g_cs); }
        printf("coop: password %s\n", g_password[0] ? "set" : "off");
        return;
    }
    if (!_stricmp(sub, "list")) { if (open_net(NET_STEAM)) net_list(); return; }
    if (!_stricmp(sub, "invite")) { net_invite(); return; }
    if (!_stricmp(sub, "leave")) { if (g_state == ST_IDLE) printf("coop: not in a session\n"); else session_end(NULL); return; }
    if (!_stricmp(sub, "say")) {
        if (!coop_active() || !rest) { printf("coop: coop say <text> in a session\n"); return; }
        if (g_state == ST_HOSTING) { char t[256]; snprintf(t, sizeof t, "%s: %s", net_self_name(), rest); printf("coop: %s\n", t); to_all(COOP_MSG_CHAT, t, (uint32_t)strlen(t) + 1, 1, 0, net_self()); }
        else raw(g_host, net_self(), 0, COOP_MSG_CHAT, rest, (uint32_t)strlen(rest) + 1, 1);
        return;
    }
    if (!_stricmp(sub, "capcolors")) {
        if (!coop_is_host()) { printf("coop: only the host changes the settings\n"); return; }
        if (!rest || (_stricmp(rest, "on") && _stricmp(rest, "off"))) { printf("coop: coop capcolors on|off\n"); return; }
        CoopSettings s = g_set; s.cap_colors = !_stricmp(rest, "on"); coop_change_settings(&s);
        printf("coop: cap colours %s (from the next stage on)\n", g_set.cap_colors ? "on" : "off");
        return;
    }
    if (!_stricmp(sub, "mode") || !_stricmp(sub, "follow")) {
        if (!coop_is_host()) { printf("coop: only the host changes the settings\n"); return; }
        if (!_stricmp(sub, "mode")) {
            int m = -1;
            for (int i = 0; i < COOP_MODE_COUNT; i++) if (rest && !_stricmp(rest, mode_names[i])) m = i;
            if (m < 0) { printf("coop: coop mode coop|hideandseek|prophunt|tag|freeroam\n"); return; }
            CoopSettings s = g_set; s.mode = (uint8_t)m;
            if (!coop_change_settings(&s)) { printf("coop: free roam can only be chosen (or left) while nobody else is in the game\n"); return; }
        } else {
            if (!rest || (_stricmp(rest, "on") && _stricmp(rest, "off"))) { printf("coop: coop follow on|off\n"); return; }
            g_set.follow_host_world = !_stricmp(rest, "on");
        }
        if (g_state == ST_HOSTING) { EnterCriticalSection(&g_cs); send_settings(); LeaveCriticalSection(&g_cs); }
        printf("coop: %s, %s\n", coop_mode_name(g_set.mode), travel());
        return;
    }
    if (!_stricmp(sub, "round")) {
        if (!coop_is_host() || !coop_active()) { printf("coop: only the host of a running game starts rounds\n"); return; }
        if (!coop_mode_rounds(g_set.mode)) { printf("coop: %s has no rounds (coop mode hideandseek|prophunt|tag)\n", coop_mode_name(g_set.mode)); return; }
        int h = g_set.hns_hide_seconds, r = g_set.hns_round_seconds, k = g_set.hns_seekers; CoopSettings s = g_set;
        if (!rest || !_stricmp(rest, "start")) coop_round_start();
        else if (!_stricmp(rest, "stop")) coop_round_stop();
        else if (sscanf(rest, "%d %d %d", &h, &r, &k) >= 2 && h >= 0 && h <= 3600 && r >= 0 && r <= 36000) { s.hns_hide_seconds = (uint16_t)h; s.hns_round_seconds = (uint16_t)r; s.hns_seekers = (uint8_t)k; coop_change_settings(&s); }
        else if (!_stricmp(rest, "up") || !_stricmp(rest, "down")) { s.hns_count_up = !_stricmp(rest, "up"); coop_change_settings(&s); }
        else if (!_stricmp(rest, "seek") || !_stricmp(rest, "watch")) { s.hns_found = !_stricmp(rest, "watch"); coop_change_settings(&s); }
        else if (!_stricmp(rest, "gone hidden") || !_stricmp(rest, "gone found")) { s.hns_gone = !_stricmp(rest, "gone found"); coop_change_settings(&s); }
        else if (!_strnicmp(rest, "rerolls ", 8)) { int v = atoi(rest + 8); s.hns_rerolls = (uint8_t)(!_stricmp(rest + 8, "any") || v < 0 || v > 254 ? COOP_REROLLS_ANY : v); coop_change_settings(&s); }
        else if (!_strnicmp(rest, "roles ", 6)) { s.hns_roles = !_stricmp(rest + 6, "on"); coop_change_settings(&s); }
        else printf("coop: coop round start | stop | <seconds to hide> <round seconds, 0 = no limit> [seekers] | up | down | seek | watch | gone hidden|found | roles on|off | rerolls <n>|any\n");
        return;
    }
    if (!_stricmp(sub, "role")) {
        int w = !rest ? -1 : !_stricmp(rest, "any") ? COOP_WISH_ANY : !_stricmp(rest, "hide") ? COOP_WISH_HIDE : !_stricmp(rest, "seek") ? COOP_WISH_SEEK : -1;
        if (w < 0) { printf("coop: coop role any|hide|seek\n"); return; }
        if (!coop_active() || !g_set.hns_roles) { printf("coop: the host does not let the players choose their role\n"); return; }
        coop_set_wish((uint32_t)w);
        return;
    }
    if (!_stricmp(sub, "warp")) {
        int w = rest && rest[0] >= '0' && rest[0] <= '9' ? atoi(rest) : -1;
        if (!coop_is_host() || !coop_active()) { printf("coop: only the host of a running game moves everyone\n"); return; }
        if (w < 0 || w >= coop_world_count()) { for (int i = 0; i < coop_world_count(); i++) printf("coop:   coop warp %-2d  %s%s\n", i, coop_world_name(i), coop_world_open(i) ? "" : " (not reached in this save)"); return; }
        coop_warp_all(w);
        return;
    }
    printf("coop: unknown: coop %s (coop help)\n", sub);
}

/* ---- the online menu (smo_online.c) */
static void thread_start(void) {                             /* the render thread (coop_steam_early) and the main thread may both ask */
    if (InterlockedCompareExchange(&g_thread_claimed, 1, 0)) return;
    g_run = 1; g_thread = CreateThread(NULL, 0, net_thread, NULL, 0, NULL);
}
/* nvn_vk.c, on the render thread before its first Vulkan call: Steam at start (net_steam_at_start) opened now and not
 * in coop_init, so its overlay renderer is in the process before Vulkan makes the swapchain (Shift+Tab). */
void coop_steam_early(void) {
    int net_steam_overlay_env(void), net_steam_at_start(int wait_ms);
    const char *e = getenv("SMO_STEAM_EARLY");             /* 0: Steam opens in coop_init, after the swapchain (no overlay) */
    if ((e && e[0] == '0') || !net_steam_overlay_env()) return;
    g_steam_early = 1;
    thread_start();
    net_steam_at_start(3000);
}
void coop_browse_begin(void) { thread_start(); net_browse_start(); }
int coop_host_game(int kind, const char *password, int max_players, int mode, int follow) {
    if (g_state != ST_IDLE) { note("already in a session"); return 0; }
    if (!coop_mode_available(mode)) { note("%s is not playable yet", coop_mode_name(mode)); return 0; }
    snprintf(g_password, sizeof g_password, "%s", password ? password : "");
    g_set.mode = (uint8_t)mode; g_set.follow_host_world = (uint8_t)(follow != 0);
    g_set.max_players = (uint8_t)(max_players < 2 ? 2 : max_players > COOP_MAX_PLAYERS ? COOP_MAX_PLAYERS : max_players);
    g_lobby_kind = kind;
    int udp = kind == COOP_LOBBY_LAN;
    if (!open_net(udp ? NET_UDP : NET_STEAM)) { note(udp ? "no network for a LAN game" : "Steam is not available (steam_api64.dll, Steam running?): host a LAN game instead"); return 0; }
    g_state = ST_HOST_OPENING;
    char port[16]; snprintf(port, sizeof port, "%d", g_udp_port);
    if (!net_host(udp ? port : kind == COOP_LOBBY_PUBLIC ? "public" : kind == COOP_LOBBY_PRIVATE ? "private" : "friends")) { net_close(); g_state = ST_IDLE; note("the game could not be opened"); return 0; }
    return 1;
}
int coop_join_game(const CoopGame *g, const char *password) {
    if (g_state != ST_IDLE) { note("already in a session"); return 0; }
    snprintf(g_password, sizeof g_password, "%s", password ? password : "");
    int udp = g->kind == GAME_LAN;
    if (!open_net(udp ? NET_UDP : NET_STEAM)) { note("no connection possible"); return 0; }
    g_state = ST_JOINING; g_host = 0; g_host_heard = GetTickCount();
    char id[32]; snprintf(id, sizeof id, "%llu", (unsigned long long)g->lobby);
    if (!net_join(udp ? g->addr : id)) { net_close(); g_state = ST_IDLE; note("could not join"); return 0; }
    note("joining %s ...", g->host);
    return 1;
}
void coop_leave(void) { if (g_state != ST_IDLE) session_end(NULL); }
int coop_invite(void) { return net_invite(); }

/* hostrt.c report_and_exit, before ExitProcess: the network thread stopped, the others told (BYE), Steam shut down */
void coop_exit(int crashed) {
    if (!g_inited) return;
    g_crashed = crashed;
    g_run = 0;
    if (g_thread) { WaitForSingleObject(g_thread, 2000); g_thread = NULL; }
    session_end("the game closed");
    net_shutdown();
}
void coop_init(void) {
    InitializeCriticalSection(&g_cs);
    g_inited = 1;
    defaults();
    me_init();
    coop_mode_install();
    { void discord_init(void); discord_init(); }           /* discord_rpc.c: Rich Presence (runtime/discord_config.h) */
    uint64_t id = 1469598103934665603ull;                   /* the game version: its lifted function count and image start */
    id = (id ^ (uint64_t)fn_table_count) * 1099511628211ull;
    for (int i = 0; i < 0x100; i++) id = (id ^ ((const uint8_t *)(uintptr_t)GUEST_BASE)[i]) * 1099511628211ull;
    snprintf(g_version, sizeof g_version, "%d-%08x", STEAM_NET_PROTOCOL, (unsigned)(id ^ (id >> 32)));
    net_set_version_key(g_version);
    mods_init();
    {   /* Steam at start (coop_net.c, net_steam_at_start): the game shows as playing, the overlay works; SMO_STEAM_AT_START=0
         * leaves it to the co-op menu, as before. Tests on UDP (SMO_COOP ... udp) do not open it. */
        const char *st = getenv("SMO_STEAM_AT_START"), *ac = getenv("SMO_COOP");
        int net_steam_at_start(int wait_ms);
        if (!g_steam_early && !(st && st[0] == '0') && !(ac && strstr(ac, "udp"))) { thread_start(); net_steam_at_start(3000); }   /* already done by coop_steam_early when the renderer is Vulkan */
    }
    const char *auto_cmd = getenv("SMO_COOP");              /* tests: SMO_COOP="host udp 27031" / "join udp 127.0.0.1:27031" */
    if (auto_cmd && auto_cmd[0]) coop_command(auto_cmd);
}
