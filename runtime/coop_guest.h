/* coop_guest.h - PC port: calls into the game's code from the multiplayer parts (coop_player.c, coop_enemy.c).
 * Each keeps the caller's registers, so a hook can call the game and then go on with its own Ctx. */
#ifndef COOP_GUEST_H
#define COOP_GUEST_H
#include <stdint.h>
#include <string.h>
#include "runtime.h"

int modapi_hook_name(const char *name, void (*fn)(Ctx *c, void (*original)(Ctx *c)));   /* modapi.c */
uint64_t modapi_symbol(const char *name);
void call_guest(Ctx *c, uint64_t addr);

/* up to 4 (6) pointer arguments */
static inline uint64_t gcall(Ctx *c, uint64_t fn, uint64_t a0, uint64_t a1, uint64_t a2, uint64_t a3) {
    Ctx keep; memcpy(&keep, c, sizeof keep);
    c->x[0] = a0; c->x[1] = a1; c->x[2] = a2; c->x[3] = a3;
    call_guest(c, fn);
    uint64_t r = c->x[0];
    memcpy(c, &keep, sizeof keep);
    return r;
}
static inline uint64_t gcall6(Ctx *c, uint64_t fn, uint64_t a0, uint64_t a1, uint64_t a2, uint64_t a3, uint64_t a4, uint64_t a5) {
    Ctx keep; memcpy(&keep, c, sizeof keep);
    c->x[0] = a0; c->x[1] = a1; c->x[2] = a2; c->x[3] = a3; c->x[4] = a4; c->x[5] = a5;
    call_guest(c, fn);
    uint64_t r = c->x[0];
    memcpy(c, &keep, sizeof keep);
    return r;
}
static inline uint64_t gcall_f(Ctx *c, uint64_t fn, uint64_t a0, const float *f, int n) {   /* this + n floats */
    Ctx keep; memcpy(&keep, c, sizeof keep);
    c->x[0] = a0;
    for (int i = 0; i < n; i++) { memset(&c->v[i], 0, sizeof c->v[i]); c->v[i].f[0] = f[i]; }
    call_guest(c, fn);
    uint64_t r = c->x[0];
    memcpy(c, &keep, sizeof keep);
    return r;
}
static inline float gcall_rf(Ctx *c, uint64_t fn, uint64_t a0) {   /* float f(this) */
    Ctx keep; memcpy(&keep, c, sizeof keep);
    c->x[0] = a0;
    call_guest(c, fn);
    float r = c->v[0].f[0];
    memcpy(c, &keep, sizeof keep);
    return r;
}

/* coop_player.c for coop_enemy.c */
uint64_t coop_player_local(int what);        /* 0 the player (PlayerActorHakoniwa), 1 its HackCap, 2 the captured actor */
void coop_player_stage_gone(void);           /* a new stage loads */
int coop_player_near(uint64_t *ids, float (*pos)[3], int max);   /* the other players in this stage: id, position */
/* coop_enemy.c */
int coop_player_making(void);
void coop_enemy_install(void);
void coop_enemy_register(Ctx *c, uint64_t actor);   /* an enemy that can be captured is being made */
void coop_enemy_stage_made(Ctx *c);                 /* al::Scene::endInit: the stage's list is complete */
void coop_enemy_stage_gone(void);                   /* a new stage is being made: the old one's actors are gone */
void coop_enemy_take(uint64_t actor);               /* this game runs the enemy from now on (the test Goomba) */
void coop_enemy_tick(Ctx *c);                       /* every frame, from the player's movement */
void coop_enemy_message(uint64_t from, int type, const uint8_t *data, uint32_t size);   /* network thread */
int  coop_enemy_index(uint64_t actor);
uint64_t coop_enemy_actor(int i);                   /* the shared enemy of that number, 0 = none */
/* coop_prop.c */
void coop_prop_install(void);
void coop_prop_scene_begin(void);
void coop_prop_make(Ctx *c, uint64_t info, int puppets);
int  coop_prop_puppet(Ctx *c, int r, const char *name, const float *pos, const float *quat);
int  coop_prop_hit(int r, const float *quat, const float *a, const float *b);
int  coop_prop_own(Ctx *c, uint64_t player, const float *pos, const float *quat, char *name, size_t cap);
int  coop_watch_tick(Ctx *c, uint64_t player);
/* coop_world.c */
void coop_world_install(void);
extern uint64_t g_coop_scene;
void coop_world_pick_offline(Ctx *c, const char *my_stage);
void coop_world_scene_begin(void);                  /* StageScene::init */
void coop_world_tick(Ctx *c, const char *my_stage); /* every frame, from the player's movement, online */
int coop_world_current(Ctx *c);                     /* the kingdom the player is in (-1 unknown): for discord_rpc.c */
void coop_world_message(uint64_t from, int type, const uint8_t *data, uint32_t size);   /* network thread */              /* the enemy's index in the stage's list, -1 = not listed */
#endif
