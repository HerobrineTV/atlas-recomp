/* Discord Rich Presence without Discord's SDK: the desktop client's local IPC (named pipe \\.\pipe\discord-ipc-0..9).
 * Each message is a frame: int32 opcode, int32 length, then that many bytes of JSON. Opcode 0 is the handshake
 * ({"v":1,"client_id":...}), opcode 1 a command: here only SET_ACTIVITY. Nothing goes over the network from this
 * program: the Discord client on the same PC shows it to the player's friends.
 *
 * What it shows: "Playing solo" or "Playing co-op" / "Hosting co-op" with the players (party size), the kingdom the
 * player is in (from the game, coop_player.c calls discord_set_place every two seconds while Mario moves) or "In the
 * menus", and the time since the game started. The application (its name, its image) is runtime/discord_config.h's.
 * Without a Discord client nothing happens; it is looked for again every 20 s. SMO_DISCORD_DEBUG=1 logs what is sent. */
#include <windows.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include "coop.h"
#include "discord_config.h"

static CRITICAL_SECTION g_lock;
static int g_world = -1, g_dirty = 1, g_debug;
static char g_id[32];
static HANDLE g_pipe = INVALID_HANDLE_VALUE;
static long long g_start;

static const char *const k_kingdoms[] = {   /* GameDataFunction::getCurrentWorldId: the world list's order */
    "Cap Kingdom", "Cascade Kingdom", "Sand Kingdom", "Lake Kingdom", "Wooded Kingdom", "Cloud Kingdom", "Lost Kingdom",
    "Metro Kingdom", "Snow Kingdom", "Seaside Kingdom", "Luncheon Kingdom", "Ruined Kingdom", "Bowser's Kingdom",
    "Moon Kingdom", "Mushroom Kingdom", "Dark Side", "Darker Side",
};

void discord_set_place(int world, const char *stage) {
    (void)stage;
    if (!g_id[0]) return;
    EnterCriticalSection(&g_lock);
    if (world != g_world) { g_world = world; g_dirty = 1; }
    LeaveCriticalSection(&g_lock);
}

static int frame_write(int op, const char *json) {
    uint32_t len = (uint32_t)strlen(json);
    char *b = malloc(8 + len);
    if (!b) return 0;
    memcpy(b, &op, 4); memcpy(b + 4, &len, 4); memcpy(b + 8, json, len);
    DWORD w = 0;
    BOOL ok = WriteFile(g_pipe, b, 8 + len, &w, NULL) && w == 8 + len;
    free(b);
    return ok;
}
static void drain(void) {                       /* Discord answers every frame: read what is there, so the pipe never fills */
    DWORD avail = 0;
    while (g_pipe != INVALID_HANDLE_VALUE && PeekNamedPipe(g_pipe, NULL, 0, NULL, &avail, NULL) && avail) {
        char buf[4096]; DWORD r = 0;
        if (!ReadFile(g_pipe, buf, avail < sizeof buf ? avail : sizeof buf, &r, NULL) || !r) break;
        if (g_debug) printf("discord: answer %.*s%c", (int)(r > 8 ? r - 8 : 0), buf + 8, 10);
    }
}
static void close_pipe(void) { if (g_pipe != INVALID_HANDLE_VALUE) CloseHandle(g_pipe); g_pipe = INVALID_HANDLE_VALUE; }

static int connect_pipe(void) {
    for (int i = 0; i < 10; i++) {
        char name[64];
        snprintf(name, sizeof name, "\\\\.\\pipe\\discord-ipc-%d", i);
        HANDLE h = CreateFileA(name, GENERIC_READ | GENERIC_WRITE, 0, NULL, OPEN_EXISTING, 0, NULL);
        if (h == INVALID_HANDLE_VALUE) continue;
        g_pipe = h;
        char hs[96];
        snprintf(hs, sizeof hs, "{\"v\":1,\"client_id\":\"%s\"}", g_id);
        if (!frame_write(0, hs)) { close_pipe(); continue; }
        char buf[2048] = ""; DWORD got = 0, avail = 0;
        for (int t = 0; t < 30 && !avail; t++) { Sleep(100); PeekNamedPipe(g_pipe, NULL, 0, NULL, &avail, NULL); }
        if (avail) ReadFile(g_pipe, buf, sizeof buf - 1 < avail ? sizeof buf - 1 : avail, &got, NULL);
        buf[got] = 0;
        if (got <= 8 || !strstr(buf + 8, "\"READY\"")) {      /* e.g. {"code":4000,"message":"Invalid Client ID"} */
            printf("discord: the Discord client refused the application id %s: Rich Presence off (%s)%c", g_id, got > 8 ? buf + 8 : "no answer", 10);
            close_pipe();
            return -1;
        }
        printf("discord: Rich Presence on (%s)%c", name, 10);
        return 1;
    }
    return 0;
}

