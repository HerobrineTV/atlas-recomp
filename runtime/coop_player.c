/* coop_player.c - PC port: multiplayer stage 3, the other players in your world (docs/MULTIPLAYER.md).
 *
 * Each game sends its Mario about 30 times a second: the stage, position, rotation, what its PlayerAnimator is told and
 * has, the thrown Cappy, the capture and the costume. The others show it as a puppet: a Mario model made the way the game
 * makes the player's own (PlayerFunction::initMarioModelActor) with its own PlayerModelHolder and PlayerAnimator, a cap
 * model for Cappy in flight and a model of each enemy that can be captured in the stage.
 *
 * The game's thread: PlayerActorHakoniwa::initPlayer (a stage is being made: the puppets are made with it, from the same
 * ActorInitInfo, in the stage's heap; they go with the stage), al::Scene::endInit (the capture models, before the
 * stage's update lists are built), PlayerActorHakoniwa::movement (every frame: the state sent, the puppets moved), the
 * PlayerAnimator calls of the player. The network thread only writes the received states into a table
 * (coop_set_handler); g_lock guards it.
 *
 * The enemies everyone shares: coop_enemy.c (the list of the stage comes from the hooks here).
 *
 * Test aids: SMO_PUPPET_TEST, SMO_PUPPET_COSTUME, SMO_PUPPET_DEBUG, SMO_TEST_GOOMBA (docs/MULTIPLAYER.md). */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include <windows.h>
#include "runtime.h"
#include "coop.h"
#include "coop_guest.h"
#include "smo_lang.h"

#define MAX_PUPPETS (COOP_MAX_PLAYERS - 1)
#define PUPPETS_SOLO 3                                      /* puppets of a stage played without a session (4 players) */
#define DELAY_FRAMES 30                                     /* the test puppet: half a second behind */

#pragma pack(push, 1)
typedef struct {                                            /* COOP_MSG_PLAYER_STATE, little endian */
    uint32_t seq;
    float    pos[3], quat[4];
    float    anim_frame;
    uint8_t  flags;                                         /* ST_* */
    uint8_t  anim_count;                                    /* startAnim calls (the same animation started again) */
    uint8_t  cap_force;                                     /* PlayerAnimator::forceCapOn/Off: count << 1 | off */
    uint8_t  made;                                          /* prop hunt: a counter of the stages made, how many objects */
    uint8_t  kinds, room;                                   /*   there are in this one and for how many other players */
    char     prop[40];                                      /*   the object this player is ("" = none) */
    char     stage[40];
    char     anim[40];                                      /* PlayerAnimator: the animation, */
    char     sub[32], upper[32];                            /*   the sub and upper body animations ("" = none), */
    float    weights[6], rate;                              /*   the blend of the running animations and the speed */
    float    cap_pos[3], cap_quat[4];                       /* Cappy when thrown (ST_CAP), or on the capture and
                                                             * relative to its joint (ST_CAP_WORN), */
    float    cap_scale[3];                                  /*   with its size there */
    char     cap_anim[32];
    char     hack[32];                                      /* the captured enemy's model ("" = none, ST_HACK) */
    float    hack_pos[3], hack_quat[4];
    char     hack_anim[32];
    int16_t  hack_index;                                    /* its number among the shared enemies (ST_HACK_SHARED) */
    int16_t  hack_joint;                                    /* the joint of it that carries the cap (ST_CAP_WORN), -1 = none */
    char     body[24], cap[24];                             /* the costume */
} PlayerState;
#pragma pack(pop)
enum { ST_IN_STAGE = 1, ST_HACK = 2, ST_CAP = 4, ST_HACK_SHARED = 8 /* the captured enemy is a shared one: shown as such */,
       ST_WATCH = 16 /* watches the others: shown to nobody */, ST_CAP_WORN = 32 /* the cap sits on the capture */ };

static struct {                                             /* the game's functions */
    uint64_t new_, actor_ctor, init_model, alive, get_trans, get_quat, set_trans, set_quat, start_action, exist_action,
             set_frame, show, hide, no_clip, hide_hair, stage_name, hack_name, body_name, cap_name, view, proj,
             holder_ctor, reg_model, format, change_model, dither, anim_ctor, a_start, a_sub, a_end_sub, a_upper,
             a_clear_upper, a_blend, a_rate, a_frame, a_model, a_get_frame, a_set_frame, pose_tqsv, cap_model, set_scale, get_scale, lock_mtx, joint_mtx, joint_num, actor_movement, actor_calc_anim, cap_name_fn, a_get_rate, a_get_weight, get_sub, a_cap_on, a_cap_off, model_name, init_archive, no_sensors, del_effects, effect_keeper, is_alive, is_hidden, action_name, bbox;
} G;
/* the game's data used the way PlayerActorHakoniwa::initPlayer uses it (1.0.0) */
#define SAFESTRING_VT_SLOT 0x7101e4ebb8ULL                  /* holds sead::SafeString's vtable (+16) */
#define BUFSTRING_VT_SLOT  0x7101e4f340ULL                  /* holds sead::BufferedSafeString's vtable (+16) */
#define HEAD_NAME          0x7101824ad8ULL                  /* the head's sub actor name (DemoPlayer::hairControl) */
#define MODEL_LABEL        0x7101825b53ULL                  /* the label of the 3D Mario in PlayerModelHolder */
#define FORMAT_S           0x710181e93dULL                  /* "%s" */
#define DITHER_FLOAT       0x710187fce8ULL                  /* createPlayerDitherAnimator's argument */

/* ---- received states (network thread writes, game thread reads) */
typedef struct { uint64_t id; PlayerState st; DWORD heard; int fresh; } Remote;
static CRITICAL_SECTION g_lock;
static volatile LONG g_lock_ready;                          /* g_lock made (coop_player_install) */
static Remote g_remote[MAX_PUPPETS];

/* ---- the puppets of the current stage (game thread only) */
typedef struct {
    uint64_t actor;                                         /* the al::LiveActor, 0 = none */
    uint64_t animator;                                      /* its PlayerAnimator, as the player's Mario has one */
    uint64_t cap;                                           /* its thrown Cappy (a cap model), 0 = none */
    char cap_anim[32];
    int cap_shown, cap_worn;                                /* worn: on the capture for so many frames, in the size it has there */
    float cap_spin;
    char body[24], cap_type[24];                            /* the costume it was made in (made with the stage) */
    uint64_t capture[16];                                   /* a model of each enemy that can be captured here (g_kinds) */
    int capture_shown;                                      /* index + 1 of the one shown, 0 = none */
    char capture_anim[32];
    int costume_told;
    uint64_t who;                                           /* the player shown, 0 = nobody (hidden) */
    char anim[40], sub[32], upper[32];
    float weights[6], rate;
    uint8_t anim_count, cap_force;
    float pos[3], quat[4];
    int shown, placed;
    float tag_pos[3];                                       /* where the name tag sits: above Mario, or above the capture */
    float tag_lift;
} Puppet;
static Puppet g_pup[MAX_PUPPETS];
/* the models of the enemies that can be captured in the stage being made (PlayerHackStartShaderCtrl, made by each) */
#define MAX_KINDS 16
static char g_kinds[MAX_KINDS][32];
static int g_nkinds, g_kinds_used;
static float g_kind_top[MAX_KINDS];                         /* the top of each capture model above its origin (0 = not measured yet) */
static int g_npup;
static void place_tags(Ctx *c);
static int g_no_tags;                                       /* SMO_NAME_TAGS=0: none */
static uint64_t g_player;                                   /* PlayerActorHakoniwa of the current stage */
static char g_anim[40], g_sub[32], g_upper[32];             /* the player's PlayerAnimator, as last told */
static float g_weights[6] = {1, 0, 0, 0, 0, 0}, g_rate = 1;
static uint8_t g_anim_count, g_cap_force;
static uint64_t g_animator;                                 /* the player's PlayerAnimator */
static int g_replay;                                        /* the puppets' animators are being told: not the player's */
static uint32_t g_seq;
static int g_test;
static int g_making;                                        /* the puppets' models are being made: no enemies of the stage */
static uint64_t g_hacked;                                   /* the actor the player has captured, 0 = none */
static char g_stage[40];                                    /* the stage the player is in */
static PlayerState g_mine; static DWORD g_mine_at, g_moved_at;   /* under g_lock: the own state as last sent; when the player last moved */
static volatile LONG g_here;                                /* the player is in a stage (not loading, not on the title screen) */

static uint64_t safe_string(const char *text) {           /* a sead::SafeString for the call being made */
    static struct { uint64_t vt; const char *s; } ring[8];
    static int next;
    int i = next++ & 7;
    ring[i].vt = *(uint64_t *)(uintptr_t)SAFESTRING_VT_SLOT + 16;
    ring[i].s = text;
    return (uint64_t)(uintptr_t)&ring[i];
}
static void copy_str(char *dst, size_t cap, uint64_t guest_str) {
    const char *s = (const char *)(uintptr_t)guest_str;
    snprintf(dst, cap, "%s", s ? s : "");
}

uint64_t coop_player_local(int what) {                      /* coop_enemy.c: the player, its HackCap, its capture */
    if (!g_player) return 0;
    if (what == 0) return g_player;
    if (what == 1) return *(uint64_t *)(uintptr_t)(g_player + 328);
    return g_hacked;
}
int coop_player_near(uint64_t *ids, float (*pos)[3], int max) {   /* coop_enemy.c: the others in this stage */
    Remote r[MAX_PUPPETS];
    EnterCriticalSection(&g_lock); memcpy(r, g_remote, sizeof r); LeaveCriticalSection(&g_lock);
    DWORD now = GetTickCount();
    int n = 0;
    for (int k = 0; k < MAX_PUPPETS && n < max; k++) {
        if (!r[k].id || now - r[k].heard > 3000 || !(r[k].st.flags & ST_IN_STAGE) || strcmp(r[k].st.stage, g_stage)) continue;
        ids[n] = r[k].id; memcpy(pos[n], r[k].st.pos, 12); n++;
    }
    return n;
}

