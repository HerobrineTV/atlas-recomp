"""The launcher's work for Atlas Recomp (a PC recompilation; requires your own copy of Super Mario Odyssey).

The window is "Atlas Recomp.exe" (launcher/app, Avalonia); it runs launcher/backend.py, which calls the functions here.

What it does: starts the game (scripts/run.py play) with the mods, volume and options chosen in the launcher; edits
build/config/graphics.ini and controllers.ini in place (comments stay); installs RomFS mods from GameBanana and code
mods (plugin.dll, docs/modding) into mods/<id>/; builds build/romfs_mods (hard links: the game's RomFS with the enabled
mods' files over it); edits game files in build/userdata/save (launcher/smo_save.py, a backup before every write).
"""
import hashlib
import io
import json
import os
import re
import shutil
import subprocess
import sys
import threading
import time
import urllib.parse
import urllib.request
import zipfile

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
import smo_save  # noqa: E402

REPO = os.path.dirname(HERE)
BUILD = os.path.join(REPO, 'build')
BIN = os.path.join(BUILD, 'bin')
CONFIG = os.path.join(BUILD, 'config')
USERDATA = os.path.join(BUILD, 'userdata')
SAVE = os.path.join(USERDATA, 'save')
ROMFS = os.path.join(BUILD, 'romfs')
ROMFS_MODS = os.path.join(BUILD, 'romfs_mods')
CACHE = os.path.join(BUILD, 'cache')
MODS = os.path.join(REPO, 'mods')
DATA = os.path.join(HERE, 'data')
DOCS = os.path.join(REPO, 'docs', 'modding')
PY = os.path.join(REPO, '.venv', 'Scripts', 'python.exe') if os.name == 'nt' else os.path.join(REPO, '.venv', 'bin', 'python')
NOWIN = subprocess.CREATE_NO_WINDOW if os.name == 'nt' else 0     # no console window for the tools started (Windows)
GB_GAME = 6376                       # Super Mario Odyssey on GameBanana
GB_API = 'https://gamebanana.com/apiv11'
UA = 'SMO-PC-Launcher/1.0'
ROMFS_TOP = {'effectdata', 'eventdata', 'layoutdata', 'localizeddata', 'moviedata', 'objectdata', 'shaderdata', 'sounddata',
             'stagedata', 'systemdata'}
for d in (DATA, MODS):
    os.makedirs(d, exist_ok=True)
BASE_VERSION = '1.0.0'
KNOWN_VERSIONS = ['1.0.0', '1.4.1']          # versions this recomp can build (tools/target.py); more can be added there


def version_build(v):
    return BUILD if v == BASE_VERSION else os.path.join(BUILD, v)


def run_dir():
    """Where scripts/run.py writes the game's output for the version in use (play.log, play.prev.log)."""
    return os.path.join(version_build(CURRENT_VERSION), 'run')


def versions():
    """Every game version the launcher knows, with whether its build exists (build/ for 1.0.0, build/<version>/ otherwise)."""
    found = list(KNOWN_VERSIONS)
    if os.path.isdir(BUILD):
        for d in sorted(os.listdir(BUILD)):
            if re.fullmatch(r'\d+\.\d+\.\d+', d) and d not in found:
                found.append(d)
    return [{'id': v, 'built': os.path.isfile(os.path.join(version_build(v), 'bin', 'smo_native.exe'))} for v in found]


def use_version(v):
    """Points every per-version path (binaries, config, saves, RomFS, cache) at the build of game version v."""
    global BIN, CONFIG, USERDATA, SAVE, ROMFS, ROMFS_MODS, CACHE, CURRENT_VERSION
    b = version_build(v)
    CURRENT_VERSION = v
    BIN, CONFIG, USERDATA = os.path.join(b, 'bin'), os.path.join(b, 'config'), os.path.join(b, 'userdata')
    SAVE, ROMFS, ROMFS_MODS, CACHE = os.path.join(USERDATA, 'save'), os.path.join(b, 'romfs'), os.path.join(b, 'romfs_mods'), os.path.join(b, 'cache')


# ---------------------------------------------------------------- small helpers
def jload_text(path):
    try:
        with open(path, encoding='utf-8') as f:
            return f.read()
    except OSError:
        return ''


def jload(path, default):
    try:
        with open(path, encoding='utf-8') as f:
            return json.load(f)
    except (OSError, ValueError):
        return default


def jsave(path, obj):
    tmp = path + '.tmp'
    with open(tmp, 'w', encoding='utf-8') as f:
        json.dump(obj, f, ensure_ascii=False, indent=2)
    os.replace(tmp, path)


def settings():
    s = jload(os.path.join(DATA, 'settings.json'), {})
    s.setdefault('volume', 100)
    s.setdefault('skip_movies', False)
    s.setdefault('close_on_play', False)
    s.setdefault('version', BASE_VERSION)
    s.setdefault('ui_language', 'en')
    s.setdefault('button_prompts', 'auto')
    s.setdefault('update_check', True)                 # look for a newer release at the start (launcher/updater.py)
    s.setdefault('engine_hz', '0')                    # engine interpolation (experimental): 0 off, else pictures a second            # the game's button prompts: auto | keyboard | controller
    s.setdefault('vulkan_sdk', next((os.path.join('C:\\VulkanSDK', v) for v in sorted(os.listdir('C:\\VulkanSDK'), reverse=True)), '') if os.path.isdir('C:\\VulkanSDK') else '')
    return s


def stats():
    return jload(os.path.join(DATA, 'stats.json'), {'playtime_s': 0, 'sessions': 0, 'last_played': 0})


_CACHE_MB = {}


def cache_mb(path, max_age=60):
    """Size of the shader cache in MB, counted at most once a minute (thousands of files: counting took seconds)."""
    now = time.time()
    hit = _CACHE_MB.get(path)
    if hit and now - hit[0] < max_age:
        return hit[1]
    if not _CACHE_MB.get(path + '|busy'):       # counted on a thread of its own: the page never waits for it
        _CACHE_MB[path + '|busy'] = True

        def count():
            try:
                _CACHE_MB[path] = (time.time(), round(dir_size(path) / 1048576) if os.path.isdir(path) else 0)
            finally:
                _CACHE_MB[path + '|busy'] = False
        threading.Thread(target=count, daemon=True).start()
    return hit[1] if hit else -1                # -1: still counting


def dir_size(path):
    n = 0
    for root, _, files in os.walk(path):
        for f in files:
            try:
                n += os.path.getsize(os.path.join(root, f))
            except OSError:
                pass
    return n


def open_path(path):
    """A file, folder or web page in what the system opens it with (Explorer / the browser; Linux: xdg-open)."""
    if os.name == 'nt':
        os.startfile(path)
    else:
        subprocess.Popen(['xdg-open', path], stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL, start_new_session=True)


def open_in_explorer(path):
    os.makedirs(path, exist_ok=True)
    open_path(path)


# ---------------------------------------------------------------- INI files (in place: comments and order stay)
def ini_read(path):
    """{section: {key: value}}; keys before any section are in section ''."""
    out, sect = {'': {}}, ''
    try:
        with open(path, encoding='utf-8', errors='replace') as f:
            for line in f:
                t = line.strip()
                if not t or t[0] in ';#':
                    continue
                if t.startswith('[') and ']' in t:
                    sect = t[1:t.index(']')].strip().lower()
                    out.setdefault(sect, {})
                    continue
                if '=' in t:
                    k, v = t.split('=', 1)
                    v = v.strip()
                    if k.strip().lower() != 'name':
                        v = re.split(r'\s[;#]', v)[0].strip()
                    out.setdefault(sect, {})[k.strip()] = v
    except OSError:
        pass
    return out


