"""The diving catches as a table the sim commits to (Source/TAGGridiron/Sim/CatchDiveCaps.h).

A play on a pass the sim commits as laid out for (Ball::fcClass Dive: a receiver's catch or drop, a defender's diving
breakup or pick) commits one of these captures with it (PlaySim::commitMan): the capture whose hands at its contact are
at the ball's height, whose run-in is nearest his speed and whose ball comes from his ball's way, turned so its run-in lies
along his run (or, a layout he only reaches by laying out, its hands on the ball from where his legs get him). His spot at
the contact is the capture's root there; from the contact on the sim moves him on the capture's own root path - the
flight, the landing, the slide and the crawl - and a catcher on it is down where it brings him to rest (PlaySim::
stepCatchDive). The renderer plays the same capture, its root on the sim's man (Game/PassPlan.cpp).

  py -3.12 -I Tools/Anim/catch_dive_table.py [--out <header>] [--list]

Inputs: the pack's dive catches by the name filter the game's PackCatchDive family had (Catching, "Dive" / "Layout" and
"Catch", less catalog_load.py's CATCH_NONE: FAMILY below; SelectPack now loads this table) and pack_fix.json's "in"
PackCatchDive, less
pack_fix.json's "out" (PackCatchDive / *), less the reviewed verdicts that rule a capture out (mislabelled with no class
fix, unusable, duplicate: Tools/Anim/catalog/Catching.json review_result); pack_fix.json's "class" re-names a capture's
height, its "window" bounds the stretch used. Joints from the catalog's cache (Tools/Anim/catalog.py,
%LOCALAPPDATA%/TAGCatalog/cache: ground metres at 30 Hz, the root = AITrajectory, the root's heading).

Per capture:
  contact  the asset s the hands meet the ball - CatchContactT's rule (Render/Athlete.cpp): over the whole capture, the
           frame the hands are together (or the reaching hand still) at the height its name gives, near the index's mark
  hand     the hands at the contact (their middle; the one further out when they are not together), against the root
           there in the root's frame (x his facing, y his left, z up; m)
  vin, ain the root's speed over the 0.3 s into the contact (m/s) and its way then (deg + left, the root's frame there)
  down     s after the contact the pelvis is first under 0.45 m (on the turf)
  rest     s after the contact his slide is over: from `down` on, the first frame the root moves under 0.15 m in the next 0.3 s
           (a catcher is down there: the sim's whistle)
  from     the way the ball comes from (deg off his run, the name's 0 .. 180), 0 when the name has none
  path     the root over the usable stretch at 30 Hz, in the root's frame at the contact (t s from the contact - before it
           negative: the run-in and the lay-out's flight the sim takes him on from its lead - x, y m, face deg + left);
           pre the frames of it before the contact
"""
import argparse
import datetime
import json
import math
import os
import re
import sys

import numpy as np

HERE = os.path.dirname(os.path.abspath(__file__))
PROJ = os.path.abspath(os.path.join(HERE, "..", ".."))
PACK = os.path.join(PROJ, "Content", "TAG", "AnimH", "Pack")
sys.path.insert(0, HERE)
import catalog_apply as A  # noqa: E402
import catalog_load as L  # noqa: E402

HZ = 30.0
DOWN_Z = 0.45
REST_M, REST_S = 0.15, 0.3
VIN_S = 0.3
NAME_Z = (("Ankles", 0.30), ("Knees", 0.60), ("Waist", 1.00), ("Chest", 1.30), ("Helmet", 1.70), ("AboveHead", 2.05), ("Above_Head", 2.05),
          # (the pack's 12_13xx dives name a high ball in words; its "RunDiveLow" takes the ball at the helmet before he goes
          # low, as its hands show - searched at the turf, its catch came out on the turf after the slide)
          ("DiveHigh", 1.90))
FAMILY = ("PackCatchDive", "Catching", ["Dive", "Layout"], ["Catch"], L.CATCH_NONE, "release", 6, 0.9)
BAD = ("unusable", "duplicate")
# the layouts that end without the ball (drop 1: a receiver's diving drop, a defender's diving breakup - PlaySim::pickCatchDive
# takes these for those fates and the catches for the rest): the pack's diving incompletions, all eleven reviewed usable
# (2026-12-11, Tools/Anim/catalog/review/divedrop_001.json). Their hands are out in front through the whole fall, from over
# his head to the turf, so the ball can meet them at any height on the way down: each goes in at these hands heights (m),
# its contact the frame the hands come down through it
DROP_NAMES = ["Drop_Run_Dive"]
DROP_Z = (0.45, 0.75, 1.05)
DROP_UP = 0.4    # s past the catalog's get-up its usable stretch runs on (he is on his feet: blended back into the play from there)
DROP_RUN = 5.5   # s past the contact at most (the slow get-ups)


