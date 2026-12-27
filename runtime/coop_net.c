/* coop_net.c - PC port: the transports of the multiplayer (coop.h).
 *
 * STEAM. steam_api64.dll is loaded at run time from (first found): SMO_STEAM_DLL, next to the exe (the build copies the
 * one shipped in third_party/steamworks/win64/ there), the folder above it, third_party/steamworks/win64/ or
 * deps/steamworks/redistributable_bin/win64/ of the repository. Only the SDK's flat C interface is used (steam_api_flat.h) with
 * manual callback dispatch, so nothing of it is needed at build time; the few structures are written out below.
 * The app is runtime/steam_config.h's (480, Spacewar; SMO_STEAM_APPID overrides, 0 = off), set through the
 * environment (SteamAppId) before SteamAPI_Init, so no steam_appid.txt is written anywhere.
 *   - Lobbies: created friends-only (default), public or private, with our two metadata keys; every search filters on
 *     both with "equal", and a joined lobby is checked again before anything is sent (docs/MULTIPLAYER.md).
 *   - Invites: the Steam overlay's invite dialog; a friend's "Join game" arrives as GameLobbyJoinRequested_t.
 *   - Data: ISteamNetworkingMessages to the players' Steam ids (relayed by Valve when no direct route exists); a session
 *     request is accepted only from a member of our lobby.
 * UDP. A port on this PC or the LAN (default 27031): for tests (two games on one PC) and for playing without Steam.
 *   Every datagram: sender id (8 bytes), kind (0 unreliable, 1 reliable, 2 ack), sequence (4), payload. Reliable ones are
 *   delivered in order and sent again every 100 ms until acknowledged. Clients talk only to the host.
 * Everything here runs on coop.c's network thread (net_poll); net_send may be called from any thread. */
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include <wincrypt.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "coop.h"
#include "steam_config.h"

#pragma comment(lib, "ws2_32.lib")
#pragma comment(lib, "advapi32.lib")

static int g_kind;
static void recv_none(uint64_t f, const uint8_t *d, uint32_t n) { (void)f; (void)d; (void)n; }
static void ev_none(int e, uint64_t w, const char *t) { (void)e; (void)w; if (t) printf("coop: %s\n", t); }
static NetRecv g_recv = recv_none;                         /* (Steam may run for the browser before any session) */
static NetEvent g_ev = ev_none;
static uint64_t g_self;
static char g_self_name[64] = "player";
static CRITICAL_SECTION g_lock;
static int g_lock_init;
static char g_version_key[64];

int net_kind(void) { return g_kind; }
uint64_t net_self(void) { return g_self; }
const char *net_self_name(void) { return g_self_name; }
void net_set_version_key(const char *v) { snprintf(g_version_key, sizeof g_version_key, "%s", v); }

/* ================================================================ Steam (flat API, loaded at run time) */
typedef uint64_t SteamAPICall_t;
typedef int HSteamPipe;
typedef struct { int32_t user; int32_t id; uint8_t *param; int32_t size; } CallbackMsg;
typedef struct { int32_t type; int32_t size; union { uint64_t steam_id; char reserved[128]; } u; } NetIdentity;  /* SteamNetworkingIdentity */
typedef struct NetMsg {                                    /* SteamNetworkingMessage_t */
    void *data; int32_t size; uint32_t conn; NetIdentity peer; int64_t conn_user; int64_t time_us; int64_t number;
    void (*free_data)(struct NetMsg *); void (*release)(struct NetMsg *); int32_t channel; int32_t flags; int64_t user; uint16_t lane, pad;
} NetMsg;
enum { CB_API_DONE = 703, CB_LOBBY_ENTER = 504, CB_LOBBY_DATA = 505, CB_LOBBY_CHAT_UPDATE = 506, CB_LOBBY_MATCH_LIST = 510,
       CB_LOBBY_CREATED = 513, CB_LOBBY_JOIN_REQUESTED = 333, CB_NM_SESSION_REQUEST = 1251, CB_NM_SESSION_FAILED = 1252 };
#define SEND_RELIABLE 8
#define ID_STEAM 16                                       /* k_ESteamNetworkingIdentityType_SteamID */

static struct {
    HMODULE dll;
    int (*init_flat)(char *err);                           /* ESteamAPIInitResult SteamAPI_InitFlat(SteamErrMsg *) */
    int (*init_old)(void);                                 /* bool SteamAPI_Init() (older SDKs) */
    void (*shutdown)(void);
    void (*md_init)(void);
    HSteamPipe (*pipe)(void);
    void (*md_run)(HSteamPipe);
    int (*md_next)(HSteamPipe, CallbackMsg *);
    void (*md_free)(HSteamPipe);
    int (*md_result)(HSteamPipe, SteamAPICall_t, void *, int, int, uint8_t *failed);
    void *mm, *fr, *us, *nm, *nu;
    SteamAPICall_t (*create_lobby)(void *, int type, int max);
    SteamAPICall_t (*join_lobby)(void *, uint64_t);
    void (*leave_lobby)(void *, uint64_t);
    int (*set_lobby_data)(void *, uint64_t, const char *, const char *);
    const char *(*get_lobby_data)(void *, uint64_t, const char *);
    int (*num_members)(void *, uint64_t);
    uint64_t (*member)(void *, uint64_t, int);
    uint64_t (*owner)(void *, uint64_t);
    void (*filter)(void *, const char *, const char *, int cmp);
    SteamAPICall_t (*request_list)(void *);
    uint64_t (*lobby_at)(void *, int);
    void (*invite_dialog)(void *, uint64_t);
    const char *(*persona)(void *);
    const char *(*friend_persona)(void *, uint64_t);
    uint64_t (*steam_id)(void *);
    int (*send_msg)(void *, const NetIdentity *, const void *, uint32_t, int flags, int channel);
    int (*recv_msgs)(void *, int channel, NetMsg **, int max);
    int (*accept)(void *, const NetIdentity *);
    int (*close_sess)(void *, const NetIdentity *);
    void (*msg_release)(NetMsg *);
    void (*relay_init)(void *);
    int (*friend_count)(void *, int flags);
    uint64_t (*friend_at)(void *, int, int flags);
    int (*friend_game)(void *, uint64_t, void *info);
    int (*request_data)(void *, uint64_t);
    int (*member_limit)(void *, uint64_t);
    void (*distance)(void *, int);
    HSteamPipe hpipe;
    uint64_t lobby;
    SteamAPICall_t call_create, call_join, call_list;
    int call_list_quiet;                                   /* the browser's request: into the list, nothing printed */
    int host_wanted;
} S;

static void *sym(const char *n) { return S.dll ? (void *)GetProcAddress(S.dll, n) : NULL; }
static void *sym_any(const char *const *names) { for (; *names; names++) { void *p = sym(*names); if (p) return p; } return NULL; }
static void *call0(const char *const *names) { void *(*f)(void) = (void *(*)(void))sym_any(names); return f ? f() : NULL; }

