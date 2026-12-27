/* coop_world.c - PC port, multiplayer stage 4: what the players share of the world (docs/MULTIPLAYER.md).
 *
 * Moons. A game's save keeps a got flag for each of the game's 1024 moons (GameDataFile: an array at +2464 of 0x238-byte
 * entries, the flag at +465; the index is the same in every game). Twice a second each game looks for flags that came on
 * and tells the others (COOP_MSG_MOON, reliable); the others set the moon with GameDataFile::setGotShine(int), the game's
 * own path (counts, the kingdom's list). A moon actor of the stage that becomes got that way goes away (killed); one this
 * game's Mario is collecting is not touched. Moons are taken over in every kingdom; every 5 s each game also sends all
 * its moons (COOP_MSG_MOONS), so none is missed. Purple coins, gold coins, broken objects and checkpoints: see below.
 *
 * Following the host. With "follow the host" on the host tells everyone its kingdom (world id) and stage every few
 * seconds and when it changes (COOP_MSG_WORLD). A client in another kingdom goes to the host's once the host is in that
 * kingdom's home stage (where travel lands), with GameDataFunction::tryChangeNextStage (a ChangeStageInfo to that stage's
 * start): the game's own stage change, so its loading and saving go as usual.
 *
 * Test aids: SMO_WORLD_WARP_AT=<frame>:<stage name> makes this game warp there (the host, to see the others follow);
 * SMO_WORLD_MOON_AT=<frame>:<moon index> gives this game that moon; SMO_WORLD_DEBUG=1 says what is sent. Frames are
 * counted while another player is in the same stage.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <windows.h>
#include "coop.h"
#include "coop_guest.h"
#include "smo_ui.h"

#define NMOON 1024
#define MAX_SHINES 128
#pragma pack(push, 1)
typedef struct { int32_t idx, world; } MoonMsg;
typedef struct { int32_t world; char stage[64]; } WorldMsg;
typedef struct { int32_t world, coin_world; char stage[64], id[128]; } CoinMsg;
typedef struct { uint8_t bits[NMOON / 8]; } MoonsMsg;
typedef struct { char stage[64], id[128]; } BreakMsg;
typedef struct { int32_t delta; } CoinsMsg;
typedef struct { char stage[64], id[128]; } CheckMsg;
typedef struct { int32_t world; char stage[64]; } WarpMsg;
#define MAX_WORLDS 64
typedef struct { int32_t status, level, nworld; uint8_t unlocked[MAX_WORLDS]; } HomeMsg;
typedef struct { int32_t n, world; uint8_t scenario[MAX_WORLDS], quest[MAX_WORLDS]; } StoryMsg;
#pragma pack(pop)
int coop_save_synced(void);                 /* coop_save.c: this game plays the session's save */

static struct { uint64_t world_id, got_shine_actor, set_got, change_ctor, change, coin_find, save_frame, pid_create, pid_string, is_alive, add_coin, cp_is_got, cp_set, cp_after, unlock, is_unlock, world_num, home_meter, home_alive; } F;
static CRITICAL_SECTION g_lock;
static volatile LONG g_ready;

/* game thread */
static uint8_t g_have[NMOON];               /* the flags as last seen */
static uint64_t g_have_file;                /* the GameDataFile they are of (0: not read yet) */
static uint64_t g_shine[MAX_SHINES];        /* the stage's moon actors */
static int g_nshine;
static int g_frame;
static int g_sent_world = -2; static char g_sent_stage[64]; static DWORD g_sent_at;
static DWORD g_warped_at;

/* network thread -> game thread */
static MoonMsg g_in[256]; static int g_nin;
static WorldMsg g_host_world; static int g_host_world_fresh;

static uint64_t file_of(uint64_t holder) { return holder ? *(uint64_t *)(uintptr_t)(holder + 32) : 0; }
static int got(uint64_t file, int i) {
    uint64_t arr = *(uint64_t *)(uintptr_t)(file + 2464);
    return arr && *(uint8_t *)(uintptr_t)(arr + (uint64_t)i * 0x238 + 465) != 0;
}
static int world_of(Ctx *c, uint64_t holder) { return F.world_id ? (int)(int32_t)gcall(c, F.world_id, holder, 0, 0, 0) : -1; }
/* GameDataFunction::tryChangeNextStage with a ChangeStageInfo(holder, entrance, stage, false, scenario -1 = as
 * the save has it, SubScenarioType 0): the game's own stage change */
static int change_stage_to(Ctx *c, uint64_t holder, const char *stage, const char *at, int scenario) {
    static __declspec(align(16)) uint8_t info[2048];
    static char st[64];
    static char entrance[64];
    if (!F.change_ctor || !F.change) return 0;
    snprintf(entrance, sizeof entrance, "%s", at);
    snprintf(st, sizeof st, "%s", stage);
    memset(info, 0, sizeof info);
    Ctx keep; memcpy(&keep, c, sizeof keep);
    c->x[0] = (uint64_t)(uintptr_t)info; c->x[1] = holder; c->x[2] = (uint64_t)(uintptr_t)entrance; c->x[3] = (uint64_t)(uintptr_t)st;
    c->x[4] = 0; c->x[5] = (uint64_t)(uint32_t)scenario; c->x[6] = 0;
    call_guest(c, F.change_ctor);
    memcpy(c, &keep, sizeof keep);
    return (int)(gcall(c, F.change, holder, (uint64_t)(uintptr_t)info, 0, 0) & 1);
}
static int change_stage_at(Ctx *c, uint64_t holder, const char *stage, const char *at) { return change_stage_to(c, holder, stage, at, -1); }
static int change_stage(Ctx *c, uint64_t holder, const char *stage) { return change_stage_at(c, holder, stage, "start"); }
static int debug(void) { static int d = -1; if (d < 0) d = getenv("SMO_WORLD_DEBUG") && getenv("SMO_WORLD_DEBUG")[0] == '1'; return d; }

static struct { uint64_t get_trans, set_z, reset_at, vel0; } D;
/* ---- purple coins (CoinCollect). GameDataFile::addCoinCollect(const al::PlacementId *) looks the coin up with
 * tryFindCoinCollectInfo(stage name, the placement id as a string), sets the entry's got flag (+316), counts it for the
 * kingdom (int array at +2560, index max(the int at +2544, 0)) and asks for a save (GameDataHolder at +2128,
 * setRequireSaveFrame). The getting game reads the key while that runs and tells the others; they do the same three steps
 * with the key, and a coin of their stage with that id goes away. */
#define MAX_COINS 128
static uint64_t g_coin[MAX_COINS]; static char g_coin_id[MAX_COINS][128]; static uint8_t g_coin_2d[MAX_COINS]; static int g_ncoin;   /* the stage's coins */
static int g_in_add; static uint64_t g_add_entry; static int g_add_was; static char g_add_stage[64], g_add_id[128];
static CoinMsg g_cin[64]; static int g_ncin;                 /* network thread -> game thread */
static CoinMsg g_cpend[256]; static int g_ncpend;            /* for a stage this game is not in yet (its coin actor goes there) */
#define BUFSTRING_VT_SLOT 0x7101e4f340ULL                   /* sead::BufferedSafeString's vtable (+16), as coop_player.c */
static void pid_text(Ctx *c, uint64_t pid, char *out, size_t cap) {
    out[0] = 0;
    if (!pid || !F.pid_string) return;
    struct { uint64_t vt; char *top; int32_t size; } buf = { *(uint64_t *)(uintptr_t)BUFSTRING_VT_SLOT + 16, out, (int32_t)cap };
    gcall(c, F.pid_string, pid, (uint64_t)(uintptr_t)&buf, 0, 0);
    out[cap - 1] = 0;
}
static void coin_listed(Ctx *c, void (*original)(Ctx *c), int flat) {
    uint64_t self = c->x[0], info = c->x[1];
    original(c);
    if (g_ncoin >= MAX_COINS || !F.pid_create) return;
    uint64_t pid = gcall(c, F.pid_create, info, 0, 0, 0);
    pid_text(c, pid, g_coin_id[g_ncoin], sizeof g_coin_id[0]);
    g_coin_2d[g_ncoin] = (uint8_t)flat;
    if (g_coin_id[g_ncoin][0]) g_coin[g_ncoin++] = self;
}
static void coin_init_hook(Ctx *c, void (*original)(Ctx *c)) { coin_listed(c, original, 0); }      /* CoinCollect::init(const ActorInitInfo &) */
static void coin2d_init_hook(Ctx *c, void (*original)(Ctx *c)) { coin_listed(c, original, 1); }    /* CoinCollect2D::init: those on the 2D walls */
static void coin_find_hook(Ctx *c, void (*original)(Ctx *c)) {      /* GameDataFile::tryFindCoinCollectInfo(stage, id) const */
    const char *stage = (const char *)(uintptr_t)c->x[1], *id = (const char *)(uintptr_t)c->x[2];
    original(c);
    if (g_in_add && !g_add_entry && c->x[0] && stage && id) {
        g_add_entry = c->x[0]; g_add_was = *(uint8_t *)(uintptr_t)(c->x[0] + 316);
        snprintf(g_add_stage, sizeof g_add_stage, "%s", stage); snprintf(g_add_id, sizeof g_add_id, "%s", id);
    }
}
static void coin_add_hook(Ctx *c, void (*original)(Ctx *c)) {       /* GameDataFile::addCoinCollect(const al::PlacementId *) */
    uint64_t file = c->x[0];
    g_in_add = 1; g_add_entry = 0;
    original(c);
    g_in_add = 0;
    if (!coop_active() || !g_add_entry || g_add_was || !*(uint8_t *)(uintptr_t)(g_add_entry + 316)) return;
    CoinMsg m; memset(&m, 0, sizeof m);
    m.coin_world = *(int32_t *)(uintptr_t)(file + 2544);
    uint64_t holder = coop_save_holder();
    m.world = holder ? world_of(c, holder) : -1;
    snprintf(m.stage, sizeof m.stage, "%s", g_add_stage); snprintf(m.id, sizeof m.id, "%s", g_add_id);
    coop_send(0, COOP_MSG_COIN, &m, sizeof m, 1);
    if (debug()) printf("coop: purple coin %s / %s got here, told the others\n", m.stage, m.id);
}
static int coin_apply(Ctx *c, uint64_t file, const CoinMsg *m, const char *my_stage) {   /* 1: done (or nothing to do) */
    uint64_t e = gcall(c, F.coin_find, file, (uint64_t)(uintptr_t)m->stage, (uint64_t)(uintptr_t)m->id, 0);
    if (e && !*(uint8_t *)(uintptr_t)(e + 316)) {
        *(uint8_t *)(uintptr_t)(e + 316) = 1;
        uint64_t counts = *(uint64_t *)(uintptr_t)(file + 2560);
        int w = m->coin_world > 0 ? m->coin_world : 0;
        if (counts) (*(int32_t *)(uintptr_t)(counts + (uint64_t)w * 4))++;
        uint64_t h = *(uint64_t *)(uintptr_t)(file + 2128);
        if (h && F.save_frame) gcall(c, F.save_frame, h, 0, 0, 0);
        printf("coop: purple coin %s / %s got by another player\n", m->stage, m->id);
    }
    if (strcmp(m->stage, my_stage)) return 0;                     /* its coin actor is in another stage: when this game goes there */
    for (int s = 0; s < g_ncoin; s++) {
        if (strcmp(g_coin_id[s], m->id) || !g_coin[s]) continue;
        uint64_t vt = *(uint64_t *)(uintptr_t)g_coin[s];
        if (vt) gcall(c, *(uint64_t *)(uintptr_t)(vt + 40), g_coin[s], 0, 0, 0);   /* LiveActor::kill */
        g_coin[s] = 0;
    }
    return 1;
}
static void apply_coins(Ctx *c, uint64_t file, int my_world, int follow, const char *my_stage) {
    CoinMsg in[64]; int n;
    EnterCriticalSection(&g_lock); n = g_ncin; memcpy(in, g_cin, sizeof(CoinMsg) * (size_t)n); g_ncin = 0; LeaveCriticalSection(&g_lock);
    for (int k = 0; k < n; k++) {
        (void)follow; (void)my_world;
        if (!coin_apply(c, file, &in[k], my_stage) && g_ncpend < 256) g_cpend[g_ncpend++] = in[k];
    }
    for (int k = 0; k < g_ncpend; k++)                             /* the stage of a coin got elsewhere, now entered */
        if (!strcmp(g_cpend[k].stage, my_stage) && g_ncoin) { coin_apply(c, file, &g_cpend[k], my_stage); g_cpend[k--] = g_cpend[--g_ncpend]; }
}

/* TEST AID: SMO_WORLD_PURPLE_AT=<s>:<first>:<n>[,<s>:<first>:<n> ...]: s seconds after two play this game's player is put on
 * n of the stage's purple coins, one after another, beginning with the first-th still there (negative: from the end), and
 * the game collects them as always; "2d" as <first> takes those of the 2D walls, by the game's addCoinCollect. The log
 * gets the count and the coins still here whenever they change. */
static void coins_test(Ctx *c, uint64_t file, const char *my_stage) {
    static const char *p; static int read, left, dir, flat, at; static DWORD t0, next; static int was_n = -1, was_a = -1, was_c = -1;
    if (!read) { read = 1; p = getenv("SMO_WORLD_PURPLE_AT"); }
    if (!p || !F.is_alive) return;
    uint64_t ids[8]; float pos[8][3]; DWORD now = GetTickCount();
    if (!t0) { if (coop_player_near(ids, pos, 8) > 0) t0 = now; return; }
    uint64_t counts = *(uint64_t *)(uintptr_t)(file + 2560); int w = *(int32_t *)(uintptr_t)(file + 2544);
    int n = counts ? *(int32_t *)(uintptr_t)(counts + (uint64_t)(w > 0 ? w : 0) * 4) : -1, alive = 0;
    for (int i = 0; i < g_ncoin; i++) alive += g_coin[i] && (gcall(c, F.is_alive, g_coin[i], 0, 0, 0) & 1);
    if (n != was_n || alive != was_a || g_ncoin != was_c) {
        int f = 0; for (int i = 0; i < g_ncoin; i++) f += g_coin_2d[i];
        was_n = n; was_a = alive; was_c = g_ncoin;
        printf("coop: test purple: %d s, %s: count %d, coins here %d of %d (%d in 2D)\n", (int)((now - t0) / 1000), my_stage, n, alive, g_ncoin, f);
    }
    if (!left) {
        int s, k; char what[16];
        if (*p && sscanf(p, "%d:%15[^:]:%d", &s, what, &k) == 3 && now - t0 > (DWORD)s * 1000) {
            flat = !strcmp(what, "2d"); at = flat ? 0 : atoi(what); dir = at < 0 ? -1 : 1; if (at < 0) at = g_ncoin - 1;
            left = k; next = 0; p = strchr(p, ','); p = p ? p + 1 : "";
        }
        return;
    }
    if (now < next) return;
    next = now + 1500;
    for (; at >= 0 && at < g_ncoin; at += dir) {
        if (!g_coin[at] || g_coin_2d[at] != flat || !(gcall(c, F.is_alive, g_coin[at], 0, 0, 0) & 1)) continue;
        uint64_t pid = *(uint64_t *)(uintptr_t)(g_coin[at] + 0x118), add = modapi_symbol("_ZN12GameDataFile14addCoinCollectEPKN2al11PlacementIdE");
        left--;
        printf("coop: test purple: to coin %d %s%s\n", at, g_coin_id[at], flat ? " (2D)" : "");
        if (flat) { if (pid && add) gcall(c, add, file, pid, 0, 0); }
        else {
            static __declspec(align(16)) float v[4];
            const float *q = D.get_trans ? (const float *)(uintptr_t)gcall(c, D.get_trans, g_coin[at], 0, 0, 0) : NULL;
            if (q && D.reset_at) { memcpy(v, q, 12); gcall(c, D.reset_at, coop_player_local(0), (uint64_t)(uintptr_t)v, 0, 0); }
        }
        at += dir;
        return;
    }
    left = 0;
}

