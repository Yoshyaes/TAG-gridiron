// The seams between a body's locomotion and the captures the plans put him on (P5): where a capture is entered and where
// it is handed back, judged by the body's pose rather than the clock alone. The sim's moments are kept: an entry frame
// moves only within the run-in (the plan's clock still puts the capture's contact frame on the sim's), a hand-back only
// later within what the plan allows.
//  - entry by pose (-TagEntryPose): a capture started from the follower (TacklePlan's run-in, PassPlan's start) is entered
//    at the frame in a window around the clock's own whose feet, against the hips, are nearest the body's as shown - the
//    stride he is in carried into it rather than a foot jumping. The window is the run-in's rate 0.8-1.25 of the clock's
//    (the contact frame stays on the sim's moment), at a cost for the rate and anything else the plan prices (its warp);
//  - hand-back by pose (-TagMatchedHandBack): PassPlan's hand-back to the follower, when its rule says now, waits up to
//    kHbLook s for the frame of the capture most like a stride - a foot planted under the hips, upright, at the sim's man's
//    speed - so the matched locomotion picks up a pose it has;
//  - -TagSeams turns all of P5's renderer switches on (these, -TagMMSeed and -TagRoleSets).
// Off (the default) nothing here is read and the plans run as before. The body is read off its shown mesh (its feet now:
// no velocities - one look at the start), the captures off their own bones.
#pragma once

#include "CoreMinimal.h"
#include "Templates/Function.h"

class AAthlete;
class UAnimSequence;

namespace TagSeams
{
	bool EntryPose();       // -TagEntryPose (or -TagSeams)
	bool MatchedHandBack(); // -TagMatchedHandBack (or -TagSeams)

	/** The feet against the hips: each foot from the pelvis in the hips' own frame (x the way they face, y right, z up; cm). */
	struct FFeet
	{
		FVector L = FVector::ZeroVector, R = FVector::ZeroVector;
		bool bOk = false;
	};
	/** The body as shown now (its visible mesh). */
	bool ShownFeet(const AAthlete* A, FFeet& Out);
	/** A capture at clip time C, at Scale (the shown mesh's). */
	bool ClipFeet(const UAnimSequence* Seq, double C, float Scale, FFeet& Out);
	/** How far apart two stances are (0 the same; 1 about 20 cm off sideways or 8 cm in height at one foot). */
	float FeetCost(const FFeet& A, const FFeet& B);

	/** The entry frame: of [Lo, Hi] (and Nominal) the clip time whose feet are nearest the body's, with Extra(C) on top
	 *  (the plan's own prices: a rate off its clock's, a warp). Nominal unless one is better by kMinGain. Out: the costs. */
	double PickEntry(const AAthlete* A, const UAnimSequence* Seq, double Nominal, double Lo, double Hi, TFunctionRef<float(double)> Extra,
		float& OutCostNominal, float& OutCost);

	/** The hand-back frame: of [From, To] the clip time most like a stride at WantSpeed (cm/s). Out: its cost and From's. */
	double PickHandBack(const UAnimSequence* Seq, double From, double To, float WantSpeed, float& OutCostFrom, float& OutCost);
	inline constexpr double kHbLook = 0.25; // s a hand-back may wait for its frame at most
}
