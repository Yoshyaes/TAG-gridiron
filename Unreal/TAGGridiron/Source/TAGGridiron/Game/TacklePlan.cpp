// The tackles as the sim commits them (Game/TacklePlan.h).
#include "Game/TacklePlan.h"

#include "Game/MatchDirector.h"
#include "Game/TagSeams.h"
#include "Render/Athlete.h"
#include "Render/Coords.h"
#include "Sim/Game.h"
#include "Sim/PlaySim.h"
#include "Sim/TackleCaps.h"
#include "Sim/TackleSet.h"

#include "Animation/AnimSequence.h"
#include "Components/SkeletalMeshComponent.h"
#include "Dom/JsonObject.h"
#include "Engine/World.h"
#include "HAL/PlatformMemory.h"
#include "Math/RandomStream.h"
#include "Misc/CommandLine.h"
#include "Misc/Parse.h"
#include "UObject/SoftObjectPath.h"
#include "UObject/StrongObjectPtr.h"

using namespace TagCoords;

// (-TagTackleCheck: Game/MatchDirector.cpp)
void TagTackleCheckStart(const TCHAR* Kind, AAthlete* Tk, AAthlete* Cr, AAthlete* As, UAnimationAsset* TClip, UAnimationAsset* CClip, UAnimationAsset* AClip,
	float Start, const tag::PlaySim* S, double Now);

namespace
{
	using tag::tkcap::Cap;
	using tag::tkcap::Man;
	using tag::tkcap::PathPt;
	using tag::tkcap::kCaps;
	using tag::tkcap::kNumCaps;
	using tag::tkcap::kPath;

	// ---- the sim's own numbers (Sim/Tackle.cpp: kept the same here, or the shown path is not the sim's)
	constexpr double kM2Yd = 1.0 / 0.9144;
	constexpr double kFixT = 0.25;       // s the sim takes a man's start off the capture's relation out over

	// ---- the plan's
	constexpr double kRunTk = 0.35;      // s of his part shown before the contact: the tackler
	constexpr double kRunCar = 0.2;      // ... the carrier (his stick, a CPU's line, until then)
	constexpr double kRunSack = 0.15;    // ... the quarterback on a sack (his state machine until then)
	constexpr double kRunAs = 0.3;       // ... the second man, before his hit
	constexpr double kRunPre = 0.6;      // ... at most, where the table has the asset's own lead-in (Man::pre0 / preN)
	constexpr double kSwitchEase = 0.15; // s a switch's residual (run-in to path, path to get-up) is eased out over
	constexpr double kStartEase = 0.25;  // s at least his body's offset off the plan at his start is eased out over
	constexpr double kGrace = 2.5 * tag::SIM_DT; // the sim's step that puts him on the path, and a frame
	constexpr float kResMax = 300.f;     // cm of residual eased at most (past it: logged, the rest is cut)
	constexpr double kResSpeed = 450.0;  // cm/s a residual is taken out at most (a man's run on top of the capture's)
	constexpr double kGuLead = 0.15;     // s of a get-up shown before its rise starts

	FVector Flat(const FVector& V) { return FVector(V.X, V.Y, 0.0); }
	float YawOf(const FVector& V) { return static_cast<float>(FMath::RadiansToDegrees(FMath::Atan2(V.Y, V.X))); }
	float DYaw(float From, float To) { return FMath::FindDeltaAngleDegrees(From, To); }
	FVector Rot(float Yaw, const FVector& V) { return FRotator(0.f, Yaw, 0.f).RotateVector(V); }

	// ---- the table
	const Man& ManOf(const Cap& C, int32 Role) { return Role == 0 ? C.c : Role == 1 ? C.t : C.a; }
	bool HasMan(const Man& M) { return M.asset && *M.asset && M.pathN > 0; }
	double PathEnd(const Man& M) { return M.pathN > 0 ? kPath[M.path0 + M.pathN - 1].t : 0.0; }
	/** His root s after the contact in the contact frame (m; deg, + left), between the 10 Hz samples: Tackle.cpp's pathAt. */
	void PathAt(const Man& M, double S, double& X, double& Y, double& F)
	{
		X = Y = F = 0.0;
		if (M.pathN <= 0) return;
		const PathPt* P = kPath + M.path0;
		if (S <= P[0].t) { X = P[0].x; Y = P[0].y; F = P[0].face; return; }
		for (int32 i = 1; i < M.pathN; ++i)
			if (S <= P[i].t)
			{
				const double A = (S - P[i - 1].t) / FMath::Max(1e-6, static_cast<double>(P[i].t - P[i - 1].t));
				X = P[i - 1].x + (P[i].x - P[i - 1].x) * A;
				Y = P[i - 1].y + (P[i].y - P[i - 1].y) * A;
				double Df = P[i].face - P[i - 1].face;
				while (Df > 180.0) Df -= 360.0;
				while (Df < -180.0) Df += 360.0;
				F = P[i - 1].face + Df * A;
				return;
			}
		const PathPt& L = P[M.pathN - 1];
		X = L.x; Y = L.y; F = L.face;
	}
	double PathFace(const Man& M, double S) { double X, Y, F; PathAt(M, S, X, Y, F); return F; }
	double Travel(const Man& M)
	{
		if (M.pathN <= 1) return 0.0;
		const PathPt& A = kPath[M.path0];
		const PathPt& B = kPath[M.path0 + M.pathN - 1];
		return FMath::Sqrt(FMath::Square(B.x - A.x) + FMath::Square(B.y - A.y));
	}
	const TCHAR* KindName(int32 K) { static const TCHAR* N[] = {TEXT("tackle"), TEXT("sack"), TEXT("whiff"), TEXT("broken"), TEXT("stumble"), TEXT("gang")}; return K >= 0 && K < 6 ? N[K] : TEXT("?"); }
	const TCHAR* FateName(int32 F) { static const TCHAR* N[] = {TEXT("off"), TEXT("down"), TEXT("whiff"), TEXT("broken"), TEXT("hit-throw")}; return F >= 0 && F < 5 ? N[F] : TEXT("?"); }
	const TCHAR* RoleName(int32 R) { return R == 0 ? TEXT("carrier") : R == 1 ? TEXT("tackler") : TEXT("second man"); }

	/** s after the contact on the committed man's part as s on the part shown (a stand-in's): its key times - the second
	 *  man's hit, going down, lying still, the end - put on the committed one's, linear between them. */
	double MapS(const Cap& Cw, const Man& W, const Cap& Cu, const Man& U, int32 Role, double S)
	{
		if (&W == &U) return S;
		double KW[5], KU[5];
		int32 N = 1;
		KW[0] = KU[0] = 0.0;
		auto Add = [&](double A, double B) { if (N < 5 && A > KW[N - 1] + 0.05 && B > KU[N - 1] + 0.05) { KW[N] = A; KU[N] = B; ++N; } };
		if (Role == 2 && Cw.aHit >= 0.f && Cu.aHit >= 0.f) Add(Cw.aHit, Cu.aHit);
		if (W.downT >= 0.f && U.downT >= 0.f) Add(W.downT, U.downT);
		if (W.lieT >= 0.f && U.lieT >= 0.f) Add(W.lieT, U.lieT);
		Add(W.len - W.start, U.len - U.start);
		if (S <= 0.0) return S;
		for (int32 i = 1; i < N; ++i)
			if (S <= KW[i]) return KU[i - 1] + (S - KW[i - 1]) * (KU[i] - KU[i - 1]) / (KW[i] - KW[i - 1]);
		return KU[N - 1] + (S - KW[N - 1]);
	}

	// ---- a capture's bones from its own data (as PassPlan's FClipGeo and the foresight lab read them)
	int32 BoneOf(const UAnimSequence* Seq, const TCHAR* Name)
	{
		const USkeleton* Sk = Seq ? Seq->GetSkeleton() : nullptr;
		return Sk ? Sk->GetReferenceSkeleton().FindBoneIndex(Name) : INDEX_NONE;
	}
	FTransform LocalOf(const UAnimSequence* Seq, int32 B, double T)
	{
		FTransform L = FTransform::Identity;
		Seq->GetBoneTransform(L, FSkeletonPoseBoneIndex(B), FAnimExtractContext(FMath::Clamp(T, 0.0, static_cast<double>(Seq->GetPlayLength())), false), false);
		return L;
	}
	FTransform RawCS(const UAnimSequence* Seq, int32 B, double T)
	{
		const FReferenceSkeleton& R = Seq->GetSkeleton()->GetReferenceSkeleton();
		FTransform X = FTransform::Identity;
		for (int32 i = B; i != INDEX_NONE; i = R.GetParentIndex(i)) X = X * LocalOf(Seq, i, T);
		return X;
	}
	FTransform RootLockOf(const UAnimSequence* Seq)
	{
		if (Seq->RootMotionRootLock == ERootMotionRootLock::AnimFirstFrame) return LocalOf(Seq, 0, 0.0);
		if (Seq->RootMotionRootLock == ERootMotionRootLock::Zero) return FTransform::Identity;
		const TArray<FTransform>& Ref = Seq->GetSkeleton()->GetReferenceSkeleton().GetRefBonePose();
		return Ref.Num() ? Ref[0] : FTransform::Identity;
	}
	/** A bone in component space as the root-locked pose draws it (cm, the asset's own scale). */
	FVector LockedCS(const UAnimSequence* Seq, int32 B, double T, const FTransform& Lock)
	{
		return (RawCS(Seq, B, T) * LocalOf(Seq, 0, T).Inverse() * Lock).GetLocation();
	}
	FTransform CrelOf(const AAthlete* A, bool bScaled)
	{
		const USkeletalMeshComponent* V = A ? A->Visible() : nullptr;
		FTransform C = V ? V->GetComponentTransform().GetRelativeTransform(A->GetActorTransform()) : FTransform::Identity;
		if (!bScaled) C.SetScale3D(FVector::OneVector);
		return C;
	}