def ini_set(path, section, key, value):
    section = (section or '').lower()
    try:
        with open(path, encoding='utf-8', errors='replace') as f:
            lines = f.read().splitlines()
    except OSError:
        lines = []
    sect, done, sect_end = '', False, None
    for i, line in enumerate(lines):
        t = line.strip()
        if t.startswith('[') and ']' in t:
            if sect == section and sect_end is None:
                sect_end = i
            sect = t[1:t.index(']')].strip().lower()
            continue
        if sect == section and t and t[0] not in ';#' and '=' in t and t.split('=', 1)[0].strip().lower() == key.lower():
            lines[i] = '%s = %s' % (t.split('=', 1)[0].strip(), value)
            done = True
            break
    if not done:
        if sect == section and sect_end is None:
            sect_end = len(lines)
        if sect_end is None:
            if section:
                lines += ['', '[%s]' % section]
            lines.append('%s = %s' % (key, value))
        else:
            while sect_end > 0 and not lines[sect_end - 1].strip():
                sect_end -= 1
            lines.insert(sect_end, '%s = %s' % (key, value))
    os.makedirs(os.path.dirname(path), exist_ok=True)
    with open(path, 'w', encoding='utf-8', newline='\r\n') as f:
        f.write('\n'.join(lines) + '\n')


GRAPHICS_DEFAULTS = {'renderer': 'vulkan', 'window': 'borderless_window', 'width': '1280', 'height': '720', 'vsync': 'clock',
                     'gpu': 'auto', 'console_mode': 'docked', 'resolution_scale': '1.0', 'anisotropic_filtering': 'game',
                     'shader_wait': 'hold', 'profile': 'custom', 'frame_time_overlay': 'off', 'language': 'en-US', 'unfocused': 'run',
                     'performance_overlay': 'off', 'overlay_corner': 'top_left', 'frame_interpolation': 'off',
                     'frame_interpolation_multiplier': 'display', 'achievement_popups': 'on'}
KEYBOARD_DEFAULTS = {'player': '1', 'A': 'SPACE', 'B': 'Q', 'X': 'MOUSE2', 'Y': 'MOUSE1', 'L': 'R', 'R': 'F', 'ZL': 'SHIFT',
                     'ZR': 'CTRL', 'PLUS': 'ESC', 'MINUS': 'TAB', 'STICK_L': 'none', 'STICK_R': 'MOUSE3', 'LEFT': 'LEFT',
                     'UP': 'UP', 'RIGHT': 'RIGHT', 'DOWN': 'DOWN', 'LSTICK_LEFT': 'A', 'LSTICK_UP': 'W', 'LSTICK_RIGHT': 'D',
                     'LSTICK_DOWN': 'S', 'RSTICK_LEFT': 'none', 'RSTICK_UP': 'none', 'RSTICK_RIGHT': 'none', 'RSTICK_DOWN': 'none',
                     'SHAKE': 'E', 'SPIN': 'G'}
MOUSE_DEFAULTS = {'camera': 'on', 'sensitivity': '1.0', 'invert_y': 'off'}
PAD_DEFAULTS = {'layout': 'auto', 'deadzone': '0.10', 'outer_zone': '0.98', 'trigger_threshold': '0.33', 'rumble': 'on',
                'rumble_strength': '1.0'}


PRO_BUTTONS = ('A', 'B', 'X', 'Y', 'L', 'R', 'ZL', 'ZR', 'PLUS', 'MINUS', 'UP', 'DOWN', 'LEFT', 'RIGHT', 'STICK_L', 'STICK_R')


def all_settings():
    g = ini_read(os.path.join(CONFIG, 'graphics.ini')).get('', {})
    c = ini_read(os.path.join(CONFIG, 'controllers.ini'))
    graphics = dict(GRAPHICS_DEFAULTS, **{k: v for k, v in g.items() if k in GRAPHICS_DEFAULTS})
    kb = dict(KEYBOARD_DEFAULTS)
    for k, v in c.get('keyboard', {}).items():
        for d in KEYBOARD_DEFAULTS:
            if d.lower() == k.lower():
                kb[d] = v
    mouse = dict(MOUSE_DEFAULTS, **{k.lower(): v for k, v in c.get('mouse', {}).items() if k.lower() in MOUSE_DEFAULTS})
    pad = dict(PAD_DEFAULTS, **{k.lower(): v for k, v in c.get('general', {}).items() if k.lower() in PAD_DEFAULTS})
    hot = c.get('hotkeys', {})
    players = {k.lower(): v for k, v in c.get('players', {}).items()}
    return {'graphics': graphics, 'keyboard': kb, 'mouse': mouse, 'pad': pad,
            'players': {'player1': players.get('player1', 'auto')}, 'pads': known_pads(),
            'hotkeys': {'amiibo_menu': hot.get('amiibo_menu', 'F2'), 'amiibo_menu_pad': hot.get('amiibo_menu_pad', 'STICK_L+STICK_R'), 'debug_menu': hot.get('debug_menu', 'F1'),
                        'keys_overlay': hot.get('keys_overlay', 'F3'), 'console': hot.get('console', 'F9'),
                        'prop_change': hot.get('prop_change', 'V'), 'prop_change_pad': hot.get('prop_change_pad', 'Y')},
            'modkeys': mod_keybinds(), 'launcher': settings()}


def known_pads():
    """[{'guid', 'name'}] of the controllers the game has seen (config/pads.txt, written by the runtime's nnpad_sdl.c)."""
    out, seen = [], set()
    try:
        with open(os.path.join(CONFIG, 'pads.txt'), encoding='utf-8', errors='replace') as f:
            for line in f:
                guid, _, name = line.rstrip('\r\n').partition('\t')
                if re.fullmatch(r'[0-9a-fA-F]{32}', guid) and guid.lower() not in seen:
                    seen.add(guid.lower())
                    out.append({'guid': guid, 'name': name.strip() or guid})
    except OSError:
        pass
    return out


def mod_keybinds():
    """{mod id: {'name', 'buttons': {BUTTON: value}}} from exefs/keybinds.ini of every installed converted mod."""
    out = {}
    for m in mod_list():
        p = os.path.join(MODS, m['id'], 'exefs', 'keybinds.ini')
        if m['exefs'] and os.path.isfile(p):
            k = ini_read(p).get('keybinds', {})
            out[m['id']] = {'name': m['name'], 'enabled': m['enabled'],
                            'buttons': {b.upper(): v.split(';')[0].strip() for b, v in k.items()}}
    return out