def name_z(cls):
    for t, z in NAME_Z:
        if t in cls:
            return z
    return -1.0


def ball_from(cls):
    s = cls.replace("A_TAG_Pack_", "")
    if "OverShoulder" in s or "Over_Shoulder" in s:
        return 135
    m = re.search(r"Dive(?:45)?_(0|45|90|135|180)_", s) or re.search(r"_(0|45|90|135|180)_", s)
    return int(m.group(1)) if m else 0


def contact(P, mark, nz):
    """CatchContactT (Render/Athlete.cpp) on the cached joints: (frame, hands point) - cm and per-frame steps as it scores."""
    n = len(P)
    HP, LH, RH = A.CJ.index("Hips"), A.CJ.index("LeftHand"), A.CJ.index("RightHand")
    ln = (n - 1) / HZ
    named = nz > 0
    t0 = min(0.1, ln) if named else max(0.0, mark - 0.1)
    t1 = max(t0 + 1 / HZ, ln - 0.2 if named else min(ln - 0.2, mark + 0.45))
    fr = [max(0, int(round(t * HZ))) for t in np.arange(t0 - 1 / HZ, t1 + 1e-4, 1 / HZ)]
    fr = [min(f, n - 1) for f in fr]
    Lr = [(P[f, LH] - P[f, HP]) * 100 for f in fr]
    Rr = [(P[f, RH] - P[f, HP]) * 100 for f in fr]
    Zs = [((P[f, LH, 2] + P[f, RH, 2]) * 0.5 - P[f, 0, 2]) * 100 for f in fr]
    gap = min(np.linalg.norm(Lr[k] - Rr[k]) for k in range(1, len(fr)))
    two = gap < 35
    best, bk = 1e9, -1
    for k in range(1, len(fr)):
        sl, sr = np.linalg.norm(Lr[k] - Lr[k - 1]), np.linalg.norm(Rr[k] - Rr[k - 1])
        ts = fr[k] / HZ
        s = np.linalg.norm(Lr[k] - Rr[k]) + 1.5 * (sl + sr) if two else max(sl, sr) + 0.02 * abs(ts - mark) * 30
        if named:
            s += 0.3 * abs(Zs[k] - nz * 100) + 30 * abs(ts - mark)
        if s < best:
            best, bk = s, k
    f = fr[bk]
    if two:
        h = (P[f, LH] + P[f, RH]) / 2
    else:
        h = P[f, LH] if np.linalg.norm(Lr[bk]) > np.linalg.norm(Rr[bk]) else P[f, RH]
    return f, h


def drop_contact(P, z):
    """A diving incompletion's contact for a ball at z (m): in the fall from the hands' highest point after the take-off to
    the pelvis on the turf, the frame the hands' middle comes down through z (out in front of the pelvis); (frame, hands
    point) or (None, why)."""
    n = len(P)
    HP, LH, RH = A.CJ.index("Hips"), A.CJ.index("LeftHand"), A.CJ.index("RightHand")
    pz = P[:, HP, 2]
    down = next((i for i in range(9, n) if pz[i] < DOWN_Z), None)
    if down is None:
        return None, "never on the turf"
    mid = (P[:, LH] + P[:, RH]) / 2
    top = max(range(max(0, down - 30), down + 1), key=lambda i: mid[i, 2])
    k = next((i for i in range(top, down + 1) if mid[i, 2] <= z), None)
    if k is None or mid[top, 2] < z + 0.05:
        return None, "hands never over %.2f m in the fall" % z
    # (the frame nearer the height of the two either side of it)
    if k > top and abs(mid[k - 1, 2] - z) < abs(mid[k, 2] - z):
        k -= 1
    return k, mid[k]