	// ---- the library: a capture by its asset name, if it is in memory (the pack streams: PackFamily / PackTimed draws,
	// the pairs and gangs, under -TagPackMB), and asked for when it is not
	// the load order's floor (CaptureSetPaths): captures of each kind * 16 + sub in it, what every draw holds at the least
	TMap<int32, int32> GFloor;

	FString PackPathOf(const char* Asset)
	{
		static TMap<FString, FString> Paths;
		const FString Name = UTF8_TO_TCHAR(Asset);
		if (const FString* P = Paths.Find(Name)) return *P;
		const FAthleteAssets& AA = FAthleteAssets::Get();
		FString Cat;
		const TSharedPtr<FJsonObject>* E = AA.PackIndex.Find(Name);
		if (!(E && E->IsValid() && (*E)->TryGetStringField(TEXT("cat"), Cat))) Cat = TEXT("Tackles");
		return Paths.Add(Name, FString::Printf(TEXT("%s/Pack/%s/%s.%s"), *AA.AnimRoot, *Cat, *Name, *Name));
	}
	UAnimSequence* LoadedSeq(const char* Asset)
	{
		if (!Asset || !*Asset) return nullptr;
		UAnimSequence* S = Cast<UAnimSequence>(FSoftObjectPath(PackPathOf(Asset)).ResolveObject());
		// (one still coming in - asked for at a commit, a pack batch - is in memory before it is whole: not yet)
		if (S && (S->HasAnyFlags(RF_NeedLoad | RF_NeedPostLoad) || !S->HasAnyFlags(RF_LoadCompleted))) return nullptr;
		return S;
	}
	/** The nearest loaded capture to a committed part: the same kind (another only where the part does the same - down
	 *  with down, on his feet with on his feet), the same sub, how it goes down and lies, how far it travels, the speed
	 *  into it and (a tackler of a pair) the angle he comes from. -1: nothing loaded. */
	int32 StandIn(int32 CapW, int32 Role, int32& OutRole, UAnimSequence*& OutSeq, float& OutCost)
	{
		const Cap& Cw = kCaps[CapW];
		const Man& W = ManOf(Cw, Role);
		const bool bDownW = W.downT >= 0.f;
		struct FCand { float Cost; int32 Cap, Role; };
		TArray<FCand> Cands;
		for (int32 j = 0; j < kNumCaps; ++j)
		{
			if (j == CapW) continue;
			const Cap& Cj = kCaps[j];
			const int32 Roles[2] = {Role, Role == 2 ? 1 : -1}; // (a second man's part: another gang's, or a tackler's)
			for (const int32 R : Roles)
			{
				if (R < 0) continue;
				const Man& U = ManOf(Cj, R);
				if (!HasMan(U)) continue;
				const bool bDownU = U.downT >= 0.f;
				float Co = R != Role ? 2.f : 0.f;
				if (Cj.kind != Cw.kind)
				{
					if (bDownU != bDownW) continue;
					Co += 2.5f;
				}
				if (Cj.sub != Cw.sub) Co += 0.5f;
				if (bDownU != bDownW) Co += 4.f;
				else if (bDownW) Co += FMath::Abs(U.downT - W.downT) + 0.5f * FMath::Abs(U.lieT - W.lieT) + (U.faceUp != W.faceUp ? 1.f : 0.f);
				Co += 0.3f * static_cast<float>(FMath::Abs(Travel(U) - Travel(W)));
				Co += FMath::Abs(U.speed - W.speed) / 4.f;
				if (Role == 1 && Cw.nMen >= 2 && Cj.nMen >= 2) Co += FMath::Abs(DYaw(Cj.appAng, Cw.appAng)) / 90.f;
				Cands.Add({Co, j, R});
			}
		}
		Cands.Sort([](const FCand& A, const FCand& B) { return A.Cost < B.Cost; });
		// (the cheap part first: only the best are looked up in memory)
		for (int32 i = 0; i < Cands.Num() && i < 120; ++i)
			if (UAnimSequence* S = LoadedSeq(ManOf(kCaps[Cands[i].Cap], Cands[i].Role).asset))
			{
				OutRole = Cands[i].Role;
				OutSeq = S;
				OutCost = Cands[i].Cost;
				return Cands[i].Cap;
			}
		return -1;
	}

	// ---- the get-ups: where in its clip a get-up rises (its hips off their lying height, and through 0.85 m)
	struct FGuInfo
	{
		double Onset = -1.0, T85 = -1.0;
		TArray<float> Z; // its hips over the turf at 30 Hz (cm, the asset's own)
		/** The clip time on its rise (Onset .. T85) where the hips are at H: a man still kneeling from his capture starts it there. */
		double RiseAt(double H) const
		{
			for (int32 i = FMath::FloorToInt32(Onset * 30.0); i < Z.Num() && i / 30.0 < T85; ++i)
				if (Z[i] >= H) return i / 30.0;
			return Onset;
		}
	};
	bool GetUpInfo(const UAnimSequence* Seq, FGuInfo& Out)
	{
		static TMap<FString, FGuInfo> Cache;
		if (!Seq) return false;
		const FString Key = Seq->GetPathName();
		if (const FGuInfo* C = Cache.Find(Key)) { Out = *C; return Out.T85 > Out.Onset && Out.Onset >= 0.0; }
		FGuInfo I;
		const int32 Pel = BoneOf(Seq, TEXT("pelvis"));
		if (Pel != INDEX_NONE)
		{
			const FTransform Lock = RootLockOf(Seq);
			const double Len = Seq->GetPlayLength();
			const int32 N = FMath::Max(2, FMath::FloorToInt32(Len * 30.0) + 1);
			TArray<double> Z;
			Z.SetNum(N);
			for (int32 i = 0; i < N; ++i) Z[i] = LockedCS(Seq, Pel, FMath::Min(i / 30.0, Len), Lock).Z;
			// (a get-up starts down: hips under 45 cm; up once they pass 85 cm, as the sim's table measures it)
			int32 G85 = INDEX_NONE;
			if (Z[0] < 45.0)
				for (int32 i = 1; i < N; ++i) if (Z[i] > 85.0) { G85 = i; break; }
			if (G85 != INDEX_NONE)
			{
				double Zl = 1e9;
				for (int32 i = 0; i < G85; ++i) Zl = FMath::Min(Zl, Z[i]);
				int32 On = 0;
				for (int32 i = 0; i < G85; ++i) if (Z[i] <= Zl + 5.0) On = i;
				const double A = (85.0 - Z[G85 - 1]) / FMath::Max(1e-3, Z[G85] - Z[G85 - 1]);
				I.Onset = On / 30.0;
				for (const double Zi : Z) I.Z.Add(static_cast<float>(Zi));
				I.T85 = (G85 - 1 + FMath::Clamp(A, 0.0, 1.0)) / 30.0;
			}
		}
		Cache.Add(Key, I);
		Out = I;
		return I.T85 > I.Onset && I.Onset >= 0.0;
	}
	/** A get-up for how he lies whose rise is nearest the sim's (the pack's draw of the family, the keyed one too), in
	 *  turn among the near-equal ones. */
	UAnimSequence* PickGetUp(bool bFaceUp, double Rise, FGuInfo& Out)
	{
		const FAthleteAssets& AA = FAthleteAssets::Get();
		struct FC { UAnimSequence* S; FGuInfo I; double Off; };
		TArray<FC> C;
		auto Try = [&](UAnimationAsset* X)
		{
			FGuInfo I;
			if (UAnimSequence* S = Cast<UAnimSequence>(X); S && GetUpInfo(S, I)) C.Add({S, I, FMath::Abs((I.T85 - I.Onset) - Rise)});
		};
		for (const TObjectPtr<UAnimationAsset>& X : bFaceUp ? AA.PackGetUpsFaceUp : AA.PackGetUpsFaceDown) Try(X.Get());
		Try(bFaceUp ? AA.GetUpUp.Get() : AA.GetUpDown.Get());
		if (!C.Num()) return nullptr;
		C.Sort([](const FC& A, const FC& B) { return A.Off < B.Off; });
		int32 NGood = 1;
		while (NGood < C.Num() && NGood < 4 && C[NGood].Off < C[0].Off + 0.25) ++NGood;
		static int32 GSeq = 0;
		const FC& P = C[(GSeq++) % NGood];
		Out = P.I;
		return P.S;
	}

	TMap<const AMatchDirector*, TUniquePtr<FTacklePlan>> GPlans;
}

/** A capture in the actor's frame as the pin draws it: the pose root locked (no root motion is applied to the actor), and
 *  the root's own motion only where the plan reads it (a run-in's turn, a get-up's travel). */
