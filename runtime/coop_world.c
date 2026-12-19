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
static int change_stage_at(Ctx *c, uint64_t holder, const char *stage, const char *at) {
    static __declspec(align(16)) uint8_t info[2048];
    static char st[64];
    static char entrance[64];
    if (!F.change_ctor || !F.change) return 0;
    snprintf(entrance, sizeof entrance, "%s", at);
    snprintf(st, sizeof st, "%s", stage);
    memset(info, 0, sizeof info);
    Ctx keep; memcpy(&keep, c, sizeof keep);
    c->x[0] = (uint64_t)(uintptr_t)info; c->x[1] = holder; c->x[2] = (uint64_t)(uintptr_t)entrance; c->x[3] = (uint64_t)(uintptr_t)st;
    c->x[4] = 0; c->x[5] = (uint64_t)(uint32_t)-1; c->x[6] = 0;
    call_guest(c, F.change_ctor);
    memcpy(c, &keep, sizeof keep);
    return (int)(gcall(c, F.change, holder, (uint64_t)(uintptr_t)info, 0, 0) & 1);
}
static int change_stage(Ctx *c, uint64_t holder, const char *stage) { return change_stage_at(c, holder, stage, "start"); }
static int debug(void) { static int d = -1; if (d < 0) d = getenv("SMO_WORLD_DEBUG") && getenv("SMO_WORLD_DEBUG")[0] == '1'; return d; }

/* ---- purple coins (CoinCollect). GameDataFile::addCoinCollect(const al::PlacementId *) looks the coin up with
 * tryFindCoinCollectInfo(stage name, the placement id as a string), sets the entry's got flag (+316), counts it for the
 * kingdom (int array at +2560, index max(the int at +2544, 0)) and asks for a save (GameDataHolder at +2128,
 * setRequireSaveFrame). The getting game reads the key while that runs and tells the others; they do the same three steps
 * with the key, and a coin of their stage with that id goes away. */
#define MAX_COINS 128
static uint64_t g_coin[MAX_COINS]; static char g_coin_id[MAX_COINS][128]; static int g_ncoin;   /* the stage's coins */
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
static void coin_init_hook(Ctx *c, void (*original)(Ctx *c)) {      /* CoinCollect::init(const ActorInitInfo &) */
    uint64_t self = c->x[0], info = c->x[1];
    original(c);
    if (g_ncoin >= MAX_COINS || !F.pid_create) return;
    uint64_t pid = gcall(c, F.pid_create, info, 0, 0, 0);
    pid_text(c, pid, g_coin_id[g_ncoin], sizeof g_coin_id[0]);
    if (g_coin_id[g_ncoin][0]) g_coin[g_ncoin++] = self;
}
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
void coop_world_scene_begin(void) { g_nrocket = 0; g_nshine = 0; g_ncoin = 0; g_nbrk = 0; g_ncp = 0; g_stage_made = 0; }
static void shine_init_hook(Ctx *c, void (*original)(Ctx *c)) {   /* Shine::init(const ActorInitInfo&) */
    uint64_t self = c->x[0];
    original(c);
    if (g_nshine < MAX_SHINES) g_shine[g_nshine++] = self;
}

