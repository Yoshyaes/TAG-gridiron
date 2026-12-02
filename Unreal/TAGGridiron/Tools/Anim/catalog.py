"""The mocap catalog, stage 1: a measured record for every imported pack capture, so what a capture does is known from its
motion, not its name (names have misled us: unnamed rush moves, a "pancake" that is a forward stumble, mislabelled
catches, throws with the wrong release frame).

  py -3.12 -I Tools/Anim/catalog.py [--category Blocking,Tackles] [--names <capture>,...] [--jobs 4]
        [--data <TAGGridiron project>] [--bvh D:/MaddenRef/MocapPack/BVH] [--cache %LOCALAPPDATA%/TAGCatalog/cache]
        [--played Tools/Anim/catalog/played.json] [--runs "%LOCALAPPDATA%/TAGAnim/s6b_*/run.log"]

Writes Tools/Anim/catalog/<Category>.json (one record per capture, keyed by capture name; a partial run merges into the
existing files) and Tools/Anim/catalog/summary.md. Reads, never writes: pack_index.json and the role tables
(Content/TAG/AnimH/Pack), the PackHero sidecars (RawArt/Anim/PackHero), the BVH, the C++ loaders (catalog_load.py) and
played.json (catalog_played.py, from the test games' telemetry). The joint cache (30 Hz ground-plane joints per man,
float32 .npz, ~0.5 GB for the pack) lives outside the repo and is shared with catalog_sheet.py.

A capture = the pack assets of one name less its __P0n... suffix (all its men share one world). Mirrored copies (*_MIR)
are listed under their source capture (checked: same frames, sidecar mirror_of), not measured again.

Geometry: BVH (cm, Y up) -> ground (x, y) = (x, -z), height = y, metres, resampled to the asset's 30 Hz frames
(tackle_table.read_bvh / fk). The capture's frame: origin P01's pelvis ground point at its first frame, x his body
facing then (from the up-legs), y his left; angles in degrees, + to the left (counter-clockwise from above).
Thresholds: down = pelvis under 0.45 m, up again = over 0.85 m; contact = a hand / forearm within 0.25 m of another man's
torso or head joints, or their torsos within 0.45 m.
Record fields are documented in Tools/Anim/catalog/summary.md ("Fields").
"""
import argparse
import collections
import glob
import json
import math
import os
import re
import sys
import time

import numpy as np

HERE = os.path.dirname(os.path.abspath(__file__))
PROJ = os.path.abspath(os.path.join(HERE, "..", ".."))
sys.path.insert(0, HERE)
HZ = 30.0
LOCAL = os.environ.get("LOCALAPPDATA", os.path.expanduser("~"))
JOINTS = ["AITrajectory", "Hips", "Spine1", "Spine3", "Neck", "Head", "LeftArm", "LeftForeArm", "LeftHand", "RightArm", "RightForeArm", "RightHand",
          "LeftUpLeg", "LeftLeg", "LeftFoot", "LeftToeBase", "RightUpLeg", "RightLeg", "RightFoot", "RightToeBase", "LeftFootball", "RightFootball"]
JI = {j: i for i, j in enumerate(JOINTS)}
DOWN_Z, UP_Z, LOW_Z = 0.45, 0.85, 0.60
HAND_TOUCH, TORSO_TOUCH = 0.25, 0.45
TORSO = ["Hips", "Spine1", "Spine3", "Neck", "Head", "LeftArm", "RightArm"]
REACH = ["LeftHand", "RightHand", "LeftForeArm", "RightForeArm"]
CARRY_D = 0.45  # m: a ball socket this near the chest (mean + 1.5 std over 0.5 s) is a held ball (pack_role_check.py's
                # score; carriers 0.30-0.42 here, a man pumping his arms or reaching 0.5-0.8)
SIG_JOINTS = ("Hips", "LeftHand", "RightHand", "Head", "LeftFoot", "RightFoot")
POP_DEV = 0.12  # m: a joint off the mean of its neighbouring source frames by this (a spike) is a pop
CACHE_VER = 2
DUP_D = 0.06  # m RMS: near-duplicate pelvis / hands / head / feet paths
CATS = ["Additive", "BallCarrier", "Blocking", "BrokenTackles", "Catching", "Celebrations", "GetUps", "Injuries", "Kicking", "Locomotion", "Misc",
        "Poses", "PostPlay", "PrePlay", "Quarterback", "Tackles"]
PICKER_SRC = ("timed:", "tackle_set", "block_set", "handoffs", "tosses", "pafakes", "turnovers", "keyed:")
USER_ONLY = ("PackJukesL", "PackJukesR", "PackSpinsL", "PackSpinsR", "PackTrucks", "PackHurdles", "PackStiffArms", "PackRushWinsL", "PackRushWinsR",
             "PackBeatenL", "PackBeatenR")
DCODE = {1: 0, 2: -45, 3: -90, 4: -135, 5: 180, 6: 135, 7: 90, 8: 45}  # the pack's D-codes as a bearing (deg, + left)


def r2(x, n=2):
    return None if x is None else round(float(x), n)


def wrap(a):
    return (a + 180.0) % 360.0 - 180.0


# ------------------------------------------------------------------ the joints of one man (cached)
def load_man(asset, bvh, n_out, cache):
    """-> dict P (n, J, 3) ground metres at 30 Hz, F (n, 2) the root's heading vector, pop (max dev m, joint, t s),
    snap (the same in the last frames), ft (source frame time)."""
    cp = os.path.join(cache, asset + ".npz") if cache else None
    if cp and os.path.exists(cp):
        try:
            z = np.load(cp)
            if int(z["ver"]) != CACHE_VER:
                raise ValueError("old cache")
            return {"P": z["P"].astype(np.float64), "F": z["F"].astype(np.float64), "pop": z["pop"].tolist(), "snap": z["snap"].tolist(), "ft": float(z["ft"])}
        except Exception:
            pass
    import tackle_table as T
    joints, data, ft = T.read_bvh(bvh)
    J = T.fk(joints, data, JOINTS)
    nf = data.shape[0]
    src_t = np.arange(nf) * ft
    dst_t = np.minimum(np.arange(n_out) / HZ, (nf - 1) * ft)
    P = np.zeros((n_out, len(JOINTS), 3))
    S = np.zeros((nf, len(JOINTS), 3))
    for k, w in enumerate(JOINTS):
        G = T.to_ground(J[w][0])
        S[:, k] = G
        for a in range(3):
            P[:, k, a] = np.interp(dst_t, src_t, G[:, a])
    X = J["AITrajectory"][1][:, :, 0]
    g = np.stack([X[:, 0], -X[:, 2]], axis=1)
    g = np.stack([np.interp(dst_t, src_t, g[:, a]) for a in range(2)], axis=1)
    F = g / (np.linalg.norm(g, axis=1, keepdims=True) + 1e-9)
    # pops at the source rate: a joint off the mean of its neighbours (a smooth motion's is tiny at 60 Hz); the clip's
    # last frames apart (the captures' end-frame snaps)
    # (a spike: off its neighbours' mean by 2.5x more than they are apart - a fast swing's chord is long, a pop's short;
    # the ball sockets left out: they jump at a throw's release)
    pop, snap = [0.0, -1, -1.0], [0.0, -1, -1.0]
    if nf >= 5:
        dev = np.linalg.norm(S[1:-1] - 0.5 * (S[:-2] + S[2:]), axis=2)  # (nf-2, J)
        chord = 0.5 * np.linalg.norm(S[2:] - S[:-2], axis=2)
        dev = np.where(dev > 2.5 * chord, dev, 0.0)
        dev[:, JI["LeftFootball"]] = 0.0
        dev[:, JI["RightFootball"]] = 0.0
        body = dev[:max(1, nf - 5)]
        i, j = np.unravel_index(int(np.argmax(body)), body.shape)
        pop = [float(body[i, j]), int(j), float((i + 1) * ft)]
        tail = dev[max(0, nf - 5):]
        if len(tail):
            i2, j2 = np.unravel_index(int(np.argmax(tail)), tail.shape)
            snap = [float(tail[i2, j2]), int(j2), float((max(0, nf - 5) + i2 + 1) * ft)]
    if cp:
        os.makedirs(os.path.dirname(cp), exist_ok=True)
        np.savez(cp, P=P.astype(np.float32), F=F.astype(np.float32), pop=np.array(pop), snap=np.array(snap), ft=np.array(ft), ver=np.array(CACHE_VER))
    return {"P": P, "F": F, "pop": pop, "snap": snap, "ft": ft}


# ------------------------------------------------------------------ per-man series
class Man:
    def __init__(self, label, asset, D, idx, two_hand=True):
        self.label, self.asset = label, asset
        self.P = D["P"]
        self.n = len(self.P)
        self.idx = idx or {}
        self.pop, self.snap = D["pop"], D["snap"]
        j = lambda w: self.P[:, JI[w]]
        self.j = j
        self.pel = j("Hips")
        self.pz = self.pel[:, 2]
        r = j("RightUpLeg")[:, :2] - j("LeftUpLeg")[:, :2]
        k = 2
        rs = np.array([r[max(0, i - k):i + k + 1].mean(0) for i in range(self.n)])
        self.face = np.degrees(np.unwrap(np.arctan2(rs[:, 0], -rs[:, 1])))  # (-r_y, r_x) turned: forward = up x right
        # forward = (-r_y, r_x): atan2(r_x, -r_y)
        g = self.pel[:, :2]
        if self.n >= 3:
            v = np.gradient(g, axis=0) * HZ
        else:
            v = np.zeros_like(g)
        w = 3
        self.vel = np.array([v[max(0, i - w):i + w + 1].mean(0) for i in range(self.n)])
        self.speed = np.linalg.norm(self.vel, axis=1)
        up = j("Spine3") - self.pel
        rr = j("RightArm") - j("LeftArm")
        cf = np.cross(up, rr)
        self.chest_up = cf[:, 2] / (np.linalg.norm(cf, axis=1) + 1e-9)
        foot = lambda s: np.minimum(j(s + "Foot")[:, 2], j(s + "ToeBase")[:, 2])
        self.footL, self.footR = foot("Left"), foot("Right")
        # the ball: a socket held still at the chest, or both hands together in front of it (the older captures' sockets sit
        # on the wrist); score over 0.5 s windows, per frame
        dl = np.linalg.norm(j("LeftFootball") - j("Spine3"), axis=1)
        dr = np.linalg.norm(j("RightFootball") - j("Spine3"), axis=1)
        # (two hands: nearly touching, within 0.62 m of the upper chest - a quarterback's ball out at the belly - for 80 %
        # of the window; scored as a hold)
        gap = np.linalg.norm(j("LeftHand") - j("RightHand"), axis=1)
        two = (gap < 0.22) & (np.maximum(np.linalg.norm(j("LeftHand") - j("Spine3"), axis=1), np.linalg.norm(j("RightHand") - j("Spine3"), axis=1)) < 0.62)
        hw = 7
        sc = np.zeros(self.n)
        for i in range(self.n):
            a, b = max(0, i - hw), min(self.n, i + hw + 1)
            sc[i] = min(dl[a:b].mean() + 1.5 * dl[a:b].std(), dr[a:b].mean() + 1.5 * dr[a:b].std(),
                        0.30 if two_hand and two[a:b].mean() >= 0.8 else 9.0)
        self.carry = sc
        self.hold = sc < CARRY_D

    def fdir(self, i):
        a = math.radians(self.face[i])
        return np.array([math.cos(a), math.sin(a)])

    def t(self, i):
        return i / HZ

    def downs(self):
        """[(down frame, up frame or -1)]"""
        out = []
        i = 0
        z = self.pz
        while i < self.n:
            if z[i] < DOWN_Z and (i == 0 or z[i - 1] >= DOWN_Z or i == 0):
                k = i
                u = -1
                for m in range(i + 1, self.n):
                    if z[m] > UP_Z:
                        u = m
                        break
                out.append((k, u))
                if u < 0:
                    break
                i = u + 1
                continue
            i += 1
        return out

    def end_state(self):
        return self.state_at(max(0, self.n - 3), self.n)

    def state_at(self, a, b):
        b = max(a + 1, min(b, self.n))
        pz = float(self.pz[a:b].mean())
        hz = float(self.j("Head")[a:b, 2].mean())
        cz = float(self.j("Spine3")[a:b, 2].mean())
        cu = float(self.chest_up[a:b].mean())
        kz = float(min(self.j("LeftLeg")[a:b, 2].mean(), self.j("RightLeg")[a:b, 2].mean()))
        handz = float(min(self.j("LeftHand")[a:b, 2].mean(), self.j("RightHand")[a:b, 2].mean()))
        m = {"pelvis": r2(pz), "head": r2(hz), "chest": r2(cz), "chest_up": r2(cu), "knee": r2(kz), "hand": r2(handz)}
        if pz > 0.75 and hz > 1.3:
            s = "standing"
        elif pz < DOWN_Z and hz < 0.55:
            s = "on back" if cu > 0.45 else "on front" if cu < -0.45 else "on side"
        elif pz < DOWN_Z and hz >= 0.55:
            s = "sitting" if cu > -0.3 else "on all fours" if handz < 0.2 else "on knees"
        elif kz < 0.2 and handz < 0.2 and cz < 1.0:
            s = "on all fours"
        elif kz < 0.2:
            s = "on knees"
        elif pz >= 0.45 and hz > 0.9:
            s = "crouched"
        elif handz < 0.2 and cz < 0.9:
            s = "on all fours"
        else:
            s = "unclear"
        return s, m


def local(man, i, p):
    """p (ground x, y) in man's body frame at frame i: (forward, left)."""
    f = man.fdir(i)
    d = np.asarray(p[:2]) - man.pel[i, :2]
    return float(d @ f), float(f[0] * d[1] - f[1] * d[0])


def hands_at(man, i, others):
    i = min(max(0, i), man.n - 1)
    out = {}
    for s, w in (("L", "LeftHand"), ("R", "RightHand")):
        h = man.j(w)[i]
        fw, lf = local(man, i, h)
        rec = {"z": r2(h[2]), "fwd": r2(fw), "left": r2(lf)}
        if others:
            dmin, who = 9.0, None
            for o in others:
                k = min(i, o.n - 1)
                d = float(np.min(np.linalg.norm(o.P[k, [JI[x] for x in TORSO]] - h, axis=1)))
                if d < dmin:
                    dmin, who = d, o.label
            rec["to"] = who
            rec["dist"] = r2(dmin)
        out[s] = rec
    return out