struct FTacklePlan::FGeo
{
	const UAnimSequence* Seq = nullptr;
	FTransform Crel = FTransform::Identity, CrelFull = FTransform::Identity, Lock = FTransform::Identity;
	int32 Pel = INDEX_NONE, Head = INDEX_NONE, ThL = INDEX_NONE, ThR = INDEX_NONE;
	void Init(const UAnimSequence* S, const AAthlete* A)
	{
		Seq = S;
		Crel = CrelOf(A, false);
		CrelFull = CrelOf(A, true);
		Lock = S ? RootLockOf(S) : FTransform::Identity;
		Pel = BoneOf(S, TEXT("pelvis"));
		Head = BoneOf(S, TEXT("head"));
		ThL = BoneOf(S, TEXT("thigh_l"));
		ThR = BoneOf(S, TEXT("thigh_r"));
	}
	bool Ok() const { return Seq && Pel != INDEX_NONE; }
	double Len() const { return Seq ? Seq->GetPlayLength() : 0.0; }
	/** Held a frame short of the end (several captures' last frame snaps), as TickScene / TickFall do. */
	double Clamp(double C) const { return FMath::Clamp(C, 0.0, FMath::Max(0.0, Len() - 1.0 / 30.0)); }
	/** Where the capture's root takes the actor from its clip time 0 to C (TickScene's transform). */
	FTransform Actor(double C) const
	{
		const FTransform RM = Seq->ExtractRootMotionFromRange(0.0, Clamp(C), FAnimExtractContext(0.0, true));
		return Crel.Inverse() * RM * Crel;
	}
	float Yaw(double C) const { return static_cast<float>(Actor(C).Rotator().Yaw); }
	/** A bone in the actor's frame at clip time C (this man's mesh: its scale and its place in the actor). */
	FVector Local(int32 B, double C) const
	{
		if (!Seq || B == INDEX_NONE) return FVector::ZeroVector;
		return CrelFull.TransformPosition(LockedCS(Seq, B, Clamp(C), Lock));
	}
	/** The way his hips face at C against the actor (deg; from the thighs, as the table's up-legs). */
	float BodyYaw(double C) const
	{
		if (ThL == INDEX_NONE || ThR == INDEX_NONE) return 0.f;
		const FVector Rt = Flat(Local(ThR, C) - Local(ThL, C));
		return Rt.Size() > 1.0 ? YawOf(FVector(Rt.Y, -Rt.X, 0.0)) : 0.f;
	}
};

/** A committed tackle as the plan has read it (one per PlaySim::tks entry). */
struct FTacklePlan::FMeet
{
	int32 Commits = -1, Fate = -1, Clip = -1;
	const tag::Ent* By = nullptr;
	const tag::Ent* Car = nullptr;
	const tag::Ent* As = nullptr;
	double T = -1.0;
};

/** One man's part of a committed tackle. */
struct FTacklePlan::FMan
{
	int32 Meet = -1;            // PlaySim::tks index
	int32 Role = 0;             // 0 carrier, 1 tackler, 2 the second man
	int32 Num = -1;
	int32 Dir = 1;              // the play's direction (AMatchDirector::Dir when he was committed)
	const tag::Ent* E = nullptr;
	TWeakObjectPtr<AAthlete> A;
	int32 Cap = -1;             // the committed capture (kCaps)
	int32 UseCap = -1, UseRole = 0; // the capture shown (a stand-in's, until the committed one is in)
	TStrongObjectPtr<UAnimSequence> Seq;
	FGeo G;
	float K = 0.f;              // the actor's yaw less the capture's root heading (deg): the shown asset's own, constant
	double T0 = 0.0;            // the contact (sim s): his path's 0
	double HitS = 0.0;          // s after it his part goes on the path (the second man's hit)
	double MapT = 0.0, MapC = 0.0; // the run-in's clock: clip MapC at MapT, onto his key frame at T0 + HitS
	int32 Phase = 0;            // 0 waiting for his run-in, 1 run-in, 2 on the sim's path, 3 getting up, 4 let go
	bool bNow = false;          // pinned already (another part's run-in, re-committed): started at once, not let go between
	// on his path (Ent::cap*, read as the sim starts him: the sim stops at the whistle, the plan does not)
	bool bRead = false;
	tag::V2 O{0, 0}, Fix{0, 0};
	double H = 0.0, Hold = -1.0, DownUntil = -1.0;
	double FixT0 = 0.0;         // when the sim put him in it (Ent::capStart): capFix fades from here
	// his get-up (a GetUps capture: his part ends lying)
	TStrongObjectPtr<UAnimSequence> Gu;
	FGeo GuG;
	double GuT0 = -1.0, GuC0 = 0.0, GuRate = 1.0;
	FTransform GuX = FTransform::Identity;
	bool bGuTried = false;
	// eased out: where the body was against where the plan puts it (his start, a switch)
	FVector ResOff = FVector::ZeroVector;
	float ResYaw = 0.f;
	double ResT0 = 0.0, ResDur = kSwitchEase;
	float Z = 0.f;
	// the measure: the sim's pelvis as pinned last frame against the shown one
	FVector LastPelW = FVector::ZeroVector;
	bool bPelW = false;
	float GapMax = 0.f;
	double GapSum = 0.0;
	int32 GapN = 0;
};

