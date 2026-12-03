/* engine_interp.c - PC port: more rendered pictures than logic steps (docs/INTERPOLATION.md), step 1.
 *
 * SMO_ENGINE_HZ=<rate> (e.g. 144): the display clock (display.c) runs at that rate, so the game's loop
 * (al::GameFrameworkNx::procFrame_) runs that often: present, logic, draw. The logic step itself,
 * sead::GameFrameworkNx::procCalc_, is replaced here: it runs only when 1/60 s has passed by the wall clock, so the game
 * keeps its speed of 60 steps a second; in the frames in between the game only draws what it has. At most one step per
 * frame (a PC slower than 60 pictures a second plays slower, as without this).
 *
 * Step 1 draws the same state again (no blending yet); step 2 blends the camera between the last two steps.
 */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <windows.h>
#include "runtime.h"
#include "hostrt.h"
#include "gfx_options.h"

int modapi_replace(uint64_t addr, void (*fn)(Ctx *));      /* modapi.c */
void modapi_begin_install(void);
void (*hostrt_lifted_fn(uint64_t addr))(Ctx *);           /* hostrt.c */

static void (*g_calc_orig)(Ctx *);
static LONGLONG g_freq, g_period, g_due;
static volatile LONG64 g_steps, g_frames;
static double g_hz;

double engine_interp_hz(void) { return g_hz; }                  /* display.c: the clock's rate (0 = off) */
long long engine_interp_steps(void) { return g_steps; }

/* A function of main by its symbol. 1.0.0's main carries its symbols; an update's (1.4.1) has them stripped, and its
 * names come from tools/port/match_symbols.py (scripts/setup.py step "names"): functions/symbol_map.tsv in the build
 * folder (one up from the exe's), lines "symbol <tab> module-relative address (hex) <tab> how it was found". */
static char *g_map;
static uint64_t mapped_symbol(const char *name) {
    static int loaded;
    if (!loaded) {
        loaded = 1;
        char path[MAX_PATH];
        DWORD n = GetModuleFileNameA(NULL, path, MAX_PATH);
        while (n && path[n - 1] != '\\') n--;
        if (n && n + 32 < MAX_PATH) {
            snprintf(path + n, MAX_PATH - n, "..\\functions\\symbol_map.tsv");
            FILE *f = fopen(path, "rb");
            if (f) {
                fseek(f, 0, SEEK_END); long len = ftell(f); fseek(f, 0, SEEK_SET);
                g_map = malloc((size_t)len + 2);
                if (g_map) { size_t got = fread(g_map, 1, (size_t)len, f); g_map[got] = 0; }
                fclose(f);
            }
        }
    }
    if (!g_map) return 0;
    size_t nl = strlen(name);
    for (const char *p = g_map; *p; ) {
        if (!strncmp(p, name, nl) && p[nl] == '\t') return GUEST_BASE + strtoull(p + nl + 1, NULL, 16);
        p = strchr(p, '\n');
        if (!p) break;
        p++;
    }
    return 0;
}
static uint64_t main_symbol(const char *name) {
    for (int i = 0; i < dyn_sym_count; i++)
        if (dyn_syms[i].defined && !strcmp(dyn_syms[i].name, name)) return GUEST_BASE + dyn_syms[i].value;
    return mapped_symbol(name);
}

/* ---- step 2: the camera. sead::LookAtCamera::doUpdateMatrix(this, Matrix34 *out) is how the game turns a camera's
 * position (+0x38), look-at (+0x44) and up (+0x50) into its view matrix. Every camera it updates during a logic step is
 * noted with its last two states; before each draw it is set between them (by the time passed since the step), its
 * matrix made again, and after the draw both are put back. A jump larger than CUT units (a cut, a teleport) is shown
 * as it is. The camera is shown one step late in this mode (it blends from the step before to the last one). */
#define MAXCAMS 8
#define CUT 600.0f
typedef struct { uint64_t cam, out; float prev[9], cur[9]; LONG64 step; int have_prev; } CamRec;
static CamRec g_cams[MAXCAMS];
static int g_ncams, g_in_calc, g_cam_on = 1;
static void (*g_cam_orig)(Ctx *), (*g_draw_orig)(Ctx *);
static int g_in_draw;
static float g_alpha = -1;                                     /* this draw's place between the last two steps (-1: none) */
static LONGLONG g_step_at;                                   /* when the last logic step was due (its place on the clock) */
static double g_shown_c = -1;                                /* SMO_ENGINE_PACE: the game time this picture shows (steps) */
static int g_tp = -1;                                        /* SMO_ENGINE_TRACEPOS=<first frame>: positions per picture for 300 frames */
static int tp_on(void) { if (g_tp < 0) { const char *e = getenv("SMO_ENGINE_TRACEPOS"); g_tp = e ? atoi(e) : 0; } return g_tp > 0 && g_frames >= g_tp && g_frames < g_tp + 300; }
static uint64_t g_tp_ctrl; static float g_tp_best; static LONG64 g_tp_pick = -1;
static uint64_t g_fw;                                         /* al::GameFrameworkNx (procFrame_'s this) */
static LONGLONG g_frame_t;                                   /* this frame's time: its refresh on the display clock's grid */
LONGLONG display_refresh_time(void);                         /* display.c */
static volatile LONG64 g_blended, g_extra, g_calc_frame = -1;
static void (*g_dta_calc)(Ctx *);                              /* agl::utl::DynamicTextureAllocator::calc */
static uint64_t g_dta_inst;                                    /* ...::sInstance (a pointer to the allocator) */

static void cam_update(Ctx *c) {                               /* replaces sead::LookAtCamera::doUpdateMatrix */
    if (g_in_calc) {
        uint64_t cam = c->x[0];
        CamRec *r = NULL;
        for (int i = 0; i < g_ncams; i++) if (g_cams[i].cam == cam) r = &g_cams[i];
        if (!r && g_ncams < MAXCAMS) { r = &g_cams[g_ncams++]; memset(r, 0, sizeof *r); r->cam = cam; r->step = -1; }
        if (r) {
            float s[9];
            memcpy(s, (void *)(uintptr_t)(cam + 0x38), sizeof s);
            if (r->step != g_steps) {                          /* the first update of this step: the old state becomes "prev" */
                r->have_prev = r->step == g_steps - 1;
                memcpy(r->prev, r->cur, sizeof s);
                r->step = g_steps;
            }
            memcpy(r->cur, s, sizeof s);                       /* the last update within the step counts */
            r->out = c->x[1];
        }
    }
    g_cam_orig(c);
}

