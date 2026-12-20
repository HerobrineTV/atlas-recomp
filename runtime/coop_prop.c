/* coop_prop.c - PC port: prop hunt (docs/MULTIPLAYER.md, "Game modes"): hidden players as objects of the kingdom, and
 * found players who watch the ones still hidden.
 *
 * While a stage is made, the objects placed in it that have a model and a collision are noted (LiveActor::makeActorAlive).
 * Out of those with a fitting size a few are chosen, by a hash of their names: every game in the same stage comes to the
 * same ones without asking. For each player one model of each is made with the stage (actors can only be made then), with
 * the object's own collision: the others bump into a hidden player, stand on them and lose Cappy at them as with the real
 * object. The own one is only shown. The rest goes through the player's state (coop_player.c): the object's name.
 *
 * A seeker's own game sees what their Cappy hits (the object as it stands there) and tells the host (coop_mode.c).
 * All on the game's thread. TEST AID: SMO_PROP_TEST=1 with SMO_PUPPET_TEST=1: oneself and the test puppet as an object. */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <windows.h>
#include "runtime.h"
#include "coop.h"
#include "coop_guest.h"

#define KINDS     12                                         /* objects to choose from per stage */
#define MAX_CAND  400
#define OWN       (COOP_MAX_PLAYERS - 1)                     /* the own model's row; 0.. are the puppets */
#define CAP_R     45.0f

static struct { uint64_t new_, ctor, init, alive, show, hide, no_clip, no_sensors, sensors, set_trans, set_quat, reset_pos, reset_at, col_on, col_off,
                col_reset, name, bbox, vel0, get_trans; } P;
static struct { char name[40]; uint64_t actor; int n; } g_cand[MAX_CAND];
static int g_ncand, g_collect, g_making;
static struct { char name[40]; float lo[3], hi[3]; int measured; } g_kind[KINDS];
static int g_nkind, g_rows;
static uint64_t g_model[COOP_MAX_PLAYERS][KINDS];
static struct { int shown, solid, loose; float pos[3]; } g_row[COOP_MAX_PLAYERS];   /* shown: kind + 1 */
static volatile LONG g_kinds_now, g_rows_now, g_gen, g_again, g_next;         /* read by other threads */
static int g_own = -1;                                       /* the own object */
static int g_hidden;                                         /* Mario is hidden by us */

static int test(void) { static int t = -1; if (t < 0) t = getenv("SMO_PROP_TEST") && getenv("SMO_PROP_TEST")[0] == '1'; return t; }
static int wanted(void) { return test() || (coop_active() && coop_settings()->mode == COOP_MODE_PROP_HUNT); }
int coop_prop_kinds(void) { return (int)g_kinds_now; }
int coop_prop_room(void) { return (int)g_rows_now; }
int coop_prop_stage(void) { return (int)(g_gen & 0xff); }
void coop_prop_again(void) { InterlockedExchange(&g_again, 1); }
static char g_take[40]; static volatile LONG g_take_on;       /* the object of before, after coming back into a round */
void coop_prop_take(const char *name) {
    InterlockedExchange(&g_take_on, 0);
    snprintf(g_take, sizeof g_take, "%s", name);
    if (name[0]) InterlockedExchange(&g_take_on, 1);
}
void coop_watch_next(void) { InterlockedExchange(&g_next, 1); }

