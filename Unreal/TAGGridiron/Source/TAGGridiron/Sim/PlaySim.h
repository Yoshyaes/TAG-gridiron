// Port of src/sim/play.ts
// Per-play physical simulation at 60 Hz.
// Offense frame: offense attacks +x; LOS at x = los (0 = own goal line, 100 = opponent goal line).
// y in [0, FIELD_W]; +y is the offense's LEFT. A renderer maps this frame to world space using
// Game::worldDir() (+1: offense attacks world +x) -- see Weather wind for the same convention.
//
// Porting notes / representation choices:
//  - Entities live in `PlaySim::storage` (std::vector<std::unique_ptr<Ent>>, never resized after
//    construction). Every Ent* (ents/off/def, Ent::engaged, Ent::man, Ball::holder, PlayEvent::a,
//    ...) points into that storage and is valid for the PlaySim's lifetime only. PlaySim is
//    non-copyable and non-movable; Game::makePlay hands it out as std::unique_ptr.
//  - Player* (Ent::p, PlayResult::passer, ...) point into Team::roster and outlive the sim.
//  - TS string unions used for logic are enum classes (Side, EntState, Anim, BallMode, PlayKind);
//    each has a *Name() helper returning the original TS string. Roles stay std::string.
//  - TS `null`/`undefined` object refs -> nullptr; optional values -> std::optional;
//    `Ent::zone` uses "" for null.
//  - PlayResult::events is a copy of PlaySim::events taken in endPlay(); any event emitted later
//    in the same step is appended to both (TS shared the array), so they always agree.
#pragma once

#include <deque>
#include <functional>
#include <optional>
#include <string>
#include <unordered_map>
#include <memory>
#include <utility>
#include <vector>

#include "Abilities.h"
#include "BallPhysics.h"
#include "PassInput.h"
#include "Playbook.h"
#include "QBVision.h"
#include "Rng.h"
#include "Roster.h"
#include "Trenches.h"
#include "Types.h"
#include "Vec.h"

