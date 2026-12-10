// Pace and flow between the plays (P8, Research/EAGameplay/07): see Game/MatchPace.h.
//
//  - Accelerated clock: a human game's play clock (and a running game clock with it) runs down to the setting's floor
//    over the walk-up once the call is made (Sim/PaceClock.h decides how much; off inside the last two minutes of a half,
//    with the clock stopped, and for a hurry-up, no-huddle or spike).
//  - The beats: whistle, call screen, call made, set, snap - one log line a snap ("TAG pace snap"), a summary at the end
//    of the game ("TAG pace summary"), and a row a snap in <telemetry>/pace.csv on a -TagHlFull / -TagPaceCsv run.
//  - No-huddle (SQUARE held after the whistle): straight to the line and the quick-call strip (UI/QuickCall.cpp); chew
//    clock snaps at the play clock's last safe second. TagPaceClock::CpuTempo: the hook a CPU offense's tempo comes from.
//  - Pre-snap life: once the men are set, a few of them act from the pack's pre-play captures (a look round, a point,
//    a linebacker's call, the quarterback's signal), each man once, never the same capture twice running across games
//    (tag::Recent), and a CPU quarterback's cadence before his snap.
//  - Whole units jog on: TagPaceClock::SubsJogLimit (the sub jog-on path, MatchBroadcast.cpp, taken past six men).
#include "Game/MatchPace.h"
#include "Game/MatchDirector.h"
#include "Game/TagClock.h"
#include "Game/TagStore.h"
#include "Game/TagRecent.h"
#include "Sim/PaceClock.h"

#include "Render/Athlete.h"
#include "UI/GridironOverlay.h"
#include "Animation/AnimSequence.h"
#include "Engine/World.h"
#include "GameFramework/PlayerController.h"
#include "InputCoreTypes.h"
#include "HAL/FileManager.h"
#include "Misc/CommandLine.h"
#include "Misc/FileHelper.h"
#include "Misc/Paths.h"
#include "TimerManager.h"

// ------------------------------------------------------------------ the settings
std::function<ETagTempo(const tag::Game&, const tag::PlayResult&)> TagPaceClock::CpuTempo;

namespace
{
	int32 GAccelFloor = tag::kAccelDefault;
	bool bAccelRead = false;
	const TCHAR* const kAccelKey = TEXT("AccelClock");

	float Median(TArray<float> V, float Q = 0.5f)
	{
		if (V.Num() == 0) return 0.f;
		V.Sort();
		return V[FMath::Clamp(FMath::FloorToInt(Q * (V.Num() - 1) + 0.5f), 0, V.Num() - 1)];
	}

	// the pack's pre-play captures by who acts them (/Game/TAG/AnimH/Pack/PrePlay, A_TAG_Pack_<stem>)
	const TCHAR* const LifeQbGun[] = {TEXT("MADNMAY04_0973_1_QB_Stance_Shotgun_Hands_Up_Quick_Audible_Point_to_Side__P01"),
		TEXT("MADNMAY04_0986_1_QB_Stance_Shotgun_Hands_Up_Hand_Signal_Variation_1__P01"), TEXT("Preplay_19_Audible_QBSG_AaronRodgers_BlockAdj_v1__P01")};
	const TCHAR* const LifeQbUc[] = {TEXT("MADNMAY04_0971_1_QB_Stance_Under_Center_Quick_Audible_Point_to_Side__P01"),
		TEXT("MADNMAY04_0972_1_QB_Stance_Under_Center_Quick_Audible_Point_Backwards__P01"), TEXT("MADNMAY04_0988_1_QB_Stance_Under_Center_Foot_Tap___Look__P01")};
	const TCHAR* const LifeBack[] = {TEXT("MADNMAY04_1586_1_HB_Stance_2_Point_Audible_look_around_and_re_settle__P01")};
	const TCHAR* const LifeDl[] = {TEXT("MADNAUG04_0054_1_1_PrePlay_3ptStance_quick_LookAround__P01"), TEXT("MADNAUG04_0055_1_1_PrePlay_3ptStance_pointing_OL__P01"),
		TEXT("MADNAUG04_0057_1_Pre_Play_Stance_DL_3_Point_Stance_Pointing_Back_At_LBs_To_Direct_Them__P01")};
	const TCHAR* const LifeLb[] = {TEXT("MADNAUG04_0315_1_5_LB_Stance_2point_Looking_Around_variation_1__P01"), TEXT("MadnAug04_0324_1_PrePlay_LB2pt_to_Point_at_QB_to_LB2Pt__P01"),
		TEXT("Idle_Preplay_LB_Fidget_var1__P01"), TEXT("Idle_Preplay_LB_Fidget_var2__P01"), TEXT("Idle_Preplay_LB_Fidget_var3__P01"), TEXT("Idle_Preplay_LB_Fidget_var4__P01"),
		TEXT("L5AULBF2_Linebacker_audible_two_hands_to_hit_helmet__P01")};
	const TCHAR* const LifeMike[] = {TEXT("MADNAUG04_0329_1_4_LB_HandSignals_Def_Audible__P01")};
	// a CPU quarterback's cadence before his snap (under center: the hard count and the foot tap; shotgun: the hands up)
	const TCHAR* const CadenceUc[] = {TEXT("MADNMAY04_0964_1_QB_HardCount_StanceUnder_CenterHardCount_variation_1__P01"),
		TEXT("MADNMAY04_0988_1_QB_Stance_Under_Center_Foot_Tap___Look__P01"), TEXT("PrePlay_Stance_Rivers_HardCount_v1__P01")};
	const TCHAR* const CadenceGun[] = {TEXT("MADNMAY04_0986_1_QB_Stance_Shotgun_Hands_Up_Hand_Signal_Variation_1__P01")};

