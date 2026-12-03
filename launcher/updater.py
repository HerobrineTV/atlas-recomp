"""Updates of Atlas Recomp itself (launcher, tools, runtime sources), from the Releases of the project's GitHub repository.

A release carries AtlasRecomp.zip (tools/dev/pack.py makes it; every file sits under AtlasRecomp/). Updating:
  1. the zip is downloaded into launcher/data/update/ and checked against the SHA-256 GitHub lists for it (when it does);
  2. its files are copied over this installation, except what is this PC's own (KEEP: the Python environment, the built
     game, the launcher's data and settings, local.cmd, the tools in deps/);
  3. the running "Atlas Recomp.exe" cannot be overwritten, but it can be renamed: it becomes "Atlas Recomp.exe.old" (removed
     at the next start) and the new one takes its place; the window then starts again;
  4. launcher/data/update_state.json remembers that the game should be built again (the code it is made of may have changed):
     the window offers it at its next start, with the folder of game files used last time.

Nothing of the game is in a release, and nothing leaves this PC but the request for the release list and the download.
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
KEEP = ('.venv/', 'build/', 'deps/', 'launcher/data/', 'local.cmd', '.git/')


def version():
    try:
        return open(VERSION_FILE, encoding='utf-8').read().strip() or '0'
    except OSError:
        return '0'


def _parts(v):
    out = []
    for p in v.lstrip('vV').split('.'):
        num = ''.join(c for c in p if c.isdigit())
        out.append(int(num) if num else 0)
    return out + [0] * (4 - len(out))


def newer(a, b):
    """True when version a is newer than version b ("0.7.0" > "0.6.9", "v1.0" > "0.9")."""
    return _parts(a) > _parts(b)


def repo():
    try:
        r = json.load(open(CONFIG, encoding='utf-8')).get('repo', '')
    except (OSError, ValueError):
        r = ''
    return r if r.count('/') == 1 and all(c.isalnum() or c in '-_./' for c in r) else ''


def _get(url, accept='application/vnd.github+json'):
    req = urllib.request.Request(url, headers={'User-Agent': AGENT, 'Accept': accept})
    return urllib.request.urlopen(req, timeout=20)


def check():
    """{'current', 'latest', 'available', 'notes', 'url', 'asset', 'size', 'sha256'} of the newest release."""
    cur = version()
    rp = repo()
    if not rp:
        return {'current': cur, 'available': False, 'error': 'No update source is set (launcher/update.json).'}
    try:
        with _get('https://api.github.com/repos/%s/releases/latest' % rp) as r:
            rel = json.load(r)
    except urllib.error.HTTPError as e:
        if e.code == 404:
            return {'current': cur, 'available': False, 'error': 'No release found (yet).'}
        return {'current': cur, 'available': False, 'error': 'GitHub answered %d.' % e.code}
    except OSError as e:
        return {'current': cur, 'available': False, 'error': 'GitHub is not reachable: %s' % e}
    tag = rel.get('tag_name') or ''
    asset = next((a for a in rel.get('assets') or [] if _ours(a.get('name', '').lower())), None)
    digest = (asset or {}).get('digest') or ''
    return {
        'current': cur, 'latest': tag.lstrip('vV'), 'available': bool(asset) and newer(tag, cur),
        'notes': (rel.get('body') or '')[:4000], 'url': rel.get('html_url', ''),
        'asset': (asset or {}).get('browser_download_url', ''), 'size': (asset or {}).get('size', 0),
        'sha256': digest[7:].lower() if digest.startswith('sha256:') else '',
    }


def _ours(name):
    """The release zip for this system: AtlasRecomp.zip (Windows) or AtlasRecomp-linux.zip (tools/dev/pack.py --linux)."""
    return name.endswith('.zip') and (('linux' in name) == (os.name != 'nt'))


def _kept(rel):
    rel = rel.replace('\\', '/')
    return any(rel == k.rstrip('/') or rel.startswith(k) for k in KEEP)


def install(progress=lambda s, **k: None):
    """Downloads the newest release and copies it over this installation. Returns what changed."""
    info = check()
    if not info.get('available'):
        raise ValueError(info.get('error') or 'Atlas Recomp is up to date (%s).' % info['current'])
    url = info['asset']
    if not url.startswith('https://github.com/') and not url.startswith('https://objects.githubusercontent.com/'):
        raise ValueError('Unexpected download address: %s' % url)
    os.makedirs(os.path.join(DATA, 'update'), exist_ok=True)
    zpath = os.path.join(DATA, 'update', 'AtlasRecomp-%s.zip' % info['latest'])
    total = info.get('size') or 0
    h = hashlib.sha256()
    done = 0
    with _get(url, accept='application/octet-stream') as r, open(zpath + '.part', 'wb') as f:
        while True:
            block = r.read(1 << 16)
            if not block:
                break
            f.write(block)
            h.update(block)
            done += len(block)
            if total:
                progress('Downloading %.1f of %.1f MB' % (done / 1048576, total / 1048576), frac=round(done / total * 0.8, 4))
    if info['sha256'] and h.hexdigest() != info['sha256']:
        os.remove(zpath + '.part')
        raise ValueError('The download does not match its checksum: nothing was changed. Please try again.')
    os.replace(zpath + '.part', zpath)

    progress('Installing', frac=0.85)
    changed = 0
    exe_new = None
    with zipfile.ZipFile(zpath) as z:
        names = [n for n in z.namelist() if not n.endswith('/')]
        if not names or not all(n.startswith('AtlasRecomp/') for n in names):
            raise ValueError('The release zip is not an Atlas Recomp package.')
        for n in names:
            rel = n[len('AtlasRecomp/'):]
            target = os.path.normpath(os.path.join(REPO, rel))
            if os.path.commonpath([target, REPO]) != REPO or _kept(rel):
                continue
            data = z.read(n)
            if os.path.isfile(target) and open(target, 'rb').read() == data:
                continue
            if rel == LAUNCHER:
                exe_new = data                  # last: the running window's file
                continue
            os.makedirs(os.path.dirname(target), exist_ok=True)
            with open(target + '.new', 'wb') as f:
                f.write(data)
            if os.name != 'nt' and rel.endswith('.sh'):
                os.chmod(target + '.new', 0o755)
            os.replace(target + '.new', target)
            changed += 1
    if exe_new is not None:
        exe = os.path.join(REPO, LAUNCHER)
        old = exe + '.old'
        if os.path.exists(old):
            os.remove(old)
        if os.path.exists(exe):
            os.replace(exe, old)                # a running exe can be renamed, not overwritten
        with open(exe, 'wb') as f:
            f.write(exe_new)
        if os.name != 'nt':
            os.chmod(exe, 0o755)
        changed += 1
    st = {'from': info['current'], 'to': info['latest'], 'rebuild': True, 'notes': info['notes'][:2000]}
    with open(STATE, 'w', encoding='utf-8') as f:
        json.dump(st, f, ensure_ascii=False, indent=1)
    shutil.rmtree(os.path.join(DATA, 'update'), ignore_errors=True)
    progress('Done', frac=1.0)
    return {'ok': True, 'changed': changed, 'version': info['latest'], 'restart': exe_new is not None or changed > 0}


def state():
    """After an update: {'from', 'to', 'rebuild', 'notes'}; {} otherwise. Also removes the previous exe."""
    old = os.path.join(REPO, LAUNCHER + '.old')
    if os.path.exists(old):
        try:
            os.remove(old)
        except OSError:
            pass
    try:
        return json.load(open(STATE, encoding='utf-8'))
    except (OSError, ValueError):
        return {}


def done_rebuild():
    """The game was built again (or the user said no): the offer is not shown again."""
    try:
        os.remove(STATE)
    except OSError:
        pass
    return {'ok': True}
