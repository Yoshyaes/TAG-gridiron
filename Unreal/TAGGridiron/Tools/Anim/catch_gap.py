"""The catch library's gaps: what the plays of a batch ask of a catch / drop capture (Game/PassPlan.cpp's "TAG plan want"
lines) against what the loaded captures and the catalog's others offer at their catch, read off the catalog's joints.

  py -3.12 -I Tools/Anim/catch_gap.py --runs "%LOCALAPPDATA%/TAGAnim/ctA_*"            the gap, by bin
  ... --check                 the contact measure against the game's own (the run.log "TAG contact" lines of -TagHlFull)
  ... --pick 60 --out f.json  the captures not loaded that close the most of it (greedy), with their contact frame, the
                              family their name puts them in and the height class the pickers should read

Mirrored copies a family loads (catch_mirror.txt) are measured on their original's joints reflected.
A capture at its catch, as FPassPlan::Plan's first cut reads it (ContactGeoOf): its contact found as the game's
CatchContactT finds it (both hands closest together and slowest off the pelvis, at the height its name gives, near the
mark), its hand point there (the hands' middle, or the reaching hand), its way in from 0.4 s before in its hips' facing
then. The joints are the catalog's cache (%LOCALAPPDATA%/TAGCatalog/cache: BVH metres, ground frame, y to the left); the
game's hero skeleton puts the hands a little higher and further out: --check fits the scale, the gap uses it.
The play's ask: the ball's height at the hand point, the body's way in to it over the last 0.4 s in his facing, his gait
and where the ball comes from. A capture's fit is the plan's cheap cost (the name, the hands' height, the way in's length
and turn past what the clip rate and the turn about the hand point absorb) - the plan then solves the best 32 in full.
"""
import argparse
import glob
import json
import math
import os
import re
import sys

import numpy as np

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
import catalog_load as CL  # noqa: E402

PROJ = os.path.abspath(os.path.join(HERE, "..", ".."))
CAT = os.path.join(HERE, "catalog")
CACHE = os.path.join(os.environ.get("LOCALAPPDATA", ""), "TAGCatalog", "cache")
HZ = 30.0
J = ["AITrajectory", "Hips", "Spine1", "Spine3", "Neck", "Head", "LeftArm", "LeftForeArm", "LeftHand", "RightArm", "RightForeArm", "RightHand",
     "LeftUpLeg", "LeftLeg", "LeftFoot", "LeftToeBase", "RightUpLeg", "RightLeg", "RightFoot", "RightToeBase", "LeftFootball", "RightFootball"]
JI = {j: i for i, j in enumerate(J)}
# the plan's families in the order Plan() adds them (a capture is tried once, in the first it is in), with the extra cost
# of a family that is not the sim's class
CATCH_ORDER = [("PackCatchSideline", "toetap", 0.8), ("PackCatchOverShoulder", "shoulder", 0.5), ("PackCatchHigh", "high", 0.5), ("PackCatchLow", "low", 0.5),
               ("PackCatchStride", "chest", 0.3), ("PackCatchStand", "chest", 0.3), ("PackCatchComeback", "chest", 0.3)]
CATCH_FAMS = [f for f, _, _ in CATCH_ORDER]
HEIGHT_WORDS = [("AboveHead", 205.0), ("Above_Head", 205.0), ("Ankles", 30.0), ("Knees", 60.0), ("Waist", 100.0), ("Chest", 130.0), ("Helmet", 170.0)]


def name_z(cls):
    """The height the game's contact search looks at (Render/Athlete.cpp: the class's height word), else -1."""
    for w, z in (("Ankles", 30.0), ("Knees", 60.0), ("Waist", 100.0), ("Chest", 130.0), ("Helmet", 170.0), ("AboveHead", 205.0), ("Above_Head", 205.0)):
        if w in cls:
            return z
    return -1.0


MIRROR_SWAP = [("LeftArm", "RightArm"), ("LeftForeArm", "RightForeArm"), ("LeftHand", "RightHand"), ("LeftUpLeg", "RightUpLeg"), ("LeftLeg", "RightLeg"),
               ("LeftFoot", "RightFoot"), ("LeftToeBase", "RightToeBase"), ("LeftFootball", "RightFootball")]


