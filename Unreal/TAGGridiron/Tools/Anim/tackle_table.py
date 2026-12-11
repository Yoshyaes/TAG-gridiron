"""Tackle-family captures as a table the sim chooses from (Source/TAGGridiron/Sim/TackleCaps.h).

At the moment a tackle is committed the sim picks the exact capture the renderer will play (its asset name is the key)
and adopts what the capture does: when the men meet, where each man's pelvis goes from the contact to rest, where the
ball is spotted (the carrier's first touchdown of ball / knee / elbow), how long each man lies and how long he takes to
get up. Kinds:
  0 Tackle   every pack_pairs.json row the game keeps (LoadPackPairs' filters); contact = its Start; sub = its Kind
             (0 Drive, 1 Over, 2 Behind, 3 Side, 4 SideL, 5 Dive)
  1 Sack     two- and three-man Tackles groups named Sack (not in pack_pairs, not LosesBall); the QB is the man holding
             the ball (the carry test of pack_pairs.py), the tackler the other man (three-man reach sacks: the one not
             facing away from the QB at the start whose hands reach the QB's torso - the blocker is often driven into the
             QB first); contact = their pelvises' first frame within 0.9 m; sub by the tackler's bearing (front 0 Drive /
             1 Over, 2 behind, 3 his right, 4 his left, 5 Dive by name). wrapT = s from the contact to the QB's pelvis first
             under 0.6 m (-1 held up). A third man (the blocker) is kept in `a`. A strip-sack the QB breaks (Breaks_Tackle,
             QB up) is filed as Broken.
  2 Whiff    the game's whiff list (PackTimed Whiff/Miss_Tackle/MissTackle/Missed); the moment = pack_index `hit`; solo,
             the defender in `t`; sub by the D-code in the name. With pack_fix.json's "in" PackWhiffs: the defenders the
             review saw miss in two- and three-man captures, at their nearest to the carrier
  3 Broken   two-man captures where the carrier stays up (pelvis over 0.6 m after the contact): BrokenTackles pairs, the
             Tackles pairs named for a carrier move, BallCarrier pairs with a defender; contact by the pelvis rule;
             sub 1 truck 2 stiff arm 3 spin 4 hurdle 5 juke 0 none - by name, or pack_fix.json "tackle_sub" where the
             review saw the move the name does not say (a stiff arm in a "Brkn_Juke" capture)
  4 Stumble  the game's stumble list (PackTimed BrokenTackles Stumble/Brkn/Broken __P01, with pack_fix.json's ball men in
             place of a __P01 the review found to be a tackler); the moment = pack_index `onset` (pack_fix's frame for
             those); solo, the man in `c`; sub by the D-code in the name
The visual review's overrides (Content/TAG/AnimH/Pack/pack_fix.json, Tools/Anim/catalog_apply.py): a capture any man of
which is out of "tackle_set" (or "*") is left out of every kind - the duplicates, the "sacks" whose QB is held up.
  5 Gang     pack_gangs.json rows the game keeps; contact = Start; aHit = s after it the assist's pelvis is within 0.9 m
             of the carrier's; sub by the first tackler's bearing as for sacks

Geometry. The captures are read from the source BVH (cm, Y up, ZXY) with forward kinematics and put on the ground plane
of the library's build (Blender, Z up): ground (x, y) = BVH (x, -z), height = BVH y. That is the world the sidecars'
`source.anchor` / `anchor_heading_deg` live in (anchor = the Hips' ground point at the clip's first frame, heading =
AITrajectory local +X), so the men of a group share it directly; pack_pairs.py's actor frame (x left, y back, heading
0 = facing -Y, + left) is a rotation of it. Every clip of these categories is a whole source clip (src_frames from the
first frame, time_scale 1, not mirrored - checked at load), so asset seconds = source seconds; everything is resampled
to the asset's 30 Hz frames.

The contact frame: origin the carrier's pelvis ground point at the contact, x his body facing (from the up-legs: the
right vector LeftUpLeg -> RightUpLeg turned 90 deg left, averaged over +-2 frames), y his left; solo kinds use the man's
own pelvis and facing at the moment. Angles in degrees, + to the left. Path points (10 Hz from the contact to the end of
his capture, at most 6 s; the end itself appended) are the pelvis ground point and the capture's root heading
(AITrajectory, the yaw the renderer's root plays) in that frame; so the carrier's path face at t = 0 is his root's
offset from his body facing.

Per man: start (asset s of the contact), len (asset s), speed (pelvis ground speed over the 0.2 s before), minZ (lowest
pelvis after the contact), downT (s to the pelvis first under 0.45 m, -1 never), lieT (s to the pelvis rising past
0.45 m for good; the capture's end if he is down at the end; -1 never down), upT (lieT to the pelvis over 0.85 m; 0 if
down at the end - or left kneeling, his pelvis never past 0.75 m after it; to his highest pelvis if he never reaches 0.85), faceUp (1 on his back, 0 face down: the chest's
forward axis over his lying stretch; -1 never down), restX/restY (pelvis at lieT; at the capture's end if never down).
Per capture: appAng / offX / offY / tYaw (the tackler from the carrier), vClose (closing speed along the line between
the pelvises over the 0.2 s before contact), spotT / spotX / spotY (the carrier's first frame after the contact with the
ball socket of the carrying hand under 0.15 m, a knee under 0.12 m or an elbow under 0.12 m; the ball socket's ground
point; -1 never), wrapT, aHit. kGetUpFaceUp / kGetUpFaceDown: the GetUps category's median get-up (single-man clips that
start down: from the pelvis starting to rise off its lying height to over 0.85 m), for men whose capture ends down.

Beside the header, Sim/TackleRecover.h (--rec-out): per capture in kCaps' order, when a broken tackle's or a stumble's
carrier is back in his stride (REC_* below) - the sim holds him on his capture's path that long (Tune::carRecover).

  python -I tackle_table.py [--data <TAGGridiron project with RawArt/ and Content/>] [--bvh D:/MaddenRef/MocapPack/BVH]
                            [--out <header>] [--rec-out <header>] [--jobs 6] [--cache <dir>]
Checks printed: the relation against pack_pairs.json (Ox/Oy/Yaw at Start, EndX/EndY) and pack_gangs.json, coverage per
kind / sub, sanity numbers. Read-only on every input; writes the header only.
"""
import argparse
import collections
import csv
import datetime
import glob
import json
import math
import os
import re
import sys

import numpy as np

HERE = os.path.dirname(os.path.abspath(__file__))
PROJ = os.path.abspath(os.path.join(HERE, "..", ".."))
HZ = 30.0
PATH_HZ = 10.0
PATH_MAX = 6.0
DOWN_Z, UP_Z, WRAP_Z, BROKEN_Z = 0.45, 0.85, 0.60, 0.60
CONTACT_D = 0.9
JUMP_M = 0.30     # a root step out of line with its neighbours by this (m, 30 Hz second difference): dropped (2026-11-30)
LONG_SPOT = 2.0   # listed: tackles whose ball is down this long after the contact (the sim does not pick them)
KNEEL_Z = 0.75    # m: a rise in the capture that never brings his pelvis this high leaves him down at its end (upT 0;
                  # the renderer's own test of a rise that has him up, TacklePlan.cpp, 2026-11-30 round 3e)
BALL_Z, KNEE_Z, ELBOW_Z = 0.15, 0.12, 0.12
JOINTS = ("AITrajectory", "Hips", "LeftUpLeg", "RightUpLeg", "Spine3", "LeftArm", "RightArm", "LeftFootball", "RightFootball",
          "LeftLeg", "RightLeg", "LeftForeArm", "RightForeArm", "LeftFoot", "RightFoot")
# recovery (TackleRecover.h): the first frame from REC_MIN s after the contact that starts REC_HOLD s of a man back in his
# stride - pelvis within REC_DROP m of his height before the contact, trunk within REC_TILT deg of upright, both feet
# within REC_FEET m of the pelvis' ground point, pelvis ground speed at least REC_SPEED of his speed before the contact
# (at least REC_VMIN, at most REC_VMAX m/s), after he was first out of it inside REC_HIT s of the contact
REC_HIT = 0.6
REC_MIN, REC_HOLD, REC_DROP, REC_TILT, REC_FEET, REC_SPEED, REC_VMIN, REC_VMAX = 0.1, 0.2, 0.12, 40.0, 0.65, 0.6, 1.5, 4.0
KINDS = ("Tackle", "Sack", "Whiff", "Broken", "Stumble", "Gang")
TACKLE_SUBS = ("Drive", "Over", "Behind", "Side", "SideL", "Dive")
MOVES = ((1, ("truck",)), (2, ("stiffarm", "stiff_arm")), (3, ("spin",)), (4, ("hurdle",)), (5, ("juke",)))


