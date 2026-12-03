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
const char *fs_user_root(void);
int modapi_hook_name(const char *name, void (*fn)(Ctx *c, void (*original)(Ctx *c)));   /* modapi.c */
uint64_t modapi_symbol(const char *name);
void modapi_begin_install(void);
void dbg_toast(const char *heading, const char *title, const char *text);   /* debug_menu.c */

enum { SAVE_BEGIN = COOP_MSG_SAVE_FIRST, SAVE_CHUNK, SAVE_END, SAVE_SLOT, SAVE_POPUP };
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
static uint64_t g_send_to[COOP_MAX_PLAYERS]; static int g_nsend;   /* host: players who still get the save */
static volatile LONG g_backup_wanted, g_received, g_ready, g_restore_wanted;
static uint32_t g_rx_files, g_rx_bytes;
static char g_dir_host[MAX_PATH], g_dir_backups[MAX_PATH], g_active[MAX_PATH];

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

/* ---- host: sending the save */
typedef struct { uint64_t to; uint32_t files, bytes; int pass; } SendJob;
static void send_file(const char *rel, const char *path, void *user) {
    SendJob *j = user;
    if (strlen(rel) >= sizeof(((ChunkHdr *)0)->rel)) return;
    FILE *f = fopen(path, "rb");
    if (!f) return;
    fseek(f, 0, SEEK_END); long size = ftell(f); fseek(f, 0, SEEK_SET);
    j->files++; j->bytes += (uint32_t)size;
    if (j->pass) {
        uint8_t *b = malloc(sizeof(ChunkHdr) + CHUNK);
        uint32_t off = 0;
        do {                                                 /* an empty file is one empty chunk */
            ChunkHdr h; memset(&h, 0, sizeof h);
            snprintf(h.rel, sizeof h.rel, "%s", rel); h.offset = off; h.size = (uint32_t)size;
            size_t n = fread(b + sizeof h, 1, CHUNK, f);
            memcpy(b, &h, sizeof h);
            coop_send(j->to, SAVE_CHUNK, b, (uint32_t)(sizeof h + n), 1);
            off += (uint32_t)n;
            if (!n) break;
        } while (off < (uint32_t)size);
        free(b);
    }
    fclose(f);
}
static void send_save(uint64_t to) {
    char snap[MAX_PATH];                                     /* a copy first: the game may commit meanwhile */
    snprintf(snap, sizeof snap, "%s\\coop_send", fs_user_root());
    if (fs_save_copy(snap)) { printf("coop: the save could not be read for %llx\n", (unsigned long long)to); return; }
    SendJob j = {to, 0, 0, 0};
    each_file(snap, "", send_file, &j);                      /* pass 0: count */
    Begin b = {j.files, j.bytes, g_slot};
    coop_send(to, SAVE_BEGIN, &b, sizeof b, 1);
    j.files = j.bytes = 0; j.pass = 1;
    each_file(snap, "", send_file, &j);
    End e = {j.files, j.bytes};
    coop_send(to, SAVE_END, &e, sizeof e, 1);
    remove_all(snap);
    printf("coop: the save sent (%u files, %u KB)\n", j.files, j.bytes / 1024);
}

/* ---- the session's events (coop.c, the network thread) */
void coop_save_event(int ev, uint64_t who) {
    EnterCriticalSection(&g_cs);
    if (ev == COOP_EV_PLAYER_NEW && g_nsend < COOP_MAX_PLAYERS) g_send_to[g_nsend++] = who;
    if (ev == COOP_EV_JOINED) { InterlockedExchange(&g_backup_wanted, 1); InterlockedExchange(&g_received, 0); InterlockedExchange(&g_ready, 0); g_slot = -1; }
    if (ev == COOP_EV_ENDED) { InterlockedExchange(&g_ready, 0); if (coop_save_backup_active()) { InterlockedExchange(&g_restore_wanted, 1); fs_save_block(1); } g_nsend = 0; }
    LeaveCriticalSection(&g_cs);
}
void coop_save_tick(void) {                                  /* coop.c's network thread, after receiving */
    uint64_t to = 0;
    EnterCriticalSection(&g_cs);
    if (g_nsend) { to = g_send_to[0]; memmove(g_send_to, g_send_to + 1, sizeof g_send_to[0] * (size_t)--g_nsend); }
    LeaveCriticalSection(&g_cs);
    if (to && coop_active() && coop_is_host()) send_save(to);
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
}

