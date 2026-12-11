// Weather in play: footing and grip on a wet field, and the CPU's calls in it.
//
// Before this, weather moved the ball and the kicks only: throw placement x1.12 in rain and x1.18 in snow, a wet ball's
// catch (-0.25 on the catch logit) and fumble (x1.3) terms, the ball's drag by temperature, kicks by wind, precipitation
// and cold, field goal range by wind. Nobody's feet noticed, and no coach called a different game for it.
//
//   footing   on a wet field every man's cut is a little softer (lateral grip x (1 - kCutLoss x wet)) and a hard cut at
//             speed can go out from under him: a slip, his speed half gone for a quarter second (event "slip"; keyed
//             draws, so the play's own stream is untouched by who cuts when)
//   grip      snow adds to the wet ball's catch and fumble terms (cold, stiff hands), and so does a hard freeze in rain
//   calling   fewer passes and far fewer deep shots in rain and snow; field goal range shortened by what the weather
//             costs a kick (the same terms Game::fgProb applies), so the CPU punts or goes where the kick is worse
//
// wet: 0 dry, 0.6 rain, 1 snow (Precip has no intensity). No research report or reference file in the project gives
// these effects as numbers (Research/EAGameplay 06 names the nflverse fields to compute them from; the nflverse file is
// not on this machine): every size here is ASSUMED and kept modest. Dry games - no precipitation - play exactly as
// before whatever the wind (wind's existing effects stand; it changes no call), and Tune::wxPlay = 0 turns all of it off.
#pragma once

#include "PlaySim.h"

namespace tag {

/** 0 dry .. 1 snow (0 with Tune::wxPlay = 0). */
double wxWet(const Weather& w);

/** What the weather asks of a play caller (a query for any caller - Game::cpuPassProb / cpuOffensePool /
 *  fourthDownCall read it; all neutral in dry weather): the shift to the chance of a pass call, the factor on a deep
 *  shot's weight, and the yards the weather takes off field goal range. */
struct WeatherCall {
  double passShift = 0;
  double deepMul = 1;
  double fgRangeYd = 0;
};
WeatherCall weatherCall(const Weather& w);

/** The extra the weather takes off a catch's logit beyond the wet ball's 0.25 (snow, a freeze), and the extra factor on a
 *  fumble's chance beyond the wet ball's x1.3. 0 and 1 in dry weather and in rain above freezing. */
double wxCatchGrip(const Weather& w);
double wxFumbleGrip(const Weather& w);

}  // namespace tag