/* ---- coins: one purse for everyone. GameDataFile keeps the count at +1496 (at most 9999); everything that changes it
 * (a coin got, a shop, the coins lost by a miss) goes through GameDataFile::addCoin. Each game looks at its count every
 * frame and tells the others the change (COOP_MSG_COINS, reliable); they add the same with GameDataFile::addCoin. */
static uint32_t COIN_OFF = 1496;                           /* read from addCoin's first instruction (coop_world_install) */
static int32_t g_coins_seen = -1;                          /* the count as last seen (-1: not yet) */
static int32_t g_coin_in; static int g_coin_in_n;           /* network thread -> game thread: the changes that came */
static void coins_tick(Ctx *c, uint64_t file) {
    int32_t now = *(int32_t *)(uintptr_t)(file + COIN_OFF);
    if (g_coins_seen >= 0 && now != g_coins_seen) {
        CoinsMsg m = {now - g_coins_seen};
        coop_send(0, COOP_MSG_COINS, &m, sizeof m, 1);
        if (debug()) printf("coop: coins %d -> %d here, told the others\n", g_coins_seen, now);
    }
    int32_t in; int n;
    EnterCriticalSection(&g_lock); in = g_coin_in; n = g_coin_in_n; g_coin_in = 0; g_coin_in_n = 0; LeaveCriticalSection(&g_lock);
    if (n && in && F.add_coin) {
        gcall(c, F.add_coin, file, (uint64_t)(uint32_t)in, 0, 0);
        printf("coop: coins %+d from the others (%d -> %d)\n", in, now, *(int32_t *)(uintptr_t)(file + COIN_OFF));
    }
    g_coins_seen = *(int32_t *)(uintptr_t)(file + COIN_OFF);
}

/* ---- objects that break (bricks, rocks and walls of the map, crystals, cacti ...) and gold coins. Each is listed when
 * made, with its placement id (the same in every game). A listed one that dies in this game (broken or collected here) is
 * told to the others (COOP_MSG_BREAK); there the one with that id in the same stage goes away (killed: its pieces and
 * what it held, coins, stay with the one who broke it; a coin's value comes through the shared purse, COOP_MSG_COINS).
 * Not kept in the save: like in a game alone they are back when the stage is made again. Coins of a ring, a rail or a
 * stack are made by their group with the group's placement id: the second, third ... with the same id get "#2", "#3" ...
 * appended, in the order they are made, which is the same in every game. */
#define MAX_BREAK 4096
static uint64_t g_brk[MAX_BREAK]; static char g_brk_id[MAX_BREAK][64]; static uint8_t g_brk_alive[MAX_BREAK], g_brk_coin[MAX_BREAK]; static int g_nbrk;
static BreakMsg g_bin[64]; static int g_nbin;              /* network thread -> game thread */
static void break_list(Ctx *c, uint64_t self, uint64_t info, int coin) {
    if (g_nbrk >= MAX_BREAK || !F.pid_create) return;
    for (int i = 0; i < g_nbrk; i++) if (g_brk[i] == self) return;   /* a class's init calls its base's */
    uint64_t pid = gcall(c, F.pid_create, info, 0, 0, 0);
    char id[128]; pid_text(c, pid, id, sizeof id);
    if (!id[0] || strlen(id) + 6 >= sizeof g_brk_id[0]) return;
    int same = 0;
    for (int i = 0; i < g_nbrk; i++) { const char *h = strchr(g_brk_id[i], '#'); size_t n = h ? (size_t)(h - g_brk_id[i]) : strlen(g_brk_id[i]); if (n == strlen(id) && !memcmp(g_brk_id[i], id, n)) same++; }
    if (same) snprintf(g_brk_id[g_nbrk], sizeof g_brk_id[0], "%s#%d", id, same + 1);
    else snprintf(g_brk_id[g_nbrk], sizeof g_brk_id[0], "%s", id);
    g_brk_alive[g_nbrk] = 2;                                    /* not looked at yet */
    g_brk_coin[g_nbrk] = (uint8_t)coin;
    g_brk[g_nbrk++] = self;
}
static void break_init_hook(Ctx *c, void (*original)(Ctx *c)) {     /* <a breakable>::init(const ActorInitInfo &) */
    uint64_t self = c->x[0], info = c->x[1];
    original(c);
    break_list(c, self, info, 0);
}
static int g_stage_made;                                       /* the stage plays (coop_world_tick ran since StageScene::init) */
static void coin_gold_init_hook(Ctx *c, void (*original)(Ctx *c)) { /* Coin::init and its kin (gold coins) */
    uint64_t self = c->x[0], info = c->x[1];
    original(c);
    if (!g_stage_made) break_list(c, self, info, 1);   /* made with the stage: coins made later (an enemy's, a block's)
                                                          may come in another order in each game, so their "#n" would not match */
}
static void breaks_tick(Ctx *c, const char *my_stage) {
    BreakMsg in[64]; int n;
    EnterCriticalSection(&g_lock); n = g_nbin; memcpy(in, g_bin, sizeof(BreakMsg) * (size_t)n); g_nbin = 0; LeaveCriticalSection(&g_lock);
    for (int k = 0; k < n; k++) {
        if (strcmp(in[k].stage, my_stage)) continue;
        for (int i = 0; i < g_nbrk; i++) {
            if (!g_brk[i] || strcmp(g_brk_id[i], in[k].id)) continue;
            if (gcall(c, F.is_alive, g_brk[i], 0, 0, 0) & 1) {
                uint64_t vt = *(uint64_t *)(uintptr_t)g_brk[i];
                if (vt) gcall(c, *(uint64_t *)(uintptr_t)(vt + 40), g_brk[i], 0, 0, 0);   /* LiveActor::kill */
                if (debug()) printf("coop: %s broken by another player\n", in[k].id);
            }
            g_brk_alive[i] = 0;                                 /* gone: not told back */
        }
    }
    for (int i = 0; i < g_nbrk; i++) {
        if (!g_brk[i]) continue;
        uint8_t a = (uint8_t)(gcall(c, F.is_alive, g_brk[i], 0, 0, 0) & 1);
        if (g_brk_alive[i] == 1 && !a && my_stage[0]) {
            BreakMsg m; memset(&m, 0, sizeof m);
            snprintf(m.stage, sizeof m.stage, "%s", my_stage); snprintf(m.id, sizeof m.id, "%s", g_brk_id[i]);
            coop_send(0, COOP_MSG_BREAK, &m, sizeof m, 1);
            if (debug()) printf("coop: %s broken here, told the others\n", m.id);
        }
        g_brk_alive[i] = a;
    }
}

/* ---- checkpoint flags. GameDataFunction::setCheckpointId(writer, placement id) is how a flag the player reaches becomes
 * got (then it is on the map's warp list; registerCheckpointTrans only notes where each flag stands, when the stage is
 * made). The getting game tells the others (COOP_MSG_CHECKPOINT: stage, the flag's placement id); they set the same flag
 * with their own flag actor's placement id and raise it (CheckpointFlag::setAfter). A flag of a stage this game is not
 * in waits until it goes there. */
#define MAX_CP 64
static uint64_t g_cp[MAX_CP], g_cp_pid[MAX_CP]; static char g_cp_id[MAX_CP][128]; static int g_ncp;
static CheckMsg g_kin[32]; static int g_nkin;                 /* network thread -> game thread */
static CheckMsg g_kpend[128]; static int g_nkpend;            /* for a stage this game is not in yet */
static int g_cp_applying;
static void cp_init_hook(Ctx *c, void (*original)(Ctx *c)) {        /* CheckpointFlag::init(const ActorInitInfo &) */
    uint64_t self = c->x[0], info = c->x[1];
    original(c);
    if (g_ncp >= MAX_CP || !F.pid_create) return;
    for (int i = 0; i < g_ncp; i++) if (g_cp[i] == self) return;
    uint64_t pid = gcall(c, F.pid_create, info, 0, 0, 0);
    pid_text(c, pid, g_cp_id[g_ncp], sizeof g_cp_id[0]);
    if (!g_cp_id[g_ncp][0]) return;
    g_cp_pid[g_ncp] = pid; g_cp[g_ncp++] = self;
}
static char g_cp_stage[64];                                   /* the stage this game is in (coop_world_tick) */
static void cp_set_hook(Ctx *c, void (*original)(Ctx *c)) {        /* GameDataFunction::setCheckpointId(writer, pid) */
    uint64_t holder = c->x[0], pid = c->x[1];
    int was = !g_cp_applying && coop_active() && pid && F.cp_is_got ? (int)(gcall(c, F.cp_is_got, holder, pid, 0, 0) & 1) : 1;
    original(c);
    if (was || !g_cp_stage[0] || !coop_save_synced()) return;
    if (!(gcall(c, F.cp_is_got, holder, pid, 0, 0) & 1)) return;
    CheckMsg m; memset(&m, 0, sizeof m);
    snprintf(m.stage, sizeof m.stage, "%s", g_cp_stage);
    pid_text(c, pid, m.id, sizeof m.id);
    if (!m.id[0]) return;
    coop_send(0, COOP_MSG_CHECKPOINT, &m, sizeof m, 1);
    if (debug()) printf("coop: checkpoint %s / %s reached here, told the others\n", m.stage, m.id);
}
static int cp_apply(Ctx *c, uint64_t holder, const CheckMsg *m, const char *my_stage) {    /* 1: done */
    if (strcmp(m->stage, my_stage)) return 0;
    for (int i = 0; i < g_ncp; i++) {
        if (!g_cp[i] || strcmp(g_cp_id[i], m->id)) continue;
        if (gcall(c, F.cp_is_got, holder, g_cp_pid[i], 0, 0) & 1) return 1;
        g_cp_applying = 1;
        gcall(c, F.cp_set, holder, g_cp_pid[i], 0, 0);
        g_cp_applying = 0;
        if (F.cp_after) gcall(c, F.cp_after, g_cp[i], 0, 0, 0);
        printf("coop: checkpoint %s / %s reached by another player\n", m->stage, m->id);
        return 1;
    }
    return 1;                                                     /* no such flag in this stage: nothing to do */
}
static void checkpoints_tick(Ctx *c, uint64_t holder, const char *my_stage) {
    CheckMsg in[32]; int n;
    snprintf(g_cp_stage, sizeof g_cp_stage, "%s", my_stage);
    EnterCriticalSection(&g_lock); n = g_nkin; memcpy(in, g_kin, sizeof(CheckMsg) * (size_t)n); g_nkin = 0; LeaveCriticalSection(&g_lock);
    for (int k = 0; k < n; k++) if (!cp_apply(c, holder, &in[k], my_stage) && g_nkpend < 128) g_kpend[g_nkpend++] = in[k];
    if (g_ncp) for (int k = 0; k < g_nkpend; k++)                  /* a flag reached elsewhere, its stage now entered */
        if (!strcmp(g_kpend[k].stage, my_stage)) { cp_apply(c, holder, &g_kpend[k], my_stage); g_kpend[k--] = g_kpend[--g_nkpend]; }
}

/* ---- shops. GameDataFile::buyItem(const ShopItem::ItemInfo *, bool) puts a bought costume, cap, souvenir or sticker into
 * the save: the item's type (ItemInfo +132, 0..3) picks one of four lists of 64 names (+1776 ... +1800), its name
 * (ItemInfo +4) goes into the first empty place, then a save is asked for; with the bool the game also counts what is
 * bought (achievements). That is all buyItem and isBuyItem read of the ItemInfo, so the others are told the type and the
 * name (COOP_MSG_ITEM) and buy it the same way with an ItemInfo of their own made of those two. The coins come through
 * the purse (COOP_MSG_COINS); a moon bought is a moon (COOP_MSG_MOON).
 *
 * Purple coins: a kingdom's purple coins to spend are those got (+2560, an int per kingdom) minus those paid
 * (+1512, the same); GameDataFile::useCoinCollect(n) adds n to the paid ones of the kingdom at +2544. The paying game
 * tells the others (COOP_MSG_PURPLE_USE: that kingdom index, n), they add the same and ask for a save. */
