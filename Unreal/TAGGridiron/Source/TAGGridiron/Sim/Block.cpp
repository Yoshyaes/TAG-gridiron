// Block scenes committed ahead of their moment (PlaySim::bks; step 6 of the handoff rebuild, 2026-12-01).
//
// A rep's outcome is still the sim's own decision, made where it always was - the shed hazard (a pass rusher's win, a
// defender off a run block), the run block's pancake roll, a CPU rusher's move stoned (shown), a human's move rolled at
// his press - but it no longer happens on that step. The decision is committed to a block capture (BlockCaps.h, baked
// from the pack by Tools/Anim/block_table.py) and its moment falls that capture's own time from the contact to its win /
// stoned / pancake frame later, clamped to 0.25-0.4 s; until then both men are moved on the capture's root paths, laid on
// where they are (the frame turned so the capture's blocker stands where the sim's does from the defender, his start off it
// taken out over a quarter second). At the moment the old outcome takes effect - the shed, the pancake, the stoned move -
// with the beaten blockers' stuns drawn at the commit (the play's stream keeps its old order and count). A pancaked man
// stays on his capture's path to its end, then lies there, moved by nobody, until his stun is out.
//
// Rush wins are side wins: the side he beats his man to (the sim's), from the entries the table has for that side (the
// other side when it has none: the pack's pass wins are all to the rusher's left until mirrored copies are imported -
// Tools/Anim/block_mirror.txt), and the named move shown where a capture has it (spin, an arm over for a swim or a club,
// the big win or the bull rush for a power move). Kicks and place kicks keep the old at-once outcomes.
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <map>
#include <string>
#include <vector>

#include "BlockCaps.h"
#include "PlaySim.h"

