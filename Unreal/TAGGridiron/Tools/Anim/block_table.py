"""Bake the pack's two-man block captures into the sim's block table (Source/TAGGridiron/Sim/BlockCaps.h).

Step 6 of the handoff rebuild (blocks and line play, as step 5 did tackles): the sim commits a block's scenes - the
engagement's opening, a rusher's win, a stoned move, a run block's pancake, a defender getting off a run block - to one of
these captures, and moves both men on its root paths; the renderer plays the capture by its key.

  python -I block_table.py [--data <TAGGridiron project>] [--bvh D:/MaddenRef/MocapPack/BVH] [--out <header>] [--jobs 3]

Inputs: Content/TAG/AnimH/Pack/pack_blocks.json (the two-man block rows: A = __P01, B = __P02; and pack_fix.json's
"blocks_add" - block captures filed under Tackles), the PackHero sidecars
(source BVH, frames out), the BVH (ground world: x, -z, y up; both men of a capture share one world), and pack_fix.json
(Tools/Anim/catalog_apply.py: the visual review's blocker / defender, kind and never-picked captures, over the checks below).

Per capture:
  roles   which man is the blocker and which the defender, from how each moves against the way he faces over the rep
          (his root's progress along his own facing from the contact to the rep's end): in a pass rep the rusher gains
          ground and the blocker gives it; in a run rep the winner the name gives (OffWin / DefWin) out-gains the other;
          a name with no winner in it is read as a run block driven by the blocker. Checked against the pack's own naming
          (Dline_ / DL_ / DefMove: P01 the defender; every other pair: P01 the blocker) - the swaps are listed.
  contact the first frame the pelvises are within CONTACT_D; a pass set that opens engaged (pelvises within ENGAGED_D at
          its first frame): the clip's first
  frame   origin the defender's pelvis ground point at the contact, x his facing there (thighs), y his left; times in s
          after the contact; each man's path is his pelvis ground point and his root's heading, 10 Hz to his clip's end
  evT     the scene's own moment, s after the contact: a win - the rusher's pelvis past the blocker's along the rusher's
          facing, or the two apart past SEP_D; a stoned rep - the pelvises nearest; a pancake - the defender's pelvis under
          DOWN_Z; a defender off a run block - apart past SEP_D; an engagement's opening - the engaged span's end
  span    the engaged span (contact to apart / a man down / the clip's end)
  side    a rusher's win: +1 past the blocker on the rusher's left, -1 on his right
  move    the defender's move by geometry (the pack's names carry none): Spin / ArmOver (swim, club, swipe) / Corner / None
  PassShed a rusher backing off his block to chase (Disengage_Left): apart, not past
  pick    0: kept in the table, never picked (pass-pro pancakes - three captures that would repeat on screen; cuts, whams,
          both men down, the unclassified)
"""
import argparse, json, math, os, sys
from concurrent.futures import ProcessPoolExecutor
import numpy as np

HERE = os.path.dirname(os.path.abspath(__file__))
PROJ = os.path.abspath(os.path.join(HERE, "..", ".."))
HZ, PATH_HZ = 30.0, 10.0
CONTACT_D, SEP_D, DOWN_Z, UP_Z = 0.95, 1.6, 0.45, 0.85
ENGAGED_D = 1.35  # m: a pass set whose pelvises start this close opens engaged (hands on at arm's length)
PANCAKE_FWD = 1.0  # m: a pancake whose defender is carried further forward than this is a stumble, not a man put down
GAIN_D = 0.5  # m the winner out-gains the loser for the progress check to read
KINDS = ["PassLoop", "PassHold", "PassBull", "PassWin", "PassWinBig", "PassPancake", "PassShed", "RunOff", "RunDef", "RunPancake", "RunShed",
         "RunReach", "RunSeal", "Cut", "Wham", "BothDown", "Other"]
JOINTS = ("AITrajectory", "Hips", "LeftUpLeg", "RightUpLeg", "Head", "LeftHand", "RightHand")
MOVES = ["None", "Spin", "ArmOver", "Corner"]
SPIN_DEG, CORNER_DEG, ARM_UP = 270.0, 100.0, 0.1


