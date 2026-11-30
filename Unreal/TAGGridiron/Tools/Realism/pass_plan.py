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
}
rows = {k: [] for k in pat}
for r in runs:
    log = os.path.join(r, 'run.log') if os.path.isdir(r) else r
    if not os.path.exists(log):
        continue
    with open(log, encoding='utf-8', errors='replace') as f:
        for line in f:
            if 'TAG plan' not in line:
                continue
            for k, p in pat.items():
                m = p.search(line)
                if m:
                    rows[k].append(m.groups())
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
