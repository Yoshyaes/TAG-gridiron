// The user's hand in a pass (PassInput.h): his press for the ball graded and typed, the throw's lead, a defender's swat
// or pick, the knock-out at the catch, and why a pass fell incomplete. All of it is read by the pass's commit
// (PlaySim::commitPass / rollCatch / commitMan) and the catch (catchBy); with no human's press in the play every function
// here gives back exactly what the sim had before (0, false, the old number), so a CPU game does not move a bit.
#include "PlaySim.h"

#include <algorithm>
#include <cmath>
#include <cstdio>

namespace tag {

const char* ballPlayName(BallPlay k) {
  switch (k) {
    case BallPlay::Possession: return "possession";
    case BallPlay::Rac: return "run after catch";
    case BallPlay::Aggressive: return "aggressive";
    case BallPlay::Swat: return "swat";
    case BallPlay::Pick: return "pick";
    default: return "plain";
  }
}

const char* passWhyName(PassWhy w) {
  switch (w) {
    case PassWhy::Hands: return "off his hands";
    case PassWhy::Covered: return "tight coverage";
    case PassWhy::BadBall: return "bad ball";
    case PassWhy::Hit: return "hit at the catch";
    case PassWhy::Timing: return "timing";
    case PassWhy::Wet: return "wet ball";
    case PassWhy::BrokenUp: return "broken up";
    case PassWhy::Picked: return "picked";
    case PassWhy::Batted: return "batted at the line";
    case PassWhy::Overthrown: return "overthrown";
    case PassWhy::Underthrown: return "underthrown";
    case PassWhy::Wide: return "off target";
    default: return "";
  }
}

double pressGrade(double o, double freeze, double win, double fade, double floor) {
  if (o < freeze - 1e-9) return 0.0;  // (after the freeze: the play is set)
  if (o <= freeze + win + 1e-9) return 1.0;
  return (std::max)(floor, 1.0 - (o - freeze - win) / (std::max)(fade, 1e-3));
}

const char* pressGradeName(double o, double freeze, double win, double grade) {
  if (o < freeze - 1e-9) return "LATE";
  if (o <= freeze + win + 1e-9) return "PERFECT";
  return grade >= 0.6 ? "GOOD" : "EARLY";
}

// ------------------------------------------------------------------ the press

void PlaySim::notePress(Ent* u, BallPlay k) {
  const Ball& b = ball;
  const bool committed = b.mode == BallMode::Air && !b.fcDone && b.fcFate != 0 && b.fcT >= 0;
  // (after the freeze nothing changes the play: the press is not his - the cue says late - and an earlier one stands)
  if (committed && t >= b.fcFreezeT - 1e-9) return;
  u->ballPressT = t;
  u->ballPressKind = k;
  u->ballPressO = committed ? b.fcT - t : -9;
  u->ballPressGrade = committed ? pressGrade(u->ballPressO, tune().freezeT, tune().pressWin, tune().pressFade, tune().pressFloor) : 0.0;
}

bool PlaySim::pressedBall(const Ent* e) const {
  // (his human's press since this pass left the hand; a man the human has let go of is the CPU's again)
  return e && e->userControlled && passThrown && e->ballPressT >= throwStart - 1e-9;
}

BallPlay PlaySim::pressKind(const Ent* e) const { return pressedBall(e) ? e->ballPressKind : BallPlay::Plain; }

double PlaySim::pressK(const Ent* e, bool contested, double tight) const {
  if (!pressedBall(e)) return 0.0;
  const Tune& tu = tune();
  const double g = e->ballPressGrade * tu.userPlayBall;
  const BallPlay k = e->ballPressKind;
  if (e->side == Side::Def) return g + (k == BallPlay::Swat ? tu.swatK : k == BallPlay::Pick ? -tu.pickRisk : 0.0);
  // a receiver's: his timing, worth less into a tight window; then what his catch type trades
  double s = g * (1.0 - tu.pressTight * clamp(tight, 0, 1));
  if (k == BallPlay::Possession) s += tu.catchPoss;
  else if (k == BallPlay::Rac) s += tu.catchRac * (contested ? 1.0 : 0.3);
  else if (k == BallPlay::Aggressive) s += contested ? tu.catchAggro : tu.catchAggroOpen;
  return s;
}

double PlaySim::pickK(const Ent* e) const {
  return pressedBall(e) && e->side == Side::Def && e->ballPressKind == BallPlay::Pick ? tune().pickInt : 0.0;
}

bool PlaySim::swats(const Ent* e) const { return pressedBall(e) && e->side == Side::Def && e->ballPressKind == BallPlay::Swat; }

double PlaySim::fightK(const Ent* e) const {
  return pressedBall(e) && e->side == Side::Off && e->ballPressKind == BallPlay::Aggressive ? tune().catchAggroPbu : 0.0;
}

double PlaySim::catchKeepFor(const Ent* e, bool contested) const {
  const double keep = contested ? 0.3 : tune().catchKeep;
  // (the catch type the commit counted for him: a possession catch stops to secure it, a run-after-catch catch keeps going)
  if (ball.fcPlayBy != e || e->side != Side::Off) return keep;
  if (ball.fcPlay == BallPlay::Possession) return (std::min)(keep, tune().keepPoss);
  if (ball.fcPlay == BallPlay::Rac) return keep + tune().keepRac;
  return keep;
}

double PlaySim::shoulderFrom(const Ent* e) const { return pressKind(e) == BallPlay::Rac ? tune().racShoulder : 12.0; }

bool PlaySim::rollKnockOut(FateRoll& r, const Ent* e, Ent* dk, double dd, double tight) const {
  const Tune& tu = tune();
  const bool human = pressedBall(e) || pressedBall(dk);
  if (!dk || (!human && tu.koCpu <= 0) || dd > tu.koReach) return false;
  double typeK = 1.0;
  switch (pressKind(e)) {
    case BallPlay::Possession: typeK = tu.koPoss; break;
    case BallPlay::Rac: typeK = tu.koRac; break;
    case BallPlay::Aggressive: typeK = tu.koAggro; break;
    default: break;
  }
  // his hit (tackling and strength) against the receiver's hands in traffic, the closer the harder
  const double hit = (dk->r().tackling + dk->r().strength) * 0.5;
  const double lg = tu.koBase + (hit - 70) / 10 - (e->r().catchInTraffic - 70) / 20 + tu.koTight * clamp(tight, 0, 1) + (swats(dk) ? tu.koSwat : 0.0);
  const double p = (std::min)(0.95, sigmoid(lg) * typeK * (human ? 1.0 : tu.koCpu));
  r.koP = p;
  r.koBy = dk;
  if (!(laneU(dk, 13) < p)) return false;
  r.fate = 2;
  r.ko = true;
  r.cont = true;
  r.contBy = dk;
  return true;
}

// ------------------------------------------------------------------ the throw's lead

V2 PlaySim::leadAim(const Ent* q, const V2& aim) {
  ball.lead = V2{0, 0};
  if (!q || !q->userControlled) return aim;
  UserInput& in = inputOf(q);
  V2 l = in.lead;
  in.lead = V2{0, 0};  // (consumed: one throw's)
  const double ll = len(l);
  if (ll < 0.2) return aim;  // (a thumb resting on the stick is not a lead)
  if (ll > 1) l = scale(l, 1 / ll);
  ball.lead = scale(l, tune().leadMax);
  return add(aim, ball.lead);
}

// ------------------------------------------------------------------ why it fell

void PlaySim::notePassWhy() {
  Ball& b = ball;
  const FateRoll& r = lastRoll_;
  // the press the commit counted: the receiver's, else a defender's in the play
  b.fcPlay = BallPlay::Plain;
  b.fcPlayBy = nullptr;
  b.fcPressK = 0;
  b.fcPressGrade = 0;
  Ent* who = b.target && pressedBall(b.target) ? b.target : nullptr;
  for (Ent* o : def)
    if (!who && pressedBall(o) && (o == b.fcBy || o == b.fcContBy || o == b.fcDefBy)) who = o;
  if (who) {
    b.fcPlay = who->ballPressKind;
    b.fcPlayBy = who;
    b.fcPressGrade = who->ballPressGrade;
    b.fcPressK = who == b.target ? r.kPress : pressK(who);
  }
  b.fcKO = r.ko && b.fcFate == 2 && b.fcBy == b.target;
  b.fcKoBy = b.fcKO ? r.koBy : nullptr;
  b.fcKoP = r.koP;
  b.fcCause = PassWhy::None;
  b.fcCauseK = 0;
  switch (b.fcFate) {
    case 2: {
      if (b.fcKO) {
        b.fcCause = PassWhy::Hit;
        break;
      }
      // the biggest thing the catch's odds lost: the coverage, the throw, the weather, or the user's press come early (what
      // a full one would have been worth); none worth much - off his hands
      const double timing = who == b.target && who ? tune().userPlayBall * (1.0 - b.fcPressGrade) : 0.0;
      const std::pair<double, PassWhy> c[4] = {{r.kCov, PassWhy::Covered}, {r.kBad, PassWhy::BadBall}, {r.kWet, PassWhy::Wet}, {timing, PassWhy::Timing}};
      double best = 0.6;  // (under it: nothing stood out)
      b.fcCause = PassWhy::Hands;
      for (const auto& x : c)
        if (x.first > best) best = x.first, b.fcCause = x.second;
      b.fcCauseK = b.fcCause == PassWhy::Hands ? 0.0 : best;
      break;
    }
    case 3: b.fcCause = b.fcBatted ? PassWhy::Batted : PassWhy::BrokenUp; break;
    case 4: b.fcCause = PassWhy::Picked; break;
    case 5: {
      // nobody got to it: where it comes down against where he will be then, along his run
      const Ent* e = b.target;
      if (!e) break;
      const double s = (std::max)(0.0, b.fcT - t);
      const V2 rp = add(e->pos, scale(e->vel, s));
      const V2 v = sub(b.fcAt, rp);
      const V2 f = e->speed() > 1.0 ? norm(e->vel) : V2{1, 0};
      const double along = dot(v, f), across = std::fabs(f.x * v.y - f.y * v.x);
      b.fcCause = along > 1.0 && along > across ? PassWhy::Overthrown : along < -1.0 && -along > across ? PassWhy::Underthrown : PassWhy::Wide;
      break;
    }
    default: break;
  }
}

std::string PlaySim::passWhyText() const {
  const Ball& b = ball;
  if (!passThrown || b.away || b.fcCommits == 0) return std::string();
  const int fate = b.fcOut > 0 ? b.fcOut : b.fcFate;
  if (fate == 1)
    for (const PlayEvent& e : events)
      if (e.type == "oobcatch") return "caught out of bounds";
  if (fate == 1 || fate == 4 || fate == 0) return std::string();
  char buf[160];
  std::string s;
  // (a pass overturned at the ball to one nobody got to: the commit's cause was for another play)
  const PassWhy why = fate == 5 && b.fcCause != PassWhy::Overthrown && b.fcCause != PassWhy::Underthrown && b.fcCause != PassWhy::Wide ? PassWhy::Wide
                      : fate == 3 && b.fcCause != PassWhy::Batted ? PassWhy::BrokenUp
                      : b.fcCause;
  if (fate == 2) {
    s = std::string("dropped: ") + passWhyName(why == PassWhy::None ? PassWhy::Hands : why);
    if (b.fcKO && b.fcKoP >= 0) {
      std::snprintf(buf, sizeof buf, " (knock-out chance %d%%)", static_cast<int>(std::lround(b.fcKoP * 100)));
      s += buf;
    }
    if (b.fateP >= 0) {
      std::snprintf(buf, sizeof buf, ", catch chance %d%%", static_cast<int>(std::lround(b.fateP * (1.0 - clamp(b.fatePbu, 0, 1)) * 100)));
      s += buf;
    }
  } else {
    s = passWhyName(why);
    if (fate == 3 && b.fatePbu > 0) {
      std::snprintf(buf, sizeof buf, ", breakup chance %d%%", static_cast<int>(std::lround(b.fatePbu * 100)));
      s += buf;
    }
  }
  // the user's press in it
  if (b.fcPlayBy && b.fcPlay != BallPlay::Plain) s += std::string(", ") + ballPlayName(b.fcPlay) + (b.fcPlayBy->side == Side::Def ? "" : " catch");
  return s;
}

}  // namespace tag