namespace tag {

namespace bkcap {
struct Cap;  // Sim/BlockCaps.h (generated)
}

constexpr double G = 10.72;  // gravity in yd/s^2
// The end line (back of the end zone) and the deepest spot a pass, route or zone may aim at.
constexpr double END_LINE = 110.0;
constexpr double DEEP_AIM = 108.5;
constexpr double SIM_DT = 1.0 / 60.0;

/** Calibration constants of the play sim (realism plan): defaults are the shipped values; the headless tools
 *  can override them (SimCalibrate --set name=value) to fit the sim to NFL numbers. Values from Tools/Realism/fit.py
 *  (2026-11-12: 150 games seed 11, validated on 200 games seed 29: loss 18.4 -> 15.2, 15 -> 10 stats out of NFL tolerance;
 *  2026-11-19, with scrambles, the slide and second-level sheds: seeds 11/29/41, held-out 53, loss 21.2 -> 5.5 -> 2.8). */
struct Tune {
  double tackleBase = 2.9;   // tackle success logit base (3.5 before 2026-11-29: one roll a meeting, at reach time - Sim/Tackle.cpp - where every tick in reach was a try; refit with fallMu / driveBase / fumbleK / assistRange, 200 games x seeds 11/29/41/53; refit 2026-11-20 after the sideline-route fix, with engArmK / runShed)
  // (accBase / accMidK / deepErr / intBias re-centred 2026-11-21 when a pass became catchable only within his hands'
  // reach - inHands - instead of from 1.6 yd at any height: were 0.2944 / 0.35 / 0.01498 / 0.71. 6 seeds x 200 games
  // against the old numbers: comp 64.74 vs 64.97, ypa 7.15 vs 7.11, ints 0.88 vs 0.89, 20+ yd comp 36.7 vs 38.2)
  double accBase = 0.15;    // throw placement error: base sd (yd) (0.19 before the QB's committed actions - see qbThresh)
  double accMidK = 0.6;      // extra placement error on throws of 12-22 yd (x up to 1 + this)
  double accSlope = 0.0145;  // throw placement error: per rating point below 99 (0.0157 before 2026-11-29)
  double deepErr = 0.0;      // extra error per air yard past 20
  double deepReadK = 1.5;  // QB read penalty for a target past 15 yd (1.68 before 2026-11-29)
  double deepReadSlope = 0.16873;  // ... per yard past 15
  double hotDeepK = 0.13598;  // hot-read penalty for a target past 12 yd
  double hotDeepSlope = 0.07041;  // ... per yard past 12
  double manCushion = 1.1;  // man coverage cushion on routes past 8 yd
  double zoneCushion = 3;  // deep zone cushion
  double zoneCushionV = 0.55;  // ... per yd/s of the receiver's speed
  double routeRead = 0.75;  // how far a good cover man plays the route ahead
  double zoneEyes = 4;  // yards of pull the quarterback's eyes have on an underneath zone defender (he leans to the receiver being read)
  // the quarterback's eyes (Sim/QBVision.h): 0 off; 1 a human's quarterback (his setting not Off) and the defence's read of
  // him; 2 every quarterback, the CPU's too. Cone: visHalf deg each side at a 70 reader, + visHalfK a point (awareness and
  // decision), x (1 - visPress) at full pressure, x (1 - visMove) at full speed, x visHit hit, x (1 + visClean) after a
  // second of a clean pocket. Soft edge: no cost inside visCore half-angles, the whole of it past visCore + visSoft. A throw
  // at the whole of it: x (1 + visAcc) the placement error and the head's turn to him (visTurn deg/s at 70, + visTurnK a
  // point; at most visTurnMax s) on the wind-up; a reader over visNoLookMin is spared up to visNoLook of both. The defence:
  // a zone man facing him reads the eyes visLag s past his reaction time, an underneath man pulled to the receiver looked at
  // (zoneEyes x visUnder), a deep man toward where the gaze crosses his depth (at most visDeepLean yd), each by his play
  // recognition and as the stare has lasted (full at visDwell s). The CPU's: a read off his eyes looks visRead x the
  // falloff less open; under visStare he stares down his first read from the snap, over 80 he looks the other way through
  // the drop and up to visLookOff s past it. Assisted gives a human's look back to the reads visHold s after he moved it.
  double qbVision = 1;
  double visHalf = 22;
  double visHalfK = 0.35;
  double visPress = 0.35;
  double visMove = 0.25;
  double visHit = 0.5;
  double visClean = 0.15;
  double visCore = 0.7;
  double visSoft = 1.6;
  double visAcc = 0.8;
  double visTurn = 300;
  double visTurnK = 4;
  double visTurnMax = 0.35;
  double visNoLook = 0.5;
  double visNoLookMin = 85;
  double visLag = 0.15;
  double visUnder = 1;
  double visDeepLean = 4;
  double visDwell = 0.6;
  double visRead = 1.0;
  double visStare = 65;
  double visLookOff = 0.3;
  double visHold = 1.2;
  double reachA = 14;  // yd/s2 a defender is taken to close on a throw with, in the quarterback's read (0: at once at top speed, the old read)
  double midContest = 0.85;  // (1 before 2026-11-29's committed pass plays) 0..1: how much of the deep ball's contest radius and tightness a 15 yd throw already has
  double shortPen = 0;  // how much less open a target under 6 yd looks to the quarterback until shortPenT (he reads downfield first)
  double shortPenT = 2.2;
  double zoneReactK = 0.3;  // share of his reaction time a zone defender (eyes on the quarterback) needs to break on a throw
  double manLagK = 0.6;  // share of the read lag a man defender plays his receiver's moves with
  // man coverage reads the receiver's body, not his route (Research/NextLevel/02 A1; Madden 26's cut reaction). The man
  // defender plays his receiver going the way he has seen him go. A break - the receiver's heading turning past
  // manBreakDeg - he answers after a cut-reaction time: manCutBase s at even ratings, + manCutRating a point of route
  // running over his man coverage, + manCutAgi a point of agility under 80, manCutLev less for a cut into his leverage
  // and more for one away from it. Then he drives on it for manDriveT (manDriveLead yd ahead of the man), and a break that
  // comes while he drives waits for the drive to end: the false step. A receiver who sinks to cut is read (the gather is
  // there to see) toward the break the defender's leverage and the stem's depth say is coming; when the break goes that
  // way he drives on it the harder - which a double move's second break punishes. 0: the old read, ahead along the
  // receiver's actual route (predictPos) by routeRead x his man coverage.
  double manCue = 1;
  double manCutBase = 0.2;
  double manCutRating = 0.004;
  double manCutAgi = 0.002;
  double manCutLev = 0.05;
  double manBreakDeg = 28;
  double manDriveT = 0.3;
  double manDriveLead = 1.2;
  double manLead = 0.35;   // s ahead of the receiver, on the way he reads him going, that he plays (x 1.43 past 12 yd)
  double manCueCushion = 0.6;  // ... and his cushion on routes past 8 yd (manCushion's part; 2026-11-24: 200 games x seeds 11/29/41, held-out 53 - 1.1 left the box 2.3 out, loss 2.91 / 3.71)
  double routePass = 1;  // > 0: a receiver past a break point takes the next leg from where he is (0: he loops back to touch it)
  double zoneVert = 0;  // 1: a deep zone's cushion goes by the threat's speed upfield, 0: by his speed any way
  double zoneUnder = 1.2;  // how far under a receiver in his zone an underneath defender sits (yd toward the quarterback)
  // zone defenders look for work (Research/EAGameplay/03 Adopt 5; CFB 27's "Look For Work"): an underneath defender with
  // nobody in his area takes the nearest route within zoneWork yd past it - a route the quarterback is looking at by
  // zoneEyes yd nearer, one behind him (deeper than he is) by zoneWorkSink yd nearer - and plays under it as he would a
  // man in his zone, leaving his spot by no more than his area's 0.8 plus zoneWorkLeash x zoneWork yd. 0: he stands on
  // his spot, as before
  // OFF by default (2026-12-10, Tools/Realism/refit_p6_trials.md, 400 games x held-out seeds 53/67/71/83/97/101; today's defaults 1.76, pooled 1.13): zoneWork 6
  // alone 1.02 (pooled 0.79) - zone men 8+ yd from every receiver at the throw 37 -> 31 % - but with the edge on (gapFit 2) and
  // match coverage and stunts it gave the deep throw back (deep share 8.2 %, pooled 1.22). Turn on with a refit.
  double zoneWork = 0;
  double zoneWorkSink = 2;
  double zoneWorkLeash = 0.5;
  double passProShed = 0.10;  // (0.08 before the block scenes of 2026-12-01: a win now takes effect its capture's 0.25-0.4 s after it is decided; 0.14 while every win went by the rusher's left, before the mirrored wins landed - with them, 0.10 / 0.12 -> 2.78 / 3.00 sacks a team game, pressured 30.4 / 32.7 %, 4 seeds x 200 games) (0.075 before the 2026-11-22 playbook expansion: its quick game, screens and RPOs cut sacks 2.08 -> 1.9) pass-pro shed hazard base (per s) (0.045 before help blocks, 0.065 before blockers passed rushers off and backs picked up the blitz: pressured ~33%, sacks 6.7%)
  // (refit 2026-11-29 for the quarterback's committed actions - the pack's drop timing and 0.33-0.47 s wind-ups; QbAct:
  // 200 games x seeds 11/29/41, held-out 53: qbThresh 3.06, qbDecay 0.25352, hotRate 0.5, quickMinT 0.7, passProHold 3.8,
  // accBase 0.19, accSlope 0.0157, deepReadK 1.68, throwAwayK 0.4568 before)
  double qbThresh = 2.81;  // QB openness bar at the snap
  double qbDecay = 0.30352;  // ... drop per second
  double qbLate = 0.7;  // ... extra drop per second past 2.5 s
  double tightDeep = 1.9527;  // catch difficulty from a defender in phase, deep
  double tightShort = 2.26944;  // ... short (2.51944 before 2026-11-29)
  double contested = 0.51;  // (0.45 before 2026-11-29) catch difficulty of any contested ball (0.6978 before non-target teammates stopped catching passes thrown past them)
  double breakdownBase = 1.32;  // pursuit breakdown: speed over the carrier's
  double breakdownK = 1.98;  // ... per yard away
  // fast and quick (Research/EAGameplay 05 Adopt 5; Sim/Carrier.cpp quickAtSpeed): at speed, braking, cornering and the
  // grip ceiling take 0.05 yd/s2 an agility point over 50 for a back, receiver or defensive back (0.04 a linebacker, tight
  // end or quarterback, 0.03 a lineman) and 0.01 a lb under 215 (over it, less); 0 - the old law, 0.03 a point for all
  double quickLaw = 0;
  double catchKeep = 0.22;  // speed kept through an uncontested catch (0.55: 7.3-7.5 yd an attempt, too much run after the catch;
                            // 0.33 until 2026-12-02: with no tackle's contact before the catch is secured (catchSecure) the man
                            // hit at the catch ran on 0.3 s - YAC 4.89 -> 5.15, YPA 7.09 -> 7.31 (the gain on catches at under
                            // 2 yd of separation); 0.22 over 12 seeds x 200 games: YAC 4.88, YPA 7.08, the rest within noise;
                            // 0.30 until 2026-12-01: round 3h's chest hand point, 0.36 yd from 0.6, put the receiver a step nearer
                            // the line - YAC 4.78; 0.33 over 12 seeds x 200 games: 4.86, completion / ypa / INT within noise;
                            // 0.22 until 2026-11-30 round 3f: the receiver met the ball a yard past it on a quarter of catches -
                            // a yard clear of the man trailing him - until the 3e hand point put him 0.35 yd short of it, as the
                            // captures have him; YAC 4.85 -> 4.65, back in band at 0.30 - fit.py, 200 games x 11/29/41, held-out 53)
  double penScale = 1.10;    // penalty rate multiplier
  double assistRange = 1.84;  // a pursuer this near (+ 0.3 yd) at a tackle's whistle shares it (yd) (1.6, and at the contact, before 2026-11-29: Sim/Tackle.cpp)
  double tackleReach = 0.44;  // contact reach beyond the two bodies (yd)
  double pursuitK = 0.97;  // pursuit lead base
  double deepKeep = 0.8;   // how far a deep defender stays over the top of a carrier (1 = 4 yd cap)
  double behindK = 0.25;   // QB read penalty per yard a man behind the line lacks to get back to it
  double behindDepthK = 0.3;  // ... and per yard past the first that the catch is behind the line (not on a screen)
  double screenT = 1.9;       // a screen is thrown once the line has let the rush by (s)
  double behindHotK = 1.0;    // ... the same on a hot throw
  double softZone = 0.5;      // how far the underneath zones sink on 2nd/3rd and long (x up to 4 yd) (0: 3rd & 10+ converted 21-23%, NFL 20%)
  double paBite = 2.0;        // play action: how hard the front reads the run fake (a rusher plays the mesh for a beat;
                              // 0: only the linebackers bit, and play action was sacked 12 % against ~8 % on Sundays)
  double paRead = 1.0;        // x the time a play-action quarterback spends on each read
  double paCallW = 1.0;       // x how often a CPU offense calls play action (Game::cpuOffense)
  double clockSmart = 1;      // > 0: the CPU's clock fixes (Sim/Situational.cpp: the two-minute warning in the kneel count, the kick
                              // on an earlier down with no timeouts, a quick spike, overtime's second possession going for it behind);
                              // 0: as before (A/B). SimCalibrate 2026-12-10, 200 games: fit seeds 11/29/41 loss 2.13 -> 1.71, held-out 53
                              // 3.57 -> 1.46
  double wpCall = 0;          // > 0: fourth downs by win probability in TAG's own sim (Sim/WinProb.cpp); 0: the old chart. OFF: on
                              // 2026-12-10 (clockSmart on, 200 games) it took the fit loss 1.71 -> 4.68 and the held-out 1.46 -> 4.08
                              // (attempts 1.27 -> 1.44 a team-game, converted 55 -> 48 %)
  double wpGoMargin = 0.22;   // the league's caution: the chance of making it must clear its break-even against the best kick by
                              // this much (fitted on seed 11 to rubric.json fourth_2024, 1.4 attempts a team-game)
  double wpCoachK = 0;        // x a coach's fourth-down attitude: 0 = every coach the league's (no per-coach go rates on disk to fit)
  double wpTwo = 0;            // > 0: the try after a touchdown by win probability too (0: the chart; off because the sim's own try
                              // for two converts 64 % against its extra point's 89.5 % - WinProbGen - and the model then goes for two
                              // after most touchdowns)
  double wpTwoMargin = 0.005; // a try for two must beat the kick by this much win probability
  double teamProfile = 0;     // > 0: each team calls from its identity profile (Sim/TeamProfile.cpp); 0: the old three scalars only
  double routePace = 1.0;     // x top speed a receiver runs his route at until the ball is in the air to him
  double paBack = 1.0;        // > 0: the back carries out the play-action fake before his job (0: he blocks / runs his route from the snap)
  double throwAwayK = 0.1848;    // (0.4568 before 2026-11-29) x how readily a quarterback throws it away (hot read with nobody, under pressure, late)
  double lateOpen = -0.5;     // a late quarterback throws to his most open man above this openness
  double holdCall = 0.46;     // offensive holding: x the play's holding risk the officials flag (0.54 gave 1.2 a team game; 2023 NFL 0.88)
  double driveBase = 1.9;     // yards after contact: the pile drive's base (yd, before ratings, mass, speed, help; cut short when the next man gets there) (1.3 before 2026-11-29, when the moving pile stopped itself: Sim/Tackle.cpp)
  double engArmK = 1.5;       // (2.0 until 2026-11-25, when the run doubles began to hold: comboHold 0.8 with 1.5, 4 held-out seeds 53/67/71/83 mean loss 1.21 -> 1.16) (fit 2026-11-20: first contact earlier, at the line) x a blocked defender's chance to reach out for a runner going by him
  double runPress = 1.0;      // a ball carrier's tempo behind the line on a run (x top speed; 1 = flat out)
  double mesh = 1.0;          // > 0: the run exchange is a mesh both men arrive at together (PlaySim::mesh); 0: the old exchange
                              // (the back runs at the quarterback and takes it at his hip, standing; A/B and Tools/HandoffCal)
  double meshTempo = 0.72;    // x top speed the back runs to the mesh at (he takes it at a run; 0.8 on a stretch)
  double meshArm = 0.9;       // yd from the quarterback to the back's path at the exchange (hip to hip 0.6-1.0 m in the pack's handoffs)
  // the zone read's end (Sim/Carrier.cpp readEndSqueezes): 1 - he reads the play for his reaction time from the snap,
  // then squeezes the back or stays for the quarterback by the call (a QB spy stays), the quarterback's legs, the back's
  // path at his gap and his own play recognition (the snap's draw as before, now on his odds); 0 - the old coin flip at
  // the snap
  double readEnd = 0;
  double lbFill = 0.0;        // run keys: a linebacker fills downhill on run blocks before the handoff (x his top speed; 0: keyed on the handoff)
  double lbKeyT = 0.15;       // ... s after his reaction time
  double pursueAvoid = 1.0;   // pursuers steer around bodies in their path (look-ahead 1.5 + 2x this yd; 0: straight at the ball)
  double fallMu = 0.35;      // a tackled carrier's forward fall past his momentum's share (yd, mean; since 2026-11-29 the capture picked puts the ball down within Tune::tkSpotTol of it: Sim/Tackle.cpp)
  double lbRead = 0.8;       // read step: a zone linebacker on a run holds depth and shuffles with the flow until he reads it (x top speed cap; 0: drops)
  // read keys (Research/NextLevel/02 A4): linebackers and box safeties read the play from what they can see, not from
  // the play's type - the line (low and firing out is run, high hats in a set are pass; a draw's line shows pass for
  // drawSet s, play action's sells run while the fake lasts: keyOL) and the backfield (the ball handed or shown to a back
  // going by the quarterback is run, the quarterback set with it or still going back deep is pass: keyBack). Each man's
  // read - how sure he is it is a run - moves toward what the keys say at the rate his play recognition allows (a time
  // constant of keyTau s at 99, + keyTauK a point under). Every one of them takes his read step on every snap until he has
  // had his reaction time and keyStepT more; then a run read keeps a zone linebacker in it (coming downhill keyFill yd
  // while the ball is shown at the mesh), a pass read sends him to his drop, and a run read on a pass - the fake - pulls a
  // zone or man defender up the way play action's did (keyBiteK x his read past even). 0: the old reads, keyed on the
  // play's type (the read step on runs only, a fake on play action only).
  // OFF by default (2026-11-24, 200 games x seeds 11/29/41, held-out 53, on top of A1 + A5): the league stays in the
  // box (1.7 stats out against 1.0, loss 1.65 / 1.33 held out against 1.35 / 1.38) but the item's own marks go the wrong
  // way - play action's lift 1.51 -> 1.26 yd an attempt (nflverse x FTN 2023: +1.62), the draw 0.1 yd a carry over the
  // inside zone -> 0.3 under it - and 0.18 yd an attempt comes off every pass (the read step holds the underneath
  // droppers up on the quick game). A run read played downhill like play action's bite (keyZoneFill 1) gives the lift
  // back (1.44) but runs go for 4.7-5.0 a carry. Fit with readKeys 1 before turning it on.
  // Still OFF (2026-12-10, 200 games, held-out 53/67/71: 1.64 against 0.82): the first-down run spread 6.4 -> 11.3 (too
  // many 10-19 yd gains, too few 4-6), stretch 10+ yd runs 19 -> 24 % with a DB the first tackler 38 -> 48 %, and more stuffs.
  double readKeys = 0;
  double keyTau = 0.15;
  double keyTauK = 0.006;
  double keyStepT = 0.0;
  double keyOL = 0.4;
  double keyBack = 0.6;
  double keyBiteK = 3.0;
  double keyFill = 4.0;      // yd a linebacker in his read step comes downhill at a full run read while the ball is shown at the mesh
  double keySafety = 1;      // > 0: a safety in the box (within 9 yd at the snap) reads them too (0: the linebackers only)
  double keyPaLine = 0.5;    // what play action's line shows while the fake lasts (-1 pass set .. +1 a run block's fire-out)
  double keyZoneFill = 0;    // > 0: a run read before the ball is given sends a zone linebacker downhill at the back (the bite), not into the read step's hold
  double drawSet = 0.9;    // s a draw's line shows the read keys a pass set (0: its run blocks say run from the snap)
  double readMinT = 1.15;     // s into the play before a progression read can be thrown
  double quickMinT = 0.9;     // ... and a quick-game throw (0.7 before 2026-11-29)
  double paDrop = 1.0;        // x the drop a play-action quarterback takes after the fake
  double secondLong = 0.6;    // QB read bonus for a throw short of the sticks on 2nd and 10+ (he takes the underneath throw)
  double wrapBreak = 0.05;    // a wrapped carrier's chance to tear free mid-drive (before ratings and the stick)
  double scrambleK = 1.0;     // how readily a quarterback with a lane runs (x; raised to film scrambles)
  double qbTraits = 0;        // > 0: each CPU quarterback decides by his own traits (Sim/QBTraits.h); 0: every one as the league's centre
                              // (off: SimCalibrate 200 games, fit seeds 11/29/41 loss 1.11 -> 1.28, held-out 53 1.02 -> 1.09 - no
                              // better held out; sacks +0.08 a team game, ints -0.08, scrambles 5.48 -> 5.53 %; 2026-12-10)
  double scrCov = 0.35;       // coverage scramble: per second, once nobody has come open and the rush has left a lane
                              // (nflverse 2023: 5.4 % of dropbacks are scrambles at 6.7 yd; with only the pressure
                              // scramble it was ~1 %, and the plays that were scrambles became throwaways and sacks)
  double scrT = 2.7;          // ... s into the play before he looks to run
  double scrZoneT = 1.4;      // ... s past his reaction time a dropping zone defender takes to come up on a scramble
                              // (1.1 before 2026-11-29: set in his pocket, not walking up it, the scrambler starts a yard
                              // deeper and from a stand - 3.9 yd a scramble; 1.4: 5.7, held-out and 4 unseen seeds)
  double scrGrass = 8.0;      // ... and the yd of grass he needs past the line (nobody free to come up that close)
  double slideK = 0.654;        // a scrambling quarterback about to be hit past the line slides (chance; most do, the rest fight for it)
  double behindRoom = 3.0; // ... the yards to spare he needs on the nearest defender
  double yacNoise = 2.5;   // a receiver's path-reading noise after the catch (x a back's)
  double runNoise = 1.0;   // a ball carrier's path-reading noise
  double releaseRate = 5;  // per second: a pass-pro rep breaks up once the ball is caught away from the QB
  double hotRate = 1.0;  // (0.5 before 2026-11-29) how readily a QB with a free rusher closing gets rid of it (x the hazard)
  double outletPen = 0.4303; // how much a QB passes up a target at or behind the line
  double outletBase = 1.2;   // ... in his read, on top of it, until outletT into the play (he reads downfield first)
  double outletT = 2.4;
  double screenW = 0.85;     // (1.7 before the 2026-11-22 playbook expansion, which has five screens to the old one: behind-the-line share 21 % -> 14.4 %, base 15.4) x how often the CPU calls a screen (play calling, Game::cpuOffense; 1.0 gave screens 5.2 % of dropbacks, NFL ~9-10 %,
                             // and passes behind the line 13 % against 18). Refit 2026-11-19 with tackleBase / qbThresh / runShed / secondLong.
  double passProHold = 4.04;  // (3.8 before 2026-11-29) s a pass block holds before it starts to give
  double setLead = 0.5;  // s ahead of the rusher a pass blocker sets up on his path
  double setReach = 1.4; // yd beyond touching at which a pass blocker's punch lands (he is engaged)
  double runShed = 0.06;   // (0.048 before the block scenes of 2026-12-01: a defender off a run block now its capture's 0.25-0.4 s after it is decided, and a climbing blocker who leaves him first frees him with no shed; 0.06 / 0.072 / 0.08 -> stuffed runs 15.2 / 15.6 / 16.0 %, 4 seeds; 0.08 -> 15.8 over 12, the band's floor; 0.09 -> 16.4 / 15.6 over 12 in two builds a hair apart, 0.095 -> 15.8 on the capture's heading; off toward the ball, as the old shed - Block.cpp bkRelease - 0.055 / 0.065 / 0.085 -> stuffed 16.6 / 17.2 / 18.2 %, 4 seeds; 0.06 -> 16.5 % and 4.18 yd a carry over 12) run-block shed hazard base (per s; fit 2026-11-20)
  double lvl2Shed = 10.0;    // x that hazard for a linebacker or safety a lineman has climbed to (the second level)
  double lvl2Near = 1.36;    // ... and the yd the runner is from him when he works to get off it (a lineman's: 1.6)
  double rushEarly = 0.6;   // x the pass-rush shed hazard on 1st and 2nd down (the front plays the run first)
  double rushLate = 2.5;    // ... and on 3rd / 4th and 5+ (ears pinned back)
  double intBias = 2.6;   // (2.76 until 2026-11-30 round 3f: the 3e build came to 0.889 a team game over 12 seeds against the 3d
                          // build's 0.828 - not the hand point (+0.02, t 0.7, 8 seeds) nor the capture table (+0.005) nor which
                          // man the forecast reaches - a level shift taken back here; 2.3 before 2026-11-29: the pick now rolled once, at the release) a defender at the ball comes down with it (logit shift; NFL 2.35% of passes intercepted. 0.56 before only men with the ball in their hands' reach could intercept it - inHands, homeBall - 2026-11-21; 1.15 before eyes on the ball took the blind picks away - 54 % of them - 2026-11-24: 200 games x seeds 11/29/41, held-out 53: 0.78 -> 0.80 a team game)
  // eyes on the ball (Research/NextLevel/02 A2, Madden 26 / CFB 26's fix for "psychic" picks): a defender intercepts, or
  // breaks a pass up cleanly, only when he can see it - his body within eyesDeg of where the ball is coming from, or
  // within eyesDeg + eyesHead looking back over his shoulder once he has reacted to the throw and had eyesTurnT to turn
  // his head. A man defender on the target with his back to the ball (the trail man) does not turn: he runs with his
  // man and plays the hands as they come up (handsT before the ball gets there) - a late swipe at swipeK x the breakup
  // odds, never an interception, and dpiBlind x the interference risk. Every defender runs at a landing spot he reads
  // with an error (landErr yd at the release, scaled by his ball skills) that closes to nothing as the ball comes down.
  double eyesOn = 1;       // > 0: as above; 0: every defender at the ball plays it, and runs at its exact landing spot
  double eyesDeg = 90;
  double eyesHead = 90;    // (60 left the picks at 0.6 a team game even with every play on the ball a pick: too few men saw it)
  double eyesTurnT = 0.3;
  // > 0: a zone defender breaks on the throw as a man defender plays the catch - once he can see the ball (Sim/TrenchAndZone.cpp,
  // breakT). His eyes are on the quarterback, so his reactT x zoneReactK is enough with his body open to the ball; turned
  // away from it (a deep man running with a vertical) he turns his head first, eyesTurnT more. 0: he breaks on it at
  // reactT x zoneReactK whichever way he faces (2026-12-10, the proof package's legacy test: 122 of 410 zone defenders
  // 8+ yd from the receivers broke before they could see the ball, their bodies p50 137 deg off its line)
  // OFF by default (2026-12-10, Tools/Realism/refit_p6_trials.md, 400 games x held-out seeds 53/67/71/83/97/101; today's defaults 1.76, pooled 1.13): zoneSight 1
  // 1.89 (pooled 1.65) - 7.28 yd an attempt against 6.93; it wants zoneReactK refit with it
  double zoneSight = 0;
  double handsT = 0.4;
  double swipeK = 0.85;
  double dpiBlind = 3.0;   // (fit to hold accepted DPI at 0.35 a team game, as before; nflverse 2023: 0.50 flagged)
  double landErr = 2.0;
  double holdK = 0.06;       // holding: per second of a rep the defender is winning (x how badly)
  double holdShed = 0.003;   // holding: a beaten blocker grabbing as his man gets away
  double aiMoveK = 0.65;     // a CPU ball carrier's move is worth this much of a user's well-timed one (calibrated)
  double frontGap = 2.2;     // yd between the men on the defensive line, centre to centre, at least (0: as each set draws them)
  double smartBlock = 1;     // > 0: blockers read the play as it goes (pass-offs, blitz pickup, climbing to the man who matters)
  double edgeKeep = 9;      // > 0: a tackle keeps his edge rusher while within this many yards of him (0: the old rule)
  double lineOrder = 1;      // pass protection matches the line to the rushers in order across it (0: nearest first)
  // the quarterback's pocket as committed actions (QbAct; 2026-11-29, Research/ArchReview/03 phase 4): a free rusher
  // within pocketR yd moves him once the threat - the sum of pocketR less each one's distance - passes pocketMin; one
  // within escapeNear yd makes it an escape (and branches a move under way into one); an engaged end outside him, within
  // 5 yd and no more than climbEdge yd upfield of him (riding his tackle around the corner), makes him climb. Set hitchWait s with nothing there - or the man he reads coming open - he hitches up, at
  // most hitchMax times; slid more than recenter yd off his spot he slides back. His feet are set setSettle s after the
  // drop's plant, and a move's plant is plantU of the way through it (a hitch's, hitchPlantU).
  double pocketR = 4.5;
  double pocketMin = 0.4;
  double escapeNear = 2.3;
  double climbEdge = 3.5;
  double hitchWait = 0.6;
  double hitchPlantU = 0.2;
  double hitchMax = 2;
  double hitchBand = 0.5;    // (openness short of his bar at which the man he reads counts as coming open)
  double recenter = 1.6;
  double setSettle = 0.12;
  double plantU = 0.6;
  // the throw committed at the wind-up (PlaySim::windup): a human's is userWind x the CPU's, never under the captures'
  // quickest; a late switch of target only until switchLast s before the release, within switchDeg of the throw's line,
  // when the man thrown to is down or now covered past switchOpen (openness) and another is open by switchBy more
  double userWind = 0.8;
  double switchLast = 0.25;
  double switchDeg = 30;
  double switchOpen = -0.8;
  double switchBy = 1.5;
  double helpPen = 5;        // a pass-pro double team: how much the second blocker takes off the rusher (skill points)
  double helpBlock = 1;      // a pass blocker with nobody to block helps on the rusher next to him (a double team); 0 off
  // the CPU's pass rush moves through the user's contest (Sim/Trenches.cpp; Research/EAGameplay/04 A4). > 0: a CPU rusher
  // comes off his block only by a move he wins - the fitted shed hazard gathered since his last move is the base of its
  // odds (1 - exp(-H x exp(cpuMoveW (x - cpuMoveX0))), x the move's matchup as PlaySim::moveOdds rates a user's press);
  // he tries the first cpuMoveT0 s into the rep, the next cpuMoveGap s on (to a half more), while his energy lasts (the
  // user's costs), at once with the quarterback in reach; a blocker reads a kind of move tried on him: moveAdapt logit a
  // time (the user's presses too). 0: the hazard decides the win and the moves are shown, as before. (200 games x 4 seeds:
  // fit loss 1.107 -> 0.771 on 11/29/41, held-out 53 1.024 -> 0.505; sacks a team game 2.95 -> 2.48, pressured 31.8 -> 29.4 %)
  double cpuMoves = 1;
  double cpuMoveW = 0.5;
  double cpuMoveX0 = -0.6;
  double cpuMoveT0 = 0.5;
  double cpuMoveGap = 0.9;
  double moveAdapt = 0.5;
  // a tired man in a block (Research/EAGameplay/04 A7): his block or rush skill in the rep is this share less at full
  // fatigue (Player::fatigue, 0..1). 0: fatigue only slows him, as before
  // OFF by default (2026-12-10): linemen are little tired at the snap (fatigue p10/50/90 OL 0 / 0.07 / 0.21, DL 0 / 0.05 /
  // 0.15), so 0.08 is about a skill point - held-out moved 0.82 -> 1.12 at 200 games, which is the gate's own noise
  double blockFat = 0;
  // leverage at engagement (Research/NextLevel/02 A5, the "suction" fix; Madden 26's head leverage): a block forms only
  // where the blocker has the angle. A defender already past the blocker's hip (more than levHip yd beyond his middle on
  // his line to the defender's goal - the quarterback, the ball) is not blocked: the blocker gets a hand on him at most (levGrabHold of
  // holding risk) and is beaten. The rep's edge (skill points to the blocker) is no longer a roll of N(0, 7): levK points
  // a yard the defender is nearer square in front of him than levCen (past it the defender has the edge; at most levCap
  // either way), less levClose a yd/s the defender comes at his goal past 2.5 and, for a pass blocker, levSet a yd/s he is
  // still moving past 1.5 (late to his set), plus N(0, levSd). 0: the old roll, a block wherever the bodies met.
  // (fit 2026-11-24, 200 games x seeds 11/29/41, held-out 53: levCen 0.6 / levHip 0 had the defender the edge on average
  // - 1.7 points - and the rush everywhere: pressure 38.6 %, sacks 7.1 %, 8 box stats out; levCen 0.9 / levHip 0.3:
  // pressure 33.0 %, sacks 6.8 %, 1 out, loss 3.2 -> 1.35 on the fit seeds and 3.0 -> 1.4 held out)
  double leverage = 1;
  double levHip = 0.3;
  double levGrabHold = 0.02;
  double levK = 6;
  double levCen = 0.9;
  double levCap = 8;
  double levClose = 1.0;
  double levSet = 1.5;
  double levSd = 4;
  double throwStyle = -1;    // >= 0: the CPU quarterback throws the user's pass types (0 bullet, 1 lob, 2 high, 3 low; a
                             // man inside 6 yd gets the shovel), for a filmed check (-1: his own calibrated throws)
  double kickBlock = 0;      // > 0: the chance a punt or field goal is blocked, for a filmed check (0: the real rates)
  // a field goal / extra point played (Sim/PlaceKick.cpp; nflverse 2023: 1.7 % of field goals blocked - 0.4 % under 30
  // yd, 2.9 % from 50+ - and 0.65 % of extra points). Blocks are not rolled: a rusher's hand has to be where the ball is.
  // (fit 2026-11-22 with scratch KickCal, 3000 kicks a length bucket: blocked PAT 0.60, FG 0.47 / 1.03 / 1.93 / 3.17 %)
  double fgShed = 0.085;     // per s: an interior rusher's shed hazard against field goal protection (step and hinge)
  double fgEdgeK = 1.0;      // x an edge rusher's get-off quickness off the wing
  double fgReach = 1.36;     // a defender's hands up: x his height (standing reach, the arms stretched at the ball)
  double fgJump = 0.45;      // the jumper's leap at the line (yd at the top)
  double fgElevSd = 3.5;     // the kick's launch angle: spread (deg) about the kicker's line for its length
  double fgOpT = 1.30;       // snap to the foot on the ball (s; NFL operation 1.25-1.35)
  double fgPatRush = 0.65;   // x the rush's shed hazard on an extra point
  double fgPlay = 1;         // > 0: field goals and extra points are played (Sim/PlaceKick.cpp); 0: the old roll (A/B)
  double forceInt = 0;       // > 0: the chance a pass with a defender near the receiver is rolled an interception (film only)
  // the plays on a pass committed at the release (PlaySim::commitPass): the committed man may be planTol yd off his
  // spot at the play (a bump) and it stands; a human's man can change it until freezeT s before the play; a human pressing
  // for the ball adds userPlayBall to his odds (logit)
  double planTol = 0.5;
  // the commit's model of the arrival (fateRunTo): where a man will be is his run carried on, blended toward running
  // straight at the ball's landing - fcKr for the receiver, fcKd for a defender (after his reaction); the receiver's
  // catch odds read fateBias easier than the model's spread of where the men will be puts them
  // (fit 2026-11-29 with the plays committed at the release, 200 games x seeds 11/29/41, held-out 53: fcKr 0.9, fcKd 0.6,
  // fateBias 0.3, intBias 2.3, tightShort 2.51944, contested 0.45, midContest 1 before - the old values were for a forecast
  // that a second roll 0.4 s out and the plays at the ball then overturned)
  double fcKr = 0.8356;
  double fcKd = 0.85;
  double fateBias = 0.8;
  // a defender's own play on the ball ahead of the receiver (in the lane, first to it): logit shift. The commit only keeps
  // the plays his legs can make (the arrival model runs him flat out from his read), so the odds of one are read higher
  // (2026-11-29, 200 games x seeds 11/29/41/53: 0 / 0.6 / 1.2 -> 0.56 / 0.71 / 0.91 interceptions a team game, NFL 0.80)
  double defPlay = 0.9;
  // tackles committed at reach time (Sim/Tackle.cpp, 2026-11-29): a tackler and the man with the ball meet - the one roll
  // made - once the sim's own law has the tackler at the capture's contact this many s ahead (a CPU-only meeting, frozen
  // at its commit); the capture picked puts the ball down within tkSpotTol yd of where the momentum would (else the
  // nearest), from among those filmed within tkAngTol deg of the approach
  double tackleCommitT = 0.4;
  // ... and a meeting with a human's man in it (carrier, tackler or assist) is committed this far out when the geometry
  // allows, and frozen only this close to the contact, so his press inside about half a second still counts (it is
  // committed again - a new roll - and the capture re-picked); in reach already, whatever the geometry leaves (2026-11-29;
  // the freeze was 0.35 s before, with the commit at 0.4: a 0.07 s median window, none on 30 % of meetings)
  double tkCommitHuman = 0.7;
  // a pass caught (or picked) is his once the ball is in to his body: the catch captures the renderer plays bring the hands
  // to the torso 0.07-0.40 s after the hands meet the ball (p25-p75 over the 1000-odd catches of 28 test games, the hand
  // within 0.30-0.35 m of the hips-neck line, 2026-12-02), and the drawn ball goes from the hands into the carrying arm over
  // this. A tackle committed on him makes its contact no sooner than this after the catch (2026-12-02: before it, the tackle
  // capture took his body on the catch's own frame - 7-8 % of catches, the drawn ball left off his hands)
  double catchSecure = 0.3;
  // the quarterback's hitch up into the throw (m; the side-on step-up captures travel 1.3-1.6 m: 0.85 before 2026-11-30)
  double hitchLen = 1.4;
  double tkFreezeHuman = 0.2;
  // a player's press in the hit graded (Sim/ContactGrade.h, 2026-12-10): his hit stick, lunge, wrap, truck or stiff arm
  // judged by its time against the committed contact and by its angle, the grade scaling the move's effect on the roll
  // (a poor hit stick whiffs more, a perfect one jars the ball more); a press inside the freeze shifts only what the
  // capture does not show (the fumble, the big hit) or is refused with a cue. 0: the old yes / no windows. Players only:
  // a CPU game is the same either way.
  double contactGrade = 1;
  // block scenes committed ahead (Sim/Block.cpp, 2026-12-01): a rusher's win, a stoned move, a run block's pancake and a
  // defender off a run block are each committed to a block capture (BlockCaps.h) its own lead ahead of the moment (the
  // capture's contact-to-win time, 0.25-0.4 s) and both men moved on its root paths meanwhile; the engaged pile's velocity
  // eased in over bkPileTau s. 0: the sheds, pancakes and moves of before, at once (the pile set each tick).
  double blockScenes = 1;
  double bkPileTau = 0.2;
  // a stoned move's scene drives the pair on its capture (1), or is shown only - its capture played over the sim's pile (0)
  double bkStonedDrive = 0;
  // a pass rep broken up because the ball was caught away from the quarterback takes effect at once (1), not as a scene (0):
  // as a scene the rushers turned to chase up to 0.4 s late - YAC 4.86 -> 5.16 a catch, YPA 7.14 -> 7.26, 1.53 -> 1.47
  // tacklers a tackle (12 seeds); at once, YAC 4.86 and YPA 7.18 again (4 seeds)
  double bkCatchBreak = 1;
  // a run block held is a two-man scene too (Research/EAGameplay/04 A5): > 0, once a run rep has held bkDriveHold s with
  // the blocker winning (the pile's push under -bkDrivePush) it is committed to a drive / reach capture (kRunOff, kRunReach),
  // with 2 an even rep (|push| at most that) too, to a seal (kRunSeal); the one whose defender travels nearest the sim's pile
  // over the scene, 0.6 s to bkDriveMax s of it, and both men ride its root paths; the rep's hazard runs on, and a shed or a
  // pancake cuts it short. At its end the rep is the sim's pile again (and the next scene may come). 0: the sim's pile and
  // the one-man loops. (Off: 2 held 38 % of run-block seconds on a capture, ypc and stuffed runs no different over 200 games
  // x 4 seeds, but fit loss 0.771 -> 1.263 and held-out 0.505 -> 0.537; 1 gave 4.31 -> 4.10 ypc over 60 games.)
  double runDrive = 0;
  double bkDriveHold = 0.4;
  double bkDrivePush = 0.2;
  double bkDriveMax = 1.2;
  double tkSpotTol = 0.5;
  double tkAngTol = 35;
  // a broken tackle's (or a stumble's) carrier held on his capture's path: 0 a fixed 0.5 s (Tackle.cpp kCarHold, before
  // 2026-12-10); 1 his capture's own recovery - back in his stride (Sim/TackleRecover.h, Tools/Anim/tackle_table.py) -
  // held to carRecMin..carRecMax s (and never past the capture's path). SimCalibrate 200 games, loss (fit 11/29/41,
  // held-out 53): 0 1.107 / 1.024, 1 0.769 / 1.000 (ypc 4.22 -> 4.24), 1 with carRecMin 0.4 1.044 / 0.895
  double carRecover = 1;
  double carRecMin = 0.2;
  double carRecMax = 1.2;
  // balance as a committed fate (2026-12-10): of the meetings broken through contact by no move of his, this share are a
  // stumble - the carrier staggers on a Stumble capture's path (one that keeps him up, filmed near his speed, on the
  // tackler's side) for its recovery, the tackler on the broken tackle's part - and the next meeting on him inside the
  // stagger gets stumbleTk on the tackle logit. 0: off (the draw is not read). With carRecover 1, loss (fit / held-out):
  // 0 0.769 / 1.000, 0.3 0.904 / 0.678, 0.6 1.074 / 0.576 (ypc 4.24, 4.24, 4.23)
  double stumbleP = 0.3;
  double stumbleTk = 0.6;
  double freezeT = 0.35;
  // (0.5 flat for any press inside 0.6 s until 2026-12-10: now the most a press is worth, graded below - Sim/PassInput.cpp)
  double userPlayBall = 0.8;
  // the user's press for the ball graded (Sim/PassInput.cpp; feel numbers, not fitted - no NFL figure exists for a button):
  // full in the pressWin s before the freeze, less the earlier it comes (to pressFloor of it over pressFade s more), nothing
  // after the freeze; a receiver's x (1 - pressTight x the coverage's tightness at the catch)
  double pressWin = 0.25;
  double pressFade = 1.0;
  double pressFloor = 0.25;
  double pressTight = 0.6;
  // the user receiver's catch type (Madden's, picked while the ball is in the air): logit on his catch odds - possession
  // catchPoss; run after the catch catchRac (x 0.3 uncontested); aggressive catchAggro contested (and catchAggroPbu off the
  // defender's breakup: he high-points it), catchAggroOpen uncontested - the speed he keeps through the catch (possession
  // keepPoss in all; run after the catch keepRac more), x the knock-out risk (koPoss / koRac / koAggro), and the layout
  // an aggressive catch lays out for past aggroDiveD yd (possession and run after the catch never do); a catch in stride
  // over the shoulder from racShoulder yd past the line on a run-after-catch catch (12 otherwise)
  double catchPoss = 0.45;
  double catchRac = -0.5;
  double catchAggro = 0.5;
  double catchAggroPbu = 0.4;
  double catchAggroOpen = -0.25;
  double keepPoss = 0.08;
  double keepRac = 0.22;
  double koPoss = 0.5;
  double koRac = 1.6;
  double koAggro = 1.3;
  double aggroDiveD = 0.8;
  double racShoulder = 4.0;
  // the user defender's play on the ball: a swat - swatK on his breakup odds, never a pick; a pick - pickRisk off the
  // breakup odds (he plays the catch, not the hands) and pickInt on his interception odds
  double swatK = 0.6;
  double pickRisk = 0.3;
  double pickInt = 1.2;
  // a knock-out at the catch (Research/EAGameplay/03 Adopt 9): the defender the commit has at the catch point with him
  // (within koReach yd) jars a caught ball loose - a drop, committed with its odds (Ball::fcKoP): logit koBase + his tackling
  // and strength over 70 / 10 - the receiver's catch in traffic over 70 / 20 + koTight x the tightness, + koSwat for a user defender's swat, x the receiver's catch type.
  // Rolled when a human's man is in it with a press; koCpu > 0 rolls it on CPU-only plays too (off: the fit has none)
  double koBase = -3.0;
  double koTight = 2.0;
  double koSwat = 1.2;
  double koReach = 1.0;
  double koCpu = 0;
  // the user's lead on the throw (the left stick in the windup): the aim moves up to leadMax yd that way before the
  // quarterback's error is added (his ratings still place it)
  double leadMax = 2.0;
  double fumbleK = 0.85;         // (0.704 before 2026-11-29: one roll a meeting) x the fumble chance at a tackle (> 1 to film fumbles; 0.65 holds fumbles lost near the NFL's 0.45 a team game)
  // (0 since the merge, 2026-12-10: on the 6 x 400 held-out gate the merged defaults lost 2.14 (pooled 1.33) with it on,
  // 1.26 (0.86) with it off - ypa 6.78 -> 6.88, comp 63.1 -> 63.7 %; and in a league played without a week to heal it put
  // the injuries on the men still standing: a whole roster hurt, pass plays overturned 4.2 % against 3.2 %)
  double wear = 0;           // > 0: the hits a man takes wear his body regions (Sim/Wear.h): ratings a little lower, injuries follow the hits; 0: the flat injury roll
  double wearK = 1;          // x the wear a hit does (ASSUMED scale)
  double wearFx = 0;         // x the rating points wear takes off (0: wear drives only the injuries)
                              // (0: with the points on, held-out 53 1.02 -> 2.54 at 0.5, 1.40 at 1 - yards a carry 4.18 -> 3.97; the
                              // injuries alone: fit 1.11 -> 1.63, held-out 1.02 -> 0.70; 200 games x 11/29/41 + 53, 2026-12-10)
  double wearInjFloor = 0.5;  // share of a man's injury chance that does not depend on his wear
  double wearInjRef = 16;     // the league's mean wear (summed regions) at the injury roll: the rest is his wear over this
  double wxPlay = 0;         // > 0: rain and snow cost footing (softer cuts, slips) and grip, and the CPU calls for them (Sim/WeatherPlay.h); 0: weather as before
                              // (off: fit seeds 1.11 -> 1.22, held-out 53 1.02 -> 1.27 - only the 14 % wet games move, the rest is
                              // injuries carried game to game reshuffling the league; 200 games x 11/29/41 + 53, 2026-12-10)
  double abilities = 1;      // Superstar / X-Factor abilities in play (Abilities.h); 0: every man plays as his ratings
  // with abilities in play the league's stars are better than their ratings, so the league average is held where the NFL
  // has it (the stars stand above it, the rest a shade below): a tackle logit and a throw placement factor for every man
  // (fit with SimCalibrate, abilities on; with them off neither applies and every play is as it was)
  // (refit 2026-11-19 over seeds 11/29/47/83, held-out 101: 1 box stat out against 3 with 0.12 / 1.05)
  double abilTackle = 0.28;  // (refit 2026-11-19 on seeds 11/29/41 with accBase, qbDecay, intBias after the league parity change)
  double abilAcc = 1.04352;
  double runJobs = 1;  // > 0: runs block as drawn - pulls, kick-outs, lead blocks, down blocks (RunScheme::jobs / down); 0: every man by the line's rules
  double jobEdge = 10;  // skill points a kick-out / trap block gets for its angle (an arc 3/4 of it, a wrap or lead half)
  // > 0: gap runs block down on the play side and hinge on the back side (RunScheme::down) by shifting each lineman's pairing a gap
  // inside. Off: as a cost shift it left the man over a puller's vacated gap free - power 3.2 / counter 3.5 / buck 3.8 yd
  // against 3.8 / 4.6 / 5.1 with the pulls alone (probe, 600 snaps each, 2026-11-22); pullers' gaps want a real
  // back-block / hinge rule before it goes back on.
  // (2026-12-10 probe: no man was left without a blocker at the snap; the back side's shift a gap play side handed the
  // back-side end to the center, who chased him into the backfield - a third of the back side not on his man at 1 s, 22 %
  // of the front never blocked against 9 %. 2: the play side blocks down, the center back half a gap, the back side keeps
  // the man over and outside it - PlaySim::downShift, Sim/TrenchAndZone.cpp). Its down blocks drew half the edge and push
  // of a man-on block (0.9 against 2.4 points), so the play side's down block gets downEdge for its angle: block for block
  // the same edge and push then, but power still 3.8 yd a carry against 4.0. OFF by default (2026-12-10, Tools/Realism/refit_p6_trials.md, 400 games x held-out seeds 53/67/71/83/97/101; today's defaults 1.76, pooled 1.13):
  // downBlock 2 + downEdge 5 held-out 1.79 (pooled 1.04), a tie.
  double downBlock = 0;
  double downEdge = 5;    // (2) skill points a play-side down block gets for its angle on the man inside (a kick-out's jobEdge is 10)
  // combo blocks (Research/NextLevel/01 #4, 02 1.3; the two-man run block): on a run, an uncovered lineman - one the
  // line's rules left with a linebacker and nobody on the line in front of him - works with the covered lineman beside
  // him (on a zone run the play-side one first) on that man's down lineman: the double drives him off the ball, both
  // with their eyes on the backer. When the backer comes downhill to within comboNear yd of the double or to comboFill
  // yd of the line, comboT s after the double formed, or once the ball gets to the line, the one of the two on the
  // backer's side comes off and climbs to him; the other keeps the down lineman. A double that has not formed by
  // comboLate s is given up (the helper climbs). 0: each man takes his own at the snap, the uncovered one straight up;
  // 1: the zone runs' combos (inside zone, stretch); 2: gap runs and draws double too.
  // OFF by default (2026-11-25, 200 games x seeds 11/29/41, held-out 53): zone-only combos form on 90 % of the pairs set
  // (1.45 a run) and the climber gets a hand on his backer on ~45-50 % of climbs, but the held-out loss goes 1.19 -> 1.26
  // (fit seeds 1.60 -> 1.59) and the league's yards a carry fall 4.29 -> 4.25 (every run: 4.29 -> 4.05, gap runs 4.37 ->
  // 3.88 - the uncovered man is later to the second level than when he went straight up). A refit of runShed / lvl2Shed
  // / engArmK with combos on overfit (1.59 -> 1.16 on the fit seeds, 1.96 against 1.26 held out). The render side has
  // no two-man run-block capture playing yet (01 #4). Re-tested on readBlocks 1 (2026-11-25): held-out 0.98 -> 1.59.
  // ON (2026-11-25, on the run-family call mix and armPen 2, 200 games x held-out seeds 53/67/71/83): loss 1.28 -> 1.09;
  // with matchCov 1 as well 1.21, with gapFit 2 1.42, all three 1.53 (matchCov alone 1.21, gapFit 2 alone 1.28, stunts
  // 0.15 1.30): combos on, the others off. Middle runs 1.61 -> 1.36 yd a carry (NFL 3.70) - the loss gain is elsewhere.
  double comboBlock = 1;
  double comboT = 0.1;
  double comboNear = 3.0;
  double comboFill = 2.0;
  double comboLate = 1.0;
  double comboDeclare = 1.5;  // ... or the backer comes downhill faster than this (yd/s; 0: not read)
  double comboReach = 0.9;    // yd past touching at which the climber's block on the backer lands (a run block's: 0.3)
  // the double's hold (> 0: a real combo): the two stay on the down lineman at least comboHold s, then one climbs once the
  // lineman is controlled (driven comboDrive yd off his spot, or losing the rep by comboPush), the backer commits (the
  // comboNear / comboFill / comboDeclare reads above) or the ball gets to the line - and by comboMax s at the latest.
  // 0: the old rule (comboT s after the double formed, or the backer's read, whichever first).
  // (2026-11-25, 200 games x seeds 53/67/71/83 with engArmK 1.5: the double holds 0.82 s - it was 0.07 - middle runs 1.58 ->
  // 1.77 yd, stuffed 18.8 -> 17.4 %, edge share 36.9 -> 34.9 %, the climber on his man 49 -> 40 %. A blocked man's arm tackles
  // still end about half of the middle runs, by the single-blocked men beside the double: dblArm 0 changed nothing)
  double comboHold = 0.8;
  double comboMax = 1.1;
  double comboDrive = 0.6;
  double comboPush = 0.4;
  // x a blocked man's arm-tackle chance with two blockers on him (both his arms are taken up; 1: as with one)
  double dblArm = 1.0;
  // a pass batted at the line: a lineman gets his swipe at it from this far (yd, flat) from the ball in its first 0.35 s
  double batReach = 0.8;
  // backs read their blocks (Research/NextLevel/02 A7): a blocked defender is a danger to the runner on the side of him
  // his blocker is not on (his head is free there: readOpen x the free defender's weight) and hardly at all behind the
  // block (readShut), more when he is winning the rep; a back presses the play's aiming point (readPress x the yards he
  // drifts off it) until he is readPressD yd from the line, then cuts off what he sees; on a gap run he follows his lead
  // blocker or puller (readLead per unit of heading toward the man's back) until that man has his block. 0: an engaged
  // defender weighs 0.25 wherever he is, the aiming point barely counts (0.05 a yd).
  // ON (2026-11-25, 200 games x seeds 11/29/41, held-out 53): held-out loss 1.33 -> 0.98, box stats out 2.0 -> 2.0, yards
  // a carry 4.28 -> 4.44 (NFL 4.3 +- 0.2), 1st-down run shape TV 8.9 -> 8.5; the fit seeds went the other way (1.65 ->
  // 1.89), so the gain is inside the seed noise. With stunts on as well the held-out loss was 2.0: not both.
  double readBlocks = 1;
  double readOpen = 0.6;
  double readShut = 0.05;
  double readPress = 0.25;
  double readPressD = 2.5;
  double readLead = 0.8;
  // The run game's shape (2026-11-25; SimCalibrate gap.*, nflverse 2023 run_gap classes). Designed runs by where they
  // went: middle 23.7 % at 1.51 yd a carry (NFL 26.4 %, 3.70), guard 19.5 % 4.44 (26.0, 4.07), tackle 14.8 % 5.98 (22.6,
  // 4.07), end 42.0 % 5.77 (24.3, 4.88). Why: stretch calls are 29 % of the designed runs and 90 % of them go outside (the
  // call mix alone puts 26 % of all runs at the edge), gap runs bounce outside 38 %; inside zone and draws are stopped at
  // the line 40 % of the time, 54 % of middle runs by a blocked lineman's arm tackle (engArmK 2.0, ~90 % of them made).
  // The knobs below go at those; none of them, alone or fitted together with tackleBase / runShed / engArmK on the fit
  // seeds (a run-gap term in fit.py --gap-w), beat the held-out loss, so all stay neutral: armSide 1 lifts the middle to
  // 2.3 yd and armPen 2 puts missed tackles in PFF's band (9.8 -> 11.4 %) and the fit-seed loss 1.89 -> 1.52, but held
  // out 0.98 -> 2.4 / 1.33; stretchAim 0.75 and the edge-only gapFit 2 do not move the edge share at all.
  // a blocked defender reaches for a runner going by only on his free side: not when his blocker is between them (the
  // runner's direction from him within acos(armShut) of his blocker's). 0: from wherever he is engaged.
  double armSide = 0;
  double armShut = 0.2;
  // the box score's passes defensed: a contested incompletion (the defender at the catch point, the receiver failing to
  // hold it with him there) goes down as broken up by him when he was within pdCredit yd as near the ball as the receiver
  // (facing it or playing through the hands) - as the NFL's charters credit one (nflverse 2023: 30.7 % of incompletions, 10.2 % of attempts).
  // Counting only: the ball is as incomplete as before. 0: only a rolled breakup is one.
  // (2026-11-25, 100 games seed 11: breakups 5.47 -> 7.83 % of attempts, passes defensed 8.2 -> 10.6 % (nflverse 12.5
  // with interceptions); every contested incompletion credited reaches only 8.3 %: the rest of the NFL's gap is balls
  // the sim throws off target or has dropped with nobody at the catch point)
  double pdCredit = 1.0;
  double runNearShed = 3.2;
  // (2.0 on the run-family call mix, CallAdapt.h runFamilyW, 2026-11-25: 200 games x held-out seeds 53/67/71/83, loss
  // 1.60 -> 1.28 against 1.1; middle runs 1.47 -> 1.61 yd a carry)
  double armPen = 2.0;       // a blocked man's arm tackle: this much off the tackle logit (an arm free, not a wrap)  // x a run block's shed hazard with the runner within reach of the man (lvl2Near / 1.6 yd)
  double stretchAim = 1.0;  // x a stretch / outside zone's drawn aiming point (the drawn ones sit 5 yd out, past a tight end)
  // gap integrity and force / contain (02 A8): at the snap each man in the front has a gap (the down linemen the gap
  // nearest their alignment, the backers the rest, nearest first), and the outermost man of the front on each side sets
  // the edge. On a run, until the ball crosses the line, a free defender fits his gap - he slides with the back at most
  // gapGive yd off it and goes at him once he is within gapCommit yd of it - and the edge man keeps the runner on his
  // inside shoulder (outside him by containW yd) until the back has turned it inside him; past the line everyone runs
  // to the ball as before. 0: everyone pursues the ball from his read.
  // OFF by default (2026-11-25, same protocol): the edge works - stretch runs bounced outside the aiming point 33 % ->
  // 6 %, runs turned back inside 13.9 -> 17.5 % - but a front that holds its gaps is late to the ball everywhere else:
  // yards a carry 4.28 -> 4.82, held-out loss 1.33 -> 4.70 (gapFlow 1 / gapGive 2: 4.83, 6.97). Needs the tackle and shed
  // constants refit with it, or fits that release on the back's commitment rather than at the line. Re-tested on
  // readBlocks 1: gapFit 1 held-out 0.98 -> 9.86 (5.0 yd a carry), gapFit 2 (the edge only) 1.43.
  // ON, the edge only with its release (2026-12-10, Tools/Realism/refit_p6_trials.md: 400 games x six held-out seeds,
  // 53/67/71/83/97/101): gapFit 2 + gapRelease 45 held-out loss 1.76 -> 0.75 (pooled 1.13 -> 0.51), better on all six
  // seeds, 4.20 -> 4.25 yd a carry. gapFit 1 is still a step late everywhere: the inside fits hold gaps that flow with
  // an outside zone back instead of scraping, stretch 6.5-7.0 yd a carry and 10+ yd runs 26-28 % (probe), with the
  // release at 25-45 deg, gapFill 0.5 or gapFlow 1.2 / gapGive 2.5 alike.
  double gapFit = 2;          // (1: gaps and the edge; 2: the edge only, the inside men pursue as before)
  double gapGive = 1.2;
  double gapCommit = 2.0;
  // ... and the fits' release (Research/EAGameplay/04 A1): > 0, a fit lets go once the back has committed to a gap -
  // running at the line (within 4 yd of it, 2.5 yd/s or more) no more than gapRelease degrees off straight up the field -
  // and the edge man once he has turned it up inside him; then everyone runs to the ball. 0: only once the ball is past
  // the line (or 1.6 s after the run was read), as before
  double gapRelease = 45;
  double gapFill = 0;     // > 0: a backer fitting his gap comes downhill to this many yd off the line (0: he holds his 1.2-3 yd)
  double gapFlow = 0.8;   // x the back's move across from the ball that the front's gaps slide with him (0: fixed gaps)
  double containW = 1.2;
  // match coverage (02 A11; Madden 26's Cover 3 Match / Quarters / Cover 2 rules), by the receivers' numbers from the
  // outside at the snap: Cover 3 - the curl / flat man carries #2 up the field to matchCarry yd, the hook man the inside
  // vertical (#3) the same, then each passes him on and sinks back into his zone; Quarters - the inside safety reads #2:
  // vertical past 7 yd he has him man to man, anything else and he helps over #1; Cover 2 - a corner with nobody in his
  // flat sinks under #1 going deep, and the Tampa Mike carries a vertical down the middle. 0: spot drops and the nearest
  // threat, as before.
  // OFF by default (2026-11-25, same protocol): held-out loss 1.33 -> 1.69 (fit seeds 1.65 -> 1.70), box stats out 2.0 ->
  // 1.0. Quarters is where it shows: completions 71.6 -> 69.2 %, 8.05 -> 7.71 yd an attempt, broken up 3.7 -> 4.7 %;
  // Cover 3 70.1 % (71.9). League breakups 5.45 -> 5.30 % (NFL 10.2): it does not close that gap by itself.
  // Re-tested on readBlocks 1 / pdCredit 1: fit seeds 1.89 -> 1.55, box stats out 2.0 -> 0.75, Quarters breakups 5.5 ->
  // 6.4 %, but held-out 0.98 -> 1.36: still off.
  // 2026-12-10 (2026-12-10, Tools/Realism/refit_p6_trials.md, 400 games x held-out seeds 53/67/71/83/97/101; today's defaults 1.76, pooled 1.13): matchCov 1 alone 1.43
  // (pooled 0.80), better; on top of the edge (gapFit 2, with stunts 0.15) 1.10 against the edge alone's 0.75: still off.
  double matchCov = 0;
  double matchCarry = 11;
  // defensive line stunts (02 A12): on a passing down (2nd & 8+, 3rd / 4th & 5+) the front runs a twist this share of the
  // time, stuntEarly x it on other downs - tackle-end, end-tackle or tackle-tackle: the penetrator crosses his partner's
  // face first, the looper jabs upfield stuntJab s and comes round behind him into the gap he left. 0: no stunts (a
  // stunt is rolled on the play's rng only when this is on). A stunt man cannot be blocked by the man the protection gave
  // him at the snap while the twist is on (the pick); a blocker takes the penetrator coming into his gap (the pass-off).
  // OFF by default (2026-11-25, same protocol): 0.25 - 13 % of dropbacks, 27 % of twists won, pressure 35.4 % on them
  // against 35.9 without, sacks 6.1 %, 1.7 pass-offs a twist (0.12 otherwise) - held-out loss 1.33 -> 1.40; 0.15 - 7.8 %
  // of dropbacks, fit seeds 1.65 -> 1.44, held-out 1.327 -> 1.332 (a tie, so off by the rule; the first one to try on).
  // Re-tested at 0.15 on readBlocks 1: fit seeds 1.89 -> 1.89, held-out 0.98 -> 2.06.
  // 2026-12-10 (2026-12-10, Tools/Realism/refit_p6_trials.md, 400 games x held-out seeds 53/67/71/83/97/101; today's defaults 1.76, pooled 1.13): 0.15 alone 1.38 (pooled
  // 0.88), 7.8 % of dropbacks, 1.7 pass-offs a twist; with the edge and matchCov 1.10 against the edge alone's 0.75: off.
  double stunts = 0;
  double stuntEarly = 0.3;
  double stuntJab = 0.4;
};
Tune& tune();
/** Set a tune field by name; false if there is none. */
bool setTune(const std::string& name, double v);

enum class Precip { None, Rain, Snow };
inline const char* precipName(Precip p) { return p == Precip::Rain ? "rain" : p == Precip::Snow ? "snow" : "none"; }

struct Weather {
  double windX = 0;  // yd/s, in WORLD frame (+x = toward east end zone)
  double windY = 0;
  Precip precip = Precip::None;
  double tempF = 60;
};

enum class Side { Off, Def };
inline const char* sideName(Side s) { return s == Side::Off ? "off" : "def"; }

enum class EntState { Pre, QB, Route, PassBlock, RunBlock, Rush, Man, Zone, RunFit, Carrier, Pursue, Convoy, Down, Idle, Spy, Fake };
const char* entStateName(EntState s);

/** Animation state for the renderer ("idle","run","throw","juke","tackle","block","kneel","catch","down","dive","celebrate"). */
enum class Anim { Idle, Run, Throw, Juke, Tackle, Block, Kneel, Catch, Down, Dive, Celebrate };
const char* animName(Anim a);

/** The highlight stick. A ball carrier's moves (the renderer plays Anim::Juke with the move's own clip): a juke (a
 *  sharp cut), a spin (a full turn out of a tackler's arms), a truck (the shoulder lowered into a man in front), a stiff
 *  arm (a hand to the chest of a man coming from the side), a hurdle (over a man going low). A defender's: the hit
 *  stick (a lunge into the carrier for a big hit: it stops him dead and jars the ball, a whiff leaves him on the turf)
 *  and the cut (a low tackle at the legs: it beats a truck, a hurdle beats it). Each is live for a fraction of a
 *  second (moveWindow) and changes the tackle odds of a contact in that time by who has the leverage. The tackle stick's
 *  other two (a player's only; Sim/ContactGrade.h): the lunge (a long reach at the man: further, more misses) and the
 *  wrap (a short, sure form tackle: fewer broken, no big hit, no ball jarred loose). The stutter (a
 *  user's carrier only, Sim/Carrier.cpp): a gather that breaks the men closing on him down and makes his next move,
 *  inside half a second, a bigger one; it changes no tackle odds itself. */
enum class Move { None, Juke, Spin, Truck, StiffArm, Hurdle, Hit, Cut, Lunge, Wrap, Stutter };
const char* moveName(Move m);
double moveWindow(Move m);

/** The quarterback's footwork from the snap to the throw, in the mocap pack's vocabulary (Saved/QBInv/qb_metrics.json):
 *  every move is a committed action with a start, a planned length and a path inside what the pack's captures show, and
 *  between moves he is set. Drop: the dropback (QbDrop says which). Set: feet set, open-ended. Hitch: a step up into the
 *  throw (0.8-1.2 s, 1.3-1.6 m: the side-on step-up captures' own). Climb: up into the pocket away from an edge rush (1.0-1.6 s, 1.2-1.8 m). SlideL / SlideR:
 *  across the pocket away from an inside rush (+y / -y, offense frame; 0.6-1.8 s, 0.6-2.5 m). Drift: back from a rush in
 *  front (0.9-2.1 s, 1.4-2.8 m). Escape: out of a closing pocket, still to still (0.8-2.0 s, 1.0-4.0 m). Reset: the feet
 *  set again after a move (0.5 s in place). Throw: the wind-up's own step toward the target (PlaySim::pendingThrow). Pump:
 *  a pump fake. Tuck / EscapeRun: the start of a scramble from a set pocket / out of a broken one (he is the ball carrier
 *  from it; after it the scramble is continuous). */
enum class QbAct { None, Drop, Set, Hitch, Climb, SlideL, SlideR, Drift, Escape, Reset, Throw, Pump, Tuck, EscapeRun };
const char* qbActName(QbAct a);
/** The dropback: under centre one / three / five / seven steps, from the gun one / three / five, the drop after a
 *  play-action fake, a bootleg's rollout. */
enum class QbDrop { None, UC1, UC3, UC5, UC7, SG1, SG3, SG5, PA, Boot };
const char* qbDropName(QbDrop d);
/** The throw, by the captures it is shown with: set (a step into it), quick (quick game, a hot read, an RPO), deep, on the
 *  move (2.5 m/s or more at the commit), a shovel, a throwaway. */
enum class ThrowKind { Set, Quick, Deep, Move, Shovel, Away };
const char* throwKindName(ThrowKind k);

/** One quarterback action (PlaySim::qbAct). Positions in yd and velocities in yd/s, offense frame; times are PlaySim::t.
 *  His path through it is the cubic Hermite from (from, v0) at t0 to (to, v1) at t0 + dur (posAt / velAt), and the sim
 *  holds him to it: what the renderer is shown is where he is. cont: a label on a human's own stick (continuous, nothing
 *  planned: from / v0 are where it began, to / v1 / dur are not known) or on a scramble's start (EscapeRun / Tuck: to / v1
 *  are where the sim's steering law takes him in dur, which it does unless he is hit). */
struct QbAction {
  QbAct kind = QbAct::None;
  double t0 = 0;
  double dur = 0;    // planned length (s); 0 with Set: open, until the next action
  V2 from{0, 0}, to{0, 0};
  V2 v0{0, 0}, v1{0, 0};
  double face = 0;   // where his shoulders face through it (radians, offense frame: 0 downfield; a throw's line)
  bool cont = false;
  int n = 0;         // the play's action count (each new action, a new number)
  double end() const { return t0 + dur; }
  V2 posAt(double at) const;
  V2 velAt(double at) const;
};

/** A player's own steering (Settings > Movement: Responsive, Game/TagFeel.h): the sim's steering limits scaled for the
 *  man a local player's stick drives. PlaySim::steerVel reads it only for a user-controlled man on a step his stick drove
 *  him (Ent::stickDrove); the CPU's men, and every CPU-vs-CPU game, never. Each term goes on top of the sim's own and
 *  never takes it below; the result is never faster than the sim's own law or than he was (top speed is the sim's). */
struct SteerBoost {
  bool on = false;
  double latMul = 1;           // the lateral (cornering) limit at a jog and at speed, x this
  double brakeMul = 1;         // braking, x this
  double latAgiAtSpeed = 0.03; // at speed, the lateral limit's yd/s^2 per agility point over 50 (the sim's: 0.03)
  double gripMul = 1;          // the whole push's ceiling, x this ...
  double gripAgi = 0.03;       // ... and its yd/s^2 per agility point over 50 (the sim's: 0.03)
};

class Ent {
 public:
  Ent(Player* player, Side side, std::string role, const V2& pos);

