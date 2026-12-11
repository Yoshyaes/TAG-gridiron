// Proof that the sim does not have the long-running faults of the big commercial football games, and keeps not having
// them (Research/EAGameplay/08, differentiators D3, D4, D5). Built by build_calibrate.bat; run by Tools/QA/gate.ps1.
//
//   build\SimProof.exe [--only text]         the legacy list (SimTestsLegacy.h): pass / XFAIL (a known finding) / XPASS /
//                                            FAIL table; exit 1 on a FAIL (an XFAIL does not fail it); --only: the tests
//                                            whose names contain the text
//   build\SimProof.exe --ratings [--reps N] [--levels 3|10] [--out file] [--no-write]
//                                            outcome by rating level for every rating that should decide something, each
//                                            judged monotonic within noise; writes Tools/Realism/ratings_proof.md (exit 1 if a
//                                            table is out of order)
//   build\SimProof.exe --chase [--reps N] [--out file] [--no-write]
//                                            the chase-down grid (a faster pursuer behind the carrier: gap x speed x angle)
//                                            and the tackle captures there are to draw a trailing tackle with; writes
//                                            Tools/Realism/chase_down.md
//   build\SimProof.exe --determinism [--games N]
//                                            the same seeds played in three separate runs - one process, again, and split
//                                            across three worker processes in another order - every step of every play
//                                            hashed; exit 0 only if all three are byte-identical
#include <io.h>
#include <process.h>

#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <functional>
#include <map>
#include <sstream>
#include <stdexcept>
#include <string>
#include <vector>

#include "Game.h"
#include "League.h"
#include "PlaySim.h"
#include "Playbook.h"
#include "Rng.h"
#include "TackleCaps.h"

using namespace tag;

namespace {

struct TestCase {
  const char* name;
  std::function<void()> fn;
};
std::vector<TestCase>& registry() {
  static std::vector<TestCase> v;
  return v;
}
void t(const char* name, std::function<void()> fn) { registry().push_back(TestCase{name, std::move(fn)}); }
void check(bool c, const std::string& msg) {
  if (!c) throw std::runtime_error(msg);
}
std::string fx(double v, int prec = 2) {
  char buf[64];
  std::snprintf(buf, sizeof buf, "%.*f", prec, v);
  return buf;
}

std::string exePath() {
  char* p = nullptr;
  _get_pgmptr(&p);
  return p ? std::string(p) : std::string("SimProof.exe");
}
std::string exeDir() {
  const std::string e = exePath();
  const size_t k = e.find_last_of("\\/");
  return k == std::string::npos ? std::string(".") : e.substr(0, k);
}
std::string quoteArg(const std::string& a) { return a.find(' ') == std::string::npos ? a : "\"" + a + "\""; }

}  // namespace

#include "SimTestsLegacy.h"

