# Unreal Editor Python (headless). P5 seams, item 4: PoseSearch notify states on the start, stop and pivot captures of
# the pack bodies' motion matching databases (/Game/TAG/AnimH/MM), so a search does not jump into (or out of) the middle
# of one of them:
#   - a start (PSD_TAG_*Starts*): Block Transition from 0.15 s to where its root first reaches 80 % of its top speed - the
#     search may enter it at its stance, not on its third step;
#   - a stop (any database entry with "Stop" in its name): Block Transition from where its root last runs at 80 % of its
#     top speed before it stops to 0.1 s past the stop (under 10 % of the top speed) - the plant is played through;
#   - a pivot (PSD_TAG_*Pivots*, *SpinTransition*): Block Transition over the span its root turns faster than 120 deg/s;
#   - any entry with a reviewed usable window (Content/TAG/AnimH/Pack/pack_fix.json "window"): Exclude From Database
#     before its t0 and after its t1.
# All on their own notify track, TAG_Seams (rebuilt on each run: the run is the whole state). The asset changes, so each
# database that holds it re-indexes: in the editor on its next load (FTagMotionMatchNode reads an indexing database as
# not ready, as before), in a packaged game at the next cook. Not run, nothing changes: the databases are as today.
#   UnrealEditor-Cmd.exe TAGGridiron.uproject -run=pythonscript -script="<this file>" -unattended -nosplash -nullrhi
#   (TAG_SEAMS_DRY=1: the plan only, nothing written; TAG_SEAMS_REMOVE=1: the TAG_Seams tracks taken off again)
# Report: Saved/mm_transition_tags_hero.json (each capture: what was tagged, its windows, its top speed / turn rate)
# The lead's steps after the merge: run this, then rebuild the package (BuildCookRun: the cook re-indexes the databases);
# in the editor the first PIE after it waits on the index builds.
import json
import math
import os

import unreal

EAL = unreal.EditorAssetLibrary
ANL = unreal.AnimationLibrary
LIB = unreal.TagEditorLib
MM = "/Game/TAG/AnimH/MM/"
TRACK = "TAG_Seams"
HZ = 30.0
DRY = os.environ.get("TAG_SEAMS_DRY", "") == "1"
REMOVE = os.environ.get("TAG_SEAMS_REMOVE", "") == "1"
SAVED = unreal.Paths.convert_relative_path_to_full(unreal.Paths.project_saved_dir())
REPORT = os.path.join(SAVED, "mm_transition_tags_hero.json")
PACK_FIX = os.path.join(unreal.Paths.convert_relative_path_to_full(unreal.Paths.project_content_dir()), "TAG", "AnimH", "Pack", "pack_fix.json")
START_FROM, START_TO, STOP_PAST, PIVOT_DEG = 0.15, 0.8, 0.1, 120.0
rep = {"dry": DRY, "remove": REMOVE, "tagged": {}, "skipped": {}, "errors": []}


def root_track(seq):
    """The root's ground position (cm) and yaw (deg) at 30 Hz over the capture."""
    n = max(2, int(seq.get_play_length() * HZ) + 1)
    pts = []
    for i in range(n):
        t = min(i / HZ, seq.get_play_length())
        x = ANL.get_bone_pose_for_time(seq, "root", t, False)
        loc, rot = x.translation, x.rotation.rotator()
        pts.append((loc.x, loc.y, rot.yaw))
    return pts


def speeds(pts):
    return [math.hypot(pts[i + 1][0] - pts[i][0], pts[i + 1][1] - pts[i][1]) * HZ for i in range(len(pts) - 1)]


def turn_rates(pts):
    out = []
    for i in range(len(pts) - 1):
        d = (pts[i + 1][2] - pts[i][2] + 180.0) % 360.0 - 180.0
        out.append(abs(d) * HZ)
    return out


def start_window(sp):
    top = max(sp) if sp else 0.0
    if top < 50.0:
        return None
    for i, s in enumerate(sp):
        if s >= START_TO * top and i / HZ > START_FROM + 0.1:
            return (START_FROM, i / HZ)
    return None


def stop_window(sp):
    top = max(sp) if sp else 0.0
    if top < 50.0:
        return None
    imax = sp.index(top)
    stop = next((i for i in range(imax, len(sp)) if sp[i] < 0.1 * top), None)
    if stop is None:
        return None
    onset = max(i for i in range(imax, stop + 1) if sp[i] >= START_TO * top)
    t0, t1 = onset / HZ, min((stop / HZ) + STOP_PAST, (len(sp)) / HZ)
    return (t0, t1) if t1 - t0 > 0.1 else None


