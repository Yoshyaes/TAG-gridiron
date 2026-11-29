"""Catches as drawn: the ball against the catcher's hands and body (-TagHlFull telemetry).

    python catch_hands.py RUN [RUN ...] [--rows] [--worst N] [--film] [--json OUT] [--events-only]
      RUN = a run folder (telemetry/ + run.log) or a telemetry folder; globs work ("%LOCALAPPDATA%/TAGAnim/p6A_*")

A catch is found in the telemetry itself, not the event file: the sim ball goes from 'air' to held on consecutive filmed
frames in live play, thrown by a QB (the man holding it before the flight). The catcher is the man holding it on that
frame (or the next two). The catch counts on that first held frame ("catch frame", c). All of it is the drawn world:
ball = the Ball actor (bwx/bwy/bwz), hands = the visible mesh's hand_l / hand_r bones (the wrist end of the hand; a ball
held in the pack's ball joint sits 14-16 cm from it), torso = the pelvis -> head bone segment.

Per catch:
  hand_c      cm, the drawn ball to the nearer hand on the catch frame                (> 30 = FAR: the review's measure)
  hand_+1..3  the same on the next three frames (how the gap closes)
  snap        cm, the largest one-frame drop of that gap over the four frames after the catch: the ball jumping into
              the hands after it counted (0 when it was already in them)
  settle      frames after c until the ball is within 20 cm of a hand (-1: not within 5 frames)
  thru        the ball centre within 15 cm of the torso segment while both hands are over 20 cm from it, on any frame from
              0.25 s before the catch until it first reaches a hand: through the body before the hands (THRU).
              thru_flight counts flight frames only (the review's 6 of 155 measure); thru also counts the frames after
              the catch frame while the ball is drawn to the hand (the C2 case: inside the torso on the first held frame)
  hands       2 when the far hand is within 35 cm of the ball on the frame the ball is nearest a hand (c-2..c+2), else 1;
              cap_hands = 1 when the capture's name says OneHand, else 2
  capture     the catcher's TelemetryAnim on the catch frame (mode:asset@clip time)
  ev          1 when the run's event file has this catch (catch / int / divecatch / oobcatch, same man, within 0.1 s)

Summary: n, share FAR (> 30 cm), share THRU, share SNAP (> 20 cm), medians / p90, one-handed share, worst cases with the
run / clip / frame / sim time and the defects.py command that re-films the clip.
"""
import argparse
import json
import os
import sys

import numpy as np
import pandas as pd

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import shown_common as sc  # noqa: E402

FAR_CM = 30.0
IN_HAND_CM = 20.0
TORSO_CM = 15.0
SNAP_CM = 20.0
TWO_HAND_CM = 35.0
PRE = 8            # frames before the catch frame looked at (0.27 s)
POST = 5
CATCH_EV = ("catch", "int", "divecatch", "oobcatch")
TOSS_WORDS = ("Toss", "Pitch", "Shovel", "Handoff", "Lateral")
GEO = ["bwx", "bwy", "bwz", "hlx", "hly", "hlz", "hrx", "hry", "hrz", "pvx", "pvy", "pz", "hdx", "hdy", "hdz"]


