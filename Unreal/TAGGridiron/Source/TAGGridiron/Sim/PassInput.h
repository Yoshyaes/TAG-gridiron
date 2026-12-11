// The user's hand in a pass (Sim/PassInput.cpp; Research/EAGameplay/03 Adopt 1-4, 9; 08 D1): the catch type picked while
// the ball is in the air, the press graded by its timing and the coverage, the throw's lead on the left stick, a
// defender's swat or pick, a knock-out at the catch, and the stored reason every pass that falls incomplete fell.
// Every one of them is an input to the play the sim commits (PlaySim::commitPass): with no human in the play none of it
// draws, adds or changes anything, so a CPU game is the same game to the bit.
#pragma once

#include <cstdint>

namespace tag {

/** How the user's man plays a pass in the air (UserInput::ballPlay): a receiver's catch type (Madden's possession, run
 *  after the catch, aggressive) or a defender's swat (a breakup, never a pick) or pick (the interception, at more risk of
 *  the catch). Plain: the one-button press (the old "play the ball"). */
enum class BallPlay : uint8_t { Plain, Possession, Rac, Aggressive, Swat, Pick };
const char* ballPlayName(BallPlay k);

/** Why a pass came down incomplete (Ball::fcCause), from the odds the commit rolled it with: a drop's biggest cost
 *  (Covered tight coverage, BadBall the throw's placement, height or heat, Wet the weather, Timing the user's press late
 *  or early, Hands none of them - off his hands), a knock-out (Hit), a defender's play (BrokenUp, Picked, Batted), or
 *  nobody got to it (Overthrown, Underthrown, Wide). */
enum class PassWhy : uint8_t { None, Hands, Covered, BadBall, Hit, Timing, Wet, BrokenUp, Picked, Batted, Overthrown, Underthrown, Wide };
const char* passWhyName(PassWhy w);  // "hit at the catch", "tight coverage", ... ("" for None)

/** A press for the ball graded by its timing: o the s before the ball gets to him when he pressed (Ball::fcT less the
 *  press), freeze Tune::freezeT (after it nothing changes the play: 0), full (1) in the win s before the freeze, then less
 *  the earlier it came, to floor over fade s. */
double pressGrade(double o, double freeze, double win, double fade, double floor);
/** The word the cue shows for it: "LATE" (after the freeze), "PERFECT" (full), "GOOD" (0.6 or more), "EARLY". */
const char* pressGradeName(double o, double freeze, double win, double grade);

}  // namespace tag
