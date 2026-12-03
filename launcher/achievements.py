"""Achievements (PC port): per save file, read from the save the game writes, shown as pop-ups in the game.

Two kinds:
  * the game's own list (AchievementSaveData in the save: 61 entries the game marks IsGet itself),
  * milestones of the save's counters (moons, unlocked kingdoms, jumps, coins collected in all).
State per save: <userdata>/achievements/<save>.json {"unlocked": {id: unix time}, "progress": {id: value}}. The first
time a save is seen, what it already has is recorded without pop-ups. New unlocks are appended to
<userdata>/achievements/popups.txt ("title<TAB>description" lines); the runtime shows them (debug_menu.c, unless
graphics.ini achievement_popups = off) and removes the file.

    Watcher(userdata).start()   a thread that looks at the saves every two seconds (scripts/run.py play starts it)
    summary(userdata, save)     every achievement of one save with its state (the launcher's list)

Co-op (docs/MULTIPLAYER.md): while a client plays on the host's save (<userdata>/coop_backup/ACTIVE exists, written by
the runtime's coop_save.c), every save file counts as the save "COOP" and gives no pop-ups of its own: the host's
pop-ups reach everyone over the network.
"""
import json
import os
import threading
import time

import smo_save

HERE = os.path.dirname(os.path.abspath(__file__))

