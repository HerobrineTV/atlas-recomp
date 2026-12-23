"""Updates of Atlas Recomp itself (launcher, tools, runtime sources), from the Releases of the project's GitHub repository.

A release carries AtlasRecomp-windows.zip (tools/dev/pack.py makes it; every file sits under AtlasRecomp/). Updating:
  1. the zip is downloaded into launcher/data/update/ and checked: against the SHA-256 GitHub lists for it (when it does),
     every entry's CRC, every file under AtlasRecomp/, and its launcher/version.txt must name the release's version.
     Nothing of the installation is touched before all of that passed;
  2. its files are copied over this installation, except what is this PC's own (KEEP: the Python environment, the built
     game with its config, saves and caches, the launcher's data and settings, installed mods, local.cmd, deps/ ...).
     Every file replaced is first moved to launcher/data/update/backup/; when a step fails, they all go back;
  3. the running "Atlas Recomp.exe" cannot be overwritten, but it can be renamed: it becomes "Atlas Recomp.exe.old" (removed
     at the next start) and the new one takes its place; the window then starts again;
  4. launcher/data/update_state.json remembers that the game should be built again (the code it is made of may have changed):
     the window offers it at its next start, with the folder of game files used last time.

Only the program's own files come from a release: nothing of the game is in one, and nothing leaves this PC but the
request for the release list and the download. Errors are English texts the window translates (launcher/i18n_de.json);
what varies (an HTTP code, an OS message) is in 'detail'.
"""
import hashlib
import json
import os
import shutil
import urllib.error
import urllib.request
import zipfile

HERE = os.path.dirname(os.path.abspath(__file__))
REPO = os.path.dirname(HERE)
LAUNCHER = 'Atlas Recomp.exe' if os.name == 'nt' else 'Atlas Recomp'     # the launcher window's program
DATA = os.path.join(HERE, 'data')
STATE = os.path.join(DATA, 'update_state.json')
CONFIG = os.path.join(HERE, 'update.json')          # {"repo": "owner/name"}: where the releases are
VERSION_FILE = os.path.join(HERE, 'version.txt')
AGENT = 'AtlasRecomp-Launcher'                       # GitHub's API wants a User-Agent; nothing about the user in it
PREFIX = 'AtlasRecomp/'
# this PC's own: never written by an update (all of it is ignored by git, so a release has none of it anyway)
KEEP = ('.venv/', 'build/', 'deps/', 'dump/', 'work/', 'cache/', 'mods/', 'launcher/data/', 'local.cmd', '.git/')
KEEP_START = ('userdata',)                           # userdata*/ (own --userdata folders)
DOWNLOAD_HOSTS = ('https://github.com/', 'https://objects.githubusercontent.com/',
                  'https://release-assets.githubusercontent.com/')


class UpdateError(ValueError):
    pass


def version():
    try:
        return open(VERSION_FILE, encoding='utf-8').read().strip() or '0'
    except OSError:
        return '0'


def _parts(v):
    out = []
    for p in v.strip().lstrip('vV').split('-')[0].split('.'):
        num = ''.join(c for c in p if c.isdigit())
        out.append(int(num) if num else 0)
    return out + [0] * (4 - len(out))


def newer(a, b):
    """True when version a is newer than version b ("0.7.0" > "0.6.9", "v1.0" > "0.9")."""
    return _parts(a) > _parts(b)


def repo():
    try:
        r = json.load(open(CONFIG, encoding='utf-8')).get('repo', '')
    except (OSError, ValueError, AttributeError):
        r = ''
    return r if r.count('/') == 1 and all(c.isalnum() or c in '-_./' for c in r) else ''


def _get(url, accept='application/vnd.github+json', timeout=20):
    req = urllib.request.Request(url, headers={'User-Agent': AGENT, 'Accept': accept})
    return urllib.request.urlopen(req, timeout=timeout)