typedef struct { int32_t type, count; char name[128]; } ItemMsg;
typedef struct { int32_t coin_world, n; } PurpleUseMsg;
static ItemMsg g_iin[32]; static int g_niin;                   /* network thread -> game thread */
static PurpleUseMsg g_uin[32]; static int g_nuin;
static int g_item_applying;
static uint64_t ITEM_IS_BUY;                                   /* GameDataFile::isBuyItem(const ShopItem::ItemInfo *) const */
static void item_buy_hook(Ctx *c, void (*original)(Ctx *c)) {   /* GameDataFile::buyItem(const ShopItem::ItemInfo *, bool) */
    uint64_t file = c->x[0], info = c->x[1]; int count = (int)(c->x[2] & 1);
    int was = g_item_applying || !info || !ITEM_IS_BUY || !coop_active() ? 1 : (int)(gcall(c, ITEM_IS_BUY, file, info, 0, 0) & 1);
    original(c);
    if (was || !coop_save_synced() || !(gcall(c, ITEM_IS_BUY, file, info, 0, 0) & 1)) return;
    ItemMsg m; memset(&m, 0, sizeof m);
    m.type = *(int32_t *)(uintptr_t)(info + 132); m.count = count;
    memcpy(m.name, (const void *)(uintptr_t)(info + 4), sizeof m.name - 1);
    if (!m.name[0]) return;
    coop_send(0, COOP_MSG_ITEM, &m, sizeof m, 1);
    printf("coop: %s (shop item type %d) bought here, told the others\n", m.name, m.type);
}
static void purple_use_hook(Ctx *c, void (*original)(Ctx *c)) { /* GameDataFile::useCoinCollect(int) */
    uint64_t file = c->x[0]; int32_t n = (int32_t)c->x[1];
    int32_t w = *(int32_t *)(uintptr_t)(file + 2544);
    original(c);
    if (!coop_active() || !coop_save_synced() || !n) return;
    PurpleUseMsg m = {w > 0 ? w : 0, n};
    coop_send(0, COOP_MSG_PURPLE_USE, &m, sizeof m, 1);
    printf("coop: %d purple coins of kingdom %d paid here, told the others\n", n, m.coin_world);
}
static int purple_left(uint64_t file, int w) {
    uint64_t got = *(uint64_t *)(uintptr_t)(file + 2560), paid = *(uint64_t *)(uintptr_t)(file + 1512);
    return got && paid ? *(int32_t *)(uintptr_t)(got + (uint64_t)w * 4) - *(int32_t *)(uintptr_t)(paid + (uint64_t)w * 4) : -1;
}
static void shops_tick(Ctx *c, uint64_t file) {
    ItemMsg in[32]; PurpleUseMsg use[32]; int n, nu;
    EnterCriticalSection(&g_lock);
    n = g_niin; memcpy(in, g_iin, sizeof(ItemMsg) * (size_t)n); g_niin = 0;
    nu = g_nuin; memcpy(use, g_uin, sizeof(PurpleUseMsg) * (size_t)nu); g_nuin = 0;
    LeaveCriticalSection(&g_lock);
    static uint64_t buy;
    if (!buy) buy = modapi_symbol("_ZN12GameDataFile7buyItemEPKN8ShopItem8ItemInfoEb");
    for (int k = 0; k < n && buy && ITEM_IS_BUY; k++) {
        static __declspec(align(16)) uint8_t info[256];
        memset(info, 0, sizeof info);
        memcpy(info + 4, in[k].name, sizeof in[k].name);
        *(int32_t *)(info + 132) = in[k].type;
        if (gcall(c, ITEM_IS_BUY, file, (uint64_t)(uintptr_t)info, 0, 0) & 1) continue;      /* had it already */
        g_item_applying = 1;
        gcall(c, buy, file, (uint64_t)(uintptr_t)info, (uint64_t)(uint32_t)in[k].count, 0);
        g_item_applying = 0;
        printf("coop: %s (shop item type %d) bought by another player%s\n", in[k].name, in[k].type,
               gcall(c, ITEM_IS_BUY, file, (uint64_t)(uintptr_t)info, 0, 0) & 1 ? "" : ": not taken (no room in the list?)");
    }
    for (int k = 0; k < nu; k++) {
        uint64_t paid = *(uint64_t *)(uintptr_t)(file + 1512);
        if (!paid || use[k].coin_world < 0 || use[k].coin_world >= MAX_WORLDS) continue;
        int was = purple_left(file, use[k].coin_world);
        *(int32_t *)(uintptr_t)(paid + (uint64_t)use[k].coin_world * 4) += use[k].n;
        uint64_t h = *(uint64_t *)(uintptr_t)(file + 2128);
        if (h && F.save_frame) gcall(c, F.save_frame, h, 0, 0, 0);
        printf("coop: %d purple coins of kingdom %d paid by another player (left %d -> %d)\n", use[k].n, use[k].coin_world, was, purple_left(file, use[k].coin_world));
    }
    /* TEST AID: SMO_WORLD_BUY_AT=<stage frames>:<list 0..3>[:<n>] buys n items (default 1) of that list of the shops'
     * items (GameDataHolder +272/+288/+304/+320: count, then the ItemInfo pointers) not bought yet, through the game's
     * buyItem; SMO_WORLD_PURPLE_PAY_AT=<stage frames>:<n> pays n purple coins of this kingdom through useCoinCollect. */
    static int buy_at = -1, buy_list, buy_n, pay_at = -1, pay_n, frames, seen;
    if (buy_at < 0) {
        const char *e = getenv("SMO_WORLD_BUY_AT"); buy_at = 0;
        if (e && sscanf(e, "%d:%d:%d", &buy_at, &buy_list, &buy_n) < 3) buy_n = 1;
        e = getenv("SMO_WORLD_PURPLE_PAY_AT"); pay_at = 0;
        if (e && strchr(e, ':')) { pay_at = atoi(e); pay_n = atoi(strchr(e, ':') + 1); }
    }
    uint64_t ids[8]; float pos[8][3];
    if (coop_player_near(ids, pos, 8) > 0) seen = 1;
    if (seen) frames++;
    if (buy_at > 0 && frames >= buy_at && buy_n > 0 && buy && ITEM_IS_BUY && buy_list >= 0 && buy_list < 4) {
        uint64_t h = *(uint64_t *)(uintptr_t)(file + 2128);
        int32_t cnt = h ? *(int32_t *)(uintptr_t)(h + 272 + (uint64_t)buy_list * 16) : 0;
        uint64_t arr = h ? *(uint64_t *)(uintptr_t)(h + 280 + (uint64_t)buy_list * 16) : 0;
        int done = 0;
        for (int i = 0; arr && i < cnt && !done; i++) {
            uint64_t it = *(uint64_t *)(uintptr_t)(arr + (uint64_t)i * 8);
            if (!it || gcall(c, ITEM_IS_BUY, file, it, 0, 0) & 1) continue;
            printf("coop: test buy: %s (list %d, type %d) here\n", (const char *)(uintptr_t)(it + 4), buy_list, *(int32_t *)(uintptr_t)(it + 132));
            gcall(c, buy, file, it, 1, 0);
            done = 1;
        }
        if (!done) { printf("coop: test buy: nothing left to buy in list %d (%d items)\n", buy_list, cnt); buy_n = 0; }
        else { buy_n--; buy_at = frames + 60; }
    }
    if (pay_at > 0 && frames >= pay_at) {
        static uint64_t use_fn; if (!use_fn) use_fn = modapi_symbol("_ZN12GameDataFile14useCoinCollectEi");
        int w = *(int32_t *)(uintptr_t)(file + 2544); if (w < 0) w = 0;
        printf("coop: test pay %d purple coins of kingdom %d here (left %d)\n", pay_n, w, purple_left(file, w));
        if (use_fn) gcall(c, use_fn, file, (uint64_t)(uint32_t)pay_n, 0, 0);
        printf("coop: test pay: left %d\n", purple_left(file, w));
        pay_at = 0;
    }
}

/* ---- the Odyssey. Its state is GameProgressData (GameDataFile + HOME_DATA): a status that only goes up (1 activated,
 * 2 launched, 3 found Bowser, 4 crashed, 5 repaired, 6 attacked by the boss, 7 repaired by the crashed boss: each of the
 * game's setters takes the next step only), the Odyssey's level (moons given to it, up to 9) and which kingdoms are
 * unlocked (a byte each; GameProgressData::unlockNextWorld(world id) unlocks one once, with the route it opens). Each
 * game sends its state when it changes and every 5 s (COOP_MSG_HOME); the others take the higher status and level and
 * unlock what they lack through unlockNextWorld, the game's own path. The Odyssey on screen (ShineTowerRocket) asks for
 * the status every frame by itself; its level and moon meter are set up once (rs::setupHomeMeter, when it appears), so
 * after a change from another player that is done again (also when it is out of view, where its control() does not run). */
static uint32_t HOME_DATA = 1704, HOME_STATUS = 52, HOME_LEVEL = 56;      /* read from the game's code (coop_world_install) */
static HomeMsg g_home_in; static int g_home_fresh;                         /* network thread -> game thread */
static HomeMsg g_home_seen; static int g_home_sent_frame = -1000;
static int g_home_applying;
static uint64_t g_rocket[4]; static int g_nrocket;                          /* the Odysseys placed in this stage */
static void rocket_hook(Ctx *c, void (*original)(Ctx *c)) {               /* ShineTowerRocket::initAfterPlacement() */
    uint64_t self = c->x[0];
    original(c);
    if (g_nrocket < 4) g_rocket[g_nrocket++] = self;
}
static void home_redraw(Ctx *c) {                                          /* its level and meter, after another player's change */
    for (int i = 0; i < g_nrocket && F.home_meter; i++) {
        uint64_t alive = gcall(c, F.home_alive, g_rocket[i], 0, 0, 0) & 1;
        if (alive) gcall(c, F.home_meter, g_rocket[i], 0, 0, 0);
        if (alive) printf("coop: the Odyssey here shows the change\n");   /* one not out yet sets its meter up when it comes out */
    }
}
static int home_state(Ctx *c, uint64_t file, HomeMsg *m) {
    uint64_t pd = *(uint64_t *)(uintptr_t)(file + HOME_DATA);
    if (!pd) return 0;
    memset(m, 0, sizeof *m);
    m->status = *(int32_t *)(uintptr_t)(pd + HOME_STATUS);
    m->level = *(int32_t *)(uintptr_t)(pd + HOME_LEVEL);
    uint64_t list = *(uint64_t *)(uintptr_t)(pd + 64);           /* the WorldList it was made with */
    int n = list && F.world_num ? (int)(int32_t)gcall(c, F.world_num, list, 0, 0, 0) : 0;
    m->nworld = n < 0 ? 0 : n > MAX_WORLDS ? MAX_WORLDS : n;
    for (int i = 0; i < m->nworld; i++) m->unlocked[i] = (uint8_t)(gcall(c, F.is_unlock, pd, (uint64_t)(uint32_t)i, 0, 0) & 1);
    return 1;
}
static void unlock_hook(Ctx *c, void (*original)(Ctx *c)) {          /* GameProgressData::unlockNextWorld(int world id) */
    int id = (int)(int32_t)c->x[1];
    original(c);
    if (!g_home_applying && debug()) printf("coop: kingdom %d unlocked here\n", id);
    g_home_sent_frame = -1000;                                     /* told with the next tick */
}
static void home_tick(Ctx *c, uint64_t file) {
    uint64_t pd = *(uint64_t *)(uintptr_t)(file + HOME_DATA);
    HomeMsg in, now; int fresh;
    if (!pd || !home_state(c, file, &now)) return;
    EnterCriticalSection(&g_lock); fresh = g_home_fresh; in = g_home_in; g_home_fresh = 0; LeaveCriticalSection(&g_lock);
    if (fresh) {
        if (in.status > now.status && in.status <= 7) {
            printf("coop: the Odyssey's status %d -> %d (another player)\n", now.status, in.status);
            *(int32_t *)(uintptr_t)(pd + HOME_STATUS) = in.status;
        }
        if (in.level > now.level && in.level <= 9) {
            printf("coop: the Odyssey's level %d -> %d (another player)\n", now.level, in.level);
            *(int32_t *)(uintptr_t)(pd + HOME_LEVEL) = in.level;
            home_redraw(c);
        }
        for (int i = 0; i < in.nworld && i < now.nworld; i++)
            if (in.unlocked[i] && !now.unlocked[i]) {
                g_home_applying = 1;
                gcall(c, F.unlock, pd, (uint64_t)(uint32_t)i, 0, 0);
                g_home_applying = 0;
                printf("coop: kingdom %d unlocked by another player\n", i);
            }
        home_state(c, file, &now);
        g_home_seen = now;                                         /* what came is no news to send back */
    }
    if (memcmp(&now, &g_home_seen, sizeof now) || g_frame - g_home_sent_frame >= 300) {
        if (debug() && memcmp(&now, &g_home_seen, sizeof now))
            printf("coop: the Odyssey here: status %d, level %d, told the others\n", now.status, now.level);
        g_home_seen = now; g_home_sent_frame = g_frame;
        coop_send(0, COOP_MSG_HOME, &now, sizeof now, 1);
    }
}

/* StageScene::init (coop_enemy.c's hook): a new stage, its moon actors come with it */
static int g_ncounter;                                         /* the moon counters on screen (below) */
void coop_world_scene_begin(void) { g_nrocket = 0; g_nshine = 0; g_ncoin = 0; g_nbrk = 0; g_ncp = 0; g_ncounter = 0; g_stage_made = 0; }
static void shine_init_hook(Ctx *c, void (*original)(Ctx *c)) {   /* Shine::init(const ActorInitInfo&) */
    uint64_t self = c->x[0];
    original(c);
    if (g_nshine < MAX_SHINES) g_shine[g_nshine++] = self;
}

/* The moons at the top left: the game writes them when the stage starts and when this Mario gets one. The function that does
 * has no name: the call after GameDataFunction::getCurrentShineNum in ShineCounter::tryStartWait, f(counter, moons). */
#define MAX_COUNTERS 4
static uint64_t g_counter[MAX_COUNTERS], g_counter_set, g_counter_num;
static void counter_hook(Ctx *c, void (*original)(Ctx *c)) {   /* ShineCounter::ShineCounter(const char*, const LayoutInitInfo&) */
    uint64_t self = c->x[0];
    original(c);
    if (g_ncounter < MAX_COUNTERS) g_counter[g_ncounter++] = self;
}
static void counter_install(void) {
    uint64_t num = modapi_symbol("_ZN16GameDataFunction18getCurrentShineNumE22GameDataHolderAccessor"), f = modapi_symbol("_ZN12ShineCounter12tryStartWaitEv");
    int after = 0;
    for (int i = 0; num && f && i < 40 && !g_counter_set; i++) {
        uint64_t at = f + 4ull * (unsigned)i; uint32_t ins = *(const uint32_t *)(uintptr_t)at;
        if (ins == 0xd65f03c0u) break;                         /* ret */
        if ((ins & 0xfc000000u) != 0x94000000u) continue;      /* bl */
        uint64_t to = at + (int64_t)((int32_t)(ins << 6) >> 4);
        if (after) g_counter_set = to;
        else after = to == num;
    }
    if (!g_counter_set) { printf("coop: the moon counter's function was not found: moons of the others show there after the next loading\n"); return; }
    g_counter_num = num;
    modapi_hook_name("_ZN12ShineCounterC1EPKcRKN2al14LayoutInitInfoE", counter_hook);
    modapi_hook_name("_ZN12ShineCounterC2EPKcRKN2al14LayoutInitInfoE", counter_hook);
}
static void counter_show(Ctx *c, uint64_t holder) {
    if (!g_ncounter || !g_counter_set) return;
    uint64_t n = gcall(c, g_counter_num, holder, 0, 0, 0) & 0xffffffffu;
    for (int i = 0; i < g_ncounter; i++) gcall(c, g_counter_set, g_counter[i], n, 0, 0);
    if (debug()) printf("coop: the moon counter shows %d now (%d counters)\n", (int)n, g_ncounter);
}

uint64_t g_coop_scene;                                         /* StageScene::init's scene (coop_enemy.c) */
/* ---- how far the story is: the save has two numbers for each kingdom, its scenario (which objects, bosses and people its
 * stages have) and its main quest. The game raises them where a story moon is collected: the scenario with the stage change
 * after a multi moon. Each game sends its own when they change and every 5 s; the others take the one that is further on:
 * the main quest goes up, the scenarios have an order of their own (story_rank). Who stands in that kingdom's home stage goes there anew with the next scenario, as the collector does; in any other
 * stage the number is enough, the kingdom is made after it on the way back. */
static const char *home_stage(int w);
static uint32_t SCENARIO_OFF, QUEST_OFF;                       /* GameDataFile: int *, one a kingdom (story_install) */
static struct { uint64_t demo, reset_temp, save, ending, rock, is_clear; uint32_t list; } ST;
static StoryMsg g_story_in[8]; static int g_nstory;            /* network thread -> game thread (g_lock) */
static StoryMsg g_story_seen;                                  /* this game's, as last sent (number + 1, 0 = none) */
/* The furthest of the others [0], and of those who were in that kingdom themselves [1]. Leaving a kingdom makes its story
 * done in the save of who leaves (GameDataFile::startStage): who still plays there must not be moved on by that. */
static StoryMsg g_story_far[2];
static int g_story_frame;
static int32_t *story_list(uint64_t file, uint32_t off) { return off ? (int32_t *)(uintptr_t)*(uint64_t *)(uintptr_t)(file + off) : NULL; }
static StoryMsg g_story_last;                                  /* what came last (the test aid) */
static void story_forget(void) {
    EnterCriticalSection(&g_lock); g_nstory = 0; LeaveCriticalSection(&g_lock);
    memset(g_story_far, 0, sizeof g_story_far); memset(&g_story_seen, 0, sizeof g_story_seen); g_story_frame = 0;
}
/* How far a scenario is. The world list names three of a kingdom: the main story done, after the ending, the moon rock
 * broken. Their numbers are not always in that order (Cascade: 1, 2, 7 = done, 3 = after the ending, 4 = moon rock). */
static int story_rank(Ctx *c, uint64_t holder, int w, int s) {
    uint64_t list = *(uint64_t *)(uintptr_t)(holder + ST.list);
    if (s < 0 || !list) return s;
    int moon = (int)(int32_t)gcall(c, ST.rock, list, (uint64_t)(uint32_t)w, 0, 0), after = (int)(int32_t)gcall(c, ST.ending, list, (uint64_t)(uint32_t)w, 0, 0);
    if (s == moon) return 1000;
    if (s == after) return 900;
    int done = 0;
    for (int i = 1; i < 16 && !done; i++) if (gcall(c, ST.is_clear, list, (uint64_t)(uint32_t)w, (uint64_t)(uint32_t)i, 0) & 1) done = i;
    if (s == done) return 800;
    if (done && s > done && s < after) return 800 + s;         /* Luncheon: 3 = done, 4 to 6, 7 = after the ending */
    return s > moon ? 1000 + s : s > after ? 900 + s : s;
}
/* ---- a kingdom's resources. WorldResourceLoader keeps one kingdom loaded (+8 its thread, +0x28 the kingdom). On the first
 * visit to the Cap Kingdom it makes one heap for Cap (+0x18) and one for Cascade (+0x20), and while the second is there
 * requestLoadWorldHomeStageResource refuses every other kingdom; so it does while the thread still loads. The Odyssey frees
 * all that before it flies; a direct change of kingdom (the host's travel menu, following the host, a warp) did not, and the
 * next kingdom was loaded into what was left of the old heap: out of memory, the game aborted. */
