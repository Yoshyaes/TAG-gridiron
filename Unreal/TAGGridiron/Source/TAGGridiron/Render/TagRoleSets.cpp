// Role locomotion sets (Render/TagRoleSets.h).
#include "Render/TagRoleSets.h"

#include "Render/TagMotionMatchInstance.h"
#include "Sim/Types.h"

#include "Misc/CommandLine.h"
#include "Misc/Parse.h"
#include "PoseSearch/PoseSearchDatabase.h"
#include "UObject/SoftObjectPath.h"

namespace
{
	const TCHAR* const kRoles[3] = {TEXT("Role_DB"), TEXT("Role_PassBlock"), TEXT("Role_Big")};

	/** The loaded set (rooted once found; null when not built or not loaded). */
	UPoseSearchDatabase* SetOf(int32 R, const FString& MMDir)
	{
		static UPoseSearchDatabase* Found[3] = {nullptr, nullptr, nullptr};
		static bool bLooked[3] = {false, false, false};
		if (!bLooked[R])
		{
			const FString Path = FString::Printf(TEXT("%sPSD_TAG_%s.PSD_TAG_%s"), *MMDir, kRoles[R], kRoles[R]);
			Found[R] = Cast<UPoseSearchDatabase>(FSoftObjectPath(Path).ResolveObject());
			if (Found[R]) Found[R]->AddToRoot();
			bLooked[R] = true;
			UE_LOG(LogTemp, Display, TEXT("TAG role set %s: %s"), kRoles[R], Found[R] ? TEXT("in") : TEXT("not built or not loaded - his general set alone"));
		}
		return Found[R];
	}
}

namespace TagRoleSets
{
	bool On()
	{
		static const bool b = FParse::Param(FCommandLine::Get(), TEXT("TagRoleSets")) || FParse::Param(FCommandLine::Get(), TEXT("TagSeams"));
		return b;
	}

	void AddNames(TArray<FString>& Names)
	{
		for (const TCHAR* N : kRoles) Names.Add(N);
	}

	void Apply(UTagMotionMatchInstance& M, const tag::Player* P, bool bOn, const FString& MMDir)
	{
		static const float MaxCost = [] { float V = 1.f; FParse::Value(FCommandLine::Get(), TEXT("TagRoleSetCost="), V); return V; }();
		TArray<UPoseSearchDatabase*, TInlineAllocator<2>> Want;
		if (bOn && P)
		{
			switch (P->pos)
			{
			case tag::Pos::CB: case tag::Pos::S: Want.Add(SetOf(0, MMDir)); break;
			case tag::Pos::OT: case tag::Pos::OG: case tag::Pos::C: Want.Add(SetOf(1, MMDir)); Want.Add(SetOf(2, MMDir)); break;
			case tag::Pos::DE: case tag::Pos::DT: Want.Add(SetOf(2, MMDir)); break;
			default: break;
			}
			Want.Remove(nullptr);
		}
		M.PriorityDatabases.Reset();
		M.PriorityDatabases.Append(Want);
		M.PriorityMaxCost = Want.Num() ? MaxCost : 0.f;
	}
}