def load(args):
    asset, path, n_out, tt = args
    sys.path.insert(0, tt)
    import tackle_table as T
    joints, data, ft = T.read_bvh(path)
    J = T.fk(joints, data, JOINTS)
    nf = data.shape[0]
    src_t = np.arange(nf) * ft
    dst_t = np.minimum(np.arange(n_out) / HZ, (nf - 1) * ft)
    out = {}
    for w in JOINTS:
        P = T.to_ground(J[w][0])
        out[w] = np.stack([np.interp(dst_t, src_t, P[:, a]) for a in range(3)], axis=1)
    X = J["AITrajectory"][1][:, :, 0]
    g = np.stack([X[:, 0], -X[:, 2]], axis=1)
    g = np.stack([np.interp(dst_t, src_t, g[:, a]) for a in range(2)], axis=1)
    out["rootF"] = g / (np.linalg.norm(g, axis=1, keepdims=True) + 1e-9)
    return asset, out


def facing(D, i, half=2):
    a, b = max(0, i - half), min(len(D["Hips"]), i + half + 1)
    r = (D["RightUpLeg"][a:b, :2] - D["LeftUpLeg"][a:b, :2]).mean(0)
    f = np.array([-r[1], r[0]])
    return f / (np.linalg.norm(f) + 1e-9)


def mirror(c, i):
    """Capture c (table index i) mirrored: its men's <asset>_MIR, the frame's y and every heading negated, the side swapped
    (the table has no left / right hand fields to swap)."""
    m = dict(c, name=c["name"] + "_MIR", side=-c["side"], off=(c["off"][0], -c["off"][1]), mirrored=1, src=i)
    m["men"] = {r: (x[0] + "_MIR", x[1], x[2], x[3], [(t, px, -py, -h) for (t, px, py, h) in x[4]]) for r, x in c["men"].items()}
    return m


