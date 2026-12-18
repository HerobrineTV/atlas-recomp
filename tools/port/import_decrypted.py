"""Import game files that are already decrypted (an ExeFS and a RomFS folder) instead of reading the encrypted package
with keys. No keys are needed and none are read.

    python tools/port/import_decrypted.py <folder> [--version 1.0.0|1.4.1] [--check]

<folder> (searched up to 5 levels deep) holds one or more versions of the game, each as
    an ExeFS folder: main, sdk, subsdk0 (rtld, main.npdm optional), the modules as stored (NSO files)
    a RomFS folder beside it: the game's RomFS (ObjectData, StageData, SystemData, ...); for an update, the update's
        RomFS applied on top of the base game's (what you get from your copy with the update installed)
    control.nacp (optional)
The version is recognised from the build id of `main` (VERSIONS). For 1.0.0 the files go where the extraction step puts
the base package (build/dump/base, build/romfs); for an update where it puts the update (build/dump/update,
build/<version>/romfs), so every later step of `scripts/setup.py --target <version>` works unchanged. build/dump/
version.json gets the modules with their build ids and the SDK version read from the sdk module.
Nothing is decrypted here and nothing is sent anywhere: the files are only read, or hard-linked under build/ (when the
game files are on another drive, build/romfs is a link to their RomFS folder, read in place; SMO_ROMFS_COPY=1 copies it)
(ignored by git). --check lists the versions found and changes nothing.
"""
import argparse
import hashlib
import json
import os
import re
import shutil
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
REPO = os.path.dirname(os.path.dirname(HERE))
sys.path.insert(0, os.path.join(REPO, 'tools', 'port'))
import nso as S  # noqa: E402  (NSO -> ELF and NACP readers)

NEED_EXEFS = ('main', 'sdk', 'subsdk0')
ROMFS_MARKS = ('ObjectData', 'SystemData', 'StageData', 'LayoutData')
VERSIONS = {'3CA12DFAAF9C82DA064D1698DF79CDA1': '1.0.0',      # build id of main (the first 16 bytes) -> game version
            'B424BE150A8E7D78701CBE7A439D9EBF': '1.4.1'}
BASE_VERSION = '1.0.0'


def main_build_id(exefs):
    with open(os.path.join(exefs, 'main'), 'rb') as f:
        d = f.read(0x50)
    if d[:4] != b'NSO0':
        raise ValueError('%s is not an NSO module: the ExeFS is still encrypted or not the game\'s' % os.path.join(exefs, 'main'))
    return d[0x40:0x50].hex().upper()


def find_versions(folder):
    """[{version, build_id, exefs, romfs, nacp}] for every ExeFS in the folder, each with the RomFS nearest to it."""
    if not folder or not os.path.isdir(folder):
        raise ValueError('That folder does not exist')
    exefs_dirs, romfs_dirs, nacps = [], [], []
    base_depth = os.path.abspath(folder).rstrip('\\/').count(os.sep)
    for root, dirs, files in os.walk(folder):
        if root.count(os.sep) - base_depth > 5:
            dirs[:] = []
            continue
        low = {f.lower(): f for f in files}
        if all(n in low for n in NEED_EXEFS):
            exefs_dirs.append(root)
        if sum(1 for m in ROMFS_MARKS if m in dirs) >= 2:
            romfs_dirs.append(root)
            dirs[:] = []                       # nothing of ours inside a RomFS
        if 'control.nacp' in low:
            nacps.append(os.path.join(root, low['control.nacp']))
    if not exefs_dirs:
        raise ValueError('no ExeFS found: a folder with the files main, sdk and subsdk0')
    if not romfs_dirs:
        raise ValueError('no RomFS found: a folder with ObjectData, StageData and SystemData')

    def near(path, cands):                     # the candidate sharing the longest common path
        return max(cands, key=lambda c: len(os.path.commonpath([os.path.abspath(path), os.path.abspath(c)])), default=None)
    out = []
    for ex in exefs_dirs:
        bid = main_build_id(ex)
        out.append({'version': VERSIONS.get(bid), 'build_id': bid, 'exefs': ex, 'romfs': near(ex, romfs_dirs),
                    'nacp': near(ex, nacps)})
    return out