void coop_player_stage_gone(void) { InterlockedExchange(&g_here, 0); }   /* coop_enemy.c, StageScene::init: a new stage loads */
int coop_player_where(uint64_t id, CoopWhere *o) {          /* coop_mode.c, any thread */
    PlayerState st; DWORD at = 0; int ok = 0;
    memset(o, 0, sizeof *o);
    EnterCriticalSection(&g_lock);
    if (id == net_self()) { if (g_mine_at) { st = g_mine; at = g_mine_at; ok = 1; } }
    else for (int k = 0; k < MAX_PUPPETS; k++) if (g_remote[k].id == id) { st = g_remote[k].st; at = g_remote[k].heard; ok = 1; }
    LeaveCriticalSection(&g_lock);
    if (!ok || !(st.flags & ST_IN_STAGE)) return 0;
    memcpy(o->stage, st.stage, sizeof o->stage); o->stage[sizeof o->stage - 1] = 0;
    o->captured = (st.flags & ST_HACK) != 0;
    memcpy(o->pos, o->captured ? st.hack_pos : st.pos, 12);
    o->age = GetTickCount() - at;
    memcpy(o->prop, st.prop, sizeof o->prop); o->prop[sizeof o->prop - 1] = 0;
    o->kinds = st.kinds; o->room = st.room; o->made = st.made;
    return 1;
}
int coop_player_playing(uint32_t ms) { return g_here && GetTickCount() - g_moved_at < ms; }
/* the game's player does not move while a menu, the map or a talk holds it, and nothing is sent: without this the others
 * would see it vanish after 3 s. What was sent last goes out again four times a second. */
void coop_player_idle(void) {
    int online_title_screen(void);                          /* smo_online.c */
    static DWORD last;
    DWORD now = GetTickCount();
    if (!g_lock_ready || !g_here || now - last < 250 || now - g_moved_at < 300 || !coop_active()) return;
    last = now;
    if (online_title_screen()) { InterlockedExchange(&g_here, 0); return; }
    PlayerState st;
    EnterCriticalSection(&g_lock);
    g_mine.seq = ++g_seq; g_mine_at = now; st = g_mine;
    LeaveCriticalSection(&g_lock);
    coop_send(0, COOP_MSG_PLAYER_STATE, &st, sizeof st, 0);
}

/* ---- making the puppets: right after the game made the player of a new stage */
static char g_body[24] = "Mario", g_cap[24] = "Mario";
static void make_puppets(Ctx *c, uint64_t info, int count) {
    g_npup = 0;
    memset(g_pup, 0, sizeof g_pup);
    Remote known[MAX_PUPPETS];                              /* the players heard so far: each puppet in their costume */
    EnterCriticalSection(&g_lock); memcpy(known, g_remote, sizeof known); LeaveCriticalSection(&g_lock);
    for (int i = 0; i < count && i < MAX_PUPPETS; i++) {
        static char names[MAX_PUPPETS][16];
        Puppet *p = &g_pup[i];
        const char *body = "Mario", *capn = "Mario";        /* someone not heard yet: Mario's own clothes */
        static char tb[24], tc[24];                         /* SMO_PUPPET_COSTUME=<body>,<cap>: the test puppet in other clothes */
        const char *tcos = getenv("SMO_PUPPET_COSTUME");
        if (g_test && tcos && sscanf(tcos, "%23[^,],%23s", tb, tc) == 2) { body = tb; capn = tc; }
        else if (g_test) { body = g_body; capn = g_cap; }
        else if (known[i].id && known[i].st.body[0] && known[i].st.cap[0]) {
            p->who = known[i].id; body = known[i].st.body; capn = known[i].st.cap;
        }
        snprintf(p->body, sizeof p->body, "%s", body);
        snprintf(p->cap_type, sizeof p->cap_type, "%s", capn);
        snprintf(names[i], sizeof names[i], "CoopPuppet%d", i);
        uint64_t a = gcall(c, G.new_, 0x108, 0, 0, 0);
        if (!a) break;
        gcall(c, G.actor_ctor, a, (uint64_t)(uintptr_t)names[i], 0, 0);
        gcall6(c, G.init_model, a, info, (uint64_t)(uintptr_t)p->body, (uint64_t)(uintptr_t)p->cap_type, 0, 0);
        /* the hair: left as the model makes it; the PlayerAnimator below sets it for the cap as the player's (hiding it
         * with PlayerFunction::hideHairVisibility takes it away under the cap too) */
        gcall(c, G.no_clip, a, 0, 0, 0);
        /* a PlayerModelHolder with this model and a PlayerAnimator on it, the way Yoshi's Mario is made (Yoshi::init) */
        uint64_t holder = G.anim_ctor ? gcall(c, G.new_, 0xb0, 0, 0, 0) : 0, an = 0;
        if (holder) {
            gcall(c, G.holder_ctor, holder, 1, 0, 0);
            gcall(c, G.reg_model, holder, a, MODEL_LABEL, 0);
            gcall(c, G.format, holder + 24, FORMAT_S, (uint64_t)(uintptr_t)p->body, 0);
            gcall(c, G.change_model, holder, MODEL_LABEL, 0, 0);
            float df = *(const float *)(uintptr_t)DITHER_FLOAT;
            uint64_t dither = gcall_f(c, G.dither, a, &df, 1);
            an = gcall(c, G.new_, 0x1a8, 0, 0, 0);
            if (an) {
                g_replay = 1;
                gcall(c, G.anim_ctor, an, holder, dither, 0);
                if (G.a_cap_on) gcall(c, G.a_cap_on, an, 0, 0, 0);   /* the head with the cap on (the hair under it) */
                g_replay = 0;
            }
        }
        gcall(c, G.alive, a, 0, 0, 0);
        gcall(c, G.hide, a, 0, 0, 0);
        g_pup[i].actor = a;
        g_pup[i].animator = an;
        if (G.cap_model) {                                  /* Cappy in flight: the cap model the game gives HackCap */
            static char cap_names[MAX_PUPPETS][16];
            snprintf(cap_names[i], sizeof cap_names[i], "CoopCap%d", i);
            uint64_t k = gcall(c, G.new_, 0x108, 0, 0, 0);
            if (k) {
                gcall(c, G.actor_ctor, k, (uint64_t)(uintptr_t)cap_names[i], 0, 0);
                /* the cap's archive, named as HackCap::init names it (PlayerFunction::createCapModelName) */
                static char cap_model[64];
                struct { uint64_t vt; char *top; int32_t size; } buf = { *(uint64_t *)(uintptr_t)BUFSTRING_VT_SLOT + 16, cap_model, sizeof cap_model };
                cap_model[0] = 0;
                if (G.cap_name_fn) gcall(c, G.cap_name_fn, (uint64_t)(uintptr_t)&buf, (uint64_t)(uintptr_t)p->cap_type, 0, 0);
                if (!cap_model[0]) snprintf(cap_model, sizeof cap_model, "%sCap", p->cap_type);
                printf("coop: puppet %d: %s with cap %s (%s)\n", i, p->body, p->cap_type, cap_model);
                gcall(c, G.cap_model, k, info, (uint64_t)(uintptr_t)cap_model, 0);
                gcall(c, G.no_clip, k, 0, 0, 0);
                gcall(c, G.alive, k, 0, 0, 0);
                gcall(c, G.hide, k, 0, 0, 0);
                g_pup[i].cap = k;
            }
        }
        g_pup[i].rate = 1;
        g_npup++;
    }
    printf("coop: %d puppet(s) made for this stage\n", g_npup);
}

/* SMO_TEST_GOOMBA=1 (a test aid for captures): a Goomba made with the stage (actors can only be made then) but kept away;
 * F6 (or SMO_TEST_GOOMBA_AT=<frames after the stage began>) puts it 3 m in front of Mario and lets it appear */
static uint64_t g_goomba;
static int g_stage_frames;
static void spawn_test_goomba(Ctx *c, uint64_t info) {
    uint64_t make = modapi_symbol("_ZN2al19createActorFunctionI10KuriboHackEEPNS_9LiveActorEPKc");
    uint64_t init = modapi_symbol("_ZN10KuriboHack4initERKN2al13ActorInitInfoE");
    uint64_t after = modapi_symbol("_ZN10KuriboHack18initAfterPlacementEv");
    uint64_t dead = modapi_symbol("_ZN10KuriboHack13makeActorDeadEv");
    g_goomba = 0;
    if (!make || !init || !dead || !g_player) return;
    static const char name[] = "CoopTestKuribo";
    uint64_t k = gcall(c, make, (uint64_t)(uintptr_t)name, 0, 0, 0);
    if (!k) return;
    gcall(c, init, k, info, 0, 0);
    if (after) gcall(c, after, k, 0, 0, 0);
    gcall(c, dead, k, 0, 0, 0);
    g_goomba = k;
    printf("coop: test Goomba made (F6 lets it appear in front of Mario)\n");
}
static void test_goomba_appear(Ctx *c) {
    uint64_t appear = modapi_symbol("_ZN10KuriboHack6appearEv");
    const float *pp = (const float *)(uintptr_t)gcall(c, G.get_trans, g_player, 0, 0, 0);
    const float *q = (const float *)(uintptr_t)gcall(c, G.get_quat, g_player, 0, 0, 0);
    if (!appear || !pp || !q) return;
    float x = q[0], y = q[1], z = q[2], w = q[3];           /* Mario's +z turned by his rotation: where he looks */
    float fx = 2 * (x * z + w * y), fz = 1 - 2 * (x * x + y * y);
    float at[3] = { pp[0] + fx * 300, pp[1] + 30, pp[2] + fz * 300 };
    gcall(c, G.set_trans, g_goomba, (uint64_t)(uintptr_t)at, 0, 0);
    gcall(c, appear, g_goomba, 0, 0, 0);
    coop_enemy_take(g_goomba);                              /* shared: this game runs it */
    printf("coop: test Goomba appears at %.0f %.0f %.0f\n", at[0], at[1], at[2]);
}

int coop_player_making(void) { return g_making; }          /* coop_enemy.c: our own actors are being made */
static void hack_shader_hook(Ctx *c, void (*original)(Ctx *c)) {   /* PlayerHackStartShaderCtrl(LiveActor*, param*) */
    uint64_t actor = c->x[1];
    original(c);
    if (actor && !g_making) coop_enemy_register(c, actor);
    if (!actor || !G.model_name || g_nkinds >= MAX_KINDS) return;
    const char *m = (const char *)(uintptr_t)gcall(c, G.model_name, actor, 0, 0, 0);
    if (!m || !m[0]) return;
    for (int k = 0; k < g_nkinds; k++) if (!strcmp(g_kinds[k], m)) return;
    snprintf(g_kinds[g_nkinds++], sizeof g_kinds[0], "%s", m);
}
/* al::initActorSRT: some actors make their pose in their own init, not from their archive (one in the Mushroom Kingdom can be
 * captured). A model of ours made from such an archive has none, and setting its place crashed: it gets the usual one. */
