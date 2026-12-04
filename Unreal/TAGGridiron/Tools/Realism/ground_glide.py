"""Bodies gliding on the ground, and pop-ups from the ground, as drawn (-TagHlFull telemetry).

    python ground_glide.py RUN [RUN ...] [--rows] [--worst N] [--min-m 1.0] [--film] [--json OUT]
      RUN = a run folder (telemetry/ + run.log) or a telemetry folder; globs work ("%LOCALAPPDATA%/TAGAnim/p6A_*")

Grounded = the visible body's head bone under 75 cm (lying, kneeling, on all fours, sliding on the knees), or the
director's get-up playing (getup: mode, an in-place ground capture, so travel on it is a glide even once the head is up,
review B2; the paired help-up clip walks by itself and is not counted); "lying" when the span's mean head height is under 50 cm, "get-up" when it is over 75 cm. A GLIDE is a run of >= 6 filmed frames of one man grounded while his drawn pelvis
moves over the turf faster than 0.8 m/s, travelling >= --min-m (1 m). Replays and hidden men are left out. Per span: the
pelvis travel (m), the drawn root's (actor's) travel, duration, mean / top speed, the sim man's mean speed and states
(context only: nothing is decided from them), the capture at start / middle / end and the run / clip / frame / sim time.

  fall   the span is inside a capture made to travel on the ground with the tackle (mode fall:, tackle / breakdown / pile /
         gang / sack captures). Momentum slides there read as natural on film (review B); listed, not the headline.
  glide  any other capture (dive and spectacular catches, interception pairs, whiffs, missed tackles, beaten blocks,
         get-ups, motion matching): the man lies or kneels while the body travels. HEADLINE: glides of >= 2 m.
  review the 04-visual-evidence count: >= 2 m, sim man > 2 m/s, no fall: frame, down flag 0 throughout (63 in p6A).

POP-UP: a man grounded (head < 75 cm and pelvis < 60 cm) for 4+ frames whose head is over 140 cm within 8 frames (0.27 s)
of the last grounded frame, without a break: from the turf to upright faster than any get-up (B1: all fours to a sprint
in 4 frames).

Summary per run: plays, glides (count, metres, worst), fall slides, pop-ups; then the worst spans to film.
"""
import argparse
import json
import os
import sys

import numpy as np
import pandas as pd

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import shown_common as sc  # noqa: E402

LOW_HEAD = 75.0
LYING_HEAD = 50.0
MOVE_MS = 0.8
MIN_FRAMES = 6
SERIOUS_M = 2.0
POP_FRAMES = 8
POP_PELVIS = 60.0
POP_HELD = 4       # frames the man must have been grounded before
UP_HEAD = 140.0


def _runs(mask, cont):
    m = np.asarray(mask, dtype=bool)
    if not m.any():
        return []
    prev = np.r_[False, m[:-1]] & np.asarray(cont, dtype=bool)
    start = m & ~prev
    rid = np.cumsum(start)
    idx = np.flatnonzero(m)
    cuts = np.flatnonzero(np.diff(rid[idx])) + 1
    return np.split(idx, cuts)


