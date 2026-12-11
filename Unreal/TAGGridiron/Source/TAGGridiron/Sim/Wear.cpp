// Wear by body region (Wear.h).
#include "Wear.h"

#include <algorithm>
#include <cmath>

#include "PlaySim.h"

namespace tag {

namespace {

// (all ASSUMED - Wear.h)
constexpr double kWrHitRef = 300;      // N s: a full-speed tackle between two 100 kg men closing at 6 m/s does kHitUnits
constexpr double kWrHitUnits = 10;     // wear units a reference hit does to the man hit (spread over its regions)
constexpr double kWrTacklerShare = 0.4;  // ... the tackler's own share of it, and the assist's
constexpr double kWrAssistShare = 0.25;
constexpr double kWrTrenchPerS = 0.6;  // units a second of a lineman's snap (his reps: core 2/3, legs 1/3)
constexpr double kWrHalf = 40;       // units on a region where it takes half the most it can
constexpr double kWrRestBench = 0.96;  // x his wear for a play he sits out
constexpr double kWrRestField = 0.995;  // ... and one he plays (between the snaps)
constexpr double kWrRestQuarter = 0.85, kWrRestHalf = 0.6;
constexpr double kWrBaseInjury = 0.00028;  // (the flat roll it replaces: Game::finishPlay)
constexpr double kWrFull = 160;    // summed units that count as "as worn as wear gets" on the screens (wearLevel 1)

// the most each region takes off, in rating points: legs, arm, hands, core
struct WrLoss {
  double speed, accel, agility, throwPower, acc, catching, carrying, breakTackle, strength, tackling;
};
constexpr WrLoss kWrMaxLoss{4, 4, 5, 5, 4, 5, 5, 6, 3, 3};

double& wrReg(Player& p, BodyRegion r) { return p.wear[static_cast<int>(r)]; }
/** His wrShare of the most a region's wear can take off (0..1, saturating). */
double wrShare(const Player& p, BodyRegion r) {
  const double w = p.wear[static_cast<int>(r)];
  return w <= 0 ? 0 : tune().wearFx * w / (w + kWrHalf);
}
/** A hit's wear onto a man: units x his build (the strong take less), split over regions. */
void wrLand(Player& p, double units, std::initializer_list<std::pair<BodyRegion, double>> split) {
  const double build = clamp(1.2 - 0.004 * p.r.strength, 0.7, 1.2);
  for (const auto& s : split) wrReg(p, s.first) += units * build * s.second * tune().wearK;
}
double wrMassKg(const Ent* e) { return (std::max)(40.0, e->p->weightLb * 0.4536); }

}  // namespace

const char* bodyRegionName(BodyRegion r) {
  switch (r) {
    case BodyRegion::Legs: return "legs";
    case BodyRegion::Arm: return "arm";
    case BodyRegion::Hands: return "hands";
    case BodyRegion::Core: return "core";
  }
  return "?";
}

bool wearOn() { return tune().wear > 0; }

void wearReset(Team& t) {
  for (const auto& p : t.roster)
    for (double& w : p->wear) w = 0;
}

void wearAfterPlay(const PlaySim& sim, Team& home, Team& away) {
  if (!wearOn() || sim.cfg.place) return;
  // the tackles: the impulse of each contact made (a whiff has none)
  for (const PlaySim::TackleCommit& k : sim.tks) {
    if (!k.tkDone || !k.tkBy || !k.tkCar || !k.tkBy->p || !k.tkCar->p || k.tkFate == 2) continue;
    const V2 rel = sub(k.tkByVel, k.tkCarVel);
    const V2 n = sub(k.tkCarAt, k.tkByAt);
    const double closing = len(n) > 0.05 ? (std::max)(0.0, dot(rel, norm(n))) : len(rel);  // yd/s
    const double m1 = wrMassKg(k.tkBy), m2 = wrMassKg(k.tkCar);
    double J = m1 * m2 / (m1 + m2) * closing * 0.9144;  // N s
    if (k.tkBig) J *= 1.5;
    if (k.tkArm) J *= 0.6;            // (a glancing arm tackle)
    if (k.tkFate == 3) J *= 0.6;      // (broken: he took it and stayed up)
    const double u = kWrHitUnits * J / kWrHitRef;
    Player& car = *k.tkCar->p;
    if (k.tkSack || k.tkFate == 4) wrLand(car, u, {{BodyRegion::Arm, 0.5}, {BodyRegion::Core, 0.35}, {BodyRegion::Legs, 0.15}});
    else if (k.tkDive) wrLand(car, u, {{BodyRegion::Legs, 0.7}, {BodyRegion::Core, 0.3}});
    else wrLand(car, u, {{BodyRegion::Legs, 0.5}, {BodyRegion::Core, 0.5}});
    if (k.tkFumble || k.tkStrip) wrLand(car, u, {{BodyRegion::Hands, 0.6}});
    wrLand(*k.tkBy->p, u * kWrTacklerShare, {{BodyRegion::Core, 0.6}, {BodyRegion::Legs, 0.2}, {BodyRegion::Arm, 0.2}});
    if (k.tkAssist && k.tkAssist->p) wrLand(*k.tkAssist->p, u * kWrAssistShare, {{BodyRegion::Core, 0.6}, {BodyRegion::Legs, 0.4}});
  }
  // the trench: a lineman's snap is reps of contact whether anyone is tackled or not
  const double dur = sim.result ? sim.result->duration : 0;
  if (!sim.isReturn())
    for (const Ent* e : sim.ents)
      if (e->p && (e->isOL || e->isDL)) wrLand(*e->p, kWrTrenchPerS * (std::min)(dur, 6.0), {{BodyRegion::Core, 2.0 / 3}, {BodyRegion::Legs, 1.0 / 3}});
  // rest: the men who sat it out get more of it back
  auto rest = [&](Team& t) {
    for (const auto& p : t.roster) {
      bool on = false;
      for (const Ent* e : sim.ents)
        if (e->p == p.get()) on = true;
      for (double& w : p->wear) w *= on ? kWrRestField : kWrRestBench;
    }
  };
  rest(home);
  rest(away);
}

void wearBreak(Team& t, bool half) {
  if (!wearOn()) return;
  for (const auto& p : t.roster)
    for (double& w : p->wear) w *= half ? kWrRestHalf : kWrRestQuarter;
}

double wearInjuryChance(const Player& p) {
  if (!wearOn()) return kWrBaseInjury;
  double w = 0;
  for (double x : p.wear) w += x;
  const double fl = clamp(tune().wearInjFloor, 0.0, 1.0);
  return kWrBaseInjury * (fl + (1 - fl) * w / (std::max)(1e-6, tune().wearInjRef));
}

void wearRatings(const std::vector<Ent*>& ents) {
  if (!wearOn() || tune().wearFx <= 0) return;
  for (Ent* e : ents) {
    if (!e->p) continue;
    const Player& p = *e->p;
    const double lg = wrShare(p, BodyRegion::Legs), am = wrShare(p, BodyRegion::Arm), hd = wrShare(p, BodyRegion::Hands), co = wrShare(p, BodyRegion::Core);
    if (lg <= 0 && am <= 0 && hd <= 0 && co <= 0) continue;
    Ratings& r = e->rr;
    const double dSpeed = kWrMaxLoss.speed * lg, dAccel = kWrMaxLoss.accel * lg, dAgi = kWrMaxLoss.agility * lg;
    r.speed -= dSpeed;
    r.accel -= dAccel;
    r.agility -= dAgi;
    r.throwPower -= kWrMaxLoss.throwPower * am;
    r.accShort -= kWrMaxLoss.acc * am;
    r.accMid -= kWrMaxLoss.acc * am;
    r.accDeep -= kWrMaxLoss.acc * am;
    r.catching -= kWrMaxLoss.catching * hd;
    r.catchInTraffic -= kWrMaxLoss.catching * hd;
    r.carrying -= kWrMaxLoss.carrying * hd;
    r.breakTackle -= kWrMaxLoss.breakTackle * co;
    r.strength -= kWrMaxLoss.strength * co;
    r.tackling -= kWrMaxLoss.tackling * co;
    // his legs move his body too (the Ent's own formulas, as PlaySim::applyAbilities does)
    const double fat = 1 - 0.1 * p.fatigue;
    e->vmax -= dSpeed * 0.057 * 0.97 * fat;
    e->tau = e->tau + dAccel * 0.0078 / fat;
    e->latA -= dAgi * 0.12 * fat;
  }
}

double wearLevel(const Player& p) {
  double w = 0;
  for (double x : p.wear) w += x;
  return clamp(w / kWrFull, 0.0, 1.0);
}

double wearLevel(const Player& p, BodyRegion r) { return clamp(p.wear[static_cast<int>(r)] / (kWrFull / 2), 0.0, 1.0); }

BodyRegion wearWorst(const Player& p) {
  int best = 0;
  for (int i = 1; i < kBodyRegions; i++)
    if (p.wear[i] > p.wear[best]) best = i;
  return static_cast<BodyRegion>(best);
}

}  // namespace tag
