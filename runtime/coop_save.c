/* coop_save.c - PC port: co-op stage 2, the host's save is the session's save (docs/MULTIPLAYER.md "Saves").
 *
 * HOST: every player who joins gets the host's committed save folder (<userdata>\save, all files), in chunks
 *   (COOP_SAVE_BEGIN / CHUNK / END), and the number of the file the host plays (SAVE_SLOT, again whenever the host
 *   loads one: GameDataHolder::setPlayingFileId). The host's achievement pop-ups go to everyone (SAVE_POPUP).
 * CLIENT: on joining, its own committed save folder is copied to <userdata>\coop_backup\<time>\save and the file
 *   <userdata>\coop_backup\ACTIVE names that copy. The host's files land in <userdata>\coop_host\ first; once all are
 *   there and the title screen runs (TitleMenuScene::exeMenu, the game's main thread, no save file open), they replace
 *   the save folder (nnfs.c fs_save_replace) and the game reads its save data again
 *   (SaveDataAccessFunction::startSaveDataReadSync). The player then picks the host's file in the title menu.
 * GETTING THE OWN SAVE BACK: when the session ends, the backup replaces the save folder again (at once if the title
 *   screen shows, else on the next return to it; until then the game's commits are dropped: fs_save_block, so the
 *   host's progress never lands on the player's own save). After a crash or a killed game, the next start finds ACTIVE
 *   and restores the backup before the game mounts anything (coop_save_boot). launcher/achievements.py keeps the
 *   achievements of the host's save under the name COOP while ACTIVE exists. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <windows.h>
#include "runtime.h"
#include "hostrt.h"
#include "coop.h"

int fs_save_replace(const char *from);                     /* nnfs.c */
int fs_save_copy(const char *to);
void fs_save_block(int on);
int fs_save_commits(void);
const char *fs_user_root(void);
int modapi_hook_name(const char *name, void (*fn)(Ctx *c, void (*original)(Ctx *c)));   /* modapi.c */
uint64_t modapi_symbol(const char *name);
void modapi_begin_install(void);
void dbg_toast(const char *heading, const char *title, const char *text);   /* debug_menu.c */

enum { SAVE_BEGIN = COOP_MSG_SAVE_FIRST, SAVE_CHUNK, SAVE_END, SAVE_SLOT, SAVE_POPUP, SAVE_RESEND };
#define CHUNK 16384                                         /* fits a UDP datagram and a Steam message */
#pragma pack(push, 1)
typedef struct { uint32_t files, bytes; int32_t slot; } Begin;
typedef struct { char rel[80]; uint32_t offset, size; } ChunkHdr;
typedef struct { uint32_t files, bytes; } End;
#pragma pack(pop)

static CRITICAL_SECTION g_cs;
static uint64_t g_holder;                                   /* the game's GameDataHolder */
uint64_t coop_save_holder(void) { return g_holder; }
static uint64_t g_read_sync;                                /* SaveDataAccessFunction::startSaveDataReadSync */
static volatile LONG g_slot = -1;                           /* host: the file it plays (0-based); client: the host's */
static volatile LONG g_my_file = -1;                        /* the file this game plays */
static volatile LONG g_host_loaded;                         /* client: the host's save was loaded in this session */
/* client: the host's save folder is in the place of the own one (from fs_save_replace(host) until the own one is back),
 * and the file this game played when it joined (-1: none, the title screen) */
static volatile LONG g_on_host_save, g_own_file = -1;
static ULONGLONG g_kick_told, g_unblock_at;                 /* leaving the host's world: the countdown began; saves allowed again then */
static int own_saves(void) { return coop_settings()->mode == COOP_MODE_FREEROAM; }   /* free roam: everyone plays their own save */
/* coop_world.c: this game plays the session's save (the host; a client once it loaded the host's save and plays the
 * host's file): only then are its moons, coins, ... the session's, and only then does it take the others' */
int coop_save_synced(void) {
    int r = !coop_active() || own_saves() ? 0 : coop_is_host() ? 1 : (g_host_loaded && g_my_file >= 0 && g_my_file == g_slot);
    static int was = -1;
    if (r != was && coop_active()) {                        /* the log says when (and why not) this game shares the progress */
        was = r;
        printf("coop: this game %s the session's progress (host's save loaded %d, playing file %d, the host's file %d)\n",
               r ? "shares" : "does not share", (int)g_host_loaded, (int)g_my_file, (int)g_slot);
    }
    return r;
}
static uint64_t g_send_to[COOP_MAX_PLAYERS]; static int g_nsend;   /* host: players who still get the save */
static volatile LONG g_backup_wanted, g_received, g_ready, g_restore_wanted;
static uint32_t g_rx_files, g_rx_bytes;
static int g_rx_tries;                                      /* client: how often the save was asked for again */
/* client: what came of the save so far, in order (reliable messages come in order; a gap means a connection failed and
 * what was on the way in it is lost): the file being written and the next offset. g_rx_broken: a gap was seen, the rest
 * of this sending is ignored and the save is asked for again. */
static char g_rx_rel[80]; static uint32_t g_rx_off; static int g_rx_broken;
static volatile ULONGLONG g_rx_heard, g_rx_asked;          /* the last BEGIN / CHUNK came then; SAVE_RESEND sent then */
/* client: the joining screen (debug_menu.c draws it): 1 waiting for the save, 2 receiving, 3 loading on the title screen,
 * 4 loaded (choose the file), 0 nothing to show */