static HMODULE steam_load(void) {
    char exe[MAX_PATH], p[MAX_PATH + 96];
    const char *env = getenv("SMO_STEAM_DLL");
    if (env && env[0]) { HMODULE h = LoadLibraryA(env); if (h) return h; printf("coop: SMO_STEAM_DLL=%s could not be loaded\n", env); }
    GetModuleFileNameA(NULL, exe, sizeof exe);
    char *s = strrchr(exe, '\\'); if (s) *s = 0;
    const char *rel[] = {"\\steam_api64.dll", "\\..\\steam_api64.dll", "\\..\\..\\third_party\\steamworks\\win64\\steam_api64.dll", "\\..\\..\\deps\\steamworks\\redistributable_bin\\win64\\steam_api64.dll",
                         "\\..\\..\\..\\deps\\steamworks\\redistributable_bin\\win64\\steam_api64.dll", NULL};
    for (int i = 0; rel[i]; i++) {
        snprintf(p, sizeof p, "%s%s", exe, rel[i]);
        if (GetFileAttributesA(p) == INVALID_FILE_ATTRIBUTES) continue;
        HMODULE h = LoadLibraryExA(p, NULL, LOAD_WITH_ALTERED_SEARCH_PATH);
        if (h) { printf("coop: Steam library %s\n", p); return h; }
    }
    return NULL;
}

static int steam_open(void) {
    unsigned app = STEAM_APP_ID;
    const char *ea = getenv(STEAM_APP_ID_ENV);
    if (ea && ea[0]) app = (unsigned)strtoul(ea, NULL, 10);
    if (!app) { printf("coop: Steam is off (%s=0 or STEAM_APP_ID 0)\n", STEAM_APP_ID_ENV); return 0; }
    if (!S.dll) S.dll = steam_load();
    if (!S.dll) {
        printf("coop: steam_api64.dll not found (it is shipped in third_party/steamworks/win64/ and copied next to the exe by the build; "
               "SMO_STEAM_DLL names another). Without it: coop host udp / coop join udp <ip:port>\n");
        return 0;
    }
    char id[16]; snprintf(id, sizeof id, "%u", app);
    SetEnvironmentVariableA("SteamAppId", id);             /* the app without a steam_appid.txt */
    SetEnvironmentVariableA("SteamGameId", id);
    S.init_flat = (int (*)(char *))sym("SteamAPI_InitFlat");
    S.init_old = (int (*)(void))sym("SteamAPI_Init");
    S.shutdown = (void (*)(void))sym("SteamAPI_Shutdown");
    S.md_init = (void (*)(void))sym("SteamAPI_ManualDispatch_Init");
    S.pipe = (HSteamPipe (*)(void))sym("SteamAPI_GetHSteamPipe");
    S.md_run = (void (*)(HSteamPipe))sym("SteamAPI_ManualDispatch_RunFrame");
    S.md_next = (int (*)(HSteamPipe, CallbackMsg *))sym("SteamAPI_ManualDispatch_GetNextCallback");
    S.md_free = (void (*)(HSteamPipe))sym("SteamAPI_ManualDispatch_FreeLastCallback");
    S.md_result = (int (*)(HSteamPipe, SteamAPICall_t, void *, int, int, uint8_t *))sym("SteamAPI_ManualDispatch_GetAPICallResult");
    if ((!S.init_flat && !S.init_old) || !S.md_init || !S.pipe || !S.md_run || !S.md_next || !S.md_free || !S.md_result) {
        printf("coop: this steam_api64.dll has no flat interface with manual dispatch (too old an SDK: 1.51 or newer is needed)\n");
        return 0;
    }
    char err[1024] = "";
    /* the pads first: once the Steam API runs in this process, Steam Input hides the controllers it handles (a
     * PlayStation pad) from the device lists, and gives app 480 no virtual pad for them: the game saw no controller
     * and got no input. Opened before, SDL keeps them. */
    { void nnpad_before_steam(void); nnpad_before_steam(); }
    int ok = S.init_flat ? S.init_flat(err) == 0 : S.init_old();
    if (!ok) { printf("coop: Steam did not start%s%s (is the Steam client running and signed in?)\n", err[0] ? ": " : "", err); return 0; }
    S.md_init();
    S.hpipe = S.pipe();
    static const char *const n_mm[] = {"SteamAPI_SteamMatchmaking_v009", NULL};
    static const char *const n_fr[] = {"SteamAPI_SteamFriends_v017", "SteamAPI_SteamFriends_v018", NULL};
    static const char *const n_us[] = {"SteamAPI_SteamUser_v023", "SteamAPI_SteamUser_v022", "SteamAPI_SteamUser_v021", "SteamAPI_SteamUser_v020", NULL};
    static const char *const n_nm[] = {"SteamAPI_SteamNetworkingMessages_SteamAPI_v002", NULL};
    static const char *const n_nu[] = {"SteamAPI_SteamNetworkingUtils_SteamAPI_v004", NULL};
    S.mm = call0(n_mm); S.fr = call0(n_fr); S.us = call0(n_us); S.nm = call0(n_nm); S.nu = call0(n_nu);
#define F(field, name) *(void **)&S.field = sym(name)
    F(create_lobby, "SteamAPI_ISteamMatchmaking_CreateLobby");
    F(join_lobby, "SteamAPI_ISteamMatchmaking_JoinLobby");
    F(leave_lobby, "SteamAPI_ISteamMatchmaking_LeaveLobby");
    F(set_lobby_data, "SteamAPI_ISteamMatchmaking_SetLobbyData");
    F(get_lobby_data, "SteamAPI_ISteamMatchmaking_GetLobbyData");
    F(num_members, "SteamAPI_ISteamMatchmaking_GetNumLobbyMembers");
    F(member, "SteamAPI_ISteamMatchmaking_GetLobbyMemberByIndex");
    F(owner, "SteamAPI_ISteamMatchmaking_GetLobbyOwner");
    F(filter, "SteamAPI_ISteamMatchmaking_AddRequestLobbyListStringFilter");
    F(request_list, "SteamAPI_ISteamMatchmaking_RequestLobbyList");
    F(lobby_at, "SteamAPI_ISteamMatchmaking_GetLobbyByIndex");
    F(invite_dialog, "SteamAPI_ISteamFriends_ActivateGameOverlayInviteDialog");
    F(persona, "SteamAPI_ISteamFriends_GetPersonaName");
    F(friend_persona, "SteamAPI_ISteamFriends_GetFriendPersonaName");
    F(steam_id, "SteamAPI_ISteamUser_GetSteamID");
    F(send_msg, "SteamAPI_ISteamNetworkingMessages_SendMessageToUser");
    F(recv_msgs, "SteamAPI_ISteamNetworkingMessages_ReceiveMessagesOnChannel");
    F(accept, "SteamAPI_ISteamNetworkingMessages_AcceptSessionWithUser");
    F(close_sess, "SteamAPI_ISteamNetworkingMessages_CloseSessionWithUser");
    F(msg_release, "SteamAPI_SteamNetworkingMessage_t_Release");
    F(relay_init, "SteamAPI_ISteamNetworkingUtils_InitRelayNetworkAccess");
    F(friend_count, "SteamAPI_ISteamFriends_GetFriendCount");
    F(friend_at, "SteamAPI_ISteamFriends_GetFriendByIndex");
    F(friend_game, "SteamAPI_ISteamFriends_GetFriendGamePlayed");
    F(request_data, "SteamAPI_ISteamMatchmaking_RequestLobbyData");
    F(member_limit, "SteamAPI_ISteamMatchmaking_GetLobbyMemberLimit");
    F(distance, "SteamAPI_ISteamMatchmaking_AddRequestLobbyListDistanceFilter");
#undef F
    if (!S.mm || !S.fr || !S.us || !S.nm || !S.create_lobby || !S.join_lobby || !S.leave_lobby || !S.set_lobby_data || !S.get_lobby_data ||
        !S.num_members || !S.member || !S.owner || !S.filter || !S.request_list || !S.lobby_at || !S.persona || !S.steam_id ||
        !S.send_msg || !S.recv_msgs || !S.accept || !S.msg_release) {
        printf("coop: this steam_api64.dll lacks interfaces we need (matchmaking v009, networking messages v002): use the SDK 1.53 or newer\n");
        if (S.shutdown) S.shutdown();
        return 0;
    }
    if (S.nu && S.relay_init) S.relay_init(S.nu);          /* the relay network is ready by the time a friend joins */
    if (g_kind != NET_UDP) g_self = S.steam_id(S.us);     /* (a UDP session keeps its own id) */
    snprintf(g_self_name, sizeof g_self_name, "%s", S.persona(S.fr));
    printf("coop: Steam ready: %s (app %u)\n", g_self_name, app);
    return 1;
}

