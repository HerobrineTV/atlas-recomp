/* coop_enemy.c - PC port: multiplayer stage 3, the enemies every player in a stage shares (docs/MULTIPLAYER.md).
 *
 * The enemies that can be captured (each makes a PlayerHackStartShaderCtrl while the stage is made) are listed in the
 * order the stage makes them. The same stage makes the same list in every game, so an index names the same enemy for
 * all; a hash of the list's model names keeps different lists apart.
 *
 * Each enemy is run by one game, its owner. There the game's own code moves it, thinks for it (its nerve) and hits with
 * it, as in a game alone. The owner sends its position, rotation, action, nerve and whether it lives; the other games
 * skip its nerve and set what they are told. So an enemy chases and hits its owner's Mario, and the others are hit by
 * their copy, which stands where the owner's is and is in the same nerve (nerves are the game's static data: the same
 * address in every game; not while it is captured or just was: a capture's nerves need the capturing player).
 *
 * Who owns what: the player with the lowest index in the stage (the arbiter) gives each living enemy to the nearest
 * player (5 m margin, not while locked) and tells everyone. A game whose Mario, Cappy or capture hits an enemy another
 * game owns takes it at once and tells the others (a claim): its own code then plays the stomp, the knock-back or the
 * capture. A captured enemy stays locked to the capturing game.
 *
 * The game's thread: the stage's list (coop_enemy_register / coop_enemy_stage_made, from coop_player.c's hooks), every
 * frame from the player's movement (coop_enemy_tick), every actor's movement (al::LiveActor::movement), the sensor
 * messages (alActorSensorFunction::sendMsgSensorToSensor). The network thread only stores what came (g_lock). */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include <windows.h>
#include "coop.h"
#include "coop_guest.h"

#define MAX_EN   192
#define PER_MSG  13                                         /* states in one message (~1 KB) */
#define NOBODY   255                                        /* no owner told yet: run here */
#define SWITCH_MARGIN 500.0f                                /* 5 m nearer before an enemy changes owner */
enum { EF_ALIVE = 1, EF_LOCK = 2, EF_HACKED = 4, EF_BACK = 8, EF_HIDDEN = 16 };   /* EF_BACK: defeated, then back by its own code (owner) */

#pragma pack(push, 1)
typedef struct { uint32_t hash; uint8_t count; uint8_t pad[3]; } StateHead;     /* COOP_MSG_ENEMY_STATE, then count of: */
typedef struct {
    uint16_t idx;
    uint8_t  flags;                                         /* EF_* */
    uint8_t  pad;
    float    pos[3], quat[4], frame;
    uint64_t nerve;                                         /* its NerveKeeper's nerve (a game address) */
    char     action[32];
} StateEntry;
typedef struct { uint32_t hash; uint16_t n; uint8_t pad[2]; uint8_t owner[MAX_EN]; } Owners;   /* COOP_MSG_ENEMY_OWNERS */
typedef struct { uint32_t hash; uint16_t idx; uint8_t index; uint8_t pad; } Claim;           /* COOP_MSG_ENEMY_CLAIM */
typedef struct { uint32_t hash; uint32_t age; uint8_t bits[MAX_EN / 8]; } Dead;              /* COOP_MSG_ENEMY_DEAD: ms in the stage */
#pragma pack(pop)

typedef struct {
    uint64_t actor;
    uint8_t owner;                                          /* player index, NOBODY */
    DWORD claimed, lock_until, switched;
    int told; StateEntry st;                                /* what its owner said last */
    int placed; float pos[3], quat[4];                      /* shown here (owned elsewhere) */
    char action[32]; uint64_t nerve;
    uint8_t sent_flags; DWORD sent_at;                      /* owned here */
    DWORD hacked_until;                                     /* captured here until then (and 2 s after) */
    int noclip;                                             /* kept running off screen (owned here, others near) */
    int we_clipped_off;                                     /* its clipping was on and we turned it off */
    int was_remote;                                         /* run elsewhere until the last frame */
    int heavy;                                              /* a Chain Chomp: a bigger margin before it changes owner */
    int ever_hacked;                                        /* captured (here or elsewhere) since the stage was made */
    uint64_t init_nerve;                                    /* its nerve when the stage was made (a waiting one) */
    float home[3];                                          /* where the stage put it */
    DWORD sunk_since;                                       /* a Chain Chomp owned here far below home since then */
    /* defeated: seen alive, then dead (here or as told); ever_defeated: that happened in this game's stage; back: alive
     * again after that. See "dead stays dead" (coop_enemy_tick). */
    int seen_alive, defeated, ever_defeated, back;
    int we_hid;                                             /* a copy: its model hidden and its sensors off here, as at its owner */
} Enemy;

/* Nerves of a capture. A captured enemy goes through nerves of its own (captured, let go, getting up) whose code needs
 * the capturing player and what the capture left in the actor. Copied to another game and run there later (that game
 * takes the enemy over), such a nerve waits for something that never comes: the enemy stands frozen and cannot be
 * captured again. Which nerves those are is learnt per stage: a nerve seen on an enemy that has been captured and never
 * on one that has not. Such a nerve is not copied, and an enemy taken over in one starts again in its first nerve. */
#define NNERVE 512
static uint64_t g_nv_normal[NNERVE]; static int g_nnormal;
static int nerve_normal(uint64_t nv) { for (int i = 0; i < g_nnormal; i++) if (g_nv_normal[i] == nv) return 1; return 0; }
static void nerve_seen(const void *ep, uint64_t nv);

static Enemy g_en[MAX_EN];
/* dead stays dead: a game that makes the stage again (its player died, or came back through a loading zone) has all its
 * enemies alive at their places. Told on as alive, the others' copies of enemies defeated long ago came back there as
 * ghosts that could not be hit. So every game in the stage tells each second which enemies it saw defeated and how long
 * it is in the stage (COOP_MSG_ENEMY_DEAD). An enemy alive here that a game in the stage longer saw defeated, and this
 * game never did, goes (it was defeated before this game came); a copy here of an enemy this game saw defeated does not
 * come back for an owner that came later (unless the owner's own code brought it back: EF_BACK). */
