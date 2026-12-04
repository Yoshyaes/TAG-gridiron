"""The quarterback from the snap to the follow-through, as drawn (-TagHlFull telemetry + the run log).

    python qb_pocket.py RUN [RUN ...] [--json OUT]
      RUN = a run folder (telemetry/ + run.log) or a telemetry folder; globs work ("%LOCALAPPDATA%/TAGAnim/s4A_*")

From the telemetry (any build), per pass (the sim ball held -> air out of a QB's hands in live play, as throw_fit.py finds it):
  changes      how many times what his body plays changes between the snap and the release (the asset of his TelemetryAnim,
               consecutive repeats folded; a motion matching pick change counts) - the review's "QB clip switches snap to throw"
  after        what he shows in live play over the 4 s after the release: a stance from before the snap (the pack's QB idles,
               the keyed stances: STANCE_RE), any standing idle (IDLE_RE: stances, post-play stands, matched idles), the throw
               played out
From the run log (the state machine's lines, Render/AthleteQB.cpp; absent before it):
  TAG qb act    each action's capture: root warp (his body off the sim's man, max / mean cm), the stride warp, the planted
                feet's slide as shown (cm) and frames - by state (drop, set, move, cont, throw, follow, pump, escape, brace)
  TAG qb throw  the wind-up shown (the sim's commit to its release, played at rate 1 from Rel - W) against the capture's own
                hands part (its onset to its release), where it starts, the turn and the aim layer's share
  TAG qb drop / move  the drop's depth against the sim's, the rate the capture plays at, the way and hips off the path
"""
import argparse
import json
import os
import re
import sys

import numpy as np

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import shown_common as sc  # noqa: E402

STANCE_RE = re.compile(r"Stance|Shotgun_Loop|QB_Idle|Idle_QB|QBUC|QBIdle|Ready_Stance", re.I)
IDLE_RE = re.compile(r"Stance|QB_Idle|Idle_QB|QBUC|QBIdle|PostPlay|HandsHips|HandsKnees|Loco_Idle|_Ready\b|Walk_Ready|Idle_Neutral", re.I)
ACT = re.compile(r"TAG qb act #(\d+) n (-?\d+) (\w+) \(([^)]*)\) clip (\S+) rate ([\d.]+): warp (-?\d+) cm \(turn ([-+\d]+) deg, scale ([\d.]+), rest (\d+) cm\), off max (\d+) mean (\d+) cm, stride off ([\d.]+), slide ([\d.]+) cm, (\d+) frames, ends (.*)$")
THROW = re.compile(r"TAG qb throw #(\d+) ([\w ]+): (\S+), wind-up ([\d.]+) s \(the capture's hands from ([\d.]+) to its release ([\d.]+): ([\d.]+) s\), from ([\d.]+) at rate 1, turned ([-+\d]+) deg, aim ([-+\d]+), ([\d.]+) m/s(.*)$")
DROP = re.compile(r"TAG qb drop #(\d+) (\w+): (\S+), depth (\d+) cm \(sim (\d+)\), set ([\d.]+) s from ([\d.]+) at rate ([\d.]+) \(sim plant ([\d.]+) s\)(?:, opens ([-+\d]+) deg, hips off ([-+\d]+))?")
MOVE = re.compile(r"TAG qb move #(\d+) (\w+): (\S+), (\d+) cm in ([\d.]+) s \(sim (\d+) cm in ([\d.]+) s\) at rate ([\d.]+), way off ([-+\d]+) deg")


def pct(v, q):
    v = [x for x in v if x == x]
    return float(np.percentile(v, q)) if v else float("nan")


