"""Which pack assets the game can load and play, and through what (a Python reading of the C++ loaders; read-only).

  py -3.12 -I catalog_load.py [--seeds 7,2007,...]     prints the sets; catalog.py imports load_sets()

Sources, each named in the result as the way the asset is loaded:
  family:<sink>     Render/Athlete.cpp SelectPack's PackFamily draws (celebrations, idles, get-ups, injuries, breakdowns,
                    stances): name tokens over the category's assets (no *_MIR), sorted, shuffled by FRandomStream(seed+k),
                    the first Max*scale(+2, or *3 for a looping family) - a fresh draw every quarter. `drawn` holds the
                    ones the given batch seeds draw (the test games' seeds, from their run.log).
  timed:<sink>      SelectPack's PackTimed families: every capture of the family that has the event field (and its speed,
                    the time after it, an upright man for the stand-up families) - all of them every batch
  tackle_set        Sim/TackleCaps.h captures in Sim/TackleSet.h's load order (committable, clean paths), every man
  block_set         Sim/BlockCaps.h captures with pick 1, both men (the *_MIR men of mirrored entries too)
  handoffs / tosses / pafakes / turnovers   the json tables LoadPackDoubles / LoadPackTurnovers load (with their filters;
                    the dives from Sim/DiveCaps.h)
  keyed:<file>      a whole asset name (or a printf pattern of one) written in the C++ (the quarterback's library, ...)
  mm:<database>     a motion-matching database (Content/TAG/AnimH/MM/*.uasset) that names the asset
The visual review's overrides (pack_fix.json, Tools/Anim/catalog_apply.py) are applied as FAthleteAssets applies them:
"out" leaves an asset out of a timed family, a drawn family ("*", or the injuries' own name) or a json table (the whole
row where either man is out), "in" adds one to a timed family at its own event frame.
Not loaded by the game (the foresight lab's only): pack_pairs.json, pack_gangs.json, the whiffs family; pack_dbl.json.
PackScale 8 (the cooked game's, and every -TagFast run's).
"""
import argparse
import glob
import json
import os
import re
import struct

import numpy as np

HERE = os.path.dirname(os.path.abspath(__file__))
PROJ = os.path.abspath(os.path.join(HERE, "..", ".."))
SRC = os.path.join(PROJ, "Source", "TAGGridiron")
PACK = os.path.join(PROJ, "Content", "TAG", "AnimH", "Pack")
SCALE = 8


# ------------------------------------------------------------------ UE's FRandomStream / name order
class FRandomStream:
    def __init__(self, seed):
        self.seed = seed & 0xFFFFFFFF

    def frac(self):
        self.seed = (self.seed * 196314165 + 907633515) & 0xFFFFFFFF
        f = struct.unpack("<f", struct.pack("<I", 0x3F800000 | (self.seed >> 9)))[0]
        return np.float32(f) - np.float32(1.0)

    def rand_range(self, lo, hi):
        a = hi - lo + 1
        if a <= 0:
            return lo
        return lo + min(int(np.float32(self.frac()) * np.float32(a)), a - 1)


def shuffled(names, seed):
    h = sorted(names, key=lambda s: s.lower())  # FName::LexicalLess: case-insensitive
    r = FRandomStream(seed)
    for i in range(len(h) - 1, 0, -1):
        j = r.rand_range(0, i)
        h[i], h[j] = h[j], h[i]
    return h


def has(n, t):
    return t.lower() in n.lower()  # FString::Contains ignores case


def match(n, any1, any2, none, bar=False):
    if any1 and not any(has(n, t) for t in any1):
        return False
    if any2 and not any(has(n, t) for t in any2):
        return False
    for t in none:
        if bar and t.startswith("|"):
            w = t[1:]
            if n.startswith(w) or ("_" + w) in n:
                return False
        elif has(n, t):
            return False
    return True


# ------------------------------------------------------------------ SelectPack (Render/Athlete.cpp), as of 2026-12-01
MANY = ["2Man", "2man", "3Man", "4Man", "Nman", "NMan", "Group", "Mascot", "Interaction", "Avoid", "Bump", "Man0", "Man1", "Man2", "Man3"]
STANCE_NONE = ["Point", "Audible", "Signal", "Trans", "Dead_Ball", "Walk", "Jog", "BreakHuddle", "Huddle", "Adjust_Gear", "Check_Sideline", "Pump_Up", "Shift", "Motion", "Snap",
               "Cadence", "Ready_Stance", "Get_Set"]
