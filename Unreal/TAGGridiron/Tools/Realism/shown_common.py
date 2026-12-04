# Shared loading for the shown-truth tools (catch_hands.py, ground_glide.py, throw_fit.py, shown_truth.py).
#
# Input: -TagHighlights -TagHlFull telemetry (AMatchDirector::HlTelemetry). One row per man per filmed frame, written at
# the start of the next director tick, so the bones (hl*/hr* hands, pvx/pvy/pz pelvis, hdx/hdy/hdz head), the actor
# (wx/wy) and the drawn ball (bwx/bwy/bwz, NaN while hidden) are what that frame showed. `anim` is the athlete's
# TelemetryAnim(): mode:asset[@clip time]. A clip file can hold several plays (-TagHuddleSecs runs them together), so
# plays are split here at each presnap -> live change. Lengths are cm in the world, speeds m/s.
import glob
import os
import re
import sys

import numpy as np
import pandas as pd

FPS = 30.0
YD = 0.9144
HERE = os.path.dirname(os.path.abspath(__file__))

COLS = ["frame", "state", "simt", "ballmode", "bwx", "bwy", "bwz", "pid", "num", "pos", "side", "role", "sstate", "sanim",
        "svx", "svy", "ball", "hidden", "wx", "wy", "down", "pz", "hdz", "hrx", "hry", "hrz", "hlx", "hly", "hlz",
        "pvx", "pvy", "hdx", "hdy", "anim"]
STR = {"state": str, "ballmode": str, "pos": str, "side": str, "role": str, "sstate": str, "sanim": str, "anim": str}

# captures made to travel on the ground with the sim's tackle: falls (mode fall:), tackle pairs (both men), piles. Momentum
# slides inside these read as natural on film (04-visual-evidence B); ground travel outside them is the glide. Not here on
# purpose: catch-and-fall, dive, swat, whiff and missed-tackle captures (they end on the turf while the sim man runs on).
FALL_RE = re.compile(r"Tackle_|Tackled|Breakdown|PileOn|Pile_On|Gang|_PT_|Sack_", re.I)
NOT_FALL_RE = re.compile(r"Missed_Tackle|Brkn_Tackle|BrokenTkle|Broken_Tackle|Whiff", re.I)
FALL_MODES = ("fall", "ragdoll")


def is_fall(anim):
    m, asset, _ = parse_anim(anim)
    if m in FALL_MODES:
        return True
    return bool(asset) and bool(FALL_RE.search(asset)) and not NOT_FALL_RE.search(asset)


def find_runs(args):
    """Run folders (with telemetry/ and run.log) or telemetry folders; globs allowed. -> [(name, tele, log)]"""
    out = []
    for a in args:
        for p in sorted(glob.glob(os.path.expandvars(a))) or [a]:
            p = os.path.abspath(p)
            if os.path.isdir(os.path.join(p, "telemetry")):
                tele, run = os.path.join(p, "telemetry"), p
            elif os.path.isdir(p):
                tele, run = p, os.path.dirname(p)
            else:
                continue
            log = next((c for c in (os.path.join(run, "run.log"), os.path.join(tele, "run.log")) if os.path.isfile(c)), None)
            if glob.glob(os.path.join(tele, "c[0-9][0-9][0-9].csv")):
                out.append((os.path.basename(run), tele, log))
    return out


def clip_files(tele):
    return [(int(os.path.basename(f)[1:4]), f) for f in sorted(glob.glob(os.path.join(tele, "c[0-9][0-9][0-9].csv")))]


def load_clip(path):
    head = pd.read_csv(path, nrows=0).columns
    cols = [c for c in COLS if c in head]
    d = pd.read_csv(path, usecols=cols, dtype={k: v for k, v in STR.items() if k in cols}, low_memory=False)
    return prep(d)


def prep(d):
    """Missing columns as NaN, rows by man then frame, the play index (a new play at every presnap -> live)."""
    for c in COLS:
        if c not in d.columns:
            d[c] = np.nan
    fr = d[["frame", "state"]].drop_duplicates("frame").sort_values("frame")
    st = fr.state.astype(str).values
    prev = np.concatenate([[""], st[:-1]])
    start = (st == "live") & (prev != "live") & (prev != "post")
    play = pd.Series(np.cumsum(start), index=fr.frame.values)
    d = d.assign(play=d.frame.map(play).values)
    return d.sort_values(["pid", "frame"]).reset_index(drop=True)


