// The user's hand in a pass on the pad (Game/TagBallPlay.cpp; the sim's side is Sim/PassInput.cpp): with the ball in
// the air a receiver's CROSS is the possession catch, CIRCLE the run after the catch, TRIANGLE the aggressive one
// (keyboard H / U / Y); a defender's TRIANGLE goes for the pick, SQUARE swats it (keyboard Y / SPACE). A player still on
// the quarterback is put on the man thrown to by the press. The sim grades the press by its timing and the cue over the
// man says how it went (PERFECT, GOOD, EARLY, LATE). The left stick pushed during the windup leads the throw that way.
#pragma once

#include "CoreMinimal.h"
#include "Sim/PlaySim.h"

/** The last press for the ball this play, as the cue shows it. */
struct FTagBallPlayUI
{
	unsigned long long Serial = 0;
	double PressNow = -1.0;           // platform s of the press (-1: none this play)
	double PressSimT = -1.0;          // the sim's t at it
	tag::BallPlay Kind = tag::BallPlay::Plain;
	const tag::Ent* Who = nullptr;    // the man who pressed
};

namespace TagBallPlay
{
	/** The throw's lead (UserInput::lead) from the left stick now and where it was at the press: none unless it has
	 *  been pushed since (a quarterback rolling out with the stick held does not lead every throw). */
	tag::V2 Lead(const tag::V2& StickNow, const tag::V2& StickAtPress);
	/** How long the cue stays up after the press (s). */
	constexpr double CueSecs = 1.0;
}
