"""exefs converter: makes a Switch code mod (Starlight style: an extra module exefs/subsdkN plus an IPS patch of main in
exefs_patches/<name>/<build id>.ips) run in the PC recompilation.

    python tools/exefs/convert.py <mod folder> <output mod folder> [--jobs N]

<mod folder>: the unpacked mod (any layout: atmosphere/contents/0100000000010000/exefs/..., atmosphere/exefs_patches/...,
or exefs/ next to the .ips). Writes <output>/exefs/:
    module.elf        the module's image (NSO -> ELF), mapped by the runtime at its console address
    exefs.dll         the module lifted to C at that address, plus the game functions the patch changes, lifted again from
                      the patched main, plus the glue (runtime/exefs_shim.c)
    main_patches.bin  the IPS bytes (offset in main, length, bytes), also written into the game's image at start
    convert.json      what was converted (build id, base, counts)
runtime/exefs.c loads it (SMO_EXEFS, set by the launcher).

What it checks: the patch is for this game's main (its build id); every branch the patch writes lands in the module's
code at the address the console would load it (main, then subsdk0, then subsdk1, ...). exlaunch mods (a subsdk9 that
patches the game while it runs, no IPS) are refused for now.
"""
import argparse
import json
import os
import re
import shutil
import struct
import subprocess
import sys
import bisect

REPO = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
sys.path.insert(0, os.path.join(REPO, 'tools', 'port'))
sys.path.insert(0, os.path.join(REPO, 'tools'))
import nso as S  # noqa: E402
import target as T  # noqa: E402
import toolchain as TC  # noqa: E402  (clang 9; on Linux a cross build for Windows)

PY = sys.executable
GUEST_BASE = 0x7100000000
CLANG = TC.CLANG
VCVARS = r'C:\Program Files (x86)\Microsoft Visual Studio\2019\BuildTools\VC\Auxiliary\Build\vcvars64.bat'
ARCH = os.environ.get('RECOMP_ARCH', '-march=znver2').split()
RUNTIME = os.path.join(REPO, 'runtime')


class ConvertError(Exception):
    pass


def log(msg):
    print(msg, flush=True)


# ---------------------------------------------------------------- inputs
def find_inputs(root):
    modules, patches = {}, []
    for d, _, files in os.walk(root):
        low = d.replace('\\', '/').lower()
        if '/romfs' in low:
            continue
        for f in files:
            p = os.path.join(d, f)
            if re.fullmatch(r'subsdk[1-9]', f.lower()) and os.path.basename(d).lower() == 'exefs':
                modules[f.lower()] = p
            elif f.lower().endswith('.ips'):
                patches.append(p)
            elif f.lower() == 'main' and os.path.basename(d).lower() == 'exefs':
                raise ConvertError('this mod replaces the whole main program (exefs/main); that is not supported yet')
    return modules, patches


def parse_ips(data):
    if data[:5] == b'IPS32':
        i, wide, end = 5, True, b'EEOF'
    elif data[:5] == b'PATCH':
        i, wide, end = 5, False, b'EOF'
    else:
        raise ConvertError('not an IPS file')
    out = []
    while i < len(data) and data[i:i + len(end)] != end:
        if wide:
            off = struct.unpack('>I', data[i:i + 4])[0]; i += 4
        else:
            off = int.from_bytes(data[i:i + 3], 'big'); i += 3
        ln = struct.unpack('>H', data[i:i + 2])[0]; i += 2
        if ln == 0:
            rl = struct.unpack('>H', data[i:i + 2])[0]; out.append((off, bytes([data[i + 2]]) * rl)); i += 3
        else:
            out.append((off, data[i:i + ln])); i += ln
    return out


def mapped_size(nso_path):
    info = S.nso_info(open(nso_path, 'rb').read())
    d = info['segments'][2]
    return (d['vaddr'] + d['size'] + info['bss'] + 0xfff) & ~0xfff


# ---------------------------------------------------------------- the steps
def run(cmd, env=None, what=''):
    r = subprocess.run(cmd, env=env, capture_output=True, text=True)
    if r.returncode:
        raise ConvertError('%s failed:\n%s' % (what or cmd[0], (r.stdout + r.stderr)[-3000:]))
    return r.stdout


