// The trench and zone rules refit together (Research/EAGameplay/04 A1 and A7, 03 Adopt 5; 2026-12-10).
//
// The front's gap fits let go of the back once he has picked his gap (Tune::gapRelease), not only once the ball is past the
// line: held to the line, a fitted front was a step late to every run that did not come at its own gap. A gap run's down
// blocks have a back side that keeps its men (Tune::downBlock 2). An underneath zone defender with nobody in his area
// finds work (Tune::zoneWork) instead of standing on his landmark. A tired man in a block gives some of his skill
// (Tune::blockFat). A zone defender breaks on a throw once he can see the ball (Tune::zoneSight). Each is off at 0, and
// then nothing here is read: the sim is as it was.
#include <algorithm>
#include <cmath>
#include <vector>

#include "PlaySim.h"

namespace tag {

double PlaySim::downShift(const Ent* b, double playDir) const {
  const double side = (b->pos.y - by) * playDir;  // (> 0: the play side of the ball)
  // 1: the play side blocks down a gap, everyone else - the center too - hinges a gap toward the play. The back side
  // stepped play side left its end to the center two gaps away: the center chased him into the backfield, a third of the
  // back side not on a man a second into the play (probe, 2026-12-10), power 3.2 yd a carry against 4.0 without.
  if (tune().downBlock < 2) return side > -0.3 ? -playDir * 1.3 : playDir * 1.3;
  // 2: the play side blocks down - when somebody kicks out the end man (a kick-out or trap the play draws, by a man there to
  // pull: a covered lineman blocks the man on him - PlaySim::resolveRunJobs); without one, it blocked down and left that end
  // to a guard two gaps inside him, who never got there. The center blocks back, half a gap, onto the man over the pulling
  // guard; the back side keeps the man over and outside him (its hinge is a gap held, not a man passed on)
  if (side > 0.3) return downKick() ? -playDir * 1.3 : 0.0;
  if (side > -0.3) return -playDir * 0.65;
  return 0.0;
}

double PlaySim::downAngle(const Ent* b, const Ent* d) const {
  if (tune().downBlock < 2 || tune().downEdge == 0 || tune().runJobs <= 0 || cfg.kick || cfg.place || !cfg.offPlay || cfg.offPlay->type != PlayType::Run) return 0;
  const std::optional<RunScheme>& run = cfg.offPlay->run;
  if (!run || !run->down || !(b->isOL || b->role.rfind("TE", 0) == 0) || d->side == b->side) return 0;
  // a play-side lineman on a man inside him (toward the back side), the ball still behind the line: he hits him from the
  // side the hole is on, and drives him away from it (the leverage rule reads the man at his shoulder as the defender's:
  // down blocks came out ~1.4 points of edge and half the drive short of the base blocks - probe, 2026-12-10)
  const double playDir = jsSign(orIfZero(runAimDy(), 0.001));
  if ((b->pos.y - by) * playDir <= 0.3 || (b->pos.y - d->pos.y) * playDir < 0.5) return 0;
  if (ball.holder && ball.holder->side == b->side && ball.holder->pos.x > los + 0.5) return 0;
  return tune().downEdge;
}

bool PlaySim::downKick() const {
  const RunScheme& rs = *cfg.offPlay->run;
  // (as resolveRunJobs reads the jobs: no H-back to kick out the end, the back-side guard's wrap is the kick-out)
  for (const BlockJob& j : rs.jobs) {
    const bool kick = j.job == "kick" || j.job == "trap";
    const bool wrapKick = j.job == "wrap" && [&] {
      for (const BlockJob& k : rs.jobs)
        if (k.job == "kick" && !jobMan(k.who)) return true;
      return false;
    }();
    if (!kick && !wrapKick) continue;
    const Ent* m = jobMan(j.who);
    if (!m || m->state != EntState::RunBlock || m == qb) continue;
    bool covered = false;
    if (m->isOL)
      for (const Ent* d : def)
        if (d->isDL && d->pos.x < los + 2.0 && std::fabs(d->pos.y - m->pos.y) < 0.75) covered = true;
    if (!covered) return true;
  }
  return false;
}

bool PlaySim::backCommitted(const Ent* e, const Ent* c) const {
  const double deg = tune().gapRelease;
  if (deg <= 0 || !c || !e) return false;
  // running at the line, up the field: his heading no more than deg off straight up it
  const double sp = c->speed();
  if (sp < 2.5 || c->vel.x <= 0 || c->pos.x < los - 4.0) return false;
  if (std::atan2(std::fabs(c->vel.y), c->vel.x) * 180 / kPi > deg) return false;
  // the edge man keeps him inside until he has turned it up inside him
  if (e->contain) return (e->pos.y - c->pos.y) * e->contain > 0;
  return true;
}

bool PlaySim::lookForWork(const Ent* e, const V2& spot, double radius, V2& tgt) const {
  const Tune& k = tune();
  if (k.zoneWork <= 0 || e->userControlled || !qb || cfg.kick || cfg.place) return false;
  // the nearest route to his area past it: the one the quarterback is looking at the nearer by his eyes' pull, one behind
  // him (he sinks under it) the nearer by zoneWorkSink
  const Ent* best = nullptr;
  double bs = 1e9;
  for (const Ent* r : off) {
    if (r->state != EntState::Route) continue;
    const double d = dist(r->pos, spot);
    if (d > radius + k.zoneWork) continue;
    const double s = d - (r == qbLook && t > 1.0 ? k.zoneEyes : 0.0) - (r->pos.x > e->pos.x + 1.0 ? k.zoneWorkSink : 0.0);
    if (s < bs) {
      bs = s;
      best = r;
    }
  }
  if (!best) return false;
  // under him, between him and the quarterback, as he plays a man in his area (read as late as he reads that man)
  const double lag = clamp((0.15 + (99 - e->r().zoneCov) * 0.008) * e->fx.zoneLag + best->fx.sepLag * 0.5, 0.02, 1.2);
  const V2 tp = add(best->pos, scale(delayedVel(best, lag), 0.45));
  const V2 under = add(tp, scale(norm(sub(qb->pos, tp)), k.zoneUnder));
  const V2 offs = sub(under, spot);
  const double ol = len(offs);
  const double leash = radius * 0.8 + k.zoneWork * k.zoneWorkLeash;
  tgt = ol > leash ? add(spot, scale(offs, leash / ol)) : under;
  return true;
}

double PlaySim::blockFatEdge(const Ent* d, const std::vector<Ent*>& blockers, double dSkill, double avgB) const {
  const double k = tune().blockFat;
  if (k <= 0 || blockers.empty()) return 0;
  double bf = 0;
  for (const Ent* b : blockers) bf += b->p ? b->p->fatigue : 0.0;
  bf /= static_cast<double>(blockers.size());
  const double df = d->p ? d->p->fatigue : 0.0;
  return k * (df * dSkill - bf * avgB);
}

double PlaySim::breakT(const Ent* e) const {
  if (e->state == EntState::Man) return e->reactT + 0.12;
  const double r = e->reactT * tune().zoneReactK;
  // (his eyes are on the quarterback: the throw is his cue. Turned away from the ball - his body more than eyesDeg off where
  // it comes from - he has to turn his head to it first, as canSeeBall has it)
  if (tune().zoneSight <= 0 || tune().eyesOn <= 0 || ballFacingDeg(e) <= tune().eyesDeg) return r;
  return r + tune().eyesTurnT * tune().zoneSight;
}

}  // namespace tag