  Player* p;
  Side side;
  std::string role;
  bool isOL = false;  // cached: role in LT/LG/C/RG/RT
  bool isDL = false;  // cached: role in LE/LDT/RDT/RE

  V2 pos;
  V2 vel{0, 0};
  V2 want{0, 0};
  double face;  // radians, offense frame (0 = +x)
  EntState state = EntState::Pre;
  double mass;  // kg
  double radius;
  double vmax;
  double tau;
  double latA;
  Ent* engaged = nullptr;
  std::vector<Ent*> engagedBy;
  double engageEdge = 0;
  double engT = 0;
  double stun = 0;
  bool kickGunner = false;  // a punt team's gunner: released at the snap
  bool kickHoldup = false;  // a punt return's hold-up man: on the punt team's lineman across from him, then riding him
  Ent* kickMan = nullptr;    // ... the man he holds up (and stays on, down the field, after the kick)
  double slipT = 0;  // a beaten pass blocker: seconds his rusher still goes past him without bumping
  double footT = -9;  // his last hard cut on a wet field that was rolled for a slip (Sim/WeatherPlay.cpp)
  /** Engaged block: who is winning the rep, from the defender's side (-1 blocker driving him, +1 defender driving
   *  the blocker). Same value on the defender and his blockers; 0 when not engaged. Presentation only. */
  double linePush = 0;
  /** Pancaked: down on his back for the rest of the stun (run blocking). */
  bool pancaked = false;
  double tackleCd = 0;
  /** In a tackle-family capture (Sim/Tackle.cpp): its index (tkcap::kCaps, -1 none), his part in it (0 carrier, 1
   *  tackler, 2 assist), the contact's sim time (his path's t 0) and the contact frame (capO the carrier's pelvis there,
   *  yd; capH his facing, rad). The sim moves him on the capture's root path, then he lies where it left him until
   *  downUntil (sim s; < 0 none) - down, out of the play and an obstacle nobody moves. A man the capture keeps on his feet
   *  (a broken tackle's carrier, a stumbling tackler) is let go at capT0 + capHold. capFix: his start off the capture's
   *  relation (yd), taken out over its first 0.25 s. */
  int capIdx = -1, capRole = 0;
  double capT0 = 0, capH = 0, capHold = -1, downUntil = -1;
  double capStart = 0;  // when he went into it (an assist joins at the capture's aHit): capFix fades from here
  double staggerT = -1;  // a stumble's carrier off balance until this sim s (Tune::stumbleTk on a meeting on him before it)
  V2 capO{0, 0}, capFix{0, 0};
  /** In a block scene (Sim/Block.cpp; PlaySim::bks): its index (-1 none) and his part in it (0 the blocker, 1 the
   *  defender). While the scene runs to its moment both men are on the capture's root paths; after it only a pancaked man
   *  stays on his (to its end, then he lies there until his stun is out). bkFix: his start off the capture's relation (yd),
   *  taken out over 0.25 s from bkFixT0. bkPileV: the engaged pile's eased velocity (yd/s; Tune::bkPileTau). */
  int bkIdx = -1, bkRole = 0;
  V2 bkFix{0, 0};
  double bkFixT0 = 0, bkFixDur = 0.25;  // (bkFixDur: s the start is taken out over - at 1.5 m/s at most, 0.25 s at least)
  V2 bkPileV{0, 0};
  double bkHoldT = -1;  // (the scene's moment: he stays where its capture put him through that step - nobody pushes him)
  bool protecting = false;  // a ball carrier with the ball covered up (UserInput::protectBall)
  bool strafing = false;    // a defender strafing (UserInput::strafe): square to the line, eyes on the ball
  double stripT = 0;        // a defender going for the ball: his tackles in this window are strip attempts
  std::vector<V2> route;
  size_t routeIdx = 0;
  bool settle = false;
  double outSign = 1;
  /** The route he runs ("block" for a blocker; "" when he has none: the QB, a run play). Hot routes change it. */
  std::string routeName;
  /** Pre-snap: walking to a new alignment (a shift, a flipped formation); PlaySim::presnapStep moves him there. */
  std::optional<V2> shiftTo;
  /** In motion (PlaySim::motion), or a man defender walking across with him: the ball can be snapped while he moves,
   *  and he keeps his spot and his speed at the snap (a running start). */
  bool inMotion = false;
  /** Walking to his spot: the way he faces once he is there (he faces where he walks meanwhile). */
  std::optional<double> setFace;
  std::string zone;  // "" = no zone
  std::optional<V2> zoneSpot;
  Ent* man = nullptr;
  Ent* blockTarget = nullptr;
  Ent* snapTarget = nullptr;  // (the man the protection gave him at the snap: diagnostics)
  /** A run's combo block he is one of the two on (PlaySim::combos_ index; -1 none), and the second-level man he came off
   *  it to block (until he has a block on him: telemetry). Tune::comboBlock. */
  int combo = -1;
  Ent* climbFor = nullptr;
  double pressDelay = 0;
  std::deque<V2> velHist;
  double reactT = 0;
  double downT = 0;
  bool hasBall = false;
  Anim anim = Anim::Idle;
  double animT = 0;
  std::optional<V2> rushTarget;
  bool userControlled = false;
  double gap = 0;  // run-fit gap y
  /** Gap integrity (Tune::gapFit): the gap he fits on a run (y, set at the snap; fitOn false: none), and the side he
   *  sets the edge on as the force / contain man (+1 / -1 the +y / -y side, 0: not the edge). */
  double fitY = 0;
  bool fitOn = false;
  int contain = 0;
  /** A receiver's number from the outside on his side at the snap (#1 the widest; 0 none) and the side (+1 / -1): the
   *  match rules read them (Tune::matchCov). A defender carrying a receiver up the field in a match zone: matchOn. */
  int recNum = 0, recSide = 0;
  bool matchOn = false;
  /** A line stunt (Tune::stunts): 1 the penetrator (crosses first, into his partner's gap), 2 the looper (a jab, then
   *  round behind him into the gap he left); stuntY the gap he goes for, stuntT the looper's go, stuntDone when it is
   *  over (he rushes as ever). */
  int stunt = 0;
  double stuntY = 0, stuntT = 0;
  bool stuntDone = false, stuntSet = false;
  Ent* stuntMate = nullptr;
  double getOff = 0;
  double sprintT = 0;
  /** A velocity change (juke, catch, broken tackle) spread over a human contact time instead of one tick. */
  V2 impulseRate{0, 0};
  double impulseT = 0;
  /** The highlight-stick move in progress (moveT = seconds since it started; live while moveT < moveWindow). */
  Move move = Move::None;
  double moveT = 9;
  double moveSide = 0;  // +1 = to his left (the offense frame's +y as he faces), -1 right
  bool moveOn(Move m) const { return move == m && moveT < moveWindow(m); }
  // the press of that move (Sim/ContactGrade.h): when, its lead on the contact of the meeting open then (movePressKey's;
  // -1 none open), how square his run was at the man; the step a press inside a committed tackle's freeze was taken
  // (shifted or refused: the move buffer stops offering it)
  double movePressT = -9, movePressLead = -1, movePressSq = 1;
  uint64_t movePressKey = 0;
  int movePick = 0;  // a player's stick picked a stiff arm's side: +1 at the man (a shove), -1 away (a throw-by); 0 the sim's
  double lateMoveT = -9;
  /** The stutter (Sim/Carrier.cpp): a carrier's next move before setupUntil (sim s) is a bigger one; a pursuer he set up is
   *  broken down, closing at the carrier's pace, until gatherUntil. -1: none (never set without a user's stutter). */
  double setupUntil = -1;
  double gatherUntil = -1;
  bool catchAdjust = false;  // tracking a pass thrown to him (relaxed lateral limit)
  double ballPressT = -9;    // when his human last pressed to play the ball in the air (UserInput::playBall)
  // ... how (UserInput::ballPlay), the s before the committed play it came (Ball::fcT less it; -9 none) and its timing
  // grade (Sim/PassInput.cpp pressGrade)
  BallPlay ballPressKind = BallPlay::Plain;
  double ballPressO = -9;
  double ballPressGrade = 0;
  // the sim time his catch of a pass (or his pick) is secured - the ball in to his body, Tune::catchSecure s after the
  // catch: no tackle committed on him makes its contact before it (Sim/Tackle.cpp); -1 none
  double secureT = -1;
  /** deep-third / half / quarter / single-high defender: keeps last-line leverage */
  bool deepRole = false;
  bool eligible = false;
  std::vector<Ent*> beatBy;
  double bitFake = 0;
  /** The trenches, Madden's way: a rusher's energy for his moves (0..1, each move costs it, it comes back slowly) and a
   *  blocker's power (0..1: worn down by the length of the rep, a pile going backwards and the power moves he takes).
   *  The user's moves are played against them (PlaySim::rushMove); the CPU's sheds keep the fitted hazard, and its
   *  failed moves are shown (presentation, off a stable hash: the play's rng is untouched). */
  double rushEnergy = 1;
  double blockPower = 1;
  double moveCd = 0;      // seconds before the next move
  double stallT = 0;      // a move stoned: the blocker drives him this long
  std::string lastMove;   // the last move tried, and when, and whether it won
  double lastMoveT = -9;
  bool lastMoveWon = false;
  double rushHaz = 0;          // (Tune::cpuMoves) the shed hazard gathered since his last move
  int seenPow = 0, seenFin = 0;  // (Tune::cpuMoves) power / finesse moves tried on this blocker this play
  /** Win rates (ESPN's PRWR / PBWR; telemetry only, PlaySim::noteWinReps): in the first 2.5 s of a dropback that is not a
   *  screen, a rusher rushed (wrIn), was blocked (wrEng), beat his block (wrBeat) or came free at the quarterback with
   *  nobody on him (wrFree); a pass blocker blocked (wrIn), had a man (wrEng), was beaten (wrBeat). wrCls: a rusher's 0
   *  edge, 1 interior lineman, 2 other blitzer; a blocker's 0 tackle, 1 interior lineman, 2 tight end or back. */
  bool wrIn = false, wrEng = false, wrBeat = false, wrFree = false;
  int wrCls = -1;
  /** Man coverage by the body (Tune::manCue): the way he has seen his receiver going (mcDir; zero until he has), a break
   *  he has seen and not yet answered (its heading mcNext, seen at mcSeenT, answered mcReact s later; mcSeenT < 0: none),
   *  his drive on the last break he answered (until mcDriveEnd, mcBite how hard), and a gather he has read (mcSank: the
   *  receiver sinking for a break, which he expects toward mcPrior). */
  V2 mcDir{0, 0}, mcNext{0, 0}, mcPrior{0, 0};
  double mcSeenT = -1, mcReact = 0, mcDriveEnd = -1, mcBite = 0;
  bool mcSank = false;
  /** Read keys (Tune::readKeys): a linebacker's or box safety's read of the play, 0 pass .. 1 run (even at the snap), and
   *  whether he is one of the readers (rkOn: a linebacker, or a safety within 9 yd of the ball when it was snapped). */
  double rkRun = 0.5;
  bool rkOn = false, rkSet = false;
  /** His player's steering (PlaySim::setUserSteer; off: the sim's law), whether his stick drove him this step (set by
   *  applyUser, cleared at the start of each think), and the steps it changed his steering on (telemetry). */
  SteerBoost steer;
  bool stickDrove = false;
  mutable int steerBoosted = 0;