def set_setting(group, key, value):
    value = str(value).strip()
    if group == 'graphics':
        if key not in GRAPHICS_DEFAULTS:
            raise ValueError('unknown graphics setting %s' % key)
        ini_set(os.path.join(CONFIG, 'graphics.ini'), '', key, value)
    elif group in ('keyboard', 'mouse', 'pad', 'hotkeys'):
        sect = {'pad': 'general'}.get(group, group)
        allowed = {'keyboard': KEYBOARD_DEFAULTS, 'mouse': MOUSE_DEFAULTS, 'pad': PAD_DEFAULTS,
                   'hotkeys': {'amiibo_menu': 1, 'amiibo_menu_pad': 1, 'debug_menu': 1, 'keys_overlay': 1, 'console': 1,
                               'prop_change': 1, 'prop_change_pad': 1}}[group]
        if key not in allowed:
            raise ValueError('unknown setting %s' % key)
        if not re.fullmatch(r'[A-Za-z0-9_.+\- ]{0,40}', value):
            raise ValueError('invalid value')
        ini_set(os.path.join(CONFIG, 'controllers.ini'), sect, key, value)
    elif group == 'players':                           # which controller is player 1: a GUID from pads.txt, or auto
        if key != 'player1':
            raise ValueError('unknown setting %s' % key)
        if value.lower() != 'auto' and not re.fullmatch(r'[0-9a-fA-F]{32}', value):
            raise ValueError('invalid controller')
        ini_set(os.path.join(CONFIG, 'controllers.ini'), 'players', key, value)
    elif group.startswith('modkeys:'):                # a converted mod's button: another button, or a key
        mid = safe_id(group[8:])
        p = os.path.join(MODS, mid, 'exefs', 'keybinds.ini')
        btns = mod_keybinds().get(mid, {}).get('buttons', {})
        if key not in btns:
            raise ValueError('this mod does not read %s' % key)
        v = key if value.lower() in ('', 'none') else value if value.upper() in PRO_BUTTONS else 'key:' + value
        if not re.fullmatch(r'[A-Za-z0-9_:]{1,24}', v):
            raise ValueError('invalid value')
        ini_set(p, 'keybinds', key, v)
    elif group == 'launcher':
        s = settings()
        if key == 'volume':
            s[key] = max(0, min(100, int(float(value))))
        elif key == 'engine_hz':
            if value not in ('0', '120', '144', '165', '240'):
                raise ValueError('unknown rate %s' % value)
            s[key] = value
        elif key == 'button_prompts':
            if value not in ('auto', 'keyboard', 'controller'):
                raise ValueError('unknown prompt mode %s' % value)
            s[key] = value
        elif key in ('skip_movies', 'close_on_play', 'update_check'):
            s[key] = value.lower() in ('1', 'true', 'on', 'yes')
        elif key == 'ui_language':
            if value not in ('en', 'de'):
                raise ValueError('unknown language %s' % value)
            s[key] = value
        elif key == 'version':
            if GAME.running():
                raise ValueError('Quit the game first')
            v = next((x for x in versions() if x['id'] == value), None)
            if not v or not v['built']:
                raise ValueError('Version %s is not built (scripts\\setup.py --target %s)' % (value, value))
            s[key] = value
            use_version(value)
        else:
            raise ValueError('unbekannte Einstellung %s' % key)
        jsave(os.path.join(DATA, 'settings.json'), s)
    else:
        raise ValueError('unknown group %s' % group)


def reset_settings(which):
    if which == 'graphics':
        for k, v in GRAPHICS_DEFAULTS.items():
            ini_set(os.path.join(CONFIG, 'graphics.ini'), '', k, v)
    elif which == 'controls':
        for k, v in KEYBOARD_DEFAULTS.items():
            ini_set(os.path.join(CONFIG, 'controllers.ini'), 'keyboard', k, v)
        for k, v in MOUSE_DEFAULTS.items():
            ini_set(os.path.join(CONFIG, 'controllers.ini'), 'mouse', k, v)
        for k, v in PAD_DEFAULTS.items():
            ini_set(os.path.join(CONFIG, 'controllers.ini'), 'general', k, v)


# ---------------------------------------------------------------- mods
def achievement_list(name):
    """The achievements of one save (launcher/achievements.py), updated from the save as it is now."""
    import achievements
    p = save_path(name)
    ud = os.path.dirname(SAVE)
    lang = settings().get('ui_language', 'en')
    try:
        achievements.update(ud, os.path.basename(p), open(p, 'rb').read(), lang)
    except Exception as e:                  # noqa: BLE001  (a damaged save: the list shows what was stored)
        print('achievements: %s' % e)
    return achievements.summary(ud, os.path.basename(p), lang)


def mods_state():
    return jload(os.path.join(DATA, 'mods.json'), {'order': [], 'enabled': {}})


def mod_list():
    st = mods_state()
    found = []
    for mid in sorted(os.listdir(MODS)):
        d = os.path.join(MODS, mid)
        if not os.path.isdir(d):
            continue
        meta = jload(os.path.join(d, 'mod.json'), {})
        has_romfs = os.path.isdir(os.path.join(d, 'romfs'))
        has_code = os.path.isfile(os.path.join(d, 'plugin.dll'))
        has_exefs = os.path.isfile(os.path.join(d, 'exefs', 'exefs.dll'))      # a Switch code mod, converted (tools/exefs)
        can_net = has_exefs and bool(jload(os.path.join(d, 'exefs', 'convert.json'), {}).get('network'))
        found.append({
            'id': mid, 'name': meta.get('name', mid), 'version': meta.get('version', ''), 'author': meta.get('author', ''),
            'description': meta.get('description', ''), 'tags': meta.get('tags', []), 'license': meta.get('license', ''),
            'image': meta.get('image', ''), 'page': meta.get('page', ''), 'gamebanana': meta.get('gamebanana'),
            'romfs': has_romfs, 'code': has_code, 'exefs': has_exefs, 'can_net': can_net, 'online': can_net and bool(st.get('network', {}).get(mid)), 'files': sum(len(f) for _, _, f in os.walk(os.path.join(d, 'romfs'))) if has_romfs else 0,
            'enabled': bool(st['enabled'].get(mid, True)), 'installed': meta.get('installed', 0),
        })
    order = {m: i for i, m in enumerate(st['order'])}
    found.sort(key=lambda m: (order.get(m['id'], 10**6), m['name'].lower()))
    return found


def mod_network(mid, on):
    """Internet for a converted Switch code mod (SMO_NETWORK): off unless the user turns it on for that mod."""
    st = mods_state()
    st.setdefault('network', {})[mid] = bool(on)
    jsave(os.path.join(DATA, 'mods.json'), st)


def mods_save_order(ids):
    st = mods_state()
    st['order'] = [i for i in ids if os.path.isdir(os.path.join(MODS, i))]
    jsave(os.path.join(DATA, 'mods.json'), st)


def mod_toggle(mid, on):
    st = mods_state()
    st['enabled'][mid] = bool(on)
    jsave(os.path.join(DATA, 'mods.json'), st)


def safe_id(s):
    s = re.sub(r'[^a-z0-9\-]+', '-', s.lower()).strip('-')
    return s[:60] or 'mod'


def mod_delete(mid):
    d = os.path.join(MODS, safe_id(mid))
    if os.path.isdir(d) and os.path.commonpath([d, MODS]) == MODS:
        shutil.rmtree(d)
    st = mods_state()
    st['enabled'].pop(mid, None)
    st['order'] = [i for i in st['order'] if i != mid]
    jsave(os.path.join(DATA, 'mods.json'), st)


def build_romfs(log=print):
    """build/romfs_mods for the enabled RomFS mods: only the files the mods bring (hard links; files of later mods win),
    which the game looks at before its own RomFS (SMO_ROMFS_OVERLAY, runtime/nnfs.c), so the game's RomFS is never
    copied, also when it is read in place from another drive. None when no mod changes it."""
    active = [m for m in mod_list() if m['enabled'] and m['romfs']]
    if not active:
        return None
    sig = hashlib.sha1(b'overlay 1\n')
    for m in active:
        root = os.path.join(MODS, m['id'], 'romfs')
        for r, _, fs in os.walk(root):
            for f in sorted(fs):
                p = os.path.join(r, f)
                st = os.stat(p)
                sig.update(('%s|%s|%d|%d\n' % (m['id'], os.path.relpath(p, root), st.st_size, int(st.st_mtime))).encode())
    sig = sig.hexdigest()
    mark = os.path.join(ROMFS_MODS, '.launcher_signature')
    if os.path.isfile(mark) and open(mark).read().strip() == sig:
        return ROMFS_MODS
    log('building the RomFS with %d mod(s)' % len(active))
    if os.path.isdir(ROMFS_MODS):
        shutil.rmtree(ROMFS_MODS)          # only links and copies: the game's own files stay in build/romfs
    case = {}                              # the game's own spelling of a path (Windows does not care, the guest might)
    for r, ds, fs in os.walk(ROMFS):
        for n in ds + fs:
            p = os.path.relpath(os.path.join(r, n), ROMFS)
            case[p.lower()] = p

    def place(src, dst):
        os.makedirs(os.path.dirname(dst), exist_ok=True)
        if os.path.lexists(dst):
            os.remove(dst)
        try:
            os.link(src, dst)
        except OSError:
            shutil.copy2(src, dst)
    for m in active:
        root = os.path.join(MODS, m['id'], 'romfs')
        for r, _, fs in os.walk(root):
            for f in fs:
                src = os.path.join(r, f)
                rel = os.path.relpath(src, root)
                # the game's paths are case-sensitive on the console, but this is Windows: keep the base file's spelling
                place(src, os.path.join(ROMFS_MODS, case.get(rel.lower(), rel)))
    with open(mark, 'w') as f:
        f.write(sig)
    return ROMFS_MODS