# (sink, category, any, any2, none, max, seed offset, loop)
FAMILIES = [
    ("PackCelebrations", "Celebrations", ["Celeb"], [], MANY + ["Loco", "Walk", "Jog", "Run", "on_Ground", "Toss_Ball", "Fan"], 24, 1, False),
    ("PackPostPlayIdles", "PostPlay", ["Idle", "Fidget", "Stand"], [], ["2Man", "Man_", "Interaction", "Jog", "Walk", "Run", "Avoid", "Turn", "Tackle", "Getup", "Injured", "To_", "Trans",
                                                                     "WaveOver", "Rally", "Big_Play", "Reactions", "Saftey", "Safety", "Small_Moment", "Upset", "HandClap", "HomeRun",
                                                                     "Low_Crouch", "Coach", "Catch", "Frustrated"], 12, 2, True),
    ("PackGetUpsFaceDown", "GetUps", ["Splat", "Knees"], ["InPlace", "LowIntensity", "Low_Intensity"], ["BackSplat", "Backsplat", "Back_Splat", "TwoMan", "2Man", "Man_", "PTM_", "Idle", "HelpUp", "|BC_"], 8, 3, False),
    ("PackGetUpsFaceUp", "GetUps", ["BackSplat", "Backsplat", "Back_Splat", "Sitting", "Sit_"], ["InPlace", "LowIntensity", "Low_Intensity"], ["TwoMan", "2Man", "Man_", "PTM_", "Idle", "|BC_"], 8, 4, False),
    ("PackInjuries", "Injuries", ["FLD_PLYR_Injury"], [], ["2man", "Reaction", "Bench", "Trainer", "Cart"], 6, 5, False),
    ("Breakdowns", "", ["Breakdown"], [], ["Whiff", "Tackle", "2man", "Trans"], 8, 6, True),
]
POS = {"QB": 0, "RB": 1, "FB": 2, "WR": 3, "TE": 4, "OT": 5, "OG": 6, "C": 7, "DE": 8, "DT": 9, "LB": 10, "CB": 11, "S": 12, "K": 13, "P": 14}  # Sim/Types.h tag::Pos
STANCES = [("WR", ["Stance_WR", "WR_Stance", "Fidgets_WR", "WR_Idle"]), ("TE", ["Stance_TE", "TE_Stance", "Fidgets_TE"]),
           ("RB", ["STANCE_P_HB", "Stance_HB", "HB_Stance", "Fidgets_HB", "Fidgets_RB"]), ("LB", ["Idle_PrePlay_LB", "LB_Idle", "Fidgets_DEF_LB", "Fidgets_LB"]),
           ("CB", ["Pre_Play_DB", "DB_Idle", "Fidgets_DB", "Fidgets_DEF_LB_DB"]), ("S", ["Pre_Play_DB", "DB_Idle", "Fidgets_DB", "Fidgets_DEF_LB_DB"]),
           ("QB", ["Idle_QBUC", "QB_Idle", "Idle_QB", "QBIdle"]), ("K", ["Kicker_FG", "Kicker_Idle"]), ("P", ["Punter", "Kicker_Idle"])]