static void actor_srt_hook(Ctx *c, void (*original)(Ctx *c)) {
    uint64_t actor = c->x[0];
    if (g_making && actor && G.pose_tqsv && !*(uint64_t *)(uintptr_t)(actor + 0x50)) {
        Ctx keep; memcpy(&keep, c, sizeof keep);
        gcall(c, G.pose_tqsv, actor, 0, 0, 0);
        memcpy(c, &keep, sizeof keep);
    }
    original(c);
}
static void end_init_hook(Ctx *c, void (*original)(Ctx *c)) {      /* al::Scene::endInit(const ActorInitInfo&) */
    uint64_t info = c->x[1];
    g_kinds_used = 0;
    memset(g_kind_top, 0, sizeof g_kind_top);
    coop_enemy_stage_made(c);                               /* before the puppets' capture models below */
    g_making = 1;
    if (g_npup && g_nkinds && G.init_archive) {             /* each puppet gets a model of each enemy it may come as */
        for (int i = 0; i < g_npup; i++) {
            for (int k = 0; k < g_nkinds; k++) {
                static char names[MAX_PUPPETS][MAX_KINDS][20];
                snprintf(names[i][k], sizeof names[i][k], "CoopCapture%d_%d", i, k);
                uint64_t a = gcall(c, G.new_, 0x108, 0, 0, 0);
                if (!a) break;
                gcall(c, G.actor_ctor, a, (uint64_t)(uintptr_t)names[i][k], 0, 0);
                gcall(c, G.init_archive, a, info, safe_string(g_kinds[k]), 0);
                if (G.no_sensors) gcall(c, G.no_sensors, a, 0, 0, 0);
                gcall(c, G.no_clip, a, 0, 0, 0);
                gcall(c, G.alive, a, 0, 0, 0);
                gcall(c, G.hide, a, 0, 0, 0);
                g_pup[i].capture[k] = a;
            }
        }
        g_kinds_used = g_nkinds;
        printf("coop: capture models for this stage:");
        for (int k = 0; k < g_nkinds; k++) printf(" %s", g_kinds[k]);
        printf("\n");
    }
    coop_prop_make(c, info, g_npup);                        /* prop hunt: the objects to hide as */
    g_making = 0;
    original(c);
    g_nkinds = 0;                                           /* the next stage counts its own */
}

/* Cappy colours (CoopSettings.cap_colors, on by default): a player who wears the usual cap ("Mario") is made with a cap of
 * one of the game's own colour variants instead, chosen by the player's place in the session (the host keeps the red one).
 * rs::getInitCapTypeName is what the player's model and HackCap are made with; the costume sent to the others is read
 * from it too (init_player_hook), so the others' puppets wear the same cap. Changes show from the next stage on. */
static const char *const k_cap_colors[] = {"MarioColorLuigi", "MarioColorWario", "MarioColorWaluigi", "MarioColorGold"};
static int my_index(void) {
    CoopPlayer pl[COOP_MAX_PLAYERS]; int n = coop_players(pl, COOP_MAX_PLAYERS);
    for (int i = 0; i < n; i++) if (pl[i].id == net_self()) return pl[i].index;
    return -1;
}
const char *coop_cap_color(int index) {                     /* the cap type a player with the usual cap gets, NULL: the usual one */
    if (!coop_active() || !coop_settings()->cap_colors || index <= 0) return NULL;
    return k_cap_colors[(index - 1) % (int)(sizeof k_cap_colors / sizeof k_cap_colors[0])];
}
static void init_cap_hook(Ctx *c, void (*original)(Ctx *c)) {  /* rs::getInitCapTypeName(const PlayerInitInfo &) */
    original(c);
    const char *was = (const char *)(uintptr_t)c->x[0];
    if (!was || strcmp(was, "Mario")) return;
    const char *col = coop_cap_color(my_index());
    if (!col) return;
    static int said = -1; int i = my_index();
    if (said != i) { said = i; printf("coop: Cappy colour of player %d: %s\n", i, col); }
    c->x[0] = (uint64_t)(uintptr_t)col;
}
static void init_player_hook(Ctx *c, void (*original)(Ctx *c)) {   /* PlayerActorHakoniwa::initPlayer(ActorInitInfo&, PlayerInitInfo&) */
    uint64_t self = c->x[0], info = c->x[1], pinfo = c->x[2];
    if (getenv("SMO_PROP_DEBUG")) { printf("coop: player info %llx:", (unsigned long long)info); for (int i = 0; i < 12; i++) printf(" %llx", (unsigned long long)((uint64_t *)(uintptr_t)info)[i]); printf("\n"); }
    if (G.body_name && G.cap_name) {                        /* the costume the player is made with */
        copy_str(g_body, sizeof g_body, gcall(c, G.body_name, pinfo, 0, 0, 0));
        copy_str(g_cap, sizeof g_cap, gcall(c, G.cap_name, pinfo, 0, 0, 0));
    }
    coop_enemy_stage_gone();
    if (getenv("SMO_TEST_CAP") && getenv("SMO_TEST_CAP")[0] == '1') {   /* TEST AID: Cappy in a save from before he joins */
        uint64_t en = modapi_symbol("_ZN16GameDataFunction9enableCapE20GameDataHolderWriter"), h = coop_save_holder();
        if (en && h) gcall(c, en, h, 0, 0, 0);
    }
    original(c);
    g_player = self;
    g_stage_frames = 0;
    g_hacked = 0;
    g_animator = *(uint64_t *)(uintptr_t)(self + 360);      /* PlayerActorHakoniwa: the PlayerAnimator */
    g_sub[0] = g_upper[0] = 0; g_rate = 1;
    memset(g_weights, 0, sizeof g_weights); g_weights[0] = 1;
    /* puppets can only be made with the stage: enough for everyone who may come while this stage runs. Before, only as
     * many as players were there (none when the session began in this stage): someone who joined later, or a third and
     * fourth player, stayed unseen until the next loading zone. Without a session: PUPPETS_SOLO, for one begun here. */
    int want = g_test ? 1 : PUPPETS_SOLO;
    if (coop_active()) {
        CoopPlayer pl[COOP_MAX_PLAYERS]; int n = coop_players(pl, COOP_MAX_PLAYERS), mp = coop_settings()->max_players;
        want = mp > 1 ? mp - 1 : PUPPETS_SOLO;
        if (want < n - 1) want = n - 1;
        if (want < PUPPETS_SOLO) want = PUPPETS_SOLO;
    }
    if (want > MAX_PUPPETS) want = MAX_PUPPETS;
    if (getenv("SMO_COOP_PUPPETS")) want = atoi(getenv("SMO_COOP_PUPPETS"));   /* TEST AID: this many */
    g_making = 1;
    if (want) make_puppets(c, info, want); else g_npup = 0;
    g_making = 0;                                           /* the test Goomba is shared (made in every game alike) */
    if (getenv("SMO_TEST_GOOMBA") && getenv("SMO_TEST_GOOMBA")[0] == '1') spawn_test_goomba(c, info);
}

/* what the player's PlayerAnimator is told, to be told the same to the puppets */
#define MINE(c) (!g_replay && g_animator && (c)->x[0] == g_animator)
static void name_arg(Ctx *c, char *dst, size_t cap) {      /* (this, const sead::SafeString&) */
    uint64_t name = c->x[1] ? *(uint64_t *)(uintptr_t)(c->x[1] + 8) : 0;
    if (name) copy_str(dst, cap, name);
}
static void start_anim_hook(Ctx *c, void (*original)(Ctx *c)) {    /* startAnim, startAnimSpinAttack */
    if (MINE(c)) { name_arg(c, g_anim, sizeof g_anim); g_anim_count++; if (g_test) printf("coop: anim %s\n", g_anim); }
    original(c);
}
static void start_sub_hook(Ctx *c, void (*original)(Ctx *c)) {      /* startSubAnim, startSubAnimOnlyAir */
    if (MINE(c)) { name_arg(c, g_sub, sizeof g_sub); if (g_test) printf("coop: sub %s\n", g_sub); }
    original(c);
}
static void end_sub_hook(Ctx *c, void (*original)(Ctx *c)) {        /* endSubAnim */
    if (MINE(c)) { g_sub[0] = 0; if (g_test) printf("coop: sub end\n"); }
    original(c);
}
static void start_upper_hook(Ctx *c, void (*original)(Ctx *c)) {    /* startUpperBodyAnim and its variants */
    if (MINE(c)) { name_arg(c, g_upper, sizeof g_upper); if (g_test) printf("coop: upper %s\n", g_upper); }
    original(c);
}
static void clear_upper_hook(Ctx *c, void (*original)(Ctx *c)) {    /* clearUpperBodyAnim */
    if (MINE(c)) { g_upper[0] = 0; if (g_test) printf("coop: upper clear\n"); }
    original(c);
}
static void cap_on_hook(Ctx *c, void (*original)(Ctx *c)) {         /* forceCapOn: the cap back on the head */
    if (MINE(c)) g_cap_force = (uint8_t)(((g_cap_force >> 1) + 1) << 1);
    original(c);
}
static void cap_off_hook(Ctx *c, void (*original)(Ctx *c)) {        /* forceCapOff */
    if (MINE(c)) g_cap_force = (uint8_t)((((g_cap_force >> 1) + 1) << 1) | 1);
    original(c);
}
static void blend_hook(Ctx *c, void (*original)(Ctx *c)) {          /* setBlendWeight(6 floats) */
    if (MINE(c)) for (int i = 0; i < 6; i++) g_weights[i] = c->v[i].f[0];
    original(c);
}
static void rate_hook(Ctx *c, void (*original)(Ctx *c)) {           /* setAnimRate(float) */
    if (MINE(c)) g_rate = c->v[0].f[0];
    original(c);
}

