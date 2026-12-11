// Measures the win-probability model's inputs from the sim itself, headless (Sim/WinProb.h), and writes them as C++ for
// Sim/WinProbData.inl. CPU against CPU, the fourth-down calls of the old chart (Tune::wpCall 0: the inputs must not
// depend on the model they feed).
//   WinProbGen --part drives  [--games 300]  full games: how drives end from each start, by tempo; kickoff starts
//   WinProbGen --part late0 | late1 [--reps 60]   4th-quarter drives with the clock short, behind by 2 / by 4
//   WinProbGen --part plays   [--play-reps 150]  4th-down plays by distance and zone, punts, extra points, two-point tries
//   WinProbGen --part all ...                 every part in this one process
//   --out <file>  where the part's C++ goes (default: stdout)
// Each part is deterministic (its own seeds), so the parts can run as separate processes and be joined:
//   (header) + drives + late0 + late1 + plays -> Sim/WinProbData.inl (Tools/Realism/winprob_gen.ps1 does it)
#include <cmath>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

#include "Game.h"
#include "League.h"
#include "WinProb.h"

using namespace tag;
using namespace tag::wpgrid;

namespace {

std::string out;
void emit(const char* fmt, ...) {
  char buf[4096];
  va_list ap;
  va_start(ap, fmt);
  std::vsnprintf(buf, sizeof buf, fmt, ap);
  va_end(ap);
  out += buf;
}

double secsLeft(const Game& g) { return g.q >= 5 ? g.clock : (4 - g.q) * g.quarterLen + g.clock; }

int tempoIdx(Tempo t) { return t == Tempo::Hurry ? 1 : t == Tempo::Milk ? 2 : 0; }

int xBucket(double x) { return (std::max)(0, (std::min)(kX - 1, static_cast<int>(x / 10))); }

void setState(Game& g, int q, double clock, int m, double ballOn, int down, double toGo, int toOff, int toDef) {
  g.phase = GamePhase::Scrimmage;
  g.poss = TeamKey::Home;
  g.ballOn = ballOn;
  g.ballY = FIELD_W / 2;
  g.down = down;
  g.toGo = toGo;
  g.q = q;
  g.clock = clock;
  g.clockRunning = false;
  g.untimed = false;
  g.safetyKick = false;
  g.score.home = 21 + m;
  g.score.away = 21;
  g.timeouts.home = toOff;
  g.timeouts.away = toDef;
  for (bool& w : g.twoMin) w = false;
  if ((q == 2 || q == 4) && clock <= 120) g.twoMin[q] = true;
}

// ---------------------------------------------------------------- full games: drives
void partDrives(League& L, int games) {
  struct Acc {
    double n = 0, td = 0, fg = 0, opp = 0, secs = 0;
    double y[kX] = {};
  };
  Acc acc[kTempoN][kX];
  double koN = 0, koY = 0;
  Rng pick(9001);
  for (int gi = 0; gi < games; gi++) {
    const int h = pick.intRange(0, 31);
    const int a = (h + 1 + pick.intRange(0, 30)) % 32;
    GameOptions o;
    o.seed = 50000u + static_cast<uint32_t>(gi) * 7u;
    Game g(*L[h], *L[a], o);
    struct Open {
      bool on = false;
      TeamKey poss = TeamKey::Home;
      int xb = 0, tp = 0, own0 = 0, opp0 = 0, q0 = 1;
      double t0 = 0;
    } d;
    auto close = [&](int what, double y) {  // 0 none (y: their start), 1 td, 2 fg, 3 their td, -1 drop it
      if (!d.on) return;
      d.on = false;
      if (what < 0) return;
      Acc& A = acc[d.tp][d.xb];
      A.n++;
      A.secs += d.t0 - secsLeft(g);
      if (what == 1) A.td++;
      if (what == 2) A.fg++;
      if (what == 3) A.opp++;
      if (what == 0) A.y[xBucket(y)]++;
    };
    for (int n = 0; !g.isFinal() && n < 3000; n++) {
      if (g.phase == GamePhase::Scrimmage && (!d.on || d.poss != g.poss)) {
        if (d.on) close(0, g.ballOn);
        if (g.q <= 4) {
          d.on = true;
          d.poss = g.poss;
          d.xb = xBucket(g.ballOn);
          d.tp = tempoIdx(g.tempo());
          d.own0 = g.score[g.poss];
          d.opp0 = g.score[other(g.poss)];
          d.q0 = g.q;
          d.t0 = secsLeft(g);
        }
      }
      const bool kick = g.phase == GamePhase::Kickoff;
      const int qBefore = g.q;
      g.simStep();
      if (kick && g.phase == GamePhase::Scrimmage && qBefore <= 3 && g.log.back().desc.find("onside") == std::string::npos) {
        koN++;
        koY += g.ballOn;
      }
      if (!d.on) continue;
      const int own = g.score[d.poss] - d.own0, opp = g.score[other(d.poss)] - d.opp0;
      if (own >= 6) close(1, 0);
      else if (own == 3) close(2, 0);
      else if (opp >= 6) close(3, 0);
      else if (own != 0 || opp != 0) close(-1, 0);  // (a safety)
      else if (g.q != qBefore && (qBefore == 2 || qBefore >= 4)) close(-1, 0);  // (the half ran out on it)
      else if (g.isFinal()) close(-1, 0);
    }
  }
  emit("// full games: %d (drives by tempo at the first snap - normal, hurry, milk - and 10-yard start)\n", games);
  emit("const double kDrive[%d][%d][%d] = {\n", kTempoN, kX, kDriveCols);
  for (int tp = 0; tp < kTempoN; tp++) {
    emit("  {\n");
    for (int j = 0; j < kX; j++) {
      const Acc& A = acc[tp][j];
      const double n = (std::max)(1.0, A.n);
      double ny = 0;
      for (double v : A.y) ny += v;
      emit("    {%.0f, %.4f, %.4f, %.4f, %.1f", A.n, A.td / n, A.fg / n, A.opp / n, A.secs / n);
      for (int k = 0; k < kX; k++) emit(", %.4f", ny > 0 ? A.y[k] / ny : 0.0);
      emit("},\n");
    }
    emit("  },\n");
  }
  emit("};\n");
  emit("const double kKickoffY = %.2f;  // (%.0f kickoffs)\n", koN > 0 ? koY / koN : 25.0, koN);
}

// ---------------------------------------------------------------- late drives
void partLate(League& L, int need, int reps) {
  emit("// 4th-quarter drives, behind by %d: %d a cell\n", need ? 4 : 2, reps);
  if (need == 0) emit("const double kLate[%d][%d][%d][%d][%d] = {\n", kLateNeedN, kLateToN, kLateTN, kLateXN, kLateCols);
  emit("  {\n");
  Rng pick(7100u + static_cast<uint32_t>(need));
  uint32_t seed = 70000u + static_cast<uint32_t>(need) * 100000u;
  for (int to = 0; to < kLateToN; to++) {
    emit("    {\n");
    for (int ti = 0; ti < kLateTN; ti++) {
      emit("      {");
      for (int xi = 0; xi < kLateXN; xi++) {
        double n = 0, td = 0, fg = 0, secs = 0, used = 0, yN = 0, y = 0;
        for (int r = 0; r < reps; r++) {
          const int h = pick.intRange(0, 31);
          const int a = (h + 1 + pick.intRange(0, 30)) % 32;
          GameOptions o;
          o.seed = seed++;
          Game g(*L[h], *L[a], o);
          const int toOff = to ? 3 : 0;
          setState(g, 4, kLateT[ti], need ? -4 : -2, kLateX[xi], 1, 10, toOff, 3);
          const int own0 = g.score.home, opp0 = g.score.away;
          const double t0 = g.clock;
          int outcome = 0;
          for (int k = 0; k < 200 && !g.isFinal(); k++) {
            g.simStep();
            if (g.score.home - own0 >= 6) { outcome = 1; break; }
            if (g.score.home - own0 == 3) { outcome = 2; break; }
            if (g.score.away != opp0 || g.score.home != own0) { outcome = 0; break; }
            if (g.q != 4) break;
            if (g.phase == GamePhase::Scrimmage && g.poss != TeamKey::Home) {
              yN++;
              y += g.ballOn;
              break;
            }
          }
          n++;
          td += outcome == 1;
          fg += outcome == 2;
          secs += g.q == 4 ? t0 - g.clock : t0;
          used += toOff - g.timeouts.home;
        }
        emit("{%.0f, %.4f, %.4f, %.1f, %.3f, %.1f}%s", n, td / n, fg / n, secs / n, used / n, yN > 0 ? y / yN : 100 - kLateX[xi],
             xi + 1 < kLateXN ? ", " : "");
      }
      emit("},  // %.0f s left\n", kLateT[ti]);
    }
    emit("    },\n");
  }
  emit("  },\n");
  if (need == 1) emit("};\n");
}

// ---------------------------------------------------------------- single plays: 4th downs, punts, tries
void partPlays(League& L, int reps) {
  Rng pick(7300);
  uint32_t seed = 300000u;
  auto teams = [&](GameOptions& o) {
    o.seed = seed++;
    const int h = pick.intRange(0, 31);
    const int a = (h + 1 + pick.intRange(0, 30)) % 32;
    return std::make_pair(h, a);
  };
  emit("// 4th-down plays (q2 10:00, tied): %d a cell; zones the 30, the 55, the 75, goal to go\n", reps);
  emit("const double kConv[%d][%d][%d] = {\n", kConvZoneN, kConvGoN, kConvCols);
  for (int z = 0; z < kConvZoneN; z++) {
    emit("  {");
    for (int gi = 0; gi < kConvGoN; gi++) {
      const double go = kConvGo[gi];
      const double x = z == 3 ? 100 - go : kConvZoneX[z];
      double n = 0, conv = 0, td = 0, past = 0, failN = 0, failAt = 0, secs = 0;
      for (int r = 0, tries = 0; r < reps && tries < reps * 3; tries++) {
        GameOptions o;
        const auto ha = teams(o);
        Game g(*L[ha.first], *L[ha.second], o);
        setState(g, 2, 600, 0, x, 4, go, 3, 3);
        const OffPlay* op = g.cpuOffense();
        const DefCall* dc = g.cpuDefense(*op);
        auto sim = g.makePlay(*op, *dc);
        sim->runToEnd();
        g.finishPlay(*sim);
        const bool scored = g.score.home - 21 >= 6;
        if (!scored && g.poss == TeamKey::Home && g.down == 4) continue;  // (a flag, the down again: not a sample)
        r++;
        n++;
        secs += 600 - g.clock;
        if (scored) {
          conv++, td++;
        } else if (g.poss == TeamKey::Home && g.down == 1) {
          conv++;
          past += g.ballOn - (x + go);
        } else {
          failN++;
          failAt += g.poss == TeamKey::Home ? g.ballOn : 100 - g.ballOn;
        }
      }
      n = (std::max)(1.0, n);
      emit("{%.0f, %.4f, %.4f, %.2f, %.2f, %.2f}%s", n, conv / n, td / n, conv - td > 0 ? past / (conv - td) : 0.0,
           failN > 0 ? failAt / failN : x, secs / n, gi + 1 < kConvGoN ? ", " : "");
    }
    emit("},\n");
  }
  emit("};\n");
  emit("const double kPunt[%d][%d] = {", kPuntN, kPuntCols);
  for (int i = 0; i < kPuntN; i++) {
    double n = 0, y = 0, secs = 0;
    for (int r = 0; r < reps; r++) {
      GameOptions o;
      const auto ha = teams(o);
      Game g(*L[ha.first], *L[ha.second], o);
      setState(g, 2, 600, 0, kPuntX[i], 4, 10, 3, 3);
      g.punt(false);
      n++;
      secs += 600 - g.clock;
      if (g.score.away != 21) y += 97;  // (run back for a touchdown: as good as their ball at our 3)
      else if (g.poss == TeamKey::Away) y += g.ballOn;
      else y += 100 - g.ballOn;  // (muffed, the kicking team's ball: their start, in their frame, is where it is)
    }
    emit("{%.0f, %.2f, %.2f}%s", n, y / n, secs / n, i + 1 < kPuntN ? ", " : "");
  }
  emit("};\n");
  double xpN = 0, xpG = 0, twoN = 0, twoG = 0;
  for (int r = 0; r < reps * 4; r++) {
    GameOptions o;
    const auto ha = teams(o);
    Game g(*L[ha.first], *L[ha.second], o);
    setState(g, 2, 600, 0, 85, 1, 10, 3, 3);
    g.phase = GamePhase::Pat;
    if (r % 2 == 0) {
      g.extraPoint();
      xpN++;
      xpG += g.score.home - 21 == 1;
    } else {
      const OffPlay* op = g.cpuTwoPointPlay();
      const DefCall* dc = g.cpuDefense(*op);
      auto sim = g.twoPointSim(*op, *dc);
      sim->runToEnd();
      g.finishTwoPoint(*sim);
      twoN++;
      twoG += g.score.home - 21 == 2;
    }
  }
  emit("const double kXp = %.4f;   // (%.0f kicks)\n", xpG / xpN, xpN);
  emit("const double kTwo = %.4f;  // (%.0f tries)\n", twoG / twoN, twoN);
}

}  // namespace

