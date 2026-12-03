#!/usr/bin/env python3
"""One entry point: from a fresh clone and your own game files to a runnable native build of the game.

    python scripts/setup.py --decrypted <folder> [--target <version>] [--jobs N]

<folder> holds YOUR copy of Super Mario Odyssey as already decrypted files: an ExeFS folder (main, sdk, subsdk0) and a
RomFS folder beside it, for 1.0.0 and optionally for an update (tools/port/import_decrypted.py finds them, up to 5
levels deep). Atlas Recomp decrypts nothing and reads no keys. The console's system fonts are not needed: a Windows
font stands in for them (runtime/nnpl.c), unless you put your own as build/sysdata/fonts/nintendo_*.ttf.

--target is the game version to build: 1.0.0 (the default: the base package alone, into build/) or the version of
your update package (1.4.1: the update applied to the base, into a folder of its own, build/1.4.1/, laid out as build/
is). The imported modules (build/dump) are shared. See tools/target.py.

Nothing of the game is stored in the repository: every step derives its files from your game files into <repo>/build (ignored
by git). Steps run in this order and are resumable: a step whose output exists is skipped (--redo <step> repeats it,
--from <step> repeats it and everything after it); compile, tables and link always run, and only rebuild what changed.

    deps       check Python packages, clang, the Vulkan SDK, SDL3 and the WebView2 SDK
    extract    your ExeFS -> main.elf / sdk.elf, version.json              (tools/port/import_decrypted.py)
    romfs      your RomFS -> build/romfs (hard links where possible)       (tools/port/import_decrypted.py)
    fonts      an update: the system fonts of the 1.0.0 build, if there are any
    functions  every function of main, with exact boundaries                (tools/extract/functions.py)
    names      an update only: names for its main from 1.0.0's, by matching code (tools/port/match_symbols.py)
    lift       AArch64 -> C for every function -> build/lift/main          (tools/lifter/recomp.py)
    compile    the lifted C -> objects (clang -O1, incremental)            (tools/lifter/build_main.py)
    tables     generated headers and tables                                 (tools/lifter/gen_tables.py, gen_sdktest.py)
    sdk        the system-library functions that are lifted too             (tools/lifter/sdklift.py)
    link       host runtime + game library -> build/bin/smo_native.exe      (tools/lifter/build_exe.py)
    check      differential test against Unicorn and link check (only with --only check or --check; minutes)

Other commands:  --status (what is done)   --steps (list)   --only <step>
Tool locations (tools/toolchain.py): LLVM_ROOT (clang 9, default C:/llvm-9.0.0, on Linux deps/llvm-9.0.0), VULKAN_HEADERS (default the Vulkan SDK's Include folder),
SDL3_ROOT (default deps/SDL3-*), WEBVIEW2_ROOT (default deps/webview2-*). Then start the game with scripts/run.py.
"""
import argparse
import glob
import importlib
import os
import subprocess
import sys

REPO = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
BUILD = os.path.join(REPO, 'build')             # the target's build folder, set in main()
T = None                                        # tools/target.py, imported once SMO_TARGET is set
PY = sys.executable


def tool(*parts):
    return os.path.join(REPO, 'tools', *parts)


def exists(*parts):
    return os.path.exists(os.path.join(BUILD, *parts))


def nonempty(*parts):
    p = os.path.join(BUILD, *parts)
    return os.path.isdir(p) and any(os.scandir(p))