namespace
{
	struct FPlace
	{
		FVector Loc = FVector::ZeroVector, PelW = FVector::ZeroVector;
		float Yaw = 0.f;
		double C = 0.0;
		bool bSimPel = false; // (the pelvis is the sim's: measured)
	};
	const Man& WOf(const FTacklePlan::FMan& M) { return ManOf(kCaps[M.Cap], M.Role); }
	const Man& UOf(const FTacklePlan::FMan& M) { return ManOf(kCaps[M.UseCap], M.UseRole); }
	/** The shown clip's time for s after the contact on the committed part. */
	double ClipAt(const FTacklePlan::FMan& M, double S)
	{
		return UOf(M).start + MapS(kCaps[M.Cap], WOf(M), kCaps[M.UseCap], UOf(M), M.Role, S);
	}
	/** The run-in's clip time at T: the clip from where it was started (or retimed) onto his key frame at T0 + HitS. */
	double RunClip(const FTacklePlan::FMan& M, double T)
	{
		const double Key = M.T0 + M.HitS, Ck = ClipAt(M, M.HitS);
		if (T >= Key) return Ck + (T - Key);
		const double Rate = Key - M.MapT > 1e-3 ? (Ck - M.MapC) / (Key - M.MapT) : 1.0;
		return M.MapC + (T - M.MapT) * Rate;
	}
	/** The actor that puts the shown pelvis at PelW, turned Yaw. */
	FVector ActorFor(const FTacklePlan::FGeo& G, double C, const FVector& PelW, float Yaw, float Z)
	{
		const FVector PL = G.Local(G.Pel, C);
		const FVector Off = Rot(Yaw, FVector(PL.X, PL.Y, 0.0));
		return FVector(PelW.X - Off.X, PelW.Y - Off.Y, Z);
	}
	/** On the sim's path at T: Tackle.cpp's stepCapture, to the bit (capO + R(capH) path(s) + capFix fading out over
	 *  kFixT s from his start, capStart; facing capH + its face), at the plan's clock rather than the sim's step. */
	void PlacePath(const FTacklePlan::FMan& M, int32 Dir, double T, FPlace& P)
	{
		const Man& W = WOf(M);
		const double S = T - M.T0;
		double X, Y, F;
		PathAt(W, FMath::Min(S, PathEnd(W)), X, Y, F);
		const double Fk = FMath::Max(0.0, 1.0 - (T - M.FixT0) / kFixT);
		const double Ch = FMath::Cos(M.H), Sh = FMath::Sin(M.H);
		const double Px = M.O.x + (X * Ch - Y * Sh) * kM2Yd + M.Fix.x * Fk;
		const double Py = M.O.y + (X * Sh + Y * Ch) * kM2Yd + M.Fix.y * Fk;
		P.PelW = ToWorld(Px, Py, Dir);
		P.C = ClipAt(M, S);
		P.Yaw = FaceToYaw(M.H + FMath::DegreesToRadians(F), Dir) + M.K;
		P.Loc = ActorFor(M.G, P.C, P.PelW, P.Yaw, M.Z);
		P.bSimPel = true;
	}
	/** The run-in at T: his pelvis on the sim's man (where the sim runs him: his plan to the capture's place, a carrier's
	 *  held line), the capture's pose on the run-in's clock, his root heading the capture's own way into the contact frame
	 *  the commit predicted (tkH) - its own turn before it. */
	void PlaceRun(const FTacklePlan::FMan& M, const tag::Ent* E, int32 Dir, double H, double Back, double T, FPlace& P)
	{
		P.PelW = ToWorld(E->pos.x - E->vel.x * Back, E->pos.y - E->vel.y * Back, Dir);
		P.C = RunClip(M, T);
		const double Ck = ClipAt(M, M.HitS);
		P.Yaw = FaceToYaw(H + FMath::DegreesToRadians(PathFace(WOf(M), M.HitS)), Dir) + M.K + (M.G.Yaw(P.C) - M.G.Yaw(Ck));
		P.Loc = ActorFor(M.G, P.C, P.PelW, P.Yaw, M.Z);
		P.bSimPel = false;
	}
	/** P5 entry by pose: MapC moved within the run-in (its rate 0.8-1.25 of the clock's, the key frame still on the sim's
	 *  contact) to the frame whose feet are nearest the body's, at a cost for the rate and the start's turn. */
	void EntryByPose(FTacklePlan::FMan& M, const AAthlete* A, float YawNom, double Lead)
	{
		const double Ck = ClipAt(M, M.HitS), Nom = M.MapC;
		const float Body = static_cast<float>(A->GetActorRotation().Yaw), GNom = M.G.Yaw(Nom);
		auto Extra = [&](double C)
		{
			const double R = (Ck - C) / Lead;
			const float Turn = FMath::Abs(DYaw(Body, YawNom + DYaw(GNom, M.G.Yaw(C)))) - FMath::Abs(DYaw(Body, YawNom));
			return static_cast<float>(4.0 * (R - 1.0) * (R - 1.0)) + Turn / 45.f;
		};
		float Was = 0.f, Now = 0.f;
		M.MapC = TagSeams::PickEntry(A, M.Seq.Get(), Nom, Ck - 1.25 * Lead, Ck - 0.8 * Lead, Extra, Was, Now);
		UE_LOG(LogTemp, Display, TEXT("TAG seam entry #%d %s k%d: %s from %.2f (the clock's %.2f), feet cost %.2f (%.2f)"), M.Num, RoleName(M.Role), M.Meet,
			*GetNameSafe(M.Seq.Get()), M.MapC, Nom, Now, Was);
	}
	/** The get-up at T: its own root from where it was put on the lying body (GuX). */
	void PlaceGetUp(const FTacklePlan::FMan& M, double T, FPlace& P)
	{
		P.C = M.GuC0 + FMath::Max(0.0, T - M.GuT0) * M.GuRate;
		const FTransform X = M.GuG.Actor(P.C) * M.GuX;
		P.Loc = FVector(X.GetLocation().X, X.GetLocation().Y, M.Z);
		P.Yaw = static_cast<float>(X.Rotator().Yaw);
		P.PelW = P.Loc + Rot(P.Yaw, Flat(M.GuG.Local(M.GuG.Pel, P.C)));
		P.bSimPel = false;
	}
	/** K by the thighs: the shown part's hips at his key frame face BodyRel off the contact frame's x (the table's own
	 *  definition: 0 for the carrier and a solo man, tYaw for a pair's tackler), its root heads face(s) there. */
	float ThighK(const FTacklePlan::FGeo& G, const Man& U, double SK, float BodyRel)
	{
		return static_cast<float>(FRotator::NormalizeAxis(PathFace(U, SK) - BodyRel - G.BodyYaw(U.start + SK)));
	}
	/** K by the path: the shown asset's own pelvis track over its first 1.5 s after the contact turned onto the table's
	 *  (the second man's - the table has no body facing for him - and a check on the thighs' for the others). */
	bool FitK(const FTacklePlan::FGeo& G, const Man& U, float& OutK, float& OutSpanCm)
	{
		OutSpanCm = 0.f;
		if (!G.Ok() || U.pathN < 3) return false;
		const PathPt* P = kPath + U.path0;
		TArray<FVector2D> Aa, Bb;
		TArray<double> Ya, Fa;
		for (int32 i = 0; i < U.pathN && P[i].t <= 1.5f; ++i)
		{
			const double C = U.start + P[i].t;
			if (C > G.Len()) break;
			const FTransform X = G.Actor(C);
			const FVector Pa = X.TransformPosition(G.Local(G.Pel, C));
			Aa.Add(FVector2D(Pa.X, Pa.Y));
			Bb.Add(FVector2D(P[i].x * 100.0, -P[i].y * 100.0)); // (the table's frame, y to his left, as Unreal's: y to his right)
			Ya.Add(X.Rotator().Yaw);
			Fa.Add(P[i].face);
		}
		if (Aa.Num() < 3) return false;
		FVector2D Ca(0, 0), Cb(0, 0);
		for (int32 i = 0; i < Aa.Num(); ++i) { Ca += Aa[i]; Cb += Bb[i]; }
		Ca /= Aa.Num();
		Cb /= Bb.Num();
		double Sd = 0.0, Sx = 0.0;
		for (int32 i = 0; i < Aa.Num(); ++i)
		{
			const FVector2D A = Aa[i] - Ca, B = Bb[i] - Cb;
			OutSpanCm = FMath::Max(OutSpanCm, static_cast<float>(B.Size()));
			Sd += A.X * B.X + A.Y * B.Y;
			Sx += A.X * B.Y - A.Y * B.X;
		}
		if (OutSpanCm < 20.f) return false;
		const double Th = FMath::RadiansToDegrees(FMath::Atan2(Sx, Sd));
		double Cx = 0.0, Cy = 0.0;
		for (int32 i = 0; i < Ya.Num(); ++i)
		{
			// (the root in the table's frame heads -face as Unreal turns: the actor's yaw there less it)
			const double Ki = FMath::DegreesToRadians(Th + Ya[i] + Fa[i]);
			Cx += FMath::Cos(Ki);
			Cy += FMath::Sin(Ki);
		}
		OutK = static_cast<float>(FMath::RadiansToDegrees(FMath::Atan2(Cy, Cx)));
		return true;
	}
}

FTacklePlan::FTacklePlan() = default;
FTacklePlan::~FTacklePlan() = default;

FTacklePlan& FTacklePlan::Of(const AMatchDirector* D)
{
	TUniquePtr<FTacklePlan>& P = GPlans.FindOrAdd(D);
	if (!P) P = MakeUnique<FTacklePlan>();
	return *P;
}

AAthlete* FTacklePlan::AthOf(AMatchDirector& D, const tag::Ent* E)
{
	return E && D.Game ? D.AthleteFor(E->p, E->side == tag::Side::Off ? D.Game->poss : tag::other(D.Game->poss)) : nullptr;
}

bool FTacklePlan::Owns(const tag::Ent* E) const
{
	return E && Men.ContainsByPredicate([E](const FMan& M) { return M.E == E && M.Phase < 4; });
}

bool FTacklePlan::Owns(const AAthlete* A) const
{
	return A && Men.ContainsByPredicate([A](const FMan& M) { return M.A.Get() == A && M.Phase >= 1 && M.Phase < 4; });
}

void FTacklePlan::Reset()
{
	if (Men.Num())
	{
		int32 NShown = 0, NStand = 0;
		for (FMan& M : Men)
		{
			if (M.Phase >= 1 && M.Phase < 4)
				if (AAthlete* A = M.A.Get(); A && A->IsPinned()) A->UnpinSim(false);
			NShown += M.Seq.IsValid() ? 1 : 0;
			NStand += M.Seq.IsValid() && (M.UseCap != M.Cap || M.UseRole != M.Role) ? 1 : 0;
		}
		PlayGaps.Sort();
		auto Pct = [this](double Q) { return PlayGaps.Num() ? PlayGaps[FMath::Min(PlayGaps.Num() - 1, FMath::RoundToInt32(Q * (PlayGaps.Num() - 1)))] : 0.f; };
		UE_LOG(LogTemp, Display, TEXT("TAG tkplan play: %d meetings, %d parts, %d shown (%d by a stand-in); shown pelvis off the sim's p50 %.1f p90 %.1f p99 %.1f max %.1f cm over %d man-frames"),
			Meets.Num(), Men.Num(), NShown, NStand, Pct(0.5), Pct(0.9), Pct(0.99), Pct(1.0), PlayGaps.Num());
	}
	Men.Reset();
	Meets.Reset();
	PlayGaps.Reset();
	Tr = -1.0;
	DeadT = DeadW = -1.0;
}

void FTacklePlan::CaptureSetPaths(int32 Seed, TArray<FSoftObjectPath>& Out, int32* OutFloorN)
{
	// the captures in the order of Sim/TackleSet.h (every sack, whiff and clean gang; then the tackles and broken tackles dealt
	// round by kind, sub, approach and speed, spread along the spot): each capture whole, every man of it
	// (and the stumbles the sim can commit, last, with them in play - Tune::stumbleP)
	const std::vector<int> Order = tag::tkcap::loadOrder(Seed + 300, tag::tune().stumbleP > 0);
	const int32 Floor = tag::tkcap::floorCount(Order);
	GFloor.Reset();
	for (int32 n = 0; n < Floor; ++n) ++GFloor.FindOrAdd(kCaps[Order[static_cast<size_t>(n)]].kind * 16 + kCaps[Order[static_cast<size_t>(n)]].sub);
	TSet<FString> Seen;
	auto Push = [&](const Man& M)
	{
		if (!HasMan(M)) return;
		const FString P = PackPathOf(M.asset);
		if (Seen.Contains(P)) return;
		Seen.Add(P);
		Out.Add(FSoftObjectPath(P));
	};
	for (int32 n = 0; n < static_cast<int32>(Order.size()); ++n)
	{
		if (n == Floor && OutFloorN) *OutFloorN = Out.Num();
		const Cap& C = kCaps[Order[static_cast<size_t>(n)]];
		Push(C.c);
		Push(C.t);
		Push(C.a);
	}
	if (OutFloorN && Floor >= static_cast<int32>(Order.size())) *OutFloorN = Out.Num();
}