def check(timeout=20):
    """{'current', 'latest', 'available', 'notes', 'url', 'asset', 'size', 'sha256'} of the newest release; on a failure
    {'current', 'available': False, 'error', 'detail'}. Never raises: without internet the launcher just starts."""
    cur = version()
    rp = repo()
    if not rp:
        return {'current': cur, 'available': False, 'error': 'No update source is set (launcher/update.json).'}
    try:
        with _get('https://api.github.com/repos/%s/releases/latest' % rp, timeout=timeout) as r:
            rel = json.load(r)
        if not isinstance(rel, dict):
            raise ValueError('not a release')
    except urllib.error.HTTPError as e:
        if e.code == 404:
            return {'current': cur, 'available': False, 'error': 'No release found (yet).'}
        return {'current': cur, 'available': False, 'error': 'GitHub did not answer as expected.', 'detail': 'HTTP %d' % e.code}
    except (OSError, ValueError) as e:      # no network, DNS, timeout, TLS, a broken answer
        return {'current': cur, 'available': False, 'error': 'GitHub is not reachable.', 'detail': str(e)}
    tag = str(rel.get('tag_name') or '')
    asset = next((a for a in rel.get('assets') or [] if isinstance(a, dict) and _ours(str(a.get('name', '')).lower())), None)
    digest = str((asset or {}).get('digest') or '')
    return {
        'current': cur, 'latest': tag.lstrip('vV'), 'available': bool(asset) and bool(tag) and newer(tag, cur),
        'notes': str(rel.get('body') or '')[:4000], 'url': rel.get('html_url', ''),
        'asset': (asset or {}).get('browser_download_url', ''), 'size': (asset or {}).get('size', 0),
        'sha256': digest[7:].lower() if digest.startswith('sha256:') else '',
    }


def checkout():
    """A git checkout (a developer's copy): an update would write over its work, git updates it instead."""
    return os.path.exists(os.path.join(REPO, '.git'))


def check_at_start(enabled=True):
    """The window's quiet look at its start: nothing when the user turned it off (Settings → Info) or in a git
    checkout, a short timeout."""
    if not enabled or checkout():
        return {'current': version(), 'available': False, 'skipped': True}
    return check(timeout=8)


def _ours(name):
    """The release zip for this system: AtlasRecomp-windows.zip (Windows; AtlasRecomp.zip up to 0.10.1) or AtlasRecomp-linux.zip (tools/dev/pack.py --linux)."""
    return name.endswith('.zip') and (('linux' in name) == (os.name != 'nt'))


def _kept(rel):
    rel = rel.replace('\\', '/')
    return (any(rel == k.rstrip('/') or rel.startswith(k) for k in KEEP)
            or any(rel.split('/')[0].lower().startswith(k) for k in KEEP_START))


def _download(info, zpath, progress):
    url = info['asset']
    if not url.startswith(DOWNLOAD_HOSTS):
        raise UpdateError('Unexpected download address: %s' % url)
    total = info.get('size') or 0
    h = hashlib.sha256()
    done = 0
    try:
        with _get(url, accept='application/octet-stream', timeout=60) as r, open(zpath + '.part', 'wb') as f:
            while True:
                block = r.read(1 << 16)
                if not block:
                    break
                f.write(block)
                h.update(block)
                done += len(block)
                if total:
                    progress('Downloading {0} of {1} MB', args=['%.1f' % (done / 1048576), '%.1f' % (total / 1048576)],
                             frac=round(min(done / total, 1) * 0.7, 4))
    except OSError as e:
        _remove(zpath + '.part')
        raise UpdateError('The download broke off: nothing was changed. Please try again.') from e
    if total and done != total:
        _remove(zpath + '.part')
        raise UpdateError('The download is incomplete: nothing was changed. Please try again.')
    if info['sha256'] and h.hexdigest() != info['sha256']:
        _remove(zpath + '.part')
        raise UpdateError('The download does not match its checksum: nothing was changed. Please try again.')
    os.replace(zpath + '.part', zpath)


def _verify(z, latest):
    """The package as a whole, before anything is written: its entries, their CRCs and the version it says it is."""
    names = [n for n in z.namelist() if not n.endswith('/')]
    if not names or not all(n.startswith(PREFIX) for n in names) or any('..' in n.split('/') for n in names):
        raise UpdateError('The release zip is not an Atlas Recomp package.')
    if z.testzip() is not None:
        raise UpdateError('The release zip is damaged: nothing was changed. Please try again.')
    try:
        inner = z.read(PREFIX + 'launcher/version.txt').decode('utf-8').strip()
    except KeyError:
        raise UpdateError('The release zip is not an Atlas Recomp package.')
    if _parts(inner) != _parts(latest):
        raise UpdateError('The release zip does not hold the version it is named for: nothing was changed. (%s / %s)' % (inner, latest))
    return names