def clip_glides(run, log, clip, d, ev=None, fps=sc.FPS, min_m=1.0):
    spans, pops = [], []
    pid = d.pid.values
    fr = d.frame.values
    st = d.state.astype(str).values
    ok = (st != "replay") & (pd.to_numeric(d.hidden, errors="coerce").fillna(0).values == 0)
    cont = np.r_[False, (pid[1:] == pid[:-1]) & (fr[1:] == fr[:-1] + 1) & ok[1:] & ok[:-1]]
    px, py = d.pvx.values.astype(float), d.pvy.values.astype(float)
    wx, wy = d.wx.values.astype(float), d.wy.values.astype(float)
    sp = np.full(len(d), np.nan)
    rs = np.full(len(d), np.nan)
    sp[1:] = np.hypot(np.diff(px), np.diff(py)) * fps / 100.0
    rs[1:] = np.hypot(np.diff(wx), np.diff(wy)) * fps / 100.0
    sp[~cont] = np.nan
    rs[~cont] = np.nan
    hz = d.hdz.values.astype(float)
    pz = d.pz.values.astype(float)
    simsp = np.hypot(d.svx.values.astype(float), d.svy.values.astype(float)) * sc.YD
    anim = d.anim.values
    play = d.play.values
    # grounded by the pose (head low) or by the capture (the director's get-up state plays an in-place ground capture: the
    # body kneels or stands up on the spot, so travel while it plays is a glide even once the head is up - review B2).
    # Not the paired help-up (clip:Getup_NonBC_15_HelpUp_*): its 3.2-3.6 m is the capture's own walk-in.
    gup = d.anim.fillna("").astype(str).str.startswith("getup:").values
    low = ok & ((hz < LOW_HEAD) | gup)
    for idx in _runs(low & (sp > MOVE_MS), cont):
        if len(idx) < MIN_FRAMES:
            continue
        trav = float(np.nansum(sp[idx]) / fps)
        if trav < min_m:
            continue
        an = [str(a) for a in anim[idx]]
        modes = [sc.parse_anim(a)[0] for a in an]
        fall = any(sc.is_fall(a) for a in an)
        downs = pd.to_numeric(d.down.values[idx], errors="coerce")
        sm = float(np.nanmean(simsp[idx]))
        r0 = d.iloc[idx[0]]
        mid = idx[len(idx) // 2]
        rev = trav >= SERIOUS_M and sm > 2.0 and "fall" not in modes and np.nansum(downs) == 0
        spans.append(dict(run=run, clip=clip, f0=int(fr[idx[0]]), f1=int(fr[idx[-1]]), play=int(play[idx[0]]), simt=round(float(d.simt.values[idx[0]]), 2),
                          man=sc.man(r0), state=str(st[idx[0]]), frames=len(idx), secs=round(len(idx) / fps, 2), m=round(trav, 2),
                          root_m=round(float(np.nansum(rs[idx]) / fps), 2), ms=round(trav * fps / len(idx), 2), top_ms=round(float(np.nanmax(sp[idx])), 2),
                          sim_ms=round(sm, 2), head_cm=int(np.nanmean(hz[idx])), pelvis_cm=int(np.nanmean(pz[idx])),
                          pose="lying" if np.nanmean(hz[idx]) < LYING_HEAD else "kneel/all fours" if np.nanmean(hz[idx]) < LOW_HEAD else "get-up",
                          sstate="/".join(dict.fromkeys(str(x) for x in d.sstate.values[idx])),
                          kind="fall" if fall else "glide", serious=int((not fall) and trav >= SERIOUS_M), review=int(rev),
                          capture=" | ".join(_cap(anim[k]) for k in (idx[0], mid, idx[-1])), log=log))
    # pop-ups: the last grounded frame before the head is over 140 cm, within POP_FRAMES on one unbroken run of frames
    seg = np.cumsum(~cont)
    ground = ok & (hz < LOW_HEAD) & (pz < POP_PELVIS)
    # (a real grounded pose: grounded for POP_HELD frames in a row, so a one-frame dip or the stale first frames of a clip
    # do not count)
    held = ground.copy()
    for k in range(1, POP_HELD):
        sh = np.r_[np.zeros(k, bool), ground[:-k]] & np.r_[np.zeros(k, bool), (seg[k:] == seg[:-k])]
        held &= sh
    ground = held
    up = np.flatnonzero(ok & (hz >= UP_HEAD))
    if len(up):
        gi = np.flatnonzero(ground)
        nxt = np.searchsorted(up, gi, side="right")
        has = nxt < len(up)
        gi, tgt = gi[has], up[nxt[has]]
        keep = (seg[gi] == seg[tgt]) & (fr[tgt] - fr[gi] <= POP_FRAMES)
        best = {}
        for g, t in zip(gi[keep], tgt[keep]):
            if t not in best or g > best[t]:
                best[t] = g
        for t, g in sorted(best.items()):
            r0 = d.iloc[g]
            pops.append(dict(run=run, clip=clip, f0=int(fr[g]), f1=int(fr[t]), frames=int(fr[t] - fr[g]), play=int(play[g]),
                             simt=round(float(d.simt.values[g]), 2), man=sc.man(r0), state=str(st[g]), head_from=int(hz[g]), head_to=int(hz[t]),
                             from_capture=_cap(anim[g]), to_capture=_cap(anim[t]), log=log))
    return spans, pops


def _cap(a):
    m, asset, t = sc.parse_anim(a)
    return "%s:%s%s" % (m, sc.short(asset), "@%.2f" % t if t == t else "") if asset else str(m)


def plays_in(d):
    return int(d.loc[d.state.astype(str) == "live", "play"].nunique())


def summarize(spans, pops, plays, games=1):
    G = [s for s in spans if s["serious"]]
    F = [s for s in spans if s["kind"] == "fall"]
    worst = max(G, key=lambda s: s["m"]) if G else None
    g = max(games, 1)
    return {"games": games, "plays": plays,
            "glides": len(G), "glides_per_game": round(len(G) / g, 2), "glide_m": round(sum(s["m"] for s in G), 1),
            "glide_m_per_game": round(sum(s["m"] for s in G) / g, 1), "glides_per_100_plays": round(100.0 * len(G) / max(plays, 1), 2),
            "worst_glide_m": worst["m"] if worst else 0.0,
            "worst_glide": ("%s c%03d f%d %s %s" % (worst["run"], worst["clip"], worst["f0"], worst["man"], worst["capture"].split(" | ")[0])) if worst else "",
            "glides_1_2m": sum(1 for s in spans if s["kind"] == "glide" and not s["serious"]),
            "review_count": sum(s["review"] for s in spans),
            "fall_slides": len(F), "fall_slide_m": round(sum(s["m"] for s in F), 1), "fall_slides_3m": sum(1 for s in F if s["m"] >= 3),
            "popups": len(pops), "popups_per_game": round(len(pops) / g, 2),
            "popups_in_play": sum(1 for p in pops if p["state"] in ("live", "post")),
            "popups_by_state": {k: sum(1 for p in pops if p["state"] == k) for k in sorted({p["state"] for p in pops})}}


def main():
    ap = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    ap.add_argument("runs", nargs="+")
    ap.add_argument("--rows", action="store_true", help="print every span and pop-up")
    ap.add_argument("--worst", type=int, default=12)
    ap.add_argument("--min-m", type=float, default=1.0)
    ap.add_argument("--film", action="store_true", help="print the command that re-films each worst clip")
    ap.add_argument("--json", help="write spans, pop-ups and the summary here")
    a = ap.parse_args()
    runs = sc.find_runs(a.runs)
    if not runs:
        print("ground_glide: no telemetry in %s" % a.runs)
        return 2
    spans, pops, plays = [], [], {}

    def fn(run, tele, log, clip, d, ev):
        s, p = clip_glides(run, log, clip, d, ev, min_m=a.min_m)
        spans.extend(s)
        pops.extend(p)
        plays[run] = plays.get(run, 0) + plays_in(d)

    sc.scan(runs, [fn])
    pd.set_option("display.width", 260)
    pd.set_option("display.max_colwidth", 110)
    if a.rows:
        if spans:
            print(pd.DataFrame(spans).drop(columns=["log"]).sort_values("m", ascending=False).to_string())
        if pops:
            print(pd.DataFrame(pops).drop(columns=["log"]).to_string())
    print("\nper run:")
    for name, _, _ in runs:
        s = summarize([x for x in spans if x["run"] == name], [x for x in pops if x["run"] == name], plays.get(name, 0))
        print("  %-12s plays %3d  glides >= 2 m %2d, %5.1f m, worst %5.1f m | 1-2 m %2d | review-def %2d | fall slides %3d (%5.1f m, >= 3 m %d) | pop-ups %d" % (
            name, s["plays"], s["glides"], s["glide_m"], s["worst_glide_m"], s["glides_1_2m"], s["review_count"], s["fall_slides"], s["fall_slide_m"],
            s["fall_slides_3m"], s["popups"]))
    S = summarize(spans, pops, sum(plays.values()), len(runs))
    print("\nALL: %s" % json.dumps(S))
    print("%d runs, %d plays: %d ground glides of >= 2 m outside fall captures (%.1f a game, %.1f m a game, worst %.1f m: %s); "
          "review definition %d (%.1f a game); %d pop-ups from the ground in <= %d frames (%.1f a game; %d in live / post play; by state %s)" % (
              len(runs), S["plays"], S["glides"], S["glides_per_game"], S["glide_m_per_game"], S["worst_glide_m"], S["worst_glide"],
              S["review_count"], S["review_count"] / max(len(runs), 1), S["popups"], POP_FRAMES, S["popups_per_game"], S["popups_in_play"],
              S["popups_by_state"]))
    G = sorted([s for s in spans if s["serious"]], key=lambda s: -s["m"])
    print("\nworst glides (film these):")
    for s in G[:a.worst]:
        print("  %s c%03d f%d-%d t %.2f %s %s: %.1f m in %.2f s (%.1f m/s, root %.1f m), %s, head %d cm, sim %.1f m/s %s\n      %s" % (
            s["run"], s["clip"], s["f0"], s["f1"], s["simt"], s["man"], s["state"], s["m"], s["secs"], s["ms"], s["root_m"], s["pose"], s["head_cm"],
            s["sim_ms"], s["sstate"], s["capture"]))
        cmd = sc.film_cmd(s["log"], s["clip"]) if a.film else ""
        if cmd:
            print("      film: %s" % cmd)
    if pops:
        print("\npop-ups (first %d):" % a.worst)
        for p in sorted(pops, key=lambda p: p["frames"])[:a.worst]:
            print("  %s c%03d f%d-%d t %.2f %s %s: head %d -> %d cm in %d frames, %s -> %s" % (
                p["run"], p["clip"], p["f0"], p["f1"], p["simt"], p["man"], p["state"], p["head_from"], p["head_to"], p["frames"], p["from_capture"], p["to_capture"]))
    if a.json:
        with open(a.json, "w", encoding="utf-8") as fh:
            json.dump({"summary": S, "spans": [{k: v for k, v in s.items() if k != "log"} for s in spans],
                       "popups": [{k: v for k, v in p.items() if k != "log"} for p in pops]}, fh, indent=1, default=float)
    return 0


if __name__ == "__main__":
    sys.exit(main())
