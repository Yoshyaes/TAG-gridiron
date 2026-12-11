// The trenches as play data and one contest (Research/EAGameplay/04 A3, A4; Sim/Trenches.h).
//
// Protection. A pass play's protection is called before the snap and played by rules, not worked out man by man where
// the bodies happen to stand. The play's own call with nothing changed is the line's old rule (PlaySim::assignBlocks:
// the line matched to the rushers on it in order, big on big, the backs and tight ends on what is left) - to the man, so
// a game nobody adjusts plays as it did. A slide or a Mike the user calls is played by these rules:
//  - the slide side (a half slide: the center and the linemen on the slide's side; a full slide: all five) blocks gaps,
//    not men: each man takes the rusher who comes in the gap on his slide side (his own spot to the next man's; the last
//    man the two yards outside him), the one nearest the line when two come in it. A man whose gap nobody comes in is
//    free (he helps in the play: thinkPassBlock).
//  - the man side blocks big on big, in order across it, as the old rule does the whole line.
//  - the Mike (the man the user names) is the line's: a free lineman within reach takes him before the backs count.
//  - the backs and tight ends take what is left, inside out: a back the Mike first, then the man side.
//  - a rusher still left over is taken by a free lineman a gap away at most, or is unblocked by the call (the play art
//    marks him; noteProtection lists him).
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <map>
#include <string>
#include <vector>

#include "PlaySim.h"

