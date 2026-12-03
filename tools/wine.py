"""How the game is started: on Windows directly; on Linux with Wine or Proton, since the build is a Windows program
(tools/toolchain.py).

    command(exe)      -> the command line that starts exe (a list)
    env(base)         -> the environment for it (the Wine prefix, Proton's settings)
    win_path(path)    -> a path as the game sees it (Linux: Z:\\home\\..., Wine's drive for /)

On Linux, SMO_WINE chooses the runner, as a command line: e.g. "wine", "umu-run" (Proton outside Steam, from the
umu-launcher project) or a full path. Without it: umu-run if it is installed, else wine. The Wine prefix is
SMO_WINEPREFIX, else WINEPREFIX, else ~/.local/share/atlas-recomp/prefix (made on the first start).
Co-op over Steam needs Proton started by Steam (add Atlas Recomp's launcher as a non-Steam game, Proton on): plain
Wine has no Steam client inside the prefix.
"""
import os
import shlex
import shutil

WINDOWS = os.name == 'nt'


def runner():
    if WINDOWS:
        return []
    if os.environ.get('SMO_WINE'):
        return shlex.split(os.environ['SMO_WINE'])
    for cand in ('umu-run', 'wine'):
        p = shutil.which(cand)
        if p:
            return [p]
    return []


def available():
    """'' when the game can start here, else what is missing (for the launcher and run.py)."""
    if WINDOWS or runner():
        return ''
    return 'Neither Wine nor umu-run (Proton) was found: install Wine 9 or newer, or set SMO_WINE'


def command(exe):
    return runner() + [exe]


def prefix():
    return (os.environ.get('SMO_WINEPREFIX') or os.environ.get('WINEPREFIX')
            or os.path.join(os.path.expanduser('~'), '.local', 'share', 'atlas-recomp', 'prefix'))


def env(base=None):
    e = dict(os.environ if base is None else base)
    if WINDOWS:
        return e
    e.setdefault('WINEPREFIX', prefix())
    os.makedirs(e['WINEPREFIX'], exist_ok=True)
    e.setdefault('WINEDEBUG', '-all')                 # Wine's own messages would fill the game's log
    if 'umu-run' in ' '.join(runner()):
        e.setdefault('GAMEID', 'umu-default')          # umu-run: no protonfix of a store game applies
        e.setdefault('PROTONPATH', 'GE-Proton')        # its own Proton build, fetched on the first start
    for k in ('SMO_USERDATA',):                       # paths the game reads: as Windows paths
        if e.get(k, '').startswith('/'):
            e[k] = win_path(e[k])
    return e


def win_path(path):
    if WINDOWS or not path.startswith('/'):
        return path
    return 'Z:' + path.replace('/', '\\')


if __name__ == '__main__':          # python tools/wine.py <program> [args]: runs a Windows program the way the game runs
    import subprocess
    import sys
    if len(sys.argv) < 2:
        sys.exit('usage: python tools/wine.py <program.exe> [args]')
    if available():
        sys.exit(available())
    sys.exit(subprocess.run(command(sys.argv[1]) + sys.argv[2:], env=env()).returncode)