	FString LifePath(const TCHAR* Stem)
	{
		const FString N = FString::Printf(TEXT("A_TAG_Pack_%s"), Stem);
		return FString::Printf(TEXT("/Game/TAG/AnimH/Pack/PrePlay/%s.%s"), *N, *N);
	}

	// -TagTempoTest (as MatchDirector.cpp reads it): the no-huddle and its strip filmed too
	bool PaceTempoTest() { static const bool b = FParse::Param(FCommandLine::Get(), TEXT("TagTempoTest")); return b; }

	FString PaceTeleDir()
	{
		// (where -TagHlFull writes its telemetry: HlFlush's folder)
		FString D;
		if (FParse::Value(FCommandLine::Get(), TEXT("TagHlDir="), D) && !D.IsEmpty()) return FPaths::GetPath(D) / TEXT("telemetry");
		return FPaths::ConvertRelativePathToFull(FPaths::ProjectSavedDir() / TEXT("Highlights/telemetry"));
	}
}

int32 TagPaceClock::Setting()
{
	if (!bAccelRead && GConfig)
	{
		bAccelRead = true;
		int32 V = tag::kAccelDefault;
		TagStore::GetInt(TEXT("TAG.Settings"), kAccelKey, V);
		GAccelFloor = V;
		bool bOk = false;
		for (int32 F : tag::kAccelFloors) bOk = bOk || F == GAccelFloor;
		if (!bOk) GAccelFloor = tag::kAccelDefault;
	}
	return GAccelFloor;
}

int32 TagPaceClock::Floor()
{
	// -TagAccelClock=off|10|15|20|25: over the setting (tests, A/B)
	static const int32 Forced = []
	{
		FString V;
		if (!FParse::Value(FCommandLine::Get(), TEXT("TagAccelClock="), V)) return -1;
		return V.Equals(TEXT("off"), ESearchCase::IgnoreCase) ? 0 : FMath::Clamp(FCString::Atoi(*V), 0, 39);
	}();
	return Forced >= 0 ? Forced : Setting();
}

void TagPaceClock::Step()
{
	const int32 N = UE_ARRAY_COUNT(tag::kAccelFloors);
	int32 I = 0;
	for (int32 i = 0; i < N; ++i) if (tag::kAccelFloors[i] == Setting()) I = i;
	GAccelFloor = tag::kAccelFloors[(I + 1) % N]; // Off -> 25 -> 20 -> 15 -> 10 -> Off
	if (GConfig && !FParse::Param(FCommandLine::Get(), TEXT("TagMenuAudio"))) // (the scripted walk through the menus keeps nothing)
	{
		TagStore::SetInt(TEXT("TAG.Settings"), kAccelKey, GAccelFloor);
		TagStore::Flush();
	}
	UE_LOG(LogTemp, Display, TEXT("TAG accelerated clock set: %s"), *Name(GAccelFloor));
}

FString TagPaceClock::Name(int32 F)
{
	return F <= 0 ? FString(TEXT("Off")) : FString::Printf(TEXT(":%02d"), F);
}

const TCHAR* TagPaceClock::Blurb(int32 F)
{
	return F <= 0 ? TEXT("The clock runs only in real seconds between plays: a quick caller gets far more plays than a real game.")
		: TEXT("Once you call a play, the play clock (and a running game clock) runs down to this. Off in the last two minutes of a half.");
}

bool TagPaceClock::PresnapLife()
{
	static const bool bOff = FParse::Param(FCommandLine::Get(), TEXT("TagNoPresnapLife"));
	return !bOff;
}

bool TagPaceClock::UnitsJogOn()
{
	static const bool bOff = FParse::Param(FCommandLine::Get(), TEXT("TagNoUnitJog"));
	return !bOff;
}

int32 TagPaceClock::SubsJogLimit() { return UnitsJogOn() ? 22 : 6; }