FAMILY_FIX_NAME = {"PackInjuries": "PackInjuries"}  # (the PackFamily draws SelectPack passes a pack_fix name to; the rest "*")
FAMILIES2 = [
    ("PackCelebFumbleBC", "Celebrations", ["FumbleRecovery"], ["PostPlay_BC_"], [], 6, 7, False),
    ("PackCelebFumblePoint", "Celebrations", ["FumbleRecovery"], ["NonBC"], [], 6, 8, False),
    ("PackCelebInt", "Celebrations", ["INT_Celeb"], ["PostPlay_BC_"], [], 8, 9, False),
    ("PackCelebIntMates", "Celebrations", ["INT_Celeb"], ["NonBC"], [], 8, 11, False),
]
THROW_NONE = ["Fake", "Pump", "Drop_", "Handoff", "Pitch", "Scramble", "Sack", "Fumble", "Kneel", "Spike", "Celeb", "Idle", "Walk", "Jog", "2man", "Snap", "Option", "Toss", "Lateral", "UBRig"]
KICK_NONE = ["Fake", "Block", "Holder", "Hold", "Snap", "Return", "Catch", "Onside", "Celeb", "Miss", "Hurr", "Lineup", "LINEUP", "Idle", "Walk", "Jog", "Long_Snap"]
DROP_NONE = ["Pump", "Fake", "PA_", "Boot", "Roll", "Bubble", "Spike", "Pocket", "Throw", "Pass"]
CATCH_NONE = ["2man", "Drop", "Def_", "INT", "Int_", "Swat", "Knock", "Tip", "Bobble", "Miss", "Fumble", "Kick", "Punt", "Pump", "Handoff", "Pitch", "Almost", "Out_of_Bounds", "Celeb", "Jump_Ball", "Juggl"]
CATCH_NODIVE = CATCH_NONE + ["Dive", "Layout", "Slide", "Fall", "Ground", "NonCatch"]
SWAT_NONE = ["2man", "MPCI", "Dive", "Diving", "Fall", "Ground", "Def_"]
KC_NONE = ["Idle", "Fake", "Fair", "Celeb", "Muff", "Drop"]
JUKE_NONE = ["Spin", "Hurdle", "Truck", "StiffArm", "Stiff_Arm", "Hesi", "2man", "Strip", "Fumble", "Celeb", "Catch", "Tackle"]
BLOCK_NONE = ["2man", "Celeb", "Idle", "Stance", "Double", "3Man", "Jammed", "FakeFG", "Option", "Stationary_to"]
THROW_SINKS = {"PackThrowsSet", "PackThrowsQuick", "PackThrowsDeep", "PackThrowsRollR", "PackThrowsRollL"}
UPRIGHT_SINKS = {"PackGetOffs", "PackGetOffsPass", "PackGetOffsRun", "PackGetOffsDL", "PackRushWinsL", "PackRushWinsR", "PackBeatenL", "PackBeatenR", "PackPancakes"}
# (sink, category, any, any2, none, field, lead frames, min after s, min event speed m/s); the max is not applied (every capture)
TIMED = [
    ("PackThrowsSet", "Quarterback", ["Pass_Set", "Throw", "Pass_"], [], THROW_NONE, "release", 7, 0.6, 8.0),
    ("PackThrowsQuick", "Quarterback", ["Quick", "Short", "Bullet_D2", "Slant"], ["Pass", "Throw"], THROW_NONE, "release", 7, 0.6, 8.0),
    ("PackThrowsDeep", "Quarterback", ["Deep", "D8", "Bomb", "Long"], ["Pass", "Throw"], THROW_NONE, "release", 7, 0.6, 8.0),
    ("PackThrowsDeep", "Catching", ["QB_deepPass", "Set_Deep_Pass"], [], THROW_NONE, "release", 7, 0.6, 8.0),
    ("PackThrowsRollR", "Quarterback", ["Rollout", "Roll_", "Run_"], ["Right", "_Rt", "HeadRight", "_R_"], THROW_NONE, "release", 7, 0.6, 8.0),
    ("PackThrowsRollL", "Quarterback", ["Rollout", "Roll_", "Run_"], ["Left", "_Lt", "HeadLeft", "_L_"], THROW_NONE, "release", 7, 0.6, 8.0),
    ("PackKickoffs", "Kicking", ["kick_off", "Kickoff", "KICKOFF", "KO_"], [], KICK_NONE, "contact", 0, 0.8, 10.0),
    ("PackFieldGoals", "Kicking", ["FG", "Field_Goal", "FieldGoal", "PAT"], [], KICK_NONE, "contact", 0, 0.8, 10.0),
    ("PackPunts", "Kicking", ["Punt"], [], KICK_NONE, "contact", 0, 0.8, 10.0),
    ("PackDropsSG", "", ["QB_Drop_SG"], [], DROP_NONE, None, 0, 1.0, 0.0),
    ("PackDropsUC", "", ["QB_Drop_UC"], [], DROP_NONE, None, 0, 1.0, 0.0),
    ("PackCatchStride", "Catching", ["Catch_Run", "InStride", "In_Stride"], [], CATCH_NODIVE, "release", 4, 0.7, 0.0),
    ("PackCatchHigh", "Catching", ["Jump", "AboveHead", "HighPoint", "High_Point"], ["Catch"], CATCH_NODIVE, "release", 4, 0.7, 0.0),
    ("PackCatchLow", "Catching", ["Low", "Shoestring", "Scoop", "Shoe", "_Knees", "_Ankles", "_Waist"], ["Catch"], CATCH_NODIVE, "release", 4, 0.7, 0.0),
    ("PackCatchOverShoulder", "Catching", ["OverShoulder", "Over_Shoulder", "OvrShldr", "OverShldr", "BackShoulder", "Back_Shoulder", "Catch_Run_135", "Catch_Run_180"], [], CATCH_NODIVE, "release", 4, 0.7, 0.0),
    ("PackCatchSideline", "Catching", ["Sideline", "ToeDrag", "Toe_Drag", "TipToe"], ["Catch"], CATCH_NODIVE, "release", 4, 0.7, 0.0),
    ("PackCatchStand", "Catching", ["Catch_Stand", "Stand_", "Strafe", "Chest"], ["Catch"], CATCH_NODIVE, "release", 4, 0.7, 0.0),
    ("PackCatchComeback", "Catching", ["Bkpd", "Comeback", "Curl", "Catch_Backpedal", "Catch_Run_0_", "Catch_Run_45"], ["Catch"], CATCH_NODIVE, "release", 4, 0.7, 0.0),
    ("PackCatchPitch", "Catching", ["Catch_Pitch_"], [], ["BRANCHING", "2man", "Fumble", "Drop"], "release", 4, 0.5, 0.0),
    ("PackCatchMiss", "Catching", ["Catch_NonCatch_"], [], ["2man", "Fumble", "Ground", "Dive"], "release", 4, 0.5, 0.0),
    ("PackQBSlide", "Quarterback", ["QB_Slide"], [], [], "pelvis_min", 14, 1.0, 0.0),
    ("PackSwatRun", "Catching", ["Swat_Run"], [], SWAT_NONE, "release", 4, 0.0, 0.0),
    ("PackShovelSet", "Quarterback", ["Pass_Shovel_Set"], ["RightHand"], [], "release", 7, 0.3, 0.0),
    ("PackShovelMove", "Quarterback", ["Pass_Shovel_Rollout", "Pass_Shovel_Scramble"], ["RightHand"], [], "release", 7, 0.3, 0.0),
    ("PackKickCatchStand", "Kicking", ["KickCatch", "KickReturn_Catch", "from_punt"], ["Stand", "Catch_Var", "D3_catch"], KC_NONE, "release", 6, 0.4, 0.0),
    ("PackKickCatchRun", "Kicking", ["KickCatch_Run", "KickCatch_Chest_Run", "KickCatch_Helmet_Run", "Returner_run"], [], KC_NONE, "release", 6, 0.4, 0.0),
    ("PackSwatStrafe", "Catching", ["Swat_Strafe"], [], SWAT_NONE, "release", 4, 0.0, 0.0),
    ("PackSwatBack", "Catching", ["Swat_Backpedal", "Swat_Stand"], [], SWAT_NONE, "release", 4, 0.0, 0.0),
    ("PackDLBat", "", ["DL_facing_D5_standing_leap", "jump_tip_ball"], [], [], "release", 4, 0.3, 0.0),
    ("PackDLHandsUp", "", ["stand_shuffle_in_place_2HandsUp", "Both_ArmsUp_Jog_D1", "Both_ArmsUp_Sprint"], [], ["Tackle"], "release", 4, 0.0, 0.0),
    ("PackIntCatch", "Catching", ["_INT", "Interception", "INT_"], [], ["2man", "MPCI", "Dive", "Diving", "Fall", "Ground", "Def_", "Swat", "Drop", "2014_"], "release", 4, 0.3, 0.0),
    ("PackCatchDrops", "Catching", ["Drop_Run", "CatchDrop_", "Drop_Stand"], [], ["2man", "2an_", "MPCI", "Dropback", "Def_", "Ground", "Dive"], "release", 4, 0.5, 0.0),
    ("PackCatchSpectacular", "Catching", ["OneHand", "One_Hand", "one_hand", "FingerTip", "Fingertip", "Leap"], ["Catch"],
     ["2man", "Drop", "Def_", "INT", "Int_", "Swat", "Knock", "Bobble", "Miss", "Fumble", "Juggl", "Dive", "Layout", "Slide", "Fall", "Ground", "Celeb", "Kick", "Punt", "NonCatch"], "release", 4, 0.15, 0.0),
    ("PackStumbles", "BrokenTackles", ["Stumble", "Brkn", "Broken"], ["__P01"], ["Strip", "Fumble", "Spin", "Hurdle"], "onset", 3, 0.8, 0.0),
    ("PackBumps", "Celebrations", ["Avoidance_Bump"], [], ["Celeb"], None, 0, 0.8, 0.0),
    ("PackBumps", "PostPlay", ["TwoMan_Neg_Bump", "Avoidance_Bump"], [], ["Celeb"], None, 0, 0.8, 0.0),
    ("PackBumps", "Misc", ["NonBC_Stumble_Hit", "DB_Jam_Loss", "DB_WR_Jam"], [], [], None, 0, 0.8, 0.0),
    ("PackJukesL", "BallCarrier", ["Juke", "Cut", "SkillMoves"], ["Left", "_L_", "Lt_", "_L0", "D7", "D8"], JUKE_NONE, "onset", 5, 0.6, 0.0),
    ("PackJukesR", "BallCarrier", ["Juke", "Cut", "SkillMoves"], ["Right", "_R_", "Rt_", "_R0", "D3", "D2"], JUKE_NONE, "onset", 5, 0.6, 0.0),
    ("PackSpinsL", "BallCarrier", ["Spin"], ["Left", "_L_", "Lt_"], ["2man", "Strip"], "onset", 5, 0.6, 0.0),
    ("PackSpinsR", "BallCarrier", ["Spin"], ["Right", "_R_", "Rt_"], ["2man", "Strip"], "onset", 5, 0.6, 0.0),
    ("PackTrucks", "", ["Truck", "LowerShoulder", "Lower_Shoulder", "Bruiser_Shoulder"], [], ["2man", "Strip", "Catch"], "onset", 5, 0.6, 0.0),
    ("PackHurdles", "", ["Hurdle"], [], ["2man", "Strip"], "onset", 5, 0.6, 0.0),
    ("PackStiffArms", "", ["StiffArm", "Stiff_Arm", "Stiffarm"], [], ["2man", "Strip"], "release", 6, 0.6, 0.0),
    ("PackRushWinsL", "Blocking", ["Win"], ["Left", "_L_"], BLOCK_NONE, None, 0, 0.8, 0.0),
    ("PackRushWinsR", "Blocking", ["Win"], ["Right", "_R_"], BLOCK_NONE, None, 0, 0.8, 0.0),
    ("PackBeatenL", "Blocking", ["Loss"], ["Left", "_L_"], BLOCK_NONE, None, 0, 0.8, 0.0),
    ("PackBeatenR", "Blocking", ["Loss"], ["Right", "_R_"], BLOCK_NONE, None, 0, 0.8, 0.0),
    ("PackPancakes", "Blocking", ["Pancake", "Impact", "Stand_Loss_Big"], [], BLOCK_NONE, "hit", 4, 0.8, 0.0),
    ("PackGetOffs", "", ["InitialMove", "InitMove", "Get_Off", "GetOff", "RunBlock_D1"], ["OL", "DL", "Dline", "Block"], ["KickSlide", "lateral", "2man", "Idle", "Celeb", "Stance"], None, 0, 0.8, 0.0),
    ("PackGetOffsPass", "", ["PassBlock_OL_InitialMove"], [], ["lateral", "2man", "DbleTm"], None, 0, 0.8, 0.0),
    ("PackGetOffsRun", "", ["InitMove_RunBlock", "OL_InitMove_Zone", "RunBlock_D1"], [], ["lateral", "2man", "Pull"], None, 0, 0.8, 0.0),
    ("PackGetOffsDL", "", ["InitMove_DL", "DL_InitialMove"], [], ["lateral", "2man", "OptionRead"], None, 0, 0.8, 0.0),
]
# (the timed families the sim's pickers choose from by what a play needs; the PackFamily draws are the looks)


