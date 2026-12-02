"""The mocap catalog's reviewed verdicts applied to the game's tables (corrections batch 1, 2026-12-01).

  py -3.12 -I Tools/Anim/catalog_apply.py [--dry]

Reads, never writes, the catalog (Tools/Anim/catalog/<Category>.json: each reviewed capture's review_result - title,
desc, verdict, use, notes, detector_wrong). What the review proved wrong is turned into overrides here, so they come from
the catalog and are made again by re-running this:

  Content/TAG/AnimH/Pack/pack_fix.json   the override file the loaders read (FAthleteAssets::LoadPackFix; the Python
                                          readings catalog_load.py, tackle_table.py, block_table.py, pack_role_check.py):
      out      asset -> [family, ...]  not picked from these: a PackTimed sink ("PackStiffArms" both sides), "tackle_set",
                                        "block_set", "turnovers"; "*" every one
      in       asset -> {family: frame} added to a PackTimed family, started at that frame (30 Hz) less the family's lead
      class    asset -> name            the name the catch pickers read its gait / ball angle / height from (PassPlan
                                        NameCost, BestCatchFit, the contact's height hint)
      blocks   capture -> {def, kind, pick}   block_table.py: the defender's man, the scene kind, pick 0 (never picked)
      carrier  capture -> "P0n"         the man with the ball where the review settled it (pack_role_check.py keeps it)
      release  asset -> s               the reviewed throws' release (also written into pack_index.json)
      why      key -> the review's reason
  Content/TAG/AnimH/Pack/pack_index.json   release / release_ms of the reviewed throws (and "release_rev": 1, which has
                                          the game's own hand measure look for the release within 0.15 s of it)
  Content/TAG/AnimH/Pack/pack_pairs.json   a pair the review found the other way round: swapped as pack_role_check.py
                                          swaps (relation inverted exactly, "Roles": "swapped")
  Content/TAG/AnimH/Pack/pack_handoffs.json "Fake": the side the quarterback's bootleg goes, where the name is wrong
  Content/TAG/AnimH/Pack/pack_tosses.json  Tr (the pitch) where the review moved it, and Bx / By (the back from the
                                          quarterback at it) measured again there from the catalog's joint cache
Idempotent: a second run changes nothing. Re-run after pack_index.py / pack_pairs.py / pack_handoffs.py /
pack_tosses.py remake their tables, and after new verdicts land in the catalog; then block_table.py and tackle_table.py.

Where the review gives a capture's ball man in its own words ("P02 has the ball"), the carrier families - the stumbles,
stiff arms, trucks and hurdles the game plays on the man with the ball - take only that man: the others leave them, and
he joins them if he was not in (at his index event where that leaves the family's time after it, else at his stiff arm /
the capture's first contact).
"""
import argparse
import json
import math
import os
import re
import sys

import numpy as np

HERE = os.path.dirname(os.path.abspath(__file__))
PROJ = os.path.abspath(os.path.join(HERE, "..", ".."))
PACK = os.path.join(PROJ, "Content", "TAG", "AnimH", "Pack")
CAT = os.path.join(HERE, "catalog")
sys.path.insert(0, HERE)
import catalog_load as L  # noqa: E402

HZ = 30.0
CARRIER_FAMS = ("PackStumbles", "PackStiffArms", "PackTrucks", "PackHurdles")
TIMED = {t[0]: t for t in L.TIMED}
BALL_RX = re.compile(r"\b(P0\d)\b(?:\s*\([^)]*\))?\s+has the ball")
FAM_RX = re.compile(r"\b(?:timed:)?(Pack[A-Za-z]+)\b")