  /** His ratings on this play: the player's, plus what his Superstar abilities (and a live X-Factor) add (Abilities.h).
   *  fx: the rest of what they do, read where the sim rolls. Without abilities rr == p->r and fx is neutral. */
  Ratings rr;
  AbilityFx fx;
  bool inZone = false;     // his X-Factor is live
  bool fastBall = false;   // (his top speed with the ball already raised: Home Run Hitter, Slipstream)
  /** Going for a loose ball: committed to a dive at it (seconds until his hands get there; < 0 not diving) at the spot
   *  he left his feet for. While diving he is not free (stun) and flies along the dive; at the end the ball is his or it
   *  squirts on and he is on the turf. */
  double looseDiveT = -1;
  V2 looseDiveAt{0, 0};  // where his hands reach the turf
  V2 looseDiveV{0, 0};   // from where he left his feet to there, over the time to the touch
  /** The capture of his dive (Sim/DiveCaps.h kCaps; -1 none - a kick block's layout flies on looseDiveV): the sim moves
   *  him on its root path from diveFrom (asset s) at diveT0 (sim s), its frame at diveFrom placed at diveO facing diveH
   *  (rad) - the flight to the touch, the landing's slide and the crawl after it, as the drawn man plays them
   *  (AAthlete::PlayLooseDive starts the same capture at diveFrom). */
  int diveCap = -1;
  double diveFrom = 0, diveT0 = 0, diveH = 0;
  V2 diveO{0, 0};
  /** A play on a pass laid out for (Ball::fcDiveCap): the capture (Sim/CatchDiveCaps.h kCaps; -1 none) from its contact at
   *  cdT0 (sim s), its root there at cdO facing cdH (rad) - the sim moves him on its root path, the landing, the slide and
   *  the crawl after it, as the drawn man plays it (PlaySim::stepCatchDive); a catcher on it is down where it brings him to
   *  rest (its rest), short of the goal line he caught it short of (cdShort). */
  int cdCap = -1;
  double cdT0 = 0, cdH = 0;
  V2 cdO{0, 0};
  bool cdShort = false;
  // (taken onto it before the contact - Ball::fcDiveLead: from cdEaseT0, the offset cdEase from where his run had him eased
  // out by the contact)
  V2 cdEase{0, 0};
  double cdEaseT0 = 0;
  double cdLeadD = 0, cdSpan = 0, cdR0 = 1;  // (the lead's clock: Ball::fcDiveLead / fcDiveSpan / fcDiveR0)
  const Ratings& r() const { return rr; }
  double speed() const { return len(vel); }
  bool free() const { return !engaged && stun <= 0 && state != EntState::Down; }
  const char* animName() const { return tag::animName(anim); }
  const char* stateName() const { return entStateName(state); }
};

/** How a man plays a pass (Ball::fcClass): a catch at his chest, over his head, low at his knees, over the shoulder on
 *  the run, a toe tap at the sideline, laid out (a dive), a swat at it (a breakup), a lineman's bat at the line. */
enum class CatchClass { None, Chest, High, Low, Shoulder, ToeTap, Dive, Swat, Bat };
const char* catchClassName(CatchClass c);

enum class BallMode { Snap, Held, Air, Loose, Dead };
const char* ballModeName(BallMode m);

struct Ball {
  BallMode mode = BallMode::Snap;
  Ent* holder = nullptr;
  V3 pos;
  V3 vel;
  Ent* target = nullptr;
  std::optional<V2> targetSpot;
  Ent* thrower = nullptr;
  double throwX = 0;
  double spin = 0;
  bool lob = false;
  double t = 0;
  V2 aimNoErr{0, 0};  // where the QB meant the ball to meet the receiver (before his error)
  double flightT = 0;  // planned flight time
  bool away = false;   // thrown away: nobody on the offense catches it
  // the ball as a rigid body (BallPhysics.h): a loose ball, a tipped pass and a dead one bouncing on are flown by it
  // (pos / vel follow it while `phys` is set); otherwise its orientation is kept along the flight with the spiral's roll
  BallBody body;
  bool phys = false;
  bool tumble = false;  // a pass knocked off its spiral (tipped, batted, dropped): it turns over in the air
  // the first play on the ball as committed at the release (the same as fcFate / fcBy below, in the old codes): 0 none
  // (nobody plays it), 1 catch, 2 drop, 3 breakup, 4 interception; fateBy the defender on 3 / 4; fateDive a committed
  // layout (fcClass Dive); fateP / fatePbu the odds it was rolled with (diagnostics)
  int fate = 0;
  Ent* fateBy = nullptr;
  bool fateDive = false;
  double fateP = -1, fatePbu = -1;
  // the user's hand in it and why it fell (Sim/PassInput.cpp), as the commit had them:
  //   fcPlay   the press the commit counted (a receiver's catch type, a defender's swat / pick; Plain: none or the plain
  //            button), fcPlayBy whose, fcPressK the logit it was worth, fcPressGrade its timing grade (0..1)
  //   fcKO     a caught ball knocked loose at the catch (fcFate 2) by fcKoBy (also fcContBy); fcKoP the knock-out's odds
  //            (-1 not rolled)
  //   fcCause  why a pass that fell incomplete fell (PassWhy), and the logit off the catch's odds its cause cost (fcCauseK)
  //   lead     the user's lead on the throw (yd, offense frame) added to the aim before the error
  BallPlay fcPlay = BallPlay::Plain;
  Ent* fcPlayBy = nullptr;
  double fcPressK = 0, fcPressGrade = 0;
  bool fcKO = false;
  Ent* fcKoBy = nullptr;
  double fcKoP = -1;
  PassWhy fcCause = PassWhy::None;
  double fcCauseK = 0;
  V2 lead{0, 0};
  // (unused since 2026-11-29: the flight is never bent onto a man any more - ghost stays false and ghostPos / ghostVel
  // are not written. Kept only while the renderer still reads them; the flight is ball.pos / vel.)
  bool ghost = false;
  V3 ghostPos, ghostVel;
  // the plays on the ball, COMMITTED at the release (PlaySim::commitPass, 2026-11-29): who plays it, what comes of it,
  // where and when - and the sim makes it so: the man is steered to his spot (a plan the commit ran with the sim's own
  // steering law), the flight is never bent, and the play happens at fcT on the step. Readable from the release frame on:
  //   fcFate  0 none (no pass to a man: a throwaway, a kick), 1 caught, 2 dropped (his hands on it, it comes out - a
  //           contested ball too), 3 broken up / batted (fcBy the defender), 4 intercepted (fcBy), 5 nobody gets to it
  //           (overthrown, underthrown, behind him: it falls incomplete untouched)
  //   fcBy    the man who plays the ball: the target on 1 / 2, the defender on 3 / 4, nullptr on 5
  //   fcAt    where on the field (x, y; offense frame, yd) the ball is played, fcZ its height there (yd over the turf),
  //   fcT     the sim time (PlaySim::t, on a step) it is played - the step the catch / drop / breakup / pick event fires
  //           (on 5: where and when it comes down)
  //   fcCont  a defender at the catch point with him (a contested ball), fcDive a committed layout (fcClass Dive)
  //   fcRev   overturns since the release, each explained in fcWhy: "user" (a human's man moved or pressed for the ball
  //           before fcFreezeT), "off his mark" (the committed man was not on his spot at fcT - knocked down, bumped,
  //           engaged), "line" (a lineman's bat he was not there for), "tip: ..." (the tipped ball's play re-committed
  //           at the first contact other than the release had it), "at the ball: <event>" (something the plan did not
  //           have: should not happen). fcFate .. fcT are the current commitment; fcFate0 .. fcZ0 keep the release's.
  //   fcOut / fcOutBy / fcOutT / fcOutAt  what happened: the first play on the ball (codes as fcFate), by whom, when, where
  // The odds are the arrival's (the draws fateU / fateKey are made at the release).
  //   fcFreezeT  the sim time from which nothing can change it: the release when no human's man is in the play, else
  //           Tune::freezeT s before fcT (until then a human moving his man, or pressing for the ball, re-commits it)
  //   fcClass  how the ball is played (CatchClass): chest, high, low, over the shoulder, toe tap, dive, swat, bat. Dive is
  //           a receiver's layout on 1 / 2, and a defender's on 3 / 4 (a diving breakup or a diving pick), committed with
  //           its capture (fcDiveCap): from the contact the man goes where its root goes - a catch or a pick is down where it
  //           brings him to rest, a drop or a breakup on the turf to its end; fcDive is set only for the receiver's
  //   fcHand  where the ball meets the hands, against the man at fcT: x forward and y to his left along fcManFace (yd),
  //           z the height over the turf (yd); fcHandSide -1 his right hand, +1 his left, 0 both
  //   fcManAt / fcManVel / fcManFace  the man at fcT: his spot on the turf (yd), velocity (yd/s), facing (radians, offense
  //           frame) - as the sim will have him (the commit ran his plan with the sim's own steering law)
  //   fc2Class / fc2Hand / fc2HandSide / fc2ManAt / fc2ManVel / fc2ManFace  the same for the tipped ball's play (exact
  //           from the first contact on, when the tip is committed off the ball as it actually comes off - the release's
  //           man and play kept when he can still make it)
  CatchClass fcClass = CatchClass::None, fc2Class = CatchClass::None;
  V3 fcHand{0, 0, 0}, fc2Hand{0, 0, 0};
  int fcHandSide = 0, fc2HandSide = 0;
  V2 fcManAt{0, 0}, fcManVel{0, 0}, fc2ManAt{0, 0}, fc2ManVel{0, 0};
  double fcManFace = 0, fc2ManFace = 0;
  double fcFreezeT = -1;
  bool fcDone = false, fc2Done = false;  // the first / second play has happened
  int fcCommits = 0;                     // commits of this pass (each re-commit, a new number: re-read the fields - fcRev counts only the ones that changed the play)
  int fcTipKind = 0;                     // (how the ball comes off the first play: PlaySim::tipVel's kinds)
  int fcFate = 0;
  Ent* fcBy = nullptr;
  V2 fcAt{0, 0};
  double fcZ = 0, fcT = -1;
  bool fcCont = false, fcDive = false;
  int fcRev = 0;
  std::string fcWhy;
  int fcFate0 = 0;
  Ent* fcBy0 = nullptr;
  V2 fcAt0{0, 0};
  double fcZ0 = 0, fcT0 = -1;
  int fcOut = 0;
  Ent* fcOutBy = nullptr;
  double fcOutT = -1;
  V3 fcOutAt{0, 0, 0};
  // the defenders' plays, from the release too (round 2):
  //   fcBatted  the first play is a lineman batting it at the line: fcFate 3, fcBy the lineman, fcAt / fcZ / fcT the bat
  //   fcContBy  the defender at the catch point whose breakup roll a contested catch or drop forecast (fcCont, fcFate 1 /
  //             2) was rolled against - his breakup did not come off: he is there and gets nothing; on 3 / 4 the man who
  //             makes the play (fcBy); nullptr when nobody contests it
  //   fc2Fate   the tipped ball: after a first play that leaves it live (fcFate 2 - off his hands - or 3 - a breakup or a
  //             bat), what happens to it next: 1 another offensive man catches it, 3 it is knocked away again, 4 a
  //             defender intercepts it, 5 it falls incomplete; 0 nothing to forecast (fcFate 1, 4 or 5). fc2By the man
  //             (nullptr on 5), fc2At / fc2Z / fc2T where, at what height and when (on 5 where and when it lands). The
  //             tipper and the tip are fcBy / fcAt / fcZ / fcT. Revised like the first play (fcRev, fcWhy "tip: <event>").
  //   fc2Fate0 .. fc2T0  the release's tip forecast; fc2Out / fc2OutBy / fc2OutT / fc2OutAt what happened to the tipped ball
  //   fcContOut the defender who contested the catch at the ball (what happened; nullptr: nobody)
  bool fcBatted = false;
  Ent* fcContBy = nullptr;
  int fc2Fate = 0;
  Ent* fc2By = nullptr;
  V2 fc2At{0, 0};
  double fc2Z = 0, fc2T = -1;
  bool fcBatted0 = false;
  Ent* fcContBy0 = nullptr;
  int fc2Fate0 = 0;
  Ent* fc2By0 = nullptr;
  V2 fc2At0{0, 0};
  double fc2Z0 = 0, fc2T0 = -1;
  int fc2Out = 0;
  Ent* fc2OutBy = nullptr;
  double fc2OutT = -1;
  V3 fc2OutAt{0, 0, 0};
  Ent* fcContOut = nullptr;
  bool fcBattedOut = false;
  // round 3:
  //   relAt / relZ  where the flight starts (field x, y; yd) and how high (yd): the thrower's hand at the release - 0.7 m
  //                 toward the target, 0.3 m to his throwing side (the right: the sim has no handedness), 1.85 m up -
  //                 for an overhand pass or a throwaway; a shovel from his waist, half a yard out in front
  //   fcBatted now also covers a deflection off a lineman at the line in his play on the ball (the ball within his reach
  //                 - height / 2 + 0.55 yd - in the first 0.4 s, an engaged man too): fcFate 3 (or 4, a pick at the
  //                 line), fcBy the lineman, fcAt / fcZ / fcT where and when
  //   fcBatKind     1 a bat (his swipe at the line: the ball pops up), 2 a hand on it in his play on the ball (it is
  //                 deflected on, or picked); 0 when fcBatted is false
  //   fcBatEngaged  he is still engaged on his block when he gets his hand to it (a different capture from a free man's)
  //   fcDefBy       on every forecast: the defender most likely to play the ball at the catch point - the man the
  //                 first play is when it is a breakup / interception, else the one forecast nearest the catch point
  //                 at fcT (the nearest, however far: fcDefPlay 0 past 3 yd). fcDefT the sim time he gets there (his nearest to the
  //                 ball), fcDefAt where he will be then; fcDefPlay what his play on it comes to if he does get there,
  //                 off his own draws: 3 a breakup, 4 an interception, 0 nothing (it is caught or dropped past him).
  //                 Set at the release and not revised: a candidate to start early and let go of
  //   fcBatEngaged0 / fcBatKind0 / fcDefBy0  the release's
  V2 relAt{0, 0};
  double relZ = 0;
  int fcBatKind = 0, fcBatKind0 = 0;
  bool fcBatEngaged = false, fcBatEngaged0 = false;
  Ent* fcDefBy = nullptr;
  Ent* fcDefBy0 = nullptr;
  double fcDefT = -1;
  V2 fcDefAt{0, 0};
  int fcDefPlay = 0;
  // a play laid out for (fcClass / fc2Class Dive): the capture it is committed with (Sim/CatchDiveCaps.h kCaps; -1 none)
  // and the way its root faces at its contact (fcDiveH, radians, offense frame) - its root is on the man at fcManAt at fcT,
  // and from there the sim moves him on its root path (Ent::cdCap); the renderer plays the same capture there
  // fcDiveLead: s before fcT the sim takes him onto the capture's path (its run-in and the lay-out's flight - his body
  // eased from where his run has him onto it by the contact; 0: from the contact, a tipped ball's play), from fcDiveSpan s
  // of the capture before its contact, its clock starting at fcDiveR0 of its rate and ending at its own at the contact
  int fcDiveCap = -1, fc2DiveCap = -1;
  double fcDiveH = 0, fc2DiveH = 0, fcDiveLead = 0, fc2DiveLead = 0;
  double fcDiveSpan = 0, fcDiveR0 = 1, fc2DiveSpan = 0, fc2DiveR0 = 1;
  double fateU[5] = {0, 0, 0, 0, 0};  // (the roll's draws: first man's play, his pick, the contested breakup, its pick, the catch)
  uint32_t fateKey = 0;               // (a lane defender's draws: off this and his key)
};

struct PlayEvent {
  double t = 0;
  std::string type;   // "snap","handoff","throw","throwaway","catch","drop","pbu","int","batted",...
  Ent* a = nullptr;   // valid while the PlaySim lives
  Ent* b = nullptr;
  double x = 0;
  std::string note;
};

enum class PlayKind { Run, Pass, Sack, Scramble, Kneel, Spike };

/** A foul the play gave the officials to see: the chance it is flagged and the man it would be on (the one whose act
 *  carried the most of it). Game::rollPostsnap makes the calls. */
struct FoulRisk {
  double p = 0;
  double top = 0;
  Player* by = nullptr;
  void add(double q, Player* who) {
    if (q <= 0) return;
    p = 1 - (1 - p) * (1 - (std::min)(q, 1.0));
    if (q > top) {
      top = q;
      by = who;
    }
  }
};
const char* playKindName(PlayKind k);

struct PlayResult {
  PlayKind kind = PlayKind::Run;
  double endX = 0;
  int yards = 0;
  bool complete = false;
  bool incomplete = false;
  bool interception = false;
  bool fumbleLost = false;
  bool turnover = false;
  std::optional<Side> td;  // which side scored, if any
  bool safety = false;
  bool touchback = false;
  bool outOfBounds = false;
  double duration = 0;
  Player* passer = nullptr;
  Player* rusher = nullptr;
  Player* receiver = nullptr;
  Player* target = nullptr;
  std::vector<Player*> tacklers;
  Player* sackedBy = nullptr;
  Player* intBy = nullptr;
  Player* fumbleBy = nullptr;
  Player* fumbleRecBy = nullptr;
  Player* forcedBy = nullptr;
  Player* pbuBy = nullptr;
  /** A completion caught by a man the pass was not thrown to: the last man who touched it first (the target it went off,
   *  a defender's tip or bat); nullptr otherwise. A pass that went untouched to a man on the spot it was thrown to is
   *  credited to him as the target (the charters' rule: the man who caught it is the man it was thrown to). */
  Player* tippedBy = nullptr;
  // the pass outcome forecast at the release (Ball::fcFate ..): the release's forecast, what happened (codes as fcFate),
  // revisions and the last one's reason, and the forecast's miss on the time (s, happened - forecast) and the place (yd,
  // flat; and the height) of the play on the ball. fcFate0 0: no forecast (no pass to a man).
  int fcFate0 = 0, fcOut = 0, fcRev = 0;
  bool fcByOk = true;  // (on 3 / 4 and 1 / 2: the man forecast is the man who played it)
  // round 2: the release's bat / contesting defender / tipped-ball forecast against what happened (Ball::fcBatted ..)
  bool fcBatted0 = false, fcBattedOut = false;
  bool fcBatEngaged0 = false;
  Player* fcDefBy0 = nullptr;  // (round 3: the named breakup candidate at the release)
  Player* fcOutByP = nullptr;  // (the man who made the first play on the ball)
  int fcDefPlay0 = 0;
  Player* fcContBy0 = nullptr;
  Player* fcContOut = nullptr;
  int fc2Fate0 = 0, fc2Out = 0;
  bool fc2ByOk = true;
  double fc2ErrT = 0, fc2ErrD = 0;
  std::string fcWhy;
  double fcErrT = 0, fcErrD = 0, fcErrZ = 0;
  int airYards = 0;
  int yac = 0;
  bool deepContested = false;
  int throwPath = -1;  // what made the QB throw: 0 read, 1 hot (rusher closing), 2 best under pressure, 3 quick game
  double olBlockDepth = -99;  // deepest an offensive lineman was engaged in a block (yards past the LOS)
  double dblFirstT = -1;      // when the first pass-pro double team formed (-1: none)
  double dblTeamT = 0;        // seconds a pass rusher had two pass blockers on him (summed over rushers)
  double manGap[6] = {0, 0, 0, 0, 0, 0}, manGapN[6] = {0, 0, 0, 0, 0, 0};  // man defender to his receiver, each half second from 0.5 s (sum yd, n)
  double manSpd[6] = {0, 0, 0, 0, 0, 0}, recSpd[6] = {0, 0, 0, 0, 0, 0};   // ... and their speeds
  double catchSep = -1;  // yards from the catcher to the nearest defender at the catch (-1: no catch)
  double throwSep = -1;  // ... and from the target to the nearest defender when the ball left the hand
  double arriveSep = -1; // ... and when the ball got there, caught or not (the NGS definition: every target)
  double flightT = 0;    // seconds the pass was in the air
  int catchNear = -1;    // who that nearest defender was: 0 the catcher's own man, 1 another man defender, 2 a zone defender, 3 other
  bool thrownAway = false;
  // eyes on the ball (Tune::eyesOn): at an interception, how far the man's body faced from where the ball came (deg) and
  // whether he could not see it (telemetry: must never happen); a breakup that was a blind swipe at the hands
  double intFaceDeg = -1;
  bool intBlind = false;
  bool pbuBlind = false;
  // win rates (ESPN's, Research/NextLevel/02 A3): every man in the rush and the protection of a dropback that is not a
  // screen (winPlay), as Ent::wrIn .. wrCls had him at 2.5 s, the throw or the scramble, whichever came first
  struct WinRep {
    Player* p = nullptr;
    bool rusher = false;
    int cls = 0;
    bool engaged = false, beat = false, unblocked = false;
  };
  bool winPlay = false;
  std::vector<WinRep> winReps;
  // leverage at engagement (Tune::leverage, A5): blocks formed on the play (scrimmage, not a place kick), those formed on
  // a defender already past the blocker's hip (with the rule on: none), the ones the rule refused, and the sums of the
  // defender's offset from the blocker's line and the edge's geometric part at the blocks formed
  int engN = 0, engPastHip = 0, engRefused = 0;
  double engLatSum = 0, engGeoSum = 0;
  // read keys (A4): the linebackers' depth past the line (sum yd, n) at 0.5, 1.0 and 1.5 s, the ball not yet thrown
  double lbDepth[3] = {0, 0, 0};
  int lbDepthN[3] = {0, 0, 0};
  // combo blocks (Tune::comboBlock, 01 #4): pairs set at the snap, doubles that formed, climbs off them to the second
  // level, climbs that got a block on their man (and the sum of the times they did, s); on a run play, the linebackers
  // and those an offensive lineman got a block on, and the seconds a down lineman had two run blockers on him (summed)
  int comboSet = 0, comboDbl = 0, comboClimb = 0, comboHit = 0;
  double comboHitT = 0;
  double comboHoldT = 0;  // (s the doubles held before the climb, summed over the climbs)
  int lbN = 0, lbBlocked = 0;
  double runDblT = 0;
  // a designed run's path (A7 / A8 telemetry): the play's aiming point (y from the ball, offense frame), where the carrier
  // crossed the line (y from the ball; or where he went down behind it: runCrossed false), when he did (s from the snap)
  // and when he had the ball, the depth past the line of the first tackle tried on him (-99: none), his distance run
  // with the ball (yd), and whether an edge man had him on his inside shoulder at the line (the force turned him in)
  double runAimDy = 0, runCrossDy = 0, runCrossT = -1, runHandT = -1, runContactX = -99, runDist = 0, runDist0 = 0;
  bool runCrossed = false, runDesigned = false;
  // match coverage (Tune::matchCov): carries made on the play (a zone defender running with his receiver up the field)
  int matchCarries = 0;
  // stunts (Tune::stunts): the twist run (0 none, 1 tackle-end, 2 end-tackle, 3 tackle-tackle), whether one of its two
  // men won (beat his block or came free in the win window, or put the first pressure on), and the pass-offs the
  // protection made on the play (two blockers trading the rushers who crossed)
  int stunt = 0;
  bool stuntWon = false;
  int passOffs = 0;
  bool pressured = false;
  std::string pressWhy;  // how the first pressure came: "<near|eta> <shed|unblocked|loose> <role>" (calibration)
  double pressT = 0;
  double timeToThrow = 0;
  int brokenTackles = 0;
  // the reason for the tackles (Sim/ContactGrade.h): the odds of a tackle the most-against-the-odds broken or missed one
  // had (-1 none), the odds the play's last tackle was made with (-1 none), a big hit in it, and a line for the play log
  double tkBrokenP = -1, tkDownP = -1;
  bool tkBigHit = false;
  std::string contactWhy;
  // fouls from what happened on the field: a blocker beaten and hanging on (holding), a defender playing the man and not
  // the ball (pass interference), a cover man grabbing past 5 yd (defensive holding / illegal contact), a rusher landing
  // on the passer after the ball is gone (roughing), a tackle with a hand in the mask, a receiver pushing off
  FoulRisk foulHold, foulDpi, foulDhold, foulRough, foulMask, foulOpi;
  std::optional<double> targetSpotY;
  double endY = 0;
  std::vector<PlayEvent> events;
};

/** Human input for the user-controlled entity. Written by the game/engine layer each frame. */
struct UserInput {
  V2 move{0, 0};         // desired direction in offense frame (length 0..1)
  bool sprint = false;
  std::string throwTo;   // offensive role to throw to ("" = none); consumed by the sim
  bool lob = false;
  bool juke = false;
  bool dive = false;
  bool switchReq = false;
  /** A highlight-stick move asked for this frame (consumed by the sim): the carrier's juke / spin / truck / stiff arm /
   *  hurdle, the defender's hit stick / cut. stickSide: +1 left, -1 right, 0 = let the sim pick (toward the tackler). */
  Move stickMove = Move::None;
  double stickSide = 0;
  /** A pass rush move asked for this frame by the user's engaged rusher (consumed by the sim): "swim", "rip", "spin"
   *  (finesse) or "bull", "club", "longarm" (power). */
  std::string rushMove;
  /** The quarterback throws it away (out of bounds, over everyone): consumed by the sim. */
  bool throwAway = false;
  /** The zone read: the quarterback pulls it (keeps it) - pressed in the window before the read (PlaySim::optionWindow);
   *  no press, he gives it to the back. Consumed by the sim. */
  bool optionKeep = false;
  /** The pass the user throws (Madden's): 0 bullet (button held), 1 lob / touch (tapped), 2 high (L1), 3 low (L2). A
   *  throw to a man a few yards away is a shovel whatever was asked. */
  int passStyle = 0;
  /** The lead on the throw (the left stick moved in the windup; offense frame, length 0..1: +x up the field, -x back to
   *  the line - the back shoulder -, y across): the aim moves Tune::leadMax yd x it before his error. Read at the release. */
  V2 lead{0, 0};
  /** A field goal block: the user's rusher leaps at the line, hands up (consumed by the sim; `dive` lays him out
   *  across the kick). */
  bool blockJump = false;
  /** A pump fake (the receiver's button tapped twice): consumed by the sim. */
  bool pumpFake = false;
  /** The quarterback's eyes (Sim/QBVision.h): where the right stick points them (offense frame, length 0..1; under 0.4
   *  nothing), the keyboard's turn (-1 to his right .. +1 to his left, held), and a receiver to snap them to (a role, the
   *  look modifier with his button: consumed by the sim). */
  V2 look{0, 0};
  double lookTurn = 0;
  std::string lookTo;
  /** Held (R1): the ball carrier covers the ball up with both arms - far harder to strip, but no moves and a step slower. */
  bool protectBall = false;
  /** Held (L2): the user's defender strafes - square to the line of scrimmage, shuffling and backpedalling with his eyes
   *  on the play, quicker to change direction, slower flat out. */
  bool strafe = false;
  /** Pressed (R1): the user's defender goes for the ball, not the man - the next tackle he makes is a strip attempt (less
   *  likely to bring the carrier down, far more likely to knock the ball out). Consumed by the sim when it is used. */
  bool strip = false;
  /** Pressed with a pass in the air: the user's man plays the ball (a receiver's catch, a defender's swat / pick) -
   *  Tune::userPlayBall on his odds, and the pass re-committed if it is before Ball::fcFreezeT. Consumed by the sim. */
  bool playBall = false;
  /** ... how he plays it (Sim/PassInput.h): a receiver's catch type (possession, run after the catch, aggressive), a
   *  defender's swat or pick; Plain the one button. Read with playBall. */
  BallPlay ballPlay = BallPlay::Plain;
};

/** A live kick return (kickoff or punt), in the RECEIVING team's frame: they are the offense and attack +x. */
struct KickReturnSpec {
  double kickX = 65;              // where the ball leaves the kicker's foot
  double coverX = 65;             // the coverage team's starting line
  double landX = 5;               // where the ball comes down (the returner fields it here)
  double landY = FIELD_W / 2;
  double hang = 3.9;              // seconds in the air
  double kickT = 0.45;            // the kick happens this far into the play (the kicker's approach)
  double apex = 22;               // flight height, yards (presentation)
  bool punt = false;
  /** Fielded in the end zone and downed there: the returner catches it and takes a knee (a touchback). A CPU returner
   *  does as told; a user's returner kneels when the stick is left alone after the catch. */
  bool downIt = false;
};

/** A field goal or an extra point, played (Sim/PlaceKick.cpp), in the KICKING team's frame (they are the offense and
 *  attack +x, the posts at x = END_LINE). The kick unit protects (step and hinge), the block unit rushes; the snap, the
 *  hold and the foot are on the clock below; the strike (Game::placeKick: its speed, angle and line) is flown from the
 *  spot, and it is blocked only if a rusher's hands are where it goes. */
struct PlaceKickSpec {
  bool pat = false;
  double spotX = 0;       // the hold: 7 yd behind the line
  double setT = 0.9;      // the units set this long before the snap
  double opT = 1.30;      // snap to the foot (Tune::fgOpT)
  double catchT = 0.42;   // snap to the holder's hands
  double placeT = 0.78;   // ... and the ball down on its point
  // the strike: launch speed (yd/s) and angle (deg), drag (per yd), across at the posts' plane (yd, + the kicking
  // team's left), the plane's distance from the spot; and what it is if nothing touches it (Game::placeKick's call)
  double v = 33, elevDeg = 30, drag = 0.0045, miss = 0, plane = 33;
  bool good = false, isShort = false;
  int look = -1;           // the block unit's rush (0 middle push, 1 overload left, 2 overload right, 3 stunt; -1 drawn)
  bool forceBlock = false; // film: the protection breaks down in the middle (Tune::kickBlock)
};
constexpr double PLACE_CROSSBAR = 3.333, PLACE_UPRIGHT = 3.083;  // the goal (yd): crossbar 10 ft up, uprights 18'6" apart

/** A man's job on a field goal (PlaySim::placeMan). */
enum class PlaceJob : uint8_t { None, Snap, Guard, Tackle, End, Wing, Hold, Kick, Push, Edge, Jump, Spy, Flat };
struct PlaceMan {
  PlaceJob job = PlaceJob::None;
  double side = 0;     // +1 the offense's left (+y), -1 its right, 0 the middle
  V2 home{0, 0};       // where he lined up
  V2 aim{0, 0};        // a rusher's point to get to: the ball's path at the line; a blocker's gap
  double jumpT = -1;   // he left his feet for the jump at the line (sim time)
  double diveT = -1;   // he laid out across the kick
  V2 diveDir{0, 0};
  double stuntT = -1;  // a looper: when he comes round
  Ent* target = nullptr;  // a blocker's man
  int stage = 0;       // an edge rusher: 0 round the wing's corner, 1 at the ball; a man inside: 1 through to it
};

struct PlayConfig {
  Team* off = nullptr;
  Team* def = nullptr;
  const OffPlay* offPlay = nullptr;
  const DefCall* defCall = nullptr;
  double los = 25;
  double ballY = FIELD_W / 2;
  bool flip = false;
  Weather weather;
  /** +1 if offense attacks world +x, -1 otherwise (for wind) */
  double worldDir = 1;
  Rng rng;
  std::optional<Side> userSide;
  std::optional<double> down;
  std::optional<double> toGo;
  /** Live kick return: the sim fields the kick and runs the return instead of a scrimmage play. The units are the
   *  11 players on the field (offUnit[0] = the returner, defUnit[0] = the kicker / punter). */
  std::optional<KickReturnSpec> kick;
  /** A field goal / extra point played: offUnit the kick unit, defUnit the block unit (11 each; their jobs are given
   *  by position, PlaySim::setupPlace). */
  std::optional<PlaceKickSpec> place;
  std::vector<Player*> offUnit, defUnit;
  /** Superstar / X-Factor abilities: on, the game situation they read, who is in the zone (Game::makePlay fills it). */
  AbilityCtx abil;
  /** The skill level (Difficulty.h; Game::makePlay sets them, 1 = Pro): the CPU quarterback's time to each read x cpuReadK
   *  (a CPU offense against a human), the human's tackle window's end (Tune::tkFreezeHuman) x humanFreezeK. */
  double cpuReadK = 1;
  double humanFreezeK = 1;
};

struct TackleLogEntry {
  double p;
  double facing;
  bool dive;
  bool arm;
  int gang;
  double dx;
  double vc;
  bool juke;
};

enum class SimPhase { Live, Dead };

class PlaySim {
 public:
  /** Debug hook (tools only): when non-null every tackle attempt is appended. Not thread-safe. */
  static std::vector<TackleLogEntry>* tackleLog;