def load_fix(pack=PACK):
    """pack_fix.json (Tools/Anim/catalog_apply.py): the reviewed overrides every loader applies - {} when there is none."""
    p = os.path.join(pack, "pack_fix.json")
    return json.load(open(p, encoding="utf-8")) if os.path.exists(p) else {}


def fixed_out(fix, asset, family):
    """The asset is not to be picked from this family / table (pack_fix.json "out": a family name, or "*" for every one)."""
    L = fix.get("out", {}).get(asset)
    return bool(L) and ("*" in L or family in L)


def timed_members(index, fix=None):
    """SelectPack's PackTimed families -> {sink: {asset: start s}}: the name filters over the category's assets, the event
    field and its speed, the time after it, an upright man for the stand-up families; then pack_fix.json's "out" (the asset
    left out of the family) and "in" (an asset added to it, started at its own event frame), as FAthleteAssets::PackTimed."""
    fix = fix or {}
    by_cat = {}
    for a, e in index.items():
        if not a.endswith("_MIR"):
            by_cat.setdefault(e["cat"], []).append(a)
    every = [a for a in index if not a.endswith("_MIR")]
    out = {}
    for sink, cat, any1, any2, none, field, lead, after, minv in TIMED:
        S = out.setdefault(sink, {})
        for a in (by_cat.get(cat, []) if cat else every):
            if not match(a, any1, any2, none) or fixed_out(fix, a, sink):
                continue
            e = index.get(a)
            if not e:
                continue
            start = 0.0
            if field:
                if field not in e:
                    continue
                if minv > 0 and e.get(field + "_ms", 0.0) < minv:
                    continue
                start = max(0.0, (e[field] - lead) / 30.0)
            if sink not in THROW_SINKS and e["len"] - start < after:
                continue
            if sink in UPRIGHT_SINKS and e.get("pzmin", 1.0) < 0.45:
                continue
            S[a] = start
    lead_of = {t[0]: t[6] for t in TIMED}
    after_of = {t[0]: t[7] for t in TIMED}
    for a, fams in fix.get("in", {}).items():
        e = index.get(a)
        if not e:
            continue
        for sink, frame in fams.items():
            # (an added man goes through the same upright test and time after his start as the name filter's: PackTimed
            # applies them to every clip)
            start = max(0.0, (frame - lead_of.get(sink, 0)) / 30.0)
            if sink in out and not fixed_out(fix, a, sink) and not (sink in UPRIGHT_SINKS and e.get("pzmin", 1.0) < 0.45) and \
                    (sink in THROW_SINKS or e["len"] - start >= after_of[sink]):
                out[sink][a] = start
    return out