# ------------------------------------------------------------------ pair measures
def pair_contact(A, B):
    """per frame (to the shorter man's end): True where the men touch; and the per-frame pelvis distance."""
    n = min(A.n, B.n)
    tA = A.P[:n][:, [JI[x] for x in TORSO]]
    tB = B.P[:n][:, [JI[x] for x in TORSO]]
    hA = A.P[:n][:, [JI[x] for x in REACH]]
    hB = B.P[:n][:, [JI[x] for x in REACH]]
    d_ab = np.linalg.norm(hA[:, :, None] - tB[:, None], axis=3).min(axis=(1, 2))
    d_ba = np.linalg.norm(hB[:, :, None] - tA[:, None], axis=3).min(axis=(1, 2))
    d_tt = np.linalg.norm(tA[:, :, None] - tB[:, None], axis=3).min(axis=(1, 2))
    touch = (d_ab < HAND_TOUCH) | (d_ba < HAND_TOUCH) | (d_tt < TORSO_TOUCH)
    pd = np.linalg.norm(A.pel[:n, :2] - B.pel[:n, :2], axis=1)
    return touch, pd, np.minimum(np.minimum(d_ab, d_ba), d_tt)


# ------------------------------------------------------------------ the capture
def measure(job):
    cat, cap, men_in, cache, named, block_info, tk_info = job
    out = {"category": cat, "error": None}
    M = []
    for (label, asset, bvh, n_out, idx) in men_in:
        try:
            D = load_man(asset, bvh, n_out, cache)
            # (linemen fight with both hands together in front of the chest: no two-hand ball hold in the blocking captures)
            M.append(Man(label, asset, D, idx, two_hand=cat != "Blocking"))
        except Exception as e:
            out["error"] = "%s: %s" % (asset, str(e)[:120])
    if not M:
        return cap, out, None
    # the capture's frame
    o = M[0].pel[0, :2].copy()
    h0 = math.radians(M[0].face[0])
    fx = np.array([math.cos(h0), math.sin(h0)])
    fy = np.array([-fx[1], fx[0]])
    cf = lambda p: (float((np.asarray(p[:2]) - o) @ fx), float((np.asarray(p[:2]) - o) @ fy))
    cf_h = lambda deg: wrap(deg - math.degrees(h0))
    length = max(m.n for m in M) / HZ
    nm = cap.lower()
    # ---- pair contacts
    pairs = {}
    first = None
    for i in range(len(M)):
        for k in range(i + 1, len(M)):
            touch, pd, dmin = pair_contact(M[i], M[k])
            hit = np.where(touch)[0]
            pairs[(i, k)] = (touch, pd, dmin)
            if len(hit) and (first is None or hit[0] < first[0]):
                first = (int(hit[0]), M[i].label, M[k].label)
    contact_f = first[0] if first else None
    # ---- per man
    recs = {}
    for m in M:
        others = [x for x in M if x is not m]
        r = {"asset": m.asset, "len": r2(m.n / HZ)}
        dn = m.downs()
        r["falls"] = [r2(m.t(a)) for a, _ in dn]
        r["getups"] = [r2(m.t(u)) for _, u in dn if u >= 0]
        if m.pz[0] < DOWN_Z:
            r["starts_down"] = True
        # (a rise: from a pelvis under 0.75 m - lying, sitting, kneeling - to over 0.85 m)
        lowf = np.where(m.pz < 0.75)[0]
        if len(lowf) and (m.pz[lowf[0]:] > UP_Z).any():
            r["rises"] = r2(m.t(lowf[0] + int(np.argmax(m.pz[lowf[0]:] > UP_Z))))
        pk = int(np.argmax(m.speed))
        r["peak_speed"] = r2(m.speed[pk], 1)
        r["peak_speed_t"] = r2(m.t(pk))
        sx, sy = cf(m.pel[0])
        ex, ey = cf(m.pel[-1])
        r["start"] = [r2(sx), r2(sy), r2(cf_h(m.face[0]), 0)]
        r["end"] = [r2(ex), r2(ey), r2(cf_h(m.face[-1]), 0)]
        dv = m.pel[-1, :2] - m.pel[0, :2]
        r["travel"] = r2(np.linalg.norm(dv))
        fw, lf = local(m, 0, m.pel[-1])
        r["travel_dir"] = r2(math.degrees(math.atan2(lf, fw)), 0) if r["travel"] > 0.3 else None
        r["motion"] = r2(float(np.linalg.norm(m.P[:, 1:JI["LeftFootball"]] - m.P[:1, 1:JI["LeftFootball"]], axis=2).max()) if m.n > 1 else 0.0)
        r["path_len"] = r2(np.sum(np.linalg.norm(np.diff(m.pel[:, :2], axis=0), axis=1)) if m.n > 1 else 0.0)
        r["turn"] = r2(m.face[-1] - m.face[0], 0)
        st, sm = m.end_state()
        r["end_state"] = st
        r["end_heights"] = sm
        r["hold"] = {"start": bool(m.hold[:max(1, min(m.n, 15))].mean() > 0.6), "end": bool(m.hold[max(0, m.n - 20):].mean() > 0.6),
                     "frac": r2(m.hold.mean()), "min_score": r2(m.carry.min())}
        r["index"] = {k: r2(v / HZ) for k, v in m.idx.items() if k in ("release", "contact", "hit", "onset", "pelvis_min", "hands_up") and v is not None}
        r["tags"] = {}
        r["flags"] = {}
        recs[m.label] = r
    # ---- events per man: throw, kick, catch
    for m in M:
        r = recs[m.label]
        if m.n < 6:
            continue
        rel = lambda w: np.gradient(m.j(w) - m.pel, axis=0) * HZ
        lo, hi = 2, max(3, m.n - 3)
        # a throw: the ball socket (0.15 m off the wrist) whipped 6+ m/s off the pelvis, 0.15 m+ over the shoulder, by a man
        # who had the ball or whose capture is a pass
        best = None
        for s, w in (("R", "RightFootball"), ("L", "LeftFootball")):
            v = np.linalg.norm(rel(w), axis=1)
            i = lo + int(np.argmax(v[lo:hi]))
            sh = m.j("RightArm" if s == "R" else "LeftArm")[i, 2]
            if best is None or v[i] > best[0]:
                best = (float(v[i]), s, i, float(m.j(w)[i, 2] - sh))
        passname = bool(re.search(r"pass|throw|shovel|toss|pitch", nm)) and "celeb" not in nm and cat in ("Quarterback", "Catching", "BallCarrier")
        # (had the ball in the 1.5 s before, and it leaves his chest just after - a ball thrown, not a hand flung in a hit)
        had = bool(m.hold[max(0, best[2] - 45):best[2]].sum() >= 6 and not m.hold[min(m.n - 1, best[2] + 3):best[2] + 15].any()) if best else False
        if best and best[0] >= 6.0 and best[3] >= 0.15 and (had or passname):
            r["tags"]["throw"] = {"t": r2(m.t(best[2])), "hand": best[1], "ball_speed": r2(best[0], 1), "over_shoulder": r2(best[3]), "had_ball": had}
        kb = None
        for s in ("Left", "Right"):
            v = np.linalg.norm(rel(s + "Foot"), axis=1)
            i = lo + int(np.argmax(v[lo:hi]))
            hz = float(m.j(s + "Foot")[i:min(m.n, i + 6), 2].max())
            if kb is None or v[i] > kb[0]:
                kb = (float(v[i]), s[0], i, hz)
        if kb and kb[0] >= 10.0 and kb[3] > 0.45 and m.pz[kb[2]] > 0.7:
            r["tags"]["kick"] = {"t": r2(m.t(kb[2])), "foot": kb[1], "foot_speed": r2(kb[0], 1), "foot_height": r2(kb[3])}
        # a catch: the ball secured at the chest (held 0.5 s+) after the hands were away from it
        if not r["hold"]["start"]:
            i0, ln = longest_run(m.hold[10:])
            # (and not a man who had it before: a quarterback hit who gathers it back in)
            if ln >= 15 and not (np.convolve(m.hold[:10 + i0].astype(int), np.ones(9, int), "valid") == 9).any():
                i = 10 + i0
                hg = np.linalg.norm(m.j("LeftHand") - m.j("RightHand"), axis=1)
                w0 = max(0, i - 15)
                j0 = w0 + int(np.argmin(hg[w0:i + 1]))
                r["tags"]["secures_ball"] = {"t": r2(m.t(i)), "hands_together_t": r2(m.t(j0)), "hands_gap": r2(hg[j0])}
    # ---- roles as measured. The ball man: in a group, the one whose hold score (before the first contact, or over the
    # first 40 %) is lowest and clearly under the rest; alone, a hold over a good part of the clip
    pre = {}
    for m in M:
        e = contact_f if contact_f and contact_f >= 8 else max(8, int(m.n * 0.4))
        pre[m.label] = float(np.median(m.carry[:max(1, min(e, m.n))]))
        recs[m.label]["hold"]["pre_score"] = r2(pre[m.label])
    ballman = None
    if len(M) > 1:
        srt = sorted(M, key=lambda m: pre[m.label])
        if pre[srt[0].label] < CARRY_D + 0.02 and pre[srt[1].label] - pre[srt[0].label] >= 0.06:
            ballman = srt[0]
    for m in M:
        r = recs[m.label]
        tg = r["tags"]
        if "kick" in tg and cat == "Kicking":
            role = "kicker"
        elif "throw" in tg and (cat in ("Quarterback", "Catching") or r["hold"]["start"]) and (ballman is None or ballman is m):
            role = "QB"
        elif m is ballman or (len(M) == 1 and (r["hold"]["frac"] > 0.4 or r["hold"]["start"])):
            role = "QB" if (cat == "Quarterback" and "qb" in nm) else "carrier"
        elif "secures_ball" in tg and r["hold"]["end"] and (ballman is None):
            role = "receiver"
        else:
            role = None
        r["role"] = role
    for m in M:
        r = recs[m.label]
        if r["role"] is None and "secures_ball" in r["tags"] and r["hold"]["end"] and (len(M) > 1 or cat in ("Catching", "Kicking")):
            r["role"] = "receiver"  # (a catch: nobody had the ball before it)
    carriers = [m for m in M if recs[m.label]["role"] in ("carrier", "QB", "receiver")]
    # men without the ball against the ball man: tackler / assist (by first touch); else block roles below
    for m in M:
        r = recs[m.label]
        if r["role"] is None and carriers and "secures_ball" in r["tags"] and r["hold"]["end"]:
            r["role"] = "receiver"  # (the ball handed or thrown to him)
    if carriers and len(M) > 1:
        c = carriers[0]
        c_down = c.downs()
        firsts = []
        for m in M:
            if recs[m.label]["role"] is not None:
                continue
            i, k = M.index(m), M.index(c)
            touch = pairs[(min(i, k), max(i, k))][0]
            hit = np.where(touch)[0]
            firsts.append((int(hit[0]) if len(hit) else 10 ** 6, m))
        firsts.sort(key=lambda x: x[0])
        for n_, (f, m) in enumerate(firsts):
            if f >= 10 ** 6:
                recs[m.label]["role"] = "defender" if cat in ("Catching", "Tackles", "BrokenTackles", "BallCarrier") else "player"
            elif cat == "Blocking":
                recs[m.label]["role"] = "blocker"
            elif c_down and c_down[0][0] >= f - 3:
                recs[m.label]["role"] = "tackler" if n_ == 0 else "assist"
                # (where he comes from: his pelvis around the ball man's body facing at the first touch, deg + left)
                fl, ll = local(c, min(f, c.n - 1), m.pel[min(f, m.n - 1)])
                recs[m.label]["from_bearing"] = r2(math.degrees(math.atan2(ll, fl)), 0)
            else:
                recs[m.label]["role"] = "defender"  # (touches the ball man, who stays up)
    # ---- block pairs (no ball): block_table's role reading
    block = None
    if len(M) == 2 and not carriers and (cat == "Blocking" or any(t in nm for t in ("block", "dline", "passrush", "rush"))):
        block = block_roles(cap, M, recs)
    for m in M:
        if recs[m.label]["role"] is None:
            # (a group with no ball in the blocking captures: linemen - double teams, three-man reps)
            recs[m.label]["role"] = "lineman" if (cat == "Blocking" and not carriers and len(M) > 1) else "player"
    # ---- named roles (the game's tables, then the naming) and the swap check
    for m in M:
        recs[m.label]["named_role"] = named_role(cap, m, M, named, block_info, tk_info, cat)
        tb = [dict(x, table="BlockCaps.h") for x in block_info.get(m.asset, [])] + [dict(x, table="TackleCaps.h") for x in tk_info.get(m.asset, [])]
        if tb:
            recs[m.label]["sim_tables"] = tb
    swapped = check_swaps(M, recs, block, cat)
    # ---- tags by geometry
    tag_men(M, recs, pairs, cat, cap)
    # ---- quality flags
    flags = {}
    for m in M:
        quality(m, recs[m.label], cat, cap)
    # ---- the capture's key moments
    key = []
    if contact_f is not None:
        key.append({"t": r2(contact_f / HZ), "what": "first contact", "men": [first[1], first[2]]})
    for m in M:
        r = recs[m.label]
        for t in r["falls"]:
            key.append({"t": t, "what": "down", "men": [m.label]})
        for t in r["getups"]:
            key.append({"t": t, "what": "up", "men": [m.label]})
        for k in ("throw", "kick", "secures_ball"):
            if k in r["tags"]:
                key.append({"t": r["tags"][k]["t"], "what": {"secures_ball": "ball secured"}.get(k, k), "men": [m.label]})
        if r["index"].get("release") is not None and cat in ("Quarterback", "Catching", "Kicking"):
            key.append({"t": r["index"]["release"], "what": "index release", "men": [m.label]})
        if r["index"].get("contact") is not None and cat == "Kicking":
            key.append({"t": r["index"]["contact"], "what": "index foot contact", "men": [m.label]})
        for tname, tv in r["tags"].items():
            if tname in ("spin", "arm_over", "cut", "juke", "stiff_arm", "leap", "hurdle", "dive", "pancake", "stumble", "whiff", "arm_extended", "beats_man") and isinstance(tv, dict) and tv.get("t") is not None:
                key.append({"t": tv["t"], "what": tname.replace("_", " "), "men": [m.label]})
    key.sort(key=lambda x: (x["t"] if x["t"] is not None else 0))
    # dedupe near-identical moments
    kk, seen = [], set()
    for x in key:
        s = (x["what"], tuple(x["men"]), round((x["t"] or 0) * 10))
        if s not in seen:
            seen.add(s)
            kk.append(x)
    out.update({"n_men": len(M), "len": r2(length), "men": recs, "key_moments": kk, "swapped": swapped,
                "first_contact": r2(contact_f / HZ) if contact_f is not None else None})
    # the signature for the near-duplicate check: 24 samples of each man's pelvis and hands in the capture frame
    sig = []
    for m in M:
        ts = np.linspace(0, m.n - 1, 24)
        for w in SIG_JOINTS:
            P = m.j(w)
            g = np.stack([np.interp(ts, np.arange(m.n), P[:, a]) for a in range(3)], axis=1)
            loc = np.stack([(g[:, :2] - o) @ fx, (g[:, :2] - o) @ fy, g[:, 2]], axis=1)
            sig.append(loc)
    sig = np.concatenate(sig, axis=0).astype(np.float32)
    return cap, out, sig


