# Examples

The examples are in `modding\examples\`. Both are already built (`plugin.dll`) and listed under **Mods → Installed** (switched off); switch them on there to try them.

## coin-doubler – change an argument

```c
#include "smo_modapi.h"

static const SmoApi *api;
static const SmoModInfo *self;
static int g_factor = 2;

static void add_coin_hook(SmoCtx *c, SmoGuestFn original) {
    int count = (int)(uint32_t)c->x[1];          /* addCoin(writer, count): count is the 2nd argument */
    c->x[1] = (uint32_t)(count * g_factor);
    original(c);                                 /* the game adds the changed value */
}

SMO_MOD_EXPORT int smo_mod_init(const SmoApi *a, const SmoModInfo *mod) {
    api = a; self = mod;
    if (api->version < 1) return 1;
    if (api->hook_symbol(mod, "_ZN16GameDataFunction7addCoinE20GameDataHolderWriteri", add_coin_hook) != 0) return 1;
    api->log(mod, "coins count x%d", g_factor);
    return 0;
}
```

- `GameDataFunction::addCoin(GameDataHolderWriter, int)`: `GameDataHolderWriter` is a small struct (one pointer) and so sits entirely in `x[0]`; `count` is in `x[1]`.
- The hook covers all 27 places that call `addCoin` (the log shows the number).

Next step: read the factor from `mod->dir\config.ini` (`GetPrivateProfileIntA`).

## stage-logger – read game objects, callbacks

```c
static void stage_init_hook(SmoCtx *c, SmoGuestFn original) {
    uint64_t info = c->x[1];                      /* StageScene::init(const al::SceneInitInfo &) */
    char name[96] = "?", msg[160];
    if (api->readable(info, 0x28)) {
        uint64_t s = smo_rd64(info + 0x18);       /* char * stage name */
        if (s && api->readable(s, 1)) smo_rdstr(s, name, sizeof name);
        snprintf(msg, sizeof msg, "Stage: %s (scenario %d)", name, (int)smo_rd32(info + 0x20));
        api->notify(self, msg, 4.0f);
    }
    original(c);
}

static void on_frame(uint64_t frame, void *user) {
    if (frame && frame % 3600 == 0) api->log(self, "%llu frames", (unsigned long long)frame);
}

static void on_input(int player, SmoPad *pad, void *user) {
    if (player == 0 && (GetAsyncKeyState(VK_F8) & 0x8000)) pad->buttons |= SMO_BTN_B;
}
```

- `StageScene::init` is only called **virtually** (the log shows "0 direct call sites"); the hook still takes effect, because indirect calls are redirected too.
- `api->readable` checks that there is memory before pointers are followed.
- `on_input` holds B down while F8 is held. Macros, turbo buttons or your own shortcuts work the same way.

When a stage loads, the log shows:

```
[mod stage-logger] Stage: CapWorldHomeStage (scenario 1)
```

## Ideas and where to start

| Idea | Approach |
|---|---|
| Endless coins | Hook `addCoin`, or set the coin count in the GameDataHolder in `on_frame` |
| Moon jump | Remember the player actor (hook `PlayerActorHakoniwa::initPlayer`), set its velocity in `on_frame` while a key is held (offsets from OdysseyDecomp) |
| Speedrun timer | Hook `StageScene::init` and collecting a moon, write times to a file in the mod folder |
| Discord status | Stage names as in stage-logger, sent to Discord's local RPC interface |
| Own shortcuts | `on_input` + `GetAsyncKeyState` |
