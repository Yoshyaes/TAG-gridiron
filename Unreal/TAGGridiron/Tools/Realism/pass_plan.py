"""Pass plan log lines (Game/PassPlan.cpp "TAG plan ...") over runs: warp, drawn-vs-sim ball gap, contacts, hand-backs, re-solves.
    python pass_plan.py "%LOCALAPPDATA%/TAGAnim/s4A_*"
"""
import glob, os, re, sys
import numpy as np

runs = []
for a in sys.argv[1:]:
    runs += sorted(glob.glob(os.path.expandvars(a)))
pat = {
    'pick': re.compile(r'TAG plan pick (\w[\w ]*?) #(-?\d+): (\S+), cost ([\d.]+) of (\d+), (\w+), run-in ([\d.]+) s \(([\-\d.]+) s out\), warp pred (\d+) cm (\d+) deg, its hands (\d+) cm off the sim\'s hand point \((-?\d+) up, the ball (-?\d+); side (-?\d+) for (-?\d+)\), its root at the contact (\d+) cm off his sim spot, exit (\d+) cm/s off(?:, ball to torso (\d+) cm)?(.*)'),
    'start': re.compile(r'TAG plan start #(-?\d+) ([\w ]+): (\S+) from ([\d.]+) \(contact ([\d.]+), ([\-\d.]+) s to it\), warp (\d+) cm (\d+) deg(.*)'),
    'contact': re.compile(r'TAG plan contact #(-?\d+): caught ([\-\d.]+) s off the planned contact, his hands (\d+) cm from the ball'),
    'flight': re.compile(r'TAG plan flight: drawn vs sim ball in the air, largest (\d+) cm after the release blend, (\d+) cm with it'),
    'handback': re.compile(r'TAG plan handback #(-?\d+): gap (\d+) cm, ([\-\d.]+) s past the contact \((.*?)\)'),
    'shift': re.compile(r'TAG plan shift #(-?\d+): (\d+) cm, ([\-\d.]+) s to his contact(.*)'),
    'none': re.compile(r'TAG plan none #(-?\d+): (.*)'),
    'release': re.compile(r'TAG plan release #(-?\d+): (.*)'),
    'taken': re.compile(r'TAG plan taken #(-?\d+): (.*)'),
    'dropped': re.compile(r'TAG plan dropped #(-?\d+): (.*)'),
    'repick': re.compile(r'TAG plan repick #(-?\d+): (\d+) cm'),
    'rel': re.compile(r'TAG plan release: the ball (\d+) cm off'),
    # the start warp's parts as the plan saw them (the sim's reach against the capture's, the man's run against the
    # capture's root over the run-in, the drawn body off the sim's man), the least any capture tried had and what kept
    # that one from being taken
    'why': re.compile(r'TAG plan why #(-?\d+): warp (\d+): reach (\d+), path (\d+), body (\d+); least (\d+) (\S+), kept off by ([\w\' ]+) \(\+([\d.]+)\)'),
    # what the play asked of a capture (its kind and class, his speed and gait, where the ball comes from and its height, the
    # way in over the last 0.4 s in his facing) - the bins below and Tools/Anim/catch_gap.py
    'want': re.compile(r'TAG plan want #(-?\d+): kind (\d) (\w+), ([\-\d.]+) s out, speed (\d+) cm/s gait (\d), ball from (\d+) deg at (-?\d+) cm, way in (-?\d+) fwd (-?\d+) left over 0.4 s, sim reach (-?\d+) fwd (-?\d+) left, side (-?\d+)'),
}
rows = {k: [] for k in pat}
started = []  # (start row, the 'why' of the plan that started, its 'want')
start_run = []  # the run each of those is from
for r in runs:
    log = os.path.join(r, 'run.log') if os.path.isdir(r) else r
    if not os.path.exists(log):
        continue
    why, want = {}, {}
    with open(log, encoding='utf-8', errors='replace') as f:
        for line in f:
            if 'TAG plan' not in line:
                continue
            for k, p in pat.items():
                m = p.search(line)
                if m:
                    rows[k].append(m.groups())
                    if k == 'why':
                        why[m.group(1)] = m.groups()
                    elif k == 'want':
                        want[m.group(1)] = m.groups()
                    elif k == 'start':
                        started.append((m.groups(), why.get(m.group(1)), want.get(m.group(1))))
                        start_run.append(r)
                    break