static struct { uint64_t destroy, cancel, done; } WR; static int g_in_load_stage;
/* only there: elsewhere the game asks every frame until a load it waits for is over, and that one must go on */
static void load_stage_hook(Ctx *c, void (*original)(Ctx *c)) { g_in_load_stage = 1; original(c); g_in_load_stage = 0; }   /* HakoniwaSequence::exeLoadStage */
static void world_request_hook(Ctx *c, void (*original)(Ctx *c)) {   /* WorldResourceLoader::requestLoadWorldHomeStageResource(world, scenario) */
    uint64_t me = c->x[0], cap = *(uint64_t *)(uintptr_t)(me + 0x18), cascade = *(uint64_t *)(uintptr_t)(me + 0x20), thread = *(uint64_t *)(uintptr_t)(me + 8);
    int world = (int)c->x[1], is = *(int32_t *)(uintptr_t)(me + 0x28);
    int kept = cascade && (world == 1 || (world == 0 && cap));   /* Cap and Cascade from the first visit: as the game does it */
    if (g_in_load_stage && world >= 0 && world != is && !kept) {
        Ctx keep; memcpy(&keep, c, sizeof keep);
        int waited = 0;
        if (thread && !(gcall(c, WR.done, thread, 0, 0, 0) & 1)) {
            gcall(c, WR.cancel, me, 0, 0, 0);
            while (!(gcall(c, WR.done, thread, 0, 0, 0) & 1) && waited < 20000) { Sleep(5); waited += 5; }
        }
        if (cascade && (!thread || (gcall(c, WR.done, thread, 0, 0, 0) & 1))) gcall(c, WR.destroy, me, 0, 0, 0);
        if (waited || cascade) printf("coop: kingdom %d -> %d: %s%s (waited %d ms)\n", is, world, waited ? "its loading was stopped" : "", cascade ? " the heaps of the first visit freed" : "", waited);
        memcpy(c, &keep, sizeof keep);
    }
    original(c);
}
/* SMO_WORLD_BOSS_AT=<s>[:fire] (TEST, game version 1.0.0): the boss of the Luncheon Kingdom (BossMagma; fire: the first one,
 * FireBlower, whose last hit is its own damageOrDie; pot: no boss, the first multi moon), <s> seconds after another
 * player is near: its fight starts, 25 s later it takes its third hit, and from there on the game's own code runs (its
 * end, the multi moon that falls, the next scenario); the player is brought to the moon 45 s after the hit. */
static uint64_t g_bossm, g_bossf;
static void bossf_init_hook(Ctx *c, void (*original)(Ctx *c)) { uint64_t a = c->x[0]; original(c); if (!g_bossf) g_bossf = a; }
static void bossm_init_hook(Ctx *c, void (*original)(Ctx *c)) { uint64_t a = c->x[0]; original(c); g_bossm = a; }
static void boss_test(Ctx *c) {
    static int at = -2, step, fire, pot; static DWORD t0, hit_t; static uint64_t last, moon; static int frames;
    if (at == -2) { const char *e = getenv("SMO_WORLD_BOSS_AT"); at = e ? atoi(e) : -1; fire = e && strstr(e, ":fire"); pot = e && strstr(e, ":pot"); }
    if (at < 0 || step > 6) return;
    uint64_t ids[8]; float pos[8][3]; DWORD now = GetTickCount();
    const uint64_t nerves = fire ? 0x7101c64450ull : 0x7101c5ab60ull;   /* its nerves; BossMagma +0x48: hit */
    const uint64_t boss = fire ? g_bossf : g_bossm;
    if (step == 0) {
        if (!t0) { if ((boss || pot) && (getenv("SMO_WORLD_PICK_ALONE") || coop_player_near(ids, pos, 8) > 0)) t0 = now; return; }
        if (now - t0 < (DWORD)at * 1000) return;
        if (pot) { step = 5; t0 = now - 16000; return; }
        static DWORD near_t;                                   /* far from the player the first boss does not run at all */
        if (fire && !near_t) {
            static __declspec(align(16)) float w[4];
            memcpy(w, (const void *)(uintptr_t)gcall(c, D.get_trans, boss, 0, 0, 0), 12); w[0] += 500; w[1] += 100;
            gcall(c, D.reset_at, coop_player_local(0), (uint64_t)(uintptr_t)w, 0, 0); near_t = now;
            printf("coop: test boss: the player goes to it (%.0f %.0f %.0f)\n", w[0], w[1], w[2]);
        }
        if (fire && now - near_t < 4000) return;
        uint64_t start = modapi_symbol(fire ? "_ZN10FireBlower20startBattleStartDemoEv" : "_ZN9BossMagma5startEv");
        if (!start || modapi_symbol("_ZN9BossMagma9exeDamageEv") != 0x710003186cull) { printf("coop: test boss: not this game version\n"); step = 9; return; }
        printf("coop: test boss: alive %d, the fight starts\n", (int)(gcall(c, F.is_alive, boss, 0, 0, 0) & 1));
        uint64_t k0 = *(uint64_t *)(uintptr_t)(boss + 144);    /* the first one starts by itself as the player comes: a second start would stop its introduction */
        if (!fire || (k0 && *(uint64_t *)(uintptr_t)(k0 + 8) == nerves + 0x18)) gcall(c, start, boss, 0, 0, 0);
        hit_t = t0 = now; step = 1; return;
    }
    uint64_t nk = step < 3 ? *(uint64_t *)(uintptr_t)(boss + 144) : 0, nv = nk ? *(uint64_t *)(uintptr_t)(nk + 8) : 0;
    static uint8_t before[MAX_SHINES]; static uint64_t mn[MAX_SHINES]; static uint8_t ma[MAX_SHINES];
    for (int i = 0; i < g_nshine; i++) {                       /* every change of a multi moon here: alive, nerve, got, place */
        if (*(int32_t *)(uintptr_t)(g_shine[i] + 0x1a0) != 2) continue;
        uint64_t k = *(uint64_t *)(uintptr_t)(g_shine[i] + 144), n = k ? *(uint64_t *)(uintptr_t)(k + 8) : 0;
        uint8_t al = (uint8_t)(1 + (gcall(c, F.is_alive, g_shine[i], 0, 0, 0) & 1) + 2 * (gcall(c, F.got_shine_actor, g_shine[i], 0, 0, 0) & 1));
        if (n == mn[i] && al == ma[i]) continue;
        mn[i] = n; ma[i] = al;
        const float *q = (const float *)(uintptr_t)gcall(c, D.get_trans, g_shine[i], 0, 0, 0);
        printf("coop: test boss: multi moon %d: alive %d, got %d, nerve %llx, at %.0f %.0f %.0f (step %d, %d s)\n", i, (al - 1) & 1, (al - 1) >> 1, (unsigned long long)n, q[0], q[1], q[2], step, (int)((now - t0) / 1000));
    }
    if (step < 3 && nv != last) { last = nv; printf("coop: test boss: nerve +%llx after %d s\n", (unsigned long long)(nv - nerves), (int)((now - t0) / 1000)); }
    if (fire && step < 3) {                                    /* the step of its introduction or its end (a nerve state of its own) */
        static uint64_t was; uint64_t st = *(uint64_t *)(uintptr_t)(boss + (step == 1 ? 0x120 : 0x128)), sk = st ? *(uint64_t *)(uintptr_t)(st + 8) : 0, sn = sk ? *(uint64_t *)(uintptr_t)(sk + 8) : 0;
        if (sn != was) { was = sn; printf("coop: test boss: scene step %llx after %d s\n", (unsigned long long)sn, (int)((now - t0) / 1000)); }
    }
    if (step == 1 && fire && (nv == nerves + 8 || nv == nerves + 0x18) && now - t0 < 150000) hit_t = now;   /* its introduction, with a talk */
    if (step == 1 && (fire ? now - hit_t > 8000 : now - t0 > 25000)) {
        printf("coop: test boss: the third hit\n");
        for (int i = 0; i < g_nshine; i++) before[i] = (uint8_t)(gcall(c, F.is_alive, g_shine[i], 0, 0, 0) & 1);
        *(int32_t *)(uintptr_t)(boss + (fire ? 0x108 : 0x118)) = fire ? 1 : 2;   /* hits left : hits taken */
        if (fire) gcall(c, modapi_symbol("_ZN10FireBlower11damageOrDieEv"), boss, 0, 0, 0);
        else gcall(c, modapi_symbol("_ZN2al8setNerveEPNS_9IUseNerveEPKNS_5NerveE"), boss, nerves + 0x48, 0, 0);
        t0 = now; step = 2;
    } else if (step == 2 && now - t0 > 45000) {
        for (int i = 0; i < g_nshine; i++)                     /* fire: the one that was not there before the last hit */
            if ((fire ? !before[i] : *(int32_t *)(uintptr_t)(g_shine[i] + 0x1a0) == 2) && !(gcall(c, F.got_shine_actor, g_shine[i], 0, 0, 0) & 1) && (gcall(c, F.is_alive, g_shine[i], 0, 0, 0) & 1)) moon = g_shine[i];
        printf("coop: test boss: %smoon %s\n", fire ? "" : "multi ", moon ? "is there, the player goes to it" : "NOT there"); step = moon ? 3 : 9;
    } else if (step == 5 && now - t0 > 15000) {                /* the first multi moon, in the pot on the volcano: placed, hidden until its switch is on */
        for (int k = 0; k < g_nshine && !moon; k++)
            if (*(int32_t *)(uintptr_t)(g_shine[k] + 0x1a0) == 2 && !(gcall(c, F.got_shine_actor, g_shine[k], 0, 0, 0) & 1)) moon = g_shine[k];
        printf("coop: test boss: the multi moon in the pot %s\n", moon ? "is here" : "is NOT here");
        t0 = now; hit_t = 0; step = moon ? 6 : 9;
    } else if (step == 6) {                                    /* it runs only with the player near; then what its switch calls */
        static __declspec(align(16)) float w[4];
        if (++frames % 3 == 1 && now - t0 < 8000) { memcpy(w, (const void *)(uintptr_t)gcall(c, D.get_trans, moon, 0, 0, 0), 12); w[0] += 300; gcall(c, D.reset_at, coop_player_local(0), (uint64_t)(uintptr_t)w, 0, 0); }
        if (!hit_t && now - t0 > 6000) {
            uint64_t k = *(uint64_t *)(uintptr_t)(moon + 144), on = modapi_symbol("_ZN5Shine8onAppearEv");
            int hidden = k && *(uint64_t *)(uintptr_t)(k + 8) == 0x7101cbe510ull;
            printf("coop: test boss: %s\n", hidden ? "hidden: its switch goes on" : "not hidden any more"); hit_t = now;
            if (hidden && on) gcall(c, on, moon, 0, 0, 0);
        }
        if (now - t0 > 16000) { fire = 0; frames = 0; step = 3; }
    } else if (step == 3) {
        if (gcall(c, F.got_shine_actor, moon, 0, 0, 0) & 1) { printf("coop: test boss: moon collected after %d frames\n", frames); step = fire && frames >= 0 ? 5 : 4; frames = 0; moon = 0; t0 = now; return; }
        if (++frames > 1200) { const float *q = (const float *)(uintptr_t)gcall(c, D.get_trans, coop_player_local(0), 0, 0, 0); printf("coop: test boss: multi moon NOT collected, the player is at %.0f %.0f %.0f\n", q[0], q[1], q[2]); step = 9; return; }
        static __declspec(align(16)) float v[4];
        if (frames % 3 == 1) { memcpy(v, (const void *)(uintptr_t)gcall(c, D.get_trans, moon, 0, 0, 0), 12); gcall(c, D.reset_at, coop_player_local(0), (uint64_t)(uintptr_t)v, 0, 0); }
    }
}
static void world_request_install(void) {
    if (getenv("SMO_WORLD_BOSS_AT")) modapi_hook_name("_ZN10FireBlower4initERKN2al13ActorInitInfoE", bossf_init_hook);
    if (getenv("SMO_WORLD_BOSS_AT")) modapi_hook_name("_ZN9BossMagma4initERKN2al13ActorInitInfoE", bossm_init_hook);
    const char *name = "_ZN19WorldResourceLoader33requestLoadWorldHomeStageResourceEii";
    const uint32_t *f = (const uint32_t *)(uintptr_t)modapi_symbol(name);
    WR.destroy = modapi_symbol("_ZN19WorldResourceLoader23tryDestroyWorldResourceEv");
    WR.cancel = modapi_symbol("_ZN19WorldResourceLoader23cancelLoadWorldResourceEv");
    WR.done = modapi_symbol("_ZNK2al18AsyncFunctorThread6isDoneEv");
    int ok = 0;                                              /* ldr x8, [x19, #0x20]; ldr x0, [x19, #8]; ldr w8, [x19, #0x28] */
    if (f) for (int i = 0; i < 20; i++) ok |= f[i] == 0xf9401268u ? 1 : f[i] == 0xf9400660u ? 2 : f[i] == 0xb9402a68u ? 4 : 0;
    if (ok != 7 || !WR.destroy || !WR.cancel || !WR.done || modapi_hook_name("_ZN16HakoniwaSequence12exeLoadStageEv", load_stage_hook) || modapi_hook_name(name, world_request_hook)) printf("coop: the kingdom's resources are not freed on a direct change (WorldResourceLoader is not as expected)\n");
}
/* TEST AID: SMO_WORLD_STORY_WALK=<kingdom>.<scenario>[,...]: this game goes to each, one after another, as soon as the other
 * player is there too, in the same stage and scenario, and no cutscene is on; the log says how long each took */
