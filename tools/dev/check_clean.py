"""Checks that nothing of the game, no keys and no local paths get into the repository.

    python tools/dev/check_clean.py            every tracked file, every new file git does not ignore, and what is staged
    python tools/dev/check_clean.py --staged   only what is staged (for a pre-commit hook)

Looks for:
  - file types that are game data, console formats or build output (nsp, xci, nca, nso, keys, bin, szs, sarc, bfres,
    bntx, dll, exe, ...);
  - large binary files outside launcher/web/img;
  - key material (prod.keys / title.keys lines: a key name and a long hex value) and local paths (a dump folder,
    C:\\Users\\...);
  - generated lifter code (build/, gen*/ folders, functions*.tsv / .json, lifted c_XXXX.c, funcs.h, table.c).
Exits 1 with a list when it finds something, 0 when the tree is clean. It only reads; it changes nothing.
"""
import os
import re
import subprocess
import sys

REPO = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
SELF = 'tools/dev/check_clean.py'

BAD_EXT = {
    # console packages, executables and their pieces
    'nsp', 'nsz', 'xci', 'xcz', 'nca', 'ncz', 'nso', 'nro', 'nrr', 'npdm', 'kip', 'elf', 'ips', 'pchtxt',
    # keys and save data
    'keys', 'key', 'bin', 'sav', 'dat',
    # game data formats
    'szs', 'sarc', 'bfres', 'bntx', 'byml', 'byaml', 'bfsha', 'bfsar', 'bfstm', 'bfwav', 'bars', 'bwav', 'msbt',
    'msbp', 'bflyt', 'bflan', 'bflim', 'bffnt', 'bfttf', 'bfotf', 'bgsh', 'bfsh', 'pack', 'zs', 'yaz0', 'nvn',
    # build output
    'dll', 'exe', 'lib', 'obj', 'o', 'a', 'pdb', 'exp', 'ilk', 'spv', 'pyc',
}
IMG_DIR = 'launcher/web/img/'
# third-party files shipped on purpose (each with its README beside it)
ALLOWED = {'third_party/steamworks/win64/steam_api64.dll'}
BIG = 256 * 1024                      # a binary file above this size outside launcher/web/img
GENERATED = [
    (re.compile(r'(^|/)build/'), 'build output'),
    (re.compile(r'(^|/)gen[^/]*/'), 'generated folder (gen*/)'),
    (re.compile(r'(^|/)[^/]*functions[^/]*\.(tsv|json)$'), 'function list (functions*.tsv/json)'),
    (re.compile(r'(^|/)c_[0-9a-f]{4}\.c$'), 'lifted code (c_XXXX.c)'),
    (re.compile(r'(^|/)(funcs\.h|table\.c|fn_table\.c)$'), 'lifter table'),
    (re.compile(r'(^|/)(work|userdata|mods)/'), 'local working folder'),
]
STRINGS = [
    (re.compile(rb'(?im)^\s*[a-z0-9_]*(key|kek|keyblob|seed)[a-z0-9_]*\s*=\s*[0-9a-f]{32,}\s*$'), 'key material (a prod.keys / title.keys line)'),
    (re.compile(rb'(?m)^\s*[0-9a-f]{32}\s*=\s*[0-9a-f]{32}\s*$'), 'key material (a title.keys line)'),
    (re.compile(rb'(?i)RomsDecomp'), 'local dump folder (RomsDecomp)'),
    (re.compile(rb'(?i)\b[A-Z]:[\\/]+Users[\\/]+'), 'local user path (C:\\Users\\...)'),
]


def git(*args):
    return subprocess.run(['git', '-C', REPO] + list(args), capture_output=True, check=True).stdout


def files(staged_only):
    staged = [p for p in git('diff', '--cached', '--name-only', '--diff-filter=ACMR', '-z').decode('utf-8').split('\0') if p]
    if staged_only:
        return staged, set(staged)
    tracked = [p for p in git('ls-files', '-z').decode('utf-8').split('\0') if p]
    new = [p for p in git('ls-files', '--others', '--exclude-standard', '-z').decode('utf-8').split('\0') if p]   # what `git add -A` would take
    return sorted(set(tracked) | set(staged) | set(new)), set(staged)


def content(path, staged):
    if path in staged:
        try:
            return git('show', ':' + path)
        except subprocess.CalledProcessError:
            return None
    full = os.path.join(REPO, path)
    if not os.path.isfile(full):
        return None                    # deleted in the working tree: the index still has it, but nothing to read
    with open(full, 'rb') as f:
        return f.read()


def is_binary(data):
    return b'\0' in data[:8192]


def check(staged_only=False):
    paths, staged = files(staged_only)
    hits = []
    for p in paths:
        if p in ALLOWED:
            continue
        ext = p.rsplit('.', 1)[-1].lower() if '.' in os.path.basename(p) else ''
        if ext in BAD_EXT:
            hits.append((p, 'file type .%s (game data, keys or build output)' % ext))
        for rx, what in GENERATED:
            if rx.search(p):
                hits.append((p, what))
        data = content(p, staged)
        if data is None:
            continue
        if is_binary(data):
            if len(data) > BIG and not p.startswith(IMG_DIR):
                hits.append((p, 'binary file of %d KB outside %s' % (len(data) >> 10, IMG_DIR)))
            continue
        if p == SELF:
            continue                   # names the patterns it looks for
        for rx, what in STRINGS:
            m = rx.search(data)
            if m:
                line = data.count(b'\n', 0, m.start()) + 1
                hits.append(('%s:%d' % (p, line), what))
    return len(paths), hits


def main():
    staged_only = '--staged' in sys.argv[1:]
    n, hits = check(staged_only)
    if hits:
        print('check_clean: %d problem(s) in %d %s file(s):' % (len(hits), n, 'staged' if staged_only else 'tracked/new/staged'))
        for where, what in hits:
            print('  %-60s %s' % (where, what))
        print('Remove these from the commit (git rm --cached <file>) or fix the lines, then run the check again.')
        return 1
    print('check_clean: %d %s file(s), nothing found' % (n, 'staged' if staged_only else 'tracked/new/staged'))
    return 0


if __name__ == '__main__':
    sys.exit(main())
