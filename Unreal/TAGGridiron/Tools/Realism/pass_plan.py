"""Pass plan log lines (Game/PassPlan.cpp "TAG plan ...") over runs: warp, drawn-vs-sim ball gap, contacts, hand-backs, re-solves.
    python pass_plan.py "%LOCALAPPDATA%/TAGAnim/s4A_*"
"""
import glob, os, re, sys
import numpy as np

runs = []
for a in sys.argv[1:]:
    runs += sorted(glob.glob(os.path.expandvars(a)))
pat = {
    'pick': re.compile(r'TAG plan pick (\w[\w ]*?) #(-?\d+): (\S+), cost ([\d.]+) of (\d+), run-in ([\d.]+) s \(([\d.]+) s out\), warp pred (\d+) cm (\d+) deg, hands (\d+) cm off the ball\'s point .* body at the contact (\d+) cm off his sim man, exit (\d+) cm/s off(.*)'),
    'start': re.compile(r'TAG plan start #(-?\d+) ([\w ]+): (\S+) from ([\d.]+) \(contact ([\d.]+), ([\-\d.]+) s to it\), warp (\d+) cm (\d+) deg(.*)'),
    'contact': re.compile(r'TAG plan contact #(-?\d+): (.*)'),
    'flight': re.compile(r'TAG plan flight: drawn vs sim ball in the air, largest (\d+) cm(?: after the release blend, (\d+) cm with it)? \((.*)\)'),
    'handback': re.compile(r'TAG plan handback #(-?\d+): gap (\d+) cm, ([\-\d.]+) s past the contact \((.*?)\), (\d+) re-solves (\d+) cm'),
    'shift': re.compile(r'TAG plan shift #(-?\d+): (\d+) cm, ([\-\d.]+) s to his contact(.*)'),
    'none': re.compile(r'TAG plan none #(-?\d+): (.*)'),
    'release': re.compile(r'TAG plan release #(-?\d+): (.*)'),
    'taken': re.compile(r'TAG plan taken #(-?\d+): (.*)'),
    'out': re.compile(r'TAG plan out of his hands #(-?\d+): (.*)'),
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
kinds = {}
for g in rows['pick']:
    kinds[g[0]] = kinds.get(g[0], 0) + 1
print('picks', kinds, ' user picks', sum(1 for g in rows['pick'] if 'user' in g[-1]), ' tipped', sum(1 for g in rows['pick'] if 'tipped' in g[-1]))
q([g[7] for g in rows['pick']], 'predicted warp at the pick')
q([g[9] for g in rows['pick']], "hands' point off the sim ball's forecast point")
q([g[10] for g in rows['pick']], 'body at the contact off the sim man (plan)')
q([g[11] for g in rows['pick']], 'exit velocity off the wanted (plan)', 'cm/s')
starts = rows['start']
print('starts by kind', {k: sum(1 for g in starts if g[1].strip() == k) for k in set(g[1].strip() for g in starts)})
q([g[6] for g in starts], 'warp shown at the start (all)')
q([g[6] for g in starts if g[1].strip() in ('catch', 'drop', 'int')], 'warp shown at the start (ball men)')
q([g[7] for g in starts], 'yaw warp at the start', 'deg')
w = np.array([float(g[6]) for g in starts]) if starts else np.array([])
if len(w):
    print('  warp distribution (cm):', ', '.join(f'<= {b}: {np.mean(w <= b) * 100:.0f}%' for b in (10, 20, 30, 45)))
print('  capped at the start:', sum(1 for g in starts if 'over the cap' in g[8]))
q([g[0] for g in rows['flight']], 'drawn vs sim ball in the air after the release blend, largest per pass')
q([g[1] for g in rows['flight'] if g[1]], 'drawn vs sim ball in the air incl. the release blend, largest per pass')
fl = np.array([float(g[0]) for g in rows['flight']]) if rows['flight'] else np.array([])
if len(fl):
    print('  per-pass max gap distribution:', ', '.join(f'<= {b}: {np.mean(fl <= b) * 100:.0f}%' for b in (20, 40, 60, 80, 100)))
q([g[0] for g in rows['rel']], 'release offset (hand vs sim launch)')
ct = rows['contact']
planned = [g for g in ct if 'the planned contact' in g[1]]
early = [g for g in ct if "the sim's catch" in g[1]]
print(f'contacts: at the planned moment {len(planned)}, the sim\'s catch first {len(early)}')
q([re.search(r'drawn ball (\d+) cm from his hands', g[1]).group(1) for g in planned], 'planned contact: drawn ball to his hands')
q([re.search(r'(\d+) cm from the sim', g[1]).group(1) for g in planned], "planned contact: drawn ball to the sim's ball")
q([re.search(r'before the planned one, the drawn ball (\d+) cm', g[1]).group(1) for g in early], "sim's catch first: the jump into the hands")
q([re.search(r'catch ([\-\d.]+) s before', g[1]).group(1) for g in early], "sim's catch first: s before the planned", 's')
hb = rows['handback']
q([g[1] for g in hb], 'hand-back gap')
print('  hand-back why', {k: sum(1 for g in hb if g[3] == k) for k in set(g[3] for g in hb)})
q([g[2] for g in hb], 'hand-back s past the contact', 's')
q([g[1] for g in rows['shift']], 're-solve shift')
print('  re-solves', len(rows['shift']), ' of them user', sum(1 for g in rows['shift'] if 'user' in g[3]))
print('none', len(rows['none']), {k: sum(1 for g in rows['none'] if k in g[1]) for k in ('no run-in', 'none puts', 'loaded')})
print('repicked at the start', len(rows['repick']))
print('released', len(rows['release']), ' taken', len(rows['taken']), ' out of hands', len(rows['out']))
for g in rows['release'][:6]:
    print('   release', g)
