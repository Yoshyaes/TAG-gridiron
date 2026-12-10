// SimTests' runner (included by SimTests.cpp after its helpers, before main; the tests are registered by t() in main
// and run here once the last is registered).
//
//   SimTests.exe                the suite in order in this process (the output it always printed)
//   SimTests.exe --jobs N       the same tests across N worker processes, results identical to the serial run: each
//                               test's lines in the suite's order, the same "N passed, M failed", exit 1 on a failure
//   SimTests.exe --fresh        every test from the state the first test sees (the league as created, the tunes as
//                               TAG_SET left them): tests independent of each other. NOT the suite's numbers - a
//                               test that ran on the injuries of the games before it plays another game here.
//   SimTests.exe --fresh --jobs N   the same, every test in a worker of its own, longest first; output identical to
//                               the serial --fresh run
//   SimTests.exe --list         the tests: last run's seconds, teams read / written, and how --jobs will run each
//   SimTests.exe --timing       (with either) a "[time]" line after each test
//   SimTests.exe --state        (serial) a "[state]" line after each test: what it read and what it left behind
//
// Why it is not simply one test per worker: the tests share one league (main's `league`) and the tunes. A game on
// the shared league leaves its injuries (injuredWeeks is never healed), fatigue and onFieldLast on its two teams, and
// the next test that uses those teams starts from them - a test's numbers depend on the tests before it (the 100
// full games leave 81 men hurt; by the end 896 are). So every test must start from exactly the state the serial run
// gives it:
//   - the tests that change the shared state (the "writers": most of the game tests) run in order in one worker, the
//     spine, as the serial run plays them;
//   - a test that changes nothing (a "reader") is taken off the spine and run by another worker from a snapshot of
//     the state (saveState) the spine had after the last writer of a team the test reads (the league counts which
//     teams each test takes from it), or from a fresh league when the test reads none of them.
// Which tests read / write what is the last run's (SimTests.times, next to the exe). Every run checks it: a worker
// reports each test's state on entry, the teams it read and what it changed, and a reader whose teams differed from
// the spine's at its place, or that turned out to write, is run again from the spine's snapshot at its place (the
// spine itself starting again there when it wrote). So the results are the serial run's whatever the times file
// says; a wrong one only costs time.
#pragma once

#include <io.h>
#include <process.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <fstream>
#include <iterator>
#include <map>
#include <mutex>
#include <set>
#include <string>
#include <thread>
#include <type_traits>
#include <vector>