static volatile LONG g_join_phase;
static uint32_t g_rx_total;
static ULONGLONG g_join_at, g_title_at;
static ULONGLONG g_reboot_told;                             /* the countdown to the title began then; 0 = not yet */
static int g_reboot_way;                                    /* -1: the game's way to reload was not found */
static int g_auto_loaded;                                   /* the host's file was loaded by itself (no title screen) */
static void join_phase(int p) { InterlockedExchange(&g_join_phase, p); g_join_at = GetTickCount64(); }
int coop_join_screen(char *head, size_t hc, char *l1, size_t c1, char *l2, size_t c2, float *prog) {
    int st = coop_state();
    ULONGLONG now = GetTickCount64();
    CoopPlayer pl[1]; int np = (st == 4) ? coop_players(pl, 1) : 0;
    const char *host = np ? pl[0].name : "";
    *prog = -1; l2[0] = 0;
    if (st == 3) {
        snprintf(head, hc, "JOINING");
        snprintf(l1, c1, "Connecting to the host ..."); snprintf(l2, c2, "Steam or the network is asked to open the way");
        return 1;
    }
    if (st != 4) return 0;
    int ph = g_join_phase;
    snprintf(head, hc, host[0] ? "JOINING %s" : "JOINING", host);
    if (ph == 1 && now - g_join_at > 30000) return 0;          /* a host that sends no save (an older version) */
    if (ph == 1) { snprintf(l1, c1, "Connected. Waiting for the host's save ..."); snprintf(l2, c2, "Your own save is backed up and comes back when you leave"); *prog = 0; return 1; }
    if (ph == 2) {
        snprintf(l1, c1, "Receiving the host's save");
        *prog = g_rx_total ? (float)g_rx_bytes / (float)g_rx_total : 0;
        snprintf(l2, c2, "%u of %u KB", g_rx_bytes / 1024, g_rx_total / 1024);
        return 1;
    }
    if (ph == 3) {                                             /* shown until the save is loaded: the player knows why the stage ends */
        int on_title = now - g_title_at < 1000;
        snprintf(l1, c1, on_title ? "Loading the host's save ..." : "The host's save is here");
        if (on_title) l2[0] = 0;
        else if (g_reboot_way < 0) snprintf(l2, c2, "Go back to the title screen to load it");
        else if (g_slot < 0) snprintf(l2, c2, "Waiting for the host to choose a file ...");
        else if (g_reboot_told && now < g_reboot_told + 3000) snprintf(l2, c2, "Your game switches to the host's in %d s - your own save is kept safe", (int)((g_reboot_told + 3999 - now) / 1000));
        else snprintf(l2, c2, "Switching to the host's game - your own save is kept safe");
        *prog = 1;
        return 1;
    }
    if (ph == 4 && now - g_join_at < 7000) {
        snprintf(head, hc, "READY");
        if (g_auto_loaded) snprintf(l1, c1, "Loading the host's game (file %d) ...", (int)g_slot + 1);
        else if (g_slot >= 0) snprintf(l1, c1, "Choose file %d, the host's", (int)g_slot + 1); else snprintf(l1, c1, "Choose the file the host plays");
        snprintf(l2, c2, "Everyone plays on the same save now");
        return 1;
    }
    return 0;
}
static char g_dir_host[MAX_PATH], g_dir_backups[MAX_PATH], g_active[MAX_PATH];

/* ---- a fresh save now (the game's own write: SaveDataAccessFunction::startSaveDataWrite, as its autosave)
 * Asked for (any thread) when the online menu opens in a stage (the own save or the host's: a client's own progress is
 * never lost by joining) and before the host sends its save to a new player (so the player gets the game as it is now,
 * not as it was at the last autosave). Started on the game's main thread (coop_save_drive: every frame of the player,
 * and every frame of the pause menu); done when the save data is committed (nnfs.c), or given up after 5 s. */
static volatile LONG g_save_req;                            /* 0 none, 1 asked, 2 started */
static volatile LONG g_save_done;                           /* the save started is complete (isDoneSave) */
static ULONGLONG g_save_req_at;
static int g_save_base;
static uint64_t g_write, g_done_save, g_enable_save;
int coop_save_request(void) {                               /* 1 = a save is coming (wait with coop_save_fresh) */
    if (!g_holder || !g_write || GetTickCount64() - g_title_at < 1500) return 0;   /* the title: no file played (and the game's
                                                               * own isEnableSave decides in coop_save_drive) */
    if (coop_active() && !coop_is_host() && !own_saves()) return 0;   /* a client: the save on disk is the host's copy */
    if (g_save_req) return 1;
    g_save_base = fs_save_commits(); g_save_req_at = GetTickCount64(); InterlockedExchange(&g_save_done, 0);
    InterlockedExchange(&g_save_req, 1);
    return 1;
}
int coop_save_fresh(void) {                                 /* 1 = no save pending (done or given up) */
    if (!g_save_req) return 1;
    if (g_save_done && fs_save_commits() != g_save_base) { InterlockedExchange(&g_save_req, 0); printf("coop: saved (fresh)\n"); return 1; }
    if (GetTickCount64() - g_save_req_at > 10000) { InterlockedExchange(&g_save_req, 0); printf("coop: the fresh save did not come in 10 s: the last one is used\n"); return 1; }
    return 0;
}
void coop_save_file_poll(Ctx *c);
void coop_save_drive(Ctx *c) {                              /* the game's main thread */
    { static unsigned n; if (n++ % 15 == 0) coop_save_file_poll(c); }
    if (g_save_req == 2 && g_holder && g_done_save) {        /* started: done once the game's save sequence is */
        Ctx keep; memcpy(&keep, c, sizeof keep);
        c->x[0] = g_holder; call_guest(c, g_done_save);
        if (c->x[0] & 1) InterlockedExchange(&g_save_done, 1);
        memcpy(c, &keep, sizeof keep);
        return;
    }
    if (g_save_req != 1 || !g_holder) return;
    Ctx keep; memcpy(&keep, c, sizeof keep);
    int ok = 1;
    if (g_enable_save) {                                      /* the game says no save now (a demo, no file): none */
        c->x[0] = g_holder; call_guest(c, g_enable_save);
        if (!(c->x[0] & 1)) { memcpy(c, &keep, sizeof keep); InterlockedExchange(&g_save_req, 0); printf("coop: no save now (the game does not allow one here)\n"); return; }
    }
    if (ok && g_done_save) { c->x[0] = g_holder; call_guest(c, g_done_save); ok = (int)(c->x[0] & 1); }   /* no save running */
    if (ok) { c->x[0] = g_holder; call_guest(c, g_write); InterlockedExchange(&g_save_req, 2); printf("coop: saving now\n"); }
    memcpy(c, &keep, sizeof keep);
}
static void pause_wait_hook(Ctx *c, void (*original)(Ctx *c)) {     /* the pause menu waits for a choice */
    original(c);
    coop_save_drive(c);
}
static void require_frame_hook(Ctx *c, void (*original)(Ctx *c)) {  /* GameDataHolder::updateRequireSaveFrame() */
    original(c);
    coop_save_drive(c);
}

