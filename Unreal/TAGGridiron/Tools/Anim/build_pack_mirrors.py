"""Blender batch runner: left/right-mirrored copies of pack captures, built at the source (the capture's FBX, as the
library is), every performer of a group mirrored into the same mirrored shared space.
    blender --background --factory-startup --python Tools/Anim/build_pack_mirrors.py -- <rig.fbx> <out_dir> <groups.json>
                                                                                     <report.json> [--verify]
<groups.json>: {"groups": [{"name", "men": [asset, ...], "clips": [manifest clip, ...]}, ...]} (the first man of a group is
its reference). Each man becomes <out_dir>/<Category>/<asset>_MIR.fbx + .json: the library's own build
(mocap_retarget.build, mode "root") with spec mirror on - every bone's world matrix reflected across the man's own
sagittal plane with the Left*/Right* bones swapped (LeftFootball / RightFootball and every other Left/Right-named bone
too), per-bone axis fixes for the rig's right-handed bone frames (mocap_retarget.mirror_fixes), and his root path and
heading reflected the same way. The sidecar's anchor (the man's ground frame at his first frame, world) is reflected
across the group's reference man's sagittal plane, so the men keep their relation: the whole capture mirrored about one
plane. The sidecar carries "mirror": true, "mirror_of": <asset>.
--verify also builds each original (not exported) and measures, per man, the mirrored root path / heading / feet against
the original's reflection and, per group, the pelvis-to-pelvis distances frame by frame (original vs mirrored): report.json.
The block set (2026-12-01): every pack_blocks.json row (A, B), the 7 DbleTm_Def_Shed_*_Move groups (P01-P03) and
DefMove_BullRush__P02, 85 groups / 176 men, out_dir RawArt/Anim/PackHero; then import with Tools/Art/import_pack_library.py
(TAG_ANIM_RIG=hero TAG_PACK_CATEGORIES=Blocking TAG_PACK_DELETE_SRC=1), add the pack_index.json records ("mirror": 1,
"mirror_of") and list the pack_blocks Names in Tools/Anim/block_mirror.txt (block_table.py). The game's name-token
families leave <asset>_MIR out (Render/Athlete.cpp PackAssets).
"""
import json
import math
import os
import sys
import time
import traceback

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import bpy  # noqa: E402
from mathutils import Matrix, Vector  # noqa: E402

import mocap_retarget as MR  # noqa: E402

argv = sys.argv[sys.argv.index("--") + 1:]
rig_fbx, out_dir, groups_file, report_file = argv[:4]
VERIFY = "--verify" in argv
SZ = Matrix(((1, 0, 0, 0), (0, 1, 0, 0), (0, 0, -1, 0), (0, 0, 0, 1)))  # the trajectory frame's right axis flipped
TRACK = ("pelvis", "spine_05", "neck_01", "head", "clavicle_l", "upperarm_l", "lowerarm_l", "hand_l", "clavicle_r", "upperarm_r",
         "lowerarm_r", "hand_r", "thigh_l", "calf_l", "foot_l", "ball_l", "thigh_r", "calf_r", "foot_r", "ball_r", "LeftFootball", "RightFootball")
DUMP = argv[argv.index("--dump") + 1] if "--dump" in argv else None  # per-frame world joints of every man (contact sheets)


def anchor_frame(info):
    """The man's ground frame at his first frame (mocap_retarget.traj_frame) from his build info: anchor + heading."""
    h = math.radians(info["anchor_heading_deg"])
    fwd = Vector((math.sin(h), -math.cos(h), 0.0))
    up = Vector((0, 0, 1))
    right = fwd.cross(up)
    T = Matrix.Identity(4)
    T.col[0][:3], T.col[1][:3], T.col[2][:3] = fwd, up, right
    T.translation = Vector(info["anchor"])
    return T


def sample(target, n_out):
    """Per frame of the keyed pose: the tracked bones' positions and the root's position / yaw (asset space, metres)."""
    a = target.arm
    W = a.matrix_world
    out = {k: [] for k in TRACK + ("root", "root_yaw")}
    R0 = None
    for i in range(n_out):
        bpy.context.scene.frame_set(i)
        for k in TRACK:
            out[k].append(tuple((W @ a.pose.bones[k].matrix).to_translation()))
        R = (W @ a.pose.bones["root"].matrix).to_3x3().normalized()
        out["root"].append(tuple((W @ a.pose.bones["root"].matrix).to_translation()))
        if R0 is None:
            R0 = R.copy()
        Rr = R @ R0.inverted()  # the root's turn since frame 0 (about up)
        out["root_yaw"].append(math.degrees(math.atan2(Rr[1][0], Rr[0][0])))
    return out