namespace {

// ------------------------------------------------------------------ the shared league, counting who takes a team
struct TrackedLeague {
  League L;
  uint64_t touched = 0;  // bit k: team k was taken (from the start of the current test)
  explicit TrackedLeague(League l) : L(std::move(l)) {}
  std::unique_ptr<Team>& operator[](size_t i) {
    touched |= i < 64 ? 1ull << i : ~0ull;
    return L[i];
  }
  size_t size() const { return L.size(); }
  League::iterator begin() {
    touched = ~0ull;  // a loop over the league reads every team
    return L.begin();
  }
  League::iterator end() { return L.end(); }
};

// ------------------------------------------------------------------ state hashes
uint64_t fnv(uint64_t h, const void* p, size_t n) {
  const unsigned char* b = static_cast<const unsigned char*>(p);
  for (size_t i = 0; i < n; ++i) h = (h ^ b[i]) * 1099511628211ull;
  return h;
}
template <class T>
uint64_t fnvv(uint64_t h, const T& v) {
  return fnv(h, &v, sizeof v);
}
uint64_t fnvs(uint64_t h, const std::string& s) { return fnv(fnvv(h, s.size()), s.data(), s.size()); }
constexpr uint64_t kFnv0 = 1469598103934665603ull;

// everything of a team a test can leave behind for the next
uint64_t teamHash(const Team& tm) {
  uint64_t h = kFnv0;
  h = fnvv(h, tm.id), h = fnvv(h, tm.pullStarters), h = fnvv(h, tm.passLean), h = fnvv(h, tm.aggression), h = fnvv(h, tm.blitzLean);
  h = fnvs(h, tm.offScheme), h = fnvs(h, tm.defScheme), h = fnvs(h, tm.abbr), h = fnvs(h, tm.city), h = fnvs(h, tm.name);
  h = fnvs(h, tm.colors.primary), h = fnvs(h, tm.colors.secondary), h = fnvs(h, tm.colors.accent), h = fnvs(h, tm.conference);
  h = fnvs(h, tm.division);
  h = fnvv(h, tm.chart.size());
  for (const auto& c : tm.chart) h = fnv(fnvv(h, c.size()), c.data(), c.size() * sizeof(int));
  h = fnvv(h, tm.roster.size());
  for (const auto& p : tm.roster) {
    h = fnvv(h, p->id), h = fnvs(h, p->first), h = fnvs(h, p->last), h = fnvv(h, p->pos), h = fnvv(h, p->number), h = fnvv(h, p->age);
    h = fnvv(h, p->heightIn), h = fnvv(h, p->weightLb), h = fnvv(h, p->r), h = fnvv(h, p->ovr), h = fnvv(h, p->fatigue), h = fnvv(h, p->wear);
    h = fnvv(h, p->injuredWeeks), h = fnvv(h, p->onFieldLast), h = fnvv(h, p->grade), h = fnvv(h, p->xFactor), h = fnvv(h, p->created);
    h = fnvv(h, p->archetype), h = fnvv(h, p->face), h = fnvv(h, p->helmet);
    h = fnv(fnvv(h, p->abilities.size()), p->abilities.data(), p->abilities.size() * sizeof(AbilityId));
  }
  return h;
}
// the process-wide state the tests can change: the tunes and the tackle capture mask
uint64_t globHash() {
  uint64_t h = fnvv(fnvv(kFnv0, tune()), callTune());
  h = fnv(fnvv(h, PlaySim::captureMask.size()), PlaySim::captureMask.data(), PlaySim::captureMask.size());
  return fnvv(h, PlaySim::tackleLog);
}

struct StateSum {
  std::vector<uint64_t> team;
  uint64_t glob = 0;
  bool operator==(const StateSum& o) const { return team == o.team && glob == o.glob; }
};
StateSum stateSum(const TrackedLeague& L) {
  StateSum s;
  for (const auto& tm : L.L) s.team.push_back(teamHash(*tm));
  s.glob = globHash();
  return s;
}
uint64_t changedTeams(const StateSum& a, const StateSum& b) {
  uint64_t m = 0;
  for (size_t k = 0; k < a.team.size() || k < b.team.size(); ++k)
    if (k >= a.team.size() || k >= b.team.size() || a.team[k] != b.team[k]) m |= k < 64 ? 1ull << k : ~0ull;
  return m;
}
std::string sumText(const StateSum& s) {
  std::string o;
  char buf[24];
  for (uint64_t h : s.team) std::snprintf(buf, sizeof buf, " %016llx", static_cast<unsigned long long>(h)), o += buf;
  std::snprintf(buf, sizeof buf, " g%016llx", static_cast<unsigned long long>(s.glob));
  return o + buf;
}
StateSum parseSum(const char* p) {
  StateSum s;
  for (;;) {
    while (*p == ' ') ++p;
    if (!*p) break;
    if (*p == 'g') {
      s.glob = std::strtoull(p + 1, nullptr, 16);
      break;
    }
    char* e = nullptr;
    s.team.push_back(std::strtoull(p, &e, 16));
    if (e == p) break;
    p = e;
  }
  return s;
}

// ------------------------------------------------------------------ snapshots
// The whole of what the hashes cover, as bytes: a worker loads it to start a test where the suite's order had it.
// (A field added to Player or Team must go into teamHash, saveState and loadState: the asserts are there to say so.)
static_assert(sizeof(Player) == 480, "Player changed: add the new field to teamHash / saveState / loadState (SimTestsRun.h)");
static_assert(sizeof(Team) == 408, "Team changed: add the new field to teamHash / saveState / loadState (SimTestsRun.h)");

struct Out {
  std::string b;
  void raw(const void* p, size_t n) { b.append(static_cast<const char*>(p), n); }
  template <class T>
  void v(const T& x) {
    static_assert(std::is_trivially_copyable<T>::value, "plain data only");
    raw(&x, sizeof x);
  }
  void s(const std::string& x) { v(x.size()), raw(x.data(), x.size()); }
  template <class T>
  void vec(const std::vector<T>& x) {
    v(x.size());
    if (!x.empty()) raw(x.data(), x.size() * sizeof(T));
  }
};
struct In {
  const std::string& b;
  size_t at = 0;
  void raw(void* p, size_t n) {
    if (n > b.size() - at) throw std::runtime_error("snapshot truncated");
    std::memcpy(p, b.data() + at, n);
    at += n;
  }
  template <class T>
  void v(T& x) {
    raw(&x, sizeof x);
  }
  void s(std::string& x) {
    size_t n = 0;
    v(n);
    if (n > b.size() - at) throw std::runtime_error("snapshot truncated");
    x.assign(b.data() + at, n);
    at += n;
  }
  template <class T>
  void vec(std::vector<T>& x) {
    size_t n = 0;
    v(n);
    if (n > (b.size() - at) / sizeof(T)) throw std::runtime_error("snapshot truncated");
    x.resize(n);
    if (n) raw(x.data(), n * sizeof(T));
  }
};

std::string saveState(const TrackedLeague& L) {
  Out o;
  o.v(L.L.size());
  for (const auto& tm : L.L) {
    o.v(tm->id), o.s(tm->city), o.s(tm->name), o.s(tm->abbr), o.s(tm->colors.primary), o.s(tm->colors.secondary), o.s(tm->colors.accent);
    o.s(tm->conference), o.s(tm->division), o.v(tm->pullStarters), o.v(tm->passLean), o.v(tm->aggression), o.v(tm->blitzLean);
    o.s(tm->offScheme), o.s(tm->defScheme);
    o.v(tm->chart.size());
    for (const auto& c : tm->chart) o.vec(c);
    o.v(tm->roster.size());
    for (const auto& p : tm->roster) {
      o.v(p->id), o.s(p->first), o.s(p->last), o.v(p->pos), o.v(p->number), o.v(p->age), o.v(p->heightIn), o.v(p->weightLb), o.v(p->r);
      o.v(p->ovr), o.v(p->fatigue), o.v(p->wear), o.v(p->injuredWeeks), o.v(p->onFieldLast), o.v(p->grade), o.vec(p->abilities), o.v(p->xFactor);
      o.v(p->created), o.v(p->archetype), o.v(p->face), o.v(p->helmet);
    }
  }
  o.v(tune()), o.v(callTune()), o.vec(PlaySim::captureMask);
  return o.b;
}

// over the league as created: a man still on his team is written over in place (his address stays), one that is not
// is added
void loadState(TrackedLeague& L, const std::string& bytes) {
  In in{bytes};
  size_t nT = 0;
  in.v(nT);
  if (nT != L.L.size()) throw std::runtime_error("snapshot of another league");
  for (auto& tm : L.L) {
    in.v(tm->id), in.s(tm->city), in.s(tm->name), in.s(tm->abbr), in.s(tm->colors.primary), in.s(tm->colors.secondary), in.s(tm->colors.accent);
    in.s(tm->conference), in.s(tm->division), in.v(tm->pullStarters), in.v(tm->passLean), in.v(tm->aggression), in.v(tm->blitzLean);
    in.s(tm->offScheme), in.s(tm->defScheme);
    size_t nC = 0;
    in.v(nC);
    tm->chart.assign(nC, {});
    for (auto& c : tm->chart) in.vec(c);
    size_t nP = 0;
    in.v(nP);
    std::vector<std::unique_ptr<Player>> roster;
    for (size_t k = 0; k < nP; ++k) {
      Player q;
      in.v(q.id), in.s(q.first), in.s(q.last), in.v(q.pos), in.v(q.number), in.v(q.age), in.v(q.heightIn), in.v(q.weightLb), in.v(q.r);
      in.v(q.ovr), in.v(q.fatigue), in.v(q.wear), in.v(q.injuredWeeks), in.v(q.onFieldLast), in.v(q.grade), in.vec(q.abilities), in.v(q.xFactor);
      in.v(q.created), in.v(q.archetype), in.v(q.face), in.v(q.helmet);
      std::unique_ptr<Player> p;
      for (auto& old : tm->roster)
        if (old && old->id == q.id) p = std::move(old);
      if (!p) p = std::make_unique<Player>();
      *p = std::move(q);
      roster.push_back(std::move(p));
    }
    tm->roster = std::move(roster);
  }
  in.v(tune()), in.v(callTune()), in.vec(PlaySim::captureMask);
  if (in.at != bytes.size()) throw std::runtime_error("snapshot has bytes left over");
}

bool writeFile(const std::string& path, const std::string& bytes) {
  const std::string tmp = path + ".tmp";
  {
    std::ofstream f(tmp, std::ios::binary);
    if (!f.write(bytes.data(), static_cast<std::streamsize>(bytes.size()))) return false;
  }
  std::remove(path.c_str());
  return std::rename(tmp.c_str(), path.c_str()) == 0;  // there whole or not at all (the parent waits for it)
}
bool readFile(const std::string& path, std::string& bytes) {
  std::ifstream f(path, std::ios::binary);
  if (!f) return false;
  bytes.assign(std::istreambuf_iterator<char>(f), std::istreambuf_iterator<char>());
  return true;
}
bool fileThere(const std::string& path) { return _access(path.c_str(), 0) == 0; }

// ------------------------------------------------------------------ small helpers
bool selected(const TestCase& tc) {
  // TAG_TEST=<text>: run only the tests whose name holds it
  const char* only = std::getenv("TAG_TEST");
  return !only || std::strstr(tc.name, only);
}

std::vector<int> parseList(const std::string& s) {
  std::vector<int> v;
  for (size_t at = 0; at < s.size();) {
    v.push_back(std::atoi(s.c_str() + at));
    const size_t c = s.find(',', at);
    if (c == std::string::npos) break;
    at = c + 1;
  }
  return v;
}
std::string joinList(const std::vector<int>& v) {
  std::string s;
  for (int i : v) s += (s.empty() ? "" : ",") + std::to_string(i);
  return s;
}
double since(std::chrono::steady_clock::time_point t0) { return std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count(); }

// ------------------------------------------------------------------ the worker
// --worker <out file> --run a,b,c [--from <snapshot>] [--skip j,k --pos <prefix>] [--snapafter i,j --after <prefix>]
// Plays its tests in the given order from a fresh league or the snapshot, each between markers the parent cuts the
// output on. A test in --skip is not played: the state at its place is written to <pos prefix><j>.bin and reported.
// After a test in --snapafter the state is written to <after prefix><i>.bin.
constexpr const char* kMark = "\x1e@@";

// --fresh: every test starts from the state the first test sees (the league as created, the tunes as TAG_SET left
// them, no capture mask) - taken once before the first test and laid back before each
struct Fresh {
  bool on = false;
  std::string start;
  void take(const TrackedLeague& L) {
    if (on) start = saveState(L);
  }
  void reset(TrackedLeague& L) const {
    if (!on) return;
    loadState(L, start);
    PlaySim::tackleLog = nullptr;
  }
};

int runWorker(TrackedLeague& league, const std::string& outPath, const std::vector<int>& order, const std::string& from,
              const std::set<int>& skip, const std::string& posPrefix, const std::set<int>& snapAfter, const std::string& afterPrefix,
              Fresh& fresh) {
  if (!std::freopen(outPath.c_str(), "w", stdout)) return 3;
  auto& T = registry();
  fresh.take(league);
  if (!from.empty()) {
    std::string bytes;
    try {
      if (!readFile(from, bytes)) throw std::runtime_error("cannot read " + from);
      loadState(league, bytes);
    } catch (const std::exception& e) {
      std::printf("%s badsnap %s\n", kMark, e.what());
      return 4;
    }
  }
  for (int i : order) {
    if (i < 0 || i >= static_cast<int>(T.size())) continue;
    fresh.reset(league);
    const StateSum pre = stateSum(league);
    if (skip.count(i)) {
      writeFile(posPrefix + std::to_string(i) + ".bin", saveState(league));
      std::printf("%s skip %d%s\n", kMark, i, sumText(pre).c_str());
      std::fflush(stdout);
      continue;
    }
    std::printf("%s pre %d%s\n", kMark, i, sumText(pre).c_str());
    std::printf("%s begin %d\n", kMark, i);
    std::fflush(stdout);
    league.touched = 0;
    const auto t0 = std::chrono::steady_clock::now();
    const bool ok = runTest(T[static_cast<size_t>(i)]);
    const double secs = since(t0);
    const StateSum post = stateSum(league);
    std::printf("%s end %d %d %.3f %llx %llx %d\n", kMark, i, ok ? 1 : 0, secs, static_cast<unsigned long long>(league.touched),
                static_cast<unsigned long long>(changedTeams(pre, post)), pre.glob != post.glob ? 1 : 0);
    std::fflush(stdout);
    if (snapAfter.count(i)) writeFile(afterPrefix + std::to_string(i) + ".bin", saveState(league));
  }
  return 0;
}

// ------------------------------------------------------------------ the parent
// What the last run saw of a test (SimTests.times): its seconds, the teams it read and wrote, whether it changed the
// tunes / capture mask.
struct Seen {
  bool known = false;
  double secs = 1;
  uint64_t read = ~0ull, wrote = ~0ull;
  bool glob = true;
  bool reader() const { return known && wrote == 0 && !glob; }
};

std::string exePath(char** argv) {
  char* p = nullptr;
  if (_get_pgmptr(&p) == 0 && p && *p) return p;
  return argv[0];
}
std::string timesPath(const std::string& exe) { return exe.substr(0, exe.find_last_of("\\/") + 1) + "SimTests.times"; }

std::map<std::string, Seen> loadTimes(const std::string& path) {
  std::map<std::string, Seen> m;
  std::ifstream f(path);
  std::string line;
  while (std::getline(f, line)) {
    // secs \t read \t wrote \t glob \t name
    Seen s;
    unsigned long long r = 0, w = 0;
    int g = 1, n = 0;
    if (std::sscanf(line.c_str(), "%lf\t%llx\t%llx\t%d\t%n", &s.secs, &r, &w, &g, &n) == 4 && n > 0) {
      s.known = true, s.read = r, s.wrote = w, s.glob = g != 0;
      m[line.substr(static_cast<size_t>(n))] = s;
    }
  }
  return m;
}
void saveTimes(const std::string& path, const std::map<std::string, Seen>& m) {
  std::ofstream f(path);
  for (const auto& kv : m)
    if (kv.second.known) {
      char buf[96];
      std::snprintf(buf, sizeof buf, "%.3f\t%llx\t%llx\t%d\t", kv.second.secs, static_cast<unsigned long long>(kv.second.read),
                    static_cast<unsigned long long>(kv.second.wrote), kv.second.glob ? 1 : 0);
      f << buf << kv.first << '\n';
    }
}

// a test as one worker ran it
struct Ran {
  std::string text;  // what it printed, its ok / FAIL line last
  bool done = false, ok = false;
  double secs = 0;
  uint64_t read = ~0ull, wrote = ~0ull;
  bool glob = true;
  StateSum pre;         // its state on entry
  bool skipped = false; // (the spine) not played: `pre` is the state at its place
};

// a worker's output, cut at its markers; `badsnap` when it could not load its snapshot
std::map<int, Ran> readWorker(const std::string& file, int exitCode, const std::vector<int>& order, const std::set<int>& skip) {
  std::map<int, Ran> res;
  std::ifstream f(file);
  std::string line, cur;
  int at = -1;
  std::string bad;
  while (std::getline(f, line)) {
    if (line.compare(0, 3, kMark) == 0) {
      const char* p = line.c_str() + 3;
      int i = -1, ok = 0, g = 1, n = 0;
      double secs = 0;
      unsigned long long r = 0, w = 0;
      if (std::sscanf(p, " skip %d%n", &i, &n) == 1) {
        res[i].skipped = true, res[i].pre = parseSum(p + n);
      } else if (std::sscanf(p, " pre %d%n", &i, &n) == 1) {
        res[i].pre = parseSum(p + n);
      } else if (std::sscanf(p, " begin %d", &i) == 1) {
        at = i, cur.clear();
      } else if (std::sscanf(p, " end %d %d %lf %llx %llx %d", &i, &ok, &secs, &r, &w, &g) == 6 && i == at) {
        Ran& o = res[i];
        o.text = cur, o.done = true, o.ok = ok != 0, o.secs = secs, o.read = r, o.wrote = w, o.glob = g != 0;
        at = -1;
      } else if (std::strncmp(p, " badsnap", 8) == 0) {
        bad = p + 8;
      }
      continue;
    }
    if (at >= 0) cur += line + "\n";
  }
  // a worker that died: its test in play and the ones after it fail (what it printed is kept)
  bool dead = false;
  for (int i : order) {
    if (skip.count(i)) continue;
    Ran& o = res[i];
    if (o.done) continue;
    if (i == at) o.text = cur;
    char buf[200];
    std::snprintf(buf, sizeof buf, "  FAIL %s: worker process %s (exit code %d%s%s)\n", registry()[static_cast<size_t>(i)].name, dead ? "had died" : "died",
                  exitCode, bad.empty() ? "" : ",", bad.c_str());
    o.text += buf, o.done = true, o.ok = false, o.wrote = ~0ull, o.glob = true, dead = true;
  }
  return res;
}

struct Parent {
  std::string exe, base;
  int jobs = 1;
  bool fresh = false;  // the workers run --fresh
  std::map<std::string, Seen> seen;
  std::vector<std::string> files;  // every snapshot / output file made (removed at the end)
  std::mutex m;
  int nextFile = 0;