// ------------------------------------------------------------------ the whistle, the call, the snap
void AMatchDirector::PaceAtWhistle(const tag::PlayResult& R)
{
	PaceSt.TWhistle = TagClock::Now();
	PaceSt.TCall = PaceSt.TPicked = PaceSt.TSet = -1.0;
	PaceSt.bOob = R.outOfBounds;
	PaceSt.CpuTempo = ETagTempo::Normal;
	// -TagTempoTest: every third scrimmage whistle asks for the no-huddle, and its strip is picked from (PaceQuickCall)
	if (PaceTempoTest() && Game && Sim && !Sim->isReturn() && !Sim->isPlaceKick() && !bTwoPoint && Game->phase == tag::GamePhase::Scrimmage && !R.td && !R.turnover && !R.safety)
	{
		static int32 N = 0;
		if (++N % 3 == 0)
		{
			bNoHuddleNext = bHurryNext = true;
			bSpikeNext = false;
			UE_LOG(LogTemp, Display, TEXT("TAG tempo test asks for the no-huddle"));
		}
	}
	// the CPU offense's tempo for the next down (its policy is the clock-management work's: only the hook here). A
	// no-huddle drops the replay and the shots as a user's hurry-up does (presentation only)
	if (TagPaceClock::CpuTempo && Game && Sim && !Sim->isReturn() && !Sim->isPlaceKick() && !bTwoPoint && Game->phase == tag::GamePhase::Scrimmage &&
		!TeamHuman(Game->poss) && !R.td && !R.turnover && !R.safety)
	{
		PaceSt.CpuTempo = TagPaceClock::CpuTempo(*Game, R);
		if (PaceSt.CpuTempo == ETagTempo::NoHuddle) bHurryNext = true;
		if (PaceSt.CpuTempo != ETagTempo::Normal)
			UE_LOG(LogTemp, Display, TEXT("TAG CPU tempo: %s"), PaceSt.CpuTempo == ETagTempo::NoHuddle ? TEXT("no huddle") : TEXT("chew clock"));
	}
}

void AMatchDirector::PaceNoteClock(double ClockAtWhistle, bool bAdmin)
{
	PaceSt.WhistleClock = ClockAtWhistle;
	PaceSt.StartF = bAdmin ? 25.f : 40.f;
}

void AMatchDirector::PaceCallUp()
{
	if (PaceSt.TCall < 0.0) PaceSt.TCall = TagClock::Now();
	// a hurry-up, a spike, a no-huddle (the user's, or a CPU's from the hook): the offense keeps its own time
	PaceSt.bTempo = bHurryNext || bSpikeNext || bNoHuddleNext;
	PaceSt.bChew = PaceSt.CpuTempo == ETagTempo::Chew && !TeamHuman(Game->poss);
}

void AMatchDirector::PaceBeginAccel(float WalkSecs)
{
	PaceSt.TPicked = TagClock::Now();
	PaceSt.PlayAtCall = PlayClockF;
	PaceSt.PlayLeft = PaceSt.GameLeft = PaceSt.AccelPlay = PaceSt.AccelGame = 0.f;
	PaceSt.LifeShots = 0;
	PaceSt.LifeNextT = 0.f;
	PaceSt.bCadenceDone = false;
	PaceSt.LifeMen.Reset();
	PaceSt.Why = "";
	if (!Game || !Sim) return;
	// a CPU offense's tempo (TagPaceClock::CpuTempo) in a game on the real play clock: no-huddle snaps once set, the user's
	// defense given 3 s; chew clock waits for the play clock's forced snap at its last safe second (TickPresnap)
	if (bRealClock && !TeamHuman(Game->poss))
	{
		if (PaceSt.CpuTempo == ETagTempo::NoHuddle) Timer = FMath::Max(FMath::Min(Timer, 3.f), FMath::Min(6.f, WalkSecs) / Speed);
		else if (PaceSt.CpuTempo == ETagTempo::Chew) Timer = 999.f;
	}
	if (!bRealClock || !bPlayClockOn || PaceSt.WhistleClock < 0.0)
	{
		PaceSt.Why = "not the real clock";
		return;
	}
	const tag::Game& G = *Game;
	tag::AccelClockIn In;
	In.floor = TagPaceClock::Floor();
	In.playClock = PlayClockF;
	In.playClockStart = PaceSt.StartF;
	In.shownClock = G.clock + HudRunoffLeft;
	In.gameRunSince = FMath::Max(0.0, PaceSt.WhistleClock - In.shownClock);
	In.q = G.q;
	In.twoMinGiven = (G.q == 2 || G.q == 4) && G.twoMin[G.q];
	In.clockLive = bClockLive;
	In.oobRestart = PaceSt.bOob;
	In.tempo = PaceSt.bTempo || (Sim->cfg.offPlay && Sim->cfg.offPlay->type == tag::PlayType::Spike);
	In.scrimmage = !bTwoPoint && G.phase == tag::GamePhase::Scrimmage;
	const tag::AccelClockOut O = tag::accelClock(In);
	PaceSt.Why = O.why;
	if (O.playOff <= 0.0) return;
	// over the walk-up (the line set as the last man arrives), at least a second
	const float Over = FMath::Clamp(WalkSecs, 1.f, 6.f);
	PaceSt.PlayLeft = static_cast<float>(O.playOff);
	PaceSt.GameLeft = static_cast<float>(O.gameOff);
	PaceSt.PlayRate = PaceSt.PlayLeft / Over;
	PaceSt.GameRate = PaceSt.GameLeft / Over;
	++PaceSt.AccelOn;
	UE_LOG(LogTemp, Display, TEXT("TAG accelerated clock: play clock %.1f to :%02d, game clock %.1f s more off (run %.1f since the whistle) over %.1f s"),
		PlayClockF, In.floor, O.gameOff, In.gameRunSince, Over);
}