  explicit PlaySim(const PlayConfig& cfg);
  /** A number no other play has had (the renderer keys per-play state on it: a new play can reuse the old one's memory). */
  unsigned long long serial = 0;
  PlaySim(const PlaySim&) = delete;
  PlaySim& operator=(const PlaySim&) = delete;

  // ---- entities (storage owns them; the other vectors are views)
  std::vector<std::unique_ptr<Ent>> storage;
  std::vector<Ent*> ents;
  std::vector<Ent*> off;
  std::vector<Ent*> def;
  Ball ball;
  double t = 0;
  SimPhase phase = SimPhase::Live;
  std::vector<PlayEvent> events;
  std::optional<PlayResult> result;
  Rng rng;
  Ent* qb = nullptr;
  // kick returns
  Ent* kickerEnt = nullptr;
  Ent* returner = nullptr;
  bool kicked = false;
  bool isReturn() const { return cfg.kick.has_value(); }
  /** The kick fielded: when, and whether the returner has since brought it out of his end zone; kneelT: when he
   *  started down onto a knee (< 0: he has not). */
  double kickCatchT = -1, kneelT = -1;
  bool returnOut = false, returnMoved = false;

  // ---- a field goal / extra point (cfg.place, Sim/PlaceKick.cpp)
  bool isPlaceKick() const { return cfg.place.has_value(); }
  double placeSnapT() const { return cfg.place ? cfg.place->setT : 0.0; }
  double placeKickT() const { return cfg.place ? cfg.place->setT + cfg.place->opT : 0.0; }
  /** Before the snap of a place kick (the units set, linemen in their stances). */
  bool placeSet() const { return cfg.place && t < cfg.place->setT; }
  Ent* placeSnapper = nullptr;
  Ent* placeHolder = nullptr;
  Ent* placeKicker = nullptr;
  int placeLook = 0;             // the rush the block unit is in (PlaceKickSpec::look)
  bool placeSnapped = false, placeKicked = false;
  bool placeBlocked = false;     // off a hand at the line: a loose ball, live for both teams
  bool placeTipped = false;      // fingertips on it: it flies on, slower and off its line
  Ent* placeBlockBy = nullptr;
  double placeBlockT = -1;       // when (sim time)
  double placeBlockX = 0;        // where the ball was touched (yd past the spot)
  bool placeCrossed = false;     // reached the posts' plane
  bool placeGood = false, placeShort = false;
  double placeCrossZ = -1, placeCrossY = 0;  // height and across (+ left of the middle) at the plane
  double placeLandX = 0;         // where a short kick came down
  /** His job and what he is doing (nullptr: not a place kick, or not one of the 22). */
  const PlaceMan* placeMan(const Ent* e) const;
  /** Where the i-th man of a unit (as Game::orderPlaceUnits orders it) lines up for a place kick, the block unit in
   *  rush look `look` (the presentation stages a user's kick in the same spots before its play starts). */
  static V2 placeAlign(bool kickUnit, size_t i, int look, double losX, double spotX, double mid);