static NetIdentity ident(uint64_t id) { NetIdentity n; memset(&n, 0, sizeof n); n.type = ID_STEAM; n.size = 8; n.u.steam_id = id; return n; }

static int lobby_is_ours(uint64_t lobby) {
    const char *p = S.get_lobby_data(S.mm, lobby, STEAM_LOBBY_KEY_PROJECT), *v = S.get_lobby_data(S.mm, lobby, STEAM_LOBBY_KEY_VERSION);
    return p && v && !strcmp(p, STEAM_LOBBY_PROJECT) && !strcmp(v, g_version_key);
}
static int lobby_member(uint64_t who) {
    if (!S.lobby) return 0;
    int n = S.num_members(S.mm, S.lobby);
    for (int i = 0; i < n; i++) if (S.member(S.mm, S.lobby, i) == who) return 1;
    return 0;
}

/* ---- the server browser's list */
static CoopGame g_games[64];
static int g_ngames;
static const char *const g_mode_keys[] = {"coop", "hideandseek", "tag", "freeroam", "prophunt"};
static CoopGame *game_slot(int kind, uint64_t lobby, const char *addr) {      /* under g_lock */
    for (int i = 0; i < g_ngames; i++)
        if ((lobby && g_games[i].lobby == lobby) || (addr && addr[0] && !strcmp(g_games[i].addr, addr))) {
            if (kind < g_games[i].kind) g_games[i].kind = kind;          /* an invitation stays one */
            return &g_games[i];
        }
    if (g_ngames >= 64) return NULL;
    CoopGame *g = &g_games[g_ngames++];
    memset(g, 0, sizeof *g);
    g->kind = kind; g->lobby = lobby; if (addr) snprintf(g->addr, sizeof g->addr, "%s", addr);
    return g;
}
static void game_from_lobby(int kind, uint64_t lobby) {                       /* a Steam lobby with our keys, from its metadata */
    const char *pk = S.get_lobby_data(S.mm, lobby, STEAM_LOBBY_KEY_PROJECT);
    if (!pk || strcmp(pk, STEAM_LOBBY_PROJECT)) return;                       /* another version is listed too, dimmed: one sees why */
    EnterCriticalSection(&g_lock);
    CoopGame *g = game_slot(kind, lobby, NULL);
    if (g) {
        const char *h = S.get_lobby_data(S.mm, lobby, "smorc_host"), *m = S.get_lobby_data(S.mm, lobby, "smorc_mode"),
                   *pw = S.get_lobby_data(S.mm, lobby, "smorc_pw"), *n = S.get_lobby_data(S.mm, lobby, "smorc_n");
        snprintf(g->host, sizeof g->host, "%s", h && h[0] ? h : "?");
        g->mode = 0;
        for (int i = 0; i < COOP_MODE_COUNT; i++) if (m && !strcmp(m, g_mode_keys[i])) g->mode = i;
        g->pw = pw && pw[0] == '1';
        g->players = n && n[0] ? atoi(n) : S.num_members(S.mm, lobby);
        g->max = S.member_limit ? S.member_limit(S.mm, lobby) : COOP_MAX_PLAYERS;
        g->other = !lobby_is_ours(lobby);
        const char *gv = S.get_lobby_data(S.mm, lobby, "smorc_game"), *av = S.get_lobby_data(S.mm, lobby, "smorc_app"), *mv = S.get_lobby_data(S.mm, lobby, "smorc_mods");
        snprintf(g->game, sizeof g->game, "%s", gv ? gv : ""); snprintf(g->app, sizeof g->app, "%s", av ? av : "");
        snprintf(g->mods, sizeof g->mods, "%s", mv ? mv : "");
        if (strcmp(g->app, coop_app_version())) g->other = 1;                 /* the host refuses another Atlas Recomp too (coop.c) */
        g->seen = GetTickCount();
    }
    LeaveCriticalSection(&g_lock);
}
static void friends_games(void) {                                             /* friends in a lobby of ours: their lobbies' data is asked for */
    if (!S.friend_count || !S.friend_at || !S.friend_game || !S.request_data) return;
    unsigned app = STEAM_APP_ID; const char *ea = getenv(STEAM_APP_ID_ENV); if (ea && ea[0]) app = (unsigned)strtoul(ea, NULL, 10);
    int n = S.friend_count(S.fr, 4);                                          /* k_EFriendFlagImmediate */
    for (int i = 0; i < n; i++) {
        uint64_t f = S.friend_at(S.fr, i, 4);
        uint8_t info[32] = {0};                                               /* FriendGameInfo_t: game id 8, ip 4, port 2, query port 2, lobby 8 */
        if (!S.friend_game(S.fr, f, info)) continue;
        uint64_t game, lobby; memcpy(&game, info, 8); memcpy(&lobby, info + 16, 8);
        if ((game & 0xffffff) != app || !lobby) continue;
        S.request_data(S.mm, lobby);                                          /* LobbyDataUpdate_t follows */
    }
}

