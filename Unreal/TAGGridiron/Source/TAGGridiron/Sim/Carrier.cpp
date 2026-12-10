// The ball carrier's moves in the hands and the option read: see Carrier.h.
#include "Carrier.h"

#include <algorithm>
#include <cmath>

namespace tag {

double quickAtSpeed(const Ent* e) {
  const double agi = e->r().agility - 50;
  if (tune().quickLaw <= 0) return agi * 0.03;
  // quick is not fast (EA's "explosive locomotion"): the agility a back, a receiver or a defensive back has shows at speed
  // (a 99 corners and stops 2.45 yd/s2 harder than a 50, 0.03 a point before), a lineman's as before; and a light man
  // turns his mass more easily (0.01 yd/s2 a lb off 215, at most 1.5 either way). A 50 of 215 lb is where he was.
  // (design values, not fitted to tracking data: the repo holds none - held to the calibration with SimCalibrate)
  double k = 0.04;
  switch (e->p->pos) {
    case Pos::RB:
    case Pos::WR:
    case Pos::CB:
    case Pos::S: k = 0.05; break;
    case Pos::OT:
    case Pos::OG:
    case Pos::C:
    case Pos::DE:
    case Pos::DT: k = 0.03; break;
    default: break;
  }
  return agi * k + clamp((215 - e->p->weightLb) * 0.01, -1.5, 1.5);
}

double moveClipLen(Move m) {
  // (the placed captures' own spans in Tools/Anim/mocap_map.py: start .. end of the source take)
  switch (m) {
    case Move::Juke: return 1.0;      // BC_JUKE_AGILE_LEFT / RIGHT 0.2 - 1.2 s
    case Move::Spin: return 1.1;      // BC_Agile_Spin_Left_Sloppy 0.3 - 1.4 s, BC_Big_Spin_Right 0 - 1.1 s
    case Move::Truck: return 1.2;     // Brkn_Tackle_Truck_D1 0.3 - 1.5 s
    case Move::StiffArm: return 1.4;  // 2014_Montage_RB_StiffArm 0 - 1.4 s
    case Move::Hurdle: return 1.28;   // BC_Hurdle_Tap_Jog_T1 0 - 1.28 s
    default: return 0;
  }
}

double moveChainT(Move from, Move to, bool sameSide) {
  // (the stutter is the set-up: the next move comes out of its gather; a second stutter waits for the first to end)
  if (from == Move::Stutter) return to == Move::Stutter ? moveWindow(Move::Stutter) + 0.25 : 0.15;
  const double len = moveClipLen(from);
  if (len <= 0) return 0.6;
  // the share of the first move's capture he must be through before the next can branch out of it: the same move again
  // (the same way, for a juke) waits for the first to finish its plant and come round; after a hurdle he has to land;
  // out of a truck's lowered shoulder he gathers before he can cut; a juke back the other way is a second plant; the
  // rest flow (the juke into the spin, the truck into the stiff arm)
  double share = 0.3;
  if (from == to && (from != Move::Juke || sameSide)) share = 0.6;
  else if (from == Move::Hurdle) share = 0.45;
  else if (from == Move::Truck && (to == Move::Juke || to == Move::Spin)) share = 0.4;
  else if (from == Move::Juke && to == Move::Juke) share = 0.35;
  return (std::max)(0.25, len * share);
}

bool moveChainOk(const Ent* e, Move m, double side) {
  // (the last thing that restarted his animT was his last move when the two clocks agree - startMove zeroes both; a catch
  // or a handoff since, and it is the old 0.6 s from that)
  if ((moveClipLen(e->move) > 0 || e->move == Move::Stutter) && std::fabs(e->moveT - e->animT) < 1e-6)
    return e->animT > moveChainT(e->move, m, side * e->moveSide > 0) - 1e-9;
  return e->animT > 0.6;
}

void PlaySim::stutterSetUp(Ent* c) {
  c->setupUntil = t + kSetupWindow;
  for (Ent* d : defendersOf(c)) {
    if (!d->free()) continue;
    const V2 rel = sub(c->pos, d->pos);
    const double dd = len(rel);
    if (dd > kSetupNear || dd < 1e-6) continue;
    // (facing him: his run, or standing his body, turned to the carrier - a man chasing from behind is not fooled)
    const V2 to = scale(rel, 1 / dd);
    const V2 look = d->speed() > 1.0 ? norm(d->vel) : V2{std::cos(d->face), std::sin(d->face)};
    if (dot(look, to) < kSetupFacing) continue;
    d->gatherUntil = t + kGatherBase + (99 - d->r().playRec) * kGatherRec;
  }
}

bool PlaySim::optionWindow() const {
  if (!qb || !qb->userControlled || !cfg.offPlay || !cfg.offPlay->run || cfg.offPlay->run->read != "end" || !meshOn()) return false;
  return !handedOff && !readDone_ && !mesh().toss && ball.holder == qb && ball.mode == BallMode::Held && t >= mesh().T - 0.25 - kKeepWindow - 1e-9;
}

void PlaySim::optionPress(const Ent* e) {
  if (e == qb && optionWindow()) userPull_ = true;
}

bool PlaySim::readEndSqueezes() const {
  const Ent* e = readEnt;
  if (!e || !cfg.offPlay || !cfg.offPlay->run) return endRoll_ < 0.5;
  // what he has seen: the back coming at his inside gap (the run he has to squeeze), the quarterback's legs (the man
  // he must stay home for), the call (a spy behind him for the quarterback), and his own discipline
  const double outside = orIfZero(jsSign(e->pos.y - by), 1);
  const double gapY = by + outside * 1.2;
  double threat = 0;
  if (const Ent* rb = offRole(cfg.offPlay->run->carrier)) threat = clamp(1 - std::fabs(rb->pos.y + rb->vel.y * 0.5 - gapY) / 4.0, 0.0, 1.0);
  const double legs = clamp((qb->r().speed - 60) / 35, 0.0, 1.0);
  const bool spy = cfg.defCall && cfg.defCall->tech == CoverTech::Spy;
  const double x = kReadBase + kReadThreat * (threat - 0.5) - kReadLegs * (legs - 0.4) - (e->r().playRec - 70) * kReadRec - (spy ? kReadSpy : 0.0);
  return endRoll_ < sigmoid(x);
}

double PlaySim::stutterGather(const Ent* e, const Ent* c, double sp) const {
  // he sinks his hips and comes to balance, well under the carrier's pace: an agile man gives up less of it
  const double pace = 0.5 + c->speed() * (0.25 + e->r().agility / 600);
  return (std::min)(sp, (std::max)(1.0, pace));
}

}  // namespace tag
