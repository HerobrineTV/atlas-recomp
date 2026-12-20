"""How the game is started: on Windows directly; on Linux with Wine or Proton, since the build is a Windows program
(tools/toolchain.py).

    command(exe)      -> the command line that starts exe (a list)
    env(base)         -> the environment for it (the Wine prefix, Proton's settings)
    win_path(path)    -> a path as the game sees it (Linux: Z:\\home\\..., Wine's drive for /)

On Linux, SMO_WINE chooses the runner, as a command line: e.g. "wine", "umu-run" (Proton outside Steam, from the
umu-launcher project), "proton" (the one Steam installed) or a full path, also of a `proton` script. Without it:
umu-run if it is installed, else wine, else Steam's Proton (SteamOS and the Steam Deck have neither of the other two).
The Wine prefix is SMO_WINEPREFIX, else WINEPREFIX, else ~/.local/share/atlas-recomp/prefix (made on the first start);
Proton keeps its own in ~/.local/share/atlas-recomp/proton.
Co-op over Steam needs Proton with Steam running: plain Wine has no Steam client inside the prefix.
"""
import os
import re
import shlex
import shutil

WINDOWS = os.name == 'nt'


def steam_roots():
    """Steam's own folders on this system (the package's, the flatpak's), each once."""
    out = []
    for p in ('~/.local/share/Steam', '~/.steam/root', '~/.steam/steam', '~/.var/app/com.valvesoftware.Steam/.local/share/Steam'):
        p = os.path.realpath(os.path.expanduser(p))
        if os.path.isdir(p) and p not in out:
            out.append(p)
    return out


def steam_libraries():
    """Every Steam library: the Steam folders and those of libraryfolders.vdf (a second drive, the SD card)."""
    out = list(steam_roots())
    for root in steam_roots():
        try:
            with open(os.path.join(root, 'steamapps', 'libraryfolders.vdf'), encoding='utf-8', errors='replace') as f:
                paths = re.findall(r'"path"\s+"([^"]+)"', f.read())
        except OSError:
            continue
        for p in paths:
            p = os.path.realpath(p.replace('\\\\', '\\'))
            if os.path.isdir(p) and p not in out:
                out.append(p)
    return out


def protons():
    """The `proton` scripts Steam has installed, the best one first: the highest numbered version, Valve's before a
    community build of the same number, Experimental and others after them."""
    found = []
    places = [os.path.join(r, 'compatibilitytools.d') for r in steam_roots()]
    places += [os.path.join(lib, 'steamapps', 'common') for lib in steam_libraries()]
    for place in places:
        try:
            names = os.listdir(place)
        except OSError:
            continue
        for n in names:
            script = os.path.join(place, n, 'proton')
            if 'proton' not in n.lower() or not os.path.isfile(script):
                continue
            if not any(os.path.isdir(os.path.join(place, n, d)) for d in ('files', 'dist')) \
                    and not os.path.isfile(os.path.join(place, n, 'proton_dist.tar')):
                continue                                        # still being installed
            m = re.search(r'[Pp]roton[ -]?(\d+)[.-](\d+)', n)
            version = (int(m.group(1)), int(m.group(2)) if n.startswith('Proton ') else 0) if m else (0, 0)
            found.append((version, n.startswith('Proton'), n, script))
    return [f[3] for f in sorted(found, reverse=True)]


def proton_command(script):
    """Proton as Steam starts it: inside the Steam runtime it was built for, when that is installed too."""
    try:
        with open(os.path.join(os.path.dirname(script), 'toolmanifest.vdf'), encoding='utf-8', errors='replace') as f:
            needs = re.search(r'"require_tool_appid"\s+"(\d+)"', f.read())
    except OSError:
        needs = None
    name = {'1391110': 'SteamLinuxRuntime_soldier', '1628350': 'SteamLinuxRuntime_sniper',
            '4183110': 'SteamLinuxRuntime_4'}.get(needs.group(1)) if needs else None
    for lib in steam_libraries() if name else ():
        entry = os.path.join(lib, 'steamapps', 'common', name, '_v2-entry-point')
        if os.path.isfile(entry):
            return [entry, '--verb=waitforexitandrun', '--', script, 'waitforexitandrun']
    return [script, 'waitforexitandrun']


def runner():
    if WINDOWS:
        return []
    want = os.environ.get('SMO_WINE', '')
    if want and want != 'proton':
        words = shlex.split(want)
        return proton_command(words[0]) if len(words) == 1 and os.path.basename(words[0]) == 'proton' else words
    for cand in () if want else ('umu-run', 'wine'):
        p = shutil.which(cand)
        if p:
            return [p]
    found = protons()
    return proton_command(found[0]) if found else []


def proton_script(cmd=None):
    """The `proton` script the runner is, or ''."""
    for w in runner() if cmd is None else cmd:
        if os.path.basename(w) == 'proton':
            return w
    return ''


