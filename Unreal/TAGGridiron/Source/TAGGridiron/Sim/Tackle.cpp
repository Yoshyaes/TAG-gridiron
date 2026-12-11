// Tackles committed at reach time (PlaySim::tks; 2026-11-29).
//
// A tackler and the man with the ball meet once: when the sim's own steering law gets the tackler to his place on the
// carrier Tune::tackleCommitT s ahead, the one roll is made (make / whiff / broken / hit as he throws, the carrier's
// move, a fumble, the momentum's forward fall) with draws keyed to the meeting, so a re-commit reads the same ones. The
// roll picks a motion capture (TackleCaps.h, baked from the pack by Tools/Anim/tackle_table.py) filmed at about this
// approach, whose ball goes down within Tune::tkSpotTol yd of where the momentum would put it, and the sim makes it so:
// the tackler runs a plan to the capture's place on the carrier, the carrier holds his line (a CPU man; a human's stick
// until the freeze), the contact falls on the committed step, then each man is moved on the capture's own root path -
// the ball spotted where the capture first puts ball, knee or elbow on the turf, and every man down for his capture's
// lie and get-up, in the way of the others and moved by nobody. The renderer plays the capture by its key.
// A man who has just caught a pass (or picked it) is his catch's until it is secured (Ent::secureT, Tune::catchSecure after
// the catch): a meeting with him may be committed then, its contact no sooner (2026-12-02).
//
// What it replaced: tryTackle's roll at the contact, the moving pile (stepWrap) and finishTackle's spot, which jumped the
// carrier up to 2.6 yd in the tackle's step; a whiffing defender stunned for a second while his capture lay him down for
// two or three; a man on the turf gliding on at 85 % of his speed a step.
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <string>
#include <vector>

#include "ContactGrade.h"
#include "PlaySim.h"
#include "TackleCaps.h"
#include "WeatherPlay.h"
#include "TackleRecover.h"

