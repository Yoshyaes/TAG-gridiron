// Wear by body region: the hits a man takes, where they land, what they cost him while they last.
//
// Every tackle the sim commits (PlaySim::tks: who hit whom, both men's places and velocities at the contact, the
// capture's kind - a sack, a dive at the legs, an arm tackle, a big hit, a strip) is an impulse: the reduced mass of the
// two men times their closing speed along the line between them (N s). It lands on four regions -
//
//   legs   speed, acceleration, agility (cuts)                         dives and low tackles, the bulk of every tackle
//   arm    throw power and accuracy (the throwing shoulder)             sacks and hits as he throws
//   hands  catching, catching in traffic, ball security                 strips and fumbles
//   core   break tackle, strength, tackling                             every tackle; the trench's reps for linemen
//
// - and the man who made the tackle takes a share of it too. Wear lowers those ratings a little (a saturating curve:
// half the most it can take at kWear50 units), recovers on the bench play by play and more at the quarter and the half,
// and raises his injury chance: the flat roll (0.00028 a man a play) becomes base x (floor + (1 - floor) x his wear /
// the league's mean wear at the roll), so the league's injury rate is where it was and the worn men get hurt.
//
// No public source gives wear as numbers (EA's Wear and Tear tables were never published - Research/EAGameplay 02, 06);
// every constant here is ASSUMED and kept small. Tune::wear = 0: no wear, every rating as it was, the flat roll.
#pragma once

#include <vector>

#include "Types.h"

namespace tag {

class Ent;
class PlaySim;
struct PlayResult;

enum class BodyRegion { Legs = 0, Arm = 1, Hands = 2, Core = 3 };
constexpr int kBodyRegions = 4;
const char* bodyRegionName(BodyRegion r);

/** Wear on (Tune::wear > 0). */
bool wearOn();
/** A new game: everyone fresh. */
void wearReset(Team& t);
/** After a play: the hits of its tackles onto the men in them, the linemen's reps, and rest for the men who sat it out
 *  (onField: the play's men). Draws nothing. */
void wearAfterPlay(const PlaySim& sim, Team& home, Team& away);
/** A break: the quarter (half = false) or halftime. */
void wearBreak(Team& t, bool half);
/** His injury chance this play (the flat 0.00028 with wear off). */
double wearInjuryChance(const Player& p);
/** The rating points his wear takes off this play, onto the men's play ratings and bodies (PlaySim's constructor, after
 *  the abilities). Nothing with wear off or a fresh man. */
void wearRatings(const std::vector<Ent*>& ents);
/** How worn he is, 0 (fresh) .. 1 (as worn as wear gets), overall and by region: the screens show it. */
double wearLevel(const Player& p);
double wearLevel(const Player& p, BodyRegion r);
/** His most worn region (Legs when fresh). */
BodyRegion wearWorst(const Player& p);

}  // namespace tag