# ---------------------------------------------------------------- GameBanana
def gb_get(path, params):
    url = GB_API + path + '?' + urllib.parse.urlencode(params)
    req = urllib.request.Request(url, headers={'User-Agent': UA, 'Accept': 'application/json'})
    with urllib.request.urlopen(req, timeout=20) as r:
        return json.loads(r.read().decode('utf-8'))


def gb_image(rec):
    for im in (rec.get('_aPreviewMedia') or {}).get('_aImages', []) or []:
        base = im.get('_sBaseUrl')
        if base and im.get('_sFile220'):
            return base + '/' + im['_sFile220']
        if base and im.get('_sFile'):
            return base + '/' + im['_sFile']
    return ''


def gb_browse(page=1, cat='', q='', sort='popular'):
    if q:
        d = gb_get('/Util/Search/Results', {'_sModelName': 'Mod', '_sSearchString': q, '_idGameRow': GB_GAME, '_nPage': page})
    else:
        p = {'_nPage': page, '_nPerpage': 15, '_aFilters[Generic_Game]': GB_GAME,
             '_sSort': {'popular': 'Generic_MostLiked', 'new': 'Generic_Newest', 'updated': 'Generic_LatestModified'}.get(sort, 'Generic_MostLiked')}
        if cat:
            p['_aFilters[Generic_Category]'] = int(cat)
        d = gb_get('/Mod/Index', p)
    installed = {str(m.get('gamebanana')): m['id'] for m in mod_list() if m.get('gamebanana')}
    out = []
    for r in d.get('_aRecords', []):
        if r.get('_sModelName', 'Mod') != 'Mod':
            continue
        out.append({'id': r['_idRow'], 'name': r.get('_sName', ''), 'author': (r.get('_aSubmitter') or {}).get('_sName', ''),
                    'category': (r.get('_aRootCategory') or {}).get('_sName', ''), 'likes': r.get('_nLikeCount', 0),
                    'views': r.get('_nViewCount', 0), 'version': r.get('_sVersion', ''), 'image': gb_image(r),
                    'page': r.get('_sProfileUrl', ''), 'installed': installed.get(str(r['_idRow']))})
    meta = d.get('_aMetadata', {})
    return {'items': out, 'total': meta.get('_nRecordCount', len(out)), 'complete': meta.get('_bIsComplete', True)}


def gb_categories():
    d = gb_get('/Mod/Categories', {'_idGameRow': GB_GAME, '_sSort': 'a_to_z', '_bShowEmpty': 'false'})
    return [{'id': c['_idRow'], 'name': c['_sName'], 'count': c.get('_nItemCount', 0)} for c in d]


def gb_details(mid):
    d = gb_get('/Mod/%d' % int(mid), {'_csvProperties': '_sName,_aFiles,_sVersion,_aSubmitter,_sProfileUrl,_sText,_aPreviewMedia,_aRootCategory,_nLikeCount,_sDescription'})
    files = [{'id': f['_idRow'], 'name': f.get('_sFile', ''), 'size': f.get('_nFilesize', 0), 'description': f.get('_sDescription', ''),
              'url': f.get('_sDownloadUrl', ''), 'zip': f.get('_sFile', '').lower().endswith('.zip')} for f in d.get('_aFiles', []) or []]
    text = re.sub(r'<[^>]+>', ' ', d.get('_sText', '') or '')
    text = re.sub(r'\s+', ' ', text).strip()
    return {'id': int(mid), 'name': d.get('_sName', ''), 'version': d.get('_sVersion', ''), 'author': (d.get('_aSubmitter') or {}).get('_sName', ''),
            'page': d.get('_sProfileUrl', ''), 'category': (d.get('_aRootCategory') or {}).get('_sName', ''), 'likes': d.get('_nLikeCount', 0),
            'description': d.get('_sDescription', ''), 'text': text[:2000], 'image': gb_image(d), 'files': gb_checked(files)}


def gb_checked(files):
    """files with 'check' (gb_file_check), fetched side by side; a file GameBanana has no list for gets none."""
    import concurrent.futures

    def one(f):
        try:
            f['check'] = gb_file_check(f['id'])
        except Exception:                # noqa: BLE001  (the check is a hint; the page works without it)
            f['check'] = None
        return f
    with concurrent.futures.ThreadPoolExecutor(4) as ex:
        return list(ex.map(one, files))


GB_FILE_CHECKS = {}


def build_ids():
    """build id (32 hex digits, upper case) -> game version, for every version that is built here."""
    out = {}
    for v in versions():
        h = os.path.join(version_build(v['id']), 'gen', 'image.h')
        if os.path.isfile(h):
            m = re.search(r'GAME_BUILD_ID "([0-9a-fA-F]{32})', open(h).read())
            if m:
                out[m.group(1).upper()] = v['id']
    return out


def gb_file_check(fid):
    """What a GameBanana download holds and which game version it is for, read from the archive's file list that
    GameBanana shows (nothing is downloaded): {state: ok|warn|bad, text, args}. Switch code mods name their IPS patch
    after the build id of the game they patch, so the version is exact for them; RomFS-only mods fit any version."""
    if fid in GB_FILE_CHECKS:
        return GB_FILE_CHECKS[fid]
    tree = (gb_get('/File/%d' % int(fid), {}) or {}).get('_aArchiveFileTree')
    if not tree:
        return None
    paths = []

    def walk(node, pre):
        if isinstance(node, dict):
            for k, v in node.items():
                walk(v, pre + k + '/')
        elif isinstance(node, list):
            for v in node:
                if isinstance(v, (dict, list)):
                    walk(v, pre)
                else:
                    paths.append(pre + str(v))
    walk(tree, '')
    low = [p.lower() for p in paths]
    ips = [os.path.basename(p)[:-4].upper() for p in paths if p.lower().endswith('.ips')]
    code = [p for p in low if '/exefs/' in '/' + p or '/subsdk' in '/' + p or p.endswith('.nso')]
    ids = build_ids()
    if not code and not ips:
        r = {'state': 'ok', 'text': 'Game files: any game version', 'args': []}
    elif any(p.endswith('/exefs/main') or p == 'exefs/main' for p in low):
        r = {'state': 'bad', 'text': 'Replaces the game\'s code (exefs main): not supported', 'args': []}
    elif not ips:
        r = {'state': 'bad', 'text': 'Switch code without a patch (exlaunch): not supported yet', 'args': []}
    else:
        vers = sorted({ids.get(i[:32]) for i in ips if ids.get(i[:32])})
        if BASE_VERSION in vers:
            r = {'state': 'ok', 'text': 'Switch code for {0}: converted for the PC on install', 'args': [BASE_VERSION]}
        elif vers:
            r = {'state': 'warn', 'text': 'Switch code for {0}: only {1} can be converted so far', 'args': [', '.join(vers), BASE_VERSION]}
        else:
            r = {'state': 'bad', 'text': 'Switch code for another game version (build {0}), not {1}',
                 'args': [', '.join(sorted({i[:8] for i in ips})), BASE_VERSION]}
    GB_FILE_CHECKS[fid] = r
    return r