static void steam_api_done(const uint8_t *p) {
    SteamAPICall_t call; int32_t kind; uint32_t size;
    memcpy(&call, p, 8); memcpy(&kind, p + 8, 4); memcpy(&size, p + 12, 4);
    uint8_t buf[512], failed = 0;
    if (size > sizeof buf || !S.md_result(S.hpipe, call, buf, (int)size, kind, &failed) || failed) {
        if (call == S.call_create || call == S.call_join || call == S.call_list) g_ev(NET_EV_ERROR, 0, "a Steam request failed (no connection to Steam?)");
        return;
    }
    if (kind == CB_LOBBY_CREATED && call == S.call_create) {
        int32_t res; uint64_t lobby; memcpy(&res, buf, 4); memcpy(&lobby, buf + 8, 8);
        if (res != 1) { char t[96]; snprintf(t, sizeof t, "the lobby could not be created (Steam result %d)", res); g_ev(NET_EV_ERROR, 0, t); return; }
        S.lobby = lobby;
        S.set_lobby_data(S.mm, lobby, STEAM_LOBBY_KEY_PROJECT, STEAM_LOBBY_PROJECT);
        S.set_lobby_data(S.mm, lobby, STEAM_LOBBY_KEY_VERSION, g_version_key);
        S.set_lobby_data(S.mm, lobby, "smorc_host", g_self_name);
        g_ev(NET_EV_HOSTING, lobby, NULL);
    } else if (kind == CB_LOBBY_MATCH_LIST && call == S.call_list) {
        uint32_t n; memcpy(&n, buf, 4);
        if (S.call_list_quiet) { for (uint32_t i = 0; i < n && i < 50; i++) game_from_lobby(GAME_PUBLIC, S.lobby_at(S.mm, (int)i)); return; }
        printf("coop: %u open lobb%s of this game version\n", n, n == 1 ? "y" : "ies");
        for (uint32_t i = 0; i < n && i < 50; i++) {
            uint64_t l = S.lobby_at(S.mm, (int)i);
            if (!lobby_is_ours(l)) continue;
            game_from_lobby(GAME_PUBLIC, l);
            const char *h = S.get_lobby_data(S.mm, l, "smorc_host"), *m = S.get_lobby_data(S.mm, l, "smorc_mode");
            printf("coop:   %llu  host %s, mode %s, %d player(s)  -> coop join %llu\n", (unsigned long long)l, h && h[0] ? h : "?", m && m[0] ? m : "?",
                   S.num_members(S.mm, l), (unsigned long long)l);
        }
    }
}

static void steam_callback(CallbackMsg *m) {
    const uint8_t *p = m->param;
    switch (m->id) {
    case CB_API_DONE: steam_api_done(p); break;
    case CB_LOBBY_ENTER: {
        uint64_t lobby; uint32_t resp; memcpy(&lobby, p, 8); memcpy(&resp, p + 16, 4);
        if (S.host_wanted) break;                          /* our own lobby: LobbyCreated_t did it */
        if (resp != 1) { char t[96]; snprintf(t, sizeof t, "could not enter the lobby (Steam response %u: full, closed or gone)", resp); g_ev(NET_EV_ERROR, 0, t); break; }
        if (!lobby_is_ours(lobby)) { S.leave_lobby(S.mm, lobby); g_ev(NET_EV_ERROR, 0, "that lobby is not one of this game version (or not of this project): left again"); break; }
        S.lobby = lobby;
        g_ev(NET_EV_JOINED, S.owner(S.mm, lobby), NULL);
        break;
    }
    case CB_LOBBY_CHAT_UPDATE: {
        uint64_t lobby, who; uint32_t state; memcpy(&lobby, p, 8); memcpy(&who, p + 8, 8); memcpy(&state, p + 24, 4);
        if (lobby == S.lobby && (state & (2 | 4 | 8 | 16))) g_ev(NET_EV_PEER_GONE, who, NULL);     /* left, disconnected, kicked, banned */
        break;
    }
    case CB_LOBBY_JOIN_REQUESTED: {                         /* "Join game" on a friend in Steam, or an accepted invite */
        uint64_t lobby; memcpy(&lobby, p, 8);
        char t[32]; snprintf(t, sizeof t, "%llu", (unsigned long long)lobby);
        g_ev(NET_EV_JOIN_REQUEST, lobby, t);
        break;
    }
    case CB_NM_SESSION_REQUEST: {
        NetIdentity who; memcpy(&who, p, sizeof who);
        if (who.type == ID_STEAM && lobby_member(who.u.steam_id)) S.accept(S.nm, &who);
        else printf("coop: a connection from %llu refused: not in our lobby\n", (unsigned long long)who.u.steam_id);
        break;
    }
    case CB_NM_SESSION_FAILED: {                           /* SteamNetworkingMessagesSessionFailed_t: SteamNetConnectionInfo_t, the remote identity first */
        NetIdentity who; memcpy(&who, p, sizeof who);
        /* the reliable messages still on the way in that session are lost: coop_save.c sends the save again */
        g_ev(NET_EV_INFO, who.type == ID_STEAM ? who.u.steam_id : 0, "a connection to a player failed (Steam relay); it is tried again");
        break; }
    case 503: {                                            /* LobbyInvite_t: a friend invited us */
        uint64_t who, lobby; memcpy(&who, p, 8); memcpy(&lobby, p + 8, 8);
        EnterCriticalSection(&g_lock);
        CoopGame *g = game_slot(GAME_INVITE, lobby, NULL);
        if (g) { g->kind = GAME_INVITE; g->seen = GetTickCount(); if (!g->host[0] && S.friend_persona) snprintf(g->host, sizeof g->host, "%s", S.friend_persona(S.fr, who)); }
        LeaveCriticalSection(&g_lock);
        if (S.request_data) S.request_data(S.mm, lobby);
        { char t[96]; snprintf(t, sizeof t, "%s invited you (online menu: F4 on the title screen)", S.friend_persona ? S.friend_persona(S.fr, who) : "a friend"); g_ev(NET_EV_INFO, 0, t); }
        break;
    }
    case CB_LOBBY_DATA: {                                  /* LobbyDataUpdate_t: the data of a friend's / an invitation's lobby */
        uint64_t lobby, member; memcpy(&lobby, p, 8); memcpy(&member, p + 8, 8);
        if (lobby == member && lobby != S.lobby) {
            int kind = GAME_FRIEND;
            EnterCriticalSection(&g_lock);
            for (int i = 0; i < g_ngames; i++) if (g_games[i].lobby == lobby && g_games[i].kind == GAME_INVITE) kind = GAME_INVITE;
            LeaveCriticalSection(&g_lock);
            game_from_lobby(kind, lobby);
        }
        break;
    }
    }
}

static void steam_poll(void) {
    S.md_run(S.hpipe);
    CallbackMsg m;
    while (S.md_next(S.hpipe, &m)) { steam_callback(&m); S.md_free(S.hpipe); }
    NetMsg *msgs[32];
    for (;;) {
        int n = S.recv_msgs(S.nm, 0, msgs, 32);
        if (n <= 0) break;
        for (int i = 0; i < n; i++) {
            uint64_t from = msgs[i]->peer.type == ID_STEAM ? msgs[i]->peer.u.steam_id : 0;
            if (from && lobby_member(from)) g_recv(from, (const uint8_t *)msgs[i]->data, (uint32_t)msgs[i]->size);
            S.msg_release(msgs[i]);
        }
    }
}