static void apply_moons(Ctx *c, uint64_t holder, uint64_t file, int my_world, int follow) {
    MoonMsg in[256]; int n;
    EnterCriticalSection(&g_lock); n = g_nin; memcpy(in, g_in, sizeof(MoonMsg) * (size_t)n); g_nin = 0; LeaveCriticalSection(&g_lock);
    for (int k = 0; k < n; k++) {
        int i = in[k].idx;
        if (i < 0 || i >= NMOON || got(file, i)) { if (i >= 0 && i < NMOON) g_have[i] = 1; continue; }
        (void)follow; (void)my_world;                                /* every moon, whatever kingdom it is in */
        uint8_t before[MAX_SHINES];
        for (int s = 0; s < g_nshine; s++) before[s] = F.got_shine_actor ? (uint8_t)(gcall(c, F.got_shine_actor, g_shine[s], 0, 0, 0) & 1) : 1;
        gcall(c, F.set_got, file, (uint64_t)(uint32_t)i, 0, 0);
        g_have[i] = 1;
        int gone = 0;
        for (int s = 0; s < g_nshine; s++) {
            if (before[s] || !(gcall(c, F.got_shine_actor, g_shine[s], 0, 0, 0) & 1)) continue;
            uint64_t vt = *(uint64_t *)(uintptr_t)g_shine[s];
            if (vt) { gcall(c, *(uint64_t *)(uintptr_t)(vt + 40), g_shine[s], 0, 0, 0); gone++; }   /* LiveActor::kill */
        }
        printf("coop: moon %d got by another player%s\n", i, gone ? " (taken away here)" : "");
        (void)holder;
    }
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
static struct { uint64_t get_trans, set_z; } D;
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
    { static const char *to = NULL; static DWORD t0; static int done;                 /* TEST AID: SMO_COOP_STAGE=<s>:<stage> */
      if (!done && !to) { to = getenv("SMO_COOP_STAGE"); if (!to || !strchr(to, ':')) done = 1; }
      uint64_t ids[8]; float pos[8][3];                            /* s seconds after two play */
      if (!done && !t0 && coop_player_near(ids, pos, 8) > 0) t0 = GetTickCount();
      if (!done && t0 && GetTickCount() - t0 > (DWORD)atoi(to) * 1000 && change_stage(c, holder, strchr(to, ':') + 1)) { done = 1; printf("coop: test: to %s\n", strchr(to, ':') + 1); } }
    if (file != g_have_file) {                                     /* a save (re)loaded: what it has is no news */
        for (int i = 0; i < NMOON; i++) g_have[i] = (uint8_t)got(file, i);
        g_have_file = file; g_coins_seen = -1;
        if (F.unlock) home_state(c, file, &g_home_seen);
    }
    if (F.is_alive) breaks_tick(c, my_stage ? my_stage : "");      /* objects: live, whatever save is played */
    if (!coop_save_synced()) {                                     /* a client still on its own save: nothing taken or told */
        EnterCriticalSection(&g_lock); g_nin = 0; g_ncin = 0; g_coin_in = 0; g_coin_in_n = 0; g_nkin = 0; g_home_fresh = 0; LeaveCriticalSection(&g_lock);
        if (F.unlock) home_state(c, file, &g_home_seen);
        for (int i = 0; i < NMOON; i++) g_have[i] = (uint8_t)got(file, i);
        g_coins_seen = -1;
        if (follow) follow_host(c, holder, my_world, my_stage ? my_stage : "");
        return;
    }
    apply_moons(c, holder, file, my_world, follow);
    if (F.coin_find) apply_coins(c, file, my_world, follow, my_stage ? my_stage : "");
    if (F.add_coin) coins_tick(c, file);
    if (F.cp_set) checkpoints_tick(c, holder, my_stage ? my_stage : "");
    if (F.unlock) home_tick(c, file);
    if (g_frame % 30 == 0) send_moons(file, my_world);
    if (g_frame % 300 == 7) {                                      /* all moons every 5 s: one lost or got while loading comes too */
        MoonsMsg m; memset(&m, 0, sizeof m);
        for (int i = 0; i < NMOON; i++) if (got(file, i)) m.bits[i >> 3] |= (uint8_t)(1 << (i & 7));
        coop_send(0, COOP_MSG_MOONS, &m, sizeof m, 1);
    }
    if (follow) follow_host(c, holder, my_world, my_stage ? my_stage : "");
    {   static int moon_at = -1, moon_idx, moon_done, frames2;  /* SMO_WORLD_MOON_AT=<stage frame>:<index>: this game gets that moon */
        if (moon_at < 0) { const char *e = getenv("SMO_WORLD_MOON_AT"); moon_at = 0; if (e && strchr(e, ':')) { moon_at = atoi(e); moon_idx = atoi(strchr(e, ':') + 1); } }
        uint64_t ids[8]; float pos[8][3];
        if (coop_player_near(ids, pos, 8) > 0) frames2++;   /* counted once another player is in this stage */
        if (moon_at > 0 && !moon_done && frames2 >= moon_at) {
            moon_done = 1;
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
    } else if (type == COOP_MSG_HOME && size >= sizeof(HomeMsg)) {
        EnterCriticalSection(&g_lock);
        memcpy(&g_home_in, data, sizeof(HomeMsg)); g_home_fresh = 1;
        if (g_home_in.nworld < 0 || g_home_in.nworld > MAX_WORLDS) g_home_in.nworld = 0;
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
    hole_info_install(); coin_model_install();
    modapi_hook_name("_ZN16GameDataFunction26findAreaAndChangeNextStageE20GameDataHolderWriterPKN2al9LiveActorEPKN4sead7Vector3IfEE", exit_hook);
    if (F.add_coin) {                                        /* ldr w9, [x0, #count]: the count's place in this version */
        uint32_t ins = *(const uint32_t *)(uintptr_t)F.add_coin;
        if ((ins & 0xffc003ffu) == 0xb9400009u) COIN_OFF = ((ins >> 10) & 0xfff) * 4;
        else F.add_coin = 0;
    }
    if (!F.add_coin) printf("coop: coins are not shared in this game version (GameDataFile::addCoin is not as expected)\n");
    coop_set_handler(COOP_MSG_WORLD_FIRST, coop_world_message);
    modapi_hook_name("_ZN5Shine4initERKN2al13ActorInitInfoE", shine_init_hook);
    F.coin_find = modapi_symbol("_ZNK12GameDataFile22tryFindCoinCollectInfoEPKcS1_");
    F.save_frame = modapi_symbol("_ZN14GameDataHolder19setRequireSaveFrameEv");
    F.pid_create = modapi_symbol("_ZN2al17createPlacementIdERKNS_13ActorInitInfoE");
    F.pid_string = modapi_symbol("_ZNK2al11PlacementId10makeStringEPN4sead22BufferedSafeStringBaseIcEE");
    if (F.coin_find && F.pid_create && F.pid_string
        && !modapi_hook_name("_ZNK12GameDataFile22tryFindCoinCollectInfoEPKcS1_", coin_find_hook)
        && !modapi_hook_name("_ZN12GameDataFile14addCoinCollectEPKN2al11PlacementIdE", coin_add_hook))
        modapi_hook_name("_ZN11CoinCollect4initERKN2al13ActorInitInfoE", coin_init_hook);
    else { F.coin_find = 0; printf("coop: purple coins are not shared in this game version (a game function was not found)\n"); }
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