def measure(asset, rec, cls, win, drop_z=None, end=None):
    P, H = A.cache_man(asset)
    n = len(P)
    f0 = int(round(win[0] * HZ)) if win else 0
    f1 = min(n - 1, int(round(win[1] * HZ))) if win else n - 1
    if end is not None:
        f1 = min(f1, int(round(end * HZ)))
    if drop_z is not None:
        k, hp = drop_contact(P, drop_z)
        if k is None:
            return None, hp
    else:
        mark = rec.get("release", 0) / HZ
        k, hp = contact(P, mark, name_z(cls))
    if k <= f0 or k >= f1 - 6:
        return None, "contact %.2f s outside the usable stretch" % (k / HZ)
    hw = np.unwrap(np.radians(H))
    rk, hk = P[k, 0, :2], hw[k]
    fw, lf = np.array([math.cos(hk), math.sin(hk)]), np.array([-math.sin(hk), math.cos(hk)])
    loc = lambda p: (float((p - rk) @ fw), float((p - rk) @ lf))
    hx, hy = loc(hp[:2])
    hz = float(hp[2] - P[k, 0, 2])
    kb = max(f0, k - int(round(VIN_S * HZ)))
    d = P[k, 0, :2] - P[kb, 0, :2]
    vin = float(np.linalg.norm(d) / max(1e-6, (k - kb) / HZ))
    ain = math.degrees(math.atan2(float(d @ lf), float(d @ fw))) if np.linalg.norm(d) > 0.05 else 0.0
    pz = P[:, A.CJ.index("Hips"), 2]
    down = next((i for i in range(k, f1 + 1) if pz[i] < DOWN_Z), None)
    if down is None:
        return None, "never on the turf after the contact"
    w = int(round(REST_S * HZ))
    rest = next((i for i in range(down, f1 + 1) if np.linalg.norm(P[min(f1, i + w), 0, :2] - P[i, 0, :2]) < REST_M), f1)
    path = [((i - k) / HZ,) + loc(P[i, 0, :2]) + (math.degrees(hw[i] - hk),) for i in range(f0, f1 + 1)]
    slide = float(np.sum(np.linalg.norm(np.diff(P[down:rest + 1, 0, :2], axis=0), axis=1))) if rest > down else 0.0
    travel = float(np.linalg.norm(P[rest, 0, :2] - rk))
    return {"asset": asset, "contact": k / HZ, "len": f1 / HZ, "start": f0 / HZ, "hand": (hx, hy, hz), "vin": vin, "ain": ain,
            "down": (down - k) / HZ, "rest": (rest - k) / HZ, "slide": slide, "travel": travel, "from": ball_from(cls), "path": path, "pre": k - f0, "cls": cls,
            "drop": 1 if drop_z is not None else 0}, None


