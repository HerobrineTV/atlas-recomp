"""Check the launcher's updater (launcher/updater.py) on a simulated older installation.

    python tests/updater_check.py            offline: a fake release served to the updater, nothing goes to the internet
    python tests/updater_check.py --live     also the real newest GitHub release over a copy marked as version 0.0.1
                                             (downloads the release zip, about 45 MB)

Each case builds a small installation in build/test/updater/ (a copy of launcher/updater.py, version.txt with an older
version, a launcher exe, program files and the user's own files: graphics.ini, a save, launcher settings, a mod) and
updates it. Checked: the update is found, program files and the exe are replaced, the user's files are byte for byte
the same, the launcher offers to rebuild afterwards, and a failed or false download changes nothing (or is rolled back).
"""
import argparse
import hashlib
import importlib.util
import io
import json
import os
import shutil
import sys
import urllib.error
import zipfile

REPO = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
WORK = os.path.join(REPO, 'build', 'test', 'updater')
EXE = 'Atlas Recomp.exe' if os.name == 'nt' else 'Atlas Recomp'
ASSET = 'AtlasRecomp-windows.zip' if os.name == 'nt' else 'AtlasRecomp-linux.zip'

OLD_PROGRAM = {'launcher/version.txt': '0.6.9', 'launcher/server.py': '# old server', 'README.md': 'old readme',
               EXE: 'old exe'}
USER = {'build/config/graphics.ini': 'resolution_scale = 0.5\n', 'build/userdata/save/File0.bin': 'my save',
        'launcher/data/settings.json': '{"ui_language": "de"}', 'mods/my-mod/romfs/a.txt': 'my mod',
        'userdata-test/save/File1.bin': 'other save', 'local.cmd': 'set X=1', '.venv/pyvenv.cfg': 'home = x'}
NEW_PROGRAM = {'launcher/version.txt': '0.7.0', 'launcher/server.py': '# new server', 'README.md': 'new readme',
               'docs/UPDATER_NEW.md': 'a new file', EXE: 'new exe'}
# a release that (wrongly) carries user files: the updater must leave them alone
HOSTILE = {'build/config/graphics.ini': 'overwritten', 'mods/my-mod/romfs/a.txt': 'overwritten',
           'launcher/data/settings.json': '{}', 'userdata-test/save/File1.bin': 'overwritten'}

ok = True


def expect(cond, what):
    global ok
    print(('  ok    ' if cond else '  FAIL  ') + what)
    ok &= bool(cond)


def write(root, files):
    for rel, text in files.items():
        p = os.path.join(root, rel)
        os.makedirs(os.path.dirname(p), exist_ok=True)
        with open(p, 'w', encoding='utf-8') as f:
            f.write(text)


def read(root, rel):
    try:
        return open(os.path.join(root, rel), encoding='utf-8').read()
    except OSError:
        return None


def make_install(name, version='0.6.9'):
    root = os.path.join(WORK, name)
    shutil.rmtree(root, ignore_errors=True)
    write(root, dict(OLD_PROGRAM, **{'launcher/version.txt': version}))
    write(root, USER)
    with open(os.path.join(root, 'launcher', 'update.json'), 'w') as f:
        json.dump({'repo': 'HerobrineTV/atlas-recomp'}, f)
    shutil.copy2(os.path.join(REPO, 'launcher', 'updater.py'), os.path.join(root, 'launcher', 'updater.py'))
    spec = importlib.util.spec_from_file_location('updater_' + name, os.path.join(root, 'launcher', 'updater.py'))
    mod = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(mod)
    return root, mod


def make_zip(files):
    buf = io.BytesIO()
    with zipfile.ZipFile(buf, 'w', zipfile.ZIP_DEFLATED) as z:
        for rel, text in files.items():
            z.writestr('AtlasRecomp/' + rel, text)
    return buf.getvalue()


def serve(U, data, tag='v0.7.0', digest=None, offline=False):
    """The updater's only way out (_get) answers with a fake release and its zip."""
    url = 'https://github.com/HerobrineTV/atlas-recomp/releases/download/%s/%s' % (tag, ASSET)
    rel = {'tag_name': tag, 'body': '- Fake release for the test', 'html_url': 'https://github.com/x',
           'assets': [{'name': ASSET, 'browser_download_url': url, 'size': len(data),
                       'digest': 'sha256:' + (digest or hashlib.sha256(data).hexdigest())}]}

    def fake(u, accept='', timeout=0):
        if offline:
            raise urllib.error.URLError('no network (simulated)')
        if u.startswith('https://api.github.com/'):
            return io.BytesIO(json.dumps(rel).encode())
        if u == url:
            return io.BytesIO(data)
        raise AssertionError('unexpected request ' + u)
    U._get = fake


def user_files_same(root):
    return all(read(root, rel) == text for rel, text in USER.items())


def program_same(root, files):
    return all(read(root, rel) == text for rel, text in files.items())


