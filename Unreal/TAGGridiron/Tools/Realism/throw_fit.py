"""Does the throw capture fit what the QB is doing? (-TagHlFull telemetry, the run log optional)

    python throw_fit.py RUN [RUN ...] [--rows] [--worst N] [--film] [--json OUT]
      RUN = a run folder (telemetry/ + run.log) or a telemetry folder; globs work ("%LOCALAPPDATA%/TAGAnim/p6A_*")

A throw is found in the telemetry: the sim ball goes from held to 'air' on consecutive filmed frames in live play out of a
QB's hands. Release frame r = the first air frame. The throw capture is what the QB's TelemetryAnim shows on the frame
before (r-1); its first shown frame s is found by walking back while the same asset plays.

Per throw:
  capture       the throw capture (asset) and its kind: RUN (on-the-run / rollout captures: Pass_Run_*, *Rollout*,
                *rollout*, Throw_Run*), SET (everything else that throws), TOSS (pitch / shovel / toss: left out)
  pre_ms        the QB's drawn pelvis speed over the 0.4 s before s (what he was doing when the throw began), m/s
  standing      pre_ms < 1.0  (HEADLINE: standing throws on a RUN capture)
  sim_ms        the sim man's speed over the 0.4 s before the release (the review's 117 of 250 definition; context)
  travel_m      the drawn pelvis travel from s to 0.5 s after the release (the hop / drift a run capture adds)
  windup_shown  (r - s) / 30 s: how long the throw was on screen before the ball left
  windup_cap    the capture's own time from its first frame to its release: the key in the log's "TAG keytime throw"
                line when there is one, else the clip time on the release frame
  skipped       the clip time on its first shown frame (how much of the capture's run-in was never shown)
  fit           windup_shown / windup_cap (1 = the whole windup played at its own speed; < 0.6 = started partway / rushed)
  shown_ok      the log's "shown" asset (what the visible body evaluated) is the telemetry's capture (- without a log)

Summary: throws, standing throws, standing on a RUN capture (count, share), the review's sim-speed version, windup shown
vs capture (medians, share fit < 0.6), and the worst cases to film.
"""
import argparse
import json
import os
import re
import sys

import numpy as np
import pandas as pd

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import shown_common as sc  # noqa: E402

RUN_RE = re.compile(r"Pass_Run|Rollout|Throw_Run|OnRun|OnTheRun|Scramble", re.I)
TOSS_RE = re.compile(r"Toss|Pitch|Shovel|Handoff|Lateral", re.I)
THROW_RE = re.compile(r"Pass|Throw", re.I)
STAND_MS = 1.0
PRE_FRAMES = 12
AFTER_FRAMES = 15
RUSHED = 0.6
KEY = re.compile(r"TAG keytime throw #(\d+) clip (\d+) frame (\d+): (?:none|in) (-?[\d.]+) s \((\w+):([^@,]*)@?([-\d.]*), at (-?[\d.]+), key (-?[\d.]+)\).*?(?:, shown (\S+))?$")
CLIPLINE = re.compile(r"TAG throw clip #(\d+) (\S+): key ([\d.]+).*?\(kind (\d+), from ([-\d.]+), rate ([\d.]+)\)")

_KEYS = {}


def log_keys(log):
    """{clip: [(frame, asset, key, shown, from, rate)]} from the run log's throw lines (cached per log)."""
    if not log or not os.path.isfile(log):
        return {}
    if log in _KEYS:
        return _KEYS[log]
    out, last = {}, None
    with open(log, encoding="utf-8", errors="replace") as fh:
        for line in fh:
            if "TAG throw clip #" in line:
                m = CLIPLINE.search(line)
                if m:
                    last = (m.group(2), float(m.group(5)), float(m.group(6)))
                continue
            if "TAG keytime throw" not in line:
                continue
            m = KEY.search(line.rstrip())
            if not m:
                continue
            asset = m.group(6)
            frm, rate = (last[1], last[2]) if last and last[0] == asset else (np.nan, np.nan)
            out.setdefault(int(m.group(2)), []).append((int(m.group(3)), asset, float(m.group(9)), m.group(10) or "", frm, rate))
    _KEYS[log] = out
    return out


def kind_of(asset):
    if not asset:
        return "NONE"
    if TOSS_RE.search(asset):
        return "TOSS"
    if RUN_RE.search(asset):
        return "RUN"
    return "SET" if THROW_RE.search(asset) else "OTHER"