namespace tag {

namespace {

using bkcap::Cap;
using bkcap::Man;

constexpr double kM2Yd = 1.0 / 0.9144;
constexpr double kLeadMin = 0.25, kLeadMax = 0.4;  // s: a scene's lead, its capture's contact-to-moment time clamped
constexpr double kFixT = 0.25;                      // s a man's start off the capture's relation is taken out over, at least
constexpr double kFixV = 1.5 / 0.9144;              // ... and at this speed at most (yd/s: 1.5 m/s)
constexpr double kStonedSnap = 0.3;                 // s after the snap before a CPU rusher's stoned move gets a scene
constexpr double kStonedV = 0.45 / 0.9144;          // yd/s: ... and not on a pile moving faster than 0.45 m/s
constexpr double kGapFit = 0.3;                     // m: a capture whose pelvises' gap at the commit is this near the pair's fits
constexpr double kDriveCs0 = 0.3;                   // s after the capture's contact a drive scene starts from (the pair is engaged)
constexpr double kDriveMin = 0.6;                   // s: a drive scene's length at least

V2 rotv(const V2& v, double h) {
  const double c = std::cos(h), s = std::sin(h);
  return V2{v.x * c - v.y * s, v.x * s + v.y * c};
}
uint64_t mixK(uint64_t x) {
  x += 0x9E3779B97F4A7C15ull;
  x = (x ^ (x >> 30)) * 0xBF58476D1CE4E5B9ull;
  x = (x ^ (x >> 27)) * 0x94D049BB133111EBull;
  return x ^ (x >> 31);
}
unsigned entKey(const Ent* e) { return static_cast<unsigned>((e->p ? e->p->number : 0) * 2 + (e->side == Side::Def ? 1 : 0)) + 1u; }

double pathEnd(const Man& m) { return m.pathN > 0 ? bkcap::kPath[m.path0 + m.pathN - 1].t : 0.0; }
/** His root s after the contact, in the capture's frame (m; facing deg), between the 10 Hz samples. */
void pathAt(const Man& m, double s, double& x, double& y, double& f) {
  x = y = f = 0;
  if (m.pathN <= 0) return;
  const bkcap::PathPt* P = bkcap::kPath + m.path0;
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
  const bkcap::PathPt& L = P[m.pathN - 1];
  x = L.x, y = L.y, f = L.face;
}
V2 pathYd(const Man& m, double s) {
  double x, y, f;
  pathAt(m, s, x, y, f);
  return V2{x * kM2Yd, y * kM2Yd};
}
double faceAt(const Man& m, double s) {
  double x, y, f;
  pathAt(m, s, x, y, f);
  return f * kPi / 180;
}
const Man& manOf(const Cap& c, int role) { return role == 0 ? c.b : c.d; }
bool has(const std::vector<Ent*>& v, const Ent* x) { return std::find(v.begin(), v.end(), x) != v.end(); }

/** The named move's class: 1 spin, 2 an arm over (swim, club), 3 power (bull, long arm), 0 any other. */
int moveClass(const std::string& m) {
  if (m == "spin") return 1;
  if (m == "swim" || m == "club") return 2;
  if (m == "bull" || m == "longarm") return 3;
  return 0;
}
const char* sceneName(int s) {
  static const char* n[] = {"?", "win", "stoned", "pancake", "run shed", "opening", "drive"};
  return s >= 0 && s <= 6 ? n[s] : "?";
}

// ---- telemetry (TAG_BLOCK_STATS=1): what the scenes did, and the sheds' timing in either mode, printed at exit
struct BkStats {
  bool on = std::getenv("TAG_BLOCK_STATS") != nullptr;
  long commits[7] = {0, 0, 0, 0, 0, 0, 0}, released = 0, cancelled = 0, sideWant[2] = {0, 0}, sideGot[2] = {0, 0}, sideFell = 0, maskFell = 0;
  long moveAsked[4] = {0, 0, 0, 0}, moveHit[4] = {0, 0, 0, 0}, pancakes = 0, sheds[2] = {0, 0}, gapFit = 0, stonedShown = 0, stonedSkipped = 0;
  std::map<std::string, long> why, clips;
  std::vector<double> lead, fixB, passWinT, passEngT, runEngT, offSpd, slideV, driveWant, driveGot, driveAlong;
  long runTicks = 0, driveTicks = 0;
  static double pct(std::vector<double> v, double q) {
    if (v.empty()) return 0;
    std::sort(v.begin(), v.end());
    return v[(std::min)(v.size() - 1, static_cast<size_t>(q * (v.size() - 1) + 0.5))];
  }
  ~BkStats() {
    if (!on) return;
    std::printf("block scenes (Tune::blockScenes %g): committed win %ld, stoned %ld, pancake %ld, run shed %ld, opening %ld; at their moment %ld, called off %ld",
                tune().blockScenes, commits[1], commits[2], commits[3], commits[4], commits[5], released, cancelled);
    for (auto& kv : why) std::printf(" [%s] %ld", kv.first.c_str(), kv.second);
    std::printf("\n  wins by side: wanted left %ld / right %ld, shown left %ld / right %ld (%ld on the other side: no entry for the side wanted); picks with none of the kind loaded %ld\n",
                sideWant[0], sideWant[1], sideGot[0], sideGot[1], sideFell, maskFell);
    std::printf("  named moves shown by their own capture: spin %ld/%ld, arm over (swim, club) %ld/%ld, power %ld/%ld, other %ld/%ld\n", moveHit[1], moveAsked[1],
                moveHit[2], moveAsked[2], moveHit[3], moveAsked[3], moveHit[0], moveAsked[0]);
    std::printf("  lead (s) p10 %.2f p50 %.2f p90 %.2f; the blocker off the capture's relation at the commit (m) p50 %.2f p90 %.2f max %.2f, his slide onto it (m/s) p90 %.2f max %.2f; captures whose gap fits the pair's %ld of %zu; stoned moves shown only: %ld (no scene: at the snap or on a moving pile %ld)\n",
                pct(lead, 0.1), pct(lead, 0.5), pct(lead, 0.9), pct(fixB, 0.5) * 0.9144, pct(fixB, 0.9) * 0.9144, pct(fixB, 1) * 0.9144, pct(slideV, 0.9), pct(slideV, 1), gapFit, fixB.size(),
                stonedShown, stonedSkipped);
    std::printf("  sheds taking effect: pass %ld, run %ld; pancakes %ld. Pass rush wins (s from the snap) p10 %.2f p50 %.2f p90 %.2f; engaged at the shed (s) pass p10 %.2f p50 %.2f p90 %.2f, run p10 %.2f p50 %.2f p90 %.2f\n",
                sheds[0], sheds[1], pancakes, pct(passWinT, 0.1), pct(passWinT, 0.5), pct(passWinT, 0.9), pct(passEngT, 0.1), pct(passEngT, 0.5), pct(passEngT, 0.9),
                pct(runEngT, 0.1), pct(runEngT, 0.5), pct(runEngT, 0.9));
    std::printf("  a scene's rusher off his block at (yd/s) p10 %.2f p50 %.2f p90 %.2f (the old burst 3.5 pass / 2.5 run)\n", pct(offSpd, 0.1), pct(offSpd, 0.5), pct(offSpd, 0.9));
    if (runTicks) {
      std::printf("  run blocks held on a capture (Tune::runDrive %g): %ld drive scenes, %.1f%% of run-block seconds; the defender's travel over a scene (yd) wanted p50 %.2f p90 %.2f, its capture's p50 %.2f p90 %.2f, toward his goal p10 %.2f p50 %.2f p90 %.2f\n",
                  tune().runDrive, commits[6], 100.0 * driveTicks / runTicks, pct(driveWant, 0.5), pct(driveWant, 0.9), pct(driveGot, 0.5), pct(driveGot, 0.9),
                  pct(driveAlong, 0.1), pct(driveAlong, 0.5), pct(driveAlong, 0.9));
    }
    std::printf("  captures:");
    for (auto& kv : clips) std::printf(" %s %ld,", kv.first.c_str(), kv.second);
    std::printf("\n");
  }
} gBk;

}  // namespace

std::vector<uint8_t> PlaySim::blockMask;

const bkcap::Cap* PlaySim::bkTable(int& n) {
  n = bkcap::kNumCaps;
  return bkcap::kCaps;
}

PlaySim::BkPick PlaySim::bkPick(const bkcap::Cap* caps, int n, int scene, int side, const std::string& move, bool blockerWins, uint64_t key,
                                const std::vector<uint8_t>* mask, double wantGap) {
  BkPick out;
  // (the kinds a scene is played from: 0 its own, 1 the next best)
  auto kindTier = [&](const Cap& c) {
    switch (scene) {
      case 1: return c.kind == bkcap::kPassWin || c.kind == bkcap::kPassWinBig ? 0 : -1;
      case 2: return c.kind == bkcap::kPassHold || c.kind == bkcap::kPassBull ? 0 : -1;
      case 3: return c.kind == bkcap::kRunPancake || c.kind == bkcap::kPassPancake ? 0 : -1;  // (pick 1: put down, not stumbling - block_table.py)
      case 4: return c.kind == bkcap::kRunShed ? 0 : c.kind == bkcap::kRunDef ? 1 : -1;
      case 5:
        if (move == "pass") return c.kind == bkcap::kPassLoop ? 0 : c.kind == bkcap::kPassHold ? 1 : -1;
        if (blockerWins) return c.kind == bkcap::kRunOff || c.kind == bkcap::kRunReach ? 0 : c.kind == bkcap::kRunSeal ? 1 : -1;
        return c.kind == bkcap::kRunDef ? 0 : c.kind == bkcap::kRunShed ? 1 : -1;
      default: return -1;
    }
  };
  const int mc = moveClass(move);
  // (the named move's own capture 0, any other 2; a stoned move with no capture of its own: a hold with no spin in it 0)
  auto moveTier = [&](const Cap& c) {
    if (scene == 1) {
      if (mc == 1) return c.move == bkcap::kMvSpin ? 0 : 2;
      if (mc == 2) return c.move == bkcap::kMvArmOver ? 0 : 2;
      if (mc == 3) return c.kind == bkcap::kPassWinBig && c.move == bkcap::kMvNone ? 0 : 2;
      return 0;
    }
    if (scene == 2) {
      if (mc == 1) return c.move == bkcap::kMvSpin ? 0 : 2;
      if (mc == 3) return c.kind == bkcap::kPassBull ? 0 : 2;
      return c.move != bkcap::kMvSpin && c.kind != bkcap::kPassBull ? 0 : 2;
    }
    return 0;
  };
  const bool masked = mask && !mask->empty();
  for (int pass = masked ? 1 : 0; pass >= 0 && out.idx < 0; pass--) {
    std::vector<int> cand;
    for (int i = 0; i < n; i++) {
      if (!caps[i].pick || kindTier(caps[i]) < 0) continue;
      if (pass == 1 && (static_cast<size_t>(i) >= mask->size() || !(*mask)[static_cast<size_t>(i)])) continue;
      cand.push_back(i);
    }
    if (cand.empty()) continue;
    out.maskFell = masked && pass == 0;
    if (scene == 1 && side != 0) {
      std::vector<int> on, off;
      for (int i : cand) (caps[i].side == side ? on : caps[i].side == -side ? off : on).push_back(i);
      if (on.empty()) {
        on = off;
        out.sideFell = true;
      }
      cand = on;
    }
    long best = -1;
    uint64_t bestH = 0;
    for (int i : cand) {
      const bool fits = wantGap < 0 || std::fabs(caps[i].gap0 - wantGap) <= kGapFit;
      const long tier = kindTier(caps[i]) * 8 + moveTier(caps[i]) * 2 + (fits ? 0 : 1);
      const uint64_t h = mixK(key ^ (static_cast<uint64_t>(i + 1) * 0x9E3779B97F4A7C15ull));
      if (best < 0 || tier < best || (tier == best && h < bestH)) best = tier, bestH = h, out.idx = i;
    }
    out.moveHit = out.idx >= 0 && moveTier(caps[out.idx]) == 0;
    out.gapFit = out.idx >= 0 && (wantGap < 0 || std::fabs(caps[out.idx].gap0 - wantGap) <= kGapFit);
  }
  return out;
}

bool PlaySim::bkOn() const { return tune().blockScenes > 0 && !cfg.kick && !cfg.place; }

PlaySim::BlockScene* PlaySim::bkRunning(const Ent* d) {
  if (d->bkIdx < 0 || d->bkRole != 1 || static_cast<size_t>(d->bkIdx) >= bks.size()) return nullptr;
  BlockScene& s = bks[static_cast<size_t>(d->bkIdx)];
  return s.bkReleased || s.bkCancelled ? nullptr : &s;
}

bool PlaySim::bkDriven(const Ent* e) const {
  if (e->bkHoldT >= t - 1e-9) return true;
  if (e->bkIdx < 0 || static_cast<size_t>(e->bkIdx) >= bks.size()) return false;
  const BlockScene& s = bks[static_cast<size_t>(e->bkIdx)];
  return !s.bkReleased && !s.bkCancelled && s.bkDrive;
}

bool PlaySim::bkCommit(Ent* d, Ent* b, int scene, const std::string& move, bool byUser, const V2& toGoal, const std::vector<Ent*>& blockers) {
  if (!bkOn() || !d || !b) return false;
  // (a CPU rusher's stoned move gets no scene in the snap's first kStonedSnap s or on a pile moving faster than kStonedV -
  // nothing the renderer can show there: its "rushfail" is the note it always was)
  if (scene == 2 && !byUser && (t < kStonedSnap || len(d->vel) > kStonedV)) {
    gBk.stonedSkipped++;
    return false;
  }
  if (scene != 5) {
    if (b->capIdx >= 0 || d->capIdx >= 0 || b->engaged != d) return false;
    // (a man blocking someone himself - after a turnover - is no scene's defender: his own block moves him)
    if (d->engaged && has(d->engaged->engagedBy, d)) return false;
    if (b->bkIdx >= 0 && b->bkIdx != d->bkIdx && bkDriven(b)) return false;  // (his blocker in another man's scene: a double's second man)
    // (a stoned move he is in the middle of gives way to the rep's outcome: its moment now, from where it has them)
    // (and a drive, Tune::runDrive, to the rep's outcome: a shed or a pancake)
    if (BlockScene* r = bkRunning(d)) {
      if ((r->bkScene != 2 && r->bkScene != 6) || scene == 2 || scene == 6) return false;
      bkRelease(*r);
    }
  }
  const bool passRep = b->state == EntState::PassBlock;
  // the side he beats his man to: the side of him he is on, as he faces his goal (+1 his left)
  const V2 left{-toGoal.y, toGoal.x};
  const int sideWant = scene == 1 ? (dot(sub(d->pos, b->pos), left) >= 0 ? 1 : -1) : 0;
  const uint64_t key = mixK((static_cast<uint64_t>(entKey(d)) << 40) ^ (static_cast<uint64_t>(entKey(b)) << 24) ^
                            static_cast<uint64_t>(std::llround(t / SIM_DT)) ^ (static_cast<uint64_t>(scene) << 56) ^
                            (static_cast<uint64_t>(std::llround(los * 8)) << 32) ^ static_cast<uint64_t>(bks.size()) * 0x2545F4914F6CDD1Dull);
  BkPick pk;
  double driveCs0 = 0, driveDur = 0, driveWant = 0;
  if (scene == 6) {
    // (a drive: the capture whose defender goes where the sim's pile is taking him, as far - its eased velocity)
    driveWant = len(d->bkPileV);
    pk.idx = bkDrivePick(bkcap::kCaps, bkcap::kNumCaps, move == "drive", sub(b->pos, d->pos), d->bkPileV, key, &blockMask, driveCs0, driveDur);
  } else {
    pk = bkPick(bkcap::kCaps, bkcap::kNumCaps, scene, sideWant, scene == 5 ? (passRep ? "pass" : "run") : move, b->engageEdge > 0, key, &blockMask,
                scene == 5 ? -1.0 : dist(b->pos, d->pos) * 0.9144);
  }
  if (pk.idx < 0) return false;
  const Cap& c = bkcap::kCaps[pk.idx];
  BlockScene s;
  s.bkD = d, s.bkB = b, s.bkScene = scene, s.bkClip = pk.idx, s.bkClipKey = c.key, s.bkAssetB = c.b.asset, s.bkAssetD = c.d.asset;
  s.bkMir = c.mirrored != 0, s.bkSide = c.side, s.bkSideWant = sideWant, s.bkMove = move, s.bkMoveCap = c.move, s.bkUser = byUser;
  s.bkT0 = t;
  double lead = 0;
  if (scene == 5) {
    s.bkCs0 = 0;  // (the opening, from its contact: shown only)
  } else if (scene == 6) {
    // (a drive: from a beat after its contact for its window; its end is no outcome - the rep goes on)
    lead = (std::max)(1L, std::lround(driveDur / SIM_DT)) * SIM_DT;
    s.bkCs0 = driveCs0;
    gBk.driveWant.push_back(driveWant * driveDur);
    gBk.driveGot.push_back(len(sub(pathYd(c.d, driveCs0 + driveDur), pathYd(c.d, driveCs0))));
  } else {
    lead = (std::max)(1L, std::lround((std::min)(kLeadMax, (std::max)(kLeadMin, static_cast<double>(c.evT))) / SIM_DT)) * SIM_DT;
    s.bkCs0 = c.evT - lead;
  }
  s.bkTRel = t + lead;
  s.bkStartB = c.b.start + s.bkCs0;
  s.bkStartD = c.d.start + s.bkCs0;
  // the frame: turned so the capture's blocker is where the sim's is from the defender, laid on the defender where he is
  const V2 dP = pathYd(c.d, s.bkCs0), bP = pathYd(c.b, s.bkCs0);
  const V2 rel = sub(bP, dP), simRel = sub(b->pos, d->pos);
  const double dFace = faceAt(c.d, s.bkCs0);
  s.bkH = len(rel) > 0.05 && len(simRel) > 0.05 ? angleOf(simRel) - angleOf(rel) : angleOf(toGoal) - dFace;
  s.bkO = sub(d->pos, rotv(dP, s.bkH));
  s.bkToGoal = toGoal;
  if (scene == 6) gBk.driveAlong.push_back(dot(rotv(sub(pathYd(c.d, driveCs0 + driveDur), pathYd(c.d, driveCs0)), s.bkH), toGoal));
  const int idx = static_cast<int>(bks.size());
  gBk.commits[scene]++;
  gBk.clips[std::string(sceneName(scene)) + ":" + c.key]++;
  if (pk.maskFell) gBk.maskFell++;
  // (a CPU rusher's stoned move is shown only unless Tune::bkStonedDrive: driven, the stoned captures walked every rusher
  // back each 1.5 s on top of the pile's own push - the blocker's win counted twice; a human's press is always played)
  s.bkDrive = scene != 5 && !(scene == 2 && !byUser && tune().bkStonedDrive <= 0);
  gBk.stonedShown += scene == 2 && !s.bkDrive;
  if (scene == 5) {
    s.bkDrive = false;
    s.bkReleased = true;  // (nothing to run: the renderer's opening; the pile is the sim's)
    bks.push_back(s);
    return true;
  }
  gBk.lead.push_back(lead);
  if (scene == 1) {
    gBk.sideWant[sideWant > 0 ? 0 : 1]++;
    gBk.sideGot[c.side > 0 ? 0 : 1]++;
    gBk.sideFell += pk.sideFell;
  }
  if (scene == 1 || scene == 2) {
    gBk.moveAsked[moveClass(move)]++;
    gBk.moveHit[moveClass(move)] += pk.moveHit;
  }
  // the beaten blockers' stuns: drawn now, where the old shed drew them (the play's stream in its old order and count)
  if (scene == 1 || scene == 4)
    for (size_t i = 0; i < blockers.size(); i++) s.bkStunDraw.push_back(rng.range(0, 0.3));
  bks.push_back(s);
  d->bkIdx = idx, d->bkRole = 1, d->bkFix = V2{0, 0}, d->bkFixT0 = t, d->bkFixDur = kFixT;
  if (!s.bkDrive) {
    b->bkIdx = idx, b->bkRole = 0, b->bkFix = V2{0, 0};
    return true;
  }
  b->bkIdx = idx, b->bkRole = 0, b->bkFix = sub(b->pos, add(s.bkO, rotv(bP, s.bkH))), b->bkFixT0 = t;
  // (taken out at 1.5 m/s at most: what is left at the moment stays - the blocker is his own man from there)
  b->bkFixDur = (std::max)(kFixT, len(b->bkFix) / kFixV);
  gBk.slideV.push_back(len(b->bkFix) / b->bkFixDur * 0.9144);
  gBk.fixB.push_back(len(b->bkFix));
  gBk.gapFit += pk.gapFit;
  return true;
}

void PlaySim::bkCancel(BlockScene& s, const char* why) {
  s.bkCancelled = true;
  const int idx = static_cast<int>(&s - bks.data());
  for (Ent* e : {s.bkD, s.bkB})
    if (e && e->bkIdx == idx) e->bkIdx = -1;
  gBk.cancelled++;
  gBk.why[why]++;
}

void PlaySim::bkStep(double dt) {
  for (size_t i = 0; i < bks.size(); i++) {
    BlockScene& s = bks[i];
    if (s.bkCancelled || s.bkScene == 5) continue;
    const Cap& c = bkcap::kCaps[s.bkClip];
    const int idx = static_cast<int>(i);
    const double cs = s.bkCs0 + (t - s.bkT0);
    auto place = [&](Ent* e, int role) {
      const Man& m = manOf(c, role);
      const double k = (std::max)(0.0, 1 - (t - e->bkFixT0) / (std::max)(kFixT, e->bkFixDur));
      const V2 np = add(add(s.bkO, rotv(pathYd(m, (std::min)(cs, pathEnd(m))), s.bkH)), scale(e->bkFix, k));
      e->vel = scale(sub(np, e->pos), 1.0 / dt);
      e->pos = np;
      e->face = s.bkH + faceAt(m, cs);
    };
    if (!s.bkReleased) {
      Ent* d = s.bkD;
      Ent* b = s.bkB;
      if (d->bkIdx != idx || b->bkIdx != idx || b->engaged != d || !has(d->engagedBy, b) || d->capIdx >= 0 || b->capIdx >= 0) {
        // (the pair broken up by something else: a tackle's capture took one of them, or his blocker left him - a climb, a
        // pass-off, a lineman done downfield. With a second blocker still on him the outcome takes effect now, with him;
        // with nobody on him it is moot - he is free - and the scene is called off)
        const bool cap = d->capIdx >= 0 || b->capIdx >= 0;
        if (cap || d->bkIdx != idx || d->engagedBy.empty()) {
          bkCancel(s, cap ? "a tackle's capture" : d->bkIdx != idx ? "another scene" : (std::string("blocker left him: ") + sceneName(s.bkScene)).c_str());
          continue;
        }
        gBk.why[std::string("moment now, his second blocker: ") + sceneName(s.bkScene)]++;
        if (b->bkIdx == idx) b->bkIdx = -1;
        s.bkB = d->engagedBy[0];
        if (s.bkDrive) place(d, 1);
        bkRelease(s);
        continue;
      }
      if (s.bkDrive) {
        place(d, 1);
        place(b, 0);
        d->anim = b->anim = Anim::Block;
      }
      if (t >= s.bkTRel - 1e-9) bkRelease(s);
    } else if (s.bkScene == 3 && s.bkD->bkIdx == idx) {
      // a pancaked man on his capture's path to its end; then he lies where it left him (held: move() and collide() leave a
      // man down alone) until his stun is out
      Ent* d = s.bkD;
      if (cs <= pathEnd(c.d) + 1e-9 && d->capIdx < 0 && d->pancaked && d->stun > 0) place(d, 1);
      else d->bkIdx = -1, d->vel = V2{0, 0};
    }
  }
}

void PlaySim::bkRelease(BlockScene& s) {
  s.bkReleased = true;
  s.bkTRel = (std::min)(s.bkTRel, t);  // (a stoned move cut short by the rep's outcome: its moment is now)
  gBk.released++;
  Ent* d = s.bkD;
  Ent* b = s.bkB;
  const int idx = static_cast<int>(&s - bks.data());
  const Cap& c = bkcap::kCaps[s.bkClip];
  const double cs = s.bkCs0 + (t - s.bkT0);
  // (his speed off the capture's path here, yd/s)
  const V2 vCap = scale(rotv(sub(pathYd(c.d, cs), pathYd(c.d, cs - 0.05)), s.bkH), 1.0 / 0.05);
  const std::vector<Ent*> blockers = d->engagedBy;
  if (b->bkIdx == idx) b->bkIdx = -1;
  if (s.bkDrive) d->bkHoldT = b->bkHoldT = t;
  if (s.bkScene == 3) {
    if (!blockers.empty()) doPancake(d, blockers, s.bkToGoal);
    d->vel = V2{0, 0};  // (on his capture's path from here: bkStep)
    return;
  }
  if (d->bkIdx == idx) d->bkIdx = -1;
  if (blockers.empty()) return;
  if (s.bkScene == 2 || s.bkScene == 6) {
    // a stoned move (a drive's end): back in the rep, the pile from his capture's speed
    if (s.bkScene == 2 && ball.mode != BallMode::Snap) ev("rushfail", d, b, s.bkMove);
    if (s.bkDrive) d->bkPileV = vCap;
    return;
  }
  gBk.offSpd.push_back(len(vCap));
  // (a pass rusher's win: off his man at his capture's speed - the old burst's 3.5 yd/s at least - toward the quarterback,
  // as the old shed sent him; on the capture's own heading (p50 3.0 yd/s; measured while every win went by his left, before
  // the mirrored wins) the wins turned into sacks a quarter less often: 2.04 sacks a team game against 2.55. A defender off a
  // run block the same way, toward the ball at 2.5 yd/s at least: on his capture's heading the first-down runs stuffed fell
  // to 15.6-15.8 % over 12 seeds, under the band, whatever runShed did.)
  const bool passPro = blockers[0]->state == EntState::PassBlock;
  const V2 goal = passPro ? (qb && ball.holder == qb ? qb->pos : add(d->pos, s.bkToGoal))
                          : (ball.holder && ball.holder->side != d->side ? ball.holder->pos : add(d->pos, s.bkToGoal));
  const V2 vOff = scale(norm(sub(goal, d->pos)), (std::max)(len(vCap), passPro ? 3.5 : 2.5));
  doShed(d, blockers, passPro, s.bkMove.c_str(), vOff, &s.bkStunDraw);
}

int PlaySim::bkDrivePick(const bkcap::Cap* caps, int n, bool blockerWins, const V2& simRel, const V2& wantV, uint64_t key, const std::vector<uint8_t>* mask,
                         double& cs0, double& dur) {
  const bool masked = mask && !mask->empty();
  int best = -1;
  double bestC = 0;
  uint64_t bestH = 0;
  for (int pass = masked ? 1 : 0; pass >= 0 && best < 0; pass--)
    for (int i = 0; i < n; i++) {
      const Cap& c = caps[i];
      if (!c.pick) continue;
      const int tier = blockerWins ? (c.kind == bkcap::kRunOff || c.kind == bkcap::kRunReach ? 0 : c.kind == bkcap::kRunSeal ? 1 : -1)
                                   : (c.kind == bkcap::kRunSeal ? 0 : c.kind == bkcap::kRunOff ? 1 : -1);
      if (tier < 0) continue;
      if (pass == 1 && (static_cast<size_t>(i) >= mask->size() || !(*mask)[static_cast<size_t>(i)])) continue;
      const double end = (std::min)(pathEnd(c.b), pathEnd(c.d));
      // (on both men's recorded paths: not before either's first sample)
      const double first = (std::max)(c.b.pathN > 0 ? static_cast<double>(bkcap::kPath[c.b.path0].t) : 0.0, c.d.pathN > 0 ? static_cast<double>(bkcap::kPath[c.d.path0].t) : 0.0);
      const double s0 = (std::max)(first, (std::min)(kDriveCs0, (std::max)(0.0, end - kDriveMin)));
      const double win = (std::min)(tune().bkDriveMax, end - s0);
      if (win < kDriveMin - 1e-9) continue;
      // (laid on the pair as bkCommit lays it: the defender's travel turned into the sim's frame, against the pile's)
      const V2 rel = sub(pathYd(c.b, s0), pathYd(c.d, s0));
      if (len(rel) < 0.05 || len(simRel) < 0.05) continue;
      const double h = angleOf(simRel) - angleOf(rel);
      const V2 want = scale(wantV, win);
      const double miss = len(sub(rotv(sub(pathYd(c.d, s0 + win), pathYd(c.d, s0)), h), want));
      if (miss > 0.35 + 0.35 * len(want)) continue;  // (nothing near what the sim's pile does: no scene)
      const double cost = tier * 10 + miss;
      const uint64_t hk = mixK(key ^ (static_cast<uint64_t>(i + 1) * 0x9E3779B97F4A7C15ull));
      if (best < 0 || cost < bestC - 1e-9 || (std::fabs(cost - bestC) <= 1e-9 && hk < bestH)) best = i, bestC = cost, bestH = hk, cs0 = s0, dur = win;
    }
  return best;
}

void PlaySim::bkRunRep(Ent* d, const std::vector<Ent*>& blockers, double push, const V2& toGoal, const BlockScene* sc, double dt) {
  (void)dt;
  gBk.runTicks++;
  if (sc && sc->bkScene == 6) gBk.driveTicks++;
  // (not straight after a scene: the pile's own velocity first, a third of a second, not the last capture's carried on)
  // (one man on him only, and not a combo's man before its climb: the double is the sim's - its drive and its climb)
  if (sc || ball.mode == BallMode::Snap || blockers.size() != 1 || t - d->bkHoldT < 0.3) return;
  for (const Combo& k : combos_)
    if (k.dl == d && !k.done) return;
  Ent* b = blockers[0];
  // (a drive with the blocker winning; Tune::runDrive 2: an even rep too, on a seal)
  const bool drive = push < -tune().bkDrivePush;
  if (b->engT < tune().bkDriveHold || b->state != EntState::RunBlock || (!drive && (tune().runDrive < 2 || push > tune().bkDrivePush))) return;
  bkCommit(d, b, 6, drive ? "drive" : "hold", false, toGoal, blockers);
}

void PlaySim::doPancake(Ent* d, const std::vector<Ent*>& blockers, const V2& toGoal) {
  gBk.pancakes++;
  if (ball.mode != BallMode::Snap) ev("pancake", d, blockers[0]);
  for (Ent* b : blockers) {
    disengage(b);
    b->stun = 0.25;
  }
  d->engaged = nullptr;
  d->engagedBy.clear();
  d->linePush = 0;
  d->pancaked = true;
  d->stun = 2.4;
  d->anim = Anim::Down;
  d->animT = 0;
  d->vel = scale(norm(V2{-toGoal.x, -toGoal.y}), 1.2);
}

void PlaySim::doShed(Ent* d, const std::vector<Ent*>& blockers, bool passPro, const char* m, const V2& vOff, const std::vector<double>* stunDraw) {
  gBk.sheds[passPro ? 0 : 1]++;
  shedNotes.push_back(ShedNote{d, m, passPro, t});
  (passPro ? gBk.passEngT : gBk.runEngT).push_back(blockers[0]->engT);
  if (passPro && cfg.offPlay && cfg.offPlay->type != PlayType::Run) gBk.passWinT.push_back(t);
  if (ball.mode != BallMode::Snap) {
    ev("shed", d, blockers[0], m);  // events start at the snap
    d->lastMove = m;
    d->lastMoveT = t;
    d->lastMoveWon = true;
  }
  if (ball.mode != BallMode::Snap && blockers[0]->side == Side::Off) foulHold.add(tune().holdShed, blockers[0]->p);
  if (passPro) noteBeat(d, blockers);
  for (size_t i = 0; i < blockers.size(); i++) {
    Ent* b = blockers[i];
    disengage(b);
    // (a scene's stun draws were made at its commit, in the stream's old order; a man on him since: the draw's mean)
    const double r = stunDraw ? (i < stunDraw->size() ? (*stunDraw)[i] : 0.15) : rng.range(0, 0.3);
    b->stun = (passPro ? 0.6 : 0.35) + r;
    if (passPro) b->slipT = b->stun;  // (while he reels: the fitted constants are for this window; 0.35 s cost the box score 5 stats)
    if (!has(b->beatBy, d)) b->beatBy.push_back(d);
  }
  d->engaged = nullptr;
  d->engagedBy.clear();
  d->stun = 0;
  d->vel = vOff;
  d->anim = Anim::Run;
}

}  // namespace tag