static void paths(void) {
    if (g_active[0]) return;
    snprintf(g_dir_host, sizeof g_dir_host, "%s\\coop_host", fs_user_root());
    snprintf(g_dir_backups, sizeof g_dir_backups, "%s\\coop_backup", fs_user_root());
    snprintf(g_active, sizeof g_active, "%s\\ACTIVE", g_dir_backups);
}
static int active_backup(char *dir, size_t cap) {          /* 1 = a backup waits to be restored; dir = its save folder */
    paths();
    FILE *f = fopen(g_active, "rb");
    if (!f) return 0;
    char name[64] = ""; if (!fgets(name, sizeof name, f)) name[0] = 0;
    fclose(f);
    name[strcspn(name, "\r\n")] = 0;
    if (!name[0] || strchr(name, '\\') || strchr(name, '/') || strstr(name, "..")) return 0;
    snprintf(dir, cap, "%s\\%s\\save", g_dir_backups, name);
    return 1;
}
int coop_save_backup_active(void) { char d[MAX_PATH]; return active_backup(d, sizeof d); }

/* ---- the files of a folder, relative paths */
typedef void (*EachFile)(const char *rel, const char *path, void *user);
static void each_file(const char *root, const char *rel, EachFile fn, void *user) {
    char pat[MAX_PATH], sub[MAX_PATH], path[MAX_PATH];
    WIN32_FIND_DATAA fd;
    snprintf(pat, sizeof pat, "%s%s%s\\*", root, rel[0] ? "\\" : "", rel);
    HANDLE h = FindFirstFileA(pat, &fd);
    if (h == INVALID_HANDLE_VALUE) return;
    do {
        if (!strcmp(fd.cFileName, ".") || !strcmp(fd.cFileName, "..")) continue;
        if (rel[0]) snprintf(sub, sizeof sub, "%s\\%s", rel, fd.cFileName); else snprintf(sub, sizeof sub, "%s", fd.cFileName);
        snprintf(path, sizeof path, "%s\\%s", root, sub);
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) each_file(root, sub, fn, user);
        else fn(sub, path, user);
    } while (FindNextFileA(h, &fd));
    FindClose(h);
}
static void remove_all(const char *dir) {
    char pat[MAX_PATH], sub[MAX_PATH];
    WIN32_FIND_DATAA fd;
    snprintf(pat, sizeof pat, "%s\\*", dir);
    HANDLE h = FindFirstFileA(pat, &fd);
    if (h != INVALID_HANDLE_VALUE) {
        do {
            if (!strcmp(fd.cFileName, ".") || !strcmp(fd.cFileName, "..")) continue;
            snprintf(sub, sizeof sub, "%s\\%s", dir, fd.cFileName);
            if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) remove_all(sub); else DeleteFileA(sub);
        } while (FindNextFileA(h, &fd));
        FindClose(h);
    }
    RemoveDirectoryA(dir);
}

/* ---- host: sending the save
 * Paced, one chunk at a time from coop_save_tick: Steam's networking messages keep at most ~512 KB per peer waiting
 * to go out and drop what does not fit (the send call fails, nothing is queued). The whole save (~2 MB) sent at once
 * reached the client incomplete. A chunk that cannot go now is tried again on a later tick. */