/* ================================================================ UDP */
#define UDP_PORT 27031
#define UDP_MAX 60000
typedef struct UPend { struct UPend *next; uint32_t seq; uint32_t size; DWORD sent; uint8_t *pkt; } UPend;
typedef struct UBuf { struct UBuf *next; uint32_t seq; uint32_t size; uint8_t *data; } UBuf;
typedef struct {
    uint64_t id; struct sockaddr_in addr; int used;
    uint32_t send_seq, recv_seq;
    UPend *pend; UBuf *early;
    DWORD last_heard;
} UPeer;
static struct { SOCKET s; int hosting; UPeer peer[COOP_MAX_PLAYERS]; uint8_t buf[UDP_MAX + 64]; } U = {INVALID_SOCKET};

static UPeer *u_peer(uint64_t id, const struct sockaddr_in *a, int make) {
    for (int i = 0; i < COOP_MAX_PLAYERS; i++) if (U.peer[i].used && U.peer[i].id == id) return &U.peer[i];
    if (!make) return NULL;
    for (int i = 0; i < COOP_MAX_PLAYERS; i++) if (!U.peer[i].used) {
        memset(&U.peer[i], 0, sizeof U.peer[i]);
        U.peer[i].used = 1; U.peer[i].id = id; U.peer[i].addr = *a; U.peer[i].last_heard = GetTickCount();
        return &U.peer[i];
    }
    return NULL;
}
static void u_drop(UPeer *p) {
    while (p->pend) { UPend *n = p->pend->next; free(p->pend->pkt); free(p->pend); p->pend = n; }
    while (p->early) { UBuf *n = p->early->next; free(p->early->data); free(p->early); p->early = n; }
    p->used = 0;
}
static void u_raw(UPeer *p, int kind, uint32_t seq, const void *data, uint32_t size) {
    uint8_t h[13]; memcpy(h, &g_self, 8); h[8] = (uint8_t)kind; memcpy(h + 9, &seq, 4);
    WSABUF b[2] = {{13, (char *)h}, {size, (char *)data}};
    DWORD sent;
    WSASendTo(U.s, b, size ? 2 : 1, &sent, 0, (const struct sockaddr *)&p->addr, sizeof p->addr, NULL, NULL);
}
static int udp_open(void) {
    WSADATA w;
    if (WSAStartup(MAKEWORD(2, 2), &w)) { printf("coop: no sockets (WSAStartup)\n"); return 0; }
    HCRYPTPROV cp;
    if (CryptAcquireContextA(&cp, NULL, NULL, PROV_RSA_FULL, CRYPT_VERIFYCONTEXT)) { CryptGenRandom(cp, 8, (BYTE *)&g_self); CryptReleaseContext(cp, 0); }
    if (!g_self) g_self = ((uint64_t)GetTickCount() << 32) ^ GetCurrentProcessId();
    g_self |= 1ull << 63;                                   /* never a Steam id */
    DWORD n = sizeof g_self_name;
    if (S.hpipe && S.persona) snprintf(g_self_name, sizeof g_self_name, "%s", S.persona(S.fr));   /* the Steam name where Steam runs */
    else if (!GetUserNameA(g_self_name, &n)) snprintf(g_self_name, sizeof g_self_name, "player");
    return 1;
}
static int udp_bind(int port) {
    U.s = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (U.s == INVALID_SOCKET) return 0;
    struct sockaddr_in a = {0};
    a.sin_family = AF_INET; a.sin_addr.s_addr = htonl(INADDR_ANY); a.sin_port = htons((u_short)port);
    if (bind(U.s, (struct sockaddr *)&a, sizeof a)) { printf("coop: UDP port %d is taken\n", port); closesocket(U.s); U.s = INVALID_SOCKET; return 0; }
    u_long nb = 1; ioctlsocket(U.s, FIONBIO, &nb);
    int big = 1 << 20; setsockopt(U.s, SOL_SOCKET, SO_RCVBUF, (char *)&big, sizeof big); setsockopt(U.s, SOL_SOCKET, SO_SNDBUF, (char *)&big, sizeof big);
    { DWORD no = 0, got = 0; WSAIoctl(U.s, _WSAIOW(IOC_VENDOR, 12), &no, sizeof no, NULL, 0, &got, NULL, NULL); }   /* SIO_UDP_CONNRESET off: a closed peer is no error */
    return 1;
}
static void udp_deliver(UPeer *p, const uint8_t *data, uint32_t size) { g_recv(p->id, data, size); }
static void udp_poll(void) {
    if (U.s == INVALID_SOCKET) return;
    for (;;) {
        struct sockaddr_in from; int fl = sizeof from;
        int n = recvfrom(U.s, (char *)U.buf, sizeof U.buf, 0, (struct sockaddr *)&from, &fl);
        if (n < 13) break;
        uint64_t id; uint32_t seq; memcpy(&id, U.buf, 8); memcpy(&seq, U.buf + 9, 4);
        int kind = U.buf[8];
        if (id == g_self) continue;
        UPeer *p = u_peer(id, &from, 0);
        if (!p) {
            if (U.hosting) p = u_peer(id, &from, 1);
            else {                                          /* a client: the host's first answer names its id */
                for (int i = 0; i < COOP_MAX_PLAYERS; i++)
                    if (U.peer[i].used && U.peer[i].id == 0 && U.peer[i].addr.sin_addr.s_addr == from.sin_addr.s_addr && U.peer[i].addr.sin_port == from.sin_port) { U.peer[i].id = id; p = &U.peer[i]; }
            }
            if (!p) continue;
            if (U.hosting) printf("coop: UDP: %s:%d is talking to us\n", inet_ntoa(from.sin_addr), ntohs(from.sin_port));
        }
        p->last_heard = GetTickCount();
        const uint8_t *data = U.buf + 13; uint32_t size = (uint32_t)n - 13;
        if (kind == 0) udp_deliver(p, data, size);
        else if (kind == 2) {                               /* ack */
            for (UPend **q = &p->pend; *q; q = &(*q)->next) if ((*q)->seq == seq) { UPend *d = *q; *q = d->next; free(d->pkt); free(d); break; }
        } else if (kind == 1) {
            u_raw(p, 2, seq, NULL, 0);
            if ((int32_t)(seq - p->recv_seq) < 0) continue;  /* a repeat */
            if (seq != p->recv_seq) {                        /* early: kept until the ones before it are here */
                int have = 0;
                for (UBuf *b = p->early; b; b = b->next) if (b->seq == seq) have = 1;
                if (!have) { UBuf *b = malloc(sizeof *b); b->seq = seq; b->size = size; b->data = malloc(size ? size : 1); memcpy(b->data, data, size); b->next = p->early; p->early = b; }
                continue;
            }
            udp_deliver(p, data, size); p->recv_seq++;
            for (int again = 1; again;) {
                again = 0;
                for (UBuf **q = &p->early; *q; q = &(*q)->next) if ((*q)->seq == p->recv_seq) {
                    UBuf *b = *q; *q = b->next; udp_deliver(p, b->data, b->size); free(b->data); free(b); p->recv_seq++; again = 1; break;
                }
            }
        }
    }
    DWORD now = GetTickCount();
    EnterCriticalSection(&g_lock);
    for (int i = 0; i < COOP_MAX_PLAYERS; i++) {
        UPeer *p = &U.peer[i];
        if (!p->used) continue;
        for (UPend *q = p->pend; q; q = q->next) if (now - q->sent >= 100) { u_raw(p, 1, q->seq, q->pkt, q->size); q->sent = now; }
        if (p->id && now - p->last_heard > 15000) {
            uint64_t id = p->id;
            u_drop(p);
            LeaveCriticalSection(&g_lock);
            g_ev(NET_EV_PEER_GONE, id, NULL);
            EnterCriticalSection(&g_lock);
        }
    }
    LeaveCriticalSection(&g_lock);
}
static int udp_send(uint64_t to, const void *data, uint32_t size, int reliable) {
    if (size > UDP_MAX) return 0;
    UPeer *p = NULL;
    if (!U.hosting) p = U.peer[0].used ? &U.peer[0] : NULL;   /* a client talks to the host only */
    else for (int i = 0; i < COOP_MAX_PLAYERS; i++) if (U.peer[i].used && U.peer[i].id == to) { p = &U.peer[i]; break; }
    if (!p) return 0;
    if (!reliable) { u_raw(p, 0, 0, data, size); return 1; }
    UPend *q = malloc(sizeof *q);
    q->seq = p->send_seq++; q->size = size; q->pkt = malloc(size ? size : 1); memcpy(q->pkt, data, size); q->sent = GetTickCount(); q->next = NULL;
    UPend **t = &p->pend; while (*t) t = &(*t)->next; *t = q;
    u_raw(p, 1, q->seq, q->pkt, q->size);
    return 1;
}