def case_update():
    print('update 0.6.9 -> 0.7.0')
    root, U = make_install('update')
    serve(U, make_zip(dict(NEW_PROGRAM, **HOSTILE)))
    info = U.check()
    expect(info['available'] and info['current'] == '0.6.9' and info['latest'] == '0.7.0', 'update found: %s' % info.get('latest'))
    expect('Fake release' in info['notes'], 'release notes come along')
    steps = []
    r = U.install(progress=lambda t, **k: steps.append(t))
    expect(r['ok'] and r['version'] == '0.7.0', 'installed: %s' % r)
    expect(program_same(root, NEW_PROGRAM), 'program files and the exe are the new ones')
    expect(user_files_same(root), 'settings, saves, graphics.ini, mods, local.cmd, .venv untouched')
    expect(read(root, EXE + '.old') == 'old exe', 'the running exe was moved aside')
    expect('Checking' in steps and 'Installing' in steps, 'progress: %s' % sorted(set(steps)))
    expect(not os.path.exists(os.path.join(root, 'launcher', 'data', 'update')), 'download folder removed')
    st = U.state()
    expect(st.get('rebuild') and st.get('from') == '0.6.9' and st.get('to') == '0.7.0', 'rebuild offered after the restart')
    expect(not os.path.exists(os.path.join(root, EXE + '.old')), 'old exe removed at the next start')
    expect(U.version() == '0.7.0' and not U.check()['available'], 'afterwards up to date')
    U.done_rebuild()
    expect(U.state() == {}, 'offer answered')


def case_bad(name, data, what, **kw):
    print(name)
    root, U = make_install(name)
    serve(U, data, **kw)
    try:
        U.install()
        expect(False, what + ': refused')
    except ValueError as e:
        expect(True, what + ': refused (%s)' % e)
    expect(program_same(root, OLD_PROGRAM) and user_files_same(root), 'nothing changed')
    expect(read(root, 'docs/UPDATER_NEW.md') is None, 'no new files left behind')


def case_rollback():
    print('failure in the middle of installing')
    root, U = make_install('rollback')
    files = dict(NEW_PROGRAM)
    files['zz/blocked.txt'] = 'cannot be written'        # after the others; its place is taken by a folder
    os.makedirs(os.path.join(root, 'zz', 'blocked.txt', 'inside'))
    serve(U, make_zip(files))
    try:
        U.install()
        expect(False, 'install failed')
    except ValueError as e:
        expect('previous version is back' in str(e), 'install failed: %s' % e)
    expect(program_same(root, OLD_PROGRAM), 'all replaced files are the old ones again')
    expect(read(root, 'docs/UPDATER_NEW.md') is None, 'new files removed again')
    expect(user_files_same(root), 'user files untouched')
    expect(U.state() == {}, 'no rebuild offered')


def case_offline():
    print('no internet')
    root, U = make_install('offline')
    serve(U, b'', offline=True)
    info = U.check()
    expect(not info['available'] and info['error'] == 'GitHub is not reachable.', 'check fails quietly: %s' % info)
    expect(U.check_at_start(True)['available'] is False, 'start check fails quietly')
    expect(U.check_at_start(False).get('skipped'), 'start check off: GitHub is not asked')
    try:
        U.install()
        expect(False, 'install refused')
    except ValueError:
        expect(True, 'install refused')
    expect(program_same(root, OLD_PROGRAM), 'nothing changed')


def case_checkout():
    print('git checkout')
    root, U = make_install('checkout')
    os.makedirs(os.path.join(root, '.git'))
    serve(U, make_zip(NEW_PROGRAM))
    expect(U.check()['available'], 'Settings -> Info still shows the release')
    expect(U.check_at_start(True).get('skipped'), 'no offer at the start')
    try:
        U.install()
        expect(False, 'install refused')
    except ValueError as e:
        expect('git checkout' in str(e), 'install refused: %s' % e)
    expect(program_same(root, OLD_PROGRAM), 'nothing changed')


def case_live():
    print('live: newest GitHub release over a copy marked 0.0.1')
    root, U = make_install('live', version='0.0.1')
    info = U.check()
    expect(info.get('available'), 'release found: %s (%s)' % (info.get('latest'), info.get('error') or info.get('asset')))
    if not info.get('available'):
        return
    expect(info['sha256'] != '', 'GitHub lists a SHA-256 for the asset')
    last = []
    r = U.install(progress=lambda t, **k: last.append((t, k.get('args'))))
    expect(r['ok'] and U.version() == info['latest'], 'installed %s, %d files' % (r['version'], r['changed']))
    expect(user_files_same(root), 'user files untouched')
    expect(os.path.isfile(os.path.join(root, 'launcher', 'updater.py')) and os.path.isfile(os.path.join(root, EXE)),
           'launcher and exe present')
    expect(not os.path.exists(os.path.join(root, 'build', 'romfs')), 'no game data in the release')
    expect(any(t.startswith('Downloading') for t, _ in last), 'download progress: %s' % next((a for t, a in last if a), None))


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('--live', action='store_true')
    ap.add_argument('--keep', action='store_true', help='leave build/test/updater/ for a look')
    a = ap.parse_args()
    case_update()
    case_bad('checksum', make_zip(NEW_PROGRAM), 'download with a false checksum', digest='0' * 64)
    case_bad('version', make_zip(dict(NEW_PROGRAM, **{'launcher/version.txt': '0.6.9'})), 'zip of another version')
    case_bad('foreign', b'PK\x05\x06' + b'\0' * 18, 'not a zip of ours')
    case_rollback()
    case_offline()
    case_checkout()
    if a.live:
        case_live()
    if not a.keep:
        shutil.rmtree(WORK, ignore_errors=True)
    print('all passed' if ok else 'FAILED')
    sys.exit(0 if ok else 1)


if __name__ == '__main__':
    main()