#define MAX_FILES 64
typedef struct { char rel[80]; uint8_t *data; uint32_t size; } SendFile;
static struct {
    uint64_t to; int active, stage;                          /* stage 0 = BEGIN, 1 = chunks, 2 = END */
    SendFile f[MAX_FILES]; int nf, fi; uint32_t off, files, bytes;
    DWORD next_at, fail_since;
} J;
static void job_free(void) { for (int i = 0; i < J.nf; i++) free(J.f[i].data); memset(&J, 0, sizeof J); }
static void load_file(const char *rel, const char *path, void *user) {
    (void)user;
    if (J.nf >= MAX_FILES || strlen(rel) >= sizeof J.f[0].rel) return;
    FILE *f = fopen(path, "rb");
    if (!f) return;
    fseek(f, 0, SEEK_END); long size = ftell(f); fseek(f, 0, SEEK_SET);
    SendFile *s = &J.f[J.nf];
    s->data = malloc(size > 0 ? (size_t)size : 1);
    s->size = size > 0 ? (uint32_t)fread(s->data, 1, (size_t)size, f) : 0;
    snprintf(s->rel, sizeof s->rel, "%s", rel);
    J.files++; J.bytes += s->size; J.nf++;
    fclose(f);
}
static int job_start(uint64_t to) {
    char snap[MAX_PATH];                                     /* a copy first: the game may commit meanwhile */
    snprintf(snap, sizeof snap, "%s\\coop_send", fs_user_root());
    if (fs_save_copy(snap)) { printf("coop: the save could not be read for %llx\n", (unsigned long long)to); return 0; }
    job_free();
    each_file(snap, "", load_file, NULL);
    remove_all(snap);
    J.to = to; J.active = 1;
    return 1;
}
static void job_step(void) {                                 /* a few chunks per tick; stops at the first refused send */
    DWORD now = GetTickCount();
    if (J.next_at && (int32_t)(now - J.next_at) < 0) return;
    for (int budget = 4; budget > 0 && J.active; budget--) {
        int ok;
        if (J.stage == 0) {
            Begin b = {J.files, J.bytes, g_slot};
            if ((ok = coop_send(J.to, SAVE_BEGIN, &b, sizeof b, 1))) J.stage = 1;
        } else if (J.stage == 1 && J.fi < J.nf) {
            static uint8_t buf[sizeof(ChunkHdr) + CHUNK];
            SendFile *s = &J.f[J.fi];
            uint32_t n = s->size - J.off < CHUNK ? s->size - J.off : CHUNK;      /* an empty file is one empty chunk */
            ChunkHdr h; memset(&h, 0, sizeof h);
            snprintf(h.rel, sizeof h.rel, "%s", s->rel); h.offset = J.off; h.size = s->size;
            memcpy(buf, &h, sizeof h); memcpy(buf + sizeof h, s->data + J.off, n);
            static int chunks_sent, drop_at = -1;                /* TEST AID: SMO_COOP_TEST_DROP=<n> loses the n-th chunk once (a failed connection) */
            if (drop_at < 0) drop_at = getenv("SMO_COOP_TEST_DROP") ? atoi(getenv("SMO_COOP_TEST_DROP")) : 0;
            int lose = drop_at > 0 && ++chunks_sent == drop_at;
            if (lose) printf("coop: TEST: chunk %d of the save is lost on purpose\n", chunks_sent);
            if ((ok = lose ? 1 : coop_send(J.to, SAVE_CHUNK, buf, (uint32_t)(sizeof h + n), 1))) {
                J.off += n;
                if (J.off >= s->size) { J.fi++; J.off = 0; }
            }
        } else if (J.stage == 1) {
            J.stage = 2; ok = 1;
        } else {
            End e = {J.files, J.bytes};
            if ((ok = coop_send(J.to, SAVE_END, &e, sizeof e, 1))) {
                printf("coop: the save sent (%u files, %u KB)\n", J.files, J.bytes / 1024);
                job_free();
                return;
            }
        }
        if (!ok) {                                           /* the send queue is full, or the peer is gone */
            if (!J.fail_since) J.fail_since = now;
            if (!coop_active() || now - J.fail_since > 20000) {
                printf("coop: sending the save to %llx stopped (the player cannot be reached)\n", (unsigned long long)J.to);
                job_free();
                return;
            }
            J.next_at = now + 30;
            return;
        }
        J.fail_since = 0;
    }
    J.next_at = now + 8;                                     /* ~64 KB every 8 ms at most */
}

/* client: the save asked for again (at most every 5 s); after the third time the player is told it may take a while */
static void ask_again(const char *why) {
    ULONGLONG now = GetTickCount64();
    if (g_rx_asked && now - g_rx_asked < 5000) return;
    g_rx_asked = now; g_rx_heard = now; g_rx_broken = 1;
    g_rx_tries++;
    printf("coop: the host's save is asked for again (%s, try %d)\n", why, g_rx_tries);
    coop_send(0, SAVE_RESEND, NULL, 0, 1);
    join_phase(1);
    if (g_rx_tries == 3) dbg_toast("ONLINE", "The host's save is slow to arrive", "It is asked for again until it is here");
}
/* coop.c: the connection to who failed (Steam relay). The host starts a save on the way to who again from the start; a
 * client receiving the host's save asks for it again. */
void coop_save_peer_failed(uint64_t who) {
    if (!coop_active()) return;
    if (coop_is_host()) {
        EnterCriticalSection(&g_cs);
        int restart = J.active && J.to == who;
        if (restart) { int have = 0; for (int i = 0; i < g_nsend; i++) if (g_send_to[i] == who) have = 1; if (!have && g_nsend < COOP_MAX_PLAYERS) g_send_to[g_nsend++] = who; }
        LeaveCriticalSection(&g_cs);
        if (restart) { printf("coop: the connection to %llx failed while its save was sent: sent again from the start\n", (unsigned long long)who); job_free(); }
    } else if (g_join_phase == 1 || g_join_phase == 2) ask_again("the connection to the host failed");
}