namespace tag {

namespace {

bool hasEnt(const std::vector<Ent*>& v, const Ent* x) { return std::find(v.begin(), v.end(), x) != v.end(); }
bool backRole(const std::string& r) { return r == "RB" || r == "FB" || r == "RB2"; }
bool teRole(const std::string& r) { return r.size() >= 2 && r[0] == 'T' && r[1] == 'E'; }
bool lbRole(const std::string& r) { return r == "WLB" || r == "MLB" || r == "SLB" || r == "LOLB" || r == "ROLB"; }

}  // namespace

void PlaySim::setSlide(int dir) {
  if (!preSnap()) return;
  dir = dir > 0 ? 1 : dir < 0 ? -1 : 0;
  // (the same way again: the whole line slides; again: back to a half slide)
  if (dir != 0 && dir == slide) prot.full = !prot.full;
  else prot.full = false;
  slide = dir;
  adjusted_ = true;
}

bool PlaySim::idMike(Ent* d) {
  if (!preSnap()) return false;
  if (d && (d->side != Side::Def || d->isDL)) return false;
  prot.mike = d;
  adjusted_ = true;
  return true;
}

Ent* PlaySim::cycleMike() {
  if (!preSnap()) return nullptr;
  // the men in the box who could be the Mike: the linebackers, and any other defender off the line in it (a box safety)
  std::vector<Ent*> box;
  for (Ent* d : def) {
    const V2 p = d->shiftTo ? *d->shiftTo : d->pos;
    if (d->isDL || p.x < los + 0.8 || p.x > los + 8.5 || std::fabs(p.y - by) > 6.5) continue;
    if (!lbRole(d->role) && p.x > los + 6) continue;
    box.push_back(d);
  }
  std::stable_sort(box.begin(), box.end(), [](const Ent* a, const Ent* b) { return a->pos.y < b->pos.y; });
  Ent* next = nullptr;
  if (!box.empty()) {
    auto it = std::find(box.begin(), box.end(), prot.mike);
    next = it == box.end() ? box.front() : it + 1 == box.end() ? nullptr : *(it + 1);
  }
  idMike(next);
  return next;
}

void PlaySim::assignProtection(const std::vector<Ent*>& blockers, const std::vector<Ent*>& targets, std::vector<Ent*>& usedB, std::vector<Ent*>& usedD) {
  std::vector<Ent*> ol, extra;
  for (Ent* b : blockers) (b->isOL ? ol : extra).push_back(b);
  std::sort(ol.begin(), ol.end(), [](const Ent* a, const Ent* b) { return a->pos.y < b->pos.y; });
  Ent* mike = nullptr;
  for (Ent* d : targets)
    if (d == prot.mike) mike = d;
  const int s = slide;
  auto take = [&](Ent* b, Ent* d) {
    b->blockTarget = d;
    usedB.push_back(b);
    usedD.push_back(d);
  };
  auto open = [&](const Ent* d) { return !hasEnt(usedD, d); };
  // 1. the slide side: each man his gap
  std::vector<Ent*> sl;
  if (s != 0) {
    for (Ent* b : ol)
      if (prot.full || (b->pos.y - by) * s >= -0.3) sl.push_back(b);
    std::sort(sl.begin(), sl.end(), [s](const Ent* a, const Ent* b) { return a->pos.y * s < b->pos.y * s; });
    for (size_t i = 0; i < sl.size(); i++) {
      const double lo = sl[i]->pos.y * s - 0.4;
      const double hi = (i + 1 < sl.size() ? sl[i + 1]->pos.y * s : sl[i]->pos.y * s + 2.0) - 0.4;
      Ent* best = nullptr;
      for (Ent* d : targets) {
        if (!open(d)) continue;
        const double u = d->pos.y * s;
        if (u < lo || u >= hi) continue;
        if (!best || d->pos.x < best->pos.x - 1e-9 || (std::fabs(d->pos.x - best->pos.x) < 1e-9 && std::fabs(d->pos.y - sl[i]->pos.y) < std::fabs(best->pos.y - sl[i]->pos.y)))
          best = d;
      }
      if (best) take(sl[i], best);
    }
  }
  // 2. the man side (no slide: the whole line), big on big in order across it - the old rule's match: skipping a rusher
  // costs 3 yd, a pairing the rusher's distance across from his man
  {
    std::vector<Ent*> mo, rl;
    for (Ent* b : ol)
      if (!hasEnt(sl, b)) mo.push_back(b);
    for (Ent* d : targets)
      if (open(d) && d->pos.x < los + 1.6 && (s == 0 || (d->pos.y - by) * s <= 0)) rl.push_back(d);
    std::sort(rl.begin(), rl.end(), [](const Ent* a, const Ent* b) { return a->pos.y < b->pos.y; });
    const size_t n = mo.size(), m = rl.size();
    if (n && m) {
      const double INF = 1e18;
      std::vector<std::vector<double>> dp(n + 1, std::vector<double>(m + 1, INF));
      std::vector<std::vector<int>> how(n + 1, std::vector<int>(m + 1, 0));
      dp[0][0] = 0;
      for (size_t i = 0; i <= n; ++i)
        for (size_t j = 0; j <= m; ++j) {
          if (dp[i][j] >= INF) continue;
          if (i < n && n > m && dp[i + 1][j] > dp[i][j]) { dp[i + 1][j] = dp[i][j]; how[i + 1][j] = 1; }
          if (j < m && m > n && dp[i][j + 1] > dp[i][j] + 3.0) { dp[i][j + 1] = dp[i][j] + 3.0; how[i][j + 1] = 2; }
          if (i < n && j < m) {
            const double c = std::fabs(rl[j]->pos.y - mo[i]->pos.y);
            if (dp[i + 1][j + 1] > dp[i][j] + c) { dp[i + 1][j + 1] = dp[i][j] + c; how[i + 1][j + 1] = 3; }
          }
        }
      size_t i = n, j = m;
      while (i > 0 || j > 0) {
        const int h = how[i][j];
        if (h == 3) {
          take(mo[i - 1], rl[j - 1]);
          --i;
          --j;
        } else if (h == 1) --i;
        else if (h == 2) --j;
        else break;
      }
    }
  }
  // 3. the Mike is the line's: the free lineman nearest him across, within reach
  auto freeLineman = [&](const Ent* d, double reach) {
    Ent* best = nullptr;
    for (Ent* b : ol)
      if (!hasEnt(usedB, b) && std::fabs(b->pos.y - d->pos.y) < reach && (!best || std::fabs(b->pos.y - d->pos.y) < std::fabs(best->pos.y - d->pos.y))) best = b;
    return best;
  };
  if (mike && open(mike))
    if (Ent* b = freeLineman(mike, 3.5)) take(b, mike);
  // 4. the backs and tight ends on what is left, inside out (a back the Mike first, then the man side)
  {
    struct Pair {
      Ent* b;
      Ent* d;
      double c;
    };
    std::vector<Pair> pairs;
    for (Ent* b : extra)
      for (Ent* d : targets) {
        if (!open(d)) continue;
        double c = std::fabs(d->pos.y - b->pos.y) + std::fabs(d->pos.x - b->pos.x) * 0.5 + std::fabs(d->pos.y - by) * 0.15;
        if (backRole(b->role) && d == mike) c -= 3;
        if (backRole(b->role) && s != 0 && (d->pos.y - by) * s > 0.3) c += 2;
        if (teRole(b->role) && (d->pos.y - by) * (b->pos.y - by) < 0) c += 3;  // (a tight end has his own side)
        pairs.push_back(Pair{b, d, c});
      }
    std::stable_sort(pairs.begin(), pairs.end(), [](const Pair& a, const Pair& b) { return a.c < b.c; });
    for (const Pair& pr : pairs) {
      if (hasEnt(usedB, pr.b) || !open(pr.d) || pr.c > 8) continue;
      take(pr.b, pr.d);
    }
  }
  // 5. still left: a free lineman a gap away at most; else nobody - he is unblocked by the call
  for (Ent* d : targets) {
    if (!open(d)) continue;
    if (Ent* b = freeLineman(d, 2.0)) take(b, d);
    else usedD.push_back(d);
  }
}

void PlaySim::noteProtection() {
  prot.rows.clear();
  prot.unblocked.clear();
  prot.kind = "Base";
  if (!cfg.offPlay || cfg.kick || cfg.place || !passPlay()) return;
  int extra = 0;
  for (const Ent* e : off)
    if (e->state == EntState::PassBlock && !e->isOL) extra++;
  prot.kind = slide != 0 ? (prot.full ? "Full slide" : "Slide") : maxProtect || extra >= 2 ? "Max" : extra == 0 ? "Empty" : "Base";
  for (const Ent* d : def) {
    if (d->state != EntState::Rush) continue;
    const Ent* by_ = nullptr;
    for (const Ent* b : off)
      if (b->blockTarget == d) {
        by_ = b;
        break;
      }
    prot.rows.push_back(Protection::Row{d, by_});
    if (!by_) prot.unblocked.push_back(d);
  }
}

// ---- one contest for a rush move (Research/EAGameplay/04 A4)
//
// A user's press has always been rolled against the man on him (PlaySim::rushMove); a CPU rusher's shed was the fitted
// hazard's, and the moves shown before it were picked by a hash: the move on screen was not the move that won. With
// Tune::cpuMoves a CPU pass rusher goes through the same contest: the hazard (passProShed and everything that scales it
// - the down, the quarterback in reach, the abilities, the run fake) is gathered while he is engaged and spent at his
// move, whose odds it sets; the move's own matchup (moveOdds) moves them. So every shed has a move, the move has a reason
// (power against an anchor, finesse against the feet, a worn blocker, a second man on him), a move tried before is read
// (the repeat, and the blocker's read of the kind - moveAdapt), and a rusher out of energy waits.

namespace {

bool powerMove(const std::string& m) { return m == "bull" || m == "club" || m == "longarm"; }
// (a per-player key the same in every build of the league: jersey number and side - PlaySim.cpp's stableKey)
unsigned entKeyT(const Ent* d) { return static_cast<unsigned>((d->p ? d->p->number : 0) * 2 + (d->side == Side::Def ? 1 : 0)) + 1u; }

// (TAG_RUSH_STATS=1: the contest's numbers, printed at exit)
struct RushStats {
  bool on = std::getenv("TAG_RUSH_STATS") != nullptr;
  long tries = 0, wins = 0, finishes = 0;
  double xSum = 0, pSum = 0;
  std::map<std::string, long> byMove, winsByMove;
  std::map<const void*, std::map<std::string, long>> byMan;  // each rusher's moves (by player: printed as shares only)
  ~RushStats() {
    if (!on || !tries) return;
    std::printf("rush contest (Tune::cpuMoves %g): CPU moves %ld, won %ld (%.1f%%), at the quarterback %ld; mean odds logit %.2f, mean chance %.3f\n  moves:", tune().cpuMoves,
                tries, wins, 100.0 * wins / tries, finishes, xSum / tries, pSum / tries);
    for (auto& kv : byMove) std::printf(" %s %.1f%% (won %ld),", kv.first.c_str(), 100.0 * kv.second / tries, winsByMove[kv.first]);
    // a rusher's most used move, as a share of his moves (the men with 20 or more)
    std::vector<double> top;
    for (auto& man : byMan) {
      long n = 0, mx = 0;
      for (auto& kv : man.second) n += kv.second, mx = (std::max)(mx, kv.second);
      if (n >= 20) top.push_back(static_cast<double>(mx) / static_cast<double>(n));
    }
    std::sort(top.begin(), top.end());
    long over = 0;
    for (double x : top) over += x > 0.35;
    if (!top.empty())
      std::printf("\n  a rusher's most used move (%zu men with 20+): median %.0f%% of his moves, p90 %.0f%%, over 35%%: %ld\n", top.size(), 100 * top[top.size() / 2],
                  100 * top[(top.size() * 9) / 10], over);
    else std::printf("\n");
  }
} gRush;

}  // namespace

double PlaySim::moveOdds(const Ent* d, const std::vector<Ent*>& blockers, const std::string& m, bool tired) const {
  const Ent* b = blockers[0];
  const bool passPro = b->state == EntState::PassBlock;
  const bool power = powerMove(m);
  const Ratings& r = d->r();
  const Ratings& br = b->r();
  // the move's skill against the blocker's answer to it: power against his anchor, finesse against his feet
  double ms = power ? r.passRush * 0.45 + r.strength * 0.55 : r.passRush * 0.45 + r.agility * 0.35 + r.accel * 0.2;
  double bs = power ? br.passBlock * 0.5 + br.strength * 0.5 : br.passBlock * 0.6 + br.agility * 0.4;
  if (!passPro) {
    ms = r.blockShed * 0.6 + (power ? r.strength : r.agility) * 0.4;
    bs = br.runBlock * 0.6 + br.strength * 0.4;
  }
  // the same move twice running is read; a second blocker on him is twice the hands to beat
  const double repeat = m == d->lastMove && t - d->lastMoveT < 3.0 ? 0.35 : 0.0;
  double x = (ms - bs) / 9 + 1.6 * (1 - b->blockPower) - 0.55 - (tired ? 1.5 : 0.0) - repeat -
             (static_cast<double>(blockers.size()) - 1) * 1.0 + (power ? 0.6 * (std::max)(0.0, d->linePush) : 0.0) +
             d->fx.moveWin;  // (abilities: Bull Charge, Havoc)
  // (the blocker has seen this kind of move on him this play: he sits on it)
  if (tune().cpuMoves > 0) x -= tune().moveAdapt * (power ? b->seenPow : b->seenFin);
  return x;
}

const char* PlaySim::cpuMovePick(const Ent* d, const std::vector<Ent*>& blockers, double push) const {
  // his moves by his build and where he is (an edge man has the dip and rip, a quick man the spin), each by its odds now
  // against this blocker, with a little of the rusher's own way (a stable hash: the play's stream is untouched) - the best
  // of them, so a move that is read gives way to another
  const Ratings& r = d->r();
  const Ent* b = blockers[0];
  const double qy = qb ? qb->pos.y : by;
  const bool edge = std::fabs(d->pos.y - qy) > std::fabs(b->pos.y - qy) + 0.25;
  const bool strong = r.strength > r.agility + 4;
  const char* moves[] = {"bull", "longarm", "club", "swim", "rip", "spin", "diprip"};
  const char* best = "rip";
  double bestS = -1e9;
  const bool tired = d->rushEnergy < 0.3 * 0.8;
  for (int i = 0; i < 7; i++) {
    const std::string m = moves[i];
    if (m == "spin" && r.agility <= 80) continue;
    if (m == "diprip" && !edge) continue;
    const bool pw = powerMove(m);
    unsigned h = entKeyT(d) * 2654435761u ^ static_cast<unsigned>(t * 10.0) * 40503u ^ static_cast<unsigned>(i + 1) * 2246822519u;
    h ^= h >> 15;
    h *= 2246822519u;
    h ^= h >> 13;
    const double jit = (h & 0xFFFF) / 65536.0 * 1.4;
    const double s = moveOdds(d, blockers, m, tired) + jit + (pw == strong ? 0.3 : 0.0) + (pw && push > 0.35 ? 0.3 : 0.0) + (m == "diprip" ? 0.1 : 0.0);
    if (s > bestS) bestS = s, best = moves[i];
  }
  return best;
}

void PlaySim::cpuRush(Ent* d, const std::vector<Ent*>& blockers, double lambda, const V2& toGoal, bool holderNear, bool scene, double push, double dt) {
  Ent* b = blockers[0];
  if (b->engT <= dt * 1.5) d->rushHaz = 0;  // (a new rep: nothing gathered against this man yet)
  d->rushHaz += lambda * dt;
  // a move when one is due: not in a stoned move's scene, not at the snap, his first a beat into the rep (at once with the
  // quarterback in reach), the next after his cooldown, with the energy for it
  if (scene || ball.mode == BallMode::Snap || d->moveCd > 0) return;
  if (!holderNear && (b->engT < tune().cpuMoveT0 || d->rushEnergy < 0.3)) return;
  const char* mv = cpuMovePick(d, blockers, push);
  const std::string m = mv;
  const bool power = powerMove(m);
  const double cost = power ? 0.3 : 0.25;
  const bool tired = d->rushEnergy < cost * 0.8;
  d->rushEnergy = (std::max)(0.0, d->rushEnergy - cost);
  const double x = moveOdds(d, blockers, m, tired);
  const double H = d->rushHaz;
  d->rushHaz = 0;
  const double p = 1 - std::exp(-H * std::exp(tune().cpuMoveW * (x - tune().cpuMoveX0)));
  const bool won = rng.chance(p);
  rushTries.push_back(RushTry{d, m, won, false, t});
  gRush.tries++, gRush.wins += won, gRush.finishes += holderNear, gRush.xSum += x, gRush.pSum += p;
  gRush.byMove[m]++, gRush.winsByMove[m] += won;
  if (gRush.on) gRush.byMan[d->p][m]++;
  d->lastMove = m;
  d->lastMoveT = t;
  d->lastMoveWon = won;
  // (the next: the gap and up to half again by a stable hash; with the quarterback in reach, a beat)
  d->moveCd = holderNear ? 0.3 : tune().cpuMoveGap * (1 + 0.5 * pancakeRoll(d));
  b->blockPower = (std::max)(0.05, b->blockPower - (power ? 0.12 : 0.04));
  (power ? b->seenPow : b->seenFin)++;
  if (!won) {
    // stoned: shown on a capture of it where one plays (its "rushfail" at the stoned frame), as before
    if (!(bkOn() && bkCommit(d, b, 2, m, false, toGoal, blockers))) ev("rushfail", d, b, m);
    d->rushEnergy = (std::max)(0.0, d->rushEnergy - cost * 0.4);
    return;
  }
  // won: off the block - scenes on, committed to a capture of the win, the shed (with this move) at its moment
  if (!(bkOn() && bkCommit(d, b, 1, m, false, toGoal, blockers))) doShed(d, blockers, true, mv, scale(toGoal, 3.5), nullptr);
}

}  // namespace tag
