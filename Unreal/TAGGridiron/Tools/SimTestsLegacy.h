// The legacy list (Research/EAGameplay/08, sections 1 and 5, differentiator D3): one test or more for each long-running
// complaint about the big commercial football games, each asserting the play sim does not do it. Included by SimTests.cpp
// (registered last: registerLegacyTests) and by SimProof.cpp (the gate's "legacy" row, with the ratings tables, the
// chase-down grid and the determinism check).
//
// Each test plays its own league (createLeague(2027)) and leaves the tunes as it found them: it reads nothing another
// test left behind, so SimTests --jobs runs it beside the spine.
//
// A test that fails on today's sim is a FINDING, not a test to weaken: it is registered with tLegacy(..., true) - its
// numbers are printed, the failure is printed as "XFAIL" and the suite stays green; when the sim is fixed it prints
// "XPASS" and the mark should come off. Includers define t(name, fn), check(cond, msg) and fx(v, prec) first.
#pragma once

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <functional>
#include <map>
#include <string>
#include <vector>

#include "Game.h"
#include "League.h"
#include "PlaySim.h"
#include "Playbook.h"
#include "Rng.h"
#include "TackleCaps.h"

namespace legacy {

using namespace tag;

// ------------------------------------------------------------------ expected-fail bookkeeping
/** The last legacy test's verdict as its wrapper saw it: "pass", "XFAIL", "XPASS" ("" before any ran). SimProof reads it. */
inline std::string& lastVerdict() {
  static std::string v;
  return v;
}
inline std::string& lastWhy() {
  static std::string v;
  return v;
}

inline double pct(std::vector<double> v, double q) {
  if (v.empty()) return 0;
  std::sort(v.begin(), v.end());
  return v[static_cast<size_t>(q * (v.size() - 1) + 0.5)];
}

// ------------------------------------------------------------------ CPU games on a league of their own
/** n CPU games (seeded from `seed`) on a fresh league: step(sim, fresh) after every step of every scrimmage play (fresh: the
 *  play's first step), end(sim, result) after each. */
inline void games(int n, uint32_t seed, const std::function<void(const PlaySim&, bool)>& step, const std::function<void(const PlaySim&, const PlayResult&)>& end) {
  League L = createLeague(2027);
  Rng rng(seed);
  for (int i = 0; i < n; i++) {
    GameOptions o;
    o.seed = static_cast<uint32_t>(rng.intRange(1, 1000000000));
    // (4i + 15 is odd: never the same team)
    Game g(*L[static_cast<size_t>((i * 7 + 3) % 32)], *L[static_cast<size_t>((i * 11 + 18) % 32)], o);
    unsigned long long serial = ~0ull;
    if (step)
      g.onSimStep = [&](const PlaySim& s) {
        const bool fresh = s.serial != serial;
        serial = s.serial;
        step(s, fresh);
      };
    if (end) g.onPlayResult = [&](const PlaySim& s, const PlayResult& r) { end(s, r); };
    g.simToEnd();
  }
}

inline bool humanIn(const PlaySim& s) { return s.user != nullptr || !s.mates.empty(); }

// ------------------------------------------------------------------ ratings set on a team (the ratings tables, the chase)
inline void setRating(Team& tm, std::initializer_list<Pos> poss, double Ratings::*field, double v) {
  for (auto& p : tm.roster)
    for (Pos q : poss)
      if (p->pos == q) p->r.*field = v;
}

/** One scripted scrimmage play, CPU against CPU. */
inline PlayConfig scrim(Team* off, Team* def, const char* play, const char* call, Rng& rng, double los = 30, bool flip = false) {
  PlayConfig cfg;
  cfg.off = off;
  cfg.def = def;
  cfg.offPlay = playById(play);
  cfg.defCall = defById(call);
  cfg.los = los;
  cfg.ballY = FIELD_W / 2;
  cfg.flip = flip;
  cfg.worldDir = 1;
  cfg.weather.tempF = 60;
  cfg.rng = rng.fork();
  return cfg;
}

// ================================================================== the chase-down grid (item 3; D5)
// A carrier running free up the field with one defender trailing him: everyone else is taken 32 yd back up the field (out
// of it for the seconds the chase lasts), every block and scene let go, then the two are put on their marks - the carrier
// at speed straight up the field, the pursuer behind him at `gap` yd (body to body) and `lat` yd across, running the same
// way, his top speed `dv` yd/s over the carrier's. The sim then plays it out: does he close, is the tackle committed, how
// soon, does he slow without a cause on the way.
struct ChaseCase {
  double gap = 2, dv = 0.5, lat = 0;
};
struct ChaseOut {
  bool ok = false;           // the scenario was set up
  bool committed = false;    // a meeting with the pursuer committed
  bool contact = false;      // ... and its contact came
  int fate = 0;              // its fate (TackleCommit::tkFate)
  double commitT = -1;       // s from the start of the chase
  double contactT = -1;
  double catchT = -1;        // when he first got within reach (body to body <= Tune::tackleReach)
  double minSpeedK = 9;      // the pursuer's slowest, past the first 0.4 s and before the commit, x his top speed
  double slowGap = -1;       // (where he was when he was slowest: body to body, yd)
  double apprAng = 0;        // the approach at the commit (deg off the carrier's heading: 180 from behind)
  int capKind = -1, capIdx = -1;
  double capAngErr = 0;      // the capture picked: its filmed approach against this one (deg)
  double capSpdErr = 0;      // ... and its carrier's speed against this carrier's (m/s)
  bool scored = false;       // the carrier got away to the end zone or out of the chase's time
  double carV = 0, purV = 0; // the two top speeds (yd/s)
  std::string end;
};

inline ChaseOut runChase(League& L, int k, const ChaseCase& cc, double maxT = 7.0, double purSpeedRating = -1) {
  ChaseOut out;
  Team* off = L[static_cast<size_t>(k % 32)].get();
  Team* def = L[static_cast<size_t>((k * 5 + 11) % 32)].get();
  Rng rng(static_cast<uint32_t>(7919u * static_cast<uint32_t>(k + 1)));
  PlayConfig cfg = scrim(off, def, "dbl_iz", "base_c3", rng, 20.0, k % 2 == 1);
  PlaySim s(cfg);
  // to the handoff
  for (int i = 0; i < 400 && s.isLive() && !(s.ball.holder && s.ball.holder->side == Side::Off && s.ball.holder != s.qb && s.ball.mode == BallMode::Held); i++) s.step();
  if (!s.isLive() || !s.ball.holder || s.ball.holder == s.qb) return out;
  Ent* c = s.ball.holder;
  Ent* d = nullptr;
  for (Ent* e : s.def)
    if (e->p && e->p->pos == Pos::LB && (!d || e->role == "MLB")) d = e;
  if (!d || !s.tks.empty()) return out;
  for (PlaySim::BlockScene& b : s.bks) b.bkCancelled = true, b.bkReleased = true;
  for (Ent* e : s.ents) {
    e->engaged = nullptr;
    e->engagedBy.clear();
    e->linePush = 0;
    e->stun = 0;
    e->slipT = 0;
    e->pancaked = false;
    e->bkIdx = -1;
    e->tackleCd = 0;
  }
  const double x0 = s.los + 6;
  const double y0 = FIELD_W / 2;
  int n = 0;
  for (Ent* e : s.ents) {
    if (e == c || e == d) continue;
    e->pos = V2{x0 - 32 - (n % 4) * 1.5, 4 + (n / 4) * 8.0};
    e->vel = V2{0, 0};
    n++;
  }
  if (purSpeedRating < 0) d->vmax = c->vmax + cc.dv;
  out.carV = c->vmax, out.purV = d->vmax;
  d->deepRole = false;
  d->state = EntState::Pursue;
  d->reactT = 0;
  c->pos = V2{x0, y0};
  c->vel = V2{c->vmax * 0.95, 0};
  c->want = c->vel;
  c->face = 0;
  c->impulseT = 0;
  c->sprintT = 0;
  c->move = Move::None;
  const double cg = cc.gap + c->radius + d->radius;
  const double back = std::sqrt((std::max)(0.0, cg * cg - cc.lat * cc.lat));
  d->pos = V2{x0 - back, y0 + cc.lat};
  d->vel = V2{d->vmax * 0.95, 0};
  d->want = d->vel;
  d->face = 0;
  d->impulseT = 0;
  out.ok = true;
  const double t0 = s.t;
  size_t seen = 0;
  while (s.isLive() && s.t - t0 < maxT) {
    s.step();
    const double tt = s.t - t0;
    const double gapNow = dist(c->pos, d->pos) - c->radius - d->radius;
    if (out.catchT < 0 && gapNow <= tune().tackleReach) out.catchT = tt;
    for (; seen < s.tks.size(); seen++) {
      const PlaySim::TackleCommit& m = s.tks[seen];
      if (m.tkBy != d || out.committed) continue;
      out.committed = true;
      out.commitT = tt;
      out.fate = m.tkFate;
      // (the approach as the commit had it: his bearing from the carrier off the carrier's heading)
      const double b = std::remainder(angleOf(sub(d->pos, c->pos)) - (len(c->vel) > 0.4 ? angleOf(c->vel) : c->face), 2 * kPi) * 180 / kPi;
      out.apprAng = b;
      if (m.tkClip >= 0) {
        const tkcap::Cap& cp = tkcap::kCaps[m.tkClip];
        out.capKind = cp.kind, out.capIdx = m.tkClip;
        double da = std::fmod(std::fabs(cp.appAng - b), 360.0);
        if (da > 180) da = 360 - da;
        out.capAngErr = cp.kind == tkcap::Whiff ? 0 : da;
        out.capSpdErr = std::fabs(cp.c.speed - len(c->vel) * 0.9144);
      }
    }
    if (!out.committed && tt > 0.4) {
      const double sk = d->speed() / (std::max)(1e-6, d->vmax);
      if (sk < out.minSpeedK) out.minSpeedK = sk, out.slowGap = gapNow;
    }
    if (!out.contact && out.committed)
      for (const PlaySim::TackleCommit& m : s.tks)
        if (m.tkBy == d && m.tkDone && m.tkFate != 0) out.contact = true, out.contactT = tt, out.fate = m.tkFate;
    if (out.contact) break;
  }
  out.scored = !out.committed && (c->pos.x >= 100 || s.t - t0 >= maxT - 1e-9);
  out.end = s.isLive() ? (out.contact ? "contact" : "time") : s.endReason;
  return out;
}

/** Trailing-tackle situations with no capture to draw them (TackleCaps.h, read only): for each kind a trailing tackle
 *  can be committed as (tackle, dive tackle, broken, whiff, gang) by the tackler's approach from behind (|bearing| 120-180
 *  off the carrier's facing, in 30-degree bands, each side) and the carrier's speed (m/s bands), the captures filmed there
 *  - the sim's first tier (Tackle.cpp clipsFor) wants one within Tune::tkAngTol deg and 3 m/s. */
struct CapCell {
  int kind, sub;
  const char* name;
  double angLo, angHi;  // |bearing| band (deg)
  double vLo, vHi;      // carrier m/s band
  int n = 0;            // captures filmed in the band
  int nTier0 = 0;       // captures a meeting in the band's middle would take at tier 0 (within tkAngTol and 3 m/s)
};
inline std::vector<CapCell> trailingCoverage() {
  struct K {
    int kind, sub;
    const char* name;
  };
  const K kinds[] = {{tkcap::Tackle, -1, "tackle (any)"}, {tkcap::Tackle, 5, "dive tackle"}, {tkcap::Broken, -1, "broken"}, {tkcap::Whiff, -1, "whiff"}, {tkcap::Gang, -1, "gang"}};
  const double angs[][2] = {{120, 150}, {150, 180}};
  const double vs[][2] = {{0, 3}, {3, 6}, {6, 9}, {9, 12}};
  std::vector<CapCell> out;
  for (const K& k : kinds)
    for (const auto& a : angs)
      for (const auto& v : vs) {
        CapCell c{k.kind, k.sub, k.name, a[0], a[1], v[0], v[1]};
        const double midA = (a[0] + a[1]) / 2, midV = (v[0] + v[1]) / 2;
        for (int i = 0; i < tkcap::kNumCaps; i++) {
          const tkcap::Cap& cp = tkcap::kCaps[i];
          if (cp.kind != k.kind || (k.sub >= 0 && cp.sub != k.sub)) continue;
          if (!cp.t.asset || !*cp.t.asset || cp.t.pathN <= 0) continue;
          const double aa = std::fabs(std::remainder(static_cast<double>(cp.appAng), 360.0));
          const bool whiff = cp.kind == tkcap::Whiff;
          const double cv = cp.c.asset && *cp.c.asset ? cp.c.speed : -1;
          if (whiff || (aa >= a[0] && aa <= a[1] && (cv < 0 || (cv >= v[0] && cv < v[1])))) c.n++;
          // (tier 0 for a meeting at the band's middle: the angle within tkAngTol of it, the speed within 3 m/s - a whiff's
          // angle is not read, Tackle.cpp clipsFor)
          if (whiff || (std::fabs(aa - midA) <= tune().tkAngTol && (cv < 0 || std::fabs(cv - midV) <= 3.0))) c.nTier0++;
        }
        out.push_back(c);
      }
  return out;
}

// ================================================================== the ratings tables (item 2; D4)
// For each rating that should decide something, the same plays (the same seeds, the same calls) are run with the men it
// belongs to set to each level and everything else as the league has it; the outcome is tallied per level. "Monotonic within
// noise": no step from one level to the next goes the wrong way by more than 2 standard errors of the difference, and the
// top level beats the bottom by more than 2 of them (it matters, and in the right direction).
struct RatingRow {
  double level = 0;
  double n = 0;     // trials counted
  double sum = 0;   // outcome total (a rate: hits; a mean: the values)
  double sum2 = 0;
  double mean() const { return n > 0 ? sum / n : 0; }
  double se() const {
    if (n < 2) return 0;
    const double m = mean();
    return std::sqrt((std::max)(0.0, sum2 / n - m * m) / n);
  }
  void add(double v) {
    n++;
    sum += v;
    sum2 += v * v;
  }
};
struct RatingTable {
  std::string name, rating, outcome, unit;
  int dir = 1;  // +1: the outcome should rise with the rating, -1 fall
  std::vector<RatingRow> rows;
  // the verdict
  bool monotonic = true, matters = true;
  std::string why;
  void judge() {
    monotonic = matters = true;
    why.clear();
    for (size_t i = 1; i < rows.size(); i++) {
      const double d = (rows[i].mean() - rows[i - 1].mean()) * dir;
      const double se = std::sqrt(rows[i].se() * rows[i].se() + rows[i - 1].se() * rows[i - 1].se());
      if (d < -2 * se - 1e-12) {
        monotonic = false;
        char b[160];
        std::snprintf(b, sizeof b, "%s %.0f -> %.0f goes the wrong way: %.4f -> %.4f (2 SE %.4f); ", outcome.c_str(), rows[i - 1].level, rows[i].level, rows[i - 1].mean(), rows[i].mean(), 2 * se);
        why += b;
      }
    }
    if (rows.size() >= 2) {
      const RatingRow &lo = rows.front(), &hi = rows.back();
      const double d = (hi.mean() - lo.mean()) * dir;
      const double se = std::sqrt(hi.se() * hi.se() + lo.se() * lo.se());
      if (!(d > 2 * se)) {
        matters = false;
        char b[160];
        std::snprintf(b, sizeof b, "%.0f against %.0f: %.4f vs %.4f, not 2 SE apart (%.4f); ", hi.level, lo.level, hi.mean(), lo.mean(), 2 * se);
        why += b;
      }
    }
  }
};

struct RatingSetup {
  const char* name;
  const char* rating;
  const char* outcome;
  const char* unit;
  int dir;
  bool offSide;                      // the rating is set on the offense (else the defense)
  std::vector<Pos> poss;
  std::vector<double Ratings::*> fields;
  std::vector<std::pair<const char*, const char*>> plays;  // (offense play, defense call), cycled
  // the outcome of one play: false = not counted (o comes in holding what `each` left in it: -1e9 if nothing; -1 with no `each`)
  std::function<bool(PlaySim&, const PlayResult&, double&)> measure;
  std::function<void(const PlaySim&, double&)> each;  // (optional) after every step: a per-step outcome into the play's value
  int repK = 1;  // x the plays a level (an outcome only some plays have: the deep throws)
  bool userQb = false;  // a human quarterback who never throws (the routes run out)
};

inline std::vector<RatingSetup> ratingSetups() {
  std::vector<RatingSetup> v;
  const std::vector<std::pair<const char*, const char*>> drop = {{"dbl_curls", "nk_c3"}, {"trips_flood", "base_c3"}, {"dbl_mesh", "nk_c1"}, {"trips_dagger", "base_c2"}};
  const std::vector<std::pair<const char*, const char*>> deep = {{"trips_4verts", "nk_c3"}, {"trips_dagger", "base_c1"}, {"dbl_curls", "base_c2"}, {"trips_flood", "nk_c1"},
                                                                  {"dbl_slants", "nk_c3"}, {"dbl_mesh", "base_c3"}};
  const std::vector<std::pair<const char*, const char*>> verts = {{"trips_4verts", "nk_c1"}, {"trips_4verts", "base_c1"}, {"trips_4verts", "nk_c0"}};
  const std::vector<std::pair<const char*, const char*>> deepOnly = {{"trips_4verts", "nk_c3"}, {"trips_4verts", "base_c2"}, {"trips_4verts", "nk_c1"}, {"trips_dagger", "base_c3"}};
  const std::vector<std::pair<const char*, const char*>> runs = {{"dbl_iz", "base_c3"}, {"i_iso", "base_c1"}, {"dbl_iz", "nk_c3"}};
  auto dropback = [](PlaySim& s, const PlayResult& r) { return r.winPlay && (r.kind == PlayKind::Pass || r.kind == PlayKind::Sack || r.kind == PlayKind::Scramble) && !s.isReturn(); };
  v.push_back(RatingSetup{"Pass block -> pressure", "pass block (OL)", "pressure rate", "share of dropbacks", -1, true, {Pos::OT, Pos::OG, Pos::C}, {&Ratings::passBlock}, drop,
                          [=](PlaySim& s, const PlayResult& r, double& o) {
                            if (!dropback(s, r)) return false;
                            o = r.pressured ? 1 : 0;
                            return true;
                          }});
  v.push_back(RatingSetup{"Pass rush -> pressure", "pass rush (DL)", "pressure rate", "share of dropbacks", 1, false, {Pos::DE, Pos::DT}, {&Ratings::passRush}, drop,
                          [=](PlaySim& s, const PlayResult& r, double& o) {
                            if (!dropback(s, r)) return false;
                            o = r.pressured ? 1 : 0;
                            return true;
                          }});
  v.push_back(RatingSetup{"Pass rush -> sacks", "pass rush (DL)", "sack rate", "share of dropbacks", 1, false, {Pos::DE, Pos::DT}, {&Ratings::passRush}, drop,
                          [=](PlaySim& s, const PlayResult& r, double& o) {
                            if (!dropback(s, r)) return false;
                            o = r.kind == PlayKind::Sack ? 1 : 0;
                            return true;
                          }});
  // (separation on a go route against man coverage, 1.8 s into the play with the ball not yet thrown: every snap counts, not
  // only the targets - who the quarterback throws to depends on who is open, which is the thing measured)
  // (separation as the distance to the nearest defender at 1.8 s ranked 2.00 / 1.46 / 1.53 yd at 40 / 70 / 99: an off
  // corner keeps his cushion on a slow man, so the slow man looked "open" - 8 yd short of the corner. Getting on top of
  // him is what speed buys on a go route: how far past the nearest defender he is, downfield, with the ball still held
  // (a human quarterback who never throws))
  v.push_back(RatingSetup{"Speed -> getting on top", "speed (WR)", "X and Z on go routes against man, yd past the nearest defender downfield at 2.6 s", "yd", 1, true, {Pos::WR}, {&Ratings::speed}, verts,
                          [=](PlaySim&, const PlayResult&, double& o) { return o > -1e8; },
                          [](const PlaySim& s, double& o) {
                            if (o > -1e8 || s.t < 2.6 - 1e-9 || s.passThrown) return;
                            double sum = 0;
                            int n = 0;
                            for (const char* role : {"X", "Z"}) {
                              const Ent* w = s.offRole(role);
                              if (!w || w->state != EntState::Route) continue;
                              const Ent* nd = nullptr;
                              for (const Ent* d : s.def)
                                if (!nd || dist(d->pos, w->pos) < dist(nd->pos, w->pos)) nd = d;
                              if (nd) sum += w->pos.x - nd->pos.x, n++;
                            }
                            if (n) o = sum / n;
                          }});
  v.back().userQb = true;
  v.push_back(RatingSetup{"Catching -> contested catches", "catching + catch in traffic (WR, TE)", "catch rate, a defender within 1.5 yd at the arrival", "share", 1, true, {Pos::WR, Pos::TE},
                          {&Ratings::catching, &Ratings::catchInTraffic}, deep,
                          [=](PlaySim&, const PlayResult& r, double& o) {
                            if (r.kind != PlayKind::Pass || r.thrownAway || r.arriveSep < 0 || r.arriveSep > 1.5 || r.fcFate0 == 0 || r.fcFate0 == 5) return false;
                            if (!r.target || (r.target->pos != Pos::WR && r.target->pos != Pos::TE)) return false;
                            o = r.complete ? 1 : 0;
                            return true;
                          }});
  v.push_back(RatingSetup{"Tackling -> broken tackles", "tackling (all defenders)", "broken or missed tackles a carry", "per carry", -1, false, {Pos::DE, Pos::DT, Pos::LB, Pos::CB, Pos::S},
                          {&Ratings::tackling}, runs,
                          [=](PlaySim& s, const PlayResult& r, double& o) {
                            if (r.kind != PlayKind::Run || s.passThrown) return false;
                            o = r.brokenTackles;
                            return true;
                          }});
  v.push_back(RatingSetup{"Break tackle -> broken tackles", "break tackle + elusiveness (RB)", "broken or missed tackles a carry", "per carry", 1, true, {Pos::RB},
                          {&Ratings::breakTackle, &Ratings::elusiveness}, runs,
                          [=](PlaySim& s, const PlayResult& r, double& o) {
                            if (r.kind != PlayKind::Run || s.passThrown) return false;
                            o = r.brokenTackles;
                            return true;
                          }});
  for (int band = 0; band < 3; band++) {
    static const char* nm[] = {"Accuracy -> completion, 0-9 air yd", "Accuracy -> completion, 10-19 air yd", "Accuracy -> completion, 20+ air yd"};
    v.push_back(RatingSetup{nm[band], "short / mid / deep accuracy (QB)", band == 0 ? "completion, 0-9 air yd" : band == 1 ? "completion, 10-19 air yd" : "completion, 20+ air yd", "share", 1, true,
                            {Pos::QB}, {&Ratings::accShort, &Ratings::accMid, &Ratings::accDeep}, band == 2 ? deepOnly : deep,
                            [=](PlaySim&, const PlayResult& r, double& o) {
                              if (r.kind != PlayKind::Pass || r.thrownAway || !r.targetSpotY) return false;
                              const int b = r.airYards < 10 ? 0 : r.airYards < 20 ? 1 : 2;
                              if (b != band) return false;
                              o = r.complete ? 1 : 0;
                              return true;
                            },
                            nullptr, band == 0 ? 1 : band == 1 ? 3 : 4});
  }
  v.push_back(RatingSetup{"Awareness -> reaction to the throw", "awareness + play recognition (LB, CB, S)", "a zone defender's first move to the ball after the release", "s", -1, false,
                          {Pos::LB, Pos::CB, Pos::S}, {&Ratings::awareness, &Ratings::playRec}, drop,
                          [](PlaySim& s, const PlayResult&, double& o) {
                            // (the per-step part below stores the mean break of this play's zone defenders in the sim's spare
                            // slot: ratingsBreak)
                            (void)s;
                            o = 0;
                            return false;
                          }});
  return v;
}

/** The zone defenders' break on the ball: for each Zone defender at the release, the first step after it on which he runs at
 *  the ball's landing spot (within 30 deg, over 2 yd/s, and turned to it by 30 deg more than at the release); s after the
 *  release. The play's mean, -1 when nobody broke. */
struct BreakWatch {
  double rel = -1;
  std::map<const Ent*, double> base;  // (his heading's angle off the landing at the release)
  std::map<const Ent*, double> brk;
  void step(const PlaySim& s) {
    if (!s.passThrown || s.ball.mode != BallMode::Air) return;
    if (rel < 0) {
      rel = s.t;
      const V2 land = s.ballLanding();
      for (const Ent* e : s.def)
        if (e->state == EntState::Zone) base[e] = angTo(e, land);
      return;
    }
    const V2 land = s.ballLanding();
    for (auto& kv : base) {
      if (brk.count(kv.first)) continue;
      const Ent* e = kv.first;
      const double a = angTo(e, land);
      if (a < 30 && e->speed() > 2 && a < kv.second - 30) brk[e] = s.t - rel;
    }
  }
  static double angTo(const Ent* e, const V2& at) {
    if (e->speed() < 0.3) return 180;
    const double a = std::fabs(std::remainder(angleOf(sub(at, e->pos)) - angleOf(e->vel), 2 * kPi)) * 180 / kPi;
    return a;
  }
  double mean() const {
    if (brk.empty()) return -1;
    double s = 0;
    for (auto& kv : brk) s += kv.second;
    return s / static_cast<double>(brk.size());
  }
};

inline std::vector<RatingTable> ratingTables(int reps, const std::vector<double>& levels, bool verbose) {
  std::vector<RatingTable> out;
  std::vector<RatingSetup> setups = ratingSetups();
  for (const RatingSetup& su : setups) {
    RatingTable tb;
    tb.name = su.name, tb.rating = su.rating, tb.outcome = su.outcome, tb.unit = su.unit, tb.dir = su.dir;
    const bool reaction = std::string(su.name).find("Awareness") == 0;
    for (double lv : levels) {
      League L = createLeague(2027);
      RatingRow row;
      row.level = lv;
      Rng rng(4049);
      for (int k = 0; k < reps * su.repK; k++) {
        Team* off = L[static_cast<size_t>(k % 32)].get();
        Team* def = L[static_cast<size_t>((k * 5 + 11) % 32)].get();
        // (the same men every level: the team's rating set on every man at those positions, abilities as the league has them)
        for (auto& p : (su.offSide ? off : def)->roster)
          for (Pos q : su.poss)
            if (p->pos == q)
              for (auto f : su.fields) p->r.*f = lv;
        const auto& pp = su.plays[static_cast<size_t>(k) % su.plays.size()];
        PlayConfig cfg = scrim(off, def, pp.first, pp.second, rng, 25 + (k % 5) * 10, k % 2 == 1);
        if (su.userQb) cfg.userSide = Side::Off;
        PlaySim s(cfg);
        BreakWatch bw;
        double o = su.each ? -1e9 : -1;
        if (reaction) s.onStep = [&](const PlaySim& x) { bw.step(x); };
        else if (su.each) s.onStep = [&](const PlaySim& x) { su.each(x, o); };
        const PlayResult& r = s.runToEnd();
        if (reaction) {
          const double m = bw.mean();
          if (m >= 0) row.add(m);
        } else if (su.measure(s, r, o)) {
          row.add(o);
        }
      }
      tb.rows.push_back(row);
      if (verbose) std::printf("    %-40s %3.0f: n %5.0f  %.4f (SE %.4f)\n", su.name, lv, row.n, row.mean(), row.se());
    }
    tb.judge();
    out.push_back(tb);
  }
  return out;
}

// ================================================================== the tests
inline void tLegacy(const char* name, bool expectFail, std::function<void()> fn) {
  t(name, [name, expectFail, fn] {
    lastVerdict().clear();
    lastWhy().clear();
    try {
      fn();
    } catch (const std::exception& e) {
      if (!expectFail) {
        lastVerdict() = "FAIL";
        lastWhy() = e.what();
        throw;
      }
      lastVerdict() = "XFAIL";
      lastWhy() = e.what();
      std::printf("       XFAIL (a finding, kept failing on purpose): %s\n", e.what());
      return;
    }
    lastVerdict() = expectFail ? "XPASS" : "pass";
    if (expectFail) std::printf("       XPASS: this passes now - take its expected-fail mark off (Tools/SimTestsLegacy.h)\n");
    (void)name;
  });
}

inline void registerLegacyTests() {
  // ---------------------------------------------------------------- #1 animation decides the outcome
  // EXPECTED FAIL (2026-12-10, a finding, on the merged defaults): 14 games, 1422 contacts, 3 made with the bodies 0.9-1.4 yd
  // apart. Every one a meeting committed again one step before its contact (Tackle.cpp tackleStep: a man off his line) with
  // the tackler about a yard off his committed place - committed "in reach" (n0 <= 1) wherever he stood. 0 of ~1430 with
  // every 2026-12-10 default off (1 before the step's motion); 1-4 with any one of them on or off: the games differ, the
  // defect is the late re-commit's, not one feature's
  tLegacy("legacy #1: no tackle without the bodies meeting - at every contact the two are within the reach its kind of tackle has", true, [] {
    // the body-to-body gap (centres less both radii) on the step the sim makes the contact: a tackle on his feet within
    // Tune::tackleReach (+ the hit stick's 0.6 / the cut's 0.4 when one is on), a blocked man's arm within reach + 0.1, a dive
    // from just out of reach (+ 1.1: the dive covers it) - the reach the sim commits on, give or take the one step the two
    // moved apart since (their speed apart x a step, + 1 cm)
    int n = 0, over = 0, pastRaw = 0;
    std::map<std::string, std::vector<double>> gaps;
    std::string worst;
    double worstX = -9;
    games(14, 4101, [&](const PlaySim& s, bool) {
      for (const PlaySim::TackleCommit& k : s.tks) {
        if (!k.tkDone || k.tkFate == 0 || k.tkFate == 2 || std::fabs(s.t - k.tkT) > 1e-9) continue;
        const Ent* c = k.tkCar;
        const Ent* d = k.tkBy;
        const double g = dist(c->pos, d->pos) - c->radius - d->radius;
        const bool qbPocket = c == s.qb && !s.passThrown && !s.scramble && s.cfg.offPlay->type != PlayType::Run;
        double reach = (qbPocket ? 0.3 : tune().tackleReach) + (d->moveOn(Move::Hit) ? 0.6 : d->moveOn(Move::Cut) ? 0.4 : 0);
        const char* kind = k.tkDive ? "dive" : k.tkArm ? "arm" : k.byP.size() > 1 ? "run" : "in reach";
        if (k.tkDive) reach += 1.1;
        if (k.tkArm) reach += 0.1;
        if (g > reach + 0.05) pastRaw++;
        reach += (std::max)(0.0, dot(sub(c->vel, d->vel), norm(sub(c->pos, d->pos)))) * SIM_DT + 0.01;
        n++;
        gaps[kind].push_back(g);
        if (g > reach) {
          over++;
          if (g - reach > worstX) worstX = g - reach, worst = std::string(kind) + " " + d->role + " on " + c->role + " gap " + fx(g, 2) + " yd, reach " + fx(reach, 2);
        }
      }
    }, nullptr);
    std::printf("       (14 games: %d contacts, body to body at the contact:", n);
    for (auto& kv : gaps) std::printf(" %s %zu p50 %.2f p99 %.2f max %.2f;", kv.first.c_str(), kv.second.size(), pct(kv.second, 0.5), pct(kv.second, 0.99), pct(kv.second, 1));
    std::printf(" past the reach %d (%d past it before the step's motion)%s%s)\n", over, pastRaw, worst.empty() ? "" : ", worst ", worst.c_str());
    check(n > 1000, "too few contacts: " + std::to_string(n));
    check(over == 0, std::to_string(over) + " of " + std::to_string(n) + " contacts made with the bodies apart (worst: " + worst + ")");
  });

  // EXPECTED FAIL (2026-12-10, a finding): 14 games, 1796 CPU meetings, none with its fate changed and no pass play changed
  // near the ball - but 9 called off in their last 0.15 s with their capture under way, every one "play over" (the carrier
  // already down under another man). 154 more called off 0.15-0.4 s out (87 the tackler blocked, 43 off the quarterback's line)
  tLegacy("legacy #1: nothing is decided after it is shown - a CPU tackle keeps its committed fate to the contact, a CPU pass's play is the release's to the ball", true, [] {
    // tackles: a meeting's fate at its first commit against the fate at its contact (a bump re-commits where, never what -
    // Tackle.cpp keepFate); a meeting called off inside the last 0.15 s before its contact for anything but the ball gone.
    // passes (no human): the play on the ball changed (fcFate / fcBy) inside Tune::freezeT before it is played - the drawn
    // catch is under way by then - and the first play's outcome against the commitment standing at the ball.
    int meet = 0, changed = 0, lateOff = 0, midOff = 0, passes = 0, lateRev = 0, outWrong = 0;
    std::map<std::string, int> lateWhy;
    std::map<size_t, int> first, prev;
    int lastFate = -1;
    const Ent* lastBy = nullptr;
    int lastCommits = 0;
    games(14, 4102, [&](const PlaySim& s, bool fresh) {
      if (fresh) first.clear(), prev.clear(), lastFate = -1, lastBy = nullptr, lastCommits = 0;
      if (humanIn(s)) return;
      for (size_t i = 0; i < s.tks.size(); i++) {
        const PlaySim::TackleCommit& k = s.tks[i];
        if (!first.count(i)) first[i] = k.tkFate, meet++;
        if (k.tkDone && k.tkFate != 0 && std::fabs(s.t - k.tkT) < 1e-9) {
          // (1 -> 4 / 4 -> 1 at the contact is the quarterback's own throw inside the window: his decision, not a re-roll)
          const int f0 = first[i], f1 = k.tkFate;
          if (f0 != f1 && !((f0 == 1 && f1 == 4) || (f0 == 4 && f1 == 1))) changed++;
        }
        // (called off on this step: how long before its contact - the sim keeps a meeting inside its last 0.15 s, Tackle.cpp
        // kLateBlock; a drawn tackle's run-in starts up to 0.6 s out, Game/TacklePlan)
        if (k.tkFate == 0 && prev.count(i) && prev[i] != 0 && k.tkWhy.find("ball gone") == std::string::npos) {
          const double lead = k.tkT - s.t;
          if (lead < 0.15 + 1e-9) lateOff++, lateWhy[k.tkWhy]++;
          else if (lead < 0.4) midOff++, lateWhy["0.15-0.4 s out: " + k.tkWhy]++;
        }
        prev[i] = k.tkFate;
      }
      const Ball& b = s.ball;
      if (b.fcCommits > lastCommits && lastCommits > 0 && (b.fcFate != lastFate || b.fcBy != lastBy) && !b.fcDone && b.fcT - s.t < tune().freezeT - 1e-9) {
        lateRev++;
        lateWhy["pass: " + b.fcWhy.substr(0, b.fcWhy.find(':'))]++;
      }
      lastCommits = b.fcCommits, lastFate = b.fcFate, lastBy = b.fcBy;
    }, [&](const PlaySim& s, const PlayResult& r) {
      if (humanIn(s) || r.fcFate0 == 0) return;
      passes++;
      if (s.ball.fcDone && s.ball.fcOut != s.ball.fcFate) outWrong++;
    });
    std::printf("       (14 games: %d CPU meetings, %d with the fate changed by the contact, %d called off in the last 0.15 s, %d 0.15-0.4 s out; %d CPU passes, %d plays changed inside %.2f s of the ball, %d first plays not as committed:",
                meet, changed, lateOff, midOff, passes, lateRev, tune().freezeT, outWrong);
    for (auto& kv : lateWhy) std::printf(" [%s] %d", kv.first.c_str(), kv.second);
    std::printf(")\n");
    check(meet > 1000 && passes > 500, "too few meetings / passes");
    check(changed == 0, std::to_string(changed) + " CPU meetings came to the contact with another fate than committed");
    check(lateOff == 0, std::to_string(lateOff) + " CPU meetings called off in their last 0.15 s (their capture already under way)");
    check(lateRev == 0, std::to_string(lateRev) + " CPU passes whose play on the ball changed inside " + fx(tune().freezeT) + " s of it");
    check(outWrong == 0, std::to_string(outWrong) + " CPU passes whose first play was not the commitment standing at the ball");
  });

  // (passes since the merged defaults of 2026-12-11, the mark lifted; the finding it was marked for, cause never traced:)
  // 2026-12-10: 10 games, 212307 carrier steps on his feet; 1 pulled - the RB carrier 0.61 yd in
  // one step (36.4 yd/s, top 10.4) toward the RE in a block scene at 1.63 s of gun_trey__trap (seed 4103). Cause not traced
  tLegacy("legacy #1: the carrier is never pulled into a tackle or a block - on his feet he moves no faster than his legs toward anyone", false, [] {
    // every step of a ball carrier on his feet and his own (not in a tackle's capture, not laid out, not engaged): his
    // displacement toward each defender within 3 yd is no more than his top speed allows; a body can push him away, never
    // pull him in. And his whole step: no faster than his top speed + a collision's give (1.5 x).
    long steps = 0, pulled = 0, fast = 0;
    double worstPull = 0, worstFast = 0;
    std::string pullWho;
    const Ent* lastC = nullptr;
    V2 lastP{0, 0};
    double lastT = -1;
    unsigned long long lastSerial = 0;
    games(10, 4103, [&](const PlaySim& s, bool fresh) {
      const Ent* c = s.ball.mode == BallMode::Held ? s.ball.holder : nullptr;
      const bool own = c && c->capIdx < 0 && c->diveCap < 0 && c->cdCap < 0 && c->state != EntState::Down && !c->engaged && c->engagedBy.empty() && c->looseDiveT < 0;
      if (!fresh && own && c == lastC && s.serial == lastSerial && std::fabs(s.t - lastT - SIM_DT) < 1e-9) {
        const V2 dp = sub(c->pos, lastP);
        steps++;
        const double lim = c->vmax * SIM_DT;
        for (const Ent* d : s.ents) {
          if (d->side == c->side || dist(d->pos, c->pos) > 3) continue;
          const V2 to = norm(sub(d->pos, lastP));
          const double toward = dot(dp, to);
          if (toward > lim + 1e-4) {
            pulled++;
            if (toward / SIM_DT > worstPull) {
              worstPull = toward / SIM_DT;
              std::string evs;
              for (const PlayEvent& ev : s.events)
                if (std::fabs(ev.t - s.t) < 1e-9) evs += " " + ev.type;
              pullWho = c->role + " " + entStateName(c->state) + " toward " + d->role + " (" + entStateName(d->state) + (d->capIdx >= 0 ? ", in a tackle capture" : "") +
                        (d->bkIdx >= 0 ? ", in a block scene" : "") + ") at " + fx(s.t, 2) + " s of " + s.cfg.offPlay->id + ", step " + fx(len(dp) / SIM_DT) + " yd/s, top " + fx(c->vmax) +
                        (evs.empty() ? "" : ", events:" + evs);
            }
            break;
          }
        }
        if (len(dp) > 1.5 * lim + 1e-4) fast++, worstFast = (std::max)(worstFast, len(dp) / SIM_DT / c->vmax);
      }
      lastC = own ? c : nullptr;
      lastP = c ? c->pos : V2{0, 0};
      lastT = s.t;
      lastSerial = s.serial;
    }, nullptr);
    std::printf("       (10 games: %ld carrier steps on his feet; pulled toward a defender faster than his legs %ld (worst %.2f yd/s%s%s); a step past 1.5 x his top speed %ld (worst %.2f x))\n", steps, pulled,
                worstPull, pullWho.empty() ? "" : ": ", pullWho.c_str(), fast, worstFast);
    check(steps > 20000, "too few carrier steps: " + std::to_string(steps));
    check(pulled == 0, std::to_string(pulled) + " carrier steps pulled toward a defender faster than his legs (worst " + fx(worstPull) + " yd/s: " + pullWho + ")");
    check(fast == 0, std::to_string(fast) + " carrier steps past 1.5 x his top speed");
  });

  // ---------------------------------------------------------------- #2 unexplained drops
  tLegacy("legacy #2: no unexplained drop - every CPU drop was committed at the release with its odds, and a defender at the ball does not make most balls drops", false, [] {
    int drops = 0, dropNoOdds = 0, dropNotRel = 0, cont = 0, contDrop = 0, contCatch = 0, open = 0, openDrop = 0;
    games(14, 4104, nullptr, [&](const PlaySim& s, const PlayResult& r) {
      if (humanIn(s) || r.fcFate0 == 0 || r.thrownAway) return;
      const Ball& b = s.ball;
      if (r.fcOut == 2) {
        drops++;
        if (b.fateP < 0) dropNoOdds++;
        if (r.fcFate0 != 2 && r.fcRev == 0) dropNotRel++;
      }
      if (r.fcOut == 1 || r.fcOut == 2) {
        const bool contested = r.arriveSep >= 0 && r.arriveSep < 1.0;
        if (contested) cont++, contDrop += r.fcOut == 2, contCatch += r.fcOut == 1;
        if (r.arriveSep >= 3.0) open++, openDrop += r.fcOut == 2;
      }
    });
    std::printf("       (14 games: %d drops - %d without their odds, %d not the release's; balls in his hands with a defender within 1 yd: %d, dropped %d (%.1f%%); open by 3+ yd: %d, dropped %d (%.1f%%))\n", drops,
                dropNoOdds, dropNotRel, cont, contDrop, 100.0 * contDrop / (std::max)(1, cont), open, openDrop, 100.0 * openDrop / (std::max)(1, open));
    check(drops > 20, "too few drops to judge: " + std::to_string(drops));
    check(dropNoOdds == 0, std::to_string(dropNoOdds) + " drops with no stored odds");
    check(dropNotRel == 0, std::to_string(dropNotRel) + " drops not committed at the release and never revised");
    // ("the smallest contact almost always causes the drop": with a defender at the ball, most balls that reach the hands
    // are still caught)
    check(cont > 50 && contDrop * 2 < cont, "contested balls in his hands dropped " + std::to_string(contDrop) + " of " + std::to_string(cont));
  });

  // ---------------------------------------------------------------- #3 blocking logic
  // EXPECTED FAIL (2026-12-10, a finding): 14 games, 969 dropbacks; 1 of 4008 named rushers free at the quarterback unblocked
  // (a WLB named to the C on gun_trey__hilo v nk_over__will3: the C ended in pass block on nobody, no stunt), and 1 of 3174
  // rushers on outnumbered dropbacks free unblocked
  tLegacy("legacy #3: the protection picks up its men - a rusher given a blocker at the snap is blocked, and none comes free when the blockers outnumber the rush", true, [] {
    // every dropback that is not a screen, in its win window (the first 2.5 s, the ball in the quarterback's hands):
    // a rusher the protection named a blocker for at the snap (Ent::snapTarget) who was never blocked by anyone and got to
    // the quarterback free (within 2.5 yd, Ent::wrFree); and on dropbacks with more pass blockers than rushers, every rusher
    // who came free unblocked
    int plays = 0, outnumbered = 0, assigned = 0, assignedFree = 0, freeOut = 0, rushOut = 0;
    std::map<std::string, int> roles;
    std::map<const Ent*, const Ent*> named;
    std::string seen;
    games(14, 4105, [&](const PlaySim& s, bool fresh) {
      if (fresh) named.clear();
      if (named.empty() && s.t > 0)
        for (const Ent* b : s.off)
          if (b->snapTarget && b->state == EntState::PassBlock) named[b->snapTarget] = b;
    }, [&](const PlaySim& s, const PlayResult& r) {
      if (!r.winPlay || s.isReturn() || humanIn(s)) return;
      plays++;
      int R = 0, B = 0;
      for (const PlayResult::WinRep& w : r.winReps) (w.rusher ? R : B)++;
      const bool outnum = B > R;
      outnumbered += outnum;
      for (const Ent* d : s.def) {
        if (!d->wrIn) continue;
        const bool isNamed = named.count(d) > 0;
        if (isNamed) assigned++;
        const bool freeUnblocked = d->wrFree && !d->wrEng;
        if (isNamed && freeUnblocked) {
          assignedFree++, roles[d->role]++;
          const Ent* b = named[d];
          if (seen.size() < 400)
            seen += " [" + d->role + " named to " + b->role + " (" + s.cfg.offPlay->id + " v " + s.cfg.defCall->id + "): " + b->role + " ended " + entStateName(b->state) +
                    (b->engaged ? " on " + b->engaged->role : std::string(" on nobody")) + ", r.stunt " + std::to_string(r.stunt) + "]";
        }
        if (outnum) rushOut++, freeOut += freeUnblocked;
      }
    });
    std::printf("       (14 games: %d dropbacks, %d with more blockers than rushers; rushers named a blocker at the snap %d, of them free at the quarterback unblocked %d (%.2f%%); rushers on outnumbered dropbacks %d, free unblocked %d (%.2f%%)",
                plays, outnumbered, assigned, assignedFree, 100.0 * assignedFree / (std::max)(1, assigned), rushOut, freeOut, 100.0 * freeOut / (std::max)(1, rushOut));
    if (!roles.empty()) {
      std::printf("; named and free by role:");
      for (auto& kv : roles) std::printf(" %s %d", kv.first.c_str(), kv.second);
      std::printf(";%s", seen.c_str());
    }
    std::printf(")\n");
    check(plays > 600, "too few dropbacks: " + std::to_string(plays));
    check(assignedFree == 0, std::to_string(assignedFree) + " rushers the protection named a blocker for came free at the quarterback unblocked");
    check(freeOut == 0, std::to_string(freeOut) + " rushers came free unblocked with more blockers than rushers");
  });

  // ---------------------------------------------------------------- #4 psychic defenders
  // EXPECTED FAIL (2026-12-10, a finding): before the release, nothing psychic - of 159 snaps thrown both ways, 83 defenders
  // differed with no cue but none by 0.1 yd (at most 0.010 yd at the release, not toward either target). After it, 122 of 410 zone
  // defenders 8+ yd from both receivers broke on the ball before they could see it (p50 0.08 s after the release, body
  // 137 deg off the ball's line): reactToBall's zone break (reactT x zoneReactK) has no eyes gate - canSeeBall is only
  // asked of a man defender
  tLegacy("legacy #4: no psychic defenders - no defender moves differently for where the ball is going before it leaves the hand, nor breaks on it after before he can see it", true, [] {
    // the same snap twice (the same seed): a human quarterback presses to throw to X in one and to Z in the other at the same
    // moment. Until the release every defender must be where he is in the other (he cannot know where it is going; the
    // quarterback's eyes and shoulders are the only cue, and they turn with the wind-up). After it, a zone defender away from
    // both receivers (8 yd) who moves differently must have been able to see the ball (canSeeBall) by then in that run.
    League L = createLeague(2027);
    Rng rng(4106);
    int pairs = 0, pre = 0, post = 0, blindBreak = 0;
    std::vector<double> lead;  // (s from the release to a zone defender's first difference)
    std::vector<double> blindFace;  // (a blind breaker's body off the ball's line at his difference, deg)
    std::map<std::string, int> preWhy;
    std::string first;
    std::vector<double> toward;  // (an unexplained man at the release: yd nearer his run's target than the other run's, summed)
    int preSeen = 0;  // (unexplained and 0.1 yd+ from himself in the other run at the release)
    double unexpMax = 0;
    const char* calls[] = {"nk_c3", "base_c3", "base_c2", "nk_c1", "base_c1"};
    for (int k = 0; k < 160; k++) {
      PlayConfig cfg = scrim(L[static_cast<size_t>(k % 32)].get(), L[static_cast<size_t>((k * 5 + 11) % 32)].get(), k % 2 ? "trips_4verts" : "dbl_curls", calls[k % 5], rng, 30, k % 3 == 0);
      cfg.userSide = Side::Off;
      PlaySim A(cfg), B(cfg);
      if (A.user != A.qb || B.user != B.qb) continue;
      const double pressT = 1.3 + (k % 4) * 0.15;
      bool sent = false, ok = true, eyesDiff = false;
      double relA = -1, relB = -1;
      std::vector<size_t> unexp;
      std::map<size_t, bool> seenA, seenB, diff;
      Ent* XA = A.offRole("X");
      Ent* ZA = A.offRole("Z");
      if (!XA || !ZA) continue;
      for (int i = 0; i < 900 && A.isLive() && B.isLive(); i++) {
        if (!sent && A.t >= pressT) {
          if (A.ball.holder != A.qb || B.ball.holder != B.qb) {
            ok = false;
            break;
          }
          A.input.throwTo = "X";
          B.input.throwTo = "Z";
          sent = true;
        }
        A.step();
        B.step();
        const bool wasThrown = relA >= 0 || relB >= 0;
        if (relA < 0 && A.passThrown) relA = A.t;
        if (relB < 0 && B.passThrown) relB = B.t;
        const bool thrown = relA >= 0 || relB >= 0;
        if (thrown && !wasThrown) {
          // the unexplained ones at the release: did each move toward where his run's ball goes (X in A, Z in B)? A man who
          // knew would be nearer X in A and nearer Z in B; a man moved by something blind (a draw of the sim's) either way
          const Ent* XB = B.offRole("X");
          const Ent* ZB = B.offRole("Z");
          for (size_t j : unexp) {
            if (XB && ZB) toward.push_back((dist(B.def[j]->pos, XB->pos) - dist(A.def[j]->pos, XA->pos)) + (dist(A.def[j]->pos, ZA->pos) - dist(B.def[j]->pos, ZB->pos)));
            // (apart at the release: under 0.1 yd is not a move anyone could see - a float's worth of difference)
            const double apart = dist(A.def[j]->pos, B.def[j]->pos);
            unexpMax = (std::max)(unexpMax, apart);
            if (apart >= 0.1) preSeen++;
          }
        }
        if (!eyesDiff && sent && (A.qbLook ? A.qbLook->role : std::string()) != (B.qbLook ? B.qbLook->role : std::string())) eyesDiff = true;
        // (the men who already move differently, either side: a body near them is pushed differently - a cascade, not a read)
        std::vector<V2> moved;
        for (size_t j = 0; j < A.ents.size() && j < B.ents.size(); j++)
          if (A.ents[j]->pos.x != B.ents[j]->pos.x || A.ents[j]->pos.y != B.ents[j]->pos.y) moved.push_back(A.ents[j]->pos);
        for (size_t j = 0; j < A.def.size() && j < B.def.size(); j++) {
          const Ent* a = A.def[j];
          const Ent* b = B.def[j];
          if (A.passThrown && a->state != EntState::Down && A.canSeeBall(a)) seenA[j] = true;
          if (B.passThrown && b->state != EntState::Down && B.canSeeBall(b)) seenB[j] = true;
          if (diff.count(j) || (a->pos.x == b->pos.x && a->pos.y == b->pos.y)) continue;
          diff[j] = true;
          if (!thrown) {
            // why he moves differently: the quarterback's body (a rusher, a spy, a man within 5 yd of him), a body next to
            // him that already does (2 yd), the quarterback's eyes on his target (Tune::zoneEyes: a cue on the field) -
            // or nothing he could have seen
            bool cascade = false, recv = false;
            for (const V2& m : moved)
              if (dist(m, a->pos) > 1e-9 && dist(m, a->pos) < 2.0) cascade = true;
            // (a receiver in his area - 12 yd - who already runs differently: he reads the man, not the ball)
            for (size_t q = 0; q < A.off.size() && q < B.off.size(); q++)
              if (A.off[q] != A.qb && (A.off[q]->pos.x != B.off[q]->pos.x || A.off[q]->pos.y != B.off[q]->pos.y) && dist(A.off[q]->pos, a->pos) < 12) recv = true;
            const char* why = a->state == EntState::Rush || a->state == EntState::Spy || dist(a->pos, A.qb->pos) < 5 ? "the quarterback's body"
                              : cascade                                                                                  ? "a body next to him"
                              : recv                                                                                     ? "a receiver in his area"
                              : eyesDiff                                                                                 ? "the quarterback's eyes"
                                                                                                                         : "nothing he could see";
            preWhy[std::string(why) + " (" + entStateName(a->state) + ")"]++;
            if (std::string(why) == "nothing he could see") {
              pre++;
              unexp.push_back(j);
              if (first.empty()) first = a->role + " (" + entStateName(a->state) + ") at " + fx(A.t - pressT, 2) + " s into the wind-up";
            }
            continue;
          }
          if (a->state != EntState::Zone && b->state != EntState::Zone) continue;
          const Ent* XB = B.offRole("X");
          const Ent* ZB = B.offRole("Z");
          const double near = (std::min)((std::min)(dist(a->pos, XA->pos), dist(a->pos, ZA->pos)), (std::min)(dist(b->pos, XB->pos), dist(b->pos, ZB->pos)));
          if (near < 8) continue;
          post++;
          lead.push_back(A.t - (std::min)(relA >= 0 ? relA : 1e9, relB >= 0 ? relB : 1e9));
          if (!seenA[j] && !seenB[j]) {
            blindBreak++;
            blindFace.push_back(A.passThrown ? A.ballFacingDeg(a) : B.ballFacingDeg(b));
          }
        }
        if (relA >= 0 && relB >= 0 && A.t > (std::max)(relA, relB) + 1.5) break;
      }
      if (!ok || !sent || relA < 0 || relB < 0) continue;
      pairs++;
    }
    std::printf("       (%d snaps thrown both ways; defenders moving differently before the release, by what moved them:", pairs);
    for (auto& kv : preWhy) std::printf(" [%s] %d", kv.first.c_str(), kv.second);
    std::printf("%s%s; zone defenders 8+ yd from both receivers moving differently after it %d (p50 %.2f s after the release), %d of them before they could see the ball (body off the ball's line p50 %.0f deg))\n",
                first.empty() ? "" : "; first unexplained: ", first.c_str(), post, pct(lead, 0.5), blindBreak, pct(blindFace, 0.5));
    check(pairs > 60, "too few snaps thrown both ways: " + std::to_string(pairs));
    double tm = 0, tv = 0;
    for (double v : toward) tm += v;
    tm /= (std::max)(size_t(1), toward.size());
    for (double v : toward) tv += (v - tm) * (v - tm);
    const double tse = toward.size() > 1 ? std::sqrt(tv / (toward.size() - 1) / toward.size()) : 0;
    int towardN = 0;
    for (double v : toward) towardN += v > 0.1;
    std::printf("       (the %d unexplained at the release: apart from himself in the other run at most %.3f yd, %d of them 0.1 yd+; toward their run's target mean %+.3f yd (SE %.3f), %d of %zu nearer it by 0.1 yd+)\n",
                pre, unexpMax, preSeen, tm, tse, towardN, toward.size());
    check(toward.size() < 10 || tm <= 2 * tse + 0.05, "the defenders who moved differently before the release went toward where the ball was going: " + fx(tm, 3) + " yd (SE " + fx(tse, 3) + ")");
    check(preSeen == 0, std::to_string(preSeen) + " defenders were 0.1 yd+ from where they were in the other run at the release with nothing on the field to tell them (first: " + first + "; toward the target " + fx(tm, 2) + " yd, SE " + fx(tse, 2) + ")");
    check(blindBreak == 0, std::to_string(blindBreak) + " zone defenders away from both receivers broke on the ball before they could see it");
  });

  // ---------------------------------------------------------------- #5 tackling from behind, pursuit lock
  tLegacy("legacy #5: a faster pursuer behind the carrier runs him down - he closes, never slows without a cause, and the tackle is committed", false, [] {
    // the chase-down grid (runChase): 1-3 yd behind, straight or 1.5 yd across, 0.5-1.5 yd/s faster - each case on 8 plays
    League L = createLeague(2027);
    int cases = 0, committed = 0, slowed = 0, fastCase = 0, fastCommitted = 0;
    std::vector<double> late;
    std::string worst;
    double worstLate = 0;
    for (double gap : {1.0, 2.0, 3.0})
      for (double dv : {0.5, 1.0, 1.5})
        for (double lat : {0.0, 1.5})
          for (int k = 0; k < 8; k++) {
            const ChaseOut o = runChase(L, k + static_cast<int>(gap * 100 + dv * 10 + lat), ChaseCase{gap, dv, lat});
            if (!o.ok) continue;
            cases++;
            committed += o.committed;
            if (o.minSpeedK < 0.9) slowed++;
            // (how long it should take: the gap closed at the speed difference - the carrier fades to 0.96 of his top speed
            // with the ball, so the pursuer closes at least dv + 4 % of the carrier's)
            const double due = gap / (dv + 0.04 * o.carV) + 0.5;
            fastCase++;
            if (o.committed && o.commitT <= due + 1.0) fastCommitted++;
            if (o.committed) late.push_back(o.commitT - gap / (dv + 0.04 * o.carV));
            if (!o.committed || o.commitT > due + 1.0) {
              const double lt = o.committed ? o.commitT - due : 99;
              if (lt > worstLate) worstLate = lt, worst = "gap " + fx(gap, 1) + " dv " + fx(dv, 1) + " lat " + fx(lat, 1) + ": " + (o.committed ? "committed at " + fx(o.commitT) + " s" : "never (" + o.end + ")");
            }
          }
    std::printf("       (%d chases: committed %d, within the gap's time + 1 s %d of %d, the pursuer slowed under 0.9 of his top speed before it %d; commit vs the gap's closing time p50 %+.2f p90 %+.2f s%s%s)\n", cases, committed,
                fastCommitted, fastCase, slowed, pct(late, 0.5), pct(late, 0.9), worst.empty() ? "" : "; worst: ", worst.c_str());
    check(cases >= 100, "too few chases set up: " + std::to_string(cases));
    check(committed == cases, std::to_string(cases - committed) + " of " + std::to_string(cases) + " faster pursuers never had a tackle committed (worst: " + worst + ")");
    check(fastCommitted == fastCase, std::to_string(fastCase - fastCommitted) + " chases committed more than 1 s after the gap's closing time (worst: " + worst + ")");
    check(slowed == 0, std::to_string(slowed) + " pursuers slowed under 0.9 of their top speed before the commit");
  });

  // ---------------------------------------------------------------- #6 clipping
  // EXPECTED FAIL (2026-12-10, a finding): 8 games, 263821 steps; men on their feet overlapping past half a body on 3059
  // steps, 222 episodes: a beaten blocker and the man going by him 178, a committed tackle and a third 22, a man in a block
  // and a third 11, two free men 11; the worst a C and an RDT 0.99 yd into each other (a beaten blocker slipping by: collide()'s exceptions let them through)
  tLegacy("legacy #6: no two men on their feet pass through each other", true, [] {
    // every step: two men on their feet (not in a capture, a dive or a block scene, not blocking each other, not the two of
    // one committed tackle) overlapping by more than half the smaller body's radius
    long steps = 0, deep = 0;
    double worst = 0;
    std::string worstWho;
    std::map<std::string, bool> episodes;
    std::map<std::string, int> whyN;
    games(8, 4107, [&](const PlaySim& s, bool) {
      steps++;
      auto standing = [&](const Ent* e) {
        return e->capIdx < 0 && e->diveCap < 0 && e->cdCap < 0 && e->looseDiveT < 0 && e->state != EntState::Down && !(e->pancaked && e->stun > 0) && e->bkIdx < 0;
      };
      for (size_t i = 0; i < s.ents.size(); i++) {
        const Ent* a = s.ents[i];
        if (!standing(a)) continue;
        for (size_t j = i + 1; j < s.ents.size(); j++) {
          const Ent* b = s.ents[j];
          if (!standing(b) || a->engaged == b || b->engaged == a) continue;
          bool pair = false;
          for (const PlaySim::TackleCommit& k : s.tks)
            if (!k.tkDone && k.tkFate != 0 && ((k.tkBy == a || k.tkAssist == a || k.tkCar == a) && (k.tkBy == b || k.tkAssist == b || k.tkCar == b))) pair = true;
          if (pair) continue;
          const double ov = a->radius + b->radius - dist(a->pos, b->pos);
          if (ov > 0.5 * (std::min)(a->radius, b->radius)) {
            deep++;
            // (what let them through: collide()'s own exceptions, as far as they can be read from outside)
            auto slip = [](const Ent* x, const Ent* y) { return x->slipT > 0 && std::find(x->beatBy.begin(), x->beatBy.end(), y) != x->beatBy.end(); };
            auto inTk = [&](const Ent* x) {
              for (const PlaySim::TackleCommit& k : s.tks)
                if (!k.tkDone && k.tkFate != 0 && (k.tkBy == x || k.tkAssist == x || k.tkCar == x)) return true;
              return false;
            };
            auto passMan = [&](const Ent* x) { return s.ball.mode == BallMode::Air && ((x == s.ball.fcBy && !s.ball.fcDone) || (x == s.ball.fc2By && !s.ball.fc2Done)); };
            const char* why = slip(a, b) || slip(b, a) ? "a beaten blocker and the man going by him" : inTk(a) || inTk(b) ? "a man in a committed tackle and a third"
                              : passMan(a) || passMan(b) ? "the man a pass's play is committed to" : a->engaged || b->engaged || !a->engagedBy.empty() || !b->engagedBy.empty() ? "a man in a block and a third"
                              : "two free men";
            const std::string key = std::to_string(s.serial) + ":" + a->role + "/" + b->role;
            if (!episodes.count(key)) episodes[key] = true, whyN[why]++;
            if (ov > worst) worst = ov, worstWho = a->role + " / " + b->role + " " + fx(ov, 2) + " yd at " + fx(s.t, 2) + " s (" + why + ")";
          }
        }
      }
    }, nullptr);
    std::printf("       (8 games: %ld steps; two men on their feet overlapping past half a body's radius on %ld steps, %zu times (a pair on a play), by what let them:", steps, deep, episodes.size());
    for (auto& kv : whyN) std::printf(" [%s] %d", kv.first.c_str(), kv.second);
    std::printf("%s%s)\n", worstWho.empty() ? "" : "; worst ", worstWho.c_str());
    check(steps > 50000, "too few steps");
    check(deep == 0, std::to_string(deep) + " overlaps past half a body (worst " + worstWho + ")");
  });

  // ---------------------------------------------------------------- #8 CPU quarterbacks too accurate
  tLegacy("legacy #8: CPU quarterbacks are not too accurate - completion over all and by air yards inside the NFL's bands (Tools/Realism/rubric.json)", false, [] {
    // rubric.json's bands (Sharp Football 2024 for the whole; NGS 2024 by air-yard band), widened by 2.5 standard errors of
    // these games' own count
    double att = 0, comp = 0, a[3] = {0, 0, 0}, c[3] = {0, 0, 0};
    games(24, 4108, nullptr, [&](const PlaySim& s, const PlayResult& r) {
      if (s.isReturn() || r.kind != PlayKind::Pass) return;
      // (the box score's attempts count a throwaway; the air-yard bands are the passes thrown to a man)
      att++, comp += r.complete;
      if (r.thrownAway || !r.targetSpotY) return;
      const int b = r.airYards < 10 ? 0 : r.airYards < 20 ? 1 : 2;
      a[b]++, c[b] += r.complete;
    });
    struct Band {
      const char* nm;
      double n, k, lo, hi;
    };
    const Band bands[] = {{"all", att, comp, 63.5, 66.5}, {"0-9", a[0], c[0], 71, 77}, {"10-19", a[1], c[1], 53, 61}, {"20+", a[2], c[2], 33, 41}};
    std::printf("      ");
    std::string bad;
    for (const Band& b : bands) {
      const double p = 100 * b.k / (std::max)(1.0, b.n);
      const double se = 100 * std::sqrt((std::max)(1e-9, p / 100 * (1 - p / 100)) / (std::max)(1.0, b.n));
      std::printf(" %s %.1f%% of %.0f (band %.1f-%.1f, SE %.1f);", b.nm, p, b.n, b.lo, b.hi, se);
      if (p > b.hi + 2.5 * se || p < b.lo - 2.5 * se) bad += std::string(b.nm) + " " + fx(p, 1) + "% ";
    }
    std::printf("\n");
    check(att > 1200, "too few attempts");
    check(bad.empty(), "completion outside the NFL band: " + bad);
  });

  // ---------------------------------------------------------------- #9 ratings do not matter
  tLegacy("legacy #9: ratings matter - 40 / 70 / 99 with all else equal rank in order on every rating that should decide something", false, [] {
    // the ratings tables (Tools/SimProof --ratings writes the full ten-level ones to Tools/Realism/ratings_proof.md) at three
    // levels and 360 plays a level
    const std::vector<RatingTable> tabs = ratingTables(360, {40, 70, 99}, false);
    std::string bad;
    for (const RatingTable& tb : tabs) {
      std::printf("       %-38s", tb.name.c_str());
      for (const RatingRow& r : tb.rows) std::printf(" %3.0f: %.3f (n %.0f)", r.level, r.mean(), r.n);
      std::printf("%s\n", tb.monotonic && tb.matters ? "" : "  <- NOT IN ORDER");
      if (!tb.monotonic || !tb.matters) bad += tb.name + ": " + tb.why;
    }
    check(bad.empty(), bad);
  });

  // ---------------------------------------------------------------- #11 legacy football-logic bugs
  tLegacy("legacy #11: no receiver on a route blocks before the ball is thrown", false, [] {
    // a pass play, the ball in the quarterback's hands, no scramble: a man sent on a route (not kept in to block) who is
    // blocking or engaged with a defender
    long plays = 0, blocking = 0;
    std::map<std::string, int> who;
    std::map<const Ent*, bool> routed, counted;
    games(14, 4109, [&](const PlaySim& s, bool fresh) {
      if (fresh) {
        routed.clear(), counted.clear();
        plays++;
      }
      if (s.isReturn() || s.cfg.offPlay->type == PlayType::Run || s.passThrown || s.scramble || s.ball.holder != s.qb) return;
      for (const Ent* e : s.off) {
        if (e == s.qb || !e->eligible) continue;
        if (s.t <= SIM_DT * 1.5) routed[e] = !e->routeName.empty() && e->routeName != "block";
        if (!routed[e] || counted[e]) continue;
        if (e->state == EntState::RunBlock || e->state == EntState::PassBlock || e->engaged) {
          blocking++;
          counted[e] = true;
          who[e->role + " " + e->routeName + " (" + s.cfg.offPlay->id + ")"]++;
        }
      }
    }, nullptr);
    std::printf("       (14 games: %ld plays; receivers on a route blocking before the throw %ld", plays, blocking);
    int shown = 0;
    for (auto& kv : who)
      if (shown++ < 6) std::printf("%s %s %d", shown == 1 ? ":" : ",", kv.first.c_str(), kv.second);
    std::printf(")\n");
    check(blocking == 0, std::to_string(blocking) + " receivers on a route blocked before the ball was thrown");
  });
}

}  // namespace legacy

using legacy::registerLegacyTests;