def clip_catches(run, log, clip, d, ev, fps=sc.FPS):
    out = []
    F = sc.frames_table(d)
    fr = F.index.values
    mode = F.ballmode.astype(str).values
    st = F.state.astype(str).values
    M = None
    for i in range(1, len(fr)):
        if not (mode[i - 1] == "air" and mode[i] != "air" and fr[i] == fr[i - 1] + 1 and st[i] in ("live", "post")):
            continue
        c = int(fr[i])
        # the flight: back to its first air frame; the passer holds it on the frame before
        j = i - 1
        while j > 0 and mode[j - 1] == "air" and fr[j - 1] == fr[j] - 1:
            j -= 1
        a0 = int(fr[j])
        passer = int(F.holder.iloc[j - 1]) if j >= 1 and fr[j - 1] == a0 - 1 else -1
        catcher = -1
        for k in range(0, 3):
            if c + k in F.index and F.holder.loc[c + k] >= 0:
                catcher = int(F.holder.loc[c + k])
                break
        if catcher < 0 or passer < 0 or catcher == passer:
            continue
        if M is None:
            M = sc.by_man(d)
        P, G = M.get(passer), M.get(catcher)
        if P is None or G is None or a0 - 1 not in P.index or c not in G.index:
            continue
        if str(P.loc[a0 - 1, "pos"]) != "QB":
            continue  # kicks, punts and non-QB laterals are not judged here
        qb_anim = str(P.loc[a0, "anim"]) if a0 in P.index else ""
        toss = any(w in qb_anim for w in TOSS_WORDS)
        row = G.loc[c]
        if int(row.get("hidden", 0) or 0) == 1:
            continue
        W = G.reindex(range(c - PRE, c + POST + 1))[GEO].to_numpy(dtype=float)
        B, HL, HR, PV, HD = W[:, 0:3], W[:, 3:6], W[:, 6:9], W[:, 9:12], W[:, 12:15]
        hl = np.linalg.norm(B - HL, axis=1)
        hr = np.linalg.norm(B - HR, axis=1)
        near, far = np.fmin(hl, hr), np.fmax(hl, hr)
        torso = np.array([sc.segdist(B[k], PV[k], HD[k]) if not (np.isnan(B[k]).any() or np.isnan(PV[k]).any() or np.isnan(HD[k]).any()) else np.nan
                          for k in range(len(W))])
        ci = PRE  # index of the catch frame
        if np.isnan(near[ci]):
            continue
        # through the body: flight frames of the last 0.25 s, then on until the ball first reaches a hand
        thru_f, thru_any, min_torso = 0, 0, np.nan
        first_thru = None
        for k in range(len(W)):
            if np.isnan(near[k]) or c - PRE + k < a0:
                continue  # (hidden ball, or before the throw)
            if k >= ci and near[k] <= IN_HAND_CM:
                break  # in the hand: the path to it is over
            if torso[k] == torso[k]:
                min_torso = torso[k] if min_torso != min_torso else min(min_torso, torso[k])
            if torso[k] < TORSO_CM and near[k] > IN_HAND_CM:
                thru_any += 1
                if k < ci:
                    thru_f += 1
                if first_thru is None:
                    first_thru = c - PRE + k
        after = near[ci:ci + 5]
        drops = [after[k - 1] - after[k] for k in range(1, len(after)) if after[k] == after[k] and after[k - 1] == after[k - 1]]
        snap = max([0.0] + drops)
        settle = next((k for k in range(0, POST + 1) if near[ci + k] == near[ci + k] and near[ci + k] <= IN_HAND_CM), -1)
        lo = max(0, ci - 2)
        win = near[lo:ci + 3]
        kk = lo + int(np.nanargmin(win)) if np.isfinite(win).any() else ci
        hands = 2 if far[kk] <= TWO_HAND_CM else 1
        m, asset, at = sc.parse_anim(row["anim"])
        cap_hands = 1 if "OneHand" in asset else 2
        simt = float(F.simt.loc[c])
        hit = 0
        if len(ev):
            e = ev[ev.type.isin(CATCH_EV) & (pd.to_numeric(ev.a_num, errors="coerce") == row["num"]) & ((pd.to_numeric(ev.t, errors="coerce") - simt).abs() <= 0.1)]
            hit = int(len(e) > 0)
        out.append(dict(run=run, clip=clip, frame=c, play=int(F.play.loc[c]), simt=round(simt, 3), kind="int" if str(row["side"]) != str(P.loc[a0 - 1, "side"]) else "catch",
                        toss=int(toss), man=sc.man(row), air_s=round((c - a0) / fps, 2),
                        hand_last_air=round(float(near[ci - 1]), 1) if near[ci - 1] == near[ci - 1] else None,
                        hand_c=round(float(near[ci]), 1), hand_1=_r(near[ci + 1]), hand_2=_r(near[ci + 2]), hand_3=_r(near[ci + 3]),
                        snap=round(float(snap), 1), settle=settle, thru=int(thru_any > 0), thru_flight=int(thru_f > 0), thru_frames=thru_any,
                        thru_first=first_thru, torso_min=_r(min_torso), torso_c=_r(torso[ci]), hands=hands, cap_hands=cap_hands,
                        capture="%s:%s@%s" % (m, sc.short(asset), "%.2f" % at if at == at else "-"), ev=hit, log=log))
    return out


def _r(v):
    return round(float(v), 1) if v == v else None


