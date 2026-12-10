// Quarterback decision traits: how a CPU quarterback decides, not how well he throws.
//
// Every CPU quarterback used to make his decisions the same way (PlaySim::thinkQB), scaled only by his ratings. Each
// now carries nine traits - biases on the decisions thinkQB already makes - so two passers of the same overall play
// differently: one holds it and lets routes develop, one gets it out; one throws it away, one takes the sack, one
// forces it; one hunts the deep shot, one lives on the checkdown.
//
//   read      x the time he spends on each read (below 1: through his progression faster, to the third and fourth man)
//   hold      patience: / the rate his openness bar drops as the play goes on (above 1: he waits for the play to come
//             open - longer to throw, more sacks, bigger plays)
//   aggr      + to the openness he will throw into (yd-of-openness units; above 0: tighter windows)
//   deep      + to how open a route past 15 yd looks to him (above 0: the deep shot sooner)
//   check     + to how open a route short of 6 yd looks to him (above 0: the checkdown sooner)
//   scramble  x how readily he runs: out of a collapsing pocket and on a coverage scramble
//   scrWait   + s before he looks to run when nobody comes open (below 0: bails early; above 0: stays in the pocket)
//   away      x how readily he throws it away (the hot read with nobody, under pressure, late)
//   force     x how readily he forces a ball under pressure (his best man covered or not), and the hot read's bar
//             lowered with it (hotBar: 0.6 x log(force), centred): low force and low away = he takes the sack
//
// They are drawn for each quarterback from his name and build (no rng: the league and every game draw as they did) from
// distributions centred on today's quarterback - multipliers lognormal with mean 1, offsets normal with mean 0 - so
// the league plays as it was calibrated while its men differ. The spreads are ASSUMED (no source in the research gives
// the cross-quarterback spread of these decisions as numbers): set so that the per-quarterback outcomes spread visibly
// - time to throw, sack, scramble and throwaway rates, air yards - while the league means hold (Tools/QBTraitCal.cpp
// prints both). Two shared factors carry ASSUMED correlations: a gunslinger factor (aggr, deep, force up; check, away
// down) and a patience factor (hold up, scramble up: the men who extend plays hold the ball longer).
//
// Tune::qbTraits = 0: every quarterback is neutral (read 1, hold 1, ... 0) and thinkQB is exactly as before.
#pragma once

#include "Types.h"

namespace tag {

struct QBTraits {
  double read = 1, hold = 1, aggr = 0, deep = 0, check = 0, scramble = 1, scrWait = 0, away = 1, force = 1, hotBar = 0;
  bool neutral() const {
    return read == 1 && hold == 1 && aggr == 0 && deep == 0 && check == 0 && scramble == 1 && scrWait == 0 && away == 1 && force == 1 && hotBar == 0;
  }
};

/** The man's traits (neutral for a non-quarterback, or with Tune::qbTraits = 0). Deterministic: his name, number,
 *  age and build. */
QBTraits qbTraitsOf(const Player& p);
/** His traits as drawn, whatever Tune::qbTraits says (the screens and tools show them). */
QBTraits qbTraitsDrawn(const Player& p);
/** One short line for a screen or a log: the two or three traits furthest from the league's centre ("holds it, deep
 *  shots, takes sacks"); "" for a neutral man. */
std::string qbTraitsText(const QBTraits& t);

}  // namespace tag