def find_romfs_root(names):
    """The folder inside a mod archive that is the RomFS: a folder named romfs, or the parent of the game's top folders."""
    best = None
    for n in names:
        parts = [p for p in n.replace('\\', '/').split('/') if p]
        for i, p in enumerate(parts[:-1]):
            if p.lower() == 'romfs':
                cand = '/'.join(parts[:i + 1])
                if best is None or len(cand) < len(best):
                    best = cand
    if best is not None:
        return best + '/'
    for n in names:
        parts = [p for p in n.replace('\\', '/').split('/') if p]
        for i, p in enumerate(parts[:-1]):
            if p.lower() in ROMFS_TOP:
                return '/'.join(parts[:i]) + ('/' if i else '')
    return None


def gb_install(mod_id, file_id, progress=lambda s: None):
    det = gb_details(mod_id)
    f = next((x for x in det['files'] if x['id'] == int(file_id)), None)
    if not f:
        raise ValueError('file not found')
    if not f['zip']:
        raise ValueError('Only ZIP archives can be installed directly. Download "%s" on the mod page, unpack it and put its '
                         'romfs folder into a new folder under mods\\ (Open mods folder).' % f['name'])
    u = urllib.parse.urlparse(f['url'])
    if u.scheme != 'https' or not (u.hostname == 'gamebanana.com' or u.hostname.endswith('.gamebanana.com')):
        raise ValueError('unexpected download address')
    progress('Downloading %s' % f['name'])
    req = urllib.request.Request(f['url'], headers={'User-Agent': UA})
    with urllib.request.urlopen(req, timeout=120) as r:
        data = r.read(2 * 1024 ** 3)
    z = zipfile.ZipFile(io.BytesIO(data))
    names = [n for n in z.namelist() if not n.endswith('/')]
    low = [n.lower() for n in names]
    code = [n for n in low if '/exefs/' in '/' + n or n.endswith('.nso') or '/subsdk' in n or n.endswith('main.npdm')]
    root = find_romfs_root(names)
    if root is None and not code:
        raise ValueError('This archive has no romfs folder and no game data folders (ObjectData, StageData, ...).')
    mid = safe_id('gb-%d-%s' % (det['id'], det['name']))
    dest = os.path.join(MODS, mid)
    tmp = dest + '.part'
    if os.path.isdir(tmp):
        shutil.rmtree(tmp)
    os.makedirs(tmp)
    if code:
        convert_exefs(z, names, tmp, progress)
    n = 0
    for name in names:
        if root is None or not name.startswith(root):
            continue
        rel = name[len(root):]
        target = os.path.normpath(os.path.join(tmp, 'romfs', rel))
        if os.path.commonpath([target, os.path.join(tmp, 'romfs')]) != os.path.join(tmp, 'romfs'):
            continue                                     # a path that leaves the folder (../): skipped
        os.makedirs(os.path.dirname(target), exist_ok=True)
        with z.open(name) as src, open(target, 'wb') as dst:
            shutil.copyfileobj(src, dst)
        n += 1
    if not n and not code:
        shutil.rmtree(tmp)
        raise ValueError('The archive has no files in its romfs folder')
    jsave(os.path.join(tmp, 'mod.json'), {
        'id': mid, 'name': det['name'], 'version': det['version'], 'author': det['author'], 'description': det['description'],
        'tags': [det['category']] if det['category'] else [], 'image': det['image'], 'page': det['page'], 'gamebanana': det['id'],
        'file': f['name'], 'installed': int(time.time())})
    if os.path.isdir(dest):
        shutil.rmtree(dest)
    os.replace(tmp, dest)
    mod_toggle(mid, True)
    return {'id': mid, 'files': n, 'exefs': bool(code)}


def convert_exefs(z, names, dest, progress):
    """Switch code (exefs: a Starlight module + IPS patch) -> <dest>/exefs/exefs.dll via tools/exefs/convert.py."""
    src = dest + '.src'
    if os.path.isdir(src):
        shutil.rmtree(src)
    os.makedirs(src)
    try:
        for name in names:
            low = name.lower()
            if not (low.endswith('.ips') or '/exefs/' in '/' + low or '/subsdk' in '/' + low):
                continue
            target = os.path.normpath(os.path.join(src, name))
            if os.path.commonpath([target, src]) != src:
                continue
            os.makedirs(os.path.dirname(target), exist_ok=True)
            with z.open(name) as a, open(target, 'wb') as b:
                shutil.copyfileobj(a, b)
        progress('Converting the Switch code (exefs) for the PC: this takes a minute or two')
        r = subprocess.run([PY, '-I', os.path.join(REPO, 'tools', 'exefs', 'convert.py'), src, dest],
                           capture_output=True, text=True, creationflags=NOWIN)
        if r.returncode:
            msg = next((l[len('NOT CONVERTED: '):] for l in r.stdout.splitlines() if l.startswith('NOT CONVERTED: ')), None)
            shutil.rmtree(dest, ignore_errors=True)
            raise ValueError('The Switch code of this mod could not be converted: %s'
                             % (msg or (r.stdout + r.stderr).strip()[-600:]))
    finally:
        shutil.rmtree(src, ignore_errors=True)


# ---------------------------------------------------------------- game files (saves)
def save_files():
    out = []
    if os.path.isdir(SAVE):
        for f in sorted(os.listdir(SAVE)):
            p = os.path.join(SAVE, f)
            if not os.path.isfile(p) or not re.fullmatch(r'File\d+\.bin', f):
                continue
            info = {'name': f, 'size': os.path.getsize(p), 'mtime': int(os.path.getmtime(p))}
            try:
                g = smo_save.GameFile(open(p, 'rb').read())
                info['crc_ok'] = g.crc_ok()
                info['summary'] = save_summary(g)
            except smo_save.SaveError as e:
                info['error'] = str(e)
            out.append(info)
    return out


def save_summary(g):
    def first(*paths):
        for p in paths:
            v = g.get(p)
            if v is not None:
                return v
        return None
    moons = 0                                   # one walk over ShineData (a lookup per entry walked the array again each time)
    for n in (next((c for c in g.tree(max_items=4000).get('children', []) if c['name'] == 'ShineData'), {}) or {}).get('children', []):
        moons += 1 if any(k['name'] == 'IsGet' and k.get('value') for k in n.get('children', [])) else 0
    return {k: v for k, v in {
        'coins': first('CoinNum'), 'stage': first('StageName'), 'world': first('WorldId'),
        'playtime': first('PlayTimeTotal'), 'moons': moons, 'cap': first('CurrentCapName'), 'cloth': first('CurrentClothName'),
    }.items() if v is not None}


def save_path(name):
    if not re.fullmatch(r'File\d+\.bin', name or ''):
        raise ValueError('invalid file')
    return os.path.join(SAVE, name)


def save_backup(reason='manual'):
    if not os.path.isdir(SAVE):
        raise ValueError('There is no save yet')
    stamp = time.strftime('%Y-%m-%d_%H-%M-%S')
    dest = os.path.join(DATA, 'save_backups', '%s_%s' % (stamp, safe_id(reason)))
    shutil.copytree(SAVE, dest)
    return os.path.basename(dest)


def save_backups():
    root = os.path.join(DATA, 'save_backups')
    if not os.path.isdir(root):
        return []
    return [{'name': b, 'size': dir_size(os.path.join(root, b))} for b in sorted(os.listdir(root), reverse=True)]


def save_restore(name):
    root = os.path.join(DATA, 'save_backups')
    src = os.path.normpath(os.path.join(root, name))
    if os.path.commonpath([src, root]) != root or not os.path.isdir(src):
        raise ValueError('Backup not found')
    if GAME.running():
        raise ValueError('Erst das Spiel beenden')
    if os.path.isdir(SAVE):
        save_backup('before-restore')
        shutil.rmtree(SAVE)
    shutil.copytree(src, SAVE)