def _remove(p):
    try:
        os.remove(p)
    except OSError:
        pass


def install(progress=lambda s, **k: None):
    """Downloads the newest release, checks it and copies it over this installation. Returns what changed."""
    if checkout():
        raise UpdateError('This copy is a git checkout: update it with git (git pull), not here.')
    info = check()
    if not info.get('available'):
        raise UpdateError(info.get('error') or 'Atlas Recomp is up to date (%s).' % info['current'])
    work = os.path.join(DATA, 'update')
    shutil.rmtree(work, ignore_errors=True)
    os.makedirs(work, exist_ok=True)
    zpath = os.path.join(work, 'AtlasRecomp-%s.zip' % info['latest'])
    _download(info, zpath, progress)

    progress('Checking', frac=0.75)
    backup = os.path.join(work, 'backup')
    replaced = []                           # (target, backup copy or None for a file that was new)
    changed = 0
    exe_new = None
    try:
        with zipfile.ZipFile(zpath) as z:
            names = _verify(z, info['latest'])
            progress('Installing', frac=0.8)
            for i, n in enumerate(names):
                rel = n[len(PREFIX):]
                target = os.path.normpath(os.path.join(REPO, rel))
                if os.path.commonpath([target, REPO]) != REPO or _kept(rel):
                    continue
                data = z.read(n)
                if os.path.isfile(target) and open(target, 'rb').read() == data:
                    continue
                if rel == LAUNCHER:
                    exe_new = data              # last: the running window's file
                    continue
                os.makedirs(os.path.dirname(target), exist_ok=True)
                with open(target + '.new', 'wb') as f:
                    f.write(data)
                if os.name != 'nt' and rel.endswith(('.sh', '.desktop')):
                    os.chmod(target + '.new', 0o755)
                keep = None
                if os.path.exists(target):
                    keep = os.path.join(backup, rel)
                    os.makedirs(os.path.dirname(keep), exist_ok=True)
                    shutil.copy2(target, keep)
                replaced.append((target, keep))
                os.replace(target + '.new', target)
                changed += 1
                if i % 50 == 0:
                    progress('Installing', frac=round(0.8 + 0.15 * i / len(names), 4))
        if exe_new is not None:
            exe = os.path.join(REPO, LAUNCHER)
            old = exe + '.old'
            _remove(old)
            if os.path.exists(exe):
                os.replace(exe, old)            # a running exe can be renamed, not overwritten
            try:
                with open(exe, 'wb') as f:
                    f.write(exe_new)
            except OSError:
                if os.path.exists(old):
                    os.replace(old, exe)
                raise
            if os.name != 'nt':
                os.chmod(exe, 0o755)
            changed += 1
    except Exception as e:
        for target, keep in reversed(replaced):     # back to the version that was installed
            try:
                if keep:
                    shutil.copy2(keep, target)
                else:
                    os.remove(target)
            except OSError:
                pass
            _remove(target + '.new')
        shutil.rmtree(work, ignore_errors=True)
        if isinstance(e, UpdateError):
            raise
        raise UpdateError('The update could not be installed, the previous version is back. (%s)' % e) from e
    st = {'from': info['current'], 'to': info['latest'], 'rebuild': True, 'notes': info['notes'][:2000]}
    with open(STATE, 'w', encoding='utf-8') as f:
        json.dump(st, f, ensure_ascii=False, indent=1)
    shutil.rmtree(work, ignore_errors=True)
    progress('Done', frac=1.0)
    return {'ok': True, 'changed': changed, 'version': info['latest'], 'restart': True}


def state():
    """After an update: {'from', 'to', 'rebuild', 'notes'}; {} otherwise. Also removes the previous exe."""
    old = os.path.join(REPO, LAUNCHER + '.old')
    if os.path.exists(old):
        _remove(old)
    try:
        st = json.load(open(STATE, encoding='utf-8'))
        return st if isinstance(st, dict) else {}
    except (OSError, ValueError):
        return {}


def done_rebuild():
    """The game was built again (or the user said no): the offer is not shown again."""
    _remove(STATE)
    return {'ok': True}