static void send_activity(void) {
    int world, online = coop_active(), host = coop_is_host(), n = 1, max = 1;
    EnterCriticalSection(&g_lock);
    world = g_world; g_dirty = 0;
    LeaveCriticalSection(&g_lock);
    if (online) {
        CoopPlayer pl[COOP_MAX_PLAYERS];
        n = coop_players(pl, COOP_MAX_PLAYERS);
        if (n < 1) n = 1;
        max = coop_settings()->max_players;
        if (max < n) max = n;
    }
    const char *place = world >= 0 && world < (int)(sizeof k_kingdoms / sizeof k_kingdoms[0]) ? k_kingdoms[world] : "In the menus";
    int mode = coop_settings()->mode;
    const char *what = !online ? "Playing solo" : mode == COOP_MODE_HIDE_AND_SEEK ? "Playing hide and seek" : mode == COOP_MODE_PROP_HUNT ? "Playing prop hunt" : mode == COOP_MODE_TAG ? "Playing tag"
                     : mode == COOP_MODE_FREEROAM ? "Free roam with friends" : host ? "Hosting co-op" : "Playing co-op";
    char party[160] = "";
    if (online) snprintf(party, sizeof party, ",\"party\":{\"id\":\"atlas-%lu\",\"size\":[%d,%d]}", (unsigned long)GetCurrentProcessId(), n, max);
    static unsigned nonce;
    char json[1024];
    snprintf(json, sizeof json,
             "{\"cmd\":\"SET_ACTIVITY\",\"nonce\":\"%u\",\"args\":{\"pid\":%lu,\"activity\":{\"details\":\"%s\",\"state\":\"%s\","
             "\"timestamps\":{\"start\":%lld},\"assets\":{\"large_image\":\"%s\",\"large_text\":\"Atlas Recomp\"}%s}}}",
             ++nonce, (unsigned long)GetCurrentProcessId(), what, place, g_start, DISCORD_LARGE_IMAGE, party);
    if (g_debug) printf("discord: %s%c", json, 10);
    if (!frame_write(1, json)) { printf("discord: the Discord client went away%c", 10); close_pipe(); return; }
    Sleep(100);
    drain();
}

static DWORD WINAPI discord_thread(LPVOID a) {
    (void)a;
    int last_online = -1, last_n = -1;
    DWORD last_try = 0, last_send = 0;
    for (;;) {
        DWORD now = GetTickCount();
        if (g_pipe == INVALID_HANDLE_VALUE) {
            if (!last_try || now - last_try >= 20000) {
                last_try = now;
                int r = connect_pipe();
                if (r < 0) return 0;                            /* the id is wrong: no use asking again */
                if (r) g_dirty = 1;
            }
        }
        if (g_pipe != INVALID_HANDLE_VALUE) {
            int online = coop_active(), n = 0;
            if (online) { CoopPlayer pl[COOP_MAX_PLAYERS]; n = coop_players(pl, COOP_MAX_PLAYERS); }
            if (online != last_online || n != last_n) { last_online = online; last_n = n; g_dirty = 1; }
            if (g_dirty || now - last_send >= 60000) { send_activity(); last_send = now; }   /* Discord allows 5 updates per 20 s */
            else drain();
        }
        Sleep(4000);
    }
    return 0;
}

void discord_init(void) {
    InitializeCriticalSection(&g_lock);
    const char *off = getenv("SMO_DISCORD"), *id = getenv(DISCORD_CLIENT_ID_ENV), *dbg = getenv("SMO_DISCORD_DEBUG");
    g_debug = dbg && atoi(dbg);
    snprintf(g_id, sizeof g_id, "%s", id && id[0] ? id : DISCORD_CLIENT_ID);
    if ((off && off[0] == '0') || !g_id[0]) { g_id[0] = 0; return; }
    for (const char *p = g_id; *p; p++) if (*p < '0' || *p > '9') { printf("discord: the application id must be a number: Rich Presence off%c", 10); g_id[0] = 0; return; }
    g_start = (long long)time(NULL);
    HANDLE t = CreateThread(NULL, 64 << 10, discord_thread, NULL, 0, NULL);
    if (t) CloseHandle(t);
}