def find(folder, version=None):
    """The one version to import (the given one, or the only one found)."""
    vs = find_versions(folder)
    if version:
        hit = [v for v in vs if v['version'] == version]
        if not hit:
            raise ValueError('version %s is not in this folder (found: %s)' % (
                version, ', '.join(v['version'] or 'unknown build %s' % v['build_id'][:8] for v in vs)))
        return hit[0]
    known = [v for v in vs if v['version']]
    if not known:
        raise ValueError('this game version is not supported (build %s); supported: %s' % (
            vs[0]['build_id'][:8], ', '.join(sorted(set(VERSIONS.values())))))
    return known[0]


def sdk_version(sdk_nso_elf):
    m = re.search(rb'(?i)NintendoSdk_nnSdk-(\d+)_(\d+)_(\d+)', sdk_nso_elf)
    return '%s.%s.%s.0' % tuple(x.decode() for x in m.groups()) if m else '0.0.0.0'


def is_link(p):
    """A symbolic link or (Windows) a directory junction: removing it must never touch what it points to."""
    return os.path.islink(p) or bool(getattr(os.path, 'isjunction', None) and os.path.isjunction(p))


def remove_link(p):
    if os.name == 'nt':
        os.rmdir(p)                     # a junction or directory link: only the link goes, never the folder it points to
    else:
        os.unlink(p)


def make_dir_link(src, dst):
    """dst becomes a link to the folder src: a junction on Windows (no administrator rights needed, works across
    drives), a symbolic link elsewhere."""
    if os.name == 'nt':
        import _winapi
        _winapi.CreateJunction(os.path.abspath(src), os.path.abspath(dst))
    else:
        os.symlink(os.path.abspath(src), dst, target_is_directory=True)


def drive_kind(path):
    """'HDD', 'SSD' or '' (unknown) for the drive that holds path."""
    try:
        if os.name == 'nt':
            import subprocess
            letter = os.path.splitdrive(os.path.abspath(path))[0].rstrip(':')
            if len(letter) != 1:
                return ''
            ps = ("$n=(Get-Partition -DriveLetter %s).DiskNumber; (Get-PhysicalDisk | Where-Object DeviceId -eq $n).MediaType"
                  % letter)
            r = subprocess.run(['powershell', '-NoProfile', '-Command', ps], capture_output=True, text=True, timeout=30,
                               creationflags=getattr(subprocess, 'CREATE_NO_WINDOW', 0))
            kind = r.stdout.strip().upper()
            return kind if kind in ('HDD', 'SSD') else ''
        st = os.stat(path)
        dev = os.path.realpath('/sys/dev/block/%d:%d' % (os.major(st.st_dev), os.minor(st.st_dev)))
        for d in (dev, os.path.dirname(dev)):           # a partition's queue is its disk's
            q = os.path.join(d, 'queue', 'rotational')
            if os.path.isfile(q):
                return 'HDD' if open(q).read().strip() == '1' else 'SSD'
    except Exception:                                   # noqa: BLE001  (unknown: read in place)
        pass
    return ''


def count_files(src):
    return sum(len(files) for _, _, files in os.walk(src))


def place_romfs(src, dst):
    """The RomFS under build/: hard links to the user's files when both are on one drive (they stay valid if the game
    folder moves), else build/romfs is a link to the user's RomFS folder and is read in place: no copy of about 5 GB.
    Only when the game files are on a hard disk and build/ is not, they are copied once: the game loads its stages
    much faster from the SSD (a copy took 107 s from a hard disk; SMO_ROMFS_COPY=1 / 0 forces one way).
    Nothing in the user's folder is ever written or removed: a link already there is replaced as a link."""
    src = os.path.abspath(src)
    os.makedirs(os.path.dirname(os.path.abspath(dst)), exist_ok=True)
    if is_link(dst):
        remove_link(dst)
    try:
        other_drive = os.stat(src).st_dev != os.stat(os.path.dirname(os.path.abspath(dst))).st_dev
    except OSError:
        other_drive = False
    force = os.environ.get('SMO_ROMFS_COPY', '')
    if other_drive and not force:
        src_kind, dst_kind = drive_kind(src), drive_kind(os.path.dirname(os.path.abspath(dst)))
        if src_kind == 'HDD' and dst_kind != 'HDD':
            other_drive = False
            print('RomFS: the game files are on a hard disk: copied once to the faster drive of the build', flush=True)
    if other_drive and force != '1':
        if os.path.isdir(dst):          # a copy made by an earlier build: ours, in build/ (links were removed above)
            shutil.rmtree(dst)
        make_dir_link(src, dst)
        return count_files(src), 'read in place (another drive: nothing copied)'
    return link_tree(src, dst), 'linked'


