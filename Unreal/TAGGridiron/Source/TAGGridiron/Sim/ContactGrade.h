// A player's press in the hit, graded (2026-12-10; Research/EAGameplay/02 Adopt 1-3, 05 items 3-4, 08 D1-D2).
//
// The hit stick, the tackle stick's lunge and wrap, the truck and the stiff arm were yes / no windows: a press inside the
// move's window (moveWindow) gave the tackle roll the move's whole worth, wherever in it the press fell. Here a player's
// press is judged as Madden 25-27 judge theirs - by its time against the contact the sim has committed (the lead: press
// to contact, each move with its ideal) and by its angle (his run at the man as he pressed) - and the grade scales what
// the move gives the roll, within bounds: a poor hit stick costs a little (more whiffs), a perfect one is worth a little
// more than the old window and jars the ball loose more often. The ratings that fit the move widen its perfect window
// (EA: Tackle / Hit Power). Players' presses only: a CPU man never has one graded, so a CPU game is unchanged.
//
// The numbers are design choices, not measurements: EA has never published its windows (02, "Could not verify").
#pragma once

#include <algorithm>
#include <cmath>

#include "PlaySim.h"

namespace tag {
namespace grade {

enum Band { None = 0, Early = 1, Late = 2, Good = 3, Perfect = 4 };
using Press = PlaySim::TackleCommit::PressGrade;

constexpr double kGoodPast = 0.10;  // s past the perfect half-window a press is still GOOD
constexpr double kZeroPast = 0.30;  // ... and past that, the timing is worth nothing this much further on
constexpr double kSpan = 1.0;       // s: a press longer than this before the contact is no press at it
constexpr double kSquareAt = 0.75;  // squareness under this: GLANCING (and never PERFECT)
constexpr double kBigQ = 0.45;      // a hit stick under this quality is no big hit
constexpr double kLungeReach = 0.8; // yd the lunge reaches past a tackle's (the dive's is 1.0)
constexpr double kWrapReach = -0.1; // ... and the wrap's (a short, sure tackle)
constexpr double kWrapBreakK = 0.4; // x a wrapped carrier's chance to tear out of it
constexpr double kOffQ = 0.6;       // the lunge's and wrap's quality with the grade off (Tune::contactGrade 0)

inline bool graded(Move m) { return m == Move::Hit || m == Move::Lunge || m == Move::Wrap || m == Move::Truck || m == Move::StiffArm; }
inline bool tackleMove(Move m) { return m == Move::Hit || m == Move::Cut || m == Move::Lunge || m == Move::Wrap; }

/** The lead (s from the press to the contact) a move wants: the hit stick's lunge is a burst 0.25 s long at where the man
 *  will be 0.25 s on (PlaySim::startMove), so a press about that far out lands it on him; the truck's gather and the
 *  wrap are shorter, the lunge's reach longer. */
inline double idealLead(Move m) {
  switch (m) {
    case Move::Hit: return 0.30;
    case Move::Lunge: return 0.35;
    case Move::Wrap: return 0.25;
    case Move::Truck: return 0.25;
    case Move::StiffArm: return 0.30;
    default: return 0.30;
  }
}
/** The perfect half-window (s) for a man rated r in the move's ratings (70 an average one): 0.03 to 0.085. */
inline double perfectHalf(double r) { return (std::min)(0.085, (std::max)(0.03, 0.05 + (r - 70) * 0.0012)); }

/** His rating for the move's window: the hit's power, the tackling of a lunge or a wrap, the runner's power. */
inline double moveRating(Move m, const Ratings& r) {
  switch (m) {
    case Move::Hit: return r.tackling * 0.5 + r.strength * 0.5;
    case Move::Truck: return r.breakTackle * 0.5 + r.strength * 0.5;
    case Move::StiffArm: return r.strength * 0.6 + r.breakTackle * 0.4;
    default: return r.tackling;
  }
}

/** The grade of a press `lead` s before the contact, `square` 0..1 his run at the man (1: straight at him). */
inline Press grade(Move m, double lead, double square, double rating) {
  Press g;
  g.move = static_cast<int>(m);
  g.lead = lead;
  g.square = (std::min)(1.0, (std::max)(0.0, square));
  const double err = lead - idealLead(m), a = std::fabs(err), pw = perfectHalf(rating), gw = pw + kGoodPast;
  g.timing = a <= pw ? 1.0 : a <= gw ? 1.0 - 0.4 * (a - pw) / (gw - pw) : (std::max)(0.0, 0.6 * (1.0 - (a - gw) / kZeroPast));
  g.q = g.timing * (0.4 + 0.6 * g.square);
  g.band = g.timing >= 1.0 && g.square >= kSquareAt ? Perfect : g.timing >= 0.6 ? Good : err < 0 ? Late : Early;
  return g;
}

/** His run at the man as he pressed: 1 within about 25 deg of straight at him, 0 past about 70. */
inline double squareOf(double cosAng) { return (std::min)(1.0, (std::max)(0.0, (cosAng - 0.3) / 0.6)); }

// ---- what the grade does to the roll (bounded: from a little worse than no press to a little better than the old window)
/** x the hit stick's bonus: -0.3 (a missed lunge) to 1.2 (the old window gave all presses 1; a square, well-timed one,
 *  q 0.87, keeps that). */
inline double hitK(double q) { return -0.3 + 1.5 * q; }
/** x the truck's and the stiff arm's worth: 0.25 to 1.2. */
inline double carrierK(double q) { return 0.25 + 0.95 * q; }
/** The lunge's and the wrap's logit on the tackle (a long reach misses more; a wrap is sure). */
inline double lungeAdj(double q) { return -0.6 + 0.5 * q; }
inline double wrapAdj(double q) { return 0.25 + 0.35 * q; }
/** x the fumble's odds from the tackler's press (the old window's hit stick: 2.4; a perfect one 3.0). */
inline double fumbleK(const Press& g) {
  switch (static_cast<Move>(g.move)) {
    case Move::Hit: return 1.0 + 1.4 * g.q + (g.band == Perfect ? 0.6 : 0.0);
    case Move::Lunge: return 0.9;
    case Move::Wrap: return 0.5;
    default: return 1.0;
  }
}
/** A missed tackle's share that is never touched (a whiff, not a broken tackle): 0.4 as ever, more for a poor hit stick
 *  or a lunge, less for a wrap. */
inline double whiffShare(const Press& g) {
  switch (static_cast<Move>(g.move)) {
    case Move::Hit: return 0.4 + 0.35 * (1.0 - (std::max)(0.0, g.q));
    case Move::Lunge: return 0.7;
    case Move::Wrap: return 0.15;
    default: return 0.4;
  }
}
/** yd added to the pile's drive (a lunge's arm at full stretch, a wrap that rides him down: no fall stopped). */
inline double driveAdd(const Press& g) {
  return g.move == static_cast<int>(Move::Lunge) ? 0.4 : g.move == static_cast<int>(Move::Wrap) ? 0.3 : 0.0;
}
/** x his speed through a stiff arm (PlaySim::startMove: 0.93): a player's arm at the man (+1) is a shove that sheds more
 *  and costs speed, away from him (-1) a throw-by that keeps it and sheds less; 0 the sim's own. */
inline double stiffKeep(int pick) { return pick > 0 ? 0.86 : pick < 0 ? 0.97 : 0.93; }
inline double stiffShed(int pick) { return pick > 0 ? 1.15 : pick < 0 ? 0.6 : 1.0; }

inline const char* bandName(int b) {
  static const char* n[] = {"", "EARLY", "LATE", "GOOD", "PERFECT"};
  return b >= 0 && b <= 4 ? n[b] : "";
}

}  // namespace grade
}  // namespace tag
