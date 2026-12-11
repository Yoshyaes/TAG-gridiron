// The blocks as the sim commits them (step 6 of the handoff rebuild; Sim/Block.cpp, PlaySim::bks). The sim decides a rep's
// outcome where it always did - a pass rusher's win, a stoned move, a run block's pancake, a defender off a run block - but
// commits it 0.25-0.4 s ahead to one of its block captures (bkcap::kCaps[bkClip], Sim/BlockCaps.h) and, for a driven scene,
// moves both men on that capture's root paths until its moment (bkTRel), where the outcome takes effect and the event fires
// ("shed", "rushfail", "pancake"). It also commits the engagement's opening (scene 5) and a CPU rusher's stoned move as
// shown-only scenes (bkDrive false: the pile stays the sim's). This shows exactly that, and chooses nothing:
//  - a driven scene (win, driven stoned move, pancake, run shed): both men pinned (AAthlete::PinSim) to their parts from the
//    commit; the clip is the sim's clock (asset s = bkStart + (sim t - bkT0)) and the shown pelvis the sim's pelvis (the
//    sim's own formula: bkO + R(bkH) path(s) + bkFix fading over 0.25 s), his root heading the path's way. Nothing of the
//    capture's root motion is applied, no follower, no warp: the sim's path is the root;
//  - at the moment: a win / run shed lets both men go with their parts playing on as one-shots (UnpinSim(true): the
//    follower takes the capture's own travel - the rusher off at the capture's speed, the beaten blocker's lunge); a driven
//    stoned move plays on pinned in the same frame (a carry) to its end or until the sim's pile has gone off it; a
//    pancake's blocker is let go playing on, its defender rides his path to its end, lies still (pinned, untouched) and is
//    stood up by a GetUps capture for how he lies, timed so his hips pass 0.85 m when his 2.4 s stun runs out;
//  - a shown-only scene (an opening, a CPU stoned move): each man on his part from where the sim has him, his own frame (the
//    pair's spacing stays the sim's) - pinned where neither part travels and the pile is still (a carry: to its end, or until
//    the sim's man is 60 cm off it), as his one-shot where the capture travels (the follower steers it onto the sim); not
//    over his get-off or another one-shot, and not a capture that stays put on a pile that moves (his walk shows the rep);
//  - between scenes the rep is Drive's: the pass-block walks at the sim's eased pile velocity (their root motion keeps the
//    feet planted), the engaged stand where the pile stops. (A pinned two-man stand-off loop was tried and taken out: the
//    pocket's pile is never still for long - loops lasted under a second, their entries' eases and crossfades slid the feet
//    17-44 cm/s against the walks' 2.)
//  - pinned on his feet he is PinSim state 3: not down, his planted feet held by the foot lock as anywhere else;
//  - a man a tackle's capture takes is the tackle plan's (FTacklePlan, ticked first, has priority: never unpinned here); a
//    man on the pass plan's play on the ball is not started on; a scene called off (bkCancelled) lets its men go to their
//    locomotion where they stand; at the whistle the men on their feet are let go, a pancaked man lies and gets up on the
//    plan's clock (run on in world time, as the tackle plan's).
// The block captures are loaded whole by the plan itself (LoadBlockSet: a fixed set of ~100 men, held for the session) and
// the sim told which are in (PlaySim::blockMask, UpdateBlockMask), so it commits only captures that can be shown. One still
// missing is stood in for by the nearest loaded capture of the same kind and side (its moment matched onto the committed
// one's), logged "TAG bkplan stand-in"; with none, the men are left to their locomotion ("TAG bkplan none").
// What it replaced (the old line play) is gone: the in-place engaged loops picked by who was winning, the unpinned two-man
// stand-off, wins / holds / doubles started at the sim's event as unpinned one-shots, the first-contact punch, the spacing
// offsets under planted feet (110 cm, 95 cm, the overlap push between partners). The sim's at-once outcomes (kicks, a scene
// with no capture) keep the single-man moves, the beaten lunge and the pancake fall (MatchDirector's "shed" / "pancake").
#pragma once

#include "CoreMinimal.h"

class AMatchDirector;
class AAthlete;
class UAnimSequence;
struct FSoftObjectPath;
namespace tag { class Ent; struct PlayEvent; }