static void quat_rot(const float *q, const float *v, float *o) {   /* o = q v q^-1 (sead::Quatf: x y z w) */
    float tx = 2 * (q[1] * v[2] - q[2] * v[1]), ty = 2 * (q[2] * v[0] - q[0] * v[2]), tz = 2 * (q[0] * v[1] - q[1] * v[0]);
    o[0] = v[0] + q[3] * tx + (q[1] * tz - q[2] * ty);
    o[1] = v[1] + q[3] * ty + (q[2] * tx - q[0] * tz);
    o[2] = v[2] + q[3] * tz + (q[0] * ty - q[1] * tx);
}
static void quat_mul(const float *a, const float *b, float *o) {   /* o = a b: b first, then a */
    o[0] = a[3] * b[0] + a[0] * b[3] + a[1] * b[2] - a[2] * b[1];
    o[1] = a[3] * b[1] - a[0] * b[2] + a[1] * b[3] + a[2] * b[0];
    o[2] = a[3] * b[2] + a[0] * b[1] - a[1] * b[0] + a[2] * b[3];
    o[3] = a[3] * b[3] - a[0] * b[0] - a[1] * b[1] - a[2] * b[2];
}
static void mtx_pose(const float *m, float *t, float *q) {   /* sead::Matrix34f (rows): its place, its turn without the size */
    float a[3][3];
    for (int k = 0; k < 3; k++) {
        float l = sqrtf(m[k] * m[k] + m[4 + k] * m[4 + k] + m[8 + k] * m[8 + k]);
        for (int i = 0; i < 3; i++) a[i][k] = l > 1e-6f ? m[4 * i + k] / l : (float)(i == k);
        t[k] = m[4 * k + 3];
    }
    float tr = a[0][0] + a[1][1] + a[2][2];
    if (tr > 0) {
        float s = 2 * sqrtf(tr + 1);
        q[3] = s / 4; q[0] = (a[2][1] - a[1][2]) / s; q[1] = (a[0][2] - a[2][0]) / s; q[2] = (a[1][0] - a[0][1]) / s;
    } else {
        int i = a[1][1] > a[0][0] ? 1 : 0; if (a[2][2] > a[i][i]) i = 2;
        int j = (i + 1) % 3, k = (i + 2) % 3;
        float s = 2 * sqrtf(fmaxf(1 + a[i][i] - a[j][j] - a[k][k], 1e-9f));
        q[i] = s / 4; q[j] = (a[j][i] + a[i][j]) / s; q[k] = (a[k][i] + a[i][k]) / s; q[3] = (a[k][j] - a[j][k]) / s;
    }
}
static int joint_count(Ctx *c, uint64_t actor) {            /* al::LiveActor +136: its ModelKeeper */
    uint64_t mk = actor && G.joint_num && G.joint_mtx ? *(uint64_t *)(uintptr_t)(actor + 136) : 0;
    return mk ? (int)gcall(c, G.joint_num, mk, 0, 0, 0) : 0;
}
/* ---- the local state */
static void read_local(Ctx *c, PlayerState *st) {
    memset(st, 0, sizeof *st);
    st->seq = ++g_seq;
    const float *p = (const float *)(uintptr_t)gcall(c, G.get_trans, g_player, 0, 0, 0);
    const float *q = (const float *)(uintptr_t)gcall(c, G.get_quat, g_player, 0, 0, 0);
    if (p) memcpy(st->pos, p, 12);
    if (q) memcpy(st->quat, q, 16); else st->quat[3] = 1;
    memcpy(st->anim, g_anim, sizeof st->anim);
    memcpy(st->sub, g_sub, sizeof st->sub);
    memcpy(st->upper, g_upper, sizeof st->upper);
    memcpy(st->weights, g_weights, sizeof st->weights);
    st->rate = g_rate;
    if (g_animator && G.a_get_rate && G.a_get_weight) {     /* what the animator has now */
        st->rate = gcall_rf(c, G.a_get_rate, g_animator);
        for (int i = 0; i < 6; i++) {
            Ctx keep; memcpy(&keep, c, sizeof keep); c->x[0] = g_animator; c->x[1] = i; call_guest(c, G.a_get_weight);
            st->weights[i] = c->v[0].f[0]; memcpy(c, &keep, sizeof keep);
        }
    }
    st->anim_count = g_anim_count;
    st->cap_force = g_cap_force;
    if (g_animator && G.a_get_frame) st->anim_frame = gcall_rf(c, G.a_get_frame, g_animator);
    st->flags = ST_IN_STAGE;
    uint64_t holder = coop_save_holder();
    if (holder && G.stage_name) copy_str(st->stage, sizeof st->stage, gcall(c, G.stage_name, holder, 0, 0, 0));
    memcpy(g_stage, st->stage, sizeof g_stage);
    uint64_t vt = *(uint64_t *)(uintptr_t)g_player;
    uint64_t keeper = vt ? gcall(c, *(uint64_t *)(uintptr_t)(vt + 256), g_player, 0, 0, 0) : 0;   /* getPlayerHackKeeper */
    uint64_t hack = keeper && G.hack_name ? gcall(c, G.hack_name, keeper, 0, 0, 0) : 0;
    uint64_t hacked = keeper && *(uint64_t *)(uintptr_t)(keeper + 112) ? *(uint64_t *)(uintptr_t)(keeper + 104) : 0;
    g_hacked = hack ? hacked : 0;
    if (hack && hacked) {
        st->flags |= ST_HACK;
        int shared = coop_active() ? coop_enemy_index(hacked) : -1;
        if (shared >= 0) { st->flags |= ST_HACK_SHARED; st->hack_index = (int16_t)shared; }
        copy_str(st->hack, sizeof st->hack, G.model_name ? gcall(c, G.model_name, hacked, 0, 0, 0) : hack);
        const float *hp = (const float *)(uintptr_t)gcall(c, G.get_trans, hacked, 0, 0, 0);
        const float *hq = (const float *)(uintptr_t)gcall(c, G.get_quat, hacked, 0, 0, 0);
        if (hp) memcpy(st->hack_pos, hp, 12);
        if (hq) memcpy(st->hack_quat, hq, 16); else st->hack_quat[3] = 1;
        copy_str(st->hack_anim, sizeof st->hack_anim, gcall(c, G.action_name, hacked, 0, 0, 0));
        static char said[32];
        if (g_test && strcmp(said, st->hack)) { snprintf(said, sizeof said, "%s", st->hack); printf("coop: capture %s (%s)\n", st->hack, st->hack_anim); }
    }
    uint64_t hc = *(uint64_t *)(uintptr_t)(g_player + 328);  /* PlayerActorHakoniwa: the HackCap */
    if (hc && G.is_alive && (gcall(c, G.is_alive, hc, 0, 0, 0) & 1) && !(gcall(c, G.is_hidden, hc, 0, 0, 0) & 1)) {
        st->flags |= ST_CAP;
        const float *cp = (const float *)(uintptr_t)gcall(c, G.get_trans, hc, 0, 0, 0);
        const float *cq = (const float *)(uintptr_t)gcall(c, G.get_quat, hc, 0, 0, 0);
        if (cp) memcpy(st->cap_pos, cp, 12);
        if (cq) memcpy(st->cap_quat, cq, 16); else st->cap_quat[3] = 1;
        copy_str(st->cap_anim, sizeof st->cap_anim, gcall(c, G.action_name, hc, 0, 0, 0));
    }
    /* on a capture HackCap itself is hidden; a model of its own for this (HackCap::init makes it, +264) shows the cap at the
     * place, turn and size the enemy has for it (CapTargetInfo), when the enemy wears it at all */
    uint64_t worn = hc && (st->flags & ST_HACK) && !(st->flags & ST_CAP) ? *(uint64_t *)(uintptr_t)(hc + 264) : 0;
    if (worn && G.is_alive && (gcall(c, G.is_alive, worn, 0, 0, 0) & 1) && !(gcall(c, G.is_hidden, worn, 0, 0, 0) & 1)) {
        const float *cp = (const float *)(uintptr_t)gcall(c, G.get_trans, worn, 0, 0, 0);
        const float *cq = (const float *)(uintptr_t)gcall(c, G.get_quat, worn, 0, 0, 0);
        const float *cs = G.get_scale ? (const float *)(uintptr_t)gcall(c, G.get_scale, worn, 0, 0, 0) : NULL;
        if (cp && cq) {
            /* CapTargetInfo (HackCap +552): +32 the matrix of the joint that carries the cap; makeLockOnMtx puts the cap on it */
            float at[3], aq[4], bt[3], bq[4];
            uint64_t info = *(uint64_t *)(uintptr_t)(hc + 552), jm = info ? *(uint64_t *)(uintptr_t)(info + 32) : 0;
            memcpy(at, cp, 12); memcpy(aq, cq, 16); memcpy(bt, st->hack_pos, 12); memcpy(bq, st->hack_quat, 16);
            st->hack_joint = -1;
            if (jm && G.lock_mtx) {
                static uint64_t of, ofm; static int idx;    /* looked for once per capture */
                if (of != hacked || ofm != jm) {
                    of = hacked; ofm = jm; idx = -1;
                    for (int k = 0, n = joint_count(c, hacked); k < n && idx < 0; k++) if (gcall(c, G.joint_mtx, hacked, (uint64_t)k, 0, 0) == jm) idx = k;
                    if (g_test) printf("coop: the cap sits on joint %d of %d\n", idx, joint_count(c, hacked));
                }
                if (idx >= 0) {
                    float m[12];
                    gcall(c, G.lock_mtx, info, (uint64_t)(uintptr_t)m, 0, 0);
                    mtx_pose(m, at, aq);
                    mtx_pose((const float *)(uintptr_t)jm, bt, bq);
                    st->hack_joint = (int16_t)idx;
                }
            }
            const float back[4] = {-bq[0], -bq[1], -bq[2], bq[3]}, d[3] = {at[0] - bt[0], at[1] - bt[1], at[2] - bt[2]};
            st->flags |= ST_CAP_WORN;
            quat_rot(back, d, st->cap_pos);
            quat_mul(back, aq, st->cap_quat);
            for (int i = 0; i < 3; i++) st->cap_scale[i] = cs && cs[i] > 0.01f && cs[i] < 100.0f ? cs[i] : 1.0f;
        }
    }
    static int was_cap;
    if (g_test && !!(st->flags & ST_CAP) != was_cap) { was_cap = !!(st->flags & ST_CAP); printf("coop: cap %s (%s) at stage frame %d\n", was_cap ? "out" : "back", st->cap_anim, g_stage_frames); }
    st->kinds = (uint8_t)coop_prop_kinds(); st->room = (uint8_t)coop_prop_room(); st->made = (uint8_t)coop_prop_stage();
    if (coop_watching()) st->flags |= ST_WATCH;
    else if (!(st->flags & ST_HACK)) coop_prop_own(c, g_player, st->pos, st->quat, st->prop, sizeof st->prop);
    memcpy(st->body, g_body, sizeof st->body);
    memcpy(st->cap, g_cap, sizeof st->cap);
}

