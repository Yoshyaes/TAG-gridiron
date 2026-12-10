// A player's press in the hit (Sim/ContactGrade.h; 2026-12-10, Research/EAGameplay/02, 05, 08 D1-D2): graded at the
// tackle's roll, a press inside a committed tackle's freeze shifted or refused (never dropped without a word), the
// events his marker shows at the contact, and the play's reason for its tackles (the graphics, the play log).
// Included at the end of Sim/Tackle.cpp: it reads that file's meeting draws (uK) and its telemetry (gTk).
// Nothing here runs for a CPU man: a meeting with no player's man in it grades nothing and shifts nothing.

namespace tag {

double PlaySim::tkGradeRoll(TackleCommit& k, const Ent* d, const Ent* c, const V2& Pc, double facing, double T0, bool arm, bool dive, bool isSack) {
  (void)Pc;
  (void)isSack;
  k.grBy = TackleCommit::PressGrade{};
  k.grCar = TackleCommit::PressGrade{};
  if (!d->userControlled && !c->userControlled) return 0.0;
  const bool on = tune().contactGrade > 0;
  // (the lead: on the contact committed when he pressed, if this meeting was open then - else the press to this contact)
  auto leadOf = [&](const Ent* e) { return e->movePressKey == k.key && e->movePressLead >= 0 ? e->movePressLead : T0 - e->movePressT; };
  double shift = 0;
  // the tackler's: the hit stick, the lunge, the wrap
  if (d->userControlled && grade::graded(d->move) && d->moveT <= grade::kSpan + 1e-9) {
    const Move m = d->move;
    const double lead = leadOf(d);
    if (lead >= -1e-9 && lead <= grade::kSpan + 1e-9) {
      grade::Press g = grade::grade(m, (std::max)(0.0, lead), d->movePressSq, grade::moveRating(m, d->r()));
      if (!on) g.band = grade::None, g.q = grade::kOffQ;  // (the old windows: only the lunge and the wrap, as pressed)
      if (m == Move::Hit && on) {
        // (moveTackleAdj gave the window's whole bonus to any press in it; from behind it stays a shove)
        if (facing > -0.3) {
          const Ratings& dr = d->r();
          const double B = 1.0 + (dr.tackling * 0.5 + dr.strength * 0.5 - 70) / 20 + d->speed() / (std::max)(1.0, d->vmax) * 0.5;
          g.shift = B * grade::hitK(g.q) - (d->moveOn(Move::Hit) ? B : 0.0);
        }
        k.grBy = g;
      } else if ((m == Move::Lunge || m == Move::Wrap) && (on || d->moveOn(m))) {
        g.shift = m == Move::Lunge ? grade::lungeAdj(g.q) : grade::wrapAdj(g.q);
        k.grBy = g;
      }
    }
  }
  // the carrier's: the truck, the stiff arm (inside their windows, as before: the grade scales what the window gives)
  if (c->userControlled && on && (c->move == Move::Truck || c->move == Move::StiffArm) && c->moveOn(c->move)) {
    const Move m = c->move;
    const double lead = leadOf(c);
    if (lead >= -1e-9 && lead <= grade::kSpan + 1e-9) {
      const Ratings& cr = c->r();
      // (a truck wants the man square in front; the stiff arm's angle is its window's own gate)
      const double sq = m == Move::Truck ? (std::min)(1.0, (std::max)(0.0, (facing - 0.2) / 0.6)) : 1.0;
      grade::Press g = grade::grade(m, (std::max)(0.0, lead), sq, grade::moveRating(m, cr));
      if (m == Move::Truck && facing > 0.2) {
        const double tr = clamp(0.8 + (cr.breakTackle * 0.5 + cr.strength * 0.5 - 70) / 12 + std::log(c->mass / d->mass) * 1.6, -1.0, 2.6);
        g.shift = tr * (1.0 - grade::carrierK(g.q));
      } else if (m == Move::StiffArm && facing > -0.4 && facing < 0.85) {
        const double sa = 0.7 + (cr.strength - 70) / 15 + (cr.breakTackle - 70) / 20 + (arm || dive ? 0.5 : 0);
        g.shift = sa * (1.0 - grade::carrierK(g.q) * grade::stiffShed(c->movePick));
      }
      k.grCar = g;
    }
  }
  shift = k.grBy.shift + k.grCar.shift;
  return shift;
}

void PlaySim::tkLateInput(Ent* e) {
  TackleCommit* k = tkOpen(e);
  if (!k || k->tkDone || k->tkFate == 0 || t < k->tkFreezeT - 1e-9) return;
  UserInput& in = inputOf(e);
  const bool isCar = e == k->tkCar, isBy = e == k->tkBy;
  Move m = in.stickMove;
  if (m == Move::None && in.juke && isCar && e->hasBall) m = Move::Juke;
  const bool dv = m == Move::None && in.dive && !isCar;
  if (m == Move::None && !dv) return;
  // (taken here: inside the freeze the plan has him - nothing else would read it)
  in.stickMove = Move::None;
  in.juke = false;
  in.dive = false;
  e->lateMoveT = t;
  const int bit = dv ? 1 << 15 : 1 << static_cast<int>(m);
  if (k->tkLate & bit) return;  // (the move buffer offers a press again for a few steps: once is its answer)
  k->tkLate |= bit;
  Ent* other = isCar ? k->tkBy : k->tkCar;
  // the hit stick on a tackle already made: the capture stands, so what it does not show follows the press - the big hit
  // (the hit-stop, the rumble, the booth) and the fumble's odds by its grade, on the meeting's own draw
  if (tune().contactGrade > 0 && isBy && m == Move::Hit && k->tkFate == 1 && !k->tkSack && k->grBy.move == 0) {
    const Ent* c = k->tkCar;
    const V2 to = sub(c->pos, e->pos);
    const V2 run = e->speed() > 0.5 ? norm(e->vel) : V2{std::cos(e->face), std::sin(e->face)};
    grade::Press g = grade::grade(Move::Hit, (std::max)(0.0, k->tkT - t), len(to) > 1e-6 ? grade::squareOf(dot(run, norm(to))) : 1.0, grade::moveRating(Move::Hit, e->r()));
    g.late = true;
    const V2 cdir = len(c->vel) > 0.5 ? norm(c->vel) : V2{goalDir(c), 0};
    const double facing = len(to) > 1e-6 ? dot(scale(norm(to), -1.0), cdir) : 1.0;
    if (facing > -0.3 && g.q >= grade::kBigQ) k->tkBig = true;
    if (!k->tkFumble && k->tkPfHit > 0 && uK(k->key, 6) < k->tkPf / k->tkPfHit * grade::fumbleK(g)) {
      k->tkFumble = true;
      k->tkSpotT = -1;
    }
    k->grBy = g;
    gTk.late["hit stick, shifted"]++;
    return;
  }
  gTk.late[std::string(dv ? "dive" : moveName(m)) + ", refused"]++;
  ev("tkrefused", e, other, dv ? "dive" : moveName(m));
}

void PlaySim::tkCarryLate(const TackleCommit& was, TackleCommit& now) const {
  now.tkLate |= was.tkLate;
  if (!was.grBy.late) return;
  now.grBy = was.grBy;
  if (was.tkBig) now.tkBig = true;
  if (was.tkFumble && !now.tkFumble && now.tkFate == 1) {
    now.tkFumble = true;
    now.tkSpotT = -1;
  }
}

void PlaySim::tkGradeEvents(const TackleCommit& k) {
  Ent* c = k.tkCar;
  Ent* d = k.tkBy;
  if (!c || !d) return;
  const V2 to = sub(c->pos, d->pos);
  const V2 cdir = len(c->vel) > 0.5 ? norm(c->vel) : V2{goalDir(c), 0};
  const double facing = len(to) > 1e-6 ? dot(scale(norm(to), -1.0), cdir) : 1.0;
  const double massT = -std::log(c->mass / d->mass) * 1.4;  // (the roll's mass term, to the tackler)
  const bool made = k.tkFate == 1 || k.tkFate == 4;
  for (int side = 0; side < 2; side++) {
    const TackleCommit::PressGrade& g = side == 0 ? k.grBy : k.grCar;
    Ent* man = side == 0 ? d : c;
    if (g.move == 0 || !man->userControlled) continue;
    const Move m = static_cast<Move>(g.move);
    const char* why = "";
    if (side == 0 && m == Move::Hit && facing < -0.3) why = "FROM BEHIND";
    else if (side == 0 && !made && massT <= -0.35) why = "LOST ON MASS";
    else if (side == 1 && made && massT >= 0.35) why = "LOST ON MASS";
    else if (side == 0 && m == Move::Hit && g.square < grade::kSquareAt) why = "GLANCING";
    const char* res = side == 0 ? (made ? (k.tkBig ? "BIG HIT" : "TACKLE") : k.tkFate == 2 ? "WHIFF" : "BROKEN") : (made ? "DOWN" : "BROKE IT");
    // (the odds as the player sees them: his tackle's, or his chance to break it)
    const double pct = k.tkP < 0 ? -1 : side == 0 ? k.tkP : 1 - k.tkP;
    char buf[200];
    std::snprintf(buf, sizeof buf, "%s|%s|%s|%s|%.0f|%.2f|%.3f|%s", grade::bandName(g.band), moveName(m), why, res, pct < 0 ? -1.0 : pct * 100, g.q, g.lead, g.late ? "late" : "");
    ev("contactgrade", man, side == 0 ? c : d, buf);
    gTk.grade[std::string(moveName(m)) + " " + (g.band ? grade::bandName(g.band) : "-") + " " + res]++;
  }
}

void PlaySim::contactResult(PlayResult& r) const {
  std::string why;
  for (const TackleCommit& k : tks) {
    if (!k.tkDone || k.tkFate == 0 || k.tkP < 0 || !k.tkBy || !k.tkCar) continue;
    const bool made = k.tkFate == 1 || k.tkFate == 4;
    if (made) {
      r.tkDownP = k.tkP;
      r.tkBigHit = r.tkBigHit || k.tkBig;
    } else r.tkBrokenP = (std::max)(r.tkBrokenP, k.tkP);
    char buf[160];
    std::snprintf(buf, sizeof buf, "%s#%d on #%d %s at %.0f%%", why.empty() ? "" : "; ", k.tkBy->p ? k.tkBy->p->number : 0, k.tkCar->p ? k.tkCar->p->number : 0,
                  made ? (k.tkBig ? "big hit" : k.tkSack ? "sack" : "tackle") : k.tkFate == 2 ? "missed" : "broken", k.tkP * 100);
    why += buf;
    if (!made && k.tkMove != 0) why += std::string(" (") + moveName(static_cast<Move>(k.tkMove)) + ")";
    for (const TackleCommit::PressGrade* g : {&k.grBy, &k.grCar})
      if (g->move != 0 && g->band != 0) why += std::string(", ") + moveName(static_cast<Move>(g->move)) + " " + grade::bandName(g->band) + (g->late ? " (late)" : "");
  }
  if (!why.empty()) r.contactWhy = "Tackle odds: " + why + ".";
}

}  // namespace tag