# ------------------------------------------------------------------ BVH -> ground-plane joints at the asset's 30 Hz
def _rot(axis, deg):
    a = np.radians(deg)
    c, s = np.cos(a), np.sin(a)
    M = np.zeros((len(a), 3, 3))
    if axis == "X":
        M[:, 0, 0] = 1; M[:, 1, 1] = c; M[:, 1, 2] = -s; M[:, 2, 1] = s; M[:, 2, 2] = c
    elif axis == "Y":
        M[:, 1, 1] = 1; M[:, 0, 0] = c; M[:, 0, 2] = s; M[:, 2, 0] = -s; M[:, 2, 2] = c
    else:
        M[:, 2, 2] = 1; M[:, 0, 0] = c; M[:, 0, 1] = -s; M[:, 1, 0] = s; M[:, 1, 1] = c
    return M


def read_bvh(path):
    with open(path, "r", errors="replace") as f:
        txt = f.read()
    head, motion = txt.split("MOTION", 1)
    joints, stack, toks, i, last = [], [], head.split(), 0, None
    while i < len(toks):
        t = toks[i]
        if t in ("ROOT", "JOINT"):
            joints.append([toks[i + 1], stack[-1] if stack else -1, np.zeros(3), []]); last = len(joints) - 1; i += 2; continue
        if t == "End":
            joints.append(["_end", stack[-1], np.zeros(3), []]); last = len(joints) - 1; i += 2; continue
        if t == "{":
            stack.append(last); i += 1; continue
        if t == "}":
            stack.pop(); i += 1; continue
        if t == "OFFSET":
            joints[last][2] = np.array([float(x) for x in toks[i + 1:i + 4]]); i += 4; continue
        if t == "CHANNELS":
            n = int(toks[i + 1]); joints[last][3] = toks[i + 2:i + 2 + n]; i += 2 + n; continue
        i += 1
    lines = motion.strip().split("\n", 2)
    nf = int(lines[0].split(":")[1])
    ft = float(lines[1].split(":")[1])
    nch = sum(len(j[3]) for j in joints)
    data = np.array(lines[2].split(), dtype=float)[:nf * nch].reshape(nf, nch)
    return joints, data, ft


def fk(joints, data, want):
    nf = data.shape[0]
    cols, col = [], 0
    for j in joints:
        cols.append(col); col += len(j[3])
    names = [j[0] for j in joints]
    need = set()
    for w in want:
        k = names.index(w)
        while k >= 0 and k not in need:
            need.add(k); k = joints[k][1]
    Wr, Wt = {}, {}
    for k in sorted(need):
        name, parent, off, ch = joints[k]
        T = np.tile(off, (nf, 1)).astype(float)
        R = None
        for ci, cn in enumerate(ch):
            v = data[:, cols[k] + ci]
            if cn.endswith("position"):
                T[:, "XYZ".index(cn[0])] = v
            else:
                m = _rot(cn[0], v)
                R = m if R is None else np.einsum("fij,fjk->fik", R, m)
        if R is None:
            R = np.tile(np.eye(3), (nf, 1, 1))
        if parent < 0:
            Wr[k], Wt[k] = R, T
        else:
            Wr[k] = np.einsum("fij,fjk->fik", Wr[parent], R)
            Wt[k] = Wt[parent] + np.einsum("fij,fj->fi", Wr[parent], T)
    return {w: (Wt[names.index(w)], Wr[names.index(w)]) for w in want}


def to_ground(p_bvh_cm):
    """BVH (x, y up, z) cm -> the library world (x, y ground, z up) m: (x, -z, y)."""
    p = np.asarray(p_bvh_cm) / 100.0
    return np.stack([p[..., 0], -p[..., 2], p[..., 1]], axis=-1)


def load_clip(args):
    """(asset, bvh path, frames_out) -> dict of 30 Hz arrays (ground-plane metres, z up)."""
    asset, path, n_out, cache = args
    if cache:
        cp = os.path.join(cache, asset + ".npz")
        if os.path.exists(cp):
            z = np.load(cp)
            return asset, {k: z[k] for k in z.files}
    joints, data, ft = read_bvh(path)
    J = fk(joints, data, JOINTS)
    nf = data.shape[0]
    src_t = np.arange(nf) * ft
    dur = (nf - 1) * ft
    dst_t = np.minimum(np.arange(n_out) / HZ, dur)
    out = {}
    for n in JOINTS:
        P = to_ground(J[n][0])
        out[n] = np.stack([np.interp(dst_t, src_t, P[:, a]) for a in range(3)], axis=1)
    X = J["AITrajectory"][1][:, :, 0]          # the trajectory's local +X (its forward) in BVH axes
    g = np.stack([X[:, 0], -X[:, 2]], axis=1)
    g = np.stack([np.interp(dst_t, src_t, g[:, a]) for a in range(2)], axis=1)
    out["traj_fwd"] = g / (np.linalg.norm(g, axis=1, keepdims=True) + 1e-9)
    out["fps"] = np.array([1.0 / ft])
    if cache:
        np.savez(os.path.join(cache, asset + ".npz"), **out)
    return asset, out


# ------------------------------------------------------------------ small geometry
def wrap(a):
    return (a + 180.0) % 360.0 - 180.0


def ang(v):
    return math.degrees(math.atan2(v[1], v[0]))


def unit(v):
    n = float(np.linalg.norm(v))
    return v / n if n > 1e-9 else np.array([1.0, 0.0])


class Man:
    """One capture's derived series (30 Hz)."""

    def __init__(self, asset, D, meta):
        self.asset = asset
        self.D = D
        self.meta = meta
        self.n = len(D["Hips"])
        self.len = float(meta["seconds"])
        self.p = D["Hips"][:, :2]
        self.z = D["Hips"][:, 2]
        r = D["RightUpLeg"][:, :2] - D["LeftUpLeg"][:, :2]
        self.right = r
        self.root_head = np.degrees(np.arctan2(D["traj_fwd"][:, 1], D["traj_fwd"][:, 0]))
        up = D["Spine3"] - D["Hips"]
        rr = D["RightArm"] - D["LeftArm"]
        cf = np.cross(up, rr)
        self.chest_up = cf[:, 2] / (np.linalg.norm(cf, axis=1) + 1e-9)   # the chest's forward axis, vertical part

    def face(self, i, half=2):
        """Body facing (deg) at frame i from the up-legs, the right vector averaged over +-half frames."""
        a, b = max(0, i - half), min(self.n, i + half + 1)
        r = self.right[a:b].mean(0)
        return ang((-r[1], r[0]))

    def carry(self, i0, i1):
        """pack_pairs.py's carry score over [i0, i1) and the hand it picks (0 right, 1 left)."""
        i1 = min(i1, self.n)
        i0 = max(0, min(i0, i1 - 4))
        best, hand = 9.0, 0
        for h, s in enumerate(("RightFootball", "LeftFootball")):
            d = np.linalg.norm(self.D[s][i0:i1] - self.D["Spine3"][i0:i1], axis=1)
            if len(d):
                sc = float(d.mean() + 1.5 * d.std())
                if sc < best:
                    best, hand = sc, h
        return best, hand


class Frame:
    def __init__(self, origin, face_deg):
        self.o = np.asarray(origin, float)
        self.h = face_deg
        a = math.radians(face_deg)
        self.x = np.array([math.cos(a), math.sin(a)])
        self.y = np.array([-math.sin(a), math.cos(a)])

    def pt(self, p):
        d = np.asarray(p, float) - self.o
        return float(d @ self.x), float(d @ self.y)


def contact_frame(A, B, frm=0):
    n = min(A.n, B.n)
    d = np.linalg.norm(A.p[:n] - B.p[:n], axis=1)
    hit = np.where(d[frm:] < CONTACT_D)[0]
    return int(hit[0] + frm) if len(hit) else None


def crossing(z, f, level):
    """Fractional frame between f and f + 1 where z crosses level."""
    if f + 1 >= len(z) or z[f + 1] == z[f]:
        return float(f)
    return f + float(np.clip((level - z[f]) / (z[f + 1] - z[f]), 0.0, 1.0))