static DWORD g_made_at;
static struct { uint64_t from; uint32_t age; int fresh; uint8_t bits[MAX_EN / 8]; } g_in_dead[COOP_MAX_PLAYERS];
static uint32_t g_age_of[256]; static DWORD g_age_at[256];   /* by player index: its time in the stage, told then */
static int g_nen;
static void nerve_seen(const void *ep, uint64_t nv) {       /* nv on enemy e: learnt as a normal nerve if e was never captured */
    const Enemy *e = (const Enemy *)ep;
    if (!nv || e->ever_hacked || g_nnormal >= NNERVE || nerve_normal(nv)) return;
    g_nv_normal[g_nnormal++] = nv;
}
static uint32_t g_hash;
static uint64_t g_build[MAX_EN];                            /* the stage being made */
static int g_nbuild;
static int g_live;                                          /* the stage is made: actors made from now on are not listed */
static uint32_t g_build_hash = 2166136261u;
#define HSIZE 512                                           /* actor -> index + 1 */
static uint64_t g_hkey[HSIZE];
static uint16_t g_hval[HSIZE];
static int g_me = -1;                                       /* my player index */
static int g_frame, g_owners_dirty, g_arbiter;
static uint64_t g_skip_nerve, g_skip_attack;
static int g_restoring;                                     /* our own al::validateClipping call */                /* the actor moved now whose nerve / attacks are skipped */

/* received (network thread) */
static CRITICAL_SECTION g_lock;
static uint32_t g_net_hash;
static struct { int fresh; uint64_t from; StateEntry st; } g_in[MAX_EN];
static Owners g_in_owners;
static int g_in_owners_fresh;
static struct { uint16_t idx; uint64_t from; } g_in_claim[32];
static int g_nin_claim;

static struct {
    uint64_t get_trans, get_quat, set_trans, set_quat, start_action, exist_action, action_name, is_alive, get_frame,
             set_frame, model_name, has_model, vel_zero, del_effects, effect_keeper, no_clip, clip, is_no_clip, reset_pos,
             is_hide, hide, show, sens_on, sens_off;
} F;

/* ---- the list */
static int lookup(uint64_t a) {
    if (!a || !g_nen) return -1;
    uint32_t h = (uint32_t)((a >> 3) * 2654435761u) & (HSIZE - 1);
    for (int n = 0; n < HSIZE; n++, h = (h + 1) & (HSIZE - 1)) {
        if (g_hkey[h] == a) return g_hval[h] - 1;
        if (!g_hkey[h]) return -1;
    }
    return -1;
}
static void put(uint64_t a, int i) {
    uint32_t h = (uint32_t)((a >> 3) * 2654435761u) & (HSIZE - 1);
    while (g_hkey[h] && g_hkey[h] != a) h = (h + 1) & (HSIZE - 1);
    g_hkey[h] = a; g_hval[h] = (uint16_t)(i + 1);
}
int coop_enemy_index(uint64_t actor) { return lookup(actor); }
uint64_t coop_enemy_actor(int i) { return i >= 0 && i < g_nen ? g_en[i].actor : 0; }

void coop_enemy_register(Ctx *c, uint64_t actor) {
    if (!actor || g_live || g_nbuild >= MAX_EN) return;
    for (int i = 0; i < g_nbuild; i++) if (g_build[i] == actor) return;
    (void)c;
    g_build[g_nbuild++] = actor;
}
/* not shared although they have an enemy sensor: the blocks of the 2D sections (map parts), and the bosses with what they
 * throw and shoot. A boss fight is a long chain of nerves with its own counters (hits taken, phase, the battle's demos,
 * the camera, the arena's parts) that only the boss's own code keeps: copied to another game by nerve and position it
 * was skipped there or stood frozen in a demo, and taken over by a game whose player came nearer it fell through its
 * arena. Each game fights its own boss, as alone; the moon it leaves is shared. */
static int not_shared(const char *m) {
    static const char *const k_boss[] = {
        "Block", "Boss", "Koopa", "Stacker", "CapThrower", "BombTail", "Breeda", "FireBlower", "GiantWanderBoss",
        "SmallWanderBoss", "GolemClimb", "Mofumofu", "Kakku",
    };
    if (!m) return 0;
    for (size_t i = 0; i < sizeof k_boss / sizeof k_boss[0]; i++) if (!strncmp(m, k_boss[i], strlen(k_boss[i]))) return 1;
    return 0;
}
void coop_enemy_stage_gone(void) {                         /* a new stage is being made: the old actors are gone */
    g_nen = 0;
    memset(g_hkey, 0, sizeof g_hkey);
}
void coop_enemy_stage_made(Ctx *c) {
    memset(g_en, 0, sizeof g_en);
    memset(g_hkey, 0, sizeof g_hkey);
    g_nen = 0;
    for (int i = 0; i < g_nbuild; i++) {                   /* the list and its hash: the model names in order */
        /* an actor with an enemy sensor but no model (an attack's hit area) is not an enemy of its own */
        if (!F.has_model || !(gcall(c, F.has_model, g_build[i], 0, 0, 0) & 1)) continue;
        const char *m = F.model_name ? (const char *)(uintptr_t)gcall(c, F.model_name, g_build[i], 0, 0, 0) : NULL;
        if (not_shared(m)) continue;
        for (const char *s = m ? m : "?"; *s; s++) g_build_hash = (g_build_hash ^ (uint8_t)*s) * 16777619u;
        g_build_hash = (g_build_hash ^ '|') * 16777619u;
        g_en[g_nen].actor = g_build[i]; g_en[g_nen].owner = NOBODY; g_en[g_nen].heavy = m && strstr(m, "Wanwan") != NULL;
        {   uint64_t nk = *(uint64_t *)(uintptr_t)(g_build[i] + 144);   /* LiveActor: its NerveKeeper; +8 the nerve */
            g_en[g_nen].init_nerve = nk ? *(uint64_t *)(uintptr_t)(nk + 8) : 0;
            const float *hp = F.get_trans ? (const float *)(uintptr_t)gcall(c, F.get_trans, g_build[i], 0, 0, 0) : NULL;
            if (hp) memcpy(g_en[g_nen].home, hp, 12); }
        put(g_build[i], g_nen); g_nen++;
    }
    g_hash = g_build_hash ^ (uint32_t)g_nen;
    g_nnormal = 0;
    for (int i = 0; i < g_nen; i++) nerve_seen(&g_en[i], g_en[i].init_nerve);
    g_nbuild = 0; g_build_hash = 2166136261u;
    g_live = 1;
    if (getenv("SMO_ENEMY_DEBUG")) for (int i = 0; i < g_nen; i++) {
        const char *m = F.model_name ? (const char *)(uintptr_t)gcall(c, F.model_name, g_en[i].actor, 0, 0, 0) : NULL;
        printf("coop: enemy %d is %s\n", i, m && m[0] ? m : "?");
    }
    EnterCriticalSection(&g_lock);
    g_net_hash = g_hash;
    memset(g_in, 0, sizeof g_in); g_in_owners_fresh = 0; g_nin_claim = 0;
    memset(g_in_dead, 0, sizeof g_in_dead); memset(g_age_at, 0, sizeof g_age_at);
    g_made_at = GetTickCount();
    LeaveCriticalSection(&g_lock);
    printf("coop: %d enemies shared in this stage (list %08x)\n", g_nen, g_hash);
}

