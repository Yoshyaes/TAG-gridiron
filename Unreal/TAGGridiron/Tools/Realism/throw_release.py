# The throw's release, frame by frame (arm sweep 5), from a -TagHlFull run's log ("TAG throwdiag" lines, MatchDirector):
#   python throw_release.py RUN_DIR [RUN_DIR ...] [--rows]
# Per throw, around the first frame the ball is in the air: the gap between the throwing hand as shown and the ball as
# drawn on the same frame (the hand is read a frame late - the pose shown last frame - so it is paired with the ball
# drawn last frame), the hand's height against the ball's, the ball's start against the sim's launch point, and where
# the capture's clock was against its key (the release it is timed to). Summary: the gap on the release frame and the
# two after it (median / p90), the hand-to-launch-point offset, and how far past its key the capture was at the release.
import os, re, sys, statistics as st

ROW = re.compile(r"TAG throwdiag #(\d+) clip (\d+) frame (\d+): (held|air) t ([\d.]+) bt (-?[\d.]+) \| hand (-?\d+) (-?\d+) (-?\d+) \| drawnPrev (-?\d+) (-?\d+) (-?\d+) \| "
                 r"drawn (-?\d+) (-?\d+) (-?\d+) \| sim (-?\d+) (-?\d+) (-?\d+) \| launch (-?\d+) (-?\d+) (-?\d+) \| clip (-?[\d.]+) key (-?[\d.]+) rate ([\d.]+)")
CLIPM = re.compile(r"TAG throw clip #(\d+) (\S+): key ([\d.]+), hand fastest (-?[\d.]+), furthest forward (-?[\d.]+)")
args = [a for a in sys.argv[1:] if not a.startswith("--")]
show = "--rows" in sys.argv


def d3(a, b):
    return ((a[0] - b[0]) ** 2 + (a[1] - b[1]) ** 2 + (a[2] - b[2]) ** 2) ** 0.5


throws = []
for run in args:
    log = os.path.join(run, "run.log")
    cur = None
    last_clip = None
    for line in open(log, encoding="utf-8", errors="replace"):
        m = CLIPM.search(line)
        if m:
            last_clip = dict(name=m.group(2), key=float(m.group(3)), peak=float(m.group(4)), fwd=float(m.group(5)))
            continue
        m = ROW.search(line)
        if not m:
            continue
        g = m.groups()
        r = dict(num=int(g[0]), clip=int(g[1]), frame=int(g[2]), air=g[3] == "air", t=float(g[4]), bt=float(g[5]),
                 hand=tuple(map(float, g[6:9])), prev=tuple(map(float, g[9:12])), drawn=tuple(map(float, g[12:15])),
                 sim=tuple(map(float, g[15:18])), launch=tuple(map(float, g[18:21])), clipt=float(g[21]), key=float(g[22]), rate=float(g[23]))
        if cur is None or r["clip"] != cur["clip"] or r["frame"] != cur["rows"][-1]["frame"] + 1:
            cur = dict(run=os.path.basename(run), clip=r["clip"], rows=[], meas=last_clip)
            throws.append(cur)
        cur["rows"].append(r)