def load_P(asset):
    """The catalog's joints of an asset; a mirrored copy (<asset>_MIR, build_pack_mirrors.py) is its original's reflected
    across his sagittal plane (the cache's y, to his left, negated) with the Left / Right joints swapped."""
    mir = asset.endswith("_MIR")
    p = os.path.join(CACHE, (asset[:-4] if mir else asset) + ".npz")
    if not os.path.exists(p):
        return None
    P = np.load(p)["P"].astype(float)
    if mir:
        P[:, :, 1] *= -1.0
        for a, b in MIRROR_SWAP:
            P[:, [JI[a], JI[b]]] = P[:, [JI[b], JI[a]]]
    return P


def contact(P, mark, nz, free=False):
    """CatchContactT on the catalog's joints -> (t, hand point m (ground), two-handed). mark s, nz the name's height (cm, -1
    none); free: the whole clip at the name's height with no pull to the mark (the capture's own catch, for a new mark)."""
    n = len(P)
    ln = (n - 1) / HZ
    named = nz > 0
    if named or free:
        t0, t1 = min(0.1, ln), ln - 0.2
    else:
        t0, t1 = max(0.0, mark - 0.1), min(ln - 0.2, mark + 0.45)
    t1 = max(t0 + 1 / HZ, t1)
    pv, hl, hr = P[:, JI["Hips"]], P[:, JI["LeftHand"]], P[:, JI["RightHand"]]
    ts = np.arange(t0 - 1 / HZ, t1 + 1e-4, 1 / HZ)
    fr = np.clip(np.round(np.maximum(ts, 0) * HZ).astype(int), 0, n - 1)
    L, R = (hl[fr] - pv[fr]) * 100, (hr[fr] - pv[fr]) * 100
    Z = 0.5 * (hl[fr, 2] + hr[fr, 2]) * 100 - P[fr, JI["AITrajectory"], 2] * 100
    gap = np.linalg.norm(L - R, axis=1)
    two = gap[1:].min() < 35.0
    best, bk = 1e18, -1
    for k in range(1, len(ts)):
        sl, sr = np.linalg.norm(L[k] - L[k - 1]), np.linalg.norm(R[k] - R[k - 1])
        s = gap[k] + 1.5 * (sl + sr) if two else max(sl, sr) + 0.02 * abs(ts[k] - mark) * 30
        if named:
            s += 0.3 * abs(Z[k] - nz) + (0.0 if free else 30.0 * abs(ts[k] - mark))
        if s < best:
            best, bk = s, k
    f = fr[bk]
    if two:
        h = 0.5 * (hl[f] + hr[f])
    else:
        h = hl[f] if np.sum((L[bk]) ** 2) > np.sum((R[bk]) ** 2) else hr[f]
    return float(max(0.0, ts[bk])), h, two


def body_yaw(P, f):
    r = P[f, JI["RightUpLeg"], :2] - P[f, JI["LeftUpLeg"], :2]
    return math.atan2(r[0], -r[1])  # forward = (-r_y, r_x)


def geo(P, K, h):
    """The capture at its contact K s (hand point h): its way in from 0.4 s before in its hips' facing (cm fwd, left), the
    span, the hand's height (cm), its speed at the contact (cm/s), its reach off the root (fwd, left cm)."""
    n = len(P)
    k = min(n - 1, int(round(K * HZ)))
    s0 = max(0.0, K - 0.4)
    k0 = int(round(s0 * HZ))
    root = P[:, JI["AITrajectory"], :2]
    yaw = body_yaw(P, k)
    fw, lf = np.array([math.cos(yaw), math.sin(yaw)]), np.array([-math.sin(yaw), math.cos(yaw)])
    v = (h[:2] - root[k0]) * 100
    r = (h[:2] - root[k]) * 100
    a, b = max(0, k - 3), min(n - 1, k + 3)
    sp = np.linalg.norm(root[b] - root[a]) / max(1e-3, (b - a) / HZ) * 100 if b > a else 0.0
    ex = (root[min(n - 1, k + 12)] - root[k]) * 100 / 0.4
    return {"in": (float(v @ fw), float(v @ lf)), "span": K - s0, "z": float(h[2] * 100), "speed": float(sp),
            "reach": (float(r @ fw), float(r @ lf)), "exit": (float(ex @ fw), float(ex @ lf))}


