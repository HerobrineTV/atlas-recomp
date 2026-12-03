"""Name the host function at an offset of an exe, from the linker map build_exe.py writes
(link.exe /MAP format, or lld-link /lldmap with SMO_LINKER=lld).

    python tools/lifter/mapaddr.py <exe.map> <offset hex> [<offset hex> ...]

Offsets are what a crash report prints ("in smo_test.exe at offset 0x...": relative to the module base).
"""
import re
import sys


def load(path):
    base, syms, obj = 0x140000000, [], ''
    for line in open(path, encoding='latin-1'):
        m = re.match(r'\s*Preferred load address is ([0-9a-fA-F]+)', line)
        if m:
            base = int(m.group(1), 16)
        m = re.match(r'\s*[0-9a-fA-F]{4}:[0-9a-fA-F]{8}\s+(\S+)\s+([0-9a-fA-F]{16})\s+[f ]\s*(\S*)', line)
        if m:
            syms.append((int(m.group(2), 16), m.group(1), m.group(3)))
            continue
        # lld-link: "<rva> <size> <align>  <object>:(<section>)" then the symbols in it as "<rva> <size> 0  <name>"
        m = re.match(r'([0-9a-fA-F]{8}) [0-9a-fA-F]{8} +\d+ {9}(\S.*)$', line.rstrip())
        if m:
            obj = m.group(2).rsplit(':(', 1)[0]
            continue
        m = re.match(r'([0-9a-fA-F]{8}) [0-9a-fA-F]{8} +0 {17}(\S+)$', line.rstrip())
        if m:
            syms.append((base + int(m.group(1), 16), m.group(2), re.split(r'[\\/]', obj)[-1]))
    syms = sorted(set(syms))
    return base, syms


def main():
    base, syms = load(sys.argv[1])
    for off in sys.argv[2:]:
        a = base + int(off, 16)
        best = None
        for s in syms:
            if s[0] <= a:
                best = s
            else:
                break
        if best:
            print('0x%s -> %s+0x%x  (%s)' % (off, best[1], a - best[0], best[2]))
        else:
            print('0x%s -> ?' % off)


if __name__ == '__main__':
    main()