/* ---- the stage's objects */
void coop_prop_scene_begin(void) {                           /* coop_enemy.c, StageScene::init: a new stage is made */
    g_ncand = 0; g_nkind = 0; g_rows = 0; g_collect = 1; g_own = -1; g_hidden = 0;
    memset(g_model, 0, sizeof g_model); memset(g_row, 0, sizeof g_row); memset(g_kind, 0, sizeof g_kind);
    InterlockedExchange(&g_kinds_now, 0); InterlockedExchange(&g_rows_now, 0); InterlockedIncrement(&g_gen);
}
static void alive_hook(Ctx *c, void (*original)(Ctx *c)) {   /* al::LiveActor::makeActorAlive() */
    uint64_t a = c->x[0];
    original(c);
    if (!g_collect || g_making || !a || coop_player_making() || !wanted()) return;
    if (!*(uint64_t *)(uintptr_t)(a + 0x80) || !*(uint64_t *)(uintptr_t)(a + 0x88)) return;   /* CollisionParts, ModelKeeper */
    const char *m = (const char *)(uintptr_t)gcall(c, P.name, a, 0, 0, 0);
    if (!m || !m[0] || strlen(m) >= sizeof g_cand[0].name) return;
    for (int i = 0; i < g_ncand; i++) if (!strcmp(g_cand[i].name, m)) { g_cand[i].n++; return; }
    if (g_ncand >= MAX_CAND) return;
    snprintf(g_cand[g_ncand].name, sizeof g_cand[0].name, "%s", m);
    g_cand[g_ncand].actor = a; g_cand[g_ncand++].n = 1;
}
static uint32_t hash(const char *s) { uint32_t h = 2166136261u; for (; *s; s++) h = (h ^ (uint8_t)*s) * 16777619u; return h ^ h >> 15; }
static int by_hash(const void *a, const void *b) { uint32_t x = hash((const char *)a), y = hash((const char *)b); return x < y ? -1 : x > y; }
static int box_of(Ctx *c, uint64_t actor, float *lo, float *hi) {   /* of its collision, about its origin: what the others bump into */
    static float b[6];
    uint64_t parts = *(uint64_t *)(uintptr_t)(actor + 0x80), server = parts ? *(uint64_t *)(uintptr_t)(parts + 0x130) : 0;   /* CollisionParts, KCollisionServer */
    memset(b, 0, sizeof b);
    if (server) gcall(c, P.bbox, server, (uint64_t)(uintptr_t)b, (uint64_t)(uintptr_t)(b + 3), 0);
    memcpy(lo, b, 12); memcpy(hi, b + 3, 12);
    for (int i = 0; i < 3; i++) if (!(hi[i] > lo[i]) || hi[i] - lo[i] > 1e6f) return 0;
    return 1;
}
void coop_prop_make(Ctx *c, uint64_t info, int puppets) {     /* coop_player.c, al::Scene::endInit */
    g_collect = 0;
    if (!P.init || !wanted()) return;
    static char pick[MAX_CAND][40]; int n = 0, log = test() || (getenv("SMO_PROP_DEBUG") && getenv("SMO_PROP_DEBUG")[0] == '1');
    if (log) { printf("coop: prop info %llx:", (unsigned long long)info); for (int i = 0; i < 12; i++) printf(" %llx", (unsigned long long)((uint64_t *)(uintptr_t)info)[i]); printf("\n"); }
    for (int i = 0; i < g_ncand; i++) {
        float lo[3], hi[3];
        if (!box_of(c, g_cand[i].actor, lo, hi)) { if (log) printf("coop: prop? %s x%d: no box\n", g_cand[i].name, g_cand[i].n); continue; }
        float w = hi[0] - lo[0], h = hi[1] - lo[1], d = hi[2] - lo[2], wide = w > d ? w : d, thin = w < d ? w : d;
        const char *m = g_cand[i].name;                      /* flat ones of 2D parts, doors, people and what hangs stay out */
        int fits = hi[1] > 40 && !strstr(m, "2D") && !strstr(m, "Door") && !strstr(m, "Npc") && h >= 70 && h <= 450 && wide >= 60 && wide <= 450 && thin >= 25;
        const float *at = (const float *)(uintptr_t)gcall(c, P.get_trans, g_cand[i].actor, 0, 0, 0);
        if (log) printf("coop: prop? %s x%d: %.0f x %.0f x %.0f, from %.0f %.0f %.0f, stands at %.0f %.0f %.0f%s\n", g_cand[i].name, g_cand[i].n, w, h, d, lo[0], lo[1], lo[2], at[0], at[1], at[2], fits ? "" : " (size)");
        if (fits) snprintf(pick[n++], sizeof pick[0], "%s", g_cand[i].name);
    }
    qsort(pick, (size_t)n, sizeof pick[0], by_hash);
    if (n > KINDS) n = KINDS;
    g_making = 1;
    static char names[COOP_MAX_PLAYERS][KINDS][20];
    static struct { uint64_t vt; const char *s; } str;       /* a sead::SafeString */
    str.vt = *(uint64_t *)(uintptr_t)0x7101e4ebb8ULL + 16;
    for (int r = 0; r <= OWN; r++) {
        if (r != OWN && r >= puppets) continue;
        for (int k = 0; k < n; k++) {
            snprintf(names[r][k], sizeof names[0][0], "CoopProp%d_%d", r, k);
            uint64_t a = gcall(c, P.new_, 0x108, 0, 0, 0);
            if (!a) break;
            gcall(c, P.ctor, a, (uint64_t)(uintptr_t)names[r][k], 0, 0);
            str.s = pick[k];
            if (log) printf("coop: prop make %d %s\n", r, pick[k]);
            gcall(c, P.init, a, info, (uint64_t)(uintptr_t)&str, 0);
            gcall(c, P.no_sensors, a, 0, 0, 0);
            gcall(c, P.no_clip, a, 0, 0, 0);
            gcall(c, P.alive, a, 0, 0, 0);
            gcall(c, P.hide, a, 0, 0, 0);
            if (*(uint64_t *)(uintptr_t)(a + 0x80)) gcall(c, P.col_off, a, 0, 0, 0);
            g_model[r][k] = a;
        }
    }
    g_making = 0;
    g_nkind = n; g_rows = puppets;
    for (int k = 0; k < n; k++) snprintf(g_kind[k].name, sizeof g_kind[k].name, "%s", pick[k]);
    InterlockedExchange(&g_rows_now, puppets); InterlockedExchange(&g_kinds_now, n);
    printf("coop: prop hunt: %d objects to hide as:", n);
    for (int k = 0; k < n; k++) printf(" %s", g_kind[k].name);
    printf("\n");
}