/* hidden with its effects stopped: an effect a capture's action started (a glow, sparks) stays where it was otherwise */
static void hide_all(Ctx *c, uint64_t actor) {
    gcall(c, G.hide, actor, 0, 0, 0);
    if (G.del_effects && G.effect_keeper && gcall(c, G.effect_keeper, actor, 0, 0, 0)) gcall(c, G.del_effects, actor + 8, 0, 0, 0);   /* LiveActor's IUseEffectKeeper base */
}

/* ---- a puppet follows its state */
static void set_anim(Ctx *c, Puppet *p, const PlayerState *st) {
    if (!p->animator) {                                     /* no animator: the main animation only */
        if (!st->anim[0] || !strcmp(p->anim, st->anim)) return;
        snprintf(p->anim, sizeof p->anim, "%s", st->anim);
        if (gcall(c, G.exist_action, p->actor, (uint64_t)(uintptr_t)p->anim, 0, 0) & 1)
            gcall(c, G.start_action, p->actor, (uint64_t)(uintptr_t)p->anim, 0, 0);
        return;
    }
    uint64_t an = p->animator;
    g_replay = 1;
    int restarted = 0;
    if (st->anim[0] && (strcmp(p->anim, st->anim) || p->anim_count != st->anim_count)) {
        snprintf(p->anim, sizeof p->anim, "%s", st->anim);
        p->anim_count = st->anim_count;
        gcall(c, G.a_start, an, safe_string(p->anim), 0, 0);
        restarted = 1;
    }
    if (strcmp(p->sub, st->sub)) {
        snprintf(p->sub, sizeof p->sub, "%s", st->sub);
        if (p->sub[0]) gcall(c, G.a_sub, an, safe_string(p->sub), 0, 0);
        else gcall(c, G.a_end_sub, an, 0, 0, 0);
        restarted = 1;
    }
    if (strcmp(p->upper, st->upper)) {
        snprintf(p->upper, sizeof p->upper, "%s", st->upper);
        if (p->upper[0]) gcall(c, G.a_upper, an, safe_string(p->upper), 0, 0);
        else gcall(c, G.a_clear_upper, an, 0, 0, 0);
    }
    (void)restarted;
    if (p->cap_force != st->cap_force) {                    /* the cap put on or taken off the head, as the other game did */
        p->cap_force = st->cap_force;
        uint64_t fn = (st->cap_force & 1) ? G.a_cap_off : G.a_cap_on;
        if (fn) gcall(c, fn, an, 0, 0, 0);
    }
    /* speed and blend as the other game's animator has them now (startAnim resets them without telling) */
    if (G.a_get_rate && G.a_get_weight) {
        float r = gcall_rf(c, G.a_get_rate, an);
        if (fabsf(r - st->rate) > 0.001f) { p->rate = st->rate; gcall_f(c, G.a_rate, an, &p->rate, 1); }
        int differ = 0;
        for (int i = 0; i < 6; i++) {
            Ctx keep; memcpy(&keep, c, sizeof keep); c->x[0] = an; c->x[1] = i; call_guest(c, G.a_get_weight);
            float w = c->v[0].f[0]; memcpy(c, &keep, sizeof keep);
            if (fabsf(w - st->weights[i]) > 0.001f) differ = 1;
        }
        if (differ) { memcpy(p->weights, st->weights, sizeof p->weights); gcall_f(c, G.a_blend, an, p->weights, 6); }
    }
    if (G.a_get_frame && G.a_set_frame && !p->sub[0]) {     /* the frame as the other game's, when it is off by more than 2 */
        float f = gcall_rf(c, G.a_get_frame, an), want = st->anim_frame;
        if (fabsf(f - want) > 2.0f) gcall_f(c, G.a_set_frame, an, &want, 1);
    }
    static int dbg; if (g_test && getenv("SMO_PUPPET_DEBUG") && !(dbg++ & 3)) {
        uint64_t pm = *(uint64_t *)(uintptr_t)(*(uint64_t *)(uintptr_t)(*(uint64_t *)(uintptr_t)an + 16) + 152);
        uint64_t mm = *(uint64_t *)(uintptr_t)(*(uint64_t *)(uintptr_t)(*(uint64_t *)(uintptr_t)g_animator + 16) + 152);
        uint64_t pa = gcall(c, G.action_name, pm, 0, 0, 0), ma = gcall(c, G.action_name, mm, 0, 0, 0);
        printf("coop: pup anim %s sub '%s' upper '%s' | model action pup '%s' (%s) mine '%s' | want frame %.1f\n", p->anim, p->sub, p->upper,
               pa ? (const char *)(uintptr_t)pa : "-", pm == p->actor ? "actor" : "other", ma ? (const char *)(uintptr_t)ma : "-", st->anim_frame);
        uint64_t af = modapi_symbol("_ZN2al14getActionFrameEPKNS_9LiveActorE"), ar = modapi_symbol("_ZN2al18getActionFrameRateEPKNS_9LiveActorE");
        printf("coop:   frame/rate pup %.1f/%.2f mine %.1f/%.2f\n", gcall_rf(c, af, pm), gcall_rf(c, ar, pm), gcall_rf(c, af, mm), gcall_rf(c, ar, mm));
    }
    gcall(c, G.a_model, an, 0, 0, 0);                       /* what PlayerActorHakoniwa's control and movement do */
    gcall(c, G.a_frame, an, 0, 0, 0);
    g_replay = 0;
}
/* how high a capture model reaches above its origin (its bounding box; measured once per stage and kind) */
static float kind_top(Ctx *c, int k, uint64_t model) {
    if (k < 0 || k >= MAX_KINDS) return 120.0f;
    if (g_kind_top[k] > 0) return g_kind_top[k];
    float top = 120.0f;
    if (G.bbox && model) {
        float box[6] = {0};                                 /* sead::BoundBox3f: min, max */
        gcall(c, G.bbox, (uint64_t)(uintptr_t)box, model, 0, 0);
        const float *mp = (const float *)(uintptr_t)gcall(c, G.get_trans, model, 0, 0, 0);
        float rel = box[4] - (mp ? mp[1] : 0);
        if (rel > 20 && rel < 1500) top = rel; else if (box[4] > 20 && box[4] < 1500) top = box[4];
    }
    g_kind_top[k] = top;
    return top;
}
static void drive(Ctx *c, Puppet *p, const PlayerState *st, int visible) {
    if (!visible) {
        coop_prop_puppet(c, (int)(p - g_pup), NULL, NULL, NULL);
        if (p->shown) { gcall(c, G.hide, p->actor, 0, 0, 0); p->shown = 0; }
        if (p->cap_shown) { hide_all(c, p->cap); p->cap_shown = 0; }
        if (p->capture_shown) { hide_all(c, p->capture[p->capture_shown - 1]); p->capture_shown = 0; }
        p->placed = 0; p->tag_lift = 0; return;
    }
    if (!p->placed) { memcpy(p->pos, st->pos, 12); memcpy(p->quat, st->quat, 16); p->placed = 1; }
    for (int i = 0; i < 3; i++) p->pos[i] += (st->pos[i] - p->pos[i]) * 0.5f;          /* 30 states a second, 60 frames */
    float dot = 0; for (int i = 0; i < 4; i++) dot += p->quat[i] * st->quat[i];
    float s = dot < 0 ? -1.0f : 1.0f, len = 0;
    for (int i = 0; i < 4; i++) { p->quat[i] += (s * st->quat[i] - p->quat[i]) * 0.5f; len += p->quat[i] * p->quat[i]; }
    len = sqrtf(len); if (len > 0) for (int i = 0; i < 4; i++) p->quat[i] /= len;
    {   float d = 0, e = 0;                                 /* there: exactly there (an object standing still does not creep) */
        for (int i = 0; i < 3; i++) d += (st->pos[i] - p->pos[i]) * (st->pos[i] - p->pos[i]);
        for (int i = 0; i < 4; i++) e += (s * st->quat[i] - p->quat[i]) * (s * st->quat[i] - p->quat[i]);
        if (d < 0.25f || d > 1000.0f * 1000.0f) memcpy(p->pos, st->pos, 12);
        if (e < 1e-5f) memcpy(p->quat, st->quat, 16);
    }
    if (coop_prop_puppet(c, (int)(p - g_pup), st->prop, p->pos, p->quat)) {   /* prop hunt: an object instead of Mario */
        if (p->shown) { gcall(c, G.hide, p->actor, 0, 0, 0); p->shown = 0; }
        if (p->cap_shown) { hide_all(c, p->cap); p->cap_shown = 0; }
        if (p->capture_shown) { hide_all(c, p->capture[p->capture_shown - 1]); p->capture_shown = 0; }
        memcpy(p->tag_pos, p->pos, 12); p->tag_lift = 0;
        return;
    }
    gcall(c, G.set_trans, p->actor, (uint64_t)(uintptr_t)p->pos, 0, 0);
    gcall(c, G.set_quat, p->actor, (uint64_t)(uintptr_t)p->quat, 0, 0);
    set_anim(c, p, st);
    int want_capture = 0;                                   /* index + 1 of the capture's model, 0 = Mario shown */
    if ((st->flags & ST_HACK) && !(st->flags & ST_HACK_SHARED))   /* a shared enemy shows itself */
        for (int k = 0; k < g_kinds_used; k++) if (p->capture[k] && !strcmp(g_kinds[k], st->hack)) want_capture = k + 1;
    if (p->capture_shown && p->capture_shown != want_capture) {
        hide_all(c, p->capture[p->capture_shown - 1]); p->capture_shown = 0; p->capture_anim[0] = 0;
    }
    if (want_capture) {
        uint64_t m = p->capture[want_capture - 1];
        gcall(c, G.set_trans, m, (uint64_t)(uintptr_t)st->hack_pos, 0, 0);
        gcall(c, G.set_quat, m, (uint64_t)(uintptr_t)st->hack_quat, 0, 0);
        if (st->hack_anim[0] && strcmp(p->capture_anim, st->hack_anim)) {
            snprintf(p->capture_anim, sizeof p->capture_anim, "%s", st->hack_anim);
            if (gcall(c, G.exist_action, m, (uint64_t)(uintptr_t)p->capture_anim, 0, 0) & 1)
                gcall(c, G.start_action, m, (uint64_t)(uintptr_t)p->capture_anim, 0, 0);
        }
        if (!p->capture_shown) { gcall(c, G.show, m, 0, 0, 0); p->capture_shown = want_capture; }
    }
    int inside = (st->flags & ST_HACK) != 0;               /* Mario is inside the captured enemy: only his cap is seen, on it */
    if (inside && p->shown) { gcall(c, G.hide, p->actor, 0, 0, 0); p->shown = 0; }
    /* the capture's kind (also for a shared enemy, which shows itself), how tall it is: the cap sits on top of it and the
     * name tag above that */
    int hns = coop_mode_hides(coop_settings()->mode);   /* hiders may hide as enemies: no cap on them */
    int kidx = -1;
    if (inside) for (int k = 0; k < g_kinds_used; k++) if (p->capture[k] && !strcmp(g_kinds[k], st->hack)) kidx = k;
    float top = inside ? kind_top(c, kidx, kidx >= 0 ? p->capture[kidx] : 0) : 0;
    if (inside) { memcpy(p->tag_pos, st->hack_pos, 12); p->tag_lift = top + 70.0f; }
    else { memcpy(p->tag_pos, p->pos, 12); p->tag_lift = 190.0f; }
    if (!inside && !p->costume_told && st->body[0] && (strcmp(st->body, p->body) || strcmp(st->cap, p->cap_type))) {
        p->costume_told = 1;                                /* actors are made with the stage: the new clothes come with the next one */
        printf("coop: a player now wears %s / %s: shown from the next stage on\n", st->body, st->cap);
    }
    if (p->cap) {
        if (inside && !hns && (st->flags & ST_CAP_WORN)) {
            /* the cap where the other game shows it on the capture: told relative to the enemy's joint that carries it, so
             * that it follows this game's copy of the enemy (a shared one, or the puppet's model), whatever that plays */
            const float *bp = st->hack_pos, *bq = st->hack_quat;
            uint64_t en = (st->flags & ST_HACK_SHARED) ? coop_enemy_actor(st->hack_index) : 0;
            if (en && (gcall(c, G.is_alive, en, 0, 0, 0) & 1)) {
                const float *ep = (const float *)(uintptr_t)gcall(c, G.get_trans, en, 0, 0, 0);
                const float *eq = (const float *)(uintptr_t)gcall(c, G.get_quat, en, 0, 0, 0);
                if (ep && eq) { bp = ep; bq = eq; }
            }
            float jt[3], jq[4];
            uint64_t carrier = bp != st->hack_pos ? en : want_capture ? p->capture[want_capture - 1] : 0;
            if (st->hack_joint >= 0 && st->hack_joint < joint_count(c, carrier)) {
                uint64_t jm = gcall(c, G.joint_mtx, carrier, (uint64_t)st->hack_joint, 0, 0);
                if (jm) { mtx_pose((const float *)(uintptr_t)jm, jt, jq); bp = jt; bq = jq; }
            }
            float off[3], at[3], q[4];
            quat_rot(bq, st->cap_pos, off);
            for (int i = 0; i < 3; i++) at[i] = bp[i] + off[i];
            quat_mul(bq, st->cap_quat, q);
            gcall(c, G.set_trans, p->cap, (uint64_t)(uintptr_t)at, 0, 0);
            gcall(c, G.set_quat, p->cap, (uint64_t)(uintptr_t)q, 0, 0);
            if (G.set_scale) gcall(c, G.set_scale, p->cap, (uint64_t)(uintptr_t)st->cap_scale, 0, 0);
            p->cap_spin = 0;
            if (p->cap_anim[0]) { p->cap_anim[0] = 0; if (gcall(c, G.exist_action, p->cap, (uint64_t)(uintptr_t)"Wait", 0, 0) & 1) gcall(c, G.start_action, p->cap, (uint64_t)(uintptr_t)"Wait", 0, 0); }
            if (++p->cap_worn == 3)                          /* the model's joints are in place by now */
                printf("coop: a player's cap on their capture (%s%s): joint %d, %.0f %.0f %.0f from it, size %.2f\n", st->hack, en ? ", shared" : "",
                       st->hack_joint, st->cap_pos[0], st->cap_pos[1], st->cap_pos[2], st->cap_scale[1]);
            if (!p->cap_shown && p->cap_worn >= 3) { gcall(c, G.show, p->cap, 0, 0, 0); p->cap_shown = 1; }
        } else if ((st->flags & ST_CAP) && !(inside && hns)) {
            if (p->cap_worn) {                              /* off the capture: its own size again */
                static const float one[3] = {1, 1, 1};
                p->cap_worn = 0;
                if (G.set_scale) gcall(c, G.set_scale, p->cap, (uint64_t)(uintptr_t)one, 0, 0);
            }
            gcall(c, G.set_trans, p->cap, (uint64_t)(uintptr_t)st->cap_pos, 0, 0);
            /* HackCap spins its model by itself (not by an animation): turned here about its up axis; worn by a capture
             * it does not spin */
            if (!inside) p->cap_spin += 0.45f; else p->cap_spin = 0;
            float h = p->cap_spin * 0.5f, sy = sinf(h), cy = cosf(h), q[4];
            const float *a = st->cap_quat;                  /* q = a * (0, sin, 0, cos) */
            q[0] = a[0] * cy - a[2] * sy;
            q[1] = a[1] * cy + a[3] * sy;
            q[2] = a[2] * cy + a[0] * sy;
            q[3] = a[3] * cy - a[1] * sy;
            gcall(c, G.set_quat, p->cap, (uint64_t)(uintptr_t)q, 0, 0);
            if (st->cap_anim[0] && strcmp(p->cap_anim, st->cap_anim)) {
                snprintf(p->cap_anim, sizeof p->cap_anim, "%s", st->cap_anim);
                if (gcall(c, G.exist_action, p->cap, (uint64_t)(uintptr_t)p->cap_anim, 0, 0) & 1)
                    gcall(c, G.start_action, p->cap, (uint64_t)(uintptr_t)p->cap_anim, 0, 0);
            }
            if (!p->cap_shown) { gcall(c, G.show, p->cap, 0, 0, 0); p->cap_shown = 1;
                if (g_test) printf("coop: puppet cap shown at %.0f %.0f %.0f, alive %d hidden %d\n", st->cap_pos[0], st->cap_pos[1],
                                   st->cap_pos[2], (int)(gcall(c, G.is_alive, p->cap, 0, 0, 0) & 1), (int)(gcall(c, G.is_hidden, p->cap, 0, 0, 0) & 1)); }
        } else if (p->cap_shown) { hide_all(c, p->cap); p->cap_shown = 0; p->cap_anim[0] = 0; if (p->cap_worn) p->cap_worn = 1; }
        if (p->cap_shown && G.actor_movement && G.actor_calc_anim) {
            /* made as for a demo, Cappy is in no update list (the game's lists have no room for more): moved here */
            gcall(c, G.actor_movement, p->cap, 0, 0, 0);
            gcall(c, G.actor_calc_anim, p->cap, 0, 0, 0);
        }
    }
    if (!inside && !p->shown) { gcall(c, G.show, p->actor, 0, 0, 0); p->shown = 1; }
}