/* ================================================================ the interface */
static void lock_init(void) { if (!g_lock_init) { InitializeCriticalSection(&g_lock); g_lock_init = 1; } }

/* ---- Steam started on the network thread, the one that polls it: Steam ties its callback pipe to the thread that
 * opened it, and polled from another one every call asserts (millions of "pipes.cpp: bExpectedThisThread" lines, the
 * game slowed down). Other threads ask for it; the network thread opens it on its next round. */
static volatile LONG g_steam_want, g_steam_failed;
static DWORD g_net_tid;
static void steam_open_here(void) {                         /* net_poll, on the network thread */
    if (S.hpipe || g_steam_failed || !g_steam_want) return;
    if (!steam_open()) InterlockedExchange(&g_steam_failed, 1);
    InterlockedExchange(&g_steam_want, 0);
}
static int steam_start(int wait_ms) {                       /* 1: Steam is open (now or after waiting up to wait_ms) */
    if (S.hpipe) return 1;
    if (g_steam_failed) return 0;
    if (g_net_tid == GetCurrentThreadId()) { InterlockedExchange(&g_steam_want, 1); steam_open_here(); return S.hpipe != 0; }
    InterlockedExchange(&g_steam_want, 1);
    for (int t = 0; t < wait_ms && !S.hpipe && !g_steam_failed; t += 10) Sleep(10);
    return S.hpipe != 0;
}

/* ---- Steam for the browser, without a session (asked for here, open a moment later: the browser asks again) */
int net_steam_ready(void) {
    lock_init();
    return steam_start(0);
}

/* ---- Steam at the game's start (coop.c), so that Steam shows the game and its overlay (Shift+Tab) works. The overlay
 * draws through Steam's Vulkan layer, which the loader enables only with ENABLE_VK_LAYER_VALVE_steam_overlay_1=1 (Steam
 * sets it for games it starts itself), so that is set here, before the renderer makes its Vulkan instance. Only when the
 * Steam client runs (its ActiveProcess pid): otherwise nothing is tried, and the co-op menu can still open Steam later.
 * The network thread must already poll (steam_start opens it there). Returns 1 if Steam is open. */
static int steam_client_running(void) {
    HKEY k;
    DWORD pid = 0, sz = sizeof pid;
    if (RegOpenKeyExA(HKEY_CURRENT_USER, "Software\\Valve\\Steam\\ActiveProcess", 0, KEY_READ, &k) == ERROR_SUCCESS) {
        RegQueryValueExA(k, "pid", NULL, NULL, (BYTE *)&pid, &sz);
        RegCloseKey(k);
    }
    HANDLE p = pid ? OpenProcess(SYNCHRONIZE, FALSE, pid) : NULL;
    if (p) CloseHandle(p);
    return p != NULL;
}
static int steam_wanted_at_start(void) {
    const char *st = getenv("SMO_STEAM_AT_START"), *ac = getenv("SMO_COOP"), *ea = getenv(STEAM_APP_ID_ENV);
    if ((st && st[0] == '0') || (ac && strstr(ac, "udp"))) return 0;   /* tests on UDP do not open Steam */
    if (ea && ea[0] == '0' && !ea[1]) return 0;
    return STEAM_APP_ID != 0;
}
/* coop_steam_early, before the Vulkan loader is loaded (the renderer starts before coop_init): the overlay's layer.
 * Steam's overlay renderer (gameoverlayrenderer64.dll, loaded by SteamAPI_Init) must be in the process before the
 * Vulkan instance, device and swapchain are made, or the layer has nothing to draw with and Shift+Tab does nothing. */
int net_steam_overlay_env(void) {                         /* 1: Steam is wanted at start and its client runs */
    if (!steam_wanted_at_start() || !steam_client_running()) return 0;
    const char *ov = getenv("SMO_STEAM_OVERLAY");
    if (!(ov && ov[0] == '0')) SetEnvironmentVariableA("ENABLE_VK_LAYER_VALVE_steam_overlay_1", "1");
    /* SteamAPI_Init also switches on Steam's pipeline recorder (VK_LAYER_VALVE_steam_fossilize): with Steam open before
     * the renderer it would record every pipeline the game makes (10 fps). The renderer has its own pipeline cache, so it
     * stays off; SMO_STEAM_FOSSILIZE=1 lets Steam have it. */
    const char *fz = getenv("SMO_STEAM_FOSSILIZE");
    if (!(fz && fz[0] == '1')) SetEnvironmentVariableA("DISABLE_VK_LAYER_VALVE_steam_fossilize_1", "1");
    return 1;
}
int net_steam_at_start(int wait_ms) {
    lock_init();
    if (!steam_wanted_at_start()) return 0;
    if (!steam_client_running()) { printf("coop: the Steam client is not running: Steam opens when the co-op menu asks for it%c", 10); return 0; }
    const char *ov = getenv("SMO_STEAM_OVERLAY");
    int ok = steam_start(wait_ms);
    printf("coop: Steam at start: %s%s%c", ok ? "open" : "did not open", ok && !(ov && ov[0] == '0') ? ", overlay on (Shift+Tab; SMO_STEAM_OVERLAY=0: off)" : "", 10);
    return ok;
}

