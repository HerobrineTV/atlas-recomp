"""Names for an update's main, whose symbols are stripped: functions found again by their code.

    python tools/port/match_symbols.py [--version 1.4.1] [--check NAME ...]

1.0.0's main carries its symbols (build/functions/main_functions.tsv); 1.4.1's does not. Most engine code (sead, agl,
al, nn) is the same in both, only moved. Every function of both is reduced to its instructions with everything that
moves masked out (branch and call targets, adrp pages and the offsets added to them, literal loads), and a 1.0.0
function whose reduced code appears exactly once in the update, and is unique in 1.0.0 too, gives its name to that
address. Written to build/<version>/functions/symbol_map.tsv (symbol, module-relative address), which the runtime
reads where it looks up a function of main by name (runtime/engine_interp.c).

Reads only the converted modules in build/dump (tools/target.py); writes nothing else.
"""
import argparse
import csv
import hashlib
import os
import struct
import sys

REPO = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
sys.path.insert(0, os.path.join(REPO, 'tools', 'extract'))
import functions as F  # noqa: E402


def load(build_dir, elf_path):
    rows = list(csv.DictReader(open(os.path.join(build_dir, 'functions', 'main_functions.tsv'), encoding='utf-8'), delimiter='\t'))
    return rows, F.Module(elf_path)


def reduced(m, start, end):
    """The function's instruction words with every position-dependent field masked."""
    out = []
    page_regs = set()
    for a in range(start, end, 4):
        w = struct.unpack_from('<I', m.d, 0x1000 + a)[0]
        rd, rn = w & 31, (w >> 5) & 31
        if (w & 0x7c000000) == 0x14000000:          # b / bl
            w &= 0xfc000000
        elif (w & 0xff000010) == 0x54000000:        # b.cond
            w &= 0xff00001f
        elif (w & 0x7e000000) == 0x34000000:        # cbz / cbnz
            w &= 0xff00001f
        elif (w & 0x7e000000) == 0x36000000:        # tbz / tbnz
            w &= 0xfff8001f
        elif (w & 0x9f000000) == 0x90000000:        # adrp
            w &= 0x9f00001f
            page_regs.add(rd)
            out.append(w)
            continue
        elif (w & 0x9f000000) == 0x10000000:        # adr
            w &= 0x9f00001f
        elif (w & 0x3b000000) == 0x18000000:        # ldr (literal)
            w &= 0xff00001f
        elif rn in page_regs and ((w & 0x7f800000) == 0x11000000 or (w & 0x3b000000) == 0x39000000):
            w &= 0xffc003ff                         # add / ldr / str with the offset into an adrp page
        if rd in page_regs and not ((w & 0x3b000000) == 0x39000000 and (w >> 22) & 1 == 0):
            page_regs.discard(rd)                   # written (a store does not write rd)
        out.append(w)
    return hashlib.sha1(struct.pack('<%dI' % len(out), *out)).hexdigest()


def vtables(m):
    """{class typeinfo name: [vtable function lists]} from RTTI (see functions.rtti_nerves): a vtable is offset-to-top,
    the typeinfo, then the functions; one class may have several (secondary vtables), kept in address order."""
    syms = m.symbols()
    rel, symrel = {}, {}
    for off, info, add in m.relocs():
        kind = info & 0xffffffff
        if kind == 0x403:
            rel[off] = add
        elif kind in (0x101, 0x401):
            symrel[off] = syms[info >> 32][0]
    names = {}
    for off, name in symrel.items():
        if name.startswith('_ZTVN10__cxxabiv1') and name.endswith('class_type_infoE') and off + 8 in rel:
            names[off] = m.cstr(rel[off + 8])
    out = {}
    for off in sorted(rel):
        t = rel[off]
        if t not in names or off - 8 in rel or off - 8 in symrel:
            continue
        fns, p = [], off + 8
        while p in rel and rel[p] not in names and p not in names:
            fns.append(rel[p])
            p += 8
        if fns:
            out.setdefault(names[t], []).append(fns)
    return out