namespace {

// ------------------------------------------------------------------ the legacy list
int runLegacy(const std::string& only) {
  registerLegacyTests();
  struct Row {
    std::string name, verdict, why;
    double secs;
  };
  std::vector<Row> rows;
  for (const TestCase& tc : registry()) {
    if (!only.empty() && std::string(tc.name).find(only) == std::string::npos) continue;
    const auto t0 = std::chrono::steady_clock::now();
    std::string verdict;
    try {
      tc.fn();
      verdict = legacy::lastVerdict().empty() ? "pass" : legacy::lastVerdict();
      std::printf("  %-5s %s\n", verdict == "pass" ? "ok" : verdict.c_str(), tc.name);
    } catch (const std::exception& e) {
      verdict = "FAIL";
      legacy::lastWhy() = e.what();
      std::printf("  FAIL %s: %s\n", tc.name, e.what());
    }
    std::fflush(stdout);
    rows.push_back(Row{tc.name, verdict, legacy::lastWhy(), std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count()});
  }
  int pass = 0, xfail = 0, xpass = 0, fail = 0;
  std::printf("\nlegacy list:\n");
  for (const Row& r : rows) {
    pass += r.verdict == "pass", xfail += r.verdict == "XFAIL", xpass += r.verdict == "XPASS", fail += r.verdict == "FAIL";
    std::printf("  %-6s %5.0fs  %s%s%s\n", r.verdict.c_str(), r.secs, r.name.c_str(), r.why.empty() ? "" : "\n                 ", r.why.c_str());
  }
  std::printf("\nlegacy: %d passed, %d expected-fail (findings), %d now passing (lift the mark), %d failed\n", pass, xfail, xpass, fail);
  return fail ? 1 : 0;
}

// ------------------------------------------------------------------ the ratings tables
int runRatings(int reps, int nLevels, const std::string& out, bool write) {
  const std::vector<double> levels = nLevels <= 3 ? std::vector<double>{40, 70, 99} : nLevels <= 5 ? std::vector<double>{40, 55, 70, 85, 99}
                                                                                                    : std::vector<double>{40, 47, 53, 60, 66, 73, 79, 86, 92, 99};
  const auto t0 = std::chrono::steady_clock::now();
  const std::vector<legacy::RatingTable> tabs = legacy::ratingTables(reps, levels, true);
  const double secs = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
  int bad = 0;
  std::ostringstream md;
  md << "# Ratings proof: outcome by rating level\n\n"
     << "Written by `Tools/SimProof.exe --ratings` (Tools/SimTestsLegacy.h `ratingTables`); do not edit by hand, re-run it.\n"
     << "Research/EAGameplay/08 differentiator D4 (EA complaint #9, \"ratings do not matter enough\").\n\n"
     << "Method: for each rating, the same " << reps << " plays a level (the same seeds, teams and calls: common random numbers) are\n"
     << "run headless with every man at the rating's positions on that side set to the level and everything else as the\n"
     << "league (createLeague(2027)) has it. **Monotonic** = no step from one level to the next goes the wrong way by more than\n"
     << "2 standard errors of the difference; **matters** = the top level beats the bottom by more than 2 of them. "
     << "No NFL decile spread is shown: neither nflverse nor NGS data in `Tools/Realism/` has outcome by player rating.\n\n"
     << "Run: " << levels.size() << " levels x " << reps << " plays x " << tabs.size() << " tables, " << static_cast<int>(secs) << " s.\n\n";
  md << "## Verdicts\n\n| Table | Rating set | Outcome | Monotonic | Matters | Low -> high |\n|---|---|---|---|---|---|\n";
  for (const legacy::RatingTable& tb : tabs) {
    const bool ok = tb.monotonic && tb.matters;
    bad += !ok;
    char b[96];
    std::snprintf(b, sizeof b, "%.3f -> %.3f", tb.rows.front().mean(), tb.rows.back().mean());
    md << "| " << tb.name << " | " << tb.rating << " | " << tb.outcome << " (" << tb.unit << ") | " << (tb.monotonic ? "yes" : "**no**") << " | " << (tb.matters ? "yes" : "**no**") << " | " << b << " |\n";
  }
  for (const legacy::RatingTable& tb : tabs) {
    md << "\n## " << tb.name << "\n\n" << tb.rating << " -> " << tb.outcome << " (" << tb.unit << "; should " << (tb.dir > 0 ? "rise" : "fall") << ")\n\n";
    md << "| Level | n | Mean | SE |\n|---|---|---|---|\n";
    for (const legacy::RatingRow& r : tb.rows) {
      char b[128];
      std::snprintf(b, sizeof b, "| %.0f | %.0f | %.4f | %.4f |\n", r.level, r.n, r.mean(), r.se());
      md << b;
    }
    if (!tb.why.empty()) md << "\nOut of order: " << tb.why << "\n";
  }
  std::printf("\n%s", md.str().c_str());
  if (write) {
    std::ofstream f(out, std::ios::binary);
    f << md.str();
    std::printf("\nwritten: %s\n", out.c_str());
  }
  std::printf("ratings: %zu tables, %d out of order\n", tabs.size(), bad);
  return bad ? 1 : 0;
}

// ------------------------------------------------------------------ the chase-down grid
int runChaseGrid(int reps, const std::string& out, bool write) {
  League L = createLeague(2027);
  std::ostringstream md;
  md << "# Chase-down grid: a faster pursuer behind the ball carrier\n\n"
     << "Written by `Tools/SimProof.exe --chase` (Tools/SimTestsLegacy.h `runChase`, `trailingCoverage`); re-run it, do not edit.\n"
     << "Research/EAGameplay/08 differentiator D5 (EA complaint #5: \"if a player is ahead of you, you will never be able to tackle\n"
     << "him\"; pursuit that locks in place).\n\n"
     << "Each case: an inside zone is run to the handoff, then everyone but the carrier and one linebacker is taken 32 yd back,\n"
     << "every block let go, and the two put on their marks - the carrier at 0.95 of his top speed straight up the field, the\n"
     << "pursuer `gap` yd behind him body to body, `lat` yd across, running the same way with a top speed `dv` yd/s over the\n"
     << "carrier's. " << reps << " plays a case (other teams, seeds and men). Due = the gap's closing time at dv plus the 4 % the carrier\n"
     << "fades with the ball (PlaySim::move). Slowed = the pursuer under 0.9 of his top speed before the commit.\n\n";
  md << "| Gap yd | dv yd/s | Lat yd | Plays | Committed | Down / broken / whiff | Commit s p50 | Due s | Late (> due + 1 s) | Slowed | Capture angle off p50 / max deg |\n|---|---|---|---|---|---|---|---|---|---|---|\n";
  int cases = 0, committed = 0;
  for (double gap : {0.5, 1.0, 2.0, 3.0, 5.0})
    for (double dv : {0.0, 0.25, 0.5, 1.0, 1.5})
      for (double lat : {0.0, 1.5, 3.0}) {
        int n = 0, cm = 0, down = 0, brk = 0, wh = 0, late = 0, slow = 0;
        std::vector<double> ct, ang;
        double carV = 0;
        for (int k = 0; k < reps; k++) {
          const legacy::ChaseOut o = legacy::runChase(L, k * 37 + static_cast<int>(gap * 10 + dv * 100 + lat * 1000), legacy::ChaseCase{gap, dv, lat}, 8.0);
          if (!o.ok) continue;
          n++, carV += o.carV;
          if (o.committed) {
            cm++, ct.push_back(o.commitT), ang.push_back(o.capAngErr);
            down += o.fate == 1, brk += o.fate == 3, wh += o.fate == 2;
          }
          const double due = gap / (dv + 0.04 * o.carV);
          if (!o.committed || o.commitT > due + 1.0) late++;
          if (o.minSpeedK < 0.9) slow++;
        }
        if (!n) continue;
        cases += n, committed += cm;
        carV /= n;
        const double due = gap / (dv + 0.04 * carV);
        char b[320];
        std::snprintf(b, sizeof b, "| %.1f | %.2f | %.1f | %d | %d | %d / %d / %d | %.2f | %.2f | %d | %d | %.0f / %.0f |\n", gap, dv, lat, n, cm, down, brk, wh, legacy::pct(ct, 0.5), due, late, slow,
                      legacy::pct(ang, 0.5), legacy::pct(ang, 1));
        md << b;
        std::printf("%s", b);
        std::fflush(stdout);
      }
  md << "\nAll cases: " << cases << " chases, " << committed << " with a tackle committed.\n";
  // the capture table
  md << "\n## Trailing-tackle captures in the table (Sim/TackleCaps.h, read only)\n\n"
     << "Captures by kind, the tackler's approach from behind (|bearing| off the carrier's facing) and the carrier's speed.\n"
     << "`Tier 0` = captures a meeting at the band's middle would take first (Tackle.cpp `clipsFor`: within Tune::tkAngTol = "
     << tune().tkAngTol << " deg and 3 m/s; a whiff's angle is not read). A meeting with none there is drawn from a capture filmed at\n"
     << "another angle or speed (tier 1-2): the sim's outcome stands, the picture is the nearest fit.\n\n"
     << "| Kind | Bearing deg | Carrier m/s | Filmed there | Tier 0 for the band's middle |\n|---|---|---|---|---|\n";
  std::string none;
  for (const legacy::CapCell& c : legacy::trailingCoverage()) {
    char b[200];
    std::snprintf(b, sizeof b, "| %s | %.0f-%.0f | %.0f-%.0f | %d | %d |\n", c.name, c.angLo, c.angHi, c.vLo, c.vHi, c.n, c.nTier0);
    md << b;
    if (c.nTier0 == 0) {
      std::snprintf(b, sizeof b, "- %s from %.0f-%.0f deg behind, carrier at %.0f-%.0f m/s (%d filmed in the band)\n", c.name, c.angLo, c.angHi, c.vLo, c.vHi, c.n);
      none += b;
    }
  }
  md << "\n### Trailing situations with no tier-0 capture\n\n" << (none.empty() ? std::string("None.\n") : none);
  std::printf("\n%s", md.str().c_str());
  if (write) {
    std::ofstream f(out, std::ios::binary);
    f << md.str();
    std::printf("\nwritten: %s\n", out.c_str());
  }
  return 0;
}

// ------------------------------------------------------------------ determinism
uint64_t fnvB(uint64_t h, const void* p, size_t n) {
  const unsigned char* b = static_cast<const unsigned char*>(p);
  for (size_t i = 0; i < n; ++i) h = (h ^ b[i]) * 1099511628211ull;
  return h;
}
template <class T>
uint64_t fnvT(uint64_t h, const T& v) {
  return fnvB(h, &v, sizeof v);
}

/** Game i of the determinism set: its digest line (every step of every scrimmage play: each man's place, speed, facing and
 *  state, the ball; then the play-by-play and the score), on a league of its own. */
std::string detGame(int i) {
  League L = createLeague(2027);
  GameOptions o;
  o.seed = 15485863u + static_cast<uint32_t>(i) * 104729u;
  o.quarterLen = i % 2 ? 300 : 900;
  const int h = (i * 3) % 32, a = (i * 3 + 1 + (i % 7) * 4) % 32;
  Game g(*L[static_cast<size_t>(h)], *L[static_cast<size_t>(a == h ? (a + 1) % 32 : a)], o);
  uint64_t hs = 1469598103934665603ull;
  long steps = 0;
  g.onSimStep = [&](const PlaySim& s) {
    steps++;
    hs = fnvT(hs, s.t);
    for (const Ent* e : s.ents) {
      hs = fnvT(hs, e->pos.x), hs = fnvT(hs, e->pos.y), hs = fnvT(hs, e->vel.x), hs = fnvT(hs, e->vel.y), hs = fnvT(hs, e->face);
      hs = fnvT(hs, static_cast<int>(e->state)), hs = fnvT(hs, e->capIdx), hs = fnvT(hs, e->bkIdx);
    }
    hs = fnvT(hs, s.ball.pos.x), hs = fnvT(hs, s.ball.pos.y), hs = fnvT(hs, s.ball.pos.z), hs = fnvT(hs, static_cast<int>(s.ball.mode));
  };
  g.simToEnd();
  for (const PlayLog& l : g.log) hs = fnvB(hs, l.desc.data(), l.desc.size());
  char b[160];
  std::snprintf(b, sizeof b, "game %d %s-%s seed %u: %d-%d, %zu plays, %ld steps, %016llx\n", i, g.away->abbr.c_str(), g.home->abbr.c_str(), o.seed.value_or(0u), g.score.away, g.score.home, g.log.size(), steps,
                static_cast<unsigned long long>(hs));
  return b;
}

int detWorker(int k, int jobs, int games, const std::string& out) {
  // (the games in the order this worker is given them - every jobs-th one from k, last first: each game's predecessors in
  // the process differ from the single run's, so state left in the process by one game would show)
  std::ofstream f(out, std::ios::binary);
  std::vector<int> mine;
  for (int i = k; i < games; i += jobs) mine.push_back(i);
  if (jobs > 1) std::reverse(mine.begin(), mine.end());
  for (int i : mine) f << detGame(i);
  return 0;
}

std::string readAll(const std::string& p) {
  std::ifstream f(p, std::ios::binary);
  std::ostringstream s;
  s << f.rdbuf();
  return s.str();
}

/** A run of the whole set split across `jobs` worker processes; the lines put back in game order. */
bool detRun(int jobs, int games, const std::string& tag, std::vector<std::string>& lines) {
  const std::string exe = exePath();
  std::vector<intptr_t> procs;
  std::vector<std::string> outs;
  for (int k = 0; k < jobs; k++) {
    const std::string out = exeDir() + "\\simproof_det_" + tag + "_" + std::to_string(k) + ".txt";
    outs.push_back(out);
    const std::string ks = std::to_string(k), js = std::to_string(jobs), gs = std::to_string(games), oq = quoteArg(out), eq = quoteArg(exe);
    const char* argv[] = {eq.c_str(), "--det-worker", ks.c_str(), js.c_str(), gs.c_str(), oq.c_str(), nullptr};
    const intptr_t h = _spawnv(_P_NOWAIT, exe.c_str(), argv);
    if (h == -1) return false;
    procs.push_back(h);
  }
  for (intptr_t h : procs) {
    int code = 0;
    _cwait(&code, h, 0);
    if (code != 0) return false;
  }
  std::map<int, std::string> byGame;
  for (const std::string& o : outs) {
    std::istringstream s(readAll(o));
    std::string line;
    while (std::getline(s, line)) byGame[std::atoi(line.c_str() + 5)] = line;
    std::remove(o.c_str());
  }
  lines.clear();
  for (auto& kv : byGame) lines.push_back(kv.second);
  return static_cast<int>(lines.size()) == games;
}

int runDeterminism(int games) {
  const auto t0 = std::chrono::steady_clock::now();
  std::vector<std::string> a, b, c;
  const bool okA = detRun(1, games, "a", a);
  const bool okB = detRun(1, games, "b", b);
  const bool okC = detRun(3, games, "c", c);
  const double secs = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
  if (!okA || !okB || !okC) {
    std::printf("determinism: a run did not finish (%d %d %d)\n", okA, okB, okC);
    return 2;
  }
  int diffAB = 0, diffAC = 0;
  for (int i = 0; i < games; i++) {
    if (a[static_cast<size_t>(i)] != b[static_cast<size_t>(i)]) {
      if (!diffAB) std::printf("first difference between two single-process runs:\n  %s\n  %s\n", a[static_cast<size_t>(i)].c_str(), b[static_cast<size_t>(i)].c_str());
      diffAB++;
    }
    if (a[static_cast<size_t>(i)] != c[static_cast<size_t>(i)]) {
      if (!diffAC) std::printf("first difference between one process and three:\n  %s\n  %s\n", a[static_cast<size_t>(i)].c_str(), c[static_cast<size_t>(i)].c_str());
      diffAC++;
    }
  }
  for (int i = 0; i < games && i < 4; i++) std::printf("  %s\n", a[static_cast<size_t>(i)].c_str());
  std::printf("determinism: %d games, every step of every play hashed; two single-process runs differ on %d, one process against three (other order) on %d (%.0f s): %s\n", games, diffAB, diffAC, secs,
              diffAB || diffAC ? "FAIL" : "PASS");
  return diffAB || diffAC ? 1 : 0;
}

}  // namespace

