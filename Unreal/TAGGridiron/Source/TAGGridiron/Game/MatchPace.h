// Pace and flow between the plays (P8; Research/EAGameplay/07): the accelerated clock of a human game, the beats from
// the whistle to the snap logged, the no-huddle quick call and chew clock, ambient pre-snap life with a CPU cadence, and
// whole units jogging on after a change of possession. The director's side is Game/MatchPace.cpp (small hooks in
// MatchDirector.cpp); the clock arithmetic is Sim/PaceClock.h (tested by SimTests); the quick-call strip UI/QuickCall.cpp.
#pragma once

#include "CoreMinimal.h"
#include <functional>

namespace tag { class Game; struct PlayResult; }

/** An offense's tempo for one down. NoHuddle: straight to the line (no replay, no shots, no huddle; a user gets the
 *  quick-call strip). Chew: the snap at the play clock's last safe second (Sim/PaceClock.h kChewSnapAt). */
enum class ETagTempo : uint8 { Normal, NoHuddle, Chew };

namespace TagPaceClock
{
	/** The accelerated clock's floor in force (0: off): the setting (TAG.ini [TAG.Settings] AccelClock, default
	 *  tag::kAccelDefault), -TagAccelClock=<off|10|15|20|25> over it. */
	int32 Floor();
	int32 Setting();
	/** Off -> 25 -> 20 -> 15 -> 10 -> Off (the settings row), saved. */
	void Step();
	FString Name(int32 Floor);
	const TCHAR* Blurb(int32 Floor);
	/** Ambient pre-snap one-shots and the CPU quarterback's cadence (-TagNoPresnapLife: off). */
	bool PresnapLife();
	/** Whole units (after a punt, a turnover, a score) jog on and off as substitutes do (-TagNoUnitJog: placed as before). */
	bool UnitsJogOn();
	/** Substitutes that jog on / off in one change; past it the unit is placed (6 as before, 22 with UnitsJogOn). */
	int32 SubsJogLimit();
	/** The CPU offense's tempo, asked at the whistle (the game as it was before the play is applied, and the play's
	 *  result). Unset: Normal, and nothing changes. The clock-management work (P7a, Sim/) owns the policy; this is only
	 *  the mechanism's hook. A CPU-only game reads it too, but tempo is presentation and clock only: no sim draw moves. */
	extern std::function<ETagTempo(const tag::Game&, const tag::PlayResult&)> CpuTempo;
}

/** The director's pace state (AMatchDirector::Pace). */
struct FTagPaceState
{
	// ---- accelerated clock (one down): what is still to come off the play clock / game clock over the walk-up
	float PlayLeft = 0.f, GameLeft = 0.f, PlayRate = 0.f, GameRate = 0.f;
	float StartF = 40.f;          // the play clock this down started from (40, or 25 after an administrative stop)
	double WhistleClock = -1.0;   // the game clock at the whistle (Next; -1: not a human game's down)
	bool bOob = false;            // the last play went out of bounds
	bool bTempo = false;          // a hurry-up, no-huddle or spike this down (no acceleration)
	bool bChew = false;           // chew clock this down
	float AccelPlay = 0.f, AccelGame = 0.f; // what the accelerated clock took this down (logged at the snap)
	const char* Why = "";
	// ---- the beats (real seconds, TagClock::Now)
	double TWhistle = -1.0, TCall = -1.0, TPicked = -1.0, TSet = -1.0;
	float PlayAtCall = -1.f;
	int32 Snaps = 0;
	TArray<float> ToSnap[4], CallSecs, WalkSecs; // whistle to snap by pace (ETagPace), the call, the walk-up
	TArray<float> GameSecs;                      // game seconds between the plays with the clock running
	int32 AccelOn = 0;
	// ---- no-huddle / CPU tempo
	ETagTempo CpuTempo = ETagTempo::Normal;
	int32 QuickCalls = 0, QuickChanged = 0;
	bool bFlipLast = false;
	// ---- pre-snap life (one down)
	int32 LifeShots = 0;
	float LifeNextT = 0.f;
	bool bCadenceDone = false;
	const void* LastLifeMan = nullptr;
	TArray<const void*> LifeMen;  // (this snap's)
	int32 LifeSnaps = 0, LifeSnapsWith = 0, LifeTotal = 0;
	TMap<FString, int32> LifeCount;
	// ---- whole units on
	int32 UnitChanges = 0, UnitJoggers = 0, UnitPlaced = 0;
};
