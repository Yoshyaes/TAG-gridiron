# Plays on the ball from the run logs alone (arm sweep 5): breakups, interceptions, bats, catches, drops - how many met
# the ball on a timed capture ("TAG keytime <ev> ... in") and how many found the man on something else ("none"), the
# timed ones' key error, and whether the timed capture was the clip the body showed ("shown"). Fast: no telemetry.
#   python ball_plays.py RUN_DIR [RUN_DIR ...] [--list EV]
import os, re, sys, statistics as st
from collections import defaultdict

KEY = re.compile(r"TAG keytime (\w+) #(\d+) clip (\d+) frame (\d+): (none|in) (-?[\d.]+) s \((\w+):([^@,]*).*?(?:, shown (\S+))?$")
args = [a for a in sys.argv[1:] if not a.startswith("--")]
lst = sys.argv[sys.argv.index("--list") + 1] if "--list" in sys.argv else None
if lst in args: args.remove(lst)
ev = defaultdict(list)
for run in args:
    for line in open(os.path.join(run, "run.log"), encoding="utf-8", errors="replace"):
        m = KEY.search(line.rstrip())
        if not m:
            continue
        e = dict(run=os.path.basename(run), ev=m.group(1), num=int(m.group(2)), clip=int(m.group(3)), frame=int(m.group(4)), timed=m.group(5) == "in",
                 err=float(m.group(6)), mode=m.group(7), anim=m.group(8), shown=m.group(9))
        ev[e["ev"]].append(e)
print("%-14s %5s %8s %10s %22s %8s" % ("event", "n", "no key", "no key %", "key err mean/p95 ms", "shown"))
for k in sorted(ev):
    L = ev[k]
    t = [abs(e["err"]) * 1000 for e in L if e["timed"]]
    t.sort()
    sh = [e for e in L if e["timed"] and e["shown"]]
    shown = "%.2f" % (sum(e["shown"] == e["anim"] for e in sh) / len(sh)) if sh else "-"
    print("%-14s %5d %8d %9.0f%% %22s %8s" % (k, len(L), sum(not e["timed"] for e in L), 100.0 * sum(not e["timed"] for e in L) / len(L),
                                             "%.0f / %.0f" % (st.mean(t), t[int(len(t) * 0.95)] if len(t) > 1 else t[0]) if t else "-", shown))
both = [e for k in ("pbu", "int") for e in ev.get(k, [])]
if both:
    print("breakups + interceptions: %d, no timed capture %d (%.1f of 10)" % (len(both), sum(not e["timed"] for e in both), 10.0 * sum(not e["timed"] for e in both) / len(both)))
if lst:
    for e in ev.get(lst, []):
        print("  %s c%d f%d #%d %s %s:%s %+.3f" % (e["run"], e["clip"], e["frame"], e["num"], "in  " if e["timed"] else "none", e["mode"], e["anim"][:60], e["err"]))

# (arm sweep 6) the lane, the swat heights and the sim's named defender, from the same logs: throws (the passer's timed
# release, "TAG throw clip"), linemen leaping / getting their hands up in the lane ("TAG lane bat"), the swats' reaching
# hand against the ball's height where it is played ("TAG ball defense ... (hand H cm, ball B cm)"), the named breakup
# man's starts ("the sim's breakup man" / "the sim's interceptor") and the men who let go short of the ball
n_throw = leaps = hands = named = letgo = 0
dz, dz_lo = [], []
LANE = re.compile(r"TAG lane bat: #\d+ (leaps|hands up)")
BD = re.compile(r"TAG ball defense #\d+: \S+ \(hand (-?\d+) cm, ball (-?\d+) cm(, interception)?\)")
for run in args:
    for line in open(os.path.join(run, "run.log"), encoding="utf-8", errors="replace"):
        if "TAG throw clip #" in line: n_throw += 1
        m = LANE.search(line)
        if m:
            if m.group(1) == "leaps": leaps += 1
            else: hands += 1
        m = BD.search(line)
        if m and not m.group(3) and int(m.group(1)) > 0 and int(m.group(2)) > 0:
            d = abs(int(m.group(1)) - int(m.group(2)))
            dz.append(d)
            if int(m.group(2)) < 110: dz_lo.append(d)
        if "the sim's breakup man" in line or "the sim's interceptor" in line: named += 1
        if "did not get there, lets go" in line: letgo += 1
if n_throw:
    print("throws %d; lane: leaps %d (%.1f %% of throws), hands up %d" % (n_throw, leaps, 100.0 * leaps / n_throw, hands))
if dz:
    dz.sort()
    dz_lo.sort()
    print("swats: reaching hand off the ball's height n %d median %d p90 %d cm; balls under 110 cm n %d median %s p90 %s cm" % (
        len(dz), st.median(dz), dz[int(len(dz) * 0.9)], len(dz_lo), "%d" % st.median(dz_lo) if dz_lo else "-", "%d" % dz_lo[int(len(dz_lo) * 0.9)] if dz_lo else "-"))
print("named breakup man started %d, let go short of the ball %d" % (named, letgo))
