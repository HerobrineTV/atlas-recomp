"""The Python modules Atlas Recomp needs, in one place: the installer (scripts/install.ps1) and the launcher window use
this list to find what is missing and to install it.

    python launcher/deps.py              prints the missing pip packages as JSON, e.g. ["lz4", "numpy"]
    python launcher/deps.py --install    installs the missing ones with pip (from PyPI); its output shows the progress

Use the project's own Python (.venv\\Scripts\\python.exe), so the modules land in the project's environment.
"""
import importlib.util
import json
import os
import subprocess
import sys

# module name as imported -> pip package that brings it
REQUIRED = {
    'lz4': 'lz4',                  # compressed NSO sections of the game's code
    'zstandard': 'zstandard',
    'capstone': 'capstone',        # reading the game's ARM64 code
    'unicorn': 'unicorn',          # checks of the converted code
    'numpy': 'numpy',
    'PIL': 'Pillow',               # pictures (fonts, keycaps)
    'yaml': 'pyyaml',
}


def missing():
    return [pkg for mod, pkg in REQUIRED.items() if importlib.util.find_spec(mod) is None]


REQUIREMENTS = os.path.join(os.path.dirname(os.path.abspath(__file__)), 'requirements.txt')


def pinned():
    """requirements.txt holds the hashes of the Windows wheels for CPython 3.13 (64-bit): used on exactly that Python."""
    return (os.path.isfile(REQUIREMENTS) and sys.platform == 'win32' and sys.version_info[:2] == (3, 13)
            and sys.maxsize > 2 ** 32)


def versions():
    """pip package -> the version requirements.txt pins (also used where the hashes do not fit this Python)."""
    out = {}
    try:
        for line in open(REQUIREMENTS, encoding='utf-8'):
            line = line.split('#')[0].strip()
            if '==' in line:
                name, rest = line.split('==', 1)
                out[name.strip().lower()] = rest.split()[0]
    except OSError:
        pass
    return out


def install(pkgs):
    if not pkgs:
        print('All Python modules are there.')
        return 0
    print('Installing: ' + ', '.join(pkgs), flush=True)
    base = [sys.executable, '-m', 'pip', 'install', '--disable-pip-version-check', '--no-input', '--progress-bar', 'off']
    if pinned():
        print('Pinned versions, every file checked against its SHA-256 (launcher/requirements.txt)', flush=True)
        r = subprocess.run(base + ['--require-hashes', '--only-binary=:all:', '-r', REQUIREMENTS])
    else:
        pins = versions()
        print('This Python is not 3.13 (64-bit): the pinned versions without the hash check', flush=True)
        r = subprocess.run(base + [p + ('==' + pins[p.lower()] if p.lower() in pins else '') for p in pkgs])
    if r.returncode:
        print('pip stopped with code %d' % r.returncode, flush=True)
        return r.returncode
    importlib.invalidate_caches()
    left = missing()
    if left:
        print('Still missing: ' + ', '.join(left), flush=True)
        return 1
    print('Done: every Python module is there.', flush=True)
    return 0


if __name__ == '__main__':
    if '--install' in sys.argv[1:]:
        sys.exit(install(missing()))
    print(json.dumps(missing()))
