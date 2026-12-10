// Situational football: the CPU's clock decisions at the ends of the halves (Game.h, "the clock decisions"). The endgame
// suite (Tools/SimTestsEndgame.h) holds the states each rule is for. Tune::clockSmart 0 gives the rules as they were.
#include "Game.h"

#include <algorithm>
#include <cmath>

namespace tag {

bool Game::warningAhead() const { return (q == 2 || q == 4) && !twoMin[q] && clock > 120; }

bool Game::cpuSpikeNow() const {
  // (hurry-up, the clock running, no timeouts: stop it with the ball spiked - with time for a snap after it, on a down
  // that leaves one)
  return tempo() == Tempo::Hurry && clockRunning && timeouts[poss] == 0 && clock < 30 && clock > 4 && down < 3;
}

bool Game::cpuKickNow() const {
  if (phase != GamePhase::Scrimmage || down >= 4 || !(q == 2 || q >= 4)) return false;
  const double fgDist = 100 - ballOn + 17;
  if (fgDist > 56) return false;
  const int m = margin();
  if (tune().clockSmart <= 0) return clock <= 6 && m >= -3;
  // a field goal that does not change the result is no reason to kick on an earlier down (behind by more than 3 late);
  // at the end of the first half any points count (it kicked only within 3, so down 10 ran a play off at 0:04)
  if (q >= 4 && m < -3) return false;
  if (clock <= 6) return true;
  // no timeouts and the clock stopped: a play that ends in bounds runs the half out, so the kick comes now (0:12 on 3rd
  // down from the 20 ran a pass, and a catch in bounds would have ended it); with a timeout left a play still fits
  return !clockRunning && timeouts[poss] == 0 && clock <= 15;
}

}  // namespace tag