def link_tree(src, dst):
    if is_link(dst) or os.path.realpath(dst) == os.path.realpath(src):
        raise ValueError('refusing to write into %s: it is the game folder itself' % dst)
    n = 0
    for root, _, files in os.walk(src):
        rel = os.path.relpath(root, src)
        os.makedirs(os.path.join(dst, rel), exist_ok=True)
        for f in files:
            s, d = os.path.join(root, f), os.path.join(dst, rel, f)
            n += 1
            if os.path.lexists(d):
                a, b = os.stat(s), os.lstat(d)
                if os.path.samefile(s, d) or (a.st_size == b.st_size and int(a.st_mtime) == int(b.st_mtime)):
                    continue            # already linked, or copied before and unchanged: no second copy
                os.remove(d)
            try:
                os.link(s, d)
            except OSError:
                shutil.copy2(s, d)
    return n


def import_version(v, repo_build=os.path.join(REPO, 'build')):
    ver = v['version']
    kind = 'base' if ver == BASE_VERSION else 'update'
    dst = os.path.join(repo_build, 'dump', kind)
    romfs_out = os.path.join(repo_build, 'romfs') if kind == 'base' else os.path.join(repo_build, ver, 'romfs')
    os.makedirs(os.path.join(dst, 'exefs'), exist_ok=True)
    os.makedirs(os.path.join(dst, 'elf'), exist_ok=True)
    print('version %s (main build id %s) from %s' % (ver, v['build_id'], v['exefs']), flush=True)
    info = {'package': 'decrypted folder', 'source': 'decrypted', 'display_version': ver,
            'meta': {'title_id': '0100000000010000' if kind == 'base' else '0100000000010800', 'version': 0}, 'modules': {}}
    sdk_ver = '0.0.0.0'
    for name in sorted(os.listdir(v['exefs'])):
        p = os.path.join(v['exefs'], name)
        if not os.path.isfile(p):
            continue
        d = open(p, 'rb').read()
        open(os.path.join(dst, 'exefs', name), 'wb').write(d)
        m = {'size': len(d), 'sha256': hashlib.sha256(d).hexdigest()}
        if d[:4] == b'NSO0':
            elf, meta = S.nso_to_elf(d)
            open(os.path.join(dst, 'elf', name + '.elf'), 'wb').write(elf)
            m.update({'build_id': meta['build_id'], 'segments_sha_ok': meta['segments_sha_ok'], 'nsym': meta['nsym'],
                      'elf_sha256': hashlib.sha256(elf).hexdigest()})
            if name == 'sdk':
                sdk_ver = sdk_version(elf)
        info['modules'][name] = m
        print('  %-10s %10d bytes  %s' % (name, len(d), m.get('build_id', '')[:40]), flush=True)
    info['program_sdk_version'] = sdk_ver
    info['ncas'] = [{'name': 'decrypted', 'type': 'Program', 'title_id': info['meta']['title_id'], 'sdk_version': sdk_ver}]
    if v['nacp']:
        data = open(v['nacp'], 'rb').read()
        open(os.path.join(dst, 'control.nacp'), 'wb').write(data)
        info['nacp'] = S.nacp_info(data)
    vj = os.path.join(repo_build, 'dump', 'version.json')
    result = json.load(open(vj)) if os.path.isfile(vj) else {}
    result[kind] = info
    json.dump(result, open(vj, 'w'), indent=1)
    print('RomFS: bringing the files into %s' % os.path.relpath(romfs_out, REPO), flush=True)
    n, how = place_romfs(v['romfs'], romfs_out)
    print('RomFS: %d files %s' % (n, how), flush=True)
    print('imported %s: %d modules, %d RomFS files, SDK %s' % (ver, len(info['modules']), n, sdk_ver), flush=True)
    return info


def import_folder(folder, version=None):
    return import_version(find(folder, version))


def main():
    ap = argparse.ArgumentParser(description=__doc__.split('\n')[0])
    ap.add_argument('folder')
    ap.add_argument('--version', help='which version to import when the folder holds several (default: SMO_TARGET or the only one)')
    ap.add_argument('--check', action='store_true')
    a = ap.parse_args()
    try:
        if a.check:
            print(json.dumps(find_versions(a.folder), indent=1))
            return 0
        import_folder(a.folder, a.version or os.environ.get('SMO_TARGET'))
    except ValueError as e:
        print('NOT USABLE: %s' % e)
        return 1
    return 0


if __name__ == '__main__':
    sys.exit(main())