static void cam_matrix(Ctx *c, CamRec *r) {                    /* the camera's matrix from its current fields */
    uint64_t x0 = c->x[0], x1 = c->x[1];
    c->x[0] = r->cam; c->x[1] = r->out;
    g_cam_orig(c);
    c->x[0] = x0; c->x[1] = x1;
}

/* ---- step 3: objects and bones. al::ModelCtrl::updateModelDrawBuffer(this, bufferIndex) is the draw-time upload of a
 * model: while its counter +0x15c is above 0 (the logic step sets it) it runs nn::g3d::ModelObj::CalculateSkeleton /
 * Shape / Material, which build the GPU matrices from the SkeletonObj's bone world matrices (ModelObj +0x38 ->
 * SkeletonObj; +0x20 the world matrices, 64 bytes a bone; ResSkeleton +0x4e / +0x50 the smooth and rigid matrix
 * counts, the world array as long as the bones: ResSkeleton +0x4c). The bone world matrices already hold the model's
 * place in the world, so blending them moves skinned and rigid parts alike. Per model the last two steps' matrices are
 * kept; every picture writes the blend (the same "a" as the camera), forces the upload and puts the step's own back.
 * A jump (more than CUT units in any value: a teleport, a respawn), a new model or a changed bone count: no blending. */
#define MAXMODELS 8192
#define MAXACTIVE 2048
typedef struct { uint64_t ctrl, world, idx, idx_ptr; LONG64 step; int n, have_prev; float *prev, *cur; } MdlRec;
static MdlRec g_mdl[MAXMODELS];
static MdlRec *g_active[MAXACTIVE];                            /* the models the last logic step uploaded */
static int g_nactive;
static LONG64 g_active_step = -1;
static int g_obj_on = 1;
static DWORD g_exc;
static uint64_t g_exc_at, g_exc_addr;                                /* the upload's index = framework index ^ this (seen in the step) */
static void (*g_mdb_orig)(Ctx *);
static volatile LONG64 g_mdb_calls, g_mdb_blended;
static MdlRec *mdl_rec(uint64_t ctrl) {
    uint32_t h = (uint32_t)((ctrl >> 4) * 2654435761u) % MAXMODELS;
    for (int k = 0; k < MAXMODELS; k++) {
        MdlRec *r = &g_mdl[(h + k) % MAXMODELS];
        if (r->ctrl == ctrl) return r;
        if (!r->ctrl) { r->ctrl = ctrl; r->step = -1; return r; }
    }
    return NULL;
}
/* The game calls updateModelDrawBuffer inside the logic step (procCalc_), not in the draw: so it runs once per step,
 * and a blend written there would stay for all the pictures of that step. Here it only notes the step's matrices, the
 * buffer index and the model; the blended uploads happen before every draw (mdl_upload_blended). */
static void mdb_hook(Ctx *c) {                                 /* replaces al::ModelCtrl::updateModelDrawBuffer */
    uint64_t ctrl = c->x[0];
    InterlockedIncrement64(&g_mdb_calls);
    uint64_t world = 0;
    int n = 0;
    __try {
        uint64_t mo = rd64(ctrl), sk = mo ? rd64(mo + 0x38) : 0, res = sk ? rd64(sk) : 0;
        world = sk ? rd64(sk + 0x20) : 0;
        n = res ? *(volatile uint16_t *)(uintptr_t)(res + 0x4c) : 0;
    } __except (1) { world = 0; }
    MdlRec *r = (g_obj_on && world && n > 0 && n <= 1024) ? mdl_rec(ctrl) : NULL;
    if (r) {
        size_t bytes = (size_t)n * 64;
        if (r->n != n) { free(r->prev); free(r->cur); r->prev = malloc(bytes); r->cur = malloc(bytes); r->n = n; r->have_prev = 0; r->step = -1; }
        if (r->prev && r->cur && r->step != g_steps) {         /* the first upload in a new step: its matrices are "cur" */
            r->have_prev = r->step == g_steps - 1;
            memcpy(r->prev, r->cur, bytes);
            __try { memcpy(r->cur, (void *)(uintptr_t)world, bytes); r->step = g_steps; } __except (1) { r->have_prev = 0; }
            r->world = world;
            r->idx = c->x[1];
            /* The index is the model drawer's GPU buffer index, read by the caller (a ModelDrawer's update loop, the
             * drawer in its x19) from drawer+0x28 -> +4. Noted so the draw can upload into the index it will read. */
            r->idx_ptr = 0;
            __try {
                uint64_t p = rd64(c->x[19] + 0x28);
                if (p && rd32(p + 4) == (uint32_t)c->x[1]) r->idx_ptr = p + 4;
            } __except (1) { }
            if (g_active_step != g_steps) { g_nactive = 0; g_active_step = g_steps; }
            if (r->step == g_steps && g_nactive < MAXACTIVE) g_active[g_nactive++] = r;
        }
    }
    g_mdb_orig(c);
}
/* Before every draw: every model the last step uploaded is uploaded again with its bone matrices blended between the
 * last two steps (the same "a" as the camera), into the same buffer index, and its own matrices and counter put back. */
int nvn_render_barrier(void);                                  /* nvn_gl.c */

/* ---- step 4: effects. The game advances every effect set once per logic step: nn::vfx::System::Calculate(set,
 * frameRate, swap mode) from al::EffectSystem, frameRate 1.0 (0 while paused). nn::vfx takes the frame rate as a
 * fraction of a frame, so here each set is advanced only up to the game time the picture shows (the same "one step
 * behind plus a" as the camera and the models): in the step by the part up to its picture, in every picture
 * without a step by the part since the picture before. Over a step the parts add up to the game's own 1.0, so effects
 * keep their speed; they move at the display's rate. SMO_ENGINE_EFFECTS=0 turns this off. */
