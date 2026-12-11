// The seams between locomotion and the plans' captures (Game/TagSeams.h).
#include "Game/TagSeams.h"

#include "Render/Athlete.h"

#include "Animation/AnimSequence.h"
#include "Components/SkeletalMeshComponent.h"
#include "Misc/CommandLine.h"
#include "Misc/Parse.h"

namespace
{
	constexpr float kSideCm = 20.f;   // a foot this far off sideways (cm) costs 1
	constexpr float kUpCm = 8.f;      // ... this far off in height
	constexpr float kMinGain = 0.25f; // an entry off the clock's own only for this much better
	constexpr double kStep = 1.0 / 30.0;

	bool Flag(const TCHAR* Name)
	{
		return FParse::Param(FCommandLine::Get(), Name) || FParse::Param(FCommandLine::Get(), TEXT("TagSeams"));
	}
	/** Feet from the pelvis in the frame of the hips (the thighs' line: x the way they face). */
	bool HipFrame(const FVector& Pel, const FVector& ThL, const FVector& ThR, const FVector& FL, const FVector& FR, TagSeams::FFeet& Out)
	{
		FVector Rt = ThR - ThL;
		Rt.Z = 0.0;
		if (Rt.Size() < 1.0) return false;
		const float Yaw = static_cast<float>(FMath::RadiansToDegrees(FMath::Atan2(-Rt.X, Rt.Y)));
		const FRotator Inv(0.f, -Yaw, 0.f);
		Out.L = Inv.RotateVector(FL - Pel);
		Out.R = Inv.RotateVector(FR - Pel);
		Out.bOk = true;
		return true;
	}
	/** A bone in the capture's component space at T (its own scale). */
	FVector ClipCS(const UAnimSequence* Seq, int32 B, double T)
	{
		const FReferenceSkeleton& R = Seq->GetSkeleton()->GetReferenceSkeleton();
		const FAnimExtractContext Ctx(FMath::Clamp(T, 0.0, static_cast<double>(Seq->GetPlayLength())), false);
		FTransform X = FTransform::Identity;
		for (int32 i = B; i != INDEX_NONE; i = R.GetParentIndex(i))
		{
			FTransform L = FTransform::Identity;
			Seq->GetBoneTransform(L, FSkeletonPoseBoneIndex(i), Ctx, false);
			X = X * L;
		}
		return X.GetLocation();
	}
	struct FBones
	{
		int32 Pel = INDEX_NONE, ThL = INDEX_NONE, ThR = INDEX_NONE, FL = INDEX_NONE, FR = INDEX_NONE, Head = INDEX_NONE;
		bool Ok() const { return Pel != INDEX_NONE && ThL != INDEX_NONE && ThR != INDEX_NONE && FL != INDEX_NONE && FR != INDEX_NONE; }
	};
	FBones BonesOf(const UAnimSequence* Seq)
	{
		FBones B;
		const USkeleton* Sk = Seq ? Seq->GetSkeleton() : nullptr;
		if (!Sk) return B;
		const FReferenceSkeleton& R = Sk->GetReferenceSkeleton();
		B.Pel = R.FindBoneIndex(TEXT("pelvis"));
		B.ThL = R.FindBoneIndex(TEXT("thigh_l"));
		B.ThR = R.FindBoneIndex(TEXT("thigh_r"));
		B.FL = R.FindBoneIndex(TEXT("foot_l"));
		B.FR = R.FindBoneIndex(TEXT("foot_r"));
		B.Head = R.FindBoneIndex(TEXT("head"));
		return B;
	}
}

namespace TagSeams
{
	bool EntryPose() { static const bool b = Flag(TEXT("TagEntryPose")); return b; }
	bool MatchedHandBack() { static const bool b = Flag(TEXT("TagMatchedHandBack")); return b; }

	bool ShownFeet(const AAthlete* A, FFeet& Out)
	{
		Out = FFeet();
		const USkeletalMeshComponent* V = A ? A->Visible() : nullptr;
		if (!V) return false;
		for (const TCHAR* N : {TEXT("pelvis"), TEXT("thigh_l"), TEXT("thigh_r"), TEXT("foot_l"), TEXT("foot_r")})
			if (V->GetBoneIndex(N) == INDEX_NONE) return false;
		return HipFrame(V->GetBoneLocation(TEXT("pelvis")), V->GetBoneLocation(TEXT("thigh_l")), V->GetBoneLocation(TEXT("thigh_r")),
			V->GetBoneLocation(TEXT("foot_l")), V->GetBoneLocation(TEXT("foot_r")), Out);
	}