int main(int argc, char** argv) {
  std::setvbuf(stdout, nullptr, _IOLBF, 1 << 14);
  std::string mode = "legacy", out, only;
  int reps = -1, levels = 10, games = 24;
  bool write = true;
  for (int i = 1; i < argc; i++) {
    const std::string a = argv[i];
    const bool more = i + 1 < argc;
    if (a == "--ratings" || a == "--chase" || a == "--determinism" || a == "--legacy") mode = a.substr(2);
    else if (a == "--reps" && more) reps = std::atoi(argv[++i]);
    else if (a == "--levels" && more) levels = std::atoi(argv[++i]);
    else if (a == "--games" && more) games = std::atoi(argv[++i]);
    else if (a == "--out" && more) out = argv[++i];
    else if (a == "--no-write") write = false;
    else if (a == "--only" && more) only = argv[++i];
    else if (a == "--det-worker" && i + 4 < argc) return detWorker(std::atoi(argv[i + 1]), std::atoi(argv[i + 2]), std::atoi(argv[i + 3]), argv[i + 4]);
    else {
      std::printf("unknown argument %s\n", a.c_str());
      return 2;
    }
  }
  if (mode == "ratings") return runRatings(reps > 0 ? reps : 600, levels, out.empty() ? exeDir() + "\\..\\Realism\\ratings_proof.md" : out, write);
  if (mode == "chase") return runChaseGrid(reps > 0 ? reps : 12, out.empty() ? exeDir() + "\\..\\Realism\\chase_down.md" : out, write);
  if (mode == "determinism") return runDeterminism(games);
  return runLegacy(only);
}