def name_cost(n, gait, ang, want_h):
    """PassPlan NameCost."""
    g = 0 if "Catch_Run_" in n else 1 if "Catch_Strafe_" in n else 2 if "Catch_Stand_" in n else 3 if ("Catch_Backpedal_" in n or "Bkpd" in n) else -1
    na = n.split("Exit_")[0]  # (FAthleteAssets::NamedBallFrom: the way in, not the way out)
    ca = next((d for d in (180, 135, 90, 45, 0) if "_%d_" % d in na), -1)
    h = 0 if "Ankles" in n else 1 if "Knees" in n else 2 if "Waist" in n else 3 if "Chest" in n else 4 if "Helmet" in n else 5 if ("AboveHead" in n or "Jump" in n) else -1
    return ((abs(ca - ang) / 45.0 if ca >= 0 else 1.0) + (abs(h - want_h) * 0.8 if h >= 0 else 1.0) +
            (0.8 if g < 0 else 0.0 if g == gait else 0.7 if (g, gait) in ((0, 1), (1, 0)) else 1.2))


def want_h(z):
    return 0 if z < 45 else 1 if z < 85 else 2 if z < 115 else 3 if z < 150 else 4 if z < 195 else 5


def name_off(cls, hz):
    """PassPlan's NameOff: the hands at the contact outside the height range the name gives (cm)."""
    rng = None
    for w, lo, hi in (("AboveHead", 165, 260), ("Helmet", 135, 215), ("Chest", 95, 160), ("Waist", 65, 125), ("Knees", 20, 90)):
        if w in cls:
            rng = (lo, hi)
            break
    return 0.0 if not rng else max(0.0, rng[0] - hz, hz - rng[1])


def pre_cost(c, w):
    """FPassPlan::Plan's first cut for capture geometry c (game cm) against a want w: the hands' height, the way in."""
    dz = abs(c["z"] - w["z"])
    pre = dz / 25.0 + max(0.0, dz - 8.0) / (4.0 if c["z"] < w["z"] else 6.0)
    hz = pre
    ac, am = c["in"], w["in"]
    la, lm = math.hypot(*ac), math.hypot(*am)
    if la > 10 and lm > 10:
        turn = abs(((math.degrees(math.atan2(ac[1], ac[0]) - math.atan2(am[1], am[0])) + 180) % 360) - 180)
        rt = min(1.4, max(0.75, lm / la * c["span"] / 0.4))
        len_left = abs(lm - la * rt * 0.4 / max(0.05, c["span"]))
        side_left = 2 * lm * math.sin(math.radians(max(0.0, turn - 25.0)) * 0.5)
        pre += math.hypot(len_left, side_left) / 8.0 + abs(rt - 1.0) * 4.0 + min(turn, 25.0) / 20.0
    return pre, hz


# ------------------------------------------------------------------ the batch's plays
WANT = re.compile(r"TAG plan want #(-?\d+): kind (\d) (\w+), ([\-\d.]+) s out, speed (\d+) cm/s gait (\d), ball from (\d+) deg at (-?\d+) cm, way in (-?\d+) fwd (-?\d+) left over 0.4 s")
START = re.compile(r"TAG plan start #(-?\d+) ([\w ]+): (\S+) from ([\d.]+) \(contact ([\d.]+), ([\-\d.]+) s to it\), warp (\d+) cm (\d+) deg(.*)")
WHY = re.compile(r"TAG plan why #(-?\d+): warp (\d+): reach (\d+), path (\d+), body (\d+); least (\d+) (\S+), kept off by ([\w' ]+) \(\+([\d.]+)\)")
CONTACT = re.compile(r"TAG contact (\S+): ([\d.]+) s \(mark ([\d.]+), len ([\d.]+)\), hand (-?\d+) up (\d+) out \((-?\d+), (-?\d+)\)")


