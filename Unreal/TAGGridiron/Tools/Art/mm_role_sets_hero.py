# Unreal Editor Python (headless). P5 seams, item 5: role locomotion sets for the pack bodies' motion matching
# (/Game/TAG/AnimH/MM), searched before a man's general set when the game runs with -TagRoleSets (Render/TagRoleSets.h:
# a pick from them under the cost bar -TagRoleSetCost=, 1.0 by default, is taken; past it the lower of theirs and the
# general search's):
#   PSD_TAG_Role_DB         corners and safeties: the backpedals, the backpedal-to-run turns, the pre-snap DB jogs
#   PSD_TAG_Role_PassBlock  the offensive line: the pass-block walks and the pass sets off the line
#   PSD_TAG_Role_Big        the line on both sides: the big men's loops already in the general sets (mm_classes.py BIG)
# Each is a duplicate of PSD_TAG_Run_Loops (its schema, settings and normalization set: the costs compare with the general
# search's), emptied and filled with the role's captures from /Game/TAG/AnimH/Authored and /Pack by name. The DB and pass
# block sets take any hero clip whose name has the role's tokens (most are not in the general sets); the big set only
# what the general sets hold. A pack clip is indexed less its last 0.5 s, as mm_build_dbs_hero.py indexes the loops.
# Not run, the game finds no role set and searches as before (with -TagRoleSets too: "TAG role set ... not built").
#   UnrealEditor-Cmd.exe TAGGridiron.uproject -run=pythonscript -script="<this file>" -unattended -nosplash -nullrhi
#   (TAG_ROLE_DRY=1: the lists only, nothing written)
# Report: Saved/mm_role_sets_hero.json (each set's captures; check the token matches there before the first real run)
# The lead's steps after the merge: run this; the editor indexes the new sets on their first load, a packaged game at
# its next cook (the MM folder is cooked whole as the other sets are: check the new assets are in the cook's list).
import json
import os
import sys

import unreal

sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "Anim"))
from mm_classes import BIG, has  # noqa: E402

EAL = unreal.EditorAssetLibrary
LIB = unreal.TagEditorLib
MM = "/Game/TAG/AnimH/MM/"
SRC = MM + "PSD_TAG_Run_Loops"
DRY = os.environ.get("TAG_ROLE_DRY", "") == "1"
REPORT = os.path.join(unreal.Paths.convert_relative_path_to_full(unreal.Paths.project_saved_dir()), "mm_role_sets_hero.json")
ROLES = {
    "Role_DB": {"tokens": ["_DB_", "Bkpd", "Backpedal"], "any_clip": True},
    "Role_PassBlock": {"tokens": ["PASSBLOCK_WALK", "PassBlock_OL_InitialMove", "KickSlide", "Kick_Slide"], "any_clip": True},
    "Role_Big": {"tokens": BIG, "any_clip": False},
}
SKIP = ["Fatigued", "Celebrat", "Injur", "GetUp", "Tackle", "Catch"]
rep = {"dry": DRY, "sets": {}, "errors": []}

try:
    reg = unreal.AssetRegistryHelpers.get_asset_registry()
    reg.scan_paths_synchronous(["/Game/TAG/AnimH"], True)
    by_name = {str(d.asset_name): str(d.package_name) for d in reg.get_assets(unreal.ARFilter(
        package_paths=["/Game/TAG/AnimH/Authored", "/Game/TAG/AnimH/Pack"], recursive_paths=True,
        class_paths=[unreal.TopLevelAssetPath("/Script/Engine", "AnimSequence")]))}
    in_sets = set()
    for p in EAL.list_assets(MM, recursive=False, include_folder=False):
        n = p.split(".")[0].rsplit("/", 1)[1]
        if n.startswith("PSD_TAG_") and not n.startswith("PSD_TAG_Role_"):
            in_sets.update(str(x) for x in LIB.database_anim_names(unreal.load_asset(p.split(".")[0])))
    if not EAL.does_asset_exist(SRC):
        raise RuntimeError("no " + SRC + ": run mm_build_dbs_hero.py first")
    for role, spec in ROLES.items():
        pool = by_name.keys() if spec["any_clip"] else in_sets
        want = sorted(n for n in pool if has(n, spec["tokens"]) and not has(n, SKIP) and n in by_name)
        rep["sets"][role] = {"anims": want, "n": len(want)}
        if DRY or not want:
            continue
        dst = MM + "PSD_TAG_" + role
        db = unreal.load_asset(dst) if EAL.does_asset_exist(dst) else EAL.duplicate_asset(SRC, dst)
        LIB.database_remove_anims_containing(db, "_")
        added, missing = [], []
        for n in want:
            a = unreal.load_asset(by_name[n])
            if a and LIB.database_add_anim(db, a):
                added.append(n)
                if n.startswith("A_TAG_Pack_"):
                    LIB.database_trim_ends(db, n, 0.5)
            else:
                missing.append(n)
        db.set_editor_property("base_cost_bias", 0.0)
        EAL.save_asset(dst, only_if_is_dirty=False)
        rep["sets"][role].update({"added": len(added), "missing": missing})
except Exception:
    import traceback
    rep["errors"].append(traceback.format_exc()[-1500:])
json.dump(rep, open(REPORT, "w"), indent=1)
unreal.log("TAG_MM_ROLE_SETS " + json.dumps({k: {"n": v["n"], "added": v.get("added")} for k, v in rep["sets"].items()}) + " errors %s" % rep["errors"][:2])
