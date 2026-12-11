// Wear by body region at work (Sim/Wear.h): whole seasons headless, the league's injuries against the flat roll's, who
// gets hurt, the wear the men carry at the injury roll (Tune::wearInjRef is its mean), and what a workhorse back's legs
// have lost by the fourth quarter.
// Usage: WearCal [seasons=1] [seed=11] [--set name=value]
//   --set wear=0 plays the same seasons with the flat roll (the before).
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <string>
#include <vector>

#include "Game.h"
#include "League.h"
#include "Rng.h"
#include "Wear.h"

using namespace tag;

int main(int argc, char** argv) {
  int seasons = 1;
  uint32_t seed = 11;
  int positional = 0;
  for (int i = 1; i < argc; i++) {
    if (std::strcmp(argv[i], "--set") == 0 && i + 1 < argc) {
      const std::string kv = argv[++i];
      const size_t eq = kv.find('=');
      if (eq == std::string::npos || !(setTune(kv.substr(0, eq), std::atof(kv.c_str() + eq + 1)) || setCallTune(kv.substr(0, eq), std::atof(kv.c_str() + eq + 1)))) {
        std::fprintf(stderr, "unknown tune %s\n", kv.c_str());
        return 2;
      }
      continue;
    }
    if (positional == 0) seasons = (std::max)(1, std::atoi(argv[i]));
    else if (positional == 1) seed = static_cast<uint32_t>(std::strtoul(argv[i], nullptr, 10));
    positional++;
  }
  Rng rng(seed);
  League league = createLeague(2027);
  double games = 0, injuries = 0, rollN = 0, rollW = 0, rollP = 0;
  std::map<std::string, double> byPos, snapsPos;
  double region[4] = {0, 0, 0, 0};
  // the workhorse: the back with the most carries in a game, his legs' wear and the speed it takes off, by quarter
  double rbQ[5] = {0, 0, 0, 0, 0}, rbQN[5] = {0, 0, 0, 0, 0};
  for (int s = 0; s < seasons; s++) {
    for (int k = 0; k < 32; k++)
      for (const auto& pl : league[k]->roster) pl->injuredWeeks = 0;
    for (int round = 0; round < 17; round++) {
      std::vector<int> perm(32);
      for (int k = 0; k < 32; k++) perm[k] = k;
      for (int k = 31; k > 0; k--) std::swap(perm[k], perm[rng.intRange(0, k)]);
      if (round > 0)
        for (int k = 0; k < 32; k++)
          for (const auto& pl : league[k]->roster) pl->injuredWeeks = (std::max)(0.0, pl->injuredWeeks - 1);
      for (int k = 0; k < 32; k += 2) {
        GameOptions o;
        o.seed = static_cast<uint32_t>(rng.intRange(1, 1000000000));
        Game g(*league[perm[k]], *league[perm[k + 1]], o);
        std::map<const Player*, int> carries;
        g.onPlayResult = [&](const PlaySim& sim, const PlayResult& r) {
          if (r.rusher) carries[r.rusher]++;
          for (const Ent* e : sim.ents) {
            double w = 0;
            for (double x : e->p->wear) w += x;
            rollN++, rollW += w, rollP += wearInjuryChance(*e->p);
            snapsPos[posName(e->p->pos)]++;
          }
          if (r.rusher && r.rusher->pos == Pos::RB && carries[r.rusher] >= 15) {
            const int q = (std::min)(4, g.q);
            rbQ[q] += r.rusher->wear[static_cast<int>(BodyRegion::Legs)], rbQN[q]++;
          }
        };
        g.simToEnd();
        games++;
        injuries += static_cast<double>(g.injuries.size());
        for (const Player* p : g.injuries) {
          byPos[posName(p->pos)]++;
          region[static_cast<int>(wearWorst(*p))]++;
        }
      }
    }
  }
  std::printf("WearCal: %d season(s), %.0f games, seed %u, wear %.2f\n", seasons, games, seed, tune().wear);
  std::printf("injuries %.0f: %.3f a game, %.1f a season (32 teams)\n", injuries, injuries / games, injuries / seasons);
  std::printf("at the roll: mean summed wear %.2f (Tune::wearInjRef %.2f), mean chance %.6f (flat 0.000280)\n", rollW / (std::max)(1.0, rollN),
              tune().wearInjRef, rollP / (std::max)(1.0, rollN));
  std::printf("injuries by position (per 1000 snaps):");
  for (const auto& kv : snapsPos) std::printf("  %s %.0f (%.2f)", kv.first.c_str(), byPos[kv.first], 1000 * byPos[kv.first] / kv.second);
  std::printf("\ninjured men's most worn region: legs %.0f arm %.0f hands %.0f core %.0f\n", region[0], region[1], region[2], region[3]);
  std::printf("a 15+ carry back's leg wear by quarter (and the speed it takes off at Tune::wearFx):");
  for (int q = 1; q <= 4; q++) {
    const double w = rbQ[q] / (std::max)(1.0, rbQN[q]);
    std::printf("  Q%d %.1f (-%.2f)", q, w, tune().wearFx * 4 * w / (w + 40));
  }
  std::printf("\n");
  return 0;
}