def wants_of(runs):
    out = []
    for r in runs:
        log = os.path.join(r, "run.log") if os.path.isdir(r) else r
        if not os.path.exists(log):
            continue
        last, why = {}, {}
        for line in open(log, encoding="utf-8", errors="replace"):
            if "TAG plan" not in line:
                continue
            m = WANT.search(line)
            if m:
                g = m.groups()
                last[g[0]] = {"num": g[0], "kind": int(g[1]), "cls": g[2], "speed": float(g[4]), "gait": int(g[5]), "ang": float(g[6]), "z": float(g[7]),
                              "in": (float(g[8]), float(g[9]))}
                continue
            m = WHY.search(line)
            if m:
                why[m.group(1)] = m.groups()
                continue
            m = START.search(line)
            if m and m.group(1) in last:
                w = dict(last[m.group(1)])
                s = float(m.group(7)) + (float(re.search(r"(\d+) cm over the cap", m.group(9)).group(1)) if "over the cap" in m.group(9) else 0.0)
                w["start"] = s
                w["capture"] = m.group(3)
                y = why.get(m.group(1))
                w["height_cause"] = bool(y and s > 20 and abs(s - float(y[1])) <= 15 and float(y[5]) <= 20 and y[7].strip() == "hands' height")
                out.append(w)
    return out


def contacts_of(runs):
    """The game's own measure of each loaded catch capture: {asset: (t, mark, hand z, out x, out y)}."""
    out = {}
    for r in runs:
        log = os.path.join(r, "run.log") if os.path.isdir(r) else r
        if not os.path.exists(log):
            continue
        for line in open(log, encoding="utf-8", errors="replace"):
            m = CONTACT.search(line)
            if m:
                out[m.group(1)] = tuple(float(x) for x in m.groups()[1:])
        if out:
            break
    return out


def capture_rows(index, fix):
    """Every one-man capture of the catalog's Catching category that a catch / drop family could take (not on the turf,
    long enough after its catch), its review and whether a family loads it now."""
    members = CL.timed_members(index, fix)
    loaded = {}
    for fam in CATCH_FAMS + ["PackCatchDrops", "PackCatchSpectacular"]:
        for a, st in members.get(fam, {}).items():
            loaded.setdefault(a, {})[fam] = st
    cat = json.load(open(os.path.join(CAT, "Catching.json"), encoding="utf-8"))
    rows = {}
    for cap, r in cat.items():
        for m, man in r.get("men", {}).items():
            a = man["asset"]
            e = index.get(a)
            if not e or (r["n_men"] != 1 and a not in loaded):
                continue
            rows[a] = {"cap": cap, "man": m, "len": e["len"], "pzmin": e.get("pzmin", 1.0), "release": e.get("release"), "loaded": loaded.get(a, {}),
                       "verdict": (r.get("review_result") or {}).get("verdict", ""), "review": r.get("review_result") or {}, "priority": r.get("priority"),
                       "cls": fix.get("class", {}).get(a, a), "out": fix.get("out", {}).get(a, [])}
    # (the mirrored copies a family loads: their original's record, as loaded)
    for a, fams in loaded.items():
        if a.endswith("_MIR") and a[:-4] in rows:
            rows[a] = dict(rows[a[:-4]], loaded=fams, cls=fix.get("class", {}).get(a, a), out=fix.get("out", {}).get(a, []))
    return rows


def fams_by_name(a):
    """The catch families (and drops) whose name filters take this asset, its index mark aside."""
    out = []
    for sink, cat, any1, any2, none, field, lead, after, minv in CL.TIMED:
        if sink in CATCH_FAMS + ["PackCatchDrops"] and cat == "Catching" and CL.match(a, any1, any2, none):
            out.append(sink)
    return out


def measure(rows, scale):
    """Each row's contact and its geometry in game cm (the cache's metres x 100 x scale)."""
    for a, r in rows.items():
        P = load_P(a)
        if P is None or len(P) < 8:
            continue
        nz = name_z(r["cls"])
        if r["loaded"]:
            st = min(r["loaded"].values())
            mark = st + 4 / HZ
            t, h, two = contact(P, mark, nz)
        else:
            t, h, two = contact(P, (r["release"] or 0) / HZ, nz, free=True)
            if nz < 0:
                # (no height in its name: the catch is the hands' closest and slowest anywhere - then searched from there)
                t, h, two = contact(P, t, -1.0)
        g = geo(P, t, h)
        for k in ("in", "reach", "exit"):
            g[k] = (g[k][0] * scale, g[k][1] * scale)
        g["z"] *= scale
        g["t"], g["two"], g["n"] = t, two, len(P)
        r["geo"] = g


