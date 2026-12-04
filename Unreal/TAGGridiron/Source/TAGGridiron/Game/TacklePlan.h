// The tackles as the sim commits them (step 5 of the animation plan; Sim/Tackle.cpp, PlaySim::tks). The sim commits each
// meeting of a tackler and the man with the ball about Tune::tackleCommitT s before the contact and picks the capture
// itself (tkcap::kCaps[tkClip]); from the contact it moves every man of it on that capture's own root path (Ent::capIdx,
// capO / capH / capFix, from capT0), lies him down until Ent::downUntil and spots the ball where the capture first puts
// it down. This shows exactly that, and chooses nothing:
//  - each man of a committed meeting (the carrier on a tackle, a sack, a hit as he throws or a broken tackle's carrier
//    part; the tackler always - a whiff is his alone; the committed second man of a gang capture from his hit, aHit)
//    is pinned to his part of the committed capture (AAthlete::PinSim) for a short run-in before his contact frame - a
//    man who has just caught the ball not before the sim has his catch secured (Ent::secureT; its contact is no sooner);
//  - the clip time is the sim's clock: asset s = Man.start + (sim t - tkT), so the contact frame is the sim's contact
//    step and the pose cannot drift off the path; before the contact a re-commit's new tkT is met by retiming what is
//    left of the run-in;
//  - from his start on the path the actor is placed so the shown pelvis is the sim's pelvis (the sim's own formula:
//    capO + R(capH) path(s) + capFix fading over 0.25 s) and his root heads the path's way (capH + face(s)): nothing
//    of the capture's root motion is applied, no follower, no warp, no slide correction - the sim's path is the root;
//  - a man the capture keeps on his feet is let go at capT0 + capHold (the capture plays on as his one-shot); a man it
//    puts down plays it to its end, lies until his get-up and is let go at downUntil - getting up in the capture's own
//    get-up, or in a GetUps capture for how he lies (face up / down), timed so his hips pass 0.85 m at downUntil;
//  - a meeting called off (tkFate 0), another man or another capture on a re-commit: the run-in is let go (back to his
//    locomotion) and the new one started from where he stands;
//  - after the whistle the sim stops stepping: the plan's clock runs on in world time from where the sim's stopped (the
//    lie and the get-up go on; a hit-stop holds it with the world).
//  - a hit as he throws: the quarterback's state machine keeps him through his throw's release (and 0.15 s past it), the
//    capture takes him from there.
// The pack loader loads the sim's tackle set after the throws and catches (CaptureSetPaths: its floor with them, the rest
// as memory allows) and tells the sim which captures are in (PlaySim::captureMask, UpdateCaptureMask), so the sim only
// commits captures that can be shown. Should one still be
// missing, the nearest loaded capture of the same kind stands in for it (its key times - the contact, going down, lying
// still, its end - matched onto the committed man's): a last resort, logged "TAG tkplan stand-in".
#pragma once

#include "CoreMinimal.h"

class AMatchDirector;
class AAthlete;
class UAnimSequence;
namespace tag { class Ent; }

class FTacklePlan
{
public:
	FTacklePlan();
	~FTacklePlan();
	static FTacklePlan& Of(const AMatchDirector* D);
	/** Every frame of SyncPlay, before the men are driven (the pins set here are what their Drive shows this frame).
	 *  Alpha: the director's place between the sim's last two steps (its interpolation of the men). */
	void Tick(AMatchDirector& D, float Dt, float Alpha);
	/** The man is on (or about to start, or waiting for the run-in of) his part of a committed tackle: nothing else is
	 *  started on him for it. */
	bool Owns(const tag::Ent* E) const;
	bool Owns(const AAthlete* A) const;
	/** Everything let go (unpinned where still pinned), the play's summary logged: a new play. */
	void Reset();
	/** The clock the poses are set by (sim s): the sim's own between its steps while the play is live, then run on in
	 *  world time from the whistle. < 0 before the first tick of a play. */
	double Clock() const { return Tr; }
	/** This process: parts shown with a stand-in (the committed capture not loaded), parts not shown at all. */
	int32 StandIns() const { return StandInCount; }
	int32 Unshown() const { return MissCount; }

	/** The pack loader's share for the sim's tackles: every man of every capture the sim can commit (tackles, sacks,
	 *  broken tackles, whiffs, clean gangs - not the stumbles) in the order of Sim/TackleSet.h for Seed (the few kinds
	 *  whole, then the tackles and broken tackles dealt round by kind, sub, approach and speed, spread along the spot), so
	 *  a draw cut short by memory still holds a deliberate spread. OutFloorN: the paths of the order's floor (every sack
	 *  and whiff, two of every bucket) - the loader's essential share. */
	static void CaptureSetPaths(int32 Seed, TArray<struct FSoftObjectPath>& Out, int32* OutFloorN = nullptr);
	/** PlaySim::captureMask from what is in memory now: a capture counts when every man of it is loaded and held by the
	 *  pack's roots. bLog: the share loaded by kind (and PlaySim::capturesLoaded) logged, and any kind / sub under the
	 *  load order's floor. */
	static void UpdateCaptureMask(bool bLog);
	/** The mask's captures in, and all the sim can commit, by kind (tkcap::Kind); OutMB: the loaded men's clips (raw and
	 *  compressed uncooked, compressed cooked), each man in the first kind he is in. */
	static void LoadedShares(int32 OutIn[6], int32 OutAll[6], double OutMB[6]);

	struct FGeo;
	struct FMan;
	struct FMeet;
private:
	uint64 Serial = 0;                 // the play (PlaySim::serial)
	double Tr = -1.0;                  // the clock (sim s)
	double DeadT = -1.0, DeadW = -1.0; // the clock and the world's at the whistle
	TArray<FMeet> Meets;               // one per PlaySim::tks entry, by its index
	TArray<FMan> Men;
	int32 StandInCount = 0, MissCount = 0;
	TArray<float> PlayGaps;            // shown pelvis against the sim's, this play (cm, a sample per man-frame on a path)

	void ReadMeet(AMatchDirector& D, int32 Ki);
	void Want(AMatchDirector& D, int32 Ki, int32 Role, const tag::Ent* E);
	void TickMan(AMatchDirector& D, FMan& M, float Alpha);
	bool Choose(FMan& M, bool bAtContact);
	bool SetUpGetUp(AMatchDirector& D, FMan& M);
	void Release(FMan& M, bool bPlayOn, const TCHAR* Why);
	static AAthlete* AthOf(AMatchDirector& D, const tag::Ent* E);
};