/* ---- a model put somewhere */
static void yaw_only(const float *q, float *o) {             /* objects stand upright */
    float fx = 2 * (q[0] * q[2] + q[3] * q[1]), fz = 1 - 2 * (q[0] * q[0] + q[1] * q[1]), h = atan2f(fx, fz) * 0.5f;
    o[0] = o[2] = 0; o[1] = sinf(h); o[3] = cosf(h);
}
static void put_away(Ctx *c, int r) {
    if (!g_row[r].shown) return;
    uint64_t a = g_model[r][g_row[r].shown - 1];
    if (g_row[r].solid) gcall(c, P.col_off, a, 0, 0, 0);
    gcall(c, P.hide, a, 0, 0, 0);
    g_row[r].shown = g_row[r].solid = 0;
}
static void put(Ctx *c, int r, int k, const float *pos, const float *quat, int solid) {
    uint64_t a = g_model[r][k];
    if (!a) return;
    if (g_row[r].shown && g_row[r].shown != k + 1) put_away(c, r);
    float q[4], at[3]; yaw_only(quat, q);
    memcpy(at, pos, 12);
    if (!g_kind[k].measured) {                               /* its box about its own origin */
        g_kind[k].measured = 1;
        if (!box_of(c, a, g_kind[k].lo, g_kind[k].hi)) { g_kind[k].lo[0] = g_kind[k].lo[2] = -60; g_kind[k].hi[0] = g_kind[k].hi[2] = 60; g_kind[k].hi[1] = 150; }
        if (test() || getenv("SMO_PROP_DEBUG")) printf("coop: prop %s: box %.0f %.0f %.0f .. %.0f %.0f %.0f\n", g_kind[k].name, g_kind[k].lo[0], g_kind[k].lo[1], g_kind[k].lo[2], g_kind[k].hi[0], g_kind[k].hi[1], g_kind[k].hi[2]);
    }
    if (g_kind[k].lo[1] > 5 || g_kind[k].lo[1] < -20) at[1] -= g_kind[k].lo[1];   /* it stands on the ground */
    if (g_row[r].shown) {                                    /* a jump (back after a crash, a warp): not solid on the way, it would take along whoever stands at it */
        float dx = at[0] - g_row[r].pos[0], dy = at[1] - g_row[r].pos[1], dz = at[2] - g_row[r].pos[2];
        if (dx * dx + dy * dy + dz * dz > 300.0f * 300.0f) put_away(c, r);
    }
    if (!g_row[r].shown) g_row[r].loose = 30;
    if (g_row[r].loose > 0) { g_row[r].loose--; solid = 0; }
    memcpy(g_row[r].pos, at, 12);
    gcall(c, P.set_trans, a, (uint64_t)(uintptr_t)at, 0, 0);
    gcall(c, P.set_quat, a, (uint64_t)(uintptr_t)q, 0, 0);
    if (!g_row[r].shown) {
        gcall(c, P.reset_pos, a, 0, 0, 0);
        gcall(c, P.show, a, 0, 0, 0);
        g_row[r].shown = k + 1;
    }
    solid = solid && *(uint64_t *)(uintptr_t)(a + 0x80) != 0;
    if (solid != g_row[r].solid) {
        if (solid) { gcall(c, P.col_reset, a, 0, 0, 0); gcall(c, P.col_on, a, 0, 0, 0); } else gcall(c, P.col_off, a, 0, 0, 0);
        g_row[r].solid = solid;
    }
}
int coop_prop_puppet(Ctx *c, int r, const char *name, const float *pos, const float *quat) {   /* another player; name NULL: not an object now */
    if (r < 0 || r >= OWN) return 0;
    int k = -1;
    if (name && name[0] && r < g_rows) for (int i = 0; i < g_nkind; i++) if (!strcmp(g_kind[i].name, name)) k = i;
    if (k < 0 || !g_model[r][k]) { put_away(c, r); return 0; }
    put(c, r, k, pos, quat, !coop_watching());
    return 1;
}
/* is there a puppet's object where this Cappy flew from a to b? */
int coop_prop_hit(int r, const float *quat, const float *a, const float *b) {
    if (r < 0 || r >= OWN || !g_row[r].shown) return 0;
    int k = g_row[r].shown - 1;
    float q[4]; yaw_only(quat, q);
    float s = 2 * q[1] * q[3], cs = 1 - 2 * q[1] * q[1], len = 0, d[3];
    for (int i = 0; i < 3; i++) { d[i] = b[i] - a[i]; len += d[i] * d[i]; }
    int steps = 1 + (int)(sqrtf(len) / 20); if (steps > 40) steps = 40;
    for (int i = 0; i <= steps; i++) {
        float t = (float)i / (float)steps, x = a[0] + d[0] * t - g_row[r].pos[0], y = a[1] + d[1] * t - g_row[r].pos[1], z = a[2] + d[2] * t - g_row[r].pos[2];
        float l[3] = {x * cs - z * s, y, x * s + z * cs};
        int in = 1;
        for (int j = 0; j < 3; j++) if (l[j] < g_kind[k].lo[j] - CAP_R || l[j] > g_kind[k].hi[j] + CAP_R) in = 0;
        if (in) return 1;
    }
    return 0;
}