# ---------------------------------------------------------------- the list
GAME = [  # (name in the save, title EN, title DE)
    ('Scenario_Ending', 'Journey complete', 'Reise abgeschlossen'),
    ('Scenario_WorldAll', 'World traveler', 'Weltenbummler'),
    ('Shine_Gather_1', 'Moon collector I', 'Mondsammler I'), ('Shine_Gather_2', 'Moon collector II', 'Mondsammler II'),
    ('Shine_Gather_3', 'Moon collector III', 'Mondsammler III'),
    ('Shine_CollectCoinShop', 'Moon shopper', 'Mond-Einkäufer'),
    ('Shine_Shine2D_1', 'Flat out I', 'Ganz flach I'), ('Shine_Shine2D_2', 'Flat out II', 'Ganz flach II'),
    ('Shine_TreasureBox_1', 'Treasure hunter I', 'Schatzsucher I'), ('Shine_TreasureBox_2', 'Treasure hunter II', 'Schatzsucher II'),
    ('Shine_MusicNote_1', 'Note catcher I', 'Notenfänger I'), ('Shine_MusicNote_2', 'Note catcher II', 'Notenfänger II'),
    ('Shine_TimerAthretic_1', 'Against the clock I', 'Gegen die Uhr I'), ('Shine_TimerAthretic_2', 'Against the clock II', 'Gegen die Uhr II'),
    ('Shine_CaptainKinopio_1', 'Expedition helper I', 'Expeditionshelfer I'), ('Shine_CaptainKinopio_2', 'Expedition helper II', 'Expeditionshelfer II'),
    ('Shine_TravelingPeach_1', 'Travel companion I', 'Reisebegleitung I'), ('Shine_TravelingPeach_2', 'Travel companion II', 'Reisebegleitung II'),
    ('Shine_CollectAnimalAll', 'Herd them all', 'Alle eingesammelt'),
    ('Shine_KuriboGirl', 'Tower romance', 'Turm-Romanze'),
    ('Shine_Jugem', 'Fishing pro', 'Angelprofi'),
    ('Shine_Seed_1', 'Gardener I', 'Gärtner I'), ('Shine_Seed_2', 'Gardener II', 'Gärtner II'),
    ('Shine_Rabbit_1', 'Rabbit chaser I', 'Hasenjäger I'), ('Shine_Rabbit_2', 'Rabbit chaser II', 'Hasenjäger II'),
    ('Shine_DigPoint_1', 'Digger I', 'Buddler I'), ('Shine_DigPoint_2', 'Digger II', 'Buddler II'),
    ('Shine_CapHanger_1', 'Hook hanger I', 'Haken-Hänger I'), ('Shine_CapHanger_2', 'Hook hanger II', 'Haken-Hänger II'),
    ('Shine_Bird', 'Bird watcher', 'Vogelbeobachter'),
    ('Shine_CostumeRoom_1', 'Dress-up room I', 'Umkleideraum I'), ('Shine_CostumeRoom_2', 'Dress-up room II', 'Umkleideraum II'),
    ('Shine_CostumeRoom_3', 'Dress-up room III', 'Umkleideraum III'),
    ('Shine_HideAndSeekCapMan', 'Hide and seek', 'Versteckspiel'),
    ('Shine_CollectBgm', 'Music lover', 'Musikliebhaber'),
    ('Shine_HintPhoto_1', 'Photo hunter I', 'Fotojäger I'), ('Shine_HintPhoto_2', 'Photo hunter II', 'Fotojäger II'),
    ('Shine_CapThrottle', 'Throwing ace', 'Wurf-Ass'),
    ('MiniGame_RaceMan_1', 'Racer I', 'Rennläufer I'), ('MiniGame_RaceMan_2', 'Racer II', 'Rennläufer II'),
    ('MiniGame_FigureWalker', 'Figure walker', 'Figurenläufer'),
    ('MiniGame_SphinxQuiz', 'Riddle solver', 'Rätsellöser'),
    ('Souvenir_Count_1', 'Souvenir collector I', 'Souvenirsammler I'), ('Souvenir_Count_2', 'Souvenir collector II', 'Souvenirsammler II'),
    ('Souvenir_Count_3', 'Souvenir collector III', 'Souvenirsammler III'),
    ('Capture_Count_1', 'Shape shifter I', 'Gestaltwandler I'), ('Capture_Count_2', 'Shape shifter II', 'Gestaltwandler II'),
    ('Capture_Count_3', 'Shape shifter III', 'Gestaltwandler III'),
    ('Costume_Cap_1', 'Hat fan I', 'Hutfan I'), ('Costume_Cap_2', 'Hat fan II', 'Hutfan II'),
    ('Costume_Clothes_1', 'Fashion fan I', 'Modefan I'), ('Costume_Clothes_2', 'Fashion fan II', 'Modefan II'),
    ('Other_MoonStoneAll', 'Rock breaker', 'Felsbrecher'),
    ('Other_WorldWarpHoleAll', 'Warp explorer', 'Warp-Entdecker'),
    ('Other_CheckPoint_1', 'Flag collector I', 'Flaggensammler I'), ('Other_CheckPoint_2', 'Flag collector II', 'Flaggensammler II'),
    ('Other_Coin_1', 'Coin hoarder I', 'Münzhorter I'), ('Other_Coin_2', 'Coin hoarder II', 'Münzhorter II'),
    ('Other_Coin_3', 'Coin hoarder III', 'Münzhorter III'),
    ('Other_Jump', 'Spring in your step', 'Sprungfeder'),
    ('Other_CapThrow', 'Strong arm', 'Starker Wurfarm'),
]
STATS = [  # (id, counter, target, title EN, title DE, description EN, description DE)
    ('moons_1', 'moons', 1, 'First moon', 'Erster Mond', 'Find a moon', 'Finde einen Mond'),
    ('moons_10', 'moons', 10, 'Ten moons', 'Zehn Monde', 'Find 10 moons', 'Finde 10 Monde'),
    ('moons_50', 'moons', 50, 'Half a hundred', 'Ein halbes Hundert', 'Find 50 moons', 'Finde 50 Monde'),
    ('moons_100', 'moons', 100, 'A hundred moons', 'Hundert Monde', 'Find 100 moons', 'Finde 100 Monde'),
    ('moons_250', 'moons', 250, 'Moon hoard', 'Mondschatz', 'Find 250 moons', 'Finde 250 Monde'),
    ('moons_500', 'moons', 500, 'Moon master', 'Mondmeister', 'Find 500 moons', 'Finde 500 Monde'),
    ('moons_880', 'moons', 880, 'Every moon', 'Alle Monde', 'Find 880 moons', 'Finde 880 Monde'),
    ('worlds_3', 'worlds', 3, 'On the way', 'Unterwegs', 'Unlock 3 kingdoms', 'Schalte 3 Königreiche frei'),
    ('worlds_8', 'worlds', 8, 'Far from home', 'Weit weg', 'Unlock 8 kingdoms', 'Schalte 8 Königreiche frei'),
    ('worlds_13', 'worlds', 13, 'Around the world', 'Einmal um die Welt', 'Unlock 13 kingdoms', 'Schalte 13 Königreiche frei'),
    ('jumps_100', 'jumps', 100, 'Hop to it', 'Los, hüpf', 'Jump 100 times', 'Springe 100-mal'),
    ('jumps_5000', 'jumps', 5000, 'Kangaroo', 'Känguru', 'Jump 5,000 times', 'Springe 5.000-mal'),
    ('coins_1000', 'total_coins', 1000, 'Pocket money', 'Taschengeld', 'Collect 1,000 coins in all', 'Sammle insgesamt 1.000 Münzen'),
    ('coins_10000', 'total_coins', 10000, 'Rich', 'Reich', 'Collect 10,000 coins in all', 'Sammle insgesamt 10.000 Münzen'),
]
GAME_DESC = ('From the game\'s own list', 'Aus der eigenen Liste des Spiels')


def counters(g):
    t = g.tree(max_items=4000)
    top = {c['name']: c for c in t.get('children', [])}

    def num(name):
        v = (top.get(name) or {}).get('value')
        return int(v) if isinstance(v, (int, float)) else 0
    moons = sum(1 for n in (top.get('ShineData') or {}).get('children', [])
                if any(k['name'] == 'IsGet' and k.get('value') for k in n.get('children', [])))
    prog = {c['name']: c.get('value') for c in (top.get('GameProgressData') or {}).get('children', [])}
    game = {}
    for n in (top.get('AchievementSaveData') or {}).get('children', []):
        kv = {k['name']: k.get('value') for k in n.get('children', [])}
        if kv.get('Name'):
            game[kv['Name']] = bool(kv.get('IsGet'))
    return {'moons': moons, 'worlds': int(prog.get('UnlockWorldNum') or 0), 'jumps': num('PlayerJumpCount'),
            'total_coins': num('TotalCoinNum')}, game


