#pragma once
// The order the presentation loads the sim's tackle captures in (Game/TacklePlan.cpp, FTacklePlan::CaptureSetPaths), so a
// load cut short by memory - the editor's uncooked game runs this 32 GB machine down to its last few hundred MB - still
// leaves the sim a deliberate spread to pick from (PlaySim::captureMask is what landed). Engine-free: SimTests measures
// what a cut of this order costs the sim (the spot against the momentum's, the tackler's gap) with the same function.
//   1. every sack, the whiffs and the gangs whose men's paths are clean (the few of their kinds: all of them, first)
//   2. the tackles and broken tackles by bucket - kind, sub (dive; truck / stiff arm / spin / hurdle / juke), the
//      tackler's approach bearing (45 deg bins) and the carrier's speed (3 m/s bands): the first of every bucket, then
//      each bucket's in proportion to its size; within a bucket farthest-first over the spot's forward distance, bearing
//      and speed, from a seeded start (the draw rotates per quarter)
//   3. with stumbles in play (Tune::stumbleP), the ones that keep the carrier up, last
//   left out: the stumbles otherwise (not the sim's commits), captures without a tackler, and any whose men's pelvis paths jump
//   (a step over 15 m/s between the 10 Hz samples: a tracking glitch the pinned body would follow)
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <map>
#include <tuple>
#include <vector>

#include "TackleCaps.h"