  // ---- pre-snap adjustments (before the first step only). Deterministic: none of them draws from the rng, and a
  // play nobody adjusts runs exactly as before. Left / right are the offense's (+y / -y).
  enum class LineAdj { Base, ShiftL, ShiftR, Pinch, Spread };
  enum class ShellAdj { Base, Press, Off, ShowBlitz, Disguise };
  enum class DefAssign { Blitz, Spy, Hook, Flat, Deep, Man };
  /** The QB's progression: the play's reads, updated by hot routes (a receiver kept in to block drops out). */
  std::vector<std::string> readOrder;
  int slide = 0;              // pass protection slide: +1 toward +y, -1 toward -y
  bool maxProtect = false;    // backs and tight ends stay in to block
  /** The protection as called and its result (Sim/Trenches.h): the play's own (OffPlay::slide), a slide (full or half)
   *  and a Mike the user calls. setSlide: the line's slide (the same way again: a full slide); idMike: the man the line
   *  counts as the Mike (nullptr: none called); cycleMike: the next man in the box (after the last: none). */
  Protection prot;
  void setSlide(int dir);
  bool idMike(Ent* d);
  Ent* cycleMike();
  /** The protection's own rules played (a slide or a Mike called); false: the line's old rule, to the man. */
  bool protRules() const { return slide != 0 || prot.mike != nullptr; }
  /** The run sent the other way at the line (the quarterback's call): the formation stays as it is, the play's aiming
   *  point and its blocking mirror; an offset back beside the quarterback crosses to his other side. */
  bool runFlip = false;
  bool flipRun();
  /** The run's aiming point across from the ball as it will be run (+ = the offense's left): the play's, mirrored by a
   *  flipped formation and by a run flipped at the line. 0 when the play is not a run. */
  double runAimDy() const;
  LineAdj dlAdj = LineAdj::Base;
  LineAdj lbAdj = LineAdj::Base;
  ShellAdj shellAdj = ShellAdj::Base;
  bool preSnap() const { return t == 0 && phase == SimPhase::Live && !cfg.kick; }
  /** Someone is still walking to his spot (walkFrom / motion / a shift): the formation is not set. */
  bool walking() const {
    // (the play's own motion - OffPlay::motion - is part of getting set: the ball is snapped as he gets to his spot)
    if (motionEnt_ && motionState_ < 2) return true;
    for (const Ent* e : ents)
      if (e->shiftTo && !e->inMotion) return true;
    return false;
  }
  /** The play's motion man (OffPlay::motion; nullptr: none) and where he is in it (0 waiting for the formation to set,
   *  1 moving, 2 at his spot: the ball can be snapped). */
  Ent* motionEnt_ = nullptr;
  int motionState_ = 0;
  /** The formation is set but for the play's motion man on his way (the set clock runs through a jet motion: the snap is
   *  timed to it, and the director snaps once he is there - motionPending() false). */
  bool setButMotion() const {
    for (const Ent* e : ents)
      if (e->shiftTo && !e->inMotion && !(e == motionEnt_ && motionState_ == 1)) return false;
    return !(motionEnt_ && motionState_ == 0);
  }
  bool motionPending() const { return motionEnt_ && motionState_ < 2; }
  double motionPreSpeed_ = 0;  // a jet man's pre-snap speed (his motion takes about the set's second)
  /** Option plays: the defender read (the zone read's back-side end, the RPO's conflict defender), and the
   *  quarterback's decision (he kept it / pulled it to throw). */
  Ent* readEnt = nullptr;
  bool qbKept = false;
  bool rpoThrow = false;
  /** The run's blocking job of a man at the snap (RunScheme::jobs: "kick", "wrap", "lead", "trap", "arc"; "" none). */
  const char* runJob(const Ent* e) const;
  bool passPlay() const;
  /** Hot route: a new route (any ROUTES() name, "block" keeps him in) for an eligible receiver on a pass play. */
  bool hotRoute(Ent* e, const std::string& route);
  void setProtection(int slideDir, bool maxProt);
  void adjustLine(LineAdj a);
  void adjustLBs(LineAdj a);
  void adjustShell(ShellAdj a);
  /** A defender's new assignment (the user's defensive hot route). */
  bool assignDefender(Ent* d, DefAssign a);
  /** Motion / receiver shift: move an eligible receiver dy yards across the formation; his route runs from the new
   *  spot, and a defender manned up on him travels with him (motion shows man coverage). */
  bool motion(Ent* e, double dy);
  /** The blocking the line would set against the defense as it now stands (the play art shows it before the snap). */
  void previewBlocks();
  /** Walk a player to his new alignment from where he stands (an audible / flipped formation rebuilt the play). */
  void walkFrom(Ent* e, const V2& from);
  /** Presentation clock before the snap: shifted players walk to their new spots. */
  void presnapStep(double dt);
  /** The user's engaged rusher tries a move (see Ent::rushEnergy): won, he sheds the block; stoned, he stalls and loses
   *  more energy. False when he is not engaged or still recovering from the last one. */
  bool rushMove(Ent* d, const std::string& move);
  /** One rush move's odds (logit) against the men on him - the contest a user's press and (Tune::cpuMoves) a CPU rusher's
   *  moves both go through: the move's skill against the blocker's answer to it, his power worn, the rusher tired, the
   *  same move again, a second blocker, the blocker's read of the kind of move (Sim/Trenches.cpp). */
  double moveOdds(const Ent* d, const std::vector<Ent*>& blockers, const std::string& move, bool tired) const;
  /** Every move tried this play, in order (a user's press and a CPU's): who, the move, won, when. */
  struct RushTry {
    const Ent* d = nullptr;
    std::string move;
    bool won = false, user = false;
    double t = 0;
  };
  std::vector<RushTry> rushTries;
  /** Every block shed this play (doShed): the defender, the move it was given, a pass rep or not, when. */
  struct ShedNote {
    const Ent* d = nullptr;
    std::string move;
    bool passPro = false;
    double t = 0;
  };
  std::vector<ShedNote> shedNotes;
  /** After the whistle: a pass dead in the air (out of bounds, past the end line) flies on until it lands. */
  void coastBall(double dt);
  /** A punt's two units from the snap to the catch (see PlaySim.cpp). False: the man is left to the ordinary return code. */
  bool thinkPuntUnit(Ent* e);
  /** Pre-snap: the user walks his defender to a new spot (stick = direction in the offense frame, length 0..1; a
   *  jog at full tilt). He stays on his side of the ball, on the field; his assignment runs from where he stands at
   *  the snap (a rusher's lane, a linebacker's gap, a zone dropped from there, his man followed). */
  bool userPresnapMove(const V2& stick, double dt, int slot = 0);
  /** A deep zone (middle of the field, thirds, halves, quarters), for the play art. */
  static bool deepZone(const std::string& z);
  Ent* carrier = nullptr;
  UserInput input;
  Ent* user = nullptr;
  /** Local multiplayer: the other humans on the field this play, each driving one man of his own side with his own
   *  input. Slot 0 is user / input above (the play's first human: the offense's play caller, else the defense's);
   *  mates[i] is slot i + 1. A man is never driven by two slots. */
  struct UserSlot {
    Ent* ent = nullptr;
    UserInput input;
    Side side = Side::Off;
  };
  std::vector<UserSlot> mates;
  int userSlots() const { return 1 + static_cast<int>(mates.size()); }
  Ent* slotEnt(int s) const { return s <= 0 ? user : (s - 1 < static_cast<int>(mates.size()) ? mates[s - 1].ent : nullptr); }
  UserInput& slotInput(int s) { return s <= 0 || s - 1 >= static_cast<int>(mates.size()) ? input : mates[s - 1].input; }
  /** The slot driving e (-1: the CPU's man). */
  int slotOf(const Ent* e) const;
  /** The input of the human driving e (slot 0's when e is nobody's). */
  UserInput& inputOf(const Ent* e) { const int s = slotOf(e); return slotInput(s < 0 ? 0 : s); }
  /** Slot s takes e (the man he had goes back to the CPU). False if another slot has e. */
  bool setSlotEnt(int s, Ent* e);
  /** Another human on side `side`: his man is `prefer` if it is on the field and free, else the next free man by the
   *  side's order (offense: the backs, then the ends and receivers; defense: the linebackers, then the secondary, then
   *  the line). Returns his slot. */
  int addMate(Side side, Ent* prefer = nullptr);
  /** Before the snap, a human on offense who is not on the quarterback steps through the eligible men (dir +1 / -1). */
  bool cycleEligible(int slot, int dir);
  size_t readIdx = 0;
  const Ent* qbLook = nullptr;  // the receiver the quarterback is reading now (zone defenders read his eyes)
  /** The quarterback's eyes (Sim/QBVision.h, Tune::qbVision): the gaze and its cone, each step (qbEyes.on: in play now). The
   *  hooks below hand back the play's old numbers whenever qbEyes.on is false. */
  QbVision qbEyes;
  /** Vision in play for this play's quarterback now (his knob and his human's setting; the ball his, on a pass, unthrown). */
  bool visActive() const;
  /** Where his gaze is (yd ahead of him along it, offense frame). */
  V2 visPoint(double yd) const;
  /** How far (deg) receiver r is off his gaze, and the soft edge's cost there (0..1). */
  double visOffDeg(const Ent* r) const;
  double visFall(const Ent* r) const;
  /** The CPU's read: how much less open r looks off his eyes (0 off). */
  double visReadPen(const Ent* r) const;
  /** Defender d's read of the eyes: the pull on an underneath zone man toward receiver r (yd; off: zoneEyes for the
   *  quarterback's read, as before), a deep man's lean across toward the gaze at his target spot (yd; 0 off). */
  double visZoneEyes(const Ent* d, const Ent* r) const;
  double visDeepShift(const Ent* d, const V2& tgt) const;
  double readT = 0;
  bool dropDone = false;
  double dropDoneT = 0;  // sim time the QB hit the top of his drop
  double throwStart = -1;
  bool handedOff = false;
  bool runRead = false;
  double runReadT = 99;
  bool passThrown = false;
  /** The throw, committed at the start of its wind-up: the target, the planned release (at), and what may still change
   *  in the wind-up - the type (a user's tap or hold, setUserThrow), a late switch of target (only until
   *  Tune::switchLast s before the release and within Tune::switchDeg of the line he started on), a pump fake calling it
   *  off (cancelUserThrow). A hit in its last 0.12 s - the arm coming through, the captures' cock to release - is a hit
   *  as he throws: the ball comes out off its line and he goes down ("hitthrow"); a hit before that is a sack (or the
   *  ball stripped). The release is on a sim step: at is when it happens. */
  struct PendingThrow {
    Ent* tgt;
    bool lob;
    double at;  // the planned release (sim time); in lastThrow, the release itself
    bool away;
    int style = 0;  // UserInput::passStyle (the CPU throws 0 / 1 by its lob call)
    bool shovel = false;  // decided as the throw starts (the windup's clip and the flight agree: a back running past
                          // the quarterback was shovelled to in the clip and thrown to 18 yd downfield in the sim)
    double t0 = 0;                       // the wind-up's start: the commit (sim time)
    ThrowKind kind = ThrowKind::Set;
    Ent* tgt0 = nullptr;                 // the target at the commit
    bool switched = false;               // the target changed late in the wind-up (tgt is the new one)
    double switchT = -1;
    bool user = false;                   // a human's throw (the press started it)
  };
  std::optional<PendingThrow> pendingThrow;
  /** The commit of the pass that left his hand (from its release on; at = the release). */
  std::optional<PendingThrow> lastThrow;
  /** The quarterback's footwork (QbAct): the action under way - or, once it is over, the last one. Events (sim.events,
   *  each at the step it happens): "dropback" (a the QB, note the QbDrop's name) as the drop starts; "pocket" (a the QB,
   *  note the QbAct's name) for every new action, a re-planned one too (n moves on); "windup" (a the QB, b the target or
   *  nobody for a throwaway, note the ThrowKind's name) at the commit; "throwswitch" (b the new target); "hitthrow" (a the
   *  hitter, b the QB) when the ball comes out as he is hit; then "throw" / "throwaway" at the release as ever. */
  QbAction qbAct;
  /** The dropback: its kind, when it started, when his back foot plants (dropDone from then; feet set Tune::setSettle s
   *  later) and its depth (yd from where he took the snap). None until it starts. */
  QbDrop qbDrop = QbDrop::None;
  double qbDropT0 = -1, qbDropPlantT = -1, qbDropDepth = 0;
  /** A late target switch of the user quarterback's pass in its wind-up: role's man (an eligible receiver on his feet)
   *  becomes the target if it is not past Tune::switchLast s before the release and he is within Tune::switchDeg of the
   *  line the throw started on. False otherwise (nothing changes). */
  bool switchUserThrow(const std::string& role);
  /** Why the last pass fell incomplete, in a few plain words with its catch chance ("dropped: hit at the catch, catch
   *  chance 64%"), from what the commit stored (Ball::fcCause ..; Sim/PassInput.cpp); "" when it was caught or there was
   *  no pass. */
  std::string passWhyText() const;
  /** The wind-up (s, the commit to the release) of a throw of kind k by q: the captures' hands-part wind-up for his
   *  release (throw power + awareness); a human's is Tune::userWind of it, never under the captures' quickest. */
  double windup(const Ent* q, ThrowKind k, bool human) const;
  bool pressured = false;
  std::string pressWhy;
  double pressT = 0;
  void notePressure(const Ent* q, const char* how);
  bool scramble = false;
  double scrambleT = -1;  // when he took off
  /** Play action: the side the run is faked to (+1 left / -1 right, offense frame), whether the quarterback boots
   *  away from it after the fake, and where he sets up (y): the middle, or on a boot the far side. */
  double paSide() const { return cfg.flip ? 1.0 : -1.0; }
  bool paBoot() const;
  /** Play action: when the fake reaches the mesh (from the back's depth) and when the ball is pulled after it. */
  double paMeshT() const;
  double paPullT() const { return paMeshT() + 0.2; }
  mutable double paMeshT_ = -1;
  /** The run exchange, fixed as the ball is snapped (the first time it is asked for). `at` is where the back takes the
   *  ball, on his path (`dir`) from his stance to the hole; `qbAt` where the quarterback gives it from, an arm's length
   *  off that path on his own side of it; `T` when the two get there together; `go` when the back leaves his stance to
   *  be there at a run. A toss has no mesh: `T` is its release and the ball is `tossDur` in the air to the back. */
  struct Mesh {
    bool ok = false, toss = false;
    V2 at{0, 0}, qbAt{0, 0}, dir{1, 0};
    double T = 0, go = 0, tempo = 0.7, tossDur = 0;
    double away = 1;  // the side the quarterback carries his fake out to after it (+1 left / -1 right): away from the run
  };
  const Mesh& mesh() const;
  /** Play action's mesh: the inside run to the fake's side (paSide), at the fake's own time (paMeshT). */
  const Mesh& paMesh() const;
  Mesh meshFor(const std::string& role, double aimDy, RunStyle style, double nominalT) const;
  mutable Mesh paMesh_;
  /** A run with an exchange (not a sneak, not a quarterback run), played through the mesh (Tune::mesh). */
  bool meshOn() const;
  /** Seconds until the ball changes hands (the presentation starts the two-man capture ahead of it); < 0 once it has. */
  double meshIn() const;
  /** A toss in the air: when it left the quarterback's hands (-1: none), and from where (the back has it at
   *  tossT0 + mesh().tossDur; the "toss" event marks the release, "handoff" the catch). */
  double tossT0 = -1;
  V2 tossFrom{0, 0};
  double meshDoneT = -1;  // when the ball changed hands (the quarterback carries out his fake from it)
  bool meshBurst = false; // the back has started his burst to the mesh (he jogs his first steps: thinkIdle)
  mutable Mesh mesh_;
  mutable Mesh premesh_;  // (what mesh() / paMesh() answer before the snap: worked out afresh each time, never fixed)
  double qbSetY() const;
  bool slideRolled = false;  // a scrambling quarterback's slide-or-not, decided once
  double qbThrowFace = 0;  // where the quarterback turned for his throw (the renderer's)
  FoulRisk foulHold, foulDpi, foulDhold, foulRough, foulMask, foulOpi;
  int brokenTackles = 0;
  double catchX = 0;
  double catchSep = -1;
  double throwSep = -1;
  double arriveSep = -1;
  int catchNear = -1;
  double dblFirstT = -1;
  double dblTeamT = 0;
  double olBlockDepth = -99;
  double manGap[6] = {0, 0, 0, 0, 0, 0}, manGapN[6] = {0, 0, 0, 0, 0, 0}, manSpd[6] = {0, 0, 0, 0, 0, 0}, recSpd[6] = {0, 0, 0, 0, 0, 0};
  int throwPath = -1;
  int taWhy_ = 0;  // why the ball was thrown away: 1 the user, 2 hot read with nobody, 3 under pressure, 4 late
  bool firstContact = false;
  const PlayConfig cfg;
  const double los;
  const double by;
  std::vector<std::pair<std::string, Ent*>> offRoles;
  std::vector<std::pair<std::string, Ent*>> defRoles;
  V2 wind;

  Ent* recoveredBy = nullptr;
  Ent* fumbler = nullptr;
  Ent* firstFumbler = nullptr;  // (the man who put the ball on the ground first: the run is his)
  std::string fumbleHow;     // "strip" (punched out by the second man), "hit" (jarred loose at the tackle), "sack"
  std::string recoverHow;    // "dive" (on the ground with it), "scoop" (picked up on the run)
  Ent* intBy = nullptr;
  Ent* pbuBy = nullptr;
  Ent* sackBy = nullptr;
  Ent* forcedBy = nullptr;
  std::vector<Ent*> tacklers;
  Ent* catcher = nullptr;
  Ent* passer = nullptr;
  bool deepContested = false;
  bool thrownAway = false;
  std::string endReason;

  // ---- lookups
  Ent* offRole(const std::string& role) const;
  Ent* defRole(const std::string& role) const;
  bool isLive() const { return phase == SimPhase::Live; }
  /** A man in a tackle's capture (its root path moves him, not his legs: Ent::capIdx). */
  bool inWrap(const Ent* e) const { return e->capIdx >= 0; }
  /** Optional observer called after every step (headless realism metrics). */
  std::function<void(const PlaySim&)> onStep;

  // ---- main loop
  /** Advance one tick (default 1/60 s). No-op once the play is dead. */
  void step(double dt = SIM_DT);
  /** Run the play to completion with AI only (headless). */
  const PlayResult& runToEnd(double maxT = 40);
  void endPlay(const std::string& reason);

  // ---- user control
  void pickUserEnt(Side side);
  /** (slot: which human switches - he never takes a man another human has) */
  void switchUser(int slot = 0);
  /** Switch to the teammate that lies in a direction from the man the user has (dir: offense frame, any length): the
   *  nearest man within about 50 degrees of it. False when nobody is that way. */
  bool switchUserToward(const V2& dir, int slot = 0);