/* ---- owners */
static int index_of(const CoopPlayer *pl, int n, uint64_t id) {
    for (int i = 0; i < n; i++) if (pl[i].id == id) return pl[i].index;
    return -1;
}
static int remote(const Enemy *e) { return g_me >= 0 && e->owner != NOBODY && e->owner != g_me && e->told; }
static void claim(int i) {                                 /* this game takes the enemy now */
    Enemy *e = &g_en[i];
    DWORD now = GetTickCount();
    e->owner = (uint8_t)g_me; e->claimed = e->switched = now; e->lock_until = now + 3000; e->placed = 0;
    Claim m = { g_hash, (uint16_t)i, (uint8_t)g_me, 0 };
    coop_send(0, COOP_MSG_ENEMY_CLAIM, &m, sizeof m, 1);
    g_owners_dirty = 1;
    if (getenv("SMO_ENEMY_DEBUG")) printf("coop: enemy %d taken over\n", i);
}
void coop_enemy_take(uint64_t actor) {                      /* coop_player.c (the test Goomba): this game runs it */
    int i = lookup(actor);
    if (i >= 0 && g_me >= 0 && coop_active() && g_en[i].owner != g_me) claim(i);
}
static void send_owners(void) {
    Owners m; memset(&m, 0, sizeof m);
    m.hash = g_hash; m.n = (uint16_t)g_nen;
    for (int i = 0; i < g_nen; i++) m.owner[i] = g_en[i].owner;
    coop_send(0, COOP_MSG_ENEMY_OWNERS, &m, (uint32_t)(8 + g_nen), 1);
}

static void pull(Ctx *c, const CoopPlayer *pl, int npl, DWORD now) {
    static StateEntry st[MAX_EN]; static uint64_t from[MAX_EN]; static int fresh[MAX_EN];
    Owners ow; int ow_fresh;
    struct { uint16_t idx; uint64_t from; } cl[32]; int ncl;
    EnterCriticalSection(&g_lock);
    for (int i = 0; i < g_nen; i++) { fresh[i] = g_in[i].fresh; if (fresh[i]) { st[i] = g_in[i].st; from[i] = g_in[i].from; g_in[i].fresh = 0; } }
    ow_fresh = g_in_owners_fresh; if (ow_fresh) ow = g_in_owners; g_in_owners_fresh = 0;
    ncl = g_nin_claim; memcpy(cl, g_in_claim, sizeof cl[0] * (size_t)ncl); g_nin_claim = 0;
    static struct { uint64_t from; uint32_t age; int fresh; uint8_t bits[MAX_EN / 8]; } dead[COOP_MAX_PLAYERS];
    memcpy(dead, g_in_dead, sizeof dead);
    for (int k = 0; k < COOP_MAX_PLAYERS; k++) g_in_dead[k].fresh = 0;
    LeaveCriticalSection(&g_lock);
    uint32_t mine = now - g_made_at;
    for (int k = 0; k < COOP_MAX_PLAYERS; k++) {             /* dead stays dead (above) */
        if (!dead[k].fresh) continue;
        int who = index_of(pl, npl, dead[k].from);
        if (who < 0 || who > 255) continue;
        g_age_of[who] = dead[k].age; g_age_at[who] = now;
        if (dead[k].age < mine + 2000) continue;            /* it came after this game (or with it): this game saw what it saw */
        for (int i = 0; i < g_nen; i++) {
            Enemy *e = &g_en[i];
            if (!(dead[k].bits[i >> 3] & (1 << (i & 7))) || e->ever_defeated) continue;
            if (!(gcall(c, F.is_alive, e->actor, 0, 0, 0) & 1)) continue;
            uint64_t vt = *(uint64_t *)(uintptr_t)e->actor;
            gcall(c, *(uint64_t *)(uintptr_t)(vt + 40), e->actor, 0, 0, 0);   /* kill */
            e->seen_alive = e->defeated = e->ever_defeated = 1; e->back = 0;
            if (getenv("SMO_ENEMY_DEBUG")) printf("coop: enemy %d was defeated before this game came (player %d saw it): gone here too\n", i, who);
        }
    }
    for (int k = 0; k < ncl; k++) {                         /* another game took an enemy */
        int who = index_of(pl, npl, cl[k].from);
        if (who < 0 || cl[k].idx >= g_nen) continue;
        Enemy *e = &g_en[cl[k].idx];
        e->owner = (uint8_t)who; e->lock_until = now + 3000; e->switched = now; e->told = 0; e->placed = 0;
        g_owners_dirty = 1;
    }
    if (ow_fresh) {
        for (int i = 0; i < g_nen && i < ow.n; i++) {
            uint8_t o = ow.owner[i];
            Enemy *e = &g_en[i];
            if (o == NOBODY || o == e->owner) continue;
            if (e->owner == g_me && now - e->claimed < 1500) continue;   /* my claim is newer than this table */
            e->owner = o; e->told = 0; e->placed = 0;
        }
    }
    for (int i = 0; i < g_nen; i++) {
        if (!fresh[i]) continue;
        Enemy *e = &g_en[i];
        int who = index_of(pl, npl, from[i]);
        if (who < 0 || who != e->owner) continue;          /* only its owner tells */
        e->st = st[i]; e->told = 1;
        if (st[i].flags & EF_HACKED) e->ever_hacked = 1;
        nerve_seen(e, st[i].nerve);
        if (st[i].flags & EF_LOCK) e->lock_until = now + 1000;
    }
}

/* the arbiter: each living enemy to the nearest player in the stage */
static void arbitrate(Ctx *c, DWORD now, const int *idx, float (*pos)[3], int n) {
    int any_free = 0;
    for (int i = 0; i < g_nen; i++) if (g_en[i].owner == NOBODY) any_free = 1;
    if (any_free || g_frame % 15 == 0) {
        for (int i = 0; i < g_nen; i++) {
            Enemy *e = &g_en[i];
            int here = -1;
            for (int k = 0; k < n; k++) if (idx[k] == e->owner) here = k;
            if (here >= 0 && now < e->lock_until) continue;
            int alive = (int)(gcall(c, F.is_alive, e->actor, 0, 0, 0) & 1);
            if (here >= 0 && !alive) continue;               /* the dead stay with whoever has them */
            if (here >= 0 && (e->we_hid || (F.is_hide && (gcall(c, F.is_hide, e->actor, 0, 0, 0) & 1)))) continue;   /* the hidden too */
            const float *p = (const float *)(uintptr_t)gcall(c, F.get_trans, e->actor, 0, 0, 0);
            if (!p) continue;
            int best = 0; float bd = 1e30f, od = 1e30f;
            for (int k = 0; k < n; k++) {
                float dx = pos[k][0] - p[0], dy = pos[k][1] - p[1], dz = pos[k][2] - p[2];
                float d = sqrtf(dx * dx + dy * dy + dz * dz);
                if (d < bd) { bd = d; best = k; }
                if (k == here) od = d;
            }
            if (getenv("SMO_ENEMY_DEBUG") && g_frame % 240 == 0)
                printf("coop: enemy %d owner %d alive %d: nearest player %d at %.0f, owner at %.0f\n", i, e->owner, alive, idx[best], bd, od);
            /* a Chain Chomp stays with its owner while that one is in the stage: every change of owner set it up again
             * from the position told, and now and then it fell through the floor there (a capture still takes it) */
            float margin = SWITCH_MARGIN; DWORD hold = 1000;
            if (here < 0 || (!e->heavy && best != here && od - bd > margin && now - e->switched > hold)) {
                e->owner = (uint8_t)idx[best]; e->switched = now; e->told = 0; e->placed = 0;
                g_owners_dirty = 1;
            }
        }
    }
    if (g_owners_dirty || g_frame % 60 == 0) { send_owners(); g_owners_dirty = 0; }
}

