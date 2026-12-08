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
      release  asset -> s               the reviewed throws' release (also written into pack_index.json); pumps' peaks
      window   asset -> [t0, t1]        the usable stretch: a one-shot of it starts no earlier than t0 and ends at t1
                                        (AAthlete::PlayOneShotFrom; the pinned tackle / block scenes do not read it)
      tackle_sub capture -> sub         tackle_table.py: a broken tackle's move where the name does not say it (2 stiff arm)
      why      key -> the review's reason
  "out" also names "handoffs" / "tosses" / "pafakes" (the whole row), "PackInjuries" (SelectPack's injury draw) and
  "PackWhiffs" in "in" (tackle_table.py's whiff list: the defender who misses, at his nearest to the carrier).
      blocks_add capture -> {A, B}      block_table.py: a block capture filed under another category (batch 3: the reach
                                        "tackles" with no ball, a lineman putting a lineman down)
  "in" / "out" also name "PackDives" (dive_table.py: the loose-ball dives, Sim/DiveCaps.h).
  Batch 4 (CURATED4) puts catches and drops whose index mark missed their catch into their name's families at the catch
  (the plays' gaps, Tools/Anim/catch_gap.py).
  Batch 5 (CURATED5, Tools/Anim/catch_mirror.txt) does the same for more running catches of a ball from behind or the
  side, and adds the mirrored copies (<asset>_MIR, Tools/Anim/build_pack_mirrors.py) of the captures catch_mirror.txt
  names to their originals' catch families at the originals' frames - a capture caught over one shoulder serves the
  other - with their pack_index.json records (the original's, "mirror": 1, "mirror_of").
  Batch 3 (CURATED3) re-measures pack_gangs / pack_pairs rows round the review's ball man and pack_turnovers strips with
  the review's carrier (the catalog's joint cache), and adds the dive tackles no table held as pairs.
  Batch 2 (CURATED2) also re-measures pack_handoffs / pack_pafakes rows whose quarterback is the other man and pack_pairs
  rows whose tackler is the third man, from the catalog's joint cache (%LOCALAPPDATA%/TAGCatalog/cache), and files dive
  tackles as Dive.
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

# ---- batch 2 (2026-12-02): the medium review's mislabelled captures, the usable windows, the gap fillers. Each entry is
# checked against its record's words below (need2), so a re-review that changes them stops the tool.
CURATED2 = {
    # family -> captures it plays wrong (every man of the capture): jukes / spins that send him nowhere or sideways, a
    # stiff arm that is a tackle, a pull filed as a truck, a catch that falls to the turf, a drop that may not drop, an
    # "INT" nobody catches, a fair-catch wave and three misses filed as catches, the static stiff-arm poses
    "family_out": {
        "PackJukesL": ["BC_Cut_Test_D1_to_D7", "BC_JUKE_LEFT_STANDING", "BC_Juke_Left_Flick_Jog_T4_v1", "BC_Juke_Left_Flick_Run_T4_v1",
                       "BC_Juke_Left_Modified_Jog_T4_v1", "BC_Juke_Left_Modified_Stand_T3_v1", "BC_Juke_Left_Modified_Stand_T4_v1",
                       "BC_Quick_Juke_L_Bruiser_v1"],
        "PackJukesR": ["BC_JUKE_RIGHT_STANDING", "BC_Juke_Right_Flick_Run_T4_v1", "BC_Juke_Right_Modified_Jog_T2_v1", "BC_Juke_Right_Modified_Stand_T1_v1",
                       "BC_Juke_Right_Modified_Stand_T2_v1", "BC_Juke_Right_Modified_Stand_T3_v1", "BC_Juke_Right_Modified_Stand_T4_v1",
                       "BC_Juke_Right_Sprinting"],
        "PackStiffArms": ["MadnJun04_92_1_StiffArm"],
        "PackTrucks": ["InitMove_RunBlock_Pull_Truck_Backside_FBAUG12_2632"],
        "catches": ["Catch_Run_135_Chest_FingerTip"],  # (every catch family: he lunges and goes to the turf)
        "PackCatchDrops": ["Drop_Run_AboveHead_v3"],
        "turnovers": ["2man_INT_FaceLOS_DefD5_Jump_LearnWhenToJump_v1"],
        "PackCatchStand": ["RFSTNBK4_Run_WR_Fair_Catch_Stand_Looping__Floco_"],
    },
    # misses filed as catches: out of the catch families, into the misses at their reach
    "to_miss": ["EffortCatch_AboveHead_Overthrow", "EffortCatch_AboveHead_Stand_ReachLF", "EffortCatch_Jump_Stand_LeapLF"],
    # a jump swat at the line filed with the backpedal swats: the line's bat (PackDLBat) too
    "to_bat": ["Swat_Stand_0_Jump_High_v01"],
    # catches whose hands meet the ball at another height than the name says (the pickers read the class)
    "class": {
        "Catch_Run_135_Chest_InFront_Exit45_v1": "Catch_Run_135_Helmet_InFront_Exit45_v1",  # hands ~1.35-1.45 m, chin of his lean
        "Catch_Run_Chest_135_TurnUp_FaceUp_BehindOneHand": "Catch_Run_Waist_135_TurnUp_FaceUp_BehindOneHand",  # the Waist take's catch
    },
    # the handoff / play-action rows whose quarterback is the other man (the review's words): re-measured with him as Q
    "handoff_qb": {"BehindRight_SG_HB_Draw_RH0or2_TR_Dropback_v2": "P02", "EvenRight_SG_HB_Draw_RH0or2_TR_Dropback_v2": "P02",
                   "Pistol_HB_Counter_RH3or5_TR_Dropback_v1": "P02"},
    "pafake_qb": {"I_Form_HB_Dive_Rt_PA_Setup_Quick": "P01"},
    # the quarterback's boot where the name has it the wrong way (+1 left, -1 right, 0 none: he only drops)
    "handoff_fake": {"Shotgun_Normal_Rt_Outside_Zone_Rt_Eagles_Boot_Lt": -1, "Normal_UC_HB_Inside_Zone_RH2or4_TR_BootLT_v1": -1,
                     "Normal_UC_HB_Inside_Zone_RH2or4_TR_BootLT_v2": 0, "Normal_UC_HB_Inside_Zone_RH3or5_TL_BootRT_v1": 0,
                     "Normal_UC_HB_Inside_Zone_RH3or5_TL_BootRT_v2": 1},
    # the three reach tackles whose tackler is P03 (P02 the blocker on him): the pair re-measured with P03
    "pair_tackler": {"RunBlock_Reach_Tackle_Left_from_HeadsUp_v3": "P03", "RunBlock_Reach_Tackle_Left_from_HeadsUp_v4": "P03",
                     "RunBlock_Reach_Tackle_Right_from_HeadsUp_v7": "P03"},
    # dive tackles the pair table files by bearing: the sim's dive commit (Tackle sub 5) picks from these
    "pair_dive": ["Tackle_O_Win_12_D7_HeadRight_V3", "Tackle_UnderPursuit_D7_contact_D6_v03", "Tackle_OverPursuit_D4_contact_D3_v04",
                  "Tackle_Neu_12_D8_HeadRight_V2", "Tackle_Dive_Low_from_D4"],
    # the two reach takedowns batch 1 swapped: no ball in either - a lineman driving a lineman down - so no tackle
    "no_tackle": ["RunBlock_Reach_Tackle_Base90_OffWin_Reach_Left_v1", "RunBlock_Reach_Tackle_Base90_OffWin_Reach_Left_Moving_Left_v1"],
    # a broken tackle with no review record: the ball man (the name filter put his tackler in the stumbles)
    "ball_man": {"BrknTackle_Quick_D1_FBOCT_0103_3": "P02"},
    # pump fakes (the pump's peak, the bearing QBPump reads) and three throws whose index release the review moved
    "release_set": {
        "QB_PumpFake_Set_Quick_D1_v1": 0.40, "QB_PumpFake_Scramble_Quick_D2": 0.50, "QB_PumpFake_Scramble_Quick_D3": 0.50,
        "QB_PumpFake_Scramble_Quick_D4": 0.67, "QB_PumpFake_Scramble_Quick_D5": 0.60, "QB_PumpFake_Scramble_Quick_D7": 0.27,
        "QB_PumpFake_Scramble_Quick_D8": 0.30, "MADNMAY04_0300_1_PumpFake_RollOut_Forward_1hand_D1": 0.50,
        "Pass_Set_Tebow_Bullet_D2": 0.47, "MADNMAY04_0125_1_QB_rollout_shortPass_L_D3_standard": 0.83,
        # the shovels, settled on the joints (the throwing hand's push forward of the hips ends at the flip; see the report)
        "Pass_Shovel_Set_D2_RightHand": 0.27, "Pass_Shovel_Set_Right_D3_RightHand": 0.40, "Pass_Shovel_Rollout_Left_D2_RightHand": 0.53,
        "Pass_Shovel_Scramble_Left_D3_RightHand": 0.47, "Pass_Shovel_Scramble_Right_D2_RightHand": 0.17, "Pass_Shovel_Scramble_Right_D8_RightHand": 0.60,
    },
    # the pistol toss's pitch (the review: ~0.9 s; the index 0.63 s is the snap's arrival)
    "toss_release": {"Handoff_Pistol_Toss_Right_QB_Setup_Quick": 0.90},
    # field injuries the slow face-down get-up follows (AAthlete's injury beat comes on a face-down landing): only the ones
    # that lie on the front to the end
    "injury_keep": ["15_FLD_PLYR_Injury_Front_Back_V2", "15_FLD_PLYR_Injury_Front_Foot_V1", "15_FLD_PLYR_Injury_Front_Foot_V2",
                    "15_FLD_PLYR_Injury_Front_Hand_V1", "15_FLD_PLYR_Injury_Front_Hand_V2", "15_FLD_PLYR_Injury_Front_Knee_V1",
                    "15_FLD_PLYR_Injury_Front_Knee_V2", "15_FLD_PLYR_Injury_Front_Knee_V3", "15_FLD_PLYR_Injury_Front_Leg_V1",
                    "15_FLD_PLYR_Injury_Front_Leg_V2"],
    # whiffs (the sim's never-touched miss, TackleCaps Whiff: the defender's capture alone): the man who misses, free of a
    # block and landing on nothing; his moment is his pelvis's nearest to the carrier's (the catalog's joints)
    "whiff": {"2man_RAC_EZ_Broken_Out_Under_PlayersMakePlays_v1": ("P02", "P01"), "Brkn_Gang_Tackle_D2_Add_D3_v1": ("P01", "P02"),
              "Brkn_Gang_Tackle_D4_Add_D3_v1": ("P01", "P02"), "Brkn_Gang_Tackle_D4_Add_D6_v1": ("P01", "P02"),
              "Brkn_Tackle_OverPursuit_D1_contact_D8_v01": ("P01", "P02"), "Brkn_Tackle_OverPursuit_D8_contact_D1_v01": ("P01", "P02"),
              "Brkn_Tackle_UnderPursuit_D5_contact_D4_v01": ("P01", "P02"), "Brkn_Tkle_Gang_D3_add_D7_SEP10_1292_1": ("P03", "P01"),
              "Broken_GangTackle_Concurrent_D2_and_D7_v1": ("P03", "P01"), "MADNMAR05_0521_1_QB_broken_sack_QB_stationary_quick_broken_from_D8_behind": ("P01", "P02"),
              "Sack_Broken_16_Moving_Backstep_D1_Agile_v1": ("P02", "P01"), "Tackle_BrknTkle_Breakdown_D3_Sep09_0199_1": ("P02", "P01"),
              "Tackle_BrknTkle_Breakdown_D4_Sep09_0201_1": ("P02", "P01")},
    # carrier one-shots whose capture puts the carrier down after the move (the window ends before he goes): s
    "window": {
        "Tackle_Truck_D1_HeadLeft_v02": {"P01": (0.0, 0.9)}, "Tackle_Truck_D1_HeadLeft_v03": {"P01": (0.0, 1.2)},
        "Tackle_Truck_D1_HeadLeft_v04": {"P01": (0.0, 0.9)}, "Tackle_Truck_D1_HeadLeft_v05": {"P01": (0.0, 0.7)},
        "Tackle_Truck_D2_v04": {"P01": (0.0, 0.9)}, "Tackle_Truck_D8_v01": {"P01": (0.0, 0.75)}, "Tackle_Truck_D8_v02": {"P01": (0.0, 1.0)},
        "Tackle_Truck_D8_v04": {"P01": (0.0, 1.5)},
        # (the batch-1 list: a track that ends early, a frozen or walking tail, an end snap)
        "BC_JUKE_AGILE_RIGHT": {"P01": (0.0, 1.37)}, "R5HOPPC1_hurdle_dive_and_roll_1": {"P01": (0.0, 1.7)},
        "Brkn_Gang_Tackle_D2_Add_D7_v2": {"P02": (0.0, 2.3)}, "Brkn_Gang_Tackle_D3_Add_D6_v1": {"P02": (0.0, 2.6)},
        "Brkn_Gang_Tackle_D7_Add_D8_v1": {"P02": (0.0, 2.0)}, "Brkn_Spin_Right_Tackle_D3_v1": {"P01": (0.0, 1.2)},
        "Brkn_Tackle_BlindSide_on_Ground_D5_v01": {"P02": (0.0, 1.5)}, "Brkn_Tackle_Neu_12_D7_HeadRight_V2": {"P01": (0.0, 1.3)},
        "Broken_GangTackle_Concurrent_D1_and_D7_v1": {"P01": (0.0, 1.5)}, "PassBlock_Reach_Brkn_Sack_from_90_D8_v2": {"P01": (0.0, 2.2), "P02": (0.0, 2.2), "P03": (0.0, 2.2)},
        "Sack_Broken_16_Moving_Backpedal_D8_Agile_v1": {"P01": (0.0, 2.2)}, "Catch_NonCatch_Run_0_HighJump_FBOCT_0236_3_9": {"P01": (0.0, 2.5)},
        "Catch_NonCatch_Run_180_OverThrow_MadnNov_0515_2": {"P01": (0.0, 1.8)}, "Catch_Run_Helmet_90_InStride_INT_v1": {"P01": (0.3, 1.6)},
        "Swat_Run_180_Helmet_Over_Shoulder_v01": {"P01": (0.0, 1.36)}, "Tackle_Hurdle_D8_v01": {"P02": (0.0, 2.2)},
        "W5SBD3Y3_defFromD3_stripBall_withRHand": {"P01": (0.0, 1.33)}, "Tackle_StripBall_D6_v2": {"P02": (0.0, 1.9)},
        "BC_Dive_Tap_Stand_T4_v1": {"P01": (0.0, 2.4)},
    },
}
# ---- batch 3 (2026-12-02): the low review's fixes and gap fillers. Each entry is checked against its record's words
# (need2), as batch 2's.
CURATED3 = {
    # gangs whose ball man the review names (the tables took P01): the group re-measured round him from the catalog's
    # joints - the first tackler is the man who reaches him first, the other the assist (pack_gangs.py's rule)
    "gang_carrier": {"Gang_Tackle_D1_Add_D2_HeadLeft_v1": "P02", "Gang_Tackle_D1_Add_D2_HeadLeft_v2": "P02",
                     "Gang_Tackle_D1_Add_D2_HeadLeft_v3": "P02", "Gang_Tackle_D1_Add_D2_HeadRight_v2": "P02",
                     "Gang_Tackle_D1_Add_D8_HeadLeft_v01": "P02", "Gang_Tackle_D1_Add_D8_HeadLeft_v2": "P02",
                     "Gang_Tackle_D1_Add_D8_HeadRight_v1": "P02", "Gang_Tackle_D2_Add_D1_v01": "P02", "Gang_Tackle_D2_Add_D1_v2": "P02",
                     "Gang_Tackle_D2_Add_D3_v1": "P02"},
    # reach tackles out of a run block: (carrier, tackler) as the review names them (None: the man who reaches him first);
    # the pair re-measured with them
    "pair_roles": {"RunBlock_Reach_Tackle_Left_from_HeadsUp_Moving_Left_v1": ("P03", "P01"),
                   "RunBlock_Reach_Tackle_Left_from_HeadsUp_Moving_Left_v3": ("P03", "P01"),
                   "RunBlock_Reach_Tackle_Left_from_HeadsUp_Moving_Right_v1": ("P03", "P02"),
                   "RunBlock_Reach_Tackle_Left_from_HeadsUp_v5": ("P01", "P03"),
                   "RunBlock_Reach_Tackle_Left_from_HeadsUp_v7": ("P03", "P01"),
                   "RunBlock_Reach_Tackle_Right_from_HeadsUp_Moving_Left_v2": ("P03", "P01"),
                   "RunBlock_Reach_Tackle_Right_from_HeadsUp_Moving_Left_v3": ("P03", None),
                   "RunBlock_Reach_Tackle_Right_from_HeadsUp_Moving_Left_v4": ("P03", "P01"),
                   "RunBlock_Reach_Tackle_Right_from_HeadsUp_Moving_Right_v1": ("P03", None),
                   "RunBlock_Reach_Tackle_Right_from_HeadsUp_Moving_Right_v3": ("P03", None),
                   "RunBlock_Reach_Tackle_Right_from_HeadsUp_v3": ("P03", "P02")},
    # the reach "tackles" with no ball (the carry test: both men 0.50-0.83 m, a carrier ~0.3-0.4; the high and low reviews
    # both see a lineman putting a lineman down): out of the tackle table, into the block table as run-block scenes - the
    # defender (the man put down) named; block_table.py reads the kind (a pancake when only he goes down, else both down)
    "pancakes": {"RunBlock_Reach_Tackle_Base90_OffWin_Reach_Left_v1": "P02", "RunBlock_Reach_Tackle_Base90_OffWin_Reach_Left_Moving_Left_v1": "P02",
                 "RunBlock_Reach_Tackle_Base90_OffWin_Reach_Right_v1": "P02", "RunBlock_Reach_Tackle_Base90_OffWin_Reach_Right_Moving_Left_v1": "P02",
                 "RunBlock_Reach_Tackle_Base_Reach_Left_v1": "P01", "RunBlock_Reach_Tackle_Base_Reach_Left_Moving_Left_v1": "P01",
                 "RunBlock_Reach_Tackle_Base_Reach_Right_Moving_Left_v1": "P01"},
    # strips whose ball man the review names (the table has the other man): re-measured with him as the carrier
    "strip_carrier": {"Tackle_StripBall_D1_BC_Tackled_FBOCT_0025_2": "P02", "Tackle_StripBall_D1_Def_Misses_Tkle_FBOCT_0029_1": "P02",
                      "Tackle_StripBall_D3_Def_Misses_Tkle_FBOCT_0030_2": "P02", "Tackle_StripBall_D5_BC_Tackled_FBOCT_0027_2": "P02",
                      "Tackle_StripBall_D7_v1": "P02", "Tackle_StripBall_D8_Loses_Ball_v01": "P02", "Tackle_StripBall_D8_Loses_Ball_v02": "P02",
                      "Broken_Tackle_StripBall_12_3097_Def_D4": "P01"},
    # interceptions the receiver wins (the table's defender loses the ball): out
    "int_out": ["2man_INT_Def_Out_Under_Fight4Ball", "2man_INT_FaceLOS_DefD5_Jump_ThanksForTheFreebie_v1"],
    # gap fillers. Whiffs (TackleCaps Whiff: the sim's never-touched miss): the man who misses and the carrier, his moment
    # his nearest to him (batch 2's rule) ...
    "whiff": [("FBJUN06_0385_1", "P02", "P01"), ("FOOTBALLNOV05_1061_1", "P02", "P01"), ("FOOTBALLNOV05_1121_2", "P01", "P02"),
              ("Tackle_StripBall_D1_Def_Misses_Tkle_FBOCT_0029_1", "P01", "P02"), ("Tackle_StripBall_D3_Def_Misses_Tkle_FBOCT_0030_2", "P01", "P02"),
              ("BrknTackle_Branch_D3_Juke_L_FBOCT_0052_1", "P01", "P02"), ("BrknTackle_Branch_D7_Juke_R_FBOCT_0055_1", "P01", "P02"),
              ("Gang_Tackle_D1_Add_D3_HeadRight_v01", "P01", "P02"), ("Gang_Tackle_D1_Add_D3_HeadRight_v01", "P03", "P02")],
    # ... and one-man misses with no carrier in them: the moment the review gives for the grab / the fake (s)
    "whiff_solo": {"Def_Fakeout_OverPursue_135_v04": 1.3, "Def_Fakeout_OverPursue_135_v05": 0.9, "Def_Fakeout_OverPursue_135_v16": 0.9,
                   "Def_Fakeout_OverPursue_135_v17": 1.1, "Def_Fakeout_OverPursue_90_v05": 0.85, "Def_Fakeout_OverPursue_90_v09": 1.1,
                   "Def_Fakeout_OverPursue_HeadsUp_v15": 0.8, "Def_Fakeout_D2_Recover_D7_v2": 0.6, "NonBC_StripBall_Whiff": 0.5},
    # dive tackles (the sim's Tackle sub 5): two-man captures no table holds, as pairs (carrier, tackler)
    "pair_dive_add": {"Cutstick_D1_FBOCT08_0040_3": ("P01", "P02"), "FOOTBALLAUG05_0441_1": ("P01", "P02"),
                      "Spin_Left_Tackle_D4_v1": ("P01", "P02"), "Spin_Left_Tackle_D4_v2": ("P01", "P02"), "Spin_Left_Tackle_D5_v1": ("P02", "P01")},
    # pitch catches whose index release is off (the clip's end): in PackCatchPitch at the review's catch (s)
    "pitch": {"Catch_Pitch_135_AboveHead_Behind_Exit_0_v1": 1.0, "Catch_Pitch_135_Jump_Behind_Exit_0_v1": 1.0, "Catch_Pitch_180_AboveHead_Exit_0_v1": 0.4,
              "Catch_Pitch_180_Helmet_Exit_0_v1": 0.6, "Catch_Pitch_180_Knees_Exit_0_v1": 0.55, "Catch_Pitch_180_Waist_Exit_0_v1": 0.75,
              "Catch_Pitch_45_AboveHead_Behind_Exit_0_v1": 0.33, "Catch_Pitch_45_Helmet_InFront_Exit_0": 0.4, "Catch_Pitch_45_Jump_Behind_Exit_0": 0.93},
    # swats (the sim's breakup, PackSwatRun): the jump swats, and the defender's part of two-man breakups (man, s)
    "swat": {"R5S89JS3_run_jump_swats_ball_D4": ("P01", 0.47), "RSW025W1_jump_swats_ball_D5": ("P01", 0.5), "RSW025W2_jump_swats_ball_D5": ("P01", 0.47),
             "2man_Drop_In_Under_Textbook_Swat_v1": ("P01", 0.6), "2man_Drop_Def_Out_Over_Tip": ("P01", 0.6),
             "2man_RAC_Drop_In_Under_NoLookSwat_v1": ("P02", 1.15)},
    # ... and the class their names lack (the pickers read the swat's height from it, PassPlan NameCost): with no height in
    # the name every one cost the same and the no-look swat took 55 of 312 running swats in 14 games (cf3)
    "swat_class": {"R5S89JS3_run_jump_swats_ball_D4": "Swat_Run_Jump_OneArm", "RSW025W1_jump_swats_ball_D5": "Swat_Run_Jump_TwoArms_W1",
                   "RSW025W2_jump_swats_ball_D5": "Swat_Run_Jump_TwoArms_W2", "2man_Drop_In_Under_Textbook_Swat_v1": "Swat_Run_Jump_Textbook",
                   "2man_Drop_Def_Out_Over_Tip": "Swat_Run_Jump_Tip", "2man_RAC_Drop_In_Under_NoLookSwat_v1": "Swat_Run_Helmet_NoLook"},
    # a one-man interception whose index catch is late (it ends 0.2 s after): at his catch at the top of the jump
    "int_catch": {"Catch_Stand_0_JumpHigh_Interception_v1": 0.8},
    # hurdles (the sim's Move::Hurdle): the take-off (s)
    "hurdle": {"FBJUN06_0414_1": 0.2, "BC_Hurdle_Hold_Stand_T1_v1": 0.4},
    # loose-ball dives (Sim/DiveCaps.h, Tools/Anim/dive_table.py) for a ball near him: a short lunge onto it, and the
    # standing lunges - the table's shortest reach was Catch_Run_0_Ankles_Fall_v1 (1.5 m 0.3 s out), picked for nearly
    # every near ball, whose slide and crawl after the touch carry him 2.8 m on the turf
    "dives_add": ["BC_Dive_QBsneak", "NonBC_DiveLunge_Stand_D3_V1", "NonBC_DiveLunge_Stand_D4_V1", "Catch_Dive_90_Helmet_v4"],
}
# ---- batch 4 (2026-12-03): catch and drop captures for the plays the loaded set had no capture with its hands at the
# ball's height for (Tools/Anim/catch_gap.py over a 14-game batch: the plays' "TAG plan want" lines against every
# capture's catch read off the catalog's joints, picked greedily by how much of the plan's cheap cost each takes off).
# Their index mark is on the clip's last frame or the reach, so the name filter's time after it dropped them; here at
# their catch (s, the measure's - CatchContactT finds the same frame from it - checked on the sheets: review/catchset_*).
CURATED4 = {
    "catch": {
        "Catch_Run_135_Chest_InFront_Exit0_v2": 0.53, "Catch_Run_135_Chest_InStride_Exit0_v1": 0.50,
        "Catch_Run_45_Ankles_Exit90": 0.23, "Catch_Stand_Chest_ReachRT_TurnUp_v1": 0.33,
        "Catch_Run_180_InChest_FBOCT08_0252": 0.27, "Catch_Backpedal_0_Knees_ReachSide_Exit_0": 0.33,
        "Catch_Run_Chest_0_TurnUpField_v1": 0.43, "Catch_Run_90_Knees_Exit90": 0.37,
        "Catch_Run_Helmet_135_InStride_TurnUpField": 0.47, "Catch_Strafe_45_Chest_Behind180Turn_v1": 0.43,
        "Catch_Stand_Reach_L_Ankle_0_Run_Turn180": 0.43, "Catch_Strafe_90_Chest_InStride_v1": 0.47,
        "Catch_Strafe_135_Chest_InStride_Exit135_v1": 0.50, "Catch_Backpedal_0_Knees_Exit_180": 0.50,
        "Catch_Run_90_Helmet_FBOCT08_0242": 0.33, "Catch_Backpedal_0_Waist_Exit_0": 0.43,
        "Catch_Run_135_Waist_Reach_Exit45_v1": 0.40, "Catch_Backpedal_45_Chest_Exit_0": 0.33,
        "Catch_Stand_0_Chest_ReachFar_R_Turn_v1": 0.37, "Catch_Strafe_90_Knees_InFront_Exit180": 0.63,
        "Catch_Backpedal_0_Knees_Exit_0": 0.30, "Catch_Run_90_Knees_Behind_Exit90": 0.63,
        "Catch_Run_180_Helmet_TurnCatch_Exit0": 0.30, "Catch_Run_AboveHead_90_InFront_Exit0": 0.43,
        "Catch_Run_180_Helmet_BackShoulder_Exit0": 0.37, "Catch_Stand_0_Waist_180Turn_16f_V2": 0.10,
        "Catch_Run_180_AboveHead_InStride_Exit0_v1": 0.57, "Catch_Stand_0_Waist_FBOCT08_0233": 0.13,
        "Catch_Run_45_Waist_InStride_Exit45": 0.40, "Catch_Run_0_Chest_ReachLF_Turn180_v1": 0.57,
        "Catch_Backpedal_45_Chest_ReachSide_Exit_180": 1.27, "Catch_Strafe_135_Chest_Behind_Turn180_v1": 0.60,
        "Catch_Run_180_Helmet_TurnCatch_Exit180": 0.60, "Catch_Run_AboveHead_135_Exit0_v2": 0.37,
        "Catch_Stand_Reach_R_Knees_0_Run_Turn180": 0.53, "Catch_Run_45_Helmet_InStride_Exit90_v1": 0.33,
        "Catch_Run_45_Chest_InStride_Exit45_v2": 0.33, "Catch_Stand_Bkpd_Chest_Turn180_v1": 0.53,
        "Catch_Strafe_90_Chest_BehindStop_Exit0": 0.37,
    },
    # drops (PackCatchDrops) the same way, at the ball off his hands (Drop_Run_Chest_v6: the review's, the measure took his
    # hands at the chest walking off)
    "drop": {"CatchDrop_Run_135_Jump_Turn360_Exit0": 0.87, "CatchDrop_Run_180_Jump_OverShoulder_Exit0": 0.90, "Drop_Run_AboveHead_v4": 2.17,
             "Drop_Run_Chest_v6": 1.13, "Drop_Run_Chest_v8": 0.57, "Drop_Run_Chest_v9": 0.53},
}
# ---- batch 5 (2026-12-08): the common catch - a receiver at full speed taking a ball from behind or the side at the
# chest - had one capture that started on a sprinting body (Catch_Run_135_Chest_InFront_Exit0_v2, 13 % of all catches).
# More of those from the catalog, reviewed from their sheets (review/shouldercatch_001), at their catch (s) as batch 4;
# "fams": the families of one whose name the filters refuse ("2man" in a one-man capture's name), "class": the name its
# gait / ball angle / height are read from.
CURATED5 = {
    "catch": {
        "Catch_Run_135_Chest_BackShldr_Exit0": 0.75, "Catch_Run_180_Helmet_InStride_Exit0_v1": 0.40, "Catch_Run_135_Helmet_ReachIn_Exit0": 0.35,
        "Catch_Run_Helmet_90_Exit0_v1": 0.40, "Catch_Run_90_Helmet_Back2Ball_Exit0_v2": 0.35, "Catch_2man_Streak_Helmet_DefOverTheTop_Catch": 0.80,
        "Catch_Run_135_Chest_InStride_Exit45_v1": 0.45, "Catch_Run_Chest_135_InStride_TurnUpField_v3": 0.50,
        "Catch_Run_Chest_135_InStride_TurnUpField_v2": 0.40, "Catch_Run_Chest_135_InStride_TurnUpField_v1": 0.40,
        "Catch_Run_135_Chest_TurnUpField_InStride_v2": 0.50, "Catch_Run_90_Helmet_InStride_Exit90_v2": 0.40, "Catch_Run_90_Helmet_InStride_Exit90": 0.45,
        "Catch_Run_45_Helmet_Exit0_v1": 1.00, "Catch_Run_Chest_0_TurnUpField_v2": 0.40, "Catch_Run_Helmet_0_TurnUpField_v2": 0.60,
        "Catch_Run_45_Waist_InFront_Exit45_v1": 0.60, "Catch_Strafe_135_Waist_InStride_Exit135": 0.75, "Catch_Run_135_Chest_WayInFront_Exit45": 0.45,
        "Catch_Run_Chest_135_TurnUp_FaceUp_v4": 0.50, "Catch_Run_45_Chest_Behind180Turn_Exit90": 0.45, "Catch_Strafe_45_Chest_InStride_Exit135_v1": 0.30,
    },
    "fams": {"Catch_2man_Streak_Helmet_DefOverTheTop_Catch": ("PackCatchOverShoulder", "PackCatchStride")},
    "class": {"Catch_2man_Streak_Helmet_DefOverTheTop_Catch": "Catch_Run_135_Helmet_Streak_DefOverTheTop"},
}
CATCH_MIRROR = os.path.join(HERE, "catch_mirror.txt")
# the gap-filler words in a review (use / notes / desc): "GAP: stiff arm", "Gap-filler: pitch", ...
GAP_RX = re.compile(r"(?:GAP|[Gg]ap[- ]filler)s?[:\s]*([^.;]*)")
# a review's usable window over a single man: "Usable window 0-1.4 s", "Use 0-1.0 s", "use only the first 1.3 s",
# "Only the first ~2.5 s is useful", "trim after about 1.0 s"
WIN_RX = (re.compile(r"[Uu]s(?:able window|e):?\s+(?:about\s+)?~?(\d+(?:\.\d+)?)\s*-\s*~?(\d+(?:\.\d+)?)\s*s\b"),
          re.compile(r"(?:[Uu]se only the first|[Oo]nly the first)\s+~?(\d+(?:\.\d+)?)\s*s"),
          re.compile(r"[Tt]rim (?:after|at) (?:about |~)?(\d+(?:\.\d+)?)\s*s"))
STIFF_T_RX = re.compile(r"\b(?:arm|shoves?|push(?:es)?|punch(?:es)?|fends?|hand)\b[^,.;]{0,40}? (?:at|from) (?:about |~)?(\d+\.\d+)(?:\s*-\s*\d+\.\d+)? s")
CARRIER_RX = re.compile(r"\b(P0\d) \((?:the )?carrier\)|\b(P0\d) has the ball|carrier \((P0\d)")
CATCH_FAMS = ("PackCatchStride", "PackCatchHigh", "PackCatchLow", "PackCatchOverShoulder", "PackCatchSideline", "PackCatchStand",
              "PackCatchComeback", "PackCatchSpectacular")
JUKE_SIDE = {"PackJukesL": 1, "PackJukesR": -1, "PackSpinsL": 1, "PackSpinsR": -1}
PANCAKE_TAIL = 0.6  # s of the blocker's finish played past his man's going down (batch2: the pancake's finish)
CJ = ["AITrajectory", "Hips", "Spine1", "Spine3", "Neck", "Head", "LeftArm", "LeftForeArm", "LeftHand", "RightArm", "RightForeArm", "RightHand",
      "LeftUpLeg", "LeftLeg", "LeftFoot", "LeftToeBase", "RightUpLeg", "RightLeg", "RightFoot", "RightToeBase", "LeftFootball", "RightFootball"]
CACHE = os.path.join(os.environ.get("LOCALAPPDATA", ""), "TAGCatalog", "cache")


def cache_man(asset):
    """The catalog's joints of a man (Tools/Anim/catalog.py's cache): P (n, joint, xyz m, ground), heading deg (atan2)."""
    z = np.load(os.path.join(CACHE, asset + ".npz"))
    P, F = z["P"].astype(float), z["F"].astype(float)
    return P, np.degrees(np.arctan2(F[:, 1], F[:, 0]))


def rel_h(p_from, h_deg, p_to):
    """p_to in the frame of a man at p_from heading h_deg (world angle): x left, y back (the pack tables' frame)."""
    h = math.radians(h_deg)
    fw, lf = (math.cos(h), math.sin(h)), (-math.sin(h), math.cos(h))
    dx, dy = p_to[0] - p_from[0], p_to[1] - p_from[1]
    return dx * lf[0] + dy * lf[1], -(dx * fw[0] + dy * fw[1])


def w180(a):
    return (a + 180.0) % 360.0 - 180.0


def handoff_geom(q, b):
    """A handoff row's measures with q the quarterback (Tools/Art/pack_handoffs.py's, read off the catalog's joints:
    the table's own rows come back within ~3 cm / 0.2 m/s)."""
    Q, qy = cache_man(q)
    B, byw = cache_man(b)
    n = min(len(Q), len(B))
    LH, RH, CH = CJ.index("LeftHand"), CJ.index("RightHand"), CJ.index("Spine3")
    hq = (Q[:, LH] + Q[:, RH]) / 2
    d = [float(np.linalg.norm(hq[i, :2] - B[i, CH, :2])) for i in range(n)]
    i0 = int(np.argmin(d))
    best = (9.0, i0)
    for k in range(max(0, i0 - 15), min(n, i0 + 16)):
        bh = (B[k, LH] + B[k, RH]) / 2
        ql, qr, ch = Q[k, LH], Q[k, RH], B[k, CH]
        ball = ql if np.linalg.norm(ql[:2] - ch[:2]) < np.linalg.norm(qr[:2] - ch[:2]) else qr
        dc = float(np.linalg.norm(bh - ball))
        if dc < best[0]:
            best = (dc, k)
    dc, i = best
    minsep = min(float(np.linalg.norm(Q[k, 0, :2] - B[k, 0, :2])) for k in range(max(0, i - 12), min(n, i + 13)))
    bx, by = rel_h(Q[i, 0], qy[i], B[i, 0])
    j = max(0, i - 6)
    span = max(1, i - j) / HZ
    sx, sy = rel_h(Q[0, 0], qy[0], B[0, 0])
    bx0, by0 = rel_h(Q[i0, 0], qy[i0], B[i0, 0])
    return {"_pafake": {"T": round(i0 / HZ, 2), "D": round(d[i0], 2), "Bx": round(bx0, 2), "By": round(by0, 2), "BYaw": round(w180(byw[i0] - qy[i0]), 1)},
            "T": round(i / HZ, 2), "D": round(d[i0], 2), "Bx": round(bx, 2), "By": round(by, 2), "BYaw": round(w180(byw[i] - qy[i]), 1),
            "Vq": round(float(np.linalg.norm(Q[i, 0, :2] - Q[j, 0, :2])) / span, 2), "Vb": round(float(np.linalg.norm(B[i, 0, :2] - B[j, 0, :2])) / span, 2),
            "Sx": round(sx, 2), "Sy": round(sy, 2), "T0": round(i0 / HZ, 2), "Dc": round(dc, 3), "MinSep": round(minsep, 2)}


def pair_geom(c, t):
    """A tackle pair's relation with t the tackler (Tools/Art/pack_pairs.py's frame: the tackler's root, x left, y back):
    the contact (pelvises first within 0.9 m), Ox / Oy / Yaw of the carrier there, the carrier's travel to his end."""
    C, cy = cache_man(c)
    T, ty = cache_man(t)
    n = min(len(C), len(T))
    HP = CJ.index("Hips")
    k = next((i for i in range(n) if np.linalg.norm(C[i, HP, :2] - T[i, HP, :2]) < 0.9), None)
    if k is None:
        return None
    ox, oy = rel_h(T[k, 0], ty[k], C[k, 0])
    ex, ey = rel_h(C[k, 0], cy[k], C[-1, HP])
    tx, tyy = rel_h(T[k, 0], ty[k], T[-1, HP])
    # the kind by the tackler's bearing from the carrier (pack_pairs.py's: front Drive / Over - Over when the carrier is
    # carried on past him - behind, his right Side, his left SideL)
    bx, by = rel_h(C[k, 0], cy[k], T[k, 0])
    b = math.degrees(math.atan2(bx, -by))
    kind = ("Over" if ey < -0.3 else "Drive") if abs(b) <= 45 else "Behind" if abs(b) >= 135 else "SideL" if b > 0 else "Side"
    return {"Kind": kind, "Start": round(k / HZ, 2), "Ox": round(ox, 2), "Oy": round(oy, 2), "Yaw": round(w180(cy[k] - ty[k]), 1), "EndX": round(ex, 2), "EndY": round(ey, 2),
            "TravelC": [round(ex, 2), round(ey, 2)], "TravelT": [round(tx, 2), round(tyy, 2)], "LenT": round((len(T) - 1) / HZ, 2), "LenC": round((len(C) - 1) / HZ, 2),
            "Sep": round(float(np.linalg.norm(C[k, HP, :2] - T[k, HP, :2])), 2)}


def first_reach(C, others, d=0.9):
    """The first frame each of the other men's pelvis comes within d of the carrier's: {man: frame or None}."""
    HP = CJ.index("Hips")
    out = {}
    for m, X in others.items():
        n = min(len(C), len(X))
        w = np.where(np.linalg.norm(C[:n, HP, :2] - X[:n, HP, :2], axis=1) < d)[0]
        out[m] = int(w[0]) if len(w) else None
    return out


def gang_geom(c, x, y):
    """A gang re-measured round its carrier c (pack_gangs.py's rule and fields, read off the catalog's joints): the man of
    x / y who reaches him first is the tackler T, the other the assist A."""
    C, ch = cache_man(c)
    M = {x: cache_man(x), y: cache_man(y)}
    fr = first_reach(C, {k: v[0] for k, v in M.items()})
    if fr[x] is None or fr[y] is None:
        return None
    t, a = (x, y) if fr[x] <= fr[y] else (y, x)
    (T, th), (A, ah) = M[t], M[a]
    c0, a0 = fr[t], fr[a]
    HP = CJ.index("Hips")
    tx, ty = rel_h(C[c0, 0], ch[c0], T[c0, 0])
    ax, ay = rel_h(C[c0, 0], ch[c0], A[c0, 0])
    ex, ey = rel_h(C[c0, 0], ch[c0], C[-1, HP])
    return {"T": t, "A": a, "Start": round(c0 / HZ, 2), "AHit": round((a0 - c0) / HZ, 2), "Tx": round(tx, 2), "Ty": round(ty, 2),
            "TYaw": round(w180(th[c0] - ch[c0]), 1), "Ax": round(ax, 2), "Ay": round(ay, 2), "AYaw": round(w180(ah[c0] - ch[c0]), 1),
            "EndX": round(ex, 2), "EndY": round(ey, 2), "Len": round((min(len(C), len(T), len(A)) - 1) / HZ, 2)}


def strip_geom(c, t):
    """A strip row re-measured with c the carrier and t the stripper (Tools/Art/pack_turnovers.py's measures, read off the
    catalog's joints - Spine3 for the UE rig's spine_05): the contact, the punch (the stripper's hand nearest the carrying
    arm's ball socket), the ball's way out, the pair at the contact."""
    C, ch = cache_man(c)
    T, th = cache_man(t)
    n = min(len(C), len(T))
    HP, SP, LH, RH = CJ.index("Hips"), CJ.index("Spine3"), CJ.index("LeftHand"), CJ.index("RightHand")
    LF, RF = CJ.index("LeftFootball"), CJ.index("RightFootball")
    k = min(n, 12)
    nr = int((np.linalg.norm(C[:k, RF] - C[:k, SP], axis=1) < 0.32).sum())
    nl = int((np.linalg.norm(C[:k, LF] - C[:k, SP], axis=1) < 0.32).sum())
    sock = RF if nr >= nl else LF
    d = np.linalg.norm(C[:n, HP, :2] - T[:n, HP, :2], axis=1)
    w = np.where(d < 0.9)[0]
    contact = int(w[0]) if len(w) else int(np.argmin(d))
    best = (9.0, contact, RH)
    for i in range(max(0, contact - 20), min(n, contact + 40)):
        for h in (LH, RH):
            dd = float(np.linalg.norm(T[i, h] - C[i, sock]))
            if dd < best[0]:
                best = (dd, i, h)
    dmin, iout, hand = best
    j = min(n - 1, iout + 3)
    v = (T[j, hand] - T[iout, hand]) * 10.0
    pvx, pvy = rel_h((0.0, 0.0), ch[iout], v[:2])
    ox, oy = rel_h(T[contact, 0], th[contact], C[contact, 0])
    trc = rel_h(C[contact, 0], ch[contact], C[-1, 0])
    return {"Start": round(contact / HZ, 2), "Out": round(iout / HZ, 2), "D": round(dmin, 2), "Hand": "R" if sock == RF else "L",
            "Punch": "hand_l" if hand == LH else "hand_r", "PopX": round(pvx, 2), "PopY": round(pvy, 2), "PopZ": round(float(v[2]), 2),
            "Ox": round(ox, 2), "Oy": round(oy, 2), "Yaw": round(w180(ch[contact] - th[contact]), 1), "TravelC": [round(trc[0], 2), round(trc[1], 2)],
            "CMinZ": round(float(C[contact:, HP, 2].min()), 3), "LenC": round((len(C) - 1) / HZ, 2), "LenT": round((len(T) - 1) / HZ, 2)}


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
                if r.get("review_result"):
                    # (the merge leaves out an empty field)
                    for f in ("title", "desc", "use", "notes"):
                        r["review_result"].setdefault(f, "")
                # (a capture filed under two categories - FBJUN06_0414_1 in Misc and PostPlay: the reviewed record)
                if k in caps and caps[k].get("review_result") and not r.get("review_result"):
                    continue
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
        if rr["verdict"] not in ("duplicate", "unusable"):
            continue
        # (and the unusable: out of every family and table - a motion-matching database that holds one is edited apart,
        # MG_NonBC_Crouch_Sprint_158 from PSD_TAG_Crouch_Loops on 2026-12-02)
        for m in r["men"]:
            out(asset_of(r, m), "*", "%s: %s" % (rr["verdict"], rr["notes"][:160]), rr["verdict"] + " men")
        counts[rr["verdict"] + " captures"] = counts.get(rr["verdict"] + " captures", 0) + 1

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

    batch2(fix, caps, reviewed, member, index, note, out, carrier_frame, counts)
    batch3(fix, caps, reviewed, member, index, note, out, counts)
    batch4(fix, caps, index, note)
    mirrors_added = batch5(fix, caps, index, note)

    # ---- write
    print("catalog_apply: %d reviewed captures" % len(reviewed))
    for k, v in sorted(counts.items()):
        print("  %-52s %d" % (k, v))
    print("  pack_fix.json: out %d assets, in %d, class %d, blocks %d, carrier %d, release %d, window %d, tackle_sub %d" % (
        len(fix["out"]), len(fix["in"]), len(fix["class"]), len(fix["blocks"]), len(fix["carrier"]), len(fix["release"]), len(fix["window"]), len(fix["tackle_sub"])))
    for cap, m, old, new in rel_fixed:
        print("    release %-62s %s %5.2f -> %.2f s" % (cap[:62], m, (old or -1) / HZ, new / HZ))
    if a.dry:
        return
    write_tables(fix, index, mirrors_added)


def need2(caps, cap, test, what):
    r = caps.get(cap)
    rr = (r or {}).get("review_result") or {}
    if r is None or not test(rr):
        sys.exit("catalog_apply: %s - the catalog no longer says %s; check CURATED2" % (cap, what))
    return r, rr


def batch2(fix, caps, reviewed, member, index, note, out, carrier_frame, counts):
    """Corrections batch 2: the medium review's mislabelled captures, the usable windows, the gap fillers wired where the
    sim already commits their event (whiffs, stiff arms, dive tackles, misses, a bat at the line)."""
    fix.setdefault("window", {})
    fix.setdefault("tackle_sub", {})
    by_asset = {}
    for cap, r in caps.items():
        for m, man in r["men"].items():
            by_asset[man["asset"]] = (cap, m)
    timed = set(TIMED)

    def fam_out(asset, fam, why, tally):
        # (a timed family only where he is in it - by name or added; a table / drawn family always)
        if fam in timed and fam not in member.get(asset, set()) and fam not in fix["in"].get(asset, {}):
            return
        out(asset, fam, why, tally)

    def add_in(asset, fam, frame, why, tally):
        if fam in fix["out"].get(asset, []) or "*" in fix["out"].get(asset, []):
            return
        fix["in"].setdefault(asset, {})[fam] = int(frame)
        note(asset + " +" + fam, why, tally)

    # 1. captures in a family their motion contradicts
    for fam, L_ in CURATED2["family_out"].items():
        for cap in L_:
            r, rr = need2(caps, cap, lambda x: x.get("verdict") in ("mislabelled", "usable"), "a reviewed record")
            for m, man in r["men"].items():
                for f in (CATCH_FAMS if fam == "catches" else (fam,)):
                    fam_out(man["asset"], f, "%s: %s" % (rr["verdict"], (rr.get("notes") or rr.get("use", ""))[:160]), "b2: out of a family its motion contradicts")
    # the pancake's finish (PackPancakes, AAthlete::PlayPancakeFinish - the director's pancake where no block scene shows
    # it: the kick returns) plays on the blocker, whom the sim keeps on his feet. Its name filter's men all go to the turf
    # (RunBlock_Impact_Force, the double teams' pancaked men: out by the upright rule, catalog_load.UPRIGHT_SINKS); in are
    # the blockers of the sim's own pancake captures (BlockCaps RunPancake / PassPancake, the scenes' blocker part), who
    # stay up over the man they put down, from the moment he goes (his index "hit") to PANCAKE_TAIL past it - the sim frees
    # its blocker a quarter second after the pancake, and played to its end (up to 2.4 s more) the capture held the drawn
    # man on his finish while the sim's ran on to his next block
    for cap, r in sorted(caps.items()):
        role = {}
        for m, man in r["men"].items():
            for s in man.get("sim_tables") or []:
                if s.get("kind") in ("RunPancake", "PassPancake") and not s.get("mirrored"):
                    role[s.get("role")] = m
        if "blocker" not in role or "defender" not in role:
            continue
        ba, da = r["men"][role["blocker"]]["asset"], r["men"][role["defender"]]["asset"]
        f = index.get(da, {}).get("hit")
        if f is None or index.get(ba, {}).get("pzmin", 0.0) < 0.45:
            fix["why"][ba + " +PackPancakes"] = "not added: %s" % ("no moment (the defender's hit)" if f is None else "the blocker goes down too")
            continue
        add_in(ba, "PackPancakes", f, "%s stays up over %s, put down at %.2f s (%s)" % (role["blocker"], role["defender"], f / HZ, cap),
               "b2: pancake finish: the blocker who stays up")
        fix["window"][ba] = [0.0, round(min(f / HZ + PANCAKE_TAIL, r["men"][role["blocker"]]["len"]), 2)]
    # the static stiff-arm poses (one held frame for 8 s): no one-shot
    for cap, r in reviewed.items():
        rr = r["review_result"]
        if any("static pose" in g for g in GAP_RX.findall(" ".join(str(rr.get(k, "")) for k in ("use", "notes", "desc")))):
            for m, man in r["men"].items():
                for f in CARRIER_FAMS:
                    fam_out(man["asset"], f, "a held pose, not a move: " + rr["desc"][:100], "b2: static stiff-arm pose out")

    # 2. jukes and spins: a juke / spin family sends him to its side - out when he ends on his line or the other side
    # (under 0.3 m), not ahead of his start, or turned past 100 deg (the WR route cuts that end facing back)
    cand = {}
    for asset, fams in member.items():
        for f in fams & set(JUKE_SIDE):
            cand.setdefault(asset, set()).add(f)
    for asset, fams in fix["in"].items():
        for f in set(fams) & set(JUKE_SIDE):
            cand.setdefault(asset, set()).add(f)
    for asset, fams in sorted(cand.items()):
        if asset not in by_asset:
            continue
        cap, m = by_asset[asset]
        e = caps[cap]["men"][m].get("end")
        if not e:
            continue
        for f in sorted(fams):
            side = JUKE_SIDE[f]
            if e[1] * side < 0.3 or e[0] < 0.5 or abs(e[2]) > 100:
                out(asset, f, "ends %.1f m ahead, %.1f m %s, turned %+.0f deg: not this side's move" % (e[0], abs(e[1]), "left" if e[1] > 0 else "right", e[2]),
                    "b2: juke / spin out (its end is not the family's side)")

    # 3. misses filed as catches, the bat at the line
    for cap in CURATED2["to_miss"]:
        r, rr = need2(caps, cap, lambda x: "miss" in (x.get("use", "") + x.get("notes", "")).lower(), "a miss")
        a = r["men"]["P01"]["asset"]
        for f in CATCH_FAMS:
            fam_out(a, f, "a miss, not a catch: " + rr["use"][:120], "b2: miss out of the catches")
        if index.get(a, {}).get("release") is not None:
            add_in(a, "PackCatchMiss", index[a]["release"], "the miss at its reach: " + rr["use"][:100], "b2: miss into PackCatchMiss")
    for cap in CURATED2["to_bat"]:
        r, rr = need2(caps, cap, lambda x: "bat" in x.get("use", ""), "a bat")
        a = r["men"]["P01"]["asset"]
        add_in(a, "PackDLBat", index[a]["release"], "a jump at the line: " + rr["use"][:100], "b2: bat into PackDLBat")

    # 4. catch classes
    for cap, as_name in CURATED2["class"].items():
        r, rr = need2(caps, cap, lambda x: x.get("verdict") == "mislabelled", "mislabelled")
        fix["class"][r["men"]["P01"]["asset"]] = "A_TAG_Pack_" + as_name + "__P01"
        note(r["men"]["P01"]["asset"] + " class", rr["notes"][:200], "b2: catch re-classed")

    # 5. no tackle in the reach takedowns; the ball man of an unreviewed broken tackle
    for cap in CURATED2["no_tackle"]:
        r, rr = need2(caps, cap, lambda x: "No ball is visible" in x.get("notes", ""), "no ball")
        for m, man in r["men"].items():
            out(man["asset"], "tackle_set", "no ball: two linemen, a reach block ending in a pancake (" + rr["notes"][:100] + ")", "b2: not a tackle")
    for cap, bm in CURATED2["ball_man"].items():
        r = caps[cap]
        for fam in CARRIER_FAMS:
            moved = False
            for m, man in r["men"].items():
                if m != bm and fam in member.get(man["asset"], set()):
                    out(man["asset"], fam, "the tackler (%s has the ball)" % bm, "b2: carrier families: wrong man out")
                    moved = True
            ba = r["men"][bm]["asset"]
            if moved and fam not in member.get(ba, set()):
                f = carrier_frame(r, bm, fam)
                if f is not None:
                    add_in(ba, fam, f, "the ball man", "b2: carrier families: ball man in")

    # 6. releases: pumps (the bearing QBPump reads), three throws, the shovels
    for cap, s in CURATED2["release_set"].items():
        r = caps[cap]
        a = r["men"]["P01"]["asset"]
        fix["release"][a] = round(s, 3)
        rr = r.get("review_result") or {}
        note("release " + a, "%.2f s (%s)" % (s, (rr.get("notes") or "joints")[:100]), "b2: releases set")
    CURATED["toss_release"].update(CURATED2["toss_release"])

    # 7. injuries the slow get-up follows: the face-down ones only
    for a in index:
        if a.endswith("_MIR") or not L.match(a, ["FLD_PLYR_Injury"], [], ["2man", "Reaction", "Bench", "Trainer", "Cart"], bar=True):
            continue
        if re.sub(r"^A_TAG_Pack_|__P0\d.*$", "", a) not in CURATED2["injury_keep"]:
            out(a, "PackInjuries", "not lying on his front to the end: the slow face-down get-up follows the injury", "b2: injury out (not face down at the end)")

    # 8. whiffs: the defender's capture alone, at his nearest to the carrier
    HP = CJ.index("Hips")
    for cap, (dm, cm) in CURATED2["whiff"].items():
        r, rr = need2(caps, cap, lambda x: re.search(r"whiff|miss", " ".join(str(x.get(k, "")) for k in ("use", "notes", "desc")), re.I), "a whiff")
        D, _ = cache_man(r["men"][dm]["asset"])
        Cm, _ = cache_man(r["men"][cm]["asset"])
        n = min(len(D), len(Cm))
        d = np.linalg.norm(D[:n, HP, :2] - Cm[:n, HP, :2], axis=1)
        k = int(np.argmin(d))
        a = r["men"][dm]["asset"]
        if len(D) - k < 0.8 * HZ or d[k] > 1.2:
            fix["why"][a + " +PackWhiffs"] = "not added: %s" % ("under 0.8 s after his miss" if d[k] <= 1.2 else "never within 1.2 m of the carrier (%.2f m)" % d[k])
            continue
        add_in(a, "PackWhiffs", k, "%s misses %s at %.2f s (%.2f m): %s" % (dm, cm, k / HZ, d[k], rr["desc"][:100]), "b2: whiff into TackleCaps")

    # 9. the stiff arms the review found: the broken tackle's move (TackleCaps Broken sub 2), the ball man in PackStiffArms
    for cap, r in sorted(reviewed.items()):
        rr = r["review_result"]
        txt = " ".join(str(rr.get(k, "")) for k in ("use", "notes", "desc"))
        gaps = [g.lower() for g in GAP_RX.findall(txt)]
        if len(r["men"]) < 2 or not any(g.startswith("stiff arm") and "static" not in g and "possible" not in g for g in gaps):
            continue
        if rr["verdict"] in ("duplicate", "unusable", "mislabelled") or "stuffed" in rr.get("use", ""):
            continue
        fix["tackle_sub"][cap] = 2
        note("tackle_sub " + cap, "stiff arm: " + rr["use"][:120], "b2: broken tackle's move = stiff arm")
        bm = ball_man(rr)
        if bm is None:
            mm = CARRIER_RX.search(rr.get("desc", ""))
            bm = next((g for g in (mm.groups() if mm else ()) if g), None)
        if bm is None or bm not in r["men"] or len(r["men"]) != 2:
            continue
        ba = r["men"][bm]["asset"]
        if "PackStiffArms" in member.get(ba, set()) or "PackStiffArms" in fix["in"].get(ba, {}) or "PackStiffArms" in fix["out"].get(ba, []):
            continue
        mt = STIFF_T_RX.search(rr.get("desc", ""))
        f = int(round(float(mt.group(1)) * HZ)) if mt else None
        e = index.get(ba, {})
        ln = e.get("len", r["men"][bm]["len"])
        if f is None or ln - max(0.0, (f - 6) / HZ) < 0.6:
            f = carrier_frame(r, bm, "PackStiffArms")
        if f is not None:
            add_in(ba, "PackStiffArms", f, "the review's stiff arm at %.2f s: %s" % (f / HZ, rr["desc"][:100]), "b2: stiff arm ball man into PackStiffArms")

    # 10. usable windows: the clip's end (and start) a one-shot honours (AAthlete::PlayOneShotFrom)
    for cap, men in CURATED2["window"].items():
        r, rr = need2(caps, cap, lambda x: True, "a reviewed record")
        for m, (t0, t1) in men.items():
            fix["window"][r["men"][m]["asset"]] = [round(t0, 2), round(t1, 2)]
            note("window " + r["men"][m]["asset"], (rr.get("notes") or rr.get("desc", ""))[:160], "b2: usable window (curated)")
    for cap, r in sorted(reviewed.items()):
        if len(r["men"]) != 1:
            continue
        rr = r["review_result"]
        mk = next(iter(r["men"]))
        a = r["men"][mk]["asset"]
        if a in fix["window"] or rr["verdict"] in ("duplicate", "unusable"):
            continue
        txt = (rr.get("use", "") + " " + rr.get("notes", ""))
        win = None
        m1 = WIN_RX[0].search(txt)
        if m1:
            win = (float(m1.group(1)), float(m1.group(2)))
        else:
            m2 = WIN_RX[1].search(txt) or WIN_RX[2].search(txt)
            if m2:
                win = (0.0, float(m2.group(1)))
        ln = r["men"][mk]["len"]
        if not win or win[1] <= win[0] + 0.3 or (win[0] < 0.05 and win[1] > ln - 0.1):
            continue
        fix["window"][a] = [round(win[0], 2), round(min(win[1], ln), 2)]
        note("window " + a, txt[:160], "b2: usable window (the review's words)")


def batch3(fix, caps, reviewed, member, index, note, out, counts):
    """Corrections batch 3: the low review's roles, mislabelled captures and usable windows; the gap fillers wired where
    the sim already commits their event (whiffs, dive tackles, swats, a pick, pitches, hurdles). The tables' rows are
    re-measured in write_tables (gangs, pairs, strips) from CURATED3; pack_fix.json gets the overrides the loaders read."""
    words = lambda rr: " ".join(str(rr.get(k, "")) for k in ("title", "desc", "use", "notes"))

    def ball_of(m):
        return re.compile(r"\b%s\b(?: \((?:the )?(?:carrier|ball)[^)]*\)| has the ball| carries| \(carrier)|carrier \(?%s\b|%s with the ball|%s \(ball\)" % (m, m, m, m))

    def add_in(asset, fam, frame, why, tally):
        if fam in fix["out"].get(asset, []) or "*" in fix["out"].get(asset, []):
            fix["why"][asset + " +" + fam] = "not added: out of it"
            return
        # (PackTimed reads its own category's assets only: Render/Athlete.cpp FAthleteAssets::PackTimed)
        fc = TIMED[fam][1] if fam in TIMED else ""
        if fc and index.get(asset, {}).get("cat") != fc:
            fix["why"][asset + " +" + fam] = "not added: a %s capture, the family reads %s" % (index.get(asset, {}).get("cat"), fc)
            counts["b3: not added (another category)"] = counts.get("b3: not added (another category)", 0) + 1
            return
        fix["in"].setdefault(asset, {})[fam] = int(frame)
        note(asset + " +" + fam, why, tally)

    # 1. roles: gangs, reach tackles and strips whose ball man the review names (the tables are re-measured round him in
    # write_tables); the pancakes with no ball go to the block table; two interceptions the receiver wins are out
    for cap, m in CURATED3["gang_carrier"].items():
        need2(caps, cap, lambda x: ball_of(m).search(words(x)), "%s has the ball" % m)
        fix["carrier"][cap] = m
        note("gang " + cap, "roles-swapped: %s has the ball (the gang re-measured round him)" % m, "b3: gang re-roled")
    for cap, (cm, tm) in CURATED3["pair_roles"].items():
        need2(caps, cap, lambda x: ball_of(cm).search(words(x)), "%s has the ball" % cm)
        fix["carrier"][cap] = cm
        note("pair " + cap, "roles-swapped: %s carries, %s tackles" % (cm, tm or "the first man to him"), "b3: reach tackle re-roled")
    fix.setdefault("blocks_add", {})
    for cap, dm in CURATED3["pancakes"].items():
        r, rr = need2(caps, cap, lambda x: re.search(r"[Nn]o ball|[Pp]ancake", words(x)), "no ball / a pancake")
        for m, man in r["men"].items():
            out(man["asset"], "tackle_set", "no ball: a lineman putting a lineman down (%s)" % rr["desc"][:100], "b3: reach pancake out of the tackles")
        fix["blocks"].setdefault(cap, {})["def"] = dm
        fix["blocks_add"][cap] = {"A": r["men"]["P01"]["asset"], "B": r["men"]["P02"]["asset"]}
        note("block add " + cap, "a run block's pancake, %s put down: %s" % (dm, rr["desc"][:100]), "b3: reach pancake into the blocks")
    for cap, m in CURATED3["strip_carrier"].items():
        need2(caps, cap, lambda x: ball_of(m).search(words(x)) or re.search(r"%s \(named stripper\) is the carrier|%s \(named carrier\) is the man" % (m, "P02" if m == "P01" else "P01"), words(x)),
              "%s has the ball" % m)
        fix["carrier"][cap] = m
        note("strip " + cap, "roles-swapped: %s has the ball (the strip re-measured with him the carrier)" % m, "b3: strip re-roled")
    for cap in CURATED3["int_out"]:
        r, rr = need2(caps, cap, lambda x: x.get("verdict") == "roles-swapped", "roles-swapped")
        for m, man in r["men"].items():
            out(man["asset"], "turnovers", "roles-swapped: the receiver comes up with it (%s)" % rr["notes"][:100], "b3: interception out (the receiver wins it)")

    # 2. the low review's mislabelled captures: out of every family and table their names put them in (none is loaded
    # today; a later load takes none of them)
    for cap, r in sorted(reviewed.items()):
        rr = r["review_result"]
        if r.get("priority") != "low" or rr["verdict"] != "mislabelled":
            continue
        for m, man in r["men"].items():
            a = man["asset"]
            for fam in sorted(member.get(a, set())):
                if fam not in fix["in"].get(a, {}):
                    out(a, fam, "mislabelled: " + rr["notes"][:140], "b3: mislabelled out of its name's family")
            if len(r["men"]) >= 2 and r["category"] in ("Tackles", "BrokenTackles"):
                out(a, "tackle_set", "mislabelled: " + rr["notes"][:140], "b3: mislabelled out of the tackles")
            if re.search(r"Dive|Fall", cap):
                out(a, "PackDives", "mislabelled: " + rr["notes"][:140], "b3: mislabelled out of the dives")

    # 3. whiffs: two- and three-man (the man who misses, his nearest to the carrier) and one-man (the review's moment)
    HP = CJ.index("Hips")
    for cap, dm, cm in CURATED3["whiff"]:
        r, rr = need2(caps, cap, lambda x: re.search(r"whiff|miss", words(x), re.I), "a whiff")
        D, _ = cache_man(r["men"][dm]["asset"])
        Cm, _ = cache_man(r["men"][cm]["asset"])
        n = min(len(D), len(Cm))
        d = np.linalg.norm(D[:n, HP, :2] - Cm[:n, HP, :2], axis=1)
        k = int(np.argmin(d))
        a = r["men"][dm]["asset"]
        if len(D) - k < 0.8 * HZ or d[k] > 1.2:
            fix["why"][a + " +PackWhiffs"] = "not added: %s" % ("under 0.8 s after his miss" if d[k] <= 1.2 else "never within 1.2 m of the carrier (%.2f m)" % d[k])
            counts["b3: whiff not added"] = counts.get("b3: whiff not added", 0) + 1
            continue
        add_in(a, "PackWhiffs", k, "%s misses %s at %.2f s (%.2f m): %s" % (dm, cm, k / HZ, d[k], rr["desc"][:100]), "b3: whiff into TackleCaps")
    for cap, s in CURATED3["whiff_solo"].items():
        r, rr = need2(caps, cap, lambda x: re.search(r"whiff|miss", words(x), re.I), "a whiff")
        a = r["men"]["P01"]["asset"]
        if r["men"]["P01"]["len"] - s < 0.8:
            continue
        add_in(a, "PackWhiffs", round(s * HZ), "a one-man miss at %.2f s: %s" % (s, rr["desc"][:100]), "b3: whiff into TackleCaps (one man)")

    # 4. dive tackles (pairs added in write_tables): the carrier the review names
    for cap, (cm, tm) in CURATED3["pair_dive_add"].items():
        need2(caps, cap, lambda x: re.search(r"[Dd]iv(e|es|ing)|lunge|low at", words(x)) and ball_of(cm).search(words(x)) or cm in x.get("desc", ""), "a dive tackle")
        fix["carrier"][cap] = cm
        note("pair add " + cap, "dive tackle: %s carries, %s dives" % (cm, tm), "b3: dive tackle pair added")

    # 5. one-man gap fillers into the families the sim's events play from
    for fam, key, tally in (("PackCatchPitch", "pitch", "b3: pitch catch in"), ("PackIntCatch", "int_catch", "b3: interception catch in"),
                            ("PackHurdles", "hurdle", "b3: hurdle in")):
        for cap, s in CURATED3[key].items():
            r, rr = need2(caps, cap, lambda x: x.get("verdict") == "usable", "usable")
            add_in(r["men"]["P01"]["asset"], fam, round(s * HZ), "%.2f s: %s" % (s, rr["use"][:100]), tally)
    for cap, (m, s) in CURATED3["swat"].items():
        r, rr = need2(caps, cap, lambda x: re.search(r"swat|tip|breakup|knock", words(x), re.I), "a swat")
        add_in(r["men"][m]["asset"], "PackSwatRun", round(s * HZ), "%s's swat at %.2f s: %s" % (m, s, rr["desc"][:100]), "b3: swat in")
        a = r["men"][m]["asset"]
        fix["class"][a] = "A_TAG_Pack_%s__%s" % (CURATED3["swat_class"][cap], m)
        note(a + " class", "the swat's height for the pickers: " + rr["desc"][:120], "b3: swat class")

    # 5b. loose-ball dives: the reviewed real dives added to the dive table, at their touch (both hands under 0.30 m with
    # the pelvis under 0.70 m: pack_turnovers.py's rule)
    LH, RH = CJ.index("LeftHand"), CJ.index("RightHand")
    for cap in CURATED3["dives_add"]:
        r, rr = need2(caps, cap, lambda x: x.get("verdict") == "usable" and re.search(r"[Dd]iv(e|es|ing)|lunge", words(x)), "a usable dive")
        a = r["men"]["P01"]["asset"]
        P, _ = cache_man(a)
        hz = np.maximum(P[:, LH, 2], P[:, RH, 2])
        k = next((i for i in range(2, len(P)) if hz[i] < 0.30 and P[i, HP, 2] < 0.70), None)
        if k is None:
            continue
        add_in(a, "PackDives", k, "a loose-ball dive, touch %.2f s: %s" % (k / HZ, rr["desc"][:100]), "b3: loose-ball dive in")

    # 6. usable windows the review gives a two- or three-man capture ("usable window: 0.0-3.6 s"): every man's one-shot
    # (the pinned tackle / block scenes do not read it)
    rx = re.compile(r"[Uu]sable window:?\s+~?(\d+(?:\.\d+)?)\s*-\s*~?(\d+(?:\.\d+)?)\s*s\b")
    for cap, r in sorted(reviewed.items()):
        rr = r["review_result"]
        if len(r["men"]) < 2 or rr["verdict"] in ("duplicate", "unusable"):
            continue
        mw = rx.search(rr.get("notes", ""))
        if not mw:
            continue
        t0, t1 = float(mw.group(1)), float(mw.group(2))
        for m, man in r["men"].items():
            a, ln = man["asset"], man["len"]
            if a in fix["window"] or t1 <= t0 + 0.3 or (t0 < 0.05 and t1 > ln - 0.1):
                continue
            fix["window"][a] = [round(t0, 2), round(min(t1, ln), 2)]
            note("window " + a, rr["notes"][:160], "b3: usable window (a scene's, every man)")


def batch4(fix, caps, index, note):
    """Corrections batch 4: the catches and drops the plays had no capture for (CURATED4), each into the families its name
    puts it in, at its catch - the name filter's own families, had the index's mark been the catch."""
    for kind, fams, tally in (("catch", CATCH_FAMS[:-1], "b4: catch in"), ("drop", ("PackCatchDrops",), "b4: drop in")):
        for cap, s in CURATED4[kind].items():
            r, rr = need2(caps, cap, lambda x: x.get("verdict") == "usable", "usable")
            a = r["men"]["P01"]["asset"]
            e = index[a]
            put = []
            for fam in fams:
                sink, cat, any1, any2, none, field, lead, after, _ = TIMED[fam]
                if not (cat == e["cat"] and L.match(a, any1, any2, none)) or L.fixed_out(fix, a, fam):
                    continue
                # (PackTimed's time after the start, which an "in" passes through as well)
                if e["len"] - max(0.0, s - lead / HZ) < after:
                    continue
                fix["in"].setdefault(a, {})[fam] = int(round(s * HZ))
                put.append(fam)
            if not put:
                sys.exit("catalog_apply: %s - no %s family takes it at %.2f s" % (cap, kind, s))
            note(a + " +" + "/".join(put), "%s at %.2f s: %s" % (kind, s, rr["use"][:100]), tally)


def mirror_list():
    """Tools/Anim/catch_mirror.txt: the catch captures (catalog names, the one man P01) whose mirrored copies are imported."""
    return [x.strip() for x in open(CATCH_MIRROR, encoding="utf-8") if x.strip() and not x.startswith("#")]


def batch5(fix, caps, index, note):
    """Corrections batch 5: more catches of a ball over the shoulder (CURATED5) as batch 4, then the mirrored copies of the
    captures catch_mirror.txt names, each into its original's catch families at its original's frame (the reflection keeps
    the timing). Returns the pack_index.json records it added."""
    for cap, s in CURATED5["catch"].items():
        r, rr = need2(caps, cap, lambda x: x.get("verdict") == "usable", "usable")
        a = r["men"]["P01"]["asset"]
        e = index[a]
        put = []
        for fam in CURATED5["fams"].get(cap) or CATCH_FAMS[:-1]:
            sink, cat, any1, any2, none, field, lead, after, _ = TIMED[fam]
            if cap not in CURATED5["fams"] and not (cat == e["cat"] and L.match(a, any1, any2, none)) or L.fixed_out(fix, a, fam):
                continue
            if e["len"] - max(0.0, s - lead / HZ) < after:
                continue
            fix["in"].setdefault(a, {})[fam] = int(round(s * HZ))
            put.append(fam)
        if not put:
            sys.exit("catalog_apply: %s - no catch family takes it at %.2f s" % (cap, s))
        if cap in CURATED5["class"]:
            fix["class"][a] = CURATED5["class"][cap]
        note(a + " +" + "/".join(put), "catch at %.2f s: %s" % (s, rr["use"][:100]), "b5: catch in")
    # the mirrors: the original's families as the loaders fill them now (its name, its "in"), at the same frame
    members = L.timed_members(index, fix)
    added = 0
    for cap in mirror_list():
        a = "A_TAG_Pack_" + cap + "__P01"
        m = a + "_MIR"
        if a not in index:
            sys.exit("catalog_apply: catch_mirror.txt names %s - not in the pack index" % cap)
        rec = dict(index[a], mirror=1, mirror_of=a)
        rec.pop("release_rev", None)
        if index.get(m) != rec:
            index[m] = rec
            added += 1
        put = []
        for fam in CATCH_FAMS:
            if a in members.get(fam, {}):
                fix["in"].setdefault(m, {})[fam] = int(round(members[fam][a] * HZ)) + TIMED[fam][6]
                put.append(fam)
        if not put:
            sys.exit("catalog_apply: catch_mirror.txt names %s - its original is in no catch family" % cap)
        for k in ("class", "window"):
            if a in fix.get(k, {}):
                fix[k][m] = fix[k][a]
        note(m + " +" + "/".join(put), "mirror of %s (caught over the other shoulder)" % cap, "b5: catch mirror in")
    return added


def write_tables3(fix, index):
    """Batch 3's table rows: gangs and reach tackles re-measured round the review's ball man, the dive tackles added as
    pairs, strips re-measured with the review's carrier (the catalog's joint cache)."""
    import pack_role_check as R
    changed = []
    cat = lambda a: index.get(a, {}).get("cat", "Tackles")
    capname = lambda a: re.sub(r"^A_TAG_Pack_|__P0\d.*$", "", a)
    # gangs
    gangs = json.load(open(os.path.join(PACK, "pack_gangs.json")))
    n = 0
    for i, g in enumerate(gangs):
        cap = capname(g["C"])
        want = CURATED3["gang_carrier"].get(cap)
        if not want or g["C"].endswith("__" + want):
            continue
        men = sorted({g["C"], g["T"], g["A"]})
        c = next(x for x in men if x.endswith("__" + want))
        x, y = [m for m in men if m != c]
        geo = gang_geom(c, x, y)
        if geo is None:
            print("  gang %s: no tackler reaches %s - left as it was" % (cap, want))
            continue
        q = {k: v for k, v in g.items() if k != "RoleBad"}
        q.update(geo)
        q["C"] = c
        z = R.cminz(c, cat(c))
        if z is not None:
            q["CMinZ"] = z
        q["Roles"] = "reviewed"
        gangs[i] = q
        n += 1
    if n:
        json.dump(gangs, open(os.path.join(PACK, "pack_gangs.json"), "w"), indent=0)
        changed.append("pack_gangs.json (%d re-roled)" % n)
    # pairs: the reach tackles re-roled, the dive tackles added
    pairs = json.load(open(os.path.join(PACK, "pack_pairs.json")))
    n = 0
    lie = lambda k: (0.70, 0.90) if k == "Dive" else (1.05, 0.45) if k == "Over" else (0.45, 1.05)
    for i, p in enumerate(pairs):
        cap = capname(p["C"])
        roles = CURATED3["pair_roles"].get(cap)
        if not roles:
            continue
        cm, tm = roles
        c = re.sub(r"__P0\d$", "__" + cm, p["C"])
        if tm is None:
            others = {re.sub(r"__P0\d$", "__" + m, p["C"]): None for m in ("P01", "P02", "P03") if m != cm}
            others = {a: cache_man(a)[0] for a in others if os.path.exists(os.path.join(CACHE, a + ".npz"))}
            fr = {a: f for a, f in first_reach(cache_man(c)[0], others).items() if f is not None}
            if not fr:
                continue
            t = min(fr, key=fr.get)
        else:
            t = re.sub(r"__P0\d$", "__" + tm, p["C"])
        if p["C"] == c and p["T"] == t and p.get("Roles") == "reviewed" and "RoleBad" not in p:
            continue
        geo = pair_geom(c, t)
        if not geo:
            print("  pair %s: %s never within 0.9 m of %s - left as it was" % (cap, t[-3:], c[-3:]))
            continue
        q = {k: v for k, v in p.items() if k != "RoleBad"}
        q.update(geo)
        q["C"], q["T"] = c, t
        q["TLie"], q["CLie"] = lie(q["Kind"])
        z = R.cminz(c, cat(c))
        if z is not None:
            q["CMinZ"] = z
        q["Roles"] = "reviewed"
        pairs[i] = q
        n += 1
    have = {p["C"] for p in pairs}
    for cap, (cm, tm) in CURATED3["pair_dive_add"].items():
        c, t = "A_TAG_Pack_%s__%s" % (cap, cm), "A_TAG_Pack_%s__%s" % (cap, tm)
        if c in have:
            continue
        geo = pair_geom(c, t)
        if not geo:
            print("  dive tackle %s: no contact - not added" % cap)
            continue
        q = {"T": t, "C": c}
        q.update(geo)
        q["Kind"] = "Dive"
        q["TLie"], q["CLie"] = lie("Dive")
        z = R.cminz(c, cat(c))
        if z is not None:
            q["CMinZ"] = z
        q["Roles"] = "reviewed"
        q["Src"] = "catalog"
        pairs.append(q)
        n += 1
    if n:
        json.dump(pairs, open(os.path.join(PACK, "pack_pairs.json"), "w"), indent=0)
        changed.append("pack_pairs.json (%d re-roled / added)" % n)
    # strips
    T = json.load(open(os.path.join(PACK, "pack_turnovers.json")))
    n = 0
    for i, s in enumerate(T.get("strips", [])):
        want = CURATED3["strip_carrier"].get(s["Name"])
        if not want or (s["C"].endswith("__" + want) and s.get("Roles") == "reviewed"):
            continue
        c = s["C"] if s["C"].endswith("__" + want) else s["T"]
        t = s["T"] if c == s["C"] else s["C"]
        q = {k: v for k, v in s.items() if k != "RoleBad"}
        q.update(strip_geom(c, t))
        q["C"], q["T"] = c, t
        q["Roles"] = "reviewed"
        T["strips"][i] = q
        n += 1
    if n:
        json.dump(T, open(os.path.join(PACK, "pack_turnovers.json"), "w"), indent=0)
        changed.append("pack_turnovers.json (%d strips re-roled)" % n)
    return changed


def write_tables(fix, index, mirrors_added=0):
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
    if n or mirrors_added:
        json.dump(index, open(os.path.join(PACK, "pack_index.json"), "w"), separators=(",", ":"))
        changed.append("pack_index.json (%d releases, %d mirror records)" % (n, mirrors_added))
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
    # (batch 2) the reach tackles whose tackler is P03, re-measured with him; the dive tackles filed by bearing
    n2 = 0
    for i, row in enumerate(pairs):
        cap = re.sub(r"^A_TAG_Pack_|__P0\d.*$", "", row["C"])
        tm = CURATED2["pair_tackler"].get(cap)
        if tm and not row["T"].endswith("__" + tm):
            g = pair_geom(row["C"], re.sub(r"__P0\d$", "__" + tm, row["T"]))
            if g:
                q = dict(row)
                q.update(g)
                q["T"] = re.sub(r"__P0\d$", "__" + tm, row["T"])
                q["TLie"], q["CLie"] = (0.70, 0.90) if q["Kind"] == "Dive" else (1.05, 0.45) if q["Kind"] == "Over" else (0.45, 1.05)
                import pack_role_check as R
                z = R.cminz(q["C"])
                if z is not None:
                    q["CMinZ"] = z
                q["Roles"] = "reviewed"
                pairs[i] = q
                n2 += 1
        if cap in CURATED2["pair_dive"] and pairs[i]["Kind"] != "Dive":
            pairs[i] = dict(pairs[i], Kind="Dive", TLie=0.70, CLie=0.90)
            n2 += 1
    n += n2
    if n:
        json.dump(pairs, open(os.path.join(PACK, "pack_pairs.json"), "w"), indent=0)
        changed.append("pack_pairs.json (%d swapped / re-measured)" % n)
    # pack_handoffs.json: the bootleg's side; the rows whose quarterback is the other man, re-measured with him
    rows = json.load(open(os.path.join(PACK, "pack_handoffs.json")))
    n = 0
    fake = dict(CURATED["handoff_fake"], **CURATED2["handoff_fake"])
    for row in rows:
        f = fake.get(row["Name"])
        if f is not None and row.get("Fake") != f:
            row["Fake"] = f
            n += 1
        qm = CURATED2["handoff_qb"].get(row["Name"])
        if qm and not row["Q"].endswith("__" + qm):
            row["Q"], row["B"] = row["B"], row["Q"]
            g = handoff_geom(row["Q"], row["B"])
            g.pop("_pafake")
            row.update(g)
            row["Roles"] = "reviewed"
            n += 1
    if n:
        json.dump(rows, open(os.path.join(PACK, "pack_handoffs.json"), "w"), indent=0)
        changed.append("pack_handoffs.json (%d)" % n)
    rows = json.load(open(os.path.join(PACK, "pack_pafakes.json")))
    n = 0
    for row in rows:
        qm = CURATED2["pafake_qb"].get(row["Name"])
        if qm and not row["Q"].endswith("__" + qm):
            row["Q"], row["B"] = row["B"], row["Q"]
            # (pack_pafakes.py's moment: the hands nearest the other man's chest, not the handoff's refined contact)
            row.update(handoff_geom(row["Q"], row["B"])["_pafake"])
            row["Roles"] = "reviewed"
            n += 1
    if n:
        json.dump(rows, open(os.path.join(PACK, "pack_pafakes.json"), "w"), indent=0)
        changed.append("pack_pafakes.json (%d)" % n)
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
    changed += write_tables3(fix, index)
    print("written:", ", ".join(changed) if changed else "nothing (already applied)")


_CAT = None


def load_catalog_cached():
    global _CAT
    if _CAT is None:
        _CAT = load_catalog()
    return _CAT


if __name__ == "__main__":
    main()
