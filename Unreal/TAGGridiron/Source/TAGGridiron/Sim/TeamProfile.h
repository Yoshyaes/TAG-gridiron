// Team identity: each team's calling profile (pace, pass rate by situation, personnel, shots, play action, screens,
// RPOs; pressure by situation and its coverage shell), from a small set of archetypes - the offensive and defensive
// schemes the league hands out by each team's passLean / blitzLean rank (League.cpp, no RNG: the league is unchanged).
//
//  - Every offset is zero over the league (a multiplier one, by its log): the archetypes spread the teams apart, the
//    league's mix stays where it is calibrated. The spreads are design values: there is no team-level NFL table on disk
//    to fit them to (nflverse pass rate over expected, personnel, PA and blitz rates by team would be), so they are kept
//    modest, the pass-rate spread no wider than passLean's own.
//  - The profile is what a team calls (Game::cpuOffensePool / cpuDefensePool / cpuPassProb, the pace between plays) and
//    what the other side expects of it before the game has shown anything (the per-team prior in CallAdapt's reads).
//  - Tune::teamProfile 0: the old three scalars only.
#pragma once

#include <array>
#include <string>

#include "CallAdapt.h"

namespace tag {

struct Team;

struct TeamProfile {
  const char* offArch = "";  // the archetype's name ("Power Run", ...)
  const char* defArch = "";
  // offense
  double pace = 0;                     // seconds added to the between-play runoff at normal tempo
  std::array<double, kSitN> passSit{};  // pass rate over the league's, by situation (on top of passLean)
  double pers10 = 1, pers11 = 1, pers12 = 1, pers13 = 1, pers21 = 1, persHeavy = 1;  // x calls by personnel (heavy: 20 / 22 / 23 / 31)
  double shot = 1;                     // x deep shots
  double pa = 1;                       // x play action
  double screen = 1;                   // x screens
  double rpo = 1;                      // x RPOs and read options
  // defense
  std::array<double, kSitN> pressSit{};  // x pressure calls, by situation
  std::array<double, kFamN> fam{};       // the shell it plays: x calls by kind (CallAdapt defFamily), for the prior
  // fourth down (Tune::wpCoachK): -1 cautious .. 1 bold
  double fourth = 0;
};

/** The team's profile (from its schemes and scalars: a table lookup, cheap enough to take per call). */
TeamProfile teamProfile(const Team& t);
/** A play's weight factor from the offense's profile. */
double profileOffMul(const TeamProfile& pr, const OffPlay& p);
/** A defensive call's weight factor from the defense's profile in this situation. */
double profileDefMul(const TeamProfile& pr, const DefCall& d, int sit);
/** What the other side expects of this team before it has shown anything (CallAdapt's prior), by situation. */
void offPriorFor(const Team& t, int sit, std::array<double, kClsN>& out);
void defPriorFor(const Team& t, int sit, std::array<double, kFamN>& out);

}  // namespace tag