def summarize(rows, games=None):
    R = [r for r in rows if not r["toss"]]
    n = len(R)
    if not n:
        return {"n": 0}
    hc = [r["hand_c"] for r in R]
    s = {"n": n, "games": games,
         "far_share": round(sum(h > FAR_CM for h in hc) / n, 3), "far": sum(h > FAR_CM for h in hc),
         "thru_share": round(sum(r["thru"] for r in R) / n, 3), "thru": sum(r["thru"] for r in R),
         "thru_flight": sum(r["thru_flight"] for r in R),
         "snap_share": round(sum(r["snap"] > SNAP_CM for r in R) / n, 3),
         "hand_c_median_cm": round(float(np.median(hc)), 1), "hand_c_p90_cm": round(sc.pct(hc, 90), 1), "hand_c_max_cm": round(max(hc), 1),
         "hand_last_air_median_cm": round(sc.pct([r["hand_last_air"] for r in R if r["hand_last_air"] is not None], 50), 1),
         "one_handed_share": round(sum(r["hands"] == 1 for r in R) / n, 3),
         "one_hand_capture_share": round(sum(r["cap_hands"] == 1 for r in R) / n, 3),
         "interceptions": sum(r["kind"] == "int" for r in R), "tosses_left_out": len(rows) - n,
         "in_event_files": sum(r["ev"] for r in R)}
    return s


def worst(rows, k=10):
    R = [r for r in rows if not r["toss"]]
    return sorted(R, key=lambda r: -(r["hand_c"] + (40 if r["thru"] else 0)))[:k]


def main():
    ap = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    ap.add_argument("runs", nargs="+")
    ap.add_argument("--rows", action="store_true", help="print every catch")
    ap.add_argument("--worst", type=int, default=12)
    ap.add_argument("--json", help="write rows + summary here")
    ap.add_argument("--events-only", action="store_true", help="only catches the event files list (the review's sample)")
    ap.add_argument("--film", action="store_true", help="print the command that re-films each worst clip (defects.py repro_cmd)")
    a = ap.parse_args()
    runs = sc.find_runs(a.runs)
    if not runs:
        print("catch_hands: no telemetry in %s" % a.runs)
        return 2
    rows = []
    sc.scan(runs, [lambda run, tele, log, clip, d, ev: rows.extend(clip_catches(run, log, clip, d, ev))])
    if a.events_only:
        rows = [r for r in rows if r["ev"]]
    pd.set_option("display.width", 260)
    pd.set_option("display.max_colwidth", 70)
    if a.rows and rows:
        print(pd.DataFrame(rows).drop(columns=["log"]).to_string())
    print("\nper run:")
    for name, _, _ in runs:
        s = summarize([r for r in rows if r["run"] == name])
        if s["n"]:
            print("  %-12s n %3d  FAR %2d (%.0f%%)  THRU %d (flight %d)  hand at catch median %.0f p90 %.0f cm" % (
                name, s["n"], s["far"], 100 * s["far_share"], s["thru"], s["thru_flight"], s["hand_c_median_cm"], s["hand_c_p90_cm"]))
    S = summarize(rows, len(runs))
    print("\nALL: %s" % json.dumps(S))
    if S["n"]:
        print("catches %d in %d runs: ball > %d cm from both hands on the catch frame %d (%.1f%%); through the body before the hands %d (%.1f%%; "
              "flight frames only %d); jumps > %d cm into the hands after the catch %.1f%%; hand gap at the catch median %.0f p90 %.0f max %.0f cm; "
              "one-handed as drawn %.0f%% (capture says %.0f%%)" % (
                  S["n"], len(runs), FAR_CM, S["far"], 100 * S["far_share"], S["thru"], 100 * S["thru_share"], S["thru_flight"], SNAP_CM,
                  100 * S["snap_share"], S["hand_c_median_cm"], S["hand_c_p90_cm"], S["hand_c_max_cm"], 100 * S["one_handed_share"],
                  100 * S["one_hand_capture_share"]))
        print("\nworst (film these):")
        for r in worst(rows, a.worst):
            print("  %s c%03d f%d t %.2f %s %s: hand %.0f -> %s/%s/%s cm, snap %.0f, %s, %s-handed, %s" % (
                r["run"], r["clip"], r["frame"], r["simt"], r["kind"], r["man"], r["hand_c"], r["hand_1"], r["hand_2"], r["hand_3"], r["snap"],
                "THRU (%d f from f%s, torso %s cm)" % (r["thru_frames"], r["thru_first"], r["torso_min"]) if r["thru"] else "clear of the body",
                "one" if r["hands"] == 1 else "two", r["capture"]))
            cmd = sc.film_cmd(r["log"], r["clip"]) if a.film else ""
            if cmd:
                print("      film: %s" % cmd)
    if a.json:
        with open(a.json, "w", encoding="utf-8") as fh:
            json.dump({"summary": S, "rows": [{k: v for k, v in r.items() if k != "log"} for r in rows]}, fh, indent=1, default=float)
    return 0


if __name__ == "__main__":
    sys.exit(main())