def q(v, name, unit='cm'):
    v = np.array(v, dtype=float)
    if not len(v):
        print(f'  {name}: none')
        return
    print(f'  {name}: n {len(v)}, median {np.median(v):.0f}, p90 {np.percentile(v, 90):.0f}, max {v.max():.0f} {unit}')


print(f'runs {len(runs)}')
P = rows['pick']
kinds = {}
for g in P:
    kinds[g[0]] = kinds.get(g[0], 0) + 1
print('picks', kinds, ' user picks', sum(1 for g in P if 'user' in g[-1]), ' tipped', sum(1 for g in P if 'tipped' in g[-1]))
cls = {}
for g in P:
    cls[g[5]] = cls.get(g[5], 0) + 1
print('  by class', cls)
q([g[8] for g in P], 'predicted warp at the pick')
q([g[10] for g in P], "its hands off the sim's hand point")
q([g[15] for g in P], "its root at the contact off the sim's man")
q([g[16] for g in P], 'exit velocity off the wanted', 'cm/s')
q([g[17] for g in P if g[17] and float(g[17]) < 999], 'ball to torso before the hands (picked)')
print('  picks with the ball within 25 cm of the torso before the hands:', sum(1 for g in P if g[17] and float(g[17]) < 25))
starts = rows['start']
print('starts by kind', {k: sum(1 for g in starts if g[1].strip() == k) for k in set(g[1].strip() for g in starts)})
q([g[6] for g in starts], 'warp shown at the start (all)')
q([g[7] for g in starts], 'yaw warp at the start', 'deg')
w = np.array([float(g[6]) for g in starts]) if starts else np.array([])
if len(w):
    print('  warp distribution (cm):', ', '.join(f'<= {b}: {np.mean(w <= b) * 100:.0f}%' for b in (10, 20, 30, 45)))
print('  capped at the start:', sum(1 for g in starts if 'over the cap' in g[8]))
# the captures shown, by kind: how many distinct, the most-shown ones' share of the kind's starts and the most of them in
# one game (no one capture should be the catch the user sees again and again: the plan's variety cost, kVarPer)
print('  captures shown by kind (distinct; top shares, most in one game):')
for kind in sorted(set(g[1].strip() for g in starts)):
    tot, per = {}, {}
    for (g, _, _), run in zip(started, start_run):
        if g[1].strip() != kind:
            continue
        n = g[2].replace('A_TAG_Pack_', '')
        tot[n] = tot.get(n, 0) + 1
        per[(run, n)] = per.get((run, n), 0) + 1
    all_n = sum(tot.values())
    top = sorted(tot.items(), key=lambda kv: -kv[1])[:3]
    print(f'    {kind:12s} n {all_n:4d}  distinct {len(tot):3d}  ' + ';  '.join(
        f'{v / all_n * 100:4.1f}% {n} (game max {max(c for (r, m), c in per.items() if m == n)})' for n, v in top))
# the start offset: the body off where its capture expects it at the start of the run-in (the warp eased out over the
# run-in, plus what went over the cap - the capture moved onto the body, its hands off the ball by as much)
print('  start offset (body off the capture\'s start, before the cap), by kind:')
for kind in sorted(set(g[1].strip() for g in starts)):
    v = np.array([float(g[6]) + (float(re.search(r'(\d+) cm over the cap', g[8]).group(1)) if 'over the cap' in g[8] else 0.0)
                  for g in starts if g[1].strip() == kind])
    print(f'    {kind:12s} n {len(v):4d}  p50 {np.median(v):3.0f}  p90 {np.percentile(v, 90):3.0f}  max {v.max():3.0f} cm;  '
          + '  '.join(f'<= {b}: {np.mean(v <= b) * 100:3.0f}%' for b in (5, 10, 20, 40)))

def start_cm(g):
    return float(g[6]) + (float(re.search(r'(\d+) cm over the cap', g[8]).group(1)) if 'over the cap' in g[8] else 0.0)


# why a catch started off its capture (over 20 cm): the plan's prediction (the body not where it read it); else a capture
# tried would have started within 20 cm but its cost had more of something (the choice, and what); else none would have
# (no capture in the loaded set fits from there: the largest part of the warp)
def cause_of(g, w):
    s = start_cm(g)
    if s <= 20:
        return 'within 20 cm'
    if abs(s - float(w[1])) > 15:
        return 'prediction'
    if float(w[5]) <= 20:
        return 'choice: ' + w[7].strip()
    parts = {'reach': float(w[2]), 'path': float(w[3]), 'body': float(w[4])}
    return 'none fits: ' + max(parts, key=parts.get)


