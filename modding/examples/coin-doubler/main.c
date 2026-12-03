/* coin-doubler: every coin Mario collects counts twice.
 *
 * GameDataFunction::addCoin(GameDataHolderWriter writer, int count) is the one place the game adds coins
 * (x0 = the writer, w1 = how many). The hook doubles w1 and lets the game's own code do the rest. */
#include "smo_modapi.h"

static const SmoApi *api;
static const SmoModInfo *self;
static int g_factor = 2;

static void add_coin_hook(SmoCtx *c, SmoGuestFn original) {
    int count = (int)(uint32_t)c->x[1];
    c->x[1] = (uint32_t)(count * g_factor);
    original(c);
}

SMO_MOD_EXPORT int smo_mod_init(const SmoApi *a, const SmoModInfo *mod) {
    api = a; self = mod;
    if (api->version < 1) return 1;
    if (api->hook_symbol(mod, "_ZN16GameDataFunction7addCoinE20GameDataHolderWriteri", add_coin_hook) != 0) return 1;
    api->log(mod, "coins count x%d", g_factor);
    return 0;
}