void FTacklePlan::UpdateCaptureMask(bool bLog)
{
	std::vector<uint8_t> Mask(static_cast<size_t>(kNumCaps), 0);
	int32 In[6] = {0, 0, 0, 0, 0, 0}, All[6] = {0, 0, 0, 0, 0, 0};
	TMap<FString, bool> Known; // (an asset is in two or three captures: looked up once)
	auto Has = [&Known](const Man& M)
	{
		if (!HasMan(M)) return true;
		const FString N = UTF8_TO_TCHAR(M.asset);
		if (const bool* B = Known.Find(N)) return *B;
		// (held by the pack's roots: one only resident - another family's, the last draw's being released - goes at the next
		// collection, and the sim must not commit it)
		const UAnimSequence* S = LoadedSeq(M.asset);
		return Known.Add(N, S && S->IsRooted());
	};
	// (only the load order's captures: a gang whose men's paths jump is left out of it, and stays out though its men are in
	// memory for another capture)
	static TArray<bool> InOrder;
	if (InOrder.IsEmpty())
	{
		InOrder.Init(false, kNumCaps);
		for (const int I : tag::tkcap::loadOrder(0, tag::tune().stumbleP > 0)) InOrder[I] = true;
	}
	for (int32 i = 0; i < kNumCaps; ++i)
	{
		const Cap& C = kCaps[i];
		// (a stumble is the carrier's alone: no tackler in it)
		const bool bIn = InOrder[i] && (HasMan(C.t) || C.kind == tag::tkcap::Stumble) && Has(C.c) && Has(C.t) && Has(C.a);
		Mask[static_cast<size_t>(i)] = bIn ? 1 : 0;
		if (C.kind >= 0 && C.kind < 6) { ++All[C.kind]; In[C.kind] += bIn ? 1 : 0; }
	}
	tag::PlaySim::captureMask = MoveTemp(Mask);
	if (bLog)
	{
		const FPlatformMemoryStats Mem = FPlatformMemory::GetStats();
		UE_LOG(LogTemp, Display, TEXT("TAG tkplan captures loaded: tackles %d/%d, sacks %d/%d, whiffs %d/%d, broken %d/%d, gangs %d/%d (sim picks among them: tackle %d, sack %d, broken %d, gang %d; %.0f MB used)"),
			In[0], All[0], In[1], All[1], In[2], All[2], In[3], All[3], In[5], All[5], tag::PlaySim::capturesLoaded(tag::tkcap::Tackle), tag::PlaySim::capturesLoaded(tag::tkcap::Sack),
			tag::PlaySim::capturesLoaded(tag::tkcap::Broken), tag::PlaySim::capturesLoaded(tag::tkcap::Gang), Mem.UsedPhysical / (1024.0 * 1024.0));
		// the floor every draw holds (the load order's first share: every sack and whiff, two of every tackle / broken-tackle
		// bucket): a kind and sub under it is a draw memory stopped before its floor was in
		static const TCHAR* const KindName[6] = {TEXT("tackle"), TEXT("sack"), TEXT("whiff"), TEXT("broken"), TEXT("stumble"), TEXT("gang")};
		FString Short;
		for (const TPair<int32, int32>& KV : GFloor)
		{
			const int32 Have = tag::PlaySim::capturesLoaded(KV.Key / 16, KV.Key % 16);
			if (Have < KV.Value) Short += FString::Printf(TEXT(" %s sub %d %d of %d;"), KindName[FMath::Clamp(KV.Key / 16, 0, 5)], KV.Key % 16, Have, KV.Value);
		}
		if (!Short.IsEmpty()) UE_LOG(LogTemp, Display, TEXT("TAG tkplan captures below their floor:%s"), *Short);
	}
}

void FTacklePlan::LoadedShares(int32 OutIn[6], int32 OutAll[6], double OutMB[6])
{
	const std::vector<uint8_t>& M = tag::PlaySim::captureMask;
	for (int32 k = 0; k < 6; ++k) { OutIn[k] = OutAll[k] = 0; OutMB[k] = 0.0; }
	TSet<FString> Counted; // (a man in two captures counted once, in the first kind he is in)
	for (int32 i = 0; i < kNumCaps; ++i)
	{
		const Cap& C = kCaps[i];
		if (!tag::tkcap::capCommittable(C) || C.kind < 0 || C.kind >= 6) continue;
		++OutAll[C.kind];
		OutIn[C.kind] += M.empty() || (static_cast<size_t>(i) < M.size() && M[static_cast<size_t>(i)]) ? 1 : 0;
		for (const Man* Mn : {&C.c, &C.t, &C.a})
		{
			if (!HasMan(*Mn)) continue;
			const FString N = UTF8_TO_TCHAR(Mn->asset);
			if (Counted.Contains(N)) continue;
			const UAnimSequence* S = LoadedSeq(Mn->asset);
			if (!S || !S->IsRooted()) continue;
			Counted.Add(N);
			double B = S->GetApproxCompressedSize();
#if WITH_EDITOR
			B += S->GetApproxRawSize();
#endif
			OutMB[C.kind] += B / (1024.0 * 1024.0);
		}
	}
}

void FTacklePlan::Tick(AMatchDirector& D, float Dt, float Alpha)
{
	if (!D.Sim || !D.Game) return;
	const tag::PlaySim& S = *D.Sim;
	if (Serial != S.serial)
	{
		Reset();
		Serial = S.serial;
		UpdateCaptureMask(false); // (what is in memory for this play: a collected draw is gone from it)
	}
	if (S.tks.empty() && Men.IsEmpty()) return;
	// the clock: the sim's between its last two steps while it runs (the men are drawn there); from the whistle the sim no
	// longer steps, and the plan's runs on in world time (held by a hit-stop and a pause with the world)
	const double WorldNow = D.GetWorld() ? D.GetWorld()->GetTimeSeconds() : 0.0;
	double T;
	if (S.isLive())
	{
		T = S.t - (1.0 - FMath::Clamp(static_cast<double>(Alpha), 0.0, 1.0)) * tag::SIM_DT;
		DeadW = -1.0;
	}
	else
	{
		if (DeadW < 0.0)
		{
			DeadW = WorldNow;
			DeadT = Tr >= 0.0 ? Tr : S.t;
		}
		T = DeadT + (WorldNow - DeadW);
	}
	Tr = Tr < 0.0 ? T : FMath::Max(Tr, T);
	while (Meets.Num() < static_cast<int32>(S.tks.size())) Meets.AddDefaulted();
	for (int32 Ki = 0; Ki < static_cast<int32>(S.tks.size()); ++Ki) ReadMeet(D, Ki);
	for (int32 i = 0; i < Men.Num(); ++i) TickMan(D, Men[i], Alpha);
}

void FTacklePlan::ReadMeet(AMatchDirector& D, int32 Ki)
{
	const tag::PlaySim& S = *D.Sim;
	const tag::PlaySim::TackleCommit& k = S.tks[Ki];
	FMeet& Mt = Meets[Ki];
	const bool bChanged = Mt.Commits != k.tkCommits || Mt.Fate != k.tkFate || Mt.Clip != k.tkClip || Mt.By != k.tkBy || Mt.Car != k.tkCar || Mt.As != k.tkAssist ||
		FMath::Abs(Mt.T - k.tkT) > 1e-6;
	if (bChanged)
	{
		const bool bValid = k.tkClip >= 0 && k.tkClip < kNumCaps;
		UE_LOG(LogTemp, Display, TEXT("TAG tkplan commit k%d: #%d on #%d%s, fate %s, %s %s (sub %d), contact %.2f s out (commit %d, rev %d%s%s)%s%s%s"), Ki,
			k.tkBy && k.tkBy->p ? k.tkBy->p->number : -1, k.tkCar && k.tkCar->p ? k.tkCar->p->number : -1,
			k.tkAssist && k.tkAssist->p ? *FString::Printf(TEXT(" + #%d"), k.tkAssist->p->number) : TEXT(""), FateName(k.tkFate), bValid ? KindName(kCaps[k.tkClip].kind) : TEXT("-"),
			UTF8_TO_TCHAR(k.tkClipKey ? k.tkClipKey : ""), bValid ? kCaps[k.tkClip].sub : -1, k.tkT - Tr, k.tkCommits, k.tkRev, k.tkRev ? TEXT(": ") : TEXT(""),
			k.tkRev ? UTF8_TO_TCHAR(k.tkWhy.c_str()) : TEXT(""), k.tkSack ? TEXT(", sack") : TEXT(""), k.tkBig ? TEXT(", big hit") : TEXT(""), k.tkFumble ? TEXT(", fumble") : TEXT(""));
		Mt.Commits = k.tkCommits;
		Mt.Fate = k.tkFate;
		Mt.Clip = k.tkClip;
		Mt.By = k.tkBy;
		Mt.Car = k.tkCar;
		Mt.As = k.tkAssist;
		Mt.T = k.tkT;
	}
	if (k.tkFate == 0)
	{
		// called off (the ball gone, a man knocked off his line with no contact left, ...): his run-in is let go
		for (FMan& M : Men)
			if (M.Meet == Ki && M.Phase <= 1) Release(M, false, TEXT("called off"));
		return;
	}
	if (k.tkClip < 0 || k.tkClip >= kNumCaps) return;
	const Cap& C = kCaps[k.tkClip];
	// who plays a part: the carrier on a tackle, a sack, a hit as he throws and a broken tackle's own capture (a whiff is
	// the tackler's alone); the tackler always; the committed second man of a gang capture
	// (a stumble: the carrier on a capture of his own, PlaySim::TackleCommit::tkCarClip)
	const bool bStumble = k.tkFate == 3 && k.tkCarClip >= 0 && k.tkCarClip < kNumCaps;
	const bool bCar = bStumble ? HasMan(kCaps[k.tkCarClip].c) : (k.tkFate == 1 || k.tkFate == 4 || (k.tkFate == 3 && C.kind == tag::tkcap::Broken)) && HasMan(C.c);
	Want(D, Ki, 0, bCar ? k.tkCar : nullptr);
	Want(D, Ki, 1, HasMan(C.t) ? k.tkBy : nullptr);
	Want(D, Ki, 2, k.tkFate == 1 && k.tkAssist && C.aHit >= 0.f && HasMan(C.a) ? k.tkAssist : nullptr);
}

