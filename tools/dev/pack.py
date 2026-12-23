"""Packs Atlas Recomp for others into a zip: every file git tracks or would track (nothing it ignores: no .venv, no build,
no game files, no local paths) plus the launcher window "Atlas Recomp.exe" (launcher/app/publish.cmd makes it).

    python tools/dev/pack.py [--out <zip>]          default: AtlasRecomp-windows.zip next to the repository folder
    python tools/dev/pack.py --linux                AtlasRecomp-linux.zip with "Atlas Recomp" (publish.cmd linux)

The names say which system a zip is for: Decomp Buddy offers a release by them, the updater looks for "linux".
Runs tools/dev/check_clean.py first and stops when it finds anything.
"""
import argparse
import os
import subprocess
import sys
import zipfile

REPO = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))


def put(z, path, arc, executable):
    """One file; programs and shell scripts marked executable (unzip on Linux keeps that)."""
    zi = zipfile.ZipInfo.from_file(path, arc)
    zi.compress_type = zipfile.ZIP_DEFLATED
    zi.create_system = 3                                    # Unix, so the mode below counts
    zi.external_attr = (0o100755 if executable else 0o100644) << 16
    with open(path, 'rb') as f:
        z.writestr(zi, f.read())


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('--out')
    ap.add_argument('--linux', action='store_true', help='the Linux package: AtlasRecomp-linux.zip with "Atlas Recomp" '
                    '(launcher/app/publish.cmd linux)')
    a = ap.parse_args()
    a.out = a.out or os.path.join(os.path.dirname(REPO), 'AtlasRecomp-linux.zip' if a.linux else 'AtlasRecomp-windows.zip')
    name = 'Atlas Recomp' if a.linux else 'Atlas Recomp.exe'
    if subprocess.run([sys.executable, os.path.join(REPO, 'tools', 'dev', 'check_clean.py')], cwd=REPO).returncode:
        sys.exit('check_clean found something: nothing packed')
    exe = os.path.join(REPO, name)
    fresh = os.path.join(REPO, 'launcher', 'app', 'publish-linux' if a.linux else 'publish', name)
    if os.path.isfile(fresh) and (not os.path.isfile(exe) or os.path.getmtime(fresh) > os.path.getmtime(exe)):
        exe = fresh                     # the newest build (the copy in the root may be locked by an open launcher)
    if not os.path.isfile(exe):
        sys.exit('%s is missing: run launcher/app/publish.cmd%s first' % (name, ' linux' if a.linux else ''))
    out = subprocess.run(['git', 'ls-files', '-z', '--cached', '--others', '--exclude-standard'], cwd=REPO,
                         capture_output=True, check=True).stdout.decode('utf-8')
    files = sorted(f for f in out.split('\0') if f and os.path.isfile(os.path.join(REPO, f)))
    tmp = a.out + '.tmp'
    with zipfile.ZipFile(tmp, 'w', zipfile.ZIP_DEFLATED) as z:
        for f in files:
            put(z, os.path.join(REPO, f), 'AtlasRecomp/' + f, f.endswith(('.sh', '.desktop')))
        put(z, exe, 'AtlasRecomp/' + name, True)
    with zipfile.ZipFile(tmp) as z:
        bad = z.testzip()
    if bad:
        sys.exit('damaged entry in the zip: %s' % bad)
    os.replace(tmp, a.out)
    print('%s: %d files + %s, %.1f MB' % (a.out, len(files), name, os.path.getsize(a.out) / 1048576))


if __name__ == '__main__':
    main()