def load_events(tele, clip):
    f = os.path.join(tele, "ev%03d.csv" % clip)
    if not os.path.isfile(f):
        return pd.DataFrame(columns=["t", "type", "a_role", "a_num", "b_role", "b_num", "x", "note"])
    try:
        return pd.read_csv(f, comment="#")
    except (pd.errors.ParserError, pd.errors.EmptyDataError):
        return pd.DataFrame(columns=["t", "type", "a_role", "a_num", "b_role", "b_num", "x", "note"])


def parse_anim(a):
    """'one:A_TAG_Pack_X__P01@0.52' -> ('one', 'A_TAG_Pack_X__P01', 0.52)"""
    if not isinstance(a, str) or ":" not in a:
        return (a if isinstance(a, str) else "", "", np.nan)
    mode, rest = a.split(":", 1)
    asset, _, t = rest.partition("@")
    try:
        tt = float(t) if t else np.nan
    except ValueError:
        tt = np.nan
    return mode, asset, tt


def short(asset):
    return re.sub(r"^A_TAG_(Pack_)?", "", asset or "")


def man(r):
    try:
        num = int(r["num"])
    except (TypeError, ValueError):
        num = -1
    return "%s#%d %s" % (r.get("role", "?") if isinstance(r.get("role"), str) else "?", num, r.get("pos", "?"))


def by_man(d):
    """{pid: rows of that man indexed by frame} (rows of a clip, one per frame)."""
    return {pid: g.drop_duplicates("frame").set_index("frame") for pid, g in d.groupby("pid")}


def frames_table(d):
    """One row per frame: state, sim time, play, the drawn ball, the sim ball mode, who holds the ball (pid or -1)."""
    F = d.drop_duplicates("frame").set_index("frame").sort_index()[["state", "simt", "play", "ballmode", "bwx", "bwy", "bwz"]].copy()
    hold = d[d.ball == 1].drop_duplicates("frame").set_index("frame").pid
    F["holder"] = hold.reindex(F.index).fillna(-1).astype(int)
    return F


def v3(g, f, cols):
    """The vector of columns cols of man rows g at frame f (NaNs if he has no row there)."""
    if f not in g.index:
        return np.full(len(cols), np.nan)
    return g.loc[f, cols].to_numpy(dtype=float)


def segdist(p, a, b):
    ab = b - a
    t = np.clip(np.dot(p - a, ab) / max(float(np.dot(ab, ab)), 1e-6), 0.0, 1.0)
    return float(np.linalg.norm(p - (a + t * ab)))


def pct(v, q):
    v = [x for x in v if x == x]
    return float(np.percentile(v, q)) if v else float("nan")


def film_cmd(log, clip):
    """The defects.py replay command for a clip (deterministic re-film), or '' without a log."""
    if not log:
        return ""
    try:
        sys.path.insert(0, os.path.join(HERE, "..", "QA"))
        import defects  # noqa: E402  (Tools/QA/defects.py: parse_log / repro_cmd)
        info = _LOGINFO.get(log) or _LOGINFO.setdefault(log, defects.parse_log(log))
        return defects.repro_cmd(info["cmdline"], clip, info["clips"].get(clip, {}).get("q"))
    except Exception:  # (a film hint only: never fail a measurement over it)
        return ""


_LOGINFO = {}


def scan(runs, fns, quiet=False):
    """Load every clip of every run once and hand it to each fn(run_name, tele, log, clip, d, ev)."""
    for name, tele, log in runs:
        files = clip_files(tele)
        if not quiet:
            print("  %s: %d clips" % (name, len(files)), file=sys.stderr)
        for clip, f in files:
            try:
                d = load_clip(f)
            except (pd.errors.ParserError, pd.errors.EmptyDataError, ValueError) as e:
                print("  skip %s: %s" % (f, e), file=sys.stderr)
                continue
            if not len(d):
                continue
            ev = load_events(tele, clip)
            for fn in fns:
                fn(name, tele, log, clip, d, ev)
