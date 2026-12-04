"""The three shown-truth headline numbers of one telemetry run, for the scorecard (analyze.py -> score.py) and the gate's
defect summary (Tools/QA/defects.py). Reported only: no band, no budget, no pass/fail yet.

    python shown_truth.py RUN [RUN ...]       (prints the headline block per run and over all of them)

  catch_far_share        catches with the drawn ball > 30 cm from both drawn hands on the frame the catch counts
                         (catch_hands.py; thru_share = the ball through the torso before the hands)
  glides_per_game        bodies on the ground (or on an in-place get-up) travelling >= 2 m outside a fall / tackle capture
                         (ground_glide.py; with metres, the worst, pop-ups from the ground in <= 8 frames)
  standing_run_share     standing QBs (drawn pelvis < 1 m/s before the windup) throwing with an on-the-run / rollout
                         capture, share of standing throws (throw_fit.py; with the windup shown vs the capture's own)
"""
import json
import os
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import shown_common as sc  # noqa: E402
import catch_hands  # noqa: E402
import ground_glide  # noqa: E402
import throw_fit  # noqa: E402


def measure(runs, quiet=True):
    """runs = [(name, tele, log)] -> (summary dict, catches, spans, pops, throws)"""
    catches, spans, pops, throws = [], [], [], []
    plays = [0]

    def fn(run, tele, log, clip, d, ev):
        catches.extend(catch_hands.clip_catches(run, log, clip, d, ev))
        s, p = ground_glide.clip_glides(run, log, clip, d, ev)
        spans.extend(s)
        pops.extend(p)
        throws.extend(throw_fit.clip_throws(run, log, clip, d, ev))
        plays[0] += ground_glide.plays_in(d)

    sc.scan(runs, [fn], quiet=quiet)
    games = len(runs)
    C = catch_hands.summarize(catches, games)
    G = ground_glide.summarize(spans, pops, plays[0], games)
    T = throw_fit.summarize(throws, games)
    S = {"about": "reported only (no band yet): Tools/Realism/catch_hands.py, ground_glide.py, throw_fit.py",
         "runs": games, "plays": plays[0],
         "catch_far_share": C.get("far_share"), "catch_thru_share": C.get("thru_share"), "catches": C.get("n", 0),
         "catch_hand_gap_median_cm": C.get("hand_c_median_cm"),
         "glides_per_game": G["glides_per_game"], "glide_m_per_game": G["glide_m_per_game"], "glides": G["glides"],
         "worst_glide_m": G["worst_glide_m"], "worst_glide": G["worst_glide"], "popups_per_game": G["popups_per_game"],
         "standing_run_share": T.get("standing_run_share"), "standing_on_run_capture": T.get("standing_on_run_capture"),
         "standing_throws": T.get("standing"), "throws": T.get("n", 0),
         "windup_shown_median_s": T.get("windup_shown_median_s"), "windup_cap_median_s": T.get("windup_cap_median_s"),
         "catch": C, "glide": G, "throw": T}
    return S, catches, spans, pops, throws


def headline(tele_or_run, log=None):
    """The summary for one run folder or telemetry folder (log: the run's log, optional)."""
    runs = sc.find_runs([tele_or_run])
    if not runs:
        return {"about": "no telemetry", "runs": 0}
    if log:
        runs = [(runs[0][0], runs[0][1], log)]
    return measure(runs)[0]


def lines(S):
    """Short text lines for a report."""
    if not S.get("runs"):
        return ["shown truth: no telemetry"]
    out = ["catches: %s of %d with the ball > 30 cm from both hands on the catch frame (%s through the body first; hand gap median %s cm)" % (
               _pc(S["catch_far_share"]), S["catches"], _pc(S["catch_thru_share"]), S["catch_hand_gap_median_cm"]),
           "ground glides >= 2 m outside fall captures: %.1f a game (%.1f m a game, worst %.1f m: %s); pop-ups from the ground %.1f a game" % (
               S["glides_per_game"], S["glide_m_per_game"], S["worst_glide_m"], S["worst_glide"] or "-", S["popups_per_game"]),
           "standing throws on a run / rollout capture: %s of %s standing (%s); windup on screen %s s vs the capture's %s s" % (
               S["standing_on_run_capture"], S["standing_throws"], _pc(S["standing_run_share"]), S["windup_shown_median_s"], S["windup_cap_median_s"])]
    return out


def _pc(v):
    return "%.0f%%" % (100 * v) if isinstance(v, (int, float)) else "-"


if __name__ == "__main__":
    runs = sc.find_runs(sys.argv[1:])
    if not runs:
        print("shown_truth: no telemetry in %s" % sys.argv[1:])
        sys.exit(2)
    for r in runs:
        S = measure([r])[0]
        print("== %s" % r[0])
        for ln in lines(S):
            print("  " + ln)
    if len(runs) > 1:
        S = measure(runs)[0]
        print("== all %d runs" % len(runs))
        for ln in lines(S):
            print("  " + ln)
        print(json.dumps({k: v for k, v in S.items() if k not in ("catch", "glide", "throw")}))