# ---- what the review's words settle but no field carries: each one checked against its record's verdict / notes below
CURATED = {
    # roles: the run blocks whose blocker the review named (BlockCaps already reads P01 as the blocker in these: pinned)
    "blocks_def": {
        "RunBlock_GetEng_Interior_D1_to_D1_OffWin_v1": "P02", "RunBlock_GetEng_Interior_D1_to_D1_OffWin_v2": "P02",
        "RunBlock_GetEng_Force_D2_to_D1_DefWin_v1": "P02", "RunBlock_GetEng_Gap_D1_to_D1_DefWin_RT_v1": "P02",
        "RunBlock_Reach_D8_to_D1_OffWin_PushWide": "P02", "RunBlock_GetEng_Force_D1_to_D8_OffWin": "P02",
        # P01 side-steps past P02 into his backfield: the rusher, a pass-rush win by side-step ("use")
        "Block_JumpSidePass_FBSEP10_1386_1": "P01",
    },
    "blocks_kind": {"Block_JumpSidePass_FBSEP10_1386_1": "PassWin"},
    # the three pairs the sheets could not settle ("the sheet cannot say who is the blocker"): never picked
    "blocks_unsettled": ["RunBlock_GetEng_Force_D1_to_D1_RTShldr_DefWin_v2", "RunBlock_GetEng_Force_D2_to_D2_DefWin_v1", "RunBlock_Reach_D8_to_D1_DefWin_v1"],
    # the reach takedowns: P01 drives P02 to the turf (no ball shown; as a tackle P02 is the man brought down)
    "carrier": {"RunBlock_Reach_Tackle_Base90_OffWin_Reach_Left_v1": "P02", "RunBlock_Reach_Tackle_Base90_OffWin_Reach_Left_Moving_Left_v1": "P02"},
    # named juke / spin whose motion is the other side's
    "refile": {"BC_Juke_Left_Flick_Run_T1_v1": ("PackJukesL", "PackJukesR"), "BC_Spin_Right_Modified_Jog_T4_v1": ("PackSpinsR", "PackSpinsL")},
    # captures in a family their motion contradicts (every man)
    "family_out": {
        "ImpactBlock_Wham_D1_to_D2_DefWin_v01": ["PackPancakes"], "ImpactBlock_Wham_D1_to_D3_DefWin_v01": ["PackPancakes"],
        "2man_Drop_FaceLOS_DefD5_Jump_BrokenUp_v1": ["PackStumbles"],  # a pass broken up: no carrier at all
        "FailBranchBrokenTackle_12_Truck_D1_v01": ["PackTrucks"], "FailBranchBrokenTackle_12_Truck_D7_v01": ["PackTrucks"],  # the carrier is the man put down
        "PassBlock_Reach_Sack_from_90_WhistleBlow_D5_v1": ["tackle_set"], "PassBlock_Reach_Sack_from_90_WhistleBlow_D8_v2": ["tackle_set"],  # QB held up, never down
    },
    "man_out": {"Pass_Run_Med_D1_FBDEC09_0795": ["P01"]},  # a broken stray copy of P01_2
    # catches whose hands meet the ball elsewhere than the name says: the name the pickers read
    "class": {
        "Catch_Dive_90_Chest_v2": "Catch_Dive_90_Helmet_v2",  # hands past the helmet, 1.6-1.8 m: a head-height dive
        "Catch_Jump_Above_Head_90_one_hand_BlitzCatch": "Catch_Jump_Above_Head_135_one_hand_BlitzCatch",  # faces ~150 deg from his run
    },
    # the quarterback's bootleg goes to the offense's left (+1 in pack_handoffs' Fake: BootLT), not the right the name says
    "handoff_fake": {"Normal_UC_HB_Power_RH3_TR_BootRT_v1": 1},
    # a pitch the review times later than the toss table (its hand's fastest frame)
    "toss_release": {"Handoff_Shotgun_Normal_Rt_Toss_Right_QB_Setup_Quick": 0.80},
    # a throw the detector missed, whose index release the review confirms (kept, flagged reviewed)
    "release_keep": ["QB_Pass_1427_6_Rollout_HeadRight_Throw_Long_D7_v01"],
}


def load_catalog():
    caps = {}
    for f in sorted(os.listdir(CAT)):
        if not f.endswith(".json") or f == "played.json":
            continue
        d = json.load(open(os.path.join(CAT, f), encoding="utf-8"))
        if not isinstance(d, dict):
            continue
        for k, r in d.items():
            if isinstance(r, dict) and "men" in r:
                caps[k] = r
    return caps


def asset_of(r, m):
    return r["men"][m]["asset"]


