"""What the game actually played: per-asset play counts from the CPU-vs-CPU test games' per-frame telemetry.

  py -3.12 -I catalog_played.py [--runs "%LOCALAPPDATA%/TAGAnim/s6b_*"] [--out Tools/Anim/catalog/played.json] [--jobs 4]

Each telemetry file (<run>/telemetry/c###.csv, one per play) has a row per man per frame; its `anim` column is
`mode:asset[@time]` (mode mm = motion matching's current pose source, clip = a looping clip, one = a one-shot, qb = the
quarterback's own state machine, fall / getup = the tackle plan's). A play of an asset is a distinct start: the man's anim
switching to the asset, or (not a looping clip or motion matching) its time running backwards (restarted). Counted per asset: plays (total and by mode), the positions and roles of the men who
played it (at the start), the games it appeared in, frames shown. CPU-only games under-sample the user-only moves (pad
rush moves, jukes, stiff arms...). The result is small and kept in the repo so the telemetry (GBs) can be deleted.
"""
import argparse
import collections
import csv
import glob
import json
import os
from concurrent.futures import ProcessPoolExecutor

HERE = os.path.dirname(os.path.abspath(__file__))


def one_file(path):
    """-> {asset: [plays, {mode: n}, {pos: n}, {role: n}, frames]}"""
    out = {}
    prev = {}
    with open(path, "r", newline="", errors="replace") as f:
        head = f.readline().rstrip("\r\n").split(",")
        pi, posi, ri, ai = head.index("pid"), head.index("pos"), head.index("role"), head.index("anim")
        nh = len(head)
        for line in f:
            if '"' in line:
                row = next(csv.reader([line]))
            else:
                row = line.rstrip("\r\n").split(",")
            if len(row) != nh:
                continue
            a = row[ai]
            if not a or ":" not in a:
                continue
            mode, rest = a.split(":", 1)
            t = None
            if "@" in rest:
                rest, ts = rest.rsplit("@", 1)
                try:
                    t = float(ts)
                except ValueError:
                    t = None
            pid = row[pi]
            rec = out.get(rest)
            if rec is None:
                rec = out[rest] = [0, {}, {}, {}, 0]
            rec[4] += 1
            p = prev.get(pid)
            # (a looping clip wrapping round is the same play: only a one-shot whose time runs back restarted)
            new = p is None or p[0] != rest or (mode not in ("clip", "mm") and t is not None and p[1] is not None and t < p[1] - 0.05)
            prev[pid] = (rest, t)
            if new:
                rec[0] += 1
                rec[1][mode] = rec[1].get(mode, 0) + 1
                rec[2][row[posi]] = rec[2].get(row[posi], 0) + 1
                rec[3][row[ri]] = rec[3].get(row[ri], 0) + 1
    return path, out


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--runs", default=os.path.join(os.environ.get("LOCALAPPDATA", ""), "TAGAnim", "s6b_*"))
    ap.add_argument("--out", default=os.path.join(HERE, "catalog", "played.json"))
    ap.add_argument("--jobs", type=int, default=4)
    a = ap.parse_args()
    runs = sorted(d for d in glob.glob(a.runs) if os.path.isdir(os.path.join(d, "telemetry")))
    files = [(os.path.basename(r), p) for r in runs for p in sorted(glob.glob(os.path.join(r, "telemetry", "c*.csv")))]
    print("%d runs, %d telemetry files" % (len(runs), len(files)), flush=True)
    run_of = {p: r for r, p in files}
    agg = {}
    done = 0
    with ProcessPoolExecutor(min(4, a.jobs)) as ex:
        for path, out in ex.map(one_file, [p for _, p in files], chunksize=4):
            run = run_of[path]
            for asset, (n, modes, pos, roles, fr) in out.items():
                r = agg.setdefault(asset, {"plays": 0, "modes": collections.Counter(), "pos": collections.Counter(), "roles": collections.Counter(), "games": set(), "frames": 0})
                r["plays"] += n
                r["modes"].update(modes)
                r["pos"].update(pos)
                r["roles"].update(roles)
                r["games"].add(run)
                r["frames"] += fr
            done += 1
            if done % 200 == 0:
                print("  %d / %d files" % (done, len(files)), flush=True)
    res = {"_meta": {"runs": [os.path.basename(r) for r in runs], "files": len(files),
                     "note": "plays = distinct starts per man (anim switched to the asset or its time restarted); CPU-vs-CPU games"},
           "assets": {k: {"plays": v["plays"], "modes": dict(v["modes"]), "pos": dict(v["pos"].most_common()), "roles": dict(v["roles"].most_common()),
                          "games": len(v["games"]), "frames": v["frames"]} for k, v in sorted(agg.items())}}
    os.makedirs(os.path.dirname(a.out), exist_ok=True)
    with open(a.out, "w", encoding="utf-8") as f:
        json.dump(res, f, indent=0, separators=(",", ":"))
    pk = [k for k in agg if k.startswith("A_TAG_Pack_")]
    print("wrote %s: %d assets (%d pack assets)" % (a.out, len(agg), len(pk)))


if __name__ == "__main__":
    main()
