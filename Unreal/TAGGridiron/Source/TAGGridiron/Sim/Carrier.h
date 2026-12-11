// The ball carrier's moves in the hands and the option read (Research/EAGameplay 05 Adopt 1-2, 04 A2; 2026-12-10).
//
// Move chaining: a user's carrier may start his next highlight-stick move after a recovery time that depends on the
// pair (a juke flows into a spin, a spin does not flow into a spin), taken from the move captures' own lengths. The
// CPU's carriers keep the one 0.6 s lockout they were calibrated with (their own moves come no sooner than 0.8 s).
//
// The stutter (Move::Stutter, a user's carrier only - EA's Setup State and precision stutter in one input): he gathers,
// keeping kStutterKeep of his speed over the move's window; each free defender within kSetupNear yd, closing and
// facing him, breaks down - he closes at the carrier's pace for a beat his play recognition sets (PlaySim::stutterGather)
// - and the carrier's next juke or spin inside kSetupWindow s is a bigger one (kSetupCut x its cut, more speed kept).
// It changes no tackle odds of its own. Nothing here runs without a user's press: a CPU game is untouched.
//
// The zone read (Research/EAGameplay 04 A2). A human on the quarterback reads the end himself: a keep press
// (UserInput::optionKeep) in the kKeepWindow s before the read at the mesh pulls it, no press gives it (EA's way since
// 2024). The end (Tune::readEnd 1) no longer flips a coin at the snap: he stays square for his reaction time, then
// squeezes the back or stays for the quarterback on logit kReadBase + kReadThreat x (the back's path at his inside gap - 0.5) -
// kReadLegs x (the quarterback's legs - 0.4) - kReadRec a point of his play recognition over 70 - kReadSpy with a QB spy
// called, against the snap's same draw.
#pragma once

#include "PlaySim.h"

namespace tag {

constexpr double kStutterKeep = 0.8;    // of his speed through the gather
constexpr double kSetupNear = 5.0;      // yd: the men it sets up
constexpr double kSetupFacing = 0.5;    // ... facing him within 60 deg
constexpr double kSetupWindow = 0.5;    // s after the stutter that his next move is a bigger one
constexpr double kSetupCut = 1.3;       // x a juke's / spin's sideways step out of it
constexpr double kSetupJukeKeep = 0.7;  // speed kept through it (0.55 / 0.76 otherwise)
constexpr double kSetupSpinKeep = 0.86;
/** A set-up pursuer's breakdown: kGatherBase s, + kGatherRec a point of play recognition under 99. */
constexpr double kGatherBase = 0.25;
constexpr double kGatherRec = 0.006;

constexpr double kKeepWindow = 0.5;  // s before the read (mesh().T - 0.25) a human's keep press counts
constexpr double kReadBase = -0.85;  // (the league's ends squeeze about half the time, as the coin flip had them)
constexpr double kReadThreat = 2.0;
constexpr double kReadLegs = 1.5;
constexpr double kReadRec = 1.0 / 15;
constexpr double kReadSpy = 1.5;

/** The steering law's agility (and weight) term at speed, yd/s2 over a 50 (PlaySim::steerLaw: braking, the cornering at
 *  speed and the grip ceiling): (agility - 50) x 0.03 with Tune::quickLaw 0, to the bit; on, by position and weight. */
double quickAtSpeed(const Ent* e);
/** The length (s) of the capture the renderer plays for a carrier's move (Tools/Anim/mocap_map.py: A_TAG_Juke_L/R,
 *  Spin_L/R, Truck, StiffArm_L/R, Hurdle), 0 for none. */
double moveClipLen(Move m);
/** Seconds after move `from` started before a user's carrier may start `to` (sameSide: the same way as the first). */
double moveChainT(Move from, Move to, bool sameSide);
/** A user's carrier may start move m (to side) now, by the pair with the move he last made (by 0.6 s after anything else:
 *  a catch, a handoff). */
bool moveChainOk(const Ent* e, Move m, double side);

}  // namespace tag