gap0, gap1, gap2, gpre, rel_vs_key, launch_off, hand_above = [], [], [], [], [], [], []
dz = {k: [] for k in (-1, 0, 1, 2)}
# the drawn ball's own frame-to-frame step against the sim ball's, the first frames of the flight (a jump: a step far off
# the sim's - the blend pulling the ball off its path)
stepdev = {k: [] for k in (0, 1, 2, 3)}
# (arm sweep 6) the drawn ball's change of step (second difference, cm/frame^2) through the release - held->release->+1 is
# the hand's speed handing over to the flight's - and the launch point against the shown hand in the ball's own frame
accel = {k: [] for k in (-1, 0, 1, 2)}
lfwd, lleft, lup = [], [], []
for th in throws:
    rows = th["rows"]
    i0 = next((i for i, r in enumerate(rows) if r["air"]), None)
    if i0 is None or i0 < 1:
        continue
    # the frame shown at index i: the hand read at i+1 (pose of i), the ball drawn at i (= drawnPrev read at i+1)
    def shown_gap(i):
        if i + 1 >= len(rows):
            return None
        return d3(rows[i + 1]["hand"], rows[i + 1]["prev"])
    g = [shown_gap(i0 + k) for k in (-1, 0, 1, 2)]
    for k in (0, 1, 2, 3):
        if i0 + k + 1 < len(rows) and i0 + k >= 1:
            a, b = rows[i0 + k], rows[i0 + k + 1]
            ds = [b["drawn"][j] - a["drawn"][j] for j in range(3)]
            ss = [b["sim"][j] - a["sim"][j] for j in range(3)]
            stepdev[k].append(d3(ds, ss))
    for k in (-1, 0, 1, 2):
        if i0 + k + 1 < len(rows) and i0 + k - 1 >= 0:
            p0, p1, p2 = rows[i0 + k - 1]["drawn"], rows[i0 + k]["drawn"], rows[i0 + k + 1]["drawn"]
            accel[k].append(d3([p2[j] - 2 * p1[j] + p0[j] for j in range(3)], (0, 0, 0)))
    if i0 + 2 < len(rows):
        L, H, s0, s1 = rows[i0]["launch"], rows[i0 + 1]["hand"], rows[i0]["sim"], rows[i0 + 2]["sim"]
        fx, fy = s1[0] - s0[0], s1[1] - s0[1]
        fn = (fx * fx + fy * fy) ** 0.5 or 1.0
        fx, fy = fx / fn, fy / fn
        ddx, ddy = L[0] - H[0], L[1] - H[1]
        lfwd.append(ddx * fx + ddy * fy)
        lleft.append(-ddx * fy + ddy * fx)
        lup.append(L[2] - H[2])
    for k in (-1, 0, 1, 2):
        if i0 + k + 1 < len(rows):
            dz[k].append(rows[i0 + k + 1]["prev"][2] - rows[i0 + k + 1]["hand"][2])
    if g[1] is not None: gap0.append(g[1])
    if g[2] is not None: gap1.append(g[2])
    if g[3] is not None: gap2.append(g[3])
    if g[0] is not None: gpre.append(g[0])
    r0 = rows[i0]
    rel_vs_key.append((r0["clipt"] - r0["key"]) if r0["clipt"] >= 0 else float("nan"))
    if i0 + 1 < len(rows):
        launch_off.append(d3(rows[i0 + 1]["hand"], r0["launch"]))
        hand_above.append(r0["launch"][2] - rows[i0 + 1]["hand"][2])
    if show:
        print("== %s clip %d #%d %s" % (th["run"], th["clip"], r0["num"], th["meas"]))
        for k in range(max(0, i0 - 3), min(len(rows), i0 + 4)):
            r = rows[k]
            sg = shown_gap(k)
            print("  f%d %s bt %.3f clip %.3f key %.3f | hand z %.0f | drawn z %.0f | sim z %.0f | launch z %.0f | shown gap %s" % (
                r["frame"], "air " if r["air"] else "held", r["bt"], r["clipt"], r["key"], r["hand"][2], r["drawn"][2], r["sim"][2], r["launch"][2],
                "%.0f" % sg if sg is not None else "-"))


def s(v):
    v = sorted(x for x in v if x == x)
    return "n %d med %.0f p90 %.0f" % (len(v), st.median(v), v[int(len(v) * 0.9)]) if v else "n 0"


print("throws %d" % len(throws))
print("shown gap hand-ball (cm): last held frame %s | release frame %s | +1 %s | +2 %s" % (s(gpre), s(gap0), s(gap1), s(gap2)))
print("ball above the hand (cm): last held %s | release %s | +1 %s | +2 %s" % (s(dz[-1]), s(dz[0]), s(dz[1]), s(dz[2])))
print("drawn step off the sim's step (cm/frame): release->+1 %s | +1->+2 %s | +2->+3 %s | +3->+4 %s" % (s(stepdev[0]), s(stepdev[1]), s(stepdev[2]), s(stepdev[3])))
print("hand (shown on the release frame) to the sim's launch point (cm): %s; launch above the hand (cm): %s" % (s(launch_off), s(hand_above)))
print("drawn ball's change of step (cm/frame^2): held-1->held->release %s | held->release->+1 %s | release->+1->+2 %s | +1->+2->+3 %s" % (s(accel[-1]), s(accel[0]), s(accel[1]), s(accel[2])))
print("launch point from the shown hand, ball's frame (cm): ahead %s | left %s | up %s" % (s(lfwd), s(lleft), s(lup)))
v = sorted(x for x in rel_vs_key if x == x)
if v: print("capture clock past its key at the release (s): med %.3f min %.3f max %.3f" % (st.median(v), v[0], v[-1]))