/* ---- owned elsewhere: told what it is */
static void apply(Ctx *c) {
    for (int i = 0; i < g_nen; i++) {
        Enemy *e = &g_en[i];
        if (!remote(e)) continue;
        uint64_t a = e->actor, vt = *(uint64_t *)(uintptr_t)a;
        int alive = (int)(gcall(c, F.is_alive, a, 0, 0, 0) & 1), want = e->st.flags & EF_ALIVE;
        if (alive && !want) gcall(c, *(uint64_t *)(uintptr_t)(vt + 40), a, 0, 0, 0);          /* kill */
        else if (!alive && want) {
            DWORD now = GetTickCount();
            uint32_t mine = now - g_made_at, theirs = g_age_of[e->owner] + (now - g_age_at[e->owner]);
            int later = g_age_at[e->owner] && now - g_age_at[e->owner] < 5000 && theirs + 2000 < mine;
            if (e->defeated && !(e->st.flags & EF_BACK) && later) {   /* dead stays dead: alive only in a stage made after it fell */
                if (getenv("SMO_ENEMY_DEBUG") && g_frame % 240 == 0) printf("coop: enemy %d stays defeated here (its owner %d made the stage later)\n", i, e->owner);
            } else { gcall(c, *(uint64_t *)(uintptr_t)(vt + 24), a, 0, 0, 0); e->placed = 0; }   /* appear */
        }
        if (F.is_hide && want) {                            /* hidden at its owner (defeated, waiting to come back): here too */
            int hid = (e->st.flags & EF_HIDDEN) != 0;
            if (hid && !e->we_hid) { gcall(c, F.hide, a, 0, 0, 0); gcall(c, F.sens_off, a, 0, 0, 0); e->we_hid = 1;
                if (getenv("SMO_ENEMY_DEBUG")) printf("coop: enemy %d hidden as at its owner %d\n", i, e->owner); }
            else if (!hid && e->we_hid) { gcall(c, F.show, a, 0, 0, 0); gcall(c, F.sens_on, a, 0, 0, 0); e->we_hid = 0;
                if (getenv("SMO_ENEMY_DEBUG")) printf("coop: enemy %d shown again as at its owner %d\n", i, e->owner); }
        } else if (!want) e->we_hid = 0;
        /* not a capture's nerves: its code there needs the capturing player, who is not in this game */
        uint64_t nv = e->st.nerve;
        if (want && !(e->st.flags & EF_HACKED) && nv != e->nerve && nv >= 0x7100000000ULL && nv < 0x7103000000ULL
            && (!e->ever_hacked || nerve_normal(nv))) {      /* not a nerve of a capture (see nerve_seen) */
            uint64_t nk = *(uint64_t *)(uintptr_t)(a + 144);   /* LiveActor: its NerveKeeper */
            if (nk) {                                       /* the nerve as the owner's (not run here) */
                *(uint64_t *)(uintptr_t)(nk + 8) = nv;
                *(uint64_t *)(uintptr_t)(nk + 16) = 0;
                *(int32_t *)(uintptr_t)(nk + 24) = 0;
            }
            e->nerve = nv;
        }
    }
}
static void follow(Ctx *c, Enemy *e) {                     /* in its movement: placed and animated as told */
    uint64_t a = e->actor;
    const StateEntry *st = &e->st;
    if (!e->placed) { memcpy(e->pos, st->pos, 12); memcpy(e->quat, st->quat, 16); e->placed = 1; }
    for (int i = 0; i < 3; i++) e->pos[i] += (st->pos[i] - e->pos[i]) * 0.4f;   /* 20 states a second, 60 frames */
    float dot = 0; for (int i = 0; i < 4; i++) dot += e->quat[i] * st->quat[i];
    float s = dot < 0 ? -1.0f : 1.0f, len = 0;
    for (int i = 0; i < 4; i++) { e->quat[i] += (s * st->quat[i] - e->quat[i]) * 0.4f; len += e->quat[i] * e->quat[i]; }
    len = sqrtf(len); if (len > 0) for (int i = 0; i < 4; i++) e->quat[i] /= len; else e->quat[3] = 1;
    gcall(c, F.set_trans, a, (uint64_t)(uintptr_t)e->pos, 0, 0);
    gcall(c, F.set_quat, a, (uint64_t)(uintptr_t)e->quat, 0, 0);
    if (F.vel_zero) gcall(c, F.vel_zero, a, 0, 0, 0);
    if (st->action[0] && strcmp(e->action, st->action)) {
        snprintf(e->action, sizeof e->action, "%s", st->action);
        /* what the last action's code started (a glow, sparks) ends here: the owner's code ends it only there */
        if (F.del_effects && F.effect_keeper && gcall(c, F.effect_keeper, a, 0, 0, 0)) gcall(c, F.del_effects, a + 8, 0, 0, 0);   /* not every actor has effects (a stone) */
        if (gcall(c, F.exist_action, a, (uint64_t)(uintptr_t)e->action, 0, 0) & 1)
            gcall(c, F.start_action, a, (uint64_t)(uintptr_t)e->action, 0, 0);
    } else if (e->action[0] && F.get_frame && F.set_frame) {
        float f = gcall_rf(c, F.get_frame, a), want = st->frame;
        if (fabsf(f - want) > 4.0f) gcall_f(c, F.set_frame, a, &want, 1);
    }
}

