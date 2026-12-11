// Quarterback traits at work (Sim/QBTraits.h): headless games, every CPU quarterback's dropbacks counted, and what his
// traits did - time to throw, sack, scramble and throwaway rates, air yards an attempt - against the league's.
// Usage: QBTraitCal [games=400] [seed=11] [--set name=value] [--min dropbacks=150]
//   Prints the league's rates, each qualified quarterback (traits and outcomes), and for each trait the outcome it
//   should move, top third of the trait against the bottom third and the correlation across quarterbacks.
//   --set qbTraits=0 plays every quarterback neutral (the same games: the outcome spread left is ratings and noise).
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <map>
#include <string>
#include <vector>

#include "Game.h"
#include "League.h"
#include "QBTraits.h"
#include "Rng.h"

using namespace tag;

namespace {

struct QbLine {
  const Player* p = nullptr;
  std::string team;
  double drop = 0, sacks = 0, scr = 0, away = 0, att = 0, air = 0, tttN = 0, ttt = 0, comp = 0, ints = 0, yds = 0;
  double sackRate() const { return 100 * sacks / (std::max)(1.0, drop); }
  double scrRate() const { return 100 * scr / (std::max)(1.0, drop); }
  double awayRate() const { return 100 * away / (std::max)(1.0, drop); }
  double adot() const { return air / (std::max)(1.0, att); }
  double tttMean() const { return ttt / (std::max)(1.0, tttN); }
  double ypa() const { return yds / (std::max)(1.0, att + away); }
  double compPct() const { return 100 * comp / (std::max)(1.0, att); }
};

double corr(const std::vector<double>& a, const std::vector<double>& b) {
  const size_t n = a.size();
  if (n < 3) return 0;
  double ma = 0, mb = 0;
  for (size_t i = 0; i < n; i++) ma += a[i], mb += b[i];
  ma /= n, mb /= n;
  double sab = 0, saa = 0, sbb = 0;
  for (size_t i = 0; i < n; i++) sab += (a[i] - ma) * (b[i] - mb), saa += (a[i] - ma) * (a[i] - ma), sbb += (b[i] - mb) * (b[i] - mb);
  return sab / std::sqrt((std::max)(1e-12, saa * sbb));
}
double sd(const std::vector<double>& a) {
  double m = 0, s = 0;
  for (double v : a) m += v;
  m /= (std::max<size_t>)(1, a.size());
  for (double v : a) s += (v - m) * (v - m);
  return std::sqrt(s / (std::max<size_t>)(1, a.size() - 1));
}

}  // namespace

