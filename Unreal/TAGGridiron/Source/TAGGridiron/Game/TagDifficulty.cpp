// Settings > Difficulty (Game/TagDifficulty.h).
#include "Game/TagDifficulty.h"
#include "Game/TagStore.h"

#include "Misc/CommandLine.h"
#include "Misc/ConfigCacheIni.h"
#include "Misc/Parse.h"

namespace
{
	const TCHAR* const kDiffSection = TEXT("TAG.Settings");
	const TCHAR* const kDiffKey = TEXT("Difficulty");
	tag::Skill GDiff = tag::Skill::Pro;
	bool bDiffRead = false;

	/** -TagDifficulty=rookie|pro|allpro|legend|0-3 (-1: not given). */
	int32 DiffFlag()
	{
		static const int32 V = []
		{
			FString S;
			if (!FParse::Value(FCommandLine::Get(), TEXT("TagDifficulty="), S)) return -1;
			S.ReplaceInline(TEXT("-"), TEXT(""));
			if (S.Equals(TEXT("rookie"), ESearchCase::IgnoreCase)) return 0;
			if (S.Equals(TEXT("pro"), ESearchCase::IgnoreCase)) return 1;
			if (S.Equals(TEXT("allpro"), ESearchCase::IgnoreCase)) return 2;
			if (S.Equals(TEXT("legend"), ESearchCase::IgnoreCase)) return 3;
			return S.IsNumeric() ? FMath::Clamp(FCString::Atoi(*S), 0, 3) : -1;
		}();
		return V;
	}

	tag::Skill DiffSaved()
	{
		if (!bDiffRead && GConfig)
		{
			bDiffRead = true;
			int32 V = static_cast<int32>(tag::Skill::Pro);
			TagStore::GetInt(kDiffSection, kDiffKey, V);
			GDiff = tag::skillFromInt(V);
		}
		return GDiff;
	}
}

tag::Skill TagDifficulty::Current()
{
	return DiffFlag() >= 0 ? tag::skillFromInt(DiffFlag()) : DiffSaved();
}

void TagDifficulty::Step()
{
	GDiff = tag::skillFromInt((static_cast<int32>(DiffSaved()) + 1) % tag::kSkillN);
	if (GConfig && !FParse::Param(FCommandLine::Get(), TEXT("TagMenuAudio"))) // (the scripted walk through the menus keeps nothing)
	{
		TagStore::SetInt(kDiffSection, kDiffKey, static_cast<int32>(GDiff));
		TagStore::Flush();
	}
	UE_LOG(LogTemp, Display, TEXT("TAG difficulty set: %s"), Name(GDiff));
}

const TCHAR* TagDifficulty::Name(tag::Skill S)
{
	switch (S)
	{
	case tag::Skill::Rookie: return TEXT("Rookie");
	case tag::Skill::AllPro: return TEXT("All-Pro");
	case tag::Skill::Legend: return TEXT("Legend");
	default: return TEXT("Pro");
	}
}

FString TagDifficulty::Blurb(tag::Skill S)
{
	return UTF8_TO_TCHAR(tag::skillBlurb(S));
}
