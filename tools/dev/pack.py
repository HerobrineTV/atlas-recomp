"""Packs Atlas Recomp for others into a zip: every file git tracks or would track (nothing it ignores: no .venv, no build,
no game files, no local paths) plus the launcher window "Atlas Recomp.exe" (launcher/app/publish.cmd makes it).

    python tools/dev/pack.py [--out <zip>]          default: AtlasRecomp.zip next to the repository folder

Runs tools/dev/check_clean.py first and stops when it finds anything.
"""
import argparse
import os
import subprocess
import sys
import zipfile

REPO = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('--out', default=os.path.join(os.path.dirname(REPO), 'AtlasRecomp.zip'))
    a = ap.parse_args()
    if subprocess.run([sys.executable, os.path.join(REPO, 'tools', 'dev', 'check_clean.py')], cwd=REPO).returncode:
        sys.exit('check_clean found something: nothing packed')
    exe = os.path.join(REPO, 'Atlas Recomp.exe')
    fresh = os.path.join(REPO, 'launcher', 'app', 'publish', 'Atlas Recomp.exe')
    if os.path.isfile(fresh) and (not os.path.isfile(exe) or os.path.getmtime(fresh) > os.path.getmtime(exe)):
        exe = fresh                     # the newest build (the copy in the root may be locked by an open launcher)
    if not os.path.isfile(exe):
        sys.exit('Atlas Recomp.exe is missing: run launcher\\app\\publish.cmd first')
    out = subprocess.run(['git', 'ls-files', '-z', '--cached', '--others', '--exclude-standard'], cwd=REPO,
                         capture_output=True, check=True).stdout.decode('utf-8')
    files = sorted(f for f in out.split('\0') if f and os.path.isfile(os.path.join(REPO, f)))
    tmp = a.out + '.tmp'
    with zipfile.ZipFile(tmp, 'w', zipfile.ZIP_DEFLATED) as z:
        for f in files:
            z.write(os.path.join(REPO, f), 'AtlasRecomp/' + f)
        z.write(exe, 'AtlasRecomp/Atlas Recomp.exe')
    with zipfile.ZipFile(tmp) as z:
        bad = z.testzip()
    if bad:
        sys.exit('damaged entry in the zip: %s' % bad)
    os.replace(tmp, a.out)
    print('%s: %d files + Atlas Recomp.exe, %.1f MB' % (a.out, len(files), os.path.getsize(a.out) / 1048576))


if __name__ == '__main__':
    main()