/* ---- the session's events (coop.c, the network thread) */
void coop_save_event(int ev, uint64_t who) {
    if (own_saves() && ev != COOP_EV_ENDED) return;         /* free roam: no save is sent, none is backed up */
    EnterCriticalSection(&g_cs);
    if (ev == COOP_EV_PLAYER_NEW && g_nsend < COOP_MAX_PLAYERS) g_send_to[g_nsend++] = who;
    if (ev == COOP_EV_ENDED) join_phase(0);
    if (ev == COOP_EV_JOINED || ev == COOP_EV_ENDED) InterlockedExchange(&g_host_loaded, 0);
    if (ev == COOP_EV_JOINED && !g_on_host_save) InterlockedExchange(&g_own_file, g_my_file);
    if (ev == COOP_EV_JOINED) { g_kick_told = 0; g_auto_loaded = 0; g_reboot_told = 0; join_phase(1); g_rx_tries = 0; g_rx_asked = 0; g_rx_heard = GetTickCount64(); g_rx_broken = 0; InterlockedExchange(&g_backup_wanted, 1); InterlockedExchange(&g_received, 0); InterlockedExchange(&g_ready, 0); g_slot = -1; }
    if (ev == COOP_EV_ENDED) {
        InterlockedExchange(&g_ready, 0);
        if (coop_save_backup_active() && !g_on_host_save) {
            /* the host's save was never put in place: this game still plays its own file on its own save folder; the
             * backup is not needed, and nothing this game saves has to be dropped */
            DeleteFileA(g_active); fs_save_block(0); InterlockedExchange(&g_restore_wanted, 0);
            printf("coop: the session ended before the host's save was loaded: your own save stays as it is\n");
        } else if (coop_save_backup_active()) {
            /* the host's world ends for this game too: the own save comes back and its file is loaded (sequence_hook; on
             * the title screen title_menu_hook); until then nothing is saved onto it */
            InterlockedExchange(&g_restore_wanted, 1); fs_save_block(1); g_kick_told = 0;
        }
        g_nsend = 0;
    }
    LeaveCriticalSection(&g_cs);
}
void coop_save_tick(void) {                                  /* coop.c's network thread, after receiving */
    uint64_t to = 0;
    if (J.active && !(coop_active() && coop_is_host())) job_free();
    if (J.active) job_step();
    else {
        static int asked;                                    /* a fresh save asked for the first waiting player */
        EnterCriticalSection(&g_cs);
        int waiting = g_nsend;
        LeaveCriticalSection(&g_cs);
        if (waiting && !asked) { asked = 1; if (coop_active() && coop_is_host()) coop_save_request(); }
        if (waiting && coop_save_fresh()) {
            asked = 0;
            EnterCriticalSection(&g_cs);
            if (g_nsend) { to = g_send_to[0]; memmove(g_send_to, g_send_to + 1, sizeof g_send_to[0] * (size_t)--g_nsend); }
            LeaveCriticalSection(&g_cs);
            if (to && coop_active() && coop_is_host() && job_start(to)) job_step();
        }
    }
    if (g_backup_wanted) {
        InterlockedExchange(&g_backup_wanted, 0);
        char dir[MAX_PATH];
        if (!active_backup(dir, sizeof dir)) {               /* one backup: a second join before the restore keeps the first */
            char name[32]; time_t t = time(NULL); struct tm tm; localtime_s(&tm, &t);
            strftime(name, sizeof name, "%Y%m%d_%H%M%S", &tm);
            snprintf(dir, sizeof dir, "%s\\%s\\save", g_dir_backups, name);
            if (fs_save_copy(dir)) { printf("coop: your save could not be backed up: the host's save is not loaded\n"); coop_leave(); return; }
            FILE *f = fopen(g_active, "wb");
            if (!f) { printf("coop: %s cannot be written: the host's save is not loaded\n", g_active); coop_leave(); return; }
            fprintf(f, "%s\n", name); fclose(f);
            printf("coop: your own save is backed up to %s\n", dir);
        }
        fs_save_block(0);
        InterlockedExchange(&g_restore_wanted, 0);
    }
    if (g_received && !g_backup_wanted && coop_save_backup_active()) { InterlockedExchange(&g_received, 0); InterlockedExchange(&g_ready, 1); }
    /* client: a save that stopped coming (nothing for 20 s while waiting or receiving) is asked for again, as long as the
     * session lasts: a client never stays on its own save without saying so */
    if (coop_active() && !coop_is_host() && coop_state() == 4 && (g_join_phase == 1 || g_join_phase == 2) && !g_host_loaded
        && GetTickCount64() - g_rx_heard > 20000)
        ask_again(g_join_phase == 2 ? "it stopped coming" : "it did not come");
}

/* ---- receiving (the network thread) */
static void on_save(uint64_t from, int type, const uint8_t *d, uint32_t n) {
    if (coop_is_host()) {                                    /* clients send only SAVE_RESEND of this range */
        if (type == SAVE_RESEND) {
            EnterCriticalSection(&g_cs);
            int have = 0, restart = J.active && J.to == from;     /* on the way to it: the client saw a gap, from the start */
            for (int i = 0; i < g_nsend; i++) if (g_send_to[i] == from) have = 1;
            if (!have && g_nsend < COOP_MAX_PLAYERS) g_send_to[g_nsend++] = from;
            LeaveCriticalSection(&g_cs);
            if (restart) job_free();
            printf("coop: %llx asks for the save again\n", (unsigned long long)from);
        }
        return;
    }
    if (type == SAVE_RESEND) return;
    paths();
    if (type == SAVE_BEGIN && n >= sizeof(Begin)) {
        Begin b; memcpy(&b, d, sizeof b);
        remove_all(g_dir_host); CreateDirectoryA(g_dir_host, NULL);
        g_rx_files = g_rx_bytes = 0; g_slot = b.slot; g_rx_total = b.bytes; join_phase(2);
        g_rx_rel[0] = 0; g_rx_off = 0; g_rx_broken = 0; g_rx_heard = GetTickCount64();
        InterlockedExchange(&g_received, 0); InterlockedExchange(&g_ready, 0);
        printf("coop: receiving the host's save (%u files, %u KB)\n", b.files, b.bytes / 1024);
    } else if (type == SAVE_CHUNK && n >= sizeof(ChunkHdr)) {
        ChunkHdr h; memcpy(&h, d, sizeof h); h.rel[sizeof h.rel - 1] = 0;
        if (strstr(h.rel, "..") || h.rel[0] == '\\' || strchr(h.rel, ':') || strchr(h.rel, '/')) return;
        if (g_rx_broken || g_join_phase != 2) return;               /* after a gap: the rest of this sending is of no use */
        g_rx_heard = GetTickCount64();
        if (h.offset ? (strcmp(h.rel, g_rx_rel) || h.offset != g_rx_off) : 0) {   /* a chunk is missing before this one */
            printf("coop: a part of the host's save is missing (%s at %u, expected %s at %u)\n", h.rel, h.offset, g_rx_rel, g_rx_off);
            ask_again("a part went missing");
            return;
        }
        snprintf(g_rx_rel, sizeof g_rx_rel, "%s", h.rel); g_rx_off = h.offset + (n - (uint32_t)sizeof h);
        char path[MAX_PATH]; snprintf(path, sizeof path, "%s\\%s", g_dir_host, h.rel);
        for (char *p = path + strlen(g_dir_host) + 1; *p; p++) if (*p == '\\') { *p = 0; CreateDirectoryA(path, NULL); *p = '\\'; }
        FILE *f = fopen(path, h.offset ? "r+b" : "wb");
        if (!f) return;
        fseek(f, (long)h.offset, SEEK_SET);
        fwrite(d + sizeof h, 1, n - sizeof h, f);
        fclose(f);
        if (!h.offset) g_rx_files++;
        g_rx_bytes += n - (uint32_t)sizeof h;
    } else if (type == SAVE_END && n >= sizeof(End)) {
        End e; memcpy(&e, d, sizeof e);
        if (g_rx_broken) return;                                     /* asked for again already */
        if (e.files != g_rx_files || e.bytes != g_rx_bytes) {
            printf("coop: the host's save came incomplete (%u of %u files, %u of %u bytes)\n", g_rx_files, e.files, g_rx_bytes, e.bytes);
            ask_again("it came incomplete");
            return;
        }
        join_phase(3);
        g_reboot_told = 0;
        printf("coop: the host's save is here; it is loaded on the title screen\n");
        InterlockedExchange(&g_received, 1);
    } else if (type == SAVE_SLOT && n >= 4) {
        int32_t s; memcpy(&s, d, 4); g_slot = s;
        if (s >= 0) { char t[64]; snprintf(t, sizeof t, "The host plays file %d", s + 1); dbg_toast("ONLINE", t, "Load the same file to play together"); }
    } else if (type == SAVE_POPUP && n >= 2) {
        char t[512]; snprintf(t, sizeof t, "%.*s", (int)(n < 500 ? n : 500), (const char *)d);
        char *tab = strchr(t, '\t'); if (tab) *tab++ = 0;
        dbg_toast("", t, tab ? tab : "");                    /* "" = an achievement's heading */
    }
}
/* debug_menu.c: an achievement pop-up of this game; the host shares it */
void coop_save_popup(const char *title, const char *text) {
    if (!coop_active() || !coop_is_host() || own_saves()) return;
    char t[512]; int n = snprintf(t, sizeof t, "%s\t%s", title, text ? text : "");
    if (n > 0) coop_send(0, SAVE_POPUP, t, (uint32_t)(n < (int)sizeof t ? n : (int)sizeof t - 1) + 1, 1);
}