def block_roles(cap, M, recs):
    """block_table.py's reading: P01 the defender for Dline_ / DL_ / DefMove / RunBlock_, else the blocker; checked by
    who goes down and who out-gains whom where the name gives a winner. -> dict"""
    nl = cap.lower()
    A, B = M[0], M[1]
    passRep = any(t in nl for t in ("dline_passblock", "dl_move", "passblock", "jumpsidepass", "defmove"))
    offwin, defwin = "offwin" in nl, "defwin" in nl
    expect_def = A if any(nl.startswith(t) for t in ("dline_", "dl_", "defmove", "runblock_")) else B
    expect_blk = B if expect_def is A else A
    winner = None
    if passRep and "_win" in nl:
        winner = "d"
    elif passRep and "_loss" in nl:
        winner = "b"
    elif defwin:
        winner = "d"
    elif offwin:
        winner = "b"
    votes = []
    prog = {}
    for x in (A, B):
        f = x.fdir(0)
        prog[x.label] = float((x.pel[-1, :2] - x.pel[0, :2]) @ f)
    if winner:
        downs = [x for x in (A, B) if x.pz.min() < DOWN_Z]
        if len(downs) == 1:
            named_loser = expect_blk if winner == "d" else expect_def
            votes.append(downs[0] is named_loser)
        if abs(prog[A.label] - prog[B.label]) >= 0.5:
            gainer = A if prog[A.label] > prog[B.label] else B
            named_winner = expect_def if winner == "d" else expect_blk
            votes.append(gainer is named_winner)
    swapped = bool(votes) and not any(votes)
    dfd = expect_blk if swapped else expect_def
    blk = B if dfd is A else A
    recs[dfd.label]["role"] = "rusher" if passRep else "defender"
    recs[blk.label]["role"] = "blocker"
    return {"pass": passRep, "winner_named": winner, "votes": votes, "swapped": swapped, "defender": dfd.label, "blocker": blk.label,
            "named_defender": expect_def.label, "progress": {k: r2(v) for k, v in prog.items()}}


NAME_ROLE = [  # one-man naming (whole-token-ish), first hit wins
    (r"(^|_)qb(_|$)|^qb", "QB"), (r"nonbc", "player"), (r"(^|_)bc(_|$)", "carrier"), (r"ballcarrier|_rb_|^rb_|_hb_|^hb_", "carrier"),
    (r"kickcatch|returner|kickreturn", "receiver"), (r"kicker|kickoff|punter|(^|_)punt|field_?goal|(^|_)fg(_|$)|(^|_)pat(_|$)", "kicker"),
    (r"catch|reception", "receiver"), (r"swat|(^|_)int(_|$)|interception", "defender"), (r"tackled", "carrier"), (r"tackle", "tackler"),
    (r"dline|(^|_)dl_|(^|_)de_|(^|_)dt_|rush", "defender"), (r"(^|_)ol_|passblock|runblock|pass_pro", "blocker"),
]


def named_role(cap, m, M, named, block_info, tk_info, cat):
    a = m.asset
    if a in named:
        roles = sorted({x["role"] for x in named[a]})
        return {"role": "/".join(roles), "from": sorted({x["table"] for x in named[a]})}
    if a in tk_info:
        roles = sorted({x["role"] for x in tk_info[a]})
        return {"role": "/".join(roles), "from": ["TackleCaps.h"]}
    if a in block_info:
        roles = sorted({x["role"] for x in block_info[a]})
        return {"role": "/".join(roles), "from": ["BlockCaps.h"]}
    nl = cap.lower()
    if len(M) == 2 and (cat == "Blocking"):
        d = M[0] if any(nl.startswith(t) for t in ("dline_", "dl_", "defmove", "runblock_")) else M[1]
        return {"role": "defender" if m is d else "blocker", "from": ["naming (P01 defender for Dline_/DL_/DefMove/RunBlock_, else P01 blocker)"]}
    if len(M) == 1:
        for rx, role in NAME_ROLE:
            if re.search(rx, nl):
                return {"role": role, "from": ["name"]}
    return None


BALL_ROLES = {"carrier", "QB", "back", "receiver", "interceptor", "diver"}


def check_swaps(M, recs, block, cat):
    """A man the tables / naming give the ball who does not hold it while another man does (or the reverse for the
    receiver an interception is taken from); a block pair read the other way round. -> list of reasons"""
    out = []
    if block and block["swapped"]:
        out.append("block roles read the other way round (named defender %s; checks %s)" % (block["named_defender"], block["votes"]))
        for m in M:
            recs[m.label]["swapped"] = True
    if len(M) < 2:
        return out

    def first_hold(x):
        i0, ln = longest_run(x.hold)
        h = np.where(np.convolve(x.hold.astype(int), np.ones(9, int), "valid") == 9)[0]
        return int(h[0]) if len(h) else None
    fh = {x.label: first_hold(x) for x in M}
    nroles = {x.label: set((recs[x.label].get("named_role") or {}).get("role", "").split("/")) - {""} for x in M}
    for m in M:
        nr = recs[m.label].get("named_role")
        if not nr:
            continue
        roles = nroles[m.label]
        r = recs[m.label]
        backs = [x for x in M if x is not m and nroles[x.label] == {"back"}]
        if roles == {"QB"} and backs and "pafakes" not in nr["from"]:
            # a hand-off / toss: the back ends with the ball, the quarterback does not (his carry-out fake holds empty
            # hands together, so who holds first is no test)
            b = backs[0]
            if r["hold"]["end"] and not recs[b.label]["hold"]["end"] and recs[b.label]["hold"]["frac"] < 0.1:
                r["swapped"] = True
                out.append("%s is named the QB but ends with the ball; the back (%s) never has it" % (m.label, b.label))
        elif roles & {"carrier", "QB"} and not roles - {"carrier", "QB"}:
            other = [x for x in M if x is not m and fh[x.label] is not None]
            if fh[m.label] is None and other:
                r["swapped"] = True
                out.append("%s is named %s but never holds the ball; %s does" % (m.label, nr["role"], ",".join(x.label for x in other)))
        if roles == {"tackler"} or roles == {"stripper"} or roles == {"assist"}:
            if r["hold"]["start"] and r["hold"]["frac"] > 0.3:
                c = [x for x in M if x is not m and not recs[x.label]["hold"]["start"] and recs[x.label]["hold"]["frac"] < 0.2]
                if c:
                    r["swapped"] = True
                    out.append("%s is named %s but holds the ball from the start" % (m.label, nr["role"]))
        if roles == {"interceptor"} and not r["hold"]["end"]:
            if any(recs[x.label]["hold"]["end"] for x in M if x is not m):
                r["swapped"] = True
                out.append("%s is named the interceptor but the other man ends with the ball" % m.label)
        if roles == {"back"} and "pafakes" not in nr["from"] and not (r["hold"]["end"] or fh[m.label] is not None):
            if any(recs[x.label]["hold"]["end"] for x in M if x is not m):
                r["swapped"] = True
                out.append("%s is named the back but the other man ends with the ball" % m.label)
    for m in M:
        recs[m.label].setdefault("swapped", False)
    return out


# ------------------------------------------------------------------ tags
def windows_turn(m, win):
    """the largest hips turn within any window of `win` frames: (deg signed, start, end frames)"""
    best = (0.0, 0, 0)
    f = m.face
    for i in range(0, max(1, m.n - 1)):
        j = min(m.n, i + win)
        seg = f[i:j]
        if len(seg) < 2:
            continue
        a, b = int(np.argmin(seg)), int(np.argmax(seg))
        rng = seg[b] - seg[a]
        if rng > abs(best[0]):
            sign = 1 if b > a else -1
            best = (float(rng * sign), i + min(a, b), i + max(a, b))
    return best