def man_stats(M, k, F):
    """The per-man record at contact frame k in frame F (see the module doc)."""
    n = M.n
    end_t = (n - 1) / HZ
    w = 6
    if k >= 1:
        a = max(0, k - w)
        speed = float(np.linalg.norm(M.p[k] - M.p[a]) / ((k - a) / HZ))
    else:
        b = min(n - 1, w)
        speed = float(np.linalg.norm(M.p[b] - M.p[0]) / max(b / HZ, 1e-6))
    z = M.z
    after = z[k:]
    minZ = float(after.min())
    dn = np.where(after < DOWN_Z)[0]
    rec = dict(asset=M.asset, start=k / HZ, len=M.len, speed=speed, minZ=minZ)
    rec["recT"], rec["recOk"] = recover(M, k, speed)
    if not len(dn):
        rec.update(downT=-1.0, lieT=-1.0, upT=0.0, faceUp=-1)
        rx, ry = F.pt(M.p[-1])
        rest_i = n - 1
    else:
        f_down = k + int(dn[0])
        last_down = k + int(dn[-1])
        rec["downT"] = (f_down - k) / HZ
        if last_down >= n - 1:
            rec["lieT"] = end_t - k / HZ
            rec["upT"] = 0.0
            rest_i = n - 1
        else:
            tl = crossing(z, last_down, DOWN_Z)
            rec["lieT"] = (tl - k) / HZ
            ups = np.where(z[last_down + 1:] > UP_Z)[0]
            if len(ups):
                g = last_down + 1 + int(ups[0])
                tu = crossing(z, g - 1, UP_Z)
            else:
                tu = last_down + 1 + int(np.argmax(z[last_down + 1:]))
            rec["upT"] = max(0.0, (tu - tl) / HZ)
            rec["upFull"] = 1 if len(ups) else 0  # (the report's: his rise in the capture reaches 0.85 m)
            # (a capture that leaves him kneeling - his hips never past KNEEL_Z after he comes up off the turf - leaves him
            # down at its end: upT 0, so the sim's downUntil takes the get-up after it and the renderer draws a whole one;
            # its partial rise as upT had the sim up p50 0.48 s after his hips left the turf, a get-up at the 1.35x cap, 3e)
            if not len(ups) and float(z[last_down + 1:].max()) < KNEEL_Z:
                rec["upT"] = 0.0
                rec["kneel"] = 1
            rest_i = last_down
        seg = z[f_down:rest_i + 1]
        lying = np.where(seg <= seg.min() + 0.08)[0] + f_down
        rec["faceUp"] = 1 if float(np.mean(M.chest_up[lying])) > 0 else 0
        rx, ry = F.pt(M.p[rest_i])
    rec["restX"], rec["restY"] = rx, ry
    # the path: 10 Hz from the contact to his end (at most 6 s), the end appended
    span = min(end_t - k / HZ, PATH_MAX)
    ts = list(np.arange(0.0, span + 1e-6, 1.0 / PATH_HZ))
    if span - ts[-1] > 0.02:
        ts.append(span)
    tt = np.arange(n) / HZ
    pts = []
    rh = np.unwrap(np.radians(M.root_head))
    for t in ts:
        ta = k / HZ + t
        px = np.interp(ta, tt, M.p[:, 0]); py = np.interp(ta, tt, M.p[:, 1])
        h = math.degrees(np.interp(ta, tt, rh))
        x, y = F.pt((px, py))
        pts.append((float(t), x, y, wrap(h - F.h)))
    rec["path"] = pts
    rec["zs"] = [float(np.interp(k / HZ + t, tt, z)) for t in ts]  # (the report's: his pelvis height on the path's times)
    # the run-in: the asset's frames before the contact, 10 Hz from its first frame (t < 0, s before the contact), in the
    # same frame - what the renderer can run both men in on (empty when the capture starts at the contact)
    pre = []
    for t in np.arange(-k / HZ, -1e-6, 1.0 / PATH_HZ):
        ta = k / HZ + t
        px = np.interp(ta, tt, M.p[:, 0]); py = np.interp(ta, tt, M.p[:, 1])
        h = math.degrees(np.interp(ta, tt, rh))
        x, y = F.pt((px, py))
        pre.append((float(t), x, y, wrap(h - F.h)))
    rec["pre"] = pre
    # the root's jumps after the contact (the renderer plays the root: a jump pops on screen): its largest step between
    # 30 Hz frames that is out of line with the steps either side (a second difference; a body's own motion turns
    # nothing like it - 0.12 m in a frame is 108 m/s2), and the largest step over 0.1 s for the report
    rt = M.D["AITrajectory"][:, :2]
    seg = rt[k:max(k, M.n - 2)]  # (not its last frames: the captures' end-frame snaps are cut off in the game)
    if len(seg) >= 3:
        acc = np.linalg.norm(seg[2:] - 2 * seg[1:-1] + seg[:-2], axis=1)
        rec["jump"] = float(acc.max())
        st3 = np.linalg.norm(seg[3:] - seg[:-3], axis=1) if len(seg) > 3 else np.zeros(1)
        rec["step10"] = float(st3.max())
    else:
        rec["jump"], rec["step10"] = 0.0, 0.0
    # (the same over the whole clip - its run-in too - and where, s from the contact: the report's)
    full = rt[:max(3, M.n - 2)]
    if len(full) >= 3:
        accf = np.linalg.norm(full[2:] - 2 * full[1:-1] + full[:-2], axis=1)
        i = int(np.argmax(accf))
        rec["jumpAll"], rec["jumpAt"] = float(accf[i]), (i + 1 - k) / HZ
        pel = M.p[:max(4, M.n - 2)]
        rec["stepAll"] = float(np.linalg.norm(pel[3:] - pel[:-3], axis=1).max()) if len(pel) > 3 else 0.0
    else:
        rec["jumpAll"], rec["jumpAt"], rec["stepAll"] = 0.0, 0.0, 0.0
    return rec


def recover(M, k, speed):
    """s after contact frame k at which the man is back in his stride (see REC_*), and whether he ever is in the capture
    (else its end, at most PATH_MAX)."""
    n = M.n
    ref = float(np.median(M.z[max(0, k - 9):k + 1]))
    up = M.D["Spine3"] - M.D["Hips"]
    tilt = np.degrees(np.arccos(np.clip(up[:, 2] / (np.linalg.norm(up, axis=1) + 1e-9), -1.0, 1.0)))
    feet = np.maximum(np.linalg.norm(M.D["LeftFoot"][:, :2] - M.p, axis=1), np.linalg.norm(M.D["RightFoot"][:, :2] - M.p, axis=1))
    sp = np.zeros(n)
    w = 3
    if n > w:
        sp[w:] = np.linalg.norm(M.p[w:] - M.p[:-w], axis=1) / (w / HZ)
        sp[:w] = sp[w]
    vmin = min(REC_VMAX, max(REC_VMIN, REC_SPEED * speed))
    ok = (M.z >= ref - REC_DROP) & (tilt <= REC_TILT) & (feet <= REC_FEET) & (sp >= vmin)
    hold = int(round(REC_HOLD * HZ))
    # (out of his stride first - the hit's stagger, inside REC_HIT s of the contact - then back in it; a man the contact
    # never takes out of his stride is his own again at REC_MIN)
    f0 = k + int(round(REC_MIN * HZ))
    bad = np.where(~ok[k:min(n, k + int(round(REC_HIT * HZ)))])[0]
    if not len(bad):
        return REC_MIN, True
    for f in range(max(f0, k + int(bad[0]) + 1), n):
        if f + hold <= n and ok[f:f + hold].all():
            return (f - k) / HZ, True
    return min((n - 1 - k) / HZ, PATH_MAX), False


def spot(C, k, F, hand):
    """The carrier's first touchdown after k: the carrying hand's ball socket under 0.15 m, a knee or an elbow under
    0.12 m. (t s after k, x, y of the ball socket) or None."""
    ball = C.D["RightFootball" if hand == 0 else "LeftFootball"]
    hit = (ball[k:, 2] < BALL_Z) | (C.D["LeftLeg"][k:, 2] < KNEE_Z) | (C.D["RightLeg"][k:, 2] < KNEE_Z) | \
          (C.D["LeftForeArm"][k:, 2] < ELBOW_Z) | (C.D["RightForeArm"][k:, 2] < ELBOW_Z)
    w = np.where(hit)[0]
    if not len(w):
        return None
    f = k + int(w[0])
    x, y = F.pt(ball[f, :2])
    return (f - k) / HZ, x, y


def bearing_sub(app, end_fwd, name):
    """Tackle sub from the tackler's bearing (deg, + left): front +-67.5 (D1 D2 D8), behind past +-112.5 (D4 D5 D6),
    the sides between (D3 his right = Side, D7 his left = SideL). Front: Over when the carrier ends 0.3 m+ ahead."""
    if "dive" in name.lower():
        return 5
    a = abs(app)
    if a <= 67.5:
        return 1 if end_fwd > 0.3 else 0
    if a >= 112.5:
        return 2
    return 4 if app > 0 else 3


def dcode_sub(name):
    m = re.search(r"_D(\d)", name)
    c = int(m.group(1)) if m else 1
    return 0 if c in (1, 2, 8) else 2 if c in (4, 5, 6) else 3 if c == 3 else 4


def move_sub(name):
    nl = name.lower()
    for s, keys in MOVES:
        if any(k in nl for k in keys):
            return s
    return 0


