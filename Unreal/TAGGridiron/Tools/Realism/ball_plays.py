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