namespace tag {

namespace {

using tkcap::Cap;
using tkcap::kCaps;
using tkcap::kNumCaps;
using tkcap::kPath;
using tkcap::Man;

constexpr double kM2Yd = 1.0 / 0.9144;
constexpr double kArmFwdTk = 0.12;  // (PlaySim.cpp's kArmFwd: the arm coming through, the last s of the wind-up)
constexpr double kCarHold = 0.5;    // s a broken tackle's carrier is on his capture's path before he is his own again
constexpr double kByHold = 1.0;     // s at most a tackler the capture keeps on his feet is held on its path
constexpr double kFixT = 0.25;      // s a man's start off the capture's relation is taken out over
constexpr int kSearch = 6;          // steps either side of the first estimate a contact is looked for (0.1 s)
constexpr double kHeadAgree = 45 * kPi / 180;  // run and facing further apart than this: the contact frame is his facing
constexpr double kLateBlock = 0.15;  // s before the contact inside which no blocker picks up a committed tackler
constexpr double kMaxSpotT = 2.0;    // s: a capture that holds the carrier up longer before his ball is down is not picked
constexpr double kMinDownT = 0.1;    // s: a capture whose carrier is down sooner after its contact (down at it) is not picked
constexpr double kStaggerAfter = 0.5;  // s past a stumble's hold its carrier is still off balance (Tune::stumbleTk)

V2 rotv(const V2& v, double h) {
  const double c = std::cos(h), s = std::sin(h);
  return V2{v.x * c - v.y * s, v.x * s + v.y * c};
}
double wrapPi(double a) {
  while (a > kPi) a -= 2 * kPi;
  while (a < -kPi) a += 2 * kPi;
  return a;
}
double degDiff(double a, double b) {
  double d = std::fmod(a - b, 360.0);
  if (d > 180) d -= 360;
  if (d < -180) d += 360;
  return std::fabs(d);
}
uint64_t mixK(uint64_t x) {
  x += 0x9E3779B97F4A7C15ull;
  x = (x ^ (x >> 30)) * 0xBF58476D1CE4E5B9ull;
  x = (x ^ (x >> 27)) * 0x94D049BB133111EBull;
  return x ^ (x >> 31);
}
/** The meeting's draw k (uniform 0..1): the same for every commit of the meeting. */
double uK(uint64_t key, int k) { return (static_cast<double>(mixK(key ^ (static_cast<uint64_t>(k + 1) * 0xD1B54A32D192ED03ull)) >> 11) + 0.5) / 9007199254740992.0; }
double nK(uint64_t key, int k, double mu, double sd) {
  const double u1 = uK(key, k), u2 = uK(key, k + 1000);
  return mu + sd * std::sqrt(-2 * std::log(u1)) * std::cos(2 * kPi * u2);
}
unsigned entKey(const Ent* e) { return static_cast<unsigned>((e->p ? e->p->number : 0) * 2 + (e->side == Side::Def ? 1 : 0)) + 1u; }

const Man& manOf(const Cap& c, int role) { return role == 0 ? c.c : role == 1 ? c.t : c.a; }
bool hasMan(const Man& m) { return m.asset && *m.asset && m.pathN > 0; }
double pathEnd(const Man& m) { return m.pathN > 0 ? kPath[m.path0 + m.pathN - 1].t : 0.0; }
/** His root s after the contact, in the contact frame (m; facing deg), between the 10 Hz samples. */
void pathAt(const Man& m, double s, double& x, double& y, double& f) {
  x = y = f = 0;
  if (m.pathN <= 0) return;
  const tkcap::PathPt* P = kPath + m.path0;
  if (s <= P[0].t) {
    x = P[0].x, y = P[0].y, f = P[0].face;
    return;
  }
  for (int i = 1; i < m.pathN; i++)
    if (s <= P[i].t) {
      const double a = (s - P[i - 1].t) / (std::max)(1e-6, static_cast<double>(P[i].t - P[i - 1].t));
      x = P[i - 1].x + (P[i].x - P[i - 1].x) * a;
      y = P[i - 1].y + (P[i].y - P[i - 1].y) * a;
      double df = P[i].face - P[i - 1].face;
      while (df > 180) df -= 360;
      while (df < -180) df += 360;
      f = P[i - 1].face + df * a;
      return;
    }
  const tkcap::PathPt& L = P[m.pathN - 1];
  x = L.x, y = L.y, f = L.face;
}
V2 pathYd(const Man& m, double s) {
  double x, y, f;
  pathAt(m, s, x, y, f);
  return V2{x * kM2Yd, y * kM2Yd};
}
/** s after the contact he is up again (his capture's lie, then its get-up or the pack's median one); < 0: it keeps him
 *  on his feet. */
double downFor(const Man& m) {
  if (!hasMan(m) || m.downT < 0) return -1;
  const double getUp = m.faceUp == 1 ? tkcap::kGetUpFaceUp : tkcap::kGetUpFaceDown;
  const double up = m.upT > 0 ? m.upT : getUp;
  // (and never before his capture's path has run out - the renderer plays the capture to its end - with the pack's get-up
  // after it when the path leaves him on the turf: his rise inside the capture was cut short of the capture, 165 of 584
  // get-ups late on screen, 2026-11-30)
  const double end = pathEnd(m);
  const bool downAtEnd = m.upT <= 0 || m.lieT >= end;
  return (std::max)((std::max)(0.0, static_cast<double>(m.lieT)) + up, end + (downAtEnd ? getUp : 0.0));
}
/** The carriers' recovery (TackleRecover.h) by kCaps index - empty unless the table is the one written with kCaps (the
 *  same tool run): its rows the same captures, key by key. */
const std::vector<float>& carRec() {
  static const std::vector<float> r = [] {
    std::vector<float> v;
    for (int i = 0; i < kNumCaps && i < tkcap::kNumRec; i++) {
      if (tkcap::kRec[i].kind != kCaps[i].kind || std::strcmp(tkcap::kRec[i].key, kCaps[i].key) != 0) return std::vector<float>();
      v.push_back(tkcap::kRec[i].car);
    }
    return v.size() == static_cast<size_t>(kNumCaps) && v.size() == static_cast<size_t>(tkcap::kNumRec) ? v : std::vector<float>();
  }();
  return r;
}
/** s a carrier the capture keeps on his feet is held on its path: the capture's own recovery (Tune::carRecover; a
 *  stumble's always), else kCarHold. */
double carHoldFor(int ci) {
  const std::vector<float>& r = carRec();
  if (ci < 0 || ci >= kNumCaps || (tune().carRecover <= 0 && kCaps[ci].kind != tkcap::Stumble) || static_cast<size_t>(ci) >= r.size() || r[static_cast<size_t>(ci)] < 0) return kCarHold;
  return clamp(static_cast<double>(r[static_cast<size_t>(ci)]), tune().carRecMin, tune().carRecMax);
}
int moveSub(Move m) {
  switch (m) {
    case Move::Truck: return 1;
    case Move::StiffArm: return 2;
    case Move::Spin: return 3;
    case Move::Hurdle: return 4;
    case Move::Juke: return 5;
    default: return 0;
  }
}

// ---- telemetry (TAG_TK_STATS=1): what the commits did, printed at exit
struct TkStats {
  bool on = std::getenv("TAG_TK_STATS") != nullptr;
  long commits = 0, meetings = 0, recommits = 0, changed = 0, cancelled = 0, contacts = 0, noFit = 0, now = 0, gangs = 0, maskMiss = 0, faceHead = 0, faceHeadQb = 0;
  long secureHeld = 0, secureNotNow = 0;  // meetings on a man securing his catch (contact held to it); arms / dives not made on him then
  std::map<std::string, long> why, fate, kind;
  std::map<std::string, long> grade, late;  // players' presses graded at their contacts ("<move> <band> <result>"); presses inside the freeze
  std::vector<double> resCar, resBy, resByNow, resArm, resDive, resReach, fitErr, lead, spotT, downBy;
  static double pct(std::vector<double> v, double q) {
    if (v.empty()) return 0;
    std::sort(v.begin(), v.end());
    return v[(std::min)(v.size() - 1, static_cast<size_t>(q * (v.size() - 1) + 0.5))];
  }
  ~TkStats() {
    if (!on || !meetings) return;
    std::printf("tackle commits: %ld meetings (%ld commits, %ld re-commits of which %ld changed it, %ld called off), %ld contacts; %ld committed in reach with no run to make (arm, dive, already there); %ld gang captures; %ld spots outside the tolerance; %ld picks with none of the kind loaded; the contact laid on his facing, not his run, %ld (the quarterback %ld)\n",
                meetings, commits, recommits, changed, cancelled, contacts, now, gangs, noFit, maskMiss, faceHead, faceHeadQb);
    std::printf("  on a man securing his catch: %ld meetings committed with the contact at his catch secured or later, %ld arm / dive tackles not made on him then\n", secureHeld, secureNotNow);
    std::printf("  why:");
    for (auto& kv : why) std::printf(" [%s] %ld", kv.first.c_str(), kv.second);
    std::printf("\n  fates:");
    for (auto& kv : fate) std::printf(" %s %ld", kv.first.c_str(), kv.second);
    std::printf("\n  capture kinds:");
    for (auto& kv : kind) std::printf(" %s %ld", kv.first.c_str(), kv.second);
    if (!grade.empty() || !late.empty()) {
      std::printf("\n  players' presses graded:");
      for (auto& kv : grade) std::printf(" [%s] %ld", kv.first.c_str(), kv.second);
      std::printf("\n  pressed inside the freeze:");
      for (auto& kv : late) std::printf(" [%s] %ld", kv.first.c_str(), kv.second);
    }
    std::printf("\n  at the contact, off the committed place (yd): carrier p50 %.3f p90 %.3f p99 %.3f max %.3f; tackler off the capture's relation, run to it (%zu) p50 %.3f p90 %.3f p99 %.3f max %.3f, committed where he was (%zu) p50 %.3f p90 %.3f max %.3f\n",
                pct(resCar, 0.5), pct(resCar, 0.9), pct(resCar, 0.99), pct(resCar, 1), resBy.size(), pct(resBy, 0.5), pct(resBy, 0.9), pct(resBy, 0.99), pct(resBy, 1),
                resByNow.size(), pct(resByNow, 0.5), pct(resByNow, 0.9), pct(resByNow, 1));
    std::printf("    (where he was: a blocked man's arm %zu p50 %.2f p90 %.2f, a dive %zu p50 %.2f p90 %.2f, in reach with no run %zu p50 %.2f p90 %.2f)\n", resArm.size(), pct(resArm, 0.5), pct(resArm, 0.9),
                resDive.size(), pct(resDive, 0.5), pct(resDive, 0.9), resReach.size(), pct(resReach, 0.5), pct(resReach, 0.9));
    {
      // (a human's window: from the commit to Tune::tkFreezeHuman s before the contact - as if every meeting had one)
      long shut = 0;
      for (const double l : lead) shut += l <= tune().tkFreezeHuman + 1e-9;
      std::printf("  the window a human would have (commit to the freeze, %.2f s before the contact): p50 %.2f s, none on %.1f%% of meetings\n", tune().tkFreezeHuman, (std::max)(0.0, pct(lead, 0.5) - tune().tkFreezeHuman),
                  100.0 * shut / (std::max)(static_cast<size_t>(1), lead.size()));
    }
    std::printf("  the capture's spot against the momentum's (yd): p50 %.2f p90 %.2f max %.2f; commit lead (s) p50 %.2f p10 %.2f; ball down after the contact (s) p50 %.2f p90 %.2f; tackler down (s) p50 %.2f p90 %.2f\n",
                pct(fitErr, 0.5), pct(fitErr, 0.9), pct(fitErr, 1), pct(lead, 0.5), pct(lead, 0.1), pct(spotT, 0.5), pct(spotT, 0.9), pct(downBy, 0.5), pct(downBy, 0.9));
  }
} gTk;

const char* kindName(int k) {
  static const char* n[] = {"tackle", "sack", "whiff", "broken", "stumble", "gang"};
  return k >= 0 && k < 6 ? n[k] : "?";
}
const char* fateName(int f) {
  static const char* n[] = {"off", "down", "whiff", "broken", "hit-throw"};
  return f >= 0 && f < 5 ? n[f] : "?";
}

/** The captures of a kind (sub < 0 any, else that sub's if it has any), each with how near it was filmed to this
 *  approach - tier 0 within Tune::tkAngTol of the tackler's bearing from the carrier (deg) and 3 m/s of the carrier's
 *  speed, 1 within twice the angle, 2 the rest - in the meeting's draw order. Only the ones the presentation has loaded
 *  (PlaySim::captureMask); a kind with none loaded from the whole table when fallback is set, else none. */
bool capLoaded(int i) {
  const std::vector<uint8_t>& M = PlaySim::captureMask;
  return M.empty() || (static_cast<size_t>(i) < M.size() && M[static_cast<size_t>(i)] != 0);
}
std::vector<std::pair<int, int>> clipsFor(int kind, int sub, bool noDive, double bearing, double carMs, double angTol, uint64_t key, bool fallback = true) {
  std::vector<std::pair<int, int>> out;
  for (int masked = 1; masked >= (fallback ? 0 : 1) && out.empty(); masked--)
  for (int pass = 0; pass < 2 && out.empty(); pass++) {
    const int want = pass == 0 ? sub : -1;
    for (int i = 0; i < kNumCaps; i++) {
      const Cap& c = kCaps[i];
      if (c.kind != kind || (want >= 0 && c.sub != want) || (noDive && c.kind == tkcap::Tackle && c.sub == 5)) continue;
      if (masked && !capLoaded(i)) continue;
      if (!hasMan(c.t)) continue;
      // (a capture that holds the carrier up past kMaxSpotT before his ball is down is no tackle's: the whistle waits on it)
      if ((kind == tkcap::Tackle || kind == tkcap::Sack || kind == tkcap::Gang) && c.spotT > kMaxSpotT) continue;
      // (nor one whose carrier is already down at its contact - his pelvis under 0.45 m there, downT 0: a meeting's carrier is
      // on his feet; 4 tackles, Tackle_Breakdown_D2_Sep13_3417_2_CON among them, round 3e)
      if ((kind == tkcap::Tackle || kind == tkcap::Sack || kind == tkcap::Gang) && hasMan(c.c) && c.c.downT >= 0 && c.c.downT < kMinDownT) continue;
      const double da = kind == tkcap::Whiff ? 0.0 : degDiff(c.appAng, bearing);
      const bool spd = kind == tkcap::Whiff || !hasMan(c.c) || std::fabs(c.c.speed - carMs) <= 3.0;
      out.push_back(std::make_pair(da <= angTol && spd ? 0 : da <= angTol * 2 ? 1 : 2, i));
    }
  }
  std::stable_sort(out.begin(), out.end(), [key](const std::pair<int, int>& a, const std::pair<int, int>& b) {
    return mixK(key ^ (static_cast<uint64_t>(a.second) * 0x9E3779B97F4A7C15ull)) < mixK(key ^ (static_cast<uint64_t>(b.second) * 0x9E3779B97F4A7C15ull));
  });
  if (!out.empty() && !capLoaded(out[0].second)) gTk.maskMiss++;
  return out;
}

/** A stumble's capture for the carrier (Tune::stumbleP): a loaded Stumble that keeps him on his feet and has him back in
 *  his stride inside it (TackleRecover.h), filmed within 3 m/s of his speed - on the tackler's side (its sub: front 0,
 *  behind 2, his right 3, his left 4, tackle_table.py dcode_sub) where one is, the meeting's draw among those; -1 none. */
int stumbleFor(double bearing, double carMs, uint64_t key) {
  if (carRec().empty()) return -1;
  const double a = std::fabs(bearing);
  const int side = a <= 67.5 ? 0 : a >= 112.5 ? 2 : bearing > 0 ? 4 : 3;
  int best = -1, bestTier = 9;
  uint64_t bestH = 0;
  for (int i = 0; i < kNumCaps; i++) {
    const Cap& c = kCaps[i];
    if (c.kind != tkcap::Stumble || !hasMan(c.c) || c.c.downT >= 0 || !tkcap::kRec[i].carOk || !capLoaded(i)) continue;
    if (std::fabs(c.c.speed - carMs) > 3.0) continue;
    const int tier = c.sub == side ? 0 : 1;
    const uint64_t h = mixK(key ^ (static_cast<uint64_t>(i) * 0x9E3779B97F4A7C15ull));
    if (tier < bestTier || (tier == bestTier && h < bestH)) best = i, bestTier = tier, bestH = h;
  }
  return best;
}

}  // namespace

// ------------------------------------------------------------------ the loaded captures
std::vector<uint8_t> PlaySim::captureMask;

double PlaySim::captureDownFor(int ci, int role) { return ci < 0 || ci >= kNumCaps ? -1.0 : downFor(manOf(kCaps[ci], role)); }

bool PlaySim::tkLateLock(const Ent* e) const {
  for (const TackleCommit& k : tks)
    if (!k.tkDone && k.tkFate != 0 && (k.tkBy == e || k.tkAssist == e) && k.tkT - t < kLateBlock + 1e-9) return true;
  return false;
}

int PlaySim::capturesLoaded(int kind, int sub) {
  int n = 0;
  for (int i = 0; i < kNumCaps; i++)
    if (kCaps[i].kind == kind && (sub < 0 || kCaps[i].sub == sub) && hasMan(kCaps[i].t) && capLoaded(i)) n++;
  return n;
}

// ------------------------------------------------------------------ the open meeting, the plans
PlaySim::TackleCommit* PlaySim::tkOpen(const Ent* e) {
  for (TackleCommit& k : tks) {
    if (k.tkFate == 0) continue;
    if (!k.tkDone && (k.tkCar == e || k.tkBy == e || k.tkAssist == e)) return &k;
    if (k.tkDone && k.tkAssist == e && !k.asStarted) return &k;  // (the assist still on his way in)
  }
  return nullptr;
}
const PlaySim::TackleCommit* PlaySim::tkOpen(const Ent* e) const { return const_cast<PlaySim*>(this)->tkOpen(e); }

const PlaySim::PlanMan* PlaySim::tkPlanOf(const Ent* e) const {
  for (const PlanMan& pm : tkPlans_)
    if (pm.on && pm.e == e) return &pm;
  return nullptr;
}

void PlaySim::tkCancel(TackleCommit& k, const char* why) {
  k.tkRev++;
  k.tkWhy = why;
  k.tkFate = 0;
  k.tkDone = true;
  for (PlanMan& pm : tkPlans_)
    if (pm.e == k.tkBy || pm.e == k.tkAssist) pm.on = false;
  gTk.cancelled++;
  gTk.why[why]++;
}

// ------------------------------------------------------------------ the commit
bool PlaySim::tkMeet(TackleCommit& k, Ent* d, Ent* c, int n0, bool arm, bool dive, bool now) {
  const double dt = SIM_DT, bt = baseT();
  // a man who has just caught the ball: the contact no sooner than his catch is secured (Ent::secureT, Tune::catchSecure) -
  // the first step it may fall on. A blocked man's arm and a dive are at once: not on him until then
  const int nFloor = c->secureT > bt + 1e-9 ? static_cast<int>(std::ceil((c->secureT - bt) / dt - 1e-6)) : 0;
  if ((arm || dive) && nFloor > 1) {
    gTk.secureNotNow++;
    return false;
  }
  const bool first = k.key == 0;
  if (first) {
    // the meeting's draws: off the play's tackle key and the two men (and how often they have met), not the play's stream
    if (tkPlayKey_ == 0) tkPlayKey_ = (static_cast<uint64_t>(rng.next() * 4294967295.0) << 21) | 1u;
    // (a meeting called off before its contact is the same meeting when they meet again: the same draws, no new roll)
    int met = 0;
    for (const TackleCommit& o : tks)
      if (o.tkBy == d && o.tkCar == c && o.tkDone && o.tkFate != 0) met++;
    k.key = mixK(tkPlayKey_ ^ (static_cast<uint64_t>(entKey(d)) << 32) ^ (static_cast<uint64_t>(entKey(c)) << 12) ^ static_cast<uint64_t>(met));
  }
  // a CPU carrier with a man closing on him: his move, now - its chance the AI's per-step one over the window
  // (thinkCarrier's), so his line to the contact has it
  if (first && !c->userControlled && c->hasBall && c->move == Move::None && !c->protecting && c->animT > 0.8 && !now && c != qb) {
    const V2 rel = sub(d->pos, c->pos);
    const double gd = goalDir(c);
    const double ahead = rel.x * gd;
    const double per = 0.004 + (std::max)(0.0, c->r().elusiveness - 60) * 0.0003;
    if (ahead > 0.8 && ahead < 4.0 && std::fabs(rel.y) < 2.0 && uK(k.key, 40) < 1 - std::pow(1 - per, (std::max)(1, n0))) {
      const Move m = uK(k.key, 41) < 0.3 ? Move::Juke : suggestMove(c);
      if (m != Move::None) startMove(c, m);
    }
  }
  const bool qbT = qbTracked(c);
  k.hold = c->want;
  // the carrier's line: his want held through move()'s law (the quarterback's on his action's path)
  // (a human's man in it: committed further out, so he has his window - Tune::tkCommitHuman)
  const bool humanIn = c->userControlled || d->userControlled;
  const double commitT = humanIn ? tune().tkCommitHuman : tune().tackleCommitT;
  const int nMax = (std::max)((std::max)(1, (std::min)(n0 + 2 * kSearch, static_cast<int>(std::lround((commitT + 0.1) / dt)))), nFloor > 0 ? nFloor + 2 * kSearch : 0);
  std::vector<V2> P, V;
  {
    V2 p = c->pos, v = c->vel, ir = c->impulseRate;
    double it = c->impulseT, sprint = c->sprintT;
    P.push_back(p), V.push_back(v);
    for (int i = 1; i <= nMax; i++) {
      const double T = bt + i * dt;
      if (qbT) {
        // (on his action's path - back onto it at kQbTrackMax at most when a bump has him off it, as move() takes him: he
        // was put on it at once, and a quarterback bumped 0.26 yd off it one step before the contact met it off his line)
        const V2 pv = qbAct.velAt(T);
        v = scale(sub(qbAct.posAt(T), p), 1.0 / dt);
        const V2 dv = sub(v, pv);
        if (len(dv) > kQbTrackMax) v = add(pv, scale(norm(dv), kQbTrackMax));
        p = add(p, scale(v, dt));
      } else {
        v = steerLaw(c, v, k.hold, dt, nullptr);
        if (it > 0) {
          v = add(v, scale(ir, (std::min)(dt, it)));
          it -= dt;
        }
        const double ns = len(v);
        if (ns > c->vmax * 0.85) sprint += dt;
        const double fade = c->hasBall && c->state == EntState::Carrier ? (std::max)(0.86, 0.96 - (std::max)(0.0, sprint - 2.5) * (0.04 - c->r().stamina * 0.0002)) : 1;
        if (ns > c->vmax * fade) v = scale(v, c->vmax * fade / ns);
        p = add(p, scale(v, dt));
      }
      P.push_back(p), V.push_back(v);
    }
  }
  // a tackler's run to a place on the carrier at step n, by the sim's own law (move() runs it): where it gets him
  auto runTo = [&](Ent* who, const V2& spot, int n, PlanMan& q, std::vector<V2>* path, V2& endV) {
    q = PlanMan{};
    q.e = who;
    q.on = true;
    q.spot = spot;
    q.T = bt + n * dt;
    q.goT = bt;
    q.hold = who->vel;
    V2 p = who->pos, v = who->vel, ir = who->impulseRate;
    double it = who->impulseT;
    size_t idx = who->routeIdx;
    if (path) path->assign(1, p);
    for (int i = 0; i < n; i++) {
      const V2 w = planWantAt(q, who, p, v, bt + i * dt, idx, 0.0);
      v = steerLaw(who, v, w, dt, nullptr);
      if (it > 0) {
        v = add(v, scale(ir, (std::min)(dt, it)));
        it -= dt;
      }
      const double ns = len(v);
      if (ns > who->vmax) v = scale(v, who->vmax / ns);
      p = add(p, scale(v, dt));
      if (path) path->push_back(p);
    }
    endV = v;
    return dist(p, spot);
  };
  // ---- the roll, on the contact's geometry about n0 steps ahead (the old tryTackle's odds, read once)
  const int nr = (std::min)(nMax, (std::max)((std::max)(1, n0), nFloor));
  const V2 Pc = P[static_cast<size_t>(nr)], Vc = V[static_cast<size_t>(nr)];
  const double gd = goalDir(c);
  const V2 rel = len(sub(d->pos, Pc)) > 1e-6 ? norm(sub(d->pos, Pc)) : V2{-gd, 0};
  // (the contact frame's heading: his run - or the way he faces when the two disagree by more than kHeadAgree: a quarterback
  // backpedalling in his drop, a carrier strafing or backing up - the capture is laid, and its approach read, on that)
  auto headOf = [&](const V2& v) {
    if (len(v) <= 0.4) return c->face;
    const double hv = angleOf(v);
    return std::fabs(std::remainder(hv - c->face, 2 * kPi)) > kHeadAgree ? c->face : hv;
  };
  const V2 cdir = len(Vc) > 0.5 ? norm(Vc) : V2{gd, 0};
  const double facing = dot(rel, cdir);  // +1 = the tackler in front
  const double mc = c->mass, md = d->mass, vc = len(Vc), vd = d->speed();
  const double carrierSkill = facing > 0.3 ? c->r().breakTackle * 0.6 + c->r().strength * 0.4 : c->r().elusiveness * 0.7 + c->r().agility * 0.3;
  const bool dropback = cfg.offPlay->type != PlayType::Run;
  const bool isSack = dropback && c == qb && c->pos.x < los && !passThrown && !scramble;
  int gang = 1;
  for (Ent* o : defendersOf(c))
    if (o != d && o->free() && o->capIdx < 0 && dist(add(o->pos, scale(o->vel, nr * dt)), Pc) < c->radius + o->radius + tune().tackleReach + 0.3) gang++;
  double x = tune().tackleBase + (d->r().tackling - 70) / 13 - (carrierSkill - 70) / 15;
  x += facing > 0.3 ? 0.35 : facing < -0.3 ? -0.55 : 0;
  x += -std::log(mc / md) * 1.4;
  x += -(vc / (std::max)(1.0, c->vmax)) * 0.35 + (vd / (std::max)(1.0, d->vmax)) * 0.2;
  x += (gang - 1) * 0.9;
  if (arm) x -= isSack ? 1.1 : tune().armPen;  // (a sack's arm is the pass rush's own, fitted with it)
  if (dive) x -= 1.3;
  if (isSack) x += 0.6;
  if (c->moveOn(Move::Juke)) x -= 0.6 + (std::max)(0.0, c->r().elusiveness - 70) * 0.02;
  if (c->userControlled && inputOf(c).juke) x -= 0.4;
  // a strip attempt (R1): he punches at the ball, not wraps the man - the carrier goes down less often, the ball comes
  // out far more often. Covered up, the carrier just goes down.
  const bool strip = d->stripT > 0;
  if (strip) x -= 0.9;
  if (c->protecting) x += 0.15;
  x += moveTackleAdj(d, c, facing, arm, dive);
  x += d->fx.tackleAdj + (facing > 0.3 ? c->fx.powerAdj : c->fx.elusAdj);
  if (c->move != Move::None && c->moveOn(c->move)) x += c->fx.moveAdj;
  if (isSack) x += d->fx.sackFinish + c->fx.qbEscape;
  if (abilOn_) x += tune().abilTackle;
  // a player's press graded (Sim/ContactInput.inl): its timing and angle scale what the move's window gave the roll
  if (const double gs = tkGradeRoll(k, d, c, Pc, facing, bt + nr * dt, arm, dive, isSack); gs != 0) x += gs;
  // (a carrier still off balance from a stumble: easier to bring down - Tune::stumbleTk, only with stumbles in play)
  if (tune().stumbleP > 0 && c->staggerT > bt) x += tune().stumbleTk;
  const double p = sigmoid(x);
  if (first && tackleLog) tackleLog->push_back(TackleLogEntry{p, facing, dive, arm, gang, c->pos.x - los, vc, c->move != Move::None && c->moveOn(c->move)});
  Move won = Move::None;
  for (Move m : {Move::Truck, Move::StiffArm, Move::Spin, Move::Hurdle, Move::Juke})
    if (c->moveOn(m)) {
      won = m;
      break;
    }
  // (a re-commit for anything but a human's input keeps what was rolled: a bump changes where, not what)
  const bool keep = !first && k.keepFate != 0;
  int fate = (keep ? k.keepFate == 1 || k.keepFate == 4 : uK(k.key, 1) < p) ? 1 : 3;
  double target = 0, latY = 0;
  bool fumbleIt = false;
  bool bigHit = false;
  if (fate == 1) {
    // the throw already on its way out: hit as he throws (the arm coming through), or gone before he gets there
    if (isSack && pendingThrow && ball.holder == c) {
      const double T0 = bt + nr * dt;
      if (pendingThrow->at < T0 - 1e-9) return false;  // (it is out before the contact: no meeting)
      if (T0 >= pendingThrow->at - kArmFwdTk - 1e-9) fate = 4;
    }
  }
  if (fate == 1) {
    // the momentum's forward fall, and the pile's drive (yards after contact unless gang-tackled): where the ball goes
    // down - the capture picked must put it within Tune::tkSpotTol of it
    const V2 vdv = len(d->vel) > 0.3 ? d->vel : scale(scale(rel, -1.0), vd);
    const V2 vComb = scale(add(scale(Vc, mc), scale(vdv, md)), 1 / (mc + md));
    double fall = vComb.x * gd * 0.38 + (c->r().strength - d->r().strength) * 0.006 + nK(k.key, 2, tune().fallMu, 0.35);
    fall = clamp(fall, -1.5, 2.6);
    if (isSack) fall = (std::min)(fall, 0.3);
    double drive = 0;
    int help = 0;
    Ent* helper = nullptr;
    for (Ent* o : defendersOf(c))
      if (o != d && o->free() && o->capIdx < 0 && dist(add(o->pos, scale(o->vel, nr * dt)), Pc) < 2.2) help++, helper = helper ? helper : o;
    if (!isSack && vComb.x * gd > -1) {
      const double mu = tune().driveBase + (c->r().breakTackle * 0.5 + c->r().strength * 0.5 - d->r().tackling) * 0.025 + (mc - md) * 0.012 + vc * 0.07 - help * 0.55 -
                        (facing > 0.3 ? 0.25 : 0) - (d->moveOn(Move::Cut) ? 0.8 : 0) + (c->moveOn(Move::Truck) && facing > 0.2 ? 0.5 : 0) + c->fx.driveAdd - d->fx.stopDrive +
                        grade::driveAdd(k.grBy);
      drive = clamp(nK(k.key, 3, mu, 0.75), 0, 4);
    }
    if (strip) drive = 0;
    // (the pile is stopped by the next man in: the drive goes on at a hard walk only until the first pursuer gets there -
    // the moving pile's own end, read at the commit)
    if (drive > 0) {
      const double pileV = 2.2 + (c->r().strength - 60) * 0.015;
      double tHelp = 1e9;
      for (Ent* o : defendersOf(c)) {
        if (o == d || !o->free() || o->capIdx >= 0) continue;
        // (his read of it first, then his run at the moving pile: it comes to a man in front of it, goes from one behind)
        const V2 r = sub(o->pos, Pc);
        const double rl = len(r);
        const double toward = rl > 1e-6 ? -r.x * gd / rl : 0.0;
        const double close = (std::max)(0.5, o->vmax * 0.9 + pileV * toward);
        const double ta = 0.2 + (rl - (c->radius + o->radius + 0.35)) / close - nr * dt;
        tHelp = (std::min)(tHelp, (std::max)(0.0, ta));
      }
      drive = (std::min)(drive, tHelp * pileV);
    }
    // (a player's hit stick graded poor is no big hit: it lands, without the power)
    if (d->moveOn(Move::Hit) && facing > -0.3 && !isSack && (k.grBy.band == grade::None || k.grBy.q >= grade::kBigQ)) {
      drive = 0;
      fall = (std::min)(fall, 0.2) - 0.4;
      bigHit = true;
    }
    if (cfg.offPlay->run && cfg.offPlay->run->style == RunStyle::Sneak && c == qb) fall += 0.9 + uK(k.key, 9) * 0.8 + (c->r().strength - 60) * 0.01;
    // a wrapped carrier still driving: his one chance to tear out of it (the moving pile's mid-drive roll, read here)
    if (drive > 0.4 && !cfg.kick && !help && tune().wrapBreak > 0) {
      double pb = tune().wrapBreak + (c->r().breakTackle - 70) * 0.004 + (c->r().strength - d->r().tackling) * 0.002 + (arm ? 0.05 : 0) + c->fx.wrapBreak;
      if (c->userControlled) pb *= (inputOf(c).juke || inputOf(c).stickMove != Move::None || c->move != Move::None) ? 2.2 : 0.5;
      if (k.grBy.move == static_cast<int>(Move::Wrap)) pb *= grade::kWrapBreakK;
      if (uK(k.key, 4) < clamp(pb, 0.005, 0.3)) fate = 3;
    }
    target = fall + drive;
    latY = vComb.y * 0.25;
    if (fate == 1) {
      // a fumble at the hit (finishTackle's odds), or the second man's punch at the ball while the first holds him up
      const double hit = (md * vd) / 900;
      // (a player's tackling press: its own share - the hit stick's by its grade, Sim/ContactGrade.h)
      const double hitF = k.grBy.move != 0 ? grade::fumbleK(k.grBy) : d->moveOn(Move::Hit) ? 2.4 : 1;
      const double moveF = hitF * (c->moveOn(Move::Spin) ? 1.5 : 1) * (c->moveOn(Move::Hurdle) && !dive ? 1.8 : 1) * (strip ? 4.5 : 1) *
                           (c->protecting ? 0.25 : 1);
      const double pf = 0.0118 * std::exp((70 - c->r().carrying) / 16) * (0.6 + hit) * (isSack ? 3.5 : 1) * (cfg.weather.precip != Precip::None ? 1.3 * wxFumbleGrip(cfg.weather) : 1) *
                        (cfg.kick ? 0.12 : 1) * moveF * c->fx.fumble * d->fx.hitFumble * tune().fumbleK;
      k.tkPf = pf, k.tkPfHit = hitF;
      fumbleIt = uK(k.key, 6) < pf && !(isSack && uK(k.key, 7) < 0.3);
      if (!fumbleIt && helper && drive > 0.4 && uK(k.key, 5) < 0.03 + (helper->r().tackling - 70) * 0.0006) fumbleIt = true;
    }
  }
  // a miss: through contact (his move, his power) or never touched (a dive, a whiff)
  if (fate == 3 && (dive || (won == Move::None && uK(k.key, 8) < grade::whiffShare(k.grBy)))) fate = 2;
  // (a hit as he throws stays one while his throw is on - a bump re-basing his action re-picks the contact's step, and that
  // turned 4 back into a sack, 3f; tkContact makes it a sack at the hit if he held it)
  if (keep && !(k.keepFate == 4 && fate == 1 && !pendingThrow)) fate = k.keepFate;
  // balance as a committed fate (Tune::stumbleP): a glancing contact - from his side or behind - broken by no move of his
  // staggers him: a Stumble capture's path for its recovery, picked below with the contact's step. Its own draw (the
  // meeting's, so a re-commit reads the same one); not read with stumbles out of play
  const bool stumble = fate == 3 && won == Move::None && !isSack && facing <= 0.3 && tune().stumbleP > 0 && uK(k.key, 12) < tune().stumbleP;
  // ---- the capture, and the contact's step: the first, about n0, his legs get him to its place for
  int kind = fate == 1 ? (isSack ? tkcap::Sack : tkcap::Tackle) : fate == 4 ? tkcap::Sack : fate == 3 ? tkcap::Broken : tkcap::Whiff;
  const int subW = fate == 1 && dive && kind == tkcap::Tackle ? 5 : fate == 3 ? moveSub(won) : -1;
  // (the steps from a little before the estimate on: the first his legs get him to the capture's place for)
  // (in reach already: the first step his legs get him to its place in, else at once where he is; a blocked man's arm
  // and a dive at once. None before nFloor: on a man still securing his catch, the first step his legs get him there for
  // from it on - with no committing him where he is, a step away, until it has come)
  std::vector<std::pair<int, bool>> order;
  if (arm || dive) order.push_back(std::make_pair(1, false));
  else if (now) {
    const int n1 = (std::max)(1, nFloor);
    for (int n = n1; n <= (std::min)(n1 + 11, nMax); n++) order.push_back(std::make_pair(n, true));
    if (nFloor <= 1) order.push_back(std::make_pair(1, false));
  } else
    for (int n = (std::max)((std::max)(1, n0 - kSearch), nFloor); n <= nMax; n++) order.push_back(std::make_pair(n, true));
  int bestCi = -1, bestN = -1;
  bool bestRun = true;
  double bestErr = 0;
  V2 bestSpotD{0, 0}, bestVd{0, 0};
  std::vector<V2> bestPath;
  Ent* assist = nullptr;
  int assistN = -1;
  V2 assistSpot{0, 0};
  for (const auto& on : order) {
    const int n = on.first;
    const bool run = on.second;
    const V2 Pn = P[static_cast<size_t>(n)], Vn = V[static_cast<size_t>(n)];
    const double H = headOf(Vn);
    const double bearing = wrapPi(angleOf(sub(d->pos, Pn)) - H) * 180 / kPi;
    const double carMs = len(Vn) * 0.9144;
    int kindN = kind;
    std::vector<std::pair<int, int>> cl = clipsFor(kindN, subW, fate == 1 && !dive, bearing, carMs, tune().tkAngTol, k.key);
    if (cl.empty() && kindN == tkcap::Whiff) kindN = tkcap::Broken, cl = clipsFor(kindN, -1, false, bearing, carMs, tune().tkAngTol, k.key);
    if (cl.empty()) continue;
    // the momentum's spot against each capture's - on the yards (his forward progress toward his goal; across the field
    // the capture's own) - and the approach: inside the tolerance the nearest-filmed tier first in the draw's order, past
    // it the nearest spot first (the cheap part first: his run is checked for the first few)
    auto fwdErr = [&](const Cap& cp) { return cp.spotT >= 0 ? std::fabs(rotv(V2{cp.spotX * kM2Yd, cp.spotY * kM2Yd}, H).x * gd - target) : 9.0; };
    std::vector<std::pair<double, int>> fit;
    for (size_t r = 0; r < cl.size(); r++) {
      const Cap& cp = kCaps[cl[r].second];
      const double err = fate != 1 ? 0.0 : fwdErr(cp);
      double score = err <= tune().tkSpotTol ? cl[r].first + static_cast<double>(r) * 1e-6 : 10.0 + err + cl[r].first * 0.25;
      // (committed where he is: the capture whose place on the carrier is nearest his own)
      if (!run && kindN != tkcap::Whiff) score = (err <= tune().tkSpotTol ? 0.0 : 5.0 + err) + dist(d->pos, add(Pn, rotv(V2{cp.offX * kM2Yd, cp.offY * kM2Yd}, H)));
      if (!first && cl[r].second == k.prevClip) score = -1;  // (a re-commit keeps its capture if it still can)
      fit.push_back(std::make_pair(score, cl[r].second));
    }
    std::stable_sort(fit.begin(), fit.end());
    int tried = 0;
    for (const auto& fr : fit) {
      if (tried++ >= 16) break;
      const Cap& cp = kCaps[fr.second];
      // (a whiff is his own lunge: to within 0.9 yd of the carrier, on his side; else the capture's place on him)
      const V2 spotD = kindN == tkcap::Whiff ? add(Pn, scale(rel, 0.9)) : add(Pn, rotv(V2{cp.offX * kM2Yd, cp.offY * kM2Yd}, H));
      PlanMan q;
      std::vector<V2> path(1, d->pos);
      V2 endV = d->vel;
      const double miss = run ? runTo(d, spotD, n, q, &path, endV) : 0.0;
      if (miss > 0.1) continue;
      bestCi = fr.second, bestN = n, bestSpotD = spotD, bestVd = endV, bestPath = path, kind = kindN, bestRun = run;
      bestErr = fate != 1 ? 0.0 : fwdErr(cp);
      break;
    }
    if (bestCi >= 0) break;
  }
  if (bestCi < 0) return false;
  // a second man in on it (a gang capture's third): one who can be at the capture's place for him at its hit
  if (fate == 1 && kind == tkcap::Tackle) {
    const V2 Pn = P[static_cast<size_t>(bestN)], Vn = V[static_cast<size_t>(bestN)];
    const double H = headOf(Vn);
    const double bearing = wrapPi(angleOf(sub(d->pos, Pn)) - H) * 180 / kPi;
    for (Ent* o : defendersOf(c)) {
      if (o == d || !o->free() || o->capIdx >= 0 || o->tackleCd > 0 || tkOpen(o)) continue;
      if (dist(o->pos, Pn) > o->vmax * (bestN * SIM_DT + 0.6) + 1.0 || dist(o->pos, Pn) > 6.0) continue;
      const std::vector<std::pair<int, int>> gl = clipsFor(tkcap::Gang, -1, false, bearing, len(Vn) * 0.9144, tune().tkAngTol, k.key ^ 0x77, false);
      int tried = 0;
      for (const auto& gp : gl) {
        const int gi = gp.second;
        const Cap& cp = kCaps[gi];
        if (!hasMan(cp.a) || cp.aHit < 0 || cp.spotT < 0 || gp.first > 1) continue;
        if (std::fabs(rotv(V2{cp.spotX * kM2Yd, cp.spotY * kM2Yd}, H).x * gd - target) > tune().tkSpotTol) continue;
        if (tried++ >= 8) break;
        const V2 spotD = add(Pn, rotv(V2{cp.offX * kM2Yd, cp.offY * kM2Yd}, H));
        PlanMan q;
        std::vector<V2> path;
        V2 endV{0, 0};
        if (runTo(d, spotD, bestN, q, &path, endV) > 0.1) continue;
        const int na = bestN + static_cast<int>(std::lround(cp.aHit / SIM_DT));
        const V2 aSpot = add(Pn, rotv(pathYd(cp.a, cp.aHit), H));
        PlanMan qa;
        V2 endA{0, 0};
        if (runTo(o, aSpot, na, qa, nullptr, endA) > 0.1) continue;
        bestCi = gi, kind = tkcap::Gang, bestSpotD = spotD, bestVd = endV, bestPath = path,
        bestErr = std::fabs(rotv(V2{cp.spotX * kM2Yd, cp.spotY * kM2Yd}, H).x * gd - target);
        assist = o, assistN = na, assistSpot = aSpot;
        break;
      }
      if (assist) break;
    }
  }
  // ---- the commitment
  const Cap& cp = kCaps[bestCi];
  const V2 Pn = P[static_cast<size_t>(bestN)], Vn = V[static_cast<size_t>(bestN)];
  const double H = kind == tkcap::Whiff ? (len(bestVd) > 0.4 ? angleOf(bestVd) : d->face) : headOf(Vn);
  const int fatePrev = k.tkFate;
  Ent* const byPrev = k.tkBy;
  const int clipPrev = k.tkClip;
  Ent* const asPrev = k.tkAssist;
  k.tkBy = d, k.tkCar = c, k.tkAssist = assist;
  k.tkFate = fate, k.tkKind = kind, k.tkMove = static_cast<int>(won);
  k.tkArm = arm, k.tkDive = dive, k.tkBig = bigHit, k.tkSack = isSack && (fate == 1 || fate == 4), k.tkFumble = fumbleIt, k.tkStrip = strip;
  k.tkT = bt + bestN * dt;
  k.tkCommitT = t;
  if (!keep) k.tkP = p;  // (the odds its fate was rolled with: a kept fate keeps them)
  k.tkProtect = c->protecting;  // (the roll above read it: the tackle's odds +0.15, the fumble's x0.25)
  bool human = c->userControlled || d->userControlled || (assist && assist->userControlled);
  k.tkFreezeT = human ? (std::max)(bt, k.tkT - tune().tkFreezeHuman * cfg.humanFreezeK) : bt;
  k.tkAt = Pn, k.tkCarAt = Pn, k.tkCarVel = Vn, k.tkCarFace = H;
  k.tkByAt = bestRun ? bestSpotD : d->pos, k.tkByVel = bestVd, k.tkByFace = len(bestVd) > 0.4 ? angleOf(bestVd) : d->face;
  k.tkAsAt = assistSpot;
  k.tkH = H;
  k.tkClip = bestCi, k.tkClipKey = cp.key, k.tkClipStart = hasMan(cp.c) ? cp.c.start : cp.t.start;
  // (a stumble: the carrier on a capture of his own for this step's approach, the tackler on the broken tackle's part -
  // none that fits, a broken tackle as before)
  k.tkCarClip = stumble && kind == tkcap::Broken ? stumbleFor(wrapPi(angleOf(sub(d->pos, Pn)) - H) * 180 / kPi, len(Vn) * 0.9144, k.key ^ 0x5157ull) : -1;
  k.tkRest = add(Pn, rotv(V2{cp.c.restX * kM2Yd, cp.c.restY * kM2Yd}, H));
  k.tkSpotT = -1;
  if (fate == 1 && !fumbleIt && cp.spotT >= 0) {
    k.tkSpot = add(Pn, rotv(V2{cp.spotX * kM2Yd, cp.spotY * kM2Yd}, H));
    k.tkSpotT = k.tkT + (std::max)(1L, std::lround(cp.spotT / dt)) * dt;  // (on a step)
  }
  auto until = [&](const Man& m, double t0) { const double dn = downFor(m); return dn >= 0 ? t0 + dn : -1.0; };
  k.tkDownUntilCar = fate == 1 || fate == 4 ? until(cp.c, k.tkT) : -1;
  k.tkDownUntilBy = until(cp.t, k.tkT);
  k.tkDownUntilAs = assist ? until(cp.a, k.tkT) : -1;
  k.tkFitErr = bestErr;
  k.target = target, k.latY = latY;
  k.bt0 = bt;
  k.carP.assign(P.begin(), P.begin() + bestN + 1);
  k.byP = bestPath;
  k.tkCommits++;
  if (!first && (fate != fatePrev || d != byPrev || bestCi != clipPrev || assist != asPrev)) gTk.changed++;
  // the plans: the tackler (and the assist) to his place
  for (PlanMan& pm : tkPlans_)
    if (pm.e == d || pm.e == assist) pm.on = false;
  tkPlans_.erase(std::remove_if(tkPlans_.begin(), tkPlans_.end(), [](const PlanMan& pm) { return !pm.on; }), tkPlans_.end());
  if (bestRun) {
    PlanMan q;
    q.e = d, q.on = true, q.spot = bestSpotD, q.T = k.tkT, q.goT = bt, q.hold = d->vel;
    tkPlans_.push_back(q);
  }
  if (assist) {
    PlanMan q;
    q.e = assist, q.on = true, q.spot = assistSpot, q.T = bt + assistN * dt, q.goT = bt, q.hold = assist->vel;
    tkPlans_.push_back(q);
  }
  gTk.commits++;
  if (first) {
    gTk.meetings++;
    gTk.fate[fateName(fate)]++;
    gTk.kind[kindName(kind)]++;
    if (k.tkCarClip >= 0) gTk.kind["stumble (the carrier's)"]++;
    gTk.lead.push_back(k.tkT - t);
    if (!bestRun) gTk.now++;
    if (assist) gTk.gangs++;
    if (nFloor > 0) gTk.secureHeld++;
    if (len(Vn) > 0.4 && std::fabs(std::remainder(angleOf(Vn) - c->face, 2 * kPi)) > kHeadAgree) gTk.faceHead++, gTk.faceHeadQb += c == qb;
    if (fate == 1 && bestErr > tune().tkSpotTol) gTk.noFit++;
    if (fate == 1) gTk.fitErr.push_back(bestErr);
    if (k.tkSpotT >= 0) gTk.spotT.push_back(cp.spotT);
    if (k.tkDownUntilBy >= 0) gTk.downBy.push_back(k.tkDownUntilBy - k.tkT);
  }
  return true;
}

// ------------------------------------------------------------------ the contact
void PlaySim::startCapture(Ent* e, int ci, int role, double T0, const V2& O, double H) {
  const Man& m = manOf(kCaps[ci], role);
  if (!hasMan(m)) return;
  // (out of any block: his blockers off him first, then him off the man he blocks - disengage() takes a blocker)
  for (Ent* b : std::vector<Ent*>(e->engagedBy)) disengage(b);
  if (e->engaged && std::find(e->engaged->engagedBy.begin(), e->engaged->engagedBy.end(), e) != e->engaged->engagedBy.end()) disengage(e);
  e->engagedBy.clear();
  e->engaged = nullptr;
  e->linePush = 0;
  e->capIdx = ci;
  e->capRole = role;
  e->capT0 = T0;
  e->capO = O;
  e->capH = H;
  const double s = t - T0;
  e->capFix = sub(e->pos, add(O, rotv(pathYd(m, s), H)));
  e->capStart = t;
  const double dn = downFor(m);
  if (dn >= 0) {
    e->downUntil = T0 + dn;
    e->capHold = -1;
    e->state = EntState::Down;
  } else {
    e->downUntil = -1;
    e->capHold = (std::min)(pathEnd(m), role == 0 ? carHoldFor(ci) : kByHold);
    if (role != 0) e->stun = (std::max)(e->stun, e->capHold - s);
  }
  e->anim = role == 0 ? Anim::Down : Anim::Tackle;
  e->animT = 0;
}

bool PlaySim::stepCapture(Ent* e, double dt) {
  if (e->capIdx < 0) return false;
  const Man& m = manOf(kCaps[e->capIdx], e->capRole);
  const double s = t - e->capT0;
  if (e->capHold >= 0 && s > e->capHold + 1e-9) {
    // the capture lets him go, on his feet: on at its speed there
    const V2 a = pathYd(m, e->capHold - 0.05), b = pathYd(m, e->capHold);
    e->vel = scale(rotv(sub(b, a), e->capH), 1.0 / 0.05);
    e->capIdx = -1;
    e->capHold = -1;
    return false;
  }
  if (e->downUntil >= 0 && t >= e->downUntil - 1e-9) {
    // up again, and back in the play (where the capture left him)
    e->capIdx = -1;
    e->downUntil = -1;
    e->state = EntState::Pursue;
    e->anim = Anim::Idle;
    e->vel = V2{0, 0};
    return true;
  }
  const double end = pathEnd(m);
  double x, y, f;
  pathAt(m, (std::min)(s, end), x, y, f);
  // (his start off the relation, taken out over kFixT from his own start - an assist joins at aHit, not at the contact)
  const double fixK = (std::max)(0.0, 1 - (t - e->capStart) / kFixT);
  const V2 np = add(add(e->capO, rotv(V2{x * kM2Yd, y * kM2Yd}, e->capH)), scale(e->capFix, fixK));
  e->vel = s > end ? V2{0, 0} : scale(sub(np, e->pos), 1.0 / dt);
  e->pos = np;
  e->face = e->capH + f * kPi / 180;
  return true;
}

void PlaySim::tkContact(TackleCommit& k) {
  if (k.tkFate == 0 || k.tkDone) return;
  Ent* c = k.tkCar;
  Ent* d = k.tkBy;
  k.tkDone = true;
  for (PlanMan& pm : tkPlans_)
    if (pm.e == d) pm.on = false;
  // the ball gone before the hit (thrown, pitched, handed on): nothing to tackle
  if (ball.holder != c || ball.mode != BallMode::Held) {
    k.tkDone = false;
    tkCancel(k, "ball gone");
    return;
  }
  tkGradeEvents(k);  // (a player's press in it: its grade and the reason, for his marker - Sim/ContactInput.inl)
  // the quarterback's own decision inside the window: the throw started (now a hit as he throws), or held (a sack)
  if (k.tkFate == 1 && k.tkSack && pendingThrow && t >= pendingThrow->at - kArmFwdTk - 1e-9) {
    k.tkFate = 4, k.tkRev++, k.tkWhy = "qb threw";
    gTk.why[k.tkWhy]++;
  } else if (k.tkFate == 4 && (!pendingThrow || t < pendingThrow->at - kArmFwdTk - 1e-9)) {
    // (or the arm not yet coming through: the hit was committed on the contact's first estimate, and the contact found a
    // step or two sooner - 0.133 s before the release, 2026-12-01 - he still has the ball in his hand: a sack)
    k.tkFate = 1, k.tkRev++, k.tkWhy = "qb held it";
    gTk.why[k.tkWhy]++;
  }
  // (each man against his place: the carrier against his committed line, the tackler against the capture's relation to
  // the carrier - what the renderer would have to steer him by)
  k.tkResCar = dist(c->pos, k.tkCarAt);
  k.tkResBy = k.tkKind == tkcap::Whiff ? dist(d->pos, k.tkByAt) : dist(d->pos, add(c->pos, rotv(pathYd(kCaps[k.tkClip].t, 0), k.tkH)));
  gTk.contacts++;
  gTk.resCar.push_back(k.tkResCar);
  (k.byP.size() > 1 ? gTk.resBy : gTk.resByNow).push_back(k.tkResBy);
  if (k.byP.size() <= 1) (k.tkArm ? gTk.resArm : k.tkDive ? gTk.resDive : gTk.resReach).push_back(k.tkResBy);
  if (runContactX_ < -98 && c == carrier && c->side == Side::Off && !passThrown && !cfg.kick && cfg.offPlay->type == PlayType::Run) runContactX_ = c->pos.x - los;
  const V2 O = c->pos;
  const double H = k.tkH;
  const double vd = d->speed();
  d->anim = Anim::Tackle;
  d->animT = 0;
  if (k.tkFate == 4) {
    // hit as he throws: the arm already coming through (the captures' cock-to-release) - the ball comes out knocked off
    // its line, and the passer goes down under the hit: a pass, not a sack
    const PendingThrow pt = *pendingThrow;
    pendingThrow.reset();
    hitThrow_ = true;
    if (pt.away) throwAway(c);
    else if (pt.tgt) throwBall(c, pt.tgt, pt.lob, pt.style, pt.shovel ? 1 : 0);
    hitThrow_ = false;
    if (passThrown) {
      lastThrow = pt;
      lastThrow->at = t;
    }
    if (!pressured) notePressure(c, "hit");
    pressured = true;
    startCapture(c, k.tkClip, 0, t, O, H);
    c->state = EntState::Down;
    startCapture(d, k.tkClip, 1, t, O, H);
    d->tackleCd = 0.55;
    ev("hitthrow", d, c);
    return;
  }
  if (k.tkFate == 1) {
    d->tackleCd = 0.55;
    // (a sacked quarterback's wind-up ends at the contact: his throw called off on this step, as he goes onto the capture's
    // path - it stayed pending up to 0.35 s, never released, while the renderer took it for a throw going on, 2026-12-01)
    if (c == qb && pendingThrow) pendingThrow.reset();
    startCapture(c, k.tkClip, 0, t, O, H);
    c->state = EntState::Down;
    startCapture(d, k.tkClip, 1, t, O, H);
    tacklers.push_back(d);
    ev("tackle", d, c, k.tkDive ? "dive" : k.tkArm ? "arm" : "");  // presentation: the capture tkClipKey from its contact
    if (k.tkBig) ev("bighit", d, c);
    foulMask.add(0.0012 + 0.0024 * (vd / (std::max)(1.0, d->vmax)) * (k.tkArm || k.tkDive ? 1.5 : 1), d->p);
    // the box score's assists: the committed second man here; pursuers who got there by the whistle at it (tackleStep)
    if (k.tkAssist) {
      tacklers.push_back(k.tkAssist);
      ev("assist", k.tkAssist, c);
    }
    if (k.tkSack) sackBy = d;
    const bool stripTry = d->stripT > 0;
    d->stripT = 0;
    if (k.tkFumble) {
      fumble(c, d, k.tkSack ? "sack" : stripTry ? "strip" : "hit");
      return;
    }
    // the whistle when the ball touches down (the capture's spot); where it is if the capture never puts it down
    tkSpotDue_ = k.tkSpotT >= 0 ? k.tkSpotT : t + 0.5;
    tkSpotAt_ = k.tkSpotT >= 0 ? k.tkSpot : c->pos;
    tkSpotSack_ = k.tkSack;
    return;
  }
  // missed: broken through contact, or never touched
  brokenTackles++;
  d->stripT = 0;
  const Move won = static_cast<Move>(k.tkMove);
  if (k.tkFate == 3) {
    ev("broken", c, d, moveName(won));
    if (won == Move::Truck) ev("trucked", c, d);
    startCapture(d, k.tkClip, 1, t, O, H);
    if (k.tkCarClip >= 0) {
      // a stumble: he staggers on his own capture's path (its frame his own pelvis and run here) for its recovery, and is
      // off balance a little past it
      startCapture(c, k.tkCarClip, 0, t, O, H);
      c->staggerT = t + (std::max)(0.0, c->capHold) + kStaggerAfter;
      ev("stumble", c, d);
    } else if (kCaps[k.tkClip].kind == tkcap::Broken) startCapture(c, k.tkClip, 0, t, O, H);
    d->tackleCd = 1.2;
  } else {
    ev(k.tkDive ? "divemiss" : "broken", c, d, "whiff");
    const Cap& cp = kCaps[k.tkClip];
    // (a whiff is his alone: its frame is his own place and facing; a broken tackle's tackler part stands in for one)
    if (cp.kind == tkcap::Whiff) startCapture(d, k.tkClip, 1, t, d->pos, d->face);
    else startCapture(d, k.tkClip, 1, t, O, H);
    impulse(c, scale(c->vel, (k.tkDive ? 0.82 : 0.9) - 1), 0.3);
    d->tackleCd = 1.2;
  }
}

// ------------------------------------------------------------------ each step
void PlaySim::tackleStep() {
  const double dt = SIM_DT;
  // the whistle: the tackled man's ball is on the turf
  if (tkSpotDue_ >= 0 && t >= tkSpotDue_ - 1e-9) {
    tkSpotDue_ = -1;
    Ent* h = ball.holder;
    if (h && ball.mode == BallMode::Held && h->capIdx >= 0 && h->capRole == 0) {
      // the box score's assists: pursuers at the pile by the whistle (about a third of NFL tackles are shared) - anyone
      // on his feet within Tune::assistRange + 0.3 yd (they pull up short of it), nearest first, two at most with the
      // committed second man
      int credited = 0;
      const TackleCommit* last = nullptr;
      for (const TackleCommit& k : tks)
        if (k.tkDone && k.tkFate == 1 && k.tkCar == h) last = &k, credited = k.tkAssist ? 1 : 0;
      std::vector<std::pair<double, Ent*>> near;
      for (Ent* o : defendersOf(h)) {
        if ((last && (o == last->tkBy || o == last->tkAssist)) || !o->free() || o->capIdx >= 0) continue;
        const double od = dist(o->pos, h->pos);
        if (od < tune().assistRange + 0.3) near.push_back(std::make_pair(od, o));
      }
      std::stable_sort(near.begin(), near.end(), [](const std::pair<double, Ent*>& a, const std::pair<double, Ent*>& b) { return a.first < b.first; });
      for (size_t i = 0; i < near.size() && credited < 2; i++, credited++) {
        tacklers.push_back(near[i].second);
        ev("assist", near[i].second, h);
      }
      tkSpotOn_ = true;
      endPlay(tkSpotSack_ ? "sack" : "tackle");
      return;
    }
  }
  // the contacts due
  for (size_t i = 0; i < tks.size(); i++)
    if (!tks[i].tkDone && tks[i].tkFate != 0 && t >= tks[i].tkT - 1e-9) {
      tkContact(tks[i]);
      if (phase != SimPhase::Live) return;
    }
  // the committed second men: into the pile at their hit (after the contacts: an assist whose capture has him hit with the
  // tackler, aHit 0, joins on the contact's own step - he was a step late, 2026-11-30)
  for (TackleCommit& k : tks)
    // (at his hit on its step - the step his plan was committed to: tkT + aHit snapped, as tkMeet's assistN)
    if (k.tkDone && k.tkFate == 1 && k.tkAssist && !k.asStarted && t >= k.tkT + std::lround(kCaps[k.tkClip].aHit / dt) * dt - 1e-9) {
      k.asStarted = true;
      for (PlanMan& pm : tkPlans_)
        if (pm.e == k.tkAssist) pm.on = false;
      if (k.tkAssist->state != EntState::Down && k.tkAssist->capIdx < 0) startCapture(k.tkAssist, k.tkClip, 2, k.tkT, k.tkAt, k.tkH);
    }
  tkPlans_.erase(std::remove_if(tkPlans_.begin(), tkPlans_.end(), [](const PlanMan& pm) { return !pm.on; }), tkPlans_.end());
  Ent* c = ball.holder;
  if (!c || ball.mode != BallMode::Held) return;
  // (going down, or on a broken tackle's path: no new meeting; nor a man who laid out for the catch - down where his
  // capture brings him to rest, Ent::cdCap)
  if (c->capIdx >= 0 || c->state == EntState::Down || c->cdCap >= 0) return;
  // ---- the open meeting: commit it again from here when a human's man in it moved before the freeze, or a man in it is
  // off his committed line (bumped; the quarterback's action changed)
  if (TackleCommit* k = tkOpen(c); k && !k->tkDone) {
    if (k->tkCar != c) return;
    const size_t idx = static_cast<size_t>((std::max)(0L, std::lround((t - k->bt0) / dt)));
    const double offC = idx < k->carP.size() ? dist(c->pos, k->carP[idx]) : 0.0;
    const double offD = idx < k->byP.size() && !k->tkArm && k->byP.size() > 1 ? dist(k->tkBy->pos, k->byP[idx]) : 0.0;
    const char* why = nullptr;
    if (t < k->tkFreezeT - 1e-9) {
      for (Ent* u : {k->tkCar, k->tkBy, k->tkAssist}) {
        if (!u || !u->userControlled) continue;
        // (and the carrier's cover-up, R1, pressed or let go: the roll is made again with it - the fumble and the tackle odds)
        const bool pressed = u->moveT < dt + 1e-9 || (u == k->tkBy && inputOf(u).dive) || (u == c && inputOf(u).juke) || (u == c && u->protecting != k->tkProtect);
        if (pressed || (u->stickDrove && t - tkLastUserT_ >= 3 * dt - 1e-9)) why = "user";
      }
    }
    if (!why && (offC > 0.05 || offD > 0.05 ||(k->tkBy && !k->tkArm && (k->tkBy->engaged || k->tkBy->stun > 0 || k->tkBy->state == EntState::Down)))) {
      const Ent* d = k->tkBy;
      why = d && !k->tkArm && d->engaged ? "tackler blocked" : d && (d->stun > 0 || d->state == EntState::Down) ? "tackler down" :
            offC >= offD ? (c == qb && qbTracked(c) ? "off his line: the quarterback's action" : "off his line: carrier") : "off his line: tackler";
    }
    if (why) {
      if (std::string(why) == "user") tkLastUserT_ = t;
      Ent* d = k->tkBy;
      const int n0 = (std::max)(1, static_cast<int>(std::lround((k->tkT - baseT()) / dt)));
      TackleCommit nk;
      nk.key = k->key;
      nk.tkCommits = k->tkCommits;
      nk.tkRev = k->tkRev;
      nk.tkWhy = k->tkWhy;
      nk.tkFate = k->tkFate, nk.tkBy = k->tkBy, nk.tkClip = k->tkClip, nk.tkAssist = k->tkAssist;
      nk.keepFate = std::string(why) == "user" ? 0 : k->tkFate;
      nk.prevClip = k->tkClip;
      nk.tkP = k->tkP;
      gTk.recommits++;
      const bool canRun = d && !d->engaged && d->stun <= 0 && d->state != EntState::Down && d->capIdx < 0;
      if (canRun && tkMeet(nk, d, c, n0, k->tkArm, k->tkDive, n0 <= 1)) {
        if (nk.tkFate != k->tkFate || nk.tkClip != k->tkClip || nk.tkAssist != k->tkAssist) {
          nk.tkRev++;
          nk.tkWhy = why;
          gTk.why[why + std::string(nk.tkFate != k->tkFate || nk.tkAssist != k->tkAssist ? " (fate)" : " (capture)")]++;
        }
        tkCarryLate(*k, nk);  // (a press inside the freeze stands through a bump's re-commit)
        *k = nk;
      } else if (k->tkT - t <= kLateBlock + 1e-9 && std::string(why) != "user") {
        // (inside the last kLateBlock s the meeting stands as it was: a bump that late is taken out over the capture's first
        // 0.25 s - calling it off then pinned the tackler on screen and dropped him, 2026-11-30)
        gTk.why[std::string(why) + ": late, kept"]++;
      } else {
        tkCancel(*k, (std::string(why) + ": no contact").c_str());
      }
    }
    return;
  }
  // ---- a new meeting: the defender the sim's law gets to him first inside the window
  const std::vector<Ent*>& foes = defendersOf(c);
  const bool qbPocket = c == qb && !passThrown && !scramble && cfg.offPlay->type != PlayType::Run;
  struct Cand {
    Ent* d;
    double tc;
    int n0;
    bool arm, dive, now;
  };
  std::vector<Cand> cand;
  for (Ent* d : foes) {
    if (d->state == EntState::Down || d->capIdx >= 0 || d->stun > 0 || d->tackleCd > 0 || tkOpen(d)) continue;
    const double dd = dist(d->pos, c->pos);
    const double range = c->radius + d->radius + (d->userControlled && inputOf(d).dive ? 1.0 : qbPocket ? 0.3 : tune().tackleReach) +
                         (d->moveOn(Move::Hit) ? 0.6 : d->moveOn(Move::Cut) ? 0.4 : d->moveOn(Move::Lunge) ? grade::kLungeReach : d->moveOn(Move::Wrap) ? grade::kWrapReach : 0);
    if (d->engaged) {
      // a blocked man gets an arm free now and then (a hazard per second, not a per-tick roll; against a runner the
      // shed-and-tackle stays per tick), on his free side only - then the arm tackle, at once
      const double armP = (qbPocket ? (0.5 + d->r().blockShed * 0.01) * SIM_DT * d->fx.sackArm : (0.06 + d->r().blockShed * 0.0012) * tune().engArmK) *
                          (d->engagedBy.size() >= 2 ? tune().dblArm : 1.0);
      bool freeSide = true;
      if (tune().armSide > 0 && !qbPocket && dd > 1e-6) {
        const V2 toB = norm(sub(d->engaged->pos, d->pos));
        freeSide = dot(scale(sub(c->pos, d->pos), 1 / dd), toB) < tune().armShut;
      }
      if (dd < range + 0.1 && freeSide && rng.chance(armP)) cand.push_back(Cand{d, 0.0, 1, true, false, true});
      continue;
    }
    if (dd <= range) {
      cand.push_back(Cand{d, 0.0, 1, false, false, true});
      continue;
    }
    const V2 toC = norm(sub(c->pos, d->pos));
    const double closing = dot(sub(d->vel, c->vel), toC);
    const double tc = (dd - range) / (std::max)(closing, 0.5);
    if (tc <= (c->userControlled || d->userControlled ? tune().tkCommitHuman : tune().tackleCommitT) + 0.1) cand.push_back(Cand{d, tc, (std::max)(1, static_cast<int>(std::lround(tc / dt))), false, false, false});
    // diving / shoestring tackle from just out of reach when the carrier is pulling away: a last resort
    if (dd < range + 1.1) {
      const double sep = dot(sub(c->vel, d->vel), toC);
      const bool behind = dot(norm(sub(d->pos, c->pos)), c->speed() > 0.5 ? norm(c->vel) : V2{goalDir(c), 0}) < -0.2;
      const bool cantClose = sep > -0.4 && (behind || c->vmax >= d->vmax * 0.98);
      if (cantClose && sep < 1.5 && rng.chance(0.05) && clearPath(d, c)) cand.push_back(Cand{d, 0.01, 1, false, true, true});
    }
  }
  std::stable_sort(cand.begin(), cand.end(), [](const Cand& a, const Cand& b) { return a.tc < b.tc; });
  for (const Cand& cd : cand) {
    TackleCommit k;
    if (tkMeet(k, cd.d, c, cd.n0, cd.arm, cd.dive, cd.now)) {
      tks.push_back(k);
      return;
    }
  }
}

}  // namespace tag

// a player's press in the hit, graded (the members above call it; it reads this file's draws)
#include "ContactInput.inl"