def emit(caps):
    """The path and capture arrays of a table (the types are bkcap's)."""
    pts, lines = [], []

    def man(m):
        asset, start, ln, dn, pth = m
        p0 = len(pts)
        pts.extend(pth)
        return '{"%s", %.3ff, %.3ff, %.3ff, %d, %d}' % (asset, start, ln, dn, p0, len(pth))
    for c in caps:
        lines.append('  {"%s", %s, %d, %d, %.3ff, %.3ff, %.3ff, %.3ff, %d, %s, %.3ff, %d, %d, %.3ff,\n   %s,\n   %s},' % (
            c["name"], "k" + c["kind"], c["pick"], c["side"], c["evT"], c["span"], c["off"][0], c["off"][1], c["swapped"],
            "kMv" + c["move"], c["moveT"], c["mirrored"], c["src"], c["gap0"], man(c["men"]["b"]), man(c["men"]["d"])))
    body = "inline constexpr PathPt kPath[] = {\n" + "\n".join("  {%.3ff, %.3ff, %.3ff, %.1ff}," % p for p in pts) + "\n};\n"
    body += "inline constexpr Cap kCaps[] = {\n" + "\n".join(lines) + "\n};\n"
    body += "constexpr int kNumCaps = %d;\n" % len(caps)
    return body


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--data", default=PROJ)
    ap.add_argument("--bvh", default=os.environ.get("TAG_MOCAP_BVH", r"D:\MaddenRef\MocapPack\BVH"))
    ap.add_argument("--out", default=os.path.join(PROJ, "Source", "TAGGridiron", "Sim", "BlockCaps.h"))
    ap.add_argument("--jobs", type=int, default=3)
    ap.add_argument("--mirror-list", default=os.path.join(HERE, "block_mirror.txt"),
                    help="captures (pack_blocks Name, one a line, # comments) whose mirrored copies (<asset>_MIR) are imported: each gets a mirrored entry")
    ap.add_argument("--fixture", default=os.path.join(PROJ, "Tools", "BlockMirrorFixture.h"),
                    help="SimTests' fixture: the pass captures and a mirrored entry for every pass win, whatever the list holds ('' none)")
    a = ap.parse_args()
    pack = os.path.join(a.data, "Content", "TAG", "AnimH", "Pack")
    rows = json.load(open(os.path.join(pack, "pack_blocks.json"), encoding="utf-8"))
    # the catalog's reviewed overrides (Tools/Anim/catalog_apply.py): the blocker / defender, the kind, never picked; and
    # the block captures filed under another category ("blocks_add": the reach "tackles" with no ball - a lineman put
    # down by a lineman - in Tackles)
    fx = os.path.join(pack, "pack_fix.json")
    fix = json.load(open(fx, encoding="utf-8")) if os.path.exists(fx) else {}
    review, fix_out = fix.get("blocks", {}), fix.get("out", {})
    have = {r["Name"] for r in rows}
    rows = rows + [{"Name": n, "A": d["A"], "B": d["B"]} for n, d in sorted(fix.get("blocks_add", {}).items()) if n not in have]
    side = {}
    for cat in ("Blocking", "Tackles"):
        raw = os.path.join(a.data, "RawArt", "Anim", "PackHero", cat)
        side.update({f[:-5]: (cat, os.path.join(raw, f)) for f in os.listdir(raw) if f.startswith("A_TAG_Pack_") and f.endswith(".json")})
    todo, meta, skipped = [], {}, []
    for r in rows:
        for x in (r["A"], r["B"]):
            if x in meta or x not in side: continue
            j = json.load(open(side[x][1]))
            s = j["source"]
            p = os.path.join(a.bvh, side[x][0], s["src"] + ".bvh")
            if not os.path.exists(p) or s.get("mirror") or abs(s.get("time_scale", 1.0) - 1.0) > 1e-6:
                skipped.append(x); continue
            meta[x] = j
            todo.append((x, p, int(s["frames_out"]), HERE))
    M = {}
    with ProcessPoolExecutor(a.jobs) as ex:
        for x, out in ex.map(load, todo, chunksize=4):
            M[x] = out
    caps, swaps, notes, unverified = [], [], [], []
    for r in rows:
        name, A, B = r["Name"], r["A"], r["B"]
        if A not in M or B not in M:
            notes.append("%s: a man not loaded" % name); continue
        n = min(len(M[A]["Hips"]), len(M[B]["Hips"]))
        P = {x: M[x]["Hips"][:n] for x in (A, B)}
        d = np.linalg.norm(P[A][:, :2] - P[B][:, :2], axis=1)
        hit = np.where(d < CONTACT_D)[0]
        k = int(hit[0]) if len(hit) else int(np.argmin(d))
        # a pass set that opens engaged at arm's length (the Dline_ / DL_ pairs start in the rep, pelvises 1.1-1.3 m apart):
        # the contact is the clip's first frame, or a win's moment would be read from inside the move
        nl0 = name.lower()
        if d[0] < ENGAGED_D and any(t in nl0 for t in ("dline_passblock", "dl_move", "passblock", "defmove")): k = 0
        # the engaged span: to the two apart, a man down, or the clip's end
        end, why = n - 1, "end"
        for i in range(k, n):
            if P[A][i, 2] < DOWN_Z or P[B][i, 2] < DOWN_Z: end, why = i, "down"; break
            if d[i] > SEP_D: end, why = i, "apart"; break
        # roles: the pack's naming (Dline_ / DL_ / DefMove / RunBlock_: P01 the defender - the renderer's own reading of the Dline_ ones, and every RunBlock_ pair the checks below can read says so too; the rest: P01 the
        # blocker), checked against what the men do where the name says who wins (pass: _Win the rusher, _Loss the blocker -
        # the Dline_ captures are named from the defensive lineman's side; run: OffWin / DefWin):
        #   down      the one man who goes to the turf is the loser
        #   progress  the winner out-gains the loser along his own facing over the whole capture (from its first frame,
        #             as he faced then) by GAIN_D at least - a rusher's win runs past the blocker after the two part
        # A pair is read the other way round only when every check it has says so; with none it is left as named.
        nl = name.lower()
        passRep = any(t in nl for t in ("dline_passblock", "dl_move", "passblock", "jumpsidepass", "defmove"))
        offwin, defwin = "offwin" in nl, "defwin" in nl
        expect_def = A if any(nl.startswith(t) for t in ("dline_", "dl_", "defmove", "runblock_")) else B
        expect_blk = B if expect_def == A else A
        winner = None  # "d" / "b"
        if passRep and "_win" in nl: winner = "d"
        elif passRep and "_loss" in nl: winner = "b"
        elif defwin: winner = "d"
        elif offwin: winner = "b"
        votes = []
        if winner:
            downs = [x for x in (A, B) if P[x][:, 2].min() < DOWN_Z]
            if len(downs) == 1:
                loser = downs[0]
                # (the named loser is down: the naming holds)
                named_loser = expect_blk if winner == "d" else expect_def
                votes.append(loser == named_loser)
            prog = {}
            for x in (A, B):
                f = facing(M[x], 0)
                prog[x] = float((M[x]["Hips"][len(M[x]["Hips"]) - 1, :2] - M[x]["Hips"][0, :2]) @ f)
            if abs(prog[A] - prog[B]) >= GAIN_D:
                gainer = A if prog[A] > prog[B] else B
                named_winner = expect_def if winner == "d" else expect_blk
                votes.append(gainer == named_winner)
        swapped = bool(votes) and not any(votes)
        # the visual review's reading where it settled the roles (pack_fix.json "blocks", Tools/Anim/catalog_apply.py): over the checks
        rv = review.get(name, {})
        if rv.get("def"):
            want = A if rv["def"] == "P01" else B
            if (want != expect_def) != swapped:
                notes.append("%s: the review reads %s as the defender (the checks %s)" % (name, rv["def"], votes))
            swapped = want != expect_def
        elif not votes: unverified.append(name)
        dfd = (expect_blk if swapped else expect_def)
        blk = B if dfd == A else A
        if swapped: swaps.append("%s (named P0%d the defender; the checks: %s)" % (name, 1 if expect_def == A else 2, votes))
        # the frame: the defender's pelvis at the contact, x his facing
        fd = facing(M[dfd], k)
        O = P[dfd][k, :2]
        def loc(p):
            v = np.asarray(p[:2]) - O
            return float(v @ fd), float(fd[0] * v[1] - fd[1] * v[0])
        H = math.degrees(math.atan2(fd[1], fd[0]))
        def path(x):
            out = []
            ts = list(np.arange(0.0, (n - 1 - k) / HZ + 1e-6, 1.0 / PATH_HZ))
            if (n - 1 - k) / HZ - ts[-1] > 0.02: ts.append((n - 1 - k) / HZ)
            tt = np.arange(n) / HZ
            rh = np.unwrap(np.arctan2(M[x]["rootF"][:n, 1], M[x]["rootF"][:n, 0]))
            for t in ts:
                ta = k / HZ + t
                px, py = np.interp(ta, tt, P[x][:, 0]), np.interp(ta, tt, P[x][:, 1])
                lx, ly = loc((px, py))
                h = math.degrees(np.interp(ta, tt, rh)) - H
                h = (h + 180) % 360 - 180
                out.append((float(t), lx, ly, h))
            return out
        def downT(x):
            dn = np.where(P[x][k:, 2] < DOWN_Z)[0]
            return float(dn[0] / HZ) if len(dn) else -1.0
        dDown, bDown = downT(dfd), downT(blk)
        # the kind
        if "headsup_base_loop" in nl or "jumpsidepass" in nl: kind = "PassLoop"
        elif "win_aggressive" in nl: kind = "PassWinBig"
        elif "to_left_win" in nl: kind = "PassWin"
        elif "disengage_left" in nl: kind = "PassShed"  # the rusher backs off his man to his left (to chase), not past him
        elif "loss_aggressive" in nl: kind = "PassPancake"
        elif "dl_move_bullrush" in nl: kind = "PassBull"
        elif "stationary_to_right_loss" in nl: kind = "PassHold"
        elif "cut" in nl: kind = "Cut"
        elif "wham" in nl: kind = "Wham"
        elif dDown >= 0 and bDown >= 0: kind = "BothDown"
        elif dDown >= 0 and not passRep: kind = "RunPancake"
        elif "reach" in nl: kind = "RunReach"
        elif "seal" in nl: kind = "RunSeal"
        elif "disengage_passive" in nl: kind = "RunShed"
        elif defwin and why == "apart": kind = "RunShed"
        elif defwin: kind = "RunDef"
        elif offwin and bDown < 0: kind = "RunOff"
        else: kind = "Other"
        if rv.get("kind"): kind = rv["kind"]  # (the review's: a JumpSidePass is a rusher's side-step win, not a loop)
        # its moment
        rel = P[dfd][:, :2] - P[blk][:, :2]
        if kind in ("PassWin", "PassWinBig"):
            past = [i for i in range(k, n) if float(rel[i] @ fd) > 0 or d[i] > SEP_D]
            evT = (past[0] - k) / HZ if past else (end - k) / HZ
        elif kind in ("PassHold", "PassBull", "PassLoop"):
            evT = float(np.argmin(d[k:end + 1]) / HZ)
        elif kind in ("PassPancake", "RunPancake"):
            evT = dDown
        elif kind == "RunShed":
            evT = (end - k) / HZ
        else:
            evT = (end - k) / HZ
        sideW = 0
        if kind in ("PassWin", "PassWinBig"):
            lat = [loc(P[dfd][i])[1] - loc(P[blk][i])[1] for i in range(k, min(n - 1, k + int((evT + 0.3) * HZ)) + 1)]
            sideW = 1 if np.mean(lat[-3:]) > 0 else -1
        # the defender's move, by geometry (the pack names none): in [contact - 0.3 s, the scene's moment + 0.6 s]
        #   Spin     his hips (thighs, smoothed) turn SPIN_DEG or more while his pelvis stays over 0.6 m
        #   ArmOver  else a hand ARM_UP over his own head while the pelvises are within ENGAGED_D (a swim / club / swipe: the
        #            geometry can't tell them apart reliably)
        #   Corner   else his hips turn CORNER_DEG or more (dip and turn the corner)
        w0, w1 = max(0, k - 9), min(n, k + int((evT + 0.6) * HZ) + 1)
        fr = np.array([facing(M[dfd], i) for i in range(w0, w1)])
        hd = np.unwrap(np.arctan2(fr[:, 1], fr[:, 0])) if len(fr) else np.zeros(1)
        turn = float(np.degrees(hd.max() - hd.min()))
        upright = bool(P[dfd][w0:w1, 2].min() > 0.6)
        hand = np.maximum(M[dfd]["LeftHand"][:n, 2], M[dfd]["RightHand"][:n, 2]) - M[dfd]["Head"][:n, 2]
        arm = [i for i in range(max(0, k - 6), min(n, k + int(evT * HZ) + 1)) if hand[i] > ARM_UP and d[i] < ENGAGED_D]
        mid = lambda: (w0 + int(np.argmin(np.abs(hd - (hd.max() + hd.min()) / 2))) - k) / HZ
        move, moveT = "None", -1.0
        if turn >= SPIN_DEG and upright: move, moveT = "Spin", mid()
        elif arm: move, moveT = "ArmOver", (arm[int(np.argmax(hand[arm]))] - k) / HZ
        elif turn >= CORNER_DEG: move, moveT = "Corner", mid()
        pick = 0 if kind in ("PassPancake", "Cut", "Wham", "BothDown", "Other") else 1
        # a pancake the sim's run pancake may be played with: the defender put down by his man, not carried forward past him -
        # his pelvis at most PANCAKE_FWD along his own facing at his down time (RunBlock_GetEng_Force_D1_to_D7_OffWin_v1, the
        # one run pancake, carries him 1.3 m forward into a stumble onto all fours; two of the three pass-pro pancakes throw
        # the rusher down to the side)
        fwd = None
        if kind in ("PassPancake", "RunPancake") and dDown >= 0:
            fwd = loc(P[dfd][min(n - 1, k + int(round(dDown * HZ)))])[0]
            pick = 1 if fwd <= PANCAKE_FWD else 0
            notes.append("pancake %s: the defender %+.2f m along his facing at his down time -> %s" % (name, fwd, "picked" if pick else "not picked"))
        # (the review's: roles it could not settle, a duplicate of another capture - in the table, never picked)
        dup = any(x in fix_out and ("*" in fix_out[x] or "block_set" in fix_out[x]) for x in (A, B))
        if rv.get("pick") == 0 or dup:
            if pick: notes.append("%s: not picked (the review: %s)" % (name, "a duplicate" if dup else "roles unsettled"))
            pick = 0
        # the pelvises' gap at the scene's start (the capture's time at the commit: its moment less its lead), m: the sim
        # picks the captures whose gap is near its own pair's, so the blocker is not slid far onto the capture's relation
        ld = round(min(0.4, max(0.25, evT)) * 60) / 60
        ia = min(n - 1, k + max(0, int(round((evT - ld) * HZ))))
        gap0 = float(d[ia])
        bx, by = loc(P[blk][k])
        caps.append(dict(name=name, kind=kind, pick=pick, side=sideW, evT=evT, span=(end - k) / HZ, why=why, swapped=int(swapped), move=move, moveT=moveT, turn=turn, gap0=gap0,
                         off=(bx, by), men={"b": (blk, k / HZ, (len(M[blk]["Hips"]) - 1) / HZ, bDown, path(blk)),
                                            "d": (dfd, k / HZ, (len(M[dfd]["Hips"]) - 1) / HZ, dDown, path(dfd))}))
    # ---- the report
    print("loaded %d men of %d pair rows (%d left out: mirrored / missing)" % (len(M), len(rows), len(skipped)))
    print("roles: %d of %d pairs read the other way round from the pack's naming:" % (len(swaps), len(caps)))
    for s in swaps: print("   " + s)
    print("   (%d with no check - no winner in the name, or nothing to read: left as named)" % len(unverified))
    print("kinds (n, picked, evT s p50 [min-max], lead s = evT clamped 0.25-0.4, span s p50):")
    for kd in KINDS:
        L = [c for c in caps if c["kind"] == kd]
        if not L: continue
        ev = [c["evT"] for c in L]
        print("   %-12s %3d %3d   evT %.2f [%.2f-%.2f]  lead %.2f  span %.2f  %s" % (kd, len(L), sum(c["pick"] for c in L), float(np.median(ev)), min(ev), max(ev),
              float(np.median([min(0.4, max(0.25, e)) for e in ev])), float(np.median([c["span"] for c in L])), ",".join(sorted(set(c["why"] for c in L)))))
    print("the defender's move (geometry): " + ", ".join("%s %d" % (mv, sum(c["move"] == mv for c in caps)) for mv in MOVES))
    for c in caps:
        if c["move"] != "None":
            print("   %-8s %-12s at %5.2f s (hips turn %3.0f deg)  %s" % (c["move"], c["kind"], c["moveT"], c["turn"], c["name"]))
    for n_ in notes: print("   note: " + n_)
    for c in caps:
        c.setdefault("mirrored", 0)
        c.setdefault("src", -1)
    # ---- the mirrored entries: a capture whose mirrored copy is imported (<asset>_MIR) is the same scene on the other side
    want = []
    if a.mirror_list and os.path.exists(a.mirror_list):
        want = [ln.strip() for ln in open(a.mirror_list, encoding="utf-8") if ln.strip() and not ln.strip().startswith("#")]
    names = [c["name"] for c in caps]
    for w in want:
        if w not in names:
            notes.append("mirror list: %s is no capture of the table" % w)
            continue
        caps.append(mirror(caps[names.index(w)], names.index(w)))
    print("mirrored entries: %d (list %s)" % (sum(c["mirrored"] for c in caps), a.mirror_list or "none"))
    wins = [c for c in caps if c["kind"] in ("PassWin", "PassWinBig")]
    print("rusher wins by side (mirrored entries in): left %d, right %d" % (sum(c["side"] > 0 for c in wins), sum(c["side"] < 0 for c in wins)))
    # ---- the header
    hdr = """#pragma once
// GENERATED by Tools/Anim/block_table.py from pack_blocks.json, the PackHero sidecars and the BVH (D:/MaddenRef/MocapPack/BVH
// Blocking) - do not edit; re-run the tool.
// A capture's frame: origin the defender's pelvis ground point at the contact, x his facing there, y his left (m, deg, + left).
// Each man's path: his pelvis ground point and his root's heading, 10 Hz from the contact (t 0) to his clip's end (s).
// start: the asset s of the contact. downT: s after the contact his pelvis is first under 0.45 m (-1 never). evT: the scene's
// moment (a win: the rusher past the blocker; a stoned rep: the pelvises nearest; a pancake: the defender down; a run shed /
// an engagement: the two apart or the rep's end). span: the engaged span. side: a rusher's win past the blocker on his left
// (+1) or right (-1). move: the defender's move read from the geometry (Spin: hips turn 270+ deg upright; ArmOver: a hand
// 0.1 m over his head while engaged - swim / club / swipe; Corner: hips turn 100+ deg), moveT its moment (s after the
// contact, -1 none). off: the blocker at the contact. pick 0: in the table, never picked (and the captures the visual review
// could not settle or found duplicated: pack_fix.json). swapped: the roles read from the men's motion (or the visual review's,
// pack_fix.json) are the other way round from the pack's naming (Dline_ / DL_ / DefMove / RunBlock_: P01 the defender; the rest: P01 the blocker).
// mirrored: the entry is capture src mirrored (its men's <asset>_MIR, listed in Tools/Anim/block_mirror.txt): every path
// point's y and heading negated, offY negated, side the other one; src -1: an entry of its own. A pancake (pass or run) is
// picked (pick 1) for the sim's run pancake only when its defender is put down, not carried forward past his man.
namespace tag {
namespace bkcap {

enum Kind { %s, kNumKinds };
enum Move { %s, kNumMoves };
struct PathPt { float t, x, y, face; };
struct Man { const char* asset; float start, len, downT; int path0, pathN; };
struct Cap {
  const char* key;
  int kind, pick, side;
  float evT, span, offX, offY;
  int swapped;
  int move;
  float moveT;
  int mirrored, src;
  float gap0;  // m: the pelvises' gap at the capture's time when a scene commits (evT less its lead, 0.25-0.4 s on 1/60 s steps)
  Man b, d;  // the blocker, the defender
};
""" % (", ".join("k" + k for k in KINDS), ", ".join("kMv" + m for m in MOVES))
    body = emit(caps) + "}  // namespace bkcap\n}  // namespace tag\n"
    open(a.out, "w", newline="\n").write(hdr + body)
    print("wrote %s: %d captures, %.0f KB" % (a.out, len(caps), os.path.getsize(a.out) / 1024))
    if a.fixture:
        # SimTests' fixture: the pass captures, and every pass win mirrored as the list would have it - the mirrored entries'
        # paths checked against their sources', and the sim's side pick run on a table that has right-side wins
        fx = [dict(c, src=-1, mirrored=0) for c in caps if c["kind"].startswith("Pass") and not c["mirrored"]]
        for i in range(len(fx)):
            if fx[i]["kind"] in ("PassWin", "PassWinBig"):
                fx.append(mirror(fx[i], i))
        open(a.fixture, "w", newline="\n").write(
            "#pragma once\n// GENERATED by Tools/Anim/block_table.py (--fixture) - do not edit. SimTests' block-table fixture: the pass\n"
            "// captures of Sim/BlockCaps.h and a mirrored entry for every pass win, as Tools/Anim/block_mirror.txt would add them.\n"
            '#include "BlockCaps.h"\nnamespace tag {\nnamespace bkfix {\nusing namespace bkcap;\n' + emit(fx) + "}  // namespace bkfix\n}  // namespace tag\n")
        print("wrote %s: %d captures (%d mirrored)" % (a.fixture, len(fx), sum(c["mirrored"] for c in fx)))


if __name__ == "__main__":
    main()