def clip_rows(run, log, clip, d, ev):
    out = []
    F = sc.frames_table(d)
    fr = F.index.values
    mode = F.ballmode.astype(str).values
    st = F.state.astype(str).values
    M = None
    for i in range(1, len(fr)):
        if not (mode[i - 1] != "air" and mode[i] == "air" and fr[i] == fr[i - 1] + 1 and st[i] == "live"):
            continue
        r = int(fr[i])
        qb = int(F.holder.iloc[i - 1])
        if qb < 0:
            continue
        if M is None:
            M = sc.by_man(d)
        Q = M.get(qb)
        if Q is None or r - 1 not in Q.index or str(Q.loc[r - 1, "pos"]) != "QB":
            continue
        play = F.play.loc[r]
        live = F[(F.play == play) & (F.state.astype(str) == "live")]
        if not len(live):
            continue
        snap = int(live.index.min())
        seq = []
        for f in range(snap, r):
            if f not in Q.index:
                continue
            m, a, _ = sc.parse_anim(Q.loc[f, "anim"])
            # (the stance he took before the snap, shown a frame into the play, is not a change; nor a capture going on as
            # another kind of drive - a one-shot ending into a held clip of the same asset)
            if not seq and STANCE_RE.search(a or "") or m == "mm" and not seq:
                continue
            if not seq or seq[-1][1] != a:
                seq.append((m, a))
        after = [f for f in range(r + 1, r + 121) if f in Q.index and f in F.index and str(F.state.loc[f]) == "live"]
        assets = [sc.parse_anim(Q.loc[f, "anim"])[1] for f in after]
        out.append(dict(run=run, clip=clip, frame=r, snap=snap, secs=round((r - snap) / sc.FPS, 2), changes=max(0, len(seq) - 1),
                        seq=" | ".join("%s:%s" % (m, sc.short(a)) for m, a in seq), stance=int(any(STANCE_RE.search(a or "") for a in assets)),
                        idle=int(any(IDLE_RE.search(a or "") for a in assets)), after_frames=len(after)))
    return out


def log_lines(log, seen):
    acts, throws, drops, moves = [], [], [], []
    if not log or log in seen or not os.path.isfile(log):
        return acts, throws, drops, moves
    seen.add(log)
    with open(log, encoding="utf-8", errors="replace") as fh:
        for line in fh:
            if "TAG qb " not in line:
                continue
            m = ACT.search(line.rstrip())
            if m:
                acts.append(dict(state=m.group(3), kind=m.group(4), clip=m.group(5), rate=float(m.group(6)), warp=int(m.group(7)), turn=int(m.group(8)),
                                 scale=float(m.group(9)), rest=int(m.group(10)), off=int(m.group(11)), off_mean=int(m.group(12)), stride=float(m.group(13)),
                                 slide=float(m.group(14)), frames=int(m.group(15)), ends=m.group(16)))
                continue
            m = THROW.search(line.rstrip())
            if m:
                throws.append(dict(kind=m.group(2), clip=m.group(3), wind=float(m.group(4)), onset=float(m.group(5)), rel=float(m.group(6)), own=float(m.group(7)),
                                   frm=float(m.group(8)), turn=int(m.group(9)), aim=int(m.group(10)), speed=float(m.group(11)), split="upper body" in m.group(12)))
                continue
            m = DROP.search(line)
            if m:
                drops.append(dict(kind=m.group(2), clip=m.group(3), depth=int(m.group(4)), sim=int(m.group(5)), rate=float(m.group(8)),
                                  opens=int(m.group(10)) if m.group(10) else None, hips=int(m.group(11)) if m.group(11) else None))
                continue
            m = MOVE.search(line)
            if m:
                moves.append(dict(kind=m.group(2), clip=m.group(3), cm=int(m.group(4)), secs=float(m.group(5)), sim_cm=int(m.group(6)), sim_secs=float(m.group(7)),
                                  rate=float(m.group(8)), way=int(m.group(9))))
    return acts, throws, drops, moves


