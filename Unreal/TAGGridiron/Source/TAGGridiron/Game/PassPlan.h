// The pass's play on the ball, planned at the release (step 4 of the animation plan: the foresight lab's catch, brought
// into the live game). From the sim's forecast at the release (Ball::fcFate / fcBy / fcAt / fcZ / fcT, the hand launch
// relAt / relZ) the man who plays the ball gets his capture chosen there and then - by the catch model's name cost, how
// far the body would have to be moved onto it (warp, capped), where its own hands meet the ball, where its root leaves him
// against the sim's man at the contact and where it carries him after (its exit against the sim's run after the catch) -
// started so its own contact frame comes on the sim's moment at its own rate, its root carrying the body (a scene: no
// follow limit, no key time-warp, no catch seat or reach), the body eased off where it stood onto the capture's path by
// the contact and nothing after it but the capture's root, then handed back to the follower at the frame nearest his sim
// man (the same capture played on as his one-shot). The drawn ball flies from the hand that throws it to the hands that
// meet it: the sim's own flight (as thrown) plus an offset that leaves the passer's hand and closes onto the planned hand
// point by the contact, steered within a bound, so it stays the sim's ball to everyone else.
//
// Planned: catches (not the layout dives), drops, interceptions (one man, or both men of a two-man capture) and the
// tipped ball's second man once the tip has happened. Not planned (their own paths, unchanged): breakups / bats / swats,
// the dives, kicks. A forecast overturned before the freeze (0.35 s to the contact) is planned again from where the body
// is; after it the capture plays out and only the ball goes to whoever the sim gives it to. A man the user drives gets a
// shorter run-in and is re-solved as he moves.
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
	/** Every frame of SyncPlay, after the sim's events: plan, re-solve, start, freeze, hand back. */
	void Tick(AMatchDirector& D, float Dt);
	/** The man is on (or waiting for, or was just handed back from) a planned play on this ball: nothing else is started
	 *  on him for it - the forecast's catch / drop / interception starts, the event's catch. */
	bool Owns(const tag::Ent* E) const;
	/** The plan has the interception as both men's two-man capture (the receiver's part too). */
	bool PairedInt() const;
	/** The drawn ball while the plan has it in the air (location; the director turns it as before). False: drawn as before. */
	bool DrawAir(AMatchDirector& D, FVector& OutLoc);
	/** The drawn ball while the plan has it in the hands that met it (location and turn). False: drawn as before. */
	bool DrawHeld(AMatchDirector& D, FVector& OutLoc, FRotator& OutRot);

	struct FMan;
private:
	uint64 Serial = 0;      // the play (PlaySim::serial) whose pass is planned
	int32 Rev = -1;         // the forecast revision the plan is for
	uint64 TipSerial = 0;   // the play whose tipped ball's second man has been planned for
	int32 AttemptRev = -2;  // the forecast revision a plan has been tried for (once)
	const tag::Ent* PendingWho = nullptr; // the man whose plan waits for its run-in
	TArray<FMan> Men;
	// ---- the drawn ball: the sim's flight as thrown (G) plus an offset C, closing onto Target by T1 (bToHands) or onto
	// nothing by T1 with no rate left (the release blend, a plan let go)
	bool bFlight = false, bToHands = false;
	FVector C = FVector::ZeroVector, Cv = FVector::ZeroVector;
	double T1 = -1.0, LastT = -1.0;
	FVector Target = FVector::ZeroVector;
	int32 TargetMan = -1;
	FVector GPrev = FVector::ZeroVector, GVel = FVector::ZeroVector, GAcc = FVector::ZeroVector;
	double GPrevT = -1.0;
	int32 GMode = -1;       // where G comes from: 0 the flight as thrown, 1 the sim's ball itself (tipped, loose), 2 carried on
	// in the hands that met it (attached) / out of them again (a drop, a breakup: the offset taken from where it was drawn)
	bool bAttached = false, bRebase = false;
	int32 AttachMan = -1;
	double AttachT = -1.0, HeldT = -1.0;
	FVector LastDrawn = FVector::ZeroVector;
	float MaxGapCm = 0.f, MaxGapAllCm = 0.f; // drawn vs sim ball while the sim's is in the air (after the release blend / all of it)
	double TRel = -1.0;     // when the release blend has the ball on the sim's flight
	bool bFlightLogged = false;

	void Reset();
	FVector SimG(const AMatchDirector& D) const;
	void TrackG(const AMatchDirector& D);
	FVector GAt(double T) const;
	void Plan(AMatchDirector& D, const tag::Ent* Who, int32 Kind, double Tc, FVector BallPt, bool bTip);
	void ReleaseMen(AMatchDirector& D, const TCHAR* Why, bool bEvenFrozen);
	void TickMan(AMatchDirector& D, int32 Mi, float Dt);
	void AimBall(AMatchDirector& D);
	/** Where a ball in his hands is: between them when they are together, else in the one nearer where it was drawn. */
	FVector HandsPoint(const AAthlete* A) const;
	void LogFlight(const TCHAR* Why);
	static AAthlete* AthOf(AMatchDirector& D, const tag::Ent* E);
};
