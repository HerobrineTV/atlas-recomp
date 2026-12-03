# Hooks & game code

How the game code looks in the recompilation, how to find the right function, read its arguments and change them safely.

## How the game runs in the recompilation

Odyssey was compiled to ARM64 machine code for the Switch. The recompilation turned **every function** of that code into a C function that works on the ARM registers:

```c
void f_7100529c10(Ctx *c);   /* GameDataFunction::addCoin(GameDataHolderWriter, int) */
```

- The registers are in `c->x[...]` and `c->v[...]`, as on the console.
- The game's memory is at **the same addresses** as on the Switch (main module from `0x7100000000`). A pointer from the game is directly a pointer in your mod.
- Functions call each other as in the original, so a hook takes effect everywhere the game uses the function.

## Calling convention (ARM64 AAPCS)

| What | Where |
|---|---|
| `this` (methods) | `x[0]` |
| 1st–8th integer / pointer argument | `x[0]` … `x[7]` (in methods `x[0]` = `this`, the arguments start at `x[1]`) |
| 1st–8th float / double argument | `v[0]` … `v[7]` (`.f[0]` / `.df[0]`), counted apart from the integer arguments |
| Integer / pointer / bool result | `x[0]` (bool/int: low 32 bits) |
| float result | `v[0].f[0]` |
| struct ≤ 16 bytes by value | in `x` registers (e.g. `GameDataHolderWriter` = one pointer in `x[0]`) |
| larger struct by value | pointer to a copy in an `x` register |
| struct result > 16 bytes | pointer to the target memory in `x[8]` |
| `sead::Vector3f` by reference | pointer: `smo_rdf(p)`, `smo_rdf(p + 4)`, `smo_rdf(p + 8)` |

Example: a function like `void f(Actor *self, const sead::Vector3f &pos)`:

```c
static void hook(SmoCtx *c, SmoGuestFn original) {
    uint64_t self = c->x[0], pos = c->x[1];
    float x = smo_rdf(pos), y = smo_rdf(pos + 4), z = smo_rdf(pos + 8);
    original(c);
}
```

## Finding the right function

1. **Function list**: `build\functions\main_functions.tsv` (made by the build) has every function with `start`, `end`, `size` and `symbol` (mangled). Search for class or method names:

   ```bat
   findstr /i "addCoin" build\functions\main_functions.tsv
   findstr /i "PlayerActorHakoniwa" build\functions\main_functions.tsv
   ```

   `C:\llvm-9.0.0\bin\llvm-cxxfilt.exe` makes the mangled name readable:

   ```bat
   echo _ZN16GameDataFunction7addCoinE20GameDataHolderWriteri | C:\llvm-9.0.0\bin\llvm-cxxfilt.exe
   GameDataFunction::addCoin(GameDataHolderWriter, int)
   ```

2. **OdysseyDecomp**: the community project [OdysseyDecomp](https://github.com/MonsterDruide1/OdysseyDecomp) reconstructs the source code of 1.0.0: classes, field offsets and what functions do. The names are the same as in the function list.

3. **Watch it at run time**: a hook that only logs shows whether and when a function runs, and who calls it:

   ```c
   static void spy(SmoCtx *c, SmoGuestFn original) {
       uint64_t off; const char *from = api->symbol_at(c->x[30], &off);
       api->log(self, "called from %s+0x%llx, x1=%llx", from ? from : "?", off, c->x[1]);
       original(c);
   }
   ```

   Careful with functions that run a thousand times a frame: the log gets huge and the game slow.

## Patterns

**Change an argument** (Coin Doubler):

```c
c->x[1] = (uint32_t)((int)(uint32_t)c->x[1] * 2);
original(c);
```

**Change the result** (e.g. a bool query always true):

```c
original(c);
c->x[0] = 1;
```

**Skip the function** (e.g. ignore damage):

```c
static void no_damage(SmoCtx *c, SmoGuestFn original) {
    (void)original;          /* do NOT run the game's code */
    c->x[0] = 0;             /* if the function returns something: set a sensible value */
}
```

Only for functions without side effects the game needs later; otherwise the game's state no longer adds up.

**Remember state** (e.g. the player actor for `on_frame`):

```c
static uint64_t g_player;
static void player_init(SmoCtx *c, SmoGuestFn original) { g_player = c->x[0]; original(c); }
```

Keep pointers only as long as the object lives: actors are deleted on a stage change. Reset the pointer in a hook on `StageScene::init`, and check `api->readable()` before using it.

## Limits

- **Inlining**: small functions were sometimes copied into the caller by the Switch compiler; no hook reaches those places. Hook the caller instead.
- **Function starts only**: a hook replaces a whole function; single instructions in the middle cannot be patched.
- **Threads**: hooks run on the caller's thread. Functions on loading or audio threads must not do anything that needs the main thread.
- **SDK functions** (`nn::...`) are not part of the main module; many are replaced by PC code in the runtime and cannot be hooked.