def save_write(name, changes):
    if GAME.running():
        raise ValueError('The game is running: quit it first, or it overwrites the changes')
    p = save_path(name)
    g = smo_save.GameFile(open(p, 'rb').read())
    for c in changes:
        g.set(c['path'], c['value'])
    b = save_backup('editor')
    with open(p + '.tmp', 'wb') as f:
        f.write(g.data())
    os.replace(p + '.tmp', p)
    return b


# ---------------------------------------------------------------- the button prompts with the player's keys
def build_keyfont(romfs, mods=None):
    """<version build>/keyfont/LocalizedData/<lang>/LayoutData/FontData.szs: the game's font with keycaps for the
    controller buttons (tools/port/keyfont.py), made again only when the bindings, the language or the source change.
    Returns the folder (SMO_KEYFONT) or None (no keycaps for the game language's files)."""
    lang = smo_save.GAME_LANG_FOLDER.get(all_settings()['graphics'].get('language', 'en-US'), 'USen')
    src = os.path.join(romfs, 'LocalizedData', lang, 'LayoutData', 'FontData.szs')
    if mods and os.path.isfile(os.path.join(mods, 'LocalizedData', lang, 'LayoutData', 'FontData.szs')):
        romfs = mods                                    # a mod brings its own font: the keycaps go on that one
        src = os.path.join(romfs, 'LocalizedData', lang, 'LayoutData', 'FontData.szs')
    if not os.path.isfile(src):
        return None
    out = os.path.join(os.path.dirname(BIN), 'keyfont')
    ctl = os.path.join(CONFIG, 'controllers.ini')
    caps = os.path.join(HERE, 'web', 'img', 'keycaps')
    sig = hashlib.sha1()
    c = ini_read(ctl) if os.path.isfile(ctl) else {}
    sig.update(repr((lang, sorted(c.get('keyboard', {}).items()), sorted(c.get('mouse', {}).items()))).encode())
    for p in [src, os.path.join(REPO, 'tools', 'port', 'keyfont.py')] + [os.path.join(caps, f) for f in sorted(os.listdir(caps))]:
        st = os.stat(p)
        sig.update(('%s|%d|%d' % (p, st.st_size, int(st.st_mtime))).encode())
    sig = sig.hexdigest()
    mark = os.path.join(out, '.signature')
    dst = os.path.join(out, 'LocalizedData', lang, 'LayoutData', 'FontData.szs')
    if os.path.isfile(mark) and open(mark).read().strip() == sig and os.path.isfile(dst) and all(os.path.isfile(os.path.join(out, n)) for n in ('prompts.bin', 'keycaps.bin')):
        return out
    sys.path.insert(0, os.path.join(REPO, 'tools', 'port'))
    import keyfont
    font = keyfont.load(romfs, lang)
    keyfont.apply_bindings(font, ctl)
    keyfont.write_pair(romfs, lang, out, font)
    with open(mark, 'w') as f:
        f.write(sig)
    return out