static void movement_hook(Ctx *c, void (*original)(Ctx *c)) {      /* PlayerActorHakoniwa::movement() */
    original(c);
    if (c->x[0] != g_player && g_player) { /* another PlayerActorHakoniwa: not ours */ }
    if (!g_player) return;
    static int frame;
    frame++;
    g_stage_frames++;
    if (g_goomba) {                                         /* the test Goomba: F6, or SMO_TEST_GOOMBA_AT */
        static int was;
        const char *at = getenv("SMO_TEST_GOOMBA_AT");
        int key = (GetAsyncKeyState(VK_F6) & 0x8000) != 0;
        if ((key && !was) || (at && g_stage_frames == atoi(at))) test_goomba_appear(c);
        was = key;
    }
    {   /* TEST AID: SMO_TEST_DIE_AT=<stage frames>[:<count>] lets Mario die that many frames into a stage (GameDataFunction::
         * killPlayer), in the first <count> stages played (default 1): the restart after a miss, in co-op too */
        static int die_at = -1, die_left; static uint64_t kill_fn;
        if (die_at < 0) {
            const char *t = getenv("SMO_TEST_DIE_AT"); die_at = t ? atoi(t) : 0; die_left = t && strchr(t, ':') ? atoi(strchr(t, ':') + 1) : 1;
            kill_fn = modapi_symbol("_ZN16GameDataFunction10killPlayerE20GameDataHolderWriter");
        }
        if (die_at > 0 && die_left > 0 && g_stage_frames == die_at && kill_fn && coop_save_holder()) {
            die_left--;
            printf("coop: TEST: Mario dies now (stage frame %d)\n", g_stage_frames);
            gcall(c, kill_fn, coop_save_holder(), 0, 0, 0);
        }
    }
    if (frame % 120 == 0) {                                 /* discord_rpc.c: where the player is, every two seconds */
        void discord_set_place(int world, const char *stage);
        discord_set_place(coop_world_current(c), g_stage);
    }
    {   void coop_save_drive(Ctx *c); coop_save_drive(c); }   /* coop_save.c: a save asked for (online menu, a new player) */
    PlayerState st;
    int online = coop_active();
    if (!online && getenv("SMO_WORLD_PICK_ALONE")) coop_world_pick_offline(c, g_stage);
    if (!online && !g_test) return;
    coop_watch_tick(c, g_player);                           /* found in hide and seek: attached to one who still hides */
    read_local(c, &st);
    if (online) { EnterCriticalSection(&g_lock); g_mine = st; g_mine_at = g_moved_at = GetTickCount(); LeaveCriticalSection(&g_lock); InterlockedExchange(&g_here, 1); }
    if (online && (frame & 1)) coop_send(0, COOP_MSG_PLAYER_STATE, &st, sizeof st, 0);
    if (online) { coop_enemy_tick(c); coop_world_tick(c, st.stage); }
    if (g_test) {                                           /* the test puppet: the own Mario, to the side, a little later */
        static PlayerState hist[DELAY_FRAMES];
        hist[frame % DELAY_FRAMES] = st;
        PlayerState d = hist[(frame + 1) % DELAY_FRAMES];
        if (d.seq && g_npup) { d.pos[0] += 150 + atoi(getenv("SMO_PUPPET_OFF") ? getenv("SMO_PUPPET_OFF") : "0"); if (!(d.flags & ST_CAP_WORN)) d.cap_pos[0] += 150; d.hack_pos[0] += 150; drive(c, &g_pup[0], &d, 1); }
        return;
    }
    /* each puppet shows one other player who is in the same stage */
    Remote r[MAX_PUPPETS];
    EnterCriticalSection(&g_lock); memcpy(r, g_remote, sizeof r); LeaveCriticalSection(&g_lock);
    DWORD now = GetTickCount();
    int unseen = coop_mode_unseen();                        /* a seeker does not see where the others hide */
    static float cap_was[3]; static int cap_flew; static DWORD hit_at;
    int cap_flies = (st.flags & ST_CAP) && !(st.flags & ST_HACK);
#define HERE(m) (((m)->st.flags & ST_IN_STAGE) && !strcmp((m)->st.stage, st.stage))
    for (int i = 0; i < g_npup; i++) {                      /* a puppet of someone elsewhere goes to someone here without one */
        Puppet *p = &g_pup[i]; int here = 0, waiting = 0;
        if (!p->who) continue;
        for (int k = 0; k < MAX_PUPPETS; k++) if (r[k].id && r[k].id == p->who && HERE(&r[k])) here = 1;
        if (here) continue;
        for (int k = 0; k < MAX_PUPPETS && !waiting; k++) {
            if (!r[k].id || !HERE(&r[k])) continue;
            int taken = 0; for (int j = 0; j < g_npup; j++) if (g_pup[j].who == r[k].id) taken = 1;
            if (!taken) waiting = 1;
        }
        if (waiting) { drive(c, p, NULL, 0); p->who = 0; }
    }
    for (int i = 0; i < g_npup; i++) {
        Puppet *p = &g_pup[i];
        const Remote *m = NULL;
        for (int k = 0; k < MAX_PUPPETS; k++) if (r[k].id && r[k].id == p->who) m = &r[k];
        for (int pass = 0; pass < 2 && !m; pass++) {        /* free: the first player no puppet shows yet, those here first */
            for (int k = 0; k < MAX_PUPPETS && !m; k++) {
                if (!r[k].id || (!pass && !HERE(&r[k]))) continue;
                int taken = 0; for (int j = 0; j < g_npup; j++) if (g_pup[j].who == r[k].id) taken = 1;
                if (!taken) { m = &r[k]; p->who = r[k].id; p->anim[0] = p->sub[0] = p->upper[0] = 0; p->placed = 0; }
            }
        }
        int vis = m && !unseen && now - m->heard < 3000 && HERE(m) && !(m->st.flags & ST_WATCH);
        drive(c, p, m ? &m->st : NULL, vis);
        if (vis && cap_flies && m->st.prop[0] && now - hit_at > 400 && coop_prop_hit(i, p->quat, cap_flew ? cap_was : st.cap_pos, st.cap_pos)) {
            hit_at = now; coop_mode_hit(m->id);             /* prop hunt: Cappy found someone */
        }
        if (!m) p->who = 0;
    }
    cap_flew = cap_flies; memcpy(cap_was, st.cap_pos, 12);
    if (!g_no_tags) place_tags(c);
}

