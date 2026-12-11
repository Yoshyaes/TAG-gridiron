// Team identity profiles (TeamProfile.h).
#include "TeamProfile.h"

#include <algorithm>
#include <cmath>
#include <cstring>

#include "Game.h"
#include "Playbook.h"
#include "Types.h"

namespace tag {

namespace {

// ---- the archetypes: the offensive schemes (League.cpp kOffOrder, four teams each) and the defensive ones (kDefOrder,
// 7 / 6 / 7 / 6 / 6 teams). Raw values; normalized below so the league's average is neutral.
struct OffArch {
  const char* name;
  double pace;
  double passSit[kSitN];  // 1st, 2nd & 1-3 / 4-6 / 7+, 3rd & 1-2 / 3-6 / 7+
  double p10, p11, p12, p13, p21, heavy;
  double shot, pa, screen, rpo;
};
const OffArch kOff[] = {
    // (a run-first power team: huddles, under center, two backs and two tight ends, play action off the run, few shots)
    {"Power Run", 2.0, {-0.04, -0.06, -0.02, 0.01, -0.07, 0.00, 0.01}, 0.6, 0.85, 1.3, 1.25, 1.4, 1.4, 0.85, 1.2, 0.85, 0.8},
    {"Zone Run", 1.0, {-0.03, -0.04, -0.01, 0.01, -0.04, 0.00, 0.01}, 0.7, 0.95, 1.3, 1.2, 1.1, 1.1, 0.9, 1.3, 0.9, 1.15},
    {"Pro Style", 1.0, {-0.01, -0.02, 0.00, 0.00, -0.02, 0.00, 0.00}, 0.85, 1.0, 1.2, 1.05, 1.2, 1.0, 1.0, 1.15, 0.95, 0.85},
    // (the short passing game: passes early in the down, screens, quick game, few shots)
    {"West Coast", 0.0, {0.04, 0.03, 0.02, -0.01, 0.03, 0.00, -0.01}, 1.0, 1.05, 1.0, 0.9, 1.2, 0.9, 0.75, 0.95, 1.25, 0.9},
    {"Vertical", 0.0, {0.02, 0.00, 0.01, 0.01, 0.00, 0.01, 0.01}, 1.1, 1.1, 1.0, 0.9, 0.9, 0.9, 1.35, 1.1, 0.85, 0.9},
    {"Spread", -1.5, {0.01, 0.02, 0.01, 0.00, 0.03, 0.00, 0.00}, 1.5, 1.15, 0.7, 0.6, 0.6, 0.5, 1.0, 0.85, 1.2, 1.4},
    {"Run and Shoot", -1.0, {0.02, 0.03, 0.01, 0.00, 0.04, 0.00, 0.00}, 1.6, 1.1, 0.6, 0.6, 0.7, 0.6, 1.1, 0.75, 1.0, 1.0},
    {"Air Raid", -1.5, {0.03, 0.04, 0.02, 0.00, 0.05, 0.00, 0.00}, 1.6, 1.15, 0.6, 0.5, 0.5, 0.5, 1.2, 0.8, 1.1, 1.2},
};
constexpr int kOffN = sizeof(kOff) / sizeof(kOff[0]);
const int kOffTeams[kOffN] = {4, 4, 4, 4, 4, 4, 4, 4};

struct DefArch {
  const char* name;
  double pressSit[kSitN];
  double fam[kFamN];  // the blitz, the zone blitz, man single high, 2-man, Cover 3, Cover 2, quarters, drop 8
};
const DefArch kDef[] = {
    // (sits back: little pressure, least of all on 3rd & long; two deep)
    {"Tampa 2", {0.85, 0.9, 0.85, 0.8, 0.9, 0.8, 0.75}, {0.7, 0.8, 0.8, 1.3, 0.8, 2.0, 1.0, 1.2}},
    {"4-3 Quarters", {0.9, 0.95, 0.9, 0.9, 0.95, 0.9, 0.85}, {0.85, 0.9, 0.85, 1.0, 0.9, 0.7, 2.0, 1.0}},
    {"4-3 Cover 3", {1.0, 1.05, 1.0, 1.0, 1.05, 1.0, 1.0}, {0.95, 1.1, 1.3, 0.9, 1.9, 0.7, 0.8, 0.9}},
    {"3-4 Multiple", {1.05, 1.05, 1.1, 1.1, 1.05, 1.1, 1.1}, {1.05, 1.15, 1.3, 1.0, 1.2, 0.9, 1.2, 1.0}},
    // (brings it: pressure on the money downs, man behind it)
    {"3-4 Pressure", {1.15, 1.1, 1.2, 1.25, 1.1, 1.3, 1.35}, {1.6, 1.5, 1.5, 0.9, 1.0, 0.8, 0.8, 0.8}},
};
constexpr int kDefN = sizeof(kDef) / sizeof(kDef[0]);
const int kDefTeams[kDefN] = {7, 6, 7, 6, 6};

struct Norm {
  // the league's average of each offset (by its log for a multiplier), weighted by how many teams play each archetype
  double pace = 0, passSit[kSitN] = {}, p10 = 0, p11 = 0, p12 = 0, p13 = 0, p21 = 0, heavy = 0, shot = 0, pa = 0, screen = 0, rpo = 0;
  double pressSit[kSitN] = {}, fam[kFamN] = {};
};

const Norm& norm() {
  static const Norm n = [] {
    Norm o;
    double wo = 0, wd = 0;
    for (int i = 0; i < kOffN; i++) {
      const OffArch& a = kOff[i];
      const double w = kOffTeams[i];
      wo += w;
      o.pace += w * a.pace;
      for (int s = 0; s < kSitN; s++) o.passSit[s] += w * a.passSit[s];
      o.p10 += w * std::log(a.p10), o.p11 += w * std::log(a.p11), o.p12 += w * std::log(a.p12), o.p13 += w * std::log(a.p13);
      o.p21 += w * std::log(a.p21), o.heavy += w * std::log(a.heavy);
      o.shot += w * std::log(a.shot), o.pa += w * std::log(a.pa), o.screen += w * std::log(a.screen), o.rpo += w * std::log(a.rpo);
    }
    o.pace /= wo;
    for (double& v : o.passSit) v /= wo;
    for (double* v : {&o.p10, &o.p11, &o.p12, &o.p13, &o.p21, &o.heavy, &o.shot, &o.pa, &o.screen, &o.rpo}) *v /= wo;
    for (int i = 0; i < kDefN; i++) {
      const double w = kDefTeams[i];
      wd += w;
      for (int s = 0; s < kSitN; s++) o.pressSit[s] += w * std::log(kDef[i].pressSit[s]);
      for (int f = 0; f < kFamN; f++) o.fam[f] += w * std::log(kDef[i].fam[f]);
    }
    for (double& v : o.pressSit) v /= wd;
    for (double& v : o.fam) v /= wd;
    return o;
  }();
  return n;
}

int offIdx(const std::string& s) {
  for (int i = 0; i < kOffN; i++)
    if (s == kOff[i].name) return i;
  return -1;
}
int defIdx(const std::string& s) {
  for (int i = 0; i < kDefN; i++)
    if (s == kDef[i].name) return i;
  return -1;
}

double mexp(double raw, double logMean) { return std::exp(std::log(raw) - logMean); }

}  // namespace

TeamProfile teamProfile(const Team& t) {
  TeamProfile p;
  p.fam.fill(1.0);
  p.pressSit.fill(1.0);
  const Norm& n = norm();
  const int oi = offIdx(t.offScheme);
  if (oi >= 0) {
    const OffArch& a = kOff[oi];
    p.offArch = a.name;
    p.pace = a.pace - n.pace;
    for (int s = 0; s < kSitN; s++) p.passSit[s] = a.passSit[s] - n.passSit[s];
    p.pers10 = mexp(a.p10, n.p10), p.pers11 = mexp(a.p11, n.p11), p.pers12 = mexp(a.p12, n.p12), p.pers13 = mexp(a.p13, n.p13);
    p.pers21 = mexp(a.p21, n.p21), p.persHeavy = mexp(a.heavy, n.heavy);
    p.shot = mexp(a.shot, n.shot), p.pa = mexp(a.pa, n.pa), p.screen = mexp(a.screen, n.screen), p.rpo = mexp(a.rpo, n.rpo);
  }
  const int di = defIdx(t.defScheme);
  if (di >= 0) {
    const DefArch& a = kDef[di];
    p.defArch = a.name;
    for (int s = 0; s < kSitN; s++) p.pressSit[s] = mexp(a.pressSit[s], n.pressSit[s]);
    for (int f = 0; f < kFamN; f++) p.fam[f] = mexp(a.fam[f], n.fam[f]);
  }
  p.fourth = clamp((t.aggression - 0.5) * 2, -1, 1);
  return p;
}

double profileOffMul(const TeamProfile& pr, const OffPlay& p) {
  double x = 1;
  if (const Formation* f = formationById(p.formation)) {
    const std::string& pe = f->personnel;
    x *= pe == "10" ? pr.pers10 : pe == "11" ? pr.pers11 : pe == "12" ? pr.pers12 : pe == "13" ? pr.pers13 : pe == "21" ? pr.pers21 : pr.persHeavy;
  }
  if (p.type == PlayType::PlayAction) x *= pr.pa;
  else if (p.type == PlayType::Screen) x *= pr.screen;
  else if (p.type != PlayType::Run && p.hasTag("deep")) x *= pr.shot;
  if (p.cat == PlayCat::RPO || (p.run && p.run->read == "end")) x *= pr.rpo;
  return x;
}

double profileDefMul(const TeamProfile& pr, const DefCall& d, int sit) {
  // (the shell is the scheme's own lean, Playbook.cpp defSchemeLean, already in the call's weight: the profile adds when
  // it brings pressure)
  return d.rushers() > 4 ? pr.pressSit[static_cast<size_t>((std::max)(0, (std::min)(kSitN - 1, sit)))] : 1.0;
}

void offPriorFor(const Team& t, int sit, std::array<double, kClsN>& out) {
  const TeamProfile pr = teamProfile(t);
  double pass = 0;
  for (int c = 0; c < kClsN; c++) {
    out[c] = leaguePrior(sit, c);
    if (isPassClass(c)) pass += out[c];
  }
  // the pass share moved by the team's lean and its situational shape (passLean averages ~0.55 over the league)
  const double want = clamp(pass + (t.passLean - 0.55) + pr.passSit[sit], 0.05, 0.95);
  out[2] *= pr.rpo, out[5] *= pr.shot, out[6] *= pr.pa, out[7] *= pr.screen;
  double ps = 0, rs = 0;
  for (int c = 0; c < kClsN; c++) (isPassClass(c) ? ps : rs) += out[c];
  for (int c = 0; c < kClsN; c++) out[c] *= isPassClass(c) ? (ps > 0 ? want / ps : 0) : (rs > 0 ? (1 - want) / rs : 0);
}

void defPriorFor(const Team& t, int sit, std::array<double, kFamN>& out) {
  const TeamProfile pr = teamProfile(t);
  double s = 0;
  for (int f = 0; f < kFamN; f++) {
    out[f] = leagueDefPrior(sit, f) * pr.fam[f];
    if (f <= 1) out[f] *= pr.pressSit[sit] * clamp(t.blitzLean / 0.28, 0.3, 2.0);  // (blitzLean averages 0.28)
    s += out[f];
  }
  for (double& v : out) v = s > 0 ? v / s : 1.0 / kFamN;
}

}  // namespace tag