/* ---- oneself */
static void mario(Ctx *c, uint64_t player, int hide) {       /* PlayerModelChangerHakoniwa (player + 0x160): change, model, silhouette, shadow */
    uint64_t ch = *(uint64_t *)(uintptr_t)(player + 0x160);
    (void)c;
    if (!ch) return;
    uint8_t *f = (uint8_t *)(uintptr_t)(ch + 0x40);
    if (hide) { if (f[1] || f[2] || f[3]) { f[0] = 1; f[1] = f[2] = f[3] = 0; } g_hidden = 1; }
    else if (g_hidden) { f[0] = f[1] = f[2] = f[3] = 1; g_hidden = 0; }
}
int coop_prop_own(Ctx *c, uint64_t player, const float *pos, const float *quat, char *name, size_t cap) {   /* 1 = an object now */
    int on = g_nkind && (test() || coop_mode_disguised());
    name[0] = 0;
    if (!on) { if (g_own >= 0) { put_away(c, OWN); g_own = -1; if (!coop_watching()) mario(c, player, 0); } return 0; }
    int again = InterlockedExchange(&g_again, 0);
    int take = -1;
    if (g_take_on) for (int i = 0; i < g_nkind; i++) if (!strcmp(g_kind[i].name, g_take)) take = i;
    if (take >= 0) {
        InterlockedExchange(&g_take_on, 0); g_own = take;
        printf("coop: you are again: %s\n", g_kind[g_own].name);
    } else if (g_own < 0 || again) {
        int was = g_own;
        LARGE_INTEGER t; QueryPerformanceCounter(&t);
        uint32_t x = (uint32_t)(t.QuadPart ^ t.QuadPart >> 13) * 2654435761u;
        g_own = (int)((x >> 8) % (uint32_t)g_nkind);
        if (g_own == was) g_own = (g_own + 1) % g_nkind;
        printf("coop: you are now: %s\n", g_kind[g_own].name);
    }
    put(c, OWN, g_own, pos, quat, 0);
    mario(c, player, 1);
    snprintf(name, cap, "%s", g_kind[g_own].name);
    return 1;
}