# ---------------------------------------------------------------- the game process
class Game:
    def __init__(self):
        self.proc = None
        self.started = 0
        self.lock = threading.Lock()
        self.last_error = ''

    def running(self):
        return self.proc is not None and self.proc.poll() is None

    def start(self):
        with self.lock:
            if self.running():
                raise ValueError('The game is already running')
            exe = os.path.join(BIN, 'smo_native.exe')
            if not os.path.isfile(exe):
                raise ValueError('The game is not built yet (scripts\\setup.py)')
            sys.path.insert(0, os.path.join(REPO, 'tools'))
            import wine                          # Linux: the game runs with Wine / Proton
            if wine.available():
                raise ValueError(wine.available())
            s = settings()
            env = dict(os.environ)
            if s.get('vulkan_sdk'):
                env['VULKAN_SDK'] = s['vulkan_sdk']
            env['SMO_VOLUME'] = str(s['volume'])
            if s['skip_movies']:
                env['SMO_SKIP_MOVIES'] = '1'
            else:
                env.pop('SMO_SKIP_MOVIES', None)
            # the save remembers the language it was made in (Common.bin) and the game keeps using that one: bring it in
            # line with the chosen game language ("system" leaves it alone)
            lang = all_settings()['graphics'].get('language', 'en-US')
            common = os.path.join(SAVE, 'Common.bin')
            if lang != 'system' and os.path.isfile(common):
                try:
                    old = smo_save.set_common_language(common, lang)
                    if old:
                        print('save language %s -> %s' % (old, smo_save.GAME_LANG_FOLDER.get(lang)))
                except smo_save.SaveError as e:
                    print('save language not changed: %s' % e)
            if not os.path.isdir(ROMFS):               # read in place from the game folder, which moved or is gone
                raise ValueError('The game files are not found any more (%s): choose their folder again (Settings → Info → Game files) '
                                 'and build the game again.' % (settings().get('game_files') or ROMFS))
            mods = build_romfs()
            env.pop('SMO_ROMFS', None)                 # the game's own RomFS: build/romfs (runtime/nnfs.c's default)
            if mods:
                env['SMO_ROMFS_OVERLAY'] = os.path.abspath(mods)
            else:
                env.pop('SMO_ROMFS_OVERLAY', None)
            try:                                       # the button prompts with the keyboard's keys (tools/port/keyfont.py)
                kf = build_keyfont(ROMFS, mods)
                if kf:
                    env['SMO_KEYFONT'] = kf
                else:
                    env.pop('SMO_KEYFONT', None)
            except Exception as e:                     # noqa: BLE001  (the game runs with the controller's prompts then)
                print('key prompts not built: %s' % e)
                env.pop('SMO_KEYFONT', None)
            env['SMO_PROMPTS'] = s.get('button_prompts', 'auto')
            env['SMO_UI_LANG'] = s.get('ui_language', 'en')     # the language of the game window's own panels (shader preparation)
            if s.get('engine_hz', '0') != '0':                # runtime/engine_interp.c, docs/INTERPOLATION.md
                env['SMO_ENGINE_HZ'] = s['engine_hz']
            else:
                env.pop('SMO_ENGINE_HZ', None)
            # what co-op compares: every mod that is on, with its version (runtime/coop.c, a joiner's mods must match the host's)
            on = [m for m in mod_list() if m['enabled'] and (m['romfs'] or m['code'] or m['exefs'])]
            clean = lambda t: str(t).replace(';', ',').replace('|', '/').strip()
            if on:
                env['SMO_MOD_LIST'] = ';'.join('%s|%s' % (clean(m['name']) or m['id'], clean(m['version'])) for m in on)
            else:
                env.pop('SMO_MOD_LIST', None)
            code = [m for m in mod_list() if m['enabled'] and m['code']]
            if code:
                env['SMO_MODS'] = ';'.join('%s|%s' % (m['id'], os.path.join(MODS, m['id'])) for m in code)
            else:
                env.pop('SMO_MODS', None)
            exefs = [m for m in mod_list() if m['enabled'] and m['exefs']]
            if len(exefs) > 1:
                raise ValueError('Only one Switch code mod can be on at a time (they all load at the same place): %s'
                                 % ', '.join(m['name'] for m in exefs))
            if exefs and CURRENT_VERSION != BASE_VERSION:
                raise ValueError('%s was converted for game version %s: switch to that version or turn the mod off'
                                 % (exefs[0]['name'], BASE_VERSION))
            if exefs:
                env['SMO_EXEFS'] = '%s|%s' % (exefs[0]['id'], os.path.join(MODS, exefs[0]['id']))
            else:
                env.pop('SMO_EXEFS', None)
            if exefs and exefs[0]['online']:
                env['SMO_NETWORK'] = '1'          # the game's sockets reach the internet (otherwise only loopback)
            else:
                env.pop('SMO_NETWORK', None)
            cmd = [PY, os.path.join(REPO, 'scripts', 'run.py'), 'play', '--exe', 'smo_native.exe', '--seconds', '0']
            if CURRENT_VERSION != BASE_VERSION:
                cmd += ['--target', CURRENT_VERSION]
            self.proc = subprocess.Popen(cmd,
                                         cwd=REPO, env=env, creationflags=NOWIN, start_new_session=os.name != 'nt',
                                         stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
            self.started = time.time()
            threading.Thread(target=self._watch, args=(self.proc, self.started), daemon=True).start()

    def _watch(self, proc, t0):
        proc.wait()
        st = stats()
        st['playtime_s'] = int(st.get('playtime_s', 0) + (time.time() - t0))
        st['sessions'] = st.get('sessions', 0) + 1
        st['last_played'] = int(time.time())
        jsave(os.path.join(DATA, 'stats.json'), st)

    def stop(self):
        if self.running() and os.name != 'nt':        # Linux: run.py and Wine run in a process group of their own
            import signal
            os.killpg(self.proc.pid, signal.SIGKILL)
            sys.path.insert(0, os.path.join(REPO, 'tools'))
            import wine
            wine.stop()                              # what Proton started outside that group
        elif self.running():
            subprocess.run(['taskkill', '/PID', str(self.proc.pid), '/T', '/F'], capture_output=True)


GAME = Game()


def first_settings():
    """SteamOS, before graphics.ini exists: cover the screen (the game mode shows one window at a time); on a Steam Deck
    draw 1440x810 instead of 1920x1080, still more than its 1280x800 screen shows. Everything can be changed afterwards."""
    path = os.path.join(CONFIG, 'graphics.ini')
    if os.name == 'nt' or os.path.exists(path):
        return
    sys.path.insert(0, os.path.join(REPO, 'tools'))
    import wine
    if wine.steamos() or wine.steam_deck():
        ini_set(path, '', 'window', 'borderless_fullscreen')
    if wine.steam_deck():
        ini_set(path, '', 'resolution_scale', '0.75')


use_version(settings()['version'] if any(v['id'] == settings()['version'] and v['built'] for v in versions()) else BASE_VERSION)
try:
    first_settings()
except OSError as e:
    print('first settings not written: %s' % e)


# ---------------------------------------------------------------- first start: the game files and the build
def setup_state():
    s = settings()
    return {'built': any(v['id'] == BASE_VERSION and v['built'] for v in versions()), 'game_files': s.get('game_files', ''),
            'asked': bool(s.get('setup_asked'))}


def game_icon():
    """The game's own title icon, when the user's game files bring it (some dump tools write the control data next to
    ExeFS / RomFS: icon_<language>.dat, a JPEG). Only read from there and shown by the launcher; never copied or shipped."""
    base = settings().get('game_files') or ''
    if not base or not os.path.isdir(base):
        return ''
    found = []
    for root in (base, os.path.dirname(base)):
        for dirpath, dirs, files in os.walk(root):
            depth = dirpath[len(root):].count(os.sep)
            if depth >= 2:
                dirs[:] = []
            dirs[:] = [d for d in dirs if d.lower() not in ('romfs', 'exefs')]     # big trees without the icon
            for f in files:
                low = f.lower()
                if low.startswith('icon') and low.endswith(('.dat', '.jpg', '.jpeg', '.png')):
                    found.append(os.path.join(dirpath, f))
        if found:
            break
    found.sort(key=lambda p: (0 if 'americanenglish' in p.lower() else 1 if 'english' in p.lower() else 2, p))
    for p in found:
        try:
            with open(p, 'rb') as fh:
                head = fh.read(4)
        except OSError:
            continue
        if head[:3] == bytes((0xFF, 0xD8, 0xFF)) or head == bytes((0x89, 0x50, 0x4E, 0x47)):      # JPEG or PNG, whatever the name
            return p
    return ''


def setup_check(path):
    """Where the ExeFS / RomFS are inside the folder the user named (tools/port/import_decrypted.py)."""
    sys.path.insert(0, os.path.join(REPO, 'tools', 'port'))
    import import_decrypted
    if not path or not os.path.isdir(path):
        raise ValueError('That folder does not exist')
    vs = import_decrypted.find_versions(path)
    known = [v for v in vs if v['version'] and v['version'] in KNOWN_VERSIONS]
    if not known:
        raise ValueError('No supported game version in this folder (found build %s; supported: %s)'
                         % (', '.join(v['build_id'][:8] for v in vs), ', '.join(KNOWN_VERSIONS)))
    known.sort(key=lambda v: KNOWN_VERSIONS.index(v['version']))
    return {'versions': [v['version'] for v in known], 'exefs': known[0]['exefs'], 'romfs': known[0]['romfs']}


def setup_mark_asked():
    s = settings()
    s['setup_asked'] = True
    jsave(os.path.join(DATA, 'settings.json'), s)


def vcvars():
    vw = os.path.join(os.environ.get('ProgramFiles(x86)', r'C:\Program Files (x86)'), 'Microsoft Visual Studio', 'Installer', 'vswhere.exe')
    if os.path.isfile(vw):
        r = subprocess.run([vw, '-latest', '-products', '*', '-find', r'VC\Auxiliary\Build\vcvars64.bat'],
                           capture_output=True, text=True, creationflags=NOWIN)
        if r.stdout.strip():
            return r.stdout.strip().splitlines()[0]
    return r'C:\Program Files (x86)\Microsoft Visual Studio\2019\BuildTools\VC\Auxiliary\Build\vcvars64.bat'


class BuildClock:
    """How far the build is and how long it still takes, from the step lines scripts/setup.py prints ("[lift] ...",
    "[compile] done (...)") and the compiler's "k/n done". Each step's time comes from the last build on this PC
    (data/build_times.json); the first time a guess stands in (measured on a 16-thread PC), scaled by how fast the
    steps so far went. The compiler's time is spread over the jobs (scripts/setup.py: one per core but two), so its guess
    is the compiler time divided by them. "extract" also brings the RomFS in: links, or read in place from another
    drive; only from a hard disk onto a faster drive a copy of about 5 GB (107 s)."""
    GUESS = {'extract': 10, 'romfs': 1, 'fonts': 1, 'functions': 5, 'names': 60, 'lift': 15,
             'compile': 0, 'tables': 10, 'sdk': 5, 'link': 45}
    COMPILE_CPU = 2300                  # seconds of compiler time for all of main (clang 9 -O2: 2195 s measured)
    COPY = 110                          # copying the RomFS from a hard disk
    IO = ('extract', 'romfs', 'fonts')  # copying: says nothing about how fast this PC compiles
    FILE = os.path.join(DATA, 'build_times.json')
    STEP = re.compile(r'^\[(\w+)\]( done \()?')
    COUNT = re.compile(r'^(\d+)/(\d+) done')

    def __init__(self, versions, other_drive=False):
        try:
            learned = json.load(open(self.FILE, encoding='utf-8'))
        except (OSError, ValueError):
            learned = {}
        self.learned = learned if isinstance(learned, dict) else {}
        self.order = [n for n in self.GUESS]
        self.jobs = max(1, (os.cpu_count() or 2) - 2)
        self.other_drive = other_drive
        self.runs = len(versions) or 1
        self.run = -1
        self.step = None
        self.step_t0 = 0.0
        self.sub = None                  # (k, n) of the compiler
        self.took = {}                   # step -> seconds, this build (first version)
        self.done_expected = 0.0         # expected seconds of the steps behind us
        self.done_actual = 0.0
        self.t0 = time.time()

    def expect(self, name):
        v = self.learned.get(name)
        if isinstance(v, (int, float)) and v > 0:
            return float(v)
        if name == 'compile':
            return self.COMPILE_CPU / self.jobs
        if name == 'extract' and self.other_drive:
            return float(self.COPY)
        return float(self.GUESS.get(name, 10))

    def _close_step(self):
        if self.step is None:
            return
        secs = time.time() - self.step_t0
        if self.run == 0:
            self.took[self.step] = self.took.get(self.step, 0) + secs
        if self.step not in self.IO:
            self.done_expected += self.expect(self.step)
            self.done_actual += secs
        self.step = None
        self.sub = None

    def line(self, text):
        if text.startswith('=== version'):
            self._close_step()
            self.run += 1
            return
        m = self.STEP.match(text)
        if m and m.group(1) in self.GUESS:
            name = m.group(1)
            if m.group(2):               # "[name] done (...)": already built, takes no time
                self._close_step()
                return
            if name != self.step:
                self._close_step()
                self.step, self.step_t0 = name, time.time()
            return
        m = self.COUNT.match(text)
        if m and self.step == 'compile':
            self.sub = (int(m.group(1)), int(m.group(2)))

    def now(self):
        """(fraction 0..1, seconds left or None while it cannot tell yet)"""
        total_one = sum(self.expect(n) for n in self.order)
        total = total_one * self.runs
        run = max(self.run, 0)
        # this version: the steps before the current one count as done (skipped ones too)
        idx = self.order.index(self.step) if self.step in self.order else None
        cur_exp = self.expect(self.step) if self.step else 0.0
        in_step = time.time() - self.step_t0 if self.step else 0.0
        if self.step == 'compile' and self.sub and self.sub[1]:
            k, n = self.sub
            part = k / n
            cur_left = in_step / part * (1 - part) if k >= 3 else cur_exp * (1 - part)
        else:
            part = min(in_step / cur_exp, 0.95) if cur_exp else 0.0
            cur_left = max(cur_exp - in_step, cur_exp * 0.05)
        before = sum(self.expect(n) for n in self.order[:idx]) if idx is not None else 0.0
        after = sum(self.expect(n) for n in self.order[idx + 1:]) if idx is not None else total_one
        frac = (run * total_one + before + cur_exp * part) / total if total else 0.0
        # how fast this PC is next to the expectation, from what already ran (only once there is enough to judge)
        speed = self.done_actual / self.done_expected if self.done_expected >= 60 and self.done_actual >= 20 else 1.0
        speed = min(max(speed, 0.25), 4.0)
        left = cur_left + (after + (self.runs - run - 1) * total_one) * speed
        known = bool(self.learned) or self.done_actual >= 20 or time.time() - self.t0 >= 30
        return min(max(frac, 0.0), 0.99), (int(left) if known else None)

    def save(self):
        self._close_step()
        if not self.took:
            return
        merged = dict(self.learned)
        for name, secs in self.took.items():
            if secs >= 3:                # a step that really ran (not one that was done already)
                merged[name] = round(secs, 1)
        try:
            jsave(self.FILE, merged)
        except OSError:
            pass


def setup_build(path, progress=lambda s, **more: None):
    """scripts/setup.py --decrypted <path> --target <v> for every version in the folder (1.0.0 first: an update uses its
    fonts), in the compiler's environment; the last line printed is the progress."""
    found = setup_check(path)['versions']
    s = settings()
    s['game_files'] = path
    s['setup_asked'] = True
    jsave(os.path.join(DATA, 'settings.json'), s)
    if os.name != 'nt':                 # Linux: tools/toolchain.py sets up clang, xwin and lld for the cross build
        script = os.path.join(DATA, 'build_game.sh')
        with open(script, 'w', encoding='utf-8', newline='\n') as f:
            f.write('#!/bin/sh\ncd "%s" || exit 1\n' % REPO)
            for v in found:
                f.write('echo "=== version %s ==="\n' % v)
                f.write('"%s" -u scripts/setup.py --target %s --decrypted "%s" || exit 1\n' % (PY, v, path))
        cmdline = ['sh', script]
    else:
        script = os.path.join(DATA, 'build_game.cmd')
        cmdline = ['cmd', '/c', script]
    with (open(os.devnull, 'w') if os.name != 'nt' else open(script, 'w', encoding='utf-8', newline='')) as f:
        f.write('@echo off\r\ncd /d "%s"\r\n' % REPO)
        # by full path: with NoDefaultCurrentDirectoryInExePath set, cmd does not find a bare "local.cmd"
        f.write('if exist "%s\\local.cmd" call "%s\\local.cmd"\r\n' % (REPO, REPO))
        f.write('if not defined VSVARS set "VSVARS=%s"\r\n' % vcvars())
        f.write('if defined VULKAN_SDK set "PATH=%VULKAN_SDK%\\Bin;%PATH%"\r\n')
        # the C library / Windows SDK from deps\xwin (install.ps1, links with lld), else the Visual Studio Build Tools
        f.write('call "%s\\scripts\\xwin_env.cmd" || call "%%VSVARS%%" >nul || (echo The C compiler environment was not found: see BUILDING.md & exit /b 1)\r\n' % REPO)
        for v in found:
            f.write('echo === version %s ===\r\n' % v)
            f.write('"%s" -u scripts\\setup.py --target %s --decrypted "%s" || exit /b 1\r\n' % (PY, v, path))
    log = os.path.join(DATA, 'build_game.log')
    with open(log, 'w', encoding='utf-8') as lf:
        p = subprocess.Popen(cmdline, cwd=REPO, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True,
                             encoding='utf-8', errors='replace', creationflags=NOWIN)
        last = ''
        drive = lambda p: os.path.splitdrive(os.path.abspath(p))[0].lower()
        copy = False                            # tools/port/import_decrypted.py place_romfs: a copy only from a hard disk
        if drive(path) != drive(REPO):
            sys.path.insert(0, os.path.join(REPO, 'tools', 'port'))
            import import_decrypted
            copy = import_decrypted.drive_kind(path) == 'HDD' and import_decrypted.drive_kind(REPO) != 'HDD'
        clock = BuildClock(found, other_drive=copy)
        lock = threading.Lock()
        running = [True]

        def report():
            with lock:
                frac, eta = clock.now()
                progress(last[:160], frac=round(frac, 4), eta=eta, step=clock.step or '')

        def tick():                             # steps like the lift print little for minutes: the time still moves
            while running[0]:
                time.sleep(1.0)
                if running[0]:
                    report()

        threading.Thread(target=tick, daemon=True).start()
        try:
            for line in p.stdout:
                lf.write(line)
                line = line.strip()
                if line:
                    with lock:
                        last = line
                        before = clock.step
                        clock.line(line)
                    if clock.step != before:    # a new step shows at once, the rest with the next tick
                        report()
            p.wait()
        finally:
            running[0] = False
    if p.returncode:
        raise ValueError('The build stopped: %s (whole log: %s)' % (last, log))
    clock.save()
    use_version(BASE_VERSION)
    return {'ok': True, 'versions': found}


def state():
    st = stats()
    playing = GAME.running()
    cur = time.time() - GAME.started if playing else 0
    cache_files = os.path.join(CACHE, 'vk')
    mods = mod_list()
    return {
        'built': os.path.isfile(os.path.join(BIN, 'smo_native.exe')),
        'version': CURRENT_VERSION, 'versions': versions(), 'running': playing,
        'game_icon': game_icon(),
        'launcher_version': (jload_text(os.path.join(HERE, 'version.txt')) or '0').strip(),
        'playtime_s': int(st.get('playtime_s', 0) + cur), 'sessions': st.get('sessions', 0), 'last_played': st.get('last_played', 0),
        'cache_mb': cache_mb(cache_files),
        'mods_total': len(mods), 'mods_enabled': sum(1 for m in mods if m['enabled']),
        'save_exists': os.path.isdir(SAVE) and any(re.fullmatch(r'File\d+\.bin', f) for f in os.listdir(SAVE)),
    }