def cpp_table(text, name):
    """A generated header's `name[] = {...};` as nested python lists (identifiers kept as strings)."""
    i = text.index(name + "[] = {")
    j = text.index("\n};", i)
    body = text[text.index("{", i):j + 2]
    body = re.sub(r"(?<=[0-9])\.f\b", ".0", body)
    body = re.sub(r"(?<=[0-9])f\b", "", body)
    body = re.sub(r"(?<=[0-9])\.(?=[,\s}\]])", ".0", body)
    body = re.sub(r"\bk[A-Za-z_]\w*", lambda m: '"%s"' % m.group(0), body)
    body = body.replace("{", "[").replace("}", "]")
    body = re.sub(r",\s*\]", "]", body)
    return json.loads(body)


def tackle_set():
    """Sim/TackleCaps.h captures in Sim/TackleSet.h's load order -> {asset: [key, ...]}."""
    text = open(os.path.join(SRC, "Sim", "TackleCaps.h"), encoding="utf-8").read()
    path = cpp_table(text, "kPath")
    caps = cpp_table(text, "kCaps")
    TACKLE, SACK, WHIFF, BROKEN, STUMBLE, GANG = range(6)

    def has_man(m):
        return bool(m[0]) and m[12] > 0

    def clean(c):
        for m in (c[13], c[14], c[15]):
            if not has_man(m):
                continue
            p0, n = m[11], m[12]
            for i in range(1, n):
                a, b = path[p0 + i - 1], path[p0 + i]
                dt = max(1.0 / 30.0, b[0] - a[0])
                if np.hypot(b[1] - a[1], b[2] - a[2]) / dt > 15.0:
                    return False
        return True

    def committable(c):
        k = c[1]
        tk = k in (TACKLE, SACK, GANG)
        cm, tm = c[13], c[14]
        return k != STUMBLE and has_man(tm) and not (tk and c[8] > 2.0) and not (tk and has_man(cm) and cm[5] >= 0 and cm[5] < 0.1)
    out = {}
    kinds = {}
    for c in caps:
        k = c[1]
        ok = committable(c) and (k not in (GANG, TACKLE, BROKEN) or clean(c)) and k in (TACKLE, SACK, WHIFF, BROKEN, GANG)
        names = ["Tackle", "Sack", "Whiff", "Broken", "Stumble", "Gang"]
        for role, m in zip(("carrier", "tackler", "assist"), (c[13], c[14], c[15])):
            if not m[0]:
                continue
            kinds.setdefault(m[0], []).append({"cap": c[0], "kind": names[k], "sub": c[2], "role": role if k not in (WHIFF,) else "defender", "loaded": bool(ok and has_man(m))})
            if ok and has_man(m):
                out.setdefault(m[0], []).append(c[0])
    return out, kinds


