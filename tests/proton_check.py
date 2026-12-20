"""Linux: which Proton tools/wine.py picks and how it starts it, with a made-up Steam folder (no Steam needed).

    python3 tests/proton_check.py
"""
import os
import stat
import subprocess
import sys
import tempfile

REPO = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
WINE = os.path.join(REPO, 'tools', 'wine.py')
failed = 0


def check(what, got, want):
    global failed
    ok = got == want
    failed += not ok
    print('%s  %s%s' % ('ok    ' if ok else 'FAILED', what, '' if ok else '\n        got  %r\n        want %r' % (got, want)))


def script(path, text):
    os.makedirs(os.path.dirname(path), exist_ok=True)
    with open(path, 'w', newline='\n') as f:
        f.write(text)
    os.chmod(path, os.stat(path).st_mode | stat.S_IXUSR)


def tool(place, name, needs=None, complete=True):
    d = os.path.join(place, name)
    # says what it was called with, as the real one would pass it on
    script(os.path.join(d, 'proton'), '#!/bin/sh\necho "proton:$(basename "$(dirname "$0")") $*"\n'
                                      'echo "data:$STEAM_COMPAT_DATA_PATH client:$STEAM_COMPAT_CLIENT_INSTALL_PATH prefix:$WINEPREFIX"\n'
                                      'echo "mounts:$STEAM_COMPAT_MOUNTS"\nexit 7\n')
    if complete:
        os.makedirs(os.path.join(d, 'files', 'bin'))
    if needs:
        with open(os.path.join(d, 'toolmanifest.vdf'), 'w') as f:
            f.write('"manifest"\n{\n  "version" "2"\n  "require_tool_appid" "%s"\n}\n' % needs)
    return os.path.join(d, 'proton')


if os.name == 'nt':
    sys.exit('for Linux only')
with tempfile.TemporaryDirectory() as t:
    t = os.path.realpath(t)
    home, card = os.path.join(t, 'home'), os.path.join(t, 'SD card')
    steam = os.path.join(home, '.local', 'share', 'Steam')
    common, common2 = os.path.join(steam, 'steamapps', 'common'), os.path.join(card, 'steamapps', 'common')
    os.makedirs(common)
    os.makedirs(common2)
    os.makedirs(os.path.join(home, '.steam'))
    os.symlink(steam, os.path.join(home, '.steam', 'root'))
    with open(os.path.join(steam, 'steamapps', 'libraryfolders.vdf'), 'w') as f:
        f.write('"libraryfolders"\n{\n "0"\n {\n  "path"\t\t"%s"\n }\n "1"\n {\n  "path"\t\t"%s"\n }\n}\n' % (steam, card))
    # a PATH with Python's and the shell's programs, and neither wine nor umu-run
    bare = os.path.join(t, 'bin')
    os.makedirs(bare)
    for p in ('sh', 'basename', 'dirname'):
        os.symlink(next(d + '/' + p for d in ('/usr/bin', '/bin') if os.path.exists(d + '/' + p)), os.path.join(bare, p))
    env = {'HOME': home, 'PATH': bare, 'LANG': 'C.UTF-8'}

    def run(*args, **more):
        r = subprocess.run([sys.executable, WINE, *args], env=dict(env, **more), capture_output=True, text=True)
        return r.returncode, (r.stdout + r.stderr).strip()

    r = run('--runner')
    check('nothing installed: says so', (r[0], 'Proton' in r[1]), (1, True))
    exp = tool(common, 'Proton - Experimental')
    check('only Experimental', run('--runner'), (0, exp))
    tool(os.path.join(steam, 'compatibilitytools.d'), 'GE-Proton9-27')
    p9 = tool(common, 'Proton 9.0 (Beta)')
    check('the numbered one before Experimental', run('--runner'), (0, p9))
    p10 = tool(common2, 'Proton 10.0', needs='1628350')
    tool(common, 'Proton 11.0', complete=False)
    check('the newest complete one, in the second library', run('--runner'), (0, p10))
    code, out = run('/x/game.exe', 'a b')
    check('without its runtime: started directly', (code, out.split('\n')[0]), (7, 'proton:Proton 10.0 waitforexitandrun /x/game.exe a b'))
    data = os.path.join(home, '.local', 'share', 'atlas-recomp', 'proton')
    r = subprocess.run([sys.executable, '-c', 'import sys; sys.path.insert(0, %r); import wine; e = {}; wine.log_to(e, "/x/a b.log"); print(e)'
                        % os.path.dirname(WINE)], env=env, capture_output=True, text=True)
    check('the game writes its own log', r.stdout.strip(), str({'SMO_LOG_FILE': 'Z:\\x\\a b.log'}))
    check('its folders', out.split('\n')[1], 'data:%s client:%s prefix:' % (data, steam))
    check('the container sees this folder', REPO in out.split('mounts:')[1].split('\n')[0].split(':'), True)
    entry = os.path.join(common, 'SteamLinuxRuntime_sniper', '_v2-entry-point')
    script(entry, '#!/bin/sh\necho "runtime $1"\nshift 2\nexec "$@"\n')
    code, out = run('/x/game.exe')
    check('inside the runtime it was built for', (code, out.split('\n')[:2]),
          (7, ['runtime --verb=waitforexitandrun', 'proton:Proton 10.0 waitforexitandrun /x/game.exe']))
    check('SMO_WINE=<proton script>', run('--runner', SMO_WINE=exp.replace(' ', '\\ ')), (0, exp))
    script(os.path.join(bare, 'wine'), '#!/bin/sh\necho "wine $* prefix:$WINEPREFIX"\n')
    check('an installed wine stays first', run('--runner'), (0, os.path.join(bare, 'wine')))
    check('wine keeps its prefix', run('/x/game.exe')[1], 'wine /x/game.exe prefix:' + os.path.join(home, '.local', 'share', 'atlas-recomp', 'prefix'))
    check('SMO_WINE=proton', run('--runner', SMO_WINE='proton'), (0, p10))
print('%d failed' % failed)
sys.exit(bool(failed))