/* ---- name tags: each shown puppet's name above its head (game thread writes, render thread reads) */
typedef struct { char name[64]; float x, y; } Tag;
static Tag g_tag[MAX_PUPPETS];
static int g_ntag;
static DWORD g_tag_at;                                      /* when they were last placed: none shown once the game stops */
static void place_tags(Ctx *c) {
    Tag t[MAX_PUPPETS]; int n = 0;
    uint64_t vm = G.view ? gcall(c, G.view, g_player + 48, 0, 0, 0) : 0;   /* LiveActor's IUseCamera: sead::Matrix34f */
    uint64_t pm = G.proj ? gcall(c, G.proj, g_player + 48, 0, 0, 0) : 0;   /* sead::Matrix44f */
    if (vm && pm) {
        const float *v = (const float *)(uintptr_t)vm, *pr = (const float *)(uintptr_t)pm;
        CoopPlayer pl[COOP_MAX_PLAYERS]; int np = coop_players(pl, COOP_MAX_PLAYERS);
        for (int i = 0; i < g_npup && n < MAX_PUPPETS; i++) {
            const Puppet *p = &g_pup[i];
            if (!p->who || !p->placed || p->tag_lift <= 0) continue;   /* tag_lift: set while the puppet (or its capture) is shown */
            float w[4] = {p->tag_pos[0], p->tag_pos[1] + p->tag_lift, p->tag_pos[2], 1}, e[4], cl[4];
            for (int r = 0; r < 3; r++) e[r] = v[r * 4] * w[0] + v[r * 4 + 1] * w[1] + v[r * 4 + 2] * w[2] + v[r * 4 + 3];
            e[3] = 1;
            for (int r = 0; r < 4; r++) cl[r] = pr[r * 4] * e[0] + pr[r * 4 + 1] * e[1] + pr[r * 4 + 2] * e[2] + pr[r * 4 + 3] * e[3];
            if (cl[3] < 1.0f) continue;                     /* behind the camera */
            float x = (cl[0] / cl[3] + 1) * 0.5f, y = (1 - cl[1] / cl[3]) * 0.5f;
            if (x < -0.2f || x > 1.2f || y < -0.2f || y > 1.2f) continue;
            const char *nm = "";
            int kind = 1;
            for (int k = 0; k < np; k++) if (pl[k].id == p->who) { nm = pl[k].name; kind = coop_mode_tag(pl[k].role); }
            if (!kind) continue;                            /* hide and seek: a hider is found by looking */
            if (kind == 2) { char en[48], tb[64]; snprintf(en, sizeof en, "It: %.31s", nm[0] ? nm : "?"); snprintf(t[n].name, sizeof t[n].name, "%s", ui_tr(en, tb, sizeof tb)); }
            else snprintf(t[n].name, sizeof t[n].name, "%s", nm[0] ? nm : "Player");
            t[n].x = x; t[n].y = y; n++;
        }
    }
    EnterCriticalSection(&g_lock); memcpy(g_tag, t, sizeof t); g_ntag = n; g_tag_at = GetTickCount(); LeaveCriticalSection(&g_lock);
    static int log = -1, k;                                 /* SMO_TAG_DEBUG=1: where they are, every 2 s */
    if (log < 0) log = getenv("SMO_TAG_DEBUG") && getenv("SMO_TAG_DEBUG")[0] == '1';
    if (log && ++k % 120 == 0) { printf("coop: %d name tag(s)", n); for (int i = 0; i < n; i++) printf(" [%s %.2f %.2f]", t[i].name, t[i].x, t[i].y); printf("\n"); }
}
/* nvn_vk_draw.c, render thread: the tags to draw (x, y: 0..1 of the picture, where the head is) */
int coop_name_tags(char (*names)[64], float *xy, int max) {
    if (!g_lock_ready) return 0;
    int n = 0;
    EnterCriticalSection(&g_lock);
    if (GetTickCount() - g_tag_at < 250)
        for (; n < g_ntag && n < max; n++) { memcpy(names[n], g_tag[n].name, 64); xy[n * 2] = g_tag[n].x; xy[n * 2 + 1] = g_tag[n].y; }
    LeaveCriticalSection(&g_lock);
    return n;
}

/* ---- the network thread: a player's state */
static void on_message(uint64_t from, int type, const uint8_t *data, uint32_t size) {
    if (type != COOP_MSG_PLAYER_STATE) { coop_enemy_message(from, type, data, size); return; }
    if (size < sizeof(PlayerState)) return;
    PlayerState st; memcpy(&st, data, sizeof st);
    st.stage[sizeof st.stage - 1] = st.anim[sizeof st.anim - 1] = st.hack[sizeof st.hack - 1] = 0;
    st.prop[sizeof st.prop - 1] = 0;
    st.sub[sizeof st.sub - 1] = st.upper[sizeof st.upper - 1] = st.cap_anim[sizeof st.cap_anim - 1] = 0;
    st.hack_anim[sizeof st.hack_anim - 1] = 0;
    st.body[sizeof st.body - 1] = st.cap[sizeof st.cap - 1] = 0;
    EnterCriticalSection(&g_lock);
    int slot = -1, oldest = 0;
    for (int i = 0; i < MAX_PUPPETS; i++) if (g_remote[i].id == from) slot = i;
    if (slot < 0) for (int i = 0; i < MAX_PUPPETS; i++) if (!g_remote[i].id) { slot = i; break; }
    if (slot < 0) { for (int i = 1; i < MAX_PUPPETS; i++) if (g_remote[i].heard < g_remote[oldest].heard) oldest = i; slot = oldest; }
    if (g_remote[slot].id != from || (int32_t)(st.seq - g_remote[slot].st.seq) > 0 || st.seq < 16) {
        g_remote[slot].id = from; g_remote[slot].st = st; g_remote[slot].heard = GetTickCount();
    }
    LeaveCriticalSection(&g_lock);
}
void coop_player_forget(uint64_t who) {                    /* coop.c: someone left (0: everyone, the session ended) */
    EnterCriticalSection(&g_lock);
    for (int i = 0; i < MAX_PUPPETS; i++) if (!who || g_remote[i].id == who) memset(&g_remote[i], 0, sizeof g_remote[i]);
    LeaveCriticalSection(&g_lock);
}