def clip_throws(run, log, clip, d, ev=None, fps=sc.FPS):
    out = []
    F = sc.frames_table(d)
    fr = F.index.values
    mode = F.ballmode.astype(str).values
    st = F.state.astype(str).values
    keys = log_keys(log).get(clip, [])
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
        m1, asset, t1 = sc.parse_anim(Q.loc[r - 1, "anim"])
        s = r - 1
        while s - 1 in Q.index and sc.parse_anim(Q.loc[s - 1, "anim"])[1] == asset and asset:
            s -= 1
        _, _, ts = sc.parse_anim(Q.loc[s, "anim"])
        mr, ar, tr = sc.parse_anim(Q.loc[r, "anim"]) if r in Q.index else ("", "", np.nan)
        t_rel = tr if ar == asset and tr == tr else (t1 + 1.0 / fps if t1 == t1 else np.nan)
        # the log's key for this throw (same clip, frame within 3 of the release)
        k = min((x for x in keys if abs(x[0] - r) <= 3 and x[1] == asset), key=lambda x: abs(x[0] - r), default=None)
        cap = k[2] if k else t_rel
        skipped = ts if ts == ts else (k[4] if k else np.nan)
        shown = (r - s) / fps
        P = Q.reindex(range(s - PRE_FRAMES, r + AFTER_FRAMES + 1))
        px, py = P.pvx.to_numpy(dtype=float), P.pvy.to_numpy(dtype=float)
        stp = np.hypot(np.diff(px), np.diff(py)) / 100.0
        pre = stp[:PRE_FRAMES]
        pre_ms = float(np.nanmean(pre) * fps) if np.isfinite(pre).any() else np.nan
        travel = float(np.nansum(stp[PRE_FRAMES:]))
        simt = float(F.simt.loc[r])
        W = Q[(Q.index >= r - PRE_FRAMES) & (Q.index <= r + 1)]
        sim_ms = float(np.hypot(W.svx.astype(float), W.svy.astype(float)).mean() * sc.YD) if len(W) else np.nan
        kd = kind_of(asset)
        out.append(dict(run=run, clip=clip, frame=r, s=s, play=int(F.play.loc[r]), simt=round(simt, 2), man=sc.man(Q.loc[r - 1]),
                        mode=m1, capture=sc.short(asset), kind=kd, pre_ms=round(pre_ms, 2), standing=int(pre_ms == pre_ms and pre_ms < STAND_MS),
                        sim_ms=round(sim_ms, 2), sim_standing=int(sim_ms == sim_ms and sim_ms < STAND_MS), travel_m=round(travel, 2),
                        windup_shown=round(shown, 3), windup_cap=round(float(cap), 3) if cap == cap else None,
                        skipped=round(float(skipped), 3) if skipped == skipped else None,
                        fit=round(shown / cap, 2) if cap == cap and cap > 0.05 else None, key_from_log=int(k is not None),
                        shown_ok=(int(k[3] == asset) if k and k[3] else None), log=log))
    return out


def summarize(rows, games=None):
    T = [r for r in rows if r["kind"] in ("RUN", "SET", "OTHER", "NONE")]
    n = len(T)
    if not n:
        return {"n": 0}
    stand = [r for r in T if r["standing"]]
    srun = [r for r in stand if r["kind"] == "RUN"]
    sim_st = [r for r in T if r["sim_standing"]]
    sim_run = [r for r in sim_st if r["kind"] == "RUN"]
    fits = [r["fit"] for r in T if r["fit"] is not None and r["kind"] in ("RUN", "SET")]
    so = [r["shown_ok"] for r in T if r["shown_ok"] is not None]
    return {"n": n, "games": games, "run_captures": sum(r["kind"] == "RUN" for r in T), "no_throw_capture": sum(r["kind"] in ("NONE", "OTHER") for r in T),
            "standing": len(stand), "standing_on_run_capture": len(srun),
            "standing_run_share": round(len(srun) / max(len(stand), 1), 3),
            "review_sim_standing": len(sim_st), "review_sim_standing_on_run": len(sim_run),
            "standing_run_travel_m_median": round(sc.pct([r["travel_m"] for r in srun], 50), 2) if srun else None,
            "windup_shown_median_s": round(sc.pct([r["windup_shown"] for r in T], 50), 3),
            "windup_cap_median_s": round(sc.pct([r["windup_cap"] for r in T if r["windup_cap"] is not None], 50), 3),
            "fit_median": round(sc.pct(fits, 50), 2) if fits else None, "fit_p10": round(sc.pct(fits, 10), 2) if fits else None,
            "rushed_share": round(sum(f < RUSHED for f in fits) / max(len(fits), 1), 3),
            "skipped_median_s": round(sc.pct([r["skipped"] for r in T if r["skipped"] is not None], 50), 3),
            "shown_ok_share": round(sum(so) / len(so), 3) if so else None, "tosses_left_out": len(rows) - n}