# ------------------------------------------------------------------ pack_pairs.py's root (for the relation check)
def pp_root(M):
    """The library root of pack_pairs.py: the Hips' ground path with out-of-line steps replaced and a centred 0.15 s
    window (shrunk at the ends), and the AITrajectory heading. Returns (positions (n, 2), heading deg math-angle)."""
    pts = M.p.copy()
    n = len(pts)
    steps = np.diff(pts, axis=0)
    if len(steps) >= 3:
        med = sorted(np.linalg.norm(steps, axis=1))[len(steps) // 2]
        for i in range(len(steps)):
            ref = steps[i - 1] if i > 0 else steps[i + 1]
            if np.linalg.norm(steps[i] - ref) > max(0.08, 1.5 * med):
                steps[i] = ref
        pts = np.vstack([pts[:1], pts[0] + np.cumsum(steps, axis=0)])
    w = int(round(0.15 * HZ))
    out = np.zeros_like(pts)
    for i in range(n):
        r = min(i, n - 1 - i, w)
        out[i] = pts[i - r:i + r + 1].mean(0)
    return out, M.root_head


def pp_rel(o, h_math, p):
    """p in pack_pairs' frame at o with math-angle heading h: (x left, y back)."""
    F = Frame(o, h_math)
    fx, ly = F.pt(p)
    return ly, -fx


def _names_ok(n, any1, any2, none):
    return (not any1 or any(t in n for t in any1)) and (not any2 or any(t in n for t in any2)) and not any(t in n for t in none)


def getup_report(caps, gu_list, k_up, k_down):
    """Each man a committable capture leaves on the turf: the sim's downUntil (Tackle.cpp downFor) against the get-up the
    renderer draws for him (Game/TacklePlan.cpp SetUpGetUp / PickGetUp: the GetUps family for how he lies, by the pack
    library's name rules, the one whose rise is nearest the sim's, played at its rise over the sim's in 0.75-1.35x, timed
    so his hips pass 0.85 m at downUntil, never started before he lies still when his capture ends down). Assumes the
    shown capture is the committed one (no substitute) and all of a family loaded (the game loads 8 of each)."""
    lead = 0.15
    ins = ("InPlace", "LowIntensity", "Low_Intensity")
    fam = {
        0: [g for g in gu_list if _names_ok(g[0], ("Splat", "Knees"), ins, ("BackSplat", "Backsplat", "Back_Splat", "TwoMan", "2Man", "Man_", "PTM_", "Idle", "BC_"))],
        1: [g for g in gu_list if _names_ok(g[0], ("BackSplat", "Backsplat", "Back_Splat", "Sitting", "Sit_"), ins, ("TwoMan", "2Man", "Man_", "PTM_", "Idle", "BC_"))],
    }
    # (and the keyed A_TAG_GetUp_FaceUp / FaceDown the renderer always tries: RawArt/Anim/ClipsHero/*.json cut them from
    # these captures - their rise sits inside the cut)
    for f, src in ((1, "getup_inplace_backsplat_fbsep15_7633_5__p01"), (0, "getup_nonbc_15_splat_d1_lowintensity__p01")):
        for g in gu_list:
            if g[0].lower().endswith(src):
                fam[f].append((g[0] + " (keyed)",) + tuple(g[1:]))
    print("\n== get-ups: the sim's downUntil against the drawn get-up (the renderer's timing; s) ==")
    for f in (1, 0):
        r = sorted(g[2] for g in fam[f])
        print("  drawn family %s: %d clips, rise (onset -> 0.85 m) %s: %s" % ("face up" if f else "face down", len(r),
              ("p10 %.2f p50 %.2f p90 %.2f" % (np.percentile(r, 10), np.median(r), np.percentile(r, 90))) if r else "-",
              ", ".join("%s %.2f" % (g[0].replace("A_TAG_Pack_", ""), g[2]) for g in fam[f])))
    rows = collections.defaultdict(list)
    for c in caps:
        if c["kind"] in (2, 4) or c["t"] is None:
            continue
        if c["kind"] in (0, 1, 5) and ((c["spot"] and c["spot"][0] > LONG_SPOT) or (c["c"] is not None and 0 <= c["c"]["downT"] < 0.1)):
            continue
        for role in ("c", "t", "a"):
            m = c[role]
            if m is None or m["downT"] < 0:
                continue
            fu = m["faceUp"]
            getup = k_up if fu == 1 else k_down
            end = m["path"][-1][0]
            up = m["upT"] if m["upT"] > 0 else getup
            down_at_end = m["upT"] <= 0 or m["lieT"] >= end
            du = max(max(0.0, m["lieT"]) + up, end + (getup if down_at_end else 0.0))
            lie_at = m["lieT"] if m["lieT"] >= 0 else end
            if m.get("kneel"):
                cat = "kneels"
            elif m["upT"] <= 0:
                cat = "ends down"
            elif m.get("upFull"):
                cat = "up in it"
            else:
                cat = "nearly up"
            # his own rise holds him up: hips 0.75 m at downUntil (the renderer then draws no get-up)
            zs, ts = m["zs"], [p[0] for p in m["path"]]
            hips = float(np.interp(du, ts, zs))
            if m["upT"] > 0 and hips >= 0.75:
                rows[cat].append(dict(own=True))
                continue
            rise = m["upT"] if m["upT"] > 0 else getup
            F = fam[1 if fu == 1 else 0] or fam[0] + fam[1]
            g = min(F, key=lambda g: abs(g[2] - rise))
            d, onset = g[2], g[3]
            rate = min(1.35, max(0.75, d / max(0.2, rise)))
            c0 = max(0.0, onset - lead)
            need = (onset + d - c0) / rate
            gu_t0 = du - need
            late = 0.0
            if m["upT"] <= 0 and gu_t0 < lie_at - lead:
                late = (lie_at - lead + need) - du
            rows[cat].append(dict(own=False, du=du - lie_at, rise=rise, d=d, rate=rate, cap=rate >= 1.35 - 1e-9, late=late,
                                  early=max(0.0, (lie_at - lead) - gu_t0) if m["upT"] > 0 else 0.0))
    for cat in ("ends down", "kneels", "nearly up", "up in it"):
        R = rows[cat]
        if not R:
            continue
        g = [r for r in R if not r["own"]]
        print("  %-9s %4d men: own rise holds him up %d; a get-up drawn %d" % (cat, len(R), len(R) - len(g), len(g)))
        if not g:
            continue
        def q(k):
            v = np.array([r[k] for r in g])
            return "p10 %.2f p50 %.2f p90 %.2f" % (np.percentile(v, 10), np.median(v), np.percentile(v, 90))
        nl = sum(1 for r in g if r["late"] > 0.02)
        print("      the sim's rise (Rise) %s; drawn %s; rate %s (at the 1.35 cap %d)" % (q("rise"), q("d"), q("rate"), sum(r["cap"] for r in g)))
        print("      downUntil after he lies still %s; up late on screen %d (by %s)" % (q("du"), nl,
              ("p50 %.2f max %.2f" % (np.median([r["late"] for r in g if r["late"] > 0.02]), max(r["late"] for r in g))) if nl else "-"))
        ne = sum(1 for r in g if r["early"] > 0.02)
        if ne:
            print("      the get-up started before his capture's own rise is done %d (by p50 %.2f max %.2f)" % (
                ne, np.median([r["early"] for r in g if r["early"] > 0.02]), max(r["early"] for r in g)))


# ------------------------------------------------------------------ main
def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--data", default=PROJ, help="TAGGridiron project holding RawArt/Anim/PackHero and Content/TAG/AnimH/Pack")
    ap.add_argument("--bvh", default=os.environ.get("TAG_MOCAP_BVH", r"D:\MaddenRef\MocapPack\BVH"))
    ap.add_argument("--out", default=os.path.join(PROJ, "Source", "TAGGridiron", "Sim", "TackleCaps.h"))
    ap.add_argument("--rec-out", default="", help="the carriers' recovery table (default: TackleRecover.h beside --out)")
    ap.add_argument("--jobs", type=int, default=6)
    ap.add_argument("--cache", default="")
    ap.add_argument("--verbose", action="store_true")
    ap.add_argument("--dump", default="", help="also write the captures as json (inspection)")
    a = ap.parse_args()
    RAW = os.path.join(a.data, "RawArt", "Anim", "PackHero")
    PACK = os.path.join(a.data, "Content", "TAG", "AnimH", "Pack")
    if not os.path.isdir(RAW) or not os.path.isfile(os.path.join(PACK, "pack_pairs.json")):
        sys.exit("no RawArt/Anim/PackHero or Content/TAG/AnimH/Pack/pack_pairs.json under %s: pass --data <project>" % a.data)
    if a.cache:
        os.makedirs(a.cache, exist_ok=True)

    # the library: asset -> (category, sidecar)
    side = {}
    for p in glob.glob(os.path.join(RAW, "*", "A_TAG_Pack_*.json")):
        side[os.path.basename(p)[:-5]] = (os.path.basename(os.path.dirname(p)), p)
    meta_cache = {}

    def meta(asset):
        if asset not in meta_cache:
            j = json.load(open(side[asset][1]))
            s = j["source"]
            if s.get("mirror") or abs(s.get("time_scale", 1.0) - 1.0) > 1e-6:
                raise ValueError("%s: mirrored or time-scaled source, not handled" % asset)
            meta_cache[asset] = j
        return meta_cache[asset]

    pairs = json.load(open(os.path.join(PACK, "pack_pairs.json")))
    gangs = json.load(open(os.path.join(PACK, "pack_gangs.json")))
    index = json.load(open(os.path.join(PACK, "pack_index.json")))

    def ci(s, keys):
        sl = s.lower()
        return any(k.lower() in sl for k in keys)

    # --- the rows the game keeps (Render/Athlete.cpp LoadPackPairs / LoadPackGangs; FString::Contains ignores case)
    keep_pairs = [p for p in pairs if not ci(p["T"], ("Facemask", "HorseCollar", "Chuck")) and not p.get("CMinZ", 0.0) > 0.45
                  and "RoleBad" not in p and p["Kind"] in TACKLE_SUBS]
    keep_gangs = [g for g in gangs if not g.get("CMinZ", 0.0) > 0.45 and "RoleBad" not in g]

    def packtimed(cat, any1, any2, none, field, lead, min_after):
        out = []
        for asset, (c, _) in sorted(side.items()):
            if cat and c != cat:
                continue
            if not ci(asset, any1) or (any2 and not ci(asset, any2)) or ci(asset, none):
                continue
            e = index.get(asset)
            if not e or field not in e:
                continue
            st = max(0.0, (e[field] - lead) / 30.0)
            if e["len"] - st < min_after:
                continue
            out.append((asset, int(e[field])))
        return out

    # the catalog's reviewed overrides (pack_fix.json, Tools/Anim/catalog_apply.py): an asset out of a family or of this
    # table ("tackle_set", "*"), and a ball man added to the stumbles in place of the man the name filter took
    fxp = os.path.join(PACK, "pack_fix.json")
    fix = json.load(open(fxp, encoding="utf-8")) if os.path.exists(fxp) else {}

    def fixed_out(asset, fam):
        L_ = fix.get("out", {}).get(asset)
        return bool(L_) and ("*" in L_ or fam in L_)

    def fixed_family(rows, fam):
        rows = [(x, f) for x, f in rows if not fixed_out(x, fam)]
        rows += sorted((x, int(d[fam])) for x, d in fix.get("in", {}).items() if fam in d and x in side and not fixed_out(x, fam))
        return rows

    whiffs = fixed_family(packtimed("", ("Whiff", "Miss_Tackle", "MissTackle", "Missed"), (), ("Strip", "2man", "Catch", "Kick", "Celeb"), "hit", 10, 0.8), "PackWhiffs")
    stumbles = fixed_family(packtimed("BrokenTackles", ("Stumble", "Brkn", "Broken"), ("__P01",), ("Strip", "Fumble", "Spin", "Hurdle"), "onset", 3, 0.8), "PackStumbles")
    keep_pairs = [p for p in keep_pairs if not fixed_out(p["C"], "tackle_set") and not fixed_out(p["T"], "tackle_set")]
    keep_gangs = [g for g in keep_gangs if not any(fixed_out(g[k], "tackle_set") for k in ("C", "T", "A"))]

    # --- groups for sacks and broken tackles
    groups = collections.defaultdict(dict)
    for asset, (c, _) in side.items():
        m = re.match(r"^A_TAG_Pack_(.*)__P(\d+)$", asset)
        if m:
            groups[(c, m.group(1))][int(m.group(2))] = asset
    # (and a group any man of which the review took out of this table: a duplicate, a "sack" whose QB is never down)
    gone = lambda g: any(fixed_out(x, "tackle_set") for x in groups[g].values())
    sack_groups = sorted(g for g in groups if g[0] == "Tackles" and re.search("sack", g[1], re.I) and len(groups[g]) >= 2
                         and not re.search("LosesBall|Celeb", g[1], re.I) and not gone(g))
    brk_move = ("Truck", "StiffArm", "Stiff_Arm", "Spin", "Hurdle", "Juke", "Brkn", "Broken")
    broken_groups = []
    for g, parts in sorted(groups.items()):
        if len(parts) != 2 or ci(g[1], ("Strip", "Fumble", "Facemask", "HorseCollar")) or gone(g):
            continue
        if g[0] == "BrokenTackles" or (g[0] == "Tackles" and ci(g[1], brk_move) and not ci(g[1], ("Sack",))) or \
                (g[0] == "BallCarrier" and ci(g[1], ("Def",))):
            broken_groups.append(g)

    # GetUps: single-man captures
    getups = sorted(asset for g, parts in groups.items() if g[0] == "GetUps" and len(parts) == 1 for asset in parts.values()
                    if not ci(asset, ("TwoMan", "2Man", "Man_", "PTM_")))

    need = set()
    for p in pairs:
        need.update((p["T"], p["C"]))
    for g in gangs:
        need.update((g["C"], g["T"], g["A"]))
    for g in sack_groups + broken_groups:
        need.update(groups[g].values())
    need.update(x for x, _ in whiffs + stumbles)
    need.update(getups)
    need = sorted(n for n in need if n in side)
    jobs = []
    for asset in need:
        j = meta(asset)
        jobs.append((asset, os.path.join(a.bvh, side[asset][0], j["source"]["src"] + ".bvh"), int(j["source"]["frames_out"]), a.cache))
    print("loading %d captures (%d workers)..." % (len(jobs), a.jobs), flush=True)
    D = {}
    if a.jobs > 1:
        import multiprocessing as mp
        with mp.Pool(min(a.jobs, 6)) as pool:
            for asset, d in pool.imap_unordered(load_clip, jobs, chunksize=8):
                D[asset] = d
    else:
        for jb in jobs:
            asset, d = load_clip(jb)
            D[asset] = d
    MEN = {}

    def man(asset):
        if asset not in MEN:
            MEN[asset] = Man(asset, D[asset], meta(asset))
        return MEN[asset]

    # ------------------------------------------------------------------ relation check against the game's tables
    print("\n== relation check (BVH ground world vs pack_pairs.json / pack_gangs.json) ==")
    errs = collections.defaultdict(list)
    bad_rel = []
    for p in pairs:
        T, C = man(p["T"]), man(p["C"])
        k = int(round(p["Start"] * HZ))
        if k >= min(T.n, C.n):
            continue
        rT, hT = pp_root(T)
        rC, hC = pp_root(C)
        ox, oy = pp_rel(rT[k], hT[k], rC[k])
        yaw = wrap(hC[k] - hT[k])
        e = math.hypot(ox - p["Ox"], oy - p["Oy"])
        errs["pair_pos"].append(e)
        errs["pair_yaw"].append(abs(wrap(yaw - p["Yaw"])))
        if e > 0.15 or abs(wrap(yaw - p["Yaw"])) > 5:
            bad_rel.append((p["C"], round(ox, 2), round(oy, 2), round(yaw, 1), p["Ox"], p["Oy"], p["Yaw"]))
        if p.get("Roles") != "swapped":
            ex, ey = pp_rel(rC[k], hC[k], C.p[-1])
            errs["pair_end"].append(math.hypot(ex - p["EndX"], ey - p["EndY"]))
        else:
            ex, ey = pp_rel(rC[k], hC[k], rC[-1])
            errs["pair_end_swapped_root"].append(math.hypot(ex - p["EndX"], ey - p["EndY"]))
        # the body facing (up-legs) against the root heading at the contact, both men
        errs["body_vs_root"].append(abs(wrap(C.face(k) - hC[k])))
        errs["body_vs_root"].append(abs(wrap(T.face(k) - hT[k])))
    for g in gangs:
        C, T, A = man(g["C"]), man(g["T"]), man(g["A"])
        k = int(round(g["Start"] * HZ))
        rC, hC = pp_root(C)
        rT, hT = pp_root(T)
        rA, hA = pp_root(A)
        tx, ty = pp_rel(rC[k], hC[k], rT[k])
        ax_, ay_ = pp_rel(rC[k], hC[k], rA[k])
        errs["gang_T_pos"].append(math.hypot(tx - g["Tx"], ty - g["Ty"]))
        errs["gang_T_yaw"].append(abs(wrap(wrap(hT[k] - hC[k]) - g["TYaw"])))
        errs["gang_A_pos"].append(math.hypot(ax_ - g["Ax"], ay_ - g["Ay"]))
        errs["gang_A_yaw"].append(abs(wrap(wrap(hA[k] - hC[k]) - g["AYaw"])))
        if g.get("Roles") != "swapped":
            ex, ey = pp_rel(rC[k], hC[k], C.p[-1])
            errs["gang_end"].append(math.hypot(ex - g["EndX"], ey - g["EndY"]))
    for key, v in errs.items():
        v = np.array(v)
        unit_s = "deg" if "yaw" in key or key == "body_vs_root" else "m"
        print("  %-24s n %4d  median %6.3f  p90 %6.3f  max %7.3f %s" % (key, len(v), np.median(v), np.percentile(v, 90), v.max(), unit_s))
    if a.verbose:
        for b in bad_rel[:20]:
            print("   off:", b)
    print("  pairs off by > 15 cm or 5 deg: %d of %d" % (len(bad_rel), len(pairs)))

    # ------------------------------------------------------------------ the captures
    caps, skipped = [], collections.Counter()

    def pair_cap(kind, sub, C, T, k, A=None, a_hit=-1.0, wrap_t=-1.0, frame_override=None):
        F = Frame(C.p[k], C.face(k))
        mc = man_stats(C, k, F)
        mt = man_stats(T, k, F)
        ma = man_stats(A, k, F) if A is not None else None
        ox, oy = F.pt(T.p[k])
        app = math.degrees(math.atan2(oy, ox))
        tyaw = wrap(T.face(k) - C.face(k))
        a0 = max(0, k - 6)
        dt = max((k - a0) / HZ, 1.0 / HZ)
        if k - a0 < 1:
            b = min(C.n - 1, T.n - 1, 6)
            vc, vt = (C.p[b] - C.p[0]) / max(b / HZ, 1e-6), (T.p[b] - T.p[0]) / max(b / HZ, 1e-6)
        else:
            vc, vt = (C.p[k] - C.p[a0]) / dt, (T.p[k] - T.p[a0]) / dt
        u = unit(T.p[k] - C.p[k]) if np.linalg.norm(T.p[k] - C.p[k]) > 0.05 else F.x
        v_close = float((vc - vt) @ u)
        _, hand = C.carry(max(0, k - 18), max(k + 1, 12))
        sp = spot(C, k, F, hand)
        # (the run-in check: the men's pelvises at the asset's first frame, and where this file's pelvis rule puts the
        # contact against the frame used)
        d0 = float(np.linalg.norm(C.p[0] - T.p[0]))
        kd = contact_frame(C, T)
        return dict(kind=kind, sub=sub, key=C.asset, appAng=app, offX=ox, offY=oy, tYaw=tyaw, vClose=v_close,
                    spot=sp, wrapT=wrap_t, nMen=3 if A is not None else 2, c=mc, t=mt, a=ma, aHit=a_hit, d0=d0, kDetect=kd, k=k)

    def solo_cap(kind, sub, M, k, role):
        F = Frame(M.p[k], M.face(k))
        mm = man_stats(M, k, F)
        sp = None
        if role == "c":
            _, hand = M.carry(max(0, k - 18), max(k + 1, 12))
            sp = spot(M, k, F, hand)
        return dict(kind=kind, sub=sub, key=M.asset, appAng=0.0, offX=0.0, offY=0.0, tYaw=0.0, vClose=0.0, spot=sp, wrapT=-1.0,
                    nMen=1, c=mm if role == "c" else None, t=mm if role == "t" else None, a=None, aHit=-1.0)

    # 0 Tackle
    for p in keep_pairs:
        C, T = man(p["C"]), man(p["T"])
        k = int(round(p["Start"] * HZ))
        if k >= min(C.n, T.n) - 1:
            skipped["tackle: start past the end"] += 1
            continue
        caps.append(pair_cap(0, TACKLE_SUBS.index(p["Kind"]), C, T, k))

    # 1 Sack
    sack_notes = []
    for g in sack_groups:
        M = {i: man(x) for i, x in groups[g].items()}
        sc = sorted((M[i].carry(0, 18)[0], i) for i in M)
        if sc[0][0] > 0.50 or sc[1][0] < sc[0][0] + 0.06:
            # (a second look through the contact, as pack_pairs.py's w1 window; a QB in his throwing motion holds the
            # ball off his chest - the strip sacks score 0.52-0.70 against the rusher's 0.73-0.86)
            sc = sorted((M[i].carry(0, 48)[0], i) for i in M)
            if sc[0][0] > 0.72 or sc[1][0] < sc[0][0] + 0.06:
                skipped["sack: no clear QB"] += 1
                sack_notes.append((g[1], "no clear QB", [(round(s, 2), i) for s, i in sc]))
                continue
        qi = sc[0][1]
        Q = M[qi]
        cand = [i for i in M if i != qi]
        if len(cand) > 1:
            # a three-man reach sack (QB, rusher, blocker): the blocker is often driven into the QB first, so the first
            # pelvis contact can be his. The blocker faces away from the QB at the start (heads-up: ~170 deg); the rusher's
            # hands reach the QB's torso (his ball sockets within ~0.1 m of Spine3 / Hips, the blocker's stay on the rusher)
            def bearing0(X):
                b = []
                for f in range(min(9, X.n, Q.n)):
                    d = Q.p[f] - X.p[f]
                    b.append(abs(wrap(ang(d) - X.face(f))))
                return float(np.median(b))

            def hand_reach(X):
                n = min(X.n, Q.n)
                return min(float(np.linalg.norm(X.D[s][:n] - Q.D[j][:n], axis=1).min())
                           for s in ("LeftFootball", "RightFootball") for j in ("Spine3", "Hips"))
            facing = [i for i in cand if bearing0(M[i]) <= 90.0]
            if facing:
                cand = facing
            cand = [min(cand, key=lambda i: hand_reach(M[i]))]
        ti = cand[0]
        k = contact_frame(Q, M[ti])
        if k is None:
            skipped["sack: no contact"] += 1
            continue
        if min(Q.n, M[ti].n) - 1 - k < 18:
            skipped["sack: under 0.6 s after the contact"] += 1
            continue
        others = [i for i in M if i not in (qi, ti)]
        A = M[others[0]] if others else None
        dz = np.where(Q.z[k:] < WRAP_Z)[0]
        wrap_t = float(dz[0] / HZ) if len(dz) else -1.0
        a_hit = -1.0
        if A is not None:
            ca = contact_frame(Q, A, k)
            a_hit = (ca - k) / HZ if ca is not None else -1.0
        F = Frame(Q.p[k], Q.face(k))
        endx, _ = F.pt(Q.p[-1])
        ox, oy = F.pt(M[ti].p[k])
        if A is None and re.search("break", g[1], re.I) and Q.z[k:].min() > BROKEN_Z:
            # (Sack_Tackle_Strip_*_Breaks_Tackle: the QB shakes the sack off and stays up - a broken tackle)
            caps.append(pair_cap(3, 0, Q, M[ti], k))
            caps[-1]["src_cat"] = g[0]
            sack_notes.append((g[1], "-> Broken (QB stays up)", [(round(s, 2), i) for s, i in sc]))
            continue
        sub = bearing_sub(math.degrees(math.atan2(oy, ox)), endx, g[1])
        cap = pair_cap(1, sub, Q, M[ti], k, A=A, a_hit=a_hit, wrap_t=wrap_t)
        caps.append(cap)
        sack_notes.append((g[1], "QB P%02d tackler P%02d%s contact %.2f s" % (qi, ti, " third P%02d" % others[0] if others else "", k / HZ),
                           [(round(s, 2), i) for s, i in sc]))

    # 2 Whiff
    for asset, f in whiffs:
        M = man(asset)
        caps.append(solo_cap(2, dcode_sub(asset), M, min(f, M.n - 1), "t"))

    # 3 Broken
    brk_rej = collections.Counter()
    for g in broken_groups:
        M = {i: man(x) for i, x in groups[g].items()}
        (i1, A1), (i2, A2) = sorted(M.items())
        k = contact_frame(A1, A2)
        if k is None:
            brk_rej["no contact"] += 1
            continue
        w0, w1 = max(k, 12), k + 30
        s1, s2 = (A1.carry(0, w0)[0], A1.carry(0, w1)[0]), (A2.carry(0, w0)[0], A2.carry(0, w1)[0])
        if min(s1[0], s2[0]) > 0.50 and min(s1[1], s2[1]) > 0.50:
            brk_rej["no ball"] += 1
            continue
        if abs(s1[0] - s2[0]) < 0.06:
            brk_rej["no clear carrier"] += 1
            continue
        C, T = (A1, A2) if s1[0] < s2[0] else (A2, A1)
        if min(C.n, T.n) - 1 - k < 18:
            brk_rej["under 0.6 s after the contact"] += 1
            continue
        if C.z[k:].min() <= BROKEN_Z:
            brk_rej["carrier goes down"] += 1
            continue
        # (the carrier's move by name, or the review's where the name does not say it: pack_fix.json "tackle_sub")
        caps.append(pair_cap(3, int(fix.get("tackle_sub", {}).get(g[1], move_sub(g[1]))), C, T, k))
        caps[-1]["src_cat"] = g[0]

    # 4 Stumble
    for asset, f in stumbles:
        M = man(asset)
        caps.append(solo_cap(4, dcode_sub(asset), M, min(f, M.n - 1), "c"))

    # 5 Gang
    for g in keep_gangs:
        C, T, A = man(g["C"]), man(g["T"]), man(g["A"])
        k = int(round(g["Start"] * HZ))
        ca = contact_frame(C, A)
        a_hit = max(0.0, (ca - k) / HZ) if ca is not None else -1.0
        F = Frame(C.p[k], C.face(k))
        endx, _ = F.pt(C.p[-1])
        ox, oy = F.pt(T.p[k])
        sub = bearing_sub(math.degrees(math.atan2(oy, ox)), endx, "")
        cap = pair_cap(5, sub, C, T, k, A=A, a_hit=a_hit)
        cap["aHit_json"] = g["AHit"]
        cap["swapped"] = g.get("Roles") == "swapped"
        caps.append(cap)

    # ------------------------------------------------------------------ get-up durations (GetUps)
    gu = {0: [], 1: []}
    gu45 = {0: [], 1: []}
    gu_list = []  # (asset, face up, rise s from its onset to 0.85 m, onset s): the report's
    for asset in getups:
        M = man(asset)
        z = M.z
        if z[0] >= DOWN_Z or z.max() <= UP_Z:
            continue
        below = np.where(z < DOWN_Z)[0]
        ups = np.where(z > UP_Z)[0]
        ups = ups[ups > below[0]]
        if not len(ups):
            continue
        g85 = int(ups[0])
        lastd = int(below[below < g85][-1])
        zl = float(z[:lastd + 1].min())
        on = np.where(z[:lastd + 1] <= zl + 0.05)[0]
        onset = int(on[-1])
        fu = 1 if float(np.mean(M.chest_up[:max(1, min(6, onset + 1))])) > 0 else 0
        t85 = crossing(z, g85 - 1, UP_Z)
        gu[fu].append((t85 - onset) / HZ)
        gu_list.append((asset, fu, (t85 - onset) / HZ, onset / HZ))
        gu45[fu].append((t85 - crossing(z, lastd, DOWN_Z)) / HZ)
    k_up = float(np.median(gu[1])) if gu[1] else 1.6
    k_down = float(np.median(gu[0])) if gu[0] else 1.4

    # ------------------------------------------------------------------ dropped: roots that jump (2026-11-30)
    # (a man's root stepping more than JUMP_M between the path's 10 Hz points: the capture's root pops on screen)
    jumpers = []
    for c in caps:
        if c["kind"] in (0, 1, 3, 5):
            j = max(c[r]["jump"] for r in ("c", "t", "a") if c[r] is not None)
            if j > JUMP_M:
                jumpers.append((KINDS[c["kind"]], c["key"], round(j, 2), round(max(c[r]["step10"] for r in ("c", "t", "a") if c[r] is not None), 2)))
    caps = [c for c in caps if not (c["kind"] in (0, 1, 3, 5) and max(c[r]["jump"] for r in ("c", "t", "a") if c[r] is not None) > JUMP_M)]

    # ------------------------------------------------------------------ report
    caps.sort(key=lambda c: (c["key"], c["kind"], c["sub"], c["t"]["asset"] if c["t"] else ""))
    print("\n== dropped: a root step out of line with its neighbours by over %.2f m in a frame (%d; kind, key, jump m, largest 0.1 s step m) ==" % (JUMP_M, len(jumpers)))
    for j in jumpers:
        print("  ", j)
    print("\n== run-in (two- and three-man captures: the asset's frames before the contact) ==")
    for kd in (0, 1, 3, 5):
        L = [c for c in caps if c["kind"] == kd]
        if not L:
            continue
        st = np.array([c["c"]["start"] for c in L])
        d0 = np.array([c["d0"] for c in L])
        early = sum(1 for c in L if c["kDetect"] is not None and c["kDetect"] < c["k"] - 1)
        late = sum(1 for c in L if c["kDetect"] is not None and c["kDetect"] > c["k"] + 1)
        print("  %-7s %3d: contact at asset s p50 %.2f p90 %.2f; under 0.15 s %d, under 0.30 s %d; pelvises within 0.9 m at the first frame %d (p50 %.2f m);"
              " this file's pelvis rule earlier than the contact used %d, later %d" % (
                  KINDS[kd], len(L), np.median(st), np.percentile(st, 90), int((st < 0.15).sum()), int((st < 0.30).sum()),
                  int((d0 < CONTACT_D).sum()), np.median(d0), early, late))
    print("\n== gang captures: each man's root jump over the whole clip (m, at s from the contact) and pelvis step over 0.1 s (m) ==")
    for c in sorted((c for c in caps if c["kind"] == 5), key=lambda c: -max(c[r]["jumpAll"] for r in ("c", "t", "a"))):
        print("   %-62s %s" % (c["key"], "  ".join("%s %.2f@%+.2f / %.2f" % (r, c[r]["jumpAll"], c[r]["jumpAt"], c[r]["stepAll"]) for r in ("c", "t", "a"))))
    print("\n== held up: the ball down past %.1f s after the contact (tackle / sack / gang) ==" % LONG_SPOT)
    for c in caps:
        if c["kind"] in (0, 1, 5) and c["spot"] and c["spot"][0] > LONG_SPOT:
            print("   %-7s %-70s spotT %.2f downT %.2f" % (KINDS[c["kind"]], c["key"], c["spot"][0], c["c"]["downT"]))
    getup_report(caps, gu_list, k_up, k_down)
    print("\n== coverage ==")
    by = collections.Counter((c["kind"], c["sub"]) for c in caps)
    for kd in range(6):
        row = {s: by[(kd, s)] for s in range(6) if by[(kd, s)]}
        names = TACKLE_SUBS if kd in (0, 1, 5) else ("none", "truck", "stiffarm", "spin", "hurdle", "juke") if kd == 3 else \
            ("front", "-", "behind", "right", "left", "-")
        print("  %-8s %4d   %s" % (KINDS[kd], sum(row.values()), "  ".join("%s %d" % (names[s], v) for s, v in row.items())))
    print("  skipped:", dict(skipped), " broken candidates rejected:", dict(brk_rej), "of", len(broken_groups))
    sk = [c for c in caps if c["kind"] == 1]
    wt = np.array([c["wrapT"] for c in sk])
    print("  sacks: %d; QB under 0.6 m: %d (wrapT >= 0.1 s: %d, ~0 (starts mid-fall): %d), never: %d; wrapT median %.2f p10 %.2f p90 %.2f" % (
        len(sk), int((wt >= 0).sum()), int((wt >= 0.1).sum()), int(((wt >= 0) & (wt < 0.1)).sum()), int((wt < 0).sum()),
        np.median(wt[wt >= 0]) if (wt >= 0).any() else -1, np.percentile(wt[wt >= 0], 10) if (wt >= 0).any() else -1,
        np.percentile(wt[wt >= 0], 90) if (wt >= 0).any() else -1))
    if a.verbose:
        for s in sack_notes:
            print("   sack", s)
    print("  broken by source category:", dict(collections.Counter(c.get("src_cat") for c in caps if c["kind"] == 3)))
    print("\n== sanity ==")
    tk = [c for c in caps if c["kind"] == 0]
    dn = [c for c in tk if c["spot"]]
    print("  tackles: %d, carrier touches down (spotT >= 0): %d (%.0f%%); pelvis under 0.45 (downT >= 0): %d" % (
        len(tk), len(dn), 100.0 * len(dn) / max(1, len(tk)), sum(1 for c in tk if c["c"]["downT"] >= 0)))
    if dn:
        sd = np.array([math.hypot(c["spot"][1], c["spot"][2]) for c in dn])
        st = np.array([c["spot"][0] for c in dn])
        print("  spot distance from the contact: median %.2f p90 %.2f m; spotT median %.2f p90 %.2f s" % (
            np.median(sd), np.percentile(sd, 90), np.median(st), np.percentile(st, 90)))
    for role in ("c", "t"):
        lt = np.array([c[role]["lieT"] for c in tk if c[role]["downT"] >= 0])
        ut = np.array([c[role]["upT"] for c in tk if c[role]["downT"] >= 0 and c[role]["upT"] > 0])
        ends = sum(1 for c in tk if c[role]["downT"] >= 0 and c[role]["upT"] == 0)
        print("  tackle %s: down %d, lieT median %.2f p90 %.2f s; up inside the capture %d (upT median %.2f), ends down %d" % (
            "carriers" if role == "c" else "tacklers", len(lt), np.median(lt), np.percentile(lt, 90), len(ut),
            np.median(ut) if len(ut) else -1, ends))
    for kd in (1, 3, 4, 5):
        L = [c for c in caps if c["kind"] == kd]
        print("  %-8s carrier touches down %d of %d" % (KINDS[kd], sum(1 for c in L if c["spot"]), len(L)))
    st_ok = sum(1 for c in caps if c["kind"] == 4 and man(c["key"]).carry(0, max(int(round(c["c"]["start"] * HZ)), 12))[0] < 0.5)
    print("  stumbles whose man holds the ball before the moment: %d of %d" % (st_ok, sum(1 for c in caps if c["kind"] == 4)))
    gk = [c for c in caps if c["kind"] == 5]
    for sw in (False, True):
        dh = np.array([abs(c["aHit"] - c["aHit_json"]) for c in gk if c["swapped"] == sw])
        if len(dh):
            print("  gang aHit vs json AHit (%s rows, %d): median %.2f p90 %.2f s%s" % (
                "re-roled" if sw else "original", len(dh), np.median(dh), np.percentile(dh, 90),
                "  (the json keeps the old carrier's AHit)" if sw else ""))
    print("  get-ups (GetUps, single-man, start down): face up %d median %.2f s (0.45->0.85 m: %.2f), face down %d median %.2f s (%.2f)" % (
        len(gu[1]), k_up, np.median(gu45[1]) if gu45[1] else -1, len(gu[0]), k_down, np.median(gu45[0]) if gu45[0] else -1))

    # ------------------------------------------------------------------ the header
    def f3(v):
        s = "%.3f" % v
        s = s.rstrip("0")
        if s in ("-0.", "-0"):
            s = "0."
        return s + "f"

    path_rows = []

    def man_c(m):
        if m is None:
            return '{"", 0.f, 0.f, 0.f, 0.f, -1.f, -1.f, 0.f, -1, 0.f, 0.f, 0, 0, 0, 0}'
        p0 = len(path_rows)
        path_rows.extend(m["path"])
        q0 = len(path_rows)
        path_rows.extend(m.get("pre", []))
        return '{"%s", %s, %s, %s, %s, %s, %s, %s, %d, %s, %s, %d, %d, %d, %d}' % (
            m["asset"], f3(m["start"]), f3(m["len"]), f3(m["speed"]), f3(m["minZ"]), f3(m["downT"]), f3(m["lieT"]), f3(m["upT"]),
            m["faceUp"], f3(m["restX"]), f3(m["restY"]), p0, len(m["path"]), q0, len(m.get("pre", [])))

    cap_lines = []
    for c in caps:
        sp = c["spot"] or (-1.0, 0.0, 0.0)
        cap_lines.append('  {"%s", %d, %d, %s, %s, %s, %s, %s, %s, %s, %s, %s, %d,\n   %s,\n   %s,\n   %s, %s},' % (
            c["key"], c["kind"], c["sub"], f3(c["appAng"]), f3(c["offX"]), f3(c["offY"]), f3(c["tYaw"]), f3(c["vClose"]),
            f3(sp[0]), f3(sp[1]), f3(sp[2]), f3(c["wrapT"]), c["nMen"], man_c(c["c"]), man_c(c["t"]), man_c(c["a"]), f3(c["aHit"])))
    pl = []
    line = "  "
    for (t, x, y, h) in path_rows:
        item = "{%s, %s, %s, %s}, " % (f3(t), f3(x), f3(y), f3(h))
        if len(line) + len(item) > 140:
            pl.append(line.rstrip()); line = "  "
        line += item
    if line.strip():
        pl.append(line.rstrip())
    today = datetime.date.today().isoformat()
    hdr = """#pragma once
// GENERATED by Tools/Anim/tackle_table.py (%s, inputs: pack_pairs.json %d rows / %d kept, pack_gangs.json %d / %d kept,
// pack_index.json, RawArt/Anim/PackHero sidecars, D:/MaddenRef/MocapPack/BVH Tackles + BrokenTackles + BallCarrier + GetUps)
// - do not edit; re-run the tool.
// Contact frame: origin the carrier's pelvis ground point at the contact, x his body facing, y his left (m, deg, + left);
// solo kinds: the man's own pelvis and facing at the moment. Times in asset seconds (start) or seconds after the contact.
// Path points: pelvis ground point and the capture's root heading (the yaw the renderer's root plays), 10 Hz from the
// contact to his capture's end (at most 6 s, the end appended); pre0 / preN the asset's frames before the contact, 10 Hz
// from its first frame (t < 0), for a run-in. lieT -1 / faceUp -1: never down (rest = his last frame). Captures whose root
// steps out of line with its neighbours by over 0.30 m in a 30 Hz frame after the contact (second difference, the last two
// frames aside) are left out.
// Keys are the carrier's asset (solo: the man's); a key can repeat across kinds (a BrokenTackles __P01 is both a broken
// tackle's carrier and a stumble). Sacks from three-man captures keep the third man (the blocker) in `a`.
namespace tag {
namespace tkcap {
enum Kind : int { Tackle = 0, Sack = 1, Whiff = 2, Broken = 3, Stumble = 4, Gang = 5 };
struct PathPt { float t, x, y, face; };
struct Man {
  const char* asset;  // "" when absent
  float start, len, speed, minZ, downT, lieT, upT;
  int faceUp;
  float restX, restY;
  int path0, pathN;   // into kPath
  int pre0, preN;     // into kPath: the run-in, 10 Hz from the asset's first frame to the contact (t < 0; none: starts at it)
};
struct Cap {
  const char* key;    // carrier's asset (solo: the man's asset)
  int kind, sub;
  float appAng, offX, offY, tYaw, vClose;
  float spotT, spotX, spotY;
  float wrapT;        // sacks: s from contact to the QB going down (else -1)
  int nMen;           // 1 solo, 2 pair, 3 gang
  Man c, t, a;        // carrier, tackler, assist (whiff: the defender in t; stumble: the carrier in c)
  float aHit;         // gang: s after contact the assist hits (else -1)
};
constexpr float kGetUpFaceUp = %s, kGetUpFaceDown = %s;
""" % (today, len(pairs), len(keep_pairs), len(gangs), len(keep_gangs), f3(k_up), f3(k_down))
    body = hdr + "inline constexpr PathPt kPath[] = {\n" + "\n".join(pl) + "\n};\n" + \
        "inline constexpr Cap kCaps[] = {\n" + "\n".join(cap_lines) + "\n};\n" + \
        "inline constexpr int kNumCaps = sizeof(kCaps) / sizeof(kCaps[0]);\n}  // namespace tkcap\n}  // namespace tag\n"
    with open(a.out, "w", newline="\n") as f:
        f.write(body)
    # the carriers' recovery, a table of its own beside kCaps (Sim/Tackle.cpp checks it is in step, key by key)
    print("\n== carrier recovery (s after the contact he is back in his stride; never: the capture's end) ==")
    for kd in (3, 4):
        L = [c["c"] for c in caps if c["kind"] == kd and c["c"] is not None]
        r = np.array([m["recT"] for m in L if m["recOk"]])
        print("  %-8s %3d: back in stride %d (p10 %.2f p50 %.2f p90 %.2f s; never out of it %d), never back %d" % (KINDS[kd], len(L), len(r),
              *(np.percentile(r, [10, 50, 90]) if len(r) else (-1, -1, -1)), int((np.abs(r - REC_MIN) < 1e-6).sum()), len(L) - len(r)))
    rec_lines = []
    for c in caps:
        m = c["c"] if c["kind"] in (3, 4) else None
        rec_lines.append('  {"%s", %d, %s, %d},' % (c["key"], c["kind"], f3(m["recT"]) if m else "-1.f", 1 if m and m["recOk"] else 0))
    rec_body = """#pragma once
// GENERATED by Tools/Anim/tackle_table.py (%s) beside TackleCaps.h, in kCaps' order - do not edit; re-run the tool.
// car: s after the contact a broken tackle's or a stumble's carrier is back in his stride (the first of %.1f s of frames
// from %.1f s on with his pelvis within %.2f m of its height before the contact, his trunk within %.0f deg of upright,
// both feet within %.2f m of the pelvis' ground point and the pelvis at %.0f %% of his speed before the contact, %.1f to
// %.1f m/s); carOk 0: never in the capture (car = its end, at most %.0f s). -1 for the kinds that put him down.
namespace tag {
namespace tkcap {
struct Rec { const char* key; int kind; float car; int carOk; };
inline constexpr Rec kRec[] = {
%s
};
inline constexpr int kNumRec = sizeof(kRec) / sizeof(kRec[0]);
}  // namespace tkcap
}  // namespace tag
""" % (today, REC_HOLD, REC_MIN, REC_DROP, REC_TILT, REC_FEET, REC_SPEED * 100, REC_VMIN, REC_VMAX, PATH_MAX, "\n".join(rec_lines))
    rec_out = a.rec_out or os.path.join(os.path.dirname(a.out), "TackleRecover.h")
    with open(rec_out, "w", newline="\n") as f:
        f.write(rec_body)
    print("wrote %s: %d rows" % (rec_out, len(rec_lines)))
    if a.dump:
        with open(a.dump, "w") as f:
            json.dump(caps, f, indent=0)
    print("\nwrote %s: %d captures, %d path points, %.2f MB" % (a.out, len(caps), len(path_rows), len(body) / 1e6))


if __name__ == "__main__":
    main()