void AMatchDirector::PaceTickAccel(float Dt)
{
	if (State != EMatchState::Presnap || PaceSt.PlayLeft <= 0.f || !Game) return;
	const float DP = FMath::Min(PaceSt.PlayLeft, PaceSt.PlayRate * Dt);
	PlayClockF = FMath::Max(0.f, PlayClockF - DP);
	PaceSt.PlayLeft -= DP;
	PaceSt.AccelPlay += DP;
	if (PaceSt.GameLeft > 0.f)
	{
		const float DG = FMath::Min(PaceSt.GameLeft, PaceSt.GameRate * Dt);
		HudRunoffLeft = FMath::Max(HudRunoffLeft - DG, -FMath::Max(0.0, Game->clock - 1.0));
		PaceSt.GameLeft -= DG;
		PaceSt.AccelGame += DG;
	}
}

bool AMatchDirector::PaceChewSnap() const
{
	// chew clock: the snap at the play clock's last safe second, once the men are set (the user's chew, from the strip;
	// a CPU's comes from its own forced snap at the same second)
	return PaceSt.bChew && bRealClock && bPlayClockOn && TeamHuman(Game->poss) && Sim && !Sim->walking() && SetClock >= 1.f && tag::chewClockSnap(PlayClockF);
}

void AMatchDirector::PaceAtSnap()
{
	if (!Game || !Sim) return;
	// a snap before the walk-up's acceleration was through (the user's snap as the line set): the rest comes off now
	if (PaceSt.PlayLeft > 0.f)
	{
		PlayClockF = FMath::Max(0.f, PlayClockF - PaceSt.PlayLeft);
		PaceSt.AccelPlay += PaceSt.PlayLeft;
		PaceSt.PlayLeft = 0.f;
	}
	if (PaceSt.GameLeft > 0.f)
	{
		HudRunoffLeft = FMath::Max(HudRunoffLeft - PaceSt.GameLeft, -FMath::Max(0.0, Game->clock - 1.0));
		PaceSt.AccelGame += PaceSt.GameLeft;
		PaceSt.GameLeft = 0.f;
	}
	PaceSt.bFlipLast = Sim->cfg.flip;
	// the beats
	const double Now = TagClock::Now();
	const bool bScrim = !Sim->isReturn() && !Sim->isPlaceKick();
	const double Shown = bRealClock ? Game->clock + HudRunoffLeft : Game->clock;
	const float GameOff = PaceSt.WhistleClock >= 0.0 ? static_cast<float>(PaceSt.WhistleClock - Shown) : -1.f;
	if (PaceSt.TWhistle > 0.0 && bScrim)
	{
		auto Span = [](double A, double B) { return A > 0.0 && B > 0.0 ? static_cast<float>(B - A) : -1.f; };
		const float ToCall = Span(PaceSt.TWhistle, PaceSt.TCall), Call = Span(PaceSt.TCall, PaceSt.TPicked), Walk = Span(PaceSt.TPicked, PaceSt.TSet),
			SetSnap = Span(PaceSt.TSet, Now), ToSnap = Span(PaceSt.TWhistle, Now);
		const ETagPace P = TagPace::Current(bWatch);
		++PaceSt.Snaps;
		PaceSt.ToSnap[FMath::Clamp(static_cast<int32>(P), 0, 3)].Add(ToSnap);
		if (Call >= 0.f) PaceSt.CallSecs.Add(Call);
		if (Walk >= 0.f) PaceSt.WalkSecs.Add(Walk);
		if (bClockLive && GameOff >= 0.f) PaceSt.GameSecs.Add(GameOff);
		const TCHAR* Tempo = PaceSt.bChew ? TEXT("chew") : PaceSt.bTempo ? TEXT("tempo") : TEXT("normal");
		UE_LOG(LogTemp, Display, TEXT("TAG pace snap %d: whistle to call %.2f s, call %.2f s, walk-up %.2f s, set to snap %.2f s, whistle to snap %.2f s; play clock :%02d; game clock %.1f s off between plays (%s, accelerated %.1f / %.1f: %s); pace %s, %s, %s clock"),
			PaceSt.Snaps, ToCall, Call, Walk, SetSnap, ToSnap, FMath::Max(0, FMath::CeilToInt(PlayClockF)), GameOff, bClockLive ? TEXT("running") : TEXT("stopped"),
			PaceSt.AccelPlay, PaceSt.AccelGame, UTF8_TO_TCHAR(PaceSt.Why), TagPace::Name(P), Tempo, bRealClock ? TEXT("real") : TEXT("drawn"));
		// a row a snap beside the full-game run's telemetry (or on any run with -TagPaceCsv)
		static const bool bCsv = FParse::Param(FCommandLine::Get(), TEXT("TagHlFull")) || FParse::Param(FCommandLine::Get(), TEXT("TagPaceCsv"));
		if (bCsv)
		{
			static const FString File = PaceTeleDir() / TEXT("pace.csv");
			static bool bHead = false;
			FString Row;
			if (!bHead)
			{
				bHead = true;
				Row = TEXT("snap,q,clock,down,to_call,call,walk,set_to_snap,to_snap,play_clock,game_off,clock_live,accel_play,accel_game,why,pace,tempo,real_clock,life_shots\n");
				FFileHelper::SaveStringToFile(Row, *File);
				Row.Reset();
			}
			Row = FString::Printf(TEXT("%d,%d,%.1f,%d,%.2f,%.2f,%.2f,%.2f,%.2f,%.1f,%.1f,%d,%.1f,%.1f,%s,%s,%s,%d,%d\n"), PaceSt.Snaps, Game->q, Shown, Game->down, ToCall, Call, Walk,
				SetSnap, ToSnap, PlayClockF, GameOff, bClockLive ? 1 : 0, PaceSt.AccelPlay, PaceSt.AccelGame, UTF8_TO_TCHAR(PaceSt.Why), TagPace::Name(P), Tempo, bRealClock ? 1 : 0, PaceSt.LifeShots);
			FFileHelper::SaveStringToFile(Row, *File, FFileHelper::EEncodingOptions::AutoDetect, &IFileManager::Get(), FILEWRITE_Append);
		}
		++PaceSt.LifeSnaps;
		PaceSt.LifeSnapsWith += PaceSt.LifeShots > 0 ? 1 : 0;
	}
	// (one down's: the tempo, the chew, the whistle's clock)
	PaceSt.bTempo = PaceSt.bChew = false;
	PaceSt.CpuTempo = ETagTempo::Normal;
	PaceSt.WhistleClock = -1.0;
	PaceSt.TWhistle = -1.0;
}