/* ---- the game's main thread */
static int read_sync(Ctx *c) {                              /* the game reads its save data from the disk again */
    if (!g_holder || !g_read_sync) return 0;
    Ctx keep; memcpy(&keep, c, sizeof keep);
    c->x[0] = g_holder;
    call_guest(c, g_read_sync);
    memcpy(c, &keep, sizeof keep);
    return 1;
}
static void title_menu_hook(Ctx *c, void (*original)(Ctx *c)) {     /* TitleMenuScene::exeMenu, every frame of the title menu */
    char dir[MAX_PATH];
    g_title_at = GetTickCount64();
    if (g_ready && coop_active() && !coop_is_host()) {
        int r = fs_save_replace(g_dir_host);
        static int said_r; if (r && said_r++ < 3) printf("coop: the save folder cannot be replaced yet (%d)\n", r);
        if (r == 0) InterlockedExchange(&g_on_host_save, 1);
        if (r == 0 && read_sync(c)) {
            InterlockedExchange(&g_ready, 0);
            join_phase(4);                                   /* the joining screen says which file to choose */
            InterlockedExchange(&g_host_loaded, 1); InterlockedExchange(&g_my_file, -1);   /* until a file is chosen */
            printf("coop: the host's save is loaded\n");
        } else if (r == -2) { InterlockedExchange(&g_ready, 0); printf("coop: the host's save could not be put in place\n"); }
    } else if (g_restore_wanted && !coop_active() && active_backup(dir, sizeof dir)) {
        if (fs_save_replace(dir) == 0 && read_sync(c)) {
            DeleteFileA(g_active);
            fs_save_block(0);
            InterlockedExchange(&g_restore_wanted, 0); InterlockedExchange(&g_on_host_save, 0);
            dbg_toast("ONLINE", "Your own save is back", "");
            printf("coop: your own save is back\n");
        }
    }
    original(c);
}
/* ---- a client in a stage when the host's save arrives: the host's file is loaded by itself, no title screen.
 * The host's save folder is put in place, the number of the host's file is written where HakoniwaSequence keeps the file
 * to play (+1024, as when a file is chosen) and the sequence goes to its nerve DestroyToReboot: the stage ends, the save
 * data is read again (exeWaitWriteData) and that file is played (exeWaitLoadData). Only from PlayStage (not while a
 * stage loads), three seconds after the joining screen said what happens (a countdown). TEST AID:
 * SMO_TITLE_REBOOT_AT=<s> does it with the game's own file, without a session. The nerves are the game's static objects, found once by their execute
 * function (nerve object -> its vtable -> execute). */
static uint64_t g_nrv_play, g_nrv_reboot, g_set_nerve, g_is_nerve;
static uint64_t find_in_image(uint64_t value, uint64_t from) {   /* the first 8-aligned place holding value, from `from` on */
    uint64_t at = from ? from + 8 : GUEST_BASE, end = GUEST_BASE + GUEST_IMAGE_SIZE;
    while (at < end) {
        MEMORY_BASIC_INFORMATION mb;
        if (!VirtualQuery((void *)(uintptr_t)at, &mb, sizeof mb)) return 0;
        uint64_t rend = (uint64_t)(uintptr_t)mb.BaseAddress + mb.RegionSize; if (rend > end) rend = end;
        int readable = mb.State == MEM_COMMIT && !(mb.Protect & (PAGE_NOACCESS | PAGE_GUARD)) && mb.Protect;
        if (readable) for (uint64_t p = at; p + 8 <= rend; p += 8) if (*(const uint64_t *)(uintptr_t)p == value) return p;
        at = rend;
    }
    return 0;
}
static uint64_t nerve_object(uint64_t execute) {
    for (uint64_t vt = find_in_image(execute, 0); vt; vt = find_in_image(execute, vt)) {
        uint64_t obj = find_in_image(vt, 0);                 /* the nerve: an object whose first word is that vtable */
        if (obj) return obj;
    }
    return 0;
}
static int find_nerves(void);
/* client, after the session ended while it played the host's save in a stage: three seconds after the toast, the own save
 * folder comes back and the game's own reload (DestroyToReboot, as for joining) plays the file this game played before
 * it joined (file 1 when it joined from the title screen). The game's commits stay dropped until that file plays: the
 * reload writes the save data first, and that is still the host's progress. */
