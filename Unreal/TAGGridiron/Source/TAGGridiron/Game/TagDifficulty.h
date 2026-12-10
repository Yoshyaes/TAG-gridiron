// Settings > Difficulty: the skill level (Sim/Difficulty.h has what each level does). It never changes a rating; it
// changes only the CPU's play calling and in-game adaptation, the CPU quarterback's read speed, and how long the player
// has to act before a tackle is settled. Pro (the default) is the game as it was. Kept in TAG.ini [TAG.Settings]
// Difficulty (0 Rookie, 1 Pro, 2 All-Pro, 3 Legend); -TagDifficulty=rookie|pro|allpro|legend (or 0-3) overrides it.
#pragma once

#include "CoreMinimal.h"
#include "Sim/Difficulty.h"

namespace TagDifficulty
{
	/** The level in force: -TagDifficulty= if given, else the saved one (Pro until one is picked). */
	tag::Skill Current();
	/** Rookie -> Pro -> All-Pro -> Legend -> Rookie (the settings row), saved. */
	void Step();
	const TCHAR* Name(tag::Skill S);
	/** The settings row's line: what the level changes. */
	FString Blurb(tag::Skill S);
}