def steamos():
    """Whether this is SteamOS (the Steam Deck's system), from /etc/os-release."""
    try:
        with open('/etc/os-release', encoding='utf-8', errors='replace') as f:
            return bool(re.search(r'^ID="?steamos"?\s*$', f.read(), re.M))
    except OSError:
        return False


def steam_deck():
    """Whether this is a Steam Deck (Jupiter: LCD, Galileo: OLED), whatever system runs on it."""
    try:
        with open('/sys/class/dmi/id/product_name', encoding='utf-8', errors='replace') as f:
            return f.read().strip() in ('Jupiter', 'Galileo')
    except OSError:
        return False


def available():
    """'' when the game can start here, else what is missing (for the launcher and run.py)."""
    if WINDOWS or runner():
        return ''
    return ('Neither Wine nor Proton was found: install Proton in Steam (Library, Tools, "Proton Experimental") '
            'or Wine 9 or newer, or set SMO_WINE')


def command(exe):
    return runner() + [exe]


def prefix():
    return (os.environ.get('SMO_WINEPREFIX') or os.environ.get('WINEPREFIX')
            or os.path.join(os.path.expanduser('~'), '.local', 'share', 'atlas-recomp', 'prefix'))


def env(base=None):
    e = dict(os.environ if base is None else base)
    if WINDOWS:
        return e
    run = runner()
    e.setdefault('WINEDEBUG', '-all')                 # Wine's own messages would fill the game's log
    if proton_script(run):
        data = proton_data()
        os.makedirs(data, exist_ok=True)
        e['STEAM_COMPAT_DATA_PATH'] = data
        e.pop('WINEPREFIX', None)                     # Proton makes its own in there
        roots = steam_roots()
        if roots:
            e.setdefault('STEAM_COMPAT_CLIENT_INSTALL_PATH', roots[0])
        repo = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
        # what the runtime's container has to show the game besides the home folder: this folder and the game files
        # (build/romfs is a link to them when they are on another drive), e.g. both on the SD card
        mounts = [e['STEAM_COMPAT_MOUNTS']] if e.get('STEAM_COMPAT_MOUNTS') else []
        for p in [repo] + [os.path.realpath(os.path.join(repo, 'build', *v, 'romfs')) for v in ((), ('1.4.1',))]:
            if os.path.isdir(p) and p not in mounts:
                mounts.append(p)
        e['STEAM_COMPAT_MOUNTS'] = ':'.join(mounts)
        e.setdefault('STEAM_COMPAT_INSTALL_PATH', repo)
    else:
        e.setdefault('WINEPREFIX', prefix())
        os.makedirs(e['WINEPREFIX'], exist_ok=True)
    if 'umu-run' in ' '.join(run):
        e.setdefault('GAMEID', 'umu-default')          # umu-run: no protonfix of a store game applies
        e.setdefault('PROTONPATH', 'GE-Proton')        # its own Proton build, fetched on the first start
    for k in ('SMO_USERDATA',):                       # paths the game reads: as Windows paths
        if e.get(k, '').startswith('/'):
            e[k] = win_path(e[k])
    return e


def log_to(e, log):
    """Proton starts the game through its own steam.exe, which does not pass the output on: the game writes its log itself."""
    if not WINDOWS and proton_script():
        e['SMO_LOG_FILE'] = win_path(os.path.abspath(log))


def proton_data():
    return os.environ.get('SMO_WINEPREFIX') or os.path.join(os.path.expanduser('~'), '.local', 'share', 'atlas-recomp', 'proton')


def stop():
    """Ends what still runs in the project's own Proton prefix (nobody else's programs are in it)."""
    script = proton_script()
    pfx = os.path.join(proton_data(), 'pfx')
    for d in ('files', 'dist') if script and os.path.isdir(pfx) else ():
        server = os.path.join(os.path.dirname(script), d, 'bin', 'wineserver')
        if os.path.isfile(server):
            import subprocess
            try:
                subprocess.run([server, '-k'], env=dict(os.environ, WINEPREFIX=pfx), capture_output=True, timeout=10)
            except (OSError, subprocess.TimeoutExpired):
                pass
            return


def win_path(path):
    if WINDOWS or not path.startswith('/'):
        return path
    return 'Z:' + path.replace('/', '\\')


if __name__ == '__main__':          # python tools/wine.py <program> [args]: runs a Windows program the way the game runs
    import subprocess
    import sys
    if len(sys.argv) < 2:
        sys.exit('usage: python tools/wine.py <program.exe> [args], or --runner: prints what starts the game')
    if available():
        sys.exit(available())
    if sys.argv[1] == '--runner':
        print(proton_script() or ' '.join(runner()))
        sys.exit(0)
    sys.exit(subprocess.run(command(sys.argv[1]) + sys.argv[2:], env=env()).returncode)