class FBlockPlan
{
public:
	FBlockPlan();
	~FBlockPlan();
	static FBlockPlan& Of(const AMatchDirector* D);
	/** Every frame of SyncPlay, right after FTacklePlan::Tick and before the men are driven (the pins set here are what their
	 *  Drive shows this frame). Alpha: the director's place between the sim's last two steps. */
	void Tick(AMatchDirector& D, float Dt, float Alpha);
	/** The man is on his part of a block scene (pinned, or its one-shot playing): the director's
	 *  line hooks (doubles, the old event one-shots) leave him alone. */
	bool Owns(const tag::Ent* E) const;
	bool Owns(const AAthlete* A) const;
	/** A "shed", "rushfail" or "pancake" event that is the moment of a scene this plan showed: the director plays nothing
	 *  for it (the capture already has both men). False for the at-once outcomes the sim still makes (kicks, place kicks,
	 *  Tune::blockScenes 0, a scene with no capture) and for a scene the plan could not show: the old hooks then. */
	bool ShowsEvent(const tag::PlayEvent& Ev) const;
	/** A human's move committed and on screen, its moment still to come (the trench bars: the move named, no verdict yet). */
	bool UserMoveShown(const tag::Ent* D, FString& OutMove) const;
	/** Film (-TagBlockCam): the pair to frame now - a scene of theirs from its commit to a second past its moment (a pancake
	 *  through his get-up). Kept on one pair until its window ends. False: nothing to film. */
	bool FilmPair(AMatchDirector& D, const AAthlete*& OutA, const AAthlete*& OutB, FString& OutWhat);
	/** Everything let go (unpinned where still pinned), the play's summary logged: a new play. */
	void Reset();
	/** The clock the poses are set by (sim s), as FTacklePlan::Clock. */
	double Clock() const { return Tr; }
	/** This process: parts shown with a stand-in, parts not shown at all. */
	int32 StandIns() const { return StandInCount; }
	int32 Unshown() const { return MissCount; }

	/** Every man of every capture the sim can pick (bkcap::kCaps with pick, mirrored entries included). */
	static void BlockSetPaths(TArray<FSoftObjectPath>& Out);
	/** Asks for the block set once (async; synchronous under -TagFast) and holds it for the session; the mask is updated
	 *  when it is in. Called by the first Tick if nobody called it before. */
	static void LoadBlockSet();
	/** PlaySim::blockMask from what is in memory now: a capture counts when both its men are loaded. bLog: the share by
	 *  kind logged. */
	static void UpdateBlockMask(bool bLog);

	struct FMan;
	struct FScene;

private:
	uint64 Serial = 0;
	double Tr = -1.0, LastTr = -1.0;     // the clock (sim s) and its value last tick
	double DeadT = -1.0, DeadW = -1.0;   // the clock and the world's at the whistle
	TArray<FScene> Scenes;               // one per PlaySim::bks entry, by its index
	TArray<FMan> Men;                    // every part started this play
	TMap<TWeakObjectPtr<AAthlete>, bool> PendingUnpin; // let go this tick (play on?): unpinned at its end unless re-pinned
	int32 StandInCount = 0, MissCount = 0;
	// this play's numbers (the summary)
	int32 PlayCommits[7] = {0, 0, 0, 0, 0, 0, 0};
	int32 PlayPath = 0, PlayCarry = 0, PlayOneShot = 0, PlayStandIn = 0, PlayNone = 0, PlayPancakeUps = 0;
	TArray<float> PlayGaps;              // shown pelvis against the sim's on a driven path (cm, a sample per man-frame)

	void ReadScene(AMatchDirector& D, int32 Si);
	void UpdateScene(AMatchDirector& D, int32 Si);
	bool StartMan(AMatchDirector& D, int32 Si, int32 Role, const tag::Ent* E);
	bool Choose(FMan& M, AAthlete* A);
	void TickMan(AMatchDirector& D, FMan& M);
	bool SetUpGetUp(FMan& M);
	/** His part is over: bNow unpins him at once (bPlayOn: its clip plays on as his one-shot), else at the tick's end unless
	 *  something of the plan pins him again in between. Never a man a tackle's capture has. */
	void Release(AMatchDirector& D, FMan& M, bool bPlayOn, bool bNow, const TCHAR* Why);
	/** His part is over and his pin is someone else's now (nothing to undo). */
	void LetGo(FMan& M, const TCHAR* Why);
	void Retire(AMatchDirector& D, const tag::Ent* E, const TCHAR* Why);
	void ResolveUnpins(AMatchDirector& D);
	bool InScene(const tag::Ent* E) const;
	bool PinsNow(const AAthlete* A) const;
	static AAthlete* AthOf(AMatchDirector& D, const tag::Ent* E);
};