  std::string newFile(const char* tag) {
    std::lock_guard<std::mutex> lock(m);
    std::string f = base + tag + std::to_string(nextFile++);
    return f;
  }
  void own(const std::string& f) {
    std::lock_guard<std::mutex> lock(m);
    files.push_back(f);
  }

  // runs a worker to its end
  std::map<int, Ran> spawn(const std::vector<int>& order, const std::string& from, const std::set<int>& skip, const std::string& posPrefix,
                           const std::set<int>& snapAfter, const std::string& afterPrefix) {
    const std::string out = newFile("out") + ".txt";
    own(out);
    std::vector<std::string> a = {"\"" + exe + "\"", "--worker", "\"" + out + "\"", "--run", joinList(order)};
    if (fresh) a.push_back("--fresh");
    if (!from.empty()) a.push_back("--from"), a.push_back("\"" + from + "\"");
    if (!skip.empty()) a.push_back("--skip"), a.push_back(joinList(std::vector<int>(skip.begin(), skip.end()))), a.push_back("--pos"), a.push_back("\"" + posPrefix + "\"");
    if (!snapAfter.empty())
      a.push_back("--snapafter"), a.push_back(joinList(std::vector<int>(snapAfter.begin(), snapAfter.end()))), a.push_back("--after"), a.push_back("\"" + afterPrefix + "\"");
    std::vector<const char*> argv;
    for (const auto& s : a) argv.push_back(s.c_str());
    argv.push_back(nullptr);
    intptr_t h;
    {
      std::lock_guard<std::mutex> lock(m);
      h = _spawnv(_P_NOWAIT, exe.c_str(), argv.data());
    }
    int code = -1;
    if (h != -1) _cwait(&code, h, 0);
    auto res = readWorker(out, code, order, skip);
    std::remove(out.c_str());
    return res;
  }

