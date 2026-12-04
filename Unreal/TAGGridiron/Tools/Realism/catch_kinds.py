"""Catches by how they were played (planned by Game/PassPlan.cpp, no plan, dive, tipped first, short flight): catch_hands.py --json OUT, then
    python catch_kinds.py OUT.json "%LOCALAPPDATA%/TAGAnim"
"""
import json, os, re, sys
d = json.load(open(sys.argv[1]))
root = os.path.expandvars(sys.argv[2])
logs = {}
def keylines(run):
    if run in logs: return logs[run]
    out = []
    with open(os.path.join(root, run, 'run.log'), encoding='utf-8', errors='replace') as f:
        for ln in f:
            m = re.search(r'TAG keytime (\w+) #(-?\d+) clip (\d+) frame (\d+): .*fc (-?[\d.]+) rev (\d+)', ln)
            if m: out.append((m.group(1), int(m.group(2)), int(m.group(3)), int(m.group(4)), float(m.group(5)), int(m.group(6))))
            m = re.search(r'TAG plan (start|pick) #(-?\d+)[^:]*: (\S+)', ln)
            if m: out.append(('plan', int(m.group(2)), m.group(3)))
    logs[run] = out
    return out
cats = {}
rows = d['rows']
for r in rows:
    kl = keylines(r['run'])
    cap = r['capture'].split(':', 1)[-1].split('@')[0]
    planned = any(x[0] == 'plan' and cap and cap in x[2] for x in kl)
    # a breakup / tip by someone else just before (the ball settled at the ball)
    prior = [x for x in kl if x[0] in ('pbu', 'batted', 'drop') and x[2] == r['clip'] and 0 <= r['frame'] - x[3] <= 12]
    ev = [x for x in kl if x[0] in ('catch', 'int') and x[2] == r['clip'] and abs(x[3] - r['frame']) <= 2]
    rev = ev[0][5] if ev else -1
    cat = 'planned' if planned else ('tipped / knocked first' if prior else ('dive' if 'Dive' in r['capture'] else ('short flight' if r['air_s'] < 0.3 else 'no plan')))
    c = cats.setdefault(cat, [0, 0])
    c[0] += 1
    c[1] += r['hand_c'] > 30
n = len(rows); far = sum(r['hand_c'] > 30 for r in rows)
print(f'{n} catches, {far} far ({far / max(n, 1) * 100:.1f}%)')
for k, (a, b) in sorted(cats.items(), key=lambda kv: -kv[1][0]):
    print(f'  {k:24s} n {a:4d}  far {b:3d} ({b / max(a, 1) * 100:.1f}%)')
