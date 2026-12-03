/* stage-logger: writes the name of every stage the game starts to the log, shows it in the title bar, counts frames,
 * and holds the B button for you while F8 is held (on_input).
 *
 * StageScene::init(const al::SceneInitInfo &info): x0 = the scene, x1 = the init info. The stage's name is a char * at
 * info + 0x18 and its scenario at info + 0x20 (the same fields the runtime's stage tools read). */
#include <windows.h>
#include <stdio.h>
#include "smo_modapi.h"

static const SmoApi *api;
static const SmoModInfo *self;

static void stage_init_hook(SmoCtx *c, SmoGuestFn original) {
    uint64_t info = c->x[1];
    char name[96] = "?", msg[160];
    if (api->readable(info, 0x28)) {
        uint64_t s = smo_rd64(info + 0x18);
        if (s && api->readable(s, 1)) smo_rdstr(s, name, sizeof name);
        snprintf(msg, sizeof msg, "Stage: %s (scenario %d)", name, (int)smo_rd32(info + 0x20));
        api->notify(self, msg, 4.0f);
    }
    original(c);
}

static void on_frame(uint64_t frame, void *user) {
    (void)user;
    if (frame && frame % 3600 == 0) api->log(self, "%llu frames (%llu min)", (unsigned long long)frame, (unsigned long long)(frame / 3600));
}

static void on_input(int player, SmoPad *pad, void *user) {
    (void)user;
    if (player == 0 && (GetAsyncKeyState(VK_F8) & 0x8000)) pad->buttons |= SMO_BTN_B;
}

SMO_MOD_EXPORT int smo_mod_init(const SmoApi *a, const SmoModInfo *mod) {
    api = a; self = mod;
    if (api->hook_symbol(mod, "_ZN10StageScene4initERKN2al13SceneInitInfoE", stage_init_hook) != 0) return 1;
    api->on_frame(mod, on_frame, NULL);
    api->on_input(mod, on_input, NULL);
    api->log(mod, "ready (mod folder %s)", mod->dir);
    return 0;
}
