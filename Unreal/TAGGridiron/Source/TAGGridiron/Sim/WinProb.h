// Win probability in TAG's own sim, and the CPU's fourth-down and two-point calls made from it.
//
//  - The model's inputs are measured from the sim itself, headless, by Tools/WinProbGen.cpp, and kept as generated data
//    (WinProbData.inl): how drives end from each start (by tempo), how late drives end with the clock short (by start,
//    seconds left, timeouts), how often a play on 4th down makes it (by distance and field zone), where a punt leaves the
//    other team, kickoff starts, extra-point and two-point rates.
//  - From them a table of the offense's chance of winning, from 1st & 10, by score margin, game seconds left, field
//    position and both teams' timeouts (the last five minutes) is solved backward in time once, on first use (no RNG,
//    no wall clock: the same numbers every run). Down and distance come in through the 4th-down conversion rates.
//  - A call: go / field goal / punt by the higher win probability, the go needing to beat the best kick by the league's
//    caution (Tune::wpGoMargin, fitted to the NFL's 1.4 attempts a team-game) plus a coach's own offset (Tune::wpCoachK x
//    his profile's attitude; 0 by default: there is no per-coach go-rate data on disk to fit it to). The caution shrinks
//    where the kick leaves the game nearly decided either way.
//  - Simplifications: the half time break and its kickoff are not in the table (a drive just goes on), every timeout is
//    3 / 3 until the last five minutes, a touchdown is followed by the better of the kick and the try for two.
#pragma once

#include <string>

namespace tag {

class Game;
enum class FourthDownCall;

/** The measured cells (WinProbGen fills WinProbData.inl in this layout). */
namespace wpgrid {
constexpr int kX = 10;  // drive starts by 10 yd (centres 5, 15, .. 95, the offense's own frame)
constexpr int kTempoN = 3;  // Game::tempo() at the drive's first snap: Normal, Hurry, Milk
constexpr int kDriveCols = 5 + kX;  // n, touchdown, field goal, the defense's touchdown, seconds; then where the other team
                                    // starts after a drive that scored nothing (shares by 10 yd)
constexpr int kLateNeedN = 2;  // late drives, the offense behind: 0 = by 2 (a field goal wins it), 1 = by 4 (it takes a touchdown)
constexpr int kLateToN = 2;    // its timeouts: 0, 3
constexpr int kLateTN = 8;
constexpr double kLateT[kLateTN] = {20, 40, 60, 90, 120, 180, 240, 300};  // seconds left (4th quarter)
constexpr int kLateXN = 5;
constexpr double kLateX[kLateXN] = {15, 30, 45, 60, 75};
constexpr int kLateCols = 6;  // n, touchdown, field goal, seconds, timeouts used, where the other team starts after a failed one
constexpr int kConvZoneN = 4;  // 4th-down plays from the 30, the 55, the 75, and goal to go
constexpr double kConvZoneX[3] = {30, 55, 75};
constexpr int kConvGoN = 11;
constexpr double kConvGo[kConvGoN] = {1, 2, 3, 4, 5, 6, 7, 8, 10, 13, 18};
constexpr int kConvCols = 6;  // n, made it, of them touchdowns, yards past the sticks when made, where it ended when not, seconds
constexpr int kPuntN = 7;
constexpr double kPuntX[kPuntN] = {5, 15, 25, 35, 45, 55, 65};
constexpr int kPuntCols = 3;  // n, where the other team starts, seconds
}  // namespace wpgrid

/** The offense's win probability from 1st & 10 at ballOn (its own frame), margin m (its points less theirs), t game
 *  seconds left in regulation, toOff / toDef timeouts. */
double winProb(int m, double t, double ballOn, int toOff = 3, int toDef = 3);

/** What each 4th-down option is worth to the offense, in win probability. */
struct FourthEval {
  double go = 0, fg = 0, punt = 0;
  double pConv = 0, pMake = 0;  // the chance of making it, of the kick being good
  double fail = 0;              // going for it and not making it
  /** The chance of making it at which going is worth the kick (the break-even), given the kick's worth. */
  double breakEven(double kick) const {
    const double made = pConv > 1e-9 ? (go - (1 - pConv) * fail) / pConv : fail;
    return made - fail > 1e-9 ? (kick - fail) / (made - fail) : 1.0;
  }
  bool fgInRange = false;
};
FourthEval evalFourth(const Game& g);
/** The CPU's call from evalFourth (Tune::wpCall > 0; Game::fourthDownCall). */
FourthDownCall wpFourthDownCall(const Game& g);
/** The CPU's try after a touchdown from the win probability of each (Game::goForTwo). */
bool wpGoForTwo(const Game& g);
/** Game seconds left in regulation (overtime: what is left of it). */
double gameSecondsLeft(const Game& g);
/** The model's inputs as text (WinProbGen --show, tests). */
std::string winProbSummary();

}  // namespace tag
