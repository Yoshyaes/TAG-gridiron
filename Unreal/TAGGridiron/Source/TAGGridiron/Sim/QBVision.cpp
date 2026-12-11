// The quarterback's eyes (Sim/QBVision.h): the gaze and its cone each step, a throw's cost off them, the defence's read.
#include "QBVision.h"

#include <algorithm>
#include <cmath>

#include "PlaySim.h"

namespace tag {

namespace {
constexpr double kDeg = kPi / 180;
constexpr double kMaxLook = 105 * kDeg;   // as far round as he looks from the pocket (past it he is turning his back)
constexpr double kDwellDeg = 6;           // a gaze held within this many degrees is a stare (the defence reads it)
constexpr double kSeeDeg = 100;           // a defender sees the quarterback's eyes facing within this of him (body and head)
constexpr size_t kHist = 120;             // samples kept (2 s: the slowest read is ~0.6 s behind)

/** Defender d faces the quarterback (his eyes are on him: a man turned to run with a receiver is not reading them). */
bool seesQb(const Ent* d, const Ent* q) {
  const V2 to = sub(q->pos, d->pos);
  if (len(to) < 1e-6) return true;
  return std::fabs(vis::angDiff(angleOf(to), d->face)) <= kSeeDeg * kDeg;
}
}  // namespace

const QbVision::Sample* QbVision::at(double now, double lag) const {
  for (auto it = hist.rbegin(); it != hist.rend(); ++it)
    if (it->t <= now - lag + 1e-9) return &*it;
  return nullptr;
}

// ------------------------------------------------------------------ the shapes
namespace vis {
double fall(double offDeg, double halfDeg, double core, double soft) {
  if (halfDeg <= 1e-9) return 1;
  const double x = clamp((offDeg / halfDeg - core) / (std::max)(1e-6, soft), 0.0, 1.0);
  return x * x * (3 - 2 * x);
}

double halfDeg(const Tune& tn, double A, double pressure, double moving, bool hit, double clean) {
  double h = clamp(tn.visHalf + (A - 70) * tn.visHalfK, 8.0, 45.0);
  h *= 1 - tn.visPress * clamp(pressure, 0.0, 1.0);
  h *= 1 - tn.visMove * clamp(moving, 0.0, 1.0);
  if (hit) h *= tn.visHit;
  h *= 1 + tn.visClean * clamp(clean, 0.0, 1.0);
  return (std::max)(5.0, h);
}

double noLook(const Tune& tn, double A) { return tn.visNoLook * clamp((A - tn.visNoLookMin) / (std::max)(1.0, 99 - tn.visNoLookMin), 0.0, 1.0); }

double turnDeg(const Tune& tn, double A) { return (std::max)(90.0, tn.visTurn + (A - 70) * tn.visTurnK); }

double accMul(const Tune& tn, double f, double nl) { return 1 + tn.visAcc * f * (1 - nl); }

double turnTime(const Tune& tn, double offDeg, double f, double turnDegS, double nl) {
  return (std::min)(tn.visTurnMax, offDeg / (std::max)(1.0, turnDegS)) * f * (1 - nl);
}

double angDiff(double a, double b) {
  double d = std::fmod(a - b + kPi, 2 * kPi);
  if (d < 0) d += 2 * kPi;
  return d - kPi;
}

double readK(double pr) { return clamp(0.35 + (pr - 50) * 0.013, 0.2, 1.0); }
}  // namespace vis

// ------------------------------------------------------------------ the gaze
bool PlaySim::visActive() const {
  if (tune().qbVision <= 0 || !qb || cfg.kick || cfg.place || !cfg.offPlay || !passPlay()) return false;
  if (ball.holder != qb || ball.mode != BallMode::Held || passThrown) return false;
  // (in the pocket, or out of it on a scramble still behind the line, looking to throw)
  if (qb->state != EntState::QB && !(scramble && qb->pos.x <= los)) return false;
  if (qb->userControlled) return qbEyes.userMode > 0;
  return tune().qbVision >= 2;
}

V2 PlaySim::visPoint(double yd) const { return qb ? add(qb->pos, fromAngle(qbEyes.gaze, yd)) : V2{los, by}; }

double PlaySim::visOffDeg(const Ent* r) const {
  if (!qb || !r) return 0;
  return std::fabs(vis::angDiff(angleOf(sub(r->pos, qb->pos)), qbEyes.gaze)) / kDeg;
}

double PlaySim::visFall(const Ent* r) const { return vis::fall(visOffDeg(r), qbEyes.halfDeg, tune().visCore, tune().visSoft); }

double PlaySim::visReadPen(const Ent* r) const {
  if (!qbEyes.on || !qb || qb->userControlled || !r) return 0;
  return tune().visRead * visFall(r);
}

double PlaySim::visWant(const Ent* q) {
  const Ratings& rt = q->r();
  const double A = vis::readRating(rt.awareness, rt.decision);
  auto angTo = [&](const Ent* e) { return clamp(angleOf(sub(e->pos, q->pos)), -kMaxLook, kMaxLook); };
  // the wind-up: his head goes to the man he throws to
  if (pendingThrow && pendingThrow->tgt) return angTo(pendingThrow->tgt);
  std::vector<const Ent*> reads;
  for (const std::string& role : readOrder) {
    const Ent* x = offRole(role);
    if (x && x->eligible && x->state != EntState::Down) reads.push_back(x);
  }
  const Ent* first = reads.empty() ? nullptr : reads[0];
  // through the drop: a poor reader stares his first read down from the snap, a good one looks the other way (the
  // safety's), the rest keep their eyes down the middle; the best hold the look-off a beat past the plant
  const double lookOffK = clamp((A - 80) / 15, 0.0, 1.0);
  auto preDrop = [&]() -> double {
    if (!first) return 0;
    if (A < tune().visStare) return angTo(first);
    if (A >= 80) return -angTo(first) * 0.8;
    return 0;
  };
  const bool lookingOff = first && A >= 80 && dropDone && t < dropDoneT + tune().visLookOff * lookOffK;
  auto progression = [&](size_t idx) { return reads.empty() ? qbEyes.gaze : angTo(reads[(std::min)(idx, reads.size() - 1)]); };
  if (q->userControlled) {
    UserInput& in = inputOf(q);
    // his own look: a receiver's button with the modifier holds them on him, the stick puts them where it points, the
    // keyboard turns them
    if (!in.lookTo.empty()) {
      const Ent* x = offRole(in.lookTo);
      if (x && x->eligible && x->state != EntState::Down) qbEyes.lock = x, qbEyes.overrideT = t;
      in.lookTo.clear();
    }
    if (len(in.look) >= 0.4) {
      qbEyes.lock = nullptr;
      qbEyes.manual = clamp(angleOf(in.look), -kMaxLook, kMaxLook);
      qbEyes.overrideT = t;
    }
    if (std::fabs(in.lookTurn) > 0.05) {
      if (qbEyes.lock) qbEyes.manual = angTo(qbEyes.lock), qbEyes.lock = nullptr;
      qbEyes.manual = clamp(qbEyes.manual + clamp(in.lookTurn, -1.0, 1.0) * 150 * kDeg * SIM_DT, -kMaxLook, kMaxLook);
      qbEyes.overrideT = t;
    }
    if (qbEyes.lock && qbEyes.lock->state == EntState::Down) qbEyes.manual = angTo(qbEyes.lock), qbEyes.lock = nullptr;
    if (qbEyes.userMode == 2 || t - qbEyes.overrideT < tune().visHold) return qbEyes.lock ? angTo(qbEyes.lock) : qbEyes.manual;
    // Assisted: the play's reads, each for as long as his decision rating gives one (thinkQB's read time)
    if (!dropDone) return preDrop();
    if (lookingOff) return -angTo(first) * 0.8;
    const double readTime = (0.78 - (rt.decision - 50) * 0.005) * (cfg.offPlay->type == PlayType::PlayAction ? tune().paRead : 1.0);
    qbEyes.readT += SIM_DT;
    if (qbEyes.readT > readTime && !reads.empty()) {
      qbEyes.readT = 0;
      qbEyes.readIdx = (qbEyes.readIdx + 1) % reads.size();
    }
    qbEyes.manual = progression(qbEyes.readIdx);  // (taken over from here if he moves them)
    return qbEyes.manual;
  }
  // the CPU's: his progression (thinkQB's read)
  if (!dropDone) return preDrop();
  if (lookingOff) return -angTo(first) * 0.8;
  return qbLook ? angTo(qbLook) : qbEyes.gaze;
}

void PlaySim::updateVision(double dt) {
  qbEyes.on = visActive();
  if (!qbEyes.on) {
    if (qb && qb->userControlled) inputOf(qb).lookTo.clear();  // (a look asked for with nothing to look with)
    return;
  }
  const Ent* q = qb;
  const Ratings& rt = q->r();
  const double A = vis::readRating(rt.awareness, rt.decision);
  const double p = (std::min)(1.0, pressureOn(q));
  const double mv = (std::min)(1.0, q->speed() / (std::max)(1e-6, q->vmax));
  qbEyes.cleanT = p > 0 ? 0 : qbEyes.cleanT + dt;
  const double h = vis::halfDeg(tune(), A, p, mv, q->stun > 0, (std::min)(1.0, qbEyes.cleanT));
  qbEyes.turnDeg = vis::turnDeg(tune(), A);
  const double want = visWant(q);
  if (!qbEyes.started) {
    qbEyes.started = true;
    qbEyes.halfDeg = h;
    qbEyes.gaze = want;
    qbEyes.dwellAt = want;
  } else {
    // (the cone eases to its new width; the head turns at its rate)
    qbEyes.halfDeg += (h - qbEyes.halfDeg) * (std::min)(1.0, dt / 0.2);
    const double maxStep = qbEyes.turnDeg * kDeg * dt;
    qbEyes.gaze += clamp(vis::angDiff(want, qbEyes.gaze), -maxStep, maxStep);
  }
  qbEyes.gaze = clamp(qbEyes.gaze, -kMaxLook, kMaxLook);
  qbEyes.want = want;
  if (std::fabs(vis::angDiff(qbEyes.gaze, qbEyes.dwellAt)) < kDwellDeg * kDeg) {
    qbEyes.dwell += dt;
  } else {
    qbEyes.dwell = 0;
    qbEyes.dwellAt = qbEyes.gaze;
  }
  // the man he is looking at: the receiver on his route nearest the gaze, inside the cone
  qbEyes.lookEnt = nullptr;
  double best = qbEyes.halfDeg;
  for (const Ent* o : off) {
    if (o == q || !o->eligible || o->state != EntState::Route) continue;
    const double d = visOffDeg(o);
    if (d < best) best = d, qbEyes.lookEnt = o;
  }
  qbEyes.hist.push_back(QbVision::Sample{t, qbEyes.gaze, qbEyes.dwell, qbEyes.lookEnt});
  while (qbEyes.hist.size() > kHist) qbEyes.hist.pop_front();
}

// ------------------------------------------------------------------ the throw's cost
double PlaySim::visThrowTurn(const Ent* q, const Ent* tgt) {
  qbEyes.throwSet = false;
  if (!qbEyes.on || !tgt || q != qb) return 0;
  const Ratings& rt = q->r();
  const double nl = vis::noLook(tune(), vis::readRating(rt.awareness, rt.decision));
  qbEyes.throwOffDeg = visOffDeg(tgt);
  qbEyes.throwFall = vis::fall(qbEyes.throwOffDeg, qbEyes.halfDeg, tune().visCore, tune().visSoft);
  qbEyes.throwTurn = vis::turnTime(tune(), qbEyes.throwOffDeg, qbEyes.throwFall, qbEyes.turnDeg, nl);
  qbEyes.throwAcc = vis::accMul(tune(), qbEyes.throwFall, nl);
  qbEyes.throwSet = true;
  return qbEyes.throwTurn;
}

double PlaySim::visThrowAcc() {
  if (!qbEyes.throwSet) return 1.0;
  qbEyes.throwSet = false;
  return qbEyes.throwAcc;
}

// ------------------------------------------------------------------ the defence's read
double PlaySim::visZoneEyes(const Ent* d, const Ent* r) const {
  if (!qbEyes.on) return r == qbLook ? tune().zoneEyes : 0;
  const QbVision::Sample* s = qbEyes.at(t, d->reactT + tune().visLag);
  if (!s || !s->look || s->look != r || !seesQb(d, qb)) return 0;
  return tune().zoneEyes * tune().visUnder * vis::readK(d->r().playRec) * (0.4 + 0.6 * (std::min)(1.0, s->dwell / (std::max)(1e-6, tune().visDwell)));
}

double PlaySim::visDeepShift(const Ent* d, const V2& tgt) const {
  if (!qbEyes.on || tune().visDeepLean <= 0) return 0;
  const QbVision::Sample* s = qbEyes.at(t, d->reactT + tune().visLag);
  if (!s || !seesQb(d, qb)) return 0;
  const double dx = tgt.x - qb->pos.x;
  if (dx < 3) return 0;
  // where the gaze crosses his depth, and how long it has been held there
  const double g = clamp(s->gaze, -80 * kDeg, 80 * kDeg);
  const double yg = clamp(qb->pos.y + std::tan(g) * dx, 0.0, FIELD_W);
  const double w = (std::min)(1.0, s->dwell / (std::max)(1e-6, tune().visDwell));
  return clamp(yg - tgt.y, -tune().visDeepLean, tune().visDeepLean) * vis::readK(d->r().playRec) * w;
}

}  // namespace tag