static void story_walk(Ctx *c, uint64_t holder, uint64_t file, int my_world, const char *my_stage) {
    static const char *p; static int read, w = -1, s, asked; static DWORD since, good;
    if (!read) { read = 1; p = getenv("SMO_WORLD_STORY_WALK"); if (p && !*p) p = NULL; }
    if (!p) return;
    uint64_t ids[8]; float pos[8][3]; DWORD now = GetTickCount(); int near_ = coop_player_near(ids, pos, 8);
    if (w < 0) { if (near_ < 1) return; if (sscanf(p, "%d.%d", &w, &s) != 2) { printf("coop: story walk: the end\n"); p = NULL; return; } since = now; asked = 0; good = 0; }
    const char *home = home_stage(w);
    if (!home) { w = -1; p = NULL; return; }
    int demo = g_coop_scene && (gcall(c, ST.demo, g_coop_scene, 0, 0, 0) & 1), mine = story_list(file, SCENARIO_OFF)[w];
    if (!asked) { if (!demo || now - since > 30000) asked = change_stage_to(c, holder, home, "start", s); return; }
    if (now - since < 4000) return;
    int alt = !w && s == 1 ? 2 : s, his = g_story_last.scenario[w] - 1;   /* Cap: 2 for whoever comes back there */
    int here = my_world == w && !strcmp(my_stage, home) && (mine == s || mine == alt), theirs = g_story_last.world == w && (his == s || his == alt);
    if (here && theirs && near_ > 0 && !demo) { if (!good) good = now; } else good = 0;
    if ((good && now - good > 2000) || now - since > 90000) {
        int grand = 0;
        for (int i = 0; i < g_nshine; i++) grand += *(int32_t *)(uintptr_t)(g_shine[i] + 0x1a0) == 2 && !(gcall(c, F.got_shine_actor, g_shine[i], 0, 0, 0) & 1);
        printf("coop: story walk: kingdom %d scenario %d: %s after %d s (here %d, scenario %d; the other: kingdom %d, scenario %d, near %d; cutscene %d; %d moons, %d multi moons)\n", w, s, good ? "OK" : "FAILED",
               (int)((now - since) / 1000), here, mine, g_story_last.world, g_story_last.scenario[w] - 1, near_, demo, g_nshine, grand);
        p = strchr(p, ','); p = p ? p + 1 : ""; w = -1;
    }
}
static void story_install(void) {
    const uint32_t *s = (const uint32_t *)(uintptr_t)modapi_symbol("_ZNK12GameDataFile13getScenarioNoEi");
    const uint32_t *q = (const uint32_t *)(uintptr_t)modapi_symbol("_ZNK12GameDataFile17getMainScenarioNoEi");
    ST.demo = modapi_symbol("_ZN2rs12isActiveDemoEPKN2al5SceneE");
    ST.reset_temp = modapi_symbol("_ZN14GameDataHolder31resetTempSaveDataInSameScenarioEv");
    ST.save = modapi_symbol("_ZN14GameDataHolder14setRequireSaveEv");
    ST.ending = modapi_symbol("_ZNK9WorldList24getAfterEndingScenarioNoEi");
    ST.rock = modapi_symbol("_ZNK9WorldList21getMoonRockScenarioNoEi");
    ST.is_clear = modapi_symbol("_ZNK9WorldList26isEqualClearMainScenarioNoEii");
    ST.list = 0x190;                                           /* GameDataHolder: WorldList * */
    if (s && q && ST.ending && ST.rock && ST.is_clear && ST.demo && ST.reset_temp && ST.save && (s[0] & 0xffc003ffu) == 0xf9400008u && (q[0] & 0xffc003ffu) == 0xf9400008u) {
        SCENARIO_OFF = ((s[0] >> 10) & 0xfff) * 8; QUEST_OFF = ((q[0] >> 10) & 0xfff) * 8;          /* ldr x8, [x0, #list] */
        printf("coop: the story is shared\n");
    } else printf("coop: the story is not shared in this game version (its data is not as expected)\n");
}
static void story_tick(Ctx *c, uint64_t holder, uint64_t file, int my_world, const char *my_stage) {
    int32_t *sc = story_list(file, SCENARIO_OFF), *qu = story_list(file, QUEST_OFF);
    int n = coop_world_count();
    if (!sc || !qu || n < 1) return;
    if (n > MAX_WORLDS) n = MAX_WORLDS;
    static int told; if (!told && debug()) {                   /* the order of each kingdom's scenarios, once */
        told = 1;
        for (int w = 0; w < n; w++) { printf("coop: story order of kingdom %d:", w); for (int s = 1; s <= 12; s++) printf(" %d", story_rank(c, holder, w, s)); printf("\n"); }
    }
    StoryMsg in[8]; int nin;
    EnterCriticalSection(&g_lock); nin = g_nstory; memcpy(in, g_story_in, sizeof(StoryMsg) * (size_t)nin); g_nstory = 0; LeaveCriticalSection(&g_lock);
    for (int k = 0; k < nin; k++)
        for (int w = 0; w < n && w < in[k].n; w++)
            for (int i = 0; i < (in[k].world == w ? 2 : 1); i++) {
                StoryMsg *far_ = &g_story_far[i];
                if (in[k].quest[w] > far_->quest[w]) far_->quest[w] = in[k].quest[w];
                if (in[k].scenario[w] != far_->scenario[w] && story_rank(c, holder, w, in[k].scenario[w] - 1) > story_rank(c, holder, w, far_->scenario[w] - 1)) far_->scenario[w] = in[k].scenario[w];
            }
    if (nin) g_story_last = in[nin - 1];
    for (int w = 0; w < n; w++) {
        const StoryMsg *far_ = &g_story_far[w == my_world];
        int quest = far_->quest[w] - 1, scen = far_->scenario[w] - 1;
        if (quest > qu[w]) { if (debug()) printf("coop: kingdom %d: main quest %d -> %d (another player)\n", w, qu[w], quest); qu[w] = quest; }
        if (scen == sc[w] || scen < 1 || story_rank(c, holder, w, scen) <= story_rank(c, holder, w, sc[w])) continue;
        if (w == my_world && !strcmp(my_stage, home_stage(w))) {
            static DWORD tried; DWORD now = GetTickCount();
            if (coop_round_phase() != COOP_ROUND_NONE || now - tried < 500 || (g_warped_at && now - g_warped_at < 15000)) continue;   /* not in a round */
            tried = now;
            if (!g_coop_scene || (gcall(c, ST.demo, g_coop_scene, 0, 0, 0) & 1)) continue;      /* a cutscene, a talk, a moon: after it */
            int was = sc[w];
            if (!change_stage_to(c, holder, my_stage, "start", scen)) continue;
            g_warped_at = now;
            printf("coop: the story goes on in kingdom %d: scenario %d -> %d (another player), the stage is made anew\n", w, was, scen);
        } else {
            printf("coop: the story goes on in kingdom %d: scenario %d -> %d (another player)\n", w, sc[w], scen);
            sc[w] = scen;
            if (w == my_world) gcall(c, ST.reset_temp, holder, 0, 0, 0);   /* as GameDataFile::startStage does for a new one */
            gcall(c, ST.save, holder, 0, 0, 0);
        }
    }
    StoryMsg me; memset(&me, 0, sizeof me); me.n = n; me.world = my_world;
    for (int w = 0; w < n; w++) { me.scenario[w] = (uint8_t)(sc[w] >= 0 && sc[w] < 255 ? sc[w] + 1 : 0); me.quest[w] = (uint8_t)(qu[w] >= 0 && qu[w] < 255 ? qu[w] + 1 : 0); }
    int news = memcmp(&me, &g_story_seen, sizeof me);
    if (!news && g_frame - g_story_frame < 300) return;
    if (news && debug() && my_world >= 0 && my_world < n) printf("coop: the story here: kingdom %d, scenario %d, main quest %d, told the others\n", my_world, me.scenario[my_world] - 1, me.quest[my_world] - 1);
    g_story_seen = me; g_story_frame = g_frame;
    coop_send(0, COOP_MSG_STORY, &me, sizeof me, 1);
}

static void apply_moons(Ctx *c, uint64_t holder, uint64_t file, int my_world, int follow) {
    MoonMsg in[256]; int n, set = 0;
    EnterCriticalSection(&g_lock); n = g_nin; memcpy(in, g_in, sizeof(MoonMsg) * (size_t)n); g_nin = 0; LeaveCriticalSection(&g_lock);
    for (int k = 0; k < n; k++) {
        int i = in[k].idx;
        if (i < 0 || i >= NMOON || got(file, i)) { if (i >= 0 && i < NMOON) g_have[i] = 1; continue; }
        (void)follow;                                /* every moon, whatever kingdom it is in */
        uint8_t before[MAX_SHINES];
        for (int s = 0; s < g_nshine; s++) before[s] = F.got_shine_actor ? (uint8_t)(gcall(c, F.got_shine_actor, g_shine[s], 0, 0, 0) & 1) : 1;
        /* a story moon (its entry's main quest, +456, is not -1) raises the main quest and the start point of the kingdom this
         * player is in: one of another kingdom (+460) must not; its own quest comes with the story (story_tick) */
        int32_t *entry = (int32_t *)(uintptr_t)(*(uint64_t *)(uintptr_t)(file + 2464) + (uint64_t)i * 0x238 + 456), quest = entry[0];
        /* GameDataFile +2136: the moons got in each kingdom (what the counter at the top left and the Odyssey count);
         * GameDataFile::setGotShine adds a listed moon to its own kingdom's (+460), not to the one this player is in */
        int32_t *per = (int32_t *)(uintptr_t)*(uint64_t *)(uintptr_t)(file + 2136);
        int mw = my_world >= 0 && my_world < 20 ? my_world : -1, ew = entry[1] >= 0 && entry[1] < 20 ? entry[1] : -1;
        int32_t here0 = per && mw >= 0 ? per[mw] : 0, there0 = per && ew >= 0 ? per[ew] : 0;
        if (entry[1] != my_world) entry[0] = -1;
        gcall(c, F.set_got, file, (uint64_t)(uint32_t)i, 0, 0);
        entry[0] = quest;
        if (per && mw >= 0 && ew >= 0 && mw != ew && per[mw] != here0) {   /* never this kingdom's for a moon of another */
            printf("coop: moon %d of kingdom %d was counted in this kingdom %d too (%d -> %d): taken back\n", i, ew, mw, here0, per[mw]);
            per[mw] = here0;
        }
        if (debug() && per) printf("coop: moon %d of kingdom %d: moons there %d -> %d, here (kingdom %d) %d -> %d\n", i, ew,
                                   there0, ew >= 0 ? per[ew] : 0, mw, here0, mw >= 0 ? per[mw] : 0);
        g_have[i] = 1; set = 1;
        int gone = 0;
        for (int s = 0; s < g_nshine; s++) {
            if (before[s] || !(gcall(c, F.got_shine_actor, g_shine[s], 0, 0, 0) & 1)) continue;
            uint64_t vt = *(uint64_t *)(uintptr_t)g_shine[s];
            if (vt) { gcall(c, *(uint64_t *)(uintptr_t)(vt + 40), g_shine[s], 0, 0, 0); gone++; }   /* LiveActor::kill */
        }
        printf("coop: moon %d got by another player%s\n", i, gone ? " (taken away here)" : "");
    }
    if (set) counter_show(c, holder);
}
static void send_moons(uint64_t file, int my_world) {
    for (int i = 0; i < NMOON; i++) {
        int g = got(file, i);
        if (g && !g_have[i]) {
            MoonMsg m = {i, my_world};
            coop_send(0, COOP_MSG_MOON, &m, sizeof m, 1);
            if (debug()) printf("coop: moon %d got here, told the others\n", i);
        }
        g_have[i] = (uint8_t)g;
    }
}

static int coin_3d(uint64_t a) {                              /* a Coin, not one of the 2D walls: its vtable has Coin::makeActorAlive */
    uint64_t vt = *(uint64_t *)(uintptr_t)a, f = modapi_symbol("_ZN4Coin14makeActorAliveEv");
    for (int i = 0; vt && i < 24; i++) if (*(uint64_t *)(uintptr_t)(vt + 8ull * (unsigned)i) == f) return 1;
    return 0;
}
/* TEST AID: SMO_WORLD_PICK_AT=<s>:gold|moon|grand:<n>[,...]: s seconds after two play this game's player is put on n of the
 * stage's gold coins, moons or multi moons, one after another, and the game collects them by itself (a moon not there yet
 * appears first, as Shine::appearStatic). Negative n: from the end of the list. The log gets coins, moons and what is still
 * here whenever one changes. SMO_WORLD_PICK_ALONE=1: counted from the start, without a second player. */
static void scene_log(void) {                                  /* TEST: which nerve the scene runs, by its function's place */
    static uint64_t last;
    uint64_t base = modapi_symbol("_ZN10StageScene20exeDemoShineGrandGetEv") - 0x4cf488, k = g_coop_scene ? *(uint64_t *)(uintptr_t)(g_coop_scene + 8) : 0;
    uint64_t n = k ? *(uint64_t *)(uintptr_t)(k + 8) : 0, vt = n ? *(uint64_t *)(uintptr_t)n : 0;
    if (!vt || n == last) return;
    last = n;
    const uint32_t *f = (const uint32_t *)(uintptr_t)*(uint64_t *)(uintptr_t)vt; uint64_t to = 0;
    for (int i = 0; i < 8 && !to; i++) if ((f[i] & 0x7c000000) == 0x14000000) to = (uint64_t)(uintptr_t)(f + i) + ((int64_t)(int32_t)(f[i] << 6) >> 4);
    printf("coop: test pick: scene nerve %llx -> %llx\n", (unsigned long long)((uint64_t)(uintptr_t)f - base), (unsigned long long)(to ? to - base : 0));
}
static void boss_test(Ctx *c);
static void picks_test(Ctx *c, uint64_t file, const char *my_stage) {
    static const char *p; static int read, left, dir, at, kind, up, shown; static DWORD t0, next; static char was[160];
    static uint64_t hold; static int frames; static __declspec(align(16)) float v[4];   /* kept at it until it is collected: far away it was not active */
    if (!read) { read = 1; p = getenv("SMO_WORLD_PICK_AT"); }
    if (!p || !F.is_alive) return;
    scene_log();
    uint64_t ids[8]; float pos[8][3]; DWORD now = GetTickCount();
    if (!t0) { if (getenv("SMO_WORLD_PICK_ALONE") || coop_player_near(ids, pos, 8) > 0) t0 = now; return; }
    uint64_t total = modapi_symbol("_ZNK12GameDataFile16getTotalShineNumEv");
    int gold = 0, shines = 0, open = 0;
    for (int i = 0; i < g_nbrk; i++) gold += g_brk[i] && g_brk_coin[i] && (gcall(c, F.is_alive, g_brk[i], 0, 0, 0) & 1);
    for (int i = 0; i < g_nshine; i++) { shines += (int)(gcall(c, F.is_alive, g_shine[i], 0, 0, 0) & 1); open += !(gcall(c, F.got_shine_actor, g_shine[i], 0, 0, 0) & 1); }
    char s[160];
    snprintf(s, sizeof s, "%s: coins %d, moons %d; here: %d gold coins, %d moons (%d of %d not got)", my_stage, *(int32_t *)(uintptr_t)(file + COIN_OFF),
             total ? (int)(int32_t)gcall(c, total, file, 0, 0, 0) : -1, gold, shines, open, g_nshine);
    if (strcmp(s, was)) { snprintf(was, sizeof was, "%s", s); printf("coop: test pick: %d s, %s\n", (int)((now - t0) / 1000), s); }
    if (hold) {
        int there = (int)(gcall(c, F.is_alive, hold, 0, 0, 0) & 1) && !(kind && (gcall(c, F.got_shine_actor, hold, 0, 0, 0) & 1));
        if (!there || ++frames > (kind ? 900 : 90)) { printf("coop: test pick: %s after %d frames\n", there ? "NOT collected" : "collected", frames); hold = 0; next = now + (there ? 300 : kind ? 8000 : 700); if (!there) left--; }
        else if (frames == 200 && kind == 2) {                 /* one that hangs on its boss does not come along: the game's own way to give it */
            uint64_t give = modapi_symbol("_ZN5Shine17getDirectWithDemoEv");
            uint64_t pop = modapi_symbol("_ZN5Shine22appearPopupGrandByBossEi");
            if (shown && give) { printf("coop: test pick: given directly\n"); gcall(c, give, hold, 0, 0, 0); }
            else if (pop) { printf("coop: test pick: as the boss gives it\n"); gcall(c, pop, hold, 0, 0, 0); }   /* placed, still the boss's: crashes in Shine::exeGot when given */
        }
        else if (frames == 700 && kind == 2 && !shown) {       /* only written down as got, without its scene */
            uint64_t get = modapi_symbol("_ZN5Shine3getEv");
            if (get) { printf("coop: test pick: only counted\n"); gcall(c, get, hold, 0, 0, 0); }
        }
        else if (frames % 3 == 0 && D.reset_at) gcall(c, D.reset_at, coop_player_local(0), (uint64_t)(uintptr_t)v, 0, 0);
        return;
    }
    if (!left) {
        int sec, n; char what[16];
        if (*p && sscanf(p, "%d:%15[^:]:%d", &sec, what, &n) == 3 && now - t0 > (DWORD)sec * 1000) {
            kind = !strcmp(what, "gold") ? 0 : !strcmp(what, "grand") ? 2 : 1;
            dir = n < 0 ? -1 : 1; left = n < 0 ? -n : n; up = 0; next = 0;
            at = dir > 0 ? 0 : (kind ? g_nshine : g_nbrk) - 1;
            p = strchr(p, ','); p = p ? p + 1 : "";
        }
        return;
    }
    if (now < next) return;
    for (int most = kind ? g_nshine : g_nbrk; at >= 0 && at < most; at += dir) {
        uint64_t a = kind ? g_shine[at] : g_brk[at];
        if (!a || (!kind && (!g_brk_coin[at] || !coin_3d(a))) || (kind && ((gcall(c, F.got_shine_actor, a, 0, 0, 0) & 1) || (*(int32_t *)(uintptr_t)(a + 0x1a0) == 2) != (kind == 2)))) continue;
        if (!(gcall(c, F.is_alive, a, 0, 0, 0) & 1)) {
            uint64_t ap = modapi_symbol("_ZN5Shine12appearStaticEv");
            if (!kind || up || !ap) { up = 0; continue; }
            up = 1; next = now + 4000; gcall(c, ap, a, 0, 0, 0);
            printf("coop: test pick: moon %d appears\n", at);
            return;
        }
        const float *q = D.get_trans ? (const float *)(uintptr_t)gcall(c, D.get_trans, a, 0, 0, 0) : NULL;
        if (!q || !D.reset_at) continue;
        hold = a; frames = 0; shown = up;
        if (kind == 2) {                                       /* the boss waits where a multi moon is: the moon comes to the player */
            q = (const float *)(uintptr_t)gcall(c, D.get_trans, coop_player_local(0), 0, 0, 0);
            memcpy(v, q, 12); gcall(c, D.reset_at, a, (uint64_t)(uintptr_t)v, 0, 0);
        }
        memcpy(v, q, 12); gcall(c, D.reset_at, coop_player_local(0), (uint64_t)(uintptr_t)v, 0, 0);
        printf("coop: test pick: to %s %d (%.0f %.0f %.0f)\n", kind == 2 ? "multi moon" : kind ? "moon" : "gold coin", at, v[0], v[1], v[2]);
        at += dir; up = 0;
        return;
    }
    printf("coop: test pick: no more here (%d left)\n", left); left = 0;
}