/* ---- receiving (the network thread) */
static void on_save(uint64_t from, int type, const uint8_t *d, uint32_t n) {
    (void)from;
    if (coop_is_host()) {                                    /* clients send nothing of this range */
        return;
    }
    paths();
    if (type == SAVE_BEGIN && n >= sizeof(Begin)) {
        Begin b; memcpy(&b, d, sizeof b);
        remove_all(g_dir_host); CreateDirectoryA(g_dir_host, NULL);
        g_rx_files = g_rx_bytes = 0; g_slot = b.slot;
        InterlockedExchange(&g_received, 0); InterlockedExchange(&g_ready, 0);
        printf("coop: receiving the host's save (%u files, %u KB)\n", b.files, b.bytes / 1024);
    } else if (type == SAVE_CHUNK && n >= sizeof(ChunkHdr)) {
        ChunkHdr h; memcpy(&h, d, sizeof h); h.rel[sizeof h.rel - 1] = 0;
        if (strstr(h.rel, "..") || h.rel[0] == '\\' || strchr(h.rel, ':') || strchr(h.rel, '/')) return;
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
        if (e.files != g_rx_files || e.bytes != g_rx_bytes) { printf("coop: the host's save came incomplete (%u of %u files)\n", g_rx_files, e.files); return; }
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
    if (!coop_active() || !coop_is_host()) return;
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
    if (g_ready && coop_active() && !coop_is_host()) {
        int r = fs_save_replace(g_dir_host);
        static int said_r; if (r && said_r++ < 3) printf("coop: the save folder cannot be replaced yet (%d)\n", r);
        if (r == 0 && read_sync(c)) {
            InterlockedExchange(&g_ready, 0);
            char t[64]; if (g_slot >= 0) snprintf(t, sizeof t, "Choose file %d, the host's", g_slot + 1); else snprintf(t, sizeof t, "Choose the file the host plays");
            dbg_toast("ONLINE", "The host's save is loaded", t);
            printf("coop: the host's save is loaded\n");
        } else if (r == -2) { InterlockedExchange(&g_ready, 0); printf("coop: the host's save could not be put in place\n"); }
    } else if (g_restore_wanted && !coop_active() && active_backup(dir, sizeof dir)) {
        if (fs_save_replace(dir) == 0 && read_sync(c)) {
            DeleteFileA(g_active);
            fs_save_block(0);
            InterlockedExchange(&g_restore_wanted, 0);
            dbg_toast("ONLINE", "Your own save is back", "");
            printf("coop: your own save is back\n");
        }
    }
    original(c);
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
    if (coop_is_host() && id != g_slot) {
        g_slot = id;
        if (coop_active()) coop_send(0, SAVE_SLOT, &id, 4, 1);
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
    modapi_begin_install();
    int bad = modapi_hook_name("_ZN14GameDataHolderC1EPKN2al13MessageSystemE", holder_ctor_hook)
            | modapi_hook_name("_ZN14GameDataHolder16setPlayingFileIdEi", playing_file_hook)
            | modapi_hook_name("_ZNK12_GLOBAL__N_121TitleMenuSceneNrvMenu7executeEPN2al11NerveKeeperE", title_menu_hook);
    if (bad || !g_read_sync) printf("coop: the save of online games cannot be shared in this game version (a game function was not found)\n");
}