/* ---- owned here: told to the others */
static void send_owned(Ctx *c, DWORD now, int hacked) {
    uint8_t buf[sizeof(StateHead) + PER_MSG * sizeof(StateEntry)];
    StateHead *h = (StateHead *)buf;
    StateEntry *out = (StateEntry *)(buf + sizeof *h);
    int n = 0;
    for (int i = 0; i <= g_nen; i++) {
        if (i < g_nen) {
            Enemy *e = &g_en[i];
            if (e->owner != g_me) continue;
            uint64_t a = e->actor;
            int alive = (int)(gcall(c, F.is_alive, a, 0, 0, 0) & 1);
            uint8_t fl = alive ? EF_ALIVE : 0;
            if (alive && e->back) fl |= EF_BACK;
            /* defeated but not dead: most enemies wait hidden, without sensors, until they come back at their place
             * (EnemyStateReset). The copies did not hide (that is the owner's code) and stood there as ghosts. */
            if (alive && F.is_hide && (gcall(c, F.is_hide, a, 0, 0, 0) & 1)) fl |= EF_HIDDEN;
            if (i == hacked) { e->hacked_until = now + 2000; e->ever_hacked = 1; }
            if (now < e->hacked_until) fl |= EF_LOCK | EF_HACKED;
            else if (now - e->claimed < 3000) fl |= EF_LOCK;
            if (!alive && fl == e->sent_flags && now - e->sent_at < 1000) continue;   /* the dead: once a second */
            StateEntry *s = &out[n++];
            memset(s, 0, sizeof *s);
            s->idx = (uint16_t)i; s->flags = fl;
            const float *p = (const float *)(uintptr_t)gcall(c, F.get_trans, a, 0, 0, 0);
            const float *q = (const float *)(uintptr_t)gcall(c, F.get_quat, a, 0, 0, 0);
            if (p) memcpy(s->pos, p, 12);
            if (q) memcpy(s->quat, q, 16); else s->quat[3] = 1;
            const char *an = (const char *)(uintptr_t)gcall(c, F.action_name, a, 0, 0, 0);
            if (an) snprintf(s->action, sizeof s->action, "%s", an);
            if (F.get_frame && an) s->frame = gcall_rf(c, F.get_frame, a);
            uint64_t nk = *(uint64_t *)(uintptr_t)(a + 144);
            if (nk) { uint64_t next = *(uint64_t *)(uintptr_t)(nk + 16); s->nerve = next ? next : *(uint64_t *)(uintptr_t)(nk + 8); }
            nerve_seen(e, s->nerve);
            e->sent_flags = fl; e->sent_at = now;
        }
        if (n && (n == PER_MSG || i == g_nen)) {
            h->hash = g_hash; h->count = (uint8_t)n; memset(h->pad, 0, sizeof h->pad);
            coop_send(0, COOP_MSG_ENEMY_STATE, buf, (uint32_t)(sizeof *h + sizeof(StateEntry) * (size_t)n), 0);
            n = 0;
        }
    }
}