def ball_man(rr):
    m = BALL_RX.search(rr.get("desc", ""))
    return m.group(1) if m else None


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--dry", action="store_true", help="report only, write nothing")
    a = ap.parse_args()
    caps = load_catalog()
    reviewed = {k: r for k, r in caps.items() if r.get("review_result")}
    index = json.load(open(os.path.join(PACK, "pack_index.json"), encoding="utf-8"))
    raw = L.timed_members(index)  # the families as the names alone fill them
    member = {}
    for sink, S in raw.items():
        for asset in S:
            member.setdefault(asset, set()).add(sink)
    fix = {"about": "GENERATED by Tools/Anim/catalog_apply.py from the catalog's reviewed verdicts (Tools/Anim/catalog) - do not edit; re-run the tool.",
           "out": {}, "in": {}, "class": {}, "blocks": {}, "carrier": {}, "release": {}, "why": {}}
    counts = {}

    def note(key, why, tally):
        fix["why"][key] = why
        counts[tally] = counts.get(tally, 0) + 1

    def out(asset, fam, why, tally):
        L_ = fix["out"].setdefault(asset, [])
        if fam not in L_:
            L_.append(fam)
        note(asset + " -" + fam, why, tally)

    def verdict(cap):
        return reviewed.get(cap, {}).get("review_result", {}).get("verdict")

    def need(cap, test, what):
        rr = reviewed.get(cap, {}).get("review_result")
        if not rr or not test(rr):
            sys.exit("catalog_apply: %s - the review record no longer says %s; check CURATED" % (cap, what))
        return rr

    # ---- 1. duplicates: every man out of every family and table (the keeper is named in the notes)
    for cap, r in reviewed.items():
        rr = r["review_result"]
        if rr["verdict"] != "duplicate":
            continue
        for m in r["men"]:
            out(asset_of(r, m), "*", "duplicate: " + rr["notes"][:160], "duplicate men")
        counts["duplicate captures"] = counts.get("duplicate captures", 0) + 1

    # ---- 2. the carrier families on the man with the ball
    first_ev = {}

    def carrier_frame(r, m, fam):
        """The frame the ball man joins a carrier family at: his index event when it leaves the family's time after it,
        else his stiff arm (stiff arms) / the capture's first contact."""
        _, _, _, _, _, field, lead, after, _ = TIMED[fam]
        e = index.get(asset_of(r, m), {})
        ln = e.get("len", r["men"][m]["len"])
        tags = r["men"][m].get("tags", {})
        cands = []
        if fam == "PackStiffArms":
            for t in ("stiff_arm", "arm_extended"):
                if isinstance(tags.get(t), dict) and tags[t].get("t") is not None:
                    cands.append(int(round(tags[t]["t"] * HZ)))
        if e.get(field) is not None:
            cands.append(int(e[field]))
        if r.get("first_contact") is not None:
            cands.append(int(round(r["first_contact"] * HZ)))
        cands.append(0)
        for f in cands:
            if ln - max(0.0, (f - lead) / HZ) >= after:
                return f
        return None

    for cap, r in sorted(reviewed.items()):
        rr = r["review_result"]
        if rr["verdict"] == "duplicate" or len(r["men"]) < 2:
            continue
        bm = ball_man(rr)
        if bm is None or bm not in r["men"]:
            continue
        fams = set()
        for m in r["men"]:
            fams |= member.get(asset_of(r, m), set()) & set(CARRIER_FAMS)
        for fam in sorted(fams):
            if fam in CURATED["family_out"].get(cap, []):
                continue
            moved = False
            for m in r["men"]:
                if m != bm and fam in member.get(asset_of(r, m), set()):
                    out(asset_of(r, m), fam, "%s: %s has the ball, not %s (%s)" % (rr["verdict"], bm, m, rr["desc"][:120]),
                        "carrier families: wrong man out" + (" (roles-swapped)" if rr["verdict"] == "roles-swapped" else " (other verdicts)"))
                    moved = True
            ba = asset_of(r, bm)
            if moved and fam not in member.get(ba, set()):
                f = carrier_frame(r, bm, fam)
                if f is None:
                    counts["carrier families: ball man too short to join"] = counts.get("carrier families: ball man too short to join", 0) + 1
                    fix["why"][ba + " +" + fam] = "not added: no event leaves %.1f s after it" % TIMED[fam][7]
                    continue
                fix["in"].setdefault(ba, {})[fam] = f
                note(ba + " +" + fam, "%s: the ball man, at frame %d" % (rr["verdict"], f), "carrier families: ball man in")

    # ---- 3. families the motion contradicts, refiled juke / spin, stray men
    for cap, fams in CURATED["family_out"].items():
        rr = need(cap, lambda x: True, "a reviewed record")
        for m in caps[cap]["men"]:
            for fam in fams:
                if fam == "tackle_set" or fam in member.get(asset_of(caps[cap], m), set()):
                    out(asset_of(caps[cap], m), fam, "%s: %s" % (rr["verdict"], rr["notes"][:160]), "out of a family its motion contradicts")
    for cap, (frm, to) in CURATED["refile"].items():
        rr = need(cap, lambda x: x["verdict"] == "mislabelled", "mislabelled")
        r = caps[cap]
        a0 = asset_of(r, "P01")
        if frm in member.get(a0, set()):
            out(a0, frm, "mislabelled: " + rr["notes"][:160], "refiled juke / spin")
            e = index[a0]
            fix["in"].setdefault(a0, {})[to] = int(e[TIMED[to][5]])
            note(a0 + " +" + to, "mislabelled: " + rr["title"], "refiled juke / spin (in)")
    for cap, men in CURATED["man_out"].items():
        rr = need(cap, lambda x: "stray" in x["notes"], "a stray man")
        for m in men:
            out(asset_of(caps[cap], m), "*", rr["notes"][:160], "stray man")

    # ---- 4. catches re-classed
    for cap, as_name in CURATED["class"].items():
        rr = need(cap, lambda x: x["verdict"] == "mislabelled", "mislabelled")
        fix["class"][asset_of(caps[cap], "P01")] = "A_TAG_Pack_" + as_name + "__P01"
        note(asset_of(caps[cap], "P01") + " class", rr["notes"][:200], "catch re-classed")

    # ---- 5. blocks
    for cap, dm in CURATED["blocks_def"].items():
        rr = need(cap, lambda x: x["verdict"] == "roles-swapped", "roles-swapped")
        fix["blocks"].setdefault(cap, {})["def"] = dm
        note("block " + cap, "roles-swapped: " + rr["notes"][:160], "blocks: roles pinned")
    for cap, kind in CURATED["blocks_kind"].items():
        fix["blocks"].setdefault(cap, {})["kind"] = kind
        note("block kind " + cap, reviewed[cap]["review_result"]["use"][:160], "blocks: kind")
    for cap in CURATED["blocks_unsettled"]:
        rr = need(cap, lambda x: "cannot say who is the blocker" in x["notes"], "unsettled")
        fix["blocks"].setdefault(cap, {})["pick"] = 0
        note("block pick " + cap, "unsettled roles: " + rr["notes"][:120], "blocks: unsettled, never picked")
    # (a duplicate block pair: its men are out of every table above - block_table.py reads that as never picked)

    # ---- 6. who has the ball (pair tables)
    for cap, bm in CURATED["carrier"].items():
        need(cap, lambda x: x["verdict"] == "roles-swapped", "roles-swapped")
        fix["carrier"][cap] = bm
    for cap, r in reviewed.items():
        rr = r["review_result"]
        bm = ball_man(rr)
        if bm and len(r["men"]) >= 2 and cap not in fix["carrier"]:
            fix["carrier"][cap] = bm

    # ---- 7. throw release times
    rel_fixed = []
    for cap, r in sorted(reviewed.items()):
        if r["category"] != "Quarterback":
            continue
        rr = r["review_result"]
        for m, man in r["men"].items():
            fl, tg = man.get("flags", {}), man.get("tags", {})
            asset = man["asset"]
            if asset in fix["out"] and "*" in fix["out"][asset]:
                continue
            wrong = ("release_off" in fl or "release_at_end" in fl) and "throw" in tg and re.search(r"index \(?\d+\.\d+ s\)? (is wrong|is when the snap|is at the clip end)", rr["notes"])
            if not wrong and cap not in CURATED["release_keep"]:
                continue
            e = index.get(asset)
            if e is None:
                continue
            # (the catalog's own reading of the index - the release it was measured against - so a second run reads the same)
            old = man.get("index", {}).get("release", -1.0)
            if wrong:
                f = int(round(tg["throw"]["t"] * HZ))
                rel_fixed.append((cap, m, old * HZ, f))
                fix["release"][asset] = round(f / HZ, 3)
                note("release " + asset, "index %.2f s -> measured %.2f s (%s)" % (old, f / HZ, rr["notes"][:100]), "throw releases corrected")
            else:
                fix["release"][asset] = round(e["release"] / HZ, 3)
                note("release " + asset, "kept %.2f s: %s" % (old, rr["notes"][:100]), "throw releases confirmed")

    # ---- write
    print("catalog_apply: %d reviewed captures" % len(reviewed))
    for k, v in sorted(counts.items()):
        print("  %-52s %d" % (k, v))
    print("  pack_fix.json: out %d assets, in %d, class %d, blocks %d, carrier %d, release %d" % (
        len(fix["out"]), len(fix["in"]), len(fix["class"]), len(fix["blocks"]), len(fix["carrier"]), len(fix["release"])))
    for cap, m, old, new in rel_fixed:
        print("    release %-62s %s %5.2f -> %.2f s" % (cap[:62], m, (old or -1) / HZ, new / HZ))
    if a.dry:
        return
    write_tables(fix, index)