#define MAXSETS 1024
typedef struct { uint64_t sys, set; float rate; uint32_t mode; double at; LONG64 step; } FxRec;
static FxRec g_fx[MAXSETS];
static int g_nfx, g_fx_on = 1;
static void (*g_fx_orig)(Ctx *);
static volatile LONG64 g_fx_calls, g_fx_extra;
static double shown_time(void) {                               /* the game time this frame shows, in steps */
    double a = g_step_at ? (double)(g_frame_t - g_step_at) / (double)g_period : 1.0;
    if (a < 0) a = 0;
    if (a > 1) a = 1;
    return (double)g_steps - 1 + a;
}
static void fx_hook(Ctx *c) {                                  /* replaces nn::vfx::System::Calculate(EmitterSet *, float, BufferSwapMode) */
    InterlockedIncrement64(&g_fx_calls);
    if (!g_fx_on || !g_in_calc) { g_fx_orig(c); return; }
    uint64_t set = c->x[1];
    FxRec *r = NULL;
    for (int i = 0; i < g_nfx; i++) if (g_fx[i].set == set) { r = &g_fx[i]; break; }
    if (!r) {
        for (int i = 0; i < g_nfx; i++) if (g_fx[i].step < g_steps - 1) { r = &g_fx[i]; break; }     /* a slot not used since */
        if (!r && g_nfx < MAXSETS) r = &g_fx[g_nfx++];
        if (!r) { g_fx_orig(c); return; }
        r->set = set; r->at = (double)g_steps - 1;              /* new: as if it had been advanced to the step before */
    } else if (r->step != g_steps - 1) r->at = (double)g_steps - 1;                       /* skipped a step: start over */
    double now = shown_time(), part = now - r->at;
    if (part < 0) part = 0;
    if (part > 1.5) part = 1.5;
    r->sys = c->x[0]; r->rate = c->v[0].f[0]; r->mode = (uint32_t)c->x[2]; r->step = g_steps;
    r->at = now;
    c->v[0].f[0] = (float)(r->rate * part);
    g_fx_orig(c);
}
static void fx_advance(Ctx *c) {                               /* a picture without a step: every set of the last step up to its time */
    if (!g_fx_on || !g_fx_orig) return;
    double now = shown_time();
    for (int i = 0; i < g_nfx; i++) {
        FxRec *r = &g_fx[i];
        if (r->step != g_steps || r->rate == 0) continue;
        double part = now - r->at;
        if (part <= 0.001) continue;
        r->at = now;
        c->x[0] = r->sys; c->x[1] = r->set; c->x[2] = r->mode; c->v[0].f[0] = (float)(r->rate * part);
        __try { g_fx_orig(c); InterlockedIncrement64(&g_fx_extra); } __except (1) { r->step = -1; }
    }
}
static int g_no_barrier;                                       /* SMO_ENGINE_BARRIER=0: for comparison */
static LONG64 g_wait_n, g_wait_t;
static void mdl_upload_blended(Ctx *c, float a) {
    if (a < 0) return;
    Ctx saved_ctx = *c;                                        /* the calls below change registers, vector ones too */
    uint64_t saved[sizeof c->x / sizeof c->x[0]];
    memcpy(saved, c->x, sizeof saved);
    /* The model buffers (one of three, chosen per logic step) are read when the render thread replays the submitted
     * commands, which runs behind the game (nvn_gl.c, asynchronous submit). The game writes a buffer only once per step
     * and reuses it three steps later; a picture without a step writes the same buffer as the picture before, whose
     * commands may not have run yet: they would then show this picture's blend (models jumping ahead and back). So
     * wait for them first. A picture with a step writes the step's new buffer, which nothing pending reads. */
    if (g_calc_frame != g_frames && !g_no_barrier) { LARGE_INTEGER t0, t1; QueryPerformanceCounter(&t0); if (nvn_render_barrier()) { QueryPerformanceCounter(&t1); g_wait_n++; g_wait_t += t1.QuadPart - t0.QuadPart; } }
    if (g_calc_frame != g_frames) fx_advance(c);
    if (!g_obj_on || g_active_step != g_steps || !g_nactive) { *c = saved_ctx; return; }
    for (int i = 0; i < g_nactive; i++) {
        MdlRec *r = g_active[i];
        if (!r->have_prev || r->step != g_steps) continue;
        size_t m = (size_t)r->n * 16;
        int blend = 1;
        for (size_t k = 0; k < m; k++) { float d = r->cur[k] - r->prev[k]; if (d > CUT || d < -CUT) { blend = 0; break; } }
        if (!blend) continue;                                  /* a jump: the step's own upload stands */
        if (tp_on() && !g_tp_ctrl) {                           /* trace: lock on the model that moves most */
            float d = fabsf(r->cur[3] - r->prev[3]) + fabsf(r->cur[7] - r->prev[7]) + fabsf(r->cur[11] - r->prev[11]) + fabsf(r->cur[12] - r->prev[12]) + fabsf(r->cur[13] - r->prev[13]) + fabsf(r->cur[14] - r->prev[14]);
            if (d > g_tp_best && d < 100) { g_tp_best = d; g_tp_ctrl = r->ctrl; }
        }
        uint64_t idx = r->idx;
        if (r->idx_ptr) __try { idx = rd32(r->idx_ptr); } __except (1) { }
        __try {
            float *w = (float *)(uintptr_t)r->world;
            for (size_t k = 0; k < m; k++) w[k] = r->prev[k] + (r->cur[k] - r->prev[k]) * a;
            if (tp_on() && r->ctrl == g_tp_ctrl)
                printf("pos: model frame %lld step %lld a %.3f shown %.3f %.3f %.3f | %.3f %.3f %.3f world %llx%c", (long long)g_frames, (long long)g_steps, a, w[3], w[7], w[11], w[12], w[13], w[14], (unsigned long long)r->world, 10);
            uint32_t cnt = rd32(r->ctrl + 0x15c);
            if (!cnt) wr32(r->ctrl + 0x15c, 1);
            idx = r->idx;
            c->x[0] = r->ctrl; c->x[1] = idx;
            g_mdb_orig(c);
            wr32(r->ctrl + 0x15c, cnt);
            memcpy(w, r->cur, m * 4);                          /* the logic's state back */
            InterlockedIncrement64(&g_mdb_blended);
        } __except (g_exc = GetExceptionCode(), g_exc_at = (uint64_t)(GetExceptionInformation())->ExceptionRecord->ExceptionAddress, g_exc_addr = (GetExceptionInformation())->ExceptionRecord->ExceptionInformation[1], 1) {
            r->have_prev = 0;
            static volatile LONG said;
            if (InterlockedIncrement(&said) <= 5) printf("engine interpolation: blended upload failed (exception %#lx at %llx, address %llx), model %llx index %llu, frame %lld, lr %llx%c", g_exc, (unsigned long long)g_exc_at, (unsigned long long)g_exc_addr, (unsigned long long)r->ctrl, (unsigned long long)idx, (long long)g_frames, (unsigned long long)c->x[30], 10);
        }
    }
    memcpy(c->x, saved, sizeof saved);
    *c = saved_ctx;
    if (tp_on()) { int hp = 0; for (int i = 0; i < g_nactive; i++) hp += g_active[i]->have_prev; printf("pos: upload frame %lld active %d with prev %d%c", (long long)g_frames, g_nactive, hp, 10); }
}