/* ---- LAN games: a host's beacon to the broadcast address, once a second; the browser listens */
#define LAN_PORT 27030
static SOCKET g_lan_rx = INVALID_SOCKET, g_lan_tx = INVALID_SOCKET;
#pragma pack(push, 1)
typedef struct { char magic[8]; char version[64]; char host[48]; uint8_t mode, players, max, pw; uint16_t port;
                 char game[16], app[16], mods[200]; } LanBeacon;   /* SMOCLAN2; SMOCLAN1 (older) ends after port */
#define LAN_BEACON_V1 (8 + 64 + 48 + 4 + 2)
#pragma pack(pop)
void net_lan_beacon(const char *host, int mode, int players, int max, int pw, int port) {
    lock_init();
    if (g_lan_tx == INVALID_SOCKET) {
        WSADATA w; WSAStartup(MAKEWORD(2, 2), &w);
        g_lan_tx = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
        BOOL on = TRUE; setsockopt(g_lan_tx, SOL_SOCKET, SO_BROADCAST, (char *)&on, sizeof on);
    }
    LanBeacon b; memset(&b, 0, sizeof b);
    memcpy(b.magic, "SMOCLAN2", 8);
    snprintf(b.version, sizeof b.version, "%s", g_version_key);
    snprintf(b.game, sizeof b.game, "%s", coop_game_version()); snprintf(b.app, sizeof b.app, "%s", coop_app_version());
    snprintf(b.mods, sizeof b.mods, "%s", coop_mods_text());
    snprintf(b.host, sizeof b.host, "%s", host);
    b.mode = (uint8_t)mode; b.players = (uint8_t)players; b.max = (uint8_t)max; b.pw = (uint8_t)pw; b.port = (uint16_t)port;
    struct sockaddr_in a = {0}; a.sin_family = AF_INET; a.sin_port = htons(LAN_PORT);
    a.sin_addr.s_addr = htonl(INADDR_BROADCAST); sendto(g_lan_tx, (char *)&b, sizeof b, 0, (struct sockaddr *)&a, sizeof a);
    a.sin_addr.s_addr = htonl(INADDR_LOOPBACK); sendto(g_lan_tx, (char *)&b, sizeof b, 0, (struct sockaddr *)&a, sizeof a);   /* a second game on this PC */
}
static void lan_listen(void) {
    if (g_lan_rx != INVALID_SOCKET) return;
    WSADATA w; WSAStartup(MAKEWORD(2, 2), &w);
    g_lan_rx = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    BOOL on = TRUE; setsockopt(g_lan_rx, SOL_SOCKET, SO_REUSEADDR, (char *)&on, sizeof on);
    struct sockaddr_in a = {0}; a.sin_family = AF_INET; a.sin_port = htons(LAN_PORT); a.sin_addr.s_addr = htonl(INADDR_ANY);
    if (bind(g_lan_rx, (struct sockaddr *)&a, sizeof a)) { closesocket(g_lan_rx); g_lan_rx = INVALID_SOCKET; printf("coop: LAN games cannot be listened for (port %d taken)\n", LAN_PORT); return; }
    u_long nb = 1; ioctlsocket(g_lan_rx, FIONBIO, &nb);
}
void net_browse_start(void) {
    lock_init();
    EnterCriticalSection(&g_lock);
    DWORD now = GetTickCount();                             /* a refresh keeps what was heard of lately: the list does not blink empty */
    for (int i = 0; i < g_ngames; i++)
        if ((g_games[i].kind == GAME_PUBLIC || g_games[i].kind == GAME_FRIEND) && now - g_games[i].seen > 10000) { g_games[i] = g_games[--g_ngames]; i--; }
    LeaveCriticalSection(&g_lock);
    lan_listen();
    if (!net_steam_ready()) return;
    if (S.distance) S.distance(S.mm, 3);                   /* k_ELobbyDistanceFilterWorldwide */
    S.filter(S.mm, STEAM_LOBBY_KEY_PROJECT, STEAM_LOBBY_PROJECT, 0);   /* every version: another one is shown dimmed */
    S.call_list_quiet = 1;
    S.call_list = S.request_list(S.mm);
    friends_games();
}
void net_browse_poll(void) {
    if (g_lan_rx == INVALID_SOCKET) return;
    for (;;) {
        LanBeacon b; struct sockaddr_in from; int fl = sizeof from;
        memset(&b, 0, sizeof b);
        int n = recvfrom(g_lan_rx, (char *)&b, sizeof b, 0, (struct sockaddr *)&from, &fl);
        if (n < 0) { if (WSAGetLastError() == WSAEMSGSIZE) continue; break; }
        if (n < LAN_BEACON_V1) continue;
        int v2 = n >= (int)sizeof b && !memcmp(b.magic, "SMOCLAN2", 8);
        if (!v2 && memcmp(b.magic, "SMOCLAN1", 8)) continue;
        if (!v2) memset(b.game, 0, sizeof b.game + sizeof b.app + sizeof b.mods);
        b.version[63] = 0; b.host[47] = 0; b.game[15] = b.app[15] = 0; b.mods[sizeof b.mods - 1] = 0;
        int other = strcmp(b.version, g_version_key) != 0 || strcmp(b.app, coop_app_version()) != 0;   /* what the host refuses (coop.c) */
        char addr[48]; snprintf(addr, sizeof addr, "%s:%u", inet_ntoa(from.sin_addr), (unsigned)b.port);
        if (from.sin_addr.s_addr == htonl(INADDR_LOOPBACK)) {
            int dup = 0;                                   /* the loopback copy of a beacon also heard by broadcast */
            EnterCriticalSection(&g_lock);
            for (int i = 0; i < g_ngames; i++) if (g_games[i].kind == GAME_LAN && strstr(g_games[i].addr, addr + strlen("127.0.0.1")) && !strcmp(g_games[i].host, b.host) && strncmp(g_games[i].addr, "127.", 4)) dup = 1;
            LeaveCriticalSection(&g_lock);
            if (dup) continue;
        }
        EnterCriticalSection(&g_lock);
        CoopGame *g = game_slot(GAME_LAN, 0, addr);
        if (g) { snprintf(g->host, sizeof g->host, "%s", b.host); g->mode = b.mode; g->players = b.players; g->max = b.max; g->pw = b.pw; g->seen = GetTickCount();
                 g->other = other; snprintf(g->game, sizeof g->game, "%s", b.game); snprintf(g->app, sizeof g->app, "%s", b.app); snprintf(g->mods, sizeof g->mods, "%s", b.mods); }
        LeaveCriticalSection(&g_lock);
    }
    DWORD now = GetTickCount();
    EnterCriticalSection(&g_lock);
    for (int i = 0; i < g_ngames; i++) if (g_games[i].kind == GAME_LAN && now - g_games[i].seen > 5000) { g_games[i] = g_games[--g_ngames]; i--; }   /* a LAN host that stopped */
    LeaveCriticalSection(&g_lock);
}
int net_browse(CoopGame *out, int max) {
    lock_init();
    int n = 0;
    EnterCriticalSection(&g_lock);
    for (int k = GAME_INVITE; k <= GAME_LAN; k++)
        for (int i = 0; i < g_ngames && n < max; i++) if (g_games[i].kind == k && g_games[i].host[0]) out[n++] = g_games[i];
    LeaveCriticalSection(&g_lock);
    return n;
}

