// Port of tools/test.ts (+ a few C++-side API checks).
// Invariant / regression tests for the simulation. Exit code 1 on any failure.
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <cstdio>
#include <functional>
#include <map>
#include <memory>
#include <set>
#include <sstream>
#include <stdexcept>
#include <string>
#include <tuple>

#include "ContactGrade.h"
#include "Game.h"
#include "GameInvariants.h"
#include "League.h"
#include "PlaySim.h"
#include "Playbook.h"
#include "QBTraits.h"
#include "Rng.h"
#include "Roster.h"
#include "WeatherPlay.h"
#include "Wear.h"
#include "BlockMirrorFixture.h"
#include "Carrier.h"
#include "TackleCaps.h"
#include "DiveCaps.h"
#include "CatchDiveCaps.h"
#include "TackleSet.h"
#include "TackleRecover.h"
#include "PaceClock.h"

using namespace tag;

namespace {

int passCount = 0;
int failCount = 0;

// The tests are registered in main (t) and run after the last is registered (runTests, SimTestsRun.h): in order in
// one process by default, or across worker processes with --jobs N (identical results: see SimTestsRun.h).
struct TestCase {
  const char* name;
  std::function<void()> fn;
};
std::vector<TestCase>& registry() {
  static std::vector<TestCase> v;
  return v;
}
void t(const char* name, std::function<void()> fn) { registry().push_back(TestCase{name, std::move(fn)}); }

// runs one test as the suite always has: "ok"/"FAIL" after whatever it printed. True when it passed.
bool runTest(const TestCase& tc) {
  try {
    tc.fn();
    passCount++;
    std::printf("  ok   %s\n", tc.name);
    return true;
  } catch (const std::exception& e) {
    failCount++;
    std::printf("  FAIL %s: %s\n", tc.name, e.what());
    return false;
  }
}

void check(bool c, const std::string& msg) {
  if (!c) throw std::runtime_error(msg);
}

std::string fx(double v, int prec = 2) {
  char buf[64];
  std::snprintf(buf, sizeof buf, "%.*f", prec, v);
  return buf;
}

}  // namespace

#include "SimTestsRun.h"
#include "SimTestsLegacy.h"  // (the legacy list: Research/EAGameplay/08 D3)
#include "SimTestsEndgame.h"

int main(int argc, char** argv) {
  // TAG_SET=name=value,name=value: tune constants set before any test (an A/B of a default against the suite)
  if (const char* sets = std::getenv("TAG_SET")) {
    std::string s = sets;
    for (size_t at = 0; at < s.size();) {
      const size_t end = s.find(',', at) == std::string::npos ? s.size() : s.find(',', at);
      const std::string kv = s.substr(at, end - at);
      const size_t eq = kv.find('=');
      if (eq != std::string::npos && !setTune(kv.substr(0, eq), std::atof(kv.c_str() + eq + 1))) std::printf("unknown tune %s\n", kv.c_str());
      at = end + 1;
    }
  }
  // (the league the tests share; TrackedLeague, SimTestsRun.h: a League that counts which teams each test takes)
  TrackedLeague league(createLeague(2027));

  t("league: 32 fictional teams with full rosters", [&] {
    check(league.size() == 32, "team count");
    for (const auto& tm : league) {
      check(tm->roster.size() >= 50, tm->abbr + " roster " + std::to_string(tm->roster.size()));
      for (Pos pos : {Pos::QB, Pos::RB, Pos::WR, Pos::TE, Pos::OT, Pos::OG, Pos::C, Pos::DE, Pos::DT, Pos::LB, Pos::CB, Pos::S, Pos::K, Pos::P}) {
        bool has = false;
        for (const auto& p : tm->roster) has = has || p->pos == pos;
        check(has, tm->abbr + " missing " + posName(pos));
      }
      std::set<int> nums;
      for (const auto& p : tm->roster) nums.insert(p->number);
      check(nums.size() == tm->roster.size(), tm->abbr + " duplicate jersey numbers");
    }
  });

  t("determinism: same seed => identical game", [&] {
    auto run = [] {
      League L = createLeague(2027);
      GameOptions o;
      o.seed = 4242;
      Game g(*L[3], *L[7], o);
      g.simToEnd();
      return std::to_string(g.score.home) + "-" + std::to_string(g.score.away) + "-" + std::to_string(g.log.size());
    };
    const std::string a = run();
    const std::string b = run();
    check(a == b, a + " vs " + b);
  });

  t("100 full games complete with sane totals", [&] {
    // NOTE: tools/test.ts asserts 35 <= plays <= 95 for every one of these 200 team-games. Exact
    // trajectories differ between V8 and the C++ CRT (last-ulp exp/log/sin/cos/atan2 differences
    // grow chaotically -- with identical math the port is bit-exact, see Tools/Verify), and both
    // engines put ~0.2% of team-games just outside that band (measured minimum ~30). So the band is
    // checked as a rate, with hard bounds per game.
    Rng rng(99);
    int outsideBand = 0;
    for (int i = 0; i < 100; i++) {
      const int h = rng.intRange(0, 31);
      const int a = (h + 1 + rng.intRange(0, 30)) % 32;
      GameOptions o;
      o.seed = static_cast<uint32_t>(rng.intRange(1, 1000000000));
      Game g(*league[h], *league[a], o);
      g.simToEnd();
      check(g.phase == GamePhase::Final, "game did not finish");
      check(g.score.home >= 0 && g.score.away >= 0, "negative score");
      check(g.score.home <= 80 && g.score.away <= 80,
            "absurd score " + std::to_string(g.score.home) + "-" + std::to_string(g.score.away));
      check(g.q >= 4, "ended before 4th quarter");
      for (TeamKey k : {TeamKey::Home, TeamKey::Away}) {
        const TeamLine& T = g.team[k];
        check(T.plays >= 25 && T.plays <= 110, "plays " + std::to_string(T.plays));
        if (T.plays < 35 || T.plays > 95) outsideBand++;
        check(std::isfinite(static_cast<double>(T.yards)), "yards NaN");
      }
      // scores are reachable football scores (no 1-point totals unless safety+... allowed)
      check(g.score.home != 1 && g.score.away != 1, "impossible score of 1");
    }
    check(outsideBand <= 3, std::to_string(outsideBand) + " of 200 team-games outside 35..95 plays");
  });

  t("every offensive play vs every defense runs without NaN and ends", [&] {
    Rng rng(5);
    const std::vector<double> ys = {FIELD_W / 2 - 3.08, FIELD_W / 2, FIELD_W / 2 + 3.08};
    const std::vector<Precip> precs = {Precip::None, Precip::Rain, Precip::Snow};
    // (the expanded books: 3,700 plays x 590 calls is two million snaps - every play against three calls and every call
    // against three plays, rotating, covers each of them and every front and coverage against every kind of play)
    const size_t nO = OFF_PLAYS().size(), nD = DEF_PLAYS().size();
    std::vector<std::pair<size_t, size_t>> pairs;
    for (size_t i = 0; i < nO; i++)
      for (size_t k = 0; k < 3; k++) pairs.emplace_back(i, (i * 7 + k * 131) % nD);
    for (size_t j = 0; j < nD; j++)
      for (size_t k = 0; k < 3; k++) pairs.emplace_back((j * 11 + k * 977) % nO, j);
    for (const auto& pr : pairs) {
      const OffPlay& op = OFF_PLAYS()[pr.first];
      {
        const DefCall& dc = DEF_PLAYS()[pr.second];
        PlayConfig cfg;
        cfg.off = league[1].get();
        cfg.def = league[2].get();
        cfg.offPlay = &op;
        cfg.defCall = &dc;
        cfg.los = rng.range(5, 95);
        cfg.ballY = rng.pick(ys);
        cfg.flip = rng.chance(0.5);
        cfg.weather.windX = rng.range(-5, 5);
        cfg.weather.windY = rng.range(-5, 5);
        cfg.weather.precip = rng.pick(precs);
        cfg.weather.tempF = 40;
        cfg.worldDir = 1;
        cfg.rng = rng.fork();
        PlaySim sim(cfg);
        const PlayResult& r = sim.runToEnd();
        check(sim.phase == SimPhase::Dead, op.id + " vs " + dc.id + " never ended");
        check(std::isfinite(r.endX), op.id + " vs " + dc.id + " endX NaN");
        for (const Ent* e : sim.ents) check(std::isfinite(e->pos.x) && std::isfinite(e->pos.y), e->role + " NaN position");
        check(r.duration < 30, op.id + " lasted " + fx(r.duration) + "s");
      }
    }
  });

  t("football: a dropped ball bounces off its ends, rolls on, and comes to rest on its belly (BallPhysics.h)", [&] {
    Rng rng(11);
    double sumX = 0, sumY = 0, sumSq = 0;
    for (int k = 0; k < 60; ++k) {
      BallBody b;
      b.pos = V3{0, 0, 1.0};
      b.vel = V3{rng.range(1, 4), rng.range(-2, 2), rng.range(1, 3)};
      b.q = qnorm(Quat{rng.range(-1, 1), rng.range(-1, 1), rng.range(-1, 1), rng.range(-1, 1)});
      b.w = V3{rng.range(-12, 12), rng.range(-12, 12), rng.range(-12, 12)};
      double t = 0, peakAfter = 0;
      bool bounced = false;
      while (!b.rest && t < 8) {
        b.step(1.0 / 60, G);
        t += 1.0 / 60;
        check(std::isfinite(b.pos.x) && std::isfinite(b.pos.z) && std::isfinite(b.w.x), "ball NaN");
        check(b.pos.z + b.lowPoint().z > -0.02, "ball through the turf " + fx(b.pos.z + b.lowPoint().z));
        bounced = bounced || b.bounces > 0;
        if (bounced) peakAfter = (std::max)(peakAfter, b.pos.z);
      }
      check(b.rest, "ball never came to rest (" + fx(t) + " s)");
      check(std::fabs(b.pos.z - BallBody::B) < 1e-6 && std::fabs(b.axis().z) < 1e-3, "ball not lying on its belly");
      check(peakAfter < 1.6, "a bounce went higher than the drop could give: " + fx(peakAfter));
      // where it ends up off its line of flight: a football's bounce sends it off at an angle
      const double ang = std::atan2(b.pos.y, b.pos.x);
      sumX += std::cos(ang), sumY += std::sin(ang), sumSq += 1;
    }
    const double R = std::sqrt(sumX * sumX + sumY * sumY) / sumSq;  // 1 = always the same way
    check(R < 0.85, "the bounces all go one way (resultant " + fx(R) + ")");
  });

  t("fumbles: no more than two men leave their feet at once for a loose ball, and every fumble ends; a diver goes where "
    "his dive's capture goes, and the near-ball dives are not all one capture", [&] {
    const double keep = tune().fumbleK;
    setTune("fumbleK", 60);
    Rng rng(23);
    // (a league of its own: the shared one carries the injuries of the games before - see the block scenes test)
    const League league = createLeague(2027);
    int fumbles = 0, maxDiving = 0, dives = 0, squirts = 0, misses = 0, recs = 0, oob = 0;
    double offPath = 0;
    std::map<int, int> capPicks;
    // (the capture's root at asset s, from its root at diveFrom, placed at diveO facing diveH: Sim/DiveCaps.h, as stepDive)
    auto capAt = [](const Ent* e, double s) {
      const dvcap::Cap& c = dvcap::kCaps[e->diveCap];
      auto at = [&c](double u, double& x, double& y, double& f) {
        const double v = (std::min)((std::max)(u * 30.0, 0.0), c.pathN - 1.0);
        const int i = (std::min)(static_cast<int>(v), c.pathN - 2);
        const double k = v - i;
        const dvcap::PathPt& a = dvcap::kPath[c.path0 + i];
        const dvcap::PathPt& b = dvcap::kPath[c.path0 + i + 1];
        x = a.x + (b.x - a.x) * k, y = a.y + (b.y - a.y) * k, f = a.face + (b.face - a.face) * k;
      };
      double x0, y0, f0, x, y, f;
      at(e->diveFrom, x0, y0, f0);
      at((std::min)(s, static_cast<double>(c.len)), x, y, f);
      const double r = -f0 * kPi / 180, cr = std::cos(r), sr = std::sin(r);
      const double px = (x - x0) * cr - (y - y0) * sr, py = (x - x0) * sr + (y - y0) * cr;
      const double ch = std::cos(e->diveH), sh = std::sin(e->diveH);
      return V2{e->diveO.x + (px * ch - py * sh) / 0.9144, e->diveO.y + (px * sh + py * ch) / 0.9144};
    };
    for (int k = 0; k < 120; ++k) {
      PlayConfig cfg;
      cfg.off = league[4].get();
      cfg.def = league[9].get();
      cfg.offPlay = &OFF_PLAYS()[k % OFF_PLAYS().size()];
      cfg.defCall = &DEF_PLAYS()[k % DEF_PLAYS().size()];
      cfg.los = rng.range(20, 80);
      cfg.ballY = FIELD_W / 2;
      cfg.worldDir = 1;
      cfg.weather.tempF = 60;
      cfg.rng = rng.fork();
      PlaySim sim(cfg);
      std::set<const Ent*> seen;
      sim.onStep = [&](const PlaySim& s) {
        int n = 0;
        for (const Ent* e : s.ents) {
          n += e->looseDiveT >= 0;
          if (e->diveCap < 0) continue;
          offPath = (std::max)(offPath, dist(e->pos, capAt(e, e->diveFrom + (s.t - e->diveT0))));
          if (seen.insert(e).second) capPicks[e->diveCap]++;
        }
        maxDiving = (std::max)(maxDiving, n);
      };
      const PlayResult& r = sim.runToEnd();
      check(sim.phase == SimPhase::Dead, "a fumbled play never ended");
      if (r.fumbleBy) ++fumbles;
      for (const PlayEvent& e : sim.events) {
        dives += e.type == "dive";
        squirts += e.type == "squirt";
        misses += e.type == "divemiss";
        recs += e.type == "recover";
        oob += r.fumbleBy && r.outOfBounds && &e == &sim.events.front();
      }
    }
    setTune("fumbleK", keep);
    check(fumbles >= 10, "too few fumbles to judge: " + std::to_string(fumbles));
    check(maxDiving <= 2, std::to_string(maxDiving) + " men in the air at once");
    std::printf("       (fumbles %d: dives %d, knocked on %d, dived and missed %d, recovered %d, out of bounds %d)\n", fumbles, dives, squirts, misses, recs, oob);
    check(dives <= fumbles * 3, std::to_string(dives) + " dives for " + std::to_string(fumbles) + " fumbles");
    int top = 0, all = 0;
    for (const auto& kv : capPicks) top = (std::max)(top, kv.second), all += kv.second;
    std::printf("       (dive captures: %zu of %d used, the most-used %d of %d; off the capture's path at most %.3f yd)\n", capPicks.size(), dvcap::kNumCaps,
                top, all, offPath);
    check(offPath < 0.01, "a diver off his dive capture's path by " + fx(offPath) + " yd");
    check(all < 10 || top * 2 <= all, "one dive capture taken " + std::to_string(top) + " times of " + std::to_string(all));
  });

  t("diving catches: a man laid out for a pass goes where his committed capture's root goes from its contact on, and a "
    "catcher on it is down where it brings him to rest; the layouts are not all one capture; a drop or a breakup is laid out "
    "on a diving incompletion, a catch or a pick on a diving catch", [&] {
    Rng rng(41);
    const League own = createLeague(2027);  // (a league of its own: the injuries of the games before carry over)
    int laid = 0, caught = 0, restEnds = 0, kinds[5] = {0, 0, 0, 0, 0}, wrongKind = 0, noBallLaid = 0;
    double offPath = 0, offSpot = 0, restOff = 0;
    std::vector<double> handMiss, easeOff;
    std::map<int, int> capPicks;
    // (his capture's root s after its contact, placed at cdO facing cdH: Sim/CatchDiveCaps.h, as stepCatchDive)
    auto capAt = [](const Ent* e, double s) {
      const cdcap::Cap& c = cdcap::kCaps[e->cdCap];
      const double v = (std::min)((std::max)((std::min)(s, static_cast<double>(c.len - c.contact)) * 30.0 + c.pre, 0.0), c.pathN - 1.0);
      const int i = (std::min)(static_cast<int>(v), c.pathN - 2);
      const double k = v - i;
      const cdcap::PathPt& a = cdcap::kPath[c.path0 + i];
      const cdcap::PathPt& b = cdcap::kPath[c.path0 + i + 1];
      const double x = a.x + (b.x - a.x) * k, y = a.y + (b.y - a.y) * k;
      const double ch = std::cos(e->cdH), sh = std::sin(e->cdH);
      return V2{e->cdO.x + (x * ch - y * sh) / 0.9144, e->cdO.y + (x * sh + y * ch) / 0.9144};
    };
    for (int k = 0; k < 900 && laid < 60; ++k) {
      PlayConfig cfg;
      cfg.off = own[(k * 7) % own.size()].get();
      cfg.def = own[(k * 7 + 3) % own.size()].get();
      cfg.offPlay = &OFF_PLAYS()[k % OFF_PLAYS().size()];
      cfg.defCall = &DEF_PLAYS()[k % DEF_PLAYS().size()];
      if (cfg.offPlay->type != PlayType::Pass) continue;
      cfg.los = rng.range(20, 80);
      cfg.ballY = FIELD_W / 2;
      cfg.worldDir = 1;
      cfg.weather.tempF = 60;
      cfg.rng = rng.fork();
      PlaySim sim(cfg);
      std::set<const Ent*> seen, leads;
      std::map<const Ent*, int> capOf;  // (the capture he was laid out on: cdCap is let go when it has played out)
      const Ent* carrier = nullptr;
      sim.onStep = [&](const PlaySim& s) {
        for (const Ent* e : s.ents) {
          // (taken onto it before its contact - its lead: how far off it his run had him, eased out by the contact)
          if (e->cdCap >= 0 && s.t < e->cdT0 - 1e-9 && leads.insert(e).second) easeOff.push_back(len(e->cdEase) * 0.9144);
          // (from its contact on: before it - its lead - he is eased onto it)
          if (e->cdCap < 0 || s.t < e->cdT0 - 1e-9) continue;
          if (seen.insert(e).second) {
            ++laid;
            capPicks[e->cdCap]++;
            capOf[e] = e->cdCap;
            // (his committed spot: the capture's root at the contact, where the commit had him - and he is on it)
            const bool first = s.ball.fcBy == e && s.ball.fcDone;
            if (first) offSpot = (std::max)(offSpot, (std::max)(dist(e->cdO, s.ball.fcManAt), dist(e->pos, s.ball.fcManAt)));
            // (its hands at its contact against where the ball was played)
            if (first) {
              const cdcap::Cap& c = cdcap::kCaps[e->cdCap];
              const double ch = std::cos(e->cdH), sh = std::sin(e->cdH);
              const V2 hw{e->cdO.x + (c.handX * ch - c.handY * sh) / 0.9144, e->cdO.y + (c.handX * sh + c.handY * ch) / 0.9144};
              handMiss.push_back(dist(hw, s.ball.fcAt) * 0.9144);
            }
            if (s.ball.holder == e) ++caught, carrier = e;
          }
          offPath = (std::max)(offPath, dist(e->pos, capAt(e, s.t - e->cdT0)));
        }
      };
      sim.runToEnd();
      check(sim.phase == SimPhase::Dead, "a play with a layout never ended");
      for (const Ent* e : seen) {
        const int f = sim.ball.fcBy == e ? sim.ball.fcFate : sim.ball.fc2By == e ? sim.ball.fc2Fate : 0;
        if (f >= 1 && f <= 4) kinds[f]++;
        // (the capture for the play: on the turf without the ball for a drop or a breakup, with it for a catch or a pick)
        const bool noBall = f == 2 || f == 3;
        if (f >= 1 && f <= 4 && (cdcap::kCaps[capOf[e]].drop != 0) != noBall) ++wrongKind;
        noBallLaid += f >= 1 && f <= 4 && noBall;
      }
      if (carrier && sim.result && sim.endReason == "tackle" && carrier->cdCap >= 0) {
        ++restEnds;
        restOff = (std::max)(restOff, std::fabs(sim.t - carrier->cdT0 - cdcap::kCaps[carrier->cdCap].rest));
      }
    }
    int top = 0, all = 0;
    for (const auto& kv : capPicks) top = (std::max)(top, kv.second), all += kv.second;
    std::printf("       (laid out %d: caught %d, dropped %d, broken up %d, picked %d; down at rest %d, %.3f s off it at most; captures %zu of %d, "
                "the most-used %d of %d; off the capture's path at most %.3f yd, its contact off the committed spot at most %.3f yd)\n",
                laid, kinds[1], kinds[2], kinds[3], kinds[4], restEnds, restOff, capPicks.size(), cdcap::kNumCaps, top, all, offPath, offSpot);
    std::sort(handMiss.begin(), handMiss.end());
    std::sort(easeOff.begin(), easeOff.end());
    if (!handMiss.empty())
      std::printf("       (its hands at its contact off the ball's committed spot: p50 %.2f m, max %.2f m over %zu)\n", handMiss[handMiss.size() / 2], handMiss.back(),
                  handMiss.size());
    if (!easeOff.empty())
      std::printf("       (taken onto it before its contact %zu times, off its path then p50 %.2f m, p90 %.2f m, max %.2f m)\n", easeOff.size(), easeOff[easeOff.size() / 2],
                  easeOff[easeOff.size() * 9 / 10], easeOff.back());
    check(laid >= 10, "too few layouts to judge: " + std::to_string(laid));
    check(!handMiss.empty() && handMiss.back() < 0.05, "a layout's hands off the ball at its contact by " + fx(handMiss.empty() ? 0 : handMiss.back()) + " m");
    // (its path picks him up where his run has him - its lead fitted to it: what is left eased out over the lead, kept to a
    // few centimetres, not a lunge; 0.33 m at the median, p90 0.75 m, with a fixed 0.3 s lead off an estimate of his run)
    check(easeOff.empty() || (easeOff[easeOff.size() / 2] < 0.12 && easeOff[easeOff.size() * 9 / 10] < 0.25),
          "a layout's lead eased " + fx(easeOff.empty() ? 0 : easeOff[easeOff.size() / 2]) + " m at the median, " + fx(easeOff.empty() ? 0 : easeOff[easeOff.size() * 9 / 10]) + " m at the p90");
    check(offPath < 0.01, "a man laid out off his capture's path by " + fx(offPath) + " yd");
    check(offSpot <= tune().planTol + 1e-6, "a layout's contact " + fx(offSpot) + " yd off his committed spot");
    check(restEnds == 0 || restOff < 0.02, "a laid-out catcher down " + fx(restOff) + " s off his capture's rest");
    check(wrongKind == 0, std::to_string(wrongKind) + " layouts on a capture for the other kind of play (a drop on a diving catch, a catch on an incompletion)");
    // (a layout only a drop or a breakup reaches is rare - the plays this test samples have one)
    check(noBallLaid >= 1, "no laid-out drop or breakup to judge");
    // (as the loose-ball dives: no capture half of them - chest-high balls to men at full speed take the one with the longest
    // run-in most)
    check(all < 10 || top * 2 <= all, "one diving catch capture taken " + std::to_string(top) + " times of " + std::to_string(all));
  });

  t("physics: 99-speed player runs a ~4.3 forty, lineman ~5.2", [&] {
    auto forty = [](double spd, double acc) {
      const double vmax = 8.6 + (spd - 50) * 0.049;
      const double tau = 1.0 - (acc - 50) * 0.0078;
      double x = 0, v = 0, tt = 0;
      while (x < 40) {
        v += (vmax / tau) * (std::max)(0.12, 1 - v / vmax) * 0.001;
        v = (std::min)(v, vmax);
        x += v * 0.001;
        tt += 0.001;
      }
      return tt;
    };
    const double f99 = forty(99, 99);
    const double f55 = forty(55, 62);
    check(f99 > 4.1 && f99 < 4.5, "elite forty " + fx(f99));
    check(f55 > 4.9 && f55 < 5.6, "lineman forty " + fx(f55));
  });

  t("physics: the forty, the shuttle and the turn at speed by rating under the sim's own law; quick is not fast (Tune::quickLaw)", [&] {
    // a man of given ratings alone on the field, moved by PlaySim::steerLaw at the sim's step: the forty from a standstill,
    // the 5-10-5 shuttle (a touch is reaching the line), and the time to turn 45 deg off his line at full speed with the
    // stick turned 90 deg. Targets: Types.h's speed rating (99 ~ 4.28 forty, 50 ~ 5.25)
    struct Man {
      const char* what;
      Pos pos;
      double speed, accel, agility, lb;
    };
    auto mk = [](const Man& m) {
      auto p = std::make_unique<Player>();
      p->pos = m.pos;
      p->weightLb = m.lb;
      p->r.speed = m.speed, p->r.accel = m.accel, p->r.agility = m.agility;
      return p;
    };
    auto run = [&](const Man& m, int drill) {
      auto pl = mk(m);
      Ent e(pl.get(), Side::Off, "RB", V2{0, 0});
      V2 pos{0, 0}, vel{0, 0};
      double tt = 0;
      if (drill == 0) {  // the forty
        while (pos.x < 40 && tt < 10) {
          vel = PlaySim::steerLaw(&e, vel, V2{e.vmax, 0}, SIM_DT, nullptr);
          const V2 p0 = pos;
          pos = add(pos, scale(vel, SIM_DT));
          tt += SIM_DT;
          if (pos.x >= 40) tt -= SIM_DT * (pos.x - 40) / (std::max)(1e-9, pos.x - p0.x);
        }
        return tt;
      }
      if (drill == 1) {  // the 5-10-5: out 5, back 10, through the start
        const double lines[3] = {5, -5, 0};
        int leg = 0;
        while (leg < 3 && tt < 15) {
          const double dirx = leg == 1 ? -1 : 1;
          vel = PlaySim::steerLaw(&e, vel, V2{dirx * e.vmax, 0}, SIM_DT, nullptr);
          pos = add(pos, scale(vel, SIM_DT));
          tt += SIM_DT;
          if ((dirx > 0 && pos.x >= lines[leg]) || (dirx < 0 && pos.x <= lines[leg])) leg++;
        }
        return tt;
      }
      // the turn: up to full speed on +x, then the stick 90 deg left; time until his heading is 45 deg off
      vel = V2{e.vmax, 0};
      while (tt < 5 && std::atan2(vel.y, vel.x) < kPi / 4) {
        vel = PlaySim::steerLaw(&e, vel, V2{0, e.vmax}, SIM_DT, nullptr);
        tt += SIM_DT;
      }
      return tt;
    };
    const double keep = tune().quickLaw;
    const Man men[] = {{"99 speed / accel back", Pos::RB, 99, 99, 90, 205}, {"90 receiver", Pos::WR, 90, 90, 85, 195}, {"80 linebacker", Pos::LB, 80, 80, 75, 240},
                       {"70 tight end", Pos::TE, 70, 70, 65, 250}, {"60 lineman", Pos::OG, 60, 60, 55, 315}, {"50 / 50 / 50", Pos::LB, 50, 50, 50, 215}};
    const Man quick{"quick back (88 speed, 97 agility, 195 lb)", Pos::RB, 88, 92, 97, 195};
    const Man fast{"fast receiver (97 speed, 75 agility, 215 lb)", Pos::WR, 97, 92, 75, 215};
    double forty99 = 0, forty50 = 0;
    for (int law = 0; law < 2; law++) {
      setTune("quickLaw", law);
      std::printf("       (quickLaw %d)\n", law);
      for (const Man& m : men) {
        const double f = run(m, 0), sh = run(m, 1), tu = run(m, 2);
        std::printf("       %-46s forty %.2f s  shuttle %.2f s  turn 45 at speed %3.0f ms\n", m.what, f, sh, tu * 1000);
        if (law == 0 && m.speed == 99) forty99 = f;
        if (law == 0 && m.speed == 50) forty50 = f;
      }
      for (const Man* m : {&quick, &fast})
        std::printf("       %-46s forty %.2f s  shuttle %.2f s  turn 45 at speed %3.0f ms\n", m->what, run(*m, 0), run(*m, 1), run(*m, 2) * 1000);
    }
    // the law: the forty (speeding up is not the knob's) by speed in order, the 99 at Types.h's 4.28
    setTune("quickLaw", 0);
    const double qs0 = run(quick, 1), fs0 = run(fast, 1), qt0 = run(quick, 2), ft0 = run(fast, 2);
    setTune("quickLaw", 1);
    const double qf = run(quick, 0), ff = run(fast, 0), qs1 = run(quick, 1), fs1 = run(fast, 1), qt1 = run(quick, 2), ft1 = run(fast, 2);
    const double l0 = run(men[4], 2);
    setTune("quickLaw", 0);
    const double l1 = run(men[4], 2);
    setTune("quickLaw", keep);
    std::printf("       (Types.h: 99 speed ~ 4.28, 50 ~ 5.25: the law runs %.2f and %.2f)\n", forty99, forty50);
    check(std::fabs(forty99 - 4.28) < 0.15, "the 99's forty " + fx(forty99) + " s is off Types.h's 4.28");
    check(forty50 > forty99 + 0.5, "the forty does not go by speed");
    // quick against fast: the fast man wins the forty either way; with the knob on the quick man wins the shuttle and the
    // turn by more than the old law gave him, and the lineman turns no quicker than he did
    check(ff < qf, "the fast receiver lost the forty");
    check(qs1 < fs1 && (fs1 - qs1) > (fs0 - qs0) + 0.03, "quick against fast in the shuttle: " + fx(fs1 - qs1) + " s on, " + fx(fs0 - qs0) + " s off");
    check(qt1 < ft1 && (ft1 - qt1) > (ft0 - qt0) + 0.01, "quick against fast in the turn: " + fx(ft1 - qt1) + " s on, " + fx(ft0 - qt0) + " s off");
    check(l0 >= l1 - 1e-9, "the lineman turns quicker with the knob on");
  });

  t("field goal probability decreases with distance and weather", [&] {
    GameOptions o;
    o.seed = 1;
    o.weather = Weather{0, 0, Precip::None, 70};
    Game g(*league[0], *league[1], o);
    const Player& k = *g.kicker(TeamKey::Home);
    double prev = 1;
    for (int d = 20; d <= 65; d += 5) {
      const double p = g.fgProb(d, k, TeamKey::Home);
      check(p <= prev + 1e-9, "fg prob not monotonic at " + std::to_string(d));
      prev = p;
    }
    check(g.fgProb(25, k, TeamKey::Home) > 0.93, "chip shot too hard");
    GameOptions o2;
    o2.seed = 1;
    o2.weather = Weather{0, 0, Precip::Snow, 20};
    Game snow(*league[0], *league[1], o2);
    check(snow.fgProb(45, k, TeamKey::Home) < g.fgProb(45, k, TeamKey::Home), "snow should hurt kicking");
  });

  t("expected points: better field position and down = more value", [&] {
    check(expectedPoints(80, 1, 10) > expectedPoints(20, 1, 10), "field position");
    check(expectedPoints(50, 1, 10) > expectedPoints(50, 3, 10), "down");
    check(expectedPoints(50, 3, 2) > expectedPoints(50, 3, 12), "distance");
  });

  t("kneel-down burns the clock and loses a yard", [&] {
    GameOptions o;
    o.seed = 3;
    Game g(*league[0], *league[1], o);
    g.phase = GamePhase::Scrimmage;
    g.ballOn = 40;
    auto sim = g.makePlay(*playById("kneel"), *defById("base_c3"));
    const PlayResult& r = sim->runToEnd();
    check(r.kind == PlayKind::Kneel && r.yards == -1, std::string("kneel result ") + playKindName(r.kind) + " " + std::to_string(r.yards));
  });

  t("touchdown awards 6 and moves to PAT", [&] {
    GameOptions o;
    o.seed = 9;
    Game g(*league[0], *league[1], o);
    g.phase = GamePhase::Scrimmage;
    g.poss = TeamKey::Home;
    g.ballOn = 99.4;
    g.toGo = 1;
    bool scored = false;
    for (int i = 0; i < 30 && !scored; i++) {
      g.ballOn = 99.4;
      g.down = 1;
      g.phase = GamePhase::Scrimmage;
      g.poss = TeamKey::Home;
      const int before = g.score.home;
      auto sim = g.makePlay(*playById("gl_sneak"), *defById("gl_c1"));
      sim->runToEnd();
      g.finishPlay(*sim);
      if (g.score.home == before + 6) {
        scored = true;
        check(g.phase == GamePhase::Pat, "should be PAT phase");
      }
    }
    check(scored, "no sneak TD from the 1 in 30 tries");
  });

  t("two-minute warning fires in each half", [&] {
    GameOptions o;
    o.seed = 77;
    Game g(*league[4], *league[5], o);
    g.simToEnd();
    int n = 0;
    for (const PlayLog& l : g.log)
      if (l.desc == "Two-minute warning.") n++;
    check(n >= 1, "two-minute warnings: " + std::to_string(n));
  });

  // ---------------- C++-side API checks (no TS counterpart)
  t("cross-language: rng matches the TS mulberry32 stream bit-for-bit", [&] {
    // first outputs of `new Rng(7).next()` printed by node (shortest round-trip decimal)
    const double ref[] = {0.011704753153026104, 0.06195825757458806, 0.97690763277933, 0.6990287057124078, 0.5214452685322613};
    Rng r(7);
    for (double v : ref) check(r.next() == v, "rng stream differs from TS");
    Rng z(0);
    Rng g(0x9e3779b9u);
    check(z.next() == g.next(), "seed 0 must map to 0x9e3779b9");
  });

  t("cross-language: createLeague(2027) matches the TS league", [&] {
    // spot values from the TS createLeague(2027) (identical RNG consumption order; the C++ league draws the franchise
    // talent at half the TS spread since 2026-11-19, so the AUS QB's throw power is 78 where the TS has 77)
    const Player& p0 = *league[0]->roster[0];
    check(league[0]->abbr == "AUS" && p0.id == 1, "team order / player ids");
    check(p0.first == "Jamal" && p0.last == "Sorensen" && p0.pos == Pos::QB && p0.number == 8 && p0.age == 26, "AUS QB1 identity");
    check(p0.heightIn == 77 && p0.weightLb == 221 && p0.ovr == 70, "AUS QB1 measurables");
    check(p0.r.speed == 66 && p0.r.throwPower == 78 && p0.r.decision == 79 && p0.r.kickAcc == 27, "AUS QB1 ratings");
    const Player& wr = *league[0]->roster[7];
    check(wr.first == "Keon" && wr.last == "Whitfield" && wr.r.speed == 99 && wr.ovr == 84, "AUS WR1");
    check(std::fabs(league[0]->passLean - 0.5768404039069508) < 1e-15, "AUS passLean");
  });

  t("api: result.events mirrors sim.events and pointers resolve", [&] {
    GameOptions o;
    o.seed = 11;
    Game g(*league[6], *league[7], o);
    g.phase = GamePhase::Scrimmage;
    g.ballOn = 30;
    for (const OffPlay& op : OFF_PLAYS()) {
      auto sim = g.makePlay(op, *defById("nk_c3"));
      const PlayResult& r = sim->runToEnd();
      check(r.events.size() == sim->events.size(), op.id + " events size mismatch");
      for (const PlayEvent& e : r.events) {
        bool okA = e.a == nullptr;
        for (const Ent* x : sim->ents) okA = okA || x == e.a;
        check(okA, op.id + " dangling event entity");
      }
      check(!r.events.empty() && r.events[0].type == "snap", op.id + " first event should be snap");
    }
  });

  t("api: user-controlled QB can throw via UserInput", [&] {
    GameOptions o;
    o.seed = 21;
    Game g(*league[8], *league[9], o);
    g.phase = GamePhase::Scrimmage;
    g.ballOn = 30;
    bool anyThrow = false;
    for (int trial = 0; trial < 10 && !anyThrow; trial++) {
      auto sim = g.makePlay(*playById("dbl_curls"), *defById("nk_c3"), Side::Off);
      check(sim->user == sim->qb && sim->qb->userControlled, "user should start on QB");
      int steps = 0;
      bool requested = false;
      while (sim->isLive() && steps++ < 2400) {
        // throwTo is a one-shot request (re-sending it every frame would keep re-arming the release)
        if (!requested && sim->t > 1.6 && sim->ball.holder == sim->qb) {
          sim->input.throwTo = "X";
          requested = true;
        }
        sim->step();
      }
      if (sim->isLive()) sim->endPlay("tackle");
      check(!sim->isLive(), "user play never ended");
      anyThrow = anyThrow || sim->passThrown;
    }
    check(anyThrow, "user QB never threw");
  });

  t("api: setUserThrow / cancelUserThrow change or call off the user quarterback's pass in its windup", [&] {
    // the throw on the press (Game/MatchFeel.cpp): the windup starts, then the pass is settled over it - its type, and not
    // before the press can no longer turn out a tap - or it is called off (a pump fake)
    auto windup = [&](uint32_t seed) {
      GameOptions o;
      o.seed = seed;
      auto g = std::make_unique<Game>(*league[8], *league[9], o);
      g->phase = GamePhase::Scrimmage;
      g->ballOn = 30;
      std::unique_ptr<PlaySim> sim = g->makePlay(*playById("dbl_curls"), *defById("nk_c3"), Side::Off);
      check(!sim->setUserThrow(1, true, 1.0) && !sim->cancelUserThrow(), "a pass to change before there is one");
      bool asked = false;
      int steps = 0;
      while (sim->isLive() && steps++ < 600 && !sim->pendingThrow) {
        if (!asked && sim->t > 1.4 && sim->ball.holder == sim->qb) {
          sim->input.throwTo = "X";
          asked = true;
        }
        sim->step();
      }
      return std::make_pair(std::move(g), std::move(sim));
    };
    int changed = 0, called = 0;
    for (uint32_t seed = 51; seed < 71 && (changed < 3 || called < 3); seed++) {
      auto gs = windup(seed);
      PlaySim& s = *gs.second;
      if (!s.isLive() || !s.pendingThrow || s.pendingThrow->shovel) continue;
      if (seed % 2) {
        const double minAt = s.t + 0.3;
        check(s.setUserThrow(1, true, minAt), "the windup's pass not changed");
        check(s.pendingThrow->style == 1 && s.pendingThrow->lob && s.pendingThrow->at >= minAt - 1e-12, "the windup's pass not as set");
        double thrownAt = -1;
        for (int k = 0; k < 120 && s.isLive() && thrownAt < 0; k++) {
          s.step();
          if (s.passThrown) thrownAt = s.t;
        }
        if (thrownAt < 0) continue;  // (sacked in the windup)
        check(thrownAt >= minAt - 1e-9, "the pass left before it was let: " + fx(thrownAt, 3) + " < " + fx(minAt, 3));
        check(s.ball.lob, "the pass was not lobbed");
        check(!s.setUserThrow(0, false, -1), "a pass already gone changed");
        changed++;
      } else {
        check(s.cancelUserThrow(), "the windup's pass not called off");
        check(!s.pendingThrow && s.input.throwTo.empty(), "the pass or its request still there");
        check(!s.cancelUserThrow(), "a pass called off twice");
        for (int k = 0; k < 40 && s.isLive(); k++) s.step();
        check(!s.passThrown, "a pass called off was thrown");
        called++;
      }
    }
    check(changed >= 3 && called >= 3, "too few windups: " + std::to_string(changed) + " changed, " + std::to_string(called) + " called off");
  });

  // ---------------- the quarterback's committed actions (QbAct, PendingThrow; 2026-11-29)
  // the pack's ranges the sim's actions keep inside (Saved/QBInv; PlaySim.cpp kDrops / kMoves / windup), in m and s
  struct Range {
    double dLo, dHi, tLo, tHi;
  };
  const std::map<std::string, Range> kDropR = {{"uc1", {0.76, 1.04, 0.65, 0.75}}, {"uc3", {1.16, 2.58, 0.52, 1.29}}, {"uc5", {3.81, 5.01, 1.32, 1.55}},
                                               {"uc7", {5.87, 6.71, 1.79, 1.99}}, {"sg1", {0.41, 1.06, 0.40, 0.95}}, {"sg3", {1.33, 1.53, 0.80, 0.85}},
                                               {"sg5", {3.31, 4.73, 1.20, 2.23}}, {"boot", {0.0, 99, 1.90, 3.10}}, {"pa", {0.0, 99, 0.0, 2.0}}};
  const std::map<std::string, Range> kMoveR = {{"hitch", {1.3, 1.6, 0.8, 1.2}},  {"climb", {1.2, 1.8, 1.0, 1.6}}, {"slideL", {0.6, 2.5, 0.6, 1.8}},
                                               {"slideR", {0.6, 2.5, 0.6, 1.8}}, {"drift", {1.4, 2.8, 0.9, 2.1}}, {"escape", {1.0, 4.0, 0.8, 2.0}}};
  constexpr double kYdM = 0.9144;
  // CPU games, every step of every play: f(sim, new play?)
  auto cpuGames = [&](int n, uint32_t seed, const std::function<void(const PlaySim&, bool)>& f) {
    Rng rng(seed);
    for (int g = 0; g < n; g++) {
      const int h = rng.intRange(0, 31);
      const int a = (h + 1 + rng.intRange(0, 30)) % 32;
      GameOptions o;
      o.seed = static_cast<uint32_t>(rng.intRange(1, 1000000000));
      Game game(*league[h], *league[a], o);
      unsigned long long serial = ~0ull;
      game.onSimStep = [&](const PlaySim& s) {
        const bool fresh = s.serial != serial;
        serial = s.serial;
        f(s, fresh);
      };
      game.simToEnd();
    }
  };
  auto countEv = [](const PlaySim& s, const char* type, double at) {
    int n = 0;
    for (const PlayEvent& e : s.events) n += e.type == type && std::fabs(e.t - at) < 1e-9;
    return n;
  };

  t("qb pocket: the drop is a step count from the pack's drops, planted where and when it was planned", [&] {
    int drops = 0;
    std::map<std::string, int> kinds;
    cpuGames(8, 31, [&](const PlaySim& s, bool) {
      if (s.qbAct.kind != QbAct::Drop || s.qbAct.cont || std::fabs(s.t - s.qbDropT0) > 1e-9) return;
      // its first step: the plan
      const std::string k = qbDropName(s.qbDrop);
      check(kDropR.count(k) > 0, "a drop of no kind: " + k);
      const Range& r = kDropR.at(k);
      const double T = s.qbDropPlantT - s.qbDropT0, D = s.qbDropDepth * kYdM;
      check(std::fabs(s.qbDropT0 - s.qbAct.t0) < 1e-9 && std::fabs(s.qbAct.end() - s.qbDropPlantT) < 1e-9, "the drop's action and its plan differ");
      check(T >= r.tLo - SIM_DT / 2 - 1e-6 && T <= r.tHi + SIM_DT / 2 + 1e-6, k + " planted " + fx(T) + " s in (captures " + fx(r.tLo) + "-" + fx(r.tHi) + ")");
      check(D >= r.dLo - 0.01 && D <= r.dHi + 0.01, k + " " + fx(D) + " m deep (captures " + fx(r.dLo) + "-" + fx(r.dHi) + ")");
      check(countEv(s, "dropback", s.t) == 1 && countEv(s, "pocket", s.t) == 1, "no dropback / pocket event as the drop starts");
      drops++;
      kinds[k]++;
    });
    // and where he plants: on the plan, the drop done that step
    int planted = 0;
    cpuGames(8, 31, [&](const PlaySim& s, bool) {
      // (not a quarterback already going down under a sack - the play lives on until his ball is on the turf)
      if (s.qbDrop == QbDrop::None || std::fabs(s.t - s.qbDropPlantT) > 1e-9 || s.ball.holder != s.qb || s.qb->userControlled || s.qb->capIdx >= 0) return;
      check(s.dropDone && std::fabs(s.dropDoneT - s.qbDropPlantT) < 1e-9, "the drop done off its plant");
      check(s.qb && s.qb->pos.x <= s.los, "planted past the line");
      planted++;
    });
    check(drops > 500 && planted > 300, "too few drops: " + std::to_string(drops) + ", planted " + std::to_string(planted));
    check(kinds.size() >= 6, "too few drop kinds: " + std::to_string(kinds.size()));
  });

  t("qb pocket: between the drop and the throw he moves in committed actions inside the captures' ranges, set between them", [&] {
    std::map<std::string, int> seen;
    double worst = 0, worstEnd = 0;
    int ended = 0, setSteps = 0, setFast = 0;
    QbAction last;
    V2 lastPos{0, 0};
    bool open = false;
    cpuGames(8, 37, [&](const PlaySim& s, bool fresh) {
      if (fresh) open = false;
      if (!s.qb || s.cfg.kick || s.cfg.place) return;
      const QbAction& a = s.qbAct;
      if (open && a.n != last.n) {
        // the last one's end: where he got to, if it ran its course
        if (!last.cont && last.kind != QbAct::Set && last.kind != QbAct::Throw && last.dur > 0 && s.t >= last.end() - 1e-9) {
          worstEnd = (std::max)(worstEnd, dist(lastPos, last.to));
          ended++;
        }
        open = false;
      }
      if (a.kind == QbAct::None || a.cont) return;
      if (!open) {
        open = true;
        last = a;
        const std::string k = qbActName(a.kind);
        seen[k]++;
        check(std::fabs(a.t0 - s.t) < 1e-9 && countEv(s, "pocket", s.t) >= 1, k + ": no pocket event as it starts");
        if (kMoveR.count(k)) {
          const Range& r = kMoveR.at(k);
          const double D = dist(a.to, a.from) * kYdM;
          check(a.dur >= r.tLo - SIM_DT / 2 - 1e-6 && a.dur <= r.tHi + SIM_DT / 2 + 1e-6, k + " planned for " + fx(a.dur) + " s (captures " + fx(r.tLo) + "-" + fx(r.tHi) + ")");
          check(D >= r.dLo * 0.5 - 0.01 && D <= r.dHi + 0.01, k + " planned over " + fx(D) + " m (captures " + fx(r.dLo) + "-" + fx(r.dHi) + ")");
          check(a.to.x <= s.los - 1.2 + 1e-9, k + " planned past the line");
        }
        if (a.kind == QbAct::Reset) check(std::fabs(a.dur - 0.5) < 1e-9 || a.dur >= 0.5, "a reset of " + fx(a.dur) + " s");
      }
      // on its path while he has the ball in the pocket (a bump is taken back at kTrackMax)
      if (s.ball.holder == s.qb && s.qb->state == EntState::QB && s.ball.mode == BallMode::Held) {
        worst = (std::max)(worst, dist(s.qb->pos, a.posAt(s.t)));
        lastPos = s.qb->pos;
        if (a.kind == QbAct::Set && s.t > a.end() + 0.05) {
          setSteps++;
          setFast += s.qb->speed() > 0.6;
        }
      }
    });
    check(worst < 0.55, "off his action's path by " + fx(worst) + " yd");
    // (a bump of up to 0.4 yd is taken back on his path; past that he takes it from where he is: PlaySim::qbRebase)
    check(ended > 200 && worstEnd < 0.45, "actions run their course: " + std::to_string(ended) + ", worst end " + fx(worstEnd) + " yd off");
    // (1 in 200 before 2026-11-29: a committed tackler has right of way to his place, and the bumps that puts on the
    // quarterback - taken back on his path at kTrackMax - came to 0.51 %; the 1.4 m hitch of 2026-11-30 sets him a step
    // nearer his line, among more of them: 0.72 %. 2026-11-30 round 3d: the steps come in a handful of bumps - his own
    // lineman driven back into him, or the back beside him - of 3 to 30 steps each, so eight games carry ten or so of
    // them; 24 games on seeds 37 / 101 / 202 came to 0.86 / 0.70 / 0.41 % (0.66 % pooled), and these eight 1.17 % alone,
    // 1.29 % in the suite's order: the bar is twice the pooled rate, above one game's lump)
    check(setSteps > 5000 && setFast < setSteps / 60, "moving while set: " + std::to_string(setFast) + " of " + std::to_string(setSteps) + " steps");
    for (const char* k : {"drop", "set", "hitch", "reset", "throw", "climb", "escape"})
      // (that each happens at all. The climb is the rare one: 5 in these eight games on the merged defaults in the suite's
      // order, 2026-12-10 - more on the league as created)
      check(seen[k] > (std::string(k) == "climb" ? 3 : 5), std::string("hardly a ") + k + ": " + std::to_string(seen[k]));
    check(seen["slideL"] + seen["slideR"] > 5, "hardly a slide");
  });

  t("qb throw: committed at the wind-up's start - released a wind-up later, his feet on the throw's step, late switches in their window", [&] {
    // the hands-part wind-up of the pack's throws by kind (PlaySim::windup): set / deep 0.33-0.47 s, quick and throwaway
    // 0.33-0.40, on the move 0.22-0.36, a shovel 0.17-0.25
    const std::map<std::string, std::pair<double, double>> kWind = {{"set", {0.33, 0.47}},   {"deep", {0.33, 0.47}}, {"quick", {0.33, 0.40}},
                                                                   {"away", {0.33, 0.40}},  {"move", {0.22, 0.36}}, {"shovel", {0.17, 0.25}}};
    std::map<std::string, int> kinds;
    int released = 0, hits = 0, switches = 0, stepsOk = 0, steps = 0;
    double plannedAt = -1, switchAng = 0;
    bool seenCommit = false, seenRelease = false;
    cpuGames(10, 41, [&](const PlaySim& s, bool fresh) {
      if (fresh) seenCommit = seenRelease = false, plannedAt = -1;
      if (!s.qb || s.cfg.kick || s.cfg.place) return;
      if (s.pendingThrow && !seenCommit) {
        seenCommit = true;
        const auto& p = *s.pendingThrow;
        const std::string k = throwKindName(p.kind);
        kinds[k]++;
        check(std::fabs(p.t0 - s.t) < 1e-9, "the commit's time is not its step");
        check(countEv(s, "windup", s.t) == 1, "no windup event at the commit");
        check(p.tgt0 == p.tgt && !p.switched && !p.user, "a fresh commit already switched");
        const auto w = kWind.at(k);
        check(p.at - p.t0 >= w.first - SIM_DT / 2 - 1e-6 && p.at - p.t0 <= w.second + SIM_DT / 2 + 1e-6, k + " wind-up " + fx(p.at - p.t0, 3) + " s");
        check(std::fabs(p.at - p.t0 - s.windup(s.qb, p.kind, false)) <= SIM_DT / 2 + 1e-9, "the wind-up is not windup()");
        check(s.qbAct.kind == QbAct::Throw && std::fabs(s.qbAct.end() - p.at) < 1e-9, "the throw's step is not the wind-up");
        plannedAt = p.at;
      }
      if (s.pendingThrow && s.pendingThrow->switched) {
        // (a switch is in its window and near the line the throw started on)
        const auto& p = *s.pendingThrow;
        if (std::fabs(p.switchT - s.t) < 1e-9) {
          switches++;
          check(p.switchT <= p.at - tune().switchLast + 1e-9, "a switch " + fx(p.at - p.switchT, 3) + " s before the release");
          switchAng = (std::max)(switchAng, std::acos((std::max)(-1.0, (std::min)(1.0, dot(norm(sub(p.tgt->pos, s.qb->pos)), fromAngle(s.qbAct.face))))) * 180 / 3.14159265358979);
          check(countEv(s, "throwswitch", s.t) == 1, "no throwswitch event");
        }
      }
      if (s.passThrown && seenCommit && !seenRelease) {
        seenRelease = true;
        if (!s.lastThrow) return;
        released++;
        const bool hit = countEv(s, "hitthrow", s.lastThrow->at) == 1;
        if (hit) {
          hits++;
          check(s.lastThrow->at >= plannedAt - 0.12 - 1e-9 && s.lastThrow->at <= plannedAt + 1e-9, "hit as he throws outside the arm's last 0.12 s");
        } else {
          check(s.lastThrow->at >= plannedAt - 1e-9 && s.lastThrow->at < plannedAt + SIM_DT + 1e-9, "released " + fx(s.lastThrow->at - plannedAt, 3) + " s off its plan");
        }
        if (s.lastThrow->kind != ThrowKind::Move && s.lastThrow->kind != ThrowKind::Shovel && !hit && s.qbAct.kind == QbAct::Throw && !s.qbAct.cont) {
          steps++;
          stepsOk += dist(s.qb->pos, s.qbAct.posAt(s.t)) < 0.3;
        }
      }
    });
    check(released > 500, "too few throws: " + std::to_string(released));
    check(kinds["set"] > 20 && kinds["quick"] > 20 && kinds["away"] > 5, "throw kinds: set " + std::to_string(kinds["set"]) + " quick " + std::to_string(kinds["quick"]) +
                                                                            " away " + std::to_string(kinds["away"]));
    check(steps > 300 && stepsOk >= steps * 0.98, "on the throw's step at the release: " + std::to_string(stepsOk) + " of " + std::to_string(steps));
    check(hits > 0 && hits < released / 5, "hit as he throws: " + std::to_string(hits) + " of " + std::to_string(released));
    check(switchAng <= tune().switchDeg + 0.5, "a switch " + fx(switchAng, 1) + " deg off the throw's line");
    (void)switches;
  });

  t("qb user: the press starts the wind-up (x userWind, never under the captures' 0.33 s), the stick is labelled, a late switch only in its window", [&] {
    // the wind-up a human gets: userWind of the CPU's, at least the captures' quickest hands-part (0.33 s set)
    int presses = 0, labelled = 0, switchesOk = 0, switchesLate = 0;
    for (uint32_t seed = 61; seed < 81 && presses < 6; seed++) {
      GameOptions o;
      o.seed = seed;
      Game g(*league[8], *league[9], o);
      g.phase = GamePhase::Scrimmage;
      g.ballOn = 30;
      auto sim = g.makePlay(*playById("dbl_curls"), *defById("nk_c3"), Side::Off);
      PlaySim& s = *sim;
      s.qbEyes.userMode = 0;  // (the wind-up's own contract: no head turn from his eyes - that cost is tested with qb vision)
      // the stick in the pocket after the drop: a slide to his left, then up, then let go - each labelled, continuous
      int k = 0;
      while (s.isLive() && !s.dropDone && k++ < 300) s.step();
      if (!s.isLive()) continue;
      const std::pair<V2, QbAct> sticks[] = {{V2{0, 1}, QbAct::SlideL}, {V2{1, 0}, QbAct::Climb}, {V2{0, 0}, QbAct::Set}};
      bool ok = true;
      for (const auto& st : sticks) {
        s.input.move = st.first;
        for (int j = 0; j < (st.second == QbAct::Set ? 90 : 30) && s.isLive(); j++) s.step();
        ok = ok && s.isLive() && s.qbAct.cont && s.qbAct.kind == st.second;
      }
      s.input.move = V2{0, 0};
      if (!s.isLive() || s.ball.holder != s.qb) continue;
      check(ok, "the stick's labels: got " + std::string(qbActName(s.qbAct.kind)));
      labelled++;
      // the press: the wind-up from the next step
      const double pressT = s.t;
      s.input.throwTo = "X";
      s.step();
      if (!s.pendingThrow) continue;
      const auto p = *s.pendingThrow;
      check(p.user && std::fabs(p.t0 - (pressT + SIM_DT)) < 1e-9, "the wind-up did not start on the press");
      const double w = p.at - p.t0;
      check(std::fabs(w - s.windup(s.qb, p.kind, true)) <= SIM_DT / 2 + 1e-9, "the human's wind-up is not windup(.., true)");
      if (p.kind == ThrowKind::Set || p.kind == ThrowKind::Deep) check(w >= 0.33 - SIM_DT / 2 - 1e-9 && w <= 0.38 + SIM_DT / 2, "a set throw's wind-up " + fx(w, 3));
      // a late switch: refused past its window or off the line, taken inside it
      for (const char* role : {"Z", "SLOT", "TE", "RB"}) {
        if (!s.pendingThrow || s.pendingThrow->switched) break;
        if (s.switchUserThrow(role)) {
          check(s.pendingThrow->switched && s.pendingThrow->tgt != p.tgt0 && s.pendingThrow->tgt0 == p.tgt0, "a switch not recorded");
          switchesOk++;
        }
      }
      while (s.isLive() && s.pendingThrow && s.t < s.pendingThrow->at - tune().switchLast + SIM_DT) s.step();
      if (s.pendingThrow) {
        for (const char* role : {"Z", "SLOT", "TE", "RB", "X"}) switchesLate += s.switchUserThrow(role);
      }
      double relT = -1;
      for (int j = 0; j < 60 && s.isLive() && relT < 0; j++) {
        s.step();
        if (s.passThrown) relT = s.t;
      }
      if (relT < 0) continue;  // (sacked in the wind-up)
      check(std::fabs(relT - p.at) < SIM_DT + 1e-9 || (s.lastThrow && s.lastThrow->switched), "press to release " + fx(relT - pressT, 3) + " s, planned " + fx(p.at - pressT, 3));
      presses++;
    }
    check(presses >= 3 && labelled >= 3, "too few presses: " + std::to_string(presses) + ", labelled " + std::to_string(labelled));
    check(switchesLate == 0, "a switch taken past its window");
    (void)switchesOk;
  });

  t("api: setUserSteer steers a player's man by his setting on his stick's steps only, and no one else", [&] {
    SteerBoost b;
    b.on = true;
    b.latMul = 1.2;
    b.brakeMul = 1.1;
    b.latAgiAtSpeed = 0.09;
    b.gripMul = 1.04;
    b.gripAgi = 0.09;
    // the law: steerVel is the sim's own law (steerLaw) for a CPU man and on a step his stick did not drive, the boosted law
    // capped to the sim's speed on one it did
    Rng r(3);
    int differ = 0;
    GameOptions go;
    go.seed = 5;
    Game g0(*league[0], *league[1], go);
    g0.phase = GamePhase::Scrimmage;
    std::unique_ptr<PlaySim> any = g0.makePlay(*playById("dbl_curls"), *defById("nk_c3"));  // (steerVel reads only the man)
    check(!any->setUserSteer(0, b), "a CPU-vs-CPU play has no player's slot to steer");
    for (int k = 0; k < 2000; k++) {
      Player pl;
      pl.r.speed = r.range(40, 99);
      pl.r.accel = r.range(40, 99);
      pl.r.agility = r.range(40, 99);
      pl.weightLb = r.range(170, 330);
      Ent e(&pl, Side::Def, "CB", V2{0, 0});
      e.strafing = r.chance(0.2);
      const double a0 = r.range(0, 2 * kPi), a1 = r.range(0, 2 * kPi), s0 = r.range(0, 1) * e.vmax, s1 = r.range(0, 1) * e.vmax;
      const V2 v0{std::cos(a0) * s0, std::sin(a0) * s0}, w{std::cos(a1) * s1, std::sin(a1) * s1};
      const V2 own = PlaySim::steerLaw(&e, v0, w, SIM_DT, nullptr);
      e.steer = b;
      e.stickDrove = true;
      check(dist(any->steerVel(&e, v0, w, SIM_DT), own) < 1e-12, "a CPU man was steered by a player's setting");
      e.userControlled = true;
      e.stickDrove = false;
      check(dist(any->steerVel(&e, v0, w, SIM_DT), own) < 1e-12, "a player's man was steered by his setting on a step his stick did not drive");
      e.stickDrove = true;
      V2 want = PlaySim::steerLaw(&e, v0, w, SIM_DT, &b);
      const double top = (std::max)(len(own), len(v0));
      if (len(want) > top) want = scale(want, top / len(want));
      const V2 got = any->steerVel(&e, v0, w, SIM_DT);
      check(dist(got, want) < 1e-12, "a player's man not steered by his setting, capped to the sim's speed");
      check(len(got) <= top + 1e-9, "a player's man steered faster than the sim's law");
      differ += dist(got, own) > 1e-9;
    }
    check(differ > 200, "the setting changed too few steps: " + std::to_string(differ));
    // in a play: the user's quarterback, the stick turning him about, with the setting and without; nobody else is touched
    auto run = [&](bool boost, int& mine, int& others, V2& qbAt) {
      GameOptions o;
      o.seed = 77;
      Game g(*league[4], *league[5], o);
      g.phase = GamePhase::Scrimmage;
      g.ballOn = 40;
      auto sim = g.makePlay(*playById("dbl_curls"), *defById("nk_c3"), Side::Off);
      for (int k = 0; k < 90 && sim->isLive(); k++) {
        if (boost) check(sim->setUserSteer(0, b), "no man in slot 0");
        sim->input.move = (k / 20) % 2 ? V2{-0.3, 1} : V2{-0.3, -1};
        sim->step();
      }
      mine = sim->qb->steerBoosted;
      others = 0;
      for (const Ent* e : sim->ents)
        if (e != sim->qb) others += e->steerBoosted;
      qbAt = sim->qb->pos;
    };
    int m1 = 0, o1 = 0, m0 = 0, o0 = 0;
    V2 at1, at0;
    run(true, m1, o1, at1);
    run(false, m0, o0, at0);
    std::printf("       (the user quarterback steered by his setting on %d of 90 steps, %d steps of anyone else's; without it %d / %d, %.2f yd apart at the end)\n", m1, o1, m0, o0,
                dist(at1, at0));
    check(m1 > 10 && o1 == 0 && m0 == 0 && o0 == 0, "the setting steered the wrong men");
    check(dist(at1, at0) > 0.01, "the setting changed nothing about how he moved");
  });

  t("api: user-controlled defender + switchUser", [&] {
    GameOptions o;
    o.seed = 31;
    Game g(*league[10], *league[11], o);
    g.phase = GamePhase::Scrimmage;
    g.ballOn = 50;
    auto sim = g.makePlay(*playById("dbl_iz"), *defById("base_c3"), Side::Def);
    check(sim->user && sim->user->side == Side::Def && sim->user->role == "MLB", "user should start on MLB");
    int steps = 0;
    while (sim->isLive() && steps++ < 2400) {
      sim->input.move = V2{-1, 0};
      sim->input.sprint = true;
      if (steps == 30) sim->input.switchReq = true;
      sim->step();
    }
    int nUser = 0;
    for (const Ent* e : sim->ents) nUser += e->userControlled ? 1 : 0;
    check(nUser == 1, "exactly one user-controlled entity");
    check(!sim->isLive() || steps >= 2400, "loop exit");
  });

  t("api: special teams return flights", [&] {
    GameOptions o;
    o.seed = 41;
    Game g(*league[12], *league[13], o);
    const SpecialResult k = g.kickoff();
    check(k.flight.has_value() && !k.desc.empty(), "kickoff flight");
    g.phase = GamePhase::Scrimmage;
    g.ballOn = 70;
    const SpecialResult fg = g.fieldGoal();
    check(fg.flight.has_value() && fg.flight->good.has_value(), "fg flight with good flag");
    check(fmtClock(65.2) == "1:06" && fmtClock(0) == "0:00", "fmtClock " + fmtClock(65.2));
  });

  // ---------------- pre-snap adjustments (hot routes, protection, shifts, defensive assignments, audibles)
  auto scrimmage = [&](uint32_t seed, int a, int b) {
    GameOptions o;
    o.seed = seed;
    auto g = std::make_unique<Game>(*league[a], *league[b], o);
    g->phase = GamePhase::Scrimmage;
    g->ballOn = 35;
    return g;
  };

  t("presnap: hot routes rebuild the route and the QB's reads", [&] {
    auto g = scrimmage(51, 2, 3);
    auto sim = g->makePlay(*playById("dbl_curls"), *defById("nk_c3"), Side::Off, false);
    Ent* x = sim->offRole("X");
    Ent* rb = sim->offRole("RB");
    check(x->routeName == "curl" && rb->routeName == "checkdown", "called routes " + x->routeName + " " + rb->routeName);
    check(sim->hotRoute(x, "go"), "hot route refused");
    check(x->routeName == "go" && x->state == EntState::Route && x->route.back().x - sim->los > 40, "go route not rebuilt");
    check(sim->hotRoute(rb, "block") && rb->state == EntState::PassBlock, "RB kept in");
    bool hasRb = false;
    for (const std::string& r : sim->readOrder) hasRb = hasRb || r == "RB";
    check(!hasRb, "a blocker stays in the read order");
    check(!sim->hotRoute(sim->offRole("LT"), "go") && !sim->hotRoute(sim->qb, "go"), "linemen and the QB have no routes");
    check(!sim->hotRoute(x, "nonsense"), "unknown route accepted");
    sim->step();
    check(!sim->hotRoute(x, "slant"), "hot route after the snap");
    const PlayResult& r = sim->runToEnd();
    check(r.target == nullptr || r.target != rb->p, "threw to a blocker");
    auto run = g->makePlay(*playById("dbl_iz"), *defById("nk_c3"), Side::Off);
    check(!run->hotRoute(run->offRole("X"), "go"), "hot route on a run play");
  });

  t("presnap: shifts walk players over, blocking re-sets at the snap", [&] {
    auto g = scrimmage(61, 4, 5);
    auto sim = g->makePlay(*playById("dbl_mesh"), *defById("base_c3"), Side::Def, false);
    Ent* le = sim->defRole("LE");
    const double y0 = le->pos.y;
    sim->adjustLine(PlaySim::LineAdj::ShiftL);
    check(le->shiftTo && std::fabs(le->shiftTo->y - (y0 + 1.35)) < 1e-9, "shift target");
    for (int i = 0; i < 60 && le->shiftTo; ++i) sim->presnapStep(1.0 / 60);
    check(!le->shiftTo && std::fabs(le->pos.y - (y0 + 1.35)) < 1e-9, "did not arrive in a second");
    check(sim->t == 0 && sim->preSnap(), "presnap clock moved the play clock");
    sim->adjustLine(PlaySim::LineAdj::Base);
    sim->adjustLBs(PlaySim::LineAdj::Pinch);
    sim->adjustShell(PlaySim::ShellAdj::Disguise);
    sim->step();  // the snap: everyone at his spot
    check(std::fabs(le->pos.y - y0) < 1e-9, "base did not walk him back");
    for (const Ent* e : sim->ents) check(!e->shiftTo, e->role + " still shifting after the snap");
    sim->runToEnd();
    // a slide: the line picks different men
    auto pick = [&](int slide) {
      auto s = g->makePlay(*playById("dbl_mesh"), *defById("nk_c0"), std::nullopt, false);
      s->setProtection(slide, false);
      s->step();
      std::string out;
      for (const Ent* e : s->off)
        if (e->isOL) out += e->role + ">" + (e->blockTarget ? e->blockTarget->role : std::string("-")) + " ";
      return out;
    };
    check(pick(1) != pick(-1), "a slide left and right block the same men: " + pick(1) + " / " + pick(-1));
  });

  // the protection as called (Sim/Trenches.cpp): every rusher has one man or is listed as unblocked, under the play's own
  // call and under every slide and Mike the user can call
  t("protection: every rusher on a called protection has exactly one blocker or is reported unblocked", [&] {
    auto g = scrimmage(63, 4, 5);
    const char* plays[] = {"dbl_mesh", "trips_flood", "dbl_curls", "trips_dagger", "dbl_slants"};
    const char* calls[] = {"nk_c0", "base_c3", "nk_c1", "nk_c3"};
    int n = 0, unb = 0, rules = 0;
    for (const char* pl : plays)
      for (const char* dc : calls)
        for (int v = 0; v < 6; ++v) {
          if (!playById(pl) || !defById(dc)) continue;
          auto s = g->makePlay(*playById(pl), *defById(dc), std::nullopt, (v & 1) != 0);
          check(!s->protRules() && s->slide == 0, std::string(pl) + ": the play's own call is not the old rule");
          if (v == 2) s->setSlide(1);
          if (v == 3) s->setSlide(-1), s->setSlide(-1);  // (twice: the full slide)
          if (v == 4) s->cycleMike();
          if (v == 5) s->setSlide(1), s->cycleMike(), s->cycleMike();
          if (v == 3) check(s->prot.full, "the same way twice is no full slide");
          rules += s->protRules();
          for (int when = 0; when < 2; ++when) {
            if (when == 0) s->previewBlocks();
            else s->step();  // (the snap: the line re-set)
            int rushers = 0;
            for (const Ent* d : s->def) {
              if (d->state != EntState::Rush) continue;
              rushers++;
              int by = 0;
              for (const Ent* b : s->off) by += (when == 0 ? b->blockTarget : b->snapTarget) == d;  // (in play blockers re-target: the snap's)
              const bool listed = std::find(s->prot.unblocked.begin(), s->prot.unblocked.end(), d) != s->prot.unblocked.end();
              check(by == 1 || (by == 0 && listed), std::string(pl) + " v. " + dc + " variant " + std::to_string(v) + ": " + d->role + " has " + std::to_string(by) +
                                                       " blockers" + (listed ? " and is listed unblocked" : ""));
              check(!(by == 1 && listed), d->role + " blocked and listed unblocked");
              n++;
              unb += by == 0;
            }
            check(static_cast<int>(s->prot.rows.size()) == rushers, "protection rows " + std::to_string(s->prot.rows.size()) + " for " + std::to_string(rushers) + " rushers");
          }
        }
    check(n > 300 && rules > 0, "too few rushers looked at: " + std::to_string(n));
    std::printf("    (%d rushers, %d unblocked by the call)\n", n, unb);
  });

  // the CPU's pass rush through the user's contest (Tune::cpuMoves, Sim/Trenches.cpp): every pass-rush shed is a move the
  // rusher won, and it is the move the shed carries (before: the hazard's shed, its move a label picked after the fact)
  t("rush contest: the move recorded on a shed is the move that won (Tune::cpuMoves)", [&] {
    struct Keep {
      double was = tune().cpuMoves;
      ~Keep() { setTune("cpuMoves", was); }
    } keep;
    setTune("cpuMoves", 1);
    auto g = scrimmage(65, 8, 9);
    const char* plays[] = {"dbl_mesh", "trips_flood", "dbl_curls", "trips_dagger", "dbl_slants"};
    const char* calls[] = {"nk_c0", "base_c3", "nk_c1", "nk_c3"};
    int sheds = 0, tries = 0, wins = 0;
    std::map<std::string, int> moves;
    for (int i = 0; i < 160; ++i) {
      const OffPlay* op = playById(plays[i % 5]);
      const DefCall* dc = defById(calls[(i / 5) % 4]);
      if (!op || !dc) continue;
      auto s = g->makePlay(*op, *dc, std::nullopt, (i / 20) % 2 != 0);
      s->runToEnd();
      for (const PlaySim::RushTry& r : s->rushTries) tries++, wins += r.won, moves[r.move]++;
      for (const PlaySim::ShedNote& sh : s->shedNotes) {
        if (!sh.passPro || sh.move == "release") continue;  // (a rep let go at a catch away from the quarterback: no rush win)
        const PlaySim::RushTry* last = nullptr;
        for (const PlaySim::RushTry& r : s->rushTries)
          if (r.d == sh.d && r.t <= sh.t + 1e-9) last = &r;
        check(last != nullptr, "a pass rush shed (" + sh.move + " at " + fx(sh.t) + " s) with no move tried before it");
        check(last->won && last->move == sh.move, "shed as " + sh.move + " at " + fx(sh.t) + " s, but his last move was " + last->move + (last->won ? " (won)" : " (stoned)"));
        sheds++;
      }
    }
    check(sheds > 30 && tries > sheds, "too few sheds / moves: " + std::to_string(sheds) + " / " + std::to_string(tries));
    // (the moves vary: none of them is most of the CPU's)
    for (auto& kv : moves) check(kv.second * 2 < tries, kv.first + " is " + std::to_string(kv.second) + " of " + std::to_string(tries) + " moves");
    std::printf("    (%d sheds, %d moves, %d won)\n", sheds, tries, wins);
  });

  t("protection: a slide blocks gaps, the Mike called is the line's, reset is the old rule", [&] {
    auto g = scrimmage(64, 6, 7);
    auto names = [](const PlaySim& s) {
      std::string o;
      for (const Ent* e : s.off)
        if (e->state == EntState::PassBlock) o += e->role + ">" + (e->blockTarget ? e->blockTarget->role : std::string("-")) + " ";
      return o;
    };
    auto base = g->makePlay(*playById("dbl_mesh"), *defById("nk_c0"), std::nullopt, false);
    base->previewBlocks();
    const std::string b0 = names(*base);
    for (int dir : {1, -1}) {
      auto s = g->makePlay(*playById("dbl_mesh"), *defById("nk_c0"), std::nullopt, false);
      s->setSlide(dir);
      s->previewBlocks();
      // every slide-side lineman's man is in his gap (his own spot to the next man's toward the slide)
      std::vector<const Ent*> ol;
      for (const Ent* e : s->off)
        if (e->isOL) ol.push_back(e);
      std::sort(ol.begin(), ol.end(), [dir](const Ent* a, const Ent* b) { return a->pos.y * dir < b->pos.y * dir; });
      for (size_t i = 0; i < ol.size(); ++i) {
        const Ent* e = ol[i];
        if ((e->pos.y - s->by) * dir < -0.3) continue;
        const double lo = e->pos.y * dir - 0.4;
        const double hi = (i + 1 < ol.size() ? ol[i + 1]->pos.y * dir : e->pos.y * dir + 2.0) - 0.4;
        auto inGap = [&](const Ent* d) { return d && d->pos.y * dir >= lo - 1e-9 && d->pos.y * dir < hi - 1e-9; };
        bool someone = false;
        for (const Ent* d : s->def) someone = someone || (d->state == EntState::Rush && inGap(d));
        check(!someone || inGap(e->blockTarget), e->role + " did not take the man in his gap: " + names(*s));
      }
      s->setProtection(0, false);
      s->idMike(nullptr);
      check(!s->protRules(), "reset left the protection's rules on");
      s->previewBlocks();
      check(names(*s) == b0, "reset is not the old rule: " + names(*s) + " / " + b0);
    }
    // the Mike called, blitzing: somebody has him (the line when a lineman is free within reach, else a back)
    auto m = g->makePlay(*playById("dbl_mesh"), *defById("base_c3"), std::nullopt, false);
    Ent* mlb = m->defRole("MLB");
    check(mlb && m->assignDefender(mlb, PlaySim::DefAssign::Blitz), "no Mike to blitz");
    check(m->idMike(mlb) && m->prot.mike == mlb, "the Mike was not called");
    m->previewBlocks();
    const Ent* who = nullptr;
    for (const Ent* e : m->off)
      if (e->blockTarget == mlb) who = e;
    check(who != nullptr, "the Mike called and blitzing has nobody: " + names(*m));
    check(!m->idMike(m->defRole("LE")), "a down lineman called as the Mike");
  });

  t("presnap: defensive assignments (blitz, spy, zones, man) play out", [&] {
    auto g = scrimmage(71, 6, 7);
    auto sim = g->makePlay(*playById("trips_flood"), *defById("base_c3"), Side::Def, false);
    Ent* mlb = sim->defRole("MLB");
    Ent* ss = sim->defRole("SS");
    Ent* fs = sim->defRole("FS");
    Ent* le = sim->defRole("LE");
    check(sim->assignDefender(mlb, PlaySim::DefAssign::Blitz) && mlb->state == EntState::Rush, "blitz");
    check(sim->assignDefender(ss, PlaySim::DefAssign::Spy) && ss->state == EntState::Spy, "spy");
    check(sim->assignDefender(le, PlaySim::DefAssign::Flat) && le->state == EntState::Zone && le->zone.rfind("flat", 0) == 0, "zone drop");
    check(sim->assignDefender(fs, PlaySim::DefAssign::Man) && fs->state == EntState::Man && fs->man, "man");
    // the protection picks him up as he comes (a blocker sets on him or engages him)
    bool picked = false;
    while (sim->isLive() && sim->t < 2.0 && !picked) {
      sim->step();
      for (const Ent* e : sim->off) picked = picked || e->blockTarget == mlb || e->engaged == mlb;
    }
    check(picked, "nobody picked up the blitzing linebacker");
    const PlayResult& r = sim->runToEnd();
    check(r.duration > 0, "play did not run");
  });

  t("presnap: motion moves the receiver and his route, a man defender travels with him", [&] {
    auto g = scrimmage(91, 10, 11);
    auto sim = g->makePlay(*playById("dbl_slants"), *defById("nk_c1"), Side::Off, false);
    Ent* z = sim->offRole("Z");
    Ent* cb = nullptr;
    for (Ent* d : sim->def)
      if (d->state == EntState::Man && d->man == z) cb = d;
    check(cb != nullptr, "nobody manned up on Z in cover 1");
    const double zy = z->pos.y, cy = cb->pos.y, r0 = z->route.back().y;
    check(sim->motion(z, 6), "motion refused");
    check(z->shiftTo && std::fabs(z->shiftTo->y - (zy + 6)) < 1e-9, "receiver target");
    check(std::fabs(z->route.back().y - (r0 + 6)) < 1.6, "route did not move with him");
    check(cb->shiftTo && std::fabs(cb->shiftTo->y - (cy + 6)) < 1e-9, "man defender did not travel");
    sim->previewBlocks();
    const PlayResult& r = sim->runToEnd();
    check(r.duration > 0, "play did not run");
  });

  t("presnap: adjusted plays stay deterministic, flip mirrors the formation", [&] {
    auto play = [&](bool flip) {
      auto g = scrimmage(81, 8, 9);
      auto sim = g->makePlay(*playById("trips_dagger"), *defById("nk_c1"), std::nullopt, flip);
      sim->hotRoute(sim->offRole("TE"), "corner");
      sim->setProtection(-1, true);
      sim->adjustShell(PlaySim::ShellAdj::Press);
      sim->adjustLine(PlaySim::LineAdj::Spread);
      for (int i = 0; i < 30; ++i) sim->presnapStep(1.0 / 60);
      const double xY = sim->offRole("X")->pos.y - sim->by;
      const PlayResult& r = sim->runToEnd();
      return std::make_pair(xY, fx(r.endX, 6) + "/" + std::to_string(r.events.size()) + "/" + fx(r.duration, 6));
    };
    const auto a = play(false), b = play(false), c = play(true);
    check(a.second == b.second, a.second + " vs " + b.second);
    check(std::fabs(a.first + c.first) < 1e-9, "flip did not mirror X");
  });

  // ---- realism plan, phase 1 regressions
  t("realism: passes stay on the field (no ball past the end line or sidelines, sane apex)", [&] {
    double maxX = 0, maxZ = 0, maxAirYd = 0;
    for (int i = 0; i < 160; ++i) {
      auto g = scrimmage(700 + i, i % 32, (i + 5) % 32);
      g->ballOn = i % 2 ? 40 : 75;  // a long field and the red zone
      auto sim = g->makePlay(*playById(i % 3 ? "empty_verts" : "dbl_postwheel"), *defById(i % 2 ? "nk_c3" : "base_c1"));
      while (sim->isLive()) {
        sim->step();
        if (sim->ball.mode == BallMode::Air) {
          maxX = (std::max)(maxX, sim->ball.pos.x);
          maxZ = (std::max)(maxZ, sim->ball.pos.z);
        }
      }
      maxAirYd = (std::max)(maxAirYd, static_cast<double>(sim->result->airYards));
    }
    check(maxX <= END_LINE + 1.6, "ball in the air reached x=" + fx(maxX, 1));
    check(maxZ <= 33, "pass apex " + fx(maxZ, 1) + " yd (30 m = 32.8 yd)");
    check(maxAirYd <= 85, "air yards " + fx(maxAirYd, 0));
  });

  t("realism: starters stay in (no QB change within a possession without an injury)", [&] {
    int swaps = 0;
    for (int gi = 0; gi < 6; ++gi) {
      GameOptions o;
      o.seed = 900 + gi;
      Game g(*league[gi], *league[gi + 10], o);
      int lastQb = -1, lastPoss = -1;
      g.onPlayResult = [&](const PlaySim& sim, const PlayResult&) {
        if (sim.qb->p->pos != Pos::QB) return;  // (a wildcat snap: the back took it)
        const int qid = sim.qb->p->id;
        const bool hurt = lastQb >= 0 && sim.qb->p->id != lastQb;
        if (hurt && lastPoss == static_cast<int>(g.poss)) {
          bool starterHurt = false;
          for (const auto& p : g.offense().roster)
            if (p->id == lastQb && p->injuredWeeks > 0) starterHurt = true;
          if (!starterHurt) {
            swaps++;
            const Player* was = nullptr;
            for (const auto& p : g.offense().roster)
              if (p->id == lastQb) was = p.get();
            std::printf("       (swap: game %d q%d clock %.0f score %d-%d, QB %d -> %d, the starter: injured %d fatigue %.2f)\n", gi, g.q, g.clock, g.score.home,
                        g.score.away, lastQb, qid, was ? was->injuredWeeks : -1, was ? was->fatigue : -1.0);
            for (const auto& p : g.offense().roster)
              if (p->pos == Pos::QB)
                std::printf("         QB %d ovr %d injured %.1f onFieldLast %d fatigue %.2f\n", p->id, p->ovr, static_cast<double>(p->injuredWeeks), p->onFieldLast ? 1 : 0, p->fatigue);
            std::printf("         this play: %s (formation %s)\n", sim.cfg.offPlay->id.c_str(), sim.cfg.offPlay->formation.c_str());
            std::printf("         last plays: %s | %s\n", g.log.size() > 1 ? g.log[g.log.size() - 2].desc.c_str() : "", g.log.empty() ? "" : g.log.back().desc.c_str());
          }
        }
        lastQb = qid;
        lastPoss = static_cast<int>(g.poss);
      };
      g.simToEnd();
    }
    check(swaps == 0, std::to_string(swaps) + " QB swaps within possessions");
  });

  t("realism: offensive linemen do not block far downfield on breakaways", [&] {
    double deepest = -99;
    for (int i = 0; i < 300; ++i) {
      auto g = scrimmage(1300 + i, i % 32, (i + 9) % 32);
      g->ballOn = 20 + (i % 5) * 10;
      auto sim = g->makePlay(*playById(i % 2 ? "trips_draw" : "i_power"), *defById("nk_c3"));
      deepest = (std::max)(deepest, sim->runToEnd().olBlockDepth);
    }
    check(deepest <= 17, "an OL was still blocking " + fx(deepest, 1) + " yd past the line");
  });

  t("realism: flags come from the play (holding on a blocker, interference on a defender)", [&] {
    double hold = 0, n = 0;
    int badHold = 0, badDpi = 0, dpiSeen = 0;
    for (int i = 0; i < 400; ++i) {
      auto g = scrimmage(1700 + i, i % 32, (i + 13) % 32);
      g->ballOn = 25 + (i % 4) * 10;
      auto sim = g->makePlay(*playById(i % 3 == 0 ? "i_power" : i % 3 == 1 ? "empty_verts" : "dbl_slants"), *defById(i % 2 ? "nk_c3" : "base_c1"));
      const PlayResult& r = sim->runToEnd();
      hold += r.foulHold.p;
      n++;
      if (r.foulHold.p > 0 && (!r.foulHold.by || !g->offense().hasPlayer(r.foulHold.by))) badHold++;
      if (r.foulDpi.p > 0) {
        dpiSeen++;
        if (!r.foulDpi.by || !g->defense().hasPlayer(r.foulDpi.by)) badDpi++;
      }
    }
    check(badHold == 0, std::to_string(badHold) + " holding risks not on an offensive player");
    check(badDpi == 0, std::to_string(badDpi) + " interference risks not on a defender");
    check(dpiSeen > 0, "no pass interference risk in 400 plays");
    check(hold / n > 0.01 && hold / n < 0.08, "holding risk per play " + fx(hold / n, 3));
  });

  t("playbooks: every team has its own full book, and every play in it can be run", [&] {
    std::set<std::string> offSchemes, defSchemes, sizes;
    for (const auto& tm : league) {
      check(!tm->offScheme.empty() && !tm->defScheme.empty(), tm->abbr + " has no scheme");
      const OffBook& ob = offBookFor(*tm);
      const DefBook& db = defBookFor(*tm);
      offSchemes.insert(ob.scheme);
      defSchemes.insert(db.scheme);
      sizes.insert(std::to_string(ob.plays.size()) + "/" + std::to_string(db.calls.size()));
      check(ob.formations.size() >= 9, tm->abbr + " offense has " + std::to_string(ob.formations.size()) + " formations");
      // (an NFL / Madden-sized book: 250-400 offensive plays from 25-35 sets, 250-350 defensive calls)
      check(ob.plays.size() >= 300, tm->abbr + " offense has " + std::to_string(ob.plays.size()) + " plays");
      check(ob.formations.size() >= 20, tm->abbr + " offense has only " + std::to_string(ob.formations.size()) + " sets");
      check(db.sets.size() >= 10 && db.calls.size() >= 240, tm->abbr + " defense has " + std::to_string(db.calls.size()) + " calls");
      {
        std::set<std::string> concepts, kinds;
        for (const OffPlay* p : ob.plays) {
          concepts.insert(p->conceptName);
          kinds.insert(playCatName(p->cat));
          check(!p->conceptName.empty() && !p->desc.empty() && !p->personnel.empty(), p->id + " lacks its play-call screen info");
        }
        check(concepts.size() >= 45, tm->abbr + " book has only " + std::to_string(concepts.size()) + " distinct concepts");
        check(kinds.count("Run") && kinds.count("Pass") && kinds.count("PA") && kinds.count("Screen"), tm->abbr + " book lacks a kind of play");
        std::set<std::string> covers, pressures;
        for (const DefCall* d : db.calls) {
          covers.insert(d->coverLabel);
          pressures.insert(d->pressure);
          check(!d->frontLabel.empty() && !d->coverLabel.empty() && !d->pressure.empty() && !d->desc.empty(), d->id + " lacks its play-call screen info");
        }
        check(covers.size() >= 14 && pressures.size() >= 5, tm->abbr + " defense: " + std::to_string(covers.size()) + " coverages, " + std::to_string(pressures.size()) + " pressure kinds");
      }
      bool goalLine = false, runs = false, pa = false;
      for (const std::string& f : ob.formations) check(ob.playsIn(f).size() >= 6, tm->abbr + " " + f + " has too few plays");
      for (const OffPlay* p : ob.plays) {
        const Formation* f = formationById(p->formation);
        check(f != nullptr, p->id + " formation missing");
        goalLine = goalLine || f->personnel == "22";
        runs = runs || p->type == PlayType::Run;
        pa = pa || p->type == PlayType::PlayAction;
        // every read is an eligible man in the formation with a route
        for (const std::string& r : p->reads) {
          bool inForm = false;
          for (const FormationSlot& s : f->slots) inForm = inForm || s.role == r;
          check(inForm, p->id + " reads " + r + " who is not in " + f->id);
          const std::string* rt = p->routeFor(r);
          check(rt && *rt != "block" && routeByName(*rt), p->id + " reads " + r + " without a route");
        }
        for (const auto& kv : p->routes) check(routeByName(kv.second) != nullptr, p->id + " unknown route " + kv.second);
        if (p->type != PlayType::Run && p->type != PlayType::Screen) check(p->reads.size() >= 2, p->id + " has one read");
      }
      check(goalLine && runs && pa, tm->abbr + " book lacks the goal line set, runs or play action");
    }
    check(offSchemes.size() == 8 && defSchemes.size() == 5, "every scheme is someone's");
    check(sizes.size() >= 24, "books are not each team's own: only " + std::to_string(sizes.size()) + " distinct sizes");
  });

  t("playbooks: the CPU calls only from its own book, the 3-4 lines up with three down", [&] {
    auto g = scrimmage(4100, 1, 4);
    const OffBook& ob = offBookFor(g->offense());
    for (int i = 0; i < 300; i++) {
      g->down = 1 + i % 3;
      g->toGo = 1 + i % 12;
      g->ballOn = 20 + (i * 7) % 75;
      const OffPlay* p = g->cpuOffense();
      check(p->type == PlayType::Kneel || p->type == PlayType::Spike || ob.has(p), p->id + " is not in the " + ob.name + " book");
      const DefCall* d = g->cpuDefense(*p);
      check(defBookFor(g->defense()).has(d) || d->set.empty(), d->id + " is not in the defense's book");
    }
    for (const DefCall& d : DEF_PLAYS()) {
      if (d.front != Front::Base34) continue;
      auto sim = g->makePlay(*playById("dbl_iz"), d);
      int dl = 0, olb = 0;
      for (const Ent* e : sim->def) {
        dl += e->isDL;
        olb += e->role == "LOLB" || e->role == "ROLB";
      }
      check(dl == 3 && olb == 2, d.id + " has " + std::to_string(dl) + " down linemen");
      sim->runToEnd();
      break;
    }
  });

  // ---- the expanded playbook's mechanics (2026-11-22)
  auto findPlay = [&](const std::function<bool(const OffPlay&)>& f) -> const OffPlay* {
    for (const OffPlay& p : OFF_PLAYS())
      if (f(p)) return &p;
    return nullptr;
  };
  t("playbook mechanics: a gap run's pullers pull and kick out / wrap; a lead back leads", [&] {
    const OffPlay* ctr = findPlay([](const OffPlay& p) { return p.conceptName == "Counter GT" && !p.stock && formationById(p.formation)->qbDepth < 2; });
    check(ctr != nullptr, "no counter play");
    if (!ctr) return;
    int pulls = 0, snaps = 0, onMan = 0;
    for (int i = 0; i < 60; i++) {
      auto g = scrimmage(9100 + i, i % 32, (i + 5) % 32);
      auto sim = g->makePlay(*ctr, *defById(i % 2 ? "base_c3" : "nk_c3"));
      std::vector<Ent*> men;
      std::vector<double> y0;
      sim->step(SIM_DT);
      for (Ent* e : sim->off)
        if (std::string(sim->runJob(e)) != "" && e->isOL) men.push_back(e), y0.push_back(e->pos.y);
      snaps++;
      while (sim->isLive() && sim->t < 1.1) sim->step(SIM_DT);
      for (size_t k = 0; k < men.size(); k++) {
        if (std::fabs(men[k]->pos.y - y0[k]) > 1.8 && men[k]->pos.x < sim->los + 1.5) pulls++;
        if (men[k]->engaged) onMan++;
      }
      if (sim->isLive()) sim->runToEnd();
    }
    std::printf("       (%d snaps: %d linemen pulled 1.8+ yd down the line in 1.1 s, %d were on their man)\n", snaps, pulls, onMan);
    check(pulls >= snaps / 2, "counter GT: only " + std::to_string(pulls) + " pulls in " + std::to_string(snaps) + " snaps");
    auto g = scrimmage(9200, 3, 4);
    auto sim = g->makePlay(*playById("i_iso"), *defById("base_c3"));
    sim->step(SIM_DT);
    Ent* fb = sim->offRole("FB");
    check(fb && std::string(sim->runJob(fb)) == "lead" && fb->blockTarget && !fb->blockTarget->isDL, "iso: the fullback leads for a linebacker");
  });

  t("playbook mechanics: the zone read leaves the end unblocked and the quarterback keeps it when he squeezes", [&] {
    const OffPlay* zr = findPlay([](const OffPlay& p) { return p.run && p.run->read == "end"; });
    check(zr != nullptr, "no zone read");
    if (!zr) return;
    int keeps = 0, gives = 0, blocked = 0, qbRush = 0;
    for (int i = 0; i < 80; i++) {
      auto g = scrimmage(9300 + i, i % 32, (i + 9) % 32);
      auto sim = g->makePlay(*zr, *defById(i % 2 ? "base_c3" : "nk_c1"));
      while (sim->isLive() && sim->t < 0.6) sim->step(SIM_DT);
      if (sim->readEnt && !sim->readEnt->engagedBy.empty()) blocked++;
      const PlayResult& r = sim->runToEnd();
      if (sim->qbKept) {
        keeps++;
        qbRush += r.rusher == sim->qb->p;
      } else gives++;
    }
    check(blocked == 0, std::to_string(blocked) + " read ends blocked before the mesh");
    check(keeps >= 15 && gives >= 15, "zone read: " + std::to_string(keeps) + " keeps, " + std::to_string(gives) + " gives");
    check(qbRush == keeps, "a keep is the quarterback's run");
  });

  t("playbook mechanics: an RPO is thrown when the conflict defender is out of the play, and then it is a pass", [&] {
    const OffPlay* rp = findPlay([](const OffPlay& p) { return p.run && p.run->read == "rpo" && !p.run->rpo.empty(); });
    check(rp != nullptr, "no RPO");
    if (!rp) return;
    int thrown = 0, passes = 0, released = 0, n = 0;
    for (int i = 0; i < 80; i++) {
      auto g = scrimmage(9400 + i, i % 32, (i + 3) % 32);
      auto sim = g->makePlay(*rp, *defById(i % 3 == 0 ? "nk_c1" : i % 3 == 1 ? "nk_c3" : "base_c2"));
      const PlayResult& r = sim->runToEnd();
      n++;
      if (sim->rpoThrow) {
        thrown++;
        passes += r.kind == PlayKind::Pass || r.interception;
        released += sim->passThrown;
        // (a quarterback brought down in the windup, the ball never out, is a run for a loss: no passer then)
        check(!sim->passThrown || r.passer == sim->qb->p, "an RPO throw has a passer");
      } else check(r.kind == PlayKind::Run, "an RPO handed off is a run");
    }
    check(thrown > 5 && thrown < n - 5, "RPO thrown " + std::to_string(thrown) + " of " + std::to_string(n));
    check(passes == released, "every RPO throw is scored a pass");
  });

  t("playbook mechanics: the jet man is snapped at full speed and takes the sweep on the move", [&] {
    const OffPlay* js = findPlay([](const OffPlay& p) { return p.run && p.run->jet && p.motion; });
    check(js != nullptr, "no jet sweep");
    if (!js) return;
    double vSum = 0, tSum = 0;
    int got = 0;
    for (int i = 0; i < 40; i++) {
      auto g = scrimmage(9500 + i, i % 32, (i + 7) % 32);
      auto sim = g->makePlay(*js, *defById("base_c3"));
      Ent* jm = sim->offRole(js->motion->role);
      sim->step(SIM_DT);
      vSum += jm->speed();
      while (sim->isLive() && sim->t < 3 && sim->ball.holder != jm) sim->step(SIM_DT);
      if (sim->ball.holder == jm) got++, tSum += sim->t;
      if (sim->isLive()) sim->runToEnd();
    }
    check(vSum / 40 > 5.0, "the jet man is at " + fx(vSum / 40) + " yd/s at the snap");
    check(got >= 36, "the jet man got the ball on " + std::to_string(got) + " of 40");
    check(got == 0 || tSum / got < 1.6, "the jet handoff at " + fx(tSum / (std::max)(1, got)) + " s");
  });

  t("playbook mechanics: zone blitzes drop a lineman, fire zones keep three deep, disguises show the other shell", [&] {
    auto g = scrimmage(9600, 2, 6);
    int checked = 0;
    for (const DefCall& d : DEF_PLAYS()) {
      if (d.front == Front::Goalline) continue;
      auto sim = g->makePlay(*playById("dbl_mesh"), d);
      int rush = 0, deep = 0;
      for (const Ent* e : sim->def) {
        rush += e->state == EntState::Rush;
        deep += e->deepRole;
        if (std::find(d.drop.begin(), d.drop.end(), e->role) != d.drop.end())
          check(e->state == EntState::Zone || e->state == EntState::Man, d.id + ": the dropping " + e->role + " is not in coverage");
      }
      check(rush == d.rushers(), d.id + " rushes " + std::to_string(rush) + ", rushers() says " + std::to_string(d.rushers()));
      if (d.coverage == Coverage::C3Fire || d.coverage == Coverage::C3) check(deep == 3, d.id + " has " + std::to_string(deep) + " deep");
      if (d.coverage == Coverage::C4 && d.tech != CoverTech::Prevent) check(deep == 4, d.id + " has " + std::to_string(deep) + " deep in quarters");
      if (d.rotate && d.coverage == Coverage::C3) {
        const Ent* fs = sim->defRole("FS");
        const Ent* ss = sim->defRole("SS");
        check(fs && ss && fs->pos.x > sim->los + 10 && ss->pos.x > sim->los + 10, d.id + ": a Cover 3 rotate shows two high");
      }
      checked++;
    }
    check(checked > 500, "only " + std::to_string(checked) + " calls checked");
  });

  t("playbook mechanics: a new play type gives the same result twice from the same seed", [&] {
    for (const char* kind : {"rpo", "end", "jet"}) {
      const OffPlay* p = findPlay([&](const OffPlay& x) { return x.run && (std::string(kind) == "jet" ? x.run->jet : x.run->read == kind); });
      if (!p) continue;
      auto run = [&]() {
        auto g = scrimmage(9700, 1, 2);
        auto sim = g->makePlay(*p, *defById("nk_c3"));
        const PlayResult& r = sim->runToEnd();
        return std::to_string(r.yards) + "/" + fx(r.duration, 4) + "/" + std::to_string(static_cast<int>(r.kind));
      };
      check(run() == run(), std::string(kind) + " play is not deterministic");
    }
  });

  t("highlight stick: moves change the tackle odds the way they should", [&] {
    auto g = scrimmage(4200, 3, 6);
    auto sim = g->makePlay(*playById("dbl_iz"), *defById("base_c3"), Side::Off);
    Ent* c = sim->offRole("RB");
    Ent* d = sim->defRole("MLB");
    c->userControlled = true;
    auto adj = [&](Move cm, Move dm, double facing, bool dive) {
      // (the sim reads the play's ratings, Ent::rr, taken at the snap: the test's own numbers go there too)
      c->rr = c->p->r;
      d->rr = d->p->r;
      c->move = cm;
      c->moveT = cm == Move::None ? 9 : 0.1;
      d->move = dm;
      d->moveT = dm == Move::None ? 9 : 0.1;
      return sim->moveTackleAdj(d, c, facing, false, dive);
    };
    const Ratings keep = c->p->r;
    c->p->r.strength = 75;  // a league-average starter (the roster's own man may be anyone)
    c->p->r.breakTackle = 78;
    c->p->r.agility = 86;
    c->p->r.elusiveness = 80;
    check(adj(Move::None, Move::None, 1, false) == 0, "no move, no change");
    check(adj(Move::Spin, Move::None, 1, false) < -0.5, "a spin in his face helps the runner");
    check(adj(Move::StiffArm, Move::None, 0.2, false) < -0.3, "a stiff arm on a man from the side helps");
    check(adj(Move::StiffArm, Move::None, -0.9, false) == 0, "a stiff arm does nothing for a man behind him");
    check(adj(Move::Hurdle, Move::None, 1, true) < -1.5, "a hurdle beats a diving tackle");
    check(adj(Move::Hurdle, Move::None, 1, false) > 0, "a hurdle into a man standing up gets him hit in the air");
    check(adj(Move::None, Move::Hit, 1, false) > 0.5, "the hit stick from the front raises the tackle odds");
    check(adj(Move::Truck, Move::Cut, 1, false) > adj(Move::Truck, Move::None, 1, false) + 1, "the cut beats the truck");
    check(adj(Move::Hurdle, Move::Cut, 1, false) < -1.5, "the hurdle beats the cut");
    // a power back trucks better than a scat back
    c->p->r.strength = 90;
    c->p->r.breakTackle = 92;
    const double big = adj(Move::Truck, Move::None, 1, false);
    c->p->r.strength = 50;
    c->p->r.breakTackle = 55;
    const double small = adj(Move::Truck, Move::None, 1, false);
    c->p->r = keep;
    check(big < small - 1, "truck: strength matters (" + fx(big) + " vs " + fx(small) + ")");
    // a user's move starts through the input and plays out: the event, the move, its window
    c->move = Move::None;
    d->move = Move::None;
    c->moveT = d->moveT = 9;
    int started = 0;
    for (int i = 0; i < 200; i++) {
      auto g2 = scrimmage(4300 + i, i % 32, (i + 5) % 32);
      auto s2 = g2->makePlay(*playById(i % 2 ? "i_power" : "dbl_iz"), *defById("base_c3"), Side::Off);
      while (s2->isLive() && s2->t < 12) {
        Ent* h = s2->ball.holder;
        if (h && h != s2->qb && h->side == Side::Off && s2->user != h) {
          s2->user->userControlled = false;
          s2->user = h;
          h->userControlled = true;
        }
        if (h && h->userControlled && h->animT > 0.7) {
          const Ent* th = nullptr;
          const Move m = s2->suggestMove(h, &th);
          // (a meeting with a human in it freezes Tune::tkFreezeHuman s before its contact: a press at 3 yd counts - 3.5 with the
          // 0.35 s freeze; 2.5 gave 55 starts, under the 60, once a committed tackler could not be blocked in his last 0.15 s)
          if (th && dist(th->pos, h->pos) < 3.0) s2->input.stickMove = m;
        }
        s2->step();
        s2->input.stickMove = Move::None;
      }
      if (s2->isLive()) s2->runToEnd();
      for (const PlayEvent& e : s2->events) started += e.type == "move" && e.a && e.a->userControlled;
      for (const Ent* e : s2->ents) check(std::isfinite(e->pos.x) && std::isfinite(e->pos.y), "NaN after a move");
    }
    check(started > 60, "only " + std::to_string(started) + " user moves started in 200 carries");
  });

  t("move chaining: a user's second move starts at the pair's time (a juke flows into a spin, a spin into a spin does not); the CPU's at 0.6 s", [&] {
    // per pair: a carrier in the open, a first move started by hand, then the second asked for on every step - the step it
    // starts on against the table (Sim/Carrier.cpp moveChainT); the same for a CPU carrier against the one lockout
    struct Pair {
      Move a, b;
      double side;  // the second's side against the first's (+1 the same way)
    };
    const Pair pairs[] = {{Move::Juke, Move::Spin, -1}, {Move::Juke, Move::Juke, -1}, {Move::Juke, Move::Juke, 1}, {Move::Spin, Move::Spin, 1},
                          {Move::Truck, Move::StiffArm, 1}, {Move::Hurdle, Move::Juke, 1}};
    check(moveChainT(Move::Juke, Move::Spin, false) < 0.6 - 0.2 && moveChainT(Move::Spin, Move::Spin, true) > 0.6, "the table's flow and its repeat");
    // (a league of its own: the shared one carries the injuries of the games before - see the block scenes test)
    const League own = createLeague(2027);
    auto scrimmage = [&own](uint32_t seed, int a, int b) {
      GameOptions o;
      o.seed = seed;
      auto g = std::make_unique<Game>(*own[a], *own[b], o);
      g->phase = GamePhase::Scrimmage;
      g->ballOn = 35;
      return g;
    };
    auto firstStart = [&](int seed, Move a, Move b, double side, bool user, double& at) {
      auto g2 = scrimmage(seed, seed % 32, (seed + 9) % 32);
      auto s2 = user ? g2->makePlay(*playById("dbl_iz"), *defById("base_c3"), Side::Off) : g2->makePlay(*playById("dbl_iz"), *defById("base_c3"));
      PlaySim& s = *s2;
      Ent* h = nullptr;
      while (s.isLive() && s.t < 8) {
        h = s.ball.holder;
        if (h && h != s.qb && h->side == Side::Off && s.handedOff && s.t > s.meshDoneT + 0.8) break;
        s.step();
      }
      if (!s.isLive() || !h || h == s.qb) return false;
      if (user) s.setSlotEnt(0, h);
      if (!s.startMove(h, a, 1)) return false;
      const double t0 = s.t;
      for (int i = 0; i < 90 && s.isLive(); i++) {
        s.step();
        if (!h->hasBall || h->state == EntState::Down || h->capIdx >= 0 || h->engaged) return false;
        if (s.startMove(h, b, side * h->moveSide)) {
          at = s.t - t0;
          return true;
        }
      }
      return false;
    };
    for (const Pair& p : pairs) {
      const double want = moveChainT(p.a, p.b, p.side > 0);
      int n = 0, early = 0, onTime = 0;
      for (int i = 0; i < 40 && n < 12; i++) {
        double at = 0;
        if (!firstStart(9100 + i, p.a, p.b, p.side, true, at)) continue;
        n++;
        early += at < want - 1e-6;
        onTime += at < want + 1.5 * SIM_DT;
      }
      std::printf("       (%s -> %s %s: table %.2f s, %d carriers, %d on time, %d early)\n", moveName(p.a), moveName(p.b), p.side > 0 ? "same way" : "other way", want, n, onTime, early);
      check(n >= 5 && early == 0 && onTime == n, std::string(moveName(p.a)) + " -> " + moveName(p.b) + ": " + std::to_string(onTime) + " of " + std::to_string(n) + " at the table's time");
    }
    // the CPU's carrier: the old lockout whatever the pair
    int n = 0, at06 = 0, cpuEarly = 0;
    for (int i = 0; i < 40 && n < 10; i++) {
      double at = 0;
      if (!firstStart(9200 + i, Move::Juke, Move::Spin, -1, false, at)) continue;
      n++;
      at06 += at > 0.6 - 1e-6 && at < 0.6 + 1.5 * SIM_DT;
      cpuEarly += at < 0.6 - 1e-6;
    }
    // (never before the lockout; later only when something else refused him at 0.6 - a tackle past its freeze, a stun:
    // 1 of 7 with the edge fitting, gapFit 2, 2026-12-10)
    check(cpuEarly == 0, "a CPU carrier's second move came before 0.6 s: " + std::to_string(cpuEarly) + " of " + std::to_string(n));
    check(n >= 5 && at06 * 10 >= n * 7, "a CPU carrier's second move not at 0.6 s: " + std::to_string(at06) + " of " + std::to_string(n));
  });

  t("stutter: the men closing on a user's carrier break down, his next juke is bigger; a CPU carrier never stutters", [&] {
    // each play three times from the same seed, identical up to the step a free man is closing within 4.5 yd: as played,
    // with a stutter there (through the stick's input), and with a juke 0.18 s later with and without the stutter first
    int plays = 0, setUpMen = 0, slower = 0, cpuRefused = 0, cpuTried = 0;
    double spA = 0, spB = 0, latRatio = 0;
    // (a league of its own, as the move chaining test: on the shared one the men set up were whoever the games before
    // had left healthy - 17 to 20 of 25 slower by the suite's order)
    const League own = createLeague(2027);
    auto scrimmage = [&own](uint32_t seed, int a, int b) {
      GameOptions o;
      o.seed = seed;
      auto g = std::make_unique<Game>(*own[a], *own[b], o);
      g->phase = GamePhase::Scrimmage;
      g->ballOn = 35;
      return g;
    };
    int jukes = 0;
    auto open = [&](int seed, int mode, long& kAt, std::vector<size_t>* men, double* closing, double* lat) {
      // mode 0 as played (finds kAt), 1 stutter at kAt (and the men it set up), 4 as played again (their closing), 2
      // stutter then juke, 3 juke alone
      auto g2 = scrimmage(seed, seed % 32, (seed + 13) % 32);
      auto s2 = g2->makePlay(*playById("dbl_iz"), *defById("base_c3"), Side::Off);
      PlaySim& s = *s2;
      long k = 0;
      Ent* h = nullptr;
      for (; s.isLive() && s.t < 9; k++) {
        h = s.ball.holder;
        const bool ready = h && h != s.qb && h->side == Side::Off && s.handedOff && s.t > s.meshDoneT + 0.8 && h->capIdx < 0;
        if (ready && s.user != h) s.setSlotEnt(0, h);
        if (mode == 0 && ready) {
          for (const Ent* d : s.def)
            if (d->free() && dist(d->pos, h->pos) < 4.5 && dot(norm(d->vel), norm(sub(h->pos, d->pos))) > 0.7) kAt = k;
          if (kAt >= 0) return true;
        }
        if (k == kAt && (mode == 1 || mode == 2)) s.input.stickMove = Move::Stutter;
        if (mode >= 2 && mode <= 3 && k == kAt + 11) {
          const V2 fwd = norm(h->vel);
          if (!s.startMove(h, Move::Juke, 1)) return false;
          *lat = dot(scale(h->impulseRate, h->impulseT), V2{-fwd.y, fwd.x});
          return true;
        }
        s.step();
        s.input.stickMove = Move::None;
        if (mode == 1 && k == kAt) {
          if (h->move != Move::Stutter) return false;
          for (size_t j = 0; j < s.def.size(); j++)
            if (s.def[j]->gatherUntil > s.t) men->push_back(j);
        }
        if ((mode == 1 || mode == 4) && k > kAt && k <= kAt + 18)
          for (size_t j : *men) *closing += dot(s.def[j]->vel, norm(sub(h->pos, s.def[j]->pos)));  // (over the 0.3 s after it)
        if ((mode == 1 || mode == 4) && k == kAt + 18) return true;
      }
      return false;
    };
    for (int i = 0; i < 120 && plays < 25; i++) {
      long kAt = -1;
      if (!open(9300 + i, 0, kAt, nullptr, nullptr, nullptr) || kAt < 0) continue;
      std::vector<size_t> men;
      double cB = 0, cA = 0, d0 = 0;
      if (!open(9300 + i, 1, kAt, &men, &cB, nullptr) || men.empty()) continue;
      if (!open(9300 + i, 4, kAt, &men, &cA, nullptr)) continue;
      plays++;
      setUpMen += static_cast<int>(men.size());
      slower += cB < cA - 1e-9;
      spA += cA / (18.0 * men.size());
      spB += cB / (18.0 * men.size());
      double lB = 0, lC = 0;
      if (open(9300 + i, 2, kAt, nullptr, &d0, &lB) && open(9300 + i, 3, kAt, nullptr, &d0, &lC) && std::fabs(lC) > 1e-6) {
        jukes++;
        latRatio += lB / lC;
      }
    }
    // a CPU carrier: refused
    for (int i = 0; i < 6; i++) {
      auto g2 = scrimmage(9400 + i, i % 32, (i + 3) % 32);
      auto s2 = g2->makePlay(*playById("dbl_iz"), *defById("base_c3"));
      PlaySim& s = *s2;
      while (s.isLive() && s.t < 8 && !(s.handedOff && s.t > s.meshDoneT + 0.8)) s.step();
      if (Ent* h = s.ball.holder; h && h != s.qb && s.isLive()) cpuTried++, cpuRefused += !s.startMove(h, Move::Stutter, 0);
    }
    std::printf("       (%d plays, %d men set up: closing %.2f yd/s against %.2f as played, slower in %d plays; the juke out of it %.2fx the sideways step over %d)\n", plays,
                setUpMen, spB / (std::max)(1, plays), spA / (std::max)(1, plays), slower, latRatio / (std::max)(1, jukes), jukes);
    check(plays >= 10, "too few stutters to judge: " + std::to_string(plays));
    // (with the edge fitting - gapFit 2 - some set-up men are already closing under control, 1.5-2 yd/s, and the carrier
    // slowing in his stutter leaves them no slower: 19-20 of 25, the mean 3.26 against 3.72; 23 of 25 with gapFit 0)
    check(spB < spA * 0.95, "the set-up men did not close slower on average: " + fx(spB / (std::max)(1, plays), 2) + " against " + fx(spA / (std::max)(1, plays), 2));
    check(slower * 10 >= plays * 7, "the set-up men did not close slower: " + std::to_string(slower) + " of " + std::to_string(plays));
    check(jukes >= 5 && std::fabs(latRatio / jukes - kSetupCut) < 0.05, "the juke out of a stutter is not kSetupCut x the cut: " + fx(latRatio / (std::max)(1, jukes)));
    check(cpuTried >= 3 && cpuRefused == cpuTried, "a CPU carrier stuttered");
  });

  t("zone read: a human quarterback keeps it on a press in the window and gives it without one; the read end plays it by rule", [&] {
    const OffPlay* zr = nullptr;
    for (const OffPlay& p : OFF_PLAYS())
      if (p.run && p.run->read == "end" && p.run->carrier != "QB") {
        zr = &p;
        break;
      }
    const DefCall* spyCall = nullptr;
    for (const DefCall& d : DEF_PLAYS())
      if (d.tech == CoverTech::Spy && !spyCall) spyCall = &d;
    check(zr && spyCall, "no zone read play or spy call in the book");
    if (!zr || !spyCall) return;
    // the human: no press, a press in the window, a press before it - kept or not, over the same plays
    int kept[3] = {0, 0, 0}, reads[3] = {0, 0, 0};
    for (int mode = 0; mode < 3; mode++)
      for (int i = 0; i < 40; i++) {
        auto g2 = scrimmage(9500 + i, i % 32, (i + 11) % 32);
        auto s2 = g2->makePlay(*zr, *defById("base_c3"), Side::Off);
        PlaySim& s = *s2;
        bool early = false, read = false;
        while (s.isLive() && s.t < 4) {
          if (mode == 1 && s.optionWindow()) s.input.optionKeep = true;
          if (mode == 2 && !early && s.t > 0.3 && !s.optionWindow() && !s.handedOff) s.input.optionKeep = true, early = true;
          s.step();
          read = read || s.handedOff || s.qbKept;
        }
        bool k = false;
        for (const PlayEvent& e : s.events) k = k || e.type == "keep";
        reads[mode] += read;
        kept[mode] += k;
      }
    std::printf("       (a human: no press kept %d of %d, a press in the window %d of %d, a press before it %d of %d)\n", kept[0], reads[0], kept[1], reads[1], kept[2], reads[2]);
    check(reads[0] >= 30 && kept[0] == 0, "kept it without a press: " + std::to_string(kept[0]));
    check(reads[1] >= 30 && kept[1] * 10 >= reads[1] * 9, "a press in the window did not keep it: " + std::to_string(kept[1]) + " of " + std::to_string(reads[1]));
    check(kept[2] == 0, "a press before the window kept it: " + std::to_string(kept[2]));
    // the read end, CPU on both sides: squeezing by the rule (Tune::readEnd 1), a fast quarterback and a spy call keep him
    // home more; off, the coin flip's half. Each: did he squeeze before the ball was given or kept
    const double keepRE = tune().readEnd;
    auto squeeze = [&](double re, const DefCall& dc, double qbSpeed) {
      setTune("readEnd", re);
      int n = 0, sq = 0;
      for (int i = 0; i < 200; i++) {
        auto g2 = scrimmage(9600 + i, i % 32, (i + 17) % 32);
        auto s2 = g2->makePlay(*zr, dc);
        PlaySim& s = *s2;
        if (!s.qb) continue;
        Player* q = s.qb->p;
        const double keepSp = q->r.speed;
        q->r.speed = qbSpeed, s.qb->rr.speed = qbSpeed;
        bool did = false;
        while (s.isLive() && s.t < 2.5 && !s.handedOff && !s.qbKept) {
          s.step();
          did = did || s.readEndSqueezing();
        }
        q->r.speed = keepSp;
        n++;
        sq += did;
      }
      return n ? 100.0 * sq / n : 0.0;
    };
    const double off = squeeze(0, *defById("base_c3"), 70);
    const double slow = squeeze(1, *defById("base_c3"), 55);
    const double fast = squeeze(1, *defById("base_c3"), 95);
    const double spySlow = squeeze(1, *spyCall, 55);
    setTune("readEnd", keepRE);
    std::printf("       (the end squeezed: coin flip %.0f%%; by rule against a slow quarterback %.0f%%, a fast one %.0f%%, a slow one with a spy called %.0f%%)\n", off, slow,
                fast, spySlow);
    check(off > 40 && off < 60, "the coin flip is not a half: " + fx(off));
    check(fast < slow - 10, "a fast quarterback did not keep the end home more");
    check(spySlow < slow - 10, "a spy call did not keep the end home more");
  });

  t("zone read: the read end stays square for his reaction time before he plays it (Tune::readEnd 1)", [&] {
    const OffPlay* zr = nullptr;
    for (const OffPlay& p : OFF_PLAYS())
      if (p.run && p.run->read == "end" && p.run->carrier != "QB") {
        zr = &p;
        break;
      }
    check(zr != nullptr, "no zone read play");
    if (!zr) return;
    const double keepRE = tune().readEnd;
    setTune("readEnd", 1);
    int plays = 0, early = 0, squeezed = 0;
    for (int i = 0; i < 200; i++) {
      auto g2 = scrimmage(9700 + i, i % 32, (i + 5) % 32);
      auto s2 = g2->makePlay(*zr, *defById("base_c3"));
      PlaySim& s = *s2;
      double snapT = -1;
      bool sq = false;
      // (the fastest any defender can have read it: the least reaction time on the field)
      double minReact = 1e9;
      for (const Ent* d : s.def) minReact = (std::min)(minReact, d->reactT);
      while (s.isLive() && s.t < 2.5 && !s.handedOff && !s.qbKept) {
        s.step();
        if (snapT < 0 && s.ball.holder == s.qb && s.ball.mode == BallMode::Held) snapT = s.t;
        if (!s.readEndSqueezing()) continue;
        sq = true;
        if (snapT < 0 || s.t < snapT + minReact - 1e-9) early++;
      }
      plays++;
      squeezed += sq;
    }
    setTune("readEnd", keepRE);
    std::printf("       (%d zone reads, the end squeezed on %d, before any defender's reaction time %d)\n", plays, squeezed, early);
    check(squeezed >= 20 && early == 0, "the read end squeezed before he could have read it: " + std::to_string(early));
  });

  t("R1 / L2: covering up keeps the ball, the strip knocks it out, the strafe stays square", [&] {
    // fumbles made common for the count (x20), then the three cases over the same 240 runs: as played, every defender
    // going for the ball (R1 on defense), every carrier covered up (R1 with the ball)
    const double keepF = tune().fumbleK;
    setTune("fumbleK", 20);
    auto run = [&](int mode, int& fum, int& broken, int& tackles) {
      fum = broken = tackles = 0;
      for (int i = 0; i < 240; i++) {
        auto g2 = scrimmage(5100 + i, i % 32, (i + 9) % 32);
        auto s2 = g2->makePlay(*playById(i % 2 ? "i_power" : "dbl_iz"), *defById("base_c3"));
        while (s2->isLive() && s2->t < 12) {
          if (mode == 1)
            for (Ent* d : s2->def) d->stripT = 0.8;
          if (mode == 2)
            if (Ent* h = s2->ball.holder) h->protecting = h->hasBall && h != s2->qb;
          s2->step();
        }
        if (s2->isLive()) s2->runToEnd();
        for (const PlayEvent& e : s2->events) {
          fum += e.type == "fumble";
          broken += e.type == "broken" || e.type == "divemiss";
          tackles += e.type == "tackle" || e.type == "wrap";
        }
      }
    };
    int f0, b0, t0, f1, b1, t1, f2, b2, t2;
    run(0, f0, b0, t0);
    run(1, f1, b1, t1);
    run(2, f2, b2, t2);
    setTune("fumbleK", keepF);
    check(f1 > f0 * 2, "the strip: " + std::to_string(f1) + " fumbles against " + std::to_string(f0) + " as played");
    check(b1 > b0, "the strip misses more tackles: " + std::to_string(b1) + " broken against " + std::to_string(b0));
    check(f2 * 2 < f0 + 1, "covered up: " + std::to_string(f2) + " fumbles against " + std::to_string(f0) + " as played");
    // the strafe: square to the ball (his facing on it) and held to 70 % of his speed, flat out on the stick
    auto g3 = scrimmage(5400, 3, 6);
    auto s3 = g3->makePlay(*playById("trips_flood"), *defById("base_c3"), Side::Def);  // (a pass: nobody blocks him)
    Ent* u = s3->user;
    double maxSp = 0, offFace = 0;
    int n = 0;
    while (s3->isLive() && s3->t < 2.0) {
      s3->input.strafe = true;
      s3->input.move = V2{0, 1};
      s3->input.sprint = true;
      s3->step();
      if (s3->t > 1.0 && s3->ball.holder) {
        maxSp = (std::max)(maxSp, len(u->vel));
        const double want = std::atan2(s3->ball.holder->pos.y - u->pos.y, s3->ball.holder->pos.x - u->pos.x);
        offFace = (std::max)(offFace, std::fabs(std::remainder(u->face - want, 2 * kPi)));
        n++;
      }
    }
    check(n > 0 && u->strafing, "the user's man strafes while L2 is held");
    check(maxSp <= u->vmax * 0.72 + 0.05, "strafing speed " + fx(maxSp) + " of " + fx(u->vmax));
    check(offFace < 0.35, "strafing, he faces the ball (off by " + fx(offFace) + " rad)");
  });

  // ------------------------------------------------------------------ Superstar / X-Factor abilities (Abilities.h)
  t("abilities: grades by position share, loadouts inside slots and AP, X-Factors on the elite", [&] {
    int graded[4] = {0, 0, 0, 0}, xfWith = 0;
    for (const auto& tm : league) {
      int stars = 0;
      for (const auto& p : tm->roster) {
        const int g = static_cast<int>(p->grade);
        graded[g]++;
        stars += g > 0;
        check(static_cast<int>(p->abilities.size()) <= gradeSlots(p->grade), p->last + " over his slots");
        check(abilityAPUsed(*p) <= gradeAP(p->grade), p->last + " over his AP");
        if (p->xFactor != AbilityId::None) check(p->grade == StarGrade::XFactor, p->last + " has an X-Factor without the grade");
        if (p->grade == StarGrade::XFactor) xfWith += p->xFactor != AbilityId::None;
        for (AbilityId id : p->abilities) check(abilityLock(*p, abilityDef(id)).empty(), p->last + " carries a locked ability");
        if (g > 0) check(!p->abilities.empty() || p->xFactor != AbilityId::None, p->last + " (" + starGradeName(p->grade) + ") has nothing equipped");
      }
      check(stars >= 5, tm->abbr + " has only " + std::to_string(stars) + " graded players");
      int top = 0;
      for (const auto& p : tm->roster) top += static_cast<int>(p->grade) >= static_cast<int>(StarGrade::Superstar);
      check(top >= 1, tm->abbr + " has no Superstar");
    }
    check(graded[3] >= 30 && graded[3] <= 70, "X-Factor grades " + std::to_string(graded[3]));
    check(graded[2] >= 100 && graded[2] <= 175, "Superstar grades " + std::to_string(graded[2]));
    check(xfWith * 10 >= graded[3] * 7, "only " + std::to_string(xfWith) + " of " + std::to_string(graded[3]) + " X-Factor men fit one");
  });

  t("abilities: the catalog (every id its own entry, unique keys, every graded man has a choice)", [&] {
    std::set<std::string> keys;
    for (int i = 1; i < static_cast<int>(AbilityId::Count); i++) {
      const AbilityDef& a = abilityDef(static_cast<AbilityId>(i));
      check(static_cast<int>(a.id) == i, "id " + std::to_string(i) + " resolves to " + std::to_string(static_cast<int>(a.id)));
      check(keys.insert(a.key).second, std::string("duplicate key ") + a.key);
      check(abilityByKey(a.key) == &a, std::string("key lookup ") + a.key);
      check(a.posMask != 0 && std::string(a.icon).size() == 2, std::string("positions / icon of ") + a.key);
      if (a.tier == AbilityTier::XFactor) check(a.need > 0 && *a.trigger && *a.defeat, std::string("zone rules of ") + a.key);
    }
    int thin = 0;
    for (const auto& tm : league)
      for (const auto& p : tm->roster) {
        if (p->grade == StarGrade::None) continue;
        int open = 0;
        for (const AbilityDef* a : abilitiesFor(p->pos, AbilityTier::Superstar)) open += abilityLock(*p, *a).empty();
        check(open >= 1, p->last + " (" + posName(p->pos) + ", " + starGradeName(p->grade) + ") can equip nothing");
        thin += open < 2;
      }
    check(thin <= 25, std::to_string(thin) + " graded men with a single choice");
  });

  t("abilities: locks (position, grade, ratings, AP) and the loadout save string", [&] {
    Player p;
    p.pos = Pos::QB;
    p.r.poise = 90;
    p.r.accShort = 90;
    p.r.accMid = 90;
    p.r.accDeep = 90;
    p.r.throwPower = 95;
    p.r.throwOnRun = 90;
    p.r.decision = 90;
    p.r.awareness = 90;
    p.r.agility = 80;
    p.grade = StarGrade::Star;
    std::string why;
    check(!equipAbility(p, AbilityId::Blanket, &why) && why.find("Not for") == 0, "a QB took a corner's ability: " + why);
    check(!equipAbility(p, AbilityId::MoonballTouch, &why) && why.find("Superstar") != std::string::npos, "a Star took a Superstar ability: " + why);
    check(!equipAbility(p, AbilityId::IceVeins, &why), "a Star took an X-Factor");
    check(equipAbility(p, AbilityId::PocketPoise, &why), "Pocket Poise: " + why);
    check(!equipAbility(p, AbilityId::LaserLine, &why), "a Star took a second ability");
    p.grade = StarGrade::Superstar;  // 2 slots, 5 AP
    check(equipAbility(p, AbilityId::MoonballTouch, &why), "Moonball Touch: " + why);
    check(!equipAbility(p, AbilityId::EscapeHatch, &why), "a third ability on two slots");
    p.grade = StarGrade::XFactor;  // 3 slots, 7 AP: 2 + 3 used
    check(equipAbility(p, AbilityId::LaserLine, &why), "Laser Line on 2 AP left: " + why);
    check(abilityAPUsed(p) == 7, "AP used " + std::to_string(abilityAPUsed(p)));
    check(equipAbility(p, AbilityId::IceVeins, &why) && equipAbility(p, AbilityId::RocketArm, &why) && p.xFactor == AbilityId::RocketArm,
          "an X-Factor replaces the last");
    Player q = p;
    q.abilities.clear();
    q.xFactor = AbilityId::None;
    applyLoadoutString(q, loadoutString(p));
    check(q.abilities == p.abilities && q.xFactor == p.xFactor, "round trip: " + loadoutString(p) + " -> " + loadoutString(q));
    q.r.throwPower = 70;  // no longer has the arm: the save's Rocket Arm and Moonball Touch are dropped
    applyLoadoutString(q, loadoutString(p));
    check(q.xFactor == AbilityId::None && !hasAbility(q, AbilityId::MoonballTouch) && hasAbility(q, AbilityId::LaserLine), "locked keys kept: " + loadoutString(q));
    p.r.poise = 50;
    validateLoadout(p);
    check(!hasAbility(p, AbilityId::PocketPoise), "validate kept Pocket Poise on 50 poise");
  });

  t("abilities: neutral when off or unequipped (same game as before), and they change games when on", [&] {
    auto run = [](int mode) {
      League L = createLeague(2027);
      if (mode == 2)
        for (auto& tm : L)
          for (auto& p : tm->roster) {
            p->abilities.clear();
            p->xFactor = AbilityId::None;
          }
      GameOptions o;
      o.seed = 777;
      o.abilities = mode != 0;
      Game g(*L[5], *L[9], o);
      g.simToEnd();
      std::string s = std::to_string(g.score.home) + "-" + std::to_string(g.score.away) + "-" + std::to_string(g.log.size());
      for (const PlayLog& l : g.log) s += l.desc.substr(0, 12);
      return s;
    };
    // (the league offsets that hold the average with stars in it, Tune::abilTackle / abilAcc, set aside: the abilities
    // themselves must be neutral on a man who carries none)
    const double keepT = tune().abilTackle, keepA = tune().abilAcc;
    tune().abilTackle = 0;
    tune().abilAcc = 1;
    const std::string off = run(0), bare = run(2);
    tune().abilTackle = keepT;
    tune().abilAcc = keepA;
    check(off == bare, "abilities off != abilities on with none equipped");
    int differ = 0;
    for (uint32_t seed = 1; seed <= 4; seed++) {
      auto one = [seed](bool on) {
        League L = createLeague(2027);
        GameOptions o;
        o.seed = 900 + seed;
        o.abilities = on;
        Game g(*L[seed], *L[seed + 10], o);
        g.simToEnd();
        return std::to_string(g.score.home) + "-" + std::to_string(g.score.away) + "-" + std::to_string(g.log.size());
      };
      differ += one(true) != one(false);
    }
    check(differ >= 3, "abilities changed only " + std::to_string(differ) + " of 4 games");
  });

  t("qb traits: neutral when off, centred on the league's quarterback, and they change what each one does", [&] {
    const double keep = tune().qbTraits;
    League L = createLeague(2027);
    tune().qbTraits = 0;
    bool offNeutral = true;
    for (auto& tm : L)
      for (auto& p : tm->roster) offNeutral = offNeutral && qbTraitsOf(*p).neutral();
    check(offNeutral, "a trait with qbTraits = 0");
    tune().qbTraits = 1;
    double n = 0, read = 0, hold = 0, scr = 0, away = 0, force = 0, aggr = 0, deep = 0, chk = 0;
    bool others = true, same = true;
    for (auto& tm : L)
      for (auto& p : tm->roster) {
        const QBTraits a = qbTraitsOf(*p);
        if (p->pos != Pos::QB) {
          others = others && a.neutral();
          continue;
        }
        const QBTraits b = qbTraitsOf(*p);
        same = same && a.hold == b.hold && a.force == b.force && a.deep == b.deep;
        n++, read += a.read, hold += 1 / a.hold, scr += a.scramble, away += a.away, force += a.force, aggr += a.aggr, deep += a.deep, chk += a.check;
      }
    check(others, "a non-quarterback with traits");
    check(same, "the same man drew two sets of traits");
    check(n >= 64, "only " + std::to_string(n) + " quarterbacks");
    for (double m : {read / n, hold / n, away / n, force / n}) check(std::fabs(m - 1) < 0.15, "a trait multiplier's league mean " + std::to_string(m));
    check(std::fabs(scr / n - 0.9) < 0.15, "the scramble trait's league mean " + std::to_string(scr / n));  // (centred at 0.9: QBTraits.cpp)
    for (double m : {aggr / n, deep / n, chk / n}) check(std::fabs(m) < 0.1, "a trait offset's league mean " + std::to_string(m));
    // they do something: the scramblers by trait scramble more, the throwaway men throw it away more (top third of the
    // trait against the bottom third, the same 96 games; a man's throwaways are few, so that bar is lower)
    std::map<int, std::pair<double, double>> scrN, awayN;  // (per quarterback id: dropbacks, scrambles / throwaways)
    for (uint32_t s = 0; s < 96; s++) {
      GameOptions o;
      o.seed = 3100 + s;
      Game g(*L[(s * 7) % 32], *L[(s * 7 + 5) % 32], o);
      g.onPlayResult = [&](const PlaySim& sim, const PlayResult& r) {
        if (sim.isReturn() || !sim.qb || !sim.qb->p || sim.qb->p->pos != Pos::QB) return;
        if (r.kind != PlayKind::Pass && r.kind != PlayKind::Sack && r.kind != PlayKind::Scramble) return;
        const int id = sim.qb->p->id;
        scrN[id].first++, awayN[id].first++;
        scrN[id].second += r.kind == PlayKind::Scramble;
        awayN[id].second += r.kind == PlayKind::Pass && r.thrownAway;
      };
      g.simToEnd();
    }
    auto split = [&](std::map<int, std::pair<double, double>>& m, double QBTraits::*f) {
      std::vector<std::pair<double, std::pair<double, double>>> v;
      for (auto& tm : L)
        for (auto& p : tm->roster)
          if (p->pos == Pos::QB && m.count(p->id) && m[p->id].first >= 30) v.push_back({qbTraitsOf(*p).*f, m[p->id]});
      std::sort(v.begin(), v.end(), [](const auto& a, const auto& b) { return a.first < b.first; });
      double lo[2] = {0, 0}, hi[2] = {0, 0};
      for (size_t i = 0; i < v.size() / 3; i++) lo[0] += v[i].second.first, lo[1] += v[i].second.second;
      for (size_t i = v.size() - v.size() / 3; i < v.size(); i++) hi[0] += v[i].second.first, hi[1] += v[i].second.second;
      return std::make_pair(lo[1] / (std::max)(1.0, lo[0]), hi[1] / (std::max)(1.0, hi[0]));
    };
    const auto sc = split(scrN, &QBTraits::scramble), aw = split(awayN, &QBTraits::away);
    check(sc.second > sc.first * 1.3, "scramble trait: low third " + std::to_string(sc.first) + " high third " + std::to_string(sc.second));
    check(aw.second > aw.first * 1.2, "throwaway trait: low third " + std::to_string(aw.first) + " high third " + std::to_string(aw.second));
    tune().qbTraits = keep;
  });

  t("wear: hits wear the men who take them, rest gives it back, ratings follow, off is the flat roll", [&] {
    const double keep = tune().wear;
    auto play = [](double on, uint32_t seed) {
      tune().wear = on;
      auto L = std::make_shared<League>(createLeague(2027));
      GameOptions o;
      o.seed = seed;
      Game g(*(*L)[3], *(*L)[17], o);
      double rbHit = 0;  // (the starting backs' leg and core wear, taken play by play: the breaks take some back)
      g.onPlayResult = [&](const PlaySim& sim, const PlayResult&) {
        for (const Ent* e : sim.ents)
          if (e->p->pos == Pos::RB) rbHit = (std::max)(rbHit, e->p->wear[0] + e->p->wear[3]);
      };
      g.simToEnd();
      double all = 0, ol = 0;
      for (Team* tm : {g.home, g.away})
        for (auto& p : tm->roster) {
          for (double x : p->wear) all += x;
          if (p->pos == Pos::OT || p->pos == Pos::OG || p->pos == Pos::C) ol += p->wear[3];
        }
      return std::make_tuple(all, ol, rbHit, L);
    };
    const auto off = play(0, 4242);
    check(std::get<0>(off) == 0, "wear off left wear on the men");
    Player anyone;
    check(wearInjuryChance(anyone) == 0.00028, "wear off: not the flat roll");
    const auto on = play(1, 4242);
    check(std::get<1>(on) > 0, "no lineman wore");
    check(std::get<2>(on) > 10, "the backs' wear peaked at " + std::to_string(std::get<2>(on)));
    // ratings follow: the same man worn is slower, cuts softer and breaks fewer tackles; fresh, as he was
    Player fresh = *depth(*(*std::get<3>(on))[3], Pos::RB)[0];
    for (double& w : fresh.wear) w = 0;
    Player worn = fresh;
    worn.wear[static_cast<int>(BodyRegion::Legs)] = 60;
    worn.wear[static_cast<int>(BodyRegion::Core)] = 60;
    const double keepFx = tune().wearFx;
    tune().wearFx = 1;
    Ent a(&fresh, Side::Off, "RB", V2{30, 26}), a0(&fresh, Side::Off, "RB", V2{30, 26}), b(&worn, Side::Off, "RB", V2{30, 26});
    wearRatings({&a, &b});
    tune().wearFx = keepFx;
    check(a.vmax == a0.vmax && a.latA == a0.latA && a.r().speed == a0.r().speed, "a fresh man's ratings moved");
    check(b.vmax < a.vmax && b.latA < a.latA && b.r().breakTackle < a.r().breakTackle && b.r().speed > a.r().speed - 4.01, "worn: not slower / not by a little");
    check(wearInjuryChance(worn) > wearInjuryChance(fresh), "a worn man's injury chance is not higher");
    Team tm;
    tm.roster.push_back(std::make_unique<Player>(worn));
    wearBreak(tm, true);
    check(tm.roster[0]->wear[0] < worn.wear[0], "halftime gave nothing back");
    tune().wear = keep;
  });

  t("weather: dry games play the same with wet-field play on or off; snow slips men, grips worse and calls fewer passes", [&] {
    const double keep = tune().wxPlay;
    auto run = [](double wx, Precip pr, double windX, int* slips) {
      tune().wxPlay = wx;
      League L = createLeague(2027);
      GameOptions o;
      o.seed = 515;
      o.weather = Weather{windX, 2.0, pr, pr == Precip::Snow ? 24.0 : 60.0};
      Game g(*L[2], *L[21], o);
      if (slips)
        g.onPlayResult = [slips](const PlaySim&, const PlayResult& r) {
          for (const PlayEvent& e : r.events) *slips += e.type == "slip";
        };
      g.simToEnd();
      std::string s;
      for (const PlayLog& l : g.log) s += l.desc + "\n";
      return s;
    };
    check(run(1, Precip::None, 8.0, nullptr) == run(0, Precip::None, 8.0, nullptr), "a dry (windy) game changed with wxPlay on");
    int slips = 0;
    check(run(1, Precip::Snow, 1.0, &slips) != run(0, Precip::Snow, 1.0, nullptr), "a snow game the same with wxPlay on and off");
    check(slips > 0, "nobody slipped in a snow game");
    tune().wxPlay = 1;
    const Weather dry{0, 0, Precip::None, 60}, snow{0, 0, Precip::Snow, 20};
    const WeatherCall c0 = weatherCall(dry), c1 = weatherCall(snow);
    check(c0.passShift == 0 && c0.deepMul == 1 && c0.fgRangeYd == 0 && wxCatchGrip(dry) == 0 && wxFumbleGrip(dry) == 1, "dry weather asks for something");
    check(c1.passShift < 0 && c1.deepMul < 1 && c1.fgRangeYd <= -5 && wxCatchGrip(snow) > 0 && wxFumbleGrip(snow) > 1, "snow asks for nothing");
    League L = createLeague(2027);
    GameOptions o;
    o.seed = 1;
    o.weather = dry;
    Game gd(*L[0], *L[1], o);
    o.weather = snow;
    Game gs(*L[0], *L[1], o);
    check(gs.cpuPassProb() < gd.cpuPassProb(), "snow did not lower the pass call");
    tune().wxPlay = keep;
  });

  t("abilities: the zone (trigger, defeat, events) and what a live X-Factor does to a man", [&] {
    Player k;
    k.id = 99001;
    k.pos = Pos::K;
    k.grade = StarGrade::XFactor;
    k.r.kickAcc = 90;
    k.r.kickPower = 85;
    check(equipAbility(k, AbilityId::Automatic), "Automatic");
    AbilityState st;
    st.afterKick(k, true, true, "TST");
    check(!st.active(k) && st.zone(k)->progress == 1, "one make: not yet");
    st.afterKick(k, true, false, "TST");  // an extra point does not count toward it
    check(st.zone(k)->progress == 1, "a PAT counted");
    st.afterKick(k, true, true, "TST");
    check(st.active(k) && st.events.size() == 1 && st.events[0].entered, "two makes: in the zone");
    AbilitySituation s;
    const Ratings in = kickRatings(k, false, s, true), out = kickRatings(k, false, s, false);
    check(in.kickAcc > out.kickAcc + 10, "the zone's kick accuracy");
    check(st.activeIds() == std::vector<int>{99001}, "active ids");
    st.afterKick(k, false, false, "TST");
    check(!st.active(k) && st.zone(k)->progress == 0 && st.events.size() == 2 && !st.events[1].entered, "a miss knocks him out");
    // an X-Factor out of the zone does nothing; in it, it moves the numbers the sim reads
    Player cb;
    cb.pos = Pos::CB;
    cb.grade = StarGrade::XFactor;
    cb.r.manCov = 90;
    cb.r.speed = 94;
    check(equipAbility(cb, AbilityId::Lockdown), "Lockdown");
    AbilityFx fx;
    abilityFx(cb, s, false, fx);
    check(!fx.any && fx.coverLag == 1, "Lockdown out of the zone");
    abilityFx(cb, s, true, fx);
    check(fx.any && fx.coverLag < 0.6 && fx.pbu > 0.5 && fx.add.manCov > 0, "Lockdown in the zone");
    // situational Superstar abilities: Red Zone Threat only inside the 20
    Player wr;
    wr.pos = Pos::WR;
    wr.grade = StarGrade::Star;
    wr.r.catchInTraffic = 80;
    check(equipAbility(wr, AbilityId::RedZoneThreat), "Red Zone Threat");
    s.los = 50;
    abilityFx(wr, s, false, fx);
    check(!fx.any, "Red Zone Threat at midfield");
    s.los = 88;
    abilityFx(wr, s, false, fx);
    check(fx.any && fx.add.catchInTraffic >= 10, "Red Zone Threat at the 12");
  });

  t("abilities: X-Factor zones come and go over full games", [&] {
    int in = 0, out = 0;
    std::set<int> kinds;
    for (uint32_t seed = 1; seed <= 12; seed++) {
      League L = createLeague(2027);
      GameOptions o;
      o.seed = 5000 + seed;
      Game g(*L[seed % 32], *L[(seed * 7 + 3) % 32], o);
      int guard = 0;
      while (!g.isFinal() && guard++ < 2000) {
        g.simStep();
        for (const AbilityEvent& e : g.abil.events) {  // (drained as the presentation does)
          (e.entered ? in : out)++;
          kinds.insert(static_cast<int>(e.id));
        }
        g.abil.events.clear();
      }
    }
    check(in >= 12, "only " + std::to_string(in) + " zone entries in 12 games");
    check(out >= 3, "only " + std::to_string(out) + " zone exits in 12 games");
    check(kinds.size() >= 5, "only " + std::to_string(kinds.size()) + " different X-Factors reached the zone");
  });


  t("depth chart: the user's order starts, a moved man plays where he was put, subs come in on their downs", [&] {
    League L = createLeague(2027);
    Team& o = *L[4];
    Team& d = *L[9];
    const OffPlay* op = nullptr;
    for (const OffPlay& x : OFF_PLAYS()) {
      const Formation* f = formationById(x.formation);
      bool rb = false, slot = false;
      for (const FormationSlot& fs : f->slots) {
        rb = rb || fs.role == "RB";
        slot = slot || fs.role == "SLOT";
      }
      if (rb && slot && x.type != PlayType::Run) { op = &x; break; }
    }
    auto callOf = [](Front fr) {
      for (const DefCall& x : DEF_PLAYS())
        if (x.front == fr) return &x;
      return static_cast<const DefCall*>(nullptr);
    };
    check(op && callOf(Front::Base) && callOf(Front::Nickel), "no test play");
    if (!op) return;
    auto sim = [&](double down, double toGo, Front fr) {
      PlayConfig cfg;
      cfg.off = &o;
      cfg.def = &d;
      cfg.offPlay = op;
      cfg.defCall = callOf(fr);
      cfg.los = 40;
      cfg.down = down;
      cfg.toGo = toGo;
      cfg.rng = Rng(11);
      return std::unique_ptr<PlaySim>(new PlaySim(cfg));
    };
    const std::vector<Player*> qbs = depth(o, Pos::QB), rbs = depth(o, Pos::RB), cbs = depth(d, Pos::CB), ss = depth(d, Pos::S);
    {
      auto s0 = sim(1, 10, Front::Base);
      check(s0->offRole("QB")->p == qbs[0], "no chart: the best QB starts");
      check(s0->defRole("FS")->p->pos == Pos::S, "no chart: a safety at FS");
    }
    // the backup quarterback named the starter
    setChart(o, DSlot::QB, {qbs[1], qbs[0], qbs[2]});
    // the best corner moved to free safety
    std::vector<Player*> fsList = {cbs[0]};
    for (Player* p : chartOrder(d, DSlot::FS)) fsList.push_back(p);
    setChart(d, DSlot::FS, fsList);
    // a third down back
    setChart(o, DSlot::TDRB, {rbs[2]});
    {
      auto s1 = sim(1, 10, Front::Base);
      check(s1->offRole("QB")->p == qbs[1], "the QB the chart starts");
      check(s1->defRole("FS")->p == cbs[0], "the corner put at FS plays FS");
      check(s1->defRole("LCB")->p != cbs[0] && s1->defRole("RCB")->p != cbs[0], "and not at corner too");
      check(s1->offRole("RB")->p == rbs[0], "1st down: the halfback");
      auto s3 = sim(3, 6, Front::Nickel);
      check(s3->offRole("RB")->p == rbs[2], "3rd down: the third down back");
    }
    // the specialists: the punter named the kicker
    Player* pun = depth(o, Pos::P)[0];
    setChart(o, DSlot::K, {pun});
    GameOptions go;
    go.seed = 3;
    Game g(o, d, go);
    check(g.kicker(TeamKey::Home) == pun, "the chart's kicker kicks");
    // a set slot keeps a new man on it; a cleared chart is the coach's again
    clearAllCharts(o);
    clearAllCharts(d);
    check(sim(1, 10, Front::Base)->offRole("QB")->p == qbs[0], "cleared: the best QB again");
    check(g.kicker(TeamKey::Home)->pos == Pos::K, "cleared: the kicker kicks");
    // the coach's order mirrors the old pick: LT the best tackle, RT the second
    const std::vector<Player*> ots = depth(o, Pos::OT);
    check(autoChart(o, DSlot::LT)[0] == ots[0] && autoChart(o, DSlot::RT)[0] == ots[1], "coach's LT / RT");
  });

  t("create-a-player: archetype ratings, a free number, a full slot on the chart", [&] {
    for (int pi = 0; pi <= static_cast<int>(Pos::P); pi++) {
      const Pos pos = static_cast<Pos>(pi);
      const auto& arches = capArchetypes(pos);
      check(arches.size() >= 2, std::string("archetypes for ") + posName(pos));
      for (size_t a = 0; a < arches.size(); a++) {
        const int lo = computeOvr(pos, capRatings(pos, static_cast<int>(a), -8));
        const int mid = computeOvr(pos, capRatings(pos, static_cast<int>(a), 0));
        const int hi = computeOvr(pos, capRatings(pos, static_cast<int>(a), 14));
        check(lo < mid && mid < hi, std::string(posName(pos)) + " " + arches[a].name + " talent order");
        check(mid >= 60 && mid <= 90, std::string(posName(pos)) + " " + arches[a].name + " starter OVR " + std::to_string(mid));
      }
    }
    check(capRatings(Pos::QB, 3, 0).speed > capRatings(Pos::QB, 0, 0).speed + 10, "the scrambler is faster");
    League L = createLeague(2027);
    Team& t0 = *L[0];
    const int n = freeNumber(t0, Pos::QB, -1);
    check(n >= 0 && numberFree(t0, n), "a free number");
    std::vector<Player*> wr = chartOrder(t0, DSlot::WR);
    setChart(t0, DSlot::WR, wr);
    auto p = std::make_unique<Player>();
    p->id = 700001;
    p->pos = Pos::WR;
    p->number = freeNumber(t0, Pos::WR, -1);
    p->r = capRatings(Pos::WR, 0, 10);
    p->ovr = computeOvr(Pos::WR, p->r);
    chartAddPlayer(t0, *p);
    t0.roster.push_back(std::move(p));
    check(chartOrder(t0, DSlot::WR).back()->id == 700001, "the new man at the bottom of the set slot");
    check(depth(t0, Pos::WR).size() == wr.size() + 1, "and in the position's depth");
  });

  t("run exchange: the back takes the ball at a run, within reach, the quarterback turned to him, on every handoff play", [&] {
    // every run play with an exchange, three snaps each (Tools/HandoffCal prints the same numbers by play)
    int n = 0, none = 0, tosses = 0;
    double tSum = 0, vSum = 0, qbMove = 0;
    // (a league of its own: the shared one carries the injuries of the games before - see the block scenes test)
    const League own = createLeague(2027);
    auto scrimmage = [&own](uint32_t seed, int a, int b) {
      GameOptions o;
      o.seed = seed;
      auto g = std::make_unique<Game>(*own[a], *own[b], o);
      g->phase = GamePhase::Scrimmage;
      g->ballOn = 35;
      return g;
    };
    for (const OffPlay& play : OFF_PLAYS()) {
      // (option plays - a zone read the quarterback keeps, an RPO he throws - have their own test)
      if (play.type != PlayType::Run || !play.run || play.run->carrier == "QB" || !play.run->read.empty() || !formationById(play.formation)) continue;
      for (int rep = 0; rep < 3; rep++) {
        auto g = scrimmage(9000 + static_cast<uint32_t>(n), (n * 2) % 32, (n * 2 + 1) % 32);
        auto sim = g->makePlay(play, *defById(n % 3 ? "base_c3" : "nk_c3"));
        Ent* rb = sim->offRole(play.run->carrier);
        Ent* qb = sim->qb;
        n++;
        if (!rb || !qb) continue;
        const bool toss = sim->mesh().toss;
        tosses += toss;
        double tAt = -1, faceOff = 0, apart = 0, v = 0;
        V2 qbAt{0, 0};
        while (sim->isLive() && sim->t < 6) {
          const double face = qb->face, d = dist(rb->pos, qb->pos);
          const V2 qp = qb->pos, bp = rb->pos;
          sim->step(SIM_DT);
          if (tAt < 0 && sim->ball.holder == rb) {
            tAt = sim->t, apart = d, v = rb->speed(), qbAt = qb->pos;
            faceOff = std::fabs(std::remainder(std::atan2(bp.y - qp.y, bp.x - qp.x) - face, 2 * kPi)) * 180 / kPi;
          }
          if (tAt >= 0 && sim->t >= tAt + 1.2) break;
        }
        if (tAt < 0) {  // (the quarterback run down before the mesh: rare, and never the rule)
          none++;
          continue;
        }
        tSum += tAt, vSum += v, qbMove += dist(qb->pos, qbAt);
        check(tAt > 0.5 && tAt < 2.2, play.id + ": the ball changed hands " + std::to_string(tAt) + " s after the snap");
        check(toss ? apart < 6.5 : apart < 2.05, play.id + ": changed hands " + std::to_string(apart) + " yd apart");
        if (!toss) check(faceOff < 60 || tAt > sim->mesh().T + 0.3, play.id + ": the quarterback " + std::to_string(faceOff) + " deg off his back at the exchange");
        if (sim->isLive()) sim->runToEnd();
      }
    }
    check(n > 300, "too few handoff plays: " + std::to_string(n));
    check(none * 100 < n, std::to_string(none) + " of " + std::to_string(n) + " snaps without an exchange");
    const int got = (std::max)(1, n - none);
    std::printf("       (%d snaps, %d tosses: the ball changes hands %.2f s after the snap on average, the back at %.1f yd/s; the quarterback carries his fake %.1f yd)\n", n, tosses,
                tSum / got, vSum / got, qbMove / got);
    check(tSum / got > 0.8 && tSum / got < 1.25, "mean exchange time " + std::to_string(tSum / got));
    check(vSum / got > 4.0, "the back takes it at " + std::to_string(vSum / got) + " yd/s on average (he stood for it at 1.4 from the gun)");
    check(qbMove / got > 1.0, "the quarterback stands after the exchange (" + std::to_string(qbMove / got) + " yd in 1.2 s)");
  });

  t("run exchange: a user on the quarterback is carried through the mesh and has the back the tick the ball is his", [&] {
    for (const char* id : {"dbl_iz", "ace_iz", "gun_trips__counter"}) {
      const OffPlay* play = playById(id);
      check(play != nullptr, std::string("no play ") + id);
      if (!play) continue;
      auto g = scrimmage(9700, 4, 5);
      auto sim = g->makePlay(*play, *defById("base_c3"), Side::Off, false);
      Ent* qb = sim->qb;
      Ent* rb = sim->offRole(play->run->carrier);
      check(sim->user == qb, std::string(id) + ": the user starts on the quarterback");
      // the stick held hard toward the sideline the whole way: it must not walk him off the mesh
      sim->input.move = V2{0, 1};
      // (stepped until the tick the ball changes hands: the user must be on the back at the end of that same tick)
      while (sim->isLive() && sim->t < 3 && !sim->handedOff) sim->step(SIM_DT);
      const bool switched = sim->user == rb && rb->userControlled && !qb->userControlled;
      check(sim->ball.holder == rb, std::string(id) + ": the back did not get the ball with a user on the quarterback");
      check(switched, std::string(id) + ": the user is not on the back in the tick he has the ball");
      // and the stick has him at once: the next ticks go the stick's way
      const double y0 = rb->pos.y;
      for (int k = 0; k < 20 && sim->isLive(); k++) sim->step(SIM_DT);
      check(!sim->isLive() || rb->vel.y > 0.5 || rb->pos.y > y0 + 0.1, std::string(id) + ": the back ignores the stick after the handoff");
    }
  });

  // place kicks (Sim/PlaceKick.cpp): a kick from `dist` yd (33: an extra point) in a fresh game, played to its end
  auto placeKick = [&](int dist, uint32_t seed, Game*& gOut) {
    static std::unique_ptr<Game> g;
    GameOptions o;
    o.seed = seed;
    g = std::make_unique<Game>(*league[seed % 32], *league[(seed * 7 + 3) % 32 == seed % 32 ? (seed + 1) % 32 : (seed * 7 + 3) % 32], o);
    const bool pat = dist == 33;
    g->phase = pat ? GamePhase::Pat : GamePhase::Scrimmage;
    g->ballOn = pat ? 85 : 100 - (dist - 17);
    g->down = 4;
    g->toGo = 4;
    gOut = g.get();
    return g->placeKickSim(pat);
  };

  t("place kicks: the snap, the hold and the foot on time, the line engaged, nobody standing still", [&] {
    int kicks = 0, early = 0, lineMen = 0, lineEngaged = 0, idle = 0, men = 0;
    for (uint32_t s = 1; s <= 300; s++) {
      Game* g = nullptr;
      auto sim = placeKick(s % 3 == 0 ? 33 : 25 + static_cast<int>(s % 30), s, g);
      std::map<const Ent*, double> firstEng, moved;
      double snapAt = -1, kickAt = -1;
      while (sim->isLive() && sim->t < 30) {
        sim->step(SIM_DT);
        for (Ent* e : sim->ents) {
          if ((e->engaged || !e->engagedBy.empty()) && !firstEng.count(e)) firstEng[e] = sim->t;
          if (sim->t > sim->placeSnapT() + 0.2 && sim->t < sim->placeKickT()) moved[e] += e->speed() * SIM_DT;
        }
      }
      for (const PlayEvent& ev : sim->events) {
        if (ev.type == "snap" && snapAt < 0) snapAt = ev.t;
        if (ev.type == "fgkick" && kickAt < 0) kickAt = ev.t;
      }
      check(snapAt > 0 && std::fabs(snapAt - sim->placeSnapT()) < 0.02, "no snap at its time (" + fx(snapAt) + ")");
      check(kickAt > 0, "the ball was never kicked");
      const double op = kickAt - snapAt;
      check(op > 1.15 && op < 1.62, "snap to foot " + fx(op) + " s");
      early += op < 1.2;
      check(sim->phase == SimPhase::Dead && sim->result, "the kick never ended");
      if (!sim->placeBlocked) {
        check(sim->t < sim->placeKickT() + 4.5, "an unblocked kick ran " + fx(sim->t) + " s");
        // untouched, the sim's flight is the game's kick
        if (!sim->placeTipped) check(sim->placeGood == sim->cfg.place->good, "the flown kick and the game's call disagree");
      }
      for (Ent* e : sim->ents) {
        const PlaceMan* m = sim->placeMan(e);
        check(m != nullptr, "a man with no job");
        if (m->job == PlaceJob::Guard || m->job == PlaceJob::Tackle || m->job == PlaceJob::End) {
          lineMen++;
          lineEngaged += firstEng.count(e) && firstEng[e] - snapAt <= 0.45;
        }
        if (m->job != PlaceJob::Hold && m->job != PlaceJob::Snap) {
          men++;
          idle += moved[e] < 0.15 && !firstEng.count(e);
        }
      }
      g->finishPlaceKick(*sim);
      kicks++;
    }
    check(lineEngaged >= 0.97 * lineMen, "the line engaged within 0.45 s of the snap on " + fx(100.0 * lineEngaged / lineMen, 1) + "% of its reps");
    check(idle <= 0.01 * men, fx(100.0 * idle / men, 1) + "% of the men never moved between the snap and the kick");
    check(kicks == 300 && early < 60, "operation times");
  });

  t("place kicks: blocked at NFL rates, by a hand where the ball is, the ball then loose", [&] {
    int fg = 0, fgB = 0, xp = 0, xpB = 0, defTD = 0;
    std::string firstEvents;
    for (uint32_t s = 1; s <= 6000; s++) {
      const bool pat = s % 2 == 0;
      Game* g = nullptr;
      auto sim = placeKick(pat ? 33 : 40 + static_cast<int>(s % 15), 1000 + s, g);
      bool looseSeen = false;
      while (sim->isLive() && sim->t < 30) {
        sim->step(SIM_DT);
        looseSeen = looseSeen || sim->ball.mode == BallMode::Loose;
      }
      (pat ? xp : fg)++;
      if (sim->placeBlocked) {
        (pat ? xpB : fgB)++;
        check(sim->placeBlockBy && sim->placeBlockBy->side == Side::Def, "a block by nobody on the defense");
        check(looseSeen, "a blocked kick that never came loose");
        check(sim->placeBlockX >= 0 && sim->placeBlockX < 10.5, "blocked " + fx(sim->placeBlockX, 1) + " yd past the spot");
        const SpecialResult r = g->finishPlaceKick(*sim);
        check(r.desc.find("BLOCKED") != std::string::npos, "the log does not say blocked: " + r.desc);
        defTD += r.desc.find("TOUCHDOWN") != std::string::npos || r.desc.find("TWO-POINT") != std::string::npos;
      } else {
        g->finishPlaceKick(*sim);
      }
    }
    const double fgR = 100.0 * fgB / fg, xpR = 100.0 * xpB / xp;
    // (NFL 2023: 40-54 yd ~2.6 %, extra points 0.65 %)
    check(fgR >= 1.2 && fgR <= 4.5, "40-54 yd field goals blocked " + fx(fgR) + "%");
    check(xpR >= 0.15 && xpR <= 1.5, "extra points blocked " + fx(xpR) + "%");
    std::printf("       (40-54 yd FG blocked %.2f%%, XP %.2f%%, %d run back for a score)\n", fgR, xpR, defTD);
  });

  t("place kicks: deterministic (the same game seed plays the same kick)", [&] {
    for (uint32_t s : {7u, 77u, 777u}) {
      std::string a, b;
      for (std::string* out : {&a, &b}) {
        Game* g = nullptr;
        auto sim = placeKick(44, s, g);
        sim->runToEnd(30);
        for (const PlayEvent& ev : sim->events) *out += ev.type + "@" + fx(ev.t, 3) + " ";
        *out += fx(sim->ball.pos.x, 4) + "," + fx(sim->ball.pos.y, 4);
      }
      check(a == b, "seed " + std::to_string(s) + " played two different kicks");
    }
  });

  // ---------------- eyes on the ball (PlaySim Tune::eyesOn, Research/NextLevel/02 A2)
  t("eyes on the ball: no pick by a defender who cannot see it; the trail man swipes at the hands; Cover 1 go-route picks drop", [&] {
    // over full games: every interception was made by a man who could see the ball, and the hands play happens
    int ints = 0, blind = 0, swipes = 0, overShoulder = 0;
    {
      Rng rng(808);
      for (int i = 0; i < 30; i++) {
        GameOptions o;
        o.seed = static_cast<uint32_t>(rng.intRange(1, 1000000000));
        Game g(*league[i % 32], *league[(i * 5 + 11) % 32], o);
        g.onPlayResult = [&](const PlaySim&, const PlayResult& r) {
          if (r.interception) {
            ints++;
            blind += r.intBlind;
            overShoulder += r.intFaceDeg > tune().eyesDeg;
          }
          swipes += r.pbuBlind;
        };
        g.simToEnd();
      }
    }
    check(ints >= 15, "too few interceptions to judge: " + std::to_string(ints));
    check(blind == 0, std::to_string(blind) + " of " + std::to_string(ints) + " interceptions by a defender who could not see the ball");
    check(swipes > 0, "no blind swipe at the hands in 30 games");
    // Cover 1 against four verticals: picks by the target's own man (the trail technique) with the rule and without
    auto trailPicks = [&](bool eyes, int& picks, int& att) {
      const double keep = tune().eyesOn;
      setTune("eyesOn", eyes ? 1 : 0);
      Rng rng(99);
      picks = att = 0;
      for (int k = 0; k < 900; k++) {
        PlayConfig cfg;
        cfg.off = league[k % 32].get();
        cfg.def = league[(k + 9) % 32].get();
        cfg.offPlay = playById("trips_4verts");
        cfg.defCall = defById("base_c1");
        cfg.los = 30;
        cfg.ballY = FIELD_W / 2;
        cfg.flip = k % 2 == 0;
        cfg.worldDir = 1;
        cfg.weather.tempF = 60;
        cfg.rng = rng.fork();
        PlaySim sim(cfg);
        const PlayResult& r = sim.runToEnd();
        if (r.kind != PlayKind::Pass || r.thrownAway) continue;
        att++;
        if (sim.intBy && sim.intBy->man && sim.intBy->man->p == r.target) picks++;
      }
      setTune("eyesOn", keep);
    };
    int pOn = 0, aOn = 0, pOff = 0, aOff = 0;
    trailPicks(true, pOn, aOn);
    trailPicks(false, pOff, aOff);
    std::printf("       (30 games: %d interceptions, %d over the shoulder, 0 blind; %d blind swipes. Cover 1 v four verticals: picks by the target's man %d of %d "
                "attempts, %d of %d without the rule)\n",
                ints, overShoulder, swipes, pOn, aOn, pOff, aOff);
    check(aOn > 300 && aOff > 300, "too few Cover 1 attempts");
    check(pOff >= 4, "too few trail-technique picks without the rule to compare: " + std::to_string(pOff));
    check(static_cast<double>(pOn) / aOn < 0.6 * static_cast<double>(pOff) / aOff, "trail-technique picks did not drop: " + std::to_string(pOn) + " vs " + std::to_string(pOff));
  });

  t("man coverage by the body: a double move beats a man defender who reads the break (02 A1)", [&] {
    League bodyL = createLeague(2027);  // (a league of its own: the injuries of the games in the tests before carry over)
    // Cover 1 press against the X receiver on a sluggo / an out-and-up and on a go: the man defender to his receiver when
    // the receiver is 16 yd down the field (the quarterback, a user's with the stick left alone, holds the ball behind max
    // protection). Reading
    // the route ahead (predictPos) he was never fooled; reading the body he jumps the first break and the second one
    // finds him driving on it
    // (afterBreak: the gap half a second after he reaches the route's first break point, not at 16 yd)
    auto gapAt = [&](const char* route, bool cue, double rr, bool afterBreak, int reps, double& gapOut, int& nOut) {
      const double keep = tune().manCue;
      setTune("manCue", cue ? 1 : 0);
      Rng rng(4242);
      double sum = 0;
      int n = 0;
      for (int k = 0; k < reps; k++) {
        PlayConfig cfg;
        cfg.off = bodyL[k % 32].get();
        cfg.def = bodyL[(k + 7) % 32].get();
        cfg.offPlay = playById("trips_4verts");
        cfg.defCall = defById("base_c1");
        cfg.los = 30;
        cfg.ballY = FIELD_W / 2;
        cfg.flip = k % 2 == 0;
        cfg.worldDir = 1;
        cfg.weather.tempF = 60;
        cfg.rng = rng.fork();
        PlaySim sim(cfg);
        Ent* x = sim.offRole("X");
        if (!x) continue;
        if (rr > 0) x->rr.routeRunning = rr;  // (his ratings for this play only: the sim reads Ent::rr)
        sim.hotRoute(x, route);
        sim.adjustShell(PlaySim::ShellAdj::Press);
        sim.setProtection(0, true);  // (max protect: the held ball is not sacked before the routes get there)
        sim.pickUserEnt(Side::Off);
        Ent* m = nullptr;
        double got = -1, brokeT = -1;
        while (sim.isLive() && sim.t < 5.0) {
          sim.step();
          if (!m)
            for (Ent* d : sim.def)
              if (d->state == EntState::Man && d->man == x) m = d;
          if (!m || sim.passThrown || x->state != EntState::Route) break;
          if (brokeT < 0 && x->routeIdx >= 1) brokeT = sim.t;
          if (afterBreak ? brokeT >= 0 && sim.t >= brokeT + 0.5 : x->pos.x - sim.los >= 16) {
            got = dist(x->pos, m->pos);
            break;
          }
        }
        if (got >= 0) {
          sum += got;
          n++;
        }
      }
      setTune("manCue", keep);
      gapOut = n ? sum / n : 0;
      nOut = n;
    };
    double gGoOn = 0, gSlOn = 0, gOuOn = 0, gGoOff = 0, gSlOff = 0, gOuOff = 0;
    int n1 = 0, n2 = 0, n3 = 0, n4 = 0, n5 = 0, n6 = 0;
    gapAt("go", true, 0, false, 400, gGoOn, n1);
    gapAt("slantgo", true, 0, false, 400, gSlOn, n2);
    gapAt("outnup", true, 0, false, 400, gOuOn, n3);
    gapAt("go", false, 0, false, 400, gGoOff, n4);
    gapAt("slantgo", false, 0, false, 400, gSlOff, n5);
    gapAt("outnup", false, 0, false, 400, gOuOff, n6);
    // the cut itself: half a second after an out's break, a 95 route runner against a 60 (Madden 26's cut reaction: his
    // route running against the man's coverage)
    double gHi = 0, gLo = 0, gHiOff = 0, gLoOff = 0;
    int m1 = 0, m2 = 0, m3 = 0, m4 = 0;
    gapAt("out", true, 95, true, 400, gHi, m1);
    gapAt("out", true, 60, true, 400, gLo, m2);
    gapAt("out", false, 95, true, 400, gHiOff, m3);
    gapAt("out", false, 60, true, 400, gLoOff, m4);
    std::printf("       (man defender to X at 16 yd, Cover 1 press: reading the body go %.2f / sluggo %.2f / out-and-up %.2f yd; reading the route %.2f / %.2f / %.2f. "
                "0.5 s after an out's break, route running 95 / 60: %.2f / %.2f yd, reading the route %.2f / %.2f)\n",
                gGoOn, gSlOn, gOuOn, gGoOff, gSlOff, gOuOff, gHi, gLo, gHiOff, gLoOff);
    check(n1 > 200 && n2 > 200 && n3 > 200 && n4 > 200 && n5 > 200 && n6 > 200 && m1 > 200 && m2 > 200, "too few reps reached the measuring point");
    // a double move beats him: more room at 16 yd than a go gets, by a margin the route read did not give it
    check(gSlOn > gGoOn + 0.3 && gOuOn > gGoOn + 0.3, "a double move did not beat the man reading the body: go " + fx(gGoOn) + ", sluggo " + fx(gSlOn) + ", out-and-up " + fx(gOuOn));
    check((gSlOn - gGoOn) + (gOuOn - gGoOn) > (gSlOff - gGoOff) + (gOuOff - gGoOff) + 0.5,
          "double moves gained no more against the body read than against the route read: " + fx(gSlOn - gGoOn) + " + " + fx(gOuOn - gGoOn) + " vs " + fx(gSlOff - gGoOff) +
              " + " + fx(gOuOff - gGoOff));
    // (route running on the cut is printed, not checked: half a second after an out's break the trailing man's cushion
    // makes the gap - he is a yard and a half off and going up the field - and his cut reaction barely shows in it)
  });

  t("leverage at engagement: no block forms on a man already past the blocker's hip (02 A5)", [&] {
    // full games: blocks formed on a defender already past the blocker's hip (Tune::levHip beyond his middle on the line
    // to the defender's goal), with the rule and without
    auto pastHip = [&](bool lev, int& past, int& formed, int& refused) {
      const double keep = tune().leverage;
      setTune("leverage", lev ? 1 : 0);
      past = formed = refused = 0;
      Rng rng(515);
      for (int i = 0; i < 8; i++) {
        GameOptions o;
        o.seed = static_cast<uint32_t>(rng.intRange(1, 1000000000));
        Game g(*league[(i * 3) % 32], *league[(i * 7 + 5) % 32], o);
        g.onPlayResult = [&](const PlaySim&, const PlayResult& r) {
          past += r.engPastHip;
          formed += r.engN;
          refused += r.engRefused;
        };
        g.simToEnd();
      }
      setTune("leverage", keep);
    };
    int pOn = 0, fOn = 0, rOn = 0, pOff = 0, fOff = 0, rOff = 0;
    pastHip(true, pOn, fOn, rOn);
    pastHip(false, pOff, fOff, rOff);
    // the arc: an end with 95 speed / 95 acceleration / 90 agility / 60 strength, and one with 70 / 70 / 65 / 95 (the same
    // pass rush, the same weight), against tackles of 70 speed, on a dropback the quarterback holds: how often he beats
    // the tackle inside 2.5 s, and how hard he walks him back while he is on him
    auto arc = [&](bool speedy, bool lev, double& winRate, double& push) {
      const double keep = tune().leverage;
      setTune("leverage", lev ? 1 : 0);
      Rng rng(616);
      int reps = 0, wins = 0;
      double pushSum = 0, pushN = 0;
      for (int k = 0; k < 500; k++) {
        PlayConfig cfg;
        cfg.off = league[k % 32].get();
        cfg.def = league[(k + 3) % 32].get();
        cfg.offPlay = playById("dbl_curls");
        cfg.defCall = defById("base_c3");
        cfg.los = 30;
        cfg.ballY = FIELD_W / 2;
        cfg.flip = k % 2 == 0;
        cfg.worldDir = 1;
        cfg.weather.tempF = 60;
        cfg.rng = rng.fork();
        Player* end = nullptr;
        std::vector<Player*> tackles;
        {
          PlaySim look(cfg);
          if (Ent* le = look.defRole("LE")) end = le->p;
          for (const char* tr : {"LT", "RT"})
            if (Ent* tk = look.offRole(tr)) tackles.push_back(tk->p);
        }
        if (!end || tackles.size() != 2) continue;
        const Player endWas = *end;
        std::vector<Player> tkWas;
        for (Player* tk : tackles) tkWas.push_back(*tk);
        end->r.speed = speedy ? 95 : 70;
        end->r.accel = speedy ? 95 : 70;
        end->r.agility = speedy ? 90 : 65;
        end->r.strength = speedy ? 60 : 95;
        end->r.passRush = 80;
        end->weightLb = 265;
        for (Player* tk : tackles) {
          tk->r.speed = 70;
          tk->r.accel = 70;
          tk->r.agility = 70;
          tk->r.strength = 80;
          tk->r.passBlock = 80;
          tk->weightLb = 315;
        }
        {
          PlaySim sim(cfg);
          sim.pickUserEnt(Side::Off);
          Ent* le = sim.defRole("LE");
          while (sim.isLive() && sim.t < 2.5) {
            sim.step();
            if (le && !le->engagedBy.empty() && le->engagedBy[0]->state == EntState::PassBlock) pushSum += le->linePush, pushN++;
          }
          if (le && le->wrIn) {
            reps++;
            wins += le->wrBeat || le->wrFree;
          }
        }
        *end = endWas;
        for (size_t i = 0; i < tackles.size(); i++) *tackles[i] = tkWas[i];
      }
      setTune("leverage", keep);
      winRate = reps ? static_cast<double>(wins) / reps : 0;
      push = pushN ? pushSum / pushN : 0;
    };
    double wS = 0, pS = 0, wP = 0, pP = 0, wSo = 0, pSo = 0, wPo = 0, pPo = 0;
    arc(true, true, wS, pS);
    arc(false, true, wP, pP);
    arc(true, false, wSo, pSo);
    arc(false, false, wPo, pPo);
    std::printf("       (8 games: blocks on a man past the hip %d of %d with the rule (%d refused), %d of %d without. The arc, beat the tackle inside 2.5 s / push while on him: "
                "speed end %.0f%% / %+.2f, power end %.0f%% / %+.2f; without the rule %.0f%% / %+.2f, %.0f%% / %+.2f)\n",
                pOn, fOn, rOn, pOff, fOff, 100 * wS, pS, 100 * wP, pP, 100 * wSo, pSo, 100 * wPo, pPo);
    check(fOn > 1000 && fOff > 1000, "too few blocks to judge");
    check(pOn == 0, std::to_string(pOn) + " blocks formed on a defender already past the blocker's hip");
    check(rOn > 0, "the rule never refused a block");
    check(pOff > 0, "without the rule no block formed past the hip either: the check would not see one");
    // (the arc is printed, not checked: the tackle's punch lands from setReach out, before a faster end is any wider, and
    // once on him the rep goes by the pass-rush skill the two ends share - both win about as often)
    check(wS > 0 && wP > 0, "an end never beat the tackle");
  });

  t("read keys: play action holds the linebackers up, a draw sends them to their drops (02 A4)", [&] {
    // the linebackers' depth past the line 1.5 s into the play (the ball not thrown) against Cover 3, by what was run: a
    // dropback and play action, an inside zone and a draw. Reading what they see, the fake keeps them shallow on play
    // action and the draw's pass look takes them back; keyed on the play's type, a draw fooled nobody
    auto lbDepth = [&](const char* play, bool keys) {
      const double keep = tune().readKeys;
      setTune("readKeys", keys ? 1 : 0);
      Rng rng(717);
      double sum = 0, n = 0;
      for (int k = 0; k < 300; k++) {
        PlayConfig cfg;
        cfg.off = league[k % 32].get();
        cfg.def = league[(k + 5) % 32].get();
        cfg.offPlay = playById(play);
        cfg.defCall = defById("base_c3");
        cfg.los = 30;
        cfg.ballY = FIELD_W / 2;
        cfg.flip = k % 2 == 0;
        cfg.worldDir = 1;
        cfg.weather.tempF = 60;
        cfg.rng = rng.fork();
        PlaySim sim(cfg);
        while (sim.isLive() && sim.t < 1.5 - 1e-9) sim.step();
        if (!sim.isLive() || sim.passThrown) continue;
        for (const Ent* d : sim.def)
          if (d->role == "MLB" || d->role == "WLB" || d->role == "SLB") sum += d->pos.x - sim.los, n++;
      }
      setTune("readKeys", keep);
      check(n > 300, std::string("too few linebackers measured on ") + play);
      return sum / n;
    };
    const double dbOn = lbDepth("dbl_curls", true), paOn = lbDepth("ace_pa", true), izOn = lbDepth("dbl_iz", true), drOn = lbDepth("trips_draw", true);
    const double dbOff = lbDepth("dbl_curls", false), paOff = lbDepth("ace_pa", false), izOff = lbDepth("dbl_iz", false), drOff = lbDepth("trips_draw", false);
    std::printf("       (linebacker depth at 1.5 s, reading keys: dropback %.1f, play action %.1f, inside zone %.1f, draw %.1f yd; keyed on the play's type: %.1f, %.1f, %.1f, %.1f)\n",
                dbOn, paOn, izOn, drOn, dbOff, paOff, izOff, drOff);
    check(paOn < dbOn - 1.5, "play action did not hold the linebackers up: " + fx(paOn, 1) + " against a dropback's " + fx(dbOn, 1));
    check(drOn > izOn + 1.0, "the draw did not send the linebackers back: " + fx(drOn, 1) + " against an inside zone's " + fx(izOn, 1));
    check(drOn - izOn > drOff - izOff + 0.5, "the draw fooled them no more than when they knew the play: " + fx(drOn - izOn, 1) + " vs " + fx(drOff - izOff, 1));
  });

  t("combo blocks: the uncovered lineman doubles the man beside him, drives him, and one of the two climbs to the backer (01 #4)", [&] {
    // an inside zone and a power against a 4-3 Cover 3 (four down, so a lineman is uncovered): how many combos are set,
    // how many doubles form and climb, whether the climber gets his backer, and how hard a doubled lineman is driven
    // against one blocked by one man
    struct Out {
      int plays = 0, set = 0, dbl = 0, climb = 0, hit = 0;
      double pushDbl = 0, nDbl = 0, pushOne = 0, nOne = 0;
    };
    // (its own league as created: the climber's rate moves with the rosters - over 3000 snaps i_power's runs 3.7 to
    // 9.3 % across leagues 2027-2030 - so the suite's league, which earlier tests' games leave in a different state
    // whenever the sim changes, moved it across the bar without the blocks changing)
    const League own = createLeague(2027);
    auto run = [&](const char* play, bool combo) {
      const double keep = tune().comboBlock;
      setTune("comboBlock", combo ? 2 : 0);  // (2: gap runs double too, not only the zone runs)
      Out o;
      Rng rng(818);
      for (int k = 0; k < 300; k++) {
        PlayConfig cfg;
        cfg.off = own[k % 32].get();
        cfg.def = own[(k + 7) % 32].get();
        cfg.offPlay = playById(play);
        cfg.defCall = defById("base_c3");
        cfg.los = 30;
        cfg.ballY = FIELD_W / 2;
        cfg.flip = k % 2 == 0;
        cfg.worldDir = 1;
        cfg.weather.tempF = 60;
        cfg.rng = rng.fork();
        PlaySim sim(cfg);
        while (sim.isLive() && sim.t < 12) {
          sim.step();
          if (sim.t > 1.5) continue;
          for (const Ent* d : sim.def) {
            if (!d->isDL || d->engagedBy.empty() || d->engagedBy[0]->state != EntState::RunBlock) continue;
            if (d->engagedBy.size() >= 2) o.pushDbl += d->linePush, o.nDbl++;
            else o.pushOne += d->linePush, o.nOne++;
          }
        }
        if (sim.isLive()) sim.endPlay("tackle");
        const PlayResult& r = *sim.result;
        o.plays++;
        o.set += r.comboSet;
        o.dbl += r.comboDbl;
        o.climb += r.comboClimb;
        o.hit += r.comboHit;
      }
      setTune("comboBlock", keep);
      return o;
    };
    for (const char* play : {"dbl_iz", "i_power"}) {
      if (!playById(play)) continue;
      const Out on = run(play, true), off = run(play, false);
      std::printf("       (%s, 300 snaps: combos set %d, doubled %d, climbed %d, the climber on his man %d; a doubled lineman's push %+.2f against %+.2f one on one; off: %d set)\n",
                  play, on.set, on.dbl, on.climb, on.hit, on.pushDbl / (std::max)(1.0, on.nDbl), on.pushOne / (std::max)(1.0, on.nOne), off.set);
      check(off.set == 0 && off.dbl == 0, std::string("combos with the rule off on ") + play);
      check(on.set >= on.plays / 2, std::string("too few combos set on ") + play + ": " + std::to_string(on.set) + " in " + std::to_string(on.plays));
      check(on.dbl * (std::string(play) == "dbl_iz" ? 2 : 3) >= on.set, std::string("too few doubles formed on ") + play + ": " + std::to_string(on.dbl) + " of " + std::to_string(on.set));
      check(on.climb * 2 >= on.dbl, std::string("too few climbs off the doubles on ") + play + ": " + std::to_string(on.climb) + " of " + std::to_string(on.dbl));
      // (a gap run's climber comes off a double held comboHold s, after its backer has gone to the ball: 1 in 8 there)
      // (2026-12-02: on league 2027 over 3000 snaps the climber gets his man on 23.5 % of dbl_iz's climbs and 8.4 % of
      // i_power's; bars 1 in 5 and 1 in 20, under them by more than the 300 snaps' standard error)
      check(on.hit * (std::string(play) == "dbl_iz" ? 5 : 20) >= on.climb, std::string("the climber rarely got his man on ") + play + ": " + std::to_string(on.hit) + " of " + std::to_string(on.climb));
      check(on.nDbl > 0 && on.pushDbl / on.nDbl < on.pushOne / (std::max)(1.0, on.nOne) - 0.15, std::string("a double did not drive the lineman harder than one blocker on ") + play);
    }
  });

  // one play config for the scenario tests below
  auto scen = [&](int k, const char* play, const char* call, Rng& rng, double down = 0, double toGo = 0) {
    PlayConfig cfg;
    cfg.off = league[k % 32].get();
    cfg.def = league[(k + 7) % 32].get();
    cfg.offPlay = playById(play);
    cfg.defCall = defById(call);
    cfg.los = 30;
    cfg.ballY = FIELD_W / 2;
    cfg.flip = k % 2 == 0;
    cfg.worldDir = 1;
    cfg.weather.tempF = 60;
    if (down > 0) cfg.down = down, cfg.toGo = toGo;
    cfg.rng = rng.fork();
    return cfg;
  };

  t("two-minute warning: after the play that reached it, at 2:00 between plays, and the clock stopped to the next snap", [&] {
    int warns = 0, ranOn = 0, beforePlay = 0, notAt2 = 0;
    Rng rng(969);
    for (int i = 0; i < 60; i++) {
      GameOptions o;
      o.seed = static_cast<uint32_t>(rng.intRange(1, 1000000000));
      Game g(*league[(i * 3) % 32], *league[(i * 13 + 5) % 32], o);
      g.simToEnd();
      for (size_t k = 0; k < g.log.size(); k++) {
        const PlayLog& l = g.log[k];
        if (l.desc != "Two-minute warning.") continue;
        warns++;
        // (logged with the clock where the play left it - past 2:00 only by the seconds of a play that ran through it)
        notAt2 += l.clock < 120 - 10 || l.clock > 120 + 1e-9;
        // (one past 2:00 comes right after the play that ran through it: the line before it has its clock)
        beforePlay += l.clock < 120 - 1e-9 && (k == 0 || std::fabs(g.log[k - 1].clock - l.clock) > 1e-9);
        // the next line on: the clock waited for the snap (only that play's own seconds come off)
        for (size_t n = k + 1; n < g.log.size(); n++) {
          if (g.log[n].clock >= l.clock - 1e-9) continue;  // (an extra point, a timeout: no clock)
          ranOn += l.clock - g.log[n].clock > 12;
          break;
        }
      }
    }
    std::printf("       (60 games: %d warnings; the clock ran on past one %d times; logged ahead of the play that reached it %d; not within a play of 2:00 %d)\n", warns, ranOn, beforePlay, notAt2);
    check(warns >= 110, "too few two-minute warnings: " + std::to_string(warns));
    check(ranOn == 0, std::to_string(ranOn) + " warnings with the clock running on to the next snap");
    check(beforePlay == 0, std::to_string(beforePlay) + " warnings logged ahead of the play that reached 2:00");
    check(notAt2 == 0, std::to_string(notAt2) + " warnings logged far from 2:00");
  });

  t("pace: accelerated clock arithmetic - floor, stopped clock, tempo, out of bounds, 2:00, 0:01, overtime", [&] {
    auto near = [](double a, double b) { return std::fabs(a - b) < 1e-9; };
    AccelClockIn in;
    in.floor = 15;
    in.playClock = 31;  // 9 real seconds since the whistle
    in.gameRunSince = 9;
    in.clockLive = true;
    in.shownClock = 600;
    AccelClockOut o = accelClock(in);
    check(near(o.playOff, 16) && near(o.gameOff, 16), "a quick call: down to 15 (" + fx(o.playOff) + ", " + fx(o.gameOff) + ")");
    AccelClockIn x = in;
    x.floor = 0;
    check(accelClock(x).playOff == 0 && accelClock(x).gameOff == 0, "off");
    x = in, x.clockLive = false;
    check(accelClock(x).playOff == 0 && accelClock(x).gameOff == 0, "a stopped clock (incompletion, timeout, change of possession)");
    x = in, x.tempo = true;
    check(accelClock(x).playOff == 0, "hurry-up / no-huddle / spike / chew clock");
    x = in, x.scrimmage = false;
    check(accelClock(x).playOff == 0, "a try or a kick");
    x = in, x.playClock = 12;
    check(accelClock(x).playOff == 0, "already under the floor");
    x = in, x.oobRestart = true;  // the clock waited 8 s for the spot: 40 - 15 - 8 = 17 game seconds from the whistle
    o = accelClock(x);
    check(near(o.playOff, 16) && near(o.gameOff, 8), "out of bounds: " + fx(o.gameOff));
    x = in, x.q = 2, x.shownClock = 130;
    o = accelClock(x);
    check(near(o.playOff, 16) && near(o.gameOff, 9), "stops short of 2:00 before the warning: " + fx(o.gameOff));
    x = in, x.q = 4, x.shownClock = 119;
    check(accelClock(x).playOff == 0, "inside 2:00 of the 4th");
    x = in, x.q = 2, x.shownClock = 300, x.twoMinGiven = true;
    check(accelClock(x).playOff == 0, "the warning given (clock put back over 2:00 by a penalty)");
    x = in, x.q = 5, x.shownClock = 100;
    check(accelClock(x).playOff == 0, "overtime's last two minutes");
    x = in, x.q = 1, x.shownClock = 6;
    o = accelClock(x);
    check(near(o.gameOff, 5), "never under 0:01: " + fx(o.gameOff));
    x = in, x.q = 3, x.playClockStart = 25, x.playClock = 22, x.gameRunSince = 3;  // (a 25 s clock: 25 - 15 = 10 from it)
    o = accelClock(x);
    check(near(o.playOff, 7) && near(o.gameOff, 7), "a 25 s clock");
    check(chewClockSnap(1.5) && !chewClockSnap(2.0), "chew clock snaps at the last safe second");
  });

  t("pace: accelerated clock - a human game's plays per game near the NFL's at the default, far over it when off", [&] {
    // A human game as the director plays it (bRealClock): between the plays the game clock runs the real seconds from the
    // whistle to the snap (gap), then the accelerated clock's share; the sim's own drawn runoff is replaced
    // (adjustBetweenPlays, as SyncRealClock does at the snap). Hurry and milk situations: the human's own tempo.
    auto humanGame = [&](uint32_t seed, int h, int a, int floor, double gap) {
      GameOptions o;
      o.seed = seed;
      Game g(*league[h], *league[a], o);
      for (int n = 0; n < 3000 && !g.isFinal(); n++) {
        if (g.phase != GamePhase::Scrimmage) {
          g.simStep();
          continue;
        }
        const double c0 = g.clock;
        const int q0 = g.q;
        const bool live = g.clockRunning, oob = g.lastOOB;
        const bool warned = (q0 == 2 || q0 == 4) && g.twoMin[q0];
        const Tempo tp = g.tempo();
        const size_t logN = g.log.size();
        if (!g.preSnap()) continue;
        if (live && g.q == q0 && g.log.size() == logN && c0 - g.clock > 0) {
          // (a timeout or the warning in preSnap: kept as the sim had it)
          const bool tempo = tp != Tempo::Normal;
          const double human = tp == Tempo::Hurry ? 7.0 : tp == Tempo::Milk ? 40.0 - kChewSnapAt : gap;
          const double realRun = oob ? (std::max)(0.0, human - 2.0) : human;  // (after a ball out of bounds the post-play's seconds are not run)
          AccelClockIn in;
          in.floor = floor;
          in.playClock = 40.0 - human;
          in.shownClock = c0 - realRun;
          in.gameRunSince = realRun;
          in.q = q0;
          in.twoMinGiven = warned;
          in.clockLive = true;
          in.oobRestart = oob;
          in.tempo = tempo;
          const double run = (std::min)(realRun + accelClock(in).gameOff, (std::max)(0.0, c0 - 1.0));
          g.adjustBetweenPlays(run - (c0 - g.clock));
        }
        // (the rest of Game::simStep's down)
        if (g.down == 4) {
          const FourthDownCall call = g.fourthDownCall();
          if (call == FourthDownCall::Punt) { g.punt(); continue; }
          if (call == FourthDownCall::Fg) { g.fieldGoal(); continue; }
        } else if ((g.q == 2 || g.q >= 4) && g.clock <= 6 && 100 - g.ballOn + 17 <= 56 && g.margin() >= -3) {
          g.fieldGoal();
          continue;
        }
        if (const std::optional<Penalty> pre = g.rollPresnap()) {
          g.applyPresnap(*pre);
          continue;
        }
        const OffPlay* op = g.cpuOffense();
        auto sim = g.makePlay(*op, *g.cpuDefense(*op));
        sim->runToEnd();
        g.finishPlay(*sim);
      }
      check(g.isFinal(), "a human-clock game did not finish");
      return (g.team.home.plays + g.team.away.plays) / 2.0;
    };
    const int games = 6;
    auto playsAt = [&](int floor, double gap) {
      double sum = 0;
      for (int i = 0; i < games; i++) sum += humanGame(7100 + i, (i * 5) % 32, (i * 11 + 3) % 32, floor, gap);
      return sum / games;
    };
    double cpu = 0;
    for (int i = 0; i < games; i++) {
      GameOptions o;
      o.seed = 7100 + i;
      Game g(*league[(i * 5) % 32], *league[(i * 11 + 3) % 32], o);
      g.simToEnd();
      cpu += (g.team.home.plays + g.team.away.plays) / 2.0 / games;
    }
    // NFL 2023-2025: 62.5 plays a team a game (SimCalibrate's NFL table); a quick caller snaps 10 s after the whistle
    const double nfl = 62.5;
    std::printf("       (plays a team a game, 15:00 quarters, %d games each: CPU sim %.1f, NFL %.1f)\n", games, cpu, nfl);
    double atDefault = 0, off = 0, bestErr = 1e9;
    int best = -1;
    for (double gap : {10.0, 18.0}) {
      std::printf("       (human snapping %.0f s after the whistle:", gap);
      for (int f : kAccelFloors) {
        const double p = playsAt(f, gap);
        std::printf(" %s %.1f", f ? ("floor " + std::to_string(f)).c_str() : "off", p);
        if (gap == 10.0) {
          if (f == kAccelDefault) atDefault = p;
          if (f == 0) off = p;
          if (f && std::fabs(p - nfl) < bestErr) bestErr = std::fabs(p - nfl), best = f;
        }
      }
      std::printf(")\n");
    }
    check(off > nfl + 15, "off: a quick caller has far more plays than the NFL (" + fx(off, 1) + ")");
    check(best == kAccelDefault, "the default floor is the one nearest the NFL for a quick caller (best " + std::to_string(best) + ")");
    check(std::fabs(atDefault - nfl) < 6, "the default floor's plays per game near the NFL's (" + fx(atDefault, 1) + ")");
  });

  t("clock: a live punt return takes its own seconds off once (the kick's are in it), not the drawn punt time as well", [&] {
    // a live return is played from the snap (the punter's catch and kick, the hang, the return): the clock that comes off
    // the punt and its return is that play's duration; it was the drawn 5-9 s for the kick on top of it
    int n = 0, over = 0;
    double worst = 0;
    for (int i = 0; i < 120 && n < 40; i++) {
      auto g = scrimmage(9900 + i, i % 32, (i + 9) % 32);
      g->q = 2;
      g->clock = 600;
      g->down = 4;
      g->toGo = 8;
      g->ballOn = 35;
      const double c0 = g->clock;
      g->punt(true);
      if (!g->pendingReturn) continue;
      const TeamKey rt = g->poss, pt = other(rt);
      std::vector<Player*> kickU = g->fgUnit(pt, true), recvU = g->fgUnit(rt, false);
      auto sim = g->kickReturnSim(recvU, kickU);
      const PlayResult& r = sim->runToEnd();
      if (r.endX <= 0 || r.td || r.turnover) continue;
      g->finishKickReturn(*sim);
      n++;
      const double took = c0 - g->clock;
      worst = (std::max)(worst, took - r.duration);
      over += took > r.duration + 0.05;
    }
    std::printf("       (%d live punt returns: the clock took the return's duration on %d, worst %+.1f s over it)\n", n, n - over, worst);
    check(n >= 10, "too few live punt returns: " + std::to_string(n));
    check(over == 0, std::to_string(over) + " live punts took more than the return's own seconds (worst " + fx(worst, 1) + " s over)");
  });

  t("catches: a completion is the target's, or went off somebody first (a tip the result carries)", [&] {
    int comps = 0, other = 0, untouched = 0;
    Rng rng(979);
    for (int i = 0; i < 60; i++) {
      GameOptions o;
      o.seed = static_cast<uint32_t>(rng.intRange(1, 1000000000));
      Game g(*league[(i * 7) % 32], *league[(i * 9 + 1) % 32], o);
      g.onPlayResult = [&](const PlaySim& sim, const PlayResult& r) {
        if (r.kind != PlayKind::Pass || !r.complete || sim.isReturn()) return;
        comps++;
        if (!r.target || r.target == r.receiver) return;
        other++;
        bool touched = false;
        for (const PlayEvent& e : r.events)
          touched = touched || e.type == "contested_inc" || e.type == "drop" || e.type == "batted" || e.type == "pbu" || e.type == "tip";
        untouched += !touched || !r.tippedBy;
      };
      g.simToEnd();
    }
    std::printf("       (60 games: %d completions, %d caught by another man after a touch, %d without one)\n", comps, other, untouched);
    check(comps > 1000, "too few completions");
    check(untouched == 0, std::to_string(untouched) + " passes caught by a man they were not thrown to, untouched on the way");
  });

  t("pass forecast: the outcome is known at the release and is what happens unless a flagged revision says otherwise", [&] {
    // every pass to a man (not a throwaway) over 60 games: the release's forecast (Ball::fcFate0) against the first play
    // on the ball (fcOut); a forecast left standing (no revision) must be what happened, by the man it named; how often
    // it is revised and why, and its miss on the time, the place and the height of the play on the ball
    int n = 0, unrev = 0, wrong = 0, noFc = 0;
    std::map<std::string, int> why;
    std::map<std::string, int> conf;
    std::vector<double> eT, eD, eZ;
    Rng rng(989);
    for (int i = 0; i < 60; i++) {
      GameOptions o;
      o.seed = static_cast<uint32_t>(rng.intRange(1, 1000000000));
      Game g(*league[(i * 5 + 2) % 32], *league[(i * 3 + 7) % 32], o);
      g.onPlayResult = [&](const PlaySim& sim, const PlayResult& r) {
        if (sim.isReturn() || !sim.passThrown || r.thrownAway || r.kind != PlayKind::Pass) return;
        if (r.fcFate0 == 0) {
          noFc++;
          return;
        }
        n++;
        static const char* nm5[] = {"-", "catch", "drop", "breakup", "int", "nobody"};
        conf[std::string(nm5[r.fcFate0]) + ">" + nm5[r.fcOut]]++;
        if (r.fcRev == 0) {
          unrev++;
          if (r.fcOut != r.fcFate0 || !r.fcByOk) wrong++;
          eT.push_back(std::fabs(r.fcErrT));
          eD.push_back(r.fcErrD);
          eZ.push_back(std::fabs(r.fcErrZ));
        } else {
          why[r.fcWhy.substr(0, r.fcWhy.find(':') == std::string::npos ? r.fcWhy.size() : r.fcWhy.find(':'))]++;
        }
      };
      g.simToEnd();
    }
    auto pct = [](std::vector<double> v, double q) {
      if (v.empty()) return 0.0;
      std::sort(v.begin(), v.end());
      return v[static_cast<size_t>(q * (v.size() - 1))];
    };
    std::printf("       (60 games: %d passes forecast, %d to a man not forecast; left standing %d (%.1f%%), revised %d (%.1f%%):", n, noFc, unrev, 100.0 * unrev / (std::max)(1, n), n - unrev,
                100.0 * (n - unrev) / (std::max)(1, n));
    for (auto& kv : why) std::printf(" %s %d", kv.first.c_str(), kv.second);
    std::printf(")\n       (left standing, the forecast's miss: time p50 %.2f p90 %.2f s, place p50 %.2f p90 %.2f yd, height p50 %.2f p90 %.2f yd)\n", pct(eT, 0.5), pct(eT, 0.9), pct(eD, 0.5),
                pct(eD, 0.9), pct(eZ, 0.5), pct(eZ, 0.9));
    std::printf("       (forecast > what happened:");
    for (auto& kv : conf) std::printf(" %s %d", kv.first.c_str(), kv.second);
    std::printf(")\n");
    check(n > 1500, "too few passes: " + std::to_string(n));
    check(noFc == 0, std::to_string(noFc) + " passes to a man with no forecast at the release");
    check(wrong == 0, std::to_string(wrong) + " forecasts left standing that were not what happened");
    check(unrev * 10 >= n * 6, "the forecast stood on too few passes: " + std::to_string(unrev) + " of " + std::to_string(n));
    check(pct(eT, 0.9) < 0.5 && pct(eD, 0.9) < 3.0, "the standing forecasts miss the time or the place of the catch by too much");
  });

  t("pass forecast, the defenders' plays: the bat, the contesting man and the tipped ball known at the release", [&] {
    // every pass to a man over 120 games: the release's bat (fcBatted0), the man at the catch point (fcContBy0) and the
    // tipped ball's fate (fc2Fate0) against what happened; a tip forecast left standing must be what happened
    int n = 0, bats = 0, batFc = 0, batBoth = 0, contN = 0, contOk = 0, tipN = 0, tipOk = 0, tipStand = 0, tipStandWrong = 0, tipWrongPlace = 0, tipAll = 0;
    std::map<std::string, int> tipConf;
    std::vector<double> eT, eD;
    Rng rng(991);
    for (int i = 0; i < 120; i++) {
      GameOptions o;
      o.seed = static_cast<uint32_t>(rng.intRange(1, 1000000000));
      Game g(*league[(i * 5 + 1) % 32], *league[(i * 11 + 4) % 32], o);
      g.onPlayResult = [&](const PlaySim& sim, const PlayResult& r) {
        if (sim.isReturn() || !sim.passThrown || r.thrownAway || r.kind != PlayKind::Pass || r.fcFate0 == 0) return;
        n++;
        bats += r.fcBattedOut;
        batFc += r.fcBatted0;
        batBoth += r.fcBatted0 && r.fcBattedOut;
        if (r.fcContBy0 && r.fcContOut) contN++, contOk += r.fcContBy0 == r.fcContOut;
        // (the tip only where the first play went as forecast: it is forecast off that play)
        if (r.fc2Fate0 != 0) tipAll++;
        if (r.fc2Fate0 != 0 && r.fcOut == r.fcFate0 && r.fcByOk) {
          static const char* nm5[] = {"-", "caught", "-", "knocked", "picked", "falls"};
          tipN++;
          tipConf[std::string(nm5[r.fc2Fate0]) + ">" + nm5[r.fc2Out]]++;
          const bool ok = r.fc2Out == r.fc2Fate0 && r.fc2ByOk;
          tipOk += ok;
          if (ok) eT.push_back(std::fabs(r.fc2ErrT)), eD.push_back(r.fc2ErrD);
          if (r.fcRev == 0) {
            tipStand++;
            tipStandWrong += !ok;
          }
        }
        if (r.fc2Fate0 != 0 && r.fcFate0 != 2 && r.fcFate0 != 3) tipWrongPlace++;
      };
      g.simToEnd();
    }
    auto pct = [](std::vector<double> v, double q) {
      if (v.empty()) return 0.0;
      std::sort(v.begin(), v.end());
      return v[static_cast<size_t>(q * (v.size() - 1))];
    };
    std::printf("       (120 games, %d passes: bats %d, forecast %d, both %d; contested catches with the man forecast %d, the same man %d (%.0f%%); "
                "tipped balls forecast %d, %d off a first play that went as forecast, right %d (%.0f%%), forecasts left standing %d)\n",
                n, bats, batFc, batBoth, contN, contOk, 100.0 * contOk / (std::max)(1, contN), tipAll, tipN, tipOk, 100.0 * tipOk / (std::max)(1, tipN), tipStand);
    std::printf("       (tipped ball, forecast > what happened:");
    for (auto& kv : tipConf) std::printf(" %s %d", kv.first.c_str(), kv.second);
    std::printf("; right ones' miss: time p50 %.2f p90 %.2f s, place p50 %.2f p90 %.2f yd)\n", pct(eT, 0.5), pct(eT, 0.9), pct(eD, 0.5), pct(eD, 0.9));
    check(n > 3000, "too few passes: " + std::to_string(n));
    check(bats > 20 && batFc > 10, "too few bats to judge: " + std::to_string(bats) + " / " + std::to_string(batFc));
    check(tipWrongPlace == 0, std::to_string(tipWrongPlace) + " tipped-ball forecasts on a first play that leaves no ball live");
    check(tipStandWrong == 0, std::to_string(tipStandWrong) + " tipped-ball forecasts left standing that were not what happened");
    check(contN > 200, "too few contested catches to judge: " + std::to_string(contN));
  });

  t("pass forecast, round 3: the release point, the hands at the line, a named breakup candidate on every pass", [&] {
    int n = 0, relOk = 0, relN = 0, lineOut = 0, lineFc = 0, lineBoth = 0, lineEng = 0, lineEngFc = 0, defPlays = 0, defNamed = 0, defNone = 0, noDef = 0;
    Rng rng(993);
    for (int i = 0; i < 120; i++) {
      GameOptions o;
      o.seed = static_cast<uint32_t>(rng.intRange(1, 1000000000));
      Game g(*league[(i * 7 + 3) % 32], *league[(i * 13 + 9) % 32], o);
      g.onPlayResult = [&](const PlaySim& sim, const PlayResult& r) {
        if (sim.isReturn() || !sim.passThrown || r.thrownAway || r.kind != PlayKind::Pass || r.fcFate0 == 0) return;
        n++;
        // (the release point: 0.7 m out, 0.3 m to the side - 0.83 yd from his feet - and 1.85 m up; a shovel from the waist)
        if (!sim.shovel) {
          relN++;
          relOk += std::fabs(sim.ball.relZ - 1.85 / 0.9144) < 1e-9 && std::fabs(sim.ball.relAt.x - sim.ball.throwX) <= 0.84 &&
                   std::fabs(sim.ball.relAt.x - sim.ball.throwX) > 0.0;
        }
        lineOut += r.fcBattedOut;
        lineFc += r.fcBatted0;
        lineBoth += r.fcBatted0 && r.fcBattedOut;
        lineEngFc += r.fcBatted0 && r.fcBatEngaged0;
        lineEng += r.fcBatted0 && r.fcBatEngaged0 && r.fcBattedOut;
        if (!r.fcDefBy0) noDef++;
        // the named man against the one who made a breakup or an interception
        if ((r.fcOut == 3 || r.fcOut == 4) && r.fcOutByP) {
          defPlays++;
          if (!r.fcDefBy0) defNone++;
          defNamed += r.fcDefBy0 == r.fcOutByP;
        }
      };
      g.simToEnd();
    }
    std::printf("       (120 games, %d passes: released from the hand %d of %d; hands at the line forecast %d, happened %d, both %d (engaged forecast %d, happened %d); "
                "breakups / picks %d, by the man named at the release %d (%.0f%%), none named %d; passes with no man named %d)\n",
                n, relOk, relN, lineFc, lineOut, lineBoth, lineEngFc, lineEng, defPlays, defNamed, 100.0 * defNamed / (std::max)(1, defPlays), defNone, noDef);
    check(relN > 1000 && relOk == relN, "passes not released from the hand: " + std::to_string(relN - relOk));
    check(lineOut > 20 && lineFc > 20, "too few hands at the line to judge: " + std::to_string(lineOut) + " / " + std::to_string(lineFc));
    check(lineBoth * 2 >= lineOut, "the line's hands were mostly not forecast: " + std::to_string(lineBoth) + " of " + std::to_string(lineOut));
    check(defPlays > 200, "too few breakups to judge");
    check(defNamed * 2 >= defPlays, "the named man made under half the breakups: " + std::to_string(defNamed) + " of " + std::to_string(defPlays));
  });

  // ---------------- the plays on a pass, committed at the release (PlaySim::commitPass; 2026-11-29)
  t("pass commit: every play on the ball happens as the release committed it - its man on his spot, its step, the ball at his hands", [&] {
    // CPU games, every pass to a man: what the release committed (the first play, the man at it, his hand point) against
    // the step it is due on; how often it is overturned, and why
    struct Rel {
      int fate = 0;
      const Ent* by = nullptr;
      double T = -1;
      V2 at{0, 0}, vel{0, 0};
      double face = 0;
      V3 hand{0, 0, 0};
      CatchClass cls = CatchClass::None;
      bool batted = false, checked = false;
    } rel;
    int manChecked = 0, passes = 0, overturned = 0, checked = 0, onStep = 0, posOk = 0, velOk = 0, faceOk = 0, handOk = 0, torso = 0, sideSet = 0, lowAll = 0, lowBehind = 0;
    std::map<std::string, int> cls;
    bool seen = false, over = false;
    cpuGames(30, 43, [&](const PlaySim& s, bool fresh) {
      if (fresh) {
        overturned += seen && over;  // (the last play's, as it ended)
        seen = over = false;
      }
      const Ball& b = s.ball;
      if (s.cfg.kick || s.cfg.place || !s.passThrown || b.away || b.fcFate0 == 0) return;
      if (!seen) {
        seen = true;
        passes++;
        rel = Rel{b.fcFate, b.fcBy, b.fcT, b.fcManAt, b.fcManVel, b.fcManFace, b.fcHand, b.fcClass, b.fcBatted, false};
        check(std::fabs(b.fcT - s.throwStart - std::round((b.fcT - s.throwStart) / SIM_DT) * SIM_DT) < 1e-6, "a committed play off the sim's steps");
        if (rel.fate >= 1 && rel.fate <= 4) {
          cls[catchClassName(rel.cls)]++;
          sideSet += b.fcHandSide != 0;
          // (a receiver's low ball: the hands in front of him, where the low catch captures have them)
          if (rel.cls == CatchClass::Low && rel.fate <= 2 && rel.by && rel.by->side == Side::Off) lowAll++, lowBehind += rel.hand.x < 0.0;
          check(b.fcFreezeT <= s.throwStart + 1e-9, "a CPU pass not frozen at the release");
        }
      }
      over = over || b.fcRev > 0;
      // the step it is due on, as committed (no overturn)
      if (rel.checked || rel.fate < 1 || rel.fate > 4 || b.fcRev > 0 || s.t < rel.T - 1e-9) return;
      rel.checked = true;
      checked++;
      static const std::map<int, std::vector<std::string>> kEv = {{1, {"catch", "divecatch", "oobcatch"}}, {2, {"drop", "contested_inc"}}, {3, {"pbu", "batted"}}, {4, {"int"}}};
      bool ev = false;
      for (const PlayEvent& e : s.events)
        if (std::fabs(e.t - rel.T) < 1e-9 && e.a == rel.by)
          for (const std::string& ty : kEv.at(rel.fate)) ev = ev || e.type == ty;
      onStep += ev && b.fcDone;
      // (the man himself, unless the play ended that step - a layout, or a catch the same step's tackle took down)
      const Ent* m = rel.by;
      if (rel.batted || rel.cls == CatchClass::Dive || !s.isLive() || m->state == EntState::Down) return;
      manChecked++;
      posOk += dist(m->pos, rel.at) < 0.05;
      velOk += dist(m->vel, rel.vel) < 0.25;
      const double df = std::fabs(std::remainder(m->face - rel.face, 2 * 3.14159265358979));
      faceOk += df < 5 * 3.14159265358979 / 180;
      // the ball against his hand point as committed (forward / left along his facing, height)
      const V2 fd{std::cos(rel.face), std::sin(rel.face)};
      const V2 hw{m->pos.x + fd.x * rel.hand.x - fd.y * rel.hand.y, m->pos.y + fd.y * rel.hand.x + fd.x * rel.hand.y};
      handOk += jsHypot(b.pos.x - hw.x, b.pos.y - hw.y, b.pos.z - rel.hand.z) < 0.1;
      // (never at his chest through his body: the hands out in front of it, or above / below it)
      const double hm = m->p->heightIn / 36.0;
      if (rel.cls != CatchClass::Swat && jsHypot(rel.hand.x, rel.hand.y) < 0.19 && rel.hand.z > 0.5 * hm + 0.01 && rel.hand.z < 0.82 * hm + 0.29) torso++;
    });
    overturned += seen && over;
    std::printf("       (30 games: %d passes, overturned %d (%.1f%%); %d plays checked on their step: event %d, man on his spot %d, his speed %d, facing %d, ball at the hand point %d; hand side set %d)\n",
                passes, overturned, 100.0 * overturned / (std::max)(1, passes), checked, onStep, posOk, velOk, faceOk, handOk, sideSet);
    std::printf("       (classes:");
    for (auto& kv : cls) std::printf(" %s %d", kv.first.c_str(), kv.second);
    std::printf(")\n");
    // (the hand point in front of him where his spot is his to choose - kHandLowF: 57 of 218 behind before it, 25 of 201
    // after; the rest are spots held in at the sideline or the end line, and arrivals the facing rule turns from his run)
    std::printf("       (a receiver's low balls: %d, the hand point behind him %d)\n", lowAll, lowBehind);
    check(lowAll > 20 && lowBehind * 6 <= lowAll, std::to_string(lowBehind) + " of " + std::to_string(lowAll) + " low balls met behind the receiver");
    check(passes > 1000, "too few passes: " + std::to_string(passes));
    check(overturned * 100 < passes * 4, "overturned on too many passes: " + std::to_string(overturned) + " of " + std::to_string(passes));
    check(checked > 600 && onStep == checked, "plays not on their committed step: " + std::to_string(checked - onStep) + " of " + std::to_string(checked));
    std::printf("       (%d men checked at the play)\n", manChecked);
    check(manChecked > 600 && posOk == manChecked && velOk == manChecked && faceOk == manChecked && handOk == manChecked,
          "men off their committed spot / speed / facing, or the ball off the hand point: " + std::to_string(manChecked - posOk) + " / " + std::to_string(manChecked - velOk) + " / " +
              std::to_string(manChecked - faceOk) + " / " + std::to_string(manChecked - handOk));
    check(torso == 0, std::to_string(torso) + " catches through the man's body");
    for (const char* c : {"chest", "high", "low", "dive", "toetap", "swat", "bat"}) check(cls[c] > 0, std::string("no ") + c + " class committed");
  });

  t("pass commit: a human's man in the play can change it until the freeze, never after", [&] {
    // the user throws to X, then takes X: moving him before Tune::freezeT s ahead of his play commits the pass again (the
    // plan follows him); after the freeze the stick is not his - he is on his committed spot at the play
    int tried = 0, followed = 0, frozenHeld = 0, heldTried = 0, freezeOk = 0;
    for (uint32_t seed = 71; seed < 151 && (tried < 8 || heldTried < 4); seed++) {
      GameOptions o;
      o.seed = seed;
      Game g(*league[10], *league[11], o);
      g.phase = GamePhase::Scrimmage;
      g.ballOn = 30;
      auto sim = g.makePlay(*playById("dbl_curls"), *defById("nk_c3"), Side::Off);
      PlaySim& s = *sim;
      int k = 0;
      while (s.isLive() && !s.dropDone && k++ < 300) s.step();
      for (int j = 0; j < 20 && s.isLive(); j++) s.step();
      s.input.throwTo = "X";
      k = 0;
      while (s.isLive() && !s.passThrown && k++ < 60) s.step();
      if (!s.isLive() || !s.passThrown || s.ball.fcFate < 1 || s.ball.fcFate > 2) continue;
      Ent* x = s.ball.target;
      s.setSlotEnt(0, x);
      s.step();
      if (!s.isLive() || s.ball.fcDone || s.ball.fcFreezeT - s.t < 0.15) continue;
      tried++;
      freezeOk += std::fabs(s.ball.fcFreezeT - (std::max)(s.t - SIM_DT, s.ball.fcT - tune().freezeT)) < 0.05 || std::fabs(s.ball.fcFreezeT - (s.ball.fcT - tune().freezeT)) < 1e-6;
      // before the freeze: run him at 90 degrees to his way for a few steps - the commitment follows him
      const int n0 = s.ball.fcCommits;
      const V2 side = x->vel.x * x->vel.x + x->vel.y * x->vel.y > 0.01 ? V2{-x->vel.y, x->vel.x} : V2{0, 1};
      s.input.move = scale(norm(side), 0.5);
      for (int j = 0; j < 6 && s.isLive() && !s.ball.fcDone && s.t < s.ball.fcFreezeT - SIM_DT; j++) s.step();
      followed += s.ball.fcCommits > n0;
      // after the freeze the stick is ignored: he plays it on his spot
      while (s.isLive() && !s.ball.fcDone && s.t < s.ball.fcFreezeT + 1e-9) s.step();
      if (!s.isLive() || s.ball.fcDone || s.ball.fcBy != x) continue;
      const V2 atF = s.ball.fcManAt;
      const double tF = s.ball.fcT;
      s.input.move = scale(norm(side), -1.0);
      const int nF = s.ball.fcCommits;
      while (s.isLive() && s.t < tF - 1e-9) s.step();
      if (s.isLive() && x->state != EntState::Down && s.ball.fcCommits == nF) heldTried++, frozenHeld += dist(x->pos, atF) < 0.05;
    }
    std::printf("       (%d user plays: committed again as he moved before the freeze %d, held on his spot after it %d of %d, freeze at the play less %.2f s %d)\n", tried, followed,
                frozenHeld, heldTried, tune().freezeT, freezeOk);
    check(tried >= 4, "too few user plays: " + std::to_string(tried));
    check(followed == tried, "the commitment did not follow a human's man before the freeze");
    check(heldTried >= 4 && frozenHeld == heldTried, "the stick moved a man off his committed spot after the freeze");
    check(freezeOk == tried, "the freeze not freezeT s before the play");
  });

  // ---------------- the user's hand in a pass (Sim/PassInput.cpp; 2026-12-10, Research/EAGameplay/03 Adopt 1-4, 9)
  struct UPass {
    std::unique_ptr<Game> g;
    std::unique_ptr<PlaySim> s;
    Ent* x = nullptr;  // (the user's man: the receiver thrown to, or the defender taken)
  };
  // (each test on a league of its own, as created: the shared one carries the injuries of every game the tests before
  // played, so these came out one way alone and another in the full run)
  std::unique_ptr<League> upL;
  auto upFresh = [&] { upL = std::make_unique<League>(createLeague(2027)); };
  // the user throws to X (with a lead on the stick) and takes X; no sim: no pass to him on this seed
  auto userPass = [&](uint32_t seed, const char* playId, const char* defId, const V2& lead) {
    UPass u;
    GameOptions o;
    o.seed = seed;
    u.g = std::make_unique<Game>(*(*upL)[10], *(*upL)[11], o);
    u.g->phase = GamePhase::Scrimmage;
    u.g->ballOn = 30;
    u.s = u.g->makePlay(*playById(playId), *defById(defId), Side::Off);
    PlaySim& s = *u.s;
    int k = 0;
    while (s.isLive() && !s.dropDone && k++ < 300) s.step();
    for (int j = 0; j < 20 && s.isLive(); j++) s.step();
    s.input.throwTo = "X";
    s.input.lead = lead;
    k = 0;
    while (s.isLive() && !s.passThrown && k++ < 60) s.step();
    if (!s.isLive() || !s.passThrown || s.ball.fcFate < 1 || s.ball.fcFate > 2 || s.ball.fcBy != s.ball.target) {
      u.s.reset();
      return u;
    }
    u.x = s.ball.target;
    s.setSlotEnt(0, u.x);
    return u;
  };
  // the CPU throws, the user takes the defender the commit names at the ball
  auto userDefPass = [&](uint32_t seed, const char* defId) {
    UPass u;
    GameOptions o;
    o.seed = seed;
    u.g = std::make_unique<Game>(*(*upL)[12], *(*upL)[13], o);
    u.g->phase = GamePhase::Scrimmage;
    u.g->ballOn = 30;
    u.s = u.g->makePlay(*playById("dbl_curls"), *defById(defId), Side::Def);
    PlaySim& s = *u.s;
    int k = 0;
    while (s.isLive() && !s.passThrown && k++ < 600) s.step();
    if (!s.isLive() || !s.passThrown || !s.ball.target || s.ball.fcFate < 1 || !s.ball.fcDefBy || s.ball.fcBatted) {
      u.s.reset();
      return u;
    }
    u.x = s.ball.fcDefBy;
    s.setSlotEnt(0, u.x);
    return u;
  };
  // the press (how: k) o s before the committed play; false: too late for it already
  auto pressAt = [&](UPass& u, BallPlay k, double o) {
    PlaySim& s = *u.s;
    if (s.ball.fcT - s.t < o + SIM_DT) return false;
    while (s.isLive() && !s.ball.fcDone && s.ball.fcT - (s.t + SIM_DT) > o + 1e-9) s.step();
    if (!s.isLive() || s.ball.fcDone) return false;
    s.input.playBall = true;
    s.input.ballPlay = k;
    s.step();
    return true;
  };
  auto runOut = [](PlaySim& s) {
    for (int k = 0; k < 2400 && s.isLive(); k++) s.step();
  };

  t("user pass: the press is graded by its timing - full just before the freeze, less early, nothing after it", [&] {
    upFresh();
    int n = 0, m = 0, perfOk = 0, earlyOk = 0, lateOk = 0, termOk = 0;
    double pNone = 0, pPerf = 0, pEarly = 0;
    for (uint32_t seed = 71; seed < 400 && n < 16; seed++) {
      // (four verticals: the ball long enough in the air for an early press)
      UPass base = userPass(seed, "trips_4verts", "nk_c3", V2{0, 0});
      if (!base.s || base.s->ball.fcT - base.s->t < 1.35) continue;
      const double p0 = base.s->ball.fateP;
      UPass a = userPass(seed, "trips_4verts", "nk_c3", V2{0, 0}), b = userPass(seed, "trips_4verts", "nk_c3", V2{0, 0}), c = userPass(seed, "trips_4verts", "nk_c3", V2{0, 0});
      if (!pressAt(a, BallPlay::Plain, 0.5) || !pressAt(b, BallPlay::Plain, 1.3) || !pressAt(c, BallPlay::Plain, 0.2)) continue;
      if (a.s->ball.fcPlayBy != a.x || b.s->ball.fcPlayBy != b.x) continue;  // (a commit the press did not reach: the man off the play)
      n++;
      perfOk += a.s->ball.fcPressGrade == 1.0;
      earlyOk += b.s->ball.fcPressGrade > 0.2 && b.s->ball.fcPressGrade < 0.5;
      lateOk += c.s->ball.fcPlayBy == nullptr && c.s->ball.fateP == p0 && c.x->ballPressT < 0;
      // (the odds where all three were rolled at the hands: a breakup or a ball nobody reaches has none)
      if (p0 >= 0 && a.s->ball.fateP >= 0 && b.s->ball.fateP >= 0) {
        m++, pNone += p0, pPerf += a.s->ball.fateP, pEarly += b.s->ball.fateP;
        termOk += a.s->ball.fcPressK > b.s->ball.fcPressK && b.s->ball.fcPressK > 0;
      }
    }
    std::printf("       (%d plays: perfect graded 1 %d, early 0.2-0.5 %d, late not counted %d, press term perfect > early > 0 %d; mean catch odds on %d none %.3f, early %.3f, perfect %.3f)\n", n,
                perfOk, earlyOk, lateOk, termOk, m, pNone / (std::max)(1, m), pEarly / (std::max)(1, m), pPerf / (std::max)(1, m));
    check(n >= 8, "too few user passes: " + std::to_string(n));
    check(perfOk == n && earlyOk == n && lateOk == n && termOk == m, "presses graded wrong");
    check(m >= 6 && pPerf > pNone && pEarly > pNone, "a press did not lift the catch odds");
  });

  t("user pass: the catch type picks the catch - possession surer and slower, run after the catch the other way, no layout on either", [&] {
    upFresh();
    int n = 0, m = 0, caught = 0, diveBad = 0;
    double p[4] = {0, 0, 0, 0}, k[4] = {0, 0, 0, 0}, sp[4] = {0, 0, 0, 0};
    int shoulder[4] = {0, 0, 0, 0};
    const BallPlay kinds[4] = {BallPlay::Plain, BallPlay::Possession, BallPlay::Rac, BallPlay::Aggressive};
    for (uint32_t seed = 71; seed < 500 && n < 24; seed++) {
      UPass u[4];
      bool ok = true;
      for (int i = 0; i < 4 && ok; i++) {
        u[i] = userPass(seed, "dbl_curls", "nk_c3", V2{0, 0});
        ok = u[i].s && pressAt(u[i], kinds[i], 0.5) && u[i].s->ball.fcPlayBy == u[i].x && u[i].s->ball.fcPlay == kinds[i];
      }
      if (!ok) continue;
      n++;
      // (the odds where all four were rolled at the hands)
      if (u[0].s->ball.fateP >= 0 && u[1].s->ball.fateP >= 0 && u[2].s->ball.fateP >= 0 && u[3].s->ball.fateP >= 0) {
        m++;
        for (int i = 0; i < 4; i++) p[i] += u[i].s->ball.fateP;
      }
      bool all = true;
      double s4[4];
      for (int i = 0; i < 4; i++) {
        PlaySim& s = *u[i].s;
        k[i] += s.ball.fcPressK;
        shoulder[i] += s.ball.fcClass == CatchClass::Shoulder;
        // (laid out for where the plain press was not: a ball he only reaches laid out is still laid out for)
        if ((i == 1 || i == 2) && s.ball.fcClass == CatchClass::Dive && u[0].s->ball.fcClass != CatchClass::Dive) diveBad++;
        // his speed 0.4 s after a catch
        const double catchT = s.ball.fcT;
        while (s.isLive() && s.t < catchT + 0.4 - 1e-9) s.step();
        all = all && s.isLive() && s.ball.holder == u[i].x && s.ball.fcOut == 1;
        s4[i] = u[i].x->speed();
      }
      if (all) {
        caught++;
        for (int i = 0; i < 4; i++) sp[i] += s4[i];
      }
    }
    const int mm = (std::max)(1, m);
    std::printf("       (%d plays: press term plain %.2f, possession %.2f, run after catch %.2f, aggressive %.2f; mean catch odds on %d %.3f / %.3f / %.3f / %.3f; caught in all four %d, speed 0.4 s on %.2f / %.2f / %.2f / %.2f yd/s; over the shoulder %d / %d / %d / %d; laid out for %d)\n",
                n, k[0] / n, k[1] / n, k[2] / n, k[3] / n, m, p[0] / mm, p[1] / mm, p[2] / mm, p[3] / mm, caught, sp[0] / (std::max)(1, caught), sp[1] / (std::max)(1, caught),
                sp[2] / (std::max)(1, caught), sp[3] / (std::max)(1, caught), shoulder[0], shoulder[1], shoulder[2], shoulder[3], diveBad);
    check(n >= 10, "too few user passes: " + std::to_string(n));
    check(k[1] > k[0] && k[0] > k[2], "the press term not possession > plain > run after the catch");
    check(m >= 6 && p[1] >= p[0] && p[0] >= p[2], "catch odds not possession >= plain >= run after the catch");
    check(caught >= 5 && sp[2] > sp[0] && sp[0] > sp[1], "speed through the catch not run after the catch > plain > possession");
    check(shoulder[2] >= shoulder[0], "a run-after-catch catch is over the shoulder less often than a plain one");
    check(diveBad == 0, std::to_string(diveBad) + " possession / run-after-catch catches laid out for");
  });

  t("user pass: the lead on the stick moves the aim before the quarterback's error; a CPU quarterback's is never led", [&] {
    upFresh();
    int n = 0, exact = 0, errOn = 0, over = 0;
    const V2 dirs[3] = {V2{1, 0}, V2{-1, 0}, V2{0, 1}};
    for (uint32_t seed = 71; seed < 300 && n < 30; seed++) {
      UPass base = userPass(seed, "dbl_curls", "nk_c3", V2{0, 0});
      if (!base.s) continue;
      for (const V2& d : dirs) {
        UPass l = userPass(seed, "dbl_curls", "nk_c3", d);
        if (!l.s) continue;
        n++;
        const Ball& b = l.s->ball;
        const V2 want = scale(d, tune().leadMax);
        check(dist(b.lead, want) < 1e-12, "the lead not as asked");
        const double moved = dist(sub(b.aimNoErr, base.s->ball.aimNoErr), want);
        exact += moved < 1e-6;
        over += dist(b.aimNoErr, base.s->ball.aimNoErr) > tune().leadMax + 1e-6;
        errOn += dist(b.targetSpot.value_or(b.aimNoErr), b.aimNoErr) > 1e-9;
      }
    }
    // a CPU quarterback with a lead left on the input: not led
    int cpu = 0, cpuLed = 0;
    for (uint32_t seed = 71; seed < 120; seed++) {
      GameOptions o;
      o.seed = seed;
      Game g(*league[12], *league[13], o);
      g.phase = GamePhase::Scrimmage;
      g.ballOn = 30;
      auto sim = g.makePlay(*playById("dbl_curls"), *defById("nk_c3"), Side::Def);
      sim->input.lead = V2{1, 0};
      for (int k = 0; k < 600 && sim->isLive() && !sim->passThrown; k++) sim->step();
      if (!sim->passThrown || sim->ball.away) continue;
      cpu++;
      cpuLed += len(sim->ball.lead) > 0;
    }
    std::printf("       (%d led throws: aim moved by the lead exactly %d, more than leadMax %d, the error still added %d; CPU throws %d, led %d)\n", n, exact, over, errOn, cpu, cpuLed);
    check(n >= 20 && exact * 10 >= n * 8, "the aim not moved by the lead: " + std::to_string(exact) + " of " + std::to_string(n));
    check(over == 0 && errOn == n, "a lead past leadMax, or the error left off");
    check(cpu >= 10 && cpuLed == 0, "a CPU quarterback's throw was led");
  });

  t("user pass: a defender's swat never picks it and breaks up the most, a pick picks it at more risk of the catch", [&] {
    upFresh();
    int n = 0, swatInt = 0, pbu[3] = {0, 0, 0}, ints[3] = {0, 0, 0};
    const BallPlay kinds[3] = {BallPlay::Plain, BallPlay::Swat, BallPlay::Pick};
    for (uint32_t seed = 1; seed < 900 && n < 60; seed++) {
      UPass u[3];
      bool ok = true;
      for (int i = 0; i < 3 && ok; i++) {
        u[i] = userDefPass(seed, "nk_c1");
        ok = u[i].s && pressAt(u[i], kinds[i], 0.5);
      }
      if (!ok) continue;
      n++;
      for (int i = 0; i < 3; i++) {
        const Ball& b = u[i].s->ball;
        if (b.fcBy == u[i].x) {
          pbu[i] += b.fcFate == 3;
          ints[i] += b.fcFate == 4;
          if (i == 1) swatInt += b.fcFate == 4;
        }
      }
    }
    std::printf("       (%d plays, the user's defender: breakups plain %d / swat %d / pick %d, interceptions %d / %d / %d)\n", n, pbu[0], pbu[1], pbu[2], ints[0], ints[1], ints[2]);
    check(n >= 30, "too few plays: " + std::to_string(n));
    check(swatInt == 0, "a swat came down with it");
    check(pbu[1] > pbu[0] && pbu[1] > pbu[2], "a swat does not break up more than a plain press or a pick");
    check(ints[2] > ints[1] && ints[2] + pbu[2] < pbu[1] + ints[1], "a pick does not pick, or gets to the ball as often as a swat (no risk)");
  });

  t("user pass: a knock-out at the catch is committed with its odds, drawn on the man at the catch, and never comes on a CPU play", [&] {
    upFresh();
    // (knock-outs forced for the mechanics: every contested catch near enough is one)
    const double keepB = tune().koBase;
    setTune("koBase", 8);
    int n = 0, ko = 0, koOk = 0;
    for (uint32_t seed = 71; seed < 700 && ko < 6; seed++) {
      UPass u = userPass(seed, "dbl_curls", "nk_c1", V2{0, 0});
      if (!u.s || !pressAt(u, BallPlay::Rac, 0.5)) continue;
      n++;
      PlaySim& s = *u.s;
      if (!s.ball.fcKO) continue;
      ko++;
      Ent* by = s.ball.fcKoBy;
      bool ok = s.ball.fcFate == 2 && by && by == s.ball.fcContBy && s.ball.fcKoP > 0.5 && s.ball.fcCause == PassWhy::Hit;
      runOut(s);
      bool ev = false;
      for (const PlayEvent& e : s.events) ev = ev || ((e.type == "drop" || e.type == "contested_inc") && e.a == u.x && e.b == by && e.note == "hit at the catch");
      ok = ok && ev && s.passWhyText().rfind("dropped: hit at the catch", 0) == 0;
      koOk += ok;
    }
    setTune("koBase", keepB);
    int cpuPasses = 0, cpuKo = 0;
    unsigned long long done = ~0ull;
    cpuGames(3, 917, [&](const PlaySim& s, bool) {
      if (s.isLive() || s.serial == done || !s.passThrown) return;
      done = s.serial;
      cpuPasses++;
      cpuKo += s.ball.fcKO || s.ball.fcKoP >= 0;
    });
    std::printf("       (%d user receivers pressing run after the catch, man coverage: %d knocked loose, %d as committed - the drop on its step, its man the contested one, its odds, its cause; CPU passes %d, knock-outs rolled %d)\n",
                n, ko, koOk, cpuPasses, cpuKo);
    check(ko >= 3 && koOk == ko, "knock-outs not committed as stated: " + std::to_string(koOk) + " of " + std::to_string(ko));
    check(cpuPasses > 50 && cpuKo == 0, "a knock-out rolled on a CPU play");
  });

  t("pass why: every incomplete pass states its stored cause, in the play log and the sim", [&] {
    int inc = 0, stated = 0, drops = 0, dropOk = 0, logInc = 0, logWhy = 0;
    unsigned long long done = ~0ull;
    std::map<std::string, int> causes;
    Rng rng(4711);
    for (int gi = 0; gi < 4; gi++) {
      const int h = rng.intRange(0, 31);
      const int a = (h + 1 + rng.intRange(0, 30)) % 32;
      GameOptions o;
      o.seed = static_cast<uint32_t>(rng.intRange(1, 1000000000));
      Game game(*league[h], *league[a], o);
      game.onSimStep = [&](const PlaySim& s) {
        if (s.isLive() || s.serial == done || !s.passThrown || s.ball.away || !s.result || !s.result->incomplete) return;
        done = s.serial;
        inc++;
        const std::string w = s.passWhyText();
        stated += !w.empty();
        causes[passWhyName(s.ball.fcCause)]++;
        if (s.ball.fcOut == 2) {
          drops++;
          const PassWhy c = s.ball.fcCause;
          dropOk += c != PassWhy::Hit && c != PassWhy::Timing && w.rfind("dropped: ", 0) == 0;  // (no user: never a knock-out or a press's timing)
        }
      };
      game.simToEnd();
      for (const PlayLog& l : game.log)
        if (l.desc.find(" incomplete") != std::string::npos) logInc++, logWhy += !l.why.empty();
    }
    std::printf("       (4 games: %d incomplete passes, stated %d; drops %d, a CPU drop's cause %d; log lines incomplete %d, with why %d; causes:", inc, stated, drops, dropOk, logInc, logWhy);
    for (const auto& kv : causes) std::printf(" %s %d", kv.first.c_str(), kv.second);
    std::printf(")\n");
    check(inc > 40 && stated == inc, "incomplete passes without a stated cause: " + std::to_string(inc - stated) + " of " + std::to_string(inc));
    check(dropOk == drops, "drops without a CPU cause");
    check(logInc > 40 && logWhy == logInc, "play log lines without the cause: " + std::to_string(logInc - logWhy) + " of " + std::to_string(logInc));
  });

  // ---------------- tackles committed at reach time (Sim/Tackle.cpp; PlaySim::tks; 2026-11-29)
  t("tackle commit: every meeting is met as committed - the contact on its step, the carrier on his line, the tackler at the capture's place, the ball where the capture puts it down", [&] {
    int contacts = 0, evOk = 0, carOk = 0, runN = 0, byOk = 0, downN = 0, fitOk = 0, spotN = 0, spotOk = 0;
    double byMax = 0, carMax = 0;
    cpuGames(16, 61, [&](const PlaySim& s, bool) {
      for (const PlaySim::TackleCommit& k : s.tks) {
        if (!k.tkDone || k.tkFate == 0 || std::fabs(s.t - k.tkT) > 1e-9) continue;
        contacts++;
        bool ev = false;
        for (const PlayEvent& e : s.events) {
          if (std::fabs(e.t - k.tkT) > 1e-9) continue;
          if (k.tkFate == 1) ev = ev || (e.type == "tackle" && e.a == k.tkBy && e.b == k.tkCar);
          if (k.tkFate == 3) ev = ev || (e.type == "broken" && e.a == k.tkCar && e.b == k.tkBy);
          if (k.tkFate == 2) ev = ev || ((e.type == "broken" || e.type == "divemiss") && e.b == k.tkBy);
          if (k.tkFate == 4) ev = ev || (e.type == "hitthrow" && e.a == k.tkBy);
        }
        evOk += ev;
        carOk += k.tkResCar <= 0.05;
        carMax = (std::max)(carMax, k.tkResCar);
        if (k.byP.size() > 1) runN++, byOk += k.tkResBy <= 0.12, byMax = (std::max)(byMax, k.tkResBy);
        if (k.tkFate == 1 && !k.tkFumble) downN++, fitOk += k.tkFitErr <= tune().tkSpotTol + 1e-9;
      }
      // the whistle: the ball spotted where the capture first put ball, knee or elbow down
      if (!s.isLive() && s.result && (s.endReason == "tackle" || s.endReason == "sack")) {
        for (const PlaySim::TackleCommit& k : s.tks)
          if (k.tkDone && k.tkFate == 1 && k.tkSpotT >= 0 && std::fabs(s.t - k.tkSpotT) < 1e-9 && s.ball.holder == k.tkCar) {
            spotN++;
            spotOk += std::fabs(s.result->endX - (std::min)(110.0, (std::max)(-10.0, k.tkSpot.x))) < 1e-6;
          }
      }
    });
    std::printf("       (16 games: %d contacts - its event on the step %d, the carrier on his line %d (max %.3f yd), tackler run to the capture's place %d of %d within 0.12 yd (max %.3f); down %d, the capture's spot within the momentum's tolerance %d; whistles %d, spotted at the capture's touchdown %d)\n",
                contacts, evOk, carOk, carMax, byOk, runN, byMax, downN, fitOk, spotN, spotOk);
    check(contacts > 1500, "too few contacts: " + std::to_string(contacts));
    check(evOk == contacts, "contacts without their event on the committed step: " + std::to_string(contacts - evOk));
    check(carOk * 100 >= contacts * 99, "carriers off their committed line at the contact: " + std::to_string(contacts - carOk));
    // (the run is checked against the plan every step until the contact; a bump in the contact's own step is the rest)
    check(byOk * 1000 >= runN * 995 && byMax < 0.5,"tacklers off the capture's place after their run: " + std::to_string(runN - byOk) + " (max " + fx(byMax, 3) + ")");
    check(fitOk * 100 >= downN * 85, "captures' spots off the momentum's: " + std::to_string(downN - fitOk) + " of " + std::to_string(downN));
    check(spotN > 500 && spotOk == spotN, "whistles not spotted at the capture's touchdown: " + std::to_string(spotN - spotOk) + " of " + std::to_string(spotN));
  });

  t("tackle commit: every man of a meeting is on its capture's path at its contact (the assist at his hit)", [&] {
    // down / broken / hit as he throws: the carrier (when the capture has him) and the tackler are on the capture at tkT;
    // a committed second man at tkT + aHit while the play lives
    int men = 0, off = 0, asMen = 0, asOff = 0, hang = 0, playOver = 0;
    std::map<std::string, int> why;
    cpuGames(16, 83, [&](const PlaySim& s, bool) {
      if (!s.isLive())
        for (const PlaySim::TackleCommit& k : s.tks) {
          hang += !k.tkDone && k.tkFate != 0;  // (a meeting left open past the play's end: the renderer waits on it)
          playOver += k.tkFate == 0 && k.tkWhy == "play over" && std::fabs(k.tkT - s.t) >= 0;
        }
      for (const PlaySim::TackleCommit& k : s.tks) {
        if (!k.tkDone || (k.tkFate != 1 && k.tkFate != 3 && k.tkFate != 4) || k.tkClip < 0) continue;
        const tkcap::Cap& cp = tkcap::kCaps[k.tkClip];
        if (std::fabs(s.t - k.tkT) < 1e-9) {
          const std::pair<const Ent*, int> roles[2] = {{k.tkCar, 0}, {k.tkBy, 1}};
          for (const auto& rm : roles) {
            // (a stumble's carrier, Tune::stumbleP: on his own Stumble capture, tkCarClip)
            const bool stumbler = rm.second == 0 && k.tkCarClip >= 0;
            const int want = stumbler ? k.tkCarClip : k.tkClip;
            const tkcap::Man& m = stumbler ? tkcap::kCaps[k.tkCarClip].c : rm.second == 0 ? cp.c : cp.t;
            if (!m.asset || !*m.asset || m.pathN <= 0) continue;
            men++;
            if (rm.first->capIdx != want || rm.first->capRole != rm.second) {
              off++;
              why[std::string(rm.second ? "tackler" : "carrier") + " fate " + std::to_string(k.tkFate) + " kind " + std::to_string(cp.kind) + (rm.first->capIdx >= 0 ? " in another capture" : rm.first->state == EntState::Down ? " down" : "")]++;
            }
          }
        }
        if (k.tkAssist && cp.aHit >= 0 && std::fabs(s.t - (k.tkT + std::lround(cp.aHit / SIM_DT) * SIM_DT)) < 1e-9 && s.isLive()) {
          asMen++;
          if (k.tkAssist->capIdx != k.tkClip)
            asOff++, why["assist" + std::string(k.tkAssist->state == EntState::Down ? " down" : "") + (k.tkAssist->capIdx >= 0 ? " in another capture" : "") +
                         (k.tkAssist->engaged ? " engaged" : "") + " (st " + k.tkAssist->stateName() + ", fumbled " + std::to_string(k.tkFumble) + ", fate " +
                         std::to_string(k.tkFate) + ", started " + std::to_string(k.asStarted) + ", aHit " + std::to_string(cp.aHit) + ")"]++;
        }
      }
    });
    std::printf("       (16 games: %d men at their contact, %d not on the capture's path; %d assists at their hit, %d not; meetings the play's end called off %d, left open %d:", men, off,
                asMen, asOff, playOver, hang);
    for (auto& kv : why) std::printf(" [%s] %d", kv.first.c_str(), kv.second);
    std::printf(")\n");
    check(men > 2000, "too few men: " + std::to_string(men));
    check(off == 0 && asOff == 0, "men of a meeting not on its capture's path at the contact: " + std::to_string(off) + " + assists " + std::to_string(asOff));
    check(hang == 0, "meetings left open past the play's end: " + std::to_string(hang));
  });

  t("tackle down: each man is down at least his capture's path and, when it leaves him down, the pack's get-up after it", [&] {
    std::vector<double> before, after, raised;
    int men = 0, shortOnes = 0;
    for (int ci = 0; ci < tkcap::kNumCaps; ci++)
      for (int role = 0; role < 3; role++) {
        const tkcap::Cap& cp = tkcap::kCaps[ci];
        const tkcap::Man& m = role == 0 ? cp.c : role == 1 ? cp.t : cp.a;
        if (!m.asset || !*m.asset || m.pathN <= 0 || m.downT < 0) continue;
        men++;
        const double getUp = m.faceUp == 1 ? tkcap::kGetUpFaceUp : tkcap::kGetUpFaceDown;
        const double old = (std::max)(0.0, static_cast<double>(m.lieT)) + (m.upT > 0 ? m.upT : getUp);
        const double end = tkcap::kPath[m.path0 + m.pathN - 1].t;
        const bool downAtEnd = m.upT <= 0 || m.lieT >= end;
        const double now = PlaySim::captureDownFor(ci, role);
        before.push_back(old), after.push_back(now);
        if (now > old + 1e-6) raised.push_back(now - old);
        shortOnes += now < end + (downAtEnd ? getUp : 0.0) - 1e-6;
      }
    auto q = [](std::vector<double> v, double f) {
      if (v.empty()) return 0.0;
      std::sort(v.begin(), v.end());
      return v[(std::min)(v.size() - 1, static_cast<size_t>(f * (v.size() - 1) + 0.5))];
    };
    std::printf("       (%d men down in a capture: down for p10 %.2f / p50 %.2f / p90 %.2f s after the contact (before: %.2f / %.2f / %.2f); raised %zu, by p50 %.2f / p90 %.2f s; short of the rule %d)\n",
                men, q(after, 0.1), q(after, 0.5), q(after, 0.9), q(before, 0.1), q(before, 0.5), q(before, 0.9), raised.size(), q(raised, 0.5), q(raised, 0.9), shortOnes);
    check(men > 500 && shortOnes == 0, "men up before their capture's path has run out (and its get-up): " + std::to_string(shortOnes));
  });

  t("tackle down: a man down lies where his capture left him, moved by nobody, and is up at his time", [&] {
    std::map<const Ent*, V2> last;
    std::map<const Ent*, double> lastT;
    int lyingSteps = 0, moved = 0, upLate = 0, gliders = 0;
    double movedMax = 0;
    cpuGames(20, 67, [&](const PlaySim& s, bool fresh) {
      if (fresh) last.clear(), lastT.clear();
      for (const Ent* e : s.ents) {
        // (a man past the end of his capture's path, or down with none: he lies still)
        bool still = false;
        if (e->capIdx >= 0 && e->state == EntState::Down) {
          const tkcap::Cap& cp = tkcap::kCaps[e->capIdx];
          const tkcap::Man& m = e->capRole == 0 ? cp.c : e->capRole == 1 ? cp.t : cp.a;
          const double end = m.pathN > 0 ? tkcap::kPath[m.path0 + m.pathN - 1].t : 0.0;
          still = s.t - e->capT0 > end + 2 * SIM_DT;
        } else if (e->state == EntState::Down && e->capIdx < 0 && e->looseDiveT < 0) {
          still = true;
        }
        auto it = last.find(e);
        if (still && it != last.end() && std::fabs(lastT[e] - (s.t - SIM_DT)) < 1e-9) {
          lyingSteps++;
          const double dm = dist(e->pos, it->second);
          if (dm > 1e-6) moved++, movedMax = (std::max)(movedMax, dm), gliders += dm > 0.05;
        }
        if (still) last[e] = e->pos, lastT[e] = s.t;
        else last.erase(e);
        if (e->downUntil >= 0 && s.t > e->downUntil + SIM_DT + 1e-9 && s.isLive()) upLate++;
      }
    });
    std::printf("       (20 games: %d steps of a man lying still checked, moved on %d (max %.3f yd, %d over 0.05); men still down past their time %d)\n", lyingSteps, moved, movedMax,
                gliders, upLate);
    check(lyingSteps > 600, "too few lying steps to judge: " + std::to_string(lyingSteps));
    check(moved == 0, "men moved while down: " + std::to_string(moved));
    check(upLate == 0, "men still down past their capture's lie and get-up: " + std::to_string(upLate));
  });

  t("tackle recovery: a broken tackle's carrier is held for his capture's own recovery (Tune::carRecover), and a stumble "
    "(Tune::stumbleP) puts him on a Stumble capture that keeps him up, off balance a little past it", [&] {
    // the recovery table is written with kCaps by the same tool run: the same captures, key by key
    bool inStep = tkcap::kNumRec == tkcap::kNumCaps;
    for (int i = 0; inStep && i < tkcap::kNumCaps; i++) inStep = tkcap::kRec[i].kind == tkcap::kCaps[i].kind && std::strcmp(tkcap::kRec[i].key, tkcap::kCaps[i].key) == 0;
    check(inStep, "TackleRecover.h is not in step with TackleCaps.h: re-run Tools/Anim/tackle_table.py");
    const League own = createLeague(2027);  // (a league of its own: the injuries of the games before carry over)
    auto pathEnd = [](const tkcap::Man& m) { return m.pathN > 0 ? static_cast<double>(tkcap::kPath[m.path0 + m.pathN - 1].t) : 0.0; };
    auto recHold = [](int ci) { return (std::min)((std::max)(static_cast<double>(tkcap::kRec[ci].car), tune().carRecMin), tune().carRecMax); };
    const double keepR = tune().carRecover, keepS = tune().stumbleP;
    int held[2] = {0, 0}, heldOk[2] = {0, 0}, stumbles[2] = {0, 0}, stumbleOk = 0;
    for (int mode = 0; mode < 2; mode++) {
      tune().carRecover = mode;
      tune().stumbleP = mode ? 0.5 : 0.0;
      for (int g = 0; g < 10; g++) {
        GameOptions o;
        o.seed = static_cast<uint32_t>(4400 + g);
        Game game(*own[(g * 5) % own.size()], *own[(g * 5 + 3) % own.size()], o);
        game.onSimStep = [&](const PlaySim& s) {
          for (const PlaySim::TackleCommit& k : s.tks) {
            if (!k.tkDone || k.tkFate != 3 || std::fabs(s.t - k.tkT) > 1e-9) continue;
            const Ent* c = k.tkCar;
            if (k.tkCarClip >= 0) {
              // a stumble: the carrier on his own Stumble capture (one that keeps him up) for its recovery, off balance past
              // it; the tackler on the broken tackle's part; its event on the step
              stumbles[mode]++;
              const tkcap::Cap& sc = tkcap::kCaps[k.tkCarClip];
              const double want = (std::min)(pathEnd(sc.c), recHold(k.tkCarClip));
              stumbleOk += c->capIdx == k.tkCarClip && c->capRole == 0 && sc.kind == tkcap::Stumble && sc.c.downT < 0 && k.tkBy->capIdx == k.tkClip &&
                           std::fabs(c->capHold - want) < 1e-6 && c->staggerT > s.t + c->capHold && countEv(s, "stumble", s.t) == 1;
              continue;
            }
            if (tkcap::kCaps[k.tkClip].kind != tkcap::Broken || c->capIdx != k.tkClip) continue;
            const double want = (std::min)(pathEnd(tkcap::kCaps[k.tkClip].c), mode ? recHold(k.tkClip) : 0.5);
            held[mode]++;
            heldOk[mode] += std::fabs(c->capHold - want) < 1e-6;
          }
        };
        game.simToEnd();
      }
    }
    tune().carRecover = keepR;
    tune().stumbleP = keepS;
    std::printf("       (10 games each: broken tackles' carriers held 0.5 s %d of %d, their capture's recovery %d of %d; stumbles with them off %d, on %d - on their capture as committed %d)\n",
                heldOk[0], held[0], heldOk[1], held[1], stumbles[0], stumbles[1], stumbleOk);
    check(held[0] > 20 && heldOk[0] == held[0], "broken tackles' carriers not held kCarHold with carRecover 0");
    check(held[1] > 20 && heldOk[1] == held[1], "broken tackles' carriers not held their capture's recovery with carRecover 1");
    check(stumbles[0] == 0, "stumbles committed with stumbleP 0");
    check(stumbles[1] > 8 && stumbleOk == stumbles[1], "stumbles not as committed: " + std::to_string(stumbles[1] - stumbleOk) + " of " + std::to_string(stumbles[1]));
  });

  t("tackle sacks: a sacked quarterback's throw ends at the contact - nothing pending past it, nothing thrown after it, but a hit as he throws", [&] {
    int sacks = 0, pendingAt = 0, thrownAfter = 0, hitThrows = 0;
    cpuGames(16, 83, [&](const PlaySim& s, bool) {
      for (const PlaySim::TackleCommit& k : s.tks) {
        if (!k.tkDone || k.tkCar != s.qb || std::fabs(s.t - k.tkT) > 1e-9) continue;
        if (k.tkFate == 4) {
          hitThrows++;
          continue;
        }
        if (k.tkFate != 1) continue;
        sacks++;
        pendingAt += s.pendingThrow.has_value();
      }
      // at the play's end: no throw after any contact that put the quarterback down but a hit as he throws
      if (!s.isLive() && s.result)
        for (const PlaySim::TackleCommit& k : s.tks) {
          if (!k.tkDone || k.tkCar != s.qb || k.tkFate != 1) continue;
          for (const PlayEvent& e : s.events)
            if ((e.type == "throw" || e.type == "throwaway") && e.t > k.tkT + 1e-9) thrownAfter++;
        }
    });
    std::printf("       (16 games: %d contacts that put the quarterback down, a throw still pending at the contact %d, thrown after it %d; hits as he throws %d)\n", sacks, pendingAt,
                thrownAfter, hitThrows);
    check(sacks > 30, "too few sacks: " + std::to_string(sacks));
    check(pendingAt == 0, "a throw still pending at a sack's contact: " + std::to_string(pendingAt));
    check(thrownAfter == 0, "a throw released after a sack's contact: " + std::to_string(thrownAfter));
  });

  t("tackle overturns: a meeting's outcome changes only for a human, or the quarterback's own throw; called off for a block or the ball gone", [&] {
    std::map<std::pair<unsigned long long, size_t>, int> fate0;
    int meetings = 0, changedQb = 0, changedOther = 0, cancelled = 0, clipChanged = 0;
    std::map<std::string, int> whyOff;
    std::map<std::pair<unsigned long long, size_t>, int> clip0;
    std::map<std::pair<unsigned long long, size_t>, bool> doneSeen;
    cpuGames(16, 73, [&](const PlaySim& s, bool) {
      for (size_t i = 0; i < s.tks.size(); i++) {
        const PlaySim::TackleCommit& k = s.tks[i];
        const auto key = std::make_pair(s.serial, i);
        if (!fate0.count(key)) fate0[key] = k.tkFate, clip0[key] = k.tkClip, meetings++;
        if (!k.tkDone || doneSeen[key]) continue;
        doneSeen[key] = true;
        if (k.tkFate == 0) {
          cancelled++;
          whyOff[k.tkWhy]++;
        } else if (k.tkFate != fate0[key]) {
          (k.tkWhy == "qb threw" || k.tkWhy == "qb held it" ? changedQb : changedOther)++;
        } else if (k.tkClip != clip0[key]) {
          clipChanged++;
        }
      }
    });
    std::printf("       (16 games: %d meetings; outcome changed by the quarterback's own throw %d, otherwise %d; capture re-picked %d (%.1f%%); called off %d (%.1f%%):", meetings,
                changedQb, changedOther, clipChanged, 100.0 * clipChanged / (std::max)(1, meetings), cancelled, 100.0 * cancelled / (std::max)(1, meetings));
    for (auto& kv : whyOff) std::printf(" [%s] %d", kv.first.c_str(), kv.second);
    std::printf(")\n");
    check(meetings > 1500, "too few meetings: " + std::to_string(meetings));
    check(changedOther == 0, "CPU meetings whose outcome changed after the commit: " + std::to_string(changedOther));
    check(changedQb * 100 < meetings * 3, "too many hit-as-he-throws decided after the commit: " + std::to_string(changedQb));
    check(clipChanged * 100 < meetings * 10, "captures re-picked on too many meetings: " + std::to_string(clipChanged));
    check(cancelled * 100 < meetings * 20, "too many meetings called off: " + std::to_string(cancelled));
  });

  t("tackle commit: a man who has just caught the ball is not hit before his catch is secured (Tune::catchSecure)", [&] {
    // every catch and pick of 12 CPU games: no tackle, hit, broken tackle or whiff on the catcher before his catch is
    // secured - the meetings committed on him inside that window have their contact at it or later
    std::set<std::pair<unsigned long long, size_t>> catches, early, soon;
    std::set<std::tuple<unsigned long long, size_t, int>> windowMeets;
    int badCommit = 0;
    cpuGames(12, 91, [&](const PlaySim& s, bool) {
      for (size_t i = 0; i < s.events.size(); i++) {
        const PlayEvent& e = s.events[i];
        if ((e.type != "catch" && e.type != "int") || !e.a) continue;
        catches.insert(std::make_pair(s.serial, i));
        check(std::fabs(e.a->secureT - (e.t + tune().catchSecure)) < 1e-9, "a catch without its secure time");
        for (const PlayEvent& f : s.events) {
          const bool onHim = ((f.type == "tackle" || f.type == "hitthrow") && f.b == e.a) || ((f.type == "broken" || f.type == "divemiss") && f.a == e.a);
          if (!onHim || f.t < e.t - 1e-9) continue;
          if (f.t < e.t + tune().catchSecure - 1e-9) early.insert(std::make_pair(s.serial, i));
          else if (f.t < e.t + tune().catchSecure + 0.1) soon.insert(std::make_pair(s.serial, i));
        }
        for (const PlaySim::TackleCommit& k : s.tks)
          if (k.tkCar == e.a && k.tkFate != 0 && k.tkCommitT >= e.t - 1e-9 && k.tkCommitT < e.t + tune().catchSecure - 1e-9) {
            windowMeets.insert(std::make_tuple(s.serial, i, k.tkCommits));
            if (k.tkT < e.t + tune().catchSecure - 1e-9) badCommit++;
          }
      }
    });
    std::printf("       (%zu catches and picks: %zu meetings committed on the catcher before his catch was secured, %zu hit within 0.1 s of it; hit before it %zu, committed to a contact before it %d)\n",
                catches.size(), windowMeets.size(), soon.size(), early.size(), badCommit);
    check(catches.size() > 300, "too few catches: " + std::to_string(catches.size()));
    check(windowMeets.size() > 20, "too few meetings on a man securing his catch to judge: " + std::to_string(windowMeets.size()));
    check(early.empty(), "catchers hit before their catch was secured: " + std::to_string(early.size()));
    check(badCommit == 0, "meetings on a man securing his catch committed to a contact before it: " + std::to_string(badCommit));
  });

  t("tackle commit: a human's carrier can change his meeting until the freeze, never after", [&] {
    int tried = 0, followed = 0, heldTried = 0, held = 0, freezeOk = 0;
    for (uint32_t seed = 31; seed < 260 && (tried < 8 || heldTried < 4); seed++) {
      GameOptions o;
      o.seed = seed;
      Game g(*league[(seed * 3) % 32], *league[(seed * 7 + 1) % 32], o);
      g.phase = GamePhase::Scrimmage;
      g.ballOn = 30;
      auto sim = g.makePlay(*playById("dbl_iz"), *defById("nk_c3"), Side::Off);
      PlaySim& s = *sim;
      int k = 0;
      while (s.isLive() && (!s.carrier || s.carrier == s.qb) && k++ < 300) s.step();
      if (!s.isLive() || !s.carrier) continue;
      Ent* c = s.carrier;
      s.setSlotEnt(0, c);
      k = 0;
      auto open = [&]() -> const PlaySim::TackleCommit* {
        for (const PlaySim::TackleCommit& m : s.tks)
          if (!m.tkDone && m.tkFate != 0 && m.tkCar == c) return &m;
        return nullptr;
      };
      while (s.isLive() && !open() && k++ < 600) s.step();
      const PlaySim::TackleCommit* m = open();
      if (!s.isLive() || !m || m->tkFreezeT - s.t < 2 * SIM_DT - 1e-9) continue;
      tried++;
      freezeOk += std::fabs(m->tkFreezeT - (m->tkT - tune().tkFreezeHuman)) < 1e-6 || std::fabs(m->tkFreezeT - m->tkCommitT) < SIM_DT + 1e-9;
      // before the freeze: his stick across his line commits the meeting again (or calls it off: no contact from there)
      const int n0 = m->tkCommits;
      const V2 side = len(c->vel) > 0.1 ? V2{-c->vel.y, c->vel.x} : V2{0, 1};
      s.input.move = scale(norm(side), 1.0);
      s.step();
      const PlaySim::TackleCommit* m2 = nullptr;
      for (const PlaySim::TackleCommit& q : s.tks)
        if (q.tkCar == c && (q.tkCommits > n0 || (q.tkFate == 0 && q.tkWhy.rfind("user", 0) == 0))) m2 = &q;
      followed += m2 != nullptr;
      // after the freeze his stick is cosmetic: the contact comes with him on his committed line
      s.input.move = V2{0, 0};
      k = 0;
      while (s.isLive() && open() && s.t < open()->tkFreezeT - 1e-9 && k++ < 60) s.step();
      const PlaySim::TackleCommit* mf = open();
      if (!s.isLive() || !mf) continue;
      const double tT = mf->tkT;
      const V2 atT = mf->tkCarAt;
      const int nF = mf->tkCommits;
      s.input.move = scale(norm(side), -1.0);
      while (s.isLive() && s.t < tT - 1e-9) s.step();
      for (const PlaySim::TackleCommit& q : s.tks)
        if (q.tkCar == c && std::fabs(q.tkT - tT) < 1e-9 && q.tkCommits == nF && q.tkDone && q.tkFate != 0) heldTried++, held += dist(q.tkAt, atT) < 1e-9 && q.tkResCar < 0.05;
    }
    std::printf("       (%d user carriers in a meeting: committed again as he moved before the freeze %d, on his line at the contact after it %d of %d, freeze %.2f s before the contact %d)\n",
                tried, followed, held, heldTried, tune().tkFreezeHuman, freezeOk);
    check(tried >= 4, "too few user meetings: " + std::to_string(tried));
    check(followed == tried, "the meeting did not follow a human's carrier before the freeze");
    check(heldTried >= 3 && held == heldTried, "the stick moved a carrier off his committed line after the freeze");
    check(freezeOk == tried, "the freeze not tkFreezeHuman s before the contact");
  });

  t("tackle commit: R1 is a human carrier's input - covering up before the freeze commits the meeting again with it (fewer fumbles), letting go commits it again without", [&] {
    // a human on the back of an inside zone, in a meeting with its freeze still ahead
    // (the Game outlives its play: the caller holds both)
    // (a league of its own, as created: the suite's carries the injuries and the rest of the tests before it, and the roll's
    // difference came out a quarter or a half by them, 2026-12-01)
    League own = createLeague(2027);
    auto setup = [&](uint32_t seed, std::unique_ptr<Game>& gp, std::unique_ptr<PlaySim>& sim) -> Ent* {
      GameOptions o;
      o.seed = seed;
      gp = std::make_unique<Game>(*own[(seed * 3) % 32], *own[(seed * 7 + 1) % 32], o);
      Game& g = *gp;
      g.phase = GamePhase::Scrimmage;
      g.ballOn = 30;
      sim = g.makePlay(*playById("dbl_iz"), *defById("nk_c3"), Side::Off);
      PlaySim& s = *sim;
      int k = 0;
      while (s.isLive() && (!s.carrier || s.carrier == s.qb) && k++ < 300) s.step();
      if (!s.isLive() || !s.carrier) return nullptr;
      Ent* c = s.carrier;
      s.setSlotEnt(0, c);
      return c;
    };
    auto openOf = [](const PlaySim& s, const Ent* c) -> const PlaySim::TackleCommit* {
      for (const PlaySim::TackleCommit& m : s.tks)
        if (!m.tkDone && m.tkFate != 0 && m.tkCar == c) return &m;
      return nullptr;
    };
    int tried = 0, pressOk = 0, heldOk = 0, relTried = 0, relOk = 0;
    for (uint32_t seed = 31; seed < 400 && (tried < 8 || relTried < 4); seed++) {
      std::unique_ptr<Game> gp;
      std::unique_ptr<PlaySim> sim;
      Ent* c = setup(seed, gp, sim);
      if (!c) continue;
      PlaySim& s = *sim;
      int k = 0;
      while (s.isLive() && !openOf(s, c) && k++ < 600) s.step();
      const PlaySim::TackleCommit* m = openOf(s, c);
      if (!s.isLive() || !m || m->tkFreezeT - s.t < 4 * SIM_DT - 1e-9 || c->protecting) continue;
      tried++;
      // the press: he covers up at once, and the meeting is committed again with it (or called off: no contact from there)
      const int n0 = m->tkCommits;
      s.input.protectBall = true;
      s.step();
      const PlaySim::TackleCommit* m2 = openOf(s, c);
      bool again = false;
      for (const PlaySim::TackleCommit& q : s.tks)
        if (q.tkCar == c && (q.tkCommits > n0 || (q.tkFate == 0 && q.tkWhy.rfind("user", 0) == 0))) again = true;
      pressOk += c->protecting && again && (!m2 || m2->tkProtect);
      // held: still his own - covered up every step to the freeze
      bool kept = true;
      while (s.isLive() && (m2 = openOf(s, c)) && s.t < m2->tkFreezeT - 2 * SIM_DT - 1e-9) {
        s.step();
        kept = kept && c->protecting;
      }
      heldOk += kept;
      // let go before the freeze: off again, and committed again without it
      m2 = openOf(s, c);
      if (!s.isLive() || !m2 || s.t >= m2->tkFreezeT - SIM_DT - 1e-9) continue;
      relTried++;
      const int n1 = m2->tkCommits;
      s.input.protectBall = false;
      s.step();
      const PlaySim::TackleCommit* m3 = openOf(s, c);
      bool again2 = false;
      for (const PlaySim::TackleCommit& q : s.tks)
        if (q.tkCar == c && (q.tkCommits > n1 || (q.tkFate == 0 && q.tkWhy.rfind("user", 0) == 0))) again2 = true;
      relOk += !c->protecting && again2 && (!m3 || !m3->tkProtect);
    }
    // the roll: fumbles made common (x20), the same carriers in their meetings with R1 pressed as each opens, and without
    // (x8, over 300 plays a side: at x20 a poor carrier's odds pass 1 - the backups the suite's league hands the test - and
    // the uncovered roll is a certain fumble while the covered one is not, which flattens the difference measured)
    const double keepF = tune().fumbleK;
    setTune("fumbleK", 8);
    // (the roll is the meeting's as committed: with R1 pressed as it opens, the ones committed covered up - a meeting
    // committed on the contact's own step, an arm or a man in reach, has no window to press it in and rolls as played)
    int fum[2] = {0, 0}, met[2] = {0, 0}, down[2] = {0, 0}, downC = 0, fumC = 0;
    for (int r1 = 0; r1 < 2; r1++)
      for (uint32_t seed = 500; seed < 800; seed++) {
        std::unique_ptr<Game> gp;
        std::unique_ptr<PlaySim> sim;
        Ent* c = setup(seed, gp, sim);
        if (!c) continue;
        PlaySim& s = *sim;
        int k = 0;
        while (s.isLive() && k++ < 900) {
          if (r1 && openOf(s, c)) s.input.protectBall = true;
          s.step();
        }
        for (const PlaySim::TackleCommit& q : s.tks)
          if (q.tkCar == c && q.tkDone && q.tkFate != 0) {
            met[r1]++;
            down[r1] += q.tkFate == 1;
            fum[r1] += q.tkFate == 1 && q.tkFumble;
            if (r1 && q.tkProtect) downC += q.tkFate == 1, fumC += q.tkFate == 1 && q.tkFumble;
          }
      }
    setTune("fumbleK", keepF);
    std::printf("       (%d user carriers: R1 before the freeze committed again with it %d, kept covered up to the freeze %d; let go %d of %d; fumbles x8 %d of %d down (%d meetings) as played, %d of %d (%d) with R1 - %d of %d committed covered up)\n",
                tried, pressOk, heldOk, relOk, relTried, fum[0], down[0], met[0], fum[1], down[1], met[1], fumC, downC);
    check(tried >= 6, "too few user meetings: " + std::to_string(tried));
    check(pressOk == tried, "R1 before the freeze did not cover him up and commit the meeting again: " + std::to_string(pressOk) + " of " + std::to_string(tried));
    check(heldOk == tried, "R1 held did not keep him covered up to the freeze: " + std::to_string(heldOk) + " of " + std::to_string(tried));
    check(relTried >= 3 && relOk == relTried, "letting go of R1 did not commit the meeting again without it: " + std::to_string(relOk) + " of " + std::to_string(relTried));
    check(met[0] > 150 && met[1] > 150, "too few meetings to judge the roll");
    // (covered up the fumble's odds are a quarter: half the rate as played at most)
    check(fum[0] >= 10 && downC >= 40 && fumC * 2 * down[0] < fum[0] * downC,
          "covered up: " + std::to_string(fumC) + " fumbles of " + std::to_string(downC) + " down, against " + std::to_string(fum[0]) + " of " + std::to_string(down[0]) + " as played");
  });

  t("tackle commit: a human in the meeting has his window - committed early, frozen late, a press inside it commits it again", [&] {
    // a human on the carrier (every other play) or on the middle linebacker: each meeting he is in, its window (commit to
    // freeze), one press about 0.45 s before the contact (the move the stick would pick with the ball, the hit stick
    // without), what it changed, and the tackler's gap to the capture's place at the contact against the CPU's meetings
    struct Acc {
      std::vector<double> win, gap;
      int meetings = 0, none = 0, pressed = 0, started = 0, recommitted = 0, repicked = 0, refated = 0;
    } acc[2];
    std::vector<double> cpuGap;
    auto q = [](std::vector<double> v, double f) {
      if (v.empty()) return 0.0;
      std::sort(v.begin(), v.end());
      return v[(std::min)(v.size() - 1, static_cast<size_t>(f * (v.size() - 1) + 0.5))];
    };
    for (int i = 0; i < 320; i++) {
      const int who = i % 2;
      auto g2 = scrimmage(7300 + i, i % 32, (i + 7) % 32);
      auto s2 = g2->makePlay(*playById(i % 4 < 2 ? "i_power" : "dbl_iz"), *defById("base_c3"), who == 0 ? Side::Off : Side::Def);
      PlaySim& s = *s2;
      Ent* human = nullptr;
      if (who == 1 && (human = s.defRole("MLB")) != nullptr) s.setSlotEnt(0, human);
      std::map<size_t, int> clipAt, fateAt, commitsAt;
      std::set<size_t> seen, pressedK, doneK, startedK;
      long pressNow = -1;
      while (s.isLive() && s.t < 12) {
        if (who == 0)
          if (Ent* h = s.ball.holder; h && h != s.qb && h->side == Side::Off && h != human) human = h, s.setSlotEnt(0, h);
        for (size_t j = 0; j < s.tks.size(); j++) {
          const PlaySim::TackleCommit& k = s.tks[j];
          const bool hum = human && (k.tkCar == human || k.tkBy == human);
          if (!seen.count(j)) {
            seen.insert(j);
            if (hum) {
              const double w = (std::max)(0.0, k.tkFreezeT - k.tkCommitT);
              acc[who].win.push_back(w), acc[who].meetings++, acc[who].none += w < SIM_DT / 2;
            }
          }
          if (hum && !k.tkDone && k.tkFate != 0 && !pressedK.count(j) && s.t >= k.tkT - 0.45 - 1e-9 && s.t < k.tkFreezeT - SIM_DT - 1e-9) {
            pressedK.insert(j);
            pressNow = static_cast<long>(j);
            clipAt[j] = k.tkClip, fateAt[j] = k.tkFate, commitsAt[j] = k.tkCommits;
            if (who == 0) {
              const Move m = s.suggestMove(human);
              s.input.stickMove = m == Move::None ? Move::Juke : m;
            } else {
              s.input.stickMove = Move::Hit;
            }
          }
          if (k.tkDone && !doneK.count(j)) {
            doneK.insert(j);
            if (k.tkFate != 0 && std::fabs(k.tkT - s.t) < 1e-9) (hum ? acc[who].gap : cpuGap).push_back(k.tkResBy);
            if (pressedK.count(j)) {
              acc[who].pressed++;
              if (!startedK.count(j)) continue;  // (a press the stick could not start: a blocked man, his last move still on)
              acc[who].started++;
              acc[who].recommitted += k.tkCommits > commitsAt[j] || k.tkFate == 0;
              acc[who].repicked += k.tkClip != clipAt[j] || k.tkFate != fateAt[j];
              acc[who].refated += k.tkFate != fateAt[j];
            }
          }
        }
        s.step();
        s.input.stickMove = Move::None;
        // (did the press start his move: the hit stick, or the move with the ball)
        if (pressNow >= 0 && human && human->moveT < SIM_DT * 1.5) startedK.insert(static_cast<size_t>(pressNow));
        pressNow = -1;
      }
    }
    for (int w = 0; w < 2; w++) {
      const Acc& a = acc[w];
      std::printf("       (a human %s: %d meetings, window p10 %.2f / p50 %.2f / p90 %.2f s, none on %.1f%%; %d pressed in it, %d started a move - committed again %d, capture or outcome re-picked %d (%.0f%%), outcome changed %d; tackler's gap to the capture's place p50 %.3f / p90 %.3f yd)\n",
                  w == 0 ? "carrier" : "tackler", a.meetings, q(a.win, 0.1), q(a.win, 0.5), q(a.win, 0.9), 100.0 * a.none / (std::max)(1, a.meetings), a.pressed, a.started, a.recommitted, a.repicked,
                  100.0 * a.repicked / (std::max)(1, a.started), a.refated, q(a.gap, 0.5), q(a.gap, 0.9));
    }
    std::printf("       (the CPU's meetings in the same plays: the tackler's gap p50 %.3f / p90 %.3f yd, %zu contacts)\n", q(cpuGap, 0.5), q(cpuGap, 0.9), cpuGap.size());
    for (int w = 0; w < 2; w++) {
      check(acc[w].meetings >= 30, std::string("too few meetings with a human ") + (w ? "tackler" : "carrier") + ": " + std::to_string(acc[w].meetings));
      check(q(acc[w].win, 0.5) >= 0.3, std::string("a human ") + (w ? "tackler" : "carrier") + "'s window is short: p50 " + fx(q(acc[w].win, 0.5), 2) + " s");
      check(acc[w].started >= 15 && acc[w].recommitted == acc[w].started, std::string("moves started in the window that did not commit it again: ") + std::to_string(acc[w].started - acc[w].recommitted));
    }
  });

  t("contact grade: every band from the press's lead and angle, ordered, the ratings widening the window, the effects bounded", [&] {
    using namespace grade;
    const Press perfect = grade::grade(Move::Hit, 0.30, 1.0, 70), good = grade::grade(Move::Hit, 0.40, 1.0, 70), goodLate = grade::grade(Move::Hit, 0.21, 1.0, 70);
    const Press early = grade::grade(Move::Hit, 0.70, 1.0, 70), late = grade::grade(Move::Hit, 0.05, 1.0, 70), glancing = grade::grade(Move::Hit, 0.30, 0.4, 70);
    std::printf("       (hit stick, rating 70: lead 0.30 %s q %.2f, 0.40 %s %.2f, 0.21 %s %.2f, 0.70 %s %.2f, 0.05 %s %.2f; square 0.4 at 0.30 %s %.2f)\n", bandName(perfect.band), perfect.q,
                bandName(good.band), good.q, bandName(goodLate.band), goodLate.q, bandName(early.band), early.q, bandName(late.band), late.q, bandName(glancing.band), glancing.q);
    check(perfect.band == Perfect && perfect.q == 1.0, "a square press at the ideal lead is not PERFECT");
    check(good.band == Good && goodLate.band == Good, "a press 0.1 s off the ideal is not GOOD");
    check(early.band == Early && late.band == Late, "a press far off the ideal is not EARLY / LATE by its side");
    check(glancing.band == Good && glancing.q < kBigQ + 0.2 && glancing.q < good.q, "a glancing press at the ideal lead is not GOOD, or not worth less");
    check(perfect.q > good.q && good.q > late.q && late.q > early.q && early.q < 0.15, "the quality is not ordered by the timing");
    // (a big hitter's window is wider: 0.07 s off is perfect for him, good for a poor one)
    check(grade::grade(Move::Hit, 0.37, 1.0, 95).band == Perfect && grade::grade(Move::Hit, 0.37, 1.0, 55).band == Good, "the ratings do not widen the perfect window");
    // the effects stay inside their bounds, and a better press is worth more
    check(hitK(0) == -0.3 && std::fabs(hitK(1) - 1.2) < 1e-12 && carrierK(0) == 0.25 && std::fabs(carrierK(1) - 1.2) < 1e-12, "the grade's effects are not bounded as designed");
    check(fumbleK(perfect) > 2.4 && fumbleK(perfect) <= 3.0 + 1e-12 && fumbleK(early) < 1.2, "the hit stick's fumble share is not graded");
    check(whiffShare(early) > whiffShare(perfect) && whiffShare(Press{}) == 0.4, "a poor hit stick does not whiff more (or a man with no press changed)");
    // the carrier's: the truck and the stiff arm by the same rule
    check(grade::grade(Move::Truck, 0.25, 1.0, 70).band == Perfect && grade::grade(Move::Truck, 0.6, 1.0, 70).band == Early && grade::grade(Move::StiffArm, 0.02, 1.0, 70).band == Late,
          "the truck / stiff arm are not graded by their lead");
  });

  t("contact grade: a player's hit stick in a live meeting - graded by its lead on the contact; a perfect one rolls the tackle at better odds than an early one, and only a good one is a big hit", [&] {
    // the human's middle or weak-side linebacker; the hit stick pressed when his committed contact is 0.30 s away (the
    // ideal) or 0.65 s (early); graded at the first contact he makes after it (an early press's lunge can call the meeting
    // off and meet him again sooner: graded then by the press to that contact)
    struct Acc {
      int n = 0, big = 0, made = 0;
      double p = 0, shift = 0;
    } band[5];
    int tried[2] = {0, 0}, graded[2] = {0, 0}, bandOk0 = 0, leadOk0 = 0;
    const double L[2] = {0.30, 0.65};
    for (int cnd = 0; cnd < 2; cnd++)
      for (int i = 0; i < 240; i++) {
        auto g2 = scrimmage(7700 + i, i % 32, (i + 7) % 32);
        auto s2 = g2->makePlay(*playById(i % 2 ? "i_power" : "dbl_iz"), *defById("base_c3"), Side::Def);
        PlaySim& s = *s2;
        Ent* human = s.defRole(i % 4 < 2 ? "MLB" : "WLB");
        if (!human) continue;
        s.setSlotEnt(0, human);
        long pj = -1;
        while (s.isLive() && s.t < 12) {
          if (pj < 0)
            for (size_t j = 0; j < s.tks.size(); j++) {
              const PlaySim::TackleCommit& k = s.tks[j];
              if (k.tkBy == human && !k.tkDone && k.tkFate != 0 && k.tkT - s.t <= L[cnd] + 1e-9 && k.tkT - s.t > L[cnd] - 0.05 && s.t < k.tkFreezeT - SIM_DT - 1e-9) {
                pj = static_cast<long>(j);
                s.input.stickMove = Move::Hit;
                tried[cnd]++;
                break;
              }
            }
          s.step();
          s.input.stickMove = Move::None;
        }
        if (pj < 0) continue;
        const PlaySim::TackleCommit* kp = nullptr;
        for (size_t j = static_cast<size_t>(pj); j < s.tks.size() && !kp; j++)
          if (s.tks[j].tkBy == human && s.tks[j].tkDone && s.tks[j].tkFate != 0) kp = &s.tks[j];
        if (!kp || kp->grBy.move != static_cast<int>(Move::Hit)) continue;
        const PlaySim::TackleCommit& k = *kp;
        graded[cnd]++;
        if (cnd == 0) bandOk0 += k.grBy.band == grade::Perfect || k.grBy.band == grade::Good, leadOk0 += std::fabs(k.grBy.lead - L[0]) < 0.04;
        Acc& a = band[k.grBy.band];
        a.n++, a.big += k.tkBig, a.made += k.tkFate == 1, a.p += k.tkP, a.shift += k.grBy.shift;
      }
    std::printf("       (pressed 0.30 s out: %d, graded %d - perfect or good %d, lead within 0.04 s %d; pressed 0.65 s out: %d, graded %d)\n", tried[0], graded[0], bandOk0, leadOk0, tried[1], graded[1]);
    for (int b2 = 1; b2 <= 4; b2++)
      if (band[b2].n)
        std::printf("       (%s: %d - the tackle's odds as rolled %.2f, logit shift %.2f, made %d, big hits %d)\n", grade::bandName(b2), band[b2].n, band[b2].p / band[b2].n, band[b2].shift / band[b2].n,
                    band[b2].made, band[b2].big);
    check(graded[0] >= 30 && graded[1] >= 30, "too few graded hit sticks: " + std::to_string(graded[0]) + " / " + std::to_string(graded[1]));
    check(bandOk0 == graded[0] && leadOk0 * 10 >= graded[0] * 9, "a hit stick pressed at the ideal lead graded off it");
    const Acc &pf = band[grade::Perfect], &gd = band[grade::Good], &ea = band[grade::Early];
    check(pf.n >= 10 && ea.n >= 10, "too few perfect / early hit sticks to compare");
    // most of these meetings are long odds made already (0.98 as rolled), so the press shows in the logit shift
    check(pf.shift / (std::max)(1, pf.n) > ea.shift / (std::max)(1, ea.n) + 1.0, "a perfect hit stick does not roll the tackle at well better odds than an early one");
    check(pf.shift / (std::max)(1, pf.n) > gd.shift / (std::max)(1, gd.n) && gd.shift / (std::max)(1, gd.n) > ea.shift / (std::max)(1, ea.n), "the logit shift is not ordered by the band");
    check(ea.big == 0 && pf.big * 2 > pf.n, "big hits: " + std::to_string(pf.big) + " of " + std::to_string(pf.n) + " perfect, " + std::to_string(ea.big) + " early (want most, none)");
  });

  t("contact grade: a press inside the freeze is never swallowed - a carrier's move is refused with one event, a hit stick on a made tackle shifts only what the capture does not show", [&] {
    // each play twice, the same seed: without the press and with it (three steps running, as the move buffer offers it) -
    // the meeting's capture and fate must come out the same, the press answered (refused, or graded late)
    struct Out {
      long pj = -1;
      int clip = -1, fate = -1, refused = 0;
      double t0 = -1;
      PlaySim::TackleCommit::PressGrade gr;
    };
    auto play = [&](int i, bool press) {
      Out o;
      const bool def = i % 2 == 1;
      auto g2 = scrimmage(8100 + i, i % 32, (i + 3) % 32);
      auto s2 = g2->makePlay(*playById(i % 4 < 2 ? "i_power" : "dbl_iz"), *defById("base_c3"), def ? Side::Def : Side::Off);
      PlaySim& s = *s2;
      Ent* human = def ? s.defRole("MLB") : nullptr;
      if (def && human) s.setSlotEnt(0, human);
      int presses = 0;
      size_t ev0 = 0;
      while (s.isLive() && s.t < 12) {
        if (!def)
          if (Ent* h = s.ball.holder; h && h != s.qb && h->side == Side::Off && h != human) human = h, s.setSlotEnt(0, h);
        if (human && o.pj < 0)
          for (size_t j = 0; j < s.tks.size(); j++) {
            const PlaySim::TackleCommit& k = s.tks[j];
            if ((def ? k.tkBy == human : k.tkCar == human) && !k.tkDone && k.tkFate != 0 && s.t >= k.tkFreezeT + 1e-9 && k.tkT - s.t > 4 * SIM_DT &&
                (!def || (k.tkFate == 1 && !k.tkSack && k.grBy.move == 0))) {
              o.pj = static_cast<long>(j), o.t0 = s.t, ev0 = s.events.size();
              break;
            }
          }
        if (press && o.pj >= 0 && presses < 3) s.input.stickMove = def ? Move::Hit : Move::Truck, presses++;
        s.step();
        s.input.stickMove = Move::None;
      }
      if (o.pj >= 0) {
        const PlaySim::TackleCommit& k = s.tks[static_cast<size_t>(o.pj)];
        o.clip = k.tkClip, o.fate = k.tkFate, o.gr = k.grBy;
        for (size_t e = ev0; e < s.events.size(); e++) o.refused += s.events[e].type == "tkrefused" && s.events[e].a == human;
      }
      return o;
    };
    int carTried = 0, carRefused = 0, carSame = 0;
    int hitTried = 0, hitLate = 0, hitSame = 0, hitNoRefuse = 0;
    for (int i = 0; i < 600 && (carTried < 12 || hitTried < 12); i++) {
      const Out a = play(i, false);
      if (a.pj < 0) continue;
      const Out b = play(i, true);
      if (b.pj != a.pj || std::fabs(b.t0 - a.t0) > 1e-9) continue;  // (not the same meeting: cannot happen before the press)
      if (i % 2 == 0) {
        carTried++;
        carRefused += b.refused == 1;
        carSame += b.clip == a.clip && b.fate == a.fate;
      } else {
        hitTried++;
        hitLate += b.gr.late && b.gr.move == static_cast<int>(Move::Hit) && (b.gr.band == grade::Late || b.gr.band == grade::Good);
        hitNoRefuse += b.refused == 0;
        hitSame += b.clip == a.clip && b.fate == a.fate;
      }
    }
    std::printf("       (a carrier's truck inside the freeze: %d tried, refused once %d, the meeting as without it %d; a tackler's hit stick on a made tackle inside it: %d tried, graded late %d, not refused %d, the meeting as without it %d)\n",
                carTried, carRefused, carSame, hitTried, hitLate, hitNoRefuse, hitSame);
    check(carTried >= 8 && hitTried >= 8, "too few presses inside the freeze: " + std::to_string(carTried) + " / " + std::to_string(hitTried));
    check(carRefused == carTried, "a carrier's press inside the freeze was swallowed (or refused more than once)");
    check(carSame == carTried && hitSame == hitTried, "a press inside the freeze changed the committed capture or fate");
    check(hitLate == hitTried && hitNoRefuse == hitTried, "a hit stick inside the freeze on a made tackle was not graded late");
  });

  t("tackle captures: only the loaded ones are picked - a sparse mask (every 4th capture and every whiff)", [&] {
    // (the whiffs the table holds: 2 named ones, and since catalog batch 2 the defenders the review saw miss)
    const int nWhiff = static_cast<int>(std::count_if(tkcap::kCaps, tkcap::kCaps + tkcap::kNumCaps, [](const tkcap::Cap& c) { return c.kind == tkcap::Whiff && tkcap::capCommittable(c); }));
    // the same games with the whole table, then with the mask the director would set: every commit's capture (and every
    // re-pick, read each step) inside it, and what the thinner choice costs - the spot against the momentum's, the
    // tackler's gap to the capture's place at the contact
    auto q = [](std::vector<double> v, double f) {
      if (v.empty()) return 0.0;
      std::sort(v.begin(), v.end());
      return v[(std::min)(v.size() - 1, static_cast<size_t>(f * (v.size() - 1) + 0.5))];
    };
    struct R {
      std::vector<double> fit, gapRun, gapNow;
      int contacts = 0, picks = 0, outside = 0;
    } r[7];
    // (and the presentation's load order cut short - Sim/TackleSet.h, what a draw holds when memory stops it: its floor,
    // a third, half, three quarters)
    const std::vector<int> order = tkcap::loadOrder(7);
    const int cut[7] = {0, 0, tkcap::floorCount(order), static_cast<int>(order.size() / 4), static_cast<int>(order.size() / 3), static_cast<int>(order.size() / 2), static_cast<int>(order.size() * 3 / 4)};
    for (int masked = 0; masked < 7; masked++) {
      PlaySim::captureMask.clear();
      if (masked == 1) {
        PlaySim::captureMask.assign(static_cast<size_t>(tkcap::kNumCaps), 0);
        for (int i = 0; i < tkcap::kNumCaps; i++) PlaySim::captureMask[static_cast<size_t>(i)] = i % 4 == 0 || tkcap::kCaps[i].kind == tkcap::Whiff;
        check(nWhiff >= 2 && PlaySim::capturesLoaded(tkcap::Whiff) == nWhiff && PlaySim::capturesLoaded(tkcap::Tackle) > 50 && PlaySim::capturesLoaded(tkcap::Tackle) < 90,
              "capturesLoaded: whiffs " + std::to_string(PlaySim::capturesLoaded(tkcap::Whiff)) + ", tackles " + std::to_string(PlaySim::capturesLoaded(tkcap::Tackle)));
      } else if (masked >= 2) {
        PlaySim::captureMask.assign(static_cast<size_t>(tkcap::kNumCaps), 0);
        for (int n = 0; n < cut[masked]; n++) PlaySim::captureMask[static_cast<size_t>(order[static_cast<size_t>(n)])] = 1;
        // (the order's floor holds every sack and whiff and some of every tackle and broken-tackle sub)
        check(PlaySim::capturesLoaded(tkcap::Whiff) == nWhiff && PlaySim::capturesLoaded(tkcap::Sack) == static_cast<int>(std::count_if(tkcap::kCaps, tkcap::kCaps + tkcap::kNumCaps, [](const tkcap::Cap& c) { return c.kind == tkcap::Sack && tkcap::capCommittable(c); })) && PlaySim::capturesLoaded(tkcap::Tackle, 5) > 0 &&
                  PlaySim::capturesLoaded(tkcap::Broken, 1) > 0 && PlaySim::capturesLoaded(tkcap::Broken, 5) > 0,
              "load order cut at " + std::to_string(cut[masked]) + ": whiffs " + std::to_string(PlaySim::capturesLoaded(tkcap::Whiff)) + ", sacks " +
                  std::to_string(PlaySim::capturesLoaded(tkcap::Sack)) + ", dives " + std::to_string(PlaySim::capturesLoaded(tkcap::Tackle, 5)));
      }
      R& a = r[masked];
      cpuGames(12, 79, [&](const PlaySim& s, bool) {
        for (const PlaySim::TackleCommit& k : s.tks) {
          if (k.tkClip < 0 || k.tkFate == 0) continue;
          a.picks++;
          if (masked && !PlaySim::captureMask[static_cast<size_t>(k.tkClip)]) a.outside++;
          if (!k.tkDone || std::fabs(s.t - k.tkT) > 1e-9) continue;
          a.contacts++;
          if (k.tkFate == 1 && !k.tkFumble) a.fit.push_back(k.tkFitErr);
          (k.byP.size() > 1 ? a.gapRun : a.gapNow).push_back(k.tkResBy);
        }
      });
    }
    PlaySim::captureMask.clear();
    for (int m = 0; m < 7; m++)
      std::printf("       (%s: %d contacts; the spot against the momentum's p50 %.2f / p90 %.2f yd, outside 0.5 yd %.1f%%; tackler's gap run to it p50 %.3f / p90 %.3f yd (%zu), where he was p50 %.2f / p90 %.2f yd (%zu))\n",
                  m == 0 ? "all loaded" : m == 1 ? "every 4th capture loaded" : ("the load order's first " + std::to_string(cut[m]) + " of " + std::to_string(order.size())).c_str(),
                  r[m].contacts, q(r[m].fit, 0.5), q(r[m].fit, 0.9),
                  100.0 * std::count_if(r[m].fit.begin(), r[m].fit.end(), [](double e) { return e > 0.5 + 1e-9; }) / (std::max)(static_cast<size_t>(1), r[m].fit.size()),
                  q(r[m].gapRun, 0.5), q(r[m].gapRun, 0.9), r[m].gapRun.size(), q(r[m].gapNow, 0.5), q(r[m].gapNow, 0.9), r[m].gapNow.size());
    check(r[1].contacts > 1000, "too few contacts under the mask: " + std::to_string(r[1].contacts));
    for (int m = 1; m < 7; m++)
      check(r[m].outside == 0, "captures picked that are not loaded (mask " + std::to_string(m) + "): " + std::to_string(r[m].outside) + " of " + std::to_string(r[m].picks) + " commit-steps");
  });

  t("block scenes: every scene happens as committed - its moment on its step, the pair on the capture's paths (a driven one's), the outcome's event at the moment", [&] {
    // CPU games: each scene's lead (its capture's contact-to-moment time, 0.25-0.4 s), the defender on his path at every
    // step (the blocker too once his start is taken out), the moment's event ("shed" with the named move, "rushfail",
    // "pancake") on the scene's step, and how many were called off
    auto q = [](std::vector<double> v, double f) {
      if (v.empty()) return 0.0;
      std::sort(v.begin(), v.end());
      return v[(std::min)(v.size() - 1, static_cast<size_t>(f * (v.size() - 1) + 0.5))];
    };
    int n[7] = {0, 0, 0, 0, 0, 0, 0}, atMoment = 0, eventOk = 0, cancelled = 0, badLead = 0, offPath = 0, pathSteps = 0, wantR = 0, sideOk = 0, stonedEarly = 0;
    std::vector<double> offD, offB;
    std::set<std::pair<unsigned long long, size_t>> seen, done;
    cpuGames(16, 211, [&](const PlaySim& s, bool) {
      for (size_t i = 0; i < s.bks.size(); i++) {
        const PlaySim::BlockScene& b = s.bks[i];
        const auto key = std::make_pair(s.serial, i);
        if (!seen.count(key)) {
          seen.insert(key);
          n[b.bkScene]++;
          if (b.bkScene == 1) wantR += b.bkSideWant < 0, sideOk += b.bkSide == b.bkSideWant;
          if (b.bkScene == 2 && !b.bkUser) stonedEarly += b.bkT0 < 0.3 - 1e-9;
          // (a stoned move cut short by the rep's outcome has its moment then: its lead is not its capture's)
          // (a run block held, Tune::runDrive: its lead is its window, the rep goes on at its end)
          if (b.bkScene != 5 && b.bkScene != 6 && !(b.bkReleased && b.bkScene == 2 && b.bkTRel < b.bkT0 + 0.25 - 1e-9)) {
            const double lead = b.bkTRel - b.bkT0;
            const double want = (std::min)(0.4, (std::max)(0.25, static_cast<double>(bkcap::kCaps[b.bkClip].evT)));
            badLead += std::fabs(lead - want) > SIM_DT / 2 + 1e-9;
          }
        }
        if (b.bkScene == 5 || done.count(key)) continue;
        if (b.bkCancelled) {
          done.insert(key), cancelled++;
          continue;
        }
        const bkcap::Cap& c = bkcap::kCaps[b.bkClip];
        auto at = [&](const bkcap::Man& m, double cs) {
          // (the capture's root at cs, laid in the scene's frame - the test's own reading of the table)
          const bkcap::PathPt* P = bkcap::kPath + m.path0;
          double x = P[0].x, y = P[0].y;
          for (int j = 1; j < m.pathN; j++)
            if (cs <= P[j].t) {
              const double a = (cs - P[j - 1].t) / (P[j].t - P[j - 1].t);
              x = P[j - 1].x + (P[j].x - P[j - 1].x) * a, y = P[j - 1].y + (P[j].y - P[j - 1].y) * a;
              break;
            } else if (j == m.pathN - 1)
              x = P[j].x, y = P[j].y;
          const V2 v{x / 0.9144, y / 0.9144};
          return V2{b.bkO.x + v.x * std::cos(b.bkH) - v.y * std::sin(b.bkH), b.bkO.y + v.x * std::sin(b.bkH) + v.y * std::cos(b.bkH)};
        };
        const double cs = b.bkCs0 + (s.t - b.bkT0);
        if (b.bkDrive && s.t > b.bkT0 + 1e-9 && s.t <= b.bkTRel + 1e-9) {
          pathSteps++;
          const double dd = dist(b.bkD->pos, at(c.d, cs));
          offD.push_back(dd);
          // (the blocker once his start is taken out: over 0.25 s, longer at 1.5 m/s at most)
          if (b.bkB->bkIdx == static_cast<int>(i) && s.t >= b.bkT0 + b.bkB->bkFixDur + 1e-9) offB.push_back(dist(b.bkB->pos, at(c.b, cs)));
          offPath += dd > 1e-6;
        }
        if (b.bkReleased && std::fabs(s.t - b.bkTRel) < 1e-9 && b.bkScene == 6) done.insert(key);
        else if (b.bkReleased && std::fabs(s.t - b.bkTRel) < 1e-9) {
          done.insert(key);
          atMoment++;
          const char* want = b.bkScene == 1 || b.bkScene == 4 ? "shed" : b.bkScene == 2 ? "rushfail" : "pancake";
          bool hit = false;
          for (const PlayEvent& e : s.events)
            hit = hit || (e.type == want && std::fabs(e.t - s.t) < 1e-9 && e.a == b.bkD && (b.bkScene == 3 || e.note == b.bkMove));
          eventOk += hit || s.ball.mode == BallMode::Snap;
        }
      }
    });
    std::printf("       (16 games: scenes win %d, stoned %d, pancake %d, run shed %d, opening %d, run block held %d; at their moment %d, the event there %d, called off %d, lead off its capture's %d; the defender off his path p50 %.4f max %.4f yd over %d steps, the blocker after 0.25 s p50 %.3f p90 %.3f yd)\n",
                n[1], n[2], n[3], n[4], n[5], n[6], atMoment, eventOk, cancelled, badLead, q(offD, 0.5), q(offD, 1), pathSteps, q(offB, 0.5), q(offB, 0.9));
    check(n[1] > 300 && n[2] > 300 && n[4] > 100 && n[5] > 3000 && (tune().runDrive <= 0 || n[6] > 300), "too few scenes to judge");
    std::printf("       (wins on the side the sim wanted: %d of %d, %d of them to his right)\n", sideOk, n[1], wantR);
    // (the table has every win mirrored: Tools/Anim/block_mirror.txt)
    check(sideOk == n[1] && wantR > n[1] / 5, "wins not on the side wanted: " + std::to_string(n[1] - sideOk) + " of " + std::to_string(n[1]));
    check(badLead == 0, "scenes whose lead is not their capture's: " + std::to_string(badLead));
    check(stonedEarly == 0, "a CPU stoned move's scene in the snap's first 0.3 s: " + std::to_string(stonedEarly));
    check(offPath == 0, "a defender off his scene's path: " + std::to_string(offPath) + " steps");
    check(q(offB, 0.9) < 1e-6, "a blocker off his scene's path after his start was taken out: p90 " + fx(q(offB, 0.9), 4));
    check(eventOk == atMoment, "scenes with no outcome event at their moment: " + std::to_string(atMoment - eventOk));
    // (called off: a tackle's capture took one of the pair, or his blocker left him with nobody else on him - a climb, a
    // pass-off: the outcome moot, he is free)
    check(cancelled * 16 < atMoment, "too many scenes called off: " + std::to_string(cancelled) + " of " + std::to_string(atMoment + cancelled));
  });

  t("block scenes: a pancaked man rides his capture's path to its end, then lies where it left him, moved by nobody, until his stun is out", [&] {
    std::map<const Ent*, V2> last;
    int pancakes = 0, lying = 0, moved = 0, pathed = 0;
    std::set<std::pair<unsigned long long, size_t>> seen;
    cpuGames(40, 223, [&](const PlaySim& s, bool fresh) {
      if (fresh) last.clear();
      for (size_t i = 0; i < s.bks.size(); i++)
        if (s.bks[i].bkScene == 3 && s.bks[i].bkReleased && !s.bks[i].bkCancelled && seen.insert(std::make_pair(s.serial, i)).second) pancakes++;
      for (const Ent* e : s.ents) {
        // (a man a tackle's capture has taken - a meeting committed before he went down - is on that capture's path: the
        // tackle tests' own)
        if (!e->pancaked || e->stun <= SIM_DT || e->capIdx >= 0) {
          last.erase(e);
          continue;
        }
        if (e->bkIdx >= 0) {
          pathed++;
          last.erase(e);
          continue;
        }
        auto it = last.find(e);
        if (it != last.end()) {
          lying++;
          moved += dist(it->second, e->pos) > 1e-9;
        }
        last[e] = e->pos;
      }
    });
    std::printf("       (40 games: %d pancakes from scenes; %d steps on the capture's path, %d lying steps, moved on %d)\n", pancakes, pathed, lying, moved);
    check(pancakes >= 3, "too few pancakes to judge: " + std::to_string(pancakes));
    check(moved == 0, "a pancaked man moved while he lay there: " + std::to_string(moved));
  });

  t("block scenes: the win's side from the table's entries (the other side only with none), mirrored entries their sources' exact reflections, the named move's own capture", [&] {
    // the fixture (Tools/BlockMirrorFixture.h, block_table.py --fixture): the pass captures and each pass win mirrored as
    // Tools/Anim/block_mirror.txt would add it
    // (and the sim's own table: the entries block_mirror.txt adds)
    int nMainT = 0;
    const bkcap::Cap* mainCaps = PlaySim::bkTable(nMainT);
    for (int tb = 0; tb < 2; tb++) {
    const bkcap::Cap* T = tb ? mainCaps : bkfix::kCaps;
    const bkcap::PathPt* TP = tb ? bkcap::kPath : bkfix::kPath;
    const int TN = tb ? nMainT : bkfix::kNumCaps;
    int mir = 0, pts = 0, bad = 0;
    for (int i = 0; i < TN; i++) {
      const bkcap::Cap& m = T[i];
      if (!m.mirrored) continue;
      mir++;
      check(m.src >= 0 && m.src < TN && !T[m.src].mirrored, std::string("a mirrored entry with no source: ") + m.key);
      const bkcap::Cap& o = T[m.src];
      bad += m.side != -o.side || m.offX != o.offX || m.offY != -o.offY || m.kind != o.kind || m.move != o.move || m.evT != o.evT;
      for (int r = 0; r < 2; r++) {
        const bkcap::Man& a = r ? m.d : m.b;
        const bkcap::Man& b = r ? o.d : o.b;
        bad += a.pathN != b.pathN || std::string(a.asset) != std::string(b.asset) + "_MIR" || a.start != b.start || a.downT != b.downT;
        for (int j = 0; j < (std::min)(a.pathN, b.pathN); j++, pts++) {
          const bkcap::PathPt& p = TP[a.path0 + j];
          const bkcap::PathPt& q2 = TP[b.path0 + j];
          bad += p.t != q2.t || p.x != q2.x || p.y != -q2.y || p.face != -q2.face;
        }
      }
    }
    std::printf("       (%s: %d mirrored entries, %d path points checked, %d off their reflection)\n", tb ? "the table" : "the fixture", mir, pts, bad);
    check(mir >= (tb ? 77 : 5) && bad == 0, "mirrored entries not their sources' exact reflections: " + std::to_string(bad));
    }
    // the side: from the entries for the side wanted, the other side only when it has none
    int nMain = 0;
    const bkcap::Cap* mainT = PlaySim::bkTable(nMain);
    for (int side : {1, -1})
      for (uint64_t key = 1; key < 40; key++) {
        const PlaySim::BkPick a = PlaySim::bkPick(bkfix::kCaps, bkfix::kNumCaps, 1, side, "rip", false, key, nullptr);
        check(a.idx >= 0 && bkfix::kCaps[a.idx].side == side && !a.sideFell, "fixture: a win not on the side wanted (" + std::to_string(side) + ")");
        const PlaySim::BkPick b = PlaySim::bkPick(mainT, nMain, 1, side, "rip", false, key, nullptr);
        bool sideHas = false;
        for (int i = 0; i < nMain; i++) sideHas = sideHas || (mainT[i].pick && (mainT[i].kind == bkcap::kPassWin || mainT[i].kind == bkcap::kPassWinBig) && mainT[i].side == side);
        check(b.idx >= 0 && (sideHas ? mainT[b.idx].side == side && !b.sideFell : mainT[b.idx].side == -side && b.sideFell), "the table: a win's side not from its entries");
      }
    // the named move: spin -> the spin wins, a stopped spin -> the spin hold; swim / club -> the arm-over wins; bull / long
    // arm -> the big win with no move, the bull rush hold; anything else -> any win, a hold with no spin
    std::map<std::string, std::set<std::string>> got;
    for (uint64_t key = 1; key < 400; key++)
      for (const char* m : {"spin", "swim", "club", "bull", "longarm", "rip"}) {
        for (int scene : {1, 2}) {
          const PlaySim::BkPick p = PlaySim::bkPick(mainT, nMain, scene, 1, m, false, key, nullptr);
          // (a mirrored entry stands for its source here: a stoned move has no side, so both are picked)
          if (p.idx >= 0) got[std::string(scene == 1 ? "win " : "stoned ") + m].insert(mainT[p.idx].mirrored ? mainT[mainT[p.idx].src].key : mainT[p.idx].key);
        }
      }
    for (const auto& kv : got) {
      std::string all;
      for (const std::string& k : kv.second) all += " " + k;
      std::printf("       (%s:%s)\n", kv.first.c_str(), all.c_str());
    }
    auto only = [&](const std::string& what, std::initializer_list<const char*> want) {
      std::set<std::string> w(want.begin(), want.end());
      check(got[what] == w, what + ": not the captures of the move");
    };
    only("win spin", {"Dline_PassBlock_Stationary_to_Left_Win_v04", "Dline_PassBlock_Stationary_to_Left_Win_Aggressive_v01"});
    only("win swim", {"Dline_PassBlock_Stationary_to_Left_Win_v01", "Dline_PassBlock_Stationary_to_Left_Win_v03"});
    only("win club", {"Dline_PassBlock_Stationary_to_Left_Win_v01", "Dline_PassBlock_Stationary_to_Left_Win_v03"});
    only("win bull", {"Dline_PassBlock_Stationary_to_Left_Win_Aggressive_v02"});
    only("stoned spin", {"Dline_PassBlock_Stationary_to_Right_Loss_v02"});
    only("stoned bull", {"DL_Move_BullRush_Loss_v1"});
    // (six: Block_JumpSidePass_FBSEP10_1386_1 is a rusher's side-step win, the mocap catalog's review - pack_fix.json)
    check(got["win rip"].size() == 6, "win rip: not any of the six side wins");
    // the mask: only loaded entries are picked; a scene with none of its kinds loaded picks from the whole table
    std::vector<uint8_t> mask(static_cast<size_t>(nMain), 0);
    for (int i = 0; i < nMain; i++) mask[static_cast<size_t>(i)] = std::string(mainT[i].key) == "Dline_PassBlock_Stationary_to_Left_Win_v03";
    for (uint64_t key = 1; key < 40; key++) {
      const PlaySim::BkPick p = PlaySim::bkPick(mainT, nMain, 1, 1, "spin", false, key, &mask);
      check(p.idx >= 0 && std::string(mainT[p.idx].key) == "Dline_PassBlock_Stationary_to_Left_Win_v03" && !p.maskFell, "the mask: a win not loaded picked");
      const PlaySim::BkPick r = PlaySim::bkPick(mainT, nMain, 3, 0, "", false, key, &mask);
      check(r.idx >= 0 && r.maskFell, "the mask: a pancake with none loaded not taken from the whole table");
    }
  });

  t("block scenes: a human rusher's move is rolled at his press and played - a win's capture of his move, a stoned one's, the shed at its moment", [&] {
    int presses = 0, scenes = 0, wins = 0, winsAt = 0, ownCap = 0, shedAt = 0, ignoredInScene = 0;
    std::map<std::string, int> byMove;
    // (a league of its own: the shared one carries the injuries of every game the tests before played - one more step in a
    // diving catch there shifted this test's games, which pass from the league as created, --fresh)
    const League own = createLeague(2027);
    auto scrimmage = [&own](uint32_t seed, int a, int b) {
      GameOptions o;
      o.seed = seed;
      auto g = std::make_unique<Game>(*own[a], *own[b], o);
      g->phase = GamePhase::Scrimmage;
      g->ballOn = 35;
      return g;
    };
    const char* moves[] = {"spin", "swim", "bull", "rip", "club", "longarm"};
    for (int i = 0; i < 160; i++) {
      auto g2 = scrimmage(9100 + i, i % 32, (i + 11) % 32);
      auto s2 = g2->makePlay(*playById(i % 2 ? "dbl_curls" : "trips_flood"), *defById("base_c3"), Side::Def);
      PlaySim& s = *s2;
      Ent* h = s.defRole(i % 2 ? "RE" : "LE");
      if (!h) continue;
      s.setSlotEnt(0, h);
      size_t seenN = 0;
      while (s.isLive() && s.t < 6) {
        const bool inScene = h->bkIdx >= 0;
        if (!h->engagedBy.empty() && h->moveCd <= 0 && s.ball.mode != BallMode::Snap) {
          s.input.rushMove = moves[(i + presses) % 6];
          presses++;
          const size_t before = s.bks.size();
          s.step();
          if (inScene) ignoredInScene += s.bks.size() == before;
          continue;
        }
        s.step();
        for (; seenN < s.bks.size(); seenN++) {
          const PlaySim::BlockScene& b = s.bks[seenN];
          if (!b.bkUser) continue;
          scenes++;
          byMove[b.bkMove]++;
          wins += b.bkScene == 1;
          const int mv = bkcap::kCaps[b.bkClip].move;
          const int kd = bkcap::kCaps[b.bkClip].kind;
          ownCap += b.bkMove == "spin" ? mv == bkcap::kMvSpin
                    : b.bkMove == "swim" || b.bkMove == "club" ? (b.bkScene == 1 ? mv == bkcap::kMvArmOver : mv != bkcap::kMvSpin && kd != bkcap::kPassBull)
                    : b.bkMove == "bull" || b.bkMove == "longarm" ? (b.bkScene == 1 ? kd == bkcap::kPassWinBig && mv == bkcap::kMvNone : kd == bkcap::kPassBull)
                                                                   : (b.bkScene == 1 || (mv != bkcap::kMvSpin && kd != bkcap::kPassBull));
        }
        for (const PlaySim::BlockScene& b : s.bks)
          if (b.bkUser && b.bkScene == 1 && b.bkReleased && !b.bkCancelled && std::fabs(s.t - b.bkTRel) < 1e-9) {
            const bool ok = h->engagedBy.empty() && h->stun <= 0;
            winsAt++;
            shedAt += ok;
          }
      }
    }
    std::string mv;
    for (const auto& kv : byMove) mv += " " + kv.first + " " + std::to_string(kv.second);
    std::printf("       (160 plays: %d presses, %d scenes of a human's move (%d wins, %d at their moment and off his blocker there), the move's own capture %d;%s)\n", presses, scenes, wins, shedAt, ownCap,
                mv.c_str());
    check(scenes >= 60 && wins >= 10, "too few of a human's scenes: " + std::to_string(scenes) + " (" + std::to_string(wins) + " wins)");
    check(ownCap == scenes, "a human's move shown on another move's capture: " + std::to_string(scenes - ownCap));
    check(winsAt >= 10 && shedAt == winsAt, "a human's win not off his blocker at its moment: " + std::to_string(winsAt - shedAt) + " of " + std::to_string(winsAt));
  });

  t("fouls: every player foul names the man it is on (the booth calls his number)", [&] {
    // full games: every flag on a player's act names a player "(#n name)"; only the team fouls (delay of game, too many
    // men, illegal formation / shift) go without one
    const char* team[] = {"Delay of Game", "Too Many Men", "Illegal Formation", "Illegal Shift"};
    int flags = 0, unnamed = 0;
    std::map<std::string, int> seen;
    std::string firstBad;
    Rng rng(959);
    for (int i = 0; i < 80; i++) {
      GameOptions o;
      o.seed = static_cast<uint32_t>(rng.intRange(1, 1000000000));
      Game g(*league[(i * 5) % 32], *league[(i * 11 + 3) % 32], o);
      g.simToEnd();
      for (const PlayLog& l : g.log) {
        size_t at = l.desc.find("PENALTY on ");
        if (at == std::string::npos) continue;
        const size_t colon = l.desc.find(": ", at);
        if (colon == std::string::npos) continue;
        const std::string rest = l.desc.substr(colon + 2);
        bool isTeam = false;
        for (const char* tf : team) isTeam = isTeam || rest.rfind(tf, 0) == 0;
        if (isTeam) continue;
        flags++;
        const std::string name = rest.substr(0, rest.find_first_of("(,."));
        seen[name]++;
        if (rest.find(" (#") == std::string::npos || rest.find(" (#") > rest.find_first_of(",.")) {
          unnamed++;
          if (firstBad.empty()) firstBad = l.desc;
        }
      }
    }
    std::printf("       (80 games: %d player fouls, %d without a name; kinds %zu)\n", flags, unnamed, seen.size());
    check(flags > 400, "too few flags to judge: " + std::to_string(flags));
    check(unnamed == 0, std::to_string(unnamed) + " fouls name nobody, e.g. " + firstBad);
  });

  t("backs read their blocks: the back presses the aiming point, then cuts off the blocks (02 A7)", [&] {
    // an inside zone against Cover 3: how far the back is off the aiming point 2.5 yd behind the line (he presses it), and
    // the yards a carry (sane either way)
    auto run = [&](bool reads, double& off3, double& ypc, double& ypcCap) {
      const double keep = tune().readBlocks;
      setTune("readBlocks", reads ? 1 : 0);
      Rng rng(919);
      double offSum = 0, offN = 0, yds = 0, ydsCap = 0, n = 0;
      for (int k = 0; k < 300; k++) {
        PlaySim sim(scen(k, "dbl_iz", "base_c3", rng));
        bool seen = false;
        while (sim.isLive() && sim.t < 12) {
          sim.step();
          const Ent* c = sim.carrier;
          if (!seen && c && c->side == Side::Off && c->pos.x > sim.los - 2.5) {
            seen = true;
            offSum += std::fabs(c->pos.y - (sim.by + sim.runAimDy())), offN++;
          }
        }
        if (sim.isLive()) sim.endPlay("tackle");
        if (sim.result->kind == PlayKind::Run) yds += sim.result->yards, ydsCap += (std::min)(static_cast<double>(sim.result->yards), 20.0), n++;
      }
      setTune("readBlocks", keep);
      off3 = offSum / (std::max)(1.0, offN);
      ypc = yds / (std::max)(1.0, n);
      ypcCap = ydsCap / (std::max)(1.0, n);
    };
    double offOn = 0, ypcOn = 0, capOn = 0, offOff = 0, ypcOff = 0, capOff = 0;
    run(true, offOn, ypcOn, capOn);
    run(false, offOff, ypcOff, capOff);
    std::printf("       (inside zone, 300 snaps: off the aiming point 2.5 yd behind the line %.2f yd reading the blocks, %.2f without; %.2f / %.2f yd a carry, %.2f / %.2f with each carry capped at 20)\n",
                offOn, offOff, ypcOn, ypcOff, capOn, capOff);
    check(offOn < offOff - 0.1, "the back did not press the aiming point: " + fx(offOn, 2) + " against " + fx(offOff, 2));
    // (an inside zone against a base Cover 3 with nobody rolled down: a sanity range, not the league's number. The gain
    // over not reading them is judged with each carry capped at 20 yd: a couple of breakaways in 300 snaps swung the plain
    // mean by 2.6 yd between builds that did not touch the run game - 2026-11-29)
    check(ypcOn > 2.5 && ypcOn < 10.0 && capOn < capOff + 2.0, "yards a carry reading the blocks " + fx(ypcOn, 2) + " (" + fx(capOn, 2) + " capped) against " + fx(ypcOff, 2) + " (" + fx(capOff, 2) + ")");
  });

  t("gap integrity: every man in the front has a gap, the edge is set each side, outside runs get turned inside (02 A8)", [&] {
    auto run = [&](bool fit, double& turned, double& bounced, int& badSetup) {
      const double keep = tune().gapFit;
      setTune("gapFit", fit ? 1 : 0);
      Rng rng(929);
      double tn = 0, bn = 0, n = 0;
      badSetup = 0;
      for (int k = 0; k < 300; k++) {
        PlaySim sim(scen(k, "ace_stretch", "base_c3", rng));
        if (fit) {
          int edge[2] = {0, 0}, unfit = 0;
          for (const Ent* d : sim.def) {
            if (d->contain) edge[d->contain > 0 ? 0 : 1]++;
            if (d->isDL && !d->fitOn) unfit++;
          }
          if (edge[0] < 1 || edge[1] < 1 || unfit) badSetup++;
        }
        const double aim = sim.runAimDy();
        while (sim.isLive() && sim.t < 12) sim.step();
        if (sim.isLive()) sim.endPlay("tackle");
        const PlayResult& r = *sim.result;
        if (r.runDesigned && r.runCrossed && std::fabs(aim) >= 3.5) {
          n++;
          tn += r.runCrossDy * (aim > 0 ? 1 : -1) < std::fabs(aim) - 1.5;
          bn += r.runCrossDy * (aim > 0 ? 1 : -1) > std::fabs(aim) + 2.5;
        }
      }
      setTune("gapFit", keep);
      turned = tn / (std::max)(1.0, n);
      bounced = bn / (std::max)(1.0, n);
    };
    double tOn = 0, tOff = 0, bOn = 0, bOff = 0;
    int badOn = 0, badOff = 0;
    run(true, tOn, bOn, badOn);
    run(false, tOff, bOff, badOff);
    std::printf("       (stretch, 300 snaps: turned back inside %.0f%% / bounced outside the aiming point %.0f%% with gap fits, %.0f%% / %.0f%% without; %d snaps without a gap for every lineman or an edge each side)\n",
                100 * tOn, 100 * bOn, 100 * tOff, 100 * bOff, badOn);
    check(badOn == 0, std::to_string(badOn) + " snaps without a gap for every down lineman or an edge man each side");
    check(tOn - bOn > tOff - bOff + 0.03, "the edge did not keep more outside runs inside: turned in less bounced " + fx(100 * (tOn - bOn), 0) + "% against " + fx(100 * (tOff - bOff), 0) + "%");
  });

  t("the edge with its release (the defaults since 2026-12-10) does not hand the stretch more yards or more bounces (04 A1)", [&] {
    // gapFit 2 (the edge only) with gapRelease 45 against neither. (It does not cut the bounces either - 55 % against 54 %:
    // gapFit 1's inside fits do that, at 6.5-7 yd a carry. What it changed in 2,400 games was elsewhere: play action's
    // sacks 11.1 -> 10.3 % - the edge's slide outside the ball holder reads any block not in a pass set, so
    // probably an edge man blocked on a fake or a boot keeping contain - and 4.20 -> 4.25 a carry)
    auto run = [&](bool on, double& bounced, double& ypc) {
      const double keepF = tune().gapFit, keepR = tune().gapRelease;
      setTune("gapFit", on ? 2 : 0);
      setTune("gapRelease", on ? 45 : 0);
      Rng rng(931);
      double bn = 0, n = 0, yd = 0, carries = 0;
      for (int k = 0; k < 300; k++) {
        PlaySim sim(scen(k, "ace_stretch", "base_c3", rng));
        const double aim = sim.runAimDy();
        while (sim.isLive() && sim.t < 12) sim.step();
        if (sim.isLive()) sim.endPlay("tackle");
        const PlayResult& r = *sim.result;
        if (!r.runDesigned) continue;
        carries++;
        yd += r.yards;
        if (r.runCrossed && std::fabs(aim) >= 3.5) {
          n++;
          bn += r.runCrossDy * (aim > 0 ? 1 : -1) > std::fabs(aim) + 2.5;
        }
      }
      setTune("gapFit", keepF);
      setTune("gapRelease", keepR);
      bounced = bn / (std::max)(1.0, n);
      ypc = yd / (std::max)(1.0, carries);
    };
    double bOn = 0, bOff = 0, yOn = 0, yOff = 0;
    run(true, bOn, yOn);
    run(false, bOff, yOff);
    std::printf("       (stretch v Cover 3, 300 snaps: bounced outside the aiming point %.0f%%, %.2f yd a carry with the edge and its release; %.0f%%, %.2f without)\n",
                100 * bOn, yOn, 100 * bOff, yOff);
    check(bOn < bOff + 0.05, "the stretch bounced outside more with the edge set: " + fx(100 * bOn, 0) + "% against " + fx(100 * bOff, 0) + "%");
    check(yOn < yOff + 0.5, "the stretch went for more with the edge set: " + fx(yOn, 2) + " yd a carry against " + fx(yOff, 2));
  });

  t("match coverage: Cover 3 carries #2 up the seam, Quarters' safety takes a vertical #2 (02 A11)", [&] {
    // four verticals: at 1.8 s (the ball not out), how near the nearest underneath zone man (Cover 3) / the inside safety
    // (Quarters) is to each #2 running vertical, with the match rules and without
    auto near2 = [&](const char* call, bool match, int& carries) {
      const double keep = tune().matchCov;
      setTune("matchCov", match ? 1 : 0);
      Rng rng(939);
      double sum = 0, n = 0;
      carries = 0;
      for (int k = 0; k < 300; k++) {
        PlaySim sim(scen(k, "trips_4verts", call, rng));
        while (sim.isLive() && sim.t < 1.8 - 1e-9) sim.step();
        if (!sim.isLive() || sim.passThrown) continue;
        for (const Ent* r : sim.off) {
          if (r->recNum != 2 || r->state != EntState::Route || r->pos.x - sim.los < 7) continue;
          double bd = 1e9;
          for (const Ent* d : sim.def) {
            const bool under = d->zone.rfind("flat", 0) == 0 || d->zone.rfind("hook", 0) == 0;
            const bool insideSafety = d->zone == "q2" || d->zone == "q3";
            if (d->state == EntState::Zone && (std::string(call) == "base_c3" ? under : insideSafety)) bd = (std::min)(bd, dist(d->pos, r->pos));
          }
          if (bd < 1e8) sum += bd, n++;
        }
        for (const Ent* d : sim.def) carries += d->matchOn;
      }
      setTune("matchCov", keep);
      return sum / (std::max)(1.0, n);
    };
    int c3On = 0, c3Off = 0, c4On = 0, c4Off = 0;
    const double d3On = near2("base_c3", true, c3On), d3Off = near2("base_c3", false, c3Off);
    const double d4On = near2("nk_c4", true, c4On), d4Off = near2("nk_c4", false, c4Off);
    std::printf("       (four verticals at 1.8 s, nearest man to a vertical #2: Cover 3 %.1f yd matching, %.1f spot drops; Quarters %.1f / %.1f; men carrying at 1.8 s %d / %d)\n", d3On, d3Off,
                d4On, d4Off, c3On, c4On);
    check(c3Off == 0 && c4Off == 0, "match carries with the rules off");
    check(d3On < d3Off - 0.4 && d3On < 3.0, "Cover 3 did not carry #2: " + fx(d3On, 1) + " yd against " + fx(d3Off, 1));
    check(d4On < d4Off - 0.5, "the Quarters safety did not take #2: " + fx(d4On, 1) + " yd against " + fx(d4Off, 1));
  });

  t("stunts: on passing downs the line twists - the penetrator crosses first, the protection passes them off (02 A12)", [&] {
    auto run = [&](double rate, int& stunts, int& crossed, int& offs, int& n) {
      const double keep = tune().stunts;
      setTune("stunts", rate);
      Rng rng(949);
      stunts = crossed = offs = n = 0;
      for (int k = 0; k < 300; k++) {
        PlaySim sim(scen(k, "dbl_curls", "base_c3", rng, 3, 8));
        n++;
        const Ent* pen = nullptr;
        for (const Ent* d : sim.def)
          if (d->stunt == 1) pen = d;
        bool cr = false;
        while (sim.isLive() && sim.t < 6) {
          sim.step();
          if (pen && sim.t < 1.6 && ((pen->engaged && pen->engaged->snapTarget != pen) || (pen->free() && pen->pos.x < sim.los - 1.0))) cr = true;
        }
        if (sim.isLive()) sim.endPlay("tackle");
        stunts += sim.result->stunt != 0;
        crossed += cr;
        offs += sim.result->passOffs;
      }
      setTune("stunts", keep);
    };
    int sOn = 0, cOn = 0, oOn = 0, nOn = 0, sOff = 0, cOff = 0, oOff = 0, nOff = 0;
    run(1.0, sOn, cOn, oOn, nOn);
    run(0.0, sOff, cOff, oOff, nOff);
    std::printf("       (3rd & 8 dropbacks: %d of %d stunted, the penetrator into his partner's gap on %d; pass-offs %d, %d with no stunts)\n", sOn, nOn, cOn, oOn, oOff);
    check(sOff == 0, "stunts with the rule off");
    check(sOn * 10 >= nOn * 9, "a passing down at stunts 1 did not stunt: " + std::to_string(sOn) + " of " + std::to_string(nOn));
    check(cOn * 2 >= sOn, "the penetrator rarely got across: " + std::to_string(cOn) + " of " + std::to_string(sOn));
    check(oOn > oOff, "the protection passed off no more twists than with none: " + std::to_string(oOn) + " against " + std::to_string(oOff));
  });

  // ---------------- the quarterback's eyes (Sim/QBVision.h, Tune::qbVision)
  t("qb vision: a throw's cost rises smoothly with the angle off the gaze - placement, the head's turn - and the best readers are spared some", [&] {
    // the shapes: non-decreasing, no cliff (no half degree moves the falloff more than a few hundredths), none at the
    // centre, all of it far out
    const Tune& tn = tune();
    for (double h : {8.0, 18.0, 30.0}) {
      double last = -1, worstStep = 0;
      for (double a = 0; a <= 150; a += 0.5) {
        const double f = vis::fall(a, h, tn.visCore, tn.visSoft);
        check(f >= last - 1e-12, "the falloff went down at " + fx(a, 1) + " deg (half " + fx(h, 0) + ")");
        if (last >= 0) worstStep = (std::max)(worstStep, f - last);
        last = f;
        check(vis::accMul(tn, f, 0) >= 1 && vis::turnTime(tn, a, f, vis::turnDeg(tn, 70), 0) >= 0, "a cost below none");
      }
      check(vis::fall(0, h, tn.visCore, tn.visSoft) == 0 && vis::fall(h * 5, h, tn.visCore, tn.visSoft) == 1, "the falloff's ends");
      check(worstStep < 0.06, "a cliff in the falloff: " + fx(worstStep, 3) + " in half a degree (half " + fx(h, 0) + ")");
    }
    check(vis::noLook(tn, 97) > 0 && vis::noLook(tn, 75) == 0, "the no-look throw: an elite reader is spared some, an average one none");
    check(vis::halfDeg(tn, 95, 0, 0, false, 1) > vis::halfDeg(tn, 60, 0, 0, false, 1) &&
              vis::halfDeg(tn, 80, 1, 0, false, 0) < vis::halfDeg(tn, 80, 0, 0, false, 0) && vis::halfDeg(tn, 80, 0, 1, false, 0) < vis::halfDeg(tn, 80, 0, 0, false, 0) &&
              vis::halfDeg(tn, 80, 0, 0, true, 0) < vis::halfDeg(tn, 80, 0, 0, false, 0) && vis::halfDeg(tn, 80, 0, 0, false, 1) > vis::halfDeg(tn, 80, 0, 0, false, 0),
          "the cone: wider for a better reader and a clean pocket, narrower under pressure, on the move and hit");
    // in play: a user's quarterback (Manual) throws to X with his eyes held 0, 1, 2 and 4 half-angles off him, the same
    // plays each time (the same draws: the miss is the error's draw x its spread). Placement error and the wind-up's length
    // the committed accuracy factor is the clean measure (after a longer wind-up the plays differ, so the miss is noisy)
    auto arm = [&](double offHalf, double& err, double& wind, double& mul, int& n) {
      Rng rng(5150);
      err = wind = mul = 0;
      n = 0;
      for (int k = 0; k < 160; k++) {
        PlaySim sim(scen(k, "dbl_curls", "nk_c3", rng));
        sim.setProtection(0, true);
        sim.pickUserEnt(Side::Off);
        sim.qbEyes.userMode = 2;
        Ent* x = sim.offRole("X");
        if (!x || sim.user != sim.qb) continue;
        double t0 = -1, at = -1, m = 1;
        bool asked = false;
        while (sim.isLive() && sim.t < 5 && !sim.passThrown) {
          // (the eyes held off him toward the middle of the field)
          const double ang = angleOf(sub(x->pos, sim.qb->pos));
          const double side = ang >= 0 ? -1 : 1;
          sim.input.look = fromAngle(ang + side * offHalf * (std::max)(5.0, sim.qbEyes.halfDeg) * kPi / 180);
          if (!asked && sim.t > 1.8 && sim.ball.holder == sim.qb) sim.input.throwTo = "X", asked = true;
          sim.step();
          if (sim.pendingThrow && t0 < 0) t0 = sim.pendingThrow->t0, at = sim.pendingThrow->at, m = sim.qbEyes.throwAcc;
        }
        if (!sim.passThrown || sim.ball.target != x || !sim.ball.targetSpot || t0 < 0) continue;
        err += dist(*sim.ball.targetSpot, sim.ball.aimNoErr);
        wind += at - t0;
        mul += m;
        n++;
      }
      err /= (std::max)(1, n), wind /= (std::max)(1, n), mul /= (std::max)(1, n);
    };
    double e0, e1, e2, e4, w0, w1, w2, w4, m0, m1, m2, m4;
    int n0, n1, n2, n4;
    arm(0, e0, w0, m0, n0);
    arm(1, e1, w1, m1, n1);
    arm(1.5, e2, w2, m2, n2);
    arm(4, e4, w4, m4, n4);
    std::printf("       (X thrown to with the eyes 0 / 1 / 1.5 / 4 half-angles off him: spread x%.3f / %.3f / %.3f / %.3f, miss %.3f / %.3f / %.3f / %.3f yd, wind-up %.3f / %.3f / %.3f / %.3f s; %d / %d / %d / %d throws)\n",
                m0, m1, m2, m4, e0, e1, e2, e4, w0, w1, w2, w4, n0, n1, n2, n4);
    check(n0 > 80 && n1 > 80 && n2 > 80 && n4 > 80, "too few throws to X");
    check(m0 < 1.0001 && m1 >= m0 && m2 > m1 && m4 > m2, "the throw's spread did not rise with the angle off the eyes");
    check(e1 >= e0 * 0.97 && e2 > e1 && e4 > e1, "placement did not worsen with the angle off the eyes");
    check(e4 > e0 * 1.3, "throwing well off the eyes cost no placement: " + fx(e0, 3) + " -> " + fx(e4, 3));
    check(w1 >= w0 - 1e-9 && w2 >= w1 - 1e-9 && w4 >= w2 - 1e-9 && w4 > w0 + 0.05, "the head's turn did not lengthen the wind-up with the angle");
  });

  t("qb vision: a look-off moves a deep safety; off, the eyes move nobody", [&] {
    // a user's quarterback behind max protection holds the ball 2.4 s, his eyes (Manual) held 40 deg to his left or to
    // his right: where the deep-zone men stand then, left look against right, the same plays each way
    auto deepY = [&](double vision, double lookSide, double& meanY, int& n) {
      const double keep = tune().qbVision;
      setTune("qbVision", vision);
      Rng rng(6464);
      meanY = 0;
      n = 0;
      for (int k = 0; k < 120; k++) {
        PlaySim sim(scen(k, "dbl_curls", "base_c3", rng));
        sim.setProtection(0, true);
        sim.pickUserEnt(Side::Off);
        sim.qbEyes.userMode = 2;
        sim.input.look = fromAngle(lookSide * 40 * kPi / 180);
        while (sim.isLive() && sim.t < 2.4) sim.step();
        if (!sim.isLive() || sim.ball.holder != sim.qb) continue;
        for (const Ent* d : sim.def)
          if (d->state == EntState::Zone && PlaySim::deepZone(d->zone)) meanY += d->pos.y - sim.qb->pos.y, n++;
      }
      setTune("qbVision", keep);
      meanY /= (std::max)(1, n);
    };
    double yL, yR, yL0, yR0;
    int nL, nR, nL0, nR0;
    deepY(1, 1, yL, nL);
    deepY(1, -1, yR, nR);
    deepY(0, 1, yL0, nL0);
    deepY(0, -1, yR0, nR0);
    std::printf("       (deep-zone men 2.4 s in, across from the quarterback: eyes left %.2f yd, right %.2f yd - a look-off worth %.2f yd; with vision off %.2f / %.2f)\n", yL, yR, yL - yR, yL0,
                yR0);
    check(nL > 100 && nR > 100, "too few deep men measured");
    check(yL - yR > 1.0, "the deep men did not lean with the eyes: " + fx(yL - yR));
    check(std::fabs(yL0 - yR0) < 1e-9, "the eyes moved the deep men with vision off");
  });

  t("qb vision: off is the game as before - CPU games at 0 and 1 identical, a user's quarterback set Off identical to no vision; on for the CPU it changes them", [&] {
    auto gameText = [&](double vision, uint32_t seed) {
      const double keep = tune().qbVision;
      setTune("qbVision", vision);
      League L = createLeague(2027);  // (its own league: the shared one's injuries would move the games)
      GameOptions o;
      o.seed = seed;
      Game g(*L[seed % 32], *L[(seed * 5 + 11) % 32], o);
      g.simToEnd();
      setTune("qbVision", keep);
      std::string s;
      for (const PlayLog& l : g.log) s += l.desc + "\n";
      return s;
    };
    int changed = 0;
    for (uint32_t seed : {101u, 202u, 303u}) {
      const std::string a = gameText(0, seed), b = gameText(1, seed), c = gameText(2, seed);
      check(a == b, "a CPU game moved with qbVision 1 (seed " + std::to_string(seed) + ")");
      changed += a != c;
    }
    check(changed >= 2, "every quarterback's eyes on (2) changed no CPU game");
    // a user's quarterback set Off against no vision at all: every play the same, to the bit
    auto userPlays = [&](double vision, int mode) {
      const double keep = tune().qbVision;
      setTune("qbVision", vision);
      Rng rng(7272);
      std::string s;
      for (int k = 0; k < 60; k++) {
        PlaySim sim(scen(k, k % 2 ? "trips_flood" : "dbl_curls", "nk_c3", rng));
        sim.pickUserEnt(Side::Off);
        sim.qbEyes.userMode = mode;
        bool asked = false;
        while (sim.isLive() && sim.t < 8) {
          sim.input.look = V2{0.2, 0.9};
          if (!asked && sim.t > 1.7 && sim.ball.holder == sim.qb) sim.input.throwTo = "X", asked = true;
          sim.step();
        }
        if (sim.isLive()) sim.endPlay("tackle");
        char buf[160];
        std::snprintf(buf, sizeof buf, "%d %.17g %.17g %zu|", sim.result->yards, sim.ball.pos.x, sim.ball.pos.y, sim.events.size());
        s += buf;
      }
      setTune("qbVision", keep);
      return s;
    };
    check(userPlays(0, 1) == userPlays(1, 0), "a user's quarterback with vision set Off played differently from no vision");
    check(userPlays(0, 1) != userPlays(1, 2), "a user's quarterback's eyes (Manual, held away) changed nothing");
  });

  t("zone defenders look for work: an underneath man with nobody in his area leaves his spot for the nearest route (EAGameplay/03 5)", [&] {
    // four verticals against Cover 3: by 2 s every route is past the underneath zones. How far each underneath man is from
    // his landmark and from the nearest receiver, with the rule and without (the ball not yet out)
    auto run = [&](double work, double& offSpot, double& toRec, double& idle) {
      const double keep = tune().zoneWork;
      setTune("zoneWork", work);
      Rng rng(959);
      double so = 0, sr = 0, si = 0, n = 0;
      for (int k = 0; k < 200; k++) {
        PlaySim sim(scen(k, "trips_4verts", "base_c3", rng));
        while (sim.isLive() && sim.t < 2.0 - 1e-9) sim.step();
        if (!sim.isLive() || sim.passThrown) continue;
        for (const Ent* d : sim.def) {
          if (d->state != EntState::Zone || d->deepRole || !d->zoneSpot) continue;
          bool threat = false;
          double nr = 1e9;
          for (const Ent* r : sim.off) {
            if (r->state != EntState::Route) continue;
            threat = threat || dist(r->pos, *d->zoneSpot) < 7;
            nr = (std::min)(nr, dist(r->pos, d->pos));
          }
          if (threat || nr > 1e8) continue;
          n++;
          so += dist(d->pos, *d->zoneSpot);
          sr += nr;
          si += d->speed() < 1.0;
        }
      }
      setTune("zoneWork", keep);
      offSpot = so / (std::max)(1.0, n);
      toRec = sr / (std::max)(1.0, n);
      idle = si / (std::max)(1.0, n);
    };
    double oOn = 0, rOn = 0, iOn = 0, oOff = 0, rOff = 0, iOff = 0;
    run(6, oOn, rOn, iOn);
    run(0, oOff, rOff, iOff);
    std::printf("       (four verticals v Cover 3 at 2 s, underneath men with nobody in their area: %.1f yd off the spot / %.1f yd from the nearest receiver / %.0f%% standing looking for work, %.1f / %.1f / %.0f%% without)\n",
                oOn, rOn, 100 * iOn, oOff, rOff, 100 * iOff);
    check(oOn > oOff + 1.5, "a zone man with nobody in his area did not move off his spot: " + fx(oOn, 1) + " yd against " + fx(oOff, 1));
    check(rOn < rOff - 1.0, "he did not get nearer the routes: " + fx(rOn, 1) + " yd against " + fx(rOff, 1));
  });

  t("zone defenders break on a throw once they can see the ball: a man turned away from it turns his head first (Tune::zoneSight)", [&] {
    // CPU throws against Cover 3 and Cover 2. A zone defender who was not going toward where the ball comes down at the
    // release breaks when his run turns to it (within 30 deg); was he able to see the ball (canSeeBall) by then?
    auto run = [&](double sight, int& breaks, int& blind) {
      const double keep = tune().zoneSight;
      setTune("zoneSight", sight);
      Rng rng(4107);
      breaks = blind = 0;
      const char* plays[] = {"trips_4verts", "dbl_curls"};
      const char* calls[] = {"base_c3", "base_c2"};
      for (int k = 0; k < 240; k++) {
        PlaySim sim(scen(k, plays[k % 2], calls[(k / 2) % 2], rng));
        std::map<const Ent*, int> st;  // (0: going there at the release - not counted; 1: not yet broken; 2: broken)
        std::map<const Ent*, bool> seen;
        while (sim.isLive() && sim.ball.mode != BallMode::Air && sim.t < 6) sim.step();
        if (!sim.isLive() || sim.ball.mode != BallMode::Air) continue;
        auto toward = [&](const Ent* d) {
          const V2 to = sub(sim.landingFor(d), d->pos);
          return len(d->want) > 1.0 && len(to) > 1.0 && dot(norm(d->want), norm(to)) > std::cos(30 * kPi / 180);
        };
        for (const Ent* d : sim.def)
          if (d->state == EntState::Zone) st[d] = toward(d) ? 0 : 1;
        while (sim.isLive() && sim.ball.mode == BallMode::Air) {
          sim.step();
          for (const Ent* d : sim.def) {
            if (!st.count(d) || st[d] != 1 || d->state != EntState::Zone) continue;
            if (sim.canSeeBall(d)) seen[d] = true;
            if (!toward(d)) continue;
            st[d] = 2;
            breaks++;
            blind += !seen[d];
          }
        }
      }
      setTune("zoneSight", keep);
    };
    int bOn = 0, xOn = 0, bOff = 0, xOff = 0;
    run(1, bOn, xOn);
    run(0, bOff, xOff);
    std::printf("       (zone defenders breaking on the throw: %d, %d of them before they could see the ball; %d / %d without the rule)\n", bOn, xOn, bOff, xOff);
    check(bOn > 100, "too few breaks on the ball: " + std::to_string(bOn));
    // (what is left is the zone itself: a man running with the receiver the ball goes to, or to the area it comes down in,
    // turns to it inside 30 deg on his own - before his reaction to the throw, as often as not; 2026-12-10: 73 of 972,
    // 552 of 1235 without)
    check(xOff > 100, "the scenario had too few men turned away from the ball break on it: " + std::to_string(xOff));
    check(xOn * 5 < xOff, "the rule did not stop the blind breaks: " + std::to_string(xOn) + " against " + std::to_string(xOff) + " without it");
    check(xOn * 10 < bOn, std::to_string(xOn) + " of " + std::to_string(bOn) + " zone defenders broke on the ball before they could see it");
  });

  // ---------------- the rules, every action of many games (Sim/GameInvariants.h)
  t("rules invariants: every action of 360 games keeps score, downs, clock, timeouts, possession, tries, OT legal", [&] {
    // A rule broken here is a sim bug, not noise: a known one stays listed below with its note (it is reported, and does
    // not fail the run) until it is fixed - the check itself is never loosened to pass.
    const std::map<std::string, std::string> known = {};
    Rng rng(4711);
    std::map<std::string, std::pair<int, std::string>> byRule;
    long steps = 0;
    for (int i = 0; i < 360; i++) {
      const int h = rng.intRange(0, 31);
      const int a = (h + 1 + rng.intRange(0, 30)) % 32;
      GameOptions o;
      o.seed = static_cast<uint32_t>(rng.intRange(1, 1000000000));
      // (a third at full length, the rest at short quarters: they put far more snaps at the ends of the halves)
      o.quarterLen = i % 3 == 0 ? 900.0 : i % 3 == 1 ? 240.0 : 120.0;
      Game g(*league[h], *league[a], o);
      GameInvariants inv(g);
      for (int n = 0; !g.isFinal() && n < 3000; n++) {
        g.simStep();
        inv.afterStep(g);
        steps++;
      }
      check(g.isFinal(), "a game did not finish");
      g.simStep();  // (after the final whistle: nothing may happen)
      inv.afterStep(g);
      for (const std::string& v : inv.violations) {
        auto& e = byRule[v.substr(0, v.find(':'))];
        if (e.first++ == 0) e.second = v;
      }
    }
    std::string bad;
    for (const auto& kv : byRule) {
      const auto k = known.find(kv.first);
      std::printf("       %s %d x%s, first: %s\n", k != known.end() ? "KNOWN FAILURE" : "BROKEN", kv.second.first,
                  k != known.end() ? (" (" + k->second + ")").c_str() : "", kv.second.second.c_str());
      if (k == known.end()) bad += (bad.empty() ? "" : ", ") + kv.first;
    }
    std::printf("       (360 games, %ld actions checked)\n", steps);
    check(bad.empty(), "rules broken: " + bad);
  });

  // ---------------- the long tail of the rules, each from a state set by hand (and every action of it checked)
  auto newGame = [&](uint32_t seed, int h = 0, int a = 1) {
    GameOptions o;
    o.seed = seed;
    return std::make_unique<Game>(*league[h], *league[a], o);
  };
  auto setScrim = [](Game& g, TeamKey poss, double ballOn, int down, double toGo, int q, double clock) {
    g.phase = GamePhase::Scrimmage;
    g.poss = poss;
    g.ballOn = ballOn;
    g.ballY = FIELD_W / 2;
    g.down = down;
    g.toGo = toGo;
    g.q = q;
    g.clock = clock;
    g.clockRunning = false;
    g.untimed = false;
    g.safetyKick = false;
  };
  auto playDown = [](Game& g, const OffPlay& op, const DefCall& dc) {
    auto sim = g.makePlay(op, dc);
    sim->runToEnd();
    return g.finishPlay(*sim);
  };
  auto clean = [](const GameInvariants& inv) { check(inv.violations.empty(), inv.violations.empty() ? std::string() : inv.violations[0]); };
  auto said = [](const Game& g, size_t from, const char* s) {
    for (size_t i = from; i < g.log.size(); ++i)
      if (g.log[i].desc.find(s) != std::string::npos) return true;
    return false;
  };

  t("rules: a personal foul on a touchdown is walked off on the kickoff, not declined", [&] {
    int done = 0;
    for (uint32_t s = 1; s <= 200 && done < 5; ++s) {
      auto g = newGame(1500 + s);
      setScrim(*g, TeamKey::Home, 98, 1, 2, 1, 600);
      GameInvariants inv(*g);
      Penalty p;
      p.name = "Roughing the Passer";
      p.on = Side::Def;
      p.yards = 15;
      p.autoFirst = true;
      p.spot = PenaltySpot::End;
      g->forcedFlag = p;
      const PlayLog l = playDown(*g, *playById("gl_dive"), *defById("base_c3"));
      g->forcedFlag.reset();
      inv.afterStep(*g);
      clean(inv);
      if (l.big != LogTag::Td) continue;
      done++;
      check(l.desc.find("enforced on the kickoff") != std::string::npos && l.desc.find("declined") == std::string::npos, "the foul on the touchdown: " + l.desc);
      g->extraPoint();
      check(g->phase == GamePhase::Kickoff && g->kicking == TeamKey::Home, "no kickoff by the scoring team after the try");
      const SpecialResult k = g->kickoff();
      check(k.flight && std::fabs(k.flight->fromX - 50) < 0.5, "the kickoff after the foul was not from the 50: " + (k.flight ? fx(k.flight->fromX, 1) : std::string("no flight")));
      // (and the next kickoff is from the 35 again)
      setScrim(*g, TeamKey::Away, 98, 1, 2, 1, 500);
      g->kicking = TeamKey::Away;
      g->phase = GamePhase::Kickoff;
      const SpecialResult k2 = g->kickoff();
      check(k2.flight && std::fabs(k2.flight->fromX - 35) < 0.5, "the next kickoff carried the walk-off: " + (k2.flight ? fx(k2.flight->fromX, 1) : std::string("no flight")));
    }
    std::printf("       (%d touchdowns with roughing the passer on them)\n", done);
    check(done >= 3, "too few touchdowns to judge: " + std::to_string(done));
  });

  t("rules: backed up at the 1 - a safety is 2, and the team scored on free-kicks from its 20", [&] {
    int safeties = 0;
    for (uint32_t s = 1; s <= 300 && safeties < 3; ++s) {
      auto g = newGame(1000 + s);
      setScrim(*g, TeamKey::Home, 1, 1, 10, 1, 600);
      GameInvariants inv(*g);
      const OffPlay* op = g->cpuOffense();
      const DefCall* dc = g->cpuDefense(*op);
      const PlayLog l = playDown(*g, *op, *dc);
      inv.afterStep(*g);
      if (l.big != LogTag::Safety) continue;
      safeties++;
      check(g->score.away == 2 && g->score.home == 0, "safety score " + std::to_string(g->score.away) + "-" + std::to_string(g->score.home));
      check(g->phase == GamePhase::Kickoff && g->kicking == TeamKey::Home && g->poss == TeamKey::Away && g->safetyKick, "not set up for the free kick");
      const SpecialResult k = g->kickoff();
      inv.afterStep(*g);
      check(k.flight && k.flight->fromX == 20, "the free kick was not from the 20");
      check(!g->safetyKick && g->poss == TeamKey::Away, "after the free kick");
      clean(inv);
    }
    check(safeties >= 1, "no safety from the 1 in 300 snaps");
  });

  t("rules: the half ends on a safety - the second half still opens with a kickoff from the 35", [&] {
    auto g = newGame(77);
    g->q = 2;
    g->clock = 0;
    g->phase = GamePhase::Kickoff;
    g->kicking = TeamKey::Home;
    g->poss = TeamKey::Away;
    g->safetyKick = true;  // (as a safety with the clock run out leaves it)
    GameInvariants inv(*g);
    g->simStep();
    inv.afterStep(*g);
    check(g->q == 3 && g->phase == GamePhase::Kickoff && !g->safetyKick, "the half did not end, or the free kick carried over");
    const SpecialResult k = g->kickoff();
    inv.afterStep(*g);
    check(k.flight && k.flight->fromX == 35, "second-half kickoff from " + (k.flight ? fx(k.flight->fromX, 0) : std::string("?")));
    clean(inv);
  });

  t("rules: trailing late the kicking team onsides it (about 1 in 8 back); leading it kicks deep; the 2-point chart", [&] {
    int onside = 0, back = 0;
    for (uint32_t s = 1; s <= 400; ++s) {
      auto g = newGame(2000 + s);
      g->q = 4;
      g->clock = 150;
      g->phase = GamePhase::Kickoff;
      g->kicking = TeamKey::Home;
      g->poss = TeamKey::Home;
      g->score.home = 17;
      g->score.away = 22;
      GameInvariants inv(*g);
      g->kickoff();
      inv.afterStep(*g);
      clean(inv);
      check(said(*g, 0, "onside"), "trailing by 5 with 2:30 left and no onside kick: " + g->log.back().desc);
      onside++;
      back += g->poss == TeamKey::Home;
      check(g->down == 1 && g->toGo == 10 && g->ballOn == (g->poss == TeamKey::Home ? 46 : 54), "after the onside kick: " + g->log.back().desc);
    }
    const double rate = 100.0 * back / onside;
    check(rate > 6 && rate < 20, "onside kicks recovered " + fx(rate, 1) + "%");
    {
      auto g = newGame(3);
      g->q = 4;
      g->clock = 150;
      g->phase = GamePhase::Kickoff;
      g->kicking = TeamKey::Home;
      g->score.home = 24;
      g->score.away = 17;
      g->kickoff();
      check(!said(*g, 0, "onside"), "leading and it onside kicked");
    }
    // after the touchdown, late: down 2 or 5 goes for two, in overtime never
    for (int m : {-2, -5}) {
      auto g = newGame(4);
      g->q = 4;
      g->clock = 300;
      g->phase = GamePhase::Pat;
      g->poss = TeamKey::Home;
      g->score.home = 20;
      g->score.away = 20 - m;
      check(g->goForTwo(), "down " + std::to_string(-m) + " after the touchdown late and it kicked");
      g->q = 5;
      check(!g->goForTwo(), "went for two in overtime");
    }
    std::printf("       (%d onside kicks, %.1f%% recovered by the kicking team)\n", onside, rate);
  });

  t("rules: overtime - a 10:00 period with 2 timeouts; a first-possession FG / TD / turnover gives the other team the ball, a safety ends it", [&] {
    auto otGame = [&](uint32_t seed) {
      auto g = newGame(seed, 6, 9);
      g->q = 4;
      g->clock = 0;
      g->phase = GamePhase::Kickoff;
      g->score.home = g->score.away = 17;
      GameInvariants inv(*g);
      g->simStep();
      inv.afterStep(*g);
      clean(inv);
      check(g->q == 5 && g->clock == 600 && g->timeouts.home == 2 && g->timeouts.away == 2 && g->phase == GamePhase::Kickoff && said(*g, 0, "Overtime!"),
            "tied after four quarters and no overtime");
      return g;
    };
    // play the rest out, every action checked; the team that had the ball second must have had it
    auto finishOT = [&](Game& g, TeamKey second) {
      GameInvariants inv(g);
      const size_t from = g.log.size();
      for (int n = 0; !g.isFinal() && n < 400; ++n) {
        g.simStep();
        inv.afterStep(g);
      }
      clean(inv);
      check(g.isFinal(), "overtime never ended");
      bool had = false;
      for (size_t i = from; i < g.log.size(); ++i) had = had || (g.log[i].poss == second && g.log[i].q == 5);
      check(had, "the second team never had the ball in overtime");
    };
    int fg = 0, td = 0, sf = 0, to = 0;
    for (uint32_t s = 1; s <= 400 && (fg < 2 || td < 2 || sf < 1 || to < 1); ++s) {
      // a field goal on the first possession: not over
      if (fg < 2) {
        auto g = otGame(100 + s);
        const TeamKey r = other(g->kicking);
        setScrim(*g, r, 85, 4, 5, 5, 400);
        GameInvariants inv(*g);
        g->fieldGoal();
        inv.afterStep(*g);
        clean(inv);
        if (g->score[r] == 20) {
          fg++;
          check(!g->isFinal() && g->otPossDone == 1 && g->phase == GamePhase::Kickoff && g->kicking == r, "a first-possession field goal ended overtime");
          finishOT(*g, other(r));
        }
      }
      // a touchdown on the first possession: the try, then the other team's turn
      if (td < 2) {
        auto g = otGame(200 + s);
        const TeamKey r = other(g->kicking);
        setScrim(*g, r, 99.4, 1, 0.6, 5, 400);
        GameInvariants inv(*g);
        playDown(*g, *playById("gl_sneak"), *defById("gl_c1"));
        inv.afterStep(*g);
        if (g->phase == GamePhase::Pat) {
          td++;
          g->extraPoint();
          inv.afterStep(*g);
          clean(inv);
          check(!g->isFinal() && g->otPossDone == 1, "a first-possession touchdown ended overtime");
          finishOT(*g, other(r));
        }
      }
      // a safety on the first possession: over
      if (sf < 1) {
        auto g = otGame(300 + s);
        const TeamKey r = other(g->kicking);
        // (from the 2, a pass grounded from the end zone: a safety every time the flag is accepted - a run stopped
        // behind the goal line from the 1 is rarer than one a yard deep, short of it)
        setScrim(*g, r, 2, 2, 8, 5, 400);
        GameInvariants inv(*g);
        auto sim = g->makePlay(*playById("dbl_curls"), *defById("nk_c3"));
        sim->runToEnd();
        Penalty ig;
        ig.name = "Intentional Grounding";
        ig.on = Side::Off;
        ig.yards = 10;
        if (sim->passThrown && sim->ball.throwX <= 0) g->forcedFlag = ig;
        g->finishPlay(*sim);
        g->forcedFlag.reset();
        inv.afterStep(*g);
        clean(inv);
        if (said(*g, 0, "SAFETY!")) {  // (finishPlay hands back the last line: FINAL, after the safety)
          sf++;
          check(g->isFinal() && g->score[other(r)] == 19, "a safety on the first possession did not end overtime");
        }
      }
      // a turnover on the first possession: the other team's turn, not over
      if (to < 1) {
        auto g = otGame(400 + s);
        const TeamKey r = other(g->kicking);
        setScrim(*g, r, 40, 1, 10, 5, 400);
        const double keep = tune().forceInt;
        setTune("forceInt", 1);
        GameInvariants inv(*g);
        const PlayLog l = playDown(*g, *playById("dbl_curls"), *defById("nk_c3"));
        setTune("forceInt", keep);
        inv.afterStep(*g);
        clean(inv);
        if (l.big == LogTag::Turnover && g->phase == GamePhase::Scrimmage) {
          to++;
          check(!g->isFinal() && g->otPossDone == 1 && g->poss == other(r), "a first-possession interception ended overtime");
          finishOT(*g, other(r));
        }
      }
    }
    check(fg >= 2 && td >= 2 && sf >= 1 && to >= 1, "scenarios not reached: fg " + std::to_string(fg) + " td " + std::to_string(td) + " safety " + std::to_string(sf) + " turnover " + std::to_string(to));
    // the period runs out tied: a tie (the regular season's rule)
    auto g = otGame(9);
    g->clock = 0;
    GameInvariants inv(*g);
    g->simStep();
    inv.afterStep(*g);
    clean(inv);
    check(g->isFinal() && g->score.home == g->score.away, "overtime ran out and the game went on");
  });

  t("rules: a defensive foul accepted at 0:00 gets an untimed down; an offensive one ends the half", [&] {
    int untimedDowns = 0, ended = 0;
    for (uint32_t s = 1; s <= 40 && (untimedDowns < 3 || ended < 3); ++s) {
      for (Side on : {Side::Def, Side::Off}) {
        auto g = newGame(500 + s);
        setScrim(*g, TeamKey::Home, 30, 1, 10, 2, 0.5);
        GameInvariants inv(*g);
        check(g->preSnap(), "no snap with 0:00.5 left");
        Penalty p;
        p.on = on;
        if (on == Side::Def) {
          p.name = "Unnecessary Roughness";
          p.yards = 15;
          p.autoFirst = true;
          p.spot = PenaltySpot::End;
        } else {
          p.name = "Offensive Holding";
          p.yards = 10;
          p.replayDown = true;
        }
        g->forcedFlag = p;
        const PlayLog l = playDown(*g, *playById("gl_dive"), *defById("base_c3"));
        inv.afterStep(*g);
        if (l.big != LogTag::Penalty || g->clock > 0) continue;  // (declined, or time left: not this case)
        const size_t at = g->log.size();
        const bool snap = g->preSnap();  // (the snap and its play are one action, as in simStep)
        if (on == Side::Def) {
          check(snap && g->q == 2 && g->clock <= 0, "a defensive foul at 0:00 and no untimed down");
          playDown(*g, *playById("gl_dive"), *defById("base_c3"));
          inv.afterStep(*g);
          // (then the try if it scored, another untimed down if it drew another foul, and the half)
          for (int k = 0; k < 8 && g->q == 2; ++k) {
            g->simStep();
            inv.afterStep(*g);
          }
          check(g->q == 3 && said(*g, at, "Halftime."), "the half did not end after its untimed down");
          untimedDowns++;
        } else {
          inv.afterStep(*g);
          check(!snap && g->q == 3, "an offensive foul at 0:00 gave the offense another down");
          ended++;
        }
        clean(inv);
      }
    }
    check(untimedDowns >= 3 && ended >= 3, "cases reached: untimed " + std::to_string(untimedDowns) + " ended " + std::to_string(ended));
  });

  t("rules: a fumble out of bounds - ahead of the fumble back to its spot, behind it where it went out, a safety / touchback off an end zone", [&] {
    const double keep = tune().fumbleK;
    setTune("fumbleK", 60);
    int fwd = 0, back = 0, sfty = 0, tb = 0, n = 0;
    Rng rng(31);
    for (int k = 0; k < 2400 && (fwd < 4 || back < 4); ++k) {
      auto g = newGame(7000 + static_cast<uint32_t>(k), k % 32, (k + 5) % 32);
      const double los = k % 4 == 0 ? rng.range(1, 4) : k % 4 == 1 ? rng.range(93, 98) : rng.range(15, 85);
      setScrim(*g, TeamKey::Home, los, 1, (std::min)(10.0, 100 - los), 1, 600);
      GameInvariants inv(*g);
      const OffPlay* op = g->cpuOffense();
      auto sim = g->makePlay(*op, *g->cpuDefense(*op));
      const PlayResult& r = sim->runToEnd();
      const bool oobLoose = r.fumbleBy && r.outOfBounds && sim->ball.mode == BallMode::Loose && sim->fumbler && sim->fumbler->side == Side::Off;
      double fumX = 0;
      for (const PlayEvent& e : sim->events)
        if (e.type == "fumble") fumX = e.x;
      const double outX = sim->ball.pos.x;
      g->finishPlay(*sim);
      inv.afterStep(*g);
      clean(inv);
      if (!oobLoose) continue;
      n++;
      if (outX <= 0 || (fumX <= 0 && outX > fumX)) {
        sfty++;
        check(r.safety, "a fumble out of the offense's own end zone (or out ahead of a fumble in it) was not a safety");
      } else if (outX >= 100) {
        tb++;
        check(r.turnover && r.touchback, "a fumble out through the other end zone was not a touchback");
      } else if (outX > fumX) {
        fwd++;
        check(!r.turnover && std::fabs(r.endX - clamp(fumX, 0.5, 99.5)) < 1e-9, "a fumble out of bounds forward was spotted at " + fx(r.endX) + ", not its spot " + fx(fumX));
      } else {
        back++;
        check(!r.turnover && std::fabs(r.endX - clamp(outX, 0.5, 99.5)) < 1e-9, "a fumble out of bounds backward was spotted at " + fx(r.endX) + ", not where it went out " + fx(outX));
      }
    }
    setTune("fumbleK", keep);
    std::printf("       (%d fumbles out of bounds: %d forward, %d backward, %d out of the own end zone, %d out through the other)\n", n, fwd, back, sfty, tb);
    check(fwd >= 1 && back >= 1, "too few fumbles out of bounds to judge");
  });

  t("rules: intentional grounding - loss of down and 10 (or at the spot), a safety from the end zone, a turnover on 4th down", [&] {
    Penalty ig;
    ig.name = "Intentional Grounding";
    ig.on = Side::Off;
    ig.yards = 10;
    int ez = 0, field = 0, fourth = 0;
    for (uint32_t s = 1; s <= 120 && (ez < 3 || field < 3 || fourth < 3); ++s) {
      const int kind = static_cast<int>(s % 3);  // 0 backed up at the 2, 1 from the 30, 2 4th down at the 40
      auto g = newGame(800 + s);
      const double los = kind == 0 ? 2 : kind == 1 ? 30 : 40;
      setScrim(*g, TeamKey::Home, los, kind == 2 ? 4 : 2, kind == 2 ? 5 : 8, 1, 600);
      GameInvariants inv(*g);
      auto sim = g->makePlay(*playById("dbl_curls"), *defById("nk_c3"));
      const PlayResult& r = sim->runToEnd();
      if (!sim->passThrown || r.turnover || r.td || r.kind == PlayKind::Sack) continue;
      const double throwX = sim->ball.throwX;
      g->forcedFlag = ig;
      const PlayLog l = g->finishPlay(*sim);
      inv.afterStep(*g);
      clean(inv);
      if (kind == 0 && throwX <= 0) {
        ez++;
        check(l.big == LogTag::Safety && g->score.away == 2 && g->phase == GamePhase::Kickoff && g->kicking == TeamKey::Home,
              "grounding from the end zone (thrown from " + fx(throwX) + ") was not a safety: " + l.desc);
      } else if (kind <= 1 && l.big == LogTag::Penalty) {
        field++;
        const double want = throwX < los - 10 ? throwX : los - (std::min)(10.0, los / 2);
        check(g->down == 3 && std::fabs(g->ballOn - want) < 1e-9 && std::fabs(g->ballOn + g->toGo - (los + 8)) < 1e-9,
              "grounding from the " + fx(los, 0) + " (thrown from " + fx(throwX) + "): " + g->downText() + " at " + fx(g->ballOn));
      } else if (kind == 2 && l.big == LogTag::Turnover) {
        fourth++;
        check(g->poss == TeamKey::Away && g->down == 1 && g->phase == GamePhase::Scrimmage, "grounding on 4th down: " + l.desc);
      }
    }
    check(ez >= 3 && field >= 3 && fourth >= 3, "cases reached: end zone " + std::to_string(ez) + ", field " + std::to_string(field) + ", 4th down " + std::to_string(fourth));
  });

  t("rules: kneel-out - ahead late, the offense kneels when the other team's timeouts cannot stop the clock", [&] {
    auto g = newGame(42);
    setScrim(*g, TeamKey::Home, 30, 1, 10, 4, 100);
    g->score.home = 20;
    g->score.away = 17;
    g->timeouts.away = 0;
    check(g->shouldKneel(), "ahead with 1:40 left, the other team out of timeouts, and no kneel");
    g->timeouts.away = 3;
    check(!g->shouldKneel(), "knelt with 1:40 left against three timeouts");
    g->clock = 40;
    check(!g->shouldKneel(), "knelt with 0:40 left against three timeouts (three kneels and a punt hand it back with ~0:30)");
    g->clock = 4;
    check(g->shouldKneel(), "no kneel with 0:04 left against three timeouts");
    // whenever it kneels, the kneels run it out: no more points, the leader wins, the other team never snaps the ball,
    // every kneel and timeout legal (down, timeouts left, clock)
    const struct { int down; int tos; double clock; } cases[] = {{1, 0, 100}, {1, 1, 80}, {1, 2, 40}, {2, 0, 80}, {3, 0, 40}, {1, 3, 4}};
    int run = 0;
    for (const auto& cs : cases) {
      auto h = newGame(43 + static_cast<uint32_t>(run++));
      setScrim(*h, TeamKey::Home, 30, cs.down, 10, 4, cs.clock);
      h->score.home = 20;
      h->score.away = 17;
      h->timeouts.away = cs.tos;
      h->clockRunning = true;
      check(h->shouldKneel(), "no kneel at " + std::to_string(cs.down) + " down, " + std::to_string(cs.tos) + " timeouts, " + fmtClock(cs.clock));
      GameInvariants inv(*h);
      const size_t from = h->log.size();
      for (int k = 0; !h->isFinal() && k < 40; ++k) {
        h->simStep();
        inv.afterStep(*h);
      }
      clean(inv);
      bool theirs = false;
      for (size_t i = from; i < h->log.size(); ++i) {
        const PlayLog& l = h->log[i];
        if (l.poss == TeamKey::Away && l.desc.rfind("End of", 0) != 0 && l.desc.rfind("FINAL", 0) != 0 && l.desc.rfind("Timeout", 0) != 0) theirs = true;
      }
      check(h->isFinal() && h->score.home == 20 && h->score.away == 17 && said(*h, from, " kneels.") && !theirs,
            "kneeling from " + std::to_string(cs.down) + " down, " + std::to_string(cs.tos) + " timeouts, " + fmtClock(cs.clock) + " did not run it out: " +
                h->log.back().desc);
    }
  });

  t("rules: overtime - a punt run back for a touchdown is a score after both teams have had the ball (a live return)", [&] {
    // lead 0: the punting team has the first possession, tied. lead 3: the return team kicked a field goal on the first
    // possession and the punting team's second one ends in the punt
    for (int lead : {0, 3}) {
      int done = 0;
      for (uint32_t s = 1; s <= 60 && !done; ++s) {
        auto g = newGame(900 + s, 10, 20);
        const TeamKey pt = TeamKey::Home, rt = TeamKey::Away;  // pt punts, rt returns it
        setScrim(*g, pt, 35, 4, 9, 5, 400);
        g->score[pt] = 17;
        g->score[rt] = 17 + lead;
        g->otPossDone = lead ? 1 : 0;
        g->timeouts = PerTeam<int>{2, 2};
        GameInvariants inv(*g);
        g->punt(true);  // (a live return: the punt and the return are one action, logged by finishKickReturn)
        if (!g->pendingReturn) continue;
        std::vector<Player*> kickU = g->fgUnit(pt, true), recvU = g->fgUnit(rt, false);
        auto sim = g->kickReturnSim(recvU, kickU);
        sim->runToEnd();
        sim->result->td = Side::Off;  // (the return taken all the way: what the game does with it)
        sim->result->turnover = false;
        g->finishKickReturn(*sim);
        inv.afterStep(*g);
        done++;
        if (lead) {
          check(g->isFinal() && g->score[rt] == 26 && g->score[pt] == 17, "the return team led after both possessions and overtime went on");
        } else {
          check(!g->isFinal() && g->phase == GamePhase::Pat && g->otPossDone == 1, "after the return touchdown: not the try");
          g->extraPoint();
          inv.afterStep(*g);
          check(g->isFinal(), "a punt return touchdown in overtime and the punting team got the ball back");
        }
        clean(inv);
      }
      check(done, "no live punt return to test");
    }
  });

  // ---- adaptive play calling and the coach's suggestions (Sim/CallAdapt.h)
  t("adaptive calls: the defense answers a spammed concept (a pass and a run)", [&] {
    // a scripted offense calls one concept (each home team's first intermediate pass, then its first inside run, from 11
    // personnel) on its first ten 1st-and-10s a game. At each call of it: the defense's whole call distribution there by
    // its measured matchup with the concept (conceptMatchup: EPA a play given up against the concept's average; no draw,
    // so low noise), and what the play gained; calls 1-2 (nothing seen yet) against 6-10, with the lean on and off.
    // Thresholds (2026-11-25, seeds 2027/11/29/41/53/67/71/83): the matchup given up fell 0.0055-0.0080 (pass) and
    // 0.0050-0.0058 (run) from calls 1-2 to 6-10, and sat 0.0055-0.0082 / 0.0059-0.0069 under the lean off: want 0.003.
    // Yards are a guard only (80 games: +-0.6 yd a seed; answered - unanswered, calls 6-10, pass -1.15..+0.63, run
    // -0.69..+0.27). TAG_SPAM_SEED=<n>: another seed.
    const double keep = callTune().adapt;
    const uint32_t seed0 = std::getenv("TAG_SPAM_SEED") ? static_cast<uint32_t>(std::atoi(std::getenv("TAG_SPAM_SEED"))) : 2027u;
    struct Agg {
      double n[11] = {}, m[11] = {}, yn[11] = {}, yds[11] = {};
    };
    auto run = [&](double adapt, int cls) {
      callTune().adapt = adapt;
      Agg A;
      League L = createLeague(2027);  // (a league of its own: the injuries of the games before carry over)
      Rng rng(seed0);
      for (int gi = 0; gi < 80; gi++) {
        const int h = rng.intRange(0, 31);
        const int a = (h + 1 + rng.intRange(0, 30)) % 32;
        GameOptions o;
        o.seed = static_cast<uint32_t>(rng.intRange(1, 1000000000));
        Game g(*L[h], *L[a], o);
        const OffPlay* spam = nullptr;
        for (const OffPlay* p : offBookFor(*g.home).plays)
          if (offClass(*p) == cls && !p->conceptName.empty() && p->personnel == "11") {
            spam = p;
            break;
          }
        if (!spam) continue;
        int calls = 0;
        g.scriptOffense = [&A, &calls, spam](Game& gg) -> const OffPlay* {
          if (gg.poss != TeamKey::Home || gg.down != 1 || gg.toGo < 10 || gg.ballOn > 85 || calls >= 10) return nullptr;
          calls++;
          // the defense's whole call distribution against it here (its pool and weights, an Rng of its own: no game draw)
          std::vector<const DefCall*> pool;
          std::vector<double> w;
          Rng own(1);
          gg.cpuDefensePool(spam->formation, own, pool, w);
          double tw = 0, s = 0;
          for (size_t i = 0; i < pool.size(); i++) tw += w[i], s += w[i] * conceptMatchup(conceptKey(*spam), offClass(*spam), defFamily(*pool[i]));
          if (tw > 0) A.n[calls]++, A.m[calls] += s / tw;
          return spam;
        };
        g.onPlayResult = [&A, &calls, spam](const PlaySim& sim, const PlayResult& res) {
          if (sim.cfg.offPlay != spam || calls < 1) return;
          A.yn[calls]++;
          A.yds[calls] += res.yards;
        };
        g.simToEnd();
      }
      return A;
    };
    auto avg = [](const double* cnt, const double* v, int from, int to) {
      double n = 0, s = 0;
      for (int i = from; i <= to; i++) n += cnt[i], s += v[i];
      return n > 0 ? s / n : 0;
    };
    for (const int cls : {4, 0}) {
      const Agg off = run(0, cls), on = run(1, cls);
      const double mEarly = avg(on.n, on.m, 1, 2), mLate = avg(on.n, on.m, 6, 10), mOff = avg(off.n, off.m, 6, 10);
      const double yOn = avg(on.yn, on.yds, 6, 10), yOff = avg(off.yn, off.yds, 6, 10);
      std::printf("       %s spam: matchup given up calls 1-2 %+.4f, 6-10 %+.4f (lean off %+.4f); yd a play 1-5 %.2f -> 6-10 %.2f (lean off %.2f -> %.2f)\n",
                  offClassName(cls), mEarly, mLate, mOff, avg(on.yn, on.yds, 1, 5), yOn, avg(off.yn, off.yds, 1, 5), yOff);
      check(mLate < mEarly - 0.003, std::string(offClassName(cls)) + ": the calls against it by the sixth call take no more away than at the first: " + fx(mEarly, 4) + " -> " + fx(mLate, 4));
      check(mLate < mOff - 0.003, std::string(offClassName(cls)) + ": the calls against it take no more away than with the lean off: " + fx(mLate, 4) + " vs " + fx(mOff, 4));
      // (the yards a play over calls 6-10 move +-0.4 between run-game settings on this sample: the matchup checks above are
      // the mechanism; this one only catches an answer that makes the spam gain far more.
      // 2026-11-28, seeds 2027/11/29/41/53, answered - unanswered over calls 6-10: at 559dfca pass +0.87 -0.62 -0.12 -0.77
      // +0.29, run +0.43 -0.48 +0.66 -0.74 +0.19; with the hand release (round 3: run play code unchanged, the matchup
      // checks passing on every seed) pass +0.13 +0.85 +0.37 +0.04 -0.40, run +0.90 -0.42 -0.41 +0.54 +0.86. That is the
      // noise of a difference of two 80-game samples, so the guard sits past it at 1.2)
      check(yOn < yOff + 1.2, std::string(offClassName(cls)) + ": the answered spam gains far more than the unanswered: " + fx(yOn) + " vs " + fx(yOff));
    }
    callTune().adapt = keep;
  });
  t("adaptive calls: the league's play mix stays where it is calibrated", [&] {
    // CPU against CPU, the same games with the lean on and off: the run/pass mix, the blitz share, yards a play, points
    const double keep = callTune().adapt;
    struct Mix {
      double calls = 0, pass = 0, blitz = 0, yds = 0, yds2 = 0, pts = 0, pts2 = 0, games = 0;
      std::string first;
    };
    auto run = [&](double adapt) {
      callTune().adapt = adapt;
      Mix M;
      League L = createLeague(2027);  // (a league of its own: the injuries of the games before carry over)
      Rng rng(909);
      for (int gi = 0; gi < 80; gi++) {
        const int h = rng.intRange(0, 31);
        const int a = (h + 1 + rng.intRange(0, 30)) % 32;
        GameOptions o;
        o.seed = static_cast<uint32_t>(rng.intRange(1, 1000000000));
        Game g(*L[h], *L[a], o);
        g.onPlayResult = [&M](const PlaySim& sim, const PlayResult& res) {
          if (sim.cfg.offPlay->type == PlayType::Kneel || sim.cfg.offPlay->type == PlayType::Spike) return;
          M.calls++;
          M.pass += sim.cfg.offPlay->type != PlayType::Run ? 1 : 0;
          M.blitz += sim.cfg.defCall->rushers() >= 5 ? 1 : 0;
          M.yds += res.yards;
          M.yds2 += static_cast<double>(res.yards) * res.yards;
        };
        g.simToEnd();
        M.pts += g.score.home + g.score.away;
        M.pts2 += static_cast<double>(g.score.home) * g.score.home + static_cast<double>(g.score.away) * g.score.away;
        M.games += 2;
        if (gi == 0 && adapt > 0) {
          // (determinism with the lean on: the same seed plays the same game - each in a league of its own, as the
          // injuries of one game carry into the next)
          auto once = [h, a, &o] {
            League L2 = createLeague(2027);
            Game g2(*L2[h], *L2[a], o);
            g2.simToEnd();
            return std::to_string(g2.score.home) + "-" + std::to_string(g2.score.away) + "-" + std::to_string(g2.log.size());
          };
          const std::string r1 = once(), r2 = once();
          check(r1 == r2, "the same seed played a different game with the lean on: " + r1 + " vs " + r2);
        }
      }
      return M;
    };
    const Mix off = run(0), on = run(1);
    callTune().adapt = keep;
    const double pOff = 100 * off.pass / off.calls, pOn = 100 * on.pass / on.calls;
    const double bOff = 100 * off.blitz / off.calls, bOn = 100 * on.blitz / on.calls;
    const double yOff = off.yds / off.calls, yOn = on.yds / on.calls;
    const double ptOff = off.pts / off.games, ptOn = on.pts / on.games;
    std::printf("       lean off / on: pass calls %.1f / %.1f %%, 5+ rushers %.1f / %.1f %%, yds a play %.2f / %.2f, points %.1f / %.1f\n", pOff, pOn, bOff, bOn, yOff, yOn, ptOff, ptOn);
    check(std::fabs(pOn - pOff) <= 2.0, "pass calls moved " + fx(pOn - pOff, 1) + " points");
    check(std::fabs(bOn - bOff) <= 2.5, "blitz share moved " + fx(bOn - bOff, 1) + " points");
    // (the two runs part ways at the first call the lean changes, so yards a play differs by the games' own spread: the
    // bar is three standard errors of the difference, 0.25 at least - 2026-11-29: +0.29 with an error of 0.12, after
    // -0.16, -0.10 and -0.13 on earlier builds)
    const double se = std::sqrt((off.yds2 / off.calls - yOff * yOff) / off.calls + (on.yds2 / on.calls - yOn * yOn) / on.calls);
    std::printf("       yds a play: difference %.2f, its standard error %.3f\n", yOn - yOff, se);
    check(std::fabs(yOn - yOff) <= (std::max)(0.25, 3 * se), "yards a play moved " + fx(yOn - yOff) + " (standard error " + fx(se) + ")");
    // (points a team-game the same way, 2.0 at least: a team's points spread about 10.5 a game, so 160 team-games a side
    // put the difference's error near 1.2 and a flat 2.0 was under two of them - 2026-11-30: +2.5, the lean-off side
    // 19.3 against 22.4 on the build before with the same yards a play to 0.14)
    const double sePt = std::sqrt((off.pts2 / off.games - ptOff * ptOff) / off.games + (on.pts2 / on.games - ptOn * ptOn) / on.games);
    std::printf("       points: difference %.2f, its standard error %.3f\n", ptOn - ptOff, sePt);
    check(std::fabs(ptOn - ptOff) <= (std::max)(2.0, 3 * sePt), "points moved " + fx(ptOn - ptOff, 1) + " (standard error " + fx(sePt) + ")");
  });

  t("coach suggestions: from the book, explained, deterministic, the game's RNG untouched", [&] {
    GameOptions o;
    o.seed = 777;
    Game g(*league[5], *league[12], o);
    int states = 0, offN = 0, defN = 0;
    for (int step = 0; step < 400 && !g.isFinal(); step++) {
      if (g.phase == GamePhase::Scrimmage && g.down < 4) {
        const uint32_t before = g.rng.state();
        const std::vector<CallSuggestion> a = suggestOffense(g);
        const std::vector<CallSuggestion> b = suggestOffense(g);
        const std::string form = offBookFor(g.offense()).formations.empty() ? std::string() : offBookFor(g.offense()).formations[0];
        const std::vector<CallSuggestion> d = suggestDefense(g, form);
        const std::vector<std::string> read = coachRead(g, true, form);
        (void)read;
        check(g.rng.state() == before, "a suggestion drew the game's RNG");
        check(a.size() == b.size(), "suggestions not repeatable");
        check(!a.empty() && a.size() <= 3 && !d.empty() && d.size() <= 3, "suggestions: " + std::to_string(a.size()) + " off, " + std::to_string(d.size()) + " def");
        std::set<std::string> seen;
        for (size_t i = 0; i < a.size(); i++) {
          check(a[i].off == b[i].off && a[i].reason == b[i].reason, "suggestions not repeatable");
          check(a[i].off && offBookFor(g.offense()).has(a[i].off), "a suggestion not in the offense's book");
          check(!a[i].reason.empty() && a[i].reason.find("  -  ") != std::string::npos, "no reason: " + a[i].reason);
          check(seen.insert(conceptKey(*a[i].off)).second, "two suggestions of one concept: " + conceptKey(*a[i].off));
          check(i == 0 || a[i].weight <= a[i - 1].weight + 1e-12, "suggestions not ranked");
        }
        for (const CallSuggestion& s : d) check(s.def && defBookFor(g.defense()).has(s.def) && !s.reason.empty(), "a defensive suggestion not in the book or unexplained");
        states++;
        offN += static_cast<int>(a.size());
        defN += static_cast<int>(d.size());
        if (states == 40) std::printf("       e.g. %s: %s / %s\n", g.downText().c_str(), a[0].reason.c_str(), d[0].reason.c_str());
      }
      g.simStep();
    }
    check(states >= 40, "too few states: " + std::to_string(states));
    check(offN >= states * 2 && defN >= states * 2, "fewer than two suggestions a call on average");
  });

  registerLegacyTests();
  endgameTests(league);

  return runTests(argc, argv, league);
}