def evaluate(save_bytes):
    """[(id, unlocked, progress, target)] for one save."""
    c, game = counters(smo_save.GameFile(save_bytes))
    out = [('game_' + n, bool(game.get(n)), 1 if game.get(n) else 0, 1) for n, _, _ in GAME]
    out += [(i, c[k] >= at, min(c[k], at), at) for i, k, at, *_ in STATS]
    return out


def texts(aid, lang):
    de = lang.startswith('de')
    if aid.startswith('game_'):
        n = aid[5:]
        row = next((r for r in GAME if r[0] == n), (n, n, n))
        return (row[2] if de else row[1]), GAME_DESC[1 if de else 0]
    row = next(r for r in STATS if r[0] == aid)
    return (row[4] if de else row[3]), (row[6] if de else row[5])


def ui_language():
    try:
        return json.load(open(os.path.join(HERE, 'data', 'settings.json'), encoding='utf-8')).get('ui_language', 'en')
    except (OSError, ValueError):
        return 'en'


# ---------------------------------------------------------------- state per save
def state_path(userdata, save):
    return os.path.join(userdata, 'achievements', os.path.splitext(save)[0] + '.json')


def load_state(userdata, save):
    try:
        return json.load(open(state_path(userdata, save), encoding='utf-8'))
    except (OSError, ValueError):
        return None


def save_state(userdata, save, st):
    p = state_path(userdata, save)
    os.makedirs(os.path.dirname(p), exist_ok=True)
    with open(p + '.tmp', 'w', encoding='utf-8') as f:
        json.dump(st, f, indent=1)
    os.replace(p + '.tmp', p)


def update(userdata, save, data, lang='en', popups=True):
    """Evaluates one save; new unlocks go into its state and, unless the save is new to us, into the pop-up queue.
    Returns the titles of the new unlocks."""
    res = evaluate(data)
    st = load_state(userdata, save)
    first = st is None
    st = st or {'unlocked': {}, 'progress': {}}
    new = []
    now = int(time.time())
    for aid, ok, prog, at in res:
        st['progress'][aid] = prog
        if ok and aid not in st['unlocked']:
            st['unlocked'][aid] = now
            new.append(aid)
    save_state(userdata, save, st)
    if first or not new or not popups:
        return []
    q = os.path.join(userdata, 'achievements', 'popups.txt')
    with open(q, 'a', encoding='utf-8') as f:
        for aid in new:
            t, d = texts(aid, lang)
            f.write('%s\t%s\n' % (t, d))
    return [texts(a, lang)[0] for a in new]


def summary(userdata, save, lang='en'):
    st = load_state(userdata, save) or {'unlocked': {}, 'progress': {}}
    out = []
    for aid, *_ in [('game_' + g[0],) for g in GAME] + [(s[0],) for s in STATS]:
        t, d = texts(aid, lang)
        target = next((s[2] for s in STATS if s[0] == aid), 1)
        out.append({'id': aid, 'title': t, 'description': d, 'unlocked': st['unlocked'].get(aid),
                    'progress': st['progress'].get(aid, 0), 'target': target})
    return out


class Watcher(threading.Thread):
    """Looks at <userdata>/save/File*.bin every two seconds and updates the achievements of a save that changed."""
    def __init__(self, userdata):
        super().__init__(daemon=True)
        self.userdata = userdata
        self.seen = {}
        self.stop = threading.Event()

    def check(self):
        d = os.path.join(self.userdata, 'save')
        if not os.path.isdir(d):
            return
        coop = os.path.exists(os.path.join(self.userdata, 'coop_backup', 'ACTIVE'))
        names = [n for n in sorted(os.listdir(d)) if n.startswith('File') and n.endswith('.bin')]
        if coop and names:     # the host's file being played is the one written last
            names = [max(names, key=lambda n: os.path.getmtime(os.path.join(d, n)))]
        for n in names:
            p = os.path.join(d, n)
            try:
                st = os.stat(p)
                key = (st.st_size, st.st_mtime_ns, coop)
                if self.seen.get(n) == key:
                    continue
                data = open(p, 'rb').read()
                new = update(self.userdata, 'COOP.bin' if coop else n, data, ui_language(), popups=not coop)
                self.seen[n] = key
                for t in new:
                    print('achievement unlocked (%s): %s' % (n, t), flush=True)
            except Exception as e:          # noqa: BLE001  (a save written right now: read again next time)
                print('achievements: %s not read yet (%s)' % (n, e), flush=True)

    def run(self):
        while not self.stop.wait(2.0):
            self.check()