void FTacklePlan::Want(AMatchDirector& D, int32 Ki, int32 Role, const tag::Ent* E)
{
	const tag::PlaySim::TackleCommit& k = D.Sim->tks[Ki];
	// (his capture: the meeting's, or a stumble's carrier's own)
	const int32 Clip = Role == 0 && k.tkCarClip >= 0 && k.tkCarClip < kNumCaps ? k.tkCarClip : k.tkClip;
	bool bNow = false; // (he is shown on this meeting's run-in already: the new part starts at once, its pin crossfading)
	const int32 Mi = Men.FindLastByPredicate([Ki, Role](const FMan& M) { return M.Meet == Ki && M.Role == Role; });
	if (Mi != INDEX_NONE)
	{
		FMan& M = Men[Mi];
		if (M.E == E && M.Cap == Clip)
		{
			if (M.Phase >= 4) return; // (his part is over: let go, taken, or never shown)
			// the same man on the same capture, its contact on another step (a re-commit): what is left of the run-in is
			// played faster or slower onto it, its contact frame on the new step
			if (M.Phase <= 1 && FMath::Abs(M.T0 - k.tkT) > 1e-6)
			{
				if (M.Phase == 0) M.T0 = k.tkT;
				else
				{
					const double Cnow = RunClip(M, Tr);
					M.T0 = k.tkT;
					const double Left = M.T0 + M.HitS - Tr, Ck = ClipAt(M, M.HitS);
					const double Rate = Left > 1e-3 ? (Ck - Cnow) / Left : 99.0;
					M.MapT = Tr;
					if (Rate >= 0.5 && Rate <= 2.0) M.MapC = Cnow;
					else M.MapC = FMath::Max(0.0, Ck - FMath::Max(0.0, Left)); // (too far to play it out: the clip jumps)
					UE_LOG(LogTemp, Display, TEXT("TAG tkplan retime #%d %s k%d: contact %.2f s out, the run-in at %.2fx%s"), M.Num, RoleName(Role), Ki, Left, Rate,
						Rate >= 0.5 && Rate <= 2.0 ? TEXT("") : TEXT(" - out of range: the clip jumps"));
				}
			}
			return;
		}
		if (M.Phase >= 2 && M.Phase < 4) return; // (on his path: the contact has been and gone - the sim's capture has him)
		// another man, another capture (a re-commit before the contact): this part is let go - to his locomotion, or (the same
		// man) straight into the new capture from where his body is
		if (M.Phase < 4)
		{
			if (M.E == E && E && M.Phase == 1) { M.Phase = 4; bNow = true; }
			else Release(M, false, TEXT("re-committed: another man"));
		}
	}
	if (!E) return;
	for (FMan& O : Men)
		if (O.E == E && O.Meet != Ki && O.Phase < 4)
		{
			// (a man the sim commits again is in no capture: an older meeting's run-in or wait has lost him)
			if (O.Phase >= 2) { UE_LOG(LogTemp, Warning, TEXT("TAG tkplan #%d committed again (k%d) while on k%d's path: left on it"), O.Num, Ki, O.Meet); return; }
			bNow = bNow || O.Phase == 1;
			O.Phase = 4;
		}
	FMan& M = Men.AddDefaulted_GetRef();
	M.bNow = bNow;
	M.Meet = Ki;
	M.Role = Role;
	M.E = E;
	M.A = AthOf(D, E);
	M.Num = E->p ? E->p->number : -1;
	M.Dir = D.Dir;
	M.Cap = Clip;
	M.UseCap = Clip;
	M.UseRole = Role;
	M.T0 = k.tkT;
	M.HitS = Role == 2 ? FMath::Max(0.0, static_cast<double>(kCaps[k.tkClip].aHit)) : 0.0;
}

bool FTacklePlan::Choose(FMan& M, bool bAtContact)
{
	AAthlete* A = M.A.Get();
	const Cap& Cw = kCaps[M.Cap];
	const Man& W = ManOf(Cw, M.Role);
	UAnimSequence* Seq = LoadedSeq(W.asset);
	int32 UC = M.Cap, UR = M.Role;
	float Cost = 0.f;
	if (bAtContact)
	{
		// (a stand-in started the run-in: the committed capture, if it has come in since, takes over at the contact)
		if (!Seq) return false;
	}
	else if (!Seq)
	{
		UC = StandIn(M.Cap, M.Role, UR, Seq, Cost);
		if (UC < 0)
		{
			++MissCount;
			UE_LOG(LogTemp, Warning, TEXT("TAG tkplan none #%d %s: %s not loaded and no %s capture is (left to his locomotion)"), M.Num, RoleName(M.Role), UTF8_TO_TCHAR(W.asset), KindName(Cw.kind));
			return false;
		}
		++StandInCount;
	}
	FGeo G;
	G.Init(Seq, A);
	if (!G.Ok())
	{
		++MissCount;
		UE_LOG(LogTemp, Warning, TEXT("TAG tkplan none #%d %s: %s has no pelvis"), M.Num, RoleName(M.Role), *GetNameSafe(Seq));
		return false;
	}
	const Cap& Cu = kCaps[UC];
	const Man& U = ManOf(Cu, UR);
	// K: the asset's root against its body. Carrier, solo man and a pair's tackler by the thighs at the contact (the
	// table's own body facing); the second man by his path (the table has no facing for him) - or, short of a path to
	// fit, his hips taken to face the way his root heads at his hit
	const double SK = UR == 2 && Cu.aHit >= 0.f ? Cu.aHit : 0.0;
	const bool bThigh = UR != 2 && G.ThL != INDEX_NONE && G.ThR != INDEX_NONE;
	const float Kt = bThigh ? ThighK(G, U, SK, UR == 1 && Cu.nMen >= 2 ? Cu.tYaw : 0.f) : 0.f;
	float Kf = 0.f, Span = 0.f;
	const bool bFit = FitK(G, U, Kf, Span);
	// (the path's fit over its first 1.5 s where he travels 60 cm or more: the thighs at one frame read a hip turning through
	// the hit 12-18 deg off it on one part in 18 of the first game, tk5_7)
	float K = bFit && (Span >= 60.f || !bThigh) ? Kf : bThigh ? Kt : ThighK(G, U, SK, static_cast<float>(PathFace(U, SK)));
	if (bThigh && bFit && FMath::Abs(DYaw(Kt, Kf)) > 12.f)
		UE_LOG(LogTemp, Display, TEXT("TAG tkplan K #%d %s %s: thighs %.0f, path %.0f deg (%.0f cm of path) - the asset and the table disagree"), M.Num, RoleName(M.Role), *GetNameSafe(Seq), Kt, Kf, Span);
	M.Seq.Reset(Seq);
	M.UseCap = UC;
	M.UseRole = UR;
	M.G = G;
	M.K = K;
	if (bAtContact)
	{
		UE_LOG(LogTemp, Display, TEXT("TAG tkplan in at the contact #%d %s: %s (the stand-in let go)"), M.Num, RoleName(M.Role), UTF8_TO_TCHAR(W.asset));
	}
	else if (UC != M.Cap || UR != M.Role)
		UE_LOG(LogTemp, Display, TEXT("TAG tkplan stand-in #%d %s: %s %s not loaded, showing %s %s (%s, cost %.2f)"), M.Num, RoleName(M.Role), KindName(Cw.kind), UTF8_TO_TCHAR(W.asset),
			KindName(Cu.kind), UTF8_TO_TCHAR(U.asset), RoleName(UR), Cost);
	return true;
}