def pivot_window(tr):
    fast = [i for i, r in enumerate(tr) if r > PIVOT_DEG]
    if not fast:
        return None
    t0, t1 = fast[0] / HZ, (fast[-1] + 1) / HZ
    return (t0, t1) if t1 - t0 > 0.1 else None


def clear_track(seq):
    try:
        if TRACK in [str(n) for n in ANL.get_animation_notify_track_names(seq)]:
            ANL.remove_animation_notify_track(seq, TRACK)
            return True
    except Exception as e:  # noqa: BLE001
        rep["errors"].append("clear %s: %s" % (seq.get_name(), e))
    return False


def add_state(seq, t0, t1, cls):
    ANL.add_animation_notify_state_event(seq, TRACK, t0, max(1.0 / HZ, t1 - t0), cls)


try:
    reg = unreal.AssetRegistryHelpers.get_asset_registry()
    reg.scan_paths_synchronous(["/Game/TAG/AnimH"], True)
    by_name = {str(d.asset_name): str(d.package_name) for d in reg.get_assets(unreal.ARFilter(
        package_paths=["/Game/TAG/AnimH/Authored", "/Game/TAG/AnimH/Pack"], recursive_paths=True))}
    windows = {}
    if os.path.exists(PACK_FIX):
        windows = json.load(open(PACK_FIX, encoding="utf-8")).get("window", {})
    # what each capture is, by the databases that hold it
    kind = {}
    dbs = sorted({p.split(".")[0] for p in EAL.list_assets(MM, recursive=False, include_folder=False)
                  if p.split(".")[0].rsplit("/", 1)[1].startswith("PSD_TAG_")})
    for path in dbs:
        dbn = path.rsplit("/", 1)[1]
        db = unreal.load_asset(path)
        for n in [str(x) for x in LIB.database_anim_names(db)]:
            k = kind.setdefault(n, set())
            if "Stop" in n:
                k.add("stop")
            if "Starts" in dbn:
                k.add("start")
            if "Pivots" in dbn or "SpinTransition" in dbn:
                k.add("pivot")
            if n in windows:
                k.add("window")
    for n, k in sorted(kind.items()):
        if not k:
            continue
        path = by_name.get(n)
        seq = unreal.load_asset(path) if path else None
        if not isinstance(seq, unreal.AnimSequence):
            rep["skipped"][n] = "not found"
            continue
        if REMOVE:
            if not DRY and clear_track(seq):
                EAL.save_asset(path, only_if_is_dirty=False)
                rep["tagged"][n] = "removed"
            continue
        pts = root_track(seq)
        sp, tr = speeds(pts), turn_rates(pts)
        plan = []
        if "start" in k and (w := start_window(sp)):
            plan.append(("block", w, "start"))
        if "stop" in k and (w := stop_window(sp)):
            plan.append(("block", w, "stop"))
        if "pivot" in k and (w := pivot_window(tr)):
            plan.append(("block", w, "pivot"))
        if "window" in k:
            t0, t1 = windows[n]
            if t0 > 1.0 / HZ:
                plan.append(("exclude", (0.0, t0), "window"))
            if t1 < seq.get_play_length() - 1.0 / HZ:
                plan.append(("exclude", (t1, seq.get_play_length()), "window"))
        rep["tagged"][n] = {"kinds": sorted(k), "top_speed": round(max(sp) if sp else 0.0), "top_turn": round(max(tr) if tr else 0.0),
                            "plan": [(a, [round(w[0], 3), round(w[1], 3)], why) for a, w, why in plan]}
        if DRY:
            continue
        clear_track(seq)
        if not plan:
            EAL.save_asset(path, only_if_is_dirty=False)
            continue
        ANL.add_animation_notify_track(seq, TRACK, unreal.LinearColor(0.2, 0.6, 1.0, 1.0))
        for a, w, _ in plan:
            add_state(seq, w[0], w[1], unreal.AnimNotifyState_PoseSearchBlockTransition if a == "block" else unreal.AnimNotifyState_PoseSearchExcludeFromDatabase)
        EAL.save_asset(path, only_if_is_dirty=False)
except Exception:
    import traceback
    rep["errors"].append(traceback.format_exc()[-1500:])
json.dump(rep, open(REPORT, "w"), indent=1)
n_block = sum(1 for v in rep["tagged"].values() if isinstance(v, dict) for p in v["plan"] if p[0] == "block")
n_excl = sum(1 for v in rep["tagged"].values() if isinstance(v, dict) for p in v["plan"] if p[0] == "exclude")
unreal.log("TAG_MM_SEAMS %s" % json.dumps({"captures": len(rep["tagged"]), "block": n_block, "exclude": n_excl,
                                          "skipped": len(rep["skipped"]), "errors": rep["errors"][:3], "dry": DRY, "remove": REMOVE}))
