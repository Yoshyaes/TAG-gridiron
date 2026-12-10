// Quarterback decision traits (QBTraits.h).
#include "QBTraits.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <string>
#include <utility>
#include <vector>

#include "PlaySim.h"

namespace tag {

namespace {

uint64_t qtMix(uint64_t x) {
  x += 0x9E3779B97F4A7C15ull;
  x = (x ^ (x >> 30)) * 0xBF58476D1CE4E5B9ull;
  x = (x ^ (x >> 27)) * 0x94D049BB133111EBull;
  return x ^ (x >> 31);
}
/** Standard normal k of the man's stream (Box-Muller on two keyed uniforms). */
double qtZ(uint64_t key, int k) {
  auto u = [&](int j) { return (static_cast<double>(qtMix(key ^ (static_cast<uint64_t>(j + 1) * 0xD1B54A32D192ED03ull)) >> 11) + 0.5) / 9007199254740992.0; };
  const double u1 = u(2 * k), u2 = u(2 * k + 1);
  return std::sqrt(-2 * std::log(u1)) * std::cos(2 * kPi * u2);
}
/** A multiplier with mean 1: lognormal, log-sd s. */
double qtMul(double s, double z) { return std::exp(s * z - s * s / 2); }

// the ASSUMED spreads (QBTraits.h): log-sd of each multiplier, sd of each offset, and each trait's loading on the two
// shared factors (gunslinger g, patience p); the rest of its variance is its own
constexpr double kQtReadSd = 0.12, kQtHoldSd = 0.3, kQtAggrSd = 0.14, kQtDeepSd = 0.5, kQtCheckSd = 0.35, kQtScrSd = 0.45, kQtWaitSd = 0.35, kQtAwaySd = 0.4, kQtForceSd = 0.45;

}  // namespace

QBTraits qbTraitsDrawn(const Player& pl) {
  QBTraits t;
  if (pl.pos != Pos::QB) return t;
  // (not his id: ids count up across every league the process creates, and a game must draw the same in each)
  uint64_t key = qtMix((static_cast<uint64_t>(pl.number) << 32) ^ (static_cast<uint64_t>(pl.age) << 16) ^ static_cast<uint64_t>(pl.heightIn * 4 + pl.weightLb * 64) ^ 0x51ull);
  for (const std::string* s : {&pl.first, &pl.last})
    for (char c : *s) key = qtMix(key ^ static_cast<unsigned char>(c));
  const double g = qtZ(key, 0), p = qtZ(key, 1);
  auto own = [&](int k, double load) { return std::sqrt((std::max)(0.0, 1 - load * load)) * qtZ(key, k); };
  t.read = qtMul(kQtReadSd, qtZ(key, 2));
  t.hold = 1 / qtMul(kQtHoldSd, -(0.7 * p + own(3, 0.7)));  // (thinkQB divides by it: 1 / hold has the mean of 1)
  t.aggr = kQtAggrSd * (0.7 * g + own(4, 0.7));
  t.deep = kQtDeepSd * (0.6 * g + own(5, 0.6));
  t.check = kQtCheckSd * (-0.6 * g + own(6, 0.6));
  // (x0.9: with the spread the league scrambled a tenth more - the coverage scramble's hazard rises faster than it
  // falls either side of the centre; 3 seeds x 200 games, 5.48 -> 6.03 % of dropbacks)
  t.scramble = 0.9 * qtMul(kQtScrSd, 0.4 * p + own(7, 0.4));
  t.scrWait = kQtWaitSd * own(8, 0);
  t.away = qtMul(kQtAwaySd, -0.5 * g + own(9, 0.5));
  const double zf = 0.6 * g + own(10, 0.6);
  t.force = qtMul(kQtForceSd, zf);
  t.hotBar = 0.6 * kQtForceSd * zf;  // (log(force) without its -s^2/2: the bar's mean shift is 0, sacks stay where they were)
  return t;
}

QBTraits qbTraitsOf(const Player& p) {
  if (tune().qbTraits <= 0) return QBTraits();
  return qbTraitsDrawn(p);
}

std::string qbTraitsText(const QBTraits& t) {
  // each trait's distance from the centre in its own sd, and its words either side
  struct W {
    double z;
    const char* lo;
    const char* hi;
  };
  const std::vector<W> ws = {
      {-std::log(t.read) / kQtReadSd, "slow reads", "quick reads"},
      {std::log(t.hold) / kQtHoldSd, "quick trigger", "holds it"},
      {t.aggr / kQtAggrSd, "careful", "tight windows"},
      {t.deep / kQtDeepSd, "underneath", "deep shots"},
      {t.check / kQtCheckSd, "pushes it", "checks down"},
      {std::log(t.scramble) / kQtScrSd, "stays in", "scrambler"},
      {-t.scrWait / kQtWaitSd, "late to run", "early to run"},
      {std::log(t.away) / kQtAwaySd, "rarely throws away", "throws it away"},
      {std::log(t.force) / kQtForceSd, "takes sacks", "forces it"},
  };
  std::vector<std::pair<double, std::string>> top;
  for (const W& w : ws)
    if (std::fabs(w.z) >= 1.0) top.emplace_back(std::fabs(w.z), w.z > 0 ? w.hi : w.lo);
  std::sort(top.begin(), top.end(), [](const auto& a, const auto& b) { return a.first > b.first; });
  std::string s;
  for (size_t i = 0; i < top.size() && i < 3; i++) s += (i ? ", " : "") + top[i].second;
  return s;
}

}  // namespace tag