static void leave_host_world(Ctx *c, uint64_t seq) {
    ULONGLONG now = GetTickCount64();
    if (g_unblock_at && now > g_unblock_at) {                /* the own file plays: its saves are written again */
        Ctx keep; memcpy(&keep, c, sizeof keep);
        c->x[0] = seq; c->x[1] = g_nrv_play; call_guest(c, g_is_nerve);
        int playing = (int)(c->x[0] & 1);
        memcpy(c, &keep, sizeof keep);
        if (playing) { g_unblock_at = 0; fs_save_block(0); printf("coop: your own file plays again; it is saved as usual\n"); }
    }
    if (!g_restore_wanted || coop_active() || !g_on_host_save || !find_nerves()) return;
    char dir[MAX_PATH];
    if (!active_backup(dir, sizeof dir)) return;
    Ctx keep; memcpy(&keep, c, sizeof keep);
    c->x[0] = seq; c->x[1] = g_nrv_play; call_guest(c, g_is_nerve);
    int playing = (int)(c->x[0] & 1);
    memcpy(c, &keep, sizeof keep);
    if (!playing) return;                                    /* a stage loading, a demo: when it plays */
    if (!g_kick_told) {
        g_kick_told = now;
        printf("coop: the session ended: this game leaves the host's world in 3 s and loads your own save\n");
        dbg_toast("ONLINE", "The connection to the host ended", "Your own save is loaded in 3 s");
        return;
    }
    if (now - g_kick_told < 3000) return;
    int r = fs_save_replace(dir);
    if (r) { static int said; if (said++ < 3) printf("coop: your own save cannot be put back yet (%d)\n", r); if (r == -2) g_kick_told = now; return; }
    int file = g_own_file >= 0 ? (int)g_own_file : 0;
    DeleteFileA(g_active);
    InterlockedExchange(&g_restore_wanted, 0); InterlockedExchange(&g_on_host_save, 0);
    *(int32_t *)(uintptr_t)(seq + 1024) = file;
    c->x[0] = seq; c->x[1] = g_nrv_reboot; call_guest(c, g_set_nerve);
    memcpy(c, &keep, sizeof keep);
    g_unblock_at = now + 2000;
    join_phase(0);
    printf("coop: your own save is back; the game loads your file %d now\n", file + 1);
}
static void sequence_hook(Ctx *c, void (*original)(Ctx *c)) {      /* HakoniwaSequence::update() */
    uint64_t seq = c->x[0];
    if (g_set_nerve && g_is_nerve) leave_host_world(c, seq);
    static int test_s = -1; static ULONGLONG test_start;      /* TEST AID: SMO_TITLE_REBOOT_AT=<s>: the same way, without a session */
    if (test_s < 0) { const char *e = getenv("SMO_TITLE_REBOOT_AT"); test_s = e ? atoi(e) : 0; test_start = GetTickCount64(); }
    int test_due = test_s > 0 && GetTickCount64() - test_start > (ULONGLONG)test_s * 1000;
    if (test_due && g_reboot_told > GetTickCount64() + 1000) test_s = 0;   /* done once */
    if (((g_ready && coop_active() && !coop_is_host()) || test_due || test_s > 0) && GetTickCount64() - g_title_at > 2000 && g_set_nerve && g_is_nerve) {
        find_nerves();
        if (g_nrv_play && g_nrv_reboot && (test_due || !test_s)) {
            Ctx keep; memcpy(&keep, c, sizeof keep);
            c->x[0] = seq; c->x[1] = g_nrv_play; call_guest(c, g_is_nerve);
            int playing = (int)(c->x[0] & 1);
            memcpy(c, &keep, sizeof keep);
            ULONGLONG now = GetTickCount64();
            if (playing && !g_reboot_told && (test_due || g_slot >= 0)) {   /* the host plays a file: that one is loaded */
                /* the joining screen (above) says it, with a countdown */
                printf("coop: the host's save is here; this game switches to the host's file in 3 s\n");
                g_reboot_told = now;
            } else if (playing && now - g_reboot_told >= 3000) {
                /* the host's save folder in place now (no save file is open while a stage plays; refused: next frame),
                 * then the game's own reload: DestroyToReboot reads the save data again and plays the file whose
                 * number the sequence keeps at +1024 (as when a file is loaded): the host's */
                int file = (int)g_slot;
                if (test_due) {                              /* TEST AID: this game's own file again */
                    uint64_t f = modapi_symbol("_ZNK14GameDataHolder16getPlayingFileIdEv");
                    if (f && g_holder) { c->x[0] = g_holder; call_guest(c, f); file = (int)(int32_t)c->x[0]; memcpy(c, &keep, sizeof keep); }
                }
                int r = test_due ? 0 : fs_save_replace(g_dir_host);
                if (r == -2) { InterlockedExchange(&g_ready, 0); join_phase(0); printf("coop: the host's save could not be put in place\n"); dbg_toast("ONLINE", "The host's save could not be loaded", "Leave and join again"); }
                else if (r == 0 && file >= 0) {
                    if (!test_due) InterlockedExchange(&g_on_host_save, 1);
                    *(int32_t *)(uintptr_t)(seq + 1024) = file;
                    c->x[0] = seq; c->x[1] = g_nrv_reboot; call_guest(c, g_set_nerve);
                    memcpy(c, &keep, sizeof keep);
                    if (!test_due) {
                        InterlockedExchange(&g_ready, 0); InterlockedExchange(&g_host_loaded, 1); InterlockedExchange(&g_my_file, -1);
                        g_auto_loaded = 1; join_phase(4);
                    }
                    printf("coop: the host's save is in place; the game loads file %d now\n", file + 1);
                    g_reboot_told = now + 600000;            /* once (until a new save comes) */
                }
            }
        }
    }
    original(c);
}
static int find_nerves(void) {                               /* 1: PlayStage and DestroyToReboot are known (looked up once) */
    static int looked;
    if (!looked) {
        looked = 1;
        uint64_t ex_play = modapi_symbol("_ZNK12_GLOBAL__N_128HakoniwaSequenceNrvPlayStage7executeEPN2al11NerveKeeperE");
        uint64_t ex_reboot = modapi_symbol("_ZNK12_GLOBAL__N_134HakoniwaSequenceNrvDestroyToReboot7executeEPN2al11NerveKeeperE");
        g_nrv_play = ex_play ? nerve_object(ex_play) : 0;
        g_nrv_reboot = ex_reboot ? nerve_object(ex_reboot) : 0;
        printf("coop: the game's way to load another file in a stage %s\n", g_nrv_play && g_nrv_reboot ? "is known" : "was not found (the player goes to the title screen by hand)");
        g_reboot_way = g_nrv_play && g_nrv_reboot ? 1 : -1;
    }
    return g_nrv_play && g_nrv_reboot;
}
static void holder_ctor_hook(Ctx *c, void (*original)(Ctx *c)) {    /* GameDataHolder::GameDataHolder(const al::MessageSystem *) */
    uint64_t self = c->x[0];
    original(c);
    g_holder = self;
}
static void playing_file_hook(Ctx *c, void (*original)(Ctx *c)) {   /* GameDataHolder::setPlayingFileId(int) */
    int32_t id = (int32_t)c->x[1];
    g_holder = c->x[0];
    original(c);
    InterlockedExchange(&g_my_file, id);
    if (coop_is_host() && id != g_slot) {
        g_slot = id;
        if (coop_active() && !own_saves()) coop_send(0, SAVE_SLOT, &id, 4, 1);
    }
}