def vc_env():
    if not TC.WINDOWS:          # Linux: deps/xwin, set by tools/toolchain.py
        return TC.env()
    # the C library / Windows SDK from deps\xwin (scripts\xwin_env.cmd, links with lld), else the Visual Studio Build Tools
    r = subprocess.run('call "%s" && set' % os.path.join(REPO, 'scripts', 'xwin_env.cmd'), shell=True, capture_output=True, text=True)
    if r.returncode:
        r = subprocess.run('"%s" >nul && set' % os.environ.get('VSVARS', VCVARS), shell=True, capture_output=True, text=True)
    out = r.stdout
    env = dict(os.environ)
    for line in out.splitlines():
        if '=' in line:
            k, v = line.split('=', 1)
            env[k] = v
    return env


def main_symbols(main_elf):
    """name -> guest address of every defined symbol of main's dynamic symbol table (functions and data)."""
    d = open(main_elf, 'rb').read()
    shoff, = struct.unpack_from('<Q', d, 0x28)
    shnum, shstrndx = struct.unpack_from('<HH', d, 0x3c)
    secs = [struct.unpack_from('<IIQQQQIIQQ', d, shoff + i * 64) for i in range(shnum)]
    st = secs[shstrndx]
    names = d[st[4]:st[4] + st[5]]
    by = {names[x[0]:names.index(b'\0', x[0])].decode(): x for x in secs}
    dynsym, dynstr = by['.dynsym'], by['.dynstr']
    out = {}
    for k in range(dynsym[5] // 24):
        nm, info, other, shndx, value, size = struct.unpack_from('<IBBHQQ', d, dynsym[4] + k * 24)
        if shndx and value:
            s = d[dynstr[4] + nm:d.index(b'\0', dynstr[4] + nm)].decode('utf-8', 'replace')
            out[s] = GUEST_BASE + value
    return out


def module_own(elf, base):
    """name -> address of what the module defines itself (dynamic symbols with a section)."""
    d = open(elf, 'rb').read()
    shoff, = struct.unpack_from('<Q', d, 0x28)
    shnum, shstrndx = struct.unpack_from('<HH', d, 0x3c)
    secs = [struct.unpack_from('<IIQQQQIIQQ', d, shoff + i * 64) for i in range(shnum)]
    st = secs[shstrndx]
    names = d[st[4]:st[4] + st[5]]
    by = {names[x[0]:names.index(b'\0', x[0])].decode(): x for x in secs}
    dynsym, dynstr = by['.dynsym'], by['.dynstr']
    out = {}
    for k in range(dynsym[5] // 24):
        nm, info, other, shndx, value, size = struct.unpack_from('<IBBHQQ', d, dynsym[4] + k * 24)
        if shndx:
            out[d[dynstr[4] + nm:d.index(b'\0', dynstr[4] + nm)].decode('utf-8', 'replace')] = base + value
    return out


def own_address(name, own):
    """A symbol the module imports but defines itself (the console's loader resolves it to the module); a complete
    constructor / destructor (C1 / D1) the module only has as its base-object twin (C2 / D2): the same code when the
    class has no virtual bases, which is how the Itanium ABI lets compilers emit just one of them."""
    if name in own:
        return own[name]
    for a, b in (('C1E', 'C2E'), ('D1E', 'D2E'), ('C2E', 'C1E'), ('D2E', 'D1E')):
        if a in name and name.replace(a, b, 1) in own:
            return own[name.replace(a, b, 1)]
    return 0


def module_symbols(elf):
    """[(name, defined)] of a module's dynamic symbols, in their order (recomp.py's dyn_syms index = this index)."""
    d = open(elf, 'rb').read()
    shoff, = struct.unpack_from('<Q', d, 0x28)
    shnum, shstrndx = struct.unpack_from('<HH', d, 0x3c)
    secs = [struct.unpack_from('<IIQQQQIIQQ', d, shoff + i * 64) for i in range(shnum)]
    st = secs[shstrndx]
    names = d[st[4]:st[4] + st[5]]
    by = {names[x[0]:names.index(b'\0', x[0])].decode(): x for x in secs}
    dynsym, dynstr = by['.dynsym'], by['.dynstr']
    out = []
    for k in range(dynsym[5] // 24):
        nm, info, other, shndx, value, size = struct.unpack_from('<IBBHQQ', d, dynsym[4] + k * 24)
        out.append((d[dynstr[4] + nm:d.index(b'\0', dynstr[4] + nm)].decode('utf-8', 'replace'), bool(shndx)))
    return out


def _sext(v, bits):
    return v - (1 << bits) if v & (1 << (bits - 1)) else v


def refine_functions(elf, tsv, entries=()):
    """Function starts the list misses in a mod module (it has no unwind table, so functions only reached through a
    pointer - vtables, callbacks - end up glued to the function before them). Adds:
      - code after padding: a non-zero instruction that follows zero words after a ret / b / br;
      - code pointers (ADRP+ADD, ADR, RELATIVE relocations, FUNC symbols) to an address right after a ret / b / br /
        zero word (a pointer into the middle of a function is a label, not a start).
    Splits the rows those starts fall into. Returns how many starts were added."""
    d = open(elf, 'rb').read()
    phoff, = struct.unpack_from('<Q', d, 0x20)
    phnum, = struct.unpack_from('<H', d, 0x38)
    text_off = text_size = None
    for i in range(phnum):
        typ, flags, off, vaddr, _, filesz, _, _ = struct.unpack_from('<IIQQQQQQ', d, phoff + i * 56)
        if typ == 1 and flags & 1 and vaddr == 0:
            text_off, text_size = off, filesz
    if text_off is None:
        return 0
    words = struct.unpack_from('<%dI' % (text_size // 4), d, text_off)

    def ends_flow(w):
        return w == 0xd65f03c0 or (w & 0xfc000000) == 0x14000000 or (w & 0xfffffc1f) == 0xd61f0000 or w == 0

    rows = [l.rstrip('\n').split('\t') for l in open(tsv, encoding='utf-8')]
    head, rows = rows[0], rows[1:]
    starts = {int(r[0], 16) for r in rows}
    cand = {e for e in entries if 0 <= e < text_size}       # where the game's patched code branches to
    # code after padding
    for i in range(1, len(words)):
        if words[i] and not words[i - 1]:
            j = i - 1
            while j > 0 and not words[j]:
                j -= 1
            if words[j] and ends_flow(words[j]):
                cand.add(i * 4)
    # code pointers
    ptrs = set()
    page = {}
    for i, w in enumerate(words):
        if (w & 0x9f000000) == 0x90000000:
            imm = _sext((((w >> 5) & 0x7ffff) << 2) | ((w >> 29) & 3), 21)
            page[w & 31] = (i, ((i * 4) & ~0xfff) + (imm << 12))
        elif (w & 0xffc00000) == 0x91000000:
            hit = page.get((w >> 5) & 31)
            if hit and i - hit[0] <= 8:
                ptrs.add(hit[1] + ((w >> 10) & 0xfff))
        elif (w & 0x9f000000) == 0x10000000:
            ptrs.add(i * 4 + _sext((((w >> 5) & 0x7ffff) << 2) | ((w >> 29) & 3), 21))
    shoff, = struct.unpack_from('<Q', d, 0x28)
    shnum, = struct.unpack_from('<H', d, 0x3c)
    for k in range(shnum):
        _, typ, _, _, off, size, _, _, _, ent = struct.unpack_from('<IIQQQQIIQQ', d, shoff + k * 64)
        if typ == 4 and ent == 24:                                     # SHT_RELA
            for r in range(size // 24):
                _, info, addend = struct.unpack_from('<QQq', d, off + r * 24)
                if info & 0xffffffff == 1027:
                    ptrs.add(addend)
        elif typ in (2, 11) and ent == 24:                             # SHT_SYMTAB / SHT_DYNSYM
            for r in range(size // 24):
                _, info, _, shndx, value, _ = struct.unpack_from('<IBBHQQ', d, off + r * 24)
                if info & 0xf == 2 and shndx:
                    ptrs.add(value)
    for t in ptrs:
        if 0 < t < text_size and t % 4 == 0 and words[t // 4] and ends_flow(words[t // 4 - 1]):
            cand.add(t)
    # code in the gaps between listed functions (nothing called it directly): its first instruction starts a function
    spans = sorted((int(r[0], 16), int(r[1], 16)) for r in rows)
    edge = 0
    for s0, e0 in spans + [(text_size, text_size)]:
        g = edge
        while g < s0 and not words[g // 4]:
            g += 4
        if g < s0:
            cand.add(g)
        edge = max(edge, e0)
    new = sorted(c for c in cand if c not in starts)
    if not new:
        return 0
    width = len(rows[0]) if rows else len(head)
    blank = lambda: ['', '', '', 'P', 'split'] + [''] * (width - 5)
    out = []
    inside = set()
    for r in rows:
        s0, e0 = int(r[0], 16), int(r[1], 16)
        cuts = [c for c in new if s0 < c < e0]
        inside.update(cuts)
        bounds = [s0] + cuts + [e0]
        for x in range(len(bounds) - 1):
            row = list(r) if x == 0 else blank()
            row[0], row[1], row[2] = '%x' % bounds[x], '%x' % bounds[x + 1], str(bounds[x + 1] - bounds[x])
            if x < len(bounds) - 2:
                row[4] = 'split'
            out.append(row)
    every = sorted(starts | set(new) | {text_size})
    for c in new:
        if c in inside:
            continue
        e = every[bisect.bisect_right(every, c)]                     # up to the next start (a listed one or a new one)
        row = blank()
        row[0], row[1], row[2], row[3] = '%x' % c, '%x' % e, str(e - c), 'G'
        out.append(row)
    out.sort(key=lambda r: int(r[0], 16))
    added = len(out) - len(rows)
    with open(tsv, 'w', encoding='utf-8', newline='\n') as f:
        f.write('\t'.join(head) + '\n')
        f.writelines('\t'.join(r) + '\n' for r in out)
    return added


PAD_BUTTONS = {'A': 'A', 'B': 'B', 'X': 'X', 'Y': 'Y', 'L': 'L', 'R': 'R', 'ZL': 'ZL', 'ZR': 'ZR', 'Plus': 'PLUS',
               'Minus': 'MINUS', 'Up': 'UP', 'Down': 'DOWN', 'Left': 'LEFT', 'Right': 'RIGHT', 'PressLeftStick': 'STICK_L',
               'PressRightStick': 'STICK_R'}


def write_keybinds(syms, out):
    """exefs/keybinds.ini: every button the mod reads through the game's al::isPad{Hold,Trigger,Release}<Button>(int),
    bound to itself; the user rebinds it there (or in the launcher) to another button or to a keyboard key. Returns
    {button: [how it is read]}."""
    used = {}
    for n, defined in syms:
        m = re.match(r'_ZN2al\d+isPad(Hold|Trigger|Release)(\w+?)Ei$', n)
        if m and not defined and m.group(2) in PAD_BUTTONS:
            used.setdefault(PAD_BUTTONS[m.group(2)], set()).add(m.group(1).lower())
    with open(os.path.join(out, 'keybinds.ini'), 'w', encoding='utf-8', newline='\r\n') as f:
        f.write('; The buttons this mod reads (found in its code by tools/exefs/convert.py). Each line: the button the mod\n'
                '; asks for = what it gets instead: a Pro Controller button (A B X Y L R ZL ZR PLUS MINUS UP DOWN LEFT RIGHT\n'
                '; STICK_L STICK_R) or key:<KEY> with a key as in controllers.ini (key:E, key:MOUSE4, key:F5). Read at game start.\n'
                '; Buttons the mod reads in another way (directly from the controller) are not listed and cannot be changed here.\n'
                '[keybinds]\n')
        for btn in sorted(used):
            f.write('%s = %s        ; %s\n' % (btn, btn, ', '.join(sorted(used[btn]))))
    return {k: sorted(v) for k, v in used.items()}


def lift(elf, funcs, base, out, jobs, only=None):
    env = dict(os.environ, RECOMP_ELF=elf, RECOMP_FUNCS=funcs, RECOMP_BASE='0x%x' % base)
    if only:
        env['RECOMP_ONLY'] = only
    txt = run([PY, '-I', os.path.join(REPO, 'tools', 'lifter', 'recomp.py'), 'full', out, str(jobs)], env=env, what='lifting')
    m = re.search(r'functions: (\d+).*instructions: (\d+)\s+not translated: (\d+)', txt)
    return {'functions': int(m.group(1)), 'instructions': int(m.group(2)), 'untranslated': int(m.group(3))} if m else {}


def convert(src, dst, jobs=8):
    if not os.path.isdir(src):
        raise ConvertError('no such folder: %s' % src)
    modules, patches = find_inputs(src)
    if not modules:
        raise ConvertError('no exefs module (subsdk1..9) in this mod')
    image_h = open(os.path.join(REPO, 'build', 'gen', 'image.h')).read()
    build_id = re.search(r'GAME_BUILD_ID "([0-9a-f]+)"', image_h).group(1)[:32].upper()
    ips = [p for p in patches if os.path.basename(p)[:-4].upper().startswith(build_id)]
    if patches and not ips:
        raise ConvertError('the patch is made for another version of the game (its build id: %s; this game: %s)'
                           % (', '.join(os.path.basename(p)[:-4] for p in patches), build_id))
    if not ips:
        raise ConvertError('no IPS patch for this game: the mod is probably an exlaunch mod (it changes the game while it '
                           'runs); those are not supported yet')
    if len(modules) > 1:
        raise ConvertError('mods with more than one module (%s) are not supported yet' % ', '.join(sorted(modules)))
    mod_name, mod_nso = next(iter(modules.items()))
    k = int(mod_name[-1])
    dump = os.path.join(REPO, 'build', 'dump', 'base')
    base = GUEST_BASE + mapped_size(os.path.join(dump, 'exefs', 'main')) + mapped_size(os.path.join(dump, 'exefs', 'subsdk0'))
    if k != 1:
        raise ConvertError('%s: only subsdk1 is supported so far (it follows the game\'s subsdk0)' % mod_name)
    work = os.path.join(dst, 'exefs', '_work')
    if os.path.isdir(work):
        shutil.rmtree(work)
    os.makedirs(os.path.join(work, 'dump', 'elf'))
    out = os.path.join(dst, 'exefs')

    # 1. the module: NSO -> ELF, its functions, lifted at the console address
    nso = open(mod_nso, 'rb').read()
    elf, _ = S.nso_to_elf(nso)
    text_size = S.nso_info(nso)['segments'][0]['size']
    elf_path = os.path.join(out, 'module.elf')
    open(elf_path, 'wb').write(elf)
    shutil.copy(elf_path, os.path.join(work, 'dump', 'elf', mod_name + '.elf'))
    log('module %s: %d KB of code, mapped at %x' % (mod_name, text_size >> 10, base))
    run([PY, '-I', os.path.join(REPO, 'tools', 'extract', 'functions.py'), '--dump', os.path.join(work, 'dump'),
         '--out', os.path.join(work, 'functions'), '--decomp', 'none'], what='finding the module\'s functions')
    tsv = os.path.join(work, 'functions', mod_name + '_functions.tsv')
    entries = set()                                     # the patch's BL / B targets in the module: entries the game calls
    for p_ in ips:
        for off, data in parse_ips(open(p_, 'rb').read()):
            for i in range(0, len(data) - 3, 4):
                w = struct.unpack_from('<I', data, i)[0]
                if w >> 26 in (0x25, 0x05):
                    t = GUEST_BASE + off - 0x100 + i + _sext(w & 0x3ffffff, 26) * 4
                    if base <= t < base + text_size:
                        entries.add(t - base)
    log('function starts found through code pointers, padding and the patch: %d' % refine_functions(elf_path, tsv, entries))
    sub = lift(elf_path, tsv, base, os.path.join(work, 'sub'), jobs)
    log('module lifted: %(functions)d functions, %(instructions)d instructions, %(untranslated)d not translated' % sub)

    # 2. the patch: applied to a copy of main; every branch it writes must land in the module's code
    records = []
    for p in ips:
        records += parse_ips(open(p, 'rb').read())
    main_elf = T.elf('main')
    pm_elf = bytearray(open(main_elf, 'rb').read())
    with open(os.path.join(out, 'main_patches.bin'), 'wb') as f:
        for off, data in records:
            va = off - 0x100                                   # IPS offsets count the NSO header
            pm_elf[0x1000 + va:0x1000 + va + len(data)] = data
            f.write(struct.pack('<II', va, len(data)) + data)
    pm_path = os.path.join(work, 'main_patched.elf')
    open(pm_path, 'wb').write(pm_elf)
    bad = []
    for off, data in records:
        for i in range(0, len(data) - 3, 4):
            w = struct.unpack_from('<I', data, i)[0]
            if w >> 26 in (0x25, 0x05):
                imm = w & 0x3ffffff
                imm -= 0x4000000 if imm & 0x2000000 else 0
                pc = GUEST_BASE + off - 0x100 + i
                t = pc + imm * 4
                if not (base <= t < base + text_size or GUEST_BASE <= t < base):
                    bad.append('%x -> %x' % (pc, t))
    if bad:
        raise ConvertError('branches of the patch land outside the module and the game: %s (a different load layout?)' % ', '.join(bad[:5]))

    # 3. the game functions the patch changes, lifted again from the patched main
    rows = [l.split('\t') for l in open(T.build('functions', 'main_functions.tsv'), encoding='utf-8').read().splitlines()]
    head, rows = rows[0], rows[1:]
    starts = [int(r[0], 16) for r in rows]
    touched = {}
    for off, data in records:
        va = off - 0x100
        j = bisect.bisect_right(starts, va) - 1
        if j >= 0 and va < int(rows[j][1], 16):
            touched[starts[j]] = rows[j]
    with open(os.path.join(work, 'patched_functions.txt'), 'w') as f:
        f.write(' '.join('%x' % (GUEST_BASE + s) for s in sorted(touched)))
    pm = lift(pm_path, T.build('functions', 'main_functions.tsv'), GUEST_BASE, os.path.join(work, 'pm'), jobs,
              only=os.path.join(work, 'patched_functions.txt')) if touched else {'functions': 0}
    log('game functions changed by the patch: %d (lifted again: %d)' % (len(touched), pm.get('functions', 0)))
    if touched:
        # the patched functions import through the runtime's own symbol table (same indices): main's 6 MB of names stay out
        with open(os.path.join(work, 'pm', 'imports.c'), 'w') as f:
            f.write('#include "runtime.h"\nconst DynSym dyn_syms[1] = {{0}};\nconst int dyn_sym_count = 0;\n')

    # 4. glue: the module's imports resolved against the game's symbols; stubs for game functions the DLL calls
    msyms = main_symbols(main_elf)
    syms = module_symbols(elf_path)
    own = module_own(elf_path, base)
    game = sum(1 for n, defined in syms if not defined and n in msyms)
    with open(os.path.join(work, 'exefs_imports.c'), 'w') as f:
        f.write('/* generated by tools/exefs/convert.py */\n#include <stdint.h>\n')
        f.write('const uint64_t exefs_module_base = 0x%xULL;\n' % base)
        f.write('uint64_t sub_dyn_sym_addr[] = {\n')
        for n, defined in syms:
            f.write('  0x%xULL,\n' % ((msyms.get(n) or own_address(n, own)) if not defined else 0))
        f.write('  0 };\n')
        if not touched:
            f.write('#include "runtime.h"\nconst FnEntry pm_fn_table[1] = {{0, 0}};\nconst int pm_fn_table_count = 0;\n')
    defined, wanted = set(), set()
    c_files = {'sub': [], 'pm': []}
    for kind in ('sub', 'pm'):
        d = os.path.join(work, kind)
        if not os.path.isdir(d):
            continue
        for fn in sorted(os.listdir(d)):
            if not fn.endswith('.c'):
                continue
            c_files[kind].append(os.path.join(d, fn))
            txt = open(os.path.join(d, fn), encoding='utf-8', errors='replace').read()
            defined.update(re.findall(r'^void (f_[0-9a-f]+)\(Ctx \*c\) \{', txt, re.M))
            wanted.update(re.findall(r'\b(f_[0-9a-f]+)\(', txt))
    missing = sorted(wanted - defined)
    with open(os.path.join(work, 'exefs_stubs.c'), 'w') as f:
        f.write('/* generated by tools/exefs/convert.py: game functions the DLL calls, reached through call_indirect */\n#include "runtime.h"\n')
        for name in missing:
            f.write('void %s(Ctx *c) { call_indirect(c, 0x%sULL); }\n' % (name, name[2:]))
    log('imports of the module: %d, of them the game\'s: %d; calls into the game through stubs: %d' % (sum(1 for _, d_ in syms if not d_), game, len(missing)))

    # 5. compile and link exefs.dll
    env = vc_env()
    obj = os.path.join(work, 'obj')
    os.makedirs(obj)
    base_flags = ['-c', '-O2', '-w', '-fno-strict-aliasing', '-ffp-contract=off'] + ARCH + ['-I', RUNTIME, '-I', os.path.join(REPO, 'build', 'gen')]
    macros = {
        'sub': ['-Dfn_table=sub_fn_table', '-Dfn_table_count=sub_fn_table_count', '-Ddyn_syms=sub_dyn_syms',
                '-Ddyn_sym_count=sub_dyn_sym_count', '-Dhost_import=sub_host_import'],
        'pm': ['-Dfn_table=pm_fn_table', '-Dfn_table_count=pm_fn_table_count', '-Ddyn_syms=pm_dyn_syms', '-Ddyn_sym_count=pm_dyn_sym_count'],
    }
    objs = []
    jobs_list = [(k, src) for k in ('sub', 'pm') for src in c_files[k]]
    jobs_list += [('glue', os.path.join(work, 'exefs_imports.c')), ('glue', os.path.join(work, 'exefs_stubs.c')), ('glue', os.path.join(RUNTIME, 'exefs_shim.c'))]
    procs = []
    for kind, src in jobs_list:
        o = os.path.join(obj, '%s_%s.obj' % (kind, os.path.basename(src)[:-2]))
        inc = ['-I', os.path.join(work, kind)] if kind in ('sub', 'pm') else []
        procs.append((src, subprocess.Popen([CLANG] + TC.TARGET + base_flags + macros.get(kind, []) + inc + [src, '-o', o], env=env,
                                            stdout=subprocess.PIPE, stderr=subprocess.STDOUT)))
        objs.append(o)
        if len(procs) >= jobs:
            src0, p0 = procs.pop(0)
            if p0.wait():
                raise ConvertError('compiling %s failed:\n%s' % (src0, p0.stdout.read().decode('latin-1')[-3000:]))
    for src0, p0 in procs:
        if p0.wait():
            raise ConvertError('compiling %s failed:\n%s' % (src0, p0.stdout.read().decode('latin-1')[-3000:]))
    dll = os.path.join(out, 'exefs.dll')
    run([CLANG, '-shared'] + TC.TARGET + (['-fuse-ld=lld'] if (env.get('SMO_LINKER') == 'lld' or not TC.WINDOWS) else []) + objs + ['-o', dll], env=env, what='linking exefs.dll')
    for ext in ('.lib', '.exp'):
        if os.path.exists(dll[:-4] + ext):
            os.remove(dll[:-4] + ext)
    binds = write_keybinds(syms, out)
    log('buttons the mod reads: %s' % (', '.join(sorted(binds)) or 'none found'))
    info = {'build_id': build_id, 'buttons': binds, 'module': mod_name, 'base': '%x' % base, 'module_functions': sub.get('functions'),
            'untranslated': sub.get('untranslated'), 'patches': len(records), 'game_functions_replaced': len(touched),
            'imports': sum(1 for _, d_ in syms if not d_), 'game_imports': game,
            # sockets: an online mod, or only Starlight's debug logger (it connects to a PC); the launcher asks the user
            'network': any(n.startswith('_ZN2nn6socket7Connect') for n, d_ in syms if not d_)}
    json.dump(info, open(os.path.join(out, 'convert.json'), 'w'), indent=2)
    shutil.rmtree(work, ignore_errors=True)
    log('exefs.dll: %d KB' % (os.path.getsize(dll) >> 10))
    return info


def main():
    ap = argparse.ArgumentParser(description=__doc__.split('\n')[0])
    ap.add_argument('src')
    ap.add_argument('dst')
    ap.add_argument('--jobs', type=int, default=max(1, (os.cpu_count() or 2) - 2))
    a = ap.parse_args()
    try:
        info = convert(a.src, a.dst, a.jobs)
    except ConvertError as e:
        print('NOT CONVERTED: %s' % e)
        return 1
    print(json.dumps(info))
    return 0


if __name__ == '__main__':
    sys.exit(main())