void AMatchDirector::PaceLogSummary()
{
	for (int32 P = 0; P < 4; ++P)
		if (PaceSt.ToSnap[P].Num())
			UE_LOG(LogTemp, Display, TEXT("TAG pace %s: whistle to snap median %.2f s p90 %.2f s (%d snaps)"), TagPace::Name(static_cast<ETagPace>(P)),
				Median(PaceSt.ToSnap[P]), Median(PaceSt.ToSnap[P], 0.9f), PaceSt.ToSnap[P].Num());
	UE_LOG(LogTemp, Display, TEXT("TAG pace summary: %d snaps; the call median %.2f s p90 %.2f s; walk-up median %.2f s p90 %.2f s; game clock between plays (running) median %.1f s p90 %.1f s (%d); accelerated clock on %d downs (floor %s); quick calls %d (%d changed the play); pre-snap life on %d of %d snaps; units jogging on %d (%d men, %d placed)"),
		PaceSt.Snaps, Median(PaceSt.CallSecs), Median(PaceSt.CallSecs, 0.9f), Median(PaceSt.WalkSecs), Median(PaceSt.WalkSecs, 0.9f), Median(PaceSt.GameSecs), Median(PaceSt.GameSecs, 0.9f),
		PaceSt.GameSecs.Num(), PaceSt.AccelOn, *TagPaceClock::Name(TagPaceClock::Floor()), PaceSt.QuickCalls, PaceSt.QuickChanged, PaceSt.LifeSnapsWith, PaceSt.LifeSnaps,
		PaceSt.UnitChanges, PaceSt.UnitJoggers, PaceSt.UnitPlaced);
	if (PaceSt.LifeTotal > 0)
	{
		FString By;
		int32 Most = 0;
		for (const TPair<FString, int32>& KV : PaceSt.LifeCount)
		{
			By += FString::Printf(TEXT(" %s %d"), *KV.Key.Left(40), KV.Value);
			Most = FMath::Max(Most, KV.Value);
		}
		UE_LOG(LogTemp, Display, TEXT("TAG presnap life: %d shots, the most of one capture %.0f%%;%s"), PaceSt.LifeTotal, 100.0 * Most / PaceSt.LifeTotal, *By);
	}
}