void coop_enemy_tick(Ctx *c) {
    g_frame++;
    if (!g_nen || !coop_active() || !F.is_alive) { g_me = -1; return; }
    DWORD now = GetTickCount();
    CoopPlayer pl[COOP_MAX_PLAYERS];
    int npl = coop_players(pl, COOP_MAX_PLAYERS);
    g_me = index_of(pl, npl, net_self());
    if (g_me < 0) return;
    int idx[COOP_MAX_PLAYERS]; float pos[COOP_MAX_PLAYERS][3]; int n = 0;   /* the players in this stage, me first */
    uint64_t player = coop_player_local(0);
    const float *mp = player ? (const float *)(uintptr_t)gcall(c, F.get_trans, player, 0, 0, 0) : NULL;
    idx[n] = g_me; if (mp) memcpy(pos[n], mp, 12); else memset(pos[n], 0, 12); n++;
    uint64_t ids[COOP_MAX_PLAYERS]; float rp[COOP_MAX_PLAYERS][3];
    int nr = coop_player_near(ids, rp, COOP_MAX_PLAYERS);
    for (int k = 0; k < nr && n < COOP_MAX_PLAYERS; k++) {
        int x = index_of(pl, npl, ids[k]);
        if (x >= 0) { idx[n] = x; memcpy(pos[n], rp[k], 12); n++; }
    }
    int arbiter = g_me;
    for (int k = 0; k < n; k++) if (idx[k] < arbiter) arbiter = idx[k];
    if (arbiter != g_arbiter) { g_arbiter = arbiter; g_owners_dirty = 1; }
    if (getenv("SMO_ENEMY_DEBUG") && g_frame % 240 == 0)
        for (int k = 0; k < n; k++) printf("coop: player %d at %.0f %.0f %.0f%s\n", idx[k], pos[k][0], pos[k][1], pos[k][2], k ? "" : " (me)");
    for (int i = 0; i < g_nen; i++) {                      /* dead stays dead: what this game saw */
        Enemy *e = &g_en[i];
        if (gcall(c, F.is_alive, e->actor, 0, 0, 0) & 1) { if (e->defeated) { e->defeated = 0; e->back = 1; } e->seen_alive = 1; }
        else if (e->seen_alive && !e->defeated) { e->defeated = e->ever_defeated = 1; e->back = 0; }
    }
    {   static DWORD sent;
        if (now - sent >= 1000) {
            Dead m; memset(&m, 0, sizeof m);
            m.hash = g_hash; m.age = now - g_made_at;
            for (int i = 0; i < g_nen; i++) if (g_en[i].defeated) m.bits[i >> 3] |= (uint8_t)(1 << (i & 7));
            coop_send(0, COOP_MSG_ENEMY_DEAD, &m, sizeof m, 0);
            sent = now;
        }
    }
    pull(c, pl, npl, now);
    {   /* TEST AID: SMO_TEST_KILL=<n>: once two players are in the stage for 600 frames, this game kills n enemies it runs
         * (once per stage made): with a stage made again elsewhere (SMO_TEST_DIE_AT), dead stays dead */
        static int together; static uint32_t done_hash;
        const char *t = getenv("SMO_TEST_KILL"), *th = getenv("SMO_TEST_HIDE");   /* SMO_TEST_HIDE=<n>: n more hidden without sensors, as defeated ones wait */
        together = n > 1 ? together + 1 : 0;
        if ((t || th) && together == 600 && done_hash != g_hash) {
            int kills = t ? atoi(t) : 0, left = kills + (th ? atoi(th) : 0); done_hash = g_hash;
            for (int i = 0; i < g_nen && left > 0; i++) {
                int hide = left <= (th ? atoi(th) : 0) && !(left <= 0);
                Enemy *e = &g_en[i];
                if (e->owner != g_me || !(gcall(c, F.is_alive, e->actor, 0, 0, 0) & 1)) continue;
                uint64_t vt = *(uint64_t *)(uintptr_t)e->actor;
                if (hide && F.is_hide) { gcall(c, F.hide, e->actor, 0, 0, 0); gcall(c, F.sens_off, e->actor, 0, 0, 0); }
                else gcall(c, *(uint64_t *)(uintptr_t)(vt + 40), e->actor, 0, 0, 0);
                printf("coop: TEST: enemy %d %s here\n", i, hide ? "hidden" : "killed"); left--;
            }
        }
    }
    int hacked = lookup(coop_player_local(2));             /* a capture: always this game's */
    if (hacked >= 0 && g_en[hacked].owner != g_me) claim(hacked);
    if (hacked >= 0) g_en[hacked].ever_hacked = 1;
    if (arbiter == g_me) arbitrate(c, now, idx, pos, n);
    apply(c);
    /* taken over: the actor was placed by hand (updatePoseTrans) while another game ran it, and its collider still
     * remembers where it stood before. Run here again with that, a heavy one (the Chain Chomp) fell through the floor:
     * its collision is set up again where it is now (al::resetPosition), without speed. */
    for (int i = 0; i < g_nen; i++) {
        Enemy *e = &g_en[i];
        int r = remote(e);
        if (e->was_remote && !r && F.reset_pos && (gcall(c, F.is_alive, e->actor, 0, 0, 0) & 1)) {
            const float *p = (const float *)(uintptr_t)gcall(c, F.get_trans, e->actor, 0, 0, 0);
            float at[3]; if (p) { memcpy(at, p, 12); gcall(c, F.reset_pos, e->actor, (uint64_t)(uintptr_t)at, 0, 0); }
            if (F.vel_zero) gcall(c, F.vel_zero, e->actor, 0, 0, 0);
            if (getenv("SMO_ENEMY_DEBUG")) printf("coop: enemy %d runs here again: position reset\n", i);
            uint64_t nk = *(uint64_t *)(uintptr_t)(e->actor + 144);
            uint64_t cur = nk ? *(uint64_t *)(uintptr_t)(nk + 8) : 0;
            if (nk && e->ever_hacked && cur && e->init_nerve && cur != e->init_nerve && !nerve_normal(cur)) {
                *(uint64_t *)(uintptr_t)(nk + 8) = e->init_nerve;   /* a capture's nerve copied from its owner: from the start */
                *(uint64_t *)(uintptr_t)(nk + 16) = 0;
                *(int32_t *)(uintptr_t)(nk + 24) = 0;
                e->nerve = e->init_nerve;
                printf("coop: enemy %d taken over in a nerve of a capture (%llx): it starts again in its first nerve\n", i, (unsigned long long)cur);
            }
        }
        if (e->was_remote && !r && e->we_hid) {             /* taken over while hidden: its own code shows it again when it comes back */
            if (!(e->st.flags & EF_HIDDEN)) { gcall(c, F.show, e->actor, 0, 0, 0); gcall(c, F.sens_on, e->actor, 0, 0, 0); }
            e->we_hid = 0;
        }
        e->was_remote = r;
    }
    /* an enemy runs off screen too while another player is near it: the game stops actors out of view, and that player
     * would see it stand still in whatever it was doing; a copy is placed only while it moves, so it is never stopped
     * either. Only near another player (40 m): run off screen far from everyone, a Chain Chomp on a platform whose own
     * collision the game had turned off out of view fell through it and stayed under the floor. */
    if (F.no_clip && F.clip && F.is_no_clip)
        for (int i = 0; i < g_nen; i++) {
            Enemy *e = &g_en[i];
            int near_other = 0;
            if (n > 1) {
                const float *p = (const float *)(uintptr_t)gcall(c, F.get_trans, e->actor, 0, 0, 0);
                for (int k = 1; p && k < n && !near_other; k++) {
                    float dx = pos[k][0] - p[0], dy = pos[k][1] - p[1], dz = pos[k][2] - p[2];
                    near_other = dx * dx + dy * dy + dz * dz < 4000.0f * 4000.0f;
                }
            }
            int want = near_other && (e->owner == g_me || remote(e));   /* a copy too: it is placed only while it moves */
            if (want && !e->noclip) {
                e->noclip = 1;
                if (!(gcall(c, F.is_no_clip, e->actor, 0, 0, 0) & 1)) { gcall(c, F.no_clip, e->actor, 0, 0, 0); e->we_clipped_off = 1; }
            } else if (!want && e->noclip) {
                e->noclip = 0;
                if (e->we_clipped_off) { g_restoring = 1; gcall(c, F.clip, e->actor, 0, 0, 0); g_restoring = 0; }
                e->we_clipped_off = 0;
            }
        }
    /* a Chain Chomp run here that went far below where the stage put it and stays there (it is on a chain: only a fall
     * through the floor takes it there) is put back home, in its first nerve, as if the stage had just made it */
    {   static int sink_at = -1, sink_idx, sink_done;     /* TEST AID: SMO_TEST_CHOMP_SINK=<frame>:<index> puts that Chain Chomp 30 m under the floor */
        if (sink_at < 0) { const char *t = getenv("SMO_TEST_CHOMP_SINK"); sink_at = 0; if (t && strchr(t, ':')) { sink_at = atoi(t); sink_idx = atoi(strchr(t, ':') + 1); } }
        if (sink_at > 0 && !sink_done && g_frame >= sink_at && sink_idx < g_nen && g_en[sink_idx].owner == g_me && F.reset_pos) {
            const float *p = (const float *)(uintptr_t)gcall(c, F.get_trans, g_en[sink_idx].actor, 0, 0, 0);
            if (p) { float at[3] = {p[0], p[1] - 3000.0f, p[2]}; gcall(c, F.reset_pos, g_en[sink_idx].actor, (uint64_t)(uintptr_t)at, 0, 0); sink_done = 1; printf("coop: TEST: Chain Chomp %d put 30 m down\n", sink_idx); }
        }
    }
    if (F.reset_pos)
        for (int i = 0; i < g_nen; i++) {
            Enemy *e = &g_en[i];
            if (!e->heavy || remote(e) || i == hacked || now < e->hacked_until || !(gcall(c, F.is_alive, e->actor, 0, 0, 0) & 1)) { e->sunk_since = 0; continue; }
            const float *p = (const float *)(uintptr_t)gcall(c, F.get_trans, e->actor, 0, 0, 0);
            if (!p || p[1] > e->home[1] - 1500.0f) { e->sunk_since = 0; continue; }
            if (!e->sunk_since) { e->sunk_since = now; continue; }
            if (now - e->sunk_since < 1500) continue;
            float at[3]; memcpy(at, e->home, 12);
            printf("coop: Chain Chomp %d fell through the floor (%.0f below home): put back home\n", i, e->home[1] - p[1]);
            gcall(c, F.reset_pos, e->actor, (uint64_t)(uintptr_t)at, 0, 0);
            if (F.vel_zero) gcall(c, F.vel_zero, e->actor, 0, 0, 0);
            uint64_t nk = *(uint64_t *)(uintptr_t)(e->actor + 144);
            if (nk && e->init_nerve) { *(uint64_t *)(uintptr_t)(nk + 8) = e->init_nerve; *(uint64_t *)(uintptr_t)(nk + 16) = 0; *(int32_t *)(uintptr_t)(nk + 24) = 0; }
            e->sunk_since = 0;
        }
    if (n > 1 && g_frame % 3 == 0) send_owned(c, now, hacked);
    if (getenv("SMO_ENEMY_DEBUG") && g_frame % 60 == 0)        /* the Chain Chomps' height here and as told (sinking) */
        for (int i = 0; i < g_nen; i++) {
            Enemy *e = &g_en[i];
            if (!e->heavy) continue;
            const float *p = (const float *)(uintptr_t)gcall(c, F.get_trans, e->actor, 0, 0, 0);
            printf("coop: chomp %d owner %d%s alive %d at %.0f %.0f %.0f%s", i, e->owner, remote(e) ? " (copy)" : "", (int)(gcall(c, F.is_alive, e->actor, 0, 0, 0) & 1),
                   p ? p[0] : 0, p ? p[1] : 0, p ? p[2] : 0, remote(e) ? "" : "\n");
            if (remote(e)) printf(", told %.0f %.0f %.0f\n", e->st.pos[0], e->st.pos[1], e->st.pos[2]);
        }
    if (getenv("SMO_ENEMY_DEBUG") && g_frame % 120 == 0) {
        int mine = 0, other = 0, free_ = 0, alive = 0, def = 0;
        for (int i = 0; i < g_nen; i++) { if (g_en[i].owner == g_me) mine++; else if (g_en[i].owner == NOBODY) free_++; else other++;
            alive += (int)(gcall(c, F.is_alive, g_en[i].actor, 0, 0, 0) & 1); def += g_en[i].defeated; }
        printf("coop: enemies: %d mine, %d others', %d free; %d alive, %d defeated; %d players here, arbiter %d\n", mine, other, free_, alive, def, n, arbiter);
    }
}