/* ---- watching: the own player, unseen and untouchable, is kept where one of the hidden ones is; the camera follows it */
static volatile LONG g_watch;
static char g_watch_name[COOP_NAME_MAX];
int coop_watching(void) { return (int)g_watch; }
int coop_watch_name(char *out, size_t cap) { if (!g_watch) return 0; snprintf(out, cap, "%s", g_watch_name); return 1; }
int coop_watch_tick(Ctx *c, uint64_t player) {               /* every frame, after the game moved the player */
    static uint64_t who;
    static float at[3]; static int fresh;
    uint64_t ids[COOP_MAX_PLAYERS]; float pos[COOP_MAX_PLAYERS][3];
    int want = coop_mode_watches() && !coop_player_local(2), n = want ? coop_player_near(ids, pos, COOP_MAX_PLAYERS) : 0, sel = -1, first = -1;
    int next = InterlockedExchange(&g_next, 0);
    CoopPlayer pl[COOP_MAX_PLAYERS]; int np = want ? coop_players(pl, COOP_MAX_PLAYERS) : 0;
    const char *nm = "?";
    for (int pass = 0; pass < 2 && sel < 0; pass++)
        for (int i = 0, seen = 0; i < np; i++) {
            if (pl[i].id == who) { seen = 1; if (next && !pass) continue; }
            if (pl[i].role != COOP_ROLE_HIDER) continue;
            for (int k = 0; k < n; k++) if (ids[k] == pl[i].id) {
                if (first < 0) first = k;
                if ((pass || !next ? pl[i].id == who : seen) && sel < 0) { sel = k; }
            }
        }
    if (next && sel >= 0 && ids[sel] == who && first >= 0) sel = first;
    if (sel < 0) sel = first;
    if (sel < 0) {
        if (g_watch) { InterlockedExchange(&g_watch, 0); gcall(c, P.sensors, player, 0, 0, 0); mario(c, player, 0); who = 0; printf("coop: not watching any more\n"); }
        return 0;
    }
    for (int i = 0; i < np; i++) if (pl[i].id == ids[sel]) nm = pl[i].name;
    if (who != ids[sel] || !g_watch) { who = ids[sel]; fresh = 1; snprintf(g_watch_name, sizeof g_watch_name, "%s", nm); printf("coop: watching %s\n", nm); }
    float far2 = 0; for (int i = 0; i < 3; i++) { float d = pos[sel][i] - at[i]; far2 += d * d; }
    if (fresh || far2 > 1000.0f * 1000.0f) { memcpy(at, pos[sel], 12); fresh = 0; }
    else for (int i = 0; i < 3; i++) at[i] += (pos[sel][i] - at[i]) * 0.3f;
    InterlockedExchange(&g_watch, 1);
    gcall(c, P.no_sensors, player, 0, 0, 0);
    gcall(c, P.vel0, player, 0, 0, 0);
    gcall(c, P.reset_at, player, (uint64_t)(uintptr_t)at, 0, 0);
    mario(c, player, 1);
    return 1;
}
static void no_throw_hook(Ctx *c, void (*original)(Ctx *c)) {   /* HackCap::isEnableThrow, isEnableSpinAttack: an object has no cap */
    original(c);
    if (g_own >= 0 || g_watch) c->x[0] = 0;
}

/* The game's lists of what is drawn and moved have one place per model (or actor) name and a size fixed for each stage;
 * it never looks whether there is room. Our own models go beyond that in a small stage such as the inside of the
 * Odyssey and then overwrite the next list, so a full list gets a bigger array. Both kinds of list: +0x10 room, +0x14
 * used, +0x18 the array. The array is in the stage's heap and goes with it, the old one too. */