// ------------------------------------------------------------------ no-huddle and the quick call
void AMatchDirector::PaceReadNoHuddle(float Dt, APlayerController* PC)
{
	// SQUARE (H) held 0.35 s after the whistle: no huddle - to the line, the quick-call strip there (it drops the replay
	// and the shots as the hurry-up does: the hurry-up's flag goes with it)
	if (!PC) return;
	const bool bDown = PC->IsInputKeyDown(EKeys::Gamepad_FaceButton_Left) || PC->IsInputKeyDown(EKeys::H);
	const float Was = NoHuddleHoldT;
	NoHuddleHoldT = bDown ? NoHuddleHoldT + Dt : 0.f;
	if (Was < 0.35f && NoHuddleHoldT >= 0.35f && !bNoHuddleNext)
	{
		bNoHuddleNext = bHurryNext = true;
		bSpikeNext = false;
		if (Overlay) Overlay->Toast(TEXT("NO HUDDLE"));
		UE_LOG(LogTemp, Display, TEXT("TAG user asks for the no-huddle"));
	}
}

bool AMatchDirector::PaceQuickCall()
{
	if (!bNoHuddleNext || !Game || !Overlay) return false;
	bNoHuddleNext = bHurryNext = bSpikeNext = false;
	tag::Game& G = *Game;
	const tag::OffPlay* Last = LastUserPlay ? LastUserPlay : G.cpuOffense();
	// the strip: the last play, it flipped, two quick passes and a run from the same formation (no substitution at the
	// line), the spike, and chew clock
	struct FOpt { FString Label, Sub; const tag::OffPlay* Op; int32 Kind; }; // Kind 0 play, 1 flipped, 2 spike, 3 chew
	TArray<FOpt> Opts;
	auto Nm = [](const tag::OffPlay* P) { return FString(UTF8_TO_TCHAR(P->name.c_str())); };
	Opts.Add({FString::Printf(TEXT("Again: %s"), *Nm(Last)), TEXT("The last play, no huddle"), Last, 0});
	Opts.Add({FString::Printf(TEXT("Flip: %s"), *Nm(Last)), TEXT("The last play to the other side"), Last, 1});
	{
		std::vector<const tag::OffPlay*> Quick, Runs;
		for (const tag::OffPlay* P : tag::offBookFor(G.offense()).playsIn(Last->formation))
		{
			if (P == Last || P->type == tag::PlayType::Kneel || P->type == tag::PlayType::Spike) continue;
			if (P->type == tag::PlayType::Run) Runs.push_back(P);
			else if (P->hasTag("quick") || P->hasTag("short")) Quick.push_back(P);
		}
		// (a different pair each time the strip comes up: the quick calls so far turn the list)
		for (int32 i = 0; i < 2 && i < static_cast<int32>(Quick.size()); ++i)
		{
			const tag::OffPlay* P = Quick[(PaceSt.QuickCalls * 2 + i) % Quick.size()];
			Opts.Add({Nm(P), TEXT("Quick pass"), P, 0});
		}
		if (!Runs.empty()) Opts.Add({Nm(Runs[PaceSt.QuickCalls % Runs.size()]), TEXT("Run"), Runs[PaceSt.QuickCalls % Runs.size()], 0});
	}
	if (const tag::OffPlay* Sp = tag::playById("spike")) Opts.Add({TEXT("Spike"), TEXT("Stop the clock"), Sp, 2});
	Opts.Add({FString::Printf(TEXT("Chew clock: %s"), *Nm(Last)), TEXT("Snaps with a second on the play clock"), Last, 3});
	TArray<FString> OptLabels, Subs;
	for (const FOpt& O : Opts)
	{
		OptLabels.Add(O.Label);
		Subs.Add(O.Sub);
	}
	UE_LOG(LogTemp, Display, TEXT("TAG quick call: %d choices at the line"), Opts.Num());
	auto Pick = [this, Opts, Last](int32 I)
	{
		if (!Game || State != EMatchState::Call) return;
		const FOpt& O = Opts[FMath::Clamp(I, 0, Opts.Num() - 1)];
		++PaceSt.QuickCalls;
		if (O.Op != Last || O.Kind == 1) ++PaceSt.QuickChanged;
		PaceSt.bTempo = O.Kind != 3; // (chew clock is not a hurry: the accelerated clock still runs)
		PaceSt.bChew = O.Kind == 3;
		if (O.Op->type != tag::PlayType::Kneel && O.Op->type != tag::PlayType::Spike) LastUserPlay = O.Op;
		UE_LOG(LogTemp, Display, TEXT("TAG quick call picked: %s (%s)"), *O.Label, O.Op != Last || O.Kind == 1 ? TEXT("a new call") : TEXT("the same play"));
		if (Overlay && O.Kind == 3) Overlay->Toast(TEXT("CHEW CLOCK"));
		StartPresnap(O.Op, Game->cpuDefense(*O.Op));
		// (flipped: the formation rebuilt to the other side, everyone walking there from where he is)
		if (O.Kind == 1 && Sim) RebuildPlay(O.Op, Sim->cfg.defCall, !PaceSt.bFlipLast);
	};
	Overlay->ShowQuickCall(OptLabels, Subs, Pick);
	if (PaceTempoTest() && GetWorld())
	{
		// (-TagTempoTest: the strip on screen 1.5 s, then a pick, each in turn - a film of every kind of quick call)
		const int32 I = PaceSt.QuickCalls % Opts.Num();
		FTimerHandle H;
		GetWorld()->GetTimerManager().SetTimer(H, FTimerDelegate::CreateWeakLambda(this, [this, Pick, I]
		{
			if (State != EMatchState::Call) return;
			if (Overlay) Overlay->ClearModal();
			Pick(I);
		}), 1.5f, false);
	}
	return true;
}

