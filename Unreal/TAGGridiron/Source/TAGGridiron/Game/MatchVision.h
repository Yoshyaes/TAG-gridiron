// Quarterback vision on screen and on the controls (the sim's side: Sim/QBVision.cpp, PlaySim::qbEyes). The sim decides
// where every quarterback's eyes are and what a throw off them costs; this only reads the player's look into the sim and
// draws it:
//  - the setting (Settings > QB vision: Off / Assisted / Manual, TAG.ini [TAG.Settings] QbVision; Assisted by default:
//    the eyes go through the play's reads by themselves, and any look of his own takes over for a moment). Off: a user's
//    quarterback has no eyes in the sim at all (as before vision);
//  - his own look (the Passing controls, through TagBind): in the pocket the right stick points his eyes, L3 held with a
//    receiver's button puts them on that man (no throw); the keyboard turns them with , and . and Z with a receiver's key
//    looks at him. A receiver's button without the modifier throws as always - to anyone, the cost depending on the eyes;
//  - the cone (ATagVisionCone) on the turf in front of the user's quarterback while his eyes are on: soft-edged, warm
//    white, faint; CPU quarterbacks get no cone (their heads still follow their eyes, MatchDirector's head look).
#pragma once

#include "CoreMinimal.h"

class AMatchDirector;
class ATagVisionCone;
struct FTagReader;

namespace TagVision
{
	/** The saved choice: 0 Off, 1 Assisted (the default), 2 Manual. -TagVision=off|assisted|manual over it. */
	int32 Setting();
	/** Off -> Assisted -> Manual -> Off (the settings row), saved. */
	void Step();
	const TCHAR* Name(int32 Mode);
	/** The settings row's line under the name. */
	const TCHAR* Blurb(int32 Mode);
}

class FMatchVision
{
public:
	static FMatchVision& Of(const AMatchDirector* D);
	/** ReadUserInputSlot, before the throw is read: the setting into the sim, the stick / keys into the user's look.
	 *  True: the look modifier is held (no wind-up under way) - a receiver's button this frame is a look, not a throw. */
	bool ReadInput(AMatchDirector& D, const FTagReader& PC);
	/** Every frame of SyncPlay: the cone placed on the drawn quarterback, faded in or out. */
	void Tick(AMatchDirector& D, float Dt);

private:
	TWeakObjectPtr<ATagVisionCone> Cone;
	float ShownHalf = 0.f;
	float ShownGaze = 0.f;
	bool bHasGaze = false;
};