def block_set():
    text = open(os.path.join(SRC, "Sim", "BlockCaps.h"), encoding="utf-8").read()
    caps = cpp_table(text, "kCaps")
    out, info = {}, {}
    for c in caps:
        # {key, kind, pick, side, evT, span, offX, offY, swapped, move, moveT, mirrored, src, gap0, b, d}
        for role, m in (("blocker", c[14]), ("defender", c[15])):
            if not m[0]:
                continue
            info.setdefault(m[0], []).append({"cap": c[0], "kind": c[1][1:], "pick": c[2], "side": c[3], "move": c[9][3:], "swapped": c[8], "role": role, "mirrored": c[11]})
            if c[2] and m[5] > 0:
                out.setdefault(m[0], []).append(c[0])
    return out, info


def json_tables(index, fix=None):
    J = lambda n: json.load(open(os.path.join(PACK, n), encoding="utf-8"))
    out = {}
    roles = {}
    fix = fix or {}

    def add(src, asset, role, row):
        if fixed_out(fix, asset, src):
            return
        out.setdefault(asset, set()).add(src)
        roles.setdefault(asset, []).append({"table": src, "role": role, "row": row})
    # (a row either man of which is out is left out whole, as LoadPackDoubles does)
    row_out = lambda src, r: fixed_out(fix, r["Q"], src) or fixed_out(fix, r["B"], src)
    for r in J("pack_handoffs.json"):
        if not row_out("handoffs", r):
            add("handoffs", r["Q"], "QB", r["Name"]); add("handoffs", r["B"], "back", r["Name"])
    for r in J("pack_tosses.json"):
        if r["Tc"] > r["Tr"] and not row_out("tosses", r):
            add("tosses", r["Q"], "QB", r["Name"]); add("tosses", r["B"], "back", r["Name"])
    for r in J("pack_pafakes.json"):
        if not row_out("pafakes", r):
            add("pafakes", r["Q"], "QB", r["Name"]); add("pafakes", r["B"], "back", r["Name"])
    T = J("pack_turnovers.json")
    for r in T.get("strips", []):
        if r.get("Outcome") in ("loses", "tackled") and r.get("Out", 0) - r.get("Start", 0) <= 1.1 and "RoleBad" not in r and \
                not (fixed_out(fix, r["T"], "turnovers") or fixed_out(fix, r["C"], "turnovers")):
            add("turnovers", r["T"], "stripper", r["Name"]); add("turnovers", r["C"], "carrier", r["Name"])
    for r in T.get("ints", []):
        ix = index.get(r["D"], {})
        if "Drop" in r["Name"] or r.get("T", 0) > 3 or r.get("Gap", 0) > 0.4 or "RoleBad" in r or ix.get("pzmin", 1.0) < 0.45 or \
                fixed_out(fix, r["D"], "turnovers") or fixed_out(fix, r["R"], "turnovers"):
            continue
        add("turnovers", r["D"], "interceptor", r["Name"]); add("turnovers", r["R"], "receiver", r["Name"])
    # (the loose-ball dives: Sim/DiveCaps.h's captures, as LoadPackTurnovers loads them)
    dv = cpp_table(open(os.path.join(SRC, "Sim", "DiveCaps.h"), encoding="utf-8").read(), "kCaps")
    for c in dv:
        if not fixed_out(fix, c[0], "PackDives"):
            add("turnovers", c[0], "diver", c[0])
    # (the diving catches: Sim/CatchDiveCaps.h's captures, as SelectPack loads PackCatchDive - the ones the sim commits a
    # layout with; Tools/Anim/catch_dive_table.py picks them with this family's name filter, CATCH_NONE)
    cd = cpp_table(open(os.path.join(SRC, "Sim", "CatchDiveCaps.h"), encoding="utf-8").read(), "kCaps")
    for c in cd:
        if not fixed_out(fix, c[0], "PackCatchDive"):
            add("catchdives", c[0], "catcher", c[0])
    # (named roles only: the tables the game does not load)
    named = {}
    for r in J("pack_pairs.json"):
        named.setdefault(r["T"], []).append({"table": "pairs", "role": "tackler", "row": r["T"]}); named.setdefault(r["C"], []).append({"table": "pairs", "role": "carrier", "row": r["T"]})
    for r in J("pack_gangs.json"):
        for k, ro in (("C", "carrier"), ("T", "tackler"), ("A", "assist")):
            named.setdefault(r[k], []).append({"table": "gangs", "role": ro, "row": r["C"]})
    for r in J("pack_dbl.json"):
        for k, ro in (("D", "defender"), ("A", "blocker"), ("B", "blocker")):
            if r.get(k):
                named.setdefault(r[k], []).append({"table": "dbl", "role": ro, "row": r["Name"]})
    for r in T.get("strips", []):
        named.setdefault(r["T"], []).append({"table": "strips", "role": "stripper", "row": r["Name"]}); named.setdefault(r["C"], []).append({"table": "strips", "role": "carrier", "row": r["Name"]})
    for r in T.get("ints", []):
        named.setdefault(r["D"], []).append({"table": "ints", "role": "interceptor", "row": r["Name"]}); named.setdefault(r["R"], []).append({"table": "ints", "role": "receiver", "row": r["Name"]})
    for a, L in roles.items():
        named.setdefault(a, []).extend(L)
    for r in J("pack_blocks.json"):
        pass  # (the block pairs' roles come from BlockCaps.h / the naming rule)
    return out, named