/* al::LiveActorKit::preDrawGraphics(this): noted for every kit that prepares its draw in a logic step (a scene's 3D
 * world; layouts and demo scenes have kits of their own) */
#define MAXKITS 4
static uint64_t g_kits[MAXKITS];
static int g_nkits;
static LONG64 g_kits_step = -1;
static void (*g_kit_pre)(Ctx *);
static void kit_pre(Ctx *c) {
    if (g_in_calc) {
        if (g_kits_step != g_steps) { g_nkits = 0; g_kits_step = g_steps; }
        int seen = 0;
        for (int i = 0; i < g_nkits; i++) seen |= g_kits[i] == c->x[0];
        if (!seen && g_nkits < MAXKITS) g_kits[g_nkits++] = c->x[0];
    }
    g_kit_pre(c);
}

static void draw_wrap(Ctx *c) {                                /* replaces al::GameFrameworkNx::procDraw_ */
    CamRec *set[MAXCAMS];
    int n = 0;
    float a = -1;                                              /* where between the last two steps this picture is */
    if (g_step_at) {
        /* By the frame's refresh and the step's due time, both on exact grids: the picture's game time then advances
         * by exactly 60/rate steps from picture to picture. (Before: the clock read at the draw and the step's actual
         * frame, which jitter by up to a refresh and by the logic's duration: a visible jump at every step.) */
        a = (float)((double)(g_frame_t - g_step_at) / (double)g_period);
        if (a < 0) a = 0;
        if (a > 1) a = 1;
    }
    g_alpha = a;
    g_shown_c = a >= 0 ? (double)g_steps - 1 + a : -1;
    if (g_cam_on && a >= 0) {
        for (int i = 0; i < g_ncams; i++) {
            CamRec *r = &g_cams[i];
            if (r->step != g_steps || !r->have_prev || !r->out) continue;          /* not moved in the last step */
            float dp = 0, da = 0;
            for (int k = 0; k < 3; k++) { dp += (r->cur[k] - r->prev[k]) * (r->cur[k] - r->prev[k]); da += (r->cur[3 + k] - r->prev[3 + k]) * (r->cur[3 + k] - r->prev[3 + k]); }
            if (dp > CUT * CUT || da > CUT * CUT) continue;                       /* a cut: no blending */
            float b[9];
            for (int k = 0; k < 9; k++) b[k] = r->prev[k] + (r->cur[k] - r->prev[k]) * a;
            float ul = b[6] * b[6] + b[7] * b[7] + b[8] * b[8];
            if (ul > 1e-6f) { float inv = 1.0f / sqrtf(ul); b[6] *= inv; b[7] *= inv; b[8] *= inv; } else memcpy(b + 6, r->cur + 6, 12);
            __try { memcpy((void *)(uintptr_t)(r->cam + 0x38), b, sizeof b); cam_matrix(c, r); set[n++] = r; }
            __except (1) { r->out = 0; }
        }
        if (n) InterlockedIncrement64(&g_blended);
    }
    if (g_kit_pre && (g_calc_frame != g_frames || n)) {
        /* the scene's draw preparation again: al::LiveActorKit::preDrawGraphics -> al::GraphicsSystemInfo::
         * preDrawGraphics(SceneCameraInfo): takes the camera into the draw data (ViewInfo::setFromSceneCameraInfo, the
         * uniform blocks) and gives back what the last draw borrowed (ShadowDirector::preDrawGraphics ->
         * DepthShadowDrawer::cleanupDepthShadow: the "shadow_map_depth" every draw takes in allocAndDrawToDepthShadow).
         * The game runs it once per logic step; a picture without a step needs it too (else one shadow map leaks per
         * picture and the allocator runs dry), and with the camera blended it brings the blended camera into the draw. */
        uint64_t x0 = c->x[0];
        for (int i = 0; i < g_nkits; i++) { c->x[0] = g_kits[i]; __try { g_kit_pre(c); } __except (1) { g_kits[i] = 0; } }
        c->x[0] = x0;
        if (g_calc_frame != g_frames) InterlockedIncrement64(&g_extra);
    }
    if (g_calc_frame != g_frames && g_dta_inst) {
        static int mode = -1;                                  /* SMO_ENGINE_DTA=calc | clear: the earlier tries, for comparison */
        if (mode < 0) { const char *m = getenv("SMO_ENGINE_DTA"); mode = !m ? 0 : !_stricmp(m, "calc") ? 1 : !_stricmp(m, "clear") ? 2 : 0; }
        uint64_t inst = 0;
        __try { inst = rd64(g_dta_inst); } __except (1) { inst = 0; }
        if (inst && mode == 1 && g_dta_calc) { uint64_t x0 = c->x[0]; c->x[0] = inst; g_dta_calc(c); c->x[0] = x0; }
        if (inst && mode == 2) { __try { wr32(inst + 0x28, rd32(inst + 0x28) & ~0x4000u); } __except (1) { } }
    }
    if (tp_on()) {
        float cx = 0, cz = 0;
        for (int i = 0; i < n; i++) printf("pos: cam %d (%llx) shown x %.3f z %.3f  prev x %.3f cur x %.3f%c", i, (unsigned long long)set[i]->cam, *(float *)(uintptr_t)(set[i]->cam + 0x38), *(float *)(uintptr_t)(set[i]->cam + 0x40), set[i]->prev[0], set[i]->cur[0], 10);
        LARGE_INTEGER q; QueryPerformanceCounter(&q);
        printf("pos: draw  frame %lld step %lld a %.3f calcframe %d cams %d cam0 x %.3f z %.3f thr %lu t %.3f%c", (long long)g_frames, (long long)g_steps, a,
               g_calc_frame == g_frames, n, cx, cz, GetCurrentThreadId(), (double)q.QuadPart * 1000.0 / (double)g_freq, 10);
    }
    if (tp_on() && g_nactive) { int np = 0; uint32_t v0 = 99, s0 = 99; for (int i = 0; i < g_nactive; i++) if (g_active[i]->idx_ptr) { if (!np) { v0 = rd32(g_active[i]->idx_ptr); s0 = (uint32_t)g_active[i]->idx; } np++; }
        { int distinct = 0; uint64_t seen[16]; for (int i = 0; i < g_nactive; i++) { uint64_t q = g_active[i]->idx_ptr; int f = 0; for (int j = 0; j < distinct; j++) f |= seen[j] == q; if (!f && distinct < 16) seen[distinct++] = q; }
          printf("pos: buffer index frame %lld: %u, at the step %u, %d of %d models with a pointer, %d distinct, word before %u, words after %u %u (step frame %d)%c", (long long)g_frames, v0, s0, np, g_nactive, distinct, g_nactive ? rd32(g_active[0]->idx_ptr - 4) : 0, g_nactive ? rd32(g_active[0]->idx_ptr + 4) : 0, g_nactive ? rd32(g_active[0]->idx_ptr + 8) : 0, g_calc_frame == g_frames, 10); } }
    mdl_upload_blended(c, a);
    g_in_draw = 1; g_draw_orig(c); g_in_draw = 0;
    if (tp_on()) { LARGE_INTEGER q; QueryPerformanceCounter(&q); printf("pos: draw end t %.3f%c", (double)q.QuadPart * 1000.0 / (double)g_freq, 10); }
    for (int i = 0; i < n; i++) {                              /* the logic's state back */
        __try { memcpy((void *)(uintptr_t)(set[i]->cam + 0x38), set[i]->cur, sizeof set[i]->cur); cam_matrix(c, set[i]); }
        __except (1) { set[i]->out = 0; }
    }
}