// ------------------------------------------------------------------ pre-snap life
void AMatchDirector::PaceWarmAssets()
{
	if (!TagPaceClock::PresnapLife()) return;
	for (const TCHAR* S : LifeQbGun) WarmClip(LifePath(S));
	for (const TCHAR* S : LifeQbUc) WarmClip(LifePath(S));
	for (const TCHAR* S : LifeBack) WarmClip(LifePath(S));
	for (const TCHAR* S : LifeDl) WarmClip(LifePath(S));
	for (const TCHAR* S : LifeLb) WarmClip(LifePath(S));
	for (const TCHAR* S : LifeMike) WarmClip(LifePath(S));
	for (const TCHAR* S : CadenceUc) WarmClip(LifePath(S));
	for (const TCHAR* S : CadenceGun) WarmClip(LifePath(S));
}

void AMatchDirector::PaceTickPresnap(float Dt)
{
	if (PaceSt.TSet < 0.0 && Sim && !Sim->walking()) PaceSt.TSet = TagClock::Now();
	if (!TagPaceClock::PresnapLife() || !Sim || !Game || Sim->isReturn() || Sim->isPlaceKick() || SetClock <= 0.f || bLineup) return;
	const tag::TeamKey OffK = Game->poss;
	auto Ath = [&](const tag::Ent* E) { return E && E->p ? AthleteFor(E->p, E->side == tag::Side::Off ? OffK : tag::other(OffK)) : nullptr; };
	// (a stable number for this snap: no engine or sim random draws)
	const uint32 Salt = static_cast<uint32>(Game->log.size() * 2654435761u) ^ static_cast<uint32>(Sim->serial);
	const bool bGun = Sim->qb && Sim->qb->pos.x < Sim->los - 2.5;
	// the CPU quarterback's cadence: on about half his snaps, timed to finish with the snap (the snap is held for it
	// at most to the clip's length; a CPU game's drawn clock only)
	if (!TeamHuman(OffK) && !PaceSt.bCadenceDone && Sim->qb && SetClock >= 0.3f && Timer > 0.f && Timer < 100.f)
	{
		PaceSt.bCadenceDone = true;
		if (Salt % 100 < 50)
		{
			AAthlete* Q = Ath(Sim->qb);
			const int32 N = bGun ? UE_ARRAY_COUNT(CadenceGun) : UE_ARRAY_COUNT(CadenceUc);
			std::vector<std::string> Stems;
			for (int32 i = 0; i < N; ++i) Stems.push_back(TCHAR_TO_UTF8(bGun ? CadenceGun[i] : CadenceUc[i]));
			const int32 Pick = tag::Recent::get().leastRecent("presnap.cadence", Stems, Salt);
			UAnimSequence* C = Pick >= 0 ? WarmClip(LifePath(UTF8_TO_TCHAR(Stems[Pick].c_str()))) : nullptr;
			if (Q && C && !Q->PreShotPlaying())
			{
				Q->PlayPreSnapShot(C);
				tag::Recent::get().use("presnap.cadence", Stems[Pick]);
				Timer = FMath::Max(Timer, C->GetPlayLength() * 0.85f);
				PaceSt.LifeCount.FindOrAdd(FString(TEXT("cadence ")) + UTF8_TO_TCHAR(Stems[Pick].c_str()))++;
				++PaceSt.LifeTotal;
				++PaceSt.LifeShots;
				PaceSt.LastLifeMan = Sim->qb->p;
				UE_LOG(LogTemp, Display, TEXT("TAG presnap life: cadence #%d %s"), Sim->qb->p->number, UTF8_TO_TCHAR(Stems[Pick].c_str()));
			}
		}
	}
	// the ambient ones: up to three men a snap, a second and more apart, each man once, never in the last 0.4 s of a CPU
	// snap (a user's snap ends any that is playing)
	if (PaceSt.LifeShots >= 3 || SetClock < PaceSt.LifeNextT) return;
	if (!TeamHuman(OffK) && Timer < 0.4f + 1.2f) return;
	if (PaceSt.LifeNextT <= 0.f)
	{
		PaceSt.LifeNextT = 0.5f + (Salt % 7) * 0.1f;
		return;
	}
	struct FCand { const tag::Ent* E; std::vector<std::string> Stems; };
	std::vector<FCand> Cands;
	const tag::Ent* Mike = nullptr;
	for (const tag::Ent* E : Sim->def)
		if (E->p->pos == tag::Pos::LB && (!Mike || FMath::Abs(E->pos.y - Sim->by) < FMath::Abs(Mike->pos.y - Sim->by))) Mike = E;
	auto Add = [&](const tag::Ent* E, const TCHAR* const* L, int32 N)
	{
		FCand C{E, {}};
		for (int32 i = 0; i < N; ++i) C.Stems.push_back(TCHAR_TO_UTF8(L[i]));
		Cands.push_back(std::move(C));
	};
	for (const tag::Ent* E : Sim->ents)
	{
		if (!E->p || E->shiftTo || E->inMotion || E->userControlled || PaceSt.LifeMen.Contains(E->p) || E->p == PaceSt.LastLifeMan) continue;
		if (E == Sim->qb) { if (bGun) Add(E, LifeQbGun, UE_ARRAY_COUNT(LifeQbGun)); else Add(E, LifeQbUc, UE_ARRAY_COUNT(LifeQbUc)); }
		else if (E->side == tag::Side::Off && (E->p->pos == tag::Pos::RB || E->p->pos == tag::Pos::FB)) Add(E, LifeBack, UE_ARRAY_COUNT(LifeBack));
		else if (E->isDL && E->p->pos != tag::Pos::DT) Add(E, LifeDl, UE_ARRAY_COUNT(LifeDl)); // (the 3-point captures: not a 4-point tackle)
		else if (E == Mike) Add(E, LifeMike, UE_ARRAY_COUNT(LifeMike));
		else if (E->side == tag::Side::Def && E->p->pos == tag::Pos::LB) Add(E, LifeLb, UE_ARRAY_COUNT(LifeLb));
	}
	if (Cands.empty()) return;
	// the capture used least lately (across games), then a man for it; the men taken in turn from a salted start
	std::vector<std::string> All;
	for (const FCand& C : Cands)
		for (const std::string& S : C.Stems)
			if (std::find(All.begin(), All.end(), S) == All.end()) All.push_back(S);
	tag::Recent& Rc = tag::Recent::get();
	for (int32 Ix : Rc.order("presnap.life", All, Salt + PaceSt.LifeShots))
	{
		const std::string& Stem = All[Ix];
		for (size_t k = 0; k < Cands.size(); ++k)
		{
			const FCand& C = Cands[(k + Salt) % Cands.size()];
			if (std::find(C.Stems.begin(), C.Stems.end(), Stem) == C.Stems.end()) continue;
			AAthlete* A = Ath(C.E);
			if (!A || A->IsDown() || A->IsHidden() || A->PreShotPlaying()) continue;
			UAnimSequence* Clip = WarmClip(LifePath(UTF8_TO_TCHAR(Stem.c_str())));
			if (!Clip) continue;
			// (a CPU snap coming before the capture is through: not this one)
			if (!TeamHuman(OffK) && Timer < Clip->GetPlayLength() * 0.6f + 0.4f) continue;
			A->PlayPreSnapShot(Clip);
			Rc.use("presnap.life", Stem);
			PaceSt.LifeMen.Add(C.E->p);
			PaceSt.LastLifeMan = C.E->p;
			PaceSt.LifeCount.FindOrAdd(UTF8_TO_TCHAR(Stem.c_str()))++;
			++PaceSt.LifeTotal;
			++PaceSt.LifeShots;
			PaceSt.LifeNextT = SetClock + 1.0f + ((Salt >> 3) % 9) * 0.1f;
			UE_LOG(LogTemp, Display, TEXT("TAG presnap life: #%d %s %s at %.1f s set"), C.E->p->number, ANSI_TO_TCHAR(tag::posName(C.E->p->pos)), UTF8_TO_TCHAR(Stem.c_str()), SetClock);
			return;
		}
	}
	PaceSt.LifeNextT = SetClock + 1.0f; // (nobody free for any: look again in a second)
}