def calls(m, start, end):
    """Call and tail-call targets outside the function, in order."""
    out = []
    for a in range(start, end, 4):
        w = struct.unpack_from('<I', m.d, 0x1000 + a)[0]
        if (w & 0x7c000000) == 0x14000000:
            imm = w & 0x3ffffff
            if imm & (1 << 25):
                imm -= 1 << 26
            t = a + imm * 4
            if (w >> 31) or not (start <= t < end):
                out.append(t)
    return out


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('--version', default='1.4.1')
    ap.add_argument('--check', nargs='*', default=[], help='symbols to report on')
    a = ap.parse_args()
    if not os.path.isfile(os.path.join(REPO, 'build', 'functions', 'main_functions.tsv')):
        print('match_symbols: no 1.0.0 build (build/functions) to take the names from: skipped (the update runs, '
              'without what needs names: engine interpolation)')
        return
    base_rows, base_m = load(os.path.join(REPO, 'build'), os.path.join(REPO, 'build', 'dump', 'base', 'elf', 'main.elf'))
    upd_dir = os.path.join(REPO, 'build', a.version)
    upd_rows, upd_m = load(upd_dir, os.path.join(REPO, 'build', 'dump', 'update', 'elf', 'main.elf'))
    b_end = {int(r['start'], 16): int(r['end'], 16) for r in base_rows}
    u_end = {int(r['start'], 16): int(r['end'], 16) for r in upd_rows}
    b_name = {int(r['start'], 16): r['symbol'].split('|')[0] for r in base_rows if r['symbol']}

    pair, how = {}, {}                              # 1.0.0 start -> update start
    bad = set()

    def add(b, u, why):
        if b in bad or b not in b_end or u not in u_end:
            return False
        if b in pair:
            if pair[b] != u:
                bad.add(b); del pair[b]
            return False
        pair[b], how[b] = u, why
        return True

    # 1. the same code (positions masked), unique on both sides
    def table(rows, m):
        by_hash = {}
        for r in rows:
            s0, e0 = int(r['start'], 16), int(r['end'], 16)
            if e0 - s0 >= 16:
                by_hash.setdefault(reduced(m, s0, e0), []).append(s0)
        return by_hash
    tb, tu = table(base_rows, base_m), table(upd_rows, upd_m)
    for h, bs in tb.items():
        if len(bs) == 1 and len(tu.get(h, ())) == 1:
            add(bs[0], tu[h][0], 'exact')
    n_exact = len(pair)
    # 2. the same slot of the same class's vtable (classes and their slots do not change between versions)
    vb, vu = vtables(base_m), vtables(upd_m)
    n0 = len(pair)
    for cls, lists in vb.items():
        ul = vu.get(cls)
        if not ul or len(ul) != len(lists):
            continue
        for fb, fu in zip(lists, ul):
            if len(fb) != len(fu):
                continue
            for x, y in zip(fb, fu):
                add(x, y, 'vtable ' + cls)
    n_vt = len(pair) - n0
    # 3. through the calls: a matched pair that calls as many functions in both versions calls the same ones in order
    n0 = len(pair)
    todo = list(pair.items())
    while todo:
        b, u = todo.pop()
        cb, cu = calls(base_m, b, b_end[b]), calls(upd_m, u, u_end[u])
        if len(cb) != len(cu):
            continue
        for x, y in zip(cb, cu):
            if x not in pair and add(x, y, 'called from %x' % b):
                todo.append((x, y))
    for b in list(pair):                           # one update function may not take two names
        pass
    seen = {}
    for b, u in list(pair.items()):
        if u in seen and seen[u] != b:
            bad.update((b, seen[u])); pair.pop(b, None); pair.pop(seen[u], None)
        else:
            seen[u] = b
    n_calls = len(pair) - n0

    out = sorted((b_name[b], '%x' % u, how[b]) for b, u in pair.items() if b in b_name)
    path = os.path.join(upd_dir, 'functions', 'symbol_map.tsv')
    with open(path, 'w', encoding='utf-8', newline='') as f:
        for sym, addr, why in out:
            f.write('\t'.join((sym, addr, why)) + '\n')
    print('match_symbols: %d named functions found in %s (same code %d, vtables %d, through calls %d; %d conflicting left out) -> %s'
          % (len(out), a.version, n_exact, n_vt, n_calls, len(bad), path))
    found = {s0: '%s (%s)' % (x, why) for s0, x, why in out}
    for s0 in a.check:
        print('  %-80s %s' % (s0[:80], found.get(s0, 'NOT FOUND')))


if __name__ == '__main__':
    main()