def keyed(assets):
    """Whole asset names (or printf patterns of them) in the C++ -> {asset: {file, ...}}."""
    names = set(assets)
    short = {a[len("A_TAG_Pack_"):]: a for a in assets}
    out = {}
    skip = {"TackleCaps.h", "BlockCaps.h", "BlockMirrorFixture.h"}
    for p in glob.glob(os.path.join(SRC, "**", "*.*"), recursive=True):
        if not p.endswith((".cpp", ".h")) or os.path.basename(p) in skip:
            continue
        txt = open(p, encoding="utf-8", errors="replace").read()
        rel = os.path.relpath(p, SRC).replace("\\", "/")
        for lit in re.findall(r'TEXT\("([^"]+)"\)|"([A-Za-z0-9_%]{6,})"', txt):
            s = lit[0] or lit[1]
            if "%" in s:
                core = re.sub(r"%[-0-9.]*[dis]", "", s).replace("A_TAG_Pack_", "")
                # (a pattern of a whole name: a fixed part of its own, not a path or the prefix with a name poured in)
                if len(core) < 10 or "_" not in core or "/" in s or "%s" in s:
                    continue
                rx = re.compile("^(A_TAG_Pack_)?" + re.sub(r"%[-0-9.]*d", r"\\d+", re.sub(r"%[-0-9.]*s", ".*", re.escape(s).replace("\\%", "%"))) + "$")
                for a in names:
                    if rx.match(a):
                        out.setdefault(a, set()).add(rel)
            elif s in names:
                out.setdefault(s, set()).add(rel)
            elif s in short:
                out.setdefault(short[s], set()).add(rel)
    return out