def check_deps(a):
    ok = True
    for mod, pip in (('lz4', 'lz4'), ('zstandard', 'zstandard'), ('capstone', 'capstone'),
                     ('unicorn', 'unicorn'), ('numpy', 'numpy'), ('PIL', 'Pillow'), ('yaml', 'pyyaml')):
        try:
            importlib.import_module(mod)
        except ImportError:
            print('  missing Python package %s (pip install %s)' % (mod, pip))
            ok = False
    sys.path.insert(0, os.path.join(REPO, 'tools'))
    import toolchain as TC                       # clang 9 and where the headers are, on Windows and on Linux
    clang, vkh = TC.CLANG, TC.vulkan_headers()
    sdl = os.environ.get('SDL3_ROOT') or next(iter(sorted(glob.glob(os.path.join(REPO, 'deps', 'SDL3-*')))), '')
    wv2 = os.environ.get('WEBVIEW2_ROOT') or next(iter(sorted(glob.glob(os.path.join(REPO, 'deps', 'webview2-*')))[-1:]), '')
    wv2 = os.path.join(wv2, 'build', 'native', 'include', 'WebView2.h') if wv2 else ''
    need = [('clang 9 (LLVM_ROOT)', clang), ('Vulkan SDK headers (VULKAN_HEADERS)', vkh), ('SDL3 (SDL3_ROOT or deps/SDL3-*)', sdl),
            ('WebView2 SDK (WEBVIEW2_ROOT)', wv2), ('shaderc_shared.dll (Vulkan SDK or deps/shaderc)', TC.shaderc_dll())]
    if not TC.WINDOWS:                          # Linux: the C runtime / Windows SDK for the cross build (install.sh)
        need.append(("Microsoft's C runtime and Windows SDK (deps/xwin)", TC.XWIN if TC.xwin_paths() else ''))
    for what, path in need:
        found = bool(path) and os.path.exists(path)
        print('  %-38s %s' % (what, path if found else 'NOT FOUND'))
        ok &= found
    if a.decrypted and not os.path.isdir(a.decrypted):
        print('  game files folder %s does not exist' % a.decrypted)
        ok = False
    return ok


def game_files(a):
    if not a.decrypted:
        raise SystemExit('this step reads your game files: give --decrypted <folder with your decrypted ExeFS and RomFS>')
    return [a.decrypted]


def decomp(a):
    return ['--decomp', a.decomp] if a.decomp else []


# PC port: an update built from decrypted files takes the system fonts of the base build (the same for every version)
LINK_FONTS = ('import os, shutil, sys\n'
              'src, dst = sys.argv[1], sys.argv[2]\n'
              'os.makedirs(dst, exist_ok=True)\n'
              'for f in os.listdir(src):\n'
              '    d = os.path.join(dst, f)\n'
              '    if not os.path.exists(d):\n'
              '        try: os.link(os.path.join(src, f), d)\n'
              '        except OSError: shutil.copy2(os.path.join(src, f), d)\n'
              'print("fonts: %d from the base build" % len(os.listdir(dst)))\n')


def nonempty_abs(p):
    return os.path.isdir(p) and any(os.scandir(p))


# name, what it makes (for --status; in the target's build folder), done test (None: always runs), commands
STEPS = [
    ('deps', 'tools found', None, None),
    ('extract', 'build/dump', lambda: os.path.exists(T.elf('main')),
     lambda a: [[PY, tool('port', 'import_decrypted.py')] + game_files(a) + ['--version', T.TARGET]]),
    ('romfs', 'romfs', lambda: nonempty('romfs'),
     lambda a: [[PY, tool('port', 'import_decrypted.py')] + game_files(a) + ['--version', T.TARGET]]),
    # optional: without them a Windows font stands in (runtime/nnpl.c); an update shares the 1.0.0 build's
    ('fonts', 'sysdata/fonts', lambda: nonempty('sysdata', 'fonts'),
     lambda a: [[PY, '-c', LINK_FONTS, os.path.join(REPO, 'build', 'sysdata', 'fonts'), T.build('sysdata', 'fonts')]]
     if not T.IS_BASE and nonempty_abs(os.path.join(REPO, 'build', 'sysdata', 'fonts')) else []),
    ('functions', 'functions', lambda: exists('functions', 'main_functions.tsv'),
     lambda a: [[PY, tool('extract', 'functions.py')] + decomp(a)]),
    ('names', 'functions/symbol_map.tsv', lambda: T.IS_BASE or exists('functions', 'symbol_map.tsv'),
     lambda a: [] if T.IS_BASE else [[PY, tool('port', 'match_symbols.py'), '--version', T.TARGET]]),
    ('lift', 'lift/main', lambda: exists('lift', 'main', 'table.c'),
     lambda a: [[PY, tool('lifter', 'recomp.py'), 'full']]),
    ('compile', 'obj/main', None, lambda a: [[PY, tool('lifter', 'build_main.py'), str(a.jobs)]]),
    ('tables', 'gen', None,
     lambda a: [[PY, tool('lifter', 'gen_tables.py')], [PY, tool('lifter', 'gen_sdktest.py')]]),
    ('sdk', 'gen/sdklift_gen.c', lambda: exists('gen', 'sdklift_report.txt'),
     lambda a: [[PY, tool('lifter', 'sdklift.py'), 'gen']]),
    ('link', 'bin/smo_native.exe', None, lambda a: [[PY, tool('lifter', 'build_exe.py')]]),
    ('check', 'difftest + linkcheck', None,
     lambda a: [[PY, tool('lifter', 'difftest.py'), 'all'], [PY, tool('lifter', 'linkcheck.py')]]),
]
NAMES = [s[0] for s in STEPS]