	bool ClipFeet(const UAnimSequence* Seq, double C, float Scale, FFeet& Out)
	{
		Out = FFeet();
		const FBones B = BonesOf(Seq);
		if (!B.Ok()) return false;
		const float S = Scale > 0.f ? Scale : 1.f;
		return HipFrame(ClipCS(Seq, B.Pel, C) * S, ClipCS(Seq, B.ThL, C) * S, ClipCS(Seq, B.ThR, C) * S, ClipCS(Seq, B.FL, C) * S, ClipCS(Seq, B.FR, C) * S, Out);
	}

	float FeetCost(const FFeet& A, const FFeet& B)
	{
		if (!A.bOk || !B.bOk) return 0.f;
		auto One = [](const FVector& P, const FVector& Q)
		{
			const FVector D = P - Q;
			return static_cast<float>((D.X * D.X + D.Y * D.Y) / (kSideCm * kSideCm) + D.Z * D.Z / (kUpCm * kUpCm));
		};
		return FMath::Sqrt(One(A.L, B.L) + One(A.R, B.R));
	}

	double PickEntry(const AAthlete* A, const UAnimSequence* Seq, double Nominal, double Lo, double Hi, TFunctionRef<float(double)> Extra,
		float& OutCostNominal, float& OutCost)
	{
		OutCostNominal = OutCost = 0.f;
		FFeet Body;
		if (!Seq || !ShownFeet(A, Body)) return Nominal;
		const USkeletalMeshComponent* V = A->Visible();
		const float Scale = V ? static_cast<float>(V->GetComponentScale().Z) : 1.f;
		auto CostAt = [&](double C)
		{
			FFeet F;
			return ClipFeet(Seq, C, Scale, F) ? FeetCost(Body, F) + Extra(C) : 1e9f;
		};
		OutCostNominal = OutCost = CostAt(Nominal);
		double Best = Nominal;
		float BestCost = OutCostNominal;
		Lo = FMath::Max(0.0, Lo);
		Hi = FMath::Min(Hi, static_cast<double>(Seq->GetPlayLength()));
		for (double C = Lo; C <= Hi + 1e-6; C += kStep)
		{
			const float Co = CostAt(C);
			if (Co < BestCost) { BestCost = Co; Best = C; }
		}
		if (BestCost > OutCostNominal - kMinGain) return Nominal;
		OutCost = BestCost;
		return Best;
	}

	double PickHandBack(const UAnimSequence* Seq, double From, double To, float WantSpeed, float& OutCostFrom, float& OutCost)
	{
		OutCostFrom = OutCost = 0.f;
		const FBones B = BonesOf(Seq);
		if (!B.Ok() || B.Head == INDEX_NONE) return From;
		To = FMath::Min(To, static_cast<double>(Seq->GetPlayLength()) - kStep);
		// a stride's frame: a foot on the turf under the hips (its height over the root's, how far it is along them), the
		// trunk upright, the capture's root at the sim's man's speed
		auto CostAt = [&](double C)
		{
			const FVector Pel = ClipCS(Seq, B.Pel, C), Head = ClipCS(Seq, B.Head, C), Root = ClipCS(Seq, 0, C);
			float Foot = 1e9f;
			for (const int32 F : {B.FL, B.FR})
			{
				const FVector P = ClipCS(Seq, F, C);
				Foot = FMath::Min(Foot, static_cast<float>(FMath::Max(0.0, P.Z - Root.Z - 8.0) / 4.0 + FVector::Dist2D(P, Pel) / 25.0));
			}
			const FVector Up = (Head - Pel).GetSafeNormal();
			const float Tilt = FMath::RadiansToDegrees(FMath::Acos(FMath::Clamp(static_cast<float>(Up.Z), -1.f, 1.f)));
			const FVector Root2 = ClipCS(Seq, 0, FMath::Min(C + kStep, static_cast<double>(Seq->GetPlayLength())));
			const float Sp = static_cast<float>(FVector::Dist2D(Root2, Root) / kStep);
			return Foot + FMath::Max(0.f, Tilt - 10.f) / 20.f + FMath::Abs(Sp - WantSpeed) / 150.f;
		};
		OutCostFrom = OutCost = CostAt(From);
		double Best = From;
		for (double C = From + kStep; C <= To + 1e-6; C += kStep)
		{
			const float Co = CostAt(C);
			if (Co < OutCost) { OutCost = Co; Best = C; }
		}
		if (OutCost > OutCostFrom - kMinGain) { OutCost = OutCostFrom; return From; }
		return Best;
	}
}