def members():
    index = json.load(open(os.path.join(PACK, "pack_index.json"), encoding="utf-8"))
    fix = L.load_fix()
    sink, cat, any1, any2, none, field, lead, after = FAMILY
    names = [a for a, e in index.items() if not a.endswith("_MIR") and e["cat"] == cat and L.match(a, any1, any2, none)]
    names += [a for a, d in fix.get("in", {}).items() if sink in d and a not in names]
    drops = sorted(a for a, e in index.items() if not a.endswith("_MIR") and e["cat"] == cat and any(d in a for d in DROP_NAMES) and a not in names)
    return index, fix, sorted(names), drops


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--out", default=os.path.join(PROJ, "Source", "TAGGridiron", "Sim", "CatchDiveCaps.h"))
    ap.add_argument("--list", action="store_true", help="print the measures only")
    a = ap.parse_args()
    index, fix, names, drops = members()
    cat = json.load(open(os.path.join(HERE, "catalog", "Catching.json"), encoding="utf-8"))
    by_asset, man_of = {}, {}
    for rec in cat.values():
        for m in rec.get("men", {}).values():
            by_asset[m.get("asset")] = rec
            man_of[m.get("asset")] = m
    caps, left = [], []
    tries = [(x, None) for x in names] + [(x, z) for x in drops for z in DROP_Z]
    for x, dz in tries:
        tag = x if dz is None else "%s at %.2f m" % (x, dz)
        if L.fixed_out(fix, x, "PackCatchDive"):
            left.append((tag, "out (pack_fix.json)"))
            continue
        rr = (by_asset.get(x) or {}).get("review_result") or {}
        cls = fix.get("class", {}).get(x, x)
        if rr.get("verdict") in BAD or (rr.get("verdict") == "mislabelled" and cls == x):
            left.append((tag, "review: %s" % rr.get("verdict")))
            continue
        if not os.path.exists(os.path.join(A.CACHE, x + ".npz")):
            left.append((tag, "not in the catalog's joint cache"))
            continue
        end = None
        if dz is not None:
            ups = (man_of.get(x) or {}).get("getups") or []
            if not ups:
                left.append((tag, "no get-up in the catalog"))
                continue
            end = ups[-1] + DROP_UP
        m, why = measure(x, index.get(x, {}), cls, fix.get("window", {}).get(x), dz, end)
        if m is None:
            left.append((tag, why))
            continue
        # (a layout's hands reach out ahead of him at the ball, low; a capture whose hands at its contact are behind his root
        # or over his head is not a dive at the ball)
        if m["hand"][0] < 0.2:
            left.append((x, "hands not out in front at the contact (%.2f m)" % m["hand"][0]))
            continue
        # (and he is going at it: a contact found with him all but stopped, or going back or across the way he faces, is the
        # capture's end on the turf, not the catch)
        if m["vin"] < 3.5 or abs(m["ain"]) > 90:
            left.append((x, "not running into the contact (%.1f m/s at %+.0f deg)" % (m["vin"], m["ain"])))
            continue
        if m["rest"] > 2.5 or m["rest"] <= m["down"]:
            left.append((x, "no slide to rest within 2.5 s after the contact"))
            continue
        # (a capture that runs on long past its landing - up and walking off - is more than the dive the sim holds him for)
        if m["len"] - m["contact"] > (DROP_RUN if dz is not None else 3.5):
            left.append((tag, "runs on %.1f s past the contact" % (m["len"] - m["contact"])))
            continue
        caps.append(m)
    # (the catches first, as they were: their indices - the sim's committed captures - unchanged by the drops after them)
    caps.sort(key=lambda c: (c["drop"], c["asset"], c["contact"]))
    print("%d diving catches, %d diving incompletions (%d left out)" % (sum(1 for c in caps if not c["drop"]), sum(1 for c in caps if c["drop"]), len(left)))
    for x, why in left:
        print("   left out %s: %s" % (x, why))
    for c in caps:
        print("   %-58s %s K %.2f len %.2f hand %+.2f %+.2f %.2f vin %.1f ain %+4.0f down %.2f rest %.2f slide %.2f travel %.2f from %d" % (
            c["asset"][11:], "drop" if c["drop"] else "    ", c["contact"], c["len"], c["hand"][0], c["hand"][1], c["hand"][2], c["vin"], c["ain"], c["down"], c["rest"], c["slide"],
            c["travel"], c["from"]))
    if a.list:
        return

    def f3(v):
        s = ("%.3f" % v).rstrip("0")
        return ("0." if s in ("-0.", "-0") else s) + "f"
    pts, lines = [], []
    for c in caps:
        p0 = len(pts)
        pts.extend(c["path"])
        lines.append('  {"%s", %s, %s, %s, %s, %s, %s, %s, %s, %s, %s, %s, %d, %d, %d, %d, %d},' % (
            c["asset"], f3(c["contact"]), f3(c["len"]), f3(c["start"]), f3(c["hand"][0]), f3(c["hand"][1]), f3(c["hand"][2]), f3(c["vin"]), f3(c["ain"]),
            f3(c["down"]), f3(c["rest"]), f3(c["slide"]), c["from"], p0, len(c["path"]), c["pre"], c["drop"]))
    pl, line = [], "  "
    for (t, x, y, h) in pts:
        item = "{%s, %s, %s, %s}, " % (f3(t), f3(x), f3(y), f3(h))
        if len(line) + len(item) > 140:
            pl.append(line.rstrip())
            line = "  "
        line += item
    if line.strip():
        pl.append(line.rstrip())
    hdr = """#pragma once
// GENERATED by Tools/Anim/catch_dive_table.py (%s, inputs: pack_index.json, pack_fix.json, the catalog's review, the catalog's
// joint cache) - do not edit; re-run the tool.
// The diving catches the sim commits a man laid out for a pass to (PlaySim::commitMan, Ball::fcDiveCap): contact the asset s
// his hands meet the ball, len / start the usable stretch's end and start (s); hand the hands at the contact against the
// root there (x his facing, y his left, z up; m); vin / ain the root's speed (m/s) and way (deg + left) over the 0.3 s into
// the contact; down / rest s after the contact he is on the turf / his slide is over (a catcher is down there); slide the
// root's travel between them (m); from the way the ball comes from (deg off his run, 0 none); the root's path over the
// usable stretch at 30 Hz (t s from the contact, negative before it; x / y m and face deg + left, in the root's frame at the
// contact), pre of its points before the contact; drop 1 a layout that ends without the ball (a diving incompletion: the
// receiver's drop, the defender's breakup - the ball off his hands at the contact, on the turf empty-handed and up again
// by its end; one capture at several contact heights), 0 a diving catch (the catch, the pick).
namespace tag {
namespace cdcap {
struct PathPt { float t, x, y, face; };
struct Cap {
  const char* key;               // the asset
  float contact, len, start;     // s
  float handX, handY, handZ;     // m
  float vin, ain;                // m/s, deg
  float down, rest, slide;       // s, s, m
  int from;                      // deg
  int path0, pathN, pre;         // into kPath; points before the contact
  int drop;                      // 1 a diving incompletion, 0 a diving catch
};
""" % datetime.date.today().isoformat()
    body = hdr + "inline constexpr PathPt kPath[] = {\n" + "\n".join(pl) + "\n};\n" + "inline constexpr Cap kCaps[] = {\n" + "\n".join(lines) + \
        "\n};\ninline constexpr int kNumCaps = sizeof(kCaps) / sizeof(kCaps[0]);\n}  // namespace cdcap\n}  // namespace tag\n"
    with open(a.out, "w", newline="\n") as f:
        f.write(body)
    print("wrote %s: %d layouts (%d incompletions), %d path points, %.0f KB" % (a.out, len(caps), sum(c["drop"] for c in caps), len(pts), len(body) / 1024))


if __name__ == "__main__":
    main()
