"""Tackle plan log lines (Game/TacklePlan.cpp "TAG tkplan ...") over runs: what was committed, how it was shown.
    python tackle_plan.py "%LOCALAPPDATA%/TAGAnim/tk5_*"

  commits      meetings committed (first commit), re-commits, by fate / kind
  parts        men started on a capture, by role; stand-ins (the committed capture not loaded), none (nothing shown)
  contact      the run-in's offset from the sim's path at the contact switch (cm, deg): what the switch eases out
  gap          the shown pelvis against the sim's pelvis on the path, per man (mean, max cm; from "let go" lines)
  let go       why each man was let go (on his feet / up / the sim let him go / not on its path / called off / taken)
  retimes      run-ins retimed onto a re-committed contact step (and those out of range: the clip jumped)
  get-ups      GetUps captures played (their rate against the sim's rise), late ones
  K            parts whose asset and table disagree on the root's heading (thighs against path, > 12 deg)
"""
import collections
import glob
import os
import re
import sys

import numpy as np

runs = []
for a in sys.argv[1:]:
    runs += sorted(glob.glob(os.path.expandvars(a)))
P = {
    'commit': re.compile(r'TAG tkplan commit k(\d+): #(-?\d+) on #(-?\d+)(?: \+ #\d+)?, fate (\S+), (\w+) (\S*) \(sub (-?\d+)\), contact ([\-\d.]+) s out \(commit (\d+), rev (\d+)'),
    'start': re.compile(r'TAG tkplan start #(-?\d+) ([\w ]+?) k(\d+): (\S+) from ([\d.]+) \(his key frame ([\d.]+), ([\-\d.]+) s to it\), body (\d+) cm (-?\d+) deg off the plan'),
    'contact': re.compile(r'TAG tkplan contact #(-?\d+) ([\w ]+?) k(\d+): on the sim\'s path, the run-in (\d+) cm (-?\d+) deg off it \(fix (\d+) cm\)'),
    'letgo': re.compile(r'TAG tkplan let go #(-?\d+) ([\w ]+?) k(\d+): (.*?), ([\-\d.]+) s from the contact(?:, shown pelvis off the sim\'s mean ([\d.]+) max ([\d.]+) cm over (\d+) frames)?'),
    'standin': re.compile(r'TAG tkplan stand-in #(-?\d+) ([\w ]+?): (\w+) (\S+) not loaded'),
    'none': re.compile(r'TAG tkplan none #(-?\d+)'),
    'retime': re.compile(r'TAG tkplan retime #(-?\d+) .*?the run-in at ([\d.]+)x( - out of range)?'),
    'getup': re.compile(r'TAG tkplan get-up #(-?\d+): (\S+) \((face \w+), rise ([\d.]+) s at ([\d.]+)x against the sim\'s ([\d.]+) s\)(.*)'),
    'getupnone': re.compile(r'TAG tkplan get-up #(-?\d+): none loaded'),
    'K': re.compile(r'TAG tkplan K #(-?\d+) (\w+) (\S+): thighs (-?\d+), path (-?\d+) deg'),
    'taken': re.compile(r'TAG tkplan taken #(-?\d+)'),
    'switch': re.compile(r'TAG tkplan switch #(-?\d+) .*?\((\w[\w-]*)\): (\d+) cm off'),
    'captures': re.compile(r'TAG tkplan captures loaded: (.*)'),
}
rows = {k: [] for k in P}
for r in runs:
    log = os.path.join(r, 'run.log') if os.path.isdir(r) else r
    if not os.path.exists(log):
        continue
    with open(log, encoding='utf-8', errors='replace') as f:
        for line in f:
            if 'TAG tkplan' not in line:
                continue
            for k, p in P.items():
                m = p.search(line)
                if m:
                    rows[k].append((os.path.basename(r),) + m.groups())
                    break


def pct(v, q):
    return float(np.percentile(v, q)) if len(v) else 0.0


print('%d runs' % len(runs))
cm = rows['commit']
first = [c for c in cm if c[9] == '1']
print('commits: %d meetings, %d commits (%d re-commits, %d with a revision)' % (len(first), len(cm), len(cm) - len(first), sum(1 for c in cm if c[10] != '0')))
print('  fates: %s' % dict(collections.Counter(c[4] for c in first)))
print('  kinds: %s' % dict(collections.Counter(c[5] for c in first)))
st = rows['start']
print('parts started: %d %s; stand-ins %d %s; none %d' % (len(st), dict(collections.Counter(s[2] for s in st)), len(rows['standin']),
                                                          dict(collections.Counter(s[3] for s in rows['standin'])), len(rows['none'])))
if st:
    ri = np.array([float(s[7]) for s in st])
    print('  run-in length: p50 %.2f p10 %.2f s; body off the plan at the start: p50 %.0f p90 %.0f cm' % (pct(ri, 50), pct(ri, 10), pct([float(s[8]) for s in st], 50), pct([float(s[8]) for s in st], 90)))
ct = rows['contact']
if ct:
    off = np.array([float(c[4]) for c in ct])
    deg = np.array([abs(float(c[5])) for c in ct])
    fx = np.array([float(c[6]) for c in ct])
    print('contact switch (%d): run-in off the path p50 %.0f p90 %.0f max %.0f cm, %.0f / %.0f / %.0f deg; sim capFix p50 %.0f p90 %.0f cm' % (
        len(ct), pct(off, 50), pct(off, 90), off.max(), pct(deg, 50), pct(deg, 90), deg.max(), pct(fx, 50), pct(fx, 90)))
lg = rows['letgo']
gm = [float(x[6]) for x in lg if x[6]]
gx = [float(x[7]) for x in lg if x[7]]
if gm:
    print('shown pelvis vs the sim on the path (%d men): mean p50 %.1f p90 %.1f, max p50 %.1f p90 %.1f max %.1f cm' % (len(gm), pct(gm, 50), pct(gm, 90), pct(gx, 50), pct(gx, 90), max(gx)))
print('let go: %s' % dict(collections.Counter(x[4] for x in lg)))
rt = rows['retime']
print('retimes: %d (out of range: %d)%s' % (len(rt), sum(1 for x in rt if x[3]), ', rate p10 %.2f p90 %.2f' % (pct([float(x[2]) for x in rt], 10), pct([float(x[2]) for x in rt], 90)) if rt else ''))
gu = rows['getup']
print('get-ups: %d (none loaded %d), rate p10 %.2f p50 %.2f p90 %.2f, late %d; clips %s' % (len(gu), len(rows['getupnone']), pct([float(g[5]) for g in gu], 10), pct([float(g[5]) for g in gu], 50),
                                                                                        pct([float(g[5]) for g in gu], 90), sum(1 for g in gu if 'late' in g[7]), dict(collections.Counter(g[2] for g in gu).most_common(6))))
K = rows['K']
if K:
    d = [abs(((float(k[4]) - float(k[5])) + 180) % 360 - 180) for k in K]
    print('K disagreements > 12 deg: %d parts (by role %s), |thighs - path| p50 %.0f p90 %.0f deg' % (len(K), dict(collections.Counter(k[2] for k in K)), pct(d, 50), pct(d, 90)))
print('taken (a help-up, a reset): %d; switches eased past 90 cm: %d %s' % (len(rows['taken']), len(rows['switch']), dict(collections.Counter(s[2] for s in rows['switch']))))
for c in rows['captures'][-1:]:
    print('captures: %s' % c[1])