def main():
    ap = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    ap.add_argument("runs", nargs="+")
    ap.add_argument("--rows", action="store_true")
    ap.add_argument("--worst", type=int, default=12)
    ap.add_argument("--film", action="store_true", help="print the command that re-films each worst clip")
    ap.add_argument("--json")
    a = ap.parse_args()
    runs = sc.find_runs(a.runs)
    if not runs:
        print("throw_fit: no telemetry in %s" % a.runs)
        return 2
    rows = []
    sc.scan(runs, [lambda run, tele, log, clip, d, ev: rows.extend(clip_throws(run, log, clip, d, ev))])
    pd.set_option("display.width", 260)
    pd.set_option("display.max_colwidth", 70)
    if a.rows and rows:
        print(pd.DataFrame(rows).drop(columns=["log"]).to_string())
    print("\nper run:")
    for name, _, _ in runs:
        s = summarize([r for r in rows if r["run"] == name])
        if s["n"]:
            print("  %-12s throws %3d  standing %3d, on a run capture %3d (%.0f%%) | sim-standing %3d on run %3d | windup shown %.2f s vs capture %.2f s, fit median %.2f, < %.1f %.0f%%" % (
                name, s["n"], s["standing"], s["standing_on_run_capture"], 100 * s["standing_run_share"], s["review_sim_standing"],
                s["review_sim_standing_on_run"], s["windup_shown_median_s"], s["windup_cap_median_s"], s["fit_median"] or 0, RUSHED, 100 * s["rushed_share"]))
    S = summarize(rows, len(runs))
    print("\nALL: %s" % json.dumps(S))
    if S["n"]:
        print("throws %d in %d runs: standing at the windup (drawn pelvis < %.0f m/s) %d, of them on an on-the-run / rollout capture %d (%.0f%%); "
              "review definition (sim < 1 m/s, last 0.4 s) %d of %d; windup on screen median %.2f s against the capture's own %.2f s (fit median %.2f, "
              "%.0f%% under %.1f); capture run-in never shown median %.2f s" % (
                  S["n"], len(runs), STAND_MS, S["standing"], S["standing_on_run_capture"], 100 * S["standing_run_share"], S["review_sim_standing_on_run"],
                  S["review_sim_standing"], S["windup_shown_median_s"], S["windup_cap_median_s"], S["fit_median"] or 0, 100 * S["rushed_share"], RUSHED,
                  S["skipped_median_s"]))
        bad = sorted([r for r in rows if r["standing"] and r["kind"] == "RUN"], key=lambda r: -r["travel_m"])
        print("\nstanding QBs on run captures, most drift first (film these):")
        for r in bad[:a.worst]:
            print("  %s c%03d f%d t %.2f %s: %s, before %.1f m/s (sim %.1f), body travels %.1f m windup..+0.5 s, windup %.2f s shown vs %s s capture (skipped %s)" % (
                r["run"], r["clip"], r["frame"], r["simt"], r["man"], r["capture"], r["pre_ms"], r["sim_ms"], r["travel_m"], r["windup_shown"],
                r["windup_cap"], r["skipped"]))
            cmd = sc.film_cmd(r["log"], r["clip"]) if a.film else ""
            if cmd:
                print("      film: %s" % cmd)
        rush = sorted([r for r in rows if r["fit"] is not None and r["kind"] in ("RUN", "SET")], key=lambda r: r["fit"])
        print("\nmost rushed windups:")
        for r in rush[:a.worst]:
            print("  %s c%03d f%d t %.2f %s: %s %.2f s shown of %.2f s (from %s, fit %.2f)" % (
                r["run"], r["clip"], r["frame"], r["simt"], r["man"], r["capture"], r["windup_shown"], r["windup_cap"], r["skipped"], r["fit"]))
    if a.json:
        with open(a.json, "w", encoding="utf-8") as fh:
            json.dump({"summary": S, "rows": [{k: v for k, v in r.items() if k != "log"} for r in rows]}, fh, indent=1, default=float)
    return 0


if __name__ == "__main__":
    sys.exit(main())