int main(int argc, char** argv) {
  int N = 400;
  uint32_t seed = 11;
  double minDrop = 150;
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
    if (std::strcmp(argv[i], "--min") == 0 && i + 1 < argc) {
      minDrop = std::atof(argv[++i]);
      continue;
    }
    if (positional == 0) N = std::atoi(argv[i]);
    else if (positional == 1) seed = static_cast<uint32_t>(std::strtoul(argv[i], nullptr, 10));
    positional++;
  }
  Rng rng(seed);
  League league = createLeague(2027);
  std::map<int, QbLine> qbs;  // (by Player::id: ordered, so the print order is the same every run)
  QbLine all;
  for (int g = 0; g < N; g++) {
    int hi = rng.intRange(0, 31), ai = rng.intRange(0, 31);
    if (ai == hi) ai = (ai + 1) % 32;
    GameOptions opts;
    opts.seed = static_cast<uint32_t>(rng.intRange(1, 1000000000));
    Game game(*league[hi], *league[ai], opts);
    game.onPlayResult = [&](const PlaySim& sim, const PlayResult& r) {
      if (sim.isReturn() || !sim.qb || !sim.qb->p || sim.qb->p->pos != Pos::QB) return;
      if (r.kind != PlayKind::Pass && r.kind != PlayKind::Sack && r.kind != PlayKind::Scramble) return;
      QbLine& q = qbs[sim.qb->p->id];
      q.p = sim.qb->p;
      q.team = game.offense().abbr;
      for (QbLine* l : {&q, &all}) {
        l->drop++;
        l->sacks += r.kind == PlayKind::Sack;
        l->scr += r.kind == PlayKind::Scramble;
        if (r.kind == PlayKind::Pass) {
          if (r.thrownAway) l->away++;
          else {
            l->att++;
            l->air += r.airYards;
            l->comp += r.complete;
            l->ints += r.interception;
            l->yds += r.interception ? 0 : r.yards;
          }
          if (r.timeToThrow > 0) l->tttN++, l->ttt += r.timeToThrow;
        }
      }
    };
    game.simToEnd();
  }
  std::printf("QBTraitCal: %d games seed %u, qbTraits %.2f\n", N, seed, tune().qbTraits);
  std::printf("league: %.0f dropbacks  sack %.2f%%  scramble %.2f%%  throwaway %.2f%%  ttt %.3f s  aDOT %.2f  comp %.1f%%  ypa %.2f\n", all.drop,
              all.sackRate(), all.scrRate(), all.awayRate(), all.tttMean(), all.adot(), all.compPct(), all.ypa());
  std::vector<const QbLine*> q;
  for (const auto& kv : qbs)
    if (kv.second.drop >= minDrop) q.push_back(&kv.second);
  std::printf("\n%zu quarterbacks with %.0f+ dropbacks (traits as drawn; applied only when qbTraits > 0)\n", q.size(), minDrop);
  std::printf("%-4s %-16s %3s  read  hold  aggr  deep check  scr  wait  away force | drop  sack%%  scr%%  away%%  ttt   aDOT  comp%%  ypa  | %s\n", "tm", "name", "ovr",
              "traits");
  for (const QbLine* l : q) {
    const QBTraits t = qbTraitsDrawn(*l->p);
    std::printf("%-4s %-16s %3d  %4.2f  %4.2f %5.2f %5.2f %5.2f %4.2f %5.2f  %4.2f  %4.2f | %4.0f  %5.2f  %4.2f  %5.2f  %4.2f  %5.2f  %5.1f  %4.2f | %s\n", l->team.c_str(),
                (l->p->first.substr(0, 1) + ". " + l->p->last).c_str(), l->p->ovr, t.read, t.hold, t.aggr, t.deep, t.check, t.scramble, t.scrWait, t.away, t.force,
                l->drop, l->sackRate(), l->scrRate(), l->awayRate(), l->tttMean(), l->adot(), l->compPct(), l->ypa(), qbTraitsText(t).c_str());
  }
  // each trait against the outcome it should move: top third against bottom third, and the correlation
  struct Pair {
    const char* trait;
    std::function<double(const QBTraits&)> tv;
    const char* out;
    std::function<double(const QbLine&)> ov;
  };
  const std::vector<Pair> pairs = {
      {"read", [](const QBTraits& t) { return t.read; }, "ttt", [](const QbLine& l) { return l.tttMean(); }},
      {"hold", [](const QBTraits& t) { return t.hold; }, "ttt", [](const QbLine& l) { return l.tttMean(); }},
      {"hold", [](const QBTraits& t) { return t.hold; }, "sack%", [](const QbLine& l) { return l.sackRate(); }},
      {"aggr", [](const QBTraits& t) { return t.aggr; }, "comp%", [](const QbLine& l) { return l.compPct(); }},
      {"aggr", [](const QBTraits& t) { return t.aggr; }, "ttt", [](const QbLine& l) { return l.tttMean(); }},
      {"deep", [](const QBTraits& t) { return t.deep; }, "aDOT", [](const QbLine& l) { return l.adot(); }},
      {"check", [](const QBTraits& t) { return t.check; }, "aDOT", [](const QbLine& l) { return l.adot(); }},
      {"scramble", [](const QBTraits& t) { return t.scramble; }, "scr%", [](const QbLine& l) { return l.scrRate(); }},
      {"scrWait", [](const QBTraits& t) { return t.scrWait; }, "scr%", [](const QbLine& l) { return l.scrRate(); }},
      {"away", [](const QBTraits& t) { return t.away; }, "away%", [](const QbLine& l) { return l.awayRate(); }},
      {"away", [](const QBTraits& t) { return t.away; }, "sack%", [](const QbLine& l) { return l.sackRate(); }},
      {"force", [](const QBTraits& t) { return t.force; }, "sack%", [](const QbLine& l) { return l.sackRate(); }},
  };
  std::printf("\ntrait -> outcome: bottom third / top third of the trait (mean outcome), correlation across quarterbacks\n");
  for (const Pair& pr : pairs) {
    std::vector<std::pair<double, double>> v;
    for (const QbLine* l : q) v.push_back({pr.tv(qbTraitsDrawn(*l->p)), pr.ov(*l)});
    std::sort(v.begin(), v.end());
    const size_t n3 = v.size() / 3;
    double lo = 0, hi = 0;
    for (size_t i = 0; i < n3; i++) lo += v[i].second, hi += v[v.size() - 1 - i].second;
    std::vector<double> a, b;
    for (const auto& x : v) a.push_back(x.first), b.push_back(x.second);
    std::printf("  %-8s -> %-6s  %7.3f / %7.3f   r %+.2f\n", pr.trait, pr.out, lo / (std::max<size_t>)(1, n3), hi / (std::max<size_t>)(1, n3), corr(a, b));
  }
  // the spread across quarterbacks of each outcome
  std::vector<double> s1, s2, s3, s4, s5;
  for (const QbLine* l : q) s1.push_back(l->tttMean()), s2.push_back(l->sackRate()), s3.push_back(l->scrRate()), s4.push_back(l->awayRate()), s5.push_back(l->adot());
  std::printf("\nSD across quarterbacks: ttt %.3f s  sack %.2f%%  scramble %.2f%%  throwaway %.2f%%  aDOT %.2f yd\n", sd(s1), sd(s2), sd(s3), sd(s4), sd(s5));
  return 0;
}