/* coop_save_drive, in a stage (the game's main thread, also offline: a client knows its own file when it joins), a few
 * times a second: the file this game plays, asked from the
 * game (GameDataHolder::getPlayingFileId). setPlayingFileId above is not called when a file is resumed from the title
 * menu ("Continue"): with only the hook a client that resumed never knew it plays the host's file, and the host never
 * told its file, so moons and coins were never shared. */
void coop_save_file_poll(Ctx *c) {
    static uint64_t f_get; static int looked;
    if (!looked) { looked = 1; f_get = modapi_symbol("_ZNK14GameDataHolder16getPlayingFileIdEv"); }
    if (!f_get || !g_holder) return;
    Ctx keep; memcpy(&keep, c, sizeof keep);
    c->x[0] = g_holder; call_guest(c, f_get);
    int32_t id = (int32_t)c->x[0];
    memcpy(c, &keep, sizeof keep);
    if (id < 0 || id > 15) return;
    if (id != g_my_file) InterlockedExchange(&g_my_file, id);
    if (coop_is_host() && id != g_slot) {
        g_slot = id;
        if (coop_active() && !own_saves()) coop_send(0, SAVE_SLOT, &id, 4, 1);
    }
}

/* ---- start */
static void restore_at_exit(void) {
    char dir[MAX_PATH];
    if (active_backup(dir, sizeof dir) && fs_save_replace(dir) == 0) { DeleteFileA(g_active); printf("coop: your own save is back\n"); }
}
void coop_save_install(void) {                              /* boot.c: before the code mods, while hooks go in */
    InitializeCriticalSection(&g_cs);
    paths();
    char dir[MAX_PATH];
    if (active_backup(dir, sizeof dir)) {                   /* the last co-op session did not end cleanly */
        if (fs_save_replace(dir) == 0) { DeleteFileA(g_active); printf("coop: your own save was restored from %s (the last online game did not end normally)\n", dir); }
        else printf("coop: the backup %s could not be restored; it stays for the next start\n", dir);
    }
    atexit(restore_at_exit);
    coop_set_handler(COOP_MSG_SAVE_FIRST, on_save);
    g_read_sync = modapi_symbol("_ZN22SaveDataAccessFunction21startSaveDataReadSyncEP14GameDataHolder");
    g_write = modapi_symbol("_ZN22SaveDataAccessFunction18startSaveDataWriteEP14GameDataHolder");
    g_set_nerve = modapi_symbol("_ZN2al8setNerveEPNS_9IUseNerveEPKNS_5NerveE");
    g_is_nerve = modapi_symbol("_ZN2al7isNerveEPKNS_9IUseNerveEPKNS_5NerveE");
    g_done_save = modapi_symbol("_ZN22SaveDataAccessFunction10isDoneSaveEP14GameDataHolder");
    g_enable_save = modapi_symbol("_ZN22SaveDataAccessFunction12isEnableSaveEPK14GameDataHolder");
    modapi_begin_install();
    modapi_hook_name("_ZN16HakoniwaSequence6updateEv", sequence_hook);
    if (g_write) {
        modapi_hook_name("_ZNK12_GLOBAL__N_131StageSceneStatePauseMenuNrvWait7executeEPN2al11NerveKeeperE", pause_wait_hook);
        modapi_hook_name("_ZN14GameDataHolder22updateRequireSaveFrameEv", require_frame_hook);
    }
    int bad = modapi_hook_name("_ZN14GameDataHolderC1EPKN2al13MessageSystemE", holder_ctor_hook)
            | modapi_hook_name("_ZN14GameDataHolder16setPlayingFileIdEi", playing_file_hook)
            | modapi_hook_name("_ZNK12_GLOBAL__N_121TitleMenuSceneNrvMenu7executeEPN2al11NerveKeeperE", title_menu_hook);
    if (bad || !g_read_sync) printf("coop: the save of online games cannot be shared in this game version (a game function was not found)\n");
}
