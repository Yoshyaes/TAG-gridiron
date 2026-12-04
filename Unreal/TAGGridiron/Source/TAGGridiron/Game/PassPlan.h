// The pass's plays on the ball, as the sim commits them at the release (step 4 of the animation plan). The sim names, at
// the release, who plays the ball, how (Ball::fcClass), when (fcT, the step the event fires on), where his hands meet it
// (fcHand, against him at fcT) and where he is then (fcManAt / fcManVel / fcManFace) - and makes it so: the flight is
// never bent and the man is on his spot on that step. Each play on the ball - a catch, a drop, a breakup's swat, a
// lineman's bat, a diving breakup, an interception (one man, or both men of a two-man capture), a layout, and the tipped
// ball's second play (fc2*) - gets its capture chosen when its run-in comes (0.9 s out; 0.5 s for a man a human drives):
// one of the class's captures whose own contact hand, on its own contact frame, is put on the sim's hand point at fcT, its
// root on the sim's man, facing his way - and fitted to where his body is: the run-in's clip span (its mean rate, 0.75-1.4
// of its own: the captures run slower than the sim's men) and a turn about the sim's hand point (25 deg at most) put the
// capture's start on the body, so it starts where the body is and plays to its contact on the sim's moment, at its own
// rate there. What is left over is eased out over the run-in (75 cm at most; past kStartTol off at its start it is chosen
// and fitted again from there), and after the contact it is
// handed back to the follower, the same clip played on, at the frame the body is nearest the sim's man on his path. A
// play laid out for (fcClass Dive) is not chosen here: the sim commits it with its capture (Ball::fcDiveCap, Sim/
// CatchDiveCaps.h) and moves the man on that capture's root path from the contact on - it is drawn with its root on the
// sim's man at the contact, turned the sim's way (only its run-in's rate fitted), and played to its end. A
// re-commit (Ball::fcCommits: a human's man moving or pressing for the ball before fcFreezeT, a tip) re-reads all of it.
// The drawn ball is the sim's ball - only the first 0.15-0.3 s carry the hand's offset off the sim's launch point - and on
// a catch it goes from between the hands into the carrying arm over the sim's time to secure it (Tune::catchSecure, 0.3 s:
// no tackle's contact on him before then), both on his body.
#pragma once

#include "CoreMinimal.h"

class AMatchDirector;
class AAthlete;
class UAnimSequence;
namespace tag { class Ent; struct Ball; }

class FPassPlan
{
public:
	FPassPlan();
	~FPassPlan();
	static FPassPlan& Of(const AMatchDirector* D);
	/** Every frame of SyncPlay, after the sim's events: plan, start, re-read a re-commit, hand back. */
	void Tick(AMatchDirector& D, float Dt);
	/** The man is on (or waiting for, or was just handed back from) a planned play on this ball: nothing else is started
	 *  on him for it. */
	bool Owns(const tag::Ent* E) const;
	/** The interception is both men's two-man capture (the receiver's part too). */
	bool PairedInt() const;
	/** Plans made this process for men a human was driving, or kept for a man a human took over (the pad tests read it). */
	int32 UserPlans() const { return UserPlanCount; }
	/** A new match: no capture shown in it yet (the choice's variety cost counts each capture's starts in the match). */
	void NewMatch() { Shown.Reset(); }
	/** The drawn ball over the release blend (the hand's offset off the sim's launch point eased out): false after it - the
	 *  director draws the sim's ball as it is. */
	bool DrawAir(AMatchDirector& D, FVector& OutLoc);
	/** The drawn ball as the planned man takes it: from between his hands into his carrying socket. False: drawn as before. */
	bool DrawHeld(AMatchDirector& D, FVector& OutLoc, FRotator& OutRot);

	struct FMan;
	struct FWant;
private:
	uint64 Serial = 0;      // the play (PlaySim::serial) whose pass is planned
	TArray<FMan> Men;
	TArray<const tag::Ent*> Pending; // the men whose plans wait for their run-in
	int32 UserPlanCount = 0;
	int32 TriedCommit = -1; // the commit (x4 + its play) a plan was last tried for: tried once
	TMap<FString, int32> Shown; // the captures started on a man this match, how many times each (the choice's variety cost)
	// the release blend
	bool bRelease = false;
	FVector RelOff = FVector::ZeroVector;
	double RelT0 = -1.0, RelT1 = -1.0;
	// the catch into the hands
	int32 HeldMan = -1;
	double HeldT = -1.0;
	bool bHeldDone = false;
	// the measure: the sim's ball last frame (1e9: none in the air), the largest drawn-vs-sim gap after / with the blend
	FVector FlightW = FVector(1e9);
	float FlightMax = 0.f, FlightMaxAll = 0.f;
	bool bFlightBlend = false;

	void Reset();
	void Wants(const AMatchDirector& D, TArray<FWant>& Out) const;
	/** bNow: the run-in starts now (chosen again at its start, from where the body is). */
	bool Plan(AMatchDirector& D, const FWant& W, bool bNow = false);
	void Release(FMan& M, const TCHAR* Why, double Now);
	void TickMan(AMatchDirector& D, int32 Mi);
	FVector HandsPoint(const AAthlete* A, const FVector& Near) const;
	static AAthlete* AthOf(AMatchDirector& D, const tag::Ent* E);
};