def usable_for_plan(r, kind):
    """What Plan() itself would take (AddList: not a capture that goes down, not a layered one; its contact inside it)."""
    g = r.get("geo")
    if not g or r["pzmin"] < 0.45 or "Layered" in r["cap"]:
        return False
    if g["t"] <= 0 or g["t"] > r["len"] - 0.25:
        return False
    return True


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--runs", default=os.path.join(os.environ.get("LOCALAPPDATA", ""), "TAGAnim", "ctA_*"))
    ap.add_argument("--check", action="store_true")
    ap.add_argument("--pick", type=int, default=0)
    ap.add_argument("--kind", type=int, default=0, help="1 catches, 2 drops (default both)")
    ap.add_argument("--out", default="")
    ap.add_argument("--scale", type=float, default=0.0, help="cache -> game scale (default: fitted with --check's data)")
    a = ap.parse_args()
    runs = sorted(glob.glob(os.path.expandvars(a.runs)))
    index = json.load(open(os.path.join(CL.PACK, "pack_index.json"), encoding="utf-8"))
    fix = CL.load_fix()
    rows = capture_rows(index, fix)
    game = contacts_of(runs)
    scale = a.scale or 1.0
    measure(rows, 1.0)
    # the scale: the game's hand height at its contact against the cache's, on the loaded captures both measured alike
    pairs = [(rows[x]["geo"]["z"], v[3], rows[x]["geo"]["t"], v[0]) for x, v in game.items() if x in rows and rows[x].get("geo")]
    if pairs and not a.scale:
        pz = np.array(pairs)
        same = np.abs(pz[:, 2] - pz[:, 3]) < 0.05
        scale = float(np.median(pz[same, 1] / np.maximum(1.0, pz[same, 0]))) if same.sum() > 10 else 1.0
    if a.check:
        pz = np.array(pairs)
        dt = np.abs(pz[:, 2] - pz[:, 3])
        print("contact measure vs the game's, %d loaded captures: |dt| p50 %.3f p90 %.3f s, within 1 frame %.0f %%; scale %.3f" % (
            len(pz), np.median(dt), np.percentile(dt, 90), np.mean(dt < 0.04) * 100, scale))
        same = dt < 0.05
        dz = pz[same, 1] - pz[same, 0] * scale
        print("  hand height game - cache x scale (same frame): p50 %.0f, p90 |.| %.0f cm" % (np.median(dz), np.percentile(np.abs(dz), 90)))
    measure(rows, scale)
    wants = wants_of(runs)
    print("runs %d, starts with a want %d (catch %d, drop %d); captures measured %d (loaded %d)" % (
        len(runs), len(wants), sum(w["kind"] == 1 for w in wants), sum(w["kind"] == 2 for w in wants), sum(1 for r in rows.values() if r.get("geo")),
        sum(1 for r in rows.values() if r["loaded"] and r.get("geo"))))

    def pool(kind, loaded):
        fams = CATCH_FAMS if kind == 1 else ["PackCatchDrops"]
        out = []
        for x, r in rows.items():
            if not usable_for_plan(r, kind):
                continue
            if loaded:
                if any(f in r["loaded"] for f in fams):
                    out.append(x)
            else:
                if r["loaded"] or "*" in r["out"] or r["verdict"] in ("mislabelled", "unusable", "duplicate", "roles-swapped"):
                    continue
                if r["len"] - (r["geo"]["t"] - 4 / HZ) < (0.7 if kind == 1 else 0.5):
                    continue  # (the family's time after its start: PackTimed)
                nf = fams_by_name(x)
                if kind == 1 and not any(f in CATCH_FAMS for f in nf):
                    continue
                if kind == 2 and "PackCatchDrops" not in nf:
                    continue
                if any(f in r["out"] for f in nf):
                    continue
                out.append(x)
        return out

    def cost(x, w):
        r = rows[x]
        g = r["geo"]
        pre, hz = pre_cost(g, w)
        cls = r["cls"]
        extra = 0.0
        if w["kind"] == 1:
            fams = list(r["loaded"]) or fams_by_name(x)
            fam = next((f for f in CATCH_FAMS if f in fams), "PackCatchStride")
            extra = next(e if c != w["cls"] else 0.0 for f, c, e in CATCH_ORDER if f == fam)
        cheap = name_cost(cls, w["gait"], w["ang"], want_h(w["z"])) + extra
        return cheap + pre, hz

    result = {}
    for kind in ((a.kind,) if a.kind else (1, 2)):
        W = [w for w in wants if w["kind"] == kind]
        if not W:
            continue
        L = pool(kind, True)
        C = pool(kind, False)
        best = np.array([min(cost(x, w)[0] for x in L) for w in W]) if L else np.full(len(W), 99.0)
        bhz = np.array([min((cost(x, w) for x in L), key=lambda c: c[0])[1] for w in W]) if L else np.zeros(len(W))
        print("\n%s: %d plays, %d captures the plan can take now, %d more in the catalog (not loaded, not ruled out by the review)" % (
            "catches" if kind == 1 else "drops", len(W), len(L), len(C)))
        # the bins: ball height x gait x where it comes from
        HB = [(45, "ankles"), (85, "knees"), (115, "waist"), (150, "chest"), (195, "helmet"), (1e9, "above")]
        G = ["run", "strafe", "stand", "back"]
        key = lambda w: (next(n for b, n in HB if w["z"] < b), G[w["gait"]], "front" if w["ang"] < 60 else "side" if w["ang"] < 120 else "behind")
        Cc = {x: np.array([cost(x, w)[0] for w in W]) for x in C}
        Lz = np.array([rows[x]["geo"]["z"] for x in L])
        bins = {}
        for i, w in enumerate(W):
            bins.setdefault(key(w), []).append(i)
        print("  bin (ball height, gait, from): plays, start p50/p90 cm, hands'-height cause, loaded captures with hands within 15 cm of the bin's median ball, "
              "best cheap cost p50 (its hands' part), with the catalog's best p50")
        allbest = np.minimum(best, np.min(np.array(list(Cc.values())), axis=0)) if Cc else best
        for k in sorted(bins, key=lambda k: ([n for _, n in HB].index(k[0]), G.index(k[1]), k[2])):
            ii = bins[k]
            zs = np.median([W[i]["z"] for i in ii])
            st = np.array([W[i]["start"] for i in ii])
            print("    %-6s %-6s %-6s n %4d  start %3.0f / %3.0f  height %3d  loaded near %3d  cost %.1f (%.1f) -> %.1f" % (
                k[0], k[1], k[2], len(ii), np.median(st), np.percentile(st, 90), sum(W[i]["height_cause"] for i in ii), int(np.sum(np.abs(Lz - zs) < 15)),
                np.median(best[ii]), np.median(bhz[ii]), np.median(allbest[ii])))
        if a.pick:
            # greedy: each step the capture that lowers the plays' best cheap cost the most (the hands'-height cause plays
            # and the far starts weigh double)
            wt = np.array([2.0 if (w["height_cause"] or w["start"] > 20) else 1.0 for w in W])
            cur = best.copy()
            chosen = []
            for _ in range(a.pick):
                gains = {x: float(np.sum(wt * np.maximum(0.0, cur - c))) for x, c in Cc.items() if x not in chosen}
                if not gains:
                    break
                x = max(gains, key=gains.get)
                if gains[x] < 0.5:
                    break
                chosen.append(x)
                took = Cc[x] < cur
                cur = np.minimum(cur, Cc[x])
                r = rows[x]
                g = r["geo"]
                print("  + %-70s gain %6.1f (%3d plays) t %.2f/%.2f z %3.0f in %4.0f,%4.0f sp %3.0f %s %s" % (
                    x[11:81], gains[x], int(took.sum()), g["t"], r["len"], g["z"], g["in"][0], g["in"][1], g["speed"], r["verdict"] or "UNREVIEWED",
                    "two" if g["two"] else "one"))
            print("  plays' best cheap cost p50 %.2f -> %.2f, mean %.2f -> %.2f" % (np.median(best), np.median(cur), best.mean(), cur.mean()))
            for x in chosen:
                r = rows[x]
                result[x] = {"cap": r["cap"], "kind": kind, "frame": int(round(r["geo"]["t"] * HZ)), "z": round(r["geo"]["z"]), "verdict": r["verdict"],
                             "fams": fams_by_name(x), "cls": r["cls"], "name_off": round(name_off(r["cls"], r["geo"]["z"]))}
    if a.out:
        json.dump(result, open(a.out, "w"), indent=1)
        print("wrote", a.out, len(result))


if __name__ == "__main__":
    main()
