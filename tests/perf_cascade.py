"""The Cascade Kingdom benchmark: frame rate and where the frame time goes, the same way every time.

    python tests/perf_cascade.py <run name> --save <save folder> [--speed 2] [--seconds 300] [--env NAME=VALUE ...]
    python tests/perf_cascade.py <run name> --save <save folder> --stage SandWorldHomeStage --scenario 4 --seq tests/perf_kingdom.seq
    python tests/perf_cascade.py <run name> --check-only [--compare <other run name> ...]

Copies the save (any save of the game; it is only read) to build/perf/<run name>_save, warped to the start of
WaterfallWorldHomeStage as a world visited before (tools/dev/save_warp.py --visited), and plays
tests/perf_cascade.seq through scripts/run.py with the sound off (SMO_VOLUME=0), SMO_VK_GPUTIME=1 (the GPU's own time
per frame) and SMO_SPEED=<speed> (TEST ONLY: the refresh clock runs that many times faster, default 2: the game is not held
at 60 frames per second, so the frame rate measured is what the PC can do, up to 120). The copy is deleted afterwards.

Then it reads build/run/<run name>.log and prints, for every window of 300 frames after play began (the runtime's
nvn_perf / nvn_vk_perf / nvn_vk_gpu lines): frames per second (average and 1% low), frame time, GPU time, the render
thread's batch replay and its draw preparation, the render thread's CPU time, and how long the game's main thread waited
for the render thread ("wait-other": jobs it had to wait for). --compare adds other runs' averages below.

--stage, --scenario and --seq measure another kingdom: tests/perf_kingdom.seq stands at the start point and turns the camera
once around without running, which works everywhere.

Phases of the sequence (frames after play began, at any speed): 300-900 standing at the start point looking at the
waterfall (the heaviest view), 900-1740 the camera turning right, 1740-2400 running, 2400-3300 the camera turning left.
"""
import argparse
import os
import re
import shutil
import subprocess
import sys

REPO = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
sys.path.insert(0, os.path.join(REPO, 'tools'))
import target as T  # noqa: E402  (SMO_TARGET: build/ or build/<update version>/)
RUN = T.build('run')
PERF = T.build('perf')

WINDOW = re.compile(r'nvn_perf: frames (\d+)\.\.(\d+) frame time ms: avg ([\d.]+) .*?fps avg ([\d.]+), 1% low ([\d.]+)')


def windows(log):
    t = open(log, encoding='utf-8', errors='replace').read()
    m = re.search(r'StageSceneNrvPlay seen after \d+ polls \(frame (\d+)\)', t)
    if not m:
        raise SystemExit('%s: play never began (no "StageSceneNrvPlay seen" line)' % log)
    play = int(m.group(1))
    rows = []
    for m in WINDOW.finditer(t):
        a = int(m.group(1))
        if a < play + 60:
            continue
        rest = t[m.end():m.end() + 12000]
        g = re.search(r'GPU time ([\d.]+) ms', rest)
        r = re.search(r'batch replay ([\d.]+) \(of it: dispatch [\d.]+, draw preparation ([\d.]+)', rest)
        th = re.search(r'cpu ms/frame by thread \(all [\d.]+\): (.*)', rest)
        rt = re.search(r'render\(host\)\[\d+\] ([\d.]+)', th.group(1)) if th else None
        w = re.search(r'wait-other ([\d.]+)', rest)
        f = lambda x, i=1: float(x.group(i)) if x else float('nan')     # noqa: E731
        rows.append({'from_play': a - play, 'fps': float(m.group(4)), 'low': float(m.group(5)), 'ms': float(m.group(3)),
                     'gpu': f(g), 'replay': f(r), 'prep': f(r, 2), 'render': f(rt), 'wait': f(w)})
    return rows


def show(name, rows):
    print('%s:' % name)
    print('  frames after play   fps  1% low  frame ms  GPU ms  replay  draw prep  render CPU  main waited')
    for x in rows:
        print('  %17d  %5.1f  %6.1f  %8.2f  %6.2f  %6.2f  %9.2f  %10.2f  %11.2f' % (
            x['from_play'], x['fps'], x['low'], x['ms'], x['gpu'], x['replay'], x['prep'], x['render'], x['wait']))
    if rows:
        print('  average: %.1f fps, %.2f ms a frame; the heaviest window %.1f fps' % (
            sum(x['fps'] for x in rows) / len(rows), sum(x['ms'] for x in rows) / len(rows), min(x['fps'] for x in rows)))


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('name')
    ap.add_argument('--save', help='a save folder (the folder with File1.bin; only read)')
    ap.add_argument('--stage', default='WaterfallWorldHomeStage')
    ap.add_argument('--scenario', help="the kingdom's scenario (default: as in the save)")
    ap.add_argument('--seq', default=os.path.join(REPO, 'tests', 'perf_cascade.seq'))
    ap.add_argument('--speed', default='2')
    ap.add_argument('--seconds', type=int, default=300)
    ap.add_argument('--env', action='append', default=[], help='NAME=VALUE for the game, e.g. SMO_TEXFIN_SYNC=1')
    ap.add_argument('--check-only', action='store_true')
    ap.add_argument('--compare', action='append', default=[])
    a = ap.parse_args()
    log = os.path.join(RUN, a.name + '.log')
    if not a.check_only:
        if not a.save:
            raise SystemExit('--save <save folder> is needed to run')
        os.makedirs(PERF, exist_ok=True)
        ud = os.path.join(PERF, a.name + '_save')
        if os.path.exists(ud):
            shutil.rmtree(ud)
        w = subprocess.run([sys.executable, os.path.join(REPO, 'tools', 'dev', 'save_warp.py'), a.save, '--out', os.path.join(ud, 'save'),
                            '--stage', a.stage, '--visited'] + (['--scenario', a.scenario] if a.scenario else []), cwd=REPO, capture_output=True, text=True)
        if w.returncode:
            raise SystemExit('save_warp failed: ' + (w.stdout + w.stderr).strip()[-300:])
        cmd = [sys.executable, os.path.join(REPO, 'scripts', 'run.py'), a.name, '--exe', 'smo_native.exe', '--seconds', str(a.seconds),
               '--seq', os.path.abspath(a.seq), '--userdata', ud, '--target', T.TARGET,
               '--env', 'SMO_VOLUME=0', '--env', 'SMO_SEQ_EXIT=1', '--env', 'SMO_SPEED=' + a.speed, '--env', 'SMO_VK_GPUTIME=1']
        for e in a.env:
            cmd += ['--env', e]
        subprocess.run(cmd, cwd=REPO, env=dict(os.environ, SMO_VOLUME='0'), stdout=subprocess.DEVNULL)
        shutil.rmtree(ud, ignore_errors=True)
    show(a.name, windows(log))
    for other in a.compare:
        rows = windows(os.path.join(RUN, other + '.log'))
        if rows:
            print('%s: average %.1f fps, %.2f ms a frame; the heaviest window %.1f fps' % (
                other, sum(x['fps'] for x in rows) / len(rows), sum(x['ms'] for x in rows) / len(rows), min(x['fps'] for x in rows)))


if __name__ == '__main__':
    main()