def reset(target):
    a = target.arm
    a.animation_data_clear()
    for act in list(bpy.data.actions):
        bpy.data.actions.remove(act)
    for o in list(bpy.data.objects):
        if o != a:
            bpy.data.objects.remove(o)
    for coll in (bpy.data.armatures, bpy.data.meshes, bpy.data.materials):
        for d in list(coll):
            if d.users == 0:
                coll.remove(d)
    bpy.context.view_layer.objects.active = a
    a.select_set(True)
    try:
        bpy.ops.object.mode_set(mode="OBJECT")
    except RuntimeError:
        pass
    a.location = (0.0, 0.0, 0.0)
    a.rotation_euler = (0.0, 0.0, 0.0)
    for pb in a.pose.bones:
        pb.matrix_basis = Matrix.Identity(4)


def ang(d):
    return (d + 180.0) % 360.0 - 180.0


def to_world(T0, p):
    """An asset-space point (actor frame of the man's anchor) into the capture's world."""
    return (T0 @ MR.TRAJ_TO_ACTOR.inverted() @ Vector(p).to_4d()).to_3d()


bpy.ops.wm.read_factory_settings(use_empty=True)
target = MR.Target(rig_fbx)
rt = MR.Retargeter(target)
man = MR.manifest()
groups = json.load(open(groups_file, encoding="utf-8"))["groups"]
report = {"men": [], "groups": [], "failed": []}
t_start = time.time()
for g in groups:
    built = {}
    ref_T0 = None
    for asset, clip in zip(g["men"], g["clips"]):
        row = man.get(clip) or MR.resolve_clip(clip)
        cat = (row.get("category") or "Misc").replace(" ", "_")
        try:
            orig = None
            if VERIFY:
                n_o, rows_o, info_o = MR.build(target, rt, {"src": clip, "mode": "root"})
                orig = (sample(target, n_o), info_o)
                reset(target)
            n_out, rows, info = MR.build(target, rt, {"src": clip, "mode": "root", "mirror": True})
            mir = sample(target, n_out) if VERIFY else None
            folder = os.path.join(out_dir, cat)
            os.makedirs(folder, exist_ok=True)
            name = asset + "_MIR"
            MR.export(target, os.path.join(folder, name + ".fbx"), n_out)
            # the anchor reflected across the group's reference man's sagittal plane (the first man keeps his own)
            T0 = anchor_frame(info)
            if ref_T0 is None:
                ref_T0 = T0
            T0m = ref_T0 @ SZ @ ref_T0.inverted() @ T0 @ SZ
            src = dict(info, mirror=True, anchor=[round(v, 3) for v in T0m.to_translation()], anchor_heading_deg=round(MR.heading_deg(T0m), 1),
                       anchor_original=info["anchor"], anchor_heading_original=info["anchor_heading_deg"])
            meta = {"clip": clip, "asset": name, "category": cat, "frames": [0, n_out - 1], "seconds": round((n_out - 1) / float(MR.FPS_OUT), 3),
                    "source": src, "spec": {"mode": "root", "mirror": True}, "mirror": True, "mirror_of": asset, "group": g["name"]}
            meta.update(MR.measure(rows))
            json.dump(meta, open(os.path.join(folder, name + ".json"), "w"), indent=1)
            built[asset] = (orig, mir, T0, T0m, n_out)
            if VERIFY:
                o, _ = orig
                n = min(len(o["root"]), len(mir["root"]))
                refl = lambda p: (-p[0], p[1], p[2])  # the actor frame's sagittal plane: X (his left) negated
                root_err = max(math.dist(mir["root"][i], refl(o["root"][i])) for i in range(n))
                # (yaw: the mirrored root turns the other way from the same start: m(t) - m(0) = -(o(t) - o(0)))
                yaw_err = max(abs(ang((mir["root_yaw"][i] - mir["root_yaw"][0]) + (o["root_yaw"][i] - o["root_yaw"][0]))) for i in range(n))
                feet_err = max(max(math.dist(mir["foot_l"][i], refl(o["foot_r"][i])), math.dist(mir["foot_r"][i], refl(o["foot_l"][i]))) for i in range(n))
                pel_err = max(math.dist(mir["pelvis"][i], refl(o["pelvis"][i])) for i in range(n))
                hand_err = max(max(math.dist(mir["hand_l"][i], refl(o["hand_r"][i])), math.dist(mir["hand_r"][i], refl(o["hand_l"][i]))) for i in range(n))

                def planted(P):  # the ball of the foot down (within 4 cm of its lowest) and still (< 0.5 m/s)
                    z0 = min(p[2] for p in P[:n])
                    return [P[i][2] < z0 + 0.04 and (i == 0 or math.dist(P[i][:2], P[i - 1][:2]) * MR.FPS_OUT < 0.5) for i in range(n)]
                pl_o = planted(o["ball_r"]) + planted(o["ball_l"])
                pl_m = planted(mir["ball_l"]) + planted(mir["ball_r"])
                # where the mirrored man plants, the original's reflected foot is planted too (same spot)
                plant_err = max([math.dist(mir["ball_l"][i], refl(o["ball_r"][i])) for i in range(n) if pl_m[i]] +
                                [math.dist(mir["ball_r"][i], refl(o["ball_l"][i])) for i in range(n) if pl_m[n + i]] + [0.0])
                agree = sum(1 for x, y in zip(pl_o, pl_m) if x == y) / max(1, len(pl_o))
                # the scale of the test: the original against its own reflection, and against the unmirrored pose (what the
                # check reads if the mirror did nothing), and how far the original's root travels / turns
                asym = max(max(math.dist(o["foot_l"][i], refl(o["foot_r"][i])), math.dist(o["hand_l"][i], refl(o["hand_r"][i]))) for i in range(n))
                same = max(math.dist(mir["hand_r"][i], o["hand_r"][i]) for i in range(n))
                travel = max(math.dist(o["root"][i], o["root"][0]) for i in range(n))
                turn = max(abs(ang(o["root_yaw"][i])) for i in range(n))
                rec = {"asset": asset, "frames": n, "orig_root_travel_m": round(travel, 3), "orig_root_turn_deg": round(turn, 1),
                       "orig_asymmetry_cm": round(asym * 100, 1), "mirror_vs_orig_hand_r_cm": round(same * 100, 1),
                       "root_err_cm": round(root_err * 100, 3), "yaw_err_deg": round(yaw_err, 3),
                       "pelvis_err_cm": round(pel_err * 100, 3), "feet_err_cm": round(feet_err * 100, 3), "hands_err_cm": round(hand_err * 100, 3),
                       "planted_agree": round(agree, 4), "planted_frames": sum(pl_o), "planted_spot_err_cm": round(plant_err * 100, 3),
                       "football_err_cm": round(max(math.dist(mir["LeftFootball"][i], refl(o["RightFootball"][i])) for i in range(n)) * 100, 3)}
                report["men"].append(rec)
                print("TAG_MIR ok %s %d frames (travel %.2f m, turn %.0f deg, asymmetry %.0f cm, moved %.0f cm): root %.3f cm, yaw %.3f deg, "
                      "pelvis %.3f cm, feet %.3f cm, hands %.3f cm, planted agree %.3f of %d" % (
                          name, n, travel, turn, asym * 100, same * 100, rec["root_err_cm"], rec["yaw_err_deg"], rec["pelvis_err_cm"],
                          rec["feet_err_cm"], rec["hands_err_cm"], agree, sum(pl_o)), flush=True)
            else:
                print("TAG_MIR ok %s" % name, flush=True)
        except Exception as e:
            report["failed"].append({"asset": asset, "error": str(e)[:300]})
            print("TAG_MIR fail %s: %s" % (asset, str(e)[:200]), flush=True)
            print(traceback.format_exc()[-600:], flush=True)
        finally:
            reset(target)
    # the group's relation: every pair of men's pelvis distance per frame, original against mirrored (world)
    if VERIFY and len(built) >= 2 and all(b[0] for b in built.values()):
        men = list(built)
        worst = 0.0
        for i in range(len(men)):
            for j in range(i + 1, len(men)):
                oi, mi, Ti, Tmi, ni = built[men[i]]
                oj, mj, Tj, Tmj, nj = built[men[j]]
                n = min(ni, nj)
                for f in range(n):
                    do = (to_world(Ti, oi[0]["pelvis"][f]) - to_world(Tj, oj[0]["pelvis"][f])).length
                    dm = (to_world(Tmi, mi["pelvis"][f]) - to_world(Tmj, mj["pelvis"][f])).length
                    worst = max(worst, abs(do - dm))
        report["groups"].append({"group": g["name"], "men": len(men), "pelvis_distance_err_cm": round(worst * 100, 3)})
        if DUMP:
            os.makedirs(DUMP, exist_ok=True)
            d = {"group": g["name"], "men": []}
            for m in men:
                o, mi, T, Tm, nm = built[m]
                d["men"].append({"asset": m, "orig": {k: [list(to_world(T, p)) for p in o[0][k]] for k in TRACK},
                                 "mir": {k: [list(to_world(Tm, p)) for p in mi[k]] for k in TRACK},
                                 "plane": [list(ref_T0.translation), list(ref_T0.col[2][:3])]})
            json.dump(d, open(os.path.join(DUMP, g["name"] + ".json"), "w"))
        print("TAG_MIR group %s: %d men, pelvis distances off by at most %.3f cm" % (g["name"], len(men), worst * 100), flush=True)
json.dump(report, open(report_file, "w"), indent=1)
print("TAG_MIR_DONE %d men, %d failed, %.0f s" % (len(report["men"]) if VERIFY else sum(len(g["men"]) for g in groups) - len(report["failed"]),
      len(report["failed"]), time.time() - t_start), flush=True)