def main():
    ap = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    ap.add_argument("runs", nargs="+")
    ap.add_argument("--json")
    ap.add_argument("--rows", action="store_true")
    a = ap.parse_args()
    runs = sc.find_runs(a.runs)
    if not runs:
        print("qb_pocket: no telemetry in %s" % a.runs)
        return 2
    rows, acts, throws, drops, moves, seen = [], [], [], [], [], set()

    def fn(run, tele, log, clip, d, ev):
        rows.extend(clip_rows(run, log, clip, d, ev))
        A, T, D, M = log_lines(log, seen)
        acts.extend(A), throws.extend(T), drops.extend(D), moves.extend(M)
    sc.scan(runs, [fn], quiet=True)
    S = {"runs": len(runs), "passes": len(rows)}
    if rows:
        ch = [r["changes"] for r in rows]
        S.update(changes_median=pct(ch, 50), changes_p90=pct(ch, 90), changes_mean=round(float(np.mean(ch)), 2),
                 after_stance=sum(r["stance"] for r in rows), after_idle=sum(r["idle"] for r in rows))
    if acts:
        by = {}
        for x in acts:
            by.setdefault(x["state"], []).append(x)
        S["acts"] = {k: dict(n=len(v), warp_median=pct([x["warp"] for x in v if x["warp"] >= 0], 50), warp_p90=pct([x["warp"] for x in v if x["warp"] >= 0], 90),
                             rest_median=pct([x["rest"] for x in v], 50), turn_abs_median=pct([abs(x["turn"]) for x in v], 50), off_median=pct([x["off"] for x in v], 50),
                             slide_cm_s=round(sum(x["slide"] for x in v) / max(1e-6, sum(x["frames"] for x in v) / sc.FPS), 2),
                             stride_off_median=round(pct([x["stride"] for x in v], 50), 2)) for k, v in sorted(by.items())}
        mv = [x for x in acts if x["state"] in ("drop", "move", "escape", "follow", "throw") and x["warp"] >= 0]
        S["root_warp_median_cm"] = pct([x["warp"] for x in mv], 50)
        S["root_warp_p90_cm"] = pct([x["warp"] for x in mv], 90)
        S["root_rest_median_cm"] = pct([x["rest"] for x in mv], 50)
        S["body_off_sim_median_cm"] = pct([x["off"] for x in mv], 50)
        pk = [x for x in acts if x["state"] in ("drop", "set", "move", "cont", "brace", "pump")]
        S["pocket_slide_cm_s"] = round(sum(x["slide"] for x in pk) / max(1e-6, sum(x["frames"] for x in pk) / sc.FPS), 2)
    if throws:
        S["throws_logged"] = len(throws)
        S["windup_shown_median"] = pct([t["wind"] for t in throws], 50)
        S["windup_capture_own_median"] = pct([t["own"] for t in throws], 50)
        S["windup_shown_vs_own_median"] = pct([t["wind"] / t["own"] for t in throws if t["own"] > 0.05], 50)
        S["split_share"] = round(sum(t["split"] for t in throws) / len(throws), 3)
        S["aim_abs_median"] = pct([abs(t["aim"]) for t in throws], 50)
        S["turn_abs_median"] = pct([abs(t["turn"]) for t in throws], 50)
        S["throw_kinds"] = {k: sum(t["kind"] == k for t in throws) for k in sorted(set(t["kind"] for t in throws))}
    if drops:
        S["drops"] = len(drops)
        S["drop_depth_off_median_cm"] = pct([abs(x["depth"] - x["sim"]) for x in drops], 50)
        S["drop_rate_median"] = pct([x["rate"] for x in drops], 50)
        S["drop_clips"] = len(set(x["clip"] for x in drops))
        if any(x["hips"] is not None for x in drops):
            S["drop_hips_off_median"] = pct([abs(x["hips"]) for x in drops if x["hips"] is not None], 50)
            S["drop_opens_median"] = pct([abs(x["opens"]) for x in drops if x["opens"] is not None], 50)
    if moves:
        S["moves"] = len(moves)
        S["move_rate_median"] = pct([x["rate"] for x in moves], 50)
        S["move_way_off_median"] = pct([abs(x["way"]) for x in moves], 50)
        S["move_cm_off_median"] = pct([abs(x["cm"] - x["sim_cm"]) for x in moves], 50)
        S["move_clips"] = len(set(x["clip"] for x in moves))
    if a.rows:
        for r in rows:
            print("%s c%03d f%d %.2fs %d changes, stance %d idle %d: %s" % (r["run"], r["clip"], r["frame"], r["secs"], r["changes"], r["stance"], r["idle"], r["seq"][:400]))
    print(json.dumps(S, indent=1, default=float))
    if rows:
        print("passes %d: QB clip changes snap -> release median %.0f (p90 %.0f, mean %.2f); after the release in live play: a pre-snap stance %d (%.1f%%), any standing idle %d (%.1f%%)" % (
            len(rows), S["changes_median"], S["changes_p90"], S["changes_mean"], S["after_stance"], 100.0 * S["after_stance"] / len(rows), S["after_idle"], 100.0 * S["after_idle"] / len(rows)))
    if a.json:
        with open(a.json, "w", encoding="utf-8") as fh:
            json.dump({"summary": S, "rows": rows, "acts": acts, "throws": throws, "drops": drops, "moves": moves}, fh, indent=1, default=float)
    return 0


if __name__ == "__main__":
    sys.exit(main())