int main(int argc, char** argv) {
  std::string part = "all", outPath;
  int games = 300, reps = 60, playReps = 150;
  for (int i = 1; i < argc; i++) {
    const std::string a = argv[i];
    const bool more = i + 1 < argc;
    if (a == "--part" && more) part = argv[++i];
    else if (a == "--games" && more) games = std::atoi(argv[++i]);
    else if (a == "--reps" && more) reps = std::atoi(argv[++i]);
    else if (a == "--play-reps" && more) playReps = std::atoi(argv[++i]);
    else if (a == "--out" && more) outPath = argv[++i];
    else return std::fprintf(stderr, "usage: WinProbGen --part drives|late0|late1|plays|all [--games n] [--reps n] [--out file]\n"), 2;
  }
  setTune("wpCall", 0);  // (the old chart: the inputs must not depend on the model)
  League L = createLeague(2027);
  if (part == "drives" || part == "all") partDrives(L, games);
  if (part == "late0" || part == "all") partLate(L, 0, reps);
  if (part == "late1" || part == "all") partLate(L, 1, reps);
  if (part == "plays" || part == "all") partPlays(L, playReps);
  if (outPath.empty()) {
    std::fputs(out.c_str(), stdout);
  } else {
    FILE* f = std::fopen(outPath.c_str(), "wb");
    if (!f) return std::fprintf(stderr, "cannot write %s\n", outPath.c_str()), 1;
    std::fputs(out.c_str(), f);
    std::fclose(f);
  }
  return 0;
}