/* ---- everyone to a kingdom: the host says where, each game goes as soon as its player moves */
static const char *const k_home[17][2] = {               /* the world list's order */
    {"CapWorldHomeStage", "Cap Kingdom"}, {"WaterfallWorldHomeStage", "Cascade Kingdom"}, {"SandWorldHomeStage", "Sand Kingdom"},
    {"LakeWorldHomeStage", "Lake Kingdom"}, {"ForestWorldHomeStage", "Wooded Kingdom"}, {"CloudWorldHomeStage", "Cloud Kingdom"},
    {"ClashWorldHomeStage", "Lost Kingdom"}, {"CityWorldHomeStage", "Metro Kingdom"}, {"SnowWorldHomeStage", "Snow Kingdom"},
    {"SeaWorldHomeStage", "Seaside Kingdom"}, {"LavaWorldHomeStage", "Luncheon Kingdom"}, {"BossRaidWorldHomeStage", "Ruined Kingdom"},
    {"SkyWorldHomeStage", "Bowser's Kingdom"}, {"MoonWorldHomeStage", "Moon Kingdom"}, {"PeachWorldHomeStage", "Mushroom Kingdom"},
    {"Special1WorldHomeStage", "Dark Side"}, {"Special2WorldHomeStage", "Darker Side"},
};
/* The kingdoms are read from the game's own list (WorldList, SystemData/WorldList.szs), so the ones a mod adds are there
 * too: the stage each begins in and its name. The game's 17 are known by their stage, whatever their place in the list; a
 * new one has the name of its message (StageMap.msbt, WorldName_<name in the list>), else the list's. A mod can also have
 * a home stage that is not in the list: where the game asks "is this a kingdom", a name that ends in HomeStage is one. */
static struct { char stage[64], name[64]; } g_kd[COOP_WORLDS];     /* written once, before g_nkd says so */
static volatile LONG g_nkd;
static volatile char g_open[COOP_WORLDS];                          /* unlocked in the save played */
static volatile LONG g_warp = -1, g_here = -1;
static char g_warp_stage[64];                                      /* under g_lock */
static DWORD g_warp_at, g_warp_try;
static struct { uint64_t num, stage, develop; } K;
int coop_world_count(void) { return g_nkd ? (int)g_nkd : 17; }
const char *coop_world_name(int w) { return w < 0 || w >= coop_world_count() ? "?" : g_nkd ? g_kd[w].name : k_home[w][1]; }
static const char *home_stage(int w) { return w < 0 || w >= coop_world_count() ? NULL : g_nkd ? g_kd[w].stage : k_home[w][0]; }
int coop_world_open(int w) { return w >= 0 && w < coop_world_count() && g_open[w]; }
static int is_home(const char *stage) {
    size_t n = strlen(stage);
    if (n >= 9 && !strcmp(stage + n - 9, "HomeStage")) return 1;
    for (int i = 0; i < coop_world_count(); i++) if (!strcmp(home_stage(i), stage)) return 1;
    return 0;
}
static void message_name(const char *develop, char *out, size_t cap) {   /* a kingdom's name in the game's language; "" = none */
    size_t sn = 0, mn = 0;
    char label[96]; snprintf(label, sizeof label, "WorldName_%s", develop);
    uint8_t *sys = ui_menu_lang_arc("MessageData/SystemMessage.szs", &sn);
    const uint8_t *f = sys ? ui_sarc(sys, sn, "StageMap.msbt", &mn) : NULL;
    UiMsbt *m = f ? ui_msbt(f, mn) : NULL;
    const uint16_t *t = m ? ui_msbt_text(m, label) : NULL;
    wchar_t w[64]; int n = 0;
    for (; t && *t && n < 63; t++) {
        if (*t == 0x0e) { if (!t[1] && !t[2] && !t[3]) break; t += 3 + t[3] / 2; continue; }   /* a tag: group, type, size in bytes */
        if (*t == 0x0f) { t += 2; continue; }
        w[n++] = *t < 32 ? L' ' : (wchar_t)*t;
    }
    w[n] = 0; out[0] = 0;
    if (n && !WideCharToMultiByte(CP_UTF8, 0, w, -1, out, (int)cap, NULL, NULL)) out[0] = 0;
    ui_msbt_free(m); free(sys);
}
static void kingdoms_read(Ctx *c, uint64_t holder) {
    if (g_nkd || !K.num || !K.stage || !K.develop) return;
    int n = (int)(int32_t)gcall(c, K.num, holder, 0, 0, 0), ok = 0;
    if (n < 1) return;
    if (n > COOP_WORLDS) { printf("coop: %d kingdoms, %d are used\n", n, COOP_WORLDS); n = COOP_WORLDS; }
    for (int i = 0; i < n; i++) {
        const char *st = (const char *)(uintptr_t)gcall(c, K.stage, holder, (uint64_t)(uint32_t)i, 0, 0), *dv = (const char *)(uintptr_t)gcall(c, K.develop, holder, (uint64_t)(uint32_t)i, 0, 0);
        snprintf(g_kd[i].stage, sizeof g_kd[i].stage, "%s", st ? st : "");
        int own = -1; for (int k = 0; k < 17; k++) if (!strcmp(k_home[k][0], g_kd[i].stage)) own = k;
        if (own >= 0) { snprintf(g_kd[i].name, sizeof g_kd[i].name, "%s", k_home[own][1]); ok++; continue; }
        message_name(dv ? dv : "", g_kd[i].name, sizeof g_kd[i].name);
        if (!g_kd[i].name[0]) snprintf(g_kd[i].name, sizeof g_kd[i].name, "%s", dv && dv[0] ? dv : g_kd[i].stage);
        printf("coop: kingdom %d is a mod's: %s (%s)\n", i, g_kd[i].name, g_kd[i].stage);
    }
    InterlockedExchange(&g_nkd, n);
    if (n != 17 || ok != 17) printf("coop: %d kingdoms, %d of them the game's\n", n, ok);
}
int coop_world_here(void) { return (int)g_here; }
int coop_warp_waiting(void) { return g_warp >= 0 && GetTickCount() - g_warp_at < 60000; }
static void warp_to(int w, const char *stage) {
    EnterCriticalSection(&g_lock); snprintf(g_warp_stage, sizeof g_warp_stage, "%s", stage); LeaveCriticalSection(&g_lock);
    g_warp_at = GetTickCount(); g_warp_try = 0; InterlockedExchange(&g_warp, w);
}
static void warp_everyone(int w, const char *stage) {
    if (!stage || !stage[0] || !coop_is_host()) return;
    WarpMsg m; memset(&m, 0, sizeof m); m.world = w; snprintf(m.stage, sizeof m.stage, "%s", stage);
    if (coop_active()) coop_send(0, COOP_MSG_WARP, &m, sizeof m, 1);
    printf("coop: everyone goes to the %s (%s)\n", coop_world_name(w), stage);
    warp_to(w, stage);
}
void coop_warp_all(int w) { warp_everyone(w, home_stage(w)); }
static char g_last_home[64];                                       /* the kingdom stage this player was in last; under g_lock */
void coop_warp_home(void) {
    char st[64]; int w = coop_world_here();
    EnterCriticalSection(&g_lock); snprintf(st, sizeof st, "%s", g_last_home); LeaveCriticalSection(&g_lock);
    if (w < 0) w = 0;
    warp_everyone(w, st[0] ? st : home_stage(w));
}
static void warp_tick(Ctx *c, uint64_t holder) {
    static int test = -1; static DWORD since;                      /* TEST AID: SMO_COOP_WARP=<s>:<kingdom>, s seconds after two play */
    static int test_s;
    if (test < 0) { const char *e = getenv("SMO_COOP_WARP"); test = COOP_WORLDS; if (e && strchr(e, ':')) { test_s = atoi(e); test = atoi(strchr(e, ':') + 1); } }
    if (test < COOP_WORLDS && coop_is_host()) {
        uint64_t ids[8]; float pos[8][3];
        if (!since) { if (coop_player_near(ids, pos, 8) > 0) since = GetTickCount(); }
        else if (GetTickCount() - since > (DWORD)test_s * 1000) { coop_warp_all(test); test = COOP_WORLDS; }
    }
    if (g_warp < 0) return;
    DWORD now = GetTickCount();
    if (now - g_warp_at > 60000) { InterlockedExchange(&g_warp, -1); return; }
    if (g_warp_try && now - g_warp_try < 500) return;
    g_warp_try = now;
    char st[64]; EnterCriticalSection(&g_lock); snprintf(st, sizeof st, "%s", g_warp_stage); LeaveCriticalSection(&g_lock);
    int w = (int)g_warp, ok = change_stage(c, holder, st);
    if (ok) { InterlockedExchange(&g_warp, -1); g_warped_at = now; printf("coop: on the way to the %s\n", coop_world_name(w)); }
}
/* ---- hide and seek, prop hunt: the seekers wait inside the Odyssey while the others hide (its inside is a stage of its
 * own). They can walk about there; its way out, an area in front of the door, does nothing, and they are kept in front
 * of it. Then they come out at its door. A hider who is inside when the round begins goes out: it is the seekers'. */
#define INSIDE "HomeShipInsideStage"
#define DOOR_Z (-590.0f)                                           /* the area begins at -540 (obj471) */
static volatile LONG g_inside, g_locked;
int coop_world_inside(void) { return (int)g_inside; }
int coop_world_locked(void) { return (int)g_locked; }             /* nnhid.c: no map, it can travel */
/* A kingdom a mod adds has no entry in the game's list of the warp paintings, and the game reads the missing entry without
 * asking (a painting in the stage, also one of a zone, ends the game). It gets an empty one: the painting leads nowhere,
 * as before its kingdom is open. The list: GameDataHolder +0x208, its length +0x210 (read from the function's own code). */
static void hole_info_hook(Ctx *c, void (*original)(Ctx *c)) {      /* GameDataHolder::findWorldWarpHoleInfo(world, hole, label) const */
    static uint64_t none[0x140 / 8]; static char empty[2][8];
    uint64_t holder = c->x[0];
    original(c);
    if (c->x[0]) return;
    uint64_t list = *(uint64_t *)(uintptr_t)(holder + 0x208);
    if (!list || *(int32_t *)(uintptr_t)(holder + 0x210) < 1) return;
    memcpy(none, (const void *)(uintptr_t)list, 0x138);             /* the strings' vtables */
    none[1] = (uint64_t)(uintptr_t)empty[0]; none[0xa8 / 8] = (uint64_t)(uintptr_t)empty[1];
    *(int32_t *)&none[2] = *(int32_t *)&none[0xb0 / 8] = sizeof empty[0];
    c->x[0] = (uint64_t)(uintptr_t)none;
}
/* The same for the models of a kingdom's regional coins: the functions read the missing entry of a list that is too
 * short. They get the Sand Kingdom's (entry 2): it has all four models, the Cap Kingdom and "no kingdom" (-1) have
 * no 2D ones. */
