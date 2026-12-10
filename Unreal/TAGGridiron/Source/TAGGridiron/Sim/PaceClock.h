// The clock between the plays of a human game: accelerated clock and chew clock (P8, flow between plays).
//
// A human game runs the play clock in real seconds from the whistle (Game/MatchDirector.cpp, bRealClock), so a quick
// play-caller snaps with ~30 on the play clock and the game clock has run only those few real seconds: too many plays
// a game. Accelerated clock is EA's fix: once the call is made, the play clock (and a running game clock with it) runs
// down to a floor over the walk-up. Pure arithmetic, no engine and no RNG: the director calls it, SimTests checks it.
#pragma once

#include <algorithm>

namespace tag {

/** The settings (Settings > Gameplay > Accelerated clock): 0 = off, else the play clock it runs down to. */
constexpr int kAccelFloors[] = {0, 25, 20, 15, 10};
/** The default floor: the one whose plays per game come out nearest the NFL's for a quick caller (SimTests "pace:":
 *  a human snapping 10 s after the whistle, 15:00 quarters, has 65.8 plays a team at 10, 74.5 at 15, 123 with it off;
 *  NFL 62.5, the CPU sim 62.8). EA's own range is 10-25. */
constexpr int kAccelDefault = 10;
/** Out of bounds outside the late-half windows: the clock waited for the spot (Game::preSnap takes 8 s off its runoff). */
constexpr double kOobSpotSecs = 8.0;
/** Chew clock: the snap at this much play clock (the CPU offense's own forced snap, TickPresnap, is at 1.5). */
constexpr double kChewSnapAt = 1.5;

struct AccelClockIn {
  int floor = 0;               // the play clock the call runs it down to (0: off)
  double playClock = 40;       // the play clock now
  double playClockStart = 40;  // 40 from the whistle, 25 after an administrative stop
  double shownClock = 900;     // the game clock as shown now (what is left in the period)
  double gameRunSince = 0;     // game seconds already off since the whistle
  int q = 1;
  bool twoMinGiven = false;  // this half's two-minute warning already given
  bool clockLive = false;    // the game clock runs between these plays
  bool oobRestart = false;   // the last play went out of bounds where the clock starts again on the spot
  bool tempo = false;        // hurry-up, no-huddle, spike or chew clock: the offense keeps its own time
  bool scrimmage = true;     // a down (not a kick, not a try)
};

struct AccelClockOut {
  double playOff = 0;  // seconds more off the play clock
  double gameOff = 0;  // seconds more off the game clock (never more than playOff)
  const char* why = "";
};

/** What the accelerated clock takes off now, as the call is made (and what is left of it at the snap). */
inline AccelClockOut accelClock(const AccelClockIn& in) {
  AccelClockOut o;
  if (in.floor <= 0) return o.why = "off", o;
  if (!in.scrimmage) return o.why = "not a down", o;
  if (in.tempo) return o.why = "tempo", o;
  if (!in.clockLive) return o.why = "clock stopped", o;
  // the last two minutes of a half (and of overtime) are the offense's own: no compression
  const bool late = in.q == 2 || in.q >= 4;
  if (late && (in.twoMinGiven || in.shownClock <= 120)) return o.why = "two-minute", o;
  o.playOff = (std::max)(0.0, in.playClock - in.floor);
  if (o.playOff <= 0) return o.why = "already under", o;
  // the game clock runs with the play clock from the whistle (less the spot after a ball out of bounds)
  const double target = in.playClockStart - in.floor - (in.oobRestart ? kOobSpotSecs : 0.0);
  o.gameOff = (std::max)(0.0, (std::min)(o.playOff, target - in.gameRunSince));
  // never through 2:00 before the warning (the play that reaches it brings it), never under 0:01
  if (in.q == 2 || in.q == 4) o.gameOff = (std::min)(o.gameOff, (std::max)(0.0, in.shownClock - 121.0));
  o.gameOff = (std::min)(o.gameOff, (std::max)(0.0, in.shownClock - 1.0));
  o.why = "on";
  return o;
}

/** Chew clock: the snap waits until the play clock is down to its last safe second (true: snap now). */
inline bool chewClockSnap(double playClock) { return playClock <= kChewSnapAt; }

}  // namespace tag
