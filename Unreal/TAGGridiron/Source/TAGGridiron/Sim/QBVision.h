// The quarterback's eyes (Tune::qbVision): where he is looking, and what it costs to throw where he is not.
//
// Every quarterback in play (a human's always, the CPU's when the knob says so) has a gaze - a direction from where he
// stands, offense frame - and a cone of vision about it. The cone's half-angle comes from his reading of the field
// (awareness and decision together), narrows under pressure, when he is hit and when he is moving, and widens with a
// clean pocket. Its edge is soft: the cost of a throw falls off smoothly with the angle off the gaze (fall: 0 inside
// the core, rising to 1 a few half-angles out), never a cliff. A throw to a man off the eyes costs the head's turn to him
// (time added to the wind-up) and placement (x the error); the best readers have a real no-look throw at less of both.
// The defence reads the eyes: a zone defender facing the quarterback leans toward where they were his own reaction ago
// (an underneath man to the receiver looked at, a deep safety toward where the gaze crosses his depth), the more the
// longer the quarterback has held them there, by his play recognition. A man defender plays his man. The gaze moves on
// its own along the read (the CPU's progression, or for a human in Assisted the play's reads on his rating's clock),
// is a human's own in Manual (the right stick; a receiver's button with the look modifier snaps it to him), and turns at
// a head's rate. Off (qbVision 0, a CPU quarterback with 1, a human's setting Off) nothing here touches the play: the
// hooks return what the play had before, and no draw is made from the play's rng either way.
// Units: angles in radians in the state (degrees where named so), yd, s.
#pragma once

#include <deque>
#include <string>

namespace tag {

class Ent;
struct Tune;

/** The eyes of the play's quarterback (PlaySim::qbEyes). Written by PlaySim::updateVision each step; the renderer and the
 *  cone read it. */
struct QbVision {
  int userMode = 1;          // a human quarterback's setting: 0 Off, 1 Assisted, 2 Manual (the game sets it)
  bool on = false;           // in play this step (the ball in his hands on a pass, before the throw)
  bool started = false;      // (the first step it was on: the gaze set, not turned to)
  double gaze = 0;           // where he looks (rad, offense frame, from where he stands; 0 straight downfield)
  double want = 0;           // where his eyes are going
  double halfDeg = 0;        // the cone's half-angle now (deg; eased toward its target)
  double turnDeg = 0;        // his head's turn rate (deg/s)
  double cleanT = 0;         // s of a clean pocket (nobody near him)
  const Ent* lookEnt = nullptr;  // the receiver nearest the gaze inside the cone (nullptr: none)
  double dwell = 0;          // s the gaze has stayed within a few degrees of dwellAt (a stare: the defence reads it)
  double dwellAt = 0;
  // a human's own look: Manual's angle, or a receiver it is held on (lock); Assisted gives the eyes back holdS after
  double manual = 0;
  const Ent* lock = nullptr;
  double overrideT = -9;
  // the play's reads on the human's clock (Assisted)
  size_t readIdx = 0;
  double readT = 0;
  // the throw's cost, fixed at the wind-up's start (commitThrow): the falloff where his eyes were, the turn added (s)
  bool throwSet = false;
  double throwFall = 0, throwTurn = 0, throwOffDeg = 0, throwAcc = 1;
  // the defence's read: one sample a step, newest last (a few seconds kept)
  struct Sample {
    double t = 0, gaze = 0, dwell = 0;
    const Ent* look = nullptr;
  };
  std::deque<Sample> hist;
  /** The sample `lag` s ago (nullptr: none that old yet). */
  const Sample* at(double now, double lag) const;
};

namespace vis {
/** The soft edge: 0 within core x the half-angle of the gaze, 1 from (core + soft) x it, smooth and non-decreasing between. */
double fall(double offDeg, double halfDeg, double core, double soft);
/** His reading of the field (awareness and decision, 0..99). */
inline double readRating(double awareness, double decision) { return 0.5 * (awareness + decision); }
/** The cone's half-angle (deg) for reading rating A: pressure 0..1, moving 0..1 (of his top speed), hit (stunned or hit as
 *  he throws), clean 0..1 (how long the pocket has been clean). */
double halfDeg(const Tune& tn, double A, double pressure, double moving, bool hit, double clean);
/** The share of a throw's cost off the eyes a reader of rating A is spared (the no-look throw; 0 for most). */
double noLook(const Tune& tn, double A);
/** His head's turn rate (deg/s). */
double turnDeg(const Tune& tn, double A);
/** A throw offDeg off the gaze: x the placement error, and the head's turn added to the wind-up (s). */
double accMul(const Tune& tn, double fall, double noLook);
double turnTime(const Tune& tn, double offDeg, double fall, double turnDegS, double noLook);
/** Signed difference a - b of two angles (rad), in (-pi, pi]. */
double angDiff(double a, double b);
/** How much a defender of play recognition pr reads the eyes (0.2..1). */
double readK(double pr);
}  // namespace vis

}  // namespace tag
