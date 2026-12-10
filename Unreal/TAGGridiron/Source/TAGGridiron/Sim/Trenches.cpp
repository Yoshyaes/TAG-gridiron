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

}  // namespace tag