bool FTacklePlan::SetUpGetUp(AMatchDirector& D, FMan& M)
{
	M.bGuTried = true;
	AAthlete* A = M.A.Get();
	const Man& W = WOf(M);
	const Man& U = UOf(M);
	// how he lies as shown, and the sim's rise: the capture's own get-up time, or the pack's median one for how he lies
	const bool bFaceUp = (U.faceUp >= 0 ? U.faceUp : W.faceUp) == 1;
	const double Rise = W.upT > 0.f ? W.upT : (W.faceUp == 1 ? tag::tkcap::kGetUpFaceUp : tag::tkcap::kGetUpFaceDown);
	FGuInfo Gi;
	UAnimSequence* Gu = PickGetUp(bFaceUp, Rise, Gi);
	if (!A || !Gu)
	{
		UE_LOG(LogTemp, Display, TEXT("TAG tkplan get-up #%d: none loaded (%s) - up out of the lie at %.2f s"), M.Num, bFaceUp ? TEXT("face up") : TEXT("face down"), M.DownUntil - Tr);
		return false;
	}
	FGeo GG;
	GG.Init(Gu, A);
	if (!GG.Ok()) return false;
	M.Gu.Reset(Gu);
	M.GuG = GG;
	M.GuC0 = FMath::Max(0.0, Gi.Onset - kGuLead);
	M.GuRate = FMath::Clamp((Gi.T85 - Gi.Onset) / FMath::Max(0.2, Rise), 0.75, 1.35);
	// timed so his hips pass 0.85 m at downUntil, as the sim has him up (not before his part has him lying: then later)
	M.GuT0 = M.DownUntil - (Gi.T85 - M.GuC0) / M.GuRate;
	const double LieAt = M.T0 + (W.lieT >= 0.f ? W.lieT : PathEnd(W));
	const bool bLate = U.upT <= 0.f && M.GuT0 < LieAt - kGuLead;
	if (bLate) M.GuT0 = LieAt - kGuLead;
	// (a man his capture leaves kneeling - its own rise short of standing - is taken into the get-up where its hips are as
	// high as his: from the start it lay him back down on the turf, tk5a clip 18)
	double HipsAt = 0.0;
	for (int32 Pass = 0; Pass < 2; ++Pass)
	{
		HipsAt = LockedCS(M.G.Seq, M.G.Pel, M.G.Clamp(ClipAt(M, M.GuT0 - M.T0)), M.G.Lock).Z;
		const double Zon = Gi.Z.IsValidIndex(FMath::FloorToInt32(Gi.Onset * 30.0)) ? Gi.Z[FMath::FloorToInt32(Gi.Onset * 30.0)] : 0.0;
		if (HipsAt < Zon + 10.0) break;
		M.GuC0 = FMath::Min(Gi.RiseAt(HipsAt), Gi.T85 - 0.1);
		M.GuT0 = M.DownUntil - (Gi.T85 - M.GuC0) / M.GuRate;
	}
	// put on him as he lies then: its hips on his, his head the same way off them (a sitting body, with no head-to-hips line
	// on the turf: the actors' axes together, the keyed get-ups lie along theirs)
	FPlace L;
	PlacePath(M, M.Dir, M.GuT0, L);
	const FVector LieDir = Rot(L.Yaw, Flat(M.G.Local(M.G.Head, L.C) - M.G.Local(M.G.Pel, L.C)));
	const FTransform X0 = GG.Actor(M.GuC0);
	const FVector P0 = Flat(X0.TransformPosition(GG.Local(GG.Pel, M.GuC0)));
	const FVector D0 = Flat(X0.TransformVector(GG.Local(GG.Head, M.GuC0) - GG.Local(GG.Pel, M.GuC0)));
	const bool bLine = LieDir.Size() > 15.f && D0.Size() > 15.f;
	const float Ya = bLine ? YawOf(LieDir) - YawOf(D0) : L.Yaw - GG.Yaw(M.GuC0);
	const FVector Ta = Flat(L.PelW) - Rot(Ya, P0);
	M.GuX = FTransform(FRotator(0.f, Ya, 0.f), Ta);
	UE_LOG(LogTemp, Display, TEXT("TAG tkplan get-up #%d: %s (%s, rise %.2f s at %.2fx against the sim's %.2f s) from %.2f s, up at %.2f s, from his hips at %.0f cm (clip %.2f)%s"), M.Num, *Gu->GetName(),
		bFaceUp ? TEXT("face up") : TEXT("face down"), Gi.T85 - Gi.Onset, M.GuRate, Rise, M.GuT0 - Tr, M.DownUntil - Tr, HipsAt, M.GuC0,
		bLate ? TEXT(" - waits for him to lie still: up late") : TEXT(""));
	return true;
}

void FTacklePlan::Release(FMan& M, bool bPlayOn, const TCHAR* Why)
{
	if (M.Phase >= 4) return;
	const int32 Was = M.Phase;
	M.Phase = 4;
	if (Was >= 1)
		if (AAthlete* A = M.A.Get(); A && A->IsPinned()) A->UnpinSim(bPlayOn);
	UE_LOG(LogTemp, Display, TEXT("TAG tkplan let go #%d %s k%d: %s, %.2f s from the contact%s"), M.Num, RoleName(M.Role), M.Meet, Why, Tr - M.T0,
		M.GapN ? *FString::Printf(TEXT(", shown pelvis off the sim's mean %.1f max %.1f cm over %d frames"), M.GapSum / M.GapN, M.GapMax, M.GapN) : TEXT(""));
}