  // ---- queries / actions (public in TS)
  V2 zoneLandmark(const std::string& z) const;
  double ballSpotX() const;
  /** Which team currently "has" the ball: offense unless a turnover happened. */
  Side possSide() const;
  V2 predictPos(const Ent* e, double T) const;
  /** The CPU quarterback commits to a pass to tgt (the wind-up starts now; PlaySim::pendingThrow). */
  void startThrow(Ent* qbEnt, Ent* tgt, bool lob);
  double throwSpeed(const Ent* qbEnt) const;
  /** Longest pass (yards of air from the QB) the arm can put on a receiver. */
  double maxAir(const Ent* qbEnt) const;
  bool trailPlay(Ent* e, Ent* c);
  /** Change e's velocity by dv over dur seconds (no single-frame velocity jumps). */
  void impulse(Ent* e, const V2& dv, double dur);
  /** Start a highlight-stick move (false if he can't now: no ball, a move still on, down, engaged). side 0 = the sim
   *  picks (a juke away from the tackler, a stiff arm toward him). */
  bool startMove(Ent* e, Move m, double side = 0);
  /** The stutter's set-up (Sim/Carrier.cpp): the free men closing on the carrier c, near and facing him, break down for a
   *  beat their play recognition sets, and his next move inside the window is a bigger one (Ent::setupUntil). */
  void stutterSetUp(Ent* c);
  /** A pursuer e that c's stutter broke down: the speed he closes at (sp: what he would have). */
  double stutterGather(const Ent* e, const Ent* c, double sp) const;
  /** The highlight: the move that suits this carrier against the man about to tackle him (Move::None if nobody is
   *  close), and that man. A power back trucks a man in front, an elusive one spins him; a man coming from the side
   *  gets the stiff arm, a man going low gets hurdled. */
  Move suggestMove(const Ent* c, const Ent** threat = nullptr) const;
  /** The tackle logit shift from the moves live at a contact (the carrier's lower it, the defender's raise it). */
  double moveTackleAdj(const Ent* d, const Ent* c, double facing, bool arm, bool dive) const;
  /** A man's velocity after a step toward `want`, by the human steering limits: the sim's own law, or for a man a
   *  player's stick drove on this step his player's steering on it (Ent::steer, setUserSteer). */
  V2 steerVel(const Ent* e, const V2& vel, const V2& want, double dt) const;
  /** The steering law itself: with boost nullptr the sim's own, to the bit; with one, its numbers on the sim's terms
   *  (uncapped: steerVel holds a boosted man to the sim's speed). */
  static V2 steerLaw(const Ent* e, const V2& vel, const V2& want, double dt, const SteerBoost* boost);
  /** Slot s's man steers by b on the steps his stick drives him (b.on false: the sim's law). Set before each step: a man
   *  switched to has none until it is set. False when the slot has no man. */
  bool setUserSteer(int slot, const SteerBoost& b);
  /** The zone read with a human on the quarterback (Sim/Carrier.cpp): his keep press counts now (the window before the
   *  read at the mesh; no press, he gives it), and whether he has pressed. */
  bool optionWindow() const;
  bool optionPulled() const { return userPull_; }
  /** The zone read's end: squeezing the back now (false: staying for the quarterback, or still reading it). */
  bool readEndSqueezing() const { return endSqueeze_; }
  /** The user quarterback's pass in its windup (the throw started on the press): its type (UserInput::passStyle's: 0
   *  bullet, 1 lob / touch, 2 high, 3 low), lobbed or not, and not to leave before sim time minAt (a press that may still
   *  turn out a tap; ignored for a shovel, and < 0 for none). False when there is no such pass to change. */
  bool setUserThrow(int style, bool lob, double minAt);
  /** The user quarterback's pass in its windup called off (a pump fake: UserInput::pumpFake shows it); the throw request
   *  is cleared too. False when there is none. */
  bool cancelUserThrow();
  V2 routeWant(const Ent* e, const V2& pos, const V2& vel, size_t& idx) const;
  /** Expected separation (yards) at the catch point if thrown now. */
  double openness(const Ent* r, const Ent* qbEnt) const;
  /** shovelAt: the shovel decided as the throw started (1 / 0), or -1 to decide it at the release. */
  void throwBall(Ent* qbEnt, Ent* tgt, bool lob, int style = 0, int shovelAt = -1);
  /** The pass in the air was a shovel (an underhand flip to a man a few yards away): the renderer plays one. */
  bool shovel = false;
  void throwAway(Ent* qbEnt);
  /** Where the airborne ball reaches catch height (~1.3 yd) on descent. */
  V2 ballLanding() const;
  /** Where defender d reads the ball coming down: ballLanding() plus his read's error, which closes as it comes down
   *  (Tune::landErr; a fixed draw per man and throw off a hash - the play's rng is not touched). */
  V2 landingFor(const Ent* d) const;
  /** How far (deg) d's body faces from where the ball in the air is coming from (0: square to it). */
  double ballFacingDeg(const Ent* d) const;
  /** Defender d can see the pass now (Tune::eyesOn): facing it, or looking back over his shoulder in time - never the
   *  man on the target with his back to it. */
  bool eyesOnBall(const Ent* d) const;
  /** The rule itself, whether or not it is in play (the telemetry asks it with Tune::eyesOn 0 too). */
  bool canSeeBall(const Ent* d) const;
  bool intBlind = false;    // (telemetry: an interception by a man who could not see the ball - PlayResult::intBlind)
  double intFaceDeg = -1;
  bool pbuBlind = false;
  /** A tackler and the man with the ball meeting, COMMITTED at reach time (Sim/Tackle.cpp, 2026-11-29): Tune::
   *  tackleCommitT s before the contact the one roll is made and the capture the renderer plays is chosen
   *  (TackleCaps.h, by its key), and the sim makes it so - the tackler steered on a plan to the capture's place on the
   *  carrier, the carrier held on his line (a CPU man; a human's until the freeze), the contact on the committed step,
   *  then both men on the capture's root paths. Units: yd, yd/s, radians in the offense frame, sim seconds. */
  struct TackleCommit {
    Ent* tkBy = nullptr;      // the tackler
    Ent* tkCar = nullptr;     // the man with the ball (the quarterback on a sack)
    Ent* tkAssist = nullptr;  // a committed second man (a gang capture's third man), else nullptr
    /** 1 down (a tackle; tkSack: a sack), 2 whiff (missed, no contact), 3 broken (contact, he stays up), 4 hit as he
     *  throws (the pass comes out knocked off its line, the passer goes down) */
    int tkFate = 0;
    int tkKind = -1;          // the capture's kind (tkcap::Kind: 0 tackle 1 sack 2 whiff 3 broken 5 gang)
    int tkMove = 0;           // the carrier's move in it (Move as int: the one that beat him on a broken tackle)
    bool tkArm = false, tkDive = false, tkBig = false, tkSack = false, tkFumble = false, tkStrip = false;
    double tkT = -1;          // the contact's step
    double tkCommitT = -1;    // when it was (last) committed
    double tkFreezeT = -1;    // from here nothing changes it: Tune::tkFreezeHuman s before tkT with a human's man in it, else the commit itself
    int tkCommits = 0, tkRev = 0;  // commits of this meeting; the ones that changed it (each explained in tkWhy)
    std::string tkWhy;        // "user", "off his line: carrier|tackler", "qb threw", "ball gone", ...
    V2 tkAt{0, 0};            // the contact: the carrier's place on the field (x, y, yd; no height) - his pelvis's ground point, the capture frame's origin
    V2 tkCarAt{0, 0}, tkCarVel{0, 0};  // the carrier at tkT as predicted (the sim puts him there)
    double tkCarFace = 0;
    V2 tkByAt{0, 0}, tkByVel{0, 0};    // the tackler at tkT
    double tkByFace = 0;
    V2 tkAsAt{0, 0};          // the assist at his hit (tkT + the capture's aHit)
    double tkH = 0;           // the contact frame's heading (the carrier's facing at tkT)
    int tkClip = -1;          // tkcap::kCaps index; tkClipKey its key (the carrier's asset; a whiff's the tackler's)
    const char* tkClipKey = "";
    int tkCarClip = -1;       // a stumble (Tune::stumbleP): the carrier's own capture (a tkcap::Stumble), tkClip the tackler's; else -1
    double tkClipStart = 0;   // asset s of the contact in the clips (each man's own start: kCaps[tkClip].c/t/a.start)
    V2 tkRest{0, 0};          // the carrier's rest point (his pelvis when he lies still)
    V2 tkSpot{0, 0};          // where the ball is spotted: the capture's first touchdown of ball / knee / elbow
    double tkSpotT = -1;      // its sim time (the whistle); < 0 none (broken, whiff, fumble, hit as he throws)
    double tkDownUntilCar = -1, tkDownUntilBy = -1, tkDownUntilAs = -1;  // each man up again (< 0: stays up)
    bool tkDone = false;      // the contact has happened
    double tkFitErr = 0;      // (diagnostics) the capture's spot against the momentum's (yd)
    double tkResCar = 0, tkResBy = 0;  // (diagnostics) each man off his committed place at the contact (yd)
    // (the commit's own: its draws' key, the carrier's held want, the predicted paths from tkBt0, a step apart)
    uint64_t key = 0;
    V2 hold{0, 0};
    double bt0 = 0;
    std::vector<V2> carP, byP, asP;
    double target = 0, latY = 0;      // the momentum's forward fall (yd along his goal) and drift
    bool asStarted = false;
    bool tkProtect = false;   // the carrier covered up (R1, Ent::protecting) when it was committed: a press or a release
                              // of it before the freeze commits it again (a human's input, Tackle.cpp tackleStep)
    int keepFate = 0, prevClip = -1;  // (a re-commit: the fate it keeps - 0 a new roll, a human's - and the capture it had)
    // a player's press in it, graded (Sim/ContactGrade.h): the carrier's (truck, stiff arm) and the tackler's (hit stick,
    // lunge, wrap); band 0 none. tkP the tackle's odds as rolled; tkPf / tkPfHit the fumble's and the hit stick's share of
    // it (a press inside the freeze re-reads the fumble with them); tkLate the moves pressed inside the freeze (bits)
    struct PressGrade {
      int move = 0;          // Move as int
      int band = 0;          // ContactGrade.h: 0 none, 1 early, 2 late, 3 good, 4 perfect
      double q = -1;         // 0..1 the press's quality: its timing x its squareness
      double timing = 0, square = 1;
      double lead = 0;       // s from the press to the contact
      double shift = 0;      // the logit it moved the tackle's odds by (against the old window's)
      bool late = false;     // pressed inside the freeze: only the fumble and the big hit could follow it
    } grCar, grBy;
    double tkP = -1, tkPf = 0, tkPfHit = 1;
    int tkLate = 0;
  };
  std::vector<TackleCommit> tks;  // this play's meetings in order (an open one, not yet at its contact, last)
  /** The captures the presentation has loaded (one entry per tkcap::kCaps entry, non-zero: loaded); empty (the default):
   *  all of them. Every pick and re-pick of a meeting's capture is made among these - the nearest loaded one of the kind
   *  wanted; a kind with none loaded at all is picked from the whole table (and counted). Process-wide, as the library
   *  the game streams is: set it when the director reseeds the pack (per quarter), clear it for the headless tools. */
  static std::vector<uint8_t> captureMask;
  /** How many captures of a kind (tkcap::Kind) and sub (< 0: any) the mask lets the sim pick. */
  static int capturesLoaded(int kind, int sub = -1);
  /** s after the contact a man in capture ci as role (0 carrier 1 tackler 2 assist) is up again: his capture's lie and
   *  get-up, and never before its path has run out (plus the pack's get-up when it leaves him down); < 0: he stays up. */
  static double captureDownFor(int ci, int role);
  /** A block scene COMMITTED ahead of its moment (Sim/Block.cpp, 2026-12-01; Tune::blockScenes). When the sim decides a
   *  rep's outcome - the shed hazard fires (a pass rusher's win, a defender off a run block), a run block's pancake roll, a
   *  rusher's move stoned (the CPU's, shown; a human's, rolled at the press) or won (a human's) - it does not happen there:
   *  a block capture (bkcap::kCaps, by bkClipKey) is picked and the moment falls on its own time from the contact to the
   *  win / stoned / pancake frame (evT), clamped to 0.25-0.4 s ahead. Until bkTRel both men are moved on the capture's root
   *  paths (bkcap time bkCs0 at bkT0, one sim s a capture s), in the frame (bkO: the defender's pelvis at the capture's
   *  contact, yd; bkH: its x axis, rad); the blocker's start off the relation is taken out over 0.25 s. At bkTRel the
   *  outcome takes effect (the old code's, with the stun drawn at the commit) and the event fires: "shed" (note: the named
   *  move), "pancake", "rushfail". Frozen once committed: nothing changes it; it is called off (bkCancel) only if the pair
   *  is broken up by something else (a tackle's capture, a blocker leaving downfield). Units: yd, rad, sim s. */
  struct BlockScene {
    Ent* bkD = nullptr;      // the defender (rusher)
    Ent* bkB = nullptr;      // the blocker (the scene's; a second blocker on him rides as before)
    int bkScene = 0;         // 1 a rusher's win, 2 a stoned move, 3 a run block's pancake, 4 a defender off a run block, 5 an engagement's opening (shown only: not driven), 6 a run block held (Tune::runDrive: the rep goes on at its end)
    int bkClip = -1;         // bkcap::kCaps index; bkClipKey its key
    const char* bkClipKey = "";
    const char* bkAssetB = "";  // each man's asset, and its s at bkT0 (start + bkCs0: the renderer starts it there)
    const char* bkAssetD = "";
    double bkStartB = 0, bkStartD = 0;
    bool bkMir = false;      // a mirrored entry (its men's <asset>_MIR)
    int bkSide = 0;          // a win: the side he goes by his man, +1 his left / -1 his right (the capture's); bkSideWant the sim's
    int bkSideWant = 0;
    std::string bkMove;      // the named move ("spin", "swim", "rip", ...: the event's note, the trench UI's)
    int bkMoveCap = 0;       // the capture's own move (bkcap::Move: 0 none 1 spin 2 arm over 3 corner)
    bool bkUser = false;     // a human's press
    double bkT0 = -1, bkTRel = -1, bkCs0 = 0;
    V2 bkO{0, 0};
    double bkH = 0;
    bool bkReleased = false, bkCancelled = false;
    bool bkDrive = true;     // its capture moves the pair (false: shown only - an opening; a stoned move, Tune::bkStonedDrive 0)
    V2 bkToGoal{0, 0};               // (the defender's way to his goal at the commit)
    std::vector<double> bkStunDraw;  // (the beaten blockers' stun draws, made at the commit: the play's stream in its old order)
  };
  std::vector<BlockScene> bks;  // this play's block scenes in commit order
  /** The block captures the presentation has loaded (one entry per bkcap::kCaps entry, non-zero loaded); empty: all.
   *  Picks are made among these; a scene with none of its kinds loaded picks from the whole table (counted). */
  static std::vector<uint8_t> blockMask;
  /** The pick (table-agnostic: SimTests runs it on a fixture with mirrored entries). Among caps[0..n) of the scene's
   *  kinds (pick 1, loaded by mask when it has any): a win's on the side wanted when there is one, else the other side
   *  (sideFell); then the named move's (spin -> Spin, swim / club -> ArmOver, bull / longarm -> the big win with no move or
   *  the bull rush hold; a stoned move of any other name -> a hold with no spin), else any; then (wantGap >= 0, m) one
   *  whose pelvises' gap at the commit (Cap::gap0) is within 0.3 m of the sim's pair's; by key among equals. */
  struct BkPick {
    int idx = -1;
    bool sideFell = false, moveHit = false, maskFell = false, gapFit = false;
  };
  static BkPick bkPick(const bkcap::Cap* caps, int n, int scene, int side, const std::string& move, bool blockerWins, uint64_t key,
                       const std::vector<uint8_t>* mask, double wantGap = -1);
  /** The block table (Sim/BlockCaps.h) as the sim reads it. */
  static const bkcap::Cap* bkTable(int& n);

 private:
  // ---- the expanded playbook's mechanics (Playbook.h RunScheme / PlayMotion / DefCall)
  struct RunJob {
    std::string job;      // "kick", "wrap", "lead", "trap", "arc"
    bool pulled = false;  // a lineman pulling (down the line behind it) rather than a back attacking
    bool turned = false;  // he has turned up into the hole / reached the man
    double toY = 0;       // where he pulls to (y)
  };
  std::unordered_map<const Ent*, RunJob> jobs_;
  void resolveRunJobs(std::vector<Ent*>& usedB, std::vector<Ent*>& usedD);
  bool thinkRunJob(Ent* e);
  /** The man the run's direction gives a relative label ("PG", "BT", ...) or the role itself. */
  Ent* jobMan(const std::string& who) const;
  bool endSqueeze_ = false;  // the zone read's end: squeezes the back (true) or plays the quarterback (false)
  double endRoll_ = 0;       // ... the snap's draw for it, and when he decides (Tune::readEnd; -1 decided)
  double endReadT_ = -1;
  bool userPull_ = false;    // a human quarterback pressed to keep it in the read's window (UserInput::optionKeep)
  bool readDone_ = false;
  double keepAim_ = 0;       // the quarterback's aim when he keeps it (y)
  Ent* rpoRecv_ = nullptr;
  double qbRunT_ = -1;       // a designed quarterback run: when he takes off with it
  bool designedQbRun() const;
  bool isWildcatPlay() const;
  void optionRead();         // the read at the mesh (zone read / RPO)
  bool readEndSqueezes() const;  // the read end's choice once he has read the play (Tune::readEnd; Sim/Carrier.cpp)
  void optionPress(const Ent* e);  // a human's keep press at the mesh (Sim/Carrier.cpp)
  Ent* screenEnt_ = nullptr; // the man the screen is thrown to
  // play motion (OffPlay::motion)
  double motionWait_ = 0;
  V2 motionTo_{0, 0};
  V2 motionVel_{0, 0};       // his speed at the snap (a jet man's running start)
  double motionSide_ = 0;    // a jet man's direction across the formation (+1 toward +y)
  void startPlayMotion();
  void snapPlayMotion();     // at the snap: he is at his spot, with his running start
  /** Where a jet man has to be at the snap, and how fast he goes, to meet the quarterback at the mesh. */
  void jetSpot(Ent* e, V2& at, V2& vel) const;
  // reverse (OffPlay::reverse)
  Ent* revEnt_ = nullptr;
  bool reversed_ = false;
  const Formation* form_ = nullptr;
  std::unordered_map<const Ent*, double> looseTry_;  // when each man last went for the loose ball
  /** A loose-ball dive's capture (Sim/DiveCaps.h) aimed at a spot: started at `from` (asset s) so his hands reach the
   *  turf T s on, at `hands` (yd), his first frame facing H (rad); cost what picked it. */
  struct DivePick {
    int cap = -1;
    double from = 0, T = 0, H = 0, cost = 1e9;
    V2 hands{0, 0};
  };
  bool aimDive(const Ent* e, int cap, double T, const V2& at, DivePick& out) const;
  DivePick pickDive(const Ent* e, const V2& at, double T);
  bool stepDive(Ent* e, double dt);  // a man on his dive's capture path (Ent::diveCap)
  double diveLeft(const Ent* e) const;  // s of his dive's capture still to play
  int diveSeq_ = 0;
  void stepBody(double dt);                          // the rigid ball, keeping pos / vel in step with it
  void startTumble(double spinScale);                // a pass knocked off its spiral
  void startGround();                                // a flight meets the turf: the rigid body takes it from here
  // ---- the plays on a pass, committed at the release (Ball::fcFate ..)
  /** One step of a pass in the air, as updateBall flies it (the commit's path is the flight to the bit). */
  void stepFlight(V3& p, V3& v, double dt) const;
  /** The time the men's and the ball's positions are at now: the step's own time once they have moved this step, the
   *  last step's before. */
  double baseT() const { return stepMoved_ ? t : t - SIM_DT; }
  bool stepMoved_ = false;
  /** A committed man's run to his spot: before goT his own (a receiver his route; a defender the run he was on, held),
   *  then at his spot at T (the want that gets him there on time, at most flat out). */
  struct PlanMan {
    Ent* e = nullptr;
    bool on = false;
    V2 spot{0, 0};
    double T = -1, goT = 0;
    bool route = false;
    V2 hold{0, 0};
    V2 in{1, 0};  // (the way the ball comes in at the play: he turns to it when he is not running)
    bool turn = false;  // (a receiver who turns to a ball from well off his run: catchFace in PlaySim.cpp)
    V2 look{0, 0};      // (a toe tap: not running, he faces the ball where he meets it at the sideline, not where it came from; 0 none)
  };
  PlanMan plan1_, plan2_;
  V2 planWantAt(const PlanMan& pm, const Ent* e, const V2& pos, const V2& vel, double posT, size_t& idx, double pd) const;
  /** The committed man of the play under way, if e is one. */
  const PlanMan* planOf(const Ent* e) const;
  /** Fix a man's play on the flight P / PV (positions and velocities a step apart, P[0] at sim time t0), near step i (the
   *  arrival's model's contact; on return the step chosen): the first step around it his plan - run with the sim's own
   *  law - gets him to his spot for, the class, his hand point, manAt / manVel / face there. False: he cannot be got to
   *  it. kind as Ball::fcFate; dive: the roll's layout; soon: his plan starts now (a tipped ball's man). A play laid out for
   *  (cls Dive) is committed with its capture: dcap (Sim/CatchDiveCaps.h; -1 none) and its root's facing at the contact
   *  dH (rad), its root on manAt, its hands on the ball; dLead the s before it he is taken onto its path (0 when soon). */
  bool commitMan(PlanMan& pm, Ent* e, int kind, const std::vector<V3>& P, const std::vector<V3>& PV, double t0, size_t& i, bool dive, bool soon, CatchClass& cls,
                 V3& hand, int& side, V2& manAt, V2& manVel, double& face, int& dcap, double& dH, double& dLead, double& dSpan, double& dR0);
  /** A layout's capture (Sim/CatchDiveCaps.h) for a ball at B: rolled (spot): the one whose hands are at its height, its
   *  run-in nearest his speed (runSp yd/s) and its ball from the ball's way (in: where it comes from), laid along his run
   *  (runDir) - his spot is then B less its hands; else (reach) the one whose hands reach B from `at`, where his legs get
   *  him. H: its root's facing at its contact (rad). -1: none. The reach's with his planned run (traj: his spot a step apart
   *  from now, the contact at Tc) also fits the lead that picks him up off it: lead[0..2] = its D, L, R0 (cdLeadFor's).
   *  kind as Ball::fcFate: a drop or a breakup (2, 3) takes a diving incompletion (Cap::drop - on the turf without the
   *  ball, up again by its end), a catch or a pick a diving catch. */
  int pickCatchDive(const Ent* e, int kind, const V3& B, const V2& runDir, double runSp, const V2& in, bool spot, const V2& at, double& H,
                    const std::vector<V2>* traj = nullptr, double Tc = 0, double* lead = nullptr) const;
  /** A man laid out for a pass on his capture's path (Ent::cdCap): started at his play, moved on it each step. */
  void startCatchDive(Ent* e, int cap, double H);
  bool stepCatchDive(Ent* e, double dt);
  void leadCatchDive(Ent* e);  // (the first play's man onto his committed capture Ball::fcDiveLead before its contact)
  std::vector<V3> tipPath_, tipPathV_;  // (the tipped ball's fall forecastTip flew, from tipT0_, and the step of its play)
  double tipT0_ = 0;
  size_t tipJ_ = 0;
  /** The whole pass committed from now (at the release, why nullptr; a re-commit names why: Ball::fcRev / fcWhy). */
  void commitPass(const char* why);
  /** The tipped ball's play re-committed off the ball as it comes off the first play (kind: tipVel's). */
  void commitTip(int kind, Ent* tipper);
  /** How the ball comes off a first play: 2 a drop off the receiver's hands, 3 a breakup in a defender's own play on
   *  it, 30 a breakup off the receiver's catch, 31 a bat at the line (the draws are the pass's own, laneU). */
  V3 tipVel(int kind, const Ent* who, const V3& v) const;
  /** The plays due this step (after the flight's step), and a human's re-commit before the freeze. */
  void playPlays();
  void playFirst();
  void playSecond();
  /** The catch itself (the first play's or a tipped ball's): in bounds, the carrier, a layout on its capture's path
   *  (diveCap / diveH: the play's Ball::fcDiveCap / fcDiveH) to the turf, down where it brings him to rest. */
  void catchBy(Ent* e, bool dive, bool contested, int diveCap = -1, double diveH = 0);
  // the user's hand in a pass (Sim/PassInput.cpp): his press for this pass (ballPressKind, kept from the release to the
  // play; Plain also when there is none - pressedBall says which), what it adds to his odds - a receiver's at the catch's
  // tightness, a defender's to his breakup's - and the rest of what his catch type or his swat / pick does
  bool pressedBall(const Ent* e) const;
  BallPlay pressKind(const Ent* e) const;
  double pressK(const Ent* e, bool contested = false, double tight = 0) const;
  double pickK(const Ent* e) const;       // (on his interception odds: a pick's)
  bool swats(const Ent* e) const;          // (a swat: never a pick)
  double fightK(const Ent* e) const;       // (off a defender's breakup odds: an aggressive catch high-points it)
  double catchKeepFor(const Ent* e, bool contested) const;  // (the speed he keeps through the catch: catchBy)
  double shoulderFrom(const Ent* e) const;  // (yd past the line from which a ball in stride is over the shoulder: commitMan)
  /** The press at step(): kept on the man with its kind and its timing grade against the committed play. */
  void notePress(Ent* u, BallPlay k);
  /** The aim moved by the user's lead (throwBall, before the error); a CPU thrower's comes back as it went. */
  V2 leadAim(const Ent* q, const V2& aim);
  /** Why the pass committed falls incomplete (Ball::fcCause / fcCauseK), and the press it counted (fcPlay ..): at the
   *  end of every commit. */
  void notePassWhy();
  double lastReplanT_ = -9;
  bool userDrove_ = false;  // (a human's man in the play driven since the last commit)
  /** The receiver's arrival rolled, Ta s ahead (the commit's odds). Draws Ball::fateU, not the play's rng (forceInt's film
   *  roll excepted). */
  struct FateRoll {
    int fate = 0;          // 0 nothing to roll (he will not get there), 1..4 as Ball::fate
    Ent* by = nullptr;
    bool rolled = true;    // false: not yet (ask again as the ball comes on)
    bool dive = false, cont = false;
    double p = -1, d = -1, pbu = 0;
    Ent* passed = nullptr;
    Ent* contBy = nullptr;  // (the defender a contested catch's breakup was rolled for)
    // (Sim/PassInput.cpp: the logit the catch's odds lost to the throw - placement, height, heat -, the coverage, the weather,
    // and the user's press (+ helps); a knock-out rolled - its odds, whether it came off, by whom)
    double kBad = 0, kCov = 0, kWet = 0, kPress = 0;
    double koP = -1;
    bool ko = false;
    Ent* koBy = nullptr;
  };
  FateRoll lastRoll_;  // (the receiver's roll the last commit made: notePassWhy)
  /** The knock-out roll on a catch rolled made (rollCatch, Sim/PassInput.cpp): the defender at the catch point with him
   *  (dbest, forecast dd yd from the catch) jars it loose? Writes the roll's odds into r. Draws laneU(dbest, 13), never
   *  the play's rng. */
  bool rollKnockOut(FateRoll& r, const Ent* e, Ent* dbest, double dd, double tight) const;
  /** The tipped ball forecast (Ball::fc2Fate ..): after the first play (kind 2 a drop off the receiver's hands, 3 a
   *  breakup in the defender's play, 30 a breakup off the receiver's catch, 31 a bat at the line) by tipper at the
   *  flight's state (p, v) s seconds after the release. */
  void forecastTip(int kind, const Ent* tipper, const V3& p, const V3& v, double s);
  /** What happened on a forecast pass, from this step's plays on the ball (the first play, the tipped ball's). */
  void settleFate();
  struct FcEvent {
    int oc;
    Ent* who;
    double at;
    V3 pos;
    std::string type;
  };
  std::vector<FcEvent> fcPend_;
  // (skip: a defender who cannot get there - out of it; at: the arrival read at this place Ta s on, not where the ball comes
  // down - a human's re-commit, Sim/PassInput.cpp)
  FateRoll rollCatch(double Ta, const Ent* skip = nullptr, const V2* at = nullptr);
  double laneU(const Ent* o, int k) const;
  /** Where and when (from baseT, s) the ball in the air passes nearest man x running at it (the commit's model of the
   *  arrival, on the ball's own flight while it is over the field); with no man, where it comes down. */
  void fateGeom(const Ent* x, bool chase, V2& at, double& z, double& dt) const;
  // exact memo for ballLanding(): pure function of ball pos/vel within a play
  mutable bool landingValid_ = false;
  mutable V3 landingPos_;
  mutable V3 landingVel_;
  mutable V2 landingOut_;