/* Whether this frame is a logic step is decided at its start, in sead::TaskMgr::afterCalc (procFrame_ calls it first):
 * afterCalc creates and removes tasks (a new scene), and a new task must get its logic step before it is drawn, as in
 * the game's own order afterCalc -> procCalc_ -> procDraw_. Frames that are not a step skip both. */
static void (*g_after_orig)(Ctx *);
static int g_do_step;
static LONGLONG g_now;
static int step_due(void) {
    LONGLONG t = display_refresh_time();
    if (!t) { LARGE_INTEGER now; QueryPerformanceCounter(&now); t = now.QuadPart; }
    {   /* TEST ONLY, SMO_ENGINE_VCLOCK=1: every frame is exactly 1/rate later than the one before, however long it took
         * (so saved pictures show what a PC holding the rate would show, even when saving them slows the game) */
        static int vc = -1; static LONGLONG v0, f0;            /* SMO_ENGINE_VCLOCK=<first frame> */
        if (vc < 0) { const char *e = getenv("SMO_ENGINE_VCLOCK"); vc = e ? atoi(e) : 0; }
        if (vc > 0 && g_frames >= vc) { if (!v0) { v0 = t; f0 = g_frames; } t = v0 + (LONGLONG)((double)(g_frames - f0) * (double)g_freq / g_hz); }
    }
    g_frame_t = t;
    if (!g_due) g_due = t;
    if (t < g_due) return 0;                                   /* not yet 1/60 s since the last step: draw only */
    g_now = g_due;                                             /* the step's place: when it was due, not this frame's */
    g_due += g_period;
    if (t - g_due > 3 * g_period) { g_now = t; g_due = t + g_period; }     /* fell behind (loading, a stall): no catching up */
    return 1;
}

/* SMO_ENGINE_PACE=1: how evenly the game time advances against the time the pictures are handed to the window.
 * Per presented picture: the game time it shows (steps) and when it was presented; the report is the mean and the
 * largest difference between the two advances from picture to picture, in ms (0 = perfectly even). */
void engine_interp_shown(LONGLONG t) {
    static int on = -1;
    static double last_c; static LONGLONG last_t; static double sum, mx; static long cnt, jumps;
    if (on < 0) on = getenv("SMO_ENGINE_PACE") != NULL;
    if (!on || g_hz <= 0 || g_shown_c < 0) return;
    if (last_t) {
        double dc = (g_shown_c - last_c) * 1000.0 / 60.0, dt = (double)(t - last_t) * 1000.0 / (double)g_freq;
        { static long raw; static int rawmode = -1; if (rawmode < 0) { const char *e = getenv("SMO_ENGINE_PACE"); rawmode = e && atoi(e) >= 2; }
          if (rawmode && ++raw > 9000 && raw <= 9400) printf("engine pace raw: steps %.3f game +%.2f ms present +%.2f ms%c", g_shown_c, dc, dt, 10); }
        if (dt < 100 && dc >= 0 && dc < 100) { double e = fabs(dc - dt); sum += e; if (e > mx) mx = e; if (e > 3) jumps++; cnt++; }
        if (cnt >= 1000) { static LONG64 wn0, wt0; printf("engine pace: %ld pictures: game time vs present time per picture: mean %.2f ms, max %.2f ms, %ld over 3 ms; waited for the render thread %lld times, %.2f ms each%c", cnt, sum / cnt, mx, jumps, (long long)(g_wait_n - wn0), g_wait_n > wn0 ? (double)(g_wait_t - wt0) * 1000.0 / (double)g_freq / (double)(g_wait_n - wn0) : 0.0, 10); wn0 = g_wait_n; wt0 = g_wait_t; sum = mx = 0; cnt = jumps = 0; }
    }
    last_c = g_shown_c; last_t = t;
}
/* al::GameFrameworkNx::procFrame_: the frame decides here whether it is a logic step. procFrame_ flips its buffer index
 * (this+0x250, 0/1) after every frame, and the logic step writes its GPU data into buffer[index]; a picture without a
 * step must draw from the buffer the last step wrote, so before such a frame the index is set back to that one (the
 * game waits for the GPU at the end of every frame, so recording into the same buffer again is safe). */
static void (*g_frame_orig)(Ctx *);

static int g_frame_hooked;
static void tma_report(void);
static void (*g_tma_alloc_orig)(Ctx *);
static void frame_wrap(Ctx *c) {
    uint64_t self = c->x[0];
    InterlockedIncrement64(&g_frames);
    if (g_tma_alloc_orig) tma_report();
    g_do_step = step_due();
    g_fw = self;
    /* The buffer index (this+0x250) is left to alternate as the game does. Setting it back to the step's index in a
     * picture without a step (round 2) made the game present an old picture again and draw with mismatched buffers
     * (dark, shadowed scenes): the models are uploaded into the index the picture draws with instead. */
    g_frame_orig(c);
}

static void after_gate(Ctx *c) {                               /* replaces sead::TaskMgr::afterCalc */
    if (!g_frame_hooked) { InterlockedIncrement64(&g_frames); g_do_step = step_due(); }
    if (g_do_step) g_after_orig(c);
}