static void list_room(Ctx *c, void (*original)(Ctx *c)) {     /* ExecutorListActorModelDrawBase::registerActorModel, ExecutorListActorExecuteBase::registerActor */
    uint64_t list = c->x[0];
    int32_t *room = (int32_t *)(uintptr_t)(list + 0x10), used = room[1];
    if (used >= room[0] && P.new_) {
        int more = (room[0] < 8 ? 8 : room[0]) * 2;
        uint64_t a = gcall(c, P.new_, (uint64_t)more * 8, 0, 0, 0), *at = (uint64_t *)(uintptr_t)(list + 0x18);
        if (a) {
            memset((void *)(uintptr_t)a, 0, (size_t)more * 8);
            if (room[0] > 0) memcpy((void *)(uintptr_t)a, (void *)(uintptr_t)*at, (size_t)room[0] * 8);
            if (getenv("SMO_PROP_DEBUG")) printf("coop: list %s: room for %d instead of %d\n", (const char *)(uintptr_t)*(uint64_t *)(uintptr_t)(list + 8), more, room[0]);
            *at = a; room[0] = more;
        }
    }
    original(c);
}

void coop_prop_install(void) {                                /* coop_player_install */
    P.new_ = modapi_symbol("_Znwm");
    modapi_hook_name("_ZN2al30ExecutorListActorModelDrawBase18registerActorModelEPNS_9LiveActorE", list_room);
    modapi_hook_name("_ZN2al28ExecutorListActorExecuteBase13registerActorEPNS_9LiveActorE", list_room);
    P.ctor = modapi_symbol("_ZN2al9LiveActorC1EPKc");
    P.init = modapi_symbol("_ZN2al24initActorWithArchiveNameEPNS_9LiveActorERKNS_13ActorInitInfoERKN4sead14SafeStringBaseIcEEPKc");
    P.alive = modapi_symbol("_ZN2al9LiveActor14makeActorAliveEv");
    P.show = modapi_symbol("_ZN2al9showModelEPNS_9LiveActorE");
    P.hide = modapi_symbol("_ZN2al9hideModelEPNS_9LiveActorE");
    P.no_clip = modapi_symbol("_ZN2al18invalidateClippingEPNS_9LiveActorE");
    P.no_sensors = modapi_symbol("_ZN2al20invalidateHitSensorsEPNS_9LiveActorE");
    P.sensors = modapi_symbol("_ZN2al18validateHitSensorsEPNS_9LiveActorE");
    P.set_trans = modapi_symbol("_ZN2al15updatePoseTransEPNS_9LiveActorERKN4sead7Vector3IfEE");
    P.set_quat = modapi_symbol("_ZN2al14updatePoseQuatEPNS_9LiveActorERKN4sead4QuatIfEE");
    P.reset_pos = modapi_symbol("_ZN2al13resetPositionEPNS_9LiveActorE");
    P.reset_at = modapi_symbol("_ZN2al13resetPositionEPNS_9LiveActorERKN4sead7Vector3IfEE");
    P.col_on = modapi_symbol("_ZN2al22validateCollisionPartsEPNS_9LiveActorE");
    P.col_off = modapi_symbol("_ZN2al24invalidateCollisionPartsEPNS_9LiveActorE");
    P.col_reset = modapi_symbol("_ZN2al20resetAllCollisionMtxEPNS_9LiveActorE");
    P.name = modapi_symbol("_ZN2al12getModelNameEPKNS_9LiveActorE");
    P.bbox = modapi_symbol("_ZNK2al16KCollisionServer9getMinMaxEPN4sead7Vector3IfEES4_");
    P.vel0 = modapi_symbol("_ZN2al15setVelocityZeroEPNS_9LiveActorE");
    P.get_trans = modapi_symbol("_ZN2al8getTransEPKNS_9LiveActorE");
    const uint64_t *p = (const uint64_t *)&P; int ok = 1;
    for (size_t i = 0; i < sizeof P / sizeof(uint64_t); i++) if (!p[i]) ok = 0;
    if (!ok || modapi_hook_name("_ZN2al9LiveActor14makeActorAliveEv", alive_hook)) { P.init = 0; printf("coop: prop hunt is not possible in this game version (a game function was not found)\n"); return; }
    modapi_hook_name("_ZNK7HackCap13isEnableThrowEv", no_throw_hook);
    modapi_hook_name("_ZNK7HackCap18isEnableSpinAttackEv", no_throw_hook);
}
