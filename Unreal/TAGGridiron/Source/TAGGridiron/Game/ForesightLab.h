// The foresight experiment (-TagForesight): one CPU play recorded as it runs live (pass A), then rendered again from
// its recording by a separate playback path that knows every event before the first frame (pass B), the two shown back
// to back from one camera with the same measurements printed beside them. Only the men in the action are re-rendered
// in B (each on a fresh body); everyone else replays A's recorded poses. The sim gets a read-only observer and nothing
// else: the same seed plays the same game with and without the flag.
//
//   -TagForesight[=<types>[,n=<plays per type>][,wide|tight]]   types: catch, catchtackle, run, sack, int, miss (all six
//                                                              by default, three plays of each)
//   -TagForesightFilm=<dir>   every frame of both passes to <dir> (an 8.3 path: the flag parser stops at a space), the
//                             passes played once each; Tools/Anim/foresight_sbs.py stitches A|B sheets
//
// Viewing (no film): A ("LIVE, as played"), B ("FORESIGHT, planned"), A, B. SPACE the next pass, S 1x / 0.5x / 0.25x,
// C wide side-on / tight. Numbers: "TAG foresight ..." log lines, Saved/Foresight/<seed>_q<q>_<clock>_<type>.csv.
//
// Removable: everything lives in this file pair plus the hooks marked "(foresight lab)" in MatchDirector and the two
// friend lines (MatchDirector.h, Athlete.h).
#pragma once

#include "CoreMinimal.h"
#include "Engine/EngineBaseTypes.h"

class AMatchDirector;
class AAthlete;
class UAnimSequence;
class UWorld;
struct FUniform;
namespace tag { class PlaySim; }

class FForesightLab
{
public:
	// ---- the hooks
	/** The start-up chain: makes the lab when -TagForesight is given. True when it also started the match (a watched
	 *  CPU game); false lets another start mode (-TagHitStopTest, used for the same-seed check) start it instead. */
	static bool Boot(AMatchDirector* D);
	/** The Post state, before the replay: this play is one the lab wants (the director goes to the Foresight state). */
	static bool WantsPlay(AMatchDirector* D);
	/** The Foresight state's frame. Ends in ApplyPlay. */
	static void TickState(AMatchDirector* D, float Dt);

	static FForesightLab* Get();
	explicit FForesightLab(AMatchDirector* D);
	~FForesightLab();

	// ---- data (defined in ForesightLab.cpp)
	struct FTrace;   // one play's sim, step by step
	struct FFilm;    // one play's frames as drawn live (the A film)
	struct FScene;   // a planned capture
	struct FMan;     // a man re-rendered in pass B
	struct FMeter;   // measured frames of one pass
	/** The recorder (the sim observer's and the live film's buffers for the play being played). */
	class Recorder;

private:
	TWeakObjectPtr<AMatchDirector> Dir_;
	TUniquePtr<Recorder> Rec;
	FDelegateHandle PostTick;
	bool bSimHooked = false;
	uint64 HookedGame = 0;

	// ---- options (from the two flags)
	TSet<FString> Types;
	int32 PerType = 3;
	FString FilmDir;
	bool bFilm = false, bTight = false;
	TMap<FString, int32> Taken;   // plays shown per type
	int32 PlayNo = 0;

	// ---- the play in the lab
	TUniquePtr<FTrace> Tr;        // (taken from the recorder at the whistle)
	TUniquePtr<FFilm> Film;
	TUniquePtr<FMeter> MeterA, MeterB;
	TArray<FScene> Scenes;
	TArray<FMan> Men;
	FString PlayType, PlayTag;
	int32 Phase = 0;              // 0 none, 1 pass A, 2 B warm-up, 3 pass B
	int32 PassNo = 0, WarmFrames = 0, FilmFrame = 0;
	double Clock = 0.0, FrameClock = 0.0, EndT = 0.0;
	float Dilation = 1.f;
	bool bMeasuredB = false;
	TArray<FVector> CamFocus;     // the camera's focus, every 1/30 s from the snap (the same in both passes)
	TArray<FString> Lines;        // the numbers printed (panel and CSV)
	TSet<int32> HiddenLive;       // live bodies hidden while their B man is on
	// pass B's ball
	int32 BallHolderWas = -2;
	double BallHolderT = -1.0, FlightT0 = -1.0, FlightT1 = -1.0;
	FVector FlightP0 = FVector::ZeroVector, FlightV0 = FVector::ZeroVector, FlightP1 = FVector::ZeroVector, BallShownPrev = FVector::ZeroVector;
	bool bFlight = false;
	float ReleaseGapCm = -1.f, MidFlightGapCm = 0.f;

	// ---- recording (A)
	void OnPostActorTick(UWorld* World, ELevelTick TickType, float Dt);
	void HookSim(AMatchDirector& D);
	void OnSimStep(const tag::PlaySim& S);
	void RecordFilmFrame(AMatchDirector& D, float Dt);
	void SampleFrame(AMatchDirector& D, FMeter& M, bool bLive, double T);

	// ---- the play
	FString Classify(AMatchDirector& D) const;
	bool BeginPlay(AMatchDirector& D);
	void Tick(AMatchDirector& D, float Dt);
	void Finish(AMatchDirector& D);
	void BuildCamera(AMatchDirector& D);
	void ApplyCamera(AMatchDirector& D, double T);
	void ShowFilmAt(AMatchDirector& D, double T, bool bExcludeMen, bool bBall);
	void SpawnMan(AMatchDirector& D, FMan& M);
	void DestroyMen(AMatchDirector& D);
	void TickMen(AMatchDirector& D, double T, float Dt);
	void TickBall(AMatchDirector& D, double T);
	void Takeover(AMatchDirector& D, FMan& M, double T);
	void Measure(AMatchDirector& D);
	void Report(const FString& Line);

	// ---- planning (all of it before pass A's first frame)
	bool Plan(AMatchDirector& D);
	int32 AddMan(AMatchDirector& D, int32 Ent, const TCHAR* Why);
	FScene& NewScene(int32 Man, const TCHAR* What, const UAnimSequence* Seq);
	void PlanWarp(FScene& S) const;
	double HandBackT(const FScene& S, double From) const;
	void PlanQB(AMatchDirector& D, int32 Qm, double Until);
	bool PlanThrow(AMatchDirector& D, int32 Qm);
	bool PlanCatch(AMatchDirector& D, int32 Cm, int32 Ev, bool bInt);
	bool PlanHandoff(AMatchDirector& D, int32 Qm, int32 Rm, int32 Ev);
	bool PlanTackle(AMatchDirector& D, int32 Cm, int32 Dm, double Tc, bool bDive, bool bBigHit, bool bSack);
	bool PlanWhiff(AMatchDirector& D, int32 Dm, int32 Cm, int32 Ev);
	void FinishPlans(AMatchDirector& D);

	// ---- the B body's private parts (friend of AAthlete)
	static void SetSimFutureExact(AAthlete* A, const TArray<FVector>& Fut);
	static void SetVisOffset(AAthlete* A, const FVector& Off);
	static FVector SceneEaseOf(const AAthlete* A);
	static FTransform CrelOf(const AAthlete* A, bool bScaled);
	static const FUniform* UniformOf(const AAthlete* A);
};