  /** slots: the depth chart slots the role reads, set ones only (Roster.h roleSlots); empty: the old pick. */
  Player* pickFrom(Team& team, const std::vector<Pos>& pos, std::vector<int>& used, const std::vector<DSlot>& slots = {});
  V2 alignPos(const FormationSlot& slot, bool flip) const;
  void setupOffense();
  void setupDefense();
  /** Every man's abilities for this play (Ent::rr / fx), before anyone's assignment reads his ratings. */
  void applyAbilities();
  bool abilOn_ = false;  // abilities in play on this play (Tune::abilTackle / abilAcc apply)
  /** Footing on a wet field (Sim/WeatherPlay.cpp): every man's grip for the play, and a hard cut's slip (from move()). */
  void applyFooting();
  void footing(Ent* e);
  uint64_t footKey_ = 0;  // (the play's slip key: one draw from its stream on a wet field; 0 dry)
  std::vector<Ent*> eligibles() const;
  void alignDefense();
  void setupAssignments();
  void assignBlocks();
  /** Pass protection by the call's rules (Sim/Trenches.cpp; protRules()): the slide side by gaps, the man side big on big,
   *  the Mike counted by the line, the backs and tight ends on the rest inside out; a rusher left over is unblocked (in
   *  usedD, given nobody). noteProtection: the result into prot (every assignment, either rule). */
  void assignProtection(const std::vector<Ent*>& blockers, const std::vector<Ent*>& targets, std::vector<Ent*>& usedB, std::vector<Ent*>& usedD);
  void noteProtection();
  void assignRoute(Ent* e, const std::string& rname);
  /** At the snap after any pre-snap change: everyone at his spot, blocking re-assigned against the new looks. */
  void finishPresnap();
  bool adjusted_ = false;
  std::unordered_map<const Ent*, V2> basePos_;       // the called alignment (shifts are relative to it)
  std::unordered_map<const Ent*, double> pressRoll_;  // the jam a pressing defender put on him at the line
  std::unordered_map<const Ent*, std::string> maxProtFrom_;  // routes max protect took away
  void moveTo(Ent* e, const V2& to);
  void thinkSpy(Ent* e);

  void ev(const char* type, Ent* a = nullptr, Ent* b = nullptr, const std::string& note = std::string());
  const std::vector<Ent*>& defendersOf(const Ent* e) const;
  const std::vector<Ent*>& teammatesOf(const Ent* e) const;
  double goalDir(const Ent* e) const;

  void updateSnap();
  void setCarrier(Ent* e);
  void think(Ent* e, double dt);
  bool applyUser(Ent* e);
  void thinkIdle(Ent* e);
  void thinkQB(Ent* e, double dt);
  // ---- the quarterback's eyes (Sim/QBVision.cpp): the step's gaze and cone; a throw's cost fixed at its commit (the turn
  // added to the wind-up, s) and taken at the release (x the placement error); 0 / 1 when vision is not in play
  void updateVision(double dt);
  double visWant(const Ent* q);
  double visThrowTurn(const Ent* q, const Ent* tgt);
  double visThrowAcc();
  // ---- the quarterback's actions (QbAct, PlaySim::qbAct)
  /** A new action from where he is now: to `to` over dur s, arriving at speed v1 (yd/s), shoulders at face. */
  void startQbAct(Ent* q, QbAct k, const V2& to, double dur, const V2& v1 = V2{0, 0}, double face = 0, bool cont = false);
  /** The dropback to the play's depth (dropX; a boot to its rollout spot): QbDrop's step count and the pack's timing. */
  void startDrop(Ent* q, double dropX);
  /** The pocket between the drop and the throw: the next action once the last is done (or a branch into an escape when a
   *  free rusher gets on top of him mid-move). readNear: the man he is reading is coming open (the hitch's cue). */
  void pocketStep(Ent* q, double dropX, bool readNear);
  /** Bumped off his action's path: the action taken up again from where he is (QbAction::n moves on, a pocket event). */
  void qbRebase(Ent* q);
  /** yd/s a quarterback on his action may make up off its path in a step after a bump (move(); a tackle's commit predicts
   *  him by the same law, Tackle.cpp). */
  static constexpr double kQbTrackMax = 3.0;
  /** Feet under him for a read throw: set, resetting, or past the plant of the move he is in. */
  bool qbFeetReady() const;
  /** The quarterback's path is the action's (move() holds him to it): a planned action, his ball, in the pocket. */
  bool qbTracked(const Ent* e) const;
  /** A human quarterback's own stick in the pocket, labelled with the vocabulary (continuous: QbAction::cont). */
  void labelUserPocket(Ent* q, const V2& stick);
  /** The commit: the wind-up starts (kind, its time, the step), the event. */
  void commitThrow(Ent* q, Ent* tgt, bool lob, int style, bool shov, bool away, bool human);
  /** In the CPU's wind-up: a target gone (down, or a defender now sitting on him) is switched for an open man near the
   *  same line while the window is open. */
  void lateSwitch(Ent* q);
  /** The scramble starts (Tuck from a set pocket, EscapeRun out of a broken one): he is the carrier, running dir. */
  void startScramble(Ent* q, QbAct k, const V2& dir);
  V2 escWant_{0, 0};          // the scramble's start: the way he runs until qbAct ends
  bool hitThrow_ = false;     // (throwBall: the pass leaving as he is hit, the arm already coming through)
  int hitchN_ = 0;            // hitches this play
  double setSince_ = 0;       // when he last came to a set
  QbAct userCand_ = QbAct::None;  // a human's stick label waiting out its hysteresis
  double userCandT_ = 0;
  double pressureOn(const Ent* qbEnt) const;
  /** A way out of the pocket (dir: the clear lane nearest straight upfield). */
  bool scrambleLane(const Ent* qbEnt, V2* dir = nullptr) const;
  double rushETA(const Ent* qbEnt) const;
  double laneBlock(const V2& a, const V2& b, const V2& d) const;
  double solveT(double D, double v0, double touch) const;
  /** z0 / fwd: the release's height and how far in front of him (an overhand ball leaves at 6'2" over his feet; a
   *  shovel at the waist, out in front - from up there it jumped from the clip's hand to his helmet) */
  /** (side: yd to the thrower's right of his line to the aim, where his hand is; round 3's release point) */
  void launch(Ent* qbEnt, const V2& aim, double T, double zTarget, double z0 = 2.05, double fwd = 0.0, double side = 0.0);
  double dragK() const;
  V3 simulateFlight(const V3& p0, const V3& v0, double T) const;
  void integrate(V3& p, V3& v, double k, double h) const;
  void thinkRoute(Ent* e);
  void thinkPassBlock(Ent* e);
  void thinkRunBlock(Ent* e);
  void thinkRush(Ent* e);
  double fakeBite(const Ent* d) const;  // play action: how much a front man is still playing the run fake (0..1)
  /** Read keys (Tune::readKeys): this tick's keys (the line and the backfield, each -1 pass .. +1 run) and
   *  every reader's read of them; whether e reads them on this play (a CPU linebacker or box safety); whether he is still
   *  in his read step; how much his run read pulls him up off a pass (0..1). */
  void updateReads(double dt);
  bool keyReader(const Ent* e) const;
  bool keyStep(const Ent* e) const;
  double keyBite(const Ent* e) const;
  double olKey_ = 0, backKey_ = 0;
  double lbDepth_[3] = {0, 0, 0};
  int lbDepthN_[3] = {0, 0, 0};
  /** The back on a play-action fake: to the mesh and through it toward the line, then his job. */
  bool thinkPaBack(Ent* e);
  V2 delayedVel(const Ent* e, double lag) const;
  /** Man coverage by the body (Tune::manCue): s the man defender d takes to answer receiver r's cut toward `cut`. */
  double manCutTime(const Ent* d, const Ent* r, const V2& cut) const;
  void thinkMan(Ent* e);
  void thinkZone(Ent* e);
  bool reactToBall(Ent* e);
  /** A path direction bent around the nearest body in the way within `look` yd (a pursuer scraping over the trash). */
  V2 steerAround(const Ent* e, const V2& dir, double look, const Ent* ignore) const;
  void thinkPursue(Ent* e);
  void thinkConvoy(Ent* e);
  void thinkCarrier(Ent* e);
  void move(Ent* e, double dt);
  void engage(Ent* blocker, Ent* d);
  /** Where defender d is going, as his blocker has to keep him from it (updateEngagements' goal): the quarterback in a
   *  pass set, the ball carrier, else back past the blocker. */
  V2 blockGoal(const Ent* blocker, const Ent* d) const;
  int engN_ = 0, engPastHip_ = 0, engRefused_ = 0;
  double engLatSum_ = 0, engGeoSum_ = 0;
  /** Combo blocks (Tune::comboBlock): the two blockers, their down lineman, the second-level man one of them climbs to
   *  (nullptr: whoever matters when he goes), the uncovered one, when the double formed (-1 not yet) and whether it is
   *  over (a climb, or the down lineman off it). Set by assignBlocks, played by thinkCombo. */
  struct Combo {
    Ent* a = nullptr;
    Ent* b = nullptr;
    Ent* dl = nullptr;
    Ent* lb = nullptr;
    Ent* uncovered = nullptr;
    double formT = -1;
    V2 dlAt{0, 0};  // (where the down lineman was when the double formed)
    bool done = false;
  };
  std::vector<Combo> combos_;
  void setupCombos();
  bool thinkCombo(Ent* e);
  int comboDbl_ = 0, comboClimb_ = 0, comboHit_ = 0;
  double comboHitT_ = 0, runDblT_ = 0, comboHoldT_ = 0;
  std::vector<const Ent*> lbBlocked_;
  // a designed run's path (PlayResult::runCrossDy ..): tracked in step()
  double runCrossDy_ = 0, runCrossT_ = -1, runHandT_ = -1, runContactX_ = -99, runDist_ = 0, runDist0_ = 0;
  bool runCrossed_ = false;
  V2 runLastPos_{0, 0}, runLast0_{0, 0};
  /** Gap integrity (Tune::gapFit): each front man's gap and the edge men, at the snap. */
  void setupFits();
  /** A free defender's fit on a run before the ball crosses the line: true with e->want set, false to pursue as before. */
  bool fitRun(Ent* e, const Ent* c);
  /** Sim/TrenchAndZone.cpp. Tune::gapRelease: the back c has picked his gap, and e's fit lets him go (false with it off). */
  bool backCommitted(const Ent* e, const Ent* c) const;
  /** Tune::downBlock: the shift (yd across, offense frame) of lineman b's pairing on a gap run blocked down; whether the
   *  play has a man to kick out (or trap) the end man at the point of attack. */
  bool downKick() const;
  /** Tune::downEdge: the angle edge of lineman b's down block on d (0: not one). */
  double downAngle(const Ent* b, const Ent* d) const;
  double downShift(const Ent* b, double playDir) const;
  /** Tune::zoneWork: an underneath zone man with nobody in his area (spot, radius) finds work - tgt set, true - or
   *  leaves tgt as it is (false). */
  bool lookForWork(const Ent* e, const V2& spot, double radius, V2& tgt) const;
  /** Tune::blockFat: the skill points a rep's fatigue takes off the defender's side (+) or the blockers' (-); 0 off. */
  double blockFatEdge(const Ent* d, const std::vector<Ent*>& blockers, double dSkill, double avgB) const;
  /** s after the throw a defender breaks on the ball: a man defender's reactT + 0.12, a zone defender's reactT x zoneReactK -
   *  and with Tune::zoneSight on, eyesTurnT more while his body is turned away from the ball (he cannot see it yet). */
  double breakT(const Ent* e) const;
  /** Match coverage (Tune::matchCov): the receivers' numbers at the snap; the receiver numbered n on side s still on his
   *  route (nullptr: none); a zone man's match rule this tick (true with e->want set, false to play the zone as before). */
  void numberReceivers();
  Ent* recNo(int side, int n) const;
  bool matchZone(Ent* e, const V2& spot);
  int matchCarries_ = 0;
  /** Stunts (Tune::stunts): rolled at the snap; the twist's kind; a stunt man's rush (true with e->want set). */
  void setupStunt();
  bool thinkStunt(Ent* e);
  int stunt_ = 0;
  int passOffs_ = 0;
  void disengage(Ent* b);
  void setupReturn();
  // a place kick (Sim/PlaceKick.cpp)
  std::unordered_map<const Ent*, PlaceMan> placeMen_;
  double pkX_ = 0, pkZ_ = 0, pkUx_ = 0, pkUz_ = 0, pkLat_ = 0, pkY0_ = 0;  // the strike's flight: along / up from the spot
  bool pkFly_ = false;
  double pkDoneT_ = -1;  // the play ends then (the ball in the net or on the turf)
  PlaceMan* pm(const Ent* e);
  void setupPlace();
  void placeUser();
  /** The kick's men before a block (the operation, the protection, the rush, after the kick); false = normal AI. */
  bool thinkPlace(Ent* e);
  /** The place kick's clock: the snap, the hold, the strike and its flight, the block check; before think(). */
  void updatePlace(double dt);
  void placeAfterMove();
  /** A hand in the ball's path this step: the block (or the tip). */
  bool placeBlockCheck();
  void placeTouch(Ent* d, bool tip);
  /** Kick return AI before the return starts (approach, flight, coverage lanes, the wall); false = normal AI. */
  bool thinkReturn(Ent* e);
  /** The returner with the ball in his own end zone: downs it (a knee, the touchback) when that is the call. */
  bool thinkDownIt(Ent* e);
  /** The front spaced out: no two men on the line of scrimmage closer than a body and an arm (yards between centres). */
  void spaceFront(bool targets);
  void updateKickBall(double dt);
  /** The pass rush / block shedding move that beat this blocker (presentation: "swim", "rip", "club", "spin",
   *  "bull", "longarm", "diprip"). Deterministic: does not draw from the rng. */
  const char* shedMove(const Ent* d, const Ent* b, bool passPro, double push) const;
  /** (Tune::cpuMoves) a CPU pass rusher's rep this tick: the hazard gathered, a move tried when one is due and the
   *  contest rolled - won, off his block (a scene, as ever); stoned, shown (Sim/Trenches.cpp). cpuMovePick: the move. */
  void cpuRush(Ent* d, const std::vector<Ent*>& blockers, double lambda, const V2& toGoal, bool holderNear, bool scene, double push, double dt);
  const char* cpuMovePick(const Ent* d, const std::vector<Ent*>& blockers, double push) const;
  double pancakeRoll(const Ent* d) const;
  /** Win rates (telemetry): the window they are counted in (the first 2.5 s of a dropback that is not a screen, the ball
   *  still in the quarterback's hands), each tick's note of who is rushing, blocking and free, and a pass rusher off his
   *  block (d beat `blockers`). None of it changes the play. */
  bool winWindow() const;
  void noteWinReps();
  void noteBeat(Ent* d, const std::vector<Ent*>& blockers);
  bool winPlay_ = false;
  void updateEngagements(double dt);
  void collide();
  void updateBall(double dt);
  void intercept(Ent* e);
  bool clearPath(const Ent* d, const Ent* c) const;
  // ---- tackles committed at reach time (Sim/Tackle.cpp; PlaySim::tks)
  /** Each step after the men have moved: the whistle of a tackle whose ball has touched down, the contacts due, a
   *  re-commit of the open meeting (a human's man before the freeze; a man off his committed line), a new meeting. */
  void tackleStep();
  /** Commit (or re-commit, k.key set) the meeting of tackler d and carrier c: the contact about n0 steps ahead (arm / now:
   *  the next step, where they are), the roll, the capture. False: no contact his legs can make inside the window. */
  bool tkMeet(TackleCommit& k, Ent* d, Ent* c, int n0, bool arm, bool dive, bool now);
  void tkContact(TackleCommit& k);
  void tkCancel(TackleCommit& k, const char* why);
  /** The open meeting e is in (not yet at its contact), or nullptr. */
  TackleCommit* tkOpen(const Ent* e);
  const TackleCommit* tkOpen(const Ent* e) const;
  /** Put e in capture ci as role (0 carrier 1 tackler 2 assist) from contact time T0 in the frame (O, H). */
  void startCapture(Ent* e, int ci, int role, double T0, const V2& O, double H);
  /** move()'s part for a man in a capture or down: true when it moved him (nothing else may). */
  bool stepCapture(Ent* e, double dt);
  std::vector<PlanMan> tkPlans_;      // the committed tacklers' and assists' runs to their places
  const PlanMan* tkPlanOf(const Ent* e) const;
  /** A committed tackler (or second man) inside kLateBlock s of his contact: no blocker picks him up now. */
  bool tkLateLock(const Ent* e) const;
  double tkSpotDue_ = -1;             // a tackle's whistle: when the ball touches down, and where
  V2 tkSpotAt_{0, 0};
  bool tkSpotSack_ = false, tkSpotOn_ = false;
  double tkLastUserT_ = -9;
  uint64_t tkPlayKey_ = 0;            // (the play's tackle key: one draw from its stream, at its first meeting)
  // a player's press in the hit (Sim/ContactInput.inl): graded at the roll (the logit it shifts the odds by), a press
  // inside a committed tackle's freeze (shifted or refused, think()), the play's reason for its tackles (the result)
  double tkGradeRoll(TackleCommit& k, const Ent* d, const Ent* c, const V2& Pc, double facing, double T0, bool arm, bool dive, bool isSack);
  void tkLateInput(Ent* e);
  void tkCarryLate(const TackleCommit& was, TackleCommit& now) const;
  void tkGradeEvents(const TackleCommit& k);
  void contactResult(PlayResult& r) const;
  void fumble(Ent* c, Ent* by, const char* how = "hit");
  void checkBounds();
  // ---- block scenes (Sim/Block.cpp; PlaySim::bks)
  /** Scenes on: a scrimmage play with Tune::blockScenes (kicks and place kicks keep the old, at-once outcomes). */
  bool bkOn() const;
  /** Commit scene `scene` of defender d and blocker b (toGoal: d's way to his goal) with the named move; the stun draws
   *  for `blockers` are made here. False: no capture (the old outcome then happens at once). */
  bool bkCommit(Ent* d, Ent* b, int scene, const std::string& move, bool user, const V2& toGoal, const std::vector<Ent*>& blockers);
  /** Each step before the piles move: every running scene's men on their paths, the moments due. */
  void bkStep(double dt);
  void bkRelease(BlockScene& s);
  void bkCancel(BlockScene& s, const char* why);
  /** The running (not yet at its moment) scene d is the defender of, or nullptr. */
  BlockScene* bkRunning(const Ent* d);
  /** A man the scene's capture moves now (its pair before the moment; a pancaked man on his path). */
  bool bkDriven(const Ent* e) const;
  /** The shed (the old code's, at its moment): the blockers off him, beaten and reeling; him off with the speed vOff. */
  void doShed(Ent* d, const std::vector<Ent*>& blockers, bool passPro, const char* m, const V2& vOff, const std::vector<double>* stunDraw);
  void doPancake(Ent* d, const std::vector<Ent*>& blockers, const V2& toGoal);
  /** (Tune::runDrive) a run rep this tick, before its outcome: a held one committed to a drive or a seal (scene 6). */
  void bkRunRep(Ent* d, const std::vector<Ent*>& blockers, double push, const V2& toGoal, const BlockScene* sc, double dt);
  /** A drive's pick (scene 6): among the table's run drives (blockerWins) or seals, laid on the pair as a scene is (the
   *  capture's blocker where the sim's is from the defender: simRel), the one whose defender's travel over its window (cs0
   *  to cs0 + its length; the window out) is nearest the sim's pile's (wantV yd/s), and near enough; by key among equals.
   *  -1: none fits (the rep stays the sim's pile). */
  static int bkDrivePick(const bkcap::Cap* caps, int n, bool blockerWins, const V2& simRel, const V2& wantV, uint64_t key, const std::vector<uint8_t>* mask,
                         double& cs0, double& dur);
  uint64_t bkPlayKey_ = 0;
};

}  // namespace tag