def main():
    ap = argparse.ArgumentParser(description=__doc__.split('\n')[0])
    ap.add_argument('--target', default='1.0.0', help='game version to build: 1.0.0 (the base package, into build/) or '
                                                      'your update\'s version (into build/<version>/)')
    ap.add_argument('--decrypted', '--game-files', dest='decrypted',
                    help='folder with your copy of the game as decrypted ExeFS and RomFS (one or more versions; the one '
                    'of --target is used): tools/port/import_decrypted.py')
    ap.add_argument('--decomp', help='a local OdysseyDecomp clone (optional: names in the function list, a version check)')
    ap.add_argument('--jobs', type=int, default=max(1, (os.cpu_count() or 2) - 2))
    ap.add_argument('--status', action='store_true')
    ap.add_argument('--steps', action='store_true')
    ap.add_argument('--only', choices=NAMES)
    ap.add_argument('--redo', choices=NAMES)
    ap.add_argument('--from', dest='from_step', choices=NAMES)
    ap.add_argument('--check', action='store_true', help='also run the check step at the end')
    a = ap.parse_args()
    global T, BUILD
    os.environ['SMO_TARGET'] = a.target                    # every step's tools read it (tools/target.py)
    sys.path.insert(0, os.path.join(REPO, 'tools'))
    T = importlib.import_module('target')
    BUILD = T.BUILD

    if a.steps:
        print('\n'.join(NAMES))
        return
    if a.status:
        print('target %s: %s' % (T.TARGET, os.path.relpath(BUILD, REPO)))
        for name, made, done, _ in STEPS:
            state = 'runs every time (incremental)' if done is None else ('done' if done() else 'to do')
            print('  %-10s %-28s %s' % (name, made, state if name not in ('deps', 'check') else 'on demand'))
        return

    if a.only:
        todo = [a.only]
    else:
        todo = [n for n in NAMES if n != 'check' or a.check]
    first = NAMES.index(a.from_step) if a.from_step else None
    for name, made, done, cmds in STEPS:
        if name not in todo:
            continue
        forced = a.only == name or a.redo == name or (first is not None and NAMES.index(name) >= first)
        if name == 'deps':
            print('[deps]')
            if not check_deps(a):
                raise SystemExit('some tools are missing (see BUILDING.md)')
            continue
        if done is not None and done() and not forced:
            print('[%s] done (%s)' % (name, made))
        else:
            for cmd in cmds(a):
                print('[%s] %s' % (name, ' '.join(os.path.relpath(c, REPO) if c.startswith(REPO) else c for c in cmd[1:])), flush=True)
                r = subprocess.run(cmd, cwd=REPO)
                if r.returncode != 0:
                    raise SystemExit('[%s] failed (exit code %d); fix the cause and run setup again, it resumes here' % (name, r.returncode))
        if name == 'extract' and not T.IS_BASE and T.update_version() != T.TARGET:
            raise SystemExit('--target %s: the update package in build/dump is %s' % (T.TARGET, T.update_version() or 'missing'))
    if 'link' in todo:
        print('\nBuilt: %s. Start the game with: python scripts/run.py <run name>%s --seconds 300'
              % (os.path.relpath(T.build('bin', 'smo_native.exe'), REPO), '' if T.IS_BASE else ' --target ' + T.TARGET))


if __name__ == '__main__':
    main()
