# Animation inventory: action state -> captures, selection, procedural layers, measured

The arm sweep's map of what plays on screen (passes 1-5, 27-28 Nov). Measured with `Tools/Realism/arm_audit.py` over
`-TagHlFull` telemetry of four games, seeds 7 / 11 / 29 / 41 (5-minute quarters; `armset.ps1` pattern: `-TagWeatherSeed=N
-TagPackSeed=N -TagWeather=0 -TagHome/-TagAway -TagQuarterLen=300 -TagHighlights -TagHlFull -TagHlNoFrames`). Run
`python arm_audit.py OUT.json RUN_DIR...`; the tables print by sim category, by playing capture family, and per event
(throw / catch / drop / pbu / int) with the worst ten throws and catches to film (`-TagThrowCam -TagCatchCam -TagHlCamOnly`).

Abbreviations: **A** = `Source/TAGGridiron/Render/Athlete.cpp`, **R** = `Render/TagRetargetAnimInstance.cpp`,
**D** = `Game/MatchDirector.cpp`. Line numbers as of the pass-2 tree; search the function name if they have moved.

Telemetry columns used (D `HlTelemetry`): `anim` (`mm:` / `one:<clip>@<t>` / `clip:` / `fall:` / `getup:` / `scene:`),
`ahl/ahr` hand off the capture in the chest frame after all layers (cm), `afl/afr` the football layer alone (cm), `ael/aer`
elbow bend the football layer put on (deg), `awl/awr` vs `acl/acr` shown vs captured arm turn rate (deg/s; pop = shown
> captured + 600), `ajit` layer jitter, `lod`, `twl/twr` hand twist about the forearm, `tul/tur` upper arm own twist (deg),
`hws/hwc` head turn rate shown / captured (head pop = +400 deg/s). Log lines: `TAG keytime <ev> #n clip c frame f: in|none
<s> (...) hands N cm, fc F rev R` (the capture's key moment vs the ball's; pass 3: the shown hands to the sim's ball at the
event, and the forecast's time left at it), `TAG forecast play`, `TAG one-shot over before its key`, `TAG contact <clip>`
(each catch capture's measured contact), `TAG walk-up man`, `TAG toss pair`, `TAG catch fit`, `TAG pitch catch`, `TAG referee touchdown signal`, `TAG:
pack batch ...`, `TAG: anim census ...`, `TAG: pack assets ... (from the pack index | in the registry)`.

A/B: `-TagArmSweepOff` = the game before the sweep (all three passes). `-TagWalkUpAvoid` = the pass-2 walk-up avoidance profile (left off).
Pass 3: `-TagNoWalkPlan` (no walk-up lanes / waits), `-TagNoCatchSeat` (no catch seat), `-TagContactMark` (catch contacts searched
from the index's mark only), `-TagMeshCam` (film: the run exchange close), `-TagCloseCamScale=` (film: closer throw / catch / mesh shots).

## The library (where the captures come from)

| What | Where | Notes |
|---|---|---|
| Pack index (12482 captures: `cat` folder, len, `release` / `contact` / `hands_up` frames, speeds) | `Content/TAG/AnimH/Pack/pack_index.json`, `FAthleteAssets::LoadPackIndex` A:~670 | the cooked registry keeps only tagged sequences: in a cooked build `PackAssets` (A:603) lists categories from the index |
| Timed families (throws, catches, drops, kicks, tackled, tacklers, moves...) | `SelectPack` A:1070, `PackTimed` A:~680 | pass 2: every capture of a family (no Max x scale draw) |
| Tackle pairs / gangs / turnovers / doubles / handoffs / PA fakes | `pack_pairs.json`, `pack_gangs.json`, `pack_turnovers.json`, `pack_dbl.json`, `pack_handoffs.json`, `pack_pafakes.json` | pairs uncapped in pass 2 |
| Flavour families (celebrations, post-play idles, stances, get-ups, injuries, breakdowns) | `PackFamily` | a fresh draw each quarter (`ReseedPack` A:1231), skipped when there is no room beside the draw in play |
| Load order and memory | `ReseedPack` / `LoadNextPackChunk` A:1360 | plays first and whole (the essential share, loads down to 250 MB free); flavour after, to the 1500 MB floor (`-TagMemFloorMB=`) |

Measured (pass 2): editor `-game` loads the whole essential share every game (2304 captures, 863-867 MB of uncooked clips,
~0.38 MB each incl. pairs' long clips) and 2304-2304 of 2538-2664 queued; the packaged game loads 2727 of 2727 in 5 s,
96 MB (0.03 MB a capture). Before pass 1 the editor loaded 48 of ~1240 and every later quarter nothing.
Census (editor): `/Game/TAG/AnimH/Pack` 2555 sequences 641 MB; **`/Game/Characters/UEFN_Mannequin/Animations` 733
sequences 320 MB** - pulled in by every hero MM database's hard reference to the UEFN normalization set
`PSN_Dense_All`, which references the UEFN sample databases and their clips (editor only; not in the cooked census).

## Action states

| State | Captures | Selection (file:line) | Fallback when none fits | Procedural layers on top (limits) | Measured (pass 2, four games) |
|---|---|---|---|---|---|
| Stances (pre-snap) | keyed `A_TAG_Stance*`, pack `PackStances` by position | A Drive stance branch; `PackFamily` PrePlay rules A:~1090 | keyed loop | look 0.85; foot lock | presnap code hand 0.0 cm p95, head pop 0.9 % |
| Pre-snap motion / shifts / huddle break | none wired (pack has `DLShift_3pt_*`, `*break_huddle*`) | excluded from stance families (`StanceNone`) because those loop as idles and these travel | motion matching walk | AvoidOthers 66 cm / 0.8 s; pass 3: walk-up plan (D `PlanWalkUp`, applied in `SyncPlay`): each walker, line first, gets a wait (<= 1.5 s, inside the walk's own time) and a lane (his path bowed <= 90 cm / a sixth of its length to one side, nothing at the ends) chosen so no two paths are inside 1.1 m at once; render only, sim spots at the snap unchanged | see the pass-3 table |
| QB drop (UC / gun / pistol) | keyed drops, `PackDropsUC/SG` | A Drive QB branch | keyed drop; pistol uses the gun drop | none since pass 1 (QB_/InPocket/Scramble clips count as ball clips: A `bCarryClipIs`) | QB code hand 0.0 cm (was 11.7) |
| Pocket | `QBPocket` loop, `MG_QB_InPocket_Walk/Jog D1-D8`, scramble/run | A Drive pocket branch by speed and direction | MM | none (as above) | |
| Throws (set / quick / deep / roll R / roll L / touch / sidearm / fade) | `PackThrows*`, keyed `A_TAG_QB_Throw*` | windup at `pendingThrow` -> `PlayThrowTimed`; released on the capture's own measured release (`ThrowReleaseMeasure`: throwing hand's fastest frame, used where the index mark is within 0.15 s of it); `AlignKey` 0.7-1.4. Pass 5: the capture is now actually played - before, the keyed `A_TAG_QB_Throw` was on screen for every pass (Drive started it on the sim's "throw" and the timed capture was never handed to the body) | keyed throw from 7 frames before release (`-TagOldThrow`: the pass-4 display) | none | see the pass-5 table |
| Throw-away | the set throw, timed (pass 1) | D:6380 `bWindAway` | | none | |
| Shovel | `PackShovelSet/Move` | `PlayShovelTimed` A:4183 | quick throw | none | |
| Pump fake | `PackPumpFakes` | `PlayPumpFake` A:4199 | | none | |
| Handoff / play fake (incl. pistol: 22 handoffs, 15 PA in the tables) | two-man `RepHandoffs`, `RepPaFakes` | `PlayRepHandoffFit` A:4744 by geometry, `PlayRepPaFake` A:4849 | keyed handoff | pair spacing, ball handover 0.17 s | code hand 0 |
| Toss / pitch | pass 3: the pack's eight two-man tosses (`pack_tosses.json` from `Tools/Art/pack_tosses.py`: release = QB hand fastest, catch = back's hands together and slowest) | D toss block -> `AAthlete::PlayRepToss` (side of the toss from the sim's mesh direction, gun / under center, the back's place around the QB); QB keyed on the release (`Mh.T`), back on `tossT0 + tossDur` | keyed `QB_Pitch` + `PlayPitchCatch` (pass 2) when no pair fits | none | 10 of 10 forced tosses on a pair, release 17 ms off the sim's |
| Spike (clock) | none: the pack's `PrePlay_SpikeBall_QB_*` travel 7 m at 4-6 m/s (a QB running in and spiking), `Generic_SpikeBall` is a celebration | sim ends the play at the snap | snap one-shot | | not wired (no fitting capture) |
| Catches (in stride, over shoulder, back shoulder, high, low, comeback, sideline toe drag, spectacular) | `PackCatchStride/High/Low/OverShoulder/Sideline/Stand/Comeback/Spectacular` (pass 2: 64/57/31/23/3/76/21 + 14 spectacular) | pass 3: from the release forecast (`Ball::fcFate/fcBy/fcAt/fcZ/fcT/fcCont/fcDive`, D forecast block): started up to 0.9 s out (dive 0.3, INT 0.6), re-picked on an `fcRev` change; `PlayCatch` -> `BestCatchFit` by gait, approach angle, named height (+ the measured contact hand's height / reach when grossly off), run-in lead; warp (`AlignKey` 0.7-1.4) onto `fcT`, handed to the ball's own approach over the last 0.5 s by at most 0.12 s; contact frames measured per capture (`CatchContactT`: hands together and slowest at the named height) | keyed catch from its hands frame (catch event, CatchIn 0) | catch seat (pass 3, A `Drive`): the body eased <= 70 cm over the last 0.5 s so the capture's contact hands meet the ball; reach IK only over a catch capture, capped 10 cm; look 0.35 over captures; carry tuck after the tail (key + 0.35 s, held while the ball is still coming) | see the pass-3 table |
| Drops | `PackCatchDrops` | pass 3: forecast fate 2 (or the receiver on a forecast breakup / INT) -> `PlayDrop` fitted like a catch (`BestCatchFit`), counted a catch attempt (not cut for lag) | | no reach over it (pass 2) | see the pass-3 table |
| Breakups (receiver / defender) | receiver: drop capture (pass 1); defender: `PackSwat*` | forecast fate 3 -> `PlayBallDefense`, keyed on the swat's measured contact (pass 3 `SwatContactT`: reaching hand at full stretch; the index's mark was 0.1 s into some swats) | | none | see the pass-3 table |
| Interceptions | two-man `PackInts` / `PackIntCatch` | fate 4 -> `PlayIntPair` A:4391 | own INT catch timed | none | |
| Dive / layout catch | `PackCatchDive` | `PlayDiveAttempt` A:4274 (fate dive, 0.3 s) | keyed dive | | |
| Loose ball / scoop / strip | `PackLooseDives`, low catch, `PackStrips` | `PlayLooseDive` A:4299 | | | |
| Kick catch | `PackKickCatchStand/Run` | D kick catch prime + `AlignKey` | | | |
| Ball carrier | MM `_BC_` loops, cover-up `MG_BC_Coverball_*` | Drive carrier refresh | MM non-BC with carry tuck | carry tuck on non-ball clips only | code hand 1.2 / 7.7 p95 (was 2.0 / 13.4) |
| Carrier moves (juke, spin, truck, stiff arm, hurdle) | keyed + `PackJukes/Spins/Trucks/StiffArms/Hurdles` | Drive move branch | keyed | lean halved | family pops 0.7 % (was 3.1 %), slide 8.0 cm/s |
| Pass-pro stand-off / run blocks / walks | `RepLoops`, `BlockWalks`, `PackEngageOff/Def`, keyed block loops | Drive block branch | keyed loops | reach capped 10 cm | block family >tol 0.5 %, pops 1.7 % |
| Rush wins / holds / moves | two-man `RepWins/BigWins/Holds`, `PackRushWinsL/R`, `PackBeatenL/R` | shed event -> `PlayRepWin` A:4650 (pass 2: only when the shed goes left - every two-man win beats the blocker to the rusher's left), else `PlayRushMove` + `PlayBeaten` | keyed moves | none | rush family slide 1.16 cm/s; foot-slide events in rush captures 93 -> 72 |
| Tackles / falls / pile-on | `PackPairs`, `PackGangs`, `PackTacklers`, `PileOn` | D tackle events, `TickFall` A:1449 | keyed tackles | impact springs, keep-out when down | tackle family >tol 0.05 % |
| Get-ups / help-ups | keyed + `PackGetUps`, help-up scene | `StartGetUp` A:4458, D `TickHelpUp` | ragdoll -> get-up | pass 2: scenes count as captures that own the arms (no tuck over a help-up) | family over tolerance 0 % (was 19 %) |
| Celebrations | keyed `Celebrate_*`, `PackCelebrations`, turnover sets | D `CelebPick` | keyed | carry tuck on a ball-holding celebration | family >tol 4.6 % (was 7.1 %): the worst left, see gaps |
| Kicks / punts / holds / snaps | `PackKickoffs/FieldGoals/Punts`, FG / punt scenes | D kick code, `BeginScene` | keyed | scenes own their arms (pass 2) | family >tol 0.01 % (was 0.5 %) |
| Officials | pass 3: the pack's referee loops `MG_Ref_D<n>_<Jog/Run/Sprint>` (directions measured from each clip's root motion: D1 forward, D2 forward-right, D3 left, D4 back-right, D5 back; Jog D1-D3, Run D1-D5, Sprint D1/D4/D5) by speed (sprint > 6.5 m/s, run > 4.4) and the nearest direction, rate 0.7-1.4; `Ref_Touchdown_Signal` (pass 2) | A `Drive` officials branch (`bOfficialBody`) | MM below 1.5 m/s | look at the ball | |
| Sideline / bench | celebrations loops, idles, stadium pack | `SidelineCheer` A:5228 | | URO on (sideline/stadium only) | |

## Procedural layers (R `Evaluate`: Football -> Orient -> Stride -> Lean -> Crossfade -> Impact -> Feet -> KeepOut -> Twist)

| Layer | Where | Limits now |
|---|---|---|
| Carry tuck / two-hand secure | R `ApplyFootballLayer` R:775, eased A `Ease(CarryA` A:~6804 | off over ball clips (BC_, QB_, InPocket, Scramble, Coverball), over any capture from its first frame, over scenes |
| Reach (catch, wrap, block hands) | R:~840 | pass 4: <= 6 cm from the capture's hands, solved in the capture's own elbow plane (the pole is the capture's elbow off the shoulder-hand line); the catch reach only over a catch capture |
| Throw arm IK | R:~790 | off whenever the keyed throw exists (always) |
| Head look | R:~880 | weight 0.85, 0.35 while a capture owns the arms |
| Lean / orient / stride | R `ApplyLean` R:975 etc. | unchanged |
| Foot lock | R `ApplyFeet` R:1123 | unchanged |
| Keep-out | R `ApplyKeepOut` R:1225 | down men only |
| Twist helpers | R `ApplyTwist` R:444 | measured: hand twist past 120 deg < 1 % of frames in any state, frame-to-frame flips 0-0.76 % (drops) - no candy-wrap pops |
| AvoidOthers | A `AvoidOthers` A:5423 | 66 cm / 0.8 s / 45 cm / 160 cm/s (the walk-up profile behind `-TagWalkUpAvoid`) |

## Known gaps (what the pack does not have, or what is not wired)

- Not in the pack: a one-man throw-away, an across-the-body throw, officials spotting / picking up the ball, a clock spike.
- Wired nowhere yet: pre-snap shifts (`Preplay_19_DLShift_*`), huddle breaks, the play-action tosses
  (`Split_Pro_3pt_Quick_Toss_*_PA_Dropback`, `*_Toss_*_PA_Setup_*`: left out of `pack_tosses.json`).
- Catch keys (pass 3): measured per capture (`CatchContactT`), at the named height over the whole clip; a few captures have
  no frame at their named height with the hands together (`Catch_Run_135_Chest_FingerTip`: found 0.33 s in, 83 cm out) and
  are keyed on a reach rather than the catch.
- Breakups: 8 of 10 `pbu` events still find the defender on locomotion - the breakups the forecast names are timed (swat
  keys 128 / 187 ms mean / p95, two measured), the rest are tips the forecast did not see coming (at-the-ball revisions).
- Interceptions (n = 3 a set) and tipped balls: a catch the forecast revised "at the ball" has no run-in left; the catcher
  is on locomotion when the ball arrives.
- Post-whistle overlaps are untouched by the walk-up plan (14-15 a set, 5-7 hard): the men jog to the ball / huddle
  (`TickPostJog`) on straight lines.
- The UEFN normalization-set chain (320 MB in the editor census, 733 sequences): pass 3 re-pointed all 169 hero `PSD_*`
  databases to a TAG set of their own (`PSN_TAGH_All`, the census then had no UEFN clips) and played the four audit games:
  locomotion got a little worse on every measure (motion-matching frames' capture deviation 8.50 -> 8.57 cm, skate median
  0.454 -> 0.481 m/s, skating over 1 m/s 26.7 -> 28.0 % of frames, travel-angle p90 71.9 -> 72.6 deg; 0.8 M frames a
  side). Reverted (the databases restored from the backup, the set deleted): the 320 MB stays an editor-only cost.
- Game flow: the clock between plays follows on-screen time (real clock), so presentation changes can move where a
  quarter ends and the plays after it (seed 7 in pass 2: one more play before the end of Q1). Per-play sim results match.

## Catches, final (pass 2 vs pass 1, four games, 90 catches)

| Measure | Before pass 1 | After pass 1 | After pass 2 |
|---|---|---|---|
| catches with no timed capture (no key) | 78 % | 11 % | 2 % |
| catch-window frames on locomotion | 35 % | 26 % | 7 % |
| hands-on-ball vs the ball, mean / p95 / max | 46 / 170 / 174 ms (keyed only) | 43 / 146 / 174 ms | 28 / 137 / 240 ms; 81 of 88 within 66 ms |
| code hand, mean of each catch's worst frame | 64 cm | 15 cm | 10.6 cm |
| code elbow, same | 72 deg | 30 deg | 25 deg |
| catches over tolerance (15 cm / 25 deg) | 86 | 53 | 50 |
| arm-pop frames in catch windows | 18.3 % | 6.3 % | 7.0 % |
| head pops in catch windows | - | - | 5.3 % |

The seven catches still 0.1-0.24 s off are one-handed / reach-behind / way-in-front / toe-drag captures whose index
`release` frame is not the hands-on-ball frame. Catches over tolerance are mostly the 10 cm reach bending the elbow
25-45 deg in the last 0.2 s: a capture whose hands are 10-30 cm off the ball. Next: contact frames measured from the
captures (hand nearest the ball's path) instead of `release`, and a wider catch draw.

## Pass 3 (forecast-timed catches, measured contacts, walk-up plan, tosses, officials)

Four games as above, 100 catches a set. Before = this tree with the pass-2 code (`p3B`, the sim's release forecast in, the
digest re-blessed); after = the final pass-3 code (`p3S`: catch seat off, which is the default). Telemetry
`%LOCALAPPDATA%/TAGAnim/p3B_*`, `p3S_*`; audits `Saved/ArmSweep/pass3/audit_before.*`, `audit_after_final_noseat.*`
(and the intermediate rounds `audit_after1..5`).

| Measure | Before (p3B) | After (p3S) | Note |
|---|---|---|---|
| catch key vs ball, mean / p95 / max | 24 / 75 / 244 ms | 21 / 46 / 201 ms | p95 under 66 ms; the max is one forecast revised at the roll 0.17 s out |
| catches with no timed capture | 8 % | 6 % | the rest: "at the ball" revisions, tipped balls |
| catches over tolerance (15 cm / 25 deg) | 46 of 100 | 21 of 100 | kick catches 1 -> 0 of 25 |
| shown hands to the sim's ball at the catch, p50 / p90 | 46 / 113 cm (p3A2) | 39 / 76 cm | 32 / 67 cm with `-TagCatchSeat` (but 34 over tolerance) |
| catch-window arm pops | 6.18 % | 4.86 % | |
| drop-window pops | 9.09 % | 2.27 % | n = 2 drops a set |
| breakup-window pops | 4.04 % | 3.54 % | |
| celebrations over tolerance | 4.89 % | 0.20 % | celebrations count as ball clips (no carry tuck over them) |
| pre-snap overlaps (all / hard) | 28 / 13 | 8 / 7 | the walk-up plan; it never ran before p3A5 (the sim counts the walk-up as live) |
| post-whistle overlaps | 15 / 5 | 15 / 5 | untouched |
| foot-slide events | 527 | 529 | |
| tosses on a two-man capture | 0 (keyed pitch + back's pitch catch) | 10 of 10 forced tosses | release 17 ms off the sim's |

Hands on the ball, filmed (seed 11 at 1920x1080, `-TagCloseCamScale=0.5 -TagMeshCam`; sheets and frames in
`Saved/ArmSweep/pass3/films`): a two-hand waist catch has the ball between both palms, fingers round it, on its frame; the
carry after it is tucked at the chest. A behind-the-body one-hander (`Catch_Run_Chest_135_TurnUp_FaceUp_BehindOneHand`)
reached up and away while the ball came in at his hip, 116 cm from the hands, and the hand gathered it four frames later
(the fit has no left / right: the pack's one-handers are not mirrored to the ball's side). At half distance the throw and
mesh shots are inside the linemen and the quarterback fills the frame - the grip at the release and the handoff could not
be judged from them (0.8 would be the scale to use). No finger poses or ball seats were changed.

What did not work and is left off: the catch seat (`-TagCatchSeat`: hands 7-9 cm nearer the ball but 34 catches over
tolerance and 152 arm pops: the body moved under the reach); fitting catches by the measured contact height alone (15 of
100 chest-high balls went to an above-the-head leap); the window from the index mark for named captures (a leap's
"catch" came out on its landing).

## Pass 4 (contest swats, capture-plane reach, one-hand side, release seat, post-whistle and walk-up separation)

Four games as above. Before = HEAD 8de3681 (`p4B`); after = the final pass-4 code (`p4A3`). Audits
`Saved/ArmSweep/pass4/audit_before.*`, `audit_after_final.*` (rounds `audit_after1/2`); films `Saved/ArmSweep/pass4/films`.

| Measure | Before (p4B) | After (p4A3) | n |
|---|---|---|---|
| breakups with no timed capture | 80 % | 50 % | 10 pbu a set |
| breakup-window frames on no capture | 33 % | 14 % | 198 frames |
| breakup key vs ball, mean / p95 | 128 / 187 ms (2 measured) | 100 / 223 ms (5 measured) | |
| breakup-window arm pops | 5.05 % | 2.53 % | |
| batted balls with a capture | 0 of 3 | 1 of 3 | 3 |
| interceptions: no key / key err mean / p95 | 1 of 3 / 152 / 273 ms | 1 of 3 / 68 / 113 ms | 3 (same plays) |
| catches over tolerance | 28 | 4 | 100 |
| catch key vs ball, mean / p95 / max | 28 / 96 / 424 ms | 17 / 37 / 86 ms | 100 |
| catch code hand mean / p95, elbow mean / p95 | 10.2 / 18.9 cm, 20.8 / 45.8 deg | 5.7 / 6.2 cm, 12.3 / 24.0 deg | 100 |
| catch arm pops (events / window %) | 132 / 5.36 % | 42 / 1.77 % | |
| one-handers / reaches picked for the ball's side | (not logged) | 18 of 19 side-specific picks | |
| shown hands to the sim ball at a pass catch, p50 / p90 | 46 / 82 cm | 49 / 94 cm | 70 / 69 (worse: see below) |
| overlaps pre-snap / post-whistle / live (all / hard) | 9/4, 24/10, 4/4 | 4/2, 3/2, 2/1 | |
| foot-slide events (live / post / pre-snap) | 371 / 66 / 84 | 378 / 53 / 85 | |

Changes: the defender whose path comes nearest the ball's flight (inside 1.2 yd, 2 yd on a contested catch) goes into a
timed swat from 0.6 s out on any pass forecast caught, dropped or untouched (D forecast block, `TAG forecast contest`);
swats are not cut for lag before the ball (`bOneShotDrop`); the catch reach is solved in the capture's own elbow plane
and capped at 6 cm (R); catch fit has a ball-side term for one-handers / reaches (`ContactHand.X`, + right) and avoids
captures whose run-in the 0.7x warp cannot stretch to and those whose measured contact is over 1 s from the index mark;
the post-whistle walks and the walk-up keep 75 cm apart (render only; `-TagNoPostSep`, `-TagNoWalkPlan`).

Throws, filmed close (`-TagThrowCam -TagCloseCamScale=0.8`, 1080p): one or two frames after the ball leaves, it is 30-50 cm
above a hand already coming forward, on every throw filmed. Tried and taken out (no visible change on film): easing the
ball onto its flight over 0.3 s instead of 0.15 s, drawing the held ball one frame of the hand's motion ahead (the pose
read is a frame old), keying the throw 2 frames earlier. Still open. Handoffs filmed (`-TagMeshCam`): the ball sits at the
back's belly under the quarterback's hand through the exchange.

What the sim would need to expose for the rest: the breakup roll of a contested catch at the release (it is rolled at the
ball; `fcCont` says a defender is there but not which or whether), a batted-ball roll at the release (rolled when the
ball passes a lineman inside 0.35 s), and tips (a breakup whose ball another man then catches).

## Pass 5 (the throw on screen, defenders from the forecast's second round, clock spike)

### A. The throw release

Measured per throw at the release frame and the frames around it (`-TagHlFull` "TAG throwdiag" lines from the director,
`Tools/Realism/throw_release.py RUN_DIR [--rows]`; the capture's own release measured like the catch contacts,
`ThrowReleaseMeasure`, logged as "TAG throw clip"). The filmed pair, seed 11, 150 s quarters, 15 throws each (before =
`-TagOldThrow` on the same build):

| | before (keyed throw on screen) | after |
|---|---|---|
| clip the body shows while throwing | `A_TAG_QB_Throw` on 200 of 210 throw frames | the timed pack capture on every throw (15 / 15 throws, 14 / 14 catches, the key events' shown clip) |
| hand to ball as shown, last held frame / release / +1 / +2 (median cm) | 52 / 31 / 81 / 137 | 14 / 20 / 92 / 176 |
| ball above the hand, same frames (median cm) | 20 / 25 / 45 / 55 | -6 / 7 / 28 / 36 |
| sim launch point to the shown hand at the release (median cm) | 108 (61 cm above the hand) | 72 (4 cm below it) |
| capture clock past its key at the release (median) | 0.011 s | 0.016 s |

The cause: the passer's capture was never on screen. The sim turns the passer to "throw" as the windup starts; Drive
started the keyed `A_TAG_QB_Throw` on that change; the director's `PlayThrowTimed` set the timed pack throw as the one-shot
the same frame, and from then on Drive's throw branch only advanced that one-shot's clock and returned - nothing ever played
it. Every pass showed the same keyed throw, its hand ~1.7 m up at the sim's release, while the sim's ball left from the
body centre 2.05 yd up (`PlaySim::launch`, `z0` 2.05, `fwd` 0). The timing studies of passes 1-4 measured the one-shot's
clock, not the body. (Catches were checked the same way: their timed capture is the shown clip at the event.)

Fixed: the throw branch plays the one-shot (`PlayClip(OneShot, rate, its clock)`), released on the capture's measured
release (its hand's fastest frame, where within 0.15 s of the index mark); the ball's gap from the hand to the sim's flight
closes over half the flight (0.15-0.5 s, eased) instead of 0.15 s. `-TagOldThrow` shows the pass-4 throw for A/B.
What the sim would need for the flight itself to start at the hand: `launch` from the release point - ~0.7 m ahead of the
body centre toward the target, ~0.3 m to the throwing side, ~1.8-1.9 m up (the measured hand-to-launch offset) - rather
than from `q->pos` at 2.05 yd; the render blend then has nothing left to close.

Tried and taken out: drawing the held ball one frame of hand motion ahead (the hand read is not a frame late for the
held ball: the held gap went 28 -> 42 cm); keying the release a frame earlier or later (`-TagThrowKeyShift=`; no change
while the keyed throw was what showed).

### B. Defenders from the forecast's second round

Fourteen games each (seeds 7..151, 5-min quarters, the CPU offenses forced onto sixteen pass calls to raise the sample:
700 throws a set), before = the same build with `-TagFc5Off` (the pass-4 use of the forecast). Counted from the run logs
(`Tools/Realism/ball_plays.py`: an event is "timed" when the man is on a capture with a known moment on the ball):

| | before | after |
|---|---|---|
| breakups with no timed capture | 15 of 33 (45 %) | 14 of 33 (42 %) |
| interceptions with no timed capture | 3 of 21 (14 %) | 4 of 21 (19 %) |
| breakups + interceptions with none | 18 of 54 (3.3 in 10) | 18 of 54 (3.3 in 10) |
| bats with no timed capture | 3 of 13 | 3 of 13 |
| catches with none | 15 of 594 | 13 of 594 |

Not met (target 2 in 10). What the new code does (all fire, none moved the number): the forecast's bat (`fcBatted`) plays
the pack's two DL leaps keyed on the bat (13 a set); the named contesting man (`fcContBy`) goes up for the ball from
0.9 s out (134 a set, 8 of them then made the breakup); the tipped ball's second man (`fc2Fate` 1 / 4) goes into a catch
or an interception catch from 0.45 s out, let go if overturned (18 / 1); a one-man interception from 0.9 s out; swats
and interception catches only from captures whose run-in fits the time left (a short one is asked for again next frame);
defensive linemen the ball goes by inside 0.7 yd in its first 0.4 s get a leap (109 a set, 16 % of throws).
The 18 left in the after set: 11 breakups / interceptions the forecast had as another outcome or another man until the
ball got there ("at the ball" revisions), 5 deflections off engaged linemen on their block captures (the sim's defender
loop lets an engaged lineman play a ball at the line inside 0.4 s; they are not forecast as bats, and the lane leap at
0.7 yd did not catch them - the sim's reach for a lineman is height / 2 + 0.55 yd), 2 tipped / late balls. What the sim
would need: the engaged lineman's deflection forecast with the bats; the at-the-ball breakup roll made at the release
(or a candidate named for every forecast, not only contested catches).

### C. Clock spike

`QB_Set_Spike_Quick_v01` from the snap on a spike play (`AAthlete::PlaySpike`), the ball out of his hand 0.33 s in and
driven into the turf, bouncing until the umpire takes it (director, render only). Checked in a forced-spike game: the
ball leaves the hand at 74 cm, hits the turf in 3 frames and bounces to 1 m (telemetry `bwz`); not filmed close.
The two contested swats that were 0.13 / 0.25 s early: the swat pick now takes only a capture whose run-in fits.

### Filmed versus measured (pass 5)

Filmed at 1080p, close shots at 0.8: 15 throws before and 15 after (seed 11; quick, set, deep and on-the-run captures - no
lob was thrown by the CPU), 20 one-handed / reaching catches (8 in the sheet), 1 breakup swat, 6 contested catches with
the contesting man's swat (3 with him in frame). Sheets in `Saved/ArmSweep/pass5/films`. One-handers: on the three with
the ball side visible the reaching hand is on the ball's side. Swats: one contest swat goes up high over a waist-high ball
(the swat pick does not use the ball's height); two meet the ball across the receiver. Only measured: the bats, the tipped
ball's second man, the interception starts, the lane leaps, the spike.

## Pass 6 (the throw from the hand, the sim's named defender, swats by height, hands up in the lane)

### A. The throw release with the sim's hand launch

The sim's flight now starts at the hand (`Ball::relAt` / `relZ`: 0.7 m toward the target, 0.3 m right, 1.85 m up). Measured
per throw (`throw_release.py`, which now also prints the drawn ball's change of step through the release and the launch
point against the hand in the ball's own frame), seed 11, 150 s quarters, 29 throws analysed of 32 each; before = the same
build with `-TagThrowPeakKey -TagRelBlend=0.5` (pass 5's release frame and blend on the new launch):

| | before | after |
|---|---|---|
| sim launch point to the shown hand at the release (median / p90 cm) | 60 / 117 | 43 / 86 |
| launch above the hand (p90 cm) | 52 | 21 |
| launch ahead of the hand, ball's frame (median / p90 cm) | 12 / 59 | 18 / 59 |
| hand to ball as shown: last held / release / +1 / +2 (median cm) | 12 / 17 / 89 / 178 | 14 / 22 / 89 / 176 |
| drawn step off the sim's step, release->+1 / +1->+2 (median / p90 cm a frame) | 8 / 29, 11 / 30 | 8 / 29, 13 / 30 |
| drawn ball's change of step held->release->+1 / release->+1->+2 (median cm a frame^2) | 65 / 4 | 64 / 4 |

The hand-to-ball gap on the release frame is the held grip plus ~5 cm (the ball centre sits 12-16 cm off the hand bone while
it is held); +1 / +2 are the ball flying on at ~20 m/s while the hand whips down, not a jump - the drawn ball's own step
after the release is the sim's within 4 cm a frame^2. The one real change of pace is the hand's speed handing over to the
flight's on the release frame (64 cm a frame^2), the same before and after.

Changes: the release is now the top of the arm's arc - the hand's highest frame in the 0.1 s up to its fastest
(`ThrowReleaseMeasure` `Rel`; `-TagThrowPeakKey` the pass-5 fastest frame). The set bullets' fastest frame came after the
top, the hand already falling and 35-70 cm ahead of and 35-50 cm under the sim's launch; one to two frames earlier the hand is
at its top (Bulger 0.43 -> 0.37, Tebow 0.43 -> 0.37, Rivers 0.60 -> 0.50, McNabb 0.53 -> 0.50, Eli footup 1.47 -> 1.40; the run,
rollout and Romo captures were already at their top). The hand-to-flight blend is closed over at most 0.3 s (was half the
flight up to 0.5 s; `-TagRelBlend=S`). Filmed (1080p, throw camera at 0.8, seed 11, 16 throws each in
`Saved/ArmSweep/pass6/films/throws_after.jpg` / `throws_before_pass5_release.jpg`): before, the set bullets let the ball go from
a hand at the waist on the follow-through (Tebow x2, Rivers, Bulger); after, it leaves over the shoulder at the top of the
arm. Left-side rollouts (`Rollout_HeadLeft`, 7 of 16) throw across the body with the right hand and the ball leaves forward
from it in every one filmed. Tried and not kept: "within 15 cm of the top over the 0.35 s before" as the release (moved no
capture). Over the after set (14 games, 748 throws): release-frame gap median 18 / p90 35 cm, drawn step off the sim's
8 / 22 cm a frame, launch to hand 50 / 85 cm; left-side rollouts and runs (103 throws) 15 / 26 cm, 12 / 26, 57 / 78 - the
right-hand launch reads the same going left. Throwaways had no release point: the ball was drawn from the sim's launch,
105 cm (median, 9 throws, seed 83) off the hand on the release frame; it now leaves from the hand too (26 cm), but is
pulled onto its flight at 33 cm a frame (median) - the passer is on the keyed throw started at the event, not a capture
timed to it, so his hand is not where the flight starts (still wrong; unverified on film). Shovels: none thrown by the
CPU in any set (the sim keeps its shovel for user throws and shovel routes) - unverified.

### B. Breakups and interceptions from the sim's third round

Fourteen games each, the same forced-pass sets as pass 5 (seeds 7..151, 5-min quarters, sixteen pass calls; 777 throws a
set), before = this build with `-TagFc5Off`. `Tools/Realism/ball_plays.py` (now also printing the lane, the swat heights and
the named man):

| | before (`-TagFc5Off`) | after |
|---|---|---|
| breakups with no timed capture | 8 of 36 | 7 of 36 |
| interceptions with no timed capture | 1 of 15 | 1 of 15 |
| breakups + interceptions with none | 9 of 51 (1.8 in 10) | 8 of 51 (1.6 in 10) |
| bats with none | 0 of 5 | 0 of 5 |
| catches with none | 16 of 590 | 16 of 590 |
| breakup key error mean / p95 | 68 / 204 ms | 59 / 226 ms |

The target (11 of 54 or better) is met by both: most of the gain from pass 5's 18 of 54 is the sim's third round itself
(engaged linemen's hands on the ball forecast with the bats, fewer at-the-ball revisions) - the before set already has it.
What the director adds on top, all firing in the after set: a second defender whose path comes within 1 yd of the flight
goes up for it from 0.6 s out (22 a set; at-the-ball breakups are often the next man, not the contesting one); a lineman's
hand on it in his play or while engaged (`fcBatKind` 2 / `fcBatEngaged`) plays a hands-up capture out of his rush or block,
feet down (9), only a free man's pop-up bat leaves the ground (1); rush moves and two-man rush wins no longer start over
a lineman's play on the ball (`AAthlete::InBallPlay`: an interception at the line met the ball on a rush-win capture); the
contesting man lets go of his swat when, in the last 0.2 s, he is more than 1.5 yd off the ball's point even closing at
8 yd/s (35 a set: 33 of them made no play, 2 then made the breakup on locomotion - the let-go's cost); the sim's named
breakup man (`fcDefBy` with `fcDefPlay` 3 / 4 on a forecast now a catch) goes up from 0.9 s out (7 a set - the sim names
him as the forecast's own breakup / interception man in nearly every case, which the forecast play already starts).
The 8 left: 2 let go short (above), 6 settled at the ball by a man nobody forecast (a revision at fc -0.02 s, an engaged
lineman's deflection not forecast, a linebacker undercutting, one tip 0.8 s early).
Interceptions still met on a swat capture: 4 of 15 (the contesting man's swat, the sim then rolling the pick).

### C. Swats chosen by the ball's height

`PlayBallDefense` takes the ball's height where it is played (`fcZ`, or the flight's height at the contest / second man's
moment) and picks the capture whose reaching hand at its contact frame is nearest it; when the nearest is not yet
startable (its run-in longer than the time left) it waits, taking the nearest that fits from 0.35 s out. Two things kept
it from working, both fixed: the swat families dropped every capture with less than 0.3 s after the index's release - all
the waist and most chest swats (their hand is fastest at the end of the reach) - and the swats' contact frame was found by
"stretch and up", which put a waist swat's moment on the arm coming up after it, 160 cm up. Now the families keep them
(their timing is their own contact frame), the contact is searched near the height the name gives, and the families are
loaded round by height class (a game that ran low on memory stopped loading at 1488-2304 of 2608 captures).
The reaching hand against the ball's height at the swat's contact (every swat start in the set, `ball defense` lines):

| | before | after |
|---|---|---|
| all swats, median / p90 off | 83 / 178 cm (n 266) | 27 / 85 cm (n 281) |
| balls under 110 cm, median / p90 off | 136 / 198 cm (n 96) | 46 / 102 cm (n 103) |

`-TagFc6Off`: the pass-5 swat pick and families.

### D. The lane

A lineman the ball goes by in its first 0.4 s inside 0.7 yd now gets his hands up out of his rush, feet down (the arms-up
shuffle in place set or engaged, the arms-up jog / sprint on the move, `PackDLHandsUp`); the leap only inside 0.3 yd and
for the forecast's free-man bats. After set: leaps on 30 of 777 throws (3.9 %, was 16 % in pass 5's after set - before this
pass every lane man leapt), hands up on 94. `-TagFc6Off`: every lane man leaps (pass 5).

`-TagPlayCam` (film only): the man the director starts on the ball - a swat, bat, hands up, tip, interception, spike -
and the ball both in frame, side on to the flight, backed off with their distance apart; logged as "TAG playcam WHAT"
with its clip and frame (`AMatchDirector::FilmPlay`).

### Filmed versus measured (pass 6)

Filmed (1080p; sheets in `Saved/ArmSweep/pass6/films`):
- throws: 16 before / 16 after at the throw camera 0.8 (job A, above).
- swats / contests with man and ball in frame: 8 (game 7 x5, 41, 127, 11). The reaching hand at the ball's height in 7;
  one is hidden behind the side judge at the sideline. The pass-5 case (a swat far over a low ball) not seen.
- lane: 3 leaps (each a ball inside 0.3 yd going by the hands), 5 hands up feet down (1 in the lane, 4 the forecast's
  hand at the line, engaged linemen putting their arms up out of the block).
- tipped ball's second man: 8 filmed; 3 read as the second man going for and taking the tipped ball, 5 do not - the ball
  drops away from him or is on the turf while he is still in his capture (the tip forecast's 0.45 s start is late and the
  ball's path after a tip is short).
- interceptions from the throw: 8 filmed; 6 meet the ball at the hands (two-man captures, a jump interception, a lineman
  picking it at the line), 2 do not read (a lineman at the line with the ball going past, a revised pick).
- spikes: 3 - ball brought down and driven into the turf at his feet 0.33 s in, bouncing up in front.
Only measured: the swat-height numbers, the let-go, the second contesting man, the named breakup man (7 a set), the bat
kinds, throwaways and left-side throws. Not done: the one-handed catch side with a ball-in-frame camera (job 6).

## Shown-truth tools (usage)

Measured only from what the frame drew: the Ball actor, the visible mesh's hand / pelvis / head bones and the actor in
the `-TagHlFull` telemetry (no new columns were needed). Catches and throws are found in the telemetry itself (the sim
ball's held / air change), so every play of a clip file counts, not only the one its `evNNN.csv` describes. Every tool
takes run folders (`telemetry/` + `run.log`) or telemetry folders, globs allowed, and prints the worst cases with run,
clip, frame and sim time; `--film` adds the `Tools/QA/defects.py` command that re-films that clip, `--rows` every case,
`--json OUT` everything.

    python Tools/Realism/catch_hands.py  "%LOCALAPPDATA%/TAGAnim/p6A_*" [--events-only] [--film]
    python Tools/Realism/ground_glide.py "%LOCALAPPDATA%/TAGAnim/p6A_*" [--min-m 1.0] [--film]
    python Tools/Realism/throw_fit.py    "%LOCALAPPDATA%/TAGAnim/p6A_*" [--film]
    python Tools/Realism/shown_truth.py  RUN [RUN ...]          (the three headline numbers per run and overall)

- `catch_hands.py`: per catch, the drawn ball to each drawn hand on the frame the catch counts (the first held frame)
  and the three after it, the gap's largest one-frame close after the catch (snap), whether the ball passed within 15 cm
  of the pelvis-head line with both hands over 20 cm away from 0.25 s before the catch until it reached a hand (THRU;
  `thru_flight` = flight frames only, the review's measure), one or two hands as drawn and as the capture is named.
- `ground_glide.py`: spans of 6+ frames with the head under 75 cm (or the director's get-up playing) while the drawn
  pelvis moves over 0.8 m/s; travel, the root's travel, duration, speeds, the sim's speed (context), capture at start /
  middle / end. Headline = glides of 2 m or more outside fall / tackle captures (those are listed as fall slides).
  Pop-ups: grounded 4+ frames, head over 140 cm within 8 frames.
- `throw_fit.py`: per throw, the capture on the QB at the release, his drawn pelvis speed over the 0.4 s before it
  started (standing under 1 m/s), the body's travel through the throw, the windup on screen against the capture's own
  (its key from the log, else the clip time at the release) and the run-in never shown.

Wired in, reported only (no band, no budget): `analyze.py` writes `R.shown_truth`, `score.py` prints it under
"reported, not scored", `Tools/QA/defects.py` (the overnight gate's telemetry summary) puts it in defects.json / .md.

Baseline, pass-6 "after" set (`%LOCALAPPDATA%/TAGAnim/p6A_*`, 14 games, 1008 plays, build 9538295):

| measure | value | review (04-visual-evidence) |
|---|---|---|
| catches, ball > 30 cm from both hands at the catch | the review's 6 games: 27.5 % of 160 event-file catches (30.3 % of 211 found in the telemetry); all 14: 28.8 % of 518 | 41 of 155 (26 %) |
| catches through the body before the hands | 6 games: 6 of 160 in flight frames, 22 (13.8 %) counting the frames after the catch; all 14: 79 of 518 (15.3 %), 13 in flight | 6 of 155 (flight) |
| hand gap at the catch, median / p90 / max | 20 / 45 / 151 cm | ~20 / - / 148 cm |
| one-handed as drawn / as named | 16 % / 39 % | - |
| ground glides >= 2 m outside fall captures | 63, 4.5 a game, 21.2 m a game, worst 34.2 m (p6A_71 c012, ground + in-place get-up) | 63, 4.5 a game, worst 23.4 m (ground only) |
| fall-capture slides >= 1 m | 1058 (63 of 3 m or more) | 1035 (60 of 3 m or more) |
| pop-ups from the ground in <= 8 frames | 109, 7.8 a game (28 in live / post play) | ~4 frames on film (B1) |
| standing throws (drawn) on a run / rollout capture | 188 of 407 (46 %) | 117 of 250 (sim speed) |
| same with the review's sim-speed definition | 330 of 698 (47 %) | 117 of 250 (47 %) |
| windup on screen vs the capture's own, median | 0.23 s vs 0.50 s (91 % under 0.6 of it) | sim 0.13-0.34 s, captures 0.4-0.8 s (05) |

Where the numbers differ from the review: the review's scripts took catches from the event files only and looked at
flight frames for THRU; its glide script kept replay frames and decided "fall" from three sampled frames. Its 117 of 250
covered fewer throws (event-file plays). Validated case by case on the filmed runs: P23 c007 (C1) hand 49 cm with a 23 cm
snap, P23 c010 (C2) THRU at 7.5 cm, QF47 c005 92 cm, p6A_7 c029 148 cm, p6A_71 c012 / p6A_97 c004 / p6A_113 c049 /
p6A_127 c042 the review's four worst glides.

## Step 1 fixes (2026-11-29: ground hold, throw by the feet, ball clock checked)

Same 14 seeds and command line as p6A (`%LOCALAPPDATA%/TAGAnim/fx2_*`; final build re-checked on 7, 11, 29, 71 as
`fx3_*`). Same plays and scores as p6A (1008 plays). Measured with the shown-truth tools above.

- **Ground hold** (`AAthlete::Drive`, `BodyOnTurf`): while a one-shot has the body on the turf (hips < 58 cm or head
  < 70 cm), the actor goes only where the capture's root takes it (no follow limit, no turn to the sim's facing, no
  block spacing); no cut (tail / moving / lag / drop) takes a man off the turf; a capture that ends him there gets a
  get-up (the keyed layout dive too), held where he lies; after it the offset closes at most 4 m/s over the sim's own
  motion, and motion matching is asked for the same, so he runs it. A ball carrier's captures stay off the turf
  (pzmin < 0.45 excluded: completed catches, interceptions, broken-tackle stumbles), so he is never held off the ball.
- **Throw by the feet** (`PickThrowCapture`): the QB's mean velocity through the windup (the sim's own law while a throw
  is pending) picks set (< 1 m/s) or moving; each capture's root speed over the 0.3 s to its release is measured
  (set throws 0.49-1.46 m/s, rollouts / running throws 2.85-5.47); set kinds take only < 1.6 m/s captures, moving the
  >= 2 m/s capture nearest his direction off the aim and his speed. Pools: set 21 of 48, quick 11 of 21, **deep 1 of 12**
  (setDeepPass_D8 only, also the placed deep throw: thin), moving 26.
- **Ball clock**: measured on fixed-30 fps film, men are drawn 16.7 ms behind the sim's step and the ball on it. Drawn on
  the men's clock (fx2), catches got worse - ball > 30 cm from both hands at the catch 28.8 -> 38.8 %, last flight frame
  to hand median 47 -> 60 cm - because only the actor roots lag: poses, AlignKey targets, the catch attach and the release
  all run on the sim's current step. Reverted; fx3 is back at baseline (4 seeds: 29.1 % before, 31.8 % after).

| measure | p6A | after |
|---|---|---|
| ground glides >= 2 m outside falls | 63, 4.5 a game, 21.2 m a game, worst 34.2 m | 46, 3.3 a game, 9.0 m a game, worst 3.7 m |
| same, review definition | 49 | 25 |
| pop-ups from the ground <= 8 frames | 109 (28 in play) | 90 (24 in play) |
| standing throws on a run / rollout capture | 188 of 407 (46 %) | 0 of 409 |
| same, review definition | 330 of 698 | 0 of 698 |
| throws on a run / rollout capture at all | 358 of 750 | 14 of 750 (moving windups) |
| catches, ball > 30 cm from both hands (4 seeds) | 29.1 % | 31.8 % (with the ball on the men's clock: 35.8 %) |

What is left over 2 m is the captures' own travel on the turf (dive slides, root travel = body travel; the keyed layout
dive's in-pose 3.3 m) and men repositioned between plays during a get-up. Film: `Saved/GroundFix/F71` (seed 71 Q2, the B2
interception now an upright capture, sheet `Saved/GroundFix/sheets/B2_int_seed71_after.jpg`), `Saved/GroundFix/F23`.

## Step 4 (2026-11-29: the throw-to-catch on the planned path, render side)

The foresight lab's catch, live: `Game/PassPlan.{h,cpp}` (`FPassPlan`, ticked from `AMatchDirector::SyncPlay` before the
forecast block; scenes on the athlete: `AAthlete::BeginPlanScene / ShiftPlanScene / HandBackPlanScene`). Same 14 seeds and
command line as p6A / step 1 (`-TagHlFull -TagHlNoFrames -UseFixedTimeStep -FPS=30 -TagQuarterLen=300 -TagForcePlay=<the 16 pass calls>`, seeds 7..151); before =
HEAD 432b47c (`%LOCALAPPDATA%/TAGAnim/s4B_*`), after = this tree (`s4A_*`). Same 1008 plays, 518 catches each.

How it works. From the release forecast (`fcFate / fcBy / fcAt / fcZ / fcT`) the man who plays the ball - a catch (not the
layout dives), a drop, an interception (one man, or the defender's and the receiver's parts of a two-man capture), and the
tipped ball's man once it is tipped - has his capture chosen when its run-in comes (0.9 s out, 0.5 s for a man the user
drives: from his body as it is then, not 1-3 s ahead). His path to the contact is predicted with the sim's own law
(`PlaySim::steerVel` on `thinkRoute`'s tracking: to the landing, slowing as he gets there - the forecast's `fateRunTo` has
him stop there, and stopped men got standing catches the sim then ran through); the ball's point is where `homeBall` will
bring it (within 0.45 yd of him). Candidates: the catch model's name cost, its speed against his, the start warp, the yaw
warp, its hands against the ball's point, its root at the contact against the sim's man, and what its root does over the
0.4 s after the contact against the sim's run after the catch (x0.6). The capture's root at its contact is put on the sim's
man, leaning at most 35 cm toward the ball. It starts so its own contact frame comes on the sim's moment at rate 1.0, the
body eased off where it stands onto its path by the contact (no more than 45 cm: past it the capture moves to the body;
over 30 cm off the plan at the start it is chosen again from where the body is). Before the freeze (0.35 s out) a move of
the sim's man (a user's stick, the ball's re-forecast) shifts the plan with him (12-60 cm; more and the plan is let go);
the contact is kept on the sim's go (`resolveAir`'s test on the flight as it is) by the capture's clock, 0.85-1.2, to the
last 0.08 s. Past the contact the same capture is handed to the follower as a one-shot (no new clip) at the frame its body
is nearest the sim's man. The drawn ball: the sim's flight as thrown (`Ball::ghostPos` once homing starts) plus an offset
that leaves the passer's hand (the old release blend, 0.15-0.3 s), stays 0 on the sim's flight, and only in the last 0.5 s
is pulled onto the planned hands (re-solved every frame, rate carried over). It goes into the hands at the planned contact
or at the sim's catch if that is first (a frame early in 377 of 428), then into his carry socket over 0.3 s on his body.
A revision before the freeze hands the man back (his other paths may start); after it his capture plays out and only the
ball goes to the sim's man. Breakups, bats, swats, dives and kicks keep their paths (and the 0.15 s ball bend / catch ease
for those). Log lines: `TAG plan release / pick / start / repick / shift / contact / handback / release #n / flight`;
`Tools/Realism/pass_plan.py RUNS` sums them, `Tools/Realism/catch_kinds.py` splits `catch_hands.py --json` by how each was
played.

Deleted: the forecast's timed `PlayCatch` starts (D forecast block, the 0.3/0.6 s prime in the football layer, the tipped
ball's start), the catch seat (`CatchSeat`, `SetCatchBall`, `OneShotHand`, `-TagCatchSeat`), the 20 cm catch hold in the
follower, the catch reach IK (`FAthleteFootball::bCatchReach`, `CatchReachLocal`, the director's reach block,
`-TagNoCatchReach`), `ReleaseOff / RelWin / -TagRelBlend` (the plan's release offset for every thrown pass), the
`-TagNoBallBend` switch, and the director's `Fc2*` tip-start state. No new flags.

| measure (14 games) | before (s4B) | after (s4A) |
|---|---|---|
| catches, ball > 30 cm from both hands at the catch | 154 of 518 (29.7 %) | 78 of 518 (15.1 %) |
| ... planned (452 of 518) | - | 34 (7.5 %) |
| ... no plan (43: none fitted, released, at-the-ball revisions) / dives (13) / tipped first (5) / one-frame flights (5) | - | 26 / 9 / 5 / 4 |
| interceptions far (n 13) | 8 | 10 |
| through the body before the hands, all / flight frames | 81 (15.6 %) / 14 | 29 (5.6 %) / 20 |
| hand gap at the catch, median / p90 / max | 20 / 55 / 151 cm | 12 / 43 / 478 cm |
| ground glides >= 2 m outside falls (review def.) | 47, 9.2 m a game (29) | 51, 10.2 m a game (30): dives and get-ups, as before |
| pop-ups from the ground | 96 | 82 |
| standing throws on a run capture / windup shown vs capture | 0 / 0.23 vs 0.50 s | 0 / 0.23 vs 0.50 s |

Plan numbers (after, `pass_plan.py`): start warp median 31 cm, p90 45 (the cap; <= 10 cm 7 %, <= 20 26 %, <= 30 50 %),
yaw median 13, p90 46 deg; 52 of 568 starts capped, 350 chosen again at the start. Drawn vs the sim's ball in the air,
largest per pass after the release blend: median 40, p90 99, max 619 cm (39 % under 20 cm); with the release blend
median 81, p90 123 (before: the release blend the same, then the sim's ball + the 35 cm bend). Hand-back gap to the sim's
man median 47, p90 107 cm (lab B: 24-211). Re-solves 500, median 19 cm; 94 plans let go, 41 found nothing.

Throw pools (item 5): the throws' release now measured from the hand after load (`ThrowReleaseMeasure`, the index's mark
was the last frame's snap on many on-the-move throws) and the 0.6 s rule applied to it; the set deep throws filed under
Catching (0022 D1, 0027 D7) loaded into the deep family; set feet to 1.65 m/s (0080's 1.63). Pools (seed 11 draw), before
-> after: set 48 -> 71 (set feet 21 -> 22, moving 26 -> 49), quick 21 -> 30 (11 -> 11, 10 -> 19), deep 12 -> 28 (set feet
1 -> 4), roll R 10 -> 19, roll L 6 -> 21.

Films (1280x720, seed 11, 150 s quarters, `-TagCatchCam -TagPlayCam -TagCloseCamScale=0.8 -TagHlCamOnly`):
`C:\Users\soon2\Videos\TAGPassPlan\before_s11`, `...\after_s11` (jpg + sheets). Clip 12 f264-279 (#3, ball from behind): before
a one-hander behind the back, the ball passing behind him into the hand; after he turns, two hands out, the ball into them
at the chest. Clip 2 f324-339 (#5): after, two hands reach and take it; then the covering defender runs through him - the
capture's root carried him into the defender's path. Still wrong: what the sim settles at the ball (tips, breakups, a
catch a frame after the pass leaves) has no plan; when the sim's catch comes late the ball waits in his hands while the
sim's ball is still 1-3 m out (51 contacts, median 181 cm); the drawn ball leaves the sim's flight by up to ~1 m in the last
0.5 s; interceptions are no better; the windup is the sim's (0.23 s shown).

### Step 4, round 2: the pass plan on the sim's committed plays (2026-11-29/30)

The sim now commits every play on a pass at the release (`Ball::fcFate .. fcT`, `fcClass`, `fcHand` / `fcHandSide`,
`fcManAt / fcManVel / fcManFace`, the tipped ball's `fc2*`; re-commits before `fcFreezeT`, counted by `fcCommits`), its
flight is never bent and its man is on his spot at fcT. `Game/PassPlan.cpp` was rewritten on it:
- what is planned: the first play on the ball and then the tipped ball's - catches, drops, swats (by gait), linemen's bats
  and hands up, layouts (the class Dive, receivers and defenders), interceptions (one man or the two-man captures);
- the pick: the capture's own contact hand on its contact frame put on the sim's hand point at fcT, hips facing
  fcManFace; cost adds the class, the hand side, the capture's exit speed 0.4 s past the contact against fcManVel, its
  root at the contact against fcManAt; run-in 0.9 s (0.5 s for a man a human drives);
- a re-commit re-reads it all: the same moment and under 60 cm is a shift of the scene's anchor, else chosen again;
- hand-back at the frame nearest the sim's man (25 cm, or the nearest passed, or the capture's end);
- drawn ball: the sim's, with only the release blend (0.15-0.3 s); on a planned catch it goes from between the hands into
  the carrying arm over 0.3 s.
Gone: my arrival estimate (steerVel), the plan's clock nudging (`SetPlanSceneRate`, `PlanRate`), the ghost path and the last
0.5 s pull onto planned hands, the director's ball bend for passes (kept for a kick's returner only), the football layer's
receiver dive prime (and `-TagNoDivePrime`). TRIANGLE / Y with a pass in the air is `UserInput::playBall`;
`-TagPadPlayTest` presses it for a receiver (Flood, the quarterback the CPU's) and a defender (the CPU's Flood against
Cover 3) and checks the re-commit and that the plan was made as a human's (`FPassPlan::UserPlans`); the test's own presses
carry a decisive `userPlayBall` (put back after), the calls are Spread Verts so a pass leaves time before its freeze.

After the first measure (qbF_*, the QB rebuild + round 2 as written) also: the capture is chosen at one of a few run-ins
(0.9 down to 0.35 s); a capture whose ball path comes within 35 cm of its pelvis-head line before the hands costs more
(`ball to torso` in the pick line); the start warp cap 45 -> 75 cm (at 45 the capture was moved to the body in 7 starts of
10, its hands off the ball); the release blend measured against the sim's launch point (`Ball::relAt`), not the ball a step
or two into its flight; the catch's hands-to-arm blend once a catch (it restarted every 0.3 s while held); the placed-dive
lay-out after an incompletion deleted (its man lay on the turf while the sim ran him on: the 3-3.5 m glides); and
`AAthlete::EndReplay` goes straight back to the live pose (blended out of the replay's last pose - the play's end - men long
since up rose off the turf in 8 frames on the cut: 72 of 76 post-play pop-ups). `pass_plan.py` reads round 2's lines,
including a per-pass `TAG plan flight` gap.

| 14 seeds (s4B_* round 1 -> qbF_* first round 2 -> r2F_* final) | round 1 | qbF | final |
|---|---|---|---|
| catches, ball > 30 cm from both hands at the catch | 154 / 518 (29.7 %) | 14 / 527 (2.7 %) | 14 / 527 (2.7 %); planned 2 / 513 |
| through the body before the hands, all / flight frames | 81 (15.6 %) / 14 | 36 (6.8 %) / 29 | 24 (4.6 %) / 19 |
| interceptions far (> 30 cm) | 8 of 13 | 3 of 28 | 3 of 28 |
| drawn vs sim ball in the air after the release blend, per-pass max | p90 ~1 m | - | 0 cm (all 527) |
| catch off the sim's moment (planned) | - | - | median 0, max 17 ms |
| opponent pelvis < 35 cm >= 3 frames in the 1 s after the catch, outside tackle captures | 0.2 % | 0.8 % | 0.6 % |
| ground glides >= 2 m outside falls (a game) | 47 (9.2 m) | 59 (14.5 m) | 29 (5.2 m) |
| pop-ups from the ground | 96 | 119 | 40 |

Plan (final): start warp median 62 cm (<= 45 cm 35 %, at the 75 cm cap 201 of 602); the capture's root at the contact 50 cm
(median) off the sim's man; hand-back gap median 66, p90 148 cm. Still wrong: through the body 4.6 % (one frame each,
mostly backs on checkdowns: the shown retargeted body is 25-30 cm closer to the ball than the capture's own predicts); 9
catches on flights too short to plan (< 0.15 s) are far; the warp is large because the captures' hands sit ~50 cm further
from their root than the sim's hand point does.

## Step 3, render side (2026-11-29: the quarterback's state machine on the sim's committed actions)

The sim's quarterback (committed actions `PlaySim::qbAct`, the dropback `qbDrop*`, the throw committed at its wind-up's
start `pendingThrow` t0 / at / kind) is played by one state machine, `Render/AthleteQB.cpp` (`AAthlete::DriveQB`, fed each
frame by `AMatchDirector::SyncPlay` -> `FQBFeed`). States: drop, set (a pocket stance, ball in both hands), move (hitch,
climb, slide, drift, escape), escape run (tuck / escape to a run, then the scramble loops), throw, follow-through, pump,
brace, and the human's stick (cont).

How a capture is chosen and played.
- Every quarterback capture is measured once at load as the game shows it (`Measure`): its root's travel and turn the way
  `AAthlete::TickFall` carries a fall (`Crel^-1 RM Crel`), where its hips face (thighs), its root speed, a drop's set time
  and depth, a throw's release (the hand's top before its fastest frame), its wind-up onset and the way its hand goes at
  the release. Picks are by those measures against the sim's action (way off where he faces, distance the steps can be
  scaled to, length, start speed, hips gap), never by name.
- Library (loaded at the quarterback's setup, `QBWarm`): 28 drops (UC 1/3/5/7, gun 1/3/5, rollouts), 5 pocket stances,
  `QB_InPocket_Prep4Hit`, 22 pocket moves (Avoid_Small D1-D8, Pocket_Walk_Shuffle, 6643 walks, Stand_to_D3/5/7, contact
  avoids), 8 starts and 9 stops (12xx), 19 ways out (to-scramble turns, prep step, karaoke, swivels, scramble starts), 3 set
  and 8 moving pumps. Throws and shovels are the streamed families.
- Root drive (`QBRootBegin / QBRootTick`): a capture's root carries the actor - its travel and its turn - from where the
  body stands, bent onto the sim's end of the action: turned <= 25 deg (eased in along the path), its steps scaled 0.6-1.3
  (the stride layer), the rest put in along the way. Drops lay the capture's path on the sim's and the body turns into it
  over its first 0.3 s (the gun drops are filmed from a quarterback already side-on: he opens as he takes the snap). The
  follower is not used for his captures; stances hold where he stands (closing <= 35 cm in 0.5 s).
- Clocks: every capture of a step is set to its frame on the sim's clock each frame (rate 0 on the body); a throw starts at
  `t0` from `Rel - (at - t0)` at rate 1, so its release frame is the sim's release.
- Upper / lower split, route (a): a second hidden source mesh (`AAthlete::UpperBody`, the mocap rig, ticking only while in
  use) plays the throw or the pump; the visible body's copy (`FTagRetargetProxy::SplitUpper`, game thread, component space)
  takes spine_01 and everything on it from it, the spine's turn shared from the legs' hips (spine_01 30 %) to the upper
  capture's own chest in mesh space (spine_05 100 %). Chosen over an engine layered-blend node: the cooked game cannot host
  folded node data in a C++ graph (`cooked-mm-host`), and the copy already works in component space on the game thread, so
  the split is ~60 lines with no new node. A throw committed inside a moving action (slide, drift, escape, a hitch under
  way) plays on the upper body over the legs' capture until 0.2 s before the release, then the throw's own legs (same
  clip, same frame) - the legs' root re-aimed onto the throw's path.
- Aim (`FTagProcInput::AimYawDeg`, `ApplyAim`): the trunk turned about the vertical, shared up the spine; the body itself
  turns into the throw over the wind-up (<= 35 deg set, 45 on the move); the aim layer takes what is left (<= 40 deg) and a
  late switch (`throwswitch`) by the release.
- Throwaways: a set throw (backFoot preferred) with the aim layer. Hit as he throws (`hitthrow`): the hit's jolt on the body
  springs (`QBHitThrow`), the throw to its release, then the sim's fall. Brace: a free rusher < 0.45 s off and the sim
  keeping him set -> Prep4Hit. Pump fakes: the set pump whose arm goes nearest his line; moving, the same pump on the upper
  body over his footwork.
- Head: his eyes on his read (`PlaySim::qbLook`), on the man in the wind-up (look weight 0.7 over his captures).
- After the follow-through he is free (motion matching); the live "ready stance" branch skips quarterbacks.

Deleted: the pocket's velocity cascade in `Drive` (drop clip while backing, keyed pocket loop, walk/jog picks; the walk/jog
picks live on only under the human's stick), the per-QB fixed drop pick, `PlayThrowTimed`, `RetimeThrow`, `PickThrowCapture`,
`ThrowMoveOf`, `ThrowLibOf`, `PlayShovelTimed`, `PlayPumpFake` (and the PumpFake family), the director's wind-up block and
its throw `AlignKey`, the throw-event `PlayThrow` fallback, the keyed throw branches for live play, `ThrowTimedSerial /
ThrowTimedKey / bThrowTimedStand / bThrowTimedTouch / QbStyleOpenFrame / ThrowRetime*`, `bDropped / DropLeft /
bPocketLoop`, `QBDropShotgun / QBDropUnder`, `DropShotgunSpeed / DropUnderSpeed`. `AlignKey` stays for the handoff,
catches and swats (not the throw). No new flags. `-TagThrowCam` now films the quarterback from the snap.

Tools: `Tools/Realism/qb_pocket.py RUNS` (clip changes snap -> release, what he shows after the release, root warp /
body off the sim / foot slide per state, wind-up shown vs the capture's own, drop and move fits).

Numbers, 14 games (same seeds and command line as step 1 / step 4: `%LOCALAPPDATA%/TAGAnim/qbF_*`; before = b266485,
`s4A_*`; the sim also changed in between - its committed quarterback - so plays differ: 999 against 1008):

| measure | before (s4A) | after (qbF) |
|---|---|---|
| wind-up on screen vs the capture's run-in from its first frame (throw_fit) | 0.23 vs 0.50 s, fit 0.47, 92 % under 0.6 | 0.33 vs 0.47 s, fit 0.75, 11 % under 0.6 |
| capture run-in never shown (throw_fit) | 0.29 s | 0.10 s (the set stance before the hands move) |
| wind-up shown vs the capture's own hands part (onset -> release, qb_pocket) | - | 0.37 vs 0.33 s (shown / own 1.12: the whole hands part, at rate 1) |
| standing throws on a run / rollout capture | 0 of 406 | 0 of 555 |
| QB body changes snap -> release (qb_pocket; arch probe's count in brackets) | median 5, mean 4.87 (7) | median 4, mean 3.73 |
| after the release in live play: a pre-snap stance / any standing idle | 6.9 % / 15.7 % | 0 % / 4.7 % (matched stands after the follow-through) |
| root warp: the capture's own end off the sim's (drop / move / throw / follow) | follower, not measured | median 15 / 46 / 24 / 23 cm; after the turn and the steps' scale: 5 / 9 / 24 / 22 cm |
| body off the sim's man (median of each action's max) | (follower limit 60 cm) | drop 30, move 10, set 5, follow-through 55 cm |
| planted-foot slide as shown, pocket (drop, set, moves) | not measured | 1.45 cm/s (stances 3.1, drops 0.8, moves 1.4) |
| drops: depth off the sim's / rate | fixed per QB, rate 0.7-1.5 by speed | 5 cm / 1.03 (11 captures used) |
| throws on the upper body over a moving action | none (no split) | 13.5 % |
| ground glides >= 2 m (review def.) / pop-ups | 51 (30) / 82 | 59 (29) / 119 - the QB's: 1 (a get-up after a sack) / 1; the rise is DBs' and receivers' get-ups after catches and interceptions |

Films (`-TagThrowCam -TagHlCamOnly -TagCloseCamScale=0.8`, seeds 11 and 41): reels per action in
`C:\Users\soon2\Videos\TAGQBPocket\reels` (`<action>.mp4` + `frames_<action>` to step through, `index.txt` the source
clip and frames). Seen on film: drops read as drops (the gun drop opens to side-on as he takes the snap and drops with the
ball at his chest, the under-centre five-step turns and backpedals), the set is a real pocket stance (two hands on the ball,
side-on, knees flexed, feet active), hitches and drifts step with the ball held, the throw takes the ball back low, up behind
the head, released on the ball's frame (clip time 0.50 on its measured 0.50) and plays its follow-through.

Still wrong / not shown: the sim's hitch (0.85 m) is shorter than every side-on step-up capture (1.3-1.6 m), so most
hitches play at 0.6 of their stride; a gun drop's 60-90 deg open in 0.3 s can look quick; the follow-through lets the body
drift up to ~0.5 m off the sim's man, closed by the drift-back after it; the throw camera swaps sides as he turns into a
throw. Not seen in these CPU games: moving throws (no commit at 2.5 m/s+), shovels, pumps (the CPU does not pump; a
human's pump is in the pad tests), braces (a free man closing on a set quarterback makes the sim move him first), tucks.

Human quarterback (gate feel test): the wind-up on the first sim step after the press; press to the drawn release frame
353-362 ms (the ball leaves 345-358 ms after the press, the capture's release frame +4 to +9 ms off it); the double tap
plays the set pump. The feel test now checks "the throw drawn is a capture whose release meets the ball" (one capture
from the press, its release within 50 ms of the ball's) in place of the deleted mid-wind-up switch's checks. Gate subset
(build-sim, simtests 88/88, digest as blessed, build-editor, input, multi, padplay, feel, hitstop, hitstop-off, replay,
shots, pace, callcoach, soak, crashes): all pass but one padplay check, the user defender's TRIANGLE play on the ball
("the play stayed another man's", the pass plan's user plans - not a quarterback path).

### Step 4 against sim rounds 3c/3d and the tackle plan (2026-11-30, t5c_* 14 seeds)

`tk5_*` (round 3c reach + facing, tackle plan) put the ball > 30 cm from the hands on 4.4 % of catches: 20 of the 22 were
dump-offs flying 0.05-0.15 s, under the plan's 0.15 s run-in and still carrying the release offset; through the body was
captures picked with their hands 25-40 cm below the ball. Planner: run-in down to 0.02 s (crossfaded in), the hands'
height off the ball costed steeply past 8 cm, the release offset gone by half the flight, and the pick line logs the
capture's reach against the sim's. 14 seeds (sim 3d): far 4 / 502 (0.8 %; r2F 2.7 %, tk5 4.4 %), through the body 14
(2.8 %; 4.6 %, 4.0 %), drawn vs sim ball 0 cm after the blend, the catch on the sim's step. Reach at the pick (median, cm,
capture vs the sim's hand point along fcManFace): chest 37 / 47, low 38 / 34, high 28 / 8, over the shoulder 34 / -39, toe
tap 31 / -51 - the shoulder and toe-tap hand points sit behind the man along his committed facing (root gap 83 / 78 cm).
Tackled within 0.5 s of the catch: 213; the ball stays in the carrying arm (35-47 cm from the wrist bone in the fall).
Glides 79 (35 of them loose-ball dives on Catch_Run_0_Ankles_Fall, 19 tackle-plan broken-tackle clips) and the live / post
pop-ups (get-ups, tackle clips) are not the pass plan's.

## Fast runs (2026-12-01: -TagFast, the fast gate, the parallel batch)

`-TagFast` (`Game/TagClock.h/.cpp`): the engine steps a fixed 1/60 s a frame (the batch keeps its `-UseFixedTimeStep
-FPS=30`) with no frame cap; the game's own timers read `TagClock::Now()` (the wall clock normally, the stepped clock under
the flag); Slate's widget delta is the step; the capture draw loads whole, at once, in the frame it is asked for. With
`-nullrhi` nothing is drawn: the bodies still pose every frame (`AlwaysTickPoseAndRefreshBones`), the overlay is ticked
by `TagClock::TickWidgetWithoutDraw` (Slate skips widget paint and tick headless), screen projections go through
`TagClock::Project / ViewSize` (the null RHI never sizes the viewport; giving the viewport a size makes the engine draw it
into a render target that does not exist - `check(Target)`, SceneViewport.cpp). Normal speed is unchanged.

Commands:

    powershell -ExecutionPolicy Bypass -File Tools\QA\gate.ps1 -Full        fast full gate (-Realtime: the old one)
    powershell -ExecutionPolicy Bypass -File Tools\QA\gate.ps1 -Quick       build, SimTests, digest, padplay/feel/replay/shots/soak
    powershell -ExecutionPolicy Bypass -File Tools\Realism\run_seeds.ps1 -Prefix x          the 14 seeds, packaged, 4 at once
    ... run_seeds.ps1 -Prefix x -Editor        the editor's game, fast, one at a time;  -Realtime: the old drawn runs

### Timings (this PC: Ryzen 9800X3D, 32 GB, ~14-16 GB free with the user's programs; one measuring game = seed 29)

| what | normal | fast | fast, no draw | parallel |
|---|---|---|---|---|
| seed 29 measuring game, wall (play part) | 5.9-7.7 min (~6.0 min, ~91 fps = 3.0-3.9x real time) | - | editor 2.9-3.1 min (2.1-2.3 min, ~250-300 fps = 9-11x) | packaged 1.6 min alone |
| 14-seed batch | ~95 min | - | editor ~42 min (one at a time: ~13 GB a game) | packaged, 4 at once: 9.2 min (+20 s build; ~3.6 min after a code change) |
| full gate | 92.6 min (simtests 947 s serial) | - | 28.8 min (input + gfx drawn; one game at a time) | SimTests `--jobs 4` 644 s beside the games |
| quick gate (`-Quick`: builds, SimTests, digest, padplay / feel / replay / shots / soak) | - | - | 11.5 min (691 s; SimTests' 658 s beside the five modes is the floor) | |
| soak / chart / pace / shots / postgame | 643 / 572 / 534 / 534 / 455 s | - | 139 / 132 / 121 / 117 / 140 s | |
| feel / padplay / replay / hitstop pair | 151 / 145 / 204 / 424 s | - | 73 / 70 / 71 / 159 s | |
| short modes (pause, input, controls, multi, artpad, recent, open, callcoach, gfx, mix x2, halftime) | 34-169 s | - | 32-92 s (launch + the capture draw's load is ~30-45 s of each) | |

Where the time goes now: editor game launch to the menu ~25-30 s and the capture draw ~12-30 s per mode (22 modes: ~13 of
the gate's 29 min); one editor game at a time (12-13 GB working set each with the whole draw; the gate starts another only
with 12 GB free); SimTests' order-dependent chain (~600 s, the floor of `--jobs`; `--fresh`, every test on a new league, is
225 s but changes 29 tests' numbers and fails 2). Play itself: game thread ~3.3-4 ms a frame with nothing drawn (sim,
director, 22 athletes' motion matching / retarget / layers, telemetry rows) - no single item worth buffering (telemetry is
written once per clip). The cooked game is ~1.5 GB a process and ~4x faster to start: 4 at once keep the CPU ~95 % busy.

### Equivalence

- Game modes, fast (`Saved/Gate/20261201_005911`, 1727 s) vs real time (`20261201_012758`, 5558 s), same tree, same day:
  18 of 22 modes the same verdict and the same check counts. The other four are the game the CPU plays, not the speed:
  `hitstop` FAILED in real time (its two runs loaded 1968 and 2632 captures by the free memory of the moment, so the
  sim's tackle picks and the plays differed - the old gate's own flake) and passed fast (the same whole draw both runs);
  `shots` passed in real time and failed fast on one snap of 26 (a man 11 yd past the end line at the snap: a play the
  real-time game did not have); `pace` 27 checks real time / 15 fast (it tests the skip press on the beats its plays
  bring; earlier real-time gates gave 18-27); `artpad` 42 / 40 and `chart` 6 / 7 (game-dependent counts; real-time gates
  before gave 40 and 7). The fast game is the one a real-time run plays with the whole capture draw from its first play.
  Run again (the `-Quick` gate), fast `shots` failed on the same snap (#26 at x 10190: reproducible); `padplay` (no
  `-TagWeatherSeed`: a new game every run, fast or not) failed "R1 held with the ball covers it up" once in three fast runs.
- Seed 29, telemetry: a fast editor run that loaded the same draw as a drawn run (`fz3` vs `gu_29`, both 1968 of 2573)
  played the same 58 plays to the same score; catch_hands (37 catches, far 2.7 %, through 2.7 %, hand 11 / 16 / 53 cm),
  ground_glide (3 glides, 6.3 m, worst 2.14 m, 5 pop-ups) and tackle_plan (62 meetings, 67 commits, pelvis on the path p90
  9.6 cm) identical; 51 of 58 clips the same length to the frame. Two drawn runs (`nz1`, `nz2`) agreed with each other as
  closely (same game, metrics within 0.2 cm) but only 20 of 53 clips matched in length: the drawn batch's timers ran on
  the wall clock at ~3x real time.
- Drawn runs are not one game: the editor loads 1920-2600 of the 2573-capture draw by the machine's free memory, and the
  sim picks its tackles among what is loaded (`PlaySim::captureMask`), so seed 29 played three different games in five
  drawn / memory-cut runs (scores 19-17, 7-21, 21-25). Their spread: far 0-2.7 %, through 2.7-3.1 %, hand median 11-13.6
  cm, p90 16-22.6 cm, glides 3 (6.3-6.7 m), pop-ups 3-5. The final fast editor run (whole draw, every run the same game:
  `fz4` = `fz5`, every measure identical): far 0 %, through 6.2 % (2 of 32), hand 11.7 / 14.8 cm, 2 glides 4.5 m, 6
  pop-ups. Packaged (2776 of 2776, its own cooked draw, `pk1` = `pk2`): far 0 %, through 0 %, 12.2 / 17.3 cm, 3 glides 7.2 m.
- 14 seeds, packaged, 4 at once (`pkA_*`): 507 catches, far 0.8 %, through 2.4 % (12 in flight), hand 11.7 / 16.5 cm,
  72 glides >= 2 m, 76 pop-ups - against the last drawn set on the step-4 code (`tk5`, above): far 0.8 %, through 2.8 %,
  79 glides.
- The sim digest is untouched (`SimDigest`: every game as blessed); SimTests `--jobs 4` output is byte-identical to the
  serial run.

### Wall-clock dependencies found (what was done)

- Game / test timers on `FPlatformTime::Seconds` -> `TagClock::Now()`: soak and highlight-run lengths, the hit-stop's hold,
  the skip lock / whistle / shot / open timers of the broadcast, the booth hold's press window, feel-test and pace / open /
  replay test waits, pause / input / controls / call-coach / menu-audio / multi test steps, the input hub's press times and
  dedupe windows, the latency log's press timing, UI pulses and fades (TagTheme), the audio mix log's times.
- Kept on the wall clock (about the process): the pack loader's memory waits and 2 min give-up, load and select timings,
  the prespawn's 2.5 s budget, the pad-device rescan, the -TagTimeout watchdog, the booth's voice service, the bench timer,
  `gate.ps1` / `run_seeds.ps1` timeouts (fast ones shortened per mode, `FastTimeout`).
- Slate's widget delta (wall) -> the fixed step under `-TagFast`; headless Slate skips widget ticks -> the overlay ticked
  by hand; the viewport size under `-nullrhi` -> projection helper.
- The capture draw streamed behind the game at the loader's wall-clock pace, sized and cut by the machine's free memory
  (pack scale from free GB at launch, 1.5 GB floor, re-draws skipped under 2 GB free) -> under `-TagFast` the whole draw
  at once, scale fixed (editor 2), every quarter's re-draw.
- Left as they are: the pack seed defaults to the day of the year (`FDateTime::Now`, Athlete.cpp; gate modes without
  `-TagPackSeed` draw other captures on another day - the fast and real-time gates of one day agree); the engine seeds
  `FMath::Rand` from the clock (fixing it under `-TagFast` was tried: replay / shot picks between plays still varied a little
  and the pace test's count moved, so it was taken out); the measuring batch's drawn runs (old way) keep their wall-clock
  presentation timers.
### Step 4 against sim rounds 3e/3f (2026-12-01, fast packaged 14 seeds)

Rounds 3e/3f laid the over-the-shoulder hand point in front of the man (many more true over-the-shoulder catches) and
through the body rose to 4.8 % (`s5b_*`), 20 of the 25 on over-the-shoulder catches - 15 of them one capture,
`Catch_Run_Helmet_180_OutFront_OneHand`, whose measured contact has its hands at the waist (107 cm) under balls at the
helmet. Planner: a capture whose contact-frame hands are more than 15 cm outside the height band its name gives (Knees,
Waist, Chest, Helmet, AboveHead) costs 6; the torso clearance under 35 cm costs 5 + (35 - d) / 3; hands below the ball
cost more than hands above it. `t5f_*`: far 3 / 518 (0.6 %), through the body 6 (1.2 %; shoulder 20 -> 5), glides 57 -> 54,
no post-catch overlap, 225 tackled at the catch with the ball in the carrying arm. Reach (median, capture vs sim hand
point, cm): chest 37 / 51, toe tap 35 / 55, low |side| 7 / 24, swat 56 fwd / -18 fwd; shoulder 38 / 33 and high 25 / 27 match.
