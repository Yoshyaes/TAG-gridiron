// The endgame suite (included by SimTests.cpp, registered from its main): game states set by hand, each with the CPU
// decisions a coach could defend there, asserted through the Game's own API (fourthDownCall, goForTwo, shouldKneel,
// cpuOffense, tempo, the timeouts preSnap calls, the end-of-half kick simStep takes). This is where EA's CPU is reported
// to fail (punting 4th & 2 with the game on the line, punting in overtime while trailing, no hurry-up or spike when
// behind, timeouts at the wrong moment): a regression here is a coaching bug, not noise.
//
// Each group prints how many of its states passed and lists every one that did not, then fails if any did.
#pragma once

#include "TeamProfile.h"

namespace endgame {

struct State {
  int q = 4;
  double clock = 120;
  int m = 0;          // the offense's margin
  double ballOn = 50; // the offense's own frame (its goal at 0)
  int down = 1;
  double toGo = 10;
  int toOff = 3, toDef = 3;
  bool running = false;
  int otDone = 0;     // overtime: possessions already ended
};

inline std::unique_ptr<Game> make(TrackedLeague& league, uint32_t seed, const State& s) {
  GameOptions o;
  o.seed = seed;
  Weather calm;  // (no wind, no rain: a kicker's range is his own)
  o.weather = calm;
  auto g = std::make_unique<Game>(*league[0], *league[1], o);
  g->phase = GamePhase::Scrimmage;
  g->poss = TeamKey::Home;
  g->ballOn = s.ballOn;
  g->ballY = FIELD_W / 2;
  g->down = s.down;
  g->toGo = s.toGo;
  g->q = s.q;
  g->clock = s.clock;
  g->clockRunning = s.running;
  g->untimed = false;
  g->safetyKick = false;
  g->score.home = 24 + s.m;
  g->score.away = 24;
  g->timeouts.home = s.toOff;
  g->timeouts.away = s.toDef;
  g->otPossDone = s.otDone;
  // the two-minute warning already given where the clock is past it (a state set by hand starts after it)
  for (int k = 0; k < 8; k++) g->twoMin[k] = false;
  if ((s.q == 2 || s.q == 4) && s.clock <= 120) g->twoMin[s.q] = true;
  return g;
}

inline const char* callName(FourthDownCall c) { return c == FourthDownCall::Go ? "go" : c == FourthDownCall::Punt ? "punt" : "field goal"; }

struct Case {
  std::string name;
  State s;
  std::function<std::string(Game&)> judge;  // "" passed, else what the CPU did
};

inline std::function<std::string(Game&)> fourth(std::initializer_list<FourthDownCall> ok) {
  std::vector<FourthDownCall> v(ok);
  return [v](Game& g) {
    const FourthDownCall c = g.fourthDownCall();
    for (FourthDownCall a : v)
      if (a == c) return std::string();
    return std::string("called ") + callName(c);
  };
}

inline std::function<std::string(Game&)> two(bool want) {
  return [want](Game& g) {
    g.phase = GamePhase::Pat;
    const bool go = g.goForTwo();
    return go == want ? std::string() : std::string(go ? "went for two" : "kicked");
  };
}

inline std::function<std::string(Game&)> kneel(bool want) {
  return [want](Game& g) {
    const bool k = g.shouldKneel();
    return k == want ? std::string() : std::string(k ? "knelt" : "did not kneel");
  };
}

inline const char* tempoName(Tempo t) { return t == Tempo::Hurry ? "hurry" : t == Tempo::Milk ? "milk" : "normal"; }

inline std::function<std::string(Game&)> tempoIs(Tempo want) {
  return [want](Game& g) {
    const Tempo t = g.tempo();
    return t == want ? std::string() : std::string("tempo ") + tempoName(t);
  };
}

/** The CPU offense's call: "spike", "kneel", or "" for a real play (neither). */
inline std::function<std::string(Game&)> calls(const std::string& want) {
  return [want](Game& g) {
    const OffPlay* p = g.cpuOffense();
    const std::string id = p ? p->id : "";
    const std::string got = id == "spike" || id == "kneel" ? id : "";
    return got == want ? std::string() : "called " + (id.empty() ? std::string("nothing") : id);
  };
}

/** Who calls a timeout before the next snap (the clock running): "off", "def" or "". */
inline std::function<std::string(Game&)> timeoutBy(const std::string& want) {
  return [want](Game& g) {
    const int o0 = g.timeouts[g.poss], d0 = g.timeouts[other(g.poss)];
    g.preSnap();
    const std::string got = g.timeouts[g.poss] < o0 ? "off" : g.timeouts[other(g.poss)] < d0 ? "def" : "";
    return got == want ? std::string() : "timeout by " + (got.empty() ? std::string("nobody") : got);
  };
}

/** Seconds off a running clock before the next snap, inside [lo, hi] (no timeout in between). */
inline std::function<std::string(Game&)> runoff(double lo, double hi) {
  return [lo, hi](Game& g) {
    const double c0 = g.clock;
    g.preSnap();
    const double r = c0 - g.clock;
    return r >= lo - 1e-9 && r <= hi + 1e-9 ? std::string() : "ran off " + fx(r, 1) + " s";
  };
}

/** The offense kicks a field goal before the next snap (simStep, the clock stopped), or does not. */
inline std::function<std::string(Game&)> kicksNow(bool want) {
  return [want](Game& g) {
    const size_t from = g.log.size();
    g.simStep();
    bool fg = false;
    for (size_t i = from; i < g.log.size(); ++i) fg = fg || g.log[i].desc.find("field goal") != std::string::npos;
    return fg == want ? std::string() : std::string(fg ? "kicked a field goal" : "did not kick: " + (g.log.empty() ? std::string() : g.log.back().desc));
  };
}

inline std::function<std::string(Game&)> passProb(double lo, double hi) {
  return [lo, hi](Game& g) {
    const double p = g.cpuPassProb();
    return p >= lo && p <= hi ? std::string() : "pass chance " + fx(p, 2);
  };
}

inline State st(int q, double clock, int m, double ballOn, int down, double toGo, int toOff = 3, int toDef = 3, bool running = false, int otDone = 0) {
  State s;
  s.q = q, s.clock = clock, s.m = m, s.ballOn = ballOn, s.down = down, s.toGo = toGo, s.toOff = toOff, s.toDef = toDef, s.running = running, s.otDone = otDone;
  return s;
}

/** Runs one group of states; prints the count and every miss; throws if any missed. */
inline void runGroup(TrackedLeague& league, const char* group, const std::vector<Case>& cases) {
  int pass = 0;
  std::string first;
  uint32_t seed = 9100;
  for (const Case& c : cases) {
    auto g = make(league, seed++, c.s);
    const std::string why = c.judge(*g);
    if (why.empty()) {
      pass++;
      continue;
    }
    std::printf("       MISS %s: %s\n", c.name.c_str(), why.c_str());
    if (first.empty()) first = c.name + ": " + why;
  }
  std::printf("       (%s: %d of %zu states as a coach would)\n", group, pass, cases.size());
  check(pass == static_cast<int>(cases.size()), std::to_string(cases.size() - pass) + " missed, first: " + first);
}

}  // namespace endgame

