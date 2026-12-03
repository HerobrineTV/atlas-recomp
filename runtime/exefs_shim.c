/* exefs_shim.c - linked into a converted exefs mod's exefs.dll (tools/exefs/convert.py), as game_shim.c is into
 * smo_game.dll.
 *
 * The DLL holds two kinds of lifted code, compiled with different names for the tables runtime.h declares:
 *   - the mod's own module(s) (subsdkN, lifted at the address the console loads them):
 *       -Dfn_table=sub_fn_table -Dfn_table_count=sub_fn_table_count -Ddyn_syms=sub_dyn_syms
 *       -Ddyn_sym_count=sub_dyn_sym_count -Dhost_import=sub_host_import
 *     Its imports are the mod module's own dynamic symbols: sub_host_import resolves them here by name (the game's
 *     functions by their guest address, from exefs_imports.c made by the converter; everything else through the runtime's
 *     import handlers, import_lookup).
 *   - the game functions the mod's IPS patch changed, lifted again from the patched main:
 *       -Dfn_table=pm_fn_table -Dfn_table_count=pm_fn_table_count -Ddyn_syms=pm_dyn_syms -Ddyn_sym_count=pm_dyn_sym_count
 *     Their imports use main's own symbol indices, so host_import goes straight to the runtime's.
 * Calls to game functions that are not in the DLL go through call_indirect (stubs made by the converter). */
#include <string.h>
#include "runtime.h"

typedef void (*ImportFn)(Ctx *);
typedef struct {
    void (*call_indirect)(Ctx *, uint64_t);
    void (*host_import)(Ctx *, int);
    void (*guest_trap)(const char *, uint64_t);
    void (*guest_unimpl)(uint64_t, uint32_t, const char *);
    void (*guest_svc)(Ctx *, uint32_t);
    void (*stx_diag)(Ctx *, uint64_t, uint64_t, uint64_t, uint64_t, int);
    ImportFn (*import_lookup)(const char *name);
} ExefsHost;

typedef struct {
    uint64_t base;                    /* where the mod's module is mapped (its ELF's address 0) */
    const FnEntry *sub_fns; int sub_count;
    const DynSym *sub_syms; int sub_sym_count;
    const uint64_t *sub_sym_addr;     /* per dynamic symbol of the module: the game's guest address it resolves to, 0 = not the game's */
    const FnEntry *pm_fns; int pm_count;
} ExefsInfo;

extern const FnEntry sub_fn_table[];
extern const int sub_fn_table_count;
extern const DynSym sub_dyn_syms[];
extern const int sub_dyn_sym_count;
extern uint64_t sub_dyn_sym_addr[];          /* writable: the loader adds SDK addresses it finds at run time */
extern const uint64_t exefs_module_base;
extern const FnEntry pm_fn_table[];
extern const int pm_fn_table_count;

static ExefsHost host;
static ImportFn *g_resolved;          /* per dynamic symbol: the runtime's handler (NULL until first use) */

void call_indirect(Ctx *c, uint64_t addr) { host.call_indirect(c, addr); }
void host_import(Ctx *c, int sym) { host.host_import(c, sym); }
void guest_trap(const char *what, uint64_t addr) { host.guest_trap(what, addr); }
void guest_unimpl(uint64_t pc, uint32_t insn, const char *what) { host.guest_unimpl(pc, insn, what); }
void guest_svc(Ctx *c, uint32_t number) { host.guest_svc(c, number); }
void stx_diag(Ctx *c, uint64_t a, uint64_t expected, uint64_t seen, uint64_t v, int bits) { host.stx_diag(c, a, expected, seen, v, bits); }

/* a call of the mod's module to one of its imports */
void sub_host_import(Ctx *c, int sym) {
    if (sym < 0 || sym >= sub_dyn_sym_count) { host.guest_trap("exefs mod: call to an import that does not exist", (uint64_t)sym); return; }
    if (sub_dyn_sym_addr[sym]) { host.call_indirect(c, sub_dyn_sym_addr[sym]); return; }        /* a function of the game */
    ImportFn f = g_resolved ? g_resolved[sym] : NULL;
    if (!f) {
        f = host.import_lookup(sub_dyn_syms[sym].name);
        if (!f) { host.guest_trap(sub_dyn_syms[sym].name, c->x[30]); return; }       /* the log names the function the runtime lacks */
        if (g_resolved) g_resolved[sym] = f;
    }
    f(c);
}

__declspec(dllexport) void exefs_bind(const ExefsHost *h, ExefsInfo *info) {
    static ImportFn resolved[65536];
    host = *h;
    g_resolved = sub_dyn_sym_count <= 65536 ? resolved : NULL;
    info->base = exefs_module_base;
    info->sub_fns = sub_fn_table; info->sub_count = sub_fn_table_count;
    info->sub_syms = sub_dyn_syms; info->sub_sym_count = sub_dyn_sym_count; info->sub_sym_addr = sub_dyn_sym_addr;
    info->pm_fns = pm_fn_table; info->pm_count = pm_fn_table_count;
}