for kind in ('catch', 'drop'):
    cause = {}
    for g, w, _ in started:
        if g[1].strip() != kind or w is None:
            continue
        k = cause_of(g, w)
        cause[k] = cause.get(k, 0) + 1
    if cause:
        print(f'  {kind} starts by cause:', ', '.join(f'{k} {v}' for k, v in sorted(cause.items(), key=lambda kv: -kv[1])))
# the starts binned by what the play asked (the plan's want line): the ball's height at the hands, his gait, where the ball
# comes from - how many, how far the body started off its capture, and how many a capture with its hands at another height
# kept from starting on the body (the library's gap: Tools/Anim/catch_gap.py)
HB = [(45, 'ankles'), (85, 'knees'), (115, 'waist'), (150, 'chest'), (195, 'helmet'), (1e9, 'above')]
GAITS = ['run', 'strafe', 'stand', 'back']
bins = {}
for g, w, wa in started:
    kind = g[1].strip()
    if kind not in ('catch', 'drop') or wa is None:
        continue
    z, gait, ang = float(wa[7]), int(wa[5]), float(wa[6])
    hb = next(n for b, n in HB if z < b)
    ab = 'front' if ang < 60 else 'side' if ang < 120 else 'behind'
    key = (kind, hb, GAITS[gait], ab)
    s = start_cm(g)
    c = cause_of(g, w) if w is not None else ''
    bins.setdefault(key, []).append((s, c == "choice: hands' height", s > 20))
if bins:
    print('  starts by what the play asked (kind, ball height, gait, ball from): n, start offset p50 / p90 cm, over 20 cm, hands\' height cause')
    for key in sorted(bins, key=lambda k: (k[0], [n for _, n in HB].index(k[1]), GAITS.index(k[2]), k[3])):
        v = bins[key]
        a = np.array([x[0] for x in v])
        print(f'    {key[0]:5s} {key[1]:6s} {key[2]:6s} {key[3]:6s} n {len(v):4d}  p50 {np.median(a):3.0f}  p90 {np.percentile(a, 90):3.0f}  '
              f'>20 {sum(x[2] for x in v):3d}  height {sum(x[1] for x in v):3d}')
rt = [re.search(r'clip rate ([\d.]+) \(from ([\d.]+)\), turned (-?\d+) deg', g[-1]) for g in P]
rt = [m for m in rt if m]
if rt:
    q([abs(float(m.group(1)) - 1) * 100 for m in rt], 'run-in clip rate off its own (picked)', '%')
    q([abs(float(m.group(3))) for m in rt], 'capture turned about the hand point (picked)', 'deg')
q([g[0] for g in rows['flight']], 'drawn vs sim ball in the air after the release blend, largest per pass')
q([g[1] for g in rows['flight']], 'drawn vs sim ball in the air incl. the release blend, largest per pass')
fl = np.array([float(g[0]) for g in rows['flight']]) if rows['flight'] else np.array([])
if len(fl):
    print('  per-pass max gap distribution:', ', '.join(f'<= {b}: {np.mean(fl <= b) * 100:.0f}%' for b in (1, 5, 20, 40)))
q([g[0] for g in rows['rel']], 'release offset (hand vs sim launch)')
ct = rows['contact']
q([abs(float(g[1])) * 1000 for g in ct], 'catch off the planned contact', 'ms')
q([g[2] for g in ct], 'his hands to the ball as last drawn, on the catch')
hb = rows['handback']
q([g[1] for g in hb], 'hand-back gap')
print('  hand-back why', {k: sum(1 for g in hb if g[3] == k) for k in set(g[3] for g in hb)})
q([g[2] for g in hb], 'hand-back s past the contact', 's')
q([g[1] for g in rows['shift']], 're-commit shift')
print('  shifts', len(rows['shift']), ' of them user', sum(1 for g in rows['shift'] if 'user' in g[3]))
print('none', len(rows['none']), {k: sum(1 for g in rows['none'] if k in g[1]) for k in ('no run-in', 'loaded')})
print('repicked at the start', len(rows['repick']), ' dropped (down at start)', len(rows['dropped']))
print('released', len(rows['release']), ' taken', len(rows['taken']))
whys = {}
for g in rows['release']:
    k = g[1].split(',')[0]
    whys[k] = whys.get(k, 0) + 1
print('  release why', whys)