inline void endgameTests(TrackedLeague& league) {
  using namespace endgame;
  const FourthDownCall Go = FourthDownCall::Go, Punt = FourthDownCall::Punt, Fg = FourthDownCall::Fg;

  t("endgame: fourth downs (must-go, kick to tie or win, punt when ahead, overtime)", [&] {
    std::vector<Case> c = {
        {"4th & 2 at their 40, down 4, 1:50", st(4, 110, -4, 60, 4, 2, 2, 3), fourth({Go})},
        {"4th & 5 at own 30, down 4, 1:30, no timeouts", st(4, 90, -4, 30, 4, 5, 0, 3), fourth({Go})},
        {"4th & 10 at own 25, down 7, 1:00", st(4, 60, -7, 25, 4, 10, 1, 3), fourth({Go})},
        {"4th & 6 at own 40, down 14, 4:00", st(4, 240, -14, 40, 4, 6, 3, 3), fourth({Go})},
        {"4th & 3 at their 35, down 4, 3:00", st(4, 180, -4, 65, 4, 3, 3, 3), fourth({Go})},
        {"4th & goal at the 1, down 4, 0:20", st(4, 20, -4, 99, 4, 1, 1, 3), fourth({Go})},
        {"4th & 1 at their 30, down 3, 0:30", st(4, 30, -3, 70, 4, 1, 0, 3), fourth({Fg})},
        {"4th & 3 at their 20, down 2, 0:05", st(4, 5, -2, 80, 4, 3, 0, 3), fourth({Fg})},
        {"4th & goal at the 2, down 3, 0:03 (the tie, or the win: the sim's own tries from the 2 make it 64 %)", st(4, 3, -3, 98, 4, 2, 0, 3), fourth({Fg, Go})},
        {"4th & 8 at own 20, up 10, 8:00", st(4, 480, 10, 20, 4, 8), fourth({Punt})},
        {"4th & 10 at own 30, up 3, 0:40", st(4, 40, 3, 30, 4, 10, 3, 0), fourth({Punt})},
        {"4th & 15 at own 10, 1st quarter", st(1, 600, 0, 10, 4, 15), fourth({Punt})},
        {"4th & 3 at their 25, 1st quarter (no punt)", st(1, 600, 0, 75, 4, 3), fourth({Fg, Go})},
        {"4th & 6 at their 33, down 2, 3:00 (no punt)", st(4, 180, -2, 67, 4, 6), fourth({Fg, Go})},
        {"4th & 5 at their 30, end of the half 0:05", st(2, 5, 0, 70, 4, 5, 0, 3), fourth({Fg})},
        {"overtime, 2nd possession, 4th & 6 at own 40, down 3", st(5, 360, -3, 40, 4, 6, 2, 2, false, 1), fourth({Go})},
        {"overtime, 2nd possession, 4th & 3 at own 45, down 7", st(5, 300, -7, 45, 4, 3, 2, 2, false, 1), fourth({Go})},
        {"overtime, 2nd possession, 4th & 6 at their 25, down 3", st(5, 300, -3, 75, 4, 6, 2, 2, false, 1), fourth({Fg, Go})},
        {"down 21, 4th & 4 at own 40, 5:00", st(4, 300, -21, 40, 4, 4), fourth({Go})},
    };
    runGroup(league, "fourth downs", c);
  });

  t("endgame: two-point tries by the score after the touchdown", [&] {
    std::vector<Case> c = {
        {"down 2 after a late touchdown (was down 8)", st(4, 200, -2, 85, 1, 10), two(true)},
        {"down 5 after a late touchdown", st(4, 200, -5, 85, 1, 10), two(true)},
        {"down 10 after a late touchdown", st(4, 200, -10, 85, 1, 10), two(true)},
        {"up 5 after a late touchdown", st(4, 300, 5, 85, 1, 10), two(true)},
        {"up 1 after a late touchdown (was down 5)", st(4, 300, 1, 85, 1, 10), two(true)},
        {"tied after a late touchdown (was down 6)", st(4, 300, 0, 85, 1, 10), two(false)},
        {"up 6 after a late touchdown (was tied)", st(4, 300, 6, 85, 1, 10), two(false)},
        {"down 1 after a touchdown, 5:00 left (was down 7)", st(4, 300, -1, 85, 1, 10), two(false)},
        {"down 7 after a touchdown, 5:00 left (was down 13)", st(4, 300, -7, 85, 1, 10), two(false)},
        {"overtime, up 6 after the first possession's touchdown", st(5, 400, 6, 85, 1, 10), two(false)},
    };
    runGroup(league, "two-point", c);
    // early on it is the kick nearly always
    int go = 0;
    for (uint32_t s = 0; s < 200; s++) {
      auto g = make(league, 9300 + s, st(1, 600, 6, 85, 1, 10));
      g->phase = GamePhase::Pat;
      go += g->goForTwo();
    }
    std::printf("       (1st quarter, up 6: went for two %d of 200)\n", go);
    check(go <= 30, "went for two in the 1st quarter " + std::to_string(go) + " of 200 times");
  });

  t("endgame: kneels (to win, never when the clock can be stopped on them, never behind)", [&] {
    std::vector<Case> c = {
        {"up 3, 1:30, 1st down, they have no timeouts", st(4, 90, 3, 40, 1, 10, 3, 0, true), kneel(true)},
        {"up 3, 1:30, 1st down, they have three timeouts", st(4, 90, 3, 40, 1, 10, 3, 3, true), kneel(false)},
        {"up 1, 5:00, 1st down", st(4, 300, 1, 40, 1, 10, 3, 0, true), kneel(false)},
        {"down 3, 0:30", st(4, 30, -3, 40, 1, 10, 0, 0, true), kneel(false)},
        {"tied, 0:20, 1st down in the 4th", st(4, 20, 0, 40, 1, 10, 0, 0, true), kneel(false)},
        {"up 7, end of the half 0:20 at own 20", st(2, 20, 7, 20, 1, 10, 3, 3, true), kneel(true)},
        {"up 3, 2:02 before the warning, 1st down, they have no timeouts (the warning stops it)", st(4, 122, 3, 40, 1, 10, 3, 0, true), kneel(false)},
        {"up 3, 1:58 after the warning, 1st down, they have no timeouts", st(4, 118, 3, 40, 1, 10, 3, 0, true), kneel(true)},
        {"up 8, 0:30, 2nd down, they have one timeout", st(4, 30, 8, 40, 2, 10, 3, 1, true), kneel(true)},
        {"kneel called: up 3, 1:30, they have no timeouts", st(4, 90, 3, 40, 1, 10, 3, 0, true), calls("kneel")},
    };
    runGroup(league, "kneels", c);
  });

  t("endgame: the clock (hurry-up, spikes, timeouts, running it with the lead)", [&] {
    std::vector<Case> c = {
        {"down 4, 1:10, no timeouts: hurry-up", st(4, 70, -4, 30, 1, 10, 0, 3, true), tempoIs(Tempo::Hurry)},
        {"down 4, 1:10, no timeouts: the snap comes quickly", st(4, 70, -4, 30, 1, 10, 0, 3, true), runoff(0, 18)},
        {"down 4, 1:10, no timeouts: throws", st(4, 70, -4, 30, 1, 10, 0, 3, true), passProb(0.75, 1)},
        {"down 4, 0:25, no timeouts, 2nd down, clock running: spike", st(4, 25, -4, 60, 2, 10, 0, 3, true), calls("spike")},
        {"down 4, 0:25, no timeouts, 2nd down, clock running: the spike comes quickly (added with the fix)", st(4, 25, -4, 60, 2, 10, 0, 3, true), runoff(5, 9)},
        {"down 4, 0:25, one timeout, clock running: timeout", st(4, 25, -4, 60, 2, 10, 1, 3, true), timeoutBy("off")},
        {"up 7, 5:00: runs the clock", st(4, 300, 7, 40, 1, 10, 3, 3, true), tempoIs(Tempo::Milk)},
        {"up 7, 5:00: uses the play clock", st(4, 300, 7, 40, 1, 10, 3, 3, true), runoff(35, 40)},
        {"up 3, 3:00, 1st & 10: runs it", st(4, 180, 3, 40, 1, 10, 3, 3, true), passProb(0, 0.4)},
        {"up 3, 1:45, they trail with two timeouts: their timeout", st(4, 105, 3, 40, 2, 7, 3, 2, true), timeoutBy("def")},
        {"up 21, 1:30: they do not waste timeouts", st(4, 90, 21, 40, 2, 7, 3, 3, true), timeoutBy("")},
        {"down 3, 1:45: the leading defense calls no timeout", st(4, 105, -3, 40, 2, 7, 0, 3, true), timeoutBy("")},
        {"down 21, 1:30, 4th down coming: no timeout by the offense", st(4, 90, -21, 40, 3, 7, 3, 3, true), runoff(5, 18)},
    };
    runGroup(league, "clock", c);
  });

  t("endgame: the end of a half (timeouts to set up the kick, the kick on an earlier down)", [&] {
    std::vector<Case> c = {
        {"half, 0:40 at their 35, tied, two timeouts, clock running: timeout", st(2, 40, 0, 65, 2, 6, 2, 3, true), timeoutBy("off")},
        {"half, 0:15 at their 20, 2nd down, one timeout, clock running: timeout", st(2, 15, 0, 80, 2, 6, 1, 3, true), timeoutBy("off")},
        {"half, 0:15 at their 20, 2nd down, no timeouts, clock running: spike", st(2, 15, 0, 80, 2, 6, 0, 3, true), calls("spike")},
        {"half, 0:04 at their 25, 1st down: kicks now", st(2, 4, 0, 75, 1, 10, 0, 3), kicksNow(true)},
        {"half, 0:04 at their 25, down 10: kicks now, any points count (added with the fix)", st(2, 4, -10, 75, 1, 10, 0, 3), kicksNow(true)},
        {"half, 0:12 at their 20, 3rd down, clock stopped, no timeouts: kicks now", st(2, 12, 0, 80, 3, 6, 0, 3), kicksNow(true)},
        {"4th qtr, tied, 0:14 at their 25, 3rd down, clock stopped, no timeouts: kicks now", st(4, 14, 0, 75, 3, 6, 0, 3), kicksNow(true)},
        {"4th qtr, down 2, 0:04 at their 25, 2nd down: kicks now", st(4, 4, -2, 75, 2, 6, 0, 3), kicksNow(true)},
        {"4th qtr, down 10, 0:03 at their 30, 2nd down: no kick", st(4, 3, -10, 70, 2, 6, 0, 3), kicksNow(false)},
        {"4th qtr, tied, 0:40 at their 30, 1st down, timeouts left: plays on", st(4, 40, 0, 70, 1, 10, 2, 3), kicksNow(false)},
    };
    runGroup(league, "end of half", c);
  });

  // ---- team identity (Sim/TeamProfile.cpp): every team has its archetypes, they differ the way their names say, and
  // over the league each offset is zero (a multiplier one by its log), so the league's mix stays calibrated
  t("team profiles: archetypes per team, neutral over the league", [&] {
    double pass[kSitN] = {}, pace = 0, p11 = 0, shot = 0, pa = 0, press[kSitN] = {}, fam[kFamN] = {};
    int n = 0;
    double airRaid = -9, powerRun = 9, pressure = 0, tampa = 9;
    for (const auto& tm : league) {
      const TeamProfile pr = teamProfile(*tm);
      check(std::string(pr.offArch).size() > 0 && std::string(pr.defArch).size() > 0, "every team has an offensive and a defensive archetype");
      n++;
      pace += pr.pace, p11 += std::log(pr.pers11), shot += std::log(pr.shot), pa += std::log(pr.pa);
      for (int s = 0; s < kSitN; s++) pass[s] += pr.passSit[s], press[s] += std::log(pr.pressSit[s]);
      for (int f = 0; f < kFamN; f++) fam[f] += std::log(pr.fam[f]);
      if (std::string(pr.offArch) == "Air Raid") airRaid = pr.passSit[0];
      if (std::string(pr.offArch) == "Power Run") powerRun = pr.passSit[0];
      if (std::string(pr.defArch) == "3-4 Pressure") pressure = pr.pressSit[kSitN - 1];
      if (std::string(pr.defArch) == "Tampa 2") tampa = pr.pressSit[kSitN - 1];
    }
    double worst = std::fabs(pace / n) + std::fabs(p11 / n) + std::fabs(shot / n) + std::fabs(pa / n);
    for (int s = 0; s < kSitN; s++) worst = (std::max)(worst, std::fabs(pass[s] / n) + std::fabs(press[s] / n));
    for (int f = 0; f < kFamN; f++) worst = (std::max)(worst, std::fabs(fam[f] / n));
    std::printf("  %d teams; largest league mean offset %.2e; 1st-down pass offset Air Raid %+.3f, Power Run %+.3f; 3rd & long pressure x 3-4 Pressure %.2f, Tampa 2 %.2f\n",
                n, worst, airRaid, powerRun, pressure, tampa);
    check(worst < 1e-9, "each profile offset averages to zero over the league");
    check(airRaid > powerRun, "the Air Raid throws more on 1st down than Power Run");
    check(pressure > tampa, "the 3-4 Pressure brings more on 3rd & long than Tampa 2");
  });

  // ---- difficulty (Sim/Difficulty.h): Pro is neutral, the level acts only on the CPU against a human, and only through
  // the calls, the adaptation, the CPU quarterback's reads and the human's tackle window (no rating is read or written)
  t("difficulty: Pro is the game as it was, levels act only on the CPU against a human", [&] {
    check(skillFx(Skill::Pro).neutral(), "Pro: every factor 1");
    check(!skillFx(Skill::Rookie).neutral() && !skillFx(Skill::Legend).neutral(), "Rookie and Legend change something");
    check(skillFx(Skill::Rookie).cpuRead > 1 && skillFx(Skill::Legend).cpuRead < 1, "the CPU QB reads slower on Rookie, quicker on Legend");
    check(skillFx(Skill::Rookie).humanFreeze < 1 && skillFx(Skill::Legend).humanFreeze > 1, "the player's tackle window: longer on Rookie, shorter on Legend");
    for (int v = 0; v < kSkillN; v++) check(std::string(skillBlurb(skillFromInt(v))).find("Ratings never change") == 0, "each level's text says ratings never change");
    auto mk = [&](std::optional<TeamKey> user, std::optional<Skill> sk) {
      GameOptions o;
      o.seed = 4242;
      o.userTeam = user;
      o.skill = sk;
      auto g = std::make_unique<Game>(*league[0], *league[1], o);
      g->phase = GamePhase::Scrimmage, g->poss = TeamKey::Home, g->ballOn = 40, g->down = 3, g->toGo = 6, g->q = 2, g->clock = 600;
      return g;
    };
    check(mk(std::nullopt, Skill::Legend)->cpuFx(TeamKey::Home).neutral(), "no human in the game: no level");
    check(mk(TeamKey::Away, Skill::Legend)->cpuFx(TeamKey::Away).neutral(), "the human's own team: no level");
    check(!mk(TeamKey::Away, Skill::Legend)->cpuFx(TeamKey::Home).neutral(), "the CPU against a human: the level");
    // the CPU's pool weights: Pro is bit for bit the game without a level; Rookie flattens them, Legend sharpens them
    auto weights = [&](std::optional<Skill> sk) {
      auto g = mk(TeamKey::Away, sk);
      std::vector<const OffPlay*> pool;
      std::vector<double> w;
      g->cpuOffensePool(true, pool, w);
      return w;
    };
    const std::vector<double> w0 = weights(std::nullopt), wp = weights(Skill::Pro), wr = weights(Skill::Rookie), wl = weights(Skill::Legend);
    auto spread = [](const std::vector<double>& w) {
      double lo = 1e18, hi = 0;
      for (double x : w) if (x > 0) lo = (std::min)(lo, x), hi = (std::max)(hi, x);
      return hi / lo;
    };
    std::printf("  CPU pass pool: %zu plays; best / worst weight Rookie %.1f, Pro %.1f, Legend %.1f\n", w0.size(), spread(wr), spread(wp), spread(wl));
    check(w0 == wp, "Pro: the CPU's weights are the game's without a level, bit for bit");
    check(spread(wr) < spread(wp) && spread(wl) > spread(wp), "Rookie flattens the CPU's calls, Legend sharpens them");
    // the play: the CPU quarterback's reads only when the CPU has the ball against a human
    PlayConfig cfg;
    auto g = mk(TeamKey::Away, Skill::Rookie);
    cfg.userSide = Side::Def;
    g->skillPlay(cfg);
    check(cfg.cpuReadK == skillFx(Skill::Rookie).cpuRead && cfg.humanFreezeK == skillFx(Skill::Rookie).humanFreeze, "a CPU offense on Rookie: slower reads, the longer window");
    PlayConfig cfg2;
    cfg2.userSide = Side::Off;
    g->skillPlay(cfg2);
    check(cfg2.cpuReadK == 1, "the human's own quarterback reads as always");
    PlayConfig cfg3;
    mk(std::nullopt, Skill::Legend)->skillPlay(cfg3);
    check(cfg3.cpuReadK == 1 && cfg3.humanFreezeK == 1, "no human: the play as always");
  });
}