namespace tag {
namespace tkcap {

inline bool setHasMan(const Man& m) { return m.asset && *m.asset && m.pathN > 0; }

// the broken tackles of each sub taken early (the rest after the tackles), and the share of each tackle sub in the floor
constexpr int kBrokenFirst = 4;
constexpr double kFloorShare = 0.65;

/** No man of the capture has a pelvis path that steps faster than 15 m/s between samples. */
inline bool capClean(const Cap& c) {
  for (const Man* m : {&c.c, &c.t, &c.a}) {
    if (!setHasMan(*m)) continue;
    for (int i = 1; i < m->pathN; i++) {
      const PathPt& a = kPath[m->path0 + i - 1];
      const PathPt& b = kPath[m->path0 + i];
      const double dt = (std::max)(1.0 / 30.0, static_cast<double>(b.t - a.t));
      if (std::hypot(b.x - a.x, b.y - a.y) / dt > 15.0) return false;
    }
  }
  return true;
}

/** Whether the sim can commit the capture at all (what the load order is made of): not a stumble, a tackler in it, and not
 *  one that holds the carrier up past 2 s before his ball is down (Tackle.cpp's kMaxSpotT), nor one whose carrier is already
 *  down at its contact (Tackle.cpp's kMinDownT): never picked, so never loaded. */
constexpr float kSetMaxSpotT = 2.0f, kSetMinDownT = 0.1f;
inline bool capCommittable(const Cap& c) {
  const bool tk = c.kind == Tackle || c.kind == Sack || c.kind == Gang;
  return c.kind != Stumble && setHasMan(c.t) && !(tk && c.spotT > kSetMaxSpotT) && !(tk && setHasMan(c.c) && c.c.downT >= 0 && c.c.downT < kSetMinDownT);
}

/** A stumble the sim can commit to a carrier (Tune::stumbleP, Tackle.cpp stumbleFor): his part there, and it keeps him on
 *  his feet. */
inline bool stumbleCommittable(const Cap& c) { return c.kind == Stumble && setHasMan(c.c) && c.c.downT < 0; }

/** Capture indices in load order for a draw (see the top of the file). withStumbles: the stumbles the sim can commit after
 *  all of it (with Tune::stumbleP in play: the last share, as memory allows). */
inline std::vector<int> loadOrder(int seed, bool withStumbles = false) {
  std::vector<int> out;
  // the few: every sack, the whiffs, the clean gangs
  for (int k : {static_cast<int>(Sack), static_cast<int>(Whiff), static_cast<int>(Gang)})
    for (int i = 0; i < kNumCaps; i++)
      if (kCaps[i].kind == k && capCommittable(kCaps[i]) && (k != Gang || capClean(kCaps[i]))) out.push_back(i);
  // the many, by bucket
  std::map<std::pair<int, int>, std::vector<int>> buckets;
  for (int i = 0; i < kNumCaps; i++) {
    const Cap& c = kCaps[i];
    if ((c.kind != Tackle && c.kind != Broken) || !capCommittable(c) || !capClean(c)) continue;
    buckets[std::make_pair(c.kind, c.sub)].push_back(i);
  }
  uint64_t st = 0x9E3779B97F4A7C15ull ^ (static_cast<uint64_t>(static_cast<uint32_t>(seed)) * 0x2545F4914F6CDD1Dull);
  auto rnd = [&st]() { st ^= st << 13, st ^= st >> 7, st ^= st << 17; return st; };
  std::vector<std::vector<int>> lists;
  for (auto& kv : buckets) {
    std::vector<int>& b = kv.second;
    // farthest-first: the next is the one farthest from all taken in what the sim fits a capture by - the spot (0.5 m to a
    // unit: it picks by the spot first), the tackler's place on the carrier (1 m), his bearing (45 deg), the carrier's
    // speed (3 m/s)
    auto d = [](const Cap& x, const Cap& y) {
      const double ds = (x.spotT >= 0 && y.spotT >= 0 ? (x.spotX - y.spotX) / 0.5 : 2.0), dp = std::hypot(x.offX - y.offX, x.offY - y.offY),
                   da = std::fabs(std::remainder(x.appAng - y.appAng, 360.0)) / 45.0, dv = (x.c.speed - y.c.speed) / 3.0;
      return ds * ds + dp * dp + da * da + dv * dv;
    };
    std::vector<int> ord;
    std::vector<double> near(b.size(), 1e18);
    std::vector<bool> used(b.size(), false);
    size_t pick = static_cast<size_t>(rnd() % b.size());
    for (size_t n = 0; n < b.size(); n++) {
      used[pick] = true;
      ord.push_back(b[pick]);
      size_t best = b.size();
      for (size_t j = 0; j < b.size(); j++) {
        if (used[j]) continue;
        near[j] = (std::min)(near[j], d(kCaps[b[j]], kCaps[b[pick]]));
        if (best == b.size() || near[j] > near[best]) best = j;
      }
      if (best == b.size()) break;
      pick = best;
    }
    lists.push_back(ord);
  }
  // then the first kBrokenFirst of every broken-tackle sub (the sim picks a broken tackle by his move, bearing and reach,
  // not by a spot: a few of each do), then the tackles - the first of every sub, then each sub's in proportion to its
  // size - and last the rest of the broken tackles. (The tackles carry the spot: dealt round evenly with the broken ones,
  // a cut at half the order left 8-10 % of the spots off the momentum's by over 0.5 yd against 4 % with all, SimTests.)
  std::vector<std::pair<double, int>> keyed;
  size_t l = 0;
  for (const auto& kv : buckets) {
    const std::vector<int>& ord = lists[l];
    for (size_t r = 0; r < ord.size(); r++) {
      double key;
      if (kv.first.first == Broken) key = r < static_cast<size_t>(kBrokenFirst) ? -2.0 + r * 1e-3 + l * 1e-6 : 2.0 + (r + 0.5) / ord.size() + l * 1e-9;
      else key = r == 0 ? -1.0 + l * 1e-6 : (r + 0.5) / ord.size() + l * 1e-9;
      keyed.push_back(std::make_pair(key, ord[r]));
    }
    l++;
  }
  std::stable_sort(keyed.begin(), keyed.end());
  for (const auto& kv : keyed) out.push_back(kv.second);
  if (withStumbles)
    for (int i = 0; i < kNumCaps; i++)
      if (stumbleCommittable(kCaps[i]) && capClean(kCaps[i])) out.push_back(i);
  return out;
}

/** The order's first share every draw takes even when memory is short (PlaySim::capturesLoaded's floor): the few, the
 *  broken tackles' first of each sub, and kFloorShare of every tackle sub. */
inline int floorCount(const std::vector<int>& order) {
  std::map<int, int> size, seen;
  for (int i : order)
    if (kCaps[i].kind == Tackle) size[kCaps[i].sub]++;
  int n = 0;
  for (size_t i = 0; i < order.size(); i++) {
    const Cap& c = kCaps[order[i]];
    if (c.kind == Tackle && ++seen[c.sub] > std::ceil(size[c.sub] * kFloorShare)) break;
    n = static_cast<int>(i) + 1;
  }
  return n;
}
}  // namespace tkcap
}  // namespace tag