void FTacklePlan::TickMan(AMatchDirector& D, FMan& M, float Alpha)
{
	if (M.Phase >= 4) return;
	const tag::PlaySim& S = *D.Sim;
	if (M.Meet < 0 || M.Meet >= static_cast<int32>(S.tks.size()) || M.Cap < 0 || M.Cap >= kNumCaps) { M.Phase = 4; return; }
	const tag::PlaySim::TackleCommit& k = S.tks[M.Meet];
	AAthlete* A = M.A.Get();
	const tag::Ent* E = M.E;
	if (!A || !E) { M.Phase = 4; return; }
	if (M.Phase >= 1 && !A->IsPinned())
	{
		// (taken off it: a help-up, a scene, the next play's reset)
		M.Phase = 4;
		UE_LOG(LogTemp, Display, TEXT("TAG tkplan taken #%d %s k%d: off his pin %.2f s from the contact"), M.Num, RoleName(M.Role), M.Meet, Tr - M.T0);
		return;
	}
	const int32 Dir = M.Dir; // (the play's: the director's turns at the whistle of a kick or a change of possession)
	const double Key = M.T0 + M.HitS;
	const double Back = S.isLive() ? (1.0 - FMath::Clamp(static_cast<double>(Alpha), 0.0, 1.0)) * tag::SIM_DT : 0.0;
	// the frame's pin, with what is left of the residual eased out on top
	auto Apply = [&](const FPlace& P, UAnimSequence* Clip, const FGeo& G, uint8 PinState, bool bSnapshot = false)
	{
		const double We = M.ResDur > 1e-4 ? 1.0 - FMath::SmoothStep(0.0, M.ResDur, Tr - M.ResT0) : 0.0;
		const FVector Loc = P.Loc + M.ResOff * We;
		const float Yaw = P.Yaw + M.ResYaw * static_cast<float>(We);
		A->PinSim(Clip, static_cast<float>(G.Clamp(P.C)), Loc, Yaw, PinState, bSnapshot);
		M.LastPelW = P.PelW + M.ResOff * We;
		M.bPelW = P.bSimPel;
	};
	// a switch (his start, run-in to path, path to get-up): where he was shown carries over, eased out
	auto Switch = [&](const FVector& FromLoc, float FromYaw, const FPlace& To, double Dur, const TCHAR* What)
	{
		FVector Off = Flat(FromLoc - To.Loc);
		if (Off.Size() > kResMax)
		{
			UE_LOG(LogTemp, Display, TEXT("TAG tkplan switch #%d %s (%s): %.0f cm off, %.0f eased"), M.Num, RoleName(M.Role), What, Off.Size(), kResMax);
			Off = Off.GetClampedToMaxSize(kResMax);
		}
		// (what the last switch had still to ease out keeps its pace: a man started late is switched onto the path in the
		// same frame, and his start's offset would otherwise go in the 0.15 s of a contact switch)
		const double Left = M.ResT0 + M.ResDur - Tr;
		M.ResOff = Off;
		M.ResYaw = DYaw(To.Yaw, FromYaw);
		M.ResT0 = Tr;
		// (and a turn at no more than a man turns: 400 deg/s - a quarterback facing downfield put on a sack capture's facing
		// 100-160 deg off it went round in a quarter second, tk5_7)
		// (and a body far off his place - a quarterback's footwork 1.5-2 m off the sim's, tk5b clip 48: cut at 90 cm it jumped 1.5 m -
		// taken out at no more than a man's run)
		M.ResDur = FMath::Max3(kSwitchEase, FMath::Max3(Dur, FMath::Abs(M.ResYaw) / 400.0, Off.Size() / kResSpeed), Left);
	};
	auto Shown = [&](FVector& Loc, float& Yaw, const FPlace& P)
	{
		const double We = M.ResDur > 1e-4 ? 1.0 - FMath::SmoothStep(0.0, M.ResDur, Tr - M.ResT0) : 0.0;
		Loc = P.Loc + M.ResOff * We;
		Yaw = P.Yaw + M.ResYaw * static_cast<float>(We);
	};

	if (M.Phase == 0)
	{
		// his run-in: a short stretch of his part before his contact frame (none for a quarterback whose throw may still be
		// coming out - a hit as he throws starts at the contact; a man a human drives only from the freeze)
		const Man& W = WOf(M);
		double Run = M.Role == 1 ? kRunTk : M.Role == 2 ? kRunAs
			: (k.tkFate == 4 || (k.tkSack && S.pendingThrow)) ? 0.0 : k.tkSack ? kRunSack : kRunCar;
		// (a part the table gives a lead-in (Man::pre0 / preN: the asset's frames before its contact - the sacks' 0.4 s, the
		// gangs' 0.27 s) runs in on all of it, up to kRunPre: the capture's own approach in, not a quarter second's ease)
		if (Run > 0.0 && W.preN > 0) Run = FMath::Max(Run, FMath::Min(kRunPre, static_cast<double>(-kPath[W.pre0].t) + M.HitS));
		Run = FMath::Min(Run, static_cast<double>(W.start) + M.HitS);
		double Start = Key - Run;
		if (E->userControlled) Start = FMath::Max(Start, k.tkFreezeT);
		// (a man securing his catch is his catch capture's until the sim has it secured - Ent::secureT, the sim's contact no
		// sooner: the tackle capture took his body on the catch's own frame before, his hands off the ball)
		if (M.Role == 0 && E->secureT > 0.0) Start = FMath::Max(Start, E->secureT);
		if (!M.bNow && Tr < Start - 1e-9) return;
		// (a hit as he throws: his throw has him through its release and a beat past it - Render/AthleteQB.cpp, the one
		// owner of the quarterback until then, the release on the ball - and this from there, on the sim's path)
		if (M.Role == 0 && S.passThrown && S.lastThrow && A->QBThrowHolds(Tr, S.lastThrow->at)) return;
		if (A->IsHidden() || !Choose(M, false))
		{
			M.Phase = 4;
			if (M.bNow && A->IsPinned()) A->UnpinSim(false); // (the part he was shown on is gone with nothing to take over)
			return;
		}
		M.MapT = Tr;
		M.MapC = FMath::Max(0.0, ClipAt(M, M.HitS) - FMath::Max(0.0, Key - Tr));
		M.Z = static_cast<float>(A->GetActorLocation().Z);
		FPlace P;
		PlaceRun(M, E, Dir, k.tkH, Back, Tr, P);
		// (P5, -TagEntryPose: the run-in entered at the frame nearest the stride his body is in - Game/TagSeams.h)
		if (TagSeams::EntryPose() && Key - Tr > 0.1) EntryByPose(M, A, P.Yaw, Key - Tr);
		PlaceRun(M, E, Dir, k.tkH, Back, Tr, P);
		// (his body off the plan - the follower's lag, his facing - eased out by his key frame, over a quarter second at least)
		M.ResDur = 0.0;
		Switch(A->GetActorLocation(), static_cast<float>(A->GetActorRotation().Yaw), P, FMath::Max(kStartEase, Key - Tr), TEXT("start"));
		M.Phase = 1;
		UE_LOG(LogTemp, Display, TEXT("TAG tkplan start #%d %s k%d: %s from %.2f (his key frame %.2f, %.2f s to it), body %.0f cm %.0f deg off the plan, K %.0f deg%s"), M.Num,
			RoleName(M.Role), M.Meet, *GetNameSafe(M.Seq.Get()), M.MapC, ClipAt(M, M.HitS), Key - Tr, M.ResOff.Size(), M.ResYaw, M.K, E->userControlled ? TEXT(" (user)") : TEXT(""));
	}

	// (the sim keeps a sack's quarterback in his throw past the contact while it is pending - up to 0.35 s, s5b batch - and
	// puts him on the capture's path once it is called off: held on the sim's man from his key frame on, not handed back)
	const bool bSackThrowHeld = M.Role == 0 && k.tkSack && S.pendingThrow && !M.bRead;
	if (M.Phase == 1 && bSackThrowHeld && Tr < Key - 1e-9)
	{
		// (a sack's quarterback on its run-in starts his throw: the hit may yet come as he throws - the throw is his state
		// machine's again, and the capture waits for the contact. Only before the contact: from his key frame on, handed
		// back and started again every frame, his throw's body drifted up to 1.9 m off the sim's man while the start's ease
		// chased it - 317 of the batch's 379 starts more than 90 cm off the plan, and its 178 cm worst pelvis frame)
		A->UnpinSim(false);
		M.Phase = 0;
		M.bNow = false;
		UE_LOG(LogTemp, Display, TEXT("TAG tkplan #%d k%d: his throw starts in the run-in - back to it, the capture at the contact"), M.Num, M.Meet);
		return;
	}
	if (M.Phase == 1)
	{
		// the sim has put him on his path: where (Ent::cap*) - kept, the sim stops at the whistle and the plan does not
		if (!M.bRead && S.isLive() && E->capIdx == M.Cap && E->capRole == M.Role && FMath::Abs(E->capT0 - M.T0) < 1e-6)
		{
			M.bRead = true;
			M.O = E->capO;
			M.H = E->capH;
			M.Fix = E->capFix;
			M.FixT0 = E->capStart;
			M.Hold = E->capHold;
			M.DownUntil = E->downUntil;
		}
		if (M.bRead && Tr >= Key - 1e-9)
		{
			FPlace From, To;
			PlaceRun(M, E, Dir, k.tkH, Back, Tr, From);
			FVector FromLoc;
			float FromYaw;
			Shown(FromLoc, FromYaw, From);
			// (the committed capture in by now, where a stand-in started: it takes over here, its pin crossfading)
			if (M.UseCap != M.Cap || M.UseRole != M.Role) Choose(M, true);
			PlacePath(M, Dir, Tr, To);
			Switch(FromLoc, FromYaw, To, kSwitchEase, TEXT("contact"));
			M.Phase = 2;
			UE_LOG(LogTemp, Display, TEXT("TAG tkplan contact #%d %s k%d: on the sim's path, the run-in %.0f cm %.0f deg off it (fix %.0f cm)%s%s"), M.Num, RoleName(M.Role), M.Meet,
				M.ResOff.Size(), M.ResYaw, FMath::Sqrt(M.Fix.x * M.Fix.x + M.Fix.y * M.Fix.y) * YD,
				M.DownUntil >= 0.0 ? *FString::Printf(TEXT(", down until %.2f s"), M.DownUntil - M.T0) : TEXT(""),
				M.Hold >= 0.0 ? *FString::Printf(TEXT(", on his feet: let go at %.2f s"), M.Hold) : TEXT(""));
			if (M.Role == 0)
			{
				// (-TagTackleCheck: the carrier's capture against the sim's ball holder, and the tackler's)
				const FMan* Tk = Men.FindByPredicate([&M](const FMan& O) { return O.Meet == M.Meet && O.Role == 1 && O.Seq.IsValid(); });
				const FMan* As = Men.FindByPredicate([&M](const FMan& O) { return O.Meet == M.Meet && O.Role == 2 && O.Seq.IsValid(); });
				if (Tk && Tk->A.IsValid())
					TagTackleCheckStart(KindName(kCaps[M.Cap].kind), Tk->A.Get(), A, As ? As->A.Get() : nullptr, Tk->Seq.Get(), M.Seq.Get(), As ? As->Seq.Get() : nullptr,
						static_cast<float>(UOf(M).start), &S, D.GetWorld() ? D.GetWorld()->GetTimeSeconds() : 0.0);
			}
		}
		else if (Tr > Key + kGrace && !bSackThrowHeld)
		{
			// (his contact went by with no capture: the fate changed at the contact - the ball gone - or the sim did not start
			// his part, the second man already down): his part plays on as his one-shot, on his feet
			Release(M, true, TEXT("the sim did not put him on its path"));
			return;
		}
		else
		{
			FPlace P;
			PlaceRun(M, E, Dir, k.tkH, Back, Tr, P);
			Apply(P, M.Seq.Get(), M.G, 0);
			return;
		}
	}

	if (M.Phase == 2)
	{
		// (the measure: the shown pelvis, as last frame's pose has it, against the sim's pelvis pinned then)
		if (M.bPelW)
		{
			const float Gap = static_cast<float>(FVector::Dist2D(A->PelvisAt(), M.LastPelW));
			M.GapMax = FMath::Max(M.GapMax, Gap);
			M.GapSum += Gap;
			++M.GapN;
			PlayGaps.Add(Gap);
		}
		const double Sx = Tr - M.T0;
		const double Step = 1.5 * tag::SIM_DT;
		// let go: on his feet at capHold; up at downUntil (the sim drops him on its own step, up to one ahead of the clock)
		if (M.Hold >= 0.0 && Sx >= M.Hold - 1e-9) { Release(M, true, TEXT("on his feet: his capture lets him go")); return; }
		if (M.DownUntil >= 0.0 && Tr >= M.DownUntil - 1e-9) { Release(M, true, TEXT("up")); return; }
		if (S.isLive() && E->capIdx != M.Cap && !(M.DownUntil >= 0.0 && Tr >= M.DownUntil - Step) && !(M.Hold >= 0.0 && Sx >= M.Hold - Step))
		{
			Release(M, true, TEXT("the sim let him go"));
			return;
		}
		// lying: his part ends down - a GetUps capture for how he lies, set up a little ahead
		const Man& U = UOf(M);
		// (or one whose own rise leaves him short of standing at downUntil: hips under 75 cm then - the table's upT runs to his
		// highest hips when they never pass 85 cm)
		if (M.DownUntil >= 0.0 && !M.bGuTried && Tr >= M.DownUntil - 3.0)
		{
			const bool bOwnUp = U.upT > 0.f && LockedCS(M.G.Seq, M.G.Pel, M.G.Clamp(ClipAt(M, M.DownUntil - M.T0)), M.G.Lock).Z >= 75.0;
			if (bOwnUp) M.bGuTried = true;
			else SetUpGetUp(D, M);
		}
		if (M.Gu.IsValid() && Tr >= M.GuT0 - 1e-9)
		{
			FPlace From, To;
			PlacePath(M, Dir, Tr, From);
			FVector FromLoc;
			float FromYaw;
			Shown(FromLoc, FromYaw, From);
			PlaceGetUp(M, Tr, To);
			// (no residual: the get-up is laid on him as he lies - its hips on his, his head its way - and the pose shown is taken
			// into its frame as it is, AAthlete::PinSim's snapshot; an eased turn swung the lying body round on the turf)
			M.ResOff = FVector::ZeroVector;
			M.ResYaw = 0.f;
			M.ResDur = 0.0;
			M.Phase = 3;
			Apply(To, M.Gu.Get(), M.GuG, 2, true);
			return;
		}
		FPlace P;
		PlacePath(M, Dir, Tr, P);
		Apply(P, M.Seq.Get(), M.G, M.DownUntil >= 0.0 ? 1 : 0);
		return;
	}

	if (M.Phase == 3)
	{
		if (Tr >= M.DownUntil - 1e-9) { Release(M, true, TEXT("up")); return; }
		FPlace P;
		PlaceGetUp(M, Tr, P);
		Apply(P, M.Gu.Get(), M.GuG, 2);
	}
}
