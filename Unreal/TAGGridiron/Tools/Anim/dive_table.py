"""The loose-ball dives as a table the sim chooses from (Source/TAGGridiron/Sim/DiveCaps.h).

A man going for a loose ball commits to one of these captures (PlaySim's loose-ball dive): the sim picks the capture whose
hands reach the turf where the ball will be, starts it where its run-in matches the time left, and moves him on the
capture's own root path - the flight to the touch and the slide and crawl after it - so the sim's man and the drawn man
stay together; the renderer plays the capture by its key (AAthlete::PlayLooseDive).

  py -3.12 -I Tools/Anim/dive_table.py [--out <header>]

Inputs: the dives of Content/TAG/AnimH/Pack/pack_turnovers.json (Tools/Art/pack_turnovers.py: captures of a man going down
onto the turf with his hands low) and pack_fix.json's "in" PackDives (Tools/Anim/catalog_apply.py: reviewed dives added),
less pack_fix.json's "out" (PackDives / turnovers / *); the joints from the catalog's cache (Tools/Anim/catalog.py,
%LOCALAPPDATA%/TAGCatalog/cache: ground metres at 30 Hz, the root = AITrajectory, the root's heading).

Per capture: touch (s) the first frame both hands are under 0.30 m with the pelvis under 0.70 m (pack_turnovers.py's rule,
on the ball); len (s); the root's path at 30 Hz from the first frame to the end (x his facing at the first frame, y his
left, m; face deg + left, all relative to the root at the first frame); the hands' midpoint at the touch in that frame;
slide (m) the root's travel from the touch to the end (the landing's slide and the crawl after it: the sim prefers a dive
that does not carry him far past the ball, the drawn man lies or crawls over all of it).
"""
import argparse
import datetime
import json
import math
import os
import sys

import numpy as np

HERE = os.path.dirname(os.path.abspath(__file__))
PROJ = os.path.abspath(os.path.join(HERE, "..", ".."))
PACK = os.path.join(PROJ, "Content", "TAG", "AnimH", "Pack")
sys.path.insert(0, HERE)
import catalog_apply as A  # noqa: E402

HZ = 30.0
HAND_Z, PELVIS_Z = 0.30, 0.70


def fixed_out(fix, asset):
    L = fix.get("out", {}).get(asset) or []
    return "*" in L or "PackDives" in L or "turnovers" in L


def measure(asset):
    P, H = A.cache_man(asset)
    n = len(P)
    HP, LH, RH = A.CJ.index("Hips"), A.CJ.index("LeftHand"), A.CJ.index("RightHand")
    hz = np.maximum(P[:, LH, 2], P[:, RH, 2])
    touch = next((i for i in range(2, n) if hz[i] < HAND_Z and P[i, HP, 2] < PELVIS_Z), None)
    if touch is None:
        return None
    r0, h0 = P[0, 0, :2], math.radians(H[0])
    fw, lf = np.array([math.cos(h0), math.sin(h0)]), np.array([-math.sin(h0), math.cos(h0)])
    loc = lambda p: (float((p - r0) @ fw), float((p - r0) @ lf))
    hw = np.unwrap(np.radians(H))
    path = [(i / HZ,) + loc(P[i, 0, :2]) + (math.degrees(hw[i] - hw[0]),) for i in range(n)]
    hands = loc((P[touch, LH, :2] + P[touch, RH, :2]) / 2)
    slide = float(np.sum(np.linalg.norm(np.diff(P[touch:, 0, :2], axis=0), axis=1)))
    return {"asset": asset, "touch": touch / HZ, "len": (n - 1) / HZ, "path": path, "hands": hands, "slide": slide}


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--out", default=os.path.join(PROJ, "Source", "TAGGridiron", "Sim", "DiveCaps.h"))
    a = ap.parse_args()
    T = json.load(open(os.path.join(PACK, "pack_turnovers.json")))
    fix = json.load(open(os.path.join(PACK, "pack_fix.json"), encoding="utf-8"))
    names = [r["Name"] for r in T.get("dives", [])]
    names += sorted(x for x, d in fix.get("in", {}).items() if "PackDives" in d and x not in names)
    caps, left = [], []
    for x in names:
        if fixed_out(fix, x):
            left.append((x, "out (pack_fix.json)"))
            continue
        if not os.path.exists(os.path.join(A.CACHE, x + ".npz")):
            left.append((x, "not in the catalog's joint cache"))
            continue
        m = measure(x)
        if m is None:
            left.append((x, "no touch (hands never low with the pelvis down)"))
            continue
        caps.append(m)
    caps.sort(key=lambda c: c["asset"])
    print("%d dives (%d left out)" % (len(caps), len(left)))
    for x, why in left:
        print("   left out %s: %s" % (x, why))
    for c in caps:
        k = int(round(c["touch"] * HZ))
        print("   %-62s touch %.2f len %.2f hands %+.2f %+.2f slide %.2f" % (c["asset"][11:], c["touch"], c["len"], c["hands"][0], c["hands"][1], c["slide"]))
    def f3(v):
        s = ("%.3f" % v).rstrip("0")
        return ("0." if s in ("-0.", "-0") else s) + "f"
    pts, lines = [], []
    for c in caps:
        p0 = len(pts)
        pts.extend(c["path"])
        lines.append('  {"%s", %s, %s, %s, %s, %s, %d, %d},' % (c["asset"], f3(c["touch"]), f3(c["len"]), f3(c["hands"][0]), f3(c["hands"][1]),
                                                              f3(c["slide"]), p0, len(c["path"])))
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
// GENERATED by Tools/Anim/dive_table.py (%s, inputs: pack_turnovers.json dives, pack_fix.json, the catalog's joint cache)
// - do not edit; re-run the tool.
// The loose-ball dives the sim commits a man to (PlaySim's loose ball): touch the asset s his hands reach the turf (both
// under 0.30 m, the pelvis under 0.70 m); the root's path at 30 Hz from the asset's first frame (x his facing there, y his
// left, m; face deg + left, all from the root at the first frame); handX / handY the hands' midpoint at the touch in that
// frame; slide the root's travel from the touch to the end (m).
namespace tag {
namespace dvcap {
struct PathPt { float t, x, y, face; };
struct Cap {
  const char* key;    // the asset
  float touch, len;   // s
  float handX, handY; // m, the first frame's root frame
  float slide;        // m
  int path0, pathN;   // into kPath
};
""" % datetime.date.today().isoformat()
    body = hdr + "inline constexpr PathPt kPath[] = {\n" + "\n".join(pl) + "\n};\n" + "inline constexpr Cap kCaps[] = {\n" + "\n".join(lines) + \
        "\n};\ninline constexpr int kNumCaps = sizeof(kCaps) / sizeof(kCaps[0]);\n}  // namespace dvcap\n}  // namespace tag\n"
    with open(a.out, "w", newline="\n") as f:
        f.write(body)
    print("wrote %s: %d dives, %d path points, %.0f KB" % (a.out, len(caps), len(pts), len(body) / 1024))


if __name__ == "__main__":
    main()