def tag_men(M, recs, pairs, cat, cap):
    nm = cap.lower()
    for m in M:
        r = recs[m.label]
        tg = r["tags"]
        others = [x for x in M if x is not m]
        ms = r.setdefault("measures", {})
        # the path's side: where he ends up across his first facing (m, + left) - what the pack's Left / Right names mean
        # for its spins and jukes (BallCarrier: 22 of 23 named-left spins and 27 of 35 named-left jukes end to the left)
        f0 = m.fdir(0)
        net_lat = float(f0[0] * (m.pel[-1, 1] - m.pel[0, 1]) - f0[1] * (m.pel[-1, 0] - m.pel[0, 0]))
        ms["net_lateral_m"] = r2(net_lat)
        path_side = "left" if net_lat >= 0.5 else "right" if net_lat <= -0.5 else None
        # spin: the hips turn 270+ deg within 2 s, the shoulders 240+ the same way, the man up (pelvis over 0.6 m), and
        # his run keeps its line - the path's direction across the turn changes under 120 deg (or he is nearly still at
        # an end): a 360 while travelling is a spin, a running loop that turns him round is not
        tw, a, b = windows_turn(m, int(2.0 * HZ))
        sr = m.j("RightArm")[:, :2] - m.j("LeftArm")[:, :2]
        sh = np.degrees(np.unwrap(np.arctan2(sr[:, 0], -sr[:, 1])))
        sturn = float(sh[b] - sh[a]) if b > a else 0.0
        v0 = m.vel[max(0, a - 6):a + 1].mean(0)
        v1 = m.vel[b:min(m.n, b + 7)].mean(0)
        slow = min(np.linalg.norm(v0), np.linalg.norm(v1)) < 1.0
        pturn = abs(wrap(math.degrees(math.atan2(v1[1], v1[0]) - math.atan2(v0[1], v0[0])))) if not slow else 0.0
        ms["spin"] = {"hips_turn": r2(tw, 0), "shoulders_turn": r2(sturn, 0), "over_s": r2((b - a) / HZ), "path_turn": r2(pturn, 0), "low_pelvis": r2(m.pz[a:b + 1].min())}
        if abs(tw) >= 270 and m.pz[a:b + 1].min() > LOW_Z and sturn * np.sign(tw) >= 240 and pturn < 120:
            tg["spin"] = {"t": r2(m.t((a + b) // 2)), "turn": r2(tw, 0), "dir": "counter-clockwise (turning left)" if tw > 0 else "clockwise (turning right)",
                          "side": path_side, "speed": r2(m.speed[a:b + 1].mean(), 1)}
        # juke: a sideways burst - 1.5 m/s+ across his own facing out of under 0.8 m/s within 0.5 s, not backing up, the
        # hips turning under 35 deg over +-0.3 s (ball men). Its side: where he ends up when that is clear, else the burst's
        lat = np.array([float(m.fdir(i)[0] * m.vel[i, 1] - m.fdir(i)[1] * m.vel[i, 0]) for i in range(m.n)])
        fwdv = np.array([float(m.vel[i] @ m.fdir(i)) for i in range(m.n)])
        jk = None
        for i in range(m.n):
            if abs(lat[i]) >= 1.5 and fwdv[i] >= 0.0 and np.min(np.abs(lat[max(0, i - 15):i + 1])) < 0.8:
                a_, b_ = max(0, i - 9), min(m.n - 1, i + 9)
                if abs(m.face[b_] - m.face[a_]) < 35 and (jk is None or abs(lat[i]) > abs(jk[1])):
                    jk = (i, float(lat[i]), float(fwdv[i]))
        fwd_ok = fwdv >= 0.0
        ms["lateral"] = {"peak_left_ms": r2(max(0.0, float(lat[fwd_ok].max())) if fwd_ok.any() else 0.0, 1),
                         "peak_right_ms": r2(max(0.0, float(-lat[fwd_ok].min())) if fwd_ok.any() else 0.0, 1), "net_m": r2(net_lat)}
        # (not inside a spin: its bursts in and out are the spin's)
        if jk and "spin" not in tg and (r["role"] in ("carrier", "QB", "receiver") or (len(M) == 1 and cat in ("BallCarrier", "BrokenTackles", "Tackles"))):
            tg["juke"] = {"t": r2(m.t(jk[0])), "side": path_side or ("left" if jk[1] > 0 else "right"), "burst_side": "left" if jk[1] > 0 else "right",
                          "lateral_speed": r2(abs(jk[1]), 1), "forward_speed": r2(jk[2], 1), "speed": r2(math.hypot(jk[1], jk[2]), 1), "net_lateral_m": r2(net_lat)}
        best = None
        for i in range(6, m.n - 6):
            v0 = m.vel[i - 6:i - 2].mean(0)
            v1 = m.vel[i + 2:i + 6].mean(0)
            s0, s1 = np.linalg.norm(v0), np.linalg.norm(v1)
            if s0 < 2.5 or s1 < 2.5:
                continue
            d = wrap(math.degrees(math.atan2(v1[1], v1[0]) - math.atan2(v0[1], v0[0])))
            if abs(d) >= 35 and (best is None or abs(d) > abs(best[0])):
                fd = wrap(m.face[i + 4] - m.face[i - 4])
                best = (d, i, fd, min(s0, s1))
        if best:
            d, i, fd, s = best
            kind = "cut"
            tg[kind] = {"t": r2(m.t(i)), "path_turn": r2(d, 0), "body_turn": r2(fd, 0), "side": "left" if d > 0 else "right", "speed": r2(s, 1)}
        # leap / hurdle: both feet 0.30 m+ off the turf for 3+ frames with the man upright
        air = (m.footL > 0.25) & (m.footR > 0.25) & (m.pz > 0.7)
        run_ = longest_run(air)
        lo_ = np.where(m.pz > 0.7, np.minimum(m.footL, m.footR), 0.0)
        ms["air"] = {"lower_foot_max": r2(float(lo_.max())), "frames_both_up": int(run_[1])}
        # (a take-off the man lands from on the turf - pelvis under 0.45 m within 0.8 s - is a dive's, not a leap)
        if run_[1] >= 2 and m.pz[run_[0]:min(m.n, run_[0] + run_[1] + int(0.8 * HZ))].min() >= DOWN_Z:
            i0, ln = run_
            lowfoot = float(np.minimum(m.footL, m.footR)[i0:i0 + ln].max())
            sp = float(m.speed[i0:i0 + ln].mean())
            # (a hurdle keeps the hands down; a jump at speed with a hand over the head is a leap for the ball)
            high = float(np.maximum(m.j("LeftHand")[i0:i0 + ln, 2], m.j("RightHand")[i0:i0 + ln, 2]).max() - m.j("Head")[i0:i0 + ln, 2].max())
            k = "hurdle" if sp >= 3.0 and lowfoot >= 0.4 and high < 0.1 else "leap"
            tg[k] = {"t": r2(m.t(i0 + ln // 2)), "air_s": r2(ln / HZ), "low_foot_max": r2(lowfoot), "speed": r2(sp, 1)}
        # dive: from up (0.8+) to down (under 0.45) within 0.8 s at 3 m/s+, the body laid out (head near the pelvis'
        # height and ahead of it along the run)
        for (dfr, _) in [(d_, u_) for d_, u_ in m.downs()]:
            if dfr == 0:
                continue
            # (from up - pelvis over 0.7 m, or a clip that opens already in the air - to down within 1 s)
            ups = np.where(m.pz[:dfr] > 0.7)[0]
            if len(ups):
                a = int(ups[-1])
            elif min(m.footL[0], m.footR[0]) > 0.25 and m.speed[0] >= 3.0:
                a = 0
            else:
                continue
            if dfr - a > 1.0 * HZ:
                continue
            sp = float(m.speed[a:dfr + 1].mean())
            i = dfr
            # (laid out: the head 0.35 m+ from the pelvis across the ground, any way - a dive to the side is a dive)
            head_ahead = float(np.linalg.norm(m.j("Head")[i, :2] - m.pel[i, :2]))
            # (and reaching: a hand past the head along the body's line - a man who trips pitches over with his arms
            # tucked or braced under him; both feet off the turf at some frame of the fall)
            hv = (m.j("Head")[i, :2] - m.pel[i, :2]) / (head_ahead + 1e-9)
            reach = max(float((m.j(h)[i, :2] - m.j("Head")[i, :2]) @ hv) for h in ("LeftHand", "RightHand"))
            airborne = bool((np.minimum(m.footL[a:i + 1], m.footR[a:i + 1]) > 0.15).any())
            flat = float(m.j("Head")[i, 2] - m.pz[i]) < 0.35
            # (his own dive: it starts - his pelvis last over 0.7 m - before any contact; a man wrapped up and taken over
            # falls after it. A trailing toe on the turf does not matter.)
            off = a
            tcs = [first_touch(pairs, M, m, x) for x in others]
            tcs = [t for t in tcs if t is not None]
            before = bool(tcs) and min(tcs) < off - 2
            ms["dive"] = {"speed": r2(sp, 1), "head_ahead": r2(head_ahead), "head_over_pelvis": r2(float(m.j("Head")[i, 2] - m.pz[i])), "fall_s": r2((i - off) / HZ),
                          "contact_first": before, "hands_past_head": r2(reach), "feet_off": airborne}
            # (a ball carrier dives with the ball tucked: no reach asked of him)
            ballman = r["role"] in ("carrier", "QB", "receiver") or bool(m.hold[max(0, a - 6):i + 1].any())
            if sp >= 3.0 and head_ahead > 0.35 and flat and not before and (reach >= 0.05 or ballman) and (airborne or reach >= 0.1):
                touched = bool(tcs) and min(tcs) <= i + 6
                tg["dive"] = {"t": r2(m.t(off)), "speed": r2(sp, 1), "head_ahead": r2(head_ahead), "fall_s": r2((i - off) / HZ), "reaches_man": touched}
                break
        # stiff arm: a straight arm - the wrist 93 %+ of the arm's length from the shoulder - on another man's head / chest
        # / shoulders, 3+ frames, by the ball man (a blocker's or tackler's straight arm on a chest is hand fighting);
        # arm_extended: the ball man's (or a lone man's) straight arm held out ahead or to the side at 0.75 m+, 0.1 s+
        best_ext = (0.0, None)
        for s in ("Left", "Right"):
            sh, el, ha = m.j(s + "Arm"), m.j(s + "ForeArm"), m.j(s + "Hand")
            ln_arm = np.linalg.norm(sh - el, axis=1) + np.linalg.norm(ha - el, axis=1)
            ratio = np.linalg.norm(ha - sh, axis=1) / (ln_arm + 1e-9)
            if float(ratio.max()) > best_ext[0]:
                best_ext = (float(ratio.max()), s[0])
            straight = (ratio >= 0.93) & (ha[:, 2] > 0.75)
            if others and r["role"] in ("carrier", "QB", "receiver"):
                on = np.zeros(m.n, bool)
                who = None
                for x in others:
                    n = min(m.n, x.n)
                    tgt = x.P[:n][:, [JI["Head"], JI["Spine3"], JI["LeftArm"], JI["RightArm"], JI["Neck"], JI["Spine1"]]]
                    d = np.linalg.norm(tgt - ha[:n, None], axis=2).min(1)
                    hit = straight[:n] & (d < 0.35)
                    if hit.sum() > on.sum():
                        who = x.label
                    on[:n] |= hit
                i0, ln = longest_run(on)
                if ln >= 3 and "stiff_arm" not in tg:
                    tg["stiff_arm"] = {"t": r2(m.t(i0)), "arm": s[0], "on": who, "hold_s": r2(ln / HZ)}
            loc_ = np.array([local(m, i, ha[i]) for i in range(m.n)])
            out = straight & ((loc_[:, 0] > 0.2) | (np.abs(loc_[:, 1]) > 0.4))
            i0, ln = longest_run(out)
            if ln >= 3 and "arm_extended" not in tg and (r["role"] == "carrier" or len(M) == 1):
                tg["arm_extended"] = {"t": r2(m.t(i0)), "arm": s[0], "hold_s": r2(ln / HZ)}
        ms["arm_straightest"] = {"ratio": r2(best_ext[0], 3), "arm": best_ext[1]}
        # arm over (swim / club / rip over): a hand over his own head and over the other man's shoulders, near him, 3+
        # frames; men without the ball in a scene without it (a tackler's reach over a carrier is no rush move)
        ballscene = any(recs[x.label]["role"] in ("carrier", "QB", "receiver") or "secures_ball" in recs[x.label]["tags"] or "throw" in recs[x.label]["tags"]
                        or recs[x.label]["hold"]["frac"] > 0.2 for x in M)
        rushscene = cat == "Blocking" or re.search(r"block|dline|(^|_)dl_|rush|pass_?pro|defmove", nm)
        for x in ([] if ballscene or not rushscene else others):
            n = min(m.n, x.n)
            for s in ("LeftHand", "RightHand"):
                ha = m.j(s)[:n]
                over = (ha[:, 2] > m.j("Head")[:n, 2] + 0.05) & (ha[:, 2] > np.maximum(x.j("LeftArm")[:n, 2], x.j("RightArm")[:n, 2]) + 0.15)
                near = np.linalg.norm(ha[:, :2] - x.j("Spine3")[:n, :2], axis=1) < 0.45
                close = np.linalg.norm(m.pel[:n, :2] - x.pel[:n, :2], axis=1) < 1.35
                hit = np.where(over & near & close & (m.pz[:n] > LOW_Z))[0]
                if len(hit) >= 3 and "arm_over" not in tg:
                    tg["arm_over"] = {"t": r2(m.t(int(hit[0]))), "hand": s[0], "over": x.label, "frames": int(len(hit))}
        # beats a man: the other man ahead of him at the start (or first contact), behind him at his end; the side he went by
        for x in others:
            n = min(m.n, x.n)
            if n < 10:
                continue
            k0 = 0
            f0 = m.fdir(k0)
            rel0 = x.pel[k0, :2] - m.pel[k0, :2]
            ahead0 = float(rel0 @ f0)
            if ahead0 < 0.2 or ahead0 > 4.0:
                continue
            relN = x.pel[n - 1, :2] - m.pel[n - 1, :2]
            aheadN = float(relN @ f0)
            own = float((m.pel[n - 1, :2] - m.pel[0, :2]) @ f0)
            near = float(np.min(np.linalg.norm(x.pel[:n, :2] - m.pel[:n, :2], axis=1)))
            # (he does the passing - his own progress is most of the change - and goes by within 1.5 m of the man)
            if aheadN < -0.4 and own >= 0.6 * (ahead0 - aheadN) and near < 1.5:
                # the crossing: where the other man passes his line
                alongs = np.array([float((x.pel[i, :2] - m.pel[i, :2]) @ f0) for i in range(n)])
                ci = int(np.where(alongs < 0)[0][0]) if (alongs < 0).any() else n - 1
                lat = float(f0[0] * (x.pel[ci, 1] - m.pel[ci, 1]) - f0[1] * (x.pel[ci, 0] - m.pel[ci, 0]))
                side = "left" if lat < 0 else "right"  # the man beaten on his right: he went by on the left
                prev = tg.get("beats_man")
                if not prev:
                    tg["beats_man"] = {"t": r2(m.t(ci)), "man": x.label, "side": side, "lateral": r2(-lat), "past": r2(-aheadN)}
        # pancake / stumble / tackled: how a man who goes down went down
        # (forward along his own facing from the first contact - or 1 s before - to frame i)
        def fwd_to(i):
            tc = [first_touch(pairs, M, m, x) for x in others]
            tc = [t for t in tc if t is not None and t <= i]
            a = max(min(tc) if tc else 0, i - int(1.0 * HZ))
            return float((m.pel[i, :2] - m.pel[a, :2]) @ m.fdir(a))

        def lands(i):
            b = min(m.n, i + int(1.0 * HZ))
            lo = i + int(np.argmin(m.pz[i:b])) if b > i else i
            return m.state_at(max(0, lo - 1), lo + 2)[0]
        dn = m.downs()
        ball = r["role"] in ("carrier", "QB", "receiver")
        tackling = r["role"] in ("tackler", "assist") or (len(M) == 1 and cat == "Tackles")
        if dn and "dive" not in tg and not ball and not tackling:
            dfr = dn[0][0]
            if dfr > 0:
                touched = [x.label for x in others if touch_before(pairs, M, m, x, dfr)]
                fwd = fwd_to(dfr)
                st = lands(dfr)
                if touched and st == "on back" and fwd <= 0.3 and not ballscene:
                    tg["pancake"] = {"t": r2(m.t(dfr)), "by": touched, "fwd_before_down": r2(fwd), "lands": st}
                elif fwd > 0.8 and st in ("on front", "on all fours", "on knees", "crouched", "unclear"):
                    tg["stumble"] = {"t": r2(m.t(dfr)), "fwd_before_down": r2(fwd), "lands": st, "ends": r["end_state"], "after_contact": bool(touched)}
        if "stumble" not in tg and "dive" not in tg and not ball and not tackling and "pancake" not in tg:
            # a hand to the turf at 2.5 m/s+, the pelvis not down but 0.3 m+ under where it was in the second before (a lurch)
            hz = np.minimum(m.j("LeftHand")[:, 2], m.j("RightHand")[:, 2])
            touch = (hz < 0.12) & (m.pz > DOWN_Z) & (m.speed > 2.5)
            idx = [i for i in np.where(touch)[0] if m.pz[max(0, i - 30):i + 1].max() - m.pz[i] >= 0.3]
            if len(idx) and m.pz[:max(1, idx[0])].max() > 0.8 and (m.pz[0] > 0.75):
                i = int(idx[0])
                fwd = fwd_to(i)
                if fwd > 0.5 and lands(i) not in ("on back", "sitting", "on side"):
                    tg["stumble"] = {"t": r2(m.t(i)), "fwd_before_down": r2(fwd), "lands": lands(i), "ends": r["end_state"], "recovers": r["end_state"] == "standing",
                                     "after_contact": any(touch_before(pairs, M, m, x, i) for x in others)}
        # whiff: closes on a man at 2 m/s+ and passes within 1.5 m without touching him
        if r["role"] not in ("carrier", "QB", "receiver", "blocker"):
            for x in [y for y in others if recs[y.label]["role"] in ("carrier", "QB", "receiver")]:
                i, k = M.index(m), M.index(x)
                touch, pd, dmin = pairs[(min(i, k), max(i, k))]
                n = len(pd)
                if n < 10 or touch.any():
                    continue
                j = int(np.argmin(pd))
                if pd[j] > 1.5 or j < 3 or j > n - 3:
                    continue
                close = -np.gradient(pd)[max(0, j - 10):j].min() * HZ if j > 0 else 0
                closing = float(np.max(-np.gradient(pd)[max(0, j - 15):j + 1]) * HZ)
                if closing >= 2.0 and pd[-1] > pd[j] + 0.5:
                    tg["whiff"] = {"t": r2(m.t(j)), "on": x.label, "closest": r2(pd[j]), "closest_reach": r2(dmin[j]), "closing_speed": r2(closing, 1)}
                    break
        # backpedal / lateral shuffle (2 m+)
        if r["travel"] and r["travel"] >= 2.0 and r["travel_dir"] is not None:
            d = r["travel_dir"]
            if abs(d) > 135:
                tg["backpedal"] = {"dist": r["travel"]}
            elif 60 <= abs(d) <= 120 and abs(r["turn"] or 0) < 60:
                tg["lateral"] = {"dist": r["travel"], "side": "left" if d > 0 else "right"}
        if r["falls"]:
            tg["goes_down"] = {"t": r["falls"][0], "ends": r["end_state"]}


def first_touch(pairs, M, a, b):
    i, k = M.index(a), M.index(b)
    hit = np.where(pairs[(min(i, k), max(i, k))][0])[0]
    return int(hit[0]) if len(hit) else None


def touch_before(pairs, M, a, b, frame):
    i, k = M.index(a), M.index(b)
    touch = pairs[(min(i, k), max(i, k))][0]
    return bool(touch[:max(1, min(frame + 1, len(touch)))].any())


def longest_run(mask):
    best, cur, start, bs = 0, 0, 0, 0
    for i, v in enumerate(mask):
        if v:
            if cur == 0:
                start = i
            cur += 1
            if cur > best:
                best, bs = cur, start
        else:
            cur = 0
    return bs, best


# ------------------------------------------------------------------ data quality
def quality(m, r, cat, cap):
    fl = r["flags"]
    nm = cap.lower()
    # pops (source rate) and the end snap
    if m.pop[0] > POP_DEV:
        jn = JOINTS[int(m.pop[1])]
        # (the toes / ankles pop 0.3-0.6 m for a frame in ~350 captures - a toe flick, hard to see in play: their own flag)
        k = "root_jump" if jn == "AITrajectory" else "toe_pop" if jn in ("LeftToeBase", "RightToeBase", "LeftFoot", "RightFoot") else "bone_pop"
        fl[k] = {"dev_m": r2(m.pop[0]), "joint": jn, "t": r2(m.pop[2])}
    if m.snap[0] > 0.2:
        fl["end_snap"] = {"dev_m": r2(m.snap[0]), "joint": JOINTS[int(m.snap[1])], "t": r2(m.snap[2])}
    # ground penetration
    body = m.P[:, 1:JI["LeftFootball"], 2]  # (not the root, not the ball sockets: they sit off the hand)
    low = body.min()
    if low < -0.10:
        i, j = np.unravel_index(int(np.argmin(body)), body.shape)
        fl["below_ground"] = {"z": r2(low), "joint": JOINTS[j + 1], "t": r2(m.t(i))}
    # foot slide while upright: a planted foot (lowest point under 0.06 m over its stretch) moving 0.15 m+
    # (planted: toe and ankle both at their lowest + 2-3 cm, 6+ frames, upright; a slide: 0.3 m+ over the plant at 0.8 m/s+)
    for s in ("Left", "Right"):
        toe = m.j(s + "ToeBase")
        ank = m.j(s + "Foot")
        planted = (toe[:, 2] < float(toe[:, 2].min()) + 0.02) & (ank[:, 2] < float(ank[:, 2].min()) + 0.03) & (m.pz > 0.7)
        i = 0
        worst = (0.0, 0)
        while i < m.n:
            if planted[i]:
                k = i
                while k + 1 < m.n and planted[k + 1]:
                    k += 1
                if k - i >= 5:
                    d = float(np.linalg.norm(toe[k, :2] - toe[i, :2]))
                    if d / ((k - i) / HZ) >= 0.8 and d > worst[0]:
                        worst = (d, i)
                i = k + 1
            else:
                i += 1
        if worst[0] > 0.30:
            fl.setdefault("foot_slide", {})[s[0]] = {"m": r2(worst[0]), "t": r2(m.t(worst[1]))}
    # truncated: ends mid-fall or in the air
    if m.n >= 4:
        vz = (m.pz[-1] - m.pz[-4]) / (3 / HZ)
        if vz < -1.0:
            fl["truncated"] = {"why": "ends mid-fall", "pelvis_vz": r2(vz, 1)}
        elif m.footL[-1] > 0.25 and m.footR[-1] > 0.25 and m.pz[-1] > 0.7:
            fl["truncated"] = {"why": "ends with both feet off the turf"}
    if m.n < 6:
        fl["very_short"] = {"frames": m.n}
    # the index's events against the motion
    idx = m.idx
    tg = r["tags"]
    if "throw" in tg and idx.get("release") is not None:
        d = idx["release"] - tg["throw"]["t"] * HZ
        if abs(d) > 5:
            fl["release_off"] = {"index_s": r2(idx["release"] / HZ), "measured_s": tg["throw"]["t"], "hand": tg["throw"]["hand"]}
    if "kick" in tg and idx.get("contact") is not None:
        d = idx["contact"] - tg["kick"]["t"] * HZ
        if abs(d) > 4:
            fl["contact_off"] = {"index_s": r2(idx["contact"] / HZ), "measured_s": tg["kick"]["t"], "foot": tg["kick"]["foot"]}
    if idx.get("release") is not None and m.n > 6 and idx["release"] >= m.n - 3 and "throw" in tg:
        fl["release_at_end"] = {"index_s": r2(idx["release"] / HZ), "len": r2(m.n / HZ)}
    # loops
    if cat in ("Locomotion", "PrePlay", "PostPlay", "Poses") or any(t in nm for t in ("loop", "cycle", "idle", "fidget")):
        a, b = 0, m.n - 1

        def pose(i):
            f = m.fdir(i)
            g = m.P[i, 1:] - np.array([m.pel[i, 0], m.pel[i, 1], 0.0])
            return np.stack([g[:, :2] @ f, f[0] * g[:, 1] - f[1] * g[:, 0], g[:, 2]], axis=1)
        pd = float(np.linalg.norm(pose(a) - pose(b), axis=1).mean()) if m.n > 2 else 0.0
        vd = float(np.linalg.norm(rot(m.vel[a], -m.face[a]) - rot(m.vel[b], -m.face[b]))) if m.n > 2 else 0.0
        r["loop"] = {"pose_diff_m": r2(pd, 3), "vel_diff": r2(vd), "clean": bool(pd < 0.05 and vd < 0.5)}


def rot(v, deg):
    a = math.radians(deg)
    return np.array([v[0] * math.cos(a) - v[1] * math.sin(a), v[0] * math.sin(a) + v[1] * math.cos(a)])


# ------------------------------------------------------------------ words
def side_word(d):
    if d is None:
        return ""
    a = abs(d)
    if a <= 30:
        return "forward"
    if a >= 150:
        return "backward"
    if 60 <= a <= 120:
        return "to his left" if d > 0 else "to his right"
    return ("forward" if a < 90 else "back") + (" and left" if d > 0 else " and right")


def describe(cap, rec):
    """auto_title / auto_desc from the measures only."""
    cat = rec["category"]
    men = rec["men"]
    L = sorted(men)
    role = lambda k: men[k]["role"]
    tagged = lambda t: [k for k in L if t in men[k]["tags"]]
    parts = []
    title = None

    def who(k):
        return "the %s (%s)" % (role(k), k) if len(L) > 1 else "he"

    sp = tagged("spin")
    ao = tagged("arm_over")
    bm = tagged("beats_man")
    ballm = [k for k in L if role(k) in ("carrier", "QB", "receiver")]
    tk = [k for k in L if role(k) in ("tackler", "assist")]
    if ballm and tk and len(L) > 1:
        c = ballm[0]
        t = [k for k in tk if role(k) == "tackler"] or tk
        b = men[t[0]].get("from_bearing")
        frm = "" if b is None else " from the front" if abs(b) <= 45 else " from behind" if abs(b) >= 135 else " from his left" if b > 0 else " from his right"
        how = " with a dive" if "dive" in men[t[0]]["tags"] else ""
        mv = [x for x in ("spin", "juke", "stiff_arm", "arm_extended", "hurdle", "cut") if x in men[c]["tags"]]
        kind = "Sack" if role(c) == "QB" or "sack" in cap.lower() else "Tackle"
        if men[c]["falls"]:
            title = "%s: the %s is brought down at %.1f s by the %s%s%s%s" % (kind, role(c), men[c]["falls"][0], role(t[0]), frm, how,
                                                                       ", gets back up" if men[c]["end_state"] == "standing" else ", ends %s" % men[c]["end_state"])
        else:
            title = "Broken tackle: the %s %s and stays up against the %s%s" % (role(c), mv[0].replace("_", " ") if mv else "takes the hit", role(t[0]), frm)
    elif ballm and any(role(k) == "defender" for k in L) and "secures_ball" in men[ballm[0]]["tags"]:
        c = ballm[0]
        dk = [k for k in L if role(k) == "defender"][0]
        title = "Contested catch: the %s secures the ball at %.1f s, the defender %s" % (role(c), men[c]["tags"]["secures_ball"]["t"],
                                                                                    "stays up" if men[dk]["end_state"] == "standing" else "ends %s" % men[dk]["end_state"])
    elif (sp or ao) and not ballm:
        k = (sp or ao)[0]
        mv = "Spin move" if sp else "Arm-over move"
        b = men[k]["tags"].get("beats_man")
        if b:
            title = "%s: %s beats %s to his %s" % (mv, role(k), role(b["man"]) if b["man"] in men else "his man", b["side"])
        elif len(L) > 1:
            title = "%s by the %s, does not get past" % (mv, role(k))
        else:
            title = "%s, %s" % (mv, men[k]["tags"]["spin"]["dir"] if sp else "one man")
    elif sp or ao:
        k = (sp or ao)[0]
        if sp:
            t_ = men[k]["tags"]["spin"]
            net = (men[k].get("measures") or {}).get("net_lateral_m") or 0.0
            title = "Spin: the %s turns %d deg %s%s" % (role(k), abs(t_["turn"]), "clockwise" if t_["turn"] < 0 else "counter-clockwise",
                                                     ", ends %.1f m to his %s" % (abs(net), t_["side"]) if t_.get("side") else ", keeps his line")
        else:
            title = "Arm-over move by the %s" % role(k)
    elif tagged("pancake"):
        k = tagged("pancake")[0]
        title = "Pancake: the %s is driven back onto his back" % role(k)
    elif tagged("whiff"):
        k = tagged("whiff")[0]
        w = men[k]["tags"]["whiff"]
        title = "Missed tackle: the %s closes on the %s and misses (%.1f m)" % (role(k), role(w["on"]) if w["on"] in men else "man", w["closest"])
    elif tagged("stiff_arm"):
        k = tagged("stiff_arm")[0]
        title = "Stiff arm: the %s straight-arms the %s" % (role(k), role(men[k]["tags"]["stiff_arm"]["on"]) if men[k]["tags"]["stiff_arm"]["on"] in men else "man")
    elif tagged("hurdle"):
        title = "Hurdle at %.1f m/s" % men[tagged("hurdle")[0]]["tags"]["hurdle"]["speed"]
    elif tagged("dive"):
        k = tagged("dive")[0]
        title = "Dive by the %s%s" % (role(k), ", lands %s" % men[k]["end_state"] if men[k]["end_state"] != "standing" else "")
    elif tagged("throw"):
        k = tagged("throw")[0]
        r = men[k]
        mv = "on the move %s" % side_word(r["travel_dir"]) if r["travel"] and r["travel"] > 1.5 else "from a set stance"
        title = "Throw %s (%s hand)" % (mv, "right" if r["tags"]["throw"]["hand"] == "R" else "left")
    elif tagged("kick"):
        k = tagged("kick")[0]
        title = "Kick (%s foot), %s" % ("right" if men[k]["tags"]["kick"]["foot"] == "R" else "left", "with a run-up" if (men[k]["travel"] or 0) > 1.5 else "standing")
    elif tagged("stumble"):
        k = tagged("stumble")[0]
        s = men[k]["tags"]["stumble"]
        lands = s.get("lands", s["ends"])
        title = "Stumble: the %s lurches forward %.1f m%s%s" % (role(k), s["fwd_before_down"], ", goes %s" % lands.replace("on ", "onto ") if lands != "standing" else "",
                                                            ", ends %s" % s["ends"] if s["ends"] != lands else "")
    elif tagged("secures_ball") and cat in ("Catching", "Kicking"):
        k = tagged("secures_ball")[0]
        r = men[k]
        h = r["tags"]["secures_ball"]
        mv = "running" if (r["peak_speed"] or 0) > 3 else "on the move" if (r["travel"] or 0) > 1 else "standing"
        title = "Catch %s, ball secured at %.2f s" % (mv, h["t"])
    elif tagged("juke") or tagged("cut"):
        k = (tagged("juke") or tagged("cut"))[0]
        t = men[k]["tags"].get("juke") or men[k]["tags"]["cut"]
        if "juke" in men[k]["tags"]:
            title = "Juke to his %s at %.1f m/s (%.1f m/s sideways)" % (t["side"], t["speed"], t["lateral_speed"])
        else:
            title = "Cut to his %s at %.1f m/s (path turns %d deg)" % (t["side"], t["speed"], abs(t["path_turn"]))
    if cat == "Additive":
        title = "Additive layer (offsets on another clip, not a whole-body motion)"
    elif cat == "Poses" or (rec.get("len") or 0) < 0.2:
        title = "Single pose: %s" % men[L[0]]["end_state"]
    if not title:
        k = L[0]
        r = men[k]
        st = r["end_state"]
        if r.get("starts_down") and st == "standing":
            title = "Gets up from the turf"
        elif r["falls"] and len(L) == 1:
            title = "Goes down, ends %s" % st if st != "standing" else "Goes down and gets back up"
        elif (r["travel"] or 0) >= 1.0:
            sp_ = r["peak_speed"] or 0
            gait = "sprint" if sp_ > 6.5 else "run" if sp_ > 4.0 else "jog" if sp_ > 2.0 else "walk"
            title = "%s %s %.1f m" % (gait.capitalize(), side_word(r["travel_dir"]), r["travel"])
            if abs(r["turn"] or 0) >= 45:
                title += ", turns %d deg %s" % (abs(r["turn"]), "left" if r["turn"] > 0 else "right")
        elif abs(r["turn"] or 0) >= 45:
            title = "Turns %d deg %s in place" % (abs(r["turn"]), "left" if r["turn"] > 0 else "right")
        else:
            title = "In place, ends %s" % st
        if len(L) > 1:
            title = "%d men: %s" % (len(L), title[0].lower() + title[1:])
    # the description: who does what, how each ends
    for k in L:
        r = men[k]
        bits = []
        if (r["travel"] or 0) >= 0.5:
            bits.append("moves %.1f m %s" % (r["travel"], side_word(r["travel_dir"])))
        if abs(r["turn"] or 0) >= 45:
            bits.append("turns %d deg %s" % (abs(r["turn"]), "left" if r["turn"] > 0 else "right"))
        for t in ("spin", "arm_over", "juke", "cut", "stiff_arm", "arm_extended", "leap", "hurdle", "dive", "pancake", "stumble", "whiff", "throw", "kick", "secures_ball", "beats_man"):
            if t in r["tags"]:
                v = r["tags"][t]
                word = {"secures_ball": "secures the ball", "beats_man": "gets past %s on his %s" % (v.get("man"), v.get("side")), "arm_extended": "holds an arm out straight",
                        "stiff_arm": "stiff-arms %s" % v.get("on"), "whiff": "misses %s" % v.get("on"), "arm_over": "arm over %s" % v.get("over")}.get(t, t.replace("_", " "))
                bits.append("%s at %.2f s" % (word, v["t"]) if v.get("t") is not None else word)
        if r["falls"]:
            bits.append("down at %.2f s" % r["falls"][0])
        if r["getups"]:
            bits.append("up at %.2f s" % r["getups"][-1])
        bits.append("ends %s" % r["end_state"])
        parts.append("%s (%s): %s." % (k, r["role"], ", ".join(bits)))
    desc = " ".join(parts)
    if rec.get("first_contact") is not None:
        desc = "First contact at %.2f s. " % rec["first_contact"] + desc
    return title, desc


# ------------------------------------------------------------------ review
NAME_CHECKS = [  # (name tokens, tag(s) the motion should show, what)
    (("spin",), ("spin",), "named a spin, no spin in the motion"),
    (("pancake",), ("pancake",), "named a pancake, nobody is driven back onto his back"),
    (("hurdle",), ("hurdle", "leap"), "named a hurdle, nobody leaves the turf with both feet"),
    (("stiffarm", "stiff_arm"), ("stiff_arm", "arm_extended"), "named a stiff arm, no straight arm in the motion"),
    (("juke",), ("juke", "cut"), "named a juke, no sharp change of direction at speed"),
    (("whiff", "misstackle", "miss_tackle", "missed"), ("whiff", "dive", "goes_down"), "named a miss, nobody misses or lunges"),
    (("dive",), ("dive",), "named a dive, no dive in the motion"),
    (("hurdle", "leap"), ("leap", "hurdle", "dive"), None),
]


def review(cap, rec, cat, load_any, played_any, via_all):
    reasons = []
    nm = cap.lower()
    men = rec["men"]
    alltags = set(t for r in men.values() for t in r["tags"])
    run_play = any(set(x.get("from", [])) & {"handoffs", "pafakes", "tosses"} for x in (r.get("named_role") or {} for r in men.values()))
    # (a defender's reaction to a move - Def_Fakeout_from_Hurdle - names the other man's move)
    other_move = bool(re.search(r"^def_|fakeout|_from_|react|_vs_", nm)) or (cat == "Tackles" and len(men) == 1)
    static = all((r.get("path_len") or 0) < 0.15 and (r.get("motion") or 0) < 0.05 for r in men.values())
    for toks, need, what in NAME_CHECKS:
        if run_play and "dive" in toks:
            continue  # (a "Dive" run play's handoff)
        if other_move and len(men) == 1 and not any(t in toks for t in ("whiff", "misstackle", "dive")):
            continue  # (the move named is the other man's: Spin_Left_Tackle_D1 is the tackler's side of a spin)
        if static:
            continue  # (a held pose: BC_StiffArm_Prep)
        if what and any(t in nm for t in toks) and not (alltags & set(need)):
            if "juke" in toks:
                # (the pack's jukes are mostly gentle: a named juke is contradicted only by a run with no sideways speed
                # to speak of and no change of line - else its numbers are in measures.lateral for the reviewer)
                lt = [x.get("measures", {}).get("lateral", {}) for x in men.values()]
                pk = max([max(x.get("peak_left_ms", 0), x.get("peak_right_ms", 0)) for x in lt] or [0])
                net = max([abs(x.get("net_m", 0) or 0) for x in lt] or [0])
                if pk >= 1.0 or net >= 0.5:
                    continue
                what = "named a juke, but his sideways speed peaks at %.1f m/s and he ends %.1f m off his line" % (pk, net)
            elif "spin" in toks:
                sp_ = [x.get("measures", {}).get("spin", {}) for x in men.values()]
                big = max(sp_, key=lambda x: abs(x.get("hips_turn") or 0)) if sp_ else {}
                what = "named a spin, the most his hips turn is %d deg in %.1f s (shoulders %d, path turns %d)" % (
                    abs(big.get("hips_turn") or 0), big.get("over_s") or 0, abs(big.get("shoulders_turn") or 0), big.get("path_turn") or 0)
            elif "dive" in toks:
                dv = [x.get("measures", {}).get("dive") for x in men.values() if x.get("measures", {}).get("dive")]
                if dv:
                    d0 = dv[0]
                    what = "named a dive; his fall: %.1f m/s, head %.2f m from the pelvis across the ground and %.2f m above it%s" % (
                        d0["speed"], d0["head_ahead"], d0["head_over_pelvis"], ", after contact" if d0["contact_first"] else "")
                else:
                    what = "named a dive, but nobody goes down"
            elif "hurdle" in toks:
                ar = [x.get("measures", {}).get("air", {}) for x in men.values()]
                what = "named a hurdle, his lower foot gets at most %.2f m off the turf" % max([x.get("lower_foot_max") or 0 for x in ar] or [0])
            elif "stiffarm" in toks:
                continue  # (the straight-arm test cannot be made reliable from the joints: numbers in measures.arm_straightest)
            reasons.append("name vs motion: " + what)
    if "pancake" in alltags and "pancake" not in nm and cat == "Blocking":
        pass
    if cat == "Tackles" and "tackle" in nm and not any(t in nm for t in ("whiff", "miss", "broken", "brkn", "break", "block", "stand", "held", "hold")) and len(men) > 1 and not any(r["falls"] for r in men.values()):
        reasons.append("name vs motion: a tackle where nobody goes down")
    if any(t in nm for t in ("getup", "get_up")) and not any(r.get("rises") for r in men.values()):
        reasons.append("name vs motion: a get-up where nobody rises from the turf")
    # direction words / D-codes on solo movers
    if len(men) == 1:
        r = list(men.values())[0]
        m = re.search(r"_d([1-8])(?![0-9])", nm)
        movename = cat == "Locomotion" or re.search(r"loco|_run_|_jog|_walk|sprint|scramble|shuffle|strafe|backpedal", nm)
        if m and movename and not re.search(r"pass|throw|catch|tackle|stand_to|turn", nm) and (r["travel"] or 0) >= 1.5 and r["travel_dir"] is not None and "to_d" not in nm and "stand_to" not in nm:
            want = DCODE[int(m.group(1))]
            # (not a review reason: the pack's D-codes are not his own bearing - measured over the single-D solo runs,
            # D3 runs go -13 to -36 deg, D4 -42 to -111, the BLOS D5 ones forward. travel_dir has the number.)
            pass
        # (a named side is where he ends up across his first facing - the pack's meaning, measured: its Left spins and
        # jukes end to his left, the spins turning clockwise to get there; checked only when he ends 0.5 m+ off his line)
        net = (r.get("measures") or {}).get("net_lateral_m") or 0.0
        if (re.search(r"spin|juke", nm)) and abs(net) >= 0.5 and not other_move and not static:
            said = "left" if re.search(r"left|_l_|lt_|_lt", nm) else "right" if re.search(r"right|_r_|rt_|_rt", nm) else None
            got = "left" if net > 0 else "right"
            if said and said != got:
                reasons.append("name vs motion: named %s, he ends %.1f m to his %s" % (said, abs(net), got))
    # rush wins: the side
    for r in men.values():
        b = r["tags"].get("beats_man")
        if b and cat == "Blocking" and r["role"] in ("rusher", "defender"):
            said = "left" if "left" in nm else "right" if "right" in nm else None
            if said and said != b["side"]:
                reasons.append("name vs motion: named %s, the rusher gets past on his %s" % (said, b["side"]))
    # the sim's tables against the motion
    seen = set()
    for k, r in sorted(men.items()):
        for tb in r.get("sim_tables", []):
            if tb["table"] == "BlockCaps.h" and not tb.get("mirrored"):
                if tb["kind"] in ("RunPancake", "PassPancake") and "pancake" not in alltags and ("pk", tb["cap"]) not in seen:
                    seen.add(("pk", tb["cap"]))
                    st = [x for x in men.values() if "stumble" in x["tags"]]
                    reasons.append("table vs motion: BlockCaps files it as %s (pick %d) but nobody is driven onto his back%s" % (
                        tb["kind"], tb["pick"], " - a man stumbles forward %.1f m instead" % st[0]["tags"]["stumble"]["fwd_before_down"] if st else ""))
                if tb["role"] == "defender" and tb["move"] == "Spin" and "spin" not in r["tags"] and ("sp", tb["cap"]) not in seen:
                    seen.add(("sp", tb["cap"]))
                    reasons.append("table vs motion: BlockCaps reads a spin, this reading does not")
            if tb["table"] == "TackleCaps.h" and tb["role"] == "carrier" and tb.get("loaded") and ("tk", tb["cap"]) not in seen:
                seen.add(("tk", tb["cap"]))
                if tb["kind"] in ("Tackle", "Sack", "Gang") and not r["falls"]:
                    reasons.append("table vs motion: TackleCaps files it as a %s but the carrier (%s) never goes down" % (tb["kind"].lower(), k))
                if tb["kind"] == "Broken" and r["falls"] and r["end_state"] != "standing":
                    reasons.append("table vs motion: TackleCaps files it as a broken tackle but the carrier (%s) ends %s" % (k, r["end_state"]))
    if rec.get("swapped"):
        reasons.extend("role swap: " + s for s in rec["swapped"])
    # geometry the name does not mention
    NAMEW = {"spin": ("spin",), "arm_over": ("swim", "club", "rip", "armover", "arm_over", "swipe"), "hurdle": ("hurdle", "leap", "jump"),
             "dive": ("dive", "layout", "lunge", "diving", "slide"), "stiff_arm": ("stiff",), "pancake": ("pancake", "impact", "big", "loss"),
             "whiff": ("whiff", "miss"), "juke": ("juke", "cut", "skill"), "leap": ("leap", "jump", "hurdle", "high")}
    for t, words in NAMEW.items():
        if t in ("juke", "leap", "stiff_arm", "dive"):
            continue  # (tags kept, not review reasons: ball carriers' sideways bursts, jumps and straight arms are everywhere)
        if t in alltags and not any(w in nm for w in words):
            if t in ("leap",) and cat in ("Celebrations",):
                continue
            reasons.append("tag the name does not mention: " + t.replace("_", " "))
    # quality
    for k, r in sorted(men.items()):
        for f, v in r["flags"].items():
            if f in ("foot_slide",) and cat in ("GetUps", "Injuries"):
                continue
            if f in ("end_snap", "toe_pop"):
                continue
            if f == "very_short" and cat in ("Poses", "Additive"):
                continue  # (a pose is one frame)  # (common to the pack's captures and hard to see in play - kept in the flags only)
            reasons.append("quality: %s %s" % (k, f.replace("_", " ")))
        if r["end_state"] == "unclear":
            reasons.append("ambiguous end state: %s" % k)
    if rec.get("duplicate_of"):
        reasons.append("near-duplicate of %s" % rec["duplicate_of"])
    if load_any and not played_any:
        fam_user = any(v.split(":", 1)[1] in USER_ONLY for v in via_all if v.startswith("timed:"))
        reasons.append("loaded, never played in the 14 CPU games%s" % (" (a user-move family: expected)" if fam_user else ""))
    return reasons


# ------------------------------------------------------------------ duplicates
def duplicates(sigs, meta):
    """captures with near-identical pelvis / hand paths (and mirror images): groups"""
    by = collections.defaultdict(list)
    for cap, s in sigs.items():
        cat, n, ln = meta[cap]
        by[(cat, n)].append((ln, cap))
    parent = {}

    def find(x):
        while parent.get(x, x) != x:
            x = parent[x]
        return x
    kinds = {}
    for (cat, n), L in by.items():
        L.sort()
        for i in range(len(L)):
            li, ci = L[i]
            si = sigs[ci]
            for j in range(i + 1, len(L)):
                lj, cj = L[j]
                if lj > li * 1.06 + 0.05:
                    break
                sj = sigs[cj]
                if sj.shape != si.shape:
                    continue
                d = float(np.sqrt(((si - sj) ** 2).sum(1).mean()))
                kind = None
                if d < DUP_D:
                    kind = "same"
                else:
                    mi = sj.copy()
                    mi[:, 1] *= -1
                    # (hands swap in a mirror: the signature's rows are per man [hips, left, right] x 24)
                    k = mi.reshape(-1, len(SIG_JOINTS), 24, 3)
                    k = k[:, [0, 2, 1, 3, 5, 4]].reshape(-1, 3)
                    dm = float(np.sqrt(((si - k) ** 2).sum(1).mean()))
                    if dm < DUP_D:
                        kind = "mirror"
                if kind:
                    kinds[(ci, cj)] = (kind, d)
                    a, b = find(ci), find(cj)
                    if a != b:
                        parent[b] = a
    groups = collections.defaultdict(list)
    for x in set(c for p in kinds for c in p):
        groups[find(x)].append(x)
    return [sorted(g) for g in groups.values() if len(g) > 1], kinds


# ------------------------------------------------------------------ main
def capture_of(asset):
    m = re.match(r"^A_TAG_Pack_(.*?)(__(P\d+).*)?$", asset)
    base = m.group(1)
    label = (m.group(2) or "__P01")[2:]
    return base, label


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--data", default=PROJ)
    ap.add_argument("--bvh", default=os.environ.get("TAG_MOCAP_BVH", r"D:\MaddenRef\MocapPack\BVH"))
    ap.add_argument("--cache", default=os.path.join(LOCAL, "TAGCatalog", "cache"))
    ap.add_argument("--out", default=os.path.join(HERE, "catalog"))
    ap.add_argument("--played", default=os.path.join(HERE, "catalog", "played.json"))
    ap.add_argument("--runs", default=os.path.join(LOCAL, "TAGAnim", "s6b_*", "run.log"))
    ap.add_argument("--jobs", type=int, default=4)
    ap.add_argument("--category", default="")
    ap.add_argument("--names", default="")
    ap.add_argument("--merge-only", action="store_true", help="measure nothing: merge the reviewers' verdicts (catalog/review/*.json) into the "
                    "category files and rewrite summary.md")
    a = ap.parse_args()
    a.jobs = max(1, min(4, a.jobs))
    t0 = time.time()
    if a.merge_only:
        merge_only(a.out, t0)
        return
    PACK = os.path.join(a.data, "Content", "TAG", "AnimH", "Pack")
    RAW = os.path.join(a.data, "RawArt", "Anim", "PackHero")
    index = json.load(open(os.path.join(PACK, "pack_index.json"), encoding="utf-8"))
    side = {}
    for p in glob.glob(os.path.join(RAW, "*", "A_TAG_Pack_*.json")):
        side[os.path.basename(p)[:-5]] = p
    import catalog_load as CL
    via, linfo = CL.load_sets(index, runs_glob=a.runs)
    drawn = linfo["drawn"]
    played = {}
    if os.path.exists(a.played):
        played = json.load(open(a.played, encoding="utf-8"))["assets"]
    # captures
    caps = collections.OrderedDict()
    for asset in sorted(index):
        e = index[asset]
        base, label = capture_of(asset)
        c = caps.setdefault((e["cat"], base), {"men": {}, "mirrors": {}})
        if asset.endswith("_MIR"):
            c["mirrors"][label[:-4] if label.endswith("_MIR") else label] = asset
        else:
            c["men"][label] = asset
    print("%d assets, %d captures (%.0f s)" % (len(index), len(caps), time.time() - t0), flush=True)
    want_cat = set(x for x in a.category.split(",") if x)
    want_names = set(x for x in a.names.split(",") if x)
    jobs = []
    sides = {}
    for (cat, base), c in caps.items():
        if want_cat and cat not in want_cat:
            continue
        if want_names and base not in want_names:
            continue
        men = []
        for label, asset in sorted(c["men"].items()):
            j = json.load(open(side[asset])) if asset in side else None
            sides[asset] = j
            if not j:
                continue
            s = j["source"]
            bvh = os.path.join(a.bvh, cat, s["src"] + ".bvh")
            ix = index[asset]
            men.append((label, asset, bvh, int(s["frames_out"]), {k: ix.get(k) for k in ("release", "contact", "hit", "onset", "pelvis_min", "hands_up")}))
        named = {m[1]: linfo["named"][m[1]] for m in men if m[1] in linfo["named"]}
        bi = {m[1]: linfo["block"][m[1]] for m in men if m[1] in linfo["block"]}
        ti = {m[1]: linfo["tackle"][m[1]] for m in men if m[1] in linfo["tackle"]}
        jobs.append((cat, base, men, a.cache, named, bi, ti))
        for asset in c["mirrors"].values():
            if asset in side:
                sides[asset] = json.load(open(side[asset]))
    print("%d captures to measure (%d workers)" % (len(jobs), a.jobs), flush=True)
    results = {}
    sigs = {}
    if a.jobs > 1:
        import multiprocessing as mp
        with mp.Pool(a.jobs) as pool:
            for k, (cap, rec, sig) in enumerate(pool.imap_unordered(measure, jobs, chunksize=4)):
                results[(rec["category"], cap)] = rec
                if sig is not None:
                    sigs[(rec["category"], cap)] = sig
                if (k + 1) % 500 == 0:
                    print("  %d / %d (%.0f s)" % (k + 1, len(jobs), time.time() - t0), flush=True)
    else:
        for jb in jobs:
            cap, rec, sig = measure(jb)
            results[(rec["category"], cap)] = rec
            if sig is not None:
                sigs[(rec["category"], cap)] = sig
    print("measured in %.0f s" % (time.time() - t0), flush=True)
    # signatures: merged with the last full run's (a partial run still finds its duplicates among all)
    sig_path = os.path.join(os.path.dirname(a.cache), "signatures.npz")
    allsig = {}
    if os.path.exists(sig_path):
        z = np.load(sig_path, allow_pickle=True)
        allsig = dict(z["sigs"].item())
    for k, v in sigs.items():
        allsig["%s|%s" % k] = v
    os.makedirs(os.path.dirname(sig_path), exist_ok=True)
    np.savez(sig_path, sigs=np.array(allsig, dtype=object))
    meta = {}
    for k, v in allsig.items():
        cat, cap = k.split("|", 1)
        meta[k] = (cat, v.shape[0], len_of(caps, index, cat, cap))
    groups, kinds = duplicates(allsig, meta)
    dup_of = {}
    for g in groups:
        for x in g:
            dup_of[x] = [y.split("|", 1)[1] for y in g if y != x]
    # records: load / played / review
    for (cat, cap), rec in results.items():
        c = caps[(cat, cap)]
        load_any = False
        played_any = 0
        via_all = set()
        prio_pick = False
        for label, r in rec["men"].items():
            asset = r["asset"]
            v = via.get(asset, [])
            r["loaded"] = bool(v)
            r["load_via"] = v
            # (a catch the game starts at the index's release less a lead: a release on the clip's end snap starts it there)
            rel = r["index"].get("release")
            if rel is not None and rel >= r["len"] - 0.1 and any(x.startswith(("timed:PackCatch", "timed:PackSwat", "timed:PackIntCatch", "timed:PackKickCatch")) for x in v):
                r["flags"]["release_at_end"] = {"index_s": rel, "len": r["len"], "family": [x[6:] for x in v if x.startswith("timed:")]}
            fam_only = v and all(x.startswith("family:") for x in v)
            if fam_only:
                r["family_drawn_in_test_seeds"] = drawn.get(asset, 0)
            pl = played.get(asset)
            r["played"] = pl["plays"] if pl else 0
            r["positions_seen"] = pl["pos"] if pl else {}
            if pl:
                r["play_modes"] = pl["modes"]
            load_any |= bool(v)
            played_any += r["played"]
            via_all |= set(v)
            prio_pick |= any(x.startswith(PICKER_SRC) for x in v)
        mir = {}
        for label, asset in sorted(c["mirrors"].items()):
            j = sides.get(asset) or {}
            src = j.get("mirror_of")
            ok = bool(src) and src in c["men"].values() and sides.get(src) and j.get("source", {}).get("frames_out") == sides[src]["source"]["frames_out"]
            pl = played.get(asset)
            mir[label] = {"asset": asset, "mirror_of": src, "check_ok": bool(ok), "loaded": bool(via.get(asset)), "load_via": via.get(asset, []),
                          "played": pl["plays"] if pl else 0}
            load_any |= bool(via.get(asset))
            prio_pick |= any(x.startswith(PICKER_SRC) for x in via.get(asset, []))
            played_any += mir[label]["played"]
        if mir:
            rec["mirrors"] = mir
        rec["loaded"] = load_any
        rec["played"] = played_any
        key = "%s|%s" % (cat, cap)
        if key in dup_of:
            rec["duplicate_of"] = dup_of[key]
            rec["duplicate_kind"] = sorted({kinds.get((key, "%s|%s" % (cat, o)), kinds.get(("%s|%s" % (cat, o), key), ("?", 0)))[0] for o in dup_of[key]})
        t, d = describe(cap, rec)
        rec["auto_title"], rec["auto_desc"] = t, d
        rs = review(cap, rec, cat, load_any, played_any, via_all)
        rec["review"] = rs
        substantive = [x for x in rs if not x.startswith("loaded, never played")]
        if not rs:
            rec["priority"] = None
        elif load_any and prio_pick and substantive:
            rec["priority"] = "high"
        elif load_any:
            rec["priority"] = "medium"
        else:
            rec["priority"] = "low"
    # write (merge into the existing category files on a partial run), the reviewers' verdicts merged in
    os.makedirs(a.out, exist_ok=True)
    reviews, problems = load_reviews(a.out)
    for x in problems:
        print("  review: " + x)
    bycat = collections.defaultdict(dict)
    for (cat, cap), rec in results.items():
        bycat[cat][cap] = rec
    for cat, recs in bycat.items():
        p = os.path.join(a.out, cat + ".json")
        old = {}
        if (want_cat or want_names) and os.path.exists(p):
            old = json.load(open(p, encoding="utf-8"))
        old.update(recs)
        # (a partial run re-reads the duplicate groups for the records it did not measure)
        for cap, rec in old.items():
            key = "%s|%s" % (cat, cap)
            if cap not in recs and key in dup_of:
                rec["duplicate_of"] = dup_of[key]
        apply_reviews(cat, old, reviews)
        with open(p, "w", encoding="utf-8") as f:
            json.dump(dict(sorted(old.items())), f, indent=1, ensure_ascii=False)
    write_summary(a.out, groups, caps, linfo, via, played, time.time() - t0)
    print("done in %.0f s" % (time.time() - t0))


VERDICTS = ("usable", "mislabelled", "roles-swapped", "unusable", "duplicate")
REVIEW_FIELDS = ("title", "desc", "verdict", "use", "notes", "detector_wrong")


def load_reviews(out):
    """The reviewers' verdicts: Tools/Anim/catalog/review/<batch>.json. A file holds {"verdicts": {...}} keyed by capture
    (or "Category/capture"), or {"items": [{"capture", "category", <fields>}]} (a filled-in batch file from
    catalog_review.py). -> ({(category or None, capture): result}, [problems])"""
    res, problems = {}, []
    for p in sorted(glob.glob(os.path.join(out, "review", "*.json"))):
        batch = os.path.basename(p)[:-5]
        try:
            j = json.load(open(p, encoding="utf-8"))
        except Exception as e:
            problems.append("%s: unreadable (%s)" % (batch, str(e)[:80]))
            continue
        rows = []
        if isinstance(j, dict) and isinstance(j.get("verdicts"), dict):
            for k, v in j["verdicts"].items():
                cat, cap = (k.split("/", 1) if "/" in k else (None, k))
                rows.append((cat, cap, v))
        items = j.get("items") if isinstance(j, dict) else j if isinstance(j, list) else None
        for it in items or []:
            if not isinstance(it, dict) or "capture" not in it:
                continue
            v = it.get("result") if isinstance(it.get("result"), dict) else it
            rows.append((it.get("category"), it["capture"], v))
        for cat, cap, v in rows:
            if not isinstance(v, dict) or not (v.get("verdict") or v.get("title") or v.get("desc")):
                continue  # (not filled in yet)
            r = {k: v.get(k) for k in REVIEW_FIELDS if v.get(k) not in (None, "", [])}
            if r.get("verdict") not in VERDICTS:
                problems.append("%s: %s has verdict %r (one of %s)" % (batch, cap, r.get("verdict"), ", ".join(VERDICTS)))
            if isinstance(r.get("detector_wrong"), str):
                r["detector_wrong"] = [r["detector_wrong"]]
            r["batch"] = batch
            res[(cat, cap)] = r
    return res, problems


def apply_reviews(cat, recs, reviews):
    for cap, rec in recs.items():
        rec.pop("review_result", None)
        r = reviews.get((cat, cap)) or reviews.get((None, cap))
        if r:
            rec["review_result"] = r


def merge_only(out, t0):
    reviews, problems = load_reviews(out)
    for x in problems:
        print("  review: " + x)
    n = 0
    for cat in CATS:
        p = os.path.join(out, cat + ".json")
        if not os.path.exists(p):
            continue
        recs = json.load(open(p, encoding="utf-8"))
        apply_reviews(cat, recs, reviews)
        n += sum(1 for r in recs.values() if "review_result" in r)
        with open(p, "w", encoding="utf-8") as f:
            json.dump(dict(sorted(recs.items())), f, indent=1, ensure_ascii=False)
    write_summary(out, None, None, None, None, None, time.time() - t0)
    print("merged %d verdicts from %d files (%d problems)" % (n, len(glob.glob(os.path.join(out, "review", "*.json"))), len(problems)))


def len_of(caps, index, cat, cap):
    c = caps.get((cat, cap))
    if not c:
        return 0.0
    return max(index[x]["len"] for x in c["men"].values()) if c["men"] else 0.0


GAPS = [  # (label, test on a record)
    ("whiffs (a would-be tackler passes without contact)", lambda r: any("whiff" in m["tags"] for m in r["men"].values())),
    ("hurdles / leaps at speed", lambda r: any("hurdle" in m["tags"] for m in r["men"].values())),
    ("defender dives (a man without the ball dives)", lambda r: any("dive" in m["tags"] and m["role"] not in ("carrier", "QB", "receiver") and not re.search(r"(^|_)bc_|ballcarrier|(^|_)rb_|(^|_)hb_", r["_name"].lower())
                                                                    and "carrier" not in ((m.get("named_role") or {}).get("role") or "") for m in r["men"].values())),
    ("dive tackles (a dive that reaches the carrier)", lambda r: any("dive" in m["tags"] and m["tags"]["dive"]["reaches_man"] for m in r["men"].values())),
    ("throw-aways (named; the ball's flight is not in the capture)", lambda r: any(w in r["_name"].lower() for w in ("throwaway", "throw_away", "away_", "outofbounds", "out_of_bounds")) and any("throw" in m["tags"] for m in r["men"].values())),
    ("pancakes (driven back onto his back)", lambda r: any("pancake" in m["tags"] for m in r["men"].values())),
    ("rush moves (spin / arm-over by a rusher against a blocker)", lambda r: r["category"] == "Blocking" and any(("spin" in m["tags"] or "arm_over" in m["tags"]) and m["role"] in ("rusher", "defender") for m in r["men"].values())),
    ("stiff arms on a man", lambda r: any("stiff_arm" in m["tags"] for m in r["men"].values())),
    ("jukes (a ball carrier alone, BallCarrier / BrokenTackles)", lambda r: r["category"] in ("BallCarrier", "BrokenTackles") and r["n_men"] == 1 and any("juke" in m["tags"] for m in r["men"].values())),
]


def write_summary(out, groups, caps, linfo, via, played, secs):
    recs = {}
    for cat in CATS:
        p = os.path.join(out, cat + ".json")
        if os.path.exists(p):
            for k, v in json.load(open(p, encoding="utf-8")).items():
                v["_name"] = k
                recs[(cat, k)] = v
    if groups is None:
        # (from the records: a --merge-only run measures nothing)
        seen, groups = set(), []
        for (cat, k), v in sorted(recs.items()):
            if v.get("duplicate_of") and (cat, k) not in seen:
                g = sorted(set([k] + v["duplicate_of"]))
                seen.update((cat, x) for x in g)
                groups.append(["%s|%s" % (cat, x) for x in g])
    L = []
    w = L.append
    w("# Mocap catalog, stage 1 (measured)\n")
    w("Generated by `Tools/Anim/catalog.py` (%s, %.0f s). One record per capture in `Tools/Anim/catalog/<Category>.json`; contact sheets by "
      "`Tools/Anim/catalog_sheet.py` in `%%LOCALAPPDATA%%\\TAGCatalog\\sheets` (local only). Played counts: %s.\n" % (
          time.strftime("%Y-%m-%d %H:%M"), secs, "14 CPU-vs-CPU test games (s6b_*), `played.json`"))
    w("Loaded = an asset the game can load: a PackTimed family (all of it, every batch), a PackFamily draw (the looks: drawn by seed every quarter), "
      "the sim's tackle / block sets, the handoff / toss / play-action / turnover tables, a name in the C++ (the quarterback's library) or a "
      "motion-matching database. The computed per-batch queue matches the test games' logs exactly (2714 / 2713 / 2717 for seeds 7 / 2007 / 29).\n")
    w("## Counts per category\n")
    w("| category | captures | loaded | played | loaded, never played | flagged | high | medium | low |")
    w("|---|---|---|---|---|---|---|---|---|")
    tot = collections.Counter()
    reason_counts = collections.defaultdict(collections.Counter)
    for cat in CATS:
        R = [v for (c, k), v in recs.items() if c == cat]
        if not R:
            continue
        row = collections.Counter()
        for r in R:
            row["captures"] += 1
            row["loaded"] += r.get("loaded", False)
            row["played"] += r.get("played", 0) > 0
            row["lnp"] += r.get("loaded", False) and not r.get("played", 0)
            row["flagged"] += bool(r.get("review"))
            if r.get("priority"):
                row[r["priority"]] += 1
            for x in set(reason_key(y) for y in r.get("review", [])):
                reason_counts[cat][x] += 1
        tot.update(row)
        w("| %s | %d | %d | %d | %d | %d | %d | %d | %d |" % (cat, row["captures"], row["loaded"], row["played"], row["lnp"], row["flagged"], row["high"], row["medium"], row["low"]))
    w("| **all** | %d | %d | %d | %d | %d | %d | %d | %d |\n" % (tot["captures"], tot["loaded"], tot["played"], tot["lnp"], tot["flagged"], tot["high"], tot["medium"], tot["low"]))
    w("## Flagged by reason (captures)\n")
    allr = sorted({k for c in reason_counts.values() for k in c})
    w("| category | " + " | ".join(allr) + " |")
    w("|---|" + "---|" * len(allr))
    for cat in CATS:
        if cat in reason_counts:
            w("| %s | " % cat + " | ".join(str(reason_counts[cat].get(k, 0)) for k in allr) + " |")
    w("")
    # name vs motion and role swaps, loaded first
    def lst(title, test, limit=150):
        rows = [(not r.get("loaded"), c, k, r) for (c, k), r in recs.items() if test(r)]
        rows.sort()
        w("## %s (%d)\n" % (title, len(rows)))
        for _, c, k, r in rows[:limit]:
            why = "; ".join(x for x in r.get("review", []) if test_reason(title, x))
            w("- `%s` (%s%s, played %d) - %s. %s" % (k, c, ", loaded" if r.get("loaded") else "", r.get("played", 0), r.get("auto_title"), why))
        if len(rows) > limit:
            w("- ... %d more in the category files" % (len(rows) - limit))
        w("")

    def test_reason(title, x):
        return (title.startswith("Name") and x.startswith("name vs motion")) or (title.startswith("Role") and x.startswith("role swap"))
    lst("Name vs motion disagreements", lambda r: any(x.startswith("name vs motion") for x in r.get("review", [])))
    lst("Role swaps (the game's tables / the naming against the motion)", lambda r: any(x.startswith("role swap") for x in r.get("review", [])))
    w("## Near-duplicate groups (%d)\n" % len(groups))
    w("Captures whose pelvis, hand, head and foot paths (24 samples a man, in the capture's frame) are within 6 cm RMS of each other, or of the "
      "other's mirror image. Same category, same number of men, lengths within 6 %.\n")
    for g in sorted(groups, key=lambda g: (-len(g), g)):
        names = [x.split("|", 1)[1] for x in g]
        cat = g[0].split("|", 1)[0]
        ld = [n for n in names if recs.get((cat, n), {}).get("loaded")]
        w("- %s (%d%s): %s" % (cat, len(g), ", %d loaded" % len(ld) if ld else "", ", ".join("`%s`" % n for n in names)))
    w("")
    # ---- the reviewers' verdicts (catalog/review/*.json)
    rv = [(c, k, r["review_result"]) for (c, k), r in sorted(recs.items()) if r.get("review_result")]
    queue = sum(1 for r in recs.values() if r.get("priority"))
    w("## Reviewed (%d of %d captures; %d in the review queue)\n" % (len(rv), len(recs), queue))
    if rv:
        vc = collections.Counter(x[2].get("verdict") for x in rv)
        w("| verdict | captures |")
        w("|---|---|")
        for v in list(VERDICTS) + sorted(set(vc) - set(VERDICTS), key=str):
            if vc.get(v):
                w("| %s | %d |" % (v, vc[v]))
        pc = collections.Counter((recs[(c, k)].get("priority") or "none") for c, k, _ in rv)
        w("\nReviewed by priority: " + ", ".join("%s %d" % (p_, pc[p_]) for p_ in ("high", "medium", "low", "none") if pc.get(p_)) + ".\n")
        dw = collections.Counter(d for _, _, x in rv for d in (x.get("detector_wrong") or []))
        if dw:
            w("Detector calls the sheets contradict (most common): " + "; ".join("%s (%d)" % (d, n) for d, n in dw.most_common(15)) + ".\n")
        for v in ("mislabelled", "roles-swapped", "unusable"):
            L_ = [x for x in rv if x[2].get("verdict") == v]
            w("### %s (%d)\n" % (v, len(L_)))
            for c, k, x in L_:
                rr = recs[(c, k)]
                w("- `%s` (%s%s, played %d) - **%s** %s%s%s" % (k, c, ", loaded" if rr.get("loaded") else "", rr.get("played", 0), x.get("title") or "",
                                                              x.get("desc") or "", " Use: %s." % x["use"] if x.get("use") else "", " Notes: %s" % x["notes"] if x.get("notes") else ""))
            w("")
    else:
        w("No verdicts yet: `Tools/Anim/catalog_review.py batch` writes the work lists; filled-in files go in `Tools/Anim/catalog/review/`.\n")
    w("## Unused candidates for known gaps\n")
    w("Captures the game does not load whose geometry shows what we lack (CPU games under-sample the user-only moves; "
      "these are not loaded at all).\n")
    for label, test in GAPS:
        rows = sorted((c, k, r) for (c, k), r in recs.items() if not r.get("loaded") and safe(test, r))
        loaded_n = sum(1 for (c, k), r in recs.items() if r.get("loaded") and safe(test, r))
        w("### %s: %d unused (%d loaded)\n" % (label, len(rows), loaded_n))
        for c, k, r in rows[:60]:
            w("- `%s` (%s) - %s" % (k, c, r.get("auto_title")))
        if len(rows) > 60:
            w("- ... %d more" % (len(rows) - 60))
        w("")
    w("## Fields\n")
    w("- `men.<P0n>`: asset, loaded, load_via (how the game loads it), played (distinct starts in the 14 games), positions_seen, role "
      "(measured: carrier / QB / receiver / kicker / tackler / assist / blocker / rusher / defender / player / unclear), named_role (the "
      "game's tables, else the naming), swapped, len, falls / getups (s: pelvis under 0.45 m / back over 0.85 m), peak_speed (m/s) and its "
      "time, start / end ([x, y, heading] in the capture's frame: origin P01's pelvis at his first frame, x his facing, y his left, deg + left), "
      "travel (m, net), travel_dir (deg from his first facing, + left), path_len, turn (deg, signed, his hips over the clip), end_state "
      "(standing / on back / on front / on side / sitting / on knees / on all fours / crouched / unclear) and end_heights, hold (the ball "
      "held at the chest: start / end / frac), index (pack_index frames as s), tags, flags, loop (pose and speed match first vs last frame).")
    w("- `tags`: spin (hips 270+ deg within 2 s, the shoulders 240+ the same way, pelvis over 0.6 m, and the run keeps its line - the path's "
      "direction across the turn changes under 120 deg; `dir` is the turn, `side` where he ends up), juke (a burst 1.5 m/s+ sideways out of "
      "under 0.8 within 0.5 s, not backing up, the hips turning under 35 deg - ball men; `side` where he ends up when 0.5 m+ off his line, "
      "else the burst's), cut (path turns 35+ deg in ~0.3 s at 2.5+ m/s), leap / hurdle (both feet 0.25 m+ up 2+ frames, not landing on the "
      "turf; hurdle at 3+ m/s with the lower foot 0.4 m+ and the hands under the head), dive (from his pelvis last over 0.7 m to down within "
      "1 s at 3+ m/s, laid out - head 0.35 m+ from the pelvis across the ground and under 0.35 m above it, a hand reaching past the head (not asked of a ball carrier), both feet off the turf at some frame (or the reach 0.1 m+) - and not after contact; reaches_man when he "
      "touches a man by landing), stiff_arm (the ball man's straight arm - wrist 93 %+ of the arm's length from the shoulder - on another "
      "man's head / chest / shoulders 3+ frames), arm_extended (the same arm held out ahead or to the side, no man needed), arm_over "
      "(blocking scenes: a hand over his own head and the other man's shoulders, near him, 3+ frames), beats_man (the other man ahead at "
      "the start, 0.4 m+ behind at the end, passed within 1.5 m by his own running: the side he went by), pancake (no ball in the scene: "
      "down after contact, lands on his back, at most 0.3 m forward in the second before), stumble (not a ball man or tackler: forward "
      "0.8 m+ into a fall onto front / all fours / knees, or a hand to the turf at 2.5 m/s+ with the pelvis dropped 0.3 m+), whiff "
      "(closes on the ball man at 2+ m/s, passes within 1.5 m, never touches), throw (the ball socket 6+ m/s off the pelvis, 0.15 m+ "
      "over the shoulder, by a man who had the ball and lost it right after, or in a pass capture), kick (a foot 10+ m/s rising over "
      "0.45 m), secures_ball (a ball comes to the chest and stays 0.5 s, not had before), backpedal, lateral, goes_down. Tacklers "
      "carry from_bearing (deg, + the carrier's left, at the first touch).")
    w("- `measures` (kept whether or not a tag fires): net_lateral_m (where he ends up across his first facing, + left), spin (the "
      "biggest hips turn in 2 s, the shoulders', the path's), lateral (peak sideways speeds left / right while not backing up), dive (his "
      "fall's speed, head ahead / above the pelvis, contact first), air (lower foot's highest, frames both feet up), arm_straightest.")
    w("- Not review reasons (numbers kept): the D-codes (the pack's D1-D8 are not the man's own bearing - D3 runs go -13 to -36 deg), "
      "stiff arms (the straight-arm test is not reliable from the joints), a juke / leap / stiff-arm / dive tag the name does not mention, toe pops, end snaps. Named jukes are contradicted only by a run "
      "with sideways speed under 1 m/s and under 0.5 m off its line.")
    w("- Handedness, checked: the frame is not mirrored. Running at 3+ m/s the right shoulder is on the right of the run direction in "
      "388 of 437 sampled frames and the facing from the hips agrees with the run in 393; a right-handed throw's hand is on his right "
      "at release; the Dline pass-rush wins measure as wins past the blocker's left side, as in the game. The pack's Left / Right in "
      "spin and juke names is where the man ends up (22 of 23 named-left BallCarrier spins end to his left, all of them turning "
      "clockwise to get there; 27 of 35 named-left jukes end to his left).")
    w("- `flags`: bone_pop (a joint 0.12 m+ off the mean of its neighbouring source frames, a spike), toe_pop (the same at the toes / ankles: flag only), root_jump, end_snap (the same in the last frames), below_ground "
      "(a joint under -0.10 m), foot_slide (a planted foot moving 0.3 m+ at 0.8 m/s+ while upright), truncated (ends mid-fall or in the air), "
      "release_off / contact_off (pack_index's frame 5 / 4+ frames from the measured throw / kick), release_at_end (the index's release "
      "in the last 3 frames).")
    w("- capture: n_men, len, first_contact, key_moments, swapped (reasons), mirrors (the *_MIR copies), duplicate_of, auto_title, "
      "auto_desc, review (reasons), priority (high: loaded through a sim table or picker with a substantive reason; medium: loaded, "
      "only never-played or loaded through a family / motion matching; low: not loaded).")
    with open(os.path.join(out, "summary.md"), "w", encoding="utf-8") as f:
        f.write("\n".join(L) + "\n")


def reason_key(x):
    if x.startswith("near-duplicate"):
        return "near-duplicate"
    if x.startswith("loaded, never played"):
        return "loaded, never played" + (" (user-move family)" if "user-move" in x else "")
    if x.startswith("quality:"):
        return "quality: " + x.split(" ", 2)[2] if len(x.split(" ")) > 2 else x
    if x.startswith("ambiguous end state"):
        return "ambiguous end state"
    return x.split(":")[0]


def safe(test, r):
    try:
        return bool(test(r))
    except Exception:
        return False


if __name__ == "__main__":
    main()