def write_tables(fix, index):
    changed = []
    # pack_fix.json
    p = os.path.join(PACK, "pack_fix.json")
    txt = json.dumps(fix, indent=1, sort_keys=True)
    if not os.path.exists(p) or open(p, encoding="utf-8").read() != txt:
        open(p, "w", encoding="utf-8", newline="\n").write(txt)
        changed.append("pack_fix.json")
    # pack_index.json: the reviewed releases
    n = 0
    for asset, s in fix["release"].items():
        e = index.get(asset)
        if e is None:
            continue
        f = int(round(s * HZ))
        cap = re.sub(r"^A_TAG_Pack_|__P0\d.*$", "", asset)
        man = re.search(r"__(P0\d\w*)$", asset).group(1)
        r = load_catalog_cached()[cap]["men"][man]
        ms = r.get("tags", {}).get("throw", {}).get("ball_speed")
        want = {"release": f, "release_rev": 1}
        if ms is not None and e.get("release") != f:
            want["release_ms"] = round(float(ms), 2)
        if any(e.get(k) != v for k, v in want.items()):
            e.update(want)
            n += 1
    if n:
        json.dump(index, open(os.path.join(PACK, "pack_index.json"), "w"), separators=(",", ":"))
        changed.append("pack_index.json (%d releases)" % n)
    # pack_pairs.json: a pair the review found the other way round
    import pack_role_check as R
    pairs = json.load(open(os.path.join(PACK, "pack_pairs.json")))
    n = 0
    for i, row in enumerate(pairs):
        cap = re.sub(r"^A_TAG_Pack_|__P0\d.*$", "", row["C"])
        want = fix["carrier"].get(cap)
        if want and not row["C"].endswith("__" + want) and row["T"].endswith("__" + want):
            pairs[i] = R.swap_pair(row)
            n += 1
    if n:
        json.dump(pairs, open(os.path.join(PACK, "pack_pairs.json"), "w"), indent=0)
        changed.append("pack_pairs.json (%d swapped)" % n)
    # pack_handoffs.json: the bootleg's side
    rows = json.load(open(os.path.join(PACK, "pack_handoffs.json")))
    n = 0
    for row in rows:
        f = CURATED["handoff_fake"].get(row["Name"])
        if f is not None and row.get("Fake") != f:
            row["Fake"] = f
            n += 1
    if n:
        json.dump(rows, open(os.path.join(PACK, "pack_handoffs.json"), "w"), indent=0)
        changed.append("pack_handoffs.json (%d)" % n)
    # pack_tosses.json: the pitch's moment, and the back from the quarterback there (the catalog's joint cache, the
    # roots in the shared capture world - the same reading reproduces the table's own Bx / By within 3 cm)
    rows = json.load(open(os.path.join(PACK, "pack_tosses.json")))
    n = 0
    cache = os.path.join(os.environ.get("LOCALAPPDATA", ""), "TAGCatalog", "cache")
    for row in rows:
        tr = CURATED["toss_release"].get(row["Name"])
        if tr is None or abs(row["Tr"] - tr) < 1e-6:
            continue
        Q, B = np.load(os.path.join(cache, row["Q"] + ".npz")), np.load(os.path.join(cache, row["B"] + ".npz"))
        k = int(round(tr * HZ))
        q, b = Q["P"][k, 0, :2].astype(float), B["P"][k, 0, :2].astype(float)
        fw = Q["F"][k].astype(float)
        fw /= np.linalg.norm(fw)
        lf = np.array([-fw[1], fw[0]])
        d = b - q
        row.update({"Tr": tr, "Bx": round(float(d @ lf), 2), "By": round(float(-(d @ fw)), 2), "TrSrc": "review"})
        n += 1
    if n:
        json.dump(rows, open(os.path.join(PACK, "pack_tosses.json"), "w"), indent=0)
        changed.append("pack_tosses.json (%d)" % n)
    print("written:", ", ".join(changed) if changed else "nothing (already applied)")


_CAT = None


def load_catalog_cached():
    global _CAT
    if _CAT is None:
        _CAT = load_catalog()
    return _CAT


if __name__ == "__main__":
    main()