/* ---- hooks */
static void movement_hook(Ctx *c, void (*original)(Ctx *c)) {      /* al::LiveActor::movement() */
    uint64_t a = c->x[0];
    int i = g_nen ? lookup(a) : -1;
    if (i < 0 || !remote(&g_en[i])) { original(c); return; }
    Enemy *e = &g_en[i];
    uint64_t keep_n = g_skip_nerve, keep_a = g_skip_attack;
    g_skip_nerve = a;
    g_skip_attack = (e->st.flags & EF_HACKED) ? a : 0;     /* a capture hits no one: as in its owner's game */
    original(c);
    g_skip_nerve = keep_n; g_skip_attack = keep_a;
    follow(c, e);
}
static void nerve_hook(Ctx *c, void (*original)(Ctx *c)) {         /* al::NerveKeeper::update() */
    if (g_skip_nerve && c->x[0] == *(uint64_t *)(uintptr_t)(g_skip_nerve + 144)) return;
    original(c);
}
static void attack_hook(Ctx *c, void (*original)(Ctx *c)) {        /* al::HitSensorKeeper::attackSensor() */
    if (g_skip_attack && c->x[0] == *(uint64_t *)(uintptr_t)(g_skip_attack + 152)) return;
    original(c);
}
static void message_hook(Ctx *c, void (*original)(Ctx *c)) {       /* sendMsgSensorToSensor(msg, sender, receiver) */
    uint64_t sender = c->x[1], receiver = c->x[2];
    int i = g_nen && g_me >= 0 ? lookup(receiver ? *(uint64_t *)(uintptr_t)(receiver + 64) : 0) : -1;   /* HitSensor: its actor */
    if (i < 0 || g_en[i].owner == g_me || g_en[i].owner == NOBODY) { original(c); return; }
    {   /* captured by another player: this game's Mario, Cappy or capture do not reach it (a throw would capture it a
         * second time, a stomp would take it away from its player); it hits no one either (attack_hook) */
        uint64_t from = sender ? *(uint64_t *)(uintptr_t)(sender + 64) : 0;
        int mine = from && (from == coop_player_local(0) || from == coop_player_local(1) || from == coop_player_local(2));
        if (mine && remote(&g_en[i]) && (g_en[i].st.flags & EF_HACKED)) { c->x[0] = 0; return; }
    }
    uint64_t nk = remote(&g_en[i]) ? *(uint64_t *)(uintptr_t)(g_en[i].actor + 144) : 0;
    if (nk) *(uint64_t *)(uintptr_t)(nk + 16) = 0;         /* not run here: no change of nerve pending */
    original(c);
    if (!nk) return;
    /* taken over only when the hit changes what it does (a stomp, a capture): a push or a touch does not */
    uint64_t from = sender ? *(uint64_t *)(uintptr_t)(sender + 64) : 0;
    int mine = from && (from == coop_player_local(0) || from == coop_player_local(1) || from == coop_player_local(2));
    if ((c->x[0] & 1) && mine && *(uint64_t *)(uintptr_t)(nk + 16)) claim(i);   /* this game's Mario, Cappy or capture */
    else *(uint64_t *)(uintptr_t)(nk + 16) = 0;            /* its owner decides what it does */
}

/* al::validateClipping(LiveActor*): an enemy's own code turns clipping on when no player of its game is near (the
 * Chain Chomp does); while it is owned here and others are near it stays off, or it stands still on their screens */
static void clip_hook(Ctx *c, void (*original)(Ctx *c)) {
    int i = g_nen && !g_restoring ? lookup(c->x[0]) : -1;
    if (i >= 0 && g_en[i].noclip) { g_en[i].we_clipped_off = 1; return; }
    original(c);
}

/* StageScene::init(SceneInitInfo&): a stage begins; the list starts empty */
static void scene_init_hook(Ctx *c, void (*original)(Ctx *c)) {
    g_live = 0; g_nbuild = 0; g_build_hash = 2166136261u;
    g_coop_scene = c->x[0];
    coop_world_scene_begin();
    coop_player_stage_gone();
    coop_prop_scene_begin();
    original(c);
}
/* al::HitSensorKeeper::addSensor(actor, name, type, radius, max, offset, mtx, follow): an actor with an enemy sensor
 * (al::HitSensorType Enemy 8, EnemyBody 9, EnemyAttack 10) is an enemy, whether it can be captured or not */
static void sensor_hook(Ctx *c, void (*original)(Ctx *c)) {
    uint64_t actor = c->x[1];
    uint32_t type = (uint32_t)c->x[3];
    original(c);
    if (type >= 8 && type <= 10 && !coop_player_making()) coop_enemy_register(c, actor);
}

