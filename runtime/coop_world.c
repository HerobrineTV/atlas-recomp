/* coop_world.c - PC port, multiplayer stage 4: what the players share of the world (docs/MULTIPLAYER.md).
 *
 * Moons. A game's save keeps a got flag for each of the game's 1024 moons (GameDataFile: an array at +2464 of 0x238-byte
 * entries, the flag at +465; the index is the same in every game). Twice a second each game looks for flags that came on
 * and tells the others (COOP_MSG_MOON, reliable); the others set the moon with GameDataFile::setGotShine(int), the game's
 * own path (counts, the kingdom's list). A moon actor of the stage that becomes got that way goes away (killed); one this
 * game's Mario is collecting is not touched. With "follow the host" off, a moon is taken over only within the kingdom
 * it was found in.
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

#define NMOON 1024
#define MAX_SHINES 128
#pragma pack(push, 1)
typedef struct { int32_t idx, world; } MoonMsg;
typedef struct { int32_t world; char stage[64]; } WorldMsg;
#pragma pack(pop)

static struct { uint64_t world_id, got_shine_actor, set_got, change_ctor, change; } F;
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
/* GameDataFunction::tryChangeNextStage with a ChangeStageInfo(holder, entrance "start", stage, false, scenario -1 = as
 * the save has it, SubScenarioType 0): the game's own stage change */
static int change_stage(Ctx *c, uint64_t holder, const char *stage) {
    static __declspec(align(16)) uint8_t info[2048];
    static char st[64];
    static const char entrance[] = "start";
    if (!F.change_ctor || !F.change) return 0;
    snprintf(st, sizeof st, "%s", stage);
    memset(info, 0, sizeof info);
    Ctx keep; memcpy(&keep, c, sizeof keep);
    c->x[0] = (uint64_t)(uintptr_t)info; c->x[1] = holder; c->x[2] = (uint64_t)(uintptr_t)entrance; c->x[3] = (uint64_t)(uintptr_t)st;
    c->x[4] = 0; c->x[5] = (uint64_t)(uint32_t)-1; c->x[6] = 0;
    call_guest(c, F.change_ctor);
    memcpy(c, &keep, sizeof keep);
    return (int)(gcall(c, F.change, holder, (uint64_t)(uintptr_t)info, 0, 0) & 1);
}
static int debug(void) { static int d = -1; if (d < 0) d = getenv("SMO_WORLD_DEBUG") && getenv("SMO_WORLD_DEBUG")[0] == '1'; return d; }

/* StageScene::init (coop_enemy.c's hook): a new stage, its moon actors come with it */
void coop_world_scene_begin(void) { g_nshine = 0; }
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
        if (!follow && in[k].world != my_world) continue;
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
    size_t n = strlen(h.stage);
    if (n < 9 || strcmp(h.stage + n - 9, "HomeStage")) return;    /* the host is still on the way */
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
    uint64_t holder = coop_save_holder(), file = file_of(holder);
    if (!holder || !file || !F.set_got) return;
    g_frame++;
    int my_world = world_of(c, holder);
    int follow = coop_settings()->follow_host_world;
    if (file != g_have_file) {                                     /* a save (re)loaded: what it has is no news */
        for (int i = 0; i < NMOON; i++) g_have[i] = (uint8_t)got(file, i);
        g_have_file = file;
    }
    apply_moons(c, holder, file, my_world, follow);
    if (g_frame % 30 == 0) send_moons(file, my_world);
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
    if (type == COOP_MSG_MOON && size >= sizeof(MoonMsg)) {
        EnterCriticalSection(&g_lock);
        if (g_nin < 256) memcpy(&g_in[g_nin++], data, sizeof(MoonMsg));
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
    coop_set_handler(COOP_MSG_WORLD_FIRST, coop_world_message);
    modapi_hook_name("_ZN5Shine4initERKN2al13ActorInitInfoE", shine_init_hook);
    g_ready = 1;
}