static void calc_gate(Ctx *c) {
    LARGE_INTEGER now;
    if (!g_after_orig && !g_frame_hooked) { InterlockedIncrement64(&g_frames); g_do_step = step_due(); }     /* neither hooked */
    if (!g_do_step) return;
    g_do_step = 0;
    now.QuadPart = g_now;
    InterlockedIncrement64(&g_steps);
    g_calc_frame = g_frames;
    g_step_at = now.QuadPart;
    g_in_calc = 1;
    if (tp_on()) { LARGE_INTEGER q; QueryPerformanceCounter(&q); printf("pos: calc  frame %lld step %lld thr %lu t %.3f%c", (long long)g_frames, (long long)g_steps, GetCurrentThreadId(), (double)q.QuadPart * 1000.0 / (double)g_freq, 10); }
    g_calc_orig(c);
    g_in_calc = 0;
    if (tp_on()) { LARGE_INTEGER q; QueryPerformanceCounter(&q); printf("pos: calc end t %.3f%c", (double)q.QuadPart * 1000.0 / (double)g_freq, 10); }
}

/* agl::utl::DynamicTextureAllocator::initialize(this, int, size, size, Heap *, Heap *): its two memory sizes are made
 * for one picture per step; extra pictures borrow more temporary textures before the old ones come free. */
static void (*g_dta_init_orig)(Ctx *);
static int g_dta_mul = 1;                                  /* SMO_ENGINE_TEXMUL: x2 and more abort the game (its heap), see docs/INTERPOLATION.md */
static void dta_init(Ctx *c) {
    printf("engine interpolation: DynamicTextureAllocator::initialize(%d, %#llx, %#llx) -> sizes x%d\n", (int)c->x[1],
           (unsigned long long)c->x[2], (unsigned long long)c->x[3], g_dta_mul);
    c->x[2] *= (uint64_t)g_dta_mul;
    c->x[3] *= (uint64_t)g_dta_mul;
    g_dta_init_orig(c);
}

/* SMO_ENGINE_TRACE=1: what agl::utl::DynamicTextureAllocator::alloc_ is asked for and returns, and when its error path
 * (dump_) runs, with the frame and whether it is an extra picture (diagnosis of the 3D-scene crash) */
static void (*g_alloc_orig)(Ctx *), (*g_dump_orig)(Ctx *);
static volatile LONG g_trace_n;

static void alloc_trace(Ctx *c) {
    uint64_t self = c->x[0], ctx = c->x[2], lr = c->x[30];
    unsigned fmt = (unsigned)c->x[4], w = (unsigned)c->x[6], h = (unsigned)c->x[7];
    char name[48] = "?";
    __try { uint64_t s = rd64(c->x[3] + 8); if (s) snprintf(name, sizeof name, "%s", (const char *)(uintptr_t)s); } __except (1) { }
    g_alloc_orig(c);
    int extra = g_calc_frame != g_frames;
    static volatile LONG extra_n;
    static volatile LONG all_n;
    if ((extra && InterlockedIncrement(&extra_n) < 120) || (!extra && InterlockedIncrement(&all_n) < 300) || !c->x[0])
        printf("dta: frame %lld step %lld %s%s alloc \"%s\" fmt %#x %ux%u from %llx -> %llx (flags %#x)\n", (long long)g_frames, (long long)g_steps,
               extra ? "EXTRA" : "step", g_in_draw ? " (draw)" : "", name, fmt, w, h, (unsigned long long)lr,
               (unsigned long long)c->x[0], self ? rd32(self + 0x28) : 0);
    (void)ctx;
}
static void (*g_calc_trace_orig)(Ctx *), (*g_free_trace_orig)(Ctx *);
static volatile LONG g_calc_n, g_free_n;
static void dta_calc_trace(Ctx *c) {
    if (InterlockedIncrement(&g_calc_n) < 60)
        printf("dta: calc() at frame %lld step %lld (%s), called from %llx\n", (long long)g_frames, (long long)g_steps,
               g_calc_frame != g_frames ? "EXTRA" : "step", (unsigned long long)c->x[30]);
    g_calc_trace_orig(c);
}
static void dta_free_trace(Ctx *c) {
    if (InterlockedIncrement(&g_free_n) < 60)
        printf("dta: free_() at frame %lld (%s%s), called from %llx\n", (long long)g_frames, g_calc_frame != g_frames ? "EXTRA" : "step",
               g_in_draw ? ", draw" : "", (unsigned long long)c->x[30]);
    g_free_trace_orig(c);
}
/* TextureMemoryAllocator::alloc / free: memory taken and given back, per kind of frame (step / extra) */
static void (*g_tma_free_orig)(Ctx *);
static volatile LONG64 g_tma_a[2], g_tma_f[2], g_tma_fail[2];
static void tma_alloc(Ctx *c) {
    int k = g_calc_frame != g_frames;
    g_tma_alloc_orig(c);
    InterlockedIncrement64(&g_tma_a[k]);
    if (!(c->x[0] & 1)) InterlockedIncrement64(&g_tma_fail[k]);     /* returns bool: success in bit 0 */
}
static void tma_free(Ctx *c) {
    InterlockedIncrement64(&g_tma_f[g_calc_frame != g_frames]);
    g_tma_free_orig(c);
}
static void tma_report(void) {
    /* the allocator's own state, read from memory (hooks miss calls the compiler inlined): entries +0xa58 (count
     * +0xa50, 0x1d0 bytes each), state +0x191 (bit 0 in use, bit 1 cached), alloc counter +0xb0c, flags +0x28 */
    static LONG64 last;
    static int prev_use = -1;
    uint64_t inst = 0;
    __try { inst = g_dta_inst ? rd64(g_dta_inst) : 0; } __except (1) { inst = 0; }
    if (!inst) return;
    int use = 0, cached = 0, n = 0;
    unsigned cnt = 0, flags = 0;
    __try {
        n = (int)rd32(inst + 0xa50);
        uint64_t arr = rd64(inst + 0xa58);
        for (int i = 0; i < n && i < 4096; i++) {
            uint8_t st = *(volatile uint8_t *)(uintptr_t)(arr + (uint64_t)i * 0x1d0 + 0x191);
            use += st & 1; cached += (st >> 1) & 1;
        }
        cnt = *(volatile uint16_t *)(uintptr_t)(inst + 0xb0c);
        flags = rd32(inst + 0x28);
    } __except (1) { return; }
    if (use != prev_use || g_frames - last >= 300) {
        if (g_frames - last >= 300 || use > prev_use + 2 || use < prev_use - 2)
        {
            printf("tma: frame %lld step %lld (%s): entries %d, in use %d, cached %d, alloc counter %u, flags %#x | cameras %d, blended draws %lld, kits %d, extra %lld, model uploads %lld blended %lld\n",
                   (long long)g_frames, (long long)g_steps, g_do_step ? "step" : "EXTRA", n, use, cached, cnt, flags, g_ncams, (long long)g_blended,
                   g_nkits, (long long)g_extra, (long long)g_mdb_calls, (long long)g_mdb_blended);
            static int shown;
            if (use >= 4 && shown < 3) {                       /* which textures stay in use: the first text in each entry */
                shown++;
                __try {
                    uint64_t arr = rd64(inst + 0xa58);
                    for (int i = 0; i < n && i < 4096; i++) {
                        const uint8_t *e = (const uint8_t *)(uintptr_t)(arr + (uint64_t)i * 0x1d0);
                        if (!(e[0x191] & 1)) continue;
                        printf("tma:   in use: entry %d fmt %u type %u %ux%u slices %u stamp %u (now %u)\n", i, *(const uint16_t *)(e + 0x54),
                               *(const uint16_t *)(e + 0x3a), *(const uint16_t *)(e + 0x30), *(const uint16_t *)(e + 0x32),
                               *(const uint16_t *)(e + 0x34), *(const uint16_t *)(e + 0x18e), cnt);
                    }
                } __except (1) { }
            }
        }
        if (g_frames - last >= 300) last = g_frames;
        prev_use = use;
    }
}
static void dump_trace(Ctx *c) {
    printf("dta: dump_(%d) at frame %lld (%s): the allocator found no memory\n", (int)c->x[1], (long long)g_frames, g_calc_frame != g_frames ? "EXTRA" : "step");
    g_dump_orig(c);
}