/* ---- the network thread */
void coop_enemy_message(uint64_t from, int type, const uint8_t *d, uint32_t size) {
    if (from == net_self()) return;
    EnterCriticalSection(&g_lock);
    if (type == COOP_MSG_ENEMY_STATE && size >= sizeof(StateHead)) {
        StateHead h; memcpy(&h, d, sizeof h);
        uint32_t n = (size - (uint32_t)sizeof h) / (uint32_t)sizeof(StateEntry);
        if (h.count < n) n = h.count;
        if (h.hash == g_net_hash)
            for (uint32_t k = 0; k < n; k++) {
                StateEntry s; memcpy(&s, d + sizeof h + k * sizeof s, sizeof s);
                s.action[sizeof s.action - 1] = 0;
                if (s.idx < MAX_EN) { g_in[s.idx].st = s; g_in[s.idx].from = from; g_in[s.idx].fresh = 1; }
            }
    } else if (type == COOP_MSG_ENEMY_OWNERS && size >= 8) {
        Owners o; memset(&o, 0, sizeof o);
        memcpy(&o, d, size < sizeof o ? size : sizeof o);
        if (o.hash == g_net_hash) {
            if (o.n > size - 8) o.n = (uint16_t)(size - 8);
            if (o.n > MAX_EN) o.n = MAX_EN;
            g_in_owners = o; g_in_owners_fresh = 1;
        }
    } else if (type == COOP_MSG_ENEMY_DEAD && size >= sizeof(Dead)) {
        Dead m; memcpy(&m, d, sizeof m);
        if (m.hash == g_net_hash) {
            int k = -1;
            for (int j = 0; j < COOP_MAX_PLAYERS && k < 0; j++) if (g_in_dead[j].from == from) k = j;
            for (int j = 0; j < COOP_MAX_PLAYERS && k < 0; j++) if (!g_in_dead[j].from) k = j;
            if (k >= 0) { g_in_dead[k].from = from; g_in_dead[k].age = m.age; memcpy(g_in_dead[k].bits, m.bits, sizeof m.bits); g_in_dead[k].fresh = 1; }
        }
    } else if (type == COOP_MSG_ENEMY_CLAIM && size >= sizeof(Claim)) {
        Claim m; memcpy(&m, d, sizeof m);
        if (m.hash == g_net_hash && g_nin_claim < 32) { g_in_claim[g_nin_claim].idx = m.idx; g_in_claim[g_nin_claim].from = from; g_nin_claim++; }
    }
    LeaveCriticalSection(&g_lock);
}

void coop_enemy_install(void) {
    InitializeCriticalSection(&g_lock);
    F.get_trans = modapi_symbol("_ZN2al8getTransEPKNS_9LiveActorE");
    F.get_quat = modapi_symbol("_ZN2al7getQuatEPKNS_9LiveActorE");
    F.set_trans = modapi_symbol("_ZN2al15updatePoseTransEPNS_9LiveActorERKN4sead7Vector3IfEE");
    F.set_quat = modapi_symbol("_ZN2al14updatePoseQuatEPNS_9LiveActorERKN4sead4QuatIfEE");
    F.start_action = modapi_symbol("_ZN2al11startActionEPNS_9LiveActorEPKc");
    F.exist_action = modapi_symbol("_ZN2al13isExistActionEPKNS_9LiveActorEPKc");
    F.action_name = modapi_symbol("_ZN2al13getActionNameEPKNS_9LiveActorE");
    F.is_alive = modapi_symbol("_ZN2al7isAliveEPKNS_9LiveActorE");
    F.get_frame = modapi_symbol("_ZN2al14getActionFrameEPKNS_9LiveActorE");
    F.set_frame = modapi_symbol("_ZN2al14setActionFrameEPNS_9LiveActorEf");
    F.model_name = modapi_symbol("_ZN2al12getModelNameEPKNS_9LiveActorE");
    F.has_model = modapi_symbol("_ZN2al12isExistModelEPKNS_9LiveActorE");
    F.vel_zero = modapi_symbol("_ZN2al15setVelocityZeroEPNS_9LiveActorE");
    F.reset_pos = modapi_symbol("_ZN2al13resetPositionEPNS_9LiveActorERKN4sead7Vector3IfEE");
    F.is_hide = modapi_symbol("_ZN2al11isHideModelEPKNS_9LiveActorE");
    F.hide = modapi_symbol("_ZN2al9hideModelEPNS_9LiveActorE");
    F.show = modapi_symbol("_ZN2al9showModelEPNS_9LiveActorE");
    F.sens_on = modapi_symbol("_ZN2al18validateHitSensorsEPNS_9LiveActorE");
    F.sens_off = modapi_symbol("_ZN2al20invalidateHitSensorsEPNS_9LiveActorE");
    if (!F.is_hide || !F.hide || !F.show || !F.sens_on || !F.sens_off) F.is_hide = 0;   /* then hidden enemies are not told */
    F.del_effects = modapi_symbol("_ZN2al15deleteEffectAllEPNS_16IUseEffectKeeperE");
    F.effect_keeper = modapi_symbol("_ZNK2al9LiveActor15getEffectKeeperEv");
    F.no_clip = modapi_symbol("_ZN2al18invalidateClippingEPNS_9LiveActorE");
    F.clip = modapi_symbol("_ZN2al16validateClippingEPNS_9LiveActorE");
    F.is_no_clip = modapi_symbol("_ZN2al17isInvalidClippingEPKNS_9LiveActorE");
    if (!F.get_trans || !F.get_quat || !F.set_trans || !F.set_quat || !F.start_action || !F.exist_action
        || !F.action_name || !F.is_alive) {
        printf("coop: the game's functions for the enemies were not all found: each game runs its own\n");
        F.is_alive = 0;
        return;
    }
    modapi_hook_name("_ZN2al9LiveActor8movementEv", movement_hook);
    modapi_hook_name("_ZN2al11NerveKeeper6updateEv", nerve_hook);
    modapi_hook_name("_ZN2al15HitSensorKeeper12attackSensorEv", attack_hook);
    modapi_hook_name("_ZN2al16validateClippingEPNS_9LiveActorE", clip_hook);
    modapi_hook_name("_ZN10StageScene4initERKN2al13SceneInitInfoE", scene_init_hook);
    modapi_hook_name("_ZN2al15HitSensorKeeper9addSensorEPNS_9LiveActorEPKcjftPKN4sead7Vector3IfEEPKNS5_8Matrix34IfEERS8_", sensor_hook);
    modapi_hook_name("_ZN21alActorSensorFunction21sendMsgSensorToSensorERKN2al9SensorMsgEPNS0_9HitSensorES5_", message_hook);
}