#define A_START       "_ZN14PlayerAnimator9startAnimERKN4sead14SafeStringBaseIcEE"
#define A_SUB         "_ZN14PlayerAnimator12startSubAnimERKN4sead14SafeStringBaseIcEE"
#define A_END_SUB     "_ZN14PlayerAnimator10endSubAnimEv"
#define A_UPPER       "_ZN14PlayerAnimator18startUpperBodyAnimERKN4sead14SafeStringBaseIcEE"
#define A_CLEAR_UPPER "_ZN14PlayerAnimator18clearUpperBodyAnimEv"
#define A_BLEND       "_ZN14PlayerAnimator14setBlendWeightEffffff"
#define A_RATE        "_ZN14PlayerAnimator11setAnimRateEf"
void coop_player_install(void) {                           /* boot.c, before modapi_load ends installing */
    InitializeCriticalSection(&g_lock);
    g_test = getenv("SMO_PUPPET_TEST") && getenv("SMO_PUPPET_TEST")[0] == '1';
    g_no_tags = getenv("SMO_NAME_TAGS") && getenv("SMO_NAME_TAGS")[0] == '0';
    g_lock_ready = 1;
    G.new_ = modapi_symbol("_Znwm");
    G.actor_ctor = modapi_symbol("_ZN2al9LiveActorC1EPKc");
    G.init_model = modapi_symbol("_ZN14PlayerFunction19initMarioModelActorEPN2al9LiveActorERKNS0_13ActorInitInfoEPKcS7_PNS0_11AudioKeeperEb");
    G.alive = modapi_symbol("_ZN2al9LiveActor14makeActorAliveEv");
    G.get_trans = modapi_symbol("_ZN2al8getTransEPKNS_9LiveActorE");
    G.get_quat = modapi_symbol("_ZN2al7getQuatEPKNS_9LiveActorE");
    G.set_trans = modapi_symbol("_ZN2al15updatePoseTransEPNS_9LiveActorERKN4sead7Vector3IfEE");
    G.set_quat = modapi_symbol("_ZN2al14updatePoseQuatEPNS_9LiveActorERKN4sead4QuatIfEE");
    G.set_scale = modapi_symbol("_ZN2al8setScaleEPNS_9LiveActorERKN4sead7Vector3IfEE");
    G.get_scale = modapi_symbol("_ZN2al8getScaleEPKNS_9LiveActorE");
    G.lock_mtx = modapi_symbol("_ZNK13CapTargetInfo13makeLockOnMtxEPN4sead8Matrix34IfEE");
    G.joint_mtx = modapi_symbol("_ZN2al21getJointMtxPtrByIndexEPKNS_9LiveActorEi");
    G.joint_num = modapi_symbol("_ZN2al11getJointNumEPKNS_11ModelKeeperE");
    G.start_action = modapi_symbol("_ZN2al11startActionEPNS_9LiveActorEPKc");
    G.exist_action = modapi_symbol("_ZN2al13isExistActionEPKNS_9LiveActorEPKc");
    G.show = modapi_symbol("_ZN2al9showModelEPNS_9LiveActorE");
    G.hide = modapi_symbol("_ZN2al9hideModelEPNS_9LiveActorE");
    G.no_clip = modapi_symbol("_ZN2al18invalidateClippingEPNS_9LiveActorE");
    G.hide_hair = modapi_symbol("_ZN14PlayerFunction18hideHairVisibilityEPN2al9LiveActorE");
    G.stage_name = modapi_symbol("_ZN16GameDataFunction19getCurrentStageNameE22GameDataHolderAccessor");
    G.hack_name = modapi_symbol("_ZNK16PlayerHackKeeper18getCurrentHackNameEv");
    G.body_name = modapi_symbol("_ZN2rs22getInitPlayerModelNameERK14PlayerInitInfo");
    G.cap_name = modapi_symbol("_ZN2rs18getInitCapTypeNameERK14PlayerInitInfo");
    G.holder_ctor = modapi_symbol("_ZN17PlayerModelHolderC1Ej");
    G.reg_model = modapi_symbol("_ZN17PlayerModelHolder13registerModelEPN2al9LiveActorEPKc");
    G.format = modapi_symbol("_ZN4sead22BufferedSafeStringBaseIcE6formatEPKcz");
    G.change_model = modapi_symbol("_ZN17PlayerModelHolder11changeModelEPKc");
    G.dither = modapi_symbol("_ZN14PlayerFunction26createPlayerDitherAnimatorEPN2al9LiveActorEf");
    G.anim_ctor = modapi_symbol("_ZN14PlayerAnimatorC1EPK17PlayerModelHolderPN2al19ActorDitherAnimatorE");
    G.a_start = modapi_symbol(A_START);
    G.a_sub = modapi_symbol(A_SUB);
    G.a_end_sub = modapi_symbol(A_END_SUB);
    G.a_upper = modapi_symbol(A_UPPER);
    G.a_clear_upper = modapi_symbol(A_CLEAR_UPPER);
    G.a_blend = modapi_symbol(A_BLEND);
    G.a_rate = modapi_symbol(A_RATE);
    G.a_get_frame = modapi_symbol("_ZNK14PlayerAnimator12getAnimFrameEv");
    G.a_set_frame = modapi_symbol("_ZN14PlayerAnimator12setAnimFrameEf");
    G.a_frame = modapi_symbol("_ZN14PlayerAnimator15updateAnimFrameEv");
    G.a_model = modapi_symbol("_ZN14PlayerAnimator11updateModelEv");
    if (!G.holder_ctor || !G.reg_model || !G.format || !G.change_model || !G.dither || !G.anim_ctor || !G.a_start
        || !G.a_sub || !G.a_end_sub || !G.a_upper || !G.a_clear_upper || !G.a_blend || !G.a_rate || !G.a_frame || !G.a_model) {
        printf("coop: PlayerAnimator not found: the puppets play the main animation only\n");
        G.anim_ctor = 0;
    }
    G.cap_model = modapi_symbol("_ZN14PlayerFunction21initCapModelActorDemoEPN2al9LiveActorERKNS0_13ActorInitInfoEPKc");
    G.cap_name_fn = modapi_symbol("_ZN14PlayerFunction18createCapModelNameEPN4sead22BufferedSafeStringBaseIcEEPKc");
    G.a_get_rate = modapi_symbol("_ZNK14PlayerAnimator16getAnimFrameRateEv");
    G.a_get_weight = modapi_symbol("_ZN14PlayerAnimator14getBlendWeightEi");
    G.model_name = modapi_symbol("_ZN2al12getModelNameEPKNS_9LiveActorE");
    G.pose_tqsv = modapi_symbol("_ZN2al17initActorPoseTQSVEPNS_9LiveActorE");
    modapi_hook_name("_ZN2al12initActorSRTEPNS_9LiveActorERKNS_13ActorInitInfoE", actor_srt_hook);
    G.init_archive = modapi_symbol("_ZN2al24initActorWithArchiveNameEPNS_9LiveActorERKNS_13ActorInitInfoERKN4sead14SafeStringBaseIcEEPKc");
    G.del_effects = modapi_symbol("_ZN2al15deleteEffectAllEPNS_16IUseEffectKeeperE");
    G.effect_keeper = modapi_symbol("_ZNK2al9LiveActor15getEffectKeeperEv");
    G.no_sensors = modapi_symbol("_ZN2al20invalidateHitSensorsEPNS_9LiveActorE");
    G.a_cap_on = modapi_symbol("_ZN14PlayerAnimator10forceCapOnEv");
    G.a_cap_off = modapi_symbol("_ZN14PlayerAnimator11forceCapOffEv");
    G.get_sub = modapi_symbol("_ZN2al11getSubActorEPKNS_9LiveActorEPKc");
    G.actor_movement = modapi_symbol("_ZN2al9LiveActor8movementEv");
    G.actor_calc_anim = modapi_symbol("_ZN2al9LiveActor8calcAnimEv");
    G.bbox = modapi_symbol("_ZN2al20calcModelBoundingBoxEPN4sead9BoundBox3IfEEPKNS_9LiveActorE");
    G.is_alive = modapi_symbol("_ZN2al7isAliveEPKNS_9LiveActorE");
    G.is_hidden = modapi_symbol("_ZN2al11isHideModelEPKNS_9LiveActorE");
    G.action_name = modapi_symbol("_ZN2al13getActionNameEPKNS_9LiveActorE");
    if (!G.is_alive || !G.is_hidden || !G.action_name) G.is_alive = G.cap_model = 0;
    G.view = modapi_symbol("_ZN2al13getViewMtxPtrEPKNS_10IUseCameraEi");
    G.proj = modapi_symbol("_ZN2al19getProjectionMtxPtrEPKNS_10IUseCameraEi");
    if (!G.new_ || !G.actor_ctor || !G.init_model || !G.alive || !G.get_trans || !G.get_quat || !G.set_trans || !G.set_quat
        || !G.start_action || !G.exist_action || !G.show || !G.hide || !G.no_clip) {
        printf("coop: the game's functions for the other players were not all found: no puppets\n");
        return;
    }
    coop_set_handler(COOP_MSG_PLAYER_FIRST, on_message);
    coop_enemy_install();
    coop_world_install();
    coop_prop_install();
    modapi_hook_name("_ZN19PlayerActorHakoniwa10initPlayerERKN2al13ActorInitInfoERK14PlayerInitInfo", init_player_hook);
    modapi_hook_name("_ZN2rs18getInitCapTypeNameERK14PlayerInitInfo", init_cap_hook);
    modapi_hook_name("_ZN19PlayerActorHakoniwa8movementEv", movement_hook);
    modapi_hook_name("_ZN25PlayerHackStartShaderCtrlC1EPN2al9LiveActorEP26PlayerHackStartShaderParam", hack_shader_hook);
    modapi_hook_name("_ZN2al5Scene7endInitERKNS_13ActorInitInfoE", end_init_hook);
    modapi_hook_name(A_START, start_anim_hook);
    modapi_hook_name("_ZN14PlayerAnimator19startAnimSpinAttackERKN4sead14SafeStringBaseIcEE", start_anim_hook);
    modapi_hook_name(A_SUB, start_sub_hook);
    modapi_hook_name("_ZN14PlayerAnimator19startSubAnimOnlyAirERKN4sead14SafeStringBaseIcEE", start_sub_hook);
    modapi_hook_name(A_END_SUB, end_sub_hook);
    modapi_hook_name(A_UPPER, start_upper_hook);
    modapi_hook_name("_ZN14PlayerAnimator26startUpperBodyAnimSubPartsERKN4sead14SafeStringBaseIcEE", start_upper_hook);
    modapi_hook_name("_ZN14PlayerAnimator32startUpperBodyAnimAndHeadVisKeepERKN4sead14SafeStringBaseIcEE", start_upper_hook);
    modapi_hook_name(A_CLEAR_UPPER, clear_upper_hook);
    modapi_hook_name(A_BLEND, blend_hook);
    modapi_hook_name("_ZN14PlayerAnimator10forceCapOnEv", cap_on_hook);
    modapi_hook_name("_ZN14PlayerAnimator11forceCapOffEv", cap_off_hook);
    modapi_hook_name(A_RATE, rate_hook);
}