static uint32_t g_coin_list_len;                                    /* GameDataHolder: where the list's length is */
static void coin_model_hook(Ctx *c, void (*original)(Ctx *c)) {     /* GameDataHolder::getCoinCollect[2D][Empty]ArchiveName(world) const */
    uint32_t n = *(uint32_t *)(uintptr_t)(c->x[0] + g_coin_list_len);
    if ((int32_t)c->x[1] >= 0 && (uint32_t)c->x[1] >= n && n > 2) c->x[1] = 2;
    original(c);
}
static void coin_model_install(void) {
    static const char *const fn[4] = {"_ZNK14GameDataHolder25getCoinCollectArchiveNameEi", "_ZNK14GameDataHolder30getCoinCollectEmptyArchiveNameEi",
                                      "_ZNK14GameDataHolder27getCoinCollect2DArchiveNameEi", "_ZNK14GameDataHolder32getCoinCollect2DEmptyArchiveNameEi"};
    for (int k = 0; k < 4; k++) {
        uint64_t f = modapi_symbol(fn[k]); uint32_t at = 0;
        const uint32_t *p = (const uint32_t *)(uintptr_t)f;
        if (!f || (p[0] & 0xfff8001fu) != 0x37f80001u) continue;    /* tbnz w1, #31: the "no kingdom" case */
        for (int i = 1; i < 8; i++) if ((p[i] & 0xffc003ffu) == 0xb9400008u) { at = ((p[i] >> 10) & 0xfff) * 4; break; }   /* ldr w8, [x0, #at] */
        if (!at || (g_coin_list_len && g_coin_list_len != at)) continue;
        g_coin_list_len = at;
        modapi_hook_name(fn[k], coin_model_hook);
    }
    uint64_t f = modapi_symbol("_ZNK14GameDataHolder17getShineAnimFrameEi");   /* the moon's colour: the same list (its array is 8 bytes after the length) */
    if (f && g_coin_list_len && *(const uint32_t *)(uintptr_t)(f + 4) == (0xf9400008u | (g_coin_list_len + 8) / 8 << 10))
        modapi_hook_name("_ZNK14GameDataHolder17getShineAnimFrameEi", coin_model_hook);
}
static void hole_info_install(void) {
    uint64_t f = modapi_symbol("_ZNK14GameDataHolder21findWorldWarpHoleInfoEiiPKc");
    int list = 0, count = 0;
    for (int i = 0; f && i < 50; i++) {
        uint32_t ins = *(const uint32_t *)(uintptr_t)(f + i * 4);
        if (ins == 0xb9421288u) count = 1;                          /* ldr w8, [x20, #0x210] */
        if (ins == 0xf9410689u) list = 1;                           /* ldr x9, [x20, #0x208] */
    }
    if (list && count) modapi_hook_name("_ZNK14GameDataHolder21findWorldWarpHoleInfoEiiPKc", hole_info_hook);
}
static void exit_hook(Ctx *c, void (*original)(Ctx *c)) {          /* GameDataFunction::findAreaAndChangeNextStage */
    if (g_locked || (coop_active() && coop_mode_waits() && g_inside)) return;
    original(c);
}
static void odyssey_tick(Ctx *c, uint64_t holder, int my_world, const char *my_stage) {
    static int sent, leaving; static char home[64]; static DWORD tried, going;   /* going: the game took the stage change then (it may wait for a talk to end) */
    int in = !strcmp(my_stage, INSIDE), wait = coop_mode_waits();
    if (!in && my_stage[0]) {                                      /* where the door leads: the kingdom stage last seen (a mod's need not be in the list) */
        if (is_home(my_stage)) snprintf(home, sizeof home, "%s", my_stage);
        else if (home_stage(my_world)) snprintf(home, sizeof home, "%s", home_stage(my_world));
        if (strcmp(home, g_last_home)) { EnterCriticalSection(&g_lock); snprintf(g_last_home, sizeof g_last_home, "%s", home); LeaveCriticalSection(&g_lock); }
    } else if (!home[0] && home_stage(my_world)) snprintf(home, sizeof home, "%s", home_stage(my_world));
    InterlockedExchange(&g_inside, in); InterlockedExchange(&g_locked, in && wait);
    if (in && wait) {
        sent = 1; leaving = 0; going = 0;
        uint64_t pl = coop_player_local(0);
        const float *at = pl && D.get_trans ? (const float *)(uintptr_t)gcall(c, D.get_trans, pl, 0, 0, 0) : NULL;
        if (at && at[2] > DOOR_Z) { static int said; float z = DOOR_Z; if (!said++) printf("coop: kept in the Odyssey\n"); gcall_f(c, D.set_z, pl, &z, 1); }
        return;
    }
    if (!in && !wait) {                                            /* a change still waiting brings them in later: then out again */
        if (leaving || !going || GetTickCount() - going > 60000) { sent = leaving = 0; going = 0; }
        return;
    }
    if (in && !leaving) going = 0;                                  /* arrived too late: the round is over */
    if (in && !sent && !coop_mode_hiding()) return;                /* went in by themselves */
    DWORD now = GetTickCount();
    if (g_warp >= 0 || (going && now - going < 10000) || now - tried < 300) return;
    tried = now;
    if (!in) { if (change_stage(c, holder, INSIDE)) { if (!going) printf("coop: waiting in the Odyssey\n"); sent = 1; leaving = 0; going = now; } }
    else if (home[0] && change_stage_at(c, holder, home, "HomeEntrance")) { sent = leaving = 1; going = now; printf("coop: out of the Odyssey\n"); }
}
/* ---- back in the game after a crash: where this player was (coop_mode.c MSG_RESUME), once the host's save is loaded */
static struct { char stage[40]; int world; float pos[3]; } g_place;   /* under g_lock */
static volatile LONG g_place_on; static DWORD g_place_at;
void coop_world_place(const char *stage, int world, const float *pos) {
    InterlockedExchange(&g_place_on, 0);
    if (!stage || !strcmp(stage, INSIDE)) return;                  /* the Odyssey: they are at its door anyway */
    EnterCriticalSection(&g_lock);
    snprintf(g_place.stage, sizeof g_place.stage, "%s", stage); g_place.world = world; memcpy(g_place.pos, pos, 12);
    LeaveCriticalSection(&g_lock);
    g_place_at = GetTickCount(); InterlockedExchange(&g_place_on, 1);
}
static void place_tick(Ctx *c, uint64_t holder, int my_world, const char *my_stage) {
    static uint64_t pl_was; static int frames, tries; static DWORD tried;
    uint64_t pl = coop_player_local(0);
    if (pl != pl_was) { pl_was = pl; frames = 0; }
    frames++;
    if (!g_place_on) { tries = 0; return; }
    DWORD now = GetTickCount();
    if (now - g_place_at > 180000 || coop_mode_waits()) { InterlockedExchange(&g_place_on, 0); return; }
    if ((coop_settings()->mode != COOP_MODE_FREEROAM && !coop_save_synced()) || g_warp >= 0 || frames < 45 || !pl || coop_player_local(2)) return;
    static char st[40]; static __declspec(align(16)) float at[4]; int w;
    EnterCriticalSection(&g_lock); memcpy(st, g_place.stage, sizeof st); memcpy(at, g_place.pos, 12); w = g_place.world; LeaveCriticalSection(&g_lock);
    if (!strcmp(st, my_stage)) {
        InterlockedExchange(&g_place_on, 0);
        if (!D.reset_at) return;
        gcall(c, D.reset_at, pl, (uint64_t)(uintptr_t)at, 0, 0);
        if (D.vel0) gcall(c, D.vel0, pl, 0, 0, 0);
        printf("coop: back at %s %.0f %.0f %.0f\n", st, at[0], at[1], at[2]);
    } else if (!coop_follow() || w != my_world || tries >= 3) InterlockedExchange(&g_place_on, 0);   /* another kingdom by now */
    else if (!tried || now - tried > 10000) { tried = now; tries++; printf("coop: back to %s%s\n", st, change_stage(c, holder, st) ? "" : ": not taken now"); }
}
static void follow_host(Ctx *c, uint64_t holder, int my_world, const char *my_stage) {
    if (coop_is_host()) {
        DWORD now = GetTickCount();
        if (my_world != g_sent_world || strcmp(my_stage, g_sent_stage) || now - g_sent_at > 3000) {
            WorldMsg m; memset(&m, 0, sizeof m);
            m.world = my_world; snprintf(m.stage, sizeof m.stage, "%s", my_stage);
            coop_send(0, COOP_MSG_WORLD, &m, sizeof m, 1);
            if (debug() && (my_world != g_sent_world || strcmp(my_stage, g_sent_stage))) printf("coop: told the others: kingdom %d, %s\n", my_world, my_stage);
            g_sent_world = my_world; snprintf(g_sent_stage, sizeof g_sent_stage, "%s", my_stage); g_sent_at = now;
        }
        return;
    }
    WorldMsg h; int fresh;
    EnterCriticalSection(&g_lock); h = g_host_world; fresh = g_host_world_fresh; LeaveCriticalSection(&g_lock);
    if (!fresh || h.world < 0 || h.world == my_world) return;
    if (!is_home(h.stage)) return;    /* the host is still on the way */
    DWORD now = GetTickCount();
    if (g_warped_at && now - g_warped_at < 15000) return;         /* asked already: the stage is changing */
    int ok = change_stage(c, holder, h.stage);
    g_warped_at = now;
    printf("coop: following the host to kingdom %d (%s)%s\n", h.world, h.stage, ok ? "" : ": the game did not take it now");
}

/* every frame from the player's movement (coop_player.c), online */
int coop_world_current(Ctx *c) {                                  /* discord_rpc.c: the kingdom the player is in, -1 if unknown */
    uint64_t holder = coop_save_holder();
    return holder ? world_of(c, holder) : -1;
}
void coop_world_pick_offline(Ctx *c, const char *my_stage) {   /* TEST: SMO_WORLD_PICK_AT without co-op, to compare with */
    uint64_t file = file_of(coop_save_holder());
    if (file) { g_stage_made = 1; picks_test(c, file, my_stage); boss_test(c); }
}
void coop_world_tick(Ctx *c, const char *my_stage) {
    g_stage_made = 1;
    uint64_t holder = coop_save_holder(), file = file_of(holder);
    if (!holder || !file || !F.set_got) return;
    g_frame++;
    int my_world = world_of(c, holder);
    int follow = coop_follow();
    InterlockedExchange(&g_here, my_world);
    if (F.unlock && g_frame % 60 == 1) {
        uint64_t pd = *(uint64_t *)(uintptr_t)(file + HOME_DATA);
        kingdoms_read(c, holder);
        for (int i = 0; pd && i < coop_world_count(); i++) g_open[i] = (char)(gcall(c, F.is_unlock, pd, (uint64_t)(uint32_t)i, 0, 0) & 1);
    }
    warp_tick(c, holder);
    odyssey_tick(c, holder, my_world, my_stage ? my_stage : "");
    place_tick(c, holder, my_world, my_stage ? my_stage : "");
    { static const char *to = NULL; static DWORD t0; static int done;                 /* TEST AID: SMO_COOP_STAGE=<s>:<stage> */
      if (!done && !to) { to = getenv("SMO_COOP_STAGE"); if (!to || !strchr(to, ':')) done = 1; }
      uint64_t ids[8]; float pos[8][3];                            /* s seconds after two play */
      if (!done && !t0 && coop_player_near(ids, pos, 8) > 0) t0 = GetTickCount();
      if (!done && t0 && GetTickCount() - t0 > (DWORD)atoi(to) * 1000 && change_stage(c, holder, strchr(to, ':') + 1)) { done = 1; printf("coop: test: to %s\n", strchr(to, ':') + 1); } }
    if (file != g_have_file) {                                     /* a save (re)loaded: what it has is no news */
        for (int i = 0; i < NMOON; i++) g_have[i] = (uint8_t)got(file, i);
        g_have_file = file; g_coins_seen = -1; story_forget();
        if (F.unlock) home_state(c, file, &g_home_seen);
    }
    if (F.is_alive) breaks_tick(c, my_stage ? my_stage : "");      /* objects: live, whatever save is played */
    if (!coop_save_synced()) {                                     /* a client still on its own save: nothing taken or told */
        EnterCriticalSection(&g_lock); g_nin = 0; g_ncin = 0; g_coin_in = 0; g_coin_in_n = 0; g_nkin = 0; g_home_fresh = 0; g_niin = 0; g_nuin = 0; LeaveCriticalSection(&g_lock);
        if (F.unlock) home_state(c, file, &g_home_seen);
        for (int i = 0; i < NMOON; i++) g_have[i] = (uint8_t)got(file, i);
        g_coins_seen = -1; story_forget();
        if (follow) follow_host(c, holder, my_world, my_stage ? my_stage : "");
        return;
    }
    apply_moons(c, holder, file, my_world, follow);
    if (F.coin_find) { apply_coins(c, file, my_world, follow, my_stage ? my_stage : ""); coins_test(c, file, my_stage ? my_stage : ""); }
    if (F.add_coin) coins_tick(c, file);
    if (F.cp_set) checkpoints_tick(c, holder, my_stage ? my_stage : "");
    shops_tick(c, file);
    if (F.unlock) home_tick(c, file);
    if (SCENARIO_OFF) { story_tick(c, holder, file, my_world, my_stage ? my_stage : ""); story_walk(c, holder, file, my_world, my_stage ? my_stage : ""); }
    if (g_frame % 30 == 0) send_moons(file, my_world);
    picks_test(c, file, my_stage ? my_stage : ""); boss_test(c);
    if (g_frame % 300 == 7) {                                      /* all moons every 5 s: one lost or got while loading comes too */
        MoonsMsg m; memset(&m, 0, sizeof m);
        for (int i = 0; i < NMOON; i++) if (got(file, i)) m.bits[i >> 3] |= (uint8_t)(1 << (i & 7));
        coop_send(0, COOP_MSG_MOONS, &m, sizeof m, 1);
    }
    if (follow) follow_host(c, holder, my_world, my_stage ? my_stage : "");
    {   /* SMO_WORLD_MOON_AT=<frames>:<index>: this game gets that moon (index -1: the first moon of this kingdom not got yet),
         * <frames> counted from when another player was first seen in this stage (also after they left it) */
        static int moon_at = -1, moon_idx, moon_done, frames2, seen2;
        if (moon_at < 0) { const char *e = getenv("SMO_WORLD_MOON_AT"); moon_at = 0; if (e && strchr(e, ':')) { moon_at = atoi(e); moon_idx = atoi(strchr(e, ':') + 1); } }
        uint64_t ids[8]; float pos[8][3];
        if (coop_player_near(ids, pos, 8) > 0) seen2 = 1;
        if (seen2) frames2++;
        if (moon_at > 0 && !moon_done && frames2 >= moon_at) {
            moon_done = 1;
            if (moon_idx < 0) {
                uint64_t arr = *(uint64_t *)(uintptr_t)(file + 2464);
                for (int i = 0; arr && i < NMOON && moon_idx < 0; i++)
                    if (*(int32_t *)(uintptr_t)(arr + (uint64_t)i * 0x238 + 460) == my_world && !got(file, i)) moon_idx = i;
                if (moon_idx < 0) { printf("coop: test moon: none left in kingdom %d\n", my_world); moon_idx = 0; }
            }
            printf("coop: test moon %d (got before: %d)\n", moon_idx, got(file, moon_idx));
            gcall(c, F.set_got, file, (uint64_t)(uint32_t)moon_idx, 0, 0);
        }
        static int gold_at = -1, gold_done;                 /* SMO_WORLD_GOLD_AT=<stage frame>: the first gold coin alive here goes (as if got) */
        if (gold_at < 0) { const char *e = getenv("SMO_WORLD_GOLD_AT"); gold_at = e ? atoi(e) : 0; }
        if (gold_at > 0 && !gold_done && frames2 >= gold_at && F.is_alive) {
            gold_done = 1;
            for (int i = 0; i < g_nbrk; i++) {
                if (!g_brk[i] || !(gcall(c, F.is_alive, g_brk[i], 0, 0, 0) & 1)) continue;
                if (!g_brk_coin[i]) continue;
                uint64_t vt = *(uint64_t *)(uintptr_t)g_brk[i];
                printf("coop: test gold coin %s taken away here\n", g_brk_id[i]);
                if (vt) gcall(c, *(uint64_t *)(uintptr_t)(vt + 40), g_brk[i], 0, 0, 0);
                break;
            }
        }
        static int cp_at = -1, cp_done;                      /* SMO_WORLD_CP_AT=<stage frame>: the first flag here not got becomes got */
        if (cp_at < 0) { const char *e = getenv("SMO_WORLD_CP_AT"); cp_at = e ? atoi(e) : 0; }
        if (cp_at > 0 && !cp_done && frames2 >= cp_at && F.cp_set) {
            cp_done = 1;
            for (int i = 0; i < g_ncp; i++) {
                if (gcall(c, F.cp_is_got, holder, g_cp_pid[i], 0, 0) & 1) { printf("coop: test checkpoint %s: got already\n", g_cp_id[i]); continue; }
                printf("coop: test checkpoint %s reached here\n", g_cp_id[i]);
                gcall(c, F.cp_set, holder, g_cp_pid[i], 0, 0);
                break;
            }
            if (!g_ncp) printf("coop: test checkpoint: no flag in this stage\n");
        }
        static int home_at = -1, home_done;                  /* SMO_WORLD_HOME_AT=<stage frame>: the Odyssey one level up here */
        if (home_at < 0) { const char *e = getenv("SMO_WORLD_HOME_AT"); home_at = e ? atoi(e) : 0; }
        if (home_at > 0 && !home_done && frames2 >= home_at && F.unlock) {
            home_done = 1;
            uint64_t pd = *(uint64_t *)(uintptr_t)(file + HOME_DATA);
            if (pd) {
                int32_t *lv = (int32_t *)(uintptr_t)(pd + HOME_LEVEL);
                printf("coop: test Odyssey level %d -> %d here\n", *lv, *lv < 9 ? *lv + 1 : 9);
                if (*lv < 9) (*lv)++;
            }
        }
        static int unl_at = -1, unl_id, unl_done;            /* SMO_WORLD_UNLOCK_AT=<stage frame>:<world id>: unlock that kingdom here */
        if (unl_at < 0) { const char *e = getenv("SMO_WORLD_UNLOCK_AT"); unl_at = 0; if (e && strchr(e, ':')) { unl_at = atoi(e); unl_id = atoi(strchr(e, ':') + 1); } }
        if (unl_at > 0 && !unl_done && frames2 >= unl_at && F.unlock) {
            unl_done = 1;
            uint64_t pd = *(uint64_t *)(uintptr_t)(file + HOME_DATA);
            if (pd) {
                printf("coop: test unlock of kingdom %d here (unlocked before: %d)\n", unl_id, (int)(gcall(c, F.is_unlock, pd, (uint64_t)(uint32_t)unl_id, 0, 0) & 1));
                gcall(c, F.unlock, pd, (uint64_t)(uint32_t)unl_id, 0, 0);
            }
        }
        static int coins_at = -1, coins_n, coins_done;      /* SMO_WORLD_COINS_AT=<stage frame>:<n>: this game gets (or pays) n coins */
        if (coins_at < 0) { const char *e = getenv("SMO_WORLD_COINS_AT"); coins_at = 0; if (e && strchr(e, ':')) { coins_at = atoi(e); coins_n = atoi(strchr(e, ':') + 1); } }
        if (coins_at > 0 && !coins_done && frames2 >= coins_at && F.add_coin) {
            coins_done = 1;
            printf("coop: test coins %+d (had %d)\n", coins_n, *(int32_t *)(uintptr_t)(file + COIN_OFF));
            gcall(c, F.add_coin, file, (uint64_t)(uint32_t)coins_n, 0, 0);
        }
    }
    {   static int done; static int at = -1; static char where[64]; uint64_t ids2[8]; float pos2[8][3];
        if (at < 0) { const char *e = getenv("SMO_WORLD_WARP_AT"); at = 0; if (e && strchr(e, ':')) { at = atoi(e); snprintf(where, sizeof where, "%s", strchr(e, ':') + 1); } }
        static int frames; if (coop_player_near(ids2, pos2, 8) > 0) frames++;
        if (at > 0 && !done && frames >= at) {
            done = 1;
            int ok = change_stage(c, holder, where);
            printf("coop: test warp to %s: %s\n", where, ok ? "on its way" : "not taken");
        }
    }
}