def mm_refs(assets):
    out = {}
    root = os.path.join(PROJ, "Content", "TAG", "AnimH")
    names = set(assets)
    for p in glob.glob(os.path.join(root, "**", "*.uasset"), recursive=True):
        if os.sep + "Pack" + os.sep in p:
            continue
        b = open(p, "rb").read()
        if b"A_TAG_Pack_" not in b:
            continue
        db = os.path.splitext(os.path.basename(p))[0]
        for m in set(re.findall(rb"A_TAG_Pack_[A-Za-z0-9_]+", b)):
            a = m.decode()
            if a in names:
                out.setdefault(a, set()).add(db)
    return out


def run_seeds(runs_glob):
    seeds = set()
    for p in glob.glob(runs_glob):
        try:
            for line in open(p, encoding="utf-8", errors="replace"):
                m = re.search(r"pack batch \d+: \d+ captures queued \(seed (-?\d+), scale (\d+)\)", line)
                if m:
                    seeds.add(int(m.group(1)))
        except OSError:
            pass
    return sorted(seeds)


def load_sets(index, seeds=(), runs_glob=None):
    """-> (via, info): via[asset] = sorted list of how it is loaded; info: per-asset extras (named roles, table entries,
    family pools)."""
    if runs_glob and not seeds:
        seeds = run_seeds(runs_glob)
    by_cat = {}
    for a, e in index.items():
        if a.endswith("_MIR"):
            continue
        by_cat.setdefault(e["cat"], []).append(a)
    every = [a for a in index if not a.endswith("_MIR")]
    pool = lambda cat: by_cat.get(cat, []) if cat else every
    via = {}
    fam_info = {}

    def put(a, v):
        via.setdefault(a, set()).add(v)
    fams = list(FAMILIES)
    for pos, any1 in STANCES:
        fams.append(("PackStances_" + pos, "PrePlay", any1, [], STANCE_NONE, 6, 10 + POS[pos], True))
    fams.append(("PackStances_OL", "PrePlay", ["OL_3pt", "OL_3_pt"], [], STANCE_NONE, 6, 40, True))
    fams.append(("PackStances_DL", "PrePlay", ["DL_4pt", "DL_3pt", "Def_4pt"], [], STANCE_NONE, 6, 41, True))
    fams += FAMILIES2
    drawn = {}
    fix = load_fix()
    for sink, cat, any1, any2, none, mx, off, loop in fams:
        # (pack_fix.json's "out" as FAthleteAssets::PackFamily reads it: "*" for every family, the family's own name only
        # where SelectPack passes one - the injuries)
        hits = [a for a in pool(cat) if match(a, any1, any2, none, bar=True) and not fixed_out(fix, a, FAMILY_FIX_NAME.get(sink, "*"))]
        want = mx * SCALE * 3 if loop else mx * SCALE + 2
        fam_info[sink] = {"pool": len(hits), "draw": min(want, len(hits))}
        for a in hits:
            put(a, "family:" + sink)
        for s in seeds:
            for a in shuffled(hits, s + off)[:want]:
                drawn[a] = drawn.get(a, 0) + 1
    for sink, members in timed_members(index, fix).items():
        for a in members:
            put(a, "timed:" + sink)
    ts, tk_info = tackle_set()
    for a in ts:
        put(a, "tackle_set")
    bs, bk_info = block_set()
    for a in bs:
        put(a, "block_set")
    jt, named = json_tables(index, fix)
    for a, srcs in jt.items():
        for s in srcs:
            put(a, s)
    for a, files in keyed(list(index)).items():
        for f in files:
            put(a, "keyed:" + f)
    for a, dbs in mm_refs(list(index)).items():
        for d in dbs:
            put(a, "mm:" + d)
    info = {"families": fam_info, "seeds": list(seeds), "drawn": drawn, "tackle": tk_info, "block": bk_info, "named": named}
    return {a: sorted(v) for a, v in via.items()}, info


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--runs", default=os.path.join(os.environ.get("LOCALAPPDATA", ""), "TAGAnim", "s6b_*", "run.log"))
    a = ap.parse_args()
    index = json.load(open(os.path.join(PACK, "pack_index.json"), encoding="utf-8"))
    via, info = load_sets(index, runs_glob=a.runs)
    print("seeds:", info["seeds"])
    import collections
    c = collections.Counter()
    for v in via.values():
        for s in v:
            c[s.split(":")[0] if not s.startswith(("timed", "family")) else s] += 1
    for k, n in sorted(c.items()):
        print("  %-36s %d" % (k, n))
    fam = {a for a, v in via.items() if all(s.startswith("family:") for s in v)}
    always = set(via) - fam
    print("loadable %d; every batch (not a family draw) %d; family pool only %d (drawn in the seeds %d)" % (
        len(via), len(always), len(fam), len(fam & set(info["drawn"]))))
    for k, v in info["families"].items():
        print("  family %-22s pool %4d draw %4d" % (k, v["pool"], v["draw"]))


if __name__ == "__main__":
    main()