void engine_interp_report(void);
/* boot.c, before the code mods: reads SMO_ENGINE_HZ and puts the gate on procCalc_ */
/* SMO_ENGINE_VFXTRACE=1 (diagnosis): when and how the effect system (nn::vfx) is advanced and swapped */
static void (*g_vfx_calc_orig)(Ctx *), (*g_vfx_begin_orig)(Ctx *), (*g_vfx_swap_orig)(Ctx *);
static void vfx_calc_trace(Ctx *c) {
    static volatile LONG n;
    if (InterlockedIncrement(&n) < 400) printf("vfx: Calculate(group %d, frame rate %.3f, swap %d) frame %lld step %lld in calc %d in draw %d from %llx%c", (int)c->x[1], c->v[0].f[0], (int)c->x[2], (long long)g_frames, (long long)g_steps, g_in_calc, g_in_draw, (unsigned long long)c->x[30], 10);
    g_vfx_calc_orig(c);
}
static void vfx_begin_trace(Ctx *c) {
    static volatile LONG n;
    if (InterlockedIncrement(&n) < 100) printf("vfx: BeginFrame frame %lld step %lld in calc %d in draw %d from %llx%c", (long long)g_frames, (long long)g_steps, g_in_calc, g_in_draw, (unsigned long long)c->x[30], 10);
    g_vfx_begin_orig(c);
}
static void vfx_swap_trace(Ctx *c) {
    static volatile LONG n;
    if (InterlockedIncrement(&n) < 100) printf("vfx: SwapBuffer frame %lld step %lld in calc %d in draw %d from %llx%c", (long long)g_frames, (long long)g_steps, g_in_calc, g_in_draw, (unsigned long long)c->x[30], 10);
    g_vfx_swap_orig(c);
}