/* network thread */
void coop_world_message(uint64_t from, int type, const uint8_t *data, uint32_t size) {
    (void)from;
    if (!g_ready) return;
    if (type == COOP_MSG_WARP && size >= sizeof(WarpMsg)) {
        CoopPlayer h; WarpMsg m; memcpy(&m, data, sizeof m);
        if (!coop_is_host() && coop_players(&h, 1) == 1 && h.id == from && m.world >= 0 && m.world < COOP_WORLDS) { m.stage[63] = 0; if (m.stage[0]) warp_to(m.world, m.stage); }
    } else if (type == COOP_MSG_MOON && size >= sizeof(MoonMsg)) {
        EnterCriticalSection(&g_lock);
        if (g_nin < 256) memcpy(&g_in[g_nin++], data, sizeof(MoonMsg));
        LeaveCriticalSection(&g_lock);
    } else if (type == COOP_MSG_COIN && size >= sizeof(CoinMsg)) {
        EnterCriticalSection(&g_lock);
        if (g_ncin < 64) { memcpy(&g_cin[g_ncin], data, sizeof(CoinMsg)); g_cin[g_ncin].stage[63] = 0; g_cin[g_ncin].id[127] = 0; g_ncin++; }
        LeaveCriticalSection(&g_lock);
    } else if (type == COOP_MSG_MOONS && size >= sizeof(MoonsMsg)) {
        const MoonsMsg *m = (const MoonsMsg *)data;
        EnterCriticalSection(&g_lock);
        for (int i = 0; i < NMOON && g_nin < 256; i++)
            if ((m->bits[i >> 3] >> (i & 7)) & 1 && !g_have[i]) { g_in[g_nin].idx = i; g_in[g_nin].world = -1; g_nin++; }
        LeaveCriticalSection(&g_lock);
    } else if (type == COOP_MSG_COINS && size >= sizeof(CoinsMsg)) {
        CoinsMsg m; memcpy(&m, data, sizeof m);
        EnterCriticalSection(&g_lock);
        if (m.delta > -10000 && m.delta < 10000) { g_coin_in += m.delta; g_coin_in_n++; }
        LeaveCriticalSection(&g_lock);
    } else if (type == COOP_MSG_BREAK && size >= sizeof(BreakMsg)) {
        EnterCriticalSection(&g_lock);
        if (g_nbin < 64) { memcpy(&g_bin[g_nbin], data, sizeof(BreakMsg)); g_bin[g_nbin].stage[63] = 0; g_bin[g_nbin].id[127] = 0; g_nbin++; }
        LeaveCriticalSection(&g_lock);
    } else if (type == COOP_MSG_CHECKPOINT && size >= sizeof(CheckMsg)) {
        EnterCriticalSection(&g_lock);
        if (g_nkin < 32) { memcpy(&g_kin[g_nkin], data, sizeof(CheckMsg)); g_kin[g_nkin].stage[63] = 0; g_kin[g_nkin].id[127] = 0; g_nkin++; }
        LeaveCriticalSection(&g_lock);
    } else if (type == COOP_MSG_ITEM && size >= sizeof(ItemMsg)) {
        EnterCriticalSection(&g_lock);
        if (g_niin < 32) { memcpy(&g_iin[g_niin], data, sizeof(ItemMsg)); g_iin[g_niin].name[127] = 0; if (g_iin[g_niin].type >= 0 && g_iin[g_niin].type < 4) g_niin++; }
        LeaveCriticalSection(&g_lock);
    } else if (type == COOP_MSG_PURPLE_USE && size >= sizeof(PurpleUseMsg)) {
        EnterCriticalSection(&g_lock);
        if (g_nuin < 32) { memcpy(&g_uin[g_nuin], data, sizeof(PurpleUseMsg)); if (g_uin[g_nuin].n > -1000 && g_uin[g_nuin].n < 1000) g_nuin++; }
        LeaveCriticalSection(&g_lock);
    } else if (type == COOP_MSG_HOME && size >= sizeof(HomeMsg)) {
        EnterCriticalSection(&g_lock);
        memcpy(&g_home_in, data, sizeof(HomeMsg)); g_home_fresh = 1;
        if (g_home_in.nworld < 0 || g_home_in.nworld > MAX_WORLDS) g_home_in.nworld = 0;
        LeaveCriticalSection(&g_lock);
    } else if (type == COOP_MSG_STORY && size >= sizeof(StoryMsg)) {
        EnterCriticalSection(&g_lock);
        if (g_nstory < 8) memcpy(&g_story_in[g_nstory++], data, sizeof(StoryMsg));   /* one too many: it comes again in 5 s */
        LeaveCriticalSection(&g_lock);
    } else if (type == COOP_MSG_WORLD && size >= sizeof(WorldMsg)) {
        EnterCriticalSection(&g_lock);
        memcpy(&g_host_world, data, sizeof(WorldMsg)); g_host_world.stage[63] = 0; g_host_world_fresh = 1;
        LeaveCriticalSection(&g_lock);
    }
}

void coop_world_install(void) {
    InitializeCriticalSection(&g_lock);
    F.world_id = modapi_symbol("_ZN16GameDataFunction17getCurrentWorldIdE22GameDataHolderAccessor");
    F.got_shine_actor = modapi_symbol("_ZN16GameDataFunction10isGotShineEPK5Shine");
    F.set_got = modapi_symbol("_ZN12GameDataFile11setGotShineEi");
    F.change_ctor = modapi_symbol("_ZN15ChangeStageInfoC1EPK14GameDataHolderPKcS4_biNS_15SubScenarioTypeE");
    F.change = modapi_symbol("_ZN16GameDataFunction18tryChangeNextStageE20GameDataHolderWriterPK15ChangeStageInfo");
    F.add_coin = modapi_symbol("_ZN12GameDataFile7addCoinEi");
    K.num = modapi_symbol("_ZN16GameDataFunction11getWorldNumE22GameDataHolderAccessor");
    K.stage = modapi_symbol("_ZN16GameDataFunction16getMainStageNameE22GameDataHolderAccessori");
    K.develop = modapi_symbol("_ZN16GameDataFunction19getWorldDevelopNameE22GameDataHolderAccessori");
    D.get_trans = modapi_symbol("_ZN2al8getTransEPKNS_9LiveActorE");
    D.set_z = modapi_symbol("_ZN2al9setTransZEPNS_9LiveActorEf");
    if (!D.set_z) D.get_trans = 0;
    D.reset_at = modapi_symbol("_ZN2al13resetPositionEPNS_9LiveActorERKN4sead7Vector3IfEE");
    D.vel0 = modapi_symbol("_ZN2al15setVelocityZeroEPNS_9LiveActorE");
    hole_info_install(); coin_model_install(); counter_install(); story_install();
    modapi_hook_name("_ZN16GameDataFunction26findAreaAndChangeNextStageE20GameDataHolderWriterPKN2al9LiveActorEPKN4sead7Vector3IfEE", exit_hook);
    if (F.add_coin) {                                        /* ldr w9, [x0, #count]: the count's place in this version */
        uint32_t ins = *(const uint32_t *)(uintptr_t)F.add_coin;
        if ((ins & 0xffc003ffu) == 0xb9400009u) COIN_OFF = ((ins >> 10) & 0xfff) * 4;
        else F.add_coin = 0;
    }
    if (!F.add_coin) printf("coop: coins are not shared in this game version (GameDataFile::addCoin is not as expected)\n");
    coop_set_handler(COOP_MSG_WORLD_FIRST, coop_world_message);
    modapi_hook_name("_ZN5Shine4initERKN2al13ActorInitInfoE", shine_init_hook);
    world_request_install();
    F.coin_find = modapi_symbol("_ZNK12GameDataFile22tryFindCoinCollectInfoEPKcS1_");
    F.save_frame = modapi_symbol("_ZN14GameDataHolder19setRequireSaveFrameEv");
    F.pid_create = modapi_symbol("_ZN2al17createPlacementIdERKNS_13ActorInitInfoE");
    F.pid_string = modapi_symbol("_ZNK2al11PlacementId10makeStringEPN4sead22BufferedSafeStringBaseIcEE");
    if (F.coin_find && F.pid_create && F.pid_string
        && !modapi_hook_name("_ZNK12GameDataFile22tryFindCoinCollectInfoEPKcS1_", coin_find_hook)
        && !modapi_hook_name("_ZN12GameDataFile14addCoinCollectEPKN2al11PlacementIdE", coin_add_hook))
    {
        modapi_hook_name("_ZN11CoinCollect4initERKN2al13ActorInitInfoE", coin_init_hook);
        modapi_hook_name("_ZN13CoinCollect2D4initERKN2al13ActorInitInfoE", coin2d_init_hook);
    }
    else { F.coin_find = 0; printf("coop: purple coins are not shared in this game version (a game function was not found)\n"); }
    ITEM_IS_BUY = modapi_symbol("_ZNK12GameDataFile9isBuyItemEPKN8ShopItem8ItemInfoE");
    if (!ITEM_IS_BUY || modapi_hook_name("_ZN12GameDataFile7buyItemEPKN8ShopItem8ItemInfoEb", item_buy_hook)) { ITEM_IS_BUY = 0; printf("coop: shop items are not shared in this game version\n"); }
    if (modapi_hook_name("_ZN12GameDataFile14useCoinCollectEi", purple_use_hook)) printf("coop: purple coins paid are not shared in this game version\n");
    F.is_alive = modapi_symbol("_ZN2al7isAliveEPKNS_9LiveActorE");
    if (F.is_alive && F.pid_create && F.pid_string) {
        static const char *const k_breakable[] = {            /* what breaks and stays broken until the stage is made again */
            "_ZN13BreakMapParts4initERKN2al13ActorInitInfoE",
            "_ZN10BlockBrick4initERKN2al13ActorInitInfoE",
            "_ZN12BlockBrick2D4initERKN2al13ActorInitInfoE",
            "_ZN15BlockBrickBig2D4initERKN2al13ActorInitInfoE",
            "_ZN16CrystalBreakable4initERKN2al13ActorInitInfoE",
            "_ZN6Cactus4initERKN2al13ActorInitInfoE",
            "_ZN10CactusMini4initERKN2al13ActorInitInfoE",
            "_ZN8FrailBox4initERKN2al13ActorInitInfoE",                 /* the wooden boxes (Cap Kingdom and on) */
            "_ZN12CardboardBox4initERKN2al13ActorInitInfoE",
            "_ZN13BreakablePole4initERKN2al13ActorInitInfoE",
            "_ZN26ReactionObjectCarBreakable4initERKN2al13ActorInitInfoE",
            "_ZN22MoonBasementBreakParts4initERKN2al13ActorInitInfoE",
            "_ZN23TRexScrollBreakMapParts4initERKN2al13ActorInitInfoE",
            "_ZN30WaterfallWorldBigBreakableWall4initERKN2al13ActorInitInfoE",
            "_ZN8CoinRing4initERKN2al13ActorInitInfoE",                 /* a ring of coins: gone once taken */
        };
        static const char *const k_coin[] = {                 /* gold coins: placed, and those of rings, rails and stacks */
            "_ZN4Coin4initERKN2al13ActorInitInfoE",
            "_ZN6Coin2D4initERKN2al13ActorInitInfoE",
            "_ZN10Coin2DCity4initERKN2al13ActorInitInfoE",
            "_ZN13CoinChameleon4initERKN2al13ActorInitInfoE",
        };
        int hooked = 0;
        for (size_t i = 0; i < sizeof k_breakable / sizeof k_breakable[0]; i++)
            if (modapi_symbol(k_breakable[i]) && !modapi_hook_name(k_breakable[i], break_init_hook)) hooked++;
        for (size_t i = 0; i < sizeof k_coin / sizeof k_coin[0]; i++)
            if (modapi_symbol(k_coin[i]) && !modapi_hook_name(k_coin[i], coin_gold_init_hook)) hooked++;
        if (!hooked) F.is_alive = 0;
        printf("coop: broken objects and gold coins are shared (%d kinds)\n", hooked);
    } else F.is_alive = 0;
    F.cp_is_got = modapi_symbol("_ZN16GameDataFunction15isGotCheckpointE22GameDataHolderAccessorPN2al11PlacementIdE");
    F.cp_set = modapi_symbol("_ZN16GameDataFunction15setCheckpointIdE20GameDataHolderWriterPKN2al11PlacementIdE");
    F.cp_after = modapi_symbol("_ZN14CheckpointFlag8setAfterEv");
    if (F.cp_is_got && F.cp_set && F.pid_create && F.pid_string
        && !modapi_hook_name("_ZN14CheckpointFlag4initERKN2al13ActorInitInfoE", cp_init_hook)
        && !modapi_hook_name("_ZN16GameDataFunction15setCheckpointIdE20GameDataHolderWriterPKN2al11PlacementIdE", cp_set_hook))
        printf("coop: checkpoint flags are shared\n");
    else { F.cp_set = 0; printf("coop: checkpoint flags are not shared in this game version (a game function was not found)\n"); }
    {   /* the Odyssey: the places of its data, read from the game's own accessors (ldr w/x with an unsigned offset) */
        uint64_t f_act = modapi_symbol("_ZN16GameDataFunction14isActivateHomeE22GameDataHolderAccessor");
        uint64_t p_act = modapi_symbol("_ZNK16GameProgressData14isActivateHomeEv");
        uint64_t p_lvl = modapi_symbol("_ZNK16GameProgressData12getHomeLevelEv");
        F.unlock = modapi_symbol("_ZN16GameProgressData15unlockNextWorldEi");
        F.is_unlock = modapi_symbol("_ZNK16GameProgressData13isUnlockWorldEi");
        F.world_num = modapi_symbol("_ZNK9WorldList11getWorldNumEv");
        int ok = f_act && p_act && p_lvl && F.unlock && F.is_unlock && F.world_num;
        if (ok) {
            uint32_t a = ((const uint32_t *)(uintptr_t)f_act)[1];          /* ldr x0, [x8, #data] */
            uint32_t b = *(const uint32_t *)(uintptr_t)p_act;               /* ldr w8, [x0, #status] */
            uint32_t d = *(const uint32_t *)(uintptr_t)p_lvl;               /* ldr w0, [x0, #level] */
            ok = (a & 0xffc003ffu) == 0xf9400100u && (b & 0xffc003ffu) == 0xb9400008u && (d & 0xffc003ffu) == 0xb9400000u;
            if (ok) { HOME_DATA = ((a >> 10) & 0xfff) * 8; HOME_STATUS = ((b >> 10) & 0xfff) * 4; HOME_LEVEL = ((d >> 10) & 0xfff) * 4; }
        }
        if (ok && !modapi_hook_name("_ZN16GameProgressData15unlockNextWorldEi", unlock_hook)) {
            printf("coop: the Odyssey is shared\n");
            F.home_meter = modapi_symbol("_ZN2rs14setupHomeMeterEPN2al9LiveActorE");
            F.home_alive = modapi_symbol("_ZN2al7isAliveEPKNS_9LiveActorE");
            if (!F.home_meter || !F.home_alive || modapi_hook_name("_ZN16ShineTowerRocket18initAfterPlacementEv", rocket_hook)) { F.home_meter = 0; printf("coop: an Odyssey on screen shows changes of the others only in its next stage\n"); }
        }
        else { F.unlock = 0; printf("coop: the Odyssey is not shared in this game version (its data is not as expected)\n"); }
    }
    g_ready = 1;
}
