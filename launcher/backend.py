"""The launcher's logic for the Atlas Recomp app window (launcher/app, "Atlas Recomp.exe"), over a pipe instead of HTTP.

    .venv\\Scripts\\python.exe -u launcher\\backend.py        (the app starts it; nothing to run by hand)

One JSON object per line on stdin: {"id": 1, "method": "state", "params": {...}}. One per line on stdout:
{"id": 1, "result": ...} or {"id": 1, "error": "text"}; long jobs (build, mod install) also send
{"event": "progress", "id": 1, "text": "..."} while they run. Every call runs on a thread of its own, so a slow one
(GameBanana, a build) never holds up the others. The process ends when the app closes the pipe, so it can never outlive
the window or be left behind (the old web launcher's server stopped itself when the browser window missed a heartbeat,
which is where its "Failed to fetch" errors came from). The work itself is done by the functions in server.py.
"""
import json
import os
import sys
import threading
import traceback

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)

for _s in (sys.stdin, sys.stdout, sys.stderr):      # the pipe is UTF-8 whatever the Windows code page is
    _s.reconfigure(encoding='utf-8', errors='replace')
OUT = sys.stdout                 # the pipe to the app: only protocol lines go here
sys.stdout = sys.stderr          # anything else printed (server.py logs) goes to stderr
OUT_LOCK = threading.Lock()

import server as L  # noqa: E402
import smo_save  # noqa: E402
import updater as U  # noqa: E402


def send(obj):
    line = json.dumps(obj, ensure_ascii=False)
    with OUT_LOCK:
        OUT.write(line + '\n')
        OUT.flush()


def _open(what, id=None):
    where = {'save': L.SAVE, 'mods': L.MODS, 'logs': L.run_dir(), 'cache': L.CACHE, 'docs': L.DOCS,
             'backups': os.path.join(L.DATA, 'save_backups'), 'config': L.CONFIG, 'sdk': os.path.join(L.REPO, 'modding')}.get(what)
    if not where:
        raise ValueError('unknown folder')
    if what == 'gamelog':                       # the last start's game output (the one before: play.prev.log)
        log = os.path.join(L.run_dir(), 'play.log')
        if not os.path.isfile(log):
            raise ValueError('No game log yet: it is written from the first start on')
        L.open_path(log)
        return {'ok': True}
    if what == 'mods' and id:
        where = os.path.join(L.MODS, L.safe_id(id))
    L.open_in_explorer(where)
    return {'ok': True}


def _url(url):
    import urllib.parse
    pu = urllib.parse.urlparse(url or '')
    if pu.scheme == 'https' and (pu.hostname or '').endswith('gamebanana.com'):
        L.open_path(url)
        return {'ok': True}
    raise ValueError('GameBanana pages only')


def _docs(name='README.md'):
    name = os.path.basename(name or 'README.md')
    path = os.path.join(L.DOCS, name)
    if not os.path.isfile(path):
        raise ValueError('not found')
    return {'name': name, 'text': open(path, encoding='utf-8').read(),
            'all': sorted(f for f in os.listdir(L.DOCS) if f.endswith('.md'))}


def _save_tree(file):
    g = smo_save.GameFile(open(L.save_path(file), 'rb').read())
    return {'tree': g.tree(), 'strings': g.strs, 'crc_ok': g.crc_ok()}


def _cache_clear():
    import shutil
    if L.GAME.running():
        raise ValueError('Quit the game first')
    if os.path.isdir(os.path.join(L.CACHE, 'vk')):
        shutil.rmtree(os.path.join(L.CACHE, 'vk'))
    L._CACHE_MB.clear()
    return {'ok': True}


def _ok(fn):
    def call(**kw):
        fn(**kw)
        return {'ok': True}
    return call


def _status():
    """Whether the game can be started at all, with the reason when not (shown on the start page)."""
    s = L.setup_state()
    return {'setup': s, 'news_lang': L.settings().get('ui_language', 'en')}


METHODS = {
    'state': lambda: L.state(),
    'status': _status,
    'settings': lambda: L.all_settings(),
    'set': _ok(lambda group, key, value: L.set_setting(group, key, value)),
    'reset': _ok(lambda which: L.reset_settings(which)),
    'play': _ok(lambda: L.GAME.start()),
    'stop': _ok(lambda: L.GAME.stop()),
    'mods.installed': lambda: L.mod_list(),
    'mods.browse': lambda page=1, cat='', q='', sort='popular': L.gb_browse(int(page), cat, q, sort),
    'mods.categories': lambda: L.gb_categories(),
    'mods.details': lambda id: L.gb_details(int(id)),
    'mods.toggle': _ok(lambda id, enabled: L.mod_toggle(id, enabled)),
    'mods.network': _ok(lambda id, enabled: L.mod_network(id, enabled)),
    'mods.delete': _ok(lambda id: L.mod_delete(id)),
    'mods.order': _ok(lambda ids: L.mods_save_order(ids)),
    'save.files': lambda: L.save_files(),
    'save.tree': _save_tree,
    'save.write': lambda file, changes: {'backup': L.save_write(file, changes)},
    'save.backup': lambda: {'backup': L.save_backup()},
    'save.backups': lambda: L.save_backups(),
    'save.restore': _ok(lambda name: L.save_restore(name)),
    'achievements': lambda file: L.achievement_list(file),
    'setup': lambda: L.setup_state(),
    'setup.check': lambda path: L.setup_check(path),
    'setup.later': _ok(lambda: L.setup_mark_asked()),
    'docs': _docs,
    'open': _open,
    'url': _url,
    'cache.clear': _cache_clear,
    'update.check': lambda: U.check(),
    'update.check_start': lambda: U.check_at_start(bool(L.settings().get('update_check', True))),
    'update.state': lambda: dict(U.state(), version=U.version(), game_files=L.settings().get('game_files', '')),
    'update.done': lambda: U.done_rebuild(),
}
# long jobs: they get a progress callback that sends progress events for their call
JOBS = {
    'mods.install': lambda progress, mod, file: L.gb_install(int(mod), int(file), progress=progress),
    'setup.build': lambda progress, path: L.setup_build(path, progress=progress),
    'update.install': lambda progress: U.install(progress=progress),
}


def handle(msg):
    cid = msg.get('id')
    method = msg.get('method', '')
    params = msg.get('params') or {}
    try:
        if method in JOBS:
            result = JOBS[method](lambda text, **more: send(dict(more, event='progress', id=cid, text=str(text))), **params)
        elif method in METHODS:
            result = METHODS[method](**params)
        else:
            raise ValueError('unknown method %s' % method)
        send({'id': cid, 'result': result})
    except Exception as e:      # noqa: BLE001  (the app shows the message)
        traceback.print_exc()
        send({'id': cid, 'error': str(e) or e.__class__.__name__})


def main():
    send({'event': 'ready'})
    for line in sys.stdin:
        line = line.strip()
        if not line:
            continue
        try:
            msg = json.loads(line)
        except ValueError:
            continue
        threading.Thread(target=handle, args=(msg,), daemon=True).start()
    # the app closed the pipe: it is gone. A game started from it keeps running (it is its own process).
    os._exit(0)


if __name__ == '__main__':
    main()