void engine_interp_init(void) {
    const char *e = getenv("SMO_ENGINE_HZ");
    double hz = e ? atof(e) : 0;
    if (hz <= 60.0) return;
    uint64_t a = main_symbol("_ZN4sead15GameFrameworkNx9procCalc_Ev");
    if (!a || !(g_calc_orig = hostrt_lifted_fn(a))) { printf("engine interpolation: sead::GameFrameworkNx::procCalc_ not found, off\n"); return; }
    LARGE_INTEGER f;
    QueryPerformanceFrequency(&f);
    g_freq = f.QuadPart;
    g_period = g_freq / 60;
    modapi_begin_install();
    if (modapi_replace(a, calc_gate)) { printf("engine interpolation: procCalc_ could not be replaced, off\n"); g_calc_orig = NULL; return; }
    g_hz = hz;
    atexit(engine_interp_report);
    {   GfxOptions *go = (GfxOptions *)gfx_options();        /* never both: the extra pictures are the game's own now */
        if (go->interp) { go->interp = 0; printf("engine interpolation: frame generation switched off for this run\n"); } }
    {   const char *ce = getenv("SMO_ENGINE_CAMERA");          /* 0: step 1 only (no camera blending) */
        g_cam_on = !(ce && ce[0] == '0'); }
    const char *skip = getenv("SMO_ENGINE_SKIP");             /* diagnosis: "after", "draw", "frame" = do not hook that one */
    {   const char *be = getenv("SMO_ENGINE_BARRIER"); g_no_barrier = be && be[0] == '0'; }
    {   const char *oe = getenv("SMO_ENGINE_OBJECTS");         /* 0: objects and bones at 60 (camera only) */
        g_obj_on = !(oe && oe[0] == '0'); }
    {   const char *fe = getenv("SMO_ENGINE_EFFECTS"); g_fx_on = !(fe && fe[0] == '0');
        uint64_t x = g_fx_on ? main_symbol("_ZN2nn3vfx6System9CalculateEPNS0_10EmitterSetEfNS0_14BufferSwapModeE") : 0;
        g_fx_orig = x ? hostrt_lifted_fn(x) : NULL;
        if (g_fx_on && (!g_fx_orig || modapi_replace(x, fx_hook))) { printf("engine interpolation: nn::vfx::System::Calculate could not be hooked: effects at 60%c", 10); g_fx_on = 0; g_fx_orig = NULL; }
    }
    if (getenv("SMO_ENGINE_VFXTRACE")) {
        uint64_t x;
        if ((x = main_symbol("_ZN2nn3vfx6System9CalculateEifNS0_14BufferSwapModeE")) && (g_vfx_calc_orig = hostrt_lifted_fn(x))) modapi_replace(x, vfx_calc_trace);
        if ((x = main_symbol("_ZN2nn3vfx6System10BeginFrameEv")) && (g_vfx_begin_orig = hostrt_lifted_fn(x))) modapi_replace(x, vfx_begin_trace);
        if ((x = main_symbol("_ZN2nn3vfx6System10SwapBufferEv")) && (g_vfx_swap_orig = hostrt_lifted_fn(x))) modapi_replace(x, vfx_swap_trace);
    }
    if (g_obj_on) {
        uint64_t ma = main_symbol("_ZN2al9ModelCtrl21updateModelDrawBufferEi");
        g_mdb_orig = ma ? hostrt_lifted_fn(ma) : NULL;
        if (!g_mdb_orig || modapi_replace(ma, mdb_hook)) { printf("engine interpolation: ModelCtrl::updateModelDrawBuffer could not be hooked: objects at 60\n"); g_obj_on = 0; }
    }
    if (!(skip && strstr(skip, "kit"))) {
        uint64_t ka = main_symbol("_ZN2al12LiveActorKit15preDrawGraphicsEv");
        g_kit_pre = ka ? hostrt_lifted_fn(ka) : NULL;
        if (!g_kit_pre || modapi_replace(ka, kit_pre)) { printf("engine interpolation: LiveActorKit::preDrawGraphics could not be hooked\n"); g_kit_pre = NULL; }
    }
    if (!(skip && strstr(skip, "frame"))) {
        uint64_t fa = main_symbol("_ZN2al15GameFrameworkNx10procFrame_Ev");
        g_frame_orig = fa ? hostrt_lifted_fn(fa) : NULL;
        g_frame_hooked = g_frame_orig && !modapi_replace(fa, frame_wrap);
        if (!g_frame_hooked) printf("engine interpolation: procFrame_ could not be hooked\n");
    }
    if (!(skip && strstr(skip, "after"))) {
        uint64_t ac = main_symbol("_ZN4sead7TaskMgr9afterCalcEv");
        g_after_orig = ac ? hostrt_lifted_fn(ac) : NULL;
        if (!g_after_orig || modapi_replace(ac, after_gate)) { printf("engine interpolation: TaskMgr::afterCalc could not be hooked\n"); g_after_orig = NULL; }
    }
    if (getenv("SMO_ENGINE_TRACE")) {
        uint64_t aa = main_symbol("_ZN3agl3utl23DynamicTextureAllocator6alloc_EPNS_11DrawContextEPNS1_7ContextERKN4sead14SafeStringBaseIcEENS_13TextureFormatENS_11TextureTypeEjjjNS_15MultiSampleTypeEjPNS_14GPUMemVoidAddrEbNS1_12AllocateTypeEbb");
        uint64_t du = main_symbol("_ZNK3agl3utl23DynamicTextureAllocator5dump_Ei");
        g_alloc_orig = aa ? hostrt_lifted_fn(aa) : NULL;
        g_dump_orig = du ? hostrt_lifted_fn(du) : NULL;
        uint64_t ct = main_symbol("_ZN3agl3utl23DynamicTextureAllocator4calcEv");
        uint64_t ft = main_symbol("_ZN3agl3utl23DynamicTextureAllocator5free_EPKNS_11TextureDataE");
        g_calc_trace_orig = ct ? hostrt_lifted_fn(ct) : NULL;
        g_free_trace_orig = ft ? hostrt_lifted_fn(ft) : NULL;
        if (g_calc_trace_orig) { modapi_replace(ct, dta_calc_trace); g_dta_calc = g_calc_trace_orig; }
        if (g_free_trace_orig) modapi_replace(ft, dta_free_trace);
        uint64_t ma = main_symbol("_ZN3agl3utl22TextureMemoryAllocator5allocERKNS1_11AllocateArgEPNS_14GPUMemVoidAddrEb");
        uint64_t mf = main_symbol("_ZN3agl3utl22TextureMemoryAllocator4freeEPNS1_11MemoryBlockEb");
        g_tma_alloc_orig = ma ? hostrt_lifted_fn(ma) : NULL;
        g_tma_free_orig = mf ? hostrt_lifted_fn(mf) : NULL;
        if (g_tma_alloc_orig) modapi_replace(ma, tma_alloc);
        if (g_tma_free_orig) modapi_replace(mf, tma_free);
        printf("engine interpolation: trace alloc_ %s, dump_ %s\n", g_alloc_orig && !modapi_replace(aa, alloc_trace) ? "on" : "not found",
               g_dump_orig && !modapi_replace(du, dump_trace) ? "on" : "not found");
    }
    {   const char *m = getenv("SMO_ENGINE_TEXMUL");
        if (m && atoi(m) >= 1) g_dta_mul = atoi(m);
        uint64_t di = main_symbol("_ZN3agl3utl23DynamicTextureAllocator10initializeEimmPN4sead4HeapES4_");
        g_dta_init_orig = di ? hostrt_lifted_fn(di) : NULL;
        if (g_dta_mul > 1 && (!g_dta_init_orig || modapi_replace(di, dta_init))) printf("engine interpolation: DynamicTextureAllocator::initialize could not be hooked\n");
    }
    {   uint64_t dc = main_symbol("_ZN3agl3utl23DynamicTextureAllocator4calcEv");
        g_dta_inst = main_symbol("_ZN3agl3utl23DynamicTextureAllocator9sInstanceE");
        g_dta_calc = dc ? hostrt_lifted_fn(dc) : NULL;
        uint64_t da = main_symbol("_ZN2al15GameFrameworkNx9procDraw_Ev");
        g_draw_orig = da ? hostrt_lifted_fn(da) : NULL;
        if (skip && strstr(skip, "draw")) g_draw_orig = NULL;
        else if (!g_draw_orig || modapi_replace(da, draw_wrap)) printf("engine interpolation: procDraw_ could not be hooked\n");
        if (!g_dta_calc || !g_dta_inst) printf("engine interpolation: DynamicTextureAllocator not found: extra pictures may run out of textures\n");
    }
    if (g_cam_on) {
        uint64_t ca = main_symbol("_ZNK4sead12LookAtCamera14doUpdateMatrixEPNS_8Matrix34IfEE");
        g_cam_orig = ca ? hostrt_lifted_fn(ca) : NULL;
        if (!g_cam_orig || modapi_replace(ca, cam_update)) {
            printf("engine interpolation: the camera could not be hooked: no camera blending\n");
            g_cam_on = 0;
        }
    }
    printf("engine interpolation: %.0f pictures a second, logic at 60 steps a second (procCalc_ at %llx gated)\n", hz, (unsigned long long)a);
}

void engine_interp_report(void) {
    if (g_hz > 0) printf("engine interpolation: %lld frames, %lld logic steps (%.2f frames per step), %lld extra pictures; camera blended in %lld draws, %d cameras seen\n",
                         (long long)g_frames, (long long)g_steps, g_steps ? (double)g_frames / (double)g_steps : 0.0, (long long)g_extra, (long long)g_blended, g_ncams);
    if (g_hz > 0) printf("engine interpolation: effects: %lld advances in logic steps and %lld in pictures between them, %d effect sets seen; models: %lld uploads, %lld blended%c", (long long)g_fx_calls, (long long)g_fx_extra, g_nfx, (long long)g_mdb_calls, (long long)g_mdb_blended, 10);
}