int net_open(int kind, NetRecv recv, NetEvent ev) {
    lock_init();
    if (g_kind == kind) return 1;
    if (g_kind) net_close();
    g_recv = recv; g_ev = ev;
    int ok = kind == NET_STEAM ? (steam_start(5000) ? (g_self = S.steam_id(S.us), 1) : 0) : kind == NET_UDP ? udp_open() : 0;
    if (ok) g_kind = kind;
    return ok;
}
void net_close(void) {
    if (g_kind == NET_STEAM && S.lobby) { S.leave_lobby(S.mm, S.lobby); S.lobby = 0; }
    if (g_kind == NET_UDP && U.s != INVALID_SOCKET) {
        EnterCriticalSection(&g_lock);
        for (int i = 0; i < COOP_MAX_PLAYERS; i++) if (U.peer[i].used) u_drop(&U.peer[i]);
        closesocket(U.s); U.s = INVALID_SOCKET; U.hosting = 0;
        LeaveCriticalSection(&g_lock);
    }
    S.host_wanted = 0;
    g_kind = NET_NONE;                                      /* Steam itself stays initialised until the process ends */
}
const char *net_peer_name(uint64_t id) { return g_kind == NET_STEAM && S.friend_persona ? S.friend_persona(S.fr, id) : ""; }
uint64_t net_lobby(void) { return g_kind == NET_STEAM ? S.lobby : 0; }
void net_set_lobby_data(const char *key, const char *value) { if (g_kind == NET_STEAM && S.lobby && S.host_wanted) S.set_lobby_data(S.mm, S.lobby, key, value); }

int net_host(const char *how) {
    if (g_kind == NET_STEAM) {
        int type = !how || !how[0] || !_stricmp(how, "friends") ? 1 : !_stricmp(how, "public") ? 2 : !_stricmp(how, "private") ? 0 : -1;
        if (type < 0) { printf("coop: coop host friends|public|private\n"); return 0; }
        S.host_wanted = 1;
        S.call_create = S.create_lobby(S.mm, type, COOP_MAX_PLAYERS);
        printf("coop: creating a %s lobby ...\n", type == 1 ? "friends-only" : type == 2 ? "public" : "private");
        return 1;
    }
    if (g_kind == NET_UDP) {
        int port = how && how[0] ? atoi(how) : UDP_PORT;
        if (!udp_bind(port)) return 0;
        U.hosting = 1;
        g_ev(NET_EV_HOSTING, (uint64_t)port, NULL);
        return 1;
    }
    return 0;
}
int net_join(const char *where) {
    if (g_kind == NET_STEAM) {
        uint64_t l = where ? _strtoui64(where, NULL, 10) : 0;
        if (!l) { printf("coop: coop join <lobby number> (coop list shows them; a Steam invite joins by itself)\n"); return 0; }
        S.host_wanted = 0;
        S.call_join = S.join_lobby(S.mm, l);
        printf("coop: joining lobby %llu ...\n", (unsigned long long)l);
        return 1;
    }
    if (g_kind == NET_UDP) {
        char host[128]; int port = UDP_PORT;
        snprintf(host, sizeof host, "%s", where && where[0] ? where : "127.0.0.1");
        char *c = strrchr(host, ':'); if (c) { *c = 0; port = atoi(c + 1); }
        struct addrinfo hints = {0}, *res = NULL;
        hints.ai_family = AF_INET; hints.ai_socktype = SOCK_DGRAM;
        if (getaddrinfo(host, NULL, &hints, &res) || !res) { printf("coop: %s: no such address\n", host); return 0; }
        struct sockaddr_in a = *(struct sockaddr_in *)res->ai_addr; freeaddrinfo(res);
        a.sin_port = htons((u_short)port);
        if (!udp_bind(0)) return 0;
        UPeer *p = u_peer(0, &a, 1);                        /* the host: its id comes with its first answer */
        if (!p) return 0;
        g_ev(NET_EV_JOINED, 0, NULL);
        return 1;
    }
    return 0;
}
int net_list(void) {
    if (g_kind != NET_STEAM) { printf("coop: coop list needs Steam\n"); return 0; }
    S.filter(S.mm, STEAM_LOBBY_KEY_PROJECT, STEAM_LOBBY_PROJECT, 0);   /* k_ELobbyComparisonEqual */
    S.filter(S.mm, STEAM_LOBBY_KEY_VERSION, g_version_key, 0);
    S.call_list = S.request_list(S.mm);
    return 1;
}
int net_invite(void) {
    if (g_kind != NET_STEAM || !S.lobby || !S.invite_dialog) { printf("coop: inviting needs a Steam lobby (coop host)\n"); return 0; }
    S.invite_dialog(S.fr, S.lobby);
    printf("coop: the Steam overlay's invite dialog is open (Shift+Tab if it does not show)\n");
    return 1;
}
int net_send(uint64_t to, const void *data, uint32_t size, int reliable) {
    if (g_kind == NET_STEAM) { NetIdentity n = ident(to); return S.send_msg(S.nm, &n, data, size, reliable ? SEND_RELIABLE : 0, 0) == 1; }
    if (g_kind == NET_UDP) { EnterCriticalSection(&g_lock); int r = udp_send(to, data, size, reliable); LeaveCriticalSection(&g_lock); return r; }
    return 0;
}
void net_poll(void) {
    lock_init();                                            /* the thread may start before coop_init (coop_steam_early) */
    g_net_tid = GetCurrentThreadId();
    steam_open_here();
    if (S.hpipe) steam_poll();                              /* also without a Steam session: the browser's answers */
    if (g_kind == NET_UDP) udp_poll();
    net_browse_poll();
}
uint64_t net_udp_host_peer(void) { return !U.hosting && U.peer[0].used ? U.peer[0].id : 0; }

/* coop.c coop_exit: Steam shut down before the process ends (its DLL would otherwise wait at unload for a lock that a
 * thread ended by ExitProcess still holds: the game never closed) */
void net_shutdown(void) {
    if (!S.hpipe) return;
    net_close();
    if (S.shutdown) S.shutdown();
    S.hpipe = 0;
}