  // One pass over `tests` (the suite's order) from `from` ("" a fresh league): the spine plays the writers, the
  // readers go to the other workers. Fills `got` for every test; returns the first test whose result can not stand
  // (a reader that wrote: the pass is played again from it), or -1.
  int pass(const std::vector<int>& tests, const std::string& from, std::map<int, Ran>& got, bool allowOff, std::string& place) {
    auto& T = registry();
    const auto seenOf = [&](int i) {
      auto it = seen.find(T[static_cast<size_t>(i)].name);
      return it != seen.end() ? it->second : Seen{};
    };
    // the readers worth a worker of their own (a worker costs ~0.3 s to start), and where each starts: after the last
    // spine test before it that wrote a team it reads (or the tunes), else where the pass starts
    struct Off {
      int test;
      int after;  // spine test it starts after (-1: the pass's start)
      double cost;
    };
    std::vector<Off> off;
    std::set<int> skip, snapAfter;
    std::vector<int> spineOrder;
    if (allowOff && jobs > 1)
      for (size_t k = 0; k < tests.size(); ++k) {
        const Seen s = seenOf(tests[k]);
        if (s.reader() && s.secs >= 0.75) skip.insert(tests[k]);
      }
    for (size_t k = 0; k < tests.size(); ++k) {
      const int j = tests[k];
      spineOrder.push_back(j);
      if (!skip.count(j)) continue;
      const Seen s = seenOf(j);
      int after = -1;
      for (size_t q = k; q-- > 0;) {
        const int i = tests[q];
        if (skip.count(i)) continue;
        const Seen w = seenOf(i);
        if (!w.known || w.glob || (w.wrote & s.read)) {
          after = i;
          break;
        }
      }
      if (after >= 0) snapAfter.insert(after);
      off.push_back(Off{j, after, s.secs});
    }
    const std::string posPrefix = newFile("pos") + "_", afterPrefix = newFile("after") + "_";
    for (int j : skip) own(posPrefix + std::to_string(j) + ".bin");
    for (int i : snapAfter) own(afterPrefix + std::to_string(i) + ".bin");

    std::map<int, Ran> spineRes;
    std::map<int, Ran> offRes;
    std::atomic<bool> spineDone{false};
    std::thread spine([&] {
      spineRes = spawn(spineOrder, from, skip, posPrefix, snapAfter, afterPrefix);
      spineDone = true;
    });
    // the readers: the longest of those whose snapshot is there first
    std::vector<bool> taken(off.size(), false);
    std::mutex qm;
    auto snapOf = [&](const Off& o) { return o.after < 0 ? from : afterPrefix + std::to_string(o.after) + ".bin"; };
    auto pick = [&]() -> int {
      for (;;) {
        int best = -1;
        bool left = false;
        {
          std::lock_guard<std::mutex> lock(qm);
          for (size_t k = 0; k < off.size(); ++k) {
            if (taken[k]) continue;
            left = true;
            if (off[k].after >= 0 && !fileThere(snapOf(off[k]))) continue;
            if (best < 0 || off[k].cost > off[static_cast<size_t>(best)].cost) best = static_cast<int>(k);
          }
          if (best >= 0) taken[static_cast<size_t>(best)] = true;
        }
        if (best >= 0 || !left) return best;
        if (spineDone) {  // the spine ended without writing it (it died): the reader runs from its place below
          std::lock_guard<std::mutex> lock(qm);
          for (size_t k = 0; k < off.size(); ++k) taken[k] = true;
          return -1;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(15));
      }
    };
    std::vector<std::thread> pool;
    std::mutex rm;
    for (int w = 0; w < jobs - 1; ++w)
      pool.emplace_back([&] {
        for (int k; (k = pick()) >= 0;) {
          const Off& o = off[static_cast<size_t>(k)];
          auto r = spawn({o.test}, snapOf(o), {}, "", {}, "");
          std::lock_guard<std::mutex> lock(rm);
          offRes[o.test] = r[o.test];
        }
      });
    spine.join();
    for (auto& th : pool) th.join();

    // check every reader against the spine's state at its place, in the suite's order
    for (int j : tests) {
      if (!skip.count(j)) {
        got[j] = spineRes[j];
        continue;
      }
      const Ran& at = spineRes[j];  // the spine's state at j's place
      if (!at.skipped) {            // the spine died before its place (as the serial run would have)
        Ran r;
        r.done = true;
        r.text = std::string("  FAIL ") + T[static_cast<size_t>(j)].name + ": worker process had died\n";
        got[j] = r;
        continue;
      }
      Ran r = offRes.count(j) ? offRes[j] : Ran{};
      bool same = r.done && r.pre.glob == at.pre.glob && r.pre.team.size() == at.pre.team.size();
      for (size_t k = 0; same && k < r.pre.team.size(); ++k)
        if (((k < 64 ? (r.read >> k) & 1 : 1) != 0) && r.pre.team[k] != at.pre.team[k]) same = false;
      if (!same) {  // it saw another state than the serial run gives it: again from its place
        r = spawn({j}, posPrefix + std::to_string(j) + ".bin", {}, "", {}, "")[j];
        r.pre = at.pre;
      }
      got[j] = r;
      if (r.wrote != 0 || r.glob) {  // it changed the state the spine went on without: again from its place
        place = posPrefix + std::to_string(j) + ".bin";
        return j;
      }
    }
    return -1;
  }
};

int runParallel(char** argv, int jobs, bool timing) {
  auto& T = registry();
  Parent P;
  P.exe = exePath(argv);
  P.jobs = (std::max)(1, jobs);
  P.seen = loadTimes(timesPath(P.exe));
  const char* tmp = std::getenv("TEMP");
  P.base = std::string(tmp ? tmp : ".") + "\\SimTests_" + std::to_string(_getpid()) + "_";

  std::vector<int> tests;
  for (size_t i = 0; i < T.size(); ++i)
    if (selected(T[i])) tests.push_back(static_cast<int>(i));
  std::map<int, Ran> got;
  std::string from;
  // a reader that wrote: everything from it is played again, from the state at its place
  for (int round = 0; !tests.empty(); ++round) {
    std::string place;
    const int bad = P.pass(tests, from, got, round < 4, place);
    for (int i : tests) {
      const Ran& r = got[i];
      if (!r.done || r.text.find("worker process") != std::string::npos) continue;
      Seen& s = P.seen[T[static_cast<size_t>(i)].name];
      s.known = true, s.secs = r.secs, s.read = r.read, s.wrote = r.wrote, s.glob = r.glob;
    }
    if (bad < 0) break;
    tests.erase(tests.begin(), std::find(tests.begin(), tests.end(), bad));
    from = place;
  }

  // in the suite's order, as the serial run prints it
  int pass = 0, fail = 0;
  for (size_t i = 0; i < T.size(); ++i) {
    if (!selected(T[i])) continue;
    const Ran& o = got[static_cast<int>(i)];
    std::fwrite(o.text.data(), 1, o.text.size(), stdout);
    if (timing) std::printf("       [time] %zu %.2f s\n", i, o.secs);
    (o.done && o.ok ? pass : fail)++;
  }
  std::printf("\n%d passed, %d failed\n", pass, fail);
  std::fflush(stdout);
  saveTimes(timesPath(P.exe), P.seen);  // for the next run's plan (a failed write is no matter)
  for (const auto& f : P.files) std::remove(f.c_str()), std::remove((f + ".tmp").c_str());
  return fail ? 1 : 0;
}

// --fresh --jobs N: every test is its own, so each runs in a worker of its own, the longest first (the last run's
// seconds); the output is the serial --fresh run's by construction
int runFreshParallel(char** argv, int jobs, bool timing) {
  auto& T = registry();
  Parent P;
  P.exe = exePath(argv);
  P.jobs = (std::max)(1, jobs);
  P.fresh = true;
  P.seen = loadTimes(timesPath(P.exe));  // (read only: the times file's teams are the suite order's, not --fresh's)
  const char* tmp = std::getenv("TEMP");
  P.base = std::string(tmp ? tmp : ".") + "\\SimTests_" + std::to_string(_getpid()) + "_";
  std::vector<int> tests;
  for (size_t i = 0; i < T.size(); ++i)
    if (selected(T[i])) tests.push_back(static_cast<int>(i));
  auto secsOf = [&](int i) {
    auto it = P.seen.find(T[static_cast<size_t>(i)].name);
    return it != P.seen.end() && it->second.known ? it->second.secs : 1.0;
  };
  std::stable_sort(tests.begin(), tests.end(), [&](int a, int b) { return secsOf(a) > secsOf(b); });
  std::map<int, Ran> got;
  std::mutex gm;
  std::atomic<size_t> next{0};
  std::vector<std::thread> pool;
  for (int w = 0; w < P.jobs; ++w)
    pool.emplace_back([&] {
      for (size_t k; (k = next++) < tests.size();) {
        const int i = tests[k];
        auto r = P.spawn({i}, "", {}, "", {}, "");
        std::lock_guard<std::mutex> lock(gm);
        got[i] = r[i];
      }
    });
  for (auto& th : pool) th.join();
  int pass = 0, fail = 0;
  for (size_t i = 0; i < T.size(); ++i) {
    if (!selected(T[i])) continue;
    const Ran& o = got[static_cast<int>(i)];
    std::fwrite(o.text.data(), 1, o.text.size(), stdout);
    if (timing) std::printf("       [time] %zu %.2f s\n", i, o.secs);
    (o.done && o.ok ? pass : fail)++;
  }
  std::printf("\n%d passed, %d failed\n", pass, fail);
  std::fflush(stdout);
  for (const auto& f : P.files) std::remove(f.c_str());
  return fail ? 1 : 0;
}

void listTests(char** argv) {
  auto& T = registry();
  const auto seen = loadTimes(timesPath(exePath(argv)));
  std::printf("  #   secs  role    read             wrote            test\n");
  for (size_t i = 0; i < T.size(); ++i) {
    auto it = seen.find(T[i].name);
    const Seen s = it != seen.end() ? it->second : Seen{};
    if (!s.known) {
      std::printf("%3zu      ?  spine   ?                ?                %s\n", i, T[i].name);
      continue;
    }
    std::printf("%3zu %6.2f  %-6s  %016llx %016llx %s%s\n", i, s.secs, s.reader() && s.secs >= 0.75 ? "reader" : s.reader() ? "(rdr)" : "spine",
                static_cast<unsigned long long>(s.read), static_cast<unsigned long long>(s.wrote), s.glob ? "[tunes] " : "", T[i].name);
  }
}

int runTests(int argc, char** argv, TrackedLeague& league) {
  bool timing = false, state = false, list = false, haveRun = false;
  Fresh fresh;
  int jobs = 0;
  std::string workerOut, from, posPrefix, afterPrefix;
  std::vector<int> only, skip, snapAfter;
  for (int i = 1; i < argc; ++i) {
    const std::string a = argv[i];
    const bool more = i + 1 < argc;
    if (a == "--timing") timing = true;
    else if (a == "--fresh") fresh.on = true;
    else if (a == "--state") state = true;
    else if (a == "--list") list = true;
    else if (a == "--jobs" && more) jobs = std::atoi(argv[++i]);
    else if (a == "--worker" && more) workerOut = argv[++i];
    else if (a == "--run" && more) only = parseList(argv[++i]), haveRun = true;
    else if (a == "--from" && more) from = argv[++i];
    else if (a == "--skip" && more) skip = parseList(argv[++i]);
    else if (a == "--pos" && more) posPrefix = argv[++i];
    else if (a == "--snapafter" && more) snapAfter = parseList(argv[++i]);
    else if (a == "--after" && more) afterPrefix = argv[++i];
    else {
      std::printf("usage: SimTests [--fresh] [--jobs N] [--list] [--timing] [--state] [--run i,j,k]\n");
      return 2;
    }
  }
  auto& T = registry();
  if (list) return listTests(argv), 0;
  if (!workerOut.empty())
    return runWorker(league, workerOut, only, from, std::set<int>(skip.begin(), skip.end()), posPrefix, std::set<int>(snapAfter.begin(), snapAfter.end()), afterPrefix,
                     fresh);
  if (jobs > 0) return fresh.on ? runFreshParallel(argv, jobs, timing) : runParallel(argv, jobs, timing);
  fresh.take(league);

  // serial: the suite in order (or --run's tests in its order), as it always ran
  std::vector<int> order;
  if (haveRun) order = only;
  else
    for (size_t i = 0; i < T.size(); ++i) order.push_back(static_cast<int>(i));
  for (int i : order) {
    if (i < 0 || i >= static_cast<int>(T.size()) || !selected(T[static_cast<size_t>(i)])) continue;
    fresh.reset(league);
    StateSum pre;
    if (state) pre = stateSum(league), league.touched = 0;
    const auto t0 = std::chrono::steady_clock::now();
    runTest(T[static_cast<size_t>(i)]);
    const double secs = since(t0);
    if (timing) std::printf("       [time] %d %.2f s\n", i, secs);
    if (state) {
      const StateSum post = stateSum(league);
      std::printf("       [state] %d read %016llx wrote %016llx%s\n", i, static_cast<unsigned long long>(league.touched),
                  static_cast<unsigned long long>(changedTeams(pre, post)), pre.glob != post.glob ? " tunes" : "");
    }
  }
  std::printf("\n%d passed, %d failed\n", passCount, failCount);
  return failCount ? 1 : 0;
}

}  // namespace
