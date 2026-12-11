// The blocks as the sim commits them (Game/BlockPlan.h).
#include "Game/BlockPlan.h"

// (compiled only with step 6's sim in the tree - Sim/BlockCaps.h comes with PlaySim::bks: until it is merged this file is
// empty, so a build of the tree without it is not broken by it; nothing calls the plan before the merge)
#if __has_include("Sim/BlockCaps.h")

#include "Game/MatchDirector.h"
#include "Game/PassPlan.h"
#include "Game/TacklePlan.h"
#include "Game/TagClock.h"
#include "Render/Athlete.h"
#include "Render/Coords.h"
#include "Sim/BlockCaps.h"
#include "Sim/Game.h"
#include "Sim/PlaySim.h"
#include "Sim/TackleCaps.h"

#include "Animation/AnimSequence.h"
#include "Components/SkeletalMeshComponent.h"
#include "Dom/JsonObject.h"
#include "Engine/AssetManager.h"
#include "Engine/StreamableManager.h"
#include "Engine/World.h"
#include "Misc/CommandLine.h"
#include "Misc/Parse.h"
#include "UObject/SoftObjectPath.h"
#include "UObject/StrongObjectPtr.h"

using namespace TagCoords;

// (a named namespace and names of its own: a unity build puts this file beside Game/TacklePlan.cpp, whose anonymous
// namespace has helpers of the same shape - PathAt, kM2Yd, Cap, Man - visible through the whole blob)
namespace TagBlockPlan
{
	using BkCap = tag::bkcap::Cap;
	using BkMan = tag::bkcap::Man;
	using BkPathPt = tag::bkcap::PathPt;

	// ---- the sim's own numbers (Sim/Block.cpp: kept the same here, or the shown path is not the sim's)
	constexpr double kBkM2Yd = 1.0 / 0.9144;
	constexpr double kBkFixT = 0.25;        // s the sim takes a man's start off the capture's relation out over
	constexpr double kBkPancakeStun = 2.4;  // s a pancaked man is down from the moment (PlaySim::doPancake)

	// ---- the plan's
	constexpr double kBkStartEase = 0.2;    // s at least a man's body off his part at its start is eased out over
	constexpr double kBkSwitchEase = 0.15;  // s a switch's residual is eased out over at least
	constexpr float kBkResMax = 300.f;      // cm of residual eased at most (past it: logged, the rest is cut)
	constexpr double kBkResSpeed = 450.0;   // cm/s a residual is taken out at most
	constexpr double kBkGuLead = 0.15;      // s of a get-up shown before its rise starts
	constexpr float kBkCarryMax = 60.f;     // cm a carried man's shown pelvis may be off the sim's (3 frames running) before he is let go
	constexpr double kBkCarryTravel = 0.5;  // m a shown-only part may travel over its span and still be carried (pinned)
	constexpr double kBkOpenMax = 1.0;      // s of an opening shown at most (then the rep's own)
	constexpr double kBkStonedTail = 0.6;   // s of a stoned capture shown past its moment
	constexpr float kBkPileStill = 45.f;    // cm/s: a pile faster than this is no place for a capture that stays put (its walk has him)
	constexpr uint8 kBkPinUp = 3;           // PinSim state: on his feet in a block (AAthlete: IsDown() false - see the API notes)

	enum : uint8 { kShowNone = 0, kShowPath = 1, kShowCarry = 2, kShowOneShot = 3 };

	FVector BkFlat(const FVector& V) { return FVector(V.X, V.Y, 0.0); }
	float BkYawOf(const FVector& V) { return static_cast<float>(FMath::RadiansToDegrees(FMath::Atan2(V.Y, V.X))); }
	float BkDYaw(float From, float To) { return FMath::FindDeltaAngleDegrees(From, To); }
	FVector BkRot(float Yaw, const FVector& V) { return FRotator(0.f, Yaw, 0.f).RotateVector(V); }
	tag::V2 BkRotV(const tag::V2& V, double H) { const double C = FMath::Cos(H), S = FMath::Sin(H); return tag::V2{V.x * C - V.y * S, V.x * S + V.y * C}; }

	// ---- the table
	const BkMan& BkManOf(const BkCap& C, int32 Role) { return Role == 0 ? C.b : C.d; }
	bool BkHasMan(const BkMan& M) { return M.asset && *M.asset && M.pathN > 0; }
	double BkPathEnd(const BkMan& M) { return M.pathN > 0 ? tag::bkcap::kPath[M.path0 + M.pathN - 1].t : 0.0; }
	/** His root s after the contact in the capture's frame (m; deg, + left), between the 10 Hz samples: Block.cpp's pathAt. */
	void BkPathAt(const BkMan& M, double S, double& X, double& Y, double& F)
	{
		X = Y = F = 0.0;
		if (M.pathN <= 0) return;
		const BkPathPt* P = tag::bkcap::kPath + M.path0;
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
		const BkPathPt& L = P[M.pathN - 1];
		X = L.x; Y = L.y; F = L.face;
	}
	double BkPathFace(const BkMan& M, double S) { double X, Y, F; BkPathAt(M, S, X, Y, F); return F; }
	tag::V2 BkPathYd(const BkMan& M, double S) { double X, Y, F; BkPathAt(M, S, X, Y, F); return tag::V2{X * kBkM2Yd, Y * kBkM2Yd}; }
	/** How far his path goes from where it is at S0 over [S0, S1] (m). */
	double BkTravel(const BkMan& M, double S0, double S1)
	{
		double X0, Y0, F0;
		BkPathAt(M, S0, X0, Y0, F0);
		double Most = 0.0;
		for (double S = S0; S <= S1 + 1e-6; S += 0.1)
		{
			double X, Y, F;
			BkPathAt(M, FMath::Min(S, S1), X, Y, F);
			Most = FMath::Max(Most, FMath::Sqrt(FMath::Square(X - X0) + FMath::Square(Y - Y0)));
		}
		return Most;
	}
	const TCHAR* BkSceneName(int32 S) { static const TCHAR* N[] = {TEXT("?"), TEXT("win"), TEXT("stoned"), TEXT("pancake"), TEXT("run shed"), TEXT("opening"), TEXT("drive")}; return S >= 0 && S <= 6 ? N[S] : TEXT("?"); }
	const TCHAR* BkRoleName(int32 R) { return R == 0 ? TEXT("blocker") : TEXT("defender"); }
	const TCHAR* BkShowName(uint8 S) { static const TCHAR* N[] = {TEXT("-"), TEXT("path"), TEXT("carry"), TEXT("one-shot")}; return S < 4 ? N[S] : TEXT("?"); }

	/** s after the contact on the committed man's part as s on the part shown (a stand-in's): its moment and its end put on
	 *  the committed one's, linear between them. */
	double BkMapS(const BkCap& Cw, const BkMan& W, const BkCap& Cu, const BkMan& U, double S)
	{
		if (&W == &U) return S;
		double KW[3], KU[3];
		int32 N = 1;
		KW[0] = KU[0] = 0.0;
		auto Add = [&](double A, double B) { if (N < 3 && A > KW[N - 1] + 0.05 && B > KU[N - 1] + 0.05) { KW[N] = A; KU[N] = B; ++N; } };
		Add(Cw.evT, Cu.evT);
		Add(W.len - W.start, U.len - U.start);
		if (S <= 0.0) return S;
		for (int32 i = 1; i < N; ++i)
			if (S <= KW[i]) return KU[i - 1] + (S - KW[i - 1]) * (KU[i] - KU[i - 1]) / (KW[i] - KW[i - 1]);
		return KU[N - 1] + (S - KW[N - 1]);
	}

	// ---- a capture's bones from its own data (as Game/TacklePlan.cpp's FGeo reads them)
	int32 BkBoneOf(const UAnimSequence* Seq, const TCHAR* Name)
	{
		const USkeleton* Sk = Seq ? Seq->GetSkeleton() : nullptr;
		return Sk ? Sk->GetReferenceSkeleton().FindBoneIndex(Name) : INDEX_NONE;
	}
	FTransform BkLocalOf(const UAnimSequence* Seq, int32 B, double T)
	{
		FTransform L = FTransform::Identity;
		Seq->GetBoneTransform(L, FSkeletonPoseBoneIndex(B), FAnimExtractContext(FMath::Clamp(T, 0.0, static_cast<double>(Seq->GetPlayLength())), false), false);
		return L;
	}
	FTransform BkRawCS(const UAnimSequence* Seq, int32 B, double T)
	{
		const FReferenceSkeleton& R = Seq->GetSkeleton()->GetReferenceSkeleton();
		FTransform X = FTransform::Identity;
		for (int32 i = B; i != INDEX_NONE; i = R.GetParentIndex(i)) X = X * BkLocalOf(Seq, i, T);
		return X;
	}
	FTransform BkRootLockOf(const UAnimSequence* Seq)
	{
		if (Seq->RootMotionRootLock == ERootMotionRootLock::AnimFirstFrame) return BkLocalOf(Seq, 0, 0.0);
		if (Seq->RootMotionRootLock == ERootMotionRootLock::Zero) return FTransform::Identity;
		const TArray<FTransform>& Ref = Seq->GetSkeleton()->GetReferenceSkeleton().GetRefBonePose();
		return Ref.Num() ? Ref[0] : FTransform::Identity;
	}
	/** A bone in component space as the root-locked pose draws it (cm, the asset's own scale). */
	FVector BkLockedCS(const UAnimSequence* Seq, int32 B, double T, const FTransform& Lock)
	{
		return (BkRawCS(Seq, B, T) * BkLocalOf(Seq, 0, T).Inverse() * Lock).GetLocation();
	}
	FTransform BkCrelOf(const AAthlete* A, bool bScaled)
	{
		const USkeletalMeshComponent* V = A ? A->Visible() : nullptr;
		FTransform C = V ? V->GetComponentTransform().GetRelativeTransform(A->GetActorTransform()) : FTransform::Identity;
		if (!bScaled) C.SetScale3D(FVector::OneVector);
		return C;
	}

	/** A capture in the actor's frame as the pin draws it: the pose root locked (no root motion is applied to the actor). */
	struct FBkGeo
	{
		const UAnimSequence* Seq = nullptr;
		FTransform Crel = FTransform::Identity, CrelFull = FTransform::Identity, Lock = FTransform::Identity;
		int32 Pel = INDEX_NONE, Head = INDEX_NONE, ThL = INDEX_NONE, ThR = INDEX_NONE, Neck = INDEX_NONE, UaL = INDEX_NONE, UaR = INDEX_NONE;
		void Init(const UAnimSequence* S, const AAthlete* A)
		{
			Seq = S;
			Crel = BkCrelOf(A, false);
			CrelFull = BkCrelOf(A, true);
			Lock = S ? BkRootLockOf(S) : FTransform::Identity;
			Pel = BkBoneOf(S, TEXT("pelvis"));
			Head = BkBoneOf(S, TEXT("head"));
			ThL = BkBoneOf(S, TEXT("thigh_l"));
			ThR = BkBoneOf(S, TEXT("thigh_r"));
			Neck = BkBoneOf(S, TEXT("neck_01"));
			UaL = BkBoneOf(S, TEXT("upperarm_l"));
			UaR = BkBoneOf(S, TEXT("upperarm_r"));
		}
		bool Ok() const { return Seq && Pel != INDEX_NONE; }
		double Len() const { return Seq ? Seq->GetPlayLength() : 0.0; }
		/** Held a frame short of the end (several captures' last frame snaps). */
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
			return CrelFull.TransformPosition(BkLockedCS(Seq, B, Clamp(C), Lock));
		}
		/** The way his hips face at C against the actor (deg; from the thighs, as the table's up-legs). */
		float BodyYaw(double C) const
		{
			if (ThL == INDEX_NONE || ThR == INDEX_NONE) return 0.f;
			const FVector Rt = BkFlat(Local(ThR, C) - Local(ThL, C));
			return Rt.Size() > 1.0 ? BkYawOf(FVector(Rt.Y, -Rt.X, 0.0)) : 0.f;
		}
		/** Lying on his back at C (AAthlete::StartGetUp's test: chest up), from the shown pose's own bones. */
		bool FaceUp(double C) const
		{
			if (Neck == INDEX_NONE || UaL == INDEX_NONE || UaR == INDEX_NONE) return true;
			const FVector U = (Local(Neck, C) - Local(Pel, C)).GetSafeNormal();
			const FVector L = (Local(UaL, C) - Local(UaR, C)).GetSafeNormal();
			return FVector::CrossProduct(U, L).Z >= 0.0;
		}
	};

	/** K by the thighs: the part's hips at s SK face BodyRel off the frame's x (the table's own: the defender's facing at the
	 *  contact is its x, BodyRel 0), its root heads face(SK) there. */
	float BkThighK(const FBkGeo& G, const BkMan& U, double SK, float BodyRel)
	{
		return static_cast<float>(FRotator::NormalizeAxis(BkPathFace(U, SK) - BodyRel - G.BodyYaw(U.start + SK)));
	}
	/** K by the path: the asset's own pelvis track over its first 1.5 s after the contact turned onto the table's (TacklePlan's
	 *  FitK). False under 20 cm of path. */
	bool BkFitK(const FBkGeo& G, const BkMan& U, float& OutK, float& OutSpanCm)
	{
		OutSpanCm = 0.f;
		if (!G.Ok() || U.pathN < 3) return false;
		const BkPathPt* P = tag::bkcap::kPath + U.path0;
		TArray<FVector2D> Aa, Bb;
		TArray<double> Ya, Fa;
		for (int32 i = 0; i < U.pathN && P[i].t <= 1.5f; ++i)
		{
			const double C = U.start + P[i].t;
			if (C > G.Len()) break;
			const FTransform X = G.Actor(C);
			const FVector Pa = X.TransformPosition(G.Local(G.Pel, C));
			Aa.Add(FVector2D(Pa.X, Pa.Y));
			Bb.Add(FVector2D(P[i].x * 100.0, -P[i].y * 100.0)); // (the table's frame, y to his left; Unreal's y to his right)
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
			const double Ki = FMath::DegreesToRadians(Th + Ya[i] + Fa[i]);
			Cx += FMath::Cos(Ki);
			Cy += FMath::Sin(Ki);
		}
		OutK = static_cast<float>(FMath::RadiansToDegrees(FMath::Atan2(Cy, Cx)));
		return true;
	}

	/** K by the feet: the turn of the pose against its path under which the foot it stands on stays put - placed as the pin
	 *  places it (pelvis on the path, the root turned the path's way plus K), the planted foot's travel over the part summed for
	 *  each K and the least taken. The thighs and the path fit can only tell the pose's turn where the pelvis travels; a pair
	 *  that sways on the spot needs the feet. False where the part has too little pelvis motion for the feet to choose (OutSpread: the cost's spread, cm). */
	bool BkFootK(const FBkGeo& G, const BkMan& U, float& OutK, float& OutBest, float& OutSpread)
	{
		const int32 FL = BkBoneOf(G.Seq, TEXT("ball_l")), FR = BkBoneOf(G.Seq, TEXT("ball_r"));
		if (!G.Ok() || FL == INDEX_NONE || FR == INDEX_NONE || U.pathN < 3) return false;
		const double SEnd = FMath::Min(BkPathEnd(U), G.Len() - U.start - 1.0 / 30.0);
		struct FS { FVector2D Pel, F[2]; float Z[2]; double Px, Py, Face; };
		TArray<FS> Ss;
		for (double S = 0.0; S <= SEnd; S += 1.0 / 15.0)
		{
			const double C = U.start + S;
			FS X;
			const FVector P = G.Local(G.Pel, C), A = G.Local(FL, C), B = G.Local(FR, C);
			X.Pel = FVector2D(P.X, P.Y);
			X.F[0] = FVector2D(A.X - P.X, A.Y - P.Y);
			X.F[1] = FVector2D(B.X - P.X, B.Y - P.Y);
			X.Z[0] = static_cast<float>(A.Z);
			X.Z[1] = static_cast<float>(B.Z);
			double Xm, Ym, Fd;
			BkPathAt(U, S, Xm, Ym, Fd);
			// (the world the pin draws in, the play going +x: the table's y is his left, Unreal's y his right; the root's yaw -face)
			X.Px = Xm * 100.0;
			X.Py = -Ym * 100.0;
			X.Face = -Fd;
			Ss.Add(X);
		}
		if (Ss.Num() < 6) return false;
		float ZMin = 1e9f;
		for (const FS& X : Ss) ZMin = FMath::Min(ZMin, FMath::Min(X.Z[0], X.Z[1]));
		auto Cost = [&](double K)
		{
			double Sum = 0.0;
			for (int32 i = 1; i < Ss.Num(); ++i)
			{
				const FS& A = Ss[i - 1];
				const FS& B = Ss[i];
				// (the foot he stands on: the lower one, and on the turf both samples)
				const int32 f = B.Z[0] <= B.Z[1] ? 0 : 1;
				if (A.Z[f] > ZMin + 8.f || B.Z[f] > ZMin + 8.f) continue;
				auto W = [K](const FS& X, int32 F)
				{
					const double Yr = FMath::DegreesToRadians(X.Face + K), C = FMath::Cos(Yr), S = FMath::Sin(Yr);
					return FVector2D(X.Px + C * X.F[F].X - S * X.F[F].Y, X.Py + S * X.F[F].X + C * X.F[F].Y);
				};
				Sum += FVector2D::Distance(W(A, f), W(B, f));
			}
			return Sum;
		};
		double BestK = 0.0, Best = 1e18, Worst = 0.0;
		for (int32 k = -180; k < 180; k += 5)
		{
			const double C = Cost(k);
			Worst = FMath::Max(Worst, C);
			if (C < Best) { Best = C; BestK = k; }
		}
		for (double k = BestK - 5.0; k <= BestK + 5.0; k += 1.0)
		{
			const double C = Cost(k);
			if (C < Best) { Best = C; BestK = k; }
		}
		OutK = static_cast<float>(FRotator::NormalizeAxis(BestK));
		OutBest = static_cast<float>(Best);
		OutSpread = static_cast<float>(Worst - Best);
		return OutSpread > 30.f;
	}

	// ---- the library: a block capture by its asset name (Pack/<cat>/<asset>; a mirrored copy <asset>_MIR sits beside its
	// original, in the pack index as itself once imported)
	FString BkPackPathOf(const char* Asset)
	{
		static TMap<FString, FString> Paths;
		const FString Name = UTF8_TO_TCHAR(Asset);
		if (const FString* P = Paths.Find(Name)) return *P;
		const FAthleteAssets& AA = FAthleteAssets::Get();
		FString Cat;
		const TSharedPtr<FJsonObject>* E = AA.PackIndex.Find(Name);
		if (!(E && E->IsValid() && (*E)->TryGetStringField(TEXT("cat"), Cat)))
		{
			const TSharedPtr<FJsonObject>* O = Name.EndsWith(TEXT("_MIR")) ? AA.PackIndex.Find(Name.LeftChop(4)) : nullptr;
			if (!(O && O->IsValid() && (*O)->TryGetStringField(TEXT("cat"), Cat))) Cat = TEXT("Blocking");
		}
		return Paths.Add(Name, FString::Printf(TEXT("%s/Pack/%s/%s.%s"), *AA.AnimRoot, *Cat, *Name, *Name));
	}
	UAnimSequence* BkLoadedSeq(const char* Asset)
	{
		if (!Asset || !*Asset) return nullptr;
		UAnimSequence* S = Cast<UAnimSequence>(FSoftObjectPath(BkPackPathOf(Asset)).ResolveObject());
		if (S && (S->HasAnyFlags(RF_NeedLoad | RF_NeedPostLoad) || !S->HasAnyFlags(RF_LoadCompleted))) return nullptr;
		return S;
	}
	/** The nearest loaded capture to a committed one, for one of its men: the same kind (a pick's next-best tier where the
	 *  sim would take it), the same side for a win, the moment nearest, the same named move, its travel. -1: none loaded. */
	int32 BkStandIn(int32 CapW, int32 Role, UAnimSequence*& OutSeq, float& OutCost)
	{
		const BkCap& Cw = tag::bkcap::kCaps[CapW];
		const BkMan& W = BkManOf(Cw, Role);
		auto Family = [](int32 K)
		{
			using namespace tag::bkcap;
			switch (K)
			{
			case kPassWin: case kPassWinBig: return 1;
			case kPassHold: case kPassBull: return 2;
			case kRunPancake: return 3;
			case kRunShed: case kRunDef: return 4;
			case kRunOff: case kRunReach: case kRunSeal: return 5;
			case kPassLoop: return 6;
			default: return 0;
			}
		};
		struct FCand { float Cost; int32 Cap; };
		TArray<FCand> Cands;
		for (int32 j = 0; j < tag::bkcap::kNumCaps; ++j)
		{
			if (j == CapW) continue;
			const BkCap& Cj = tag::bkcap::kCaps[j];
			const BkMan& U = BkManOf(Cj, Role);
			if (!BkHasMan(U) || Family(Cj.kind) != Family(Cw.kind) || Family(Cw.kind) == 0) continue;
			float Co = Cj.kind != Cw.kind ? 1.f : 0.f;
			if (Cw.side != 0 && Cj.side != Cw.side) Co += 3.f;   // (a win shown on the other side: the last resort)
			if (Cj.move != Cw.move) Co += 0.5f;
			Co += FMath::Abs(Cj.evT - Cw.evT);
			Co += 0.3f * static_cast<float>(FMath::Abs(BkTravel(U, 0.0, BkPathEnd(U)) - BkTravel(W, 0.0, BkPathEnd(W))));
			Cands.Add({Co, j});
		}
		Cands.Sort([](const FCand& A, const FCand& B) { return A.Cost < B.Cost; });
		for (const FCand& C : Cands)
			if (UAnimSequence* S = BkLoadedSeq(BkManOf(tag::bkcap::kCaps[C.Cap], Role).asset))
			{
				OutSeq = S;
				OutCost = C.Cost;
				return C.Cap;
			}
		return -1;
	}

	// ---- the get-ups (a pancaked man's), as the tackle plan times them: where in its clip a get-up rises
	struct FBkGuInfo
	{
		double Onset = -1.0, T85 = -1.0;
		TArray<float> Z; // its hips over the turf at 30 Hz (cm, the asset's own)
		double RiseAt(double H) const
		{
			for (int32 i = FMath::FloorToInt32(Onset * 30.0); i < Z.Num() && i / 30.0 < T85; ++i)
				if (Z[i] >= H) return i / 30.0;
			return Onset;
		}
	};
	bool BkGetUpInfo(const UAnimSequence* Seq, FBkGuInfo& Out)
	{
		static TMap<FString, FBkGuInfo> Cache;
		if (!Seq) return false;
		const FString Key = Seq->GetPathName();
		if (const FBkGuInfo* C = Cache.Find(Key)) { Out = *C; return Out.T85 > Out.Onset && Out.Onset >= 0.0; }
		FBkGuInfo I;
		const int32 Pel = BkBoneOf(Seq, TEXT("pelvis"));
		if (Pel != INDEX_NONE)
		{
			const FTransform Lock = BkRootLockOf(Seq);
			const double Len = Seq->GetPlayLength();
			const int32 N = FMath::Max(2, FMath::FloorToInt32(Len * 30.0) + 1);
			TArray<double> Z;
			Z.SetNum(N);
			for (int32 i = 0; i < N; ++i) Z[i] = BkLockedCS(Seq, Pel, FMath::Min(i / 30.0, Len), Lock).Z;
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
	UAnimSequence* BkPickGetUp(bool bFaceUp, double Rise, FBkGuInfo& Out)
	{
		const FAthleteAssets& AA = FAthleteAssets::Get();
		struct FC { UAnimSequence* S; FBkGuInfo I; double Off; };
		TArray<FC> C;
		auto Try = [&](UAnimationAsset* X)
		{
			FBkGuInfo I;
			if (UAnimSequence* S = Cast<UAnimSequence>(X); S && BkGetUpInfo(S, I)) C.Add({S, I, FMath::Abs((I.T85 - I.Onset) - Rise)});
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

	TMap<const AMatchDirector*, TUniquePtr<FBlockPlan>> BkPlans;
	/** The block set's load handle, held for the session (on the heap and never freed: released by a static destructor
	 *  after the asset manager has gone, it would reach into a dead streamable manager at exit). */
	TSharedPtr<FStreamableHandle>& BkSetHandle()
	{
		static TSharedPtr<FStreamableHandle>* H = new TSharedPtr<FStreamableHandle>();
		return *H;
	}
	TMap<FString, float> BkKCache; // (an asset's K, by asset and part: the same for every man who shows it)
}

/** A scene as the plan has read it (one per PlaySim::bks entry). */
struct FBlockPlan::FScene
{
	int32 Kind = 0;
	bool bDrive = true, bUser = false, bShown = false;
	const tag::Ent* D = nullptr;
	const tag::Ent* B = nullptr;
	int32 Clip = -1;
	double TRel = -1.0;
	FString Move;
};

/** One man's part of a scene. */
struct FBlockPlan::FMan
{
	int32 Scene = -1;               // PlaySim::bks index
	int32 Role = 0;                 // 0 the blocker, 1 the defender (bkcap's b / d)
	int32 Num = -1;
	int32 Dir = 1;                  // the play's direction (AMatchDirector::Dir when he was started)
	const tag::Ent* E = nullptr;
	TWeakObjectPtr<AAthlete> A;
	int32 Cap = -1;                 // the committed capture (bkcap::kCaps)
	int32 UseCap = -1;              // the capture shown (a stand-in's, when the committed one is not loaded)
	TStrongObjectPtr<UAnimSequence> Seq;
	TagBlockPlan::FBkGeo G;
	float K = 0.f;                  // the actor's yaw less the capture's root heading (deg): the shown asset's own, constant
	float Z = 0.f;
	uint8 Show = 0;                 // path / carry / one-shot
	int32 Phase = 0;                // 0 not started, 1 on, 2 down (a pancake), 3 getting up, 4 let go
	bool bMoment = false;           // the scene's moment has been
	// the frame and the clock: Sim/Block.cpp's place() - O + R(H) path(s) + Fix fading over kBkFixT from FixT0, s = Cs0 + (T - T0)
	tag::V2 O{0, 0}, Fix{0, 0};
	double H = 0.0, FixT0 = 0.0, T0 = 0.0, Cs0 = 0.0;
	double EndS = 1e9;              // (a carry) the path s it ends at
	double EndT = 1e9;              // (a one-shot) the sim time it is ended at
	uint64 StartFrame = 0;          // (a one-shot) the frame it was asked for: Drive puts it on the body after this tick
	double TRel = -1.0;
	int32 FarN = 0;                 // (a carry) frames running the shown pelvis has been off the sim's
	// a pancaked man: up at DownUntil, by a GetUps capture laid on him as he lies
	double DownUntil = -1.0;
	TStrongObjectPtr<UAnimSequence> Gu;
	TagBlockPlan::FBkGeo GuG;
	double GuT0 = -1.0, GuC0 = 0.0, GuRate = 1.0;
	FTransform GuX = FTransform::Identity;
	bool bGuTried = false;
	// eased out: where the body was against where the plan puts it (his start, a switch)
	FVector ResOff = FVector::ZeroVector;
	float ResYaw = 0.f;
	double ResT0 = 0.0, ResDur = 0.0;
	// the measure: the sim's pelvis as pinned last frame against the shown one
	FVector LastPelW = FVector::ZeroVector;
	bool bPelW = false;
	float GapMax = 0.f;
	double GapSum = 0.0;
	int32 GapN = 0;
};

namespace TagBlockPlan
{
	struct FBkPlace
	{
		FVector Loc = FVector::ZeroVector, PelW = FVector::ZeroVector;
		float Yaw = 0.f;
		double C = 0.0;
		bool bSimPel = false; // (the pelvis is the sim's: measured)
	};
	const BkMan& BkWOf(const FBlockPlan::FMan& M) { return BkManOf(tag::bkcap::kCaps[M.Cap], M.Role); }
	const BkMan& BkUOf(const FBlockPlan::FMan& M) { return BkManOf(tag::bkcap::kCaps[M.UseCap], M.Role); }
	/** The shown clip's time for path s on the committed part. */
	double BkClipAt(const FBlockPlan::FMan& M, double S)
	{
		const BkMan& U = BkUOf(M);
		return FMath::Max(0.0, U.start + BkMapS(tag::bkcap::kCaps[M.Cap], BkWOf(M), tag::bkcap::kCaps[M.UseCap], U, S));
	}
	double BkSAt(const FBlockPlan::FMan& M, double T)
	{
		double S = M.Cs0 + (T - M.T0);
		return S;
	}
	/** The actor that puts the shown pelvis at PelW, turned Yaw. */
	FVector BkActorFor(const FBkGeo& G, double C, const FVector& PelW, float Yaw, float Z)
	{
		const FVector PL = G.Local(G.Pel, C);
		const FVector Off = BkRot(Yaw, FVector(PL.X, PL.Y, 0.0));
		return FVector(PelW.X - Off.X, PelW.Y - Off.Y, Z);
	}
	/** On his part at T: Block.cpp's place(), to the bit, at the plan's clock rather than the sim's step. */
	void BkPlacePath(const FBlockPlan::FMan& M, double T, FBkPlace& P)
	{
		const BkMan& W = BkWOf(M);
		const double S = BkSAt(M, T);
		double X, Y, F;
		BkPathAt(W, FMath::Min(S, BkPathEnd(W)), X, Y, F);
		// (clamped above too: the plan's clock runs up to a step behind the sim's, which started the fade at its commit)
		const double Fk = FMath::Clamp(1.0 - (T - M.FixT0) / kBkFixT, 0.0, 1.0);
		const double Ch = FMath::Cos(M.H), Sh = FMath::Sin(M.H);
		const double Px = M.O.x + (X * Ch - Y * Sh) * kBkM2Yd + M.Fix.x * Fk;
		const double Py = M.O.y + (X * Sh + Y * Ch) * kBkM2Yd + M.Fix.y * Fk;
		P.PelW = ToWorld(Px, Py, M.Dir);
		P.C = BkClipAt(M, S);
		P.Yaw = FaceToYaw(M.H + FMath::DegreesToRadians(F), M.Dir) + M.K;
		P.Loc = BkActorFor(M.G, P.C, P.PelW, P.Yaw, M.Z);
		P.bSimPel = M.Show == kShowPath;
	}
	/** The get-up at T: its own root from where it was laid on the lying body (GuX). */
	void BkPlaceGetUp(const FBlockPlan::FMan& M, double T, FBkPlace& P)
	{
		P.C = M.GuC0 + FMath::Max(0.0, T - M.GuT0) * M.GuRate;
		const FTransform X = M.GuG.Actor(P.C) * M.GuX;
		P.Loc = FVector(X.GetLocation().X, X.GetLocation().Y, M.Z);
		P.Yaw = static_cast<float>(X.Rotator().Yaw);
		P.PelW = P.Loc + BkRot(P.Yaw, BkFlat(M.GuG.Local(M.GuG.Pel, P.C)));
		P.bSimPel = false;
	}
	/** The frame's pin, with what is left of the residual eased out on top. */
	void BkApply(FBlockPlan::FMan& M, AAthlete* A, double Tr, const FBkPlace& P, UAnimSequence* Clip, const FBkGeo& G, uint8 State, bool bSnapshot = false)
	{
		const double We = M.ResDur > 1e-4 ? 1.0 - FMath::SmoothStep(0.0, M.ResDur, Tr - M.ResT0) : 0.0;
		A->PinSim(Clip, static_cast<float>(G.Clamp(P.C)), P.Loc + M.ResOff * We, P.Yaw + M.ResYaw * static_cast<float>(We), State, bSnapshot);
		M.LastPelW = P.PelW + M.ResOff * We;
		M.bPelW = P.bSimPel;
	}
	/** A switch (his start on a part): where he was shown carries over, eased out - at no more
	 *  than a man turns (400 deg/s) or runs (kBkResSpeed). */
	void BkSwitch(FBlockPlan::FMan& M, double Tr, const FVector& FromLoc, float FromYaw, const FBkPlace& To, double Dur)
	{
		FVector Off = BkFlat(FromLoc - To.Loc);
		if (Off.Size() > kBkResMax)
		{
			UE_LOG(LogTemp, Display, TEXT("TAG bkplan switch #%d: %.0f cm off, %.0f eased"), M.Num, Off.Size(), kBkResMax);
			Off = Off.GetClampedToMaxSize(kBkResMax);
		}
		const double Left = M.ResT0 + M.ResDur - Tr;
		M.ResOff = Off;
		M.ResYaw = BkDYaw(To.Yaw, FromYaw);
		M.ResT0 = Tr;
		M.ResDur = FMath::Max3(kBkSwitchEase, FMath::Max3(Dur, static_cast<double>(FMath::Abs(M.ResYaw)) / 400.0, static_cast<double>(Off.Size()) / kBkResSpeed), Left);
	}
}

FBlockPlan::FBlockPlan() = default;
FBlockPlan::~FBlockPlan() = default;

FBlockPlan& FBlockPlan::Of(const AMatchDirector* D)
{
	TUniquePtr<FBlockPlan>& P = TagBlockPlan::BkPlans.FindOrAdd(D);
	if (!P) P = MakeUnique<FBlockPlan>();
	return *P;
}

AAthlete* FBlockPlan::AthOf(AMatchDirector& D, const tag::Ent* E)
{
	return E && D.Game ? D.AthleteFor(E->p, E->side == tag::Side::Off ? D.Game->poss : tag::other(D.Game->poss)) : nullptr;
}

bool FBlockPlan::Owns(const tag::Ent* E) const
{
	return E && Men.ContainsByPredicate([E](const FMan& M) { return M.E == E && M.Phase >= 1 && M.Phase < 4; });
}

bool FBlockPlan::Owns(const AAthlete* A) const
{
	return A && Men.ContainsByPredicate([A](const FMan& M) { return M.A.Get() == A && M.Phase >= 1 && M.Phase < 4; });
}

bool FBlockPlan::InScene(const tag::Ent* E) const
{
	return E && Men.ContainsByPredicate([E](const FMan& M) { return M.E == E && M.Scene >= 0 && M.Phase >= 1 && M.Phase < 4; });
}

bool FBlockPlan::PinsNow(const AAthlete* A) const
{
	using namespace TagBlockPlan;
	return A && Men.ContainsByPredicate([A](const FMan& M) { return M.A.Get() == A && M.Phase >= 1 && M.Phase < 4 && M.Show != kShowOneShot; });
}

bool FBlockPlan::ShowsEvent(const tag::PlayEvent& Ev) const
{
	if (!Ev.a) return false;
	const bool bShed = Ev.type == "shed", bFail = Ev.type == "rushfail", bPan = Ev.type == "pancake";
	if (!bShed && !bFail && !bPan) return false;
	for (const FScene& Sc : Scenes)
	{
		if (!Sc.bShown || Sc.D != Ev.a) continue;
		const bool bKind = bShed ? (Sc.Kind == 1 || Sc.Kind == 4) : bFail ? Sc.Kind == 2 : Sc.Kind == 3;
		if (bKind && FMath::Abs(Ev.t - Sc.TRel) <= 2.5 * tag::SIM_DT) return true;
	}
	return false;
}

bool FBlockPlan::FilmPair(AMatchDirector& D, const AAthlete*& OutA, const AAthlete*& OutB, FString& OutWhat)
{
	using namespace TagBlockPlan;
	static int32 FilmScene = -1;
	static uint64 FilmSerial = 0;
	if (FilmSerial != Serial) { FilmScene = -1; FilmSerial = Serial; }
	auto SceneWindow = [this](int32 Si) { const FScene& Sc = Scenes[Si]; return Sc.bShown && Tr <= Sc.TRel + (Sc.Kind == 3 ? 3.2 : 1.0); };
	if (!(Scenes.IsValidIndex(FilmScene) && SceneWindow(FilmScene)))
	{
		// (a scene with an outcome first; an opening only when there is none)
		FilmScene = -1;
		for (int32 Pass = 0; Pass < 2 && FilmScene < 0; ++Pass)
			for (int32 Si = 0; Si < Scenes.Num(); ++Si)
				if ((Scenes[Si].Kind == 5) == (Pass == 1) && SceneWindow(Si) && Tr >= Scenes[Si].TRel - 0.6) { FilmScene = Si; break; }
	}
	if (FilmScene >= 0)
	{
		const FScene& Sc = Scenes[FilmScene];
		OutA = AthOf(D, Sc.D);
		OutB = AthOf(D, Sc.B);
		OutWhat = FString::Printf(TEXT("s%d %s"), FilmScene, BkSceneName(Sc.Kind));
		return OutA && OutB;
	}
	return false;
}

bool FBlockPlan::UserMoveShown(const tag::Ent* D, FString& OutMove) const
{
	for (const FScene& Sc : Scenes)
		if (Sc.D == D && Sc.bUser && Sc.bShown && Tr < Sc.TRel && !Sc.Move.IsEmpty())
		{
			OutMove = Sc.Move;
			return true;
		}
	return false;
}

void FBlockPlan::Reset()
{
	using namespace TagBlockPlan;
	if (Men.Num() || Scenes.Num())
	{
		for (FMan& M : Men)
			if (M.Phase >= 1 && M.Phase < 4 && M.Show != kShowOneShot)
				if (AAthlete* A = M.A.Get(); A && A->IsPinned()) A->UnpinSim(false);
		PlayGaps.Sort();
		auto Pct = [this](double Q) { return PlayGaps.Num() ? PlayGaps[FMath::Min(PlayGaps.Num() - 1, FMath::RoundToInt32(Q * (PlayGaps.Num() - 1)))] : 0.f; };
		UE_LOG(LogTemp, Display, TEXT("TAG bkplan play: %d scenes (win %d, stoned %d, pancake %d, run shed %d, opening %d, drive %d); parts on the sim's path %d, carried %d, one-shots %d (stand-ins %d, none %d); pancake get-ups %d; shown pelvis off the sim's p50 %.1f p90 %.1f p99 %.1f max %.1f cm over %d man-frames"),
			Scenes.Num(), PlayCommits[1], PlayCommits[2], PlayCommits[3], PlayCommits[4], PlayCommits[5], PlayCommits[6], PlayPath, PlayCarry, PlayOneShot, PlayStandIn, PlayNone, PlayPancakeUps,
			Pct(0.5), Pct(0.9), Pct(0.99), Pct(1.0), PlayGaps.Num());
	}
	Men.Reset();
	Scenes.Reset();
	PendingUnpin.Reset();
	PlayGaps.Reset();
	for (int32& C : PlayCommits) C = 0;
	PlayPath = PlayCarry = PlayOneShot = PlayStandIn = PlayNone = PlayPancakeUps = 0;
	Tr = LastTr = -1.0;
	DeadT = DeadW = -1.0;
}

void FBlockPlan::BlockSetPaths(TArray<FSoftObjectPath>& Out)
{
	using namespace TagBlockPlan;
	TSet<FString> Seen;
	for (int32 i = 0; i < tag::bkcap::kNumCaps; ++i)
	{
		const BkCap& C = tag::bkcap::kCaps[i];
		if (!C.pick) continue;
		for (const BkMan* M : {&C.b, &C.d})
		{
			if (!BkHasMan(*M)) continue;
			const FString P = BkPackPathOf(M->asset);
			if (Seen.Contains(P)) continue;
			Seen.Add(P);
			Out.Add(FSoftObjectPath(P));
		}
	}
}

void FBlockPlan::LoadBlockSet()
{
	using namespace TagBlockPlan;
	if (BkSetHandle().IsValid()) return;
	TArray<FSoftObjectPath> Paths;
	BlockSetPaths(Paths);
	if (!Paths.Num()) return;
	FStreamableManager& SM = UAssetManager::GetStreamableManager();
	UE_LOG(LogTemp, Display, TEXT("TAG bkplan block set: %d men asked for (%s)"), Paths.Num(), TagClock::Fast() ? TEXT("at once, -TagFast") : TEXT("async"));
	// (held by the handle for the session: the set is small and every play draws on it; a capture the sim may pick must not
	// go with a pack re-draw)
	if (TagClock::Fast())
	{
		BkSetHandle() = SM.RequestSyncLoad(Paths);
		UpdateBlockMask(true);
		return;
	}
	BkSetHandle() = SM.RequestAsyncLoad(Paths, FStreamableDelegate::CreateLambda([]() { FBlockPlan::UpdateBlockMask(true); }), FStreamableManager::AsyncLoadHighPriority);
}

void FBlockPlan::UpdateBlockMask(bool bLog)
{
	using namespace TagBlockPlan;
	std::vector<uint8_t> Mask(static_cast<size_t>(tag::bkcap::kNumCaps), 0);
	int32 In[tag::bkcap::kNumKinds] = {}, All[tag::bkcap::kNumKinds] = {};
	int32 MirIn = 0, MirAll = 0;
	for (int32 i = 0; i < tag::bkcap::kNumCaps; ++i)
	{
		const BkCap& C = tag::bkcap::kCaps[i];
		if (!C.pick) continue;
		const bool bIn = BkHasMan(C.b) && BkHasMan(C.d) && BkLoadedSeq(C.b.asset) && BkLoadedSeq(C.d.asset);
		Mask[static_cast<size_t>(i)] = bIn ? 1 : 0;
		if (C.kind >= 0 && C.kind < tag::bkcap::kNumKinds) { ++All[C.kind]; In[C.kind] += bIn ? 1 : 0; }
		MirAll += C.mirrored ? 1 : 0;
		MirIn += C.mirrored && bIn ? 1 : 0;
	}
	tag::PlaySim::blockMask = MoveTemp(Mask);
	if (bLog)
	{
		using namespace tag::bkcap;
		UE_LOG(LogTemp, Display, TEXT("TAG bkplan captures loaded: pass wins %d/%d, big wins %d/%d, holds %d/%d, bull %d/%d, loops %d/%d, run pancakes %d/%d, run sheds %d/%d, run def %d/%d, run off %d/%d, reach %d/%d, seal %d/%d (mirrored %d/%d)"),
			In[kPassWin], All[kPassWin], In[kPassWinBig], All[kPassWinBig], In[kPassHold], All[kPassHold], In[kPassBull], All[kPassBull], In[kPassLoop], All[kPassLoop],
			In[kRunPancake], All[kRunPancake], In[kRunShed], All[kRunShed], In[kRunDef], All[kRunDef], In[kRunOff], All[kRunOff], In[kRunReach], All[kRunReach],
			In[kRunSeal], All[kRunSeal], MirIn, MirAll);
	}
}

void FBlockPlan::Tick(AMatchDirector& D, float Dt, float Alpha)
{
	using namespace TagBlockPlan;
	if (!D.Sim || !D.Game) return;
	LoadBlockSet(); // (once: nobody asked for the set before the first play)
	const tag::PlaySim& S = *D.Sim;
	if (Serial != S.serial)
	{
		Reset();
		Serial = S.serial;
		UpdateBlockMask(false); // (what is in memory for this play)
	}
	// the clock: the sim's between its last two steps while it runs; from the whistle the plan's runs on in world time (a
	// pancaked man lies and gets up on it), as the tackle plan's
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
	LastTr = Tr;
	if (S.bks.empty() && Men.IsEmpty() && !S.isLive()) return;
	// at the whistle: the men on their feet go to their locomotion (a part plays on), the loops end; a pancaked man lies on
	if (!S.isLive())
		for (FMan& M : Men)
			if (M.Phase == 1 && M.Show != kShowOneShot) Release(D, M, true, false, TEXT("the whistle"));
	for (int32 Si = 0; Si < Scenes.Num() && Si < static_cast<int32>(S.bks.size()); ++Si) UpdateScene(D, Si);
	while (Scenes.Num() < static_cast<int32>(S.bks.size())) ReadScene(D, Scenes.Num());
	for (FMan& M : Men)
		if (M.Scene >= 0) TickMan(D, M);
	ResolveUnpins(D);
}

void FBlockPlan::ReadScene(AMatchDirector& D, int32 Si)
{
	using namespace TagBlockPlan;
	const tag::PlaySim& S = *D.Sim;
	const tag::PlaySim::BlockScene& k = S.bks[static_cast<size_t>(Si)];
	FScene& Sc = Scenes.AddDefaulted_GetRef();
	Sc.Kind = k.bkScene;
	Sc.bDrive = k.bkScene != 5 && k.bkDrive;
	Sc.bUser = k.bkUser;
	Sc.D = k.bkD;
	Sc.B = k.bkB;
	Sc.Clip = k.bkClip;
	Sc.TRel = k.bkTRel;
	Sc.Move = UTF8_TO_TCHAR(k.bkMove.c_str());
	PlayCommits[FMath::Clamp(k.bkScene, 0, 6)]++;
	const bool bValid = k.bkClip >= 0 && k.bkClip < tag::bkcap::kNumCaps;
	UE_LOG(LogTemp, Display, TEXT("TAG bkplan commit s%d: %s #%d on #%d, %s%s (%s%s%s), moment %.2f s out, capture from %.2f s%s"), Si, BkSceneName(k.bkScene),
		k.bkD && k.bkD->p ? k.bkD->p->number : -1, k.bkB && k.bkB->p ? k.bkB->p->number : -1, UTF8_TO_TCHAR(k.bkClipKey ? k.bkClipKey : ""), k.bkMir ? TEXT(" (mirrored)") : TEXT(""),
		Sc.bDrive ? TEXT("driven") : TEXT("shown only"), Sc.Move.IsEmpty() ? TEXT("") : *FString::Printf(TEXT(", %s"), *Sc.Move), k.bkUser ? TEXT(", user") : TEXT(""),
		k.bkTRel - Tr, k.bkCs0, k.bkSide != k.bkSideWant && k.bkSideWant != 0 ? TEXT(", on the other side than the sim's (no entry for it)") : TEXT(""));
	if (!bValid || k.bkCancelled) return;
	// both men from the commit (the defender first: the frame is laid on him)
	const bool bD = StartMan(D, Si, 1, k.bkD);
	const bool bB = StartMan(D, Si, 0, k.bkB);
	Sc.bShown = bD || bB;
}

bool FBlockPlan::Choose(FMan& M, AAthlete* A)
{
	using namespace TagBlockPlan;
	const BkCap& Cw = tag::bkcap::kCaps[M.Cap];
	const BkMan& W = BkManOf(Cw, M.Role);
	UAnimSequence* Seq = BkLoadedSeq(W.asset);
	int32 UC = M.Cap;
	float Cost = 0.f;
	if (!Seq)
	{
		UC = BkStandIn(M.Cap, M.Role, Seq, Cost);
		if (UC < 0)
		{
			++MissCount;
			++PlayNone;
			UE_LOG(LogTemp, Warning, TEXT("TAG bkplan none #%d %s: %s not loaded and no capture of its kind is (left to his locomotion)"), M.Num, BkRoleName(M.Role), UTF8_TO_TCHAR(W.asset));
			return false;
		}
		++StandInCount;
		++PlayStandIn;
		UE_LOG(LogTemp, Display, TEXT("TAG bkplan stand-in #%d %s: %s not loaded, showing %s (cost %.2f)"), M.Num, BkRoleName(M.Role), UTF8_TO_TCHAR(W.asset),
			UTF8_TO_TCHAR(BkManOf(tag::bkcap::kCaps[UC], M.Role).asset), Cost);
	}
	FBkGeo G;
	G.Init(Seq, A);
	if (!G.Ok())
	{
		++MissCount;
		++PlayNone;
		UE_LOG(LogTemp, Warning, TEXT("TAG bkplan none #%d %s: %s has no pelvis"), M.Num, BkRoleName(M.Role), *GetNameSafe(Seq));
		return false;
	}
	const BkCap& Cu = tag::bkcap::kCaps[UC];
	const BkMan& U = BkManOf(Cu, M.Role);
	// K: the asset's root against its body, kept by asset and part. By the path where his part travels 60 cm or more over its
	// first 1.5 s; else the defender by his thighs at the contact (the table's x is his facing there); else the blocker by the
	// defender's K of the same capture (one pipeline made both men: the root's convention is theirs together); else his hips
	// taken to face the way his root heads
	const FString KKey = FString::Printf(TEXT("%s|%d"), UTF8_TO_TCHAR(U.asset), M.Role);
	float K = 0.f;
	if (const float* Kc = BkKCache.Find(KKey)) K = *Kc;
	else
	{
		float Kf = 0.f, Span = 0.f;
		const bool bFit = BkFitK(G, U, Kf, Span);
		const bool bThigh = G.ThL != INDEX_NONE && G.ThR != INDEX_NONE;
		const TCHAR* How = TEXT("path");
		if (bFit && Span >= 60.f) K = Kf;
		else if (M.Role == 1 && bThigh) { K = BkThighK(G, U, 0.0, 0.f); How = TEXT("thighs"); }
		else
		{
			const FString DKey = FString::Printf(TEXT("%s|1"), UTF8_TO_TCHAR(Cu.d.asset));
			const float* Kd = BkKCache.Find(DKey);
			float KdNow = 0.f;
			if (!Kd)
				if (UAnimSequence* Sd = BkLoadedSeq(Cu.d.asset))
				{
					FBkGeo Gd;
					Gd.Init(Sd, A);
					if (Gd.Ok() && Gd.ThL != INDEX_NONE && Gd.ThR != INDEX_NONE) { KdNow = BkThighK(Gd, Cu.d, 0.0, 0.f); BkKCache.Add(DKey, KdNow); Kd = BkKCache.Find(DKey); }
				}
			if (Kd) { K = *Kd; How = TEXT("his defender's"); }
			else if (bThigh) { K = BkThighK(G, U, 0.0, static_cast<float>(BkPathFace(U, 0.0))); How = TEXT("hips on his root"); }
			else { K = bFit ? Kf : 0.f; How = TEXT("short path"); }
		}
		if (bFit && Span >= 20.f && FMath::Abs(BkDYaw(K, Kf)) > 12.f)
			UE_LOG(LogTemp, Display, TEXT("TAG bkplan K %s %s: %.0f deg (%s), path %.0f deg (%.0f cm of path) - the asset and the table disagree"), UTF8_TO_TCHAR(U.asset), BkRoleName(M.Role), K, How, Kf, Span);
		// (the feet have the last word where they can tell: the turn under which the foot he stands on stays put)
		float Kfeet = 0.f, Cbest = 0.f, Spread = 0.f;
		if (BkFootK(G, U, Kfeet, Cbest, Spread))
		{
			if (FMath::Abs(BkDYaw(K, Kfeet)) > 8.f)
				UE_LOG(LogTemp, Display, TEXT("TAG bkplan K %s %s: %.0f deg by the feet (planted-foot travel %.0f cm, %.0f more at the worst turn), %.0f by %s"), UTF8_TO_TCHAR(U.asset),
					BkRoleName(M.Role), Kfeet, Cbest, Spread, K, How);
			K = Kfeet;
		}
		BkKCache.Add(KKey, K);
	}
	M.Seq.Reset(Seq);
	M.UseCap = UC;
	M.G = G;
	M.K = K;
	return true;
}

void FBlockPlan::Retire(AMatchDirector& D, const tag::Ent* E, const TCHAR* Why)
{
	using namespace TagBlockPlan;
	for (int32 i = 0; i < Men.Num(); ++i)
	{
		FMan& O = Men[i];
		if (O.E != E || O.Phase < 1 || O.Phase >= 4) continue;
		O.Phase = 4;
		UE_LOG(LogTemp, Display, TEXT("TAG bkplan let go #%d %s %s: %s"), O.Num, BkRoleName(O.Role), O.Scene >= 0 ? *FString::Printf(TEXT("s%d"), O.Scene) : TEXT("loop"), Why);
	}
}

bool FBlockPlan::StartMan(AMatchDirector& D, int32 Si, int32 Role, const tag::Ent* E)
{
	using namespace TagBlockPlan;
	if (!E) return false;
	const tag::PlaySim& S = *D.Sim;
	const tag::PlaySim::BlockScene& k = S.bks[static_cast<size_t>(Si)];
	AAthlete* A = AthOf(D, E);
	if (!A || A->IsHidden()) return false;
	// (a tackle's capture has him - its plan was ticked first and has priority; the pass plan's play on the ball; a fall)
	if (FTacklePlan::Of(&D).Owns(A) || FPassPlan::Of(&D).Owns(E) || A->IsFalling())
	{
		UE_LOG(LogTemp, Display, TEXT("TAG bkplan s%d #%d %s: not shown (%s)"), Si, E->p ? E->p->number : -1, BkRoleName(Role),
			FTacklePlan::Of(&D).Owns(A) ? TEXT("a tackle's capture") : FPassPlan::Of(&D).Owns(E) ? TEXT("a play on the ball") : TEXT("falling"));
		return false;
	}
	FMan M;
	M.Scene = Si;
	M.Role = Role;
	M.E = E;
	M.A = A;
	M.Num = E->p ? E->p->number : -1;
	M.Dir = D.Dir;
	M.Cap = k.bkClip;
	M.UseCap = k.bkClip;
	M.T0 = k.bkT0;
	M.Cs0 = k.bkCs0;
	M.O = k.bkO;
	M.H = k.bkH;
	M.TRel = k.bkTRel;
	if (!Choose(M, A)) return false;
	const BkCap& C = tag::bkcap::kCaps[M.Cap];
	const BkMan& W = BkManOf(C, Role);
	const bool bDrive = k.bkScene != 5 && k.bkDrive;
	if (bDrive)
	{
		// on the sim's path: its start off the capture's relation is the sim's own (the blocker's; the frame is laid on the defender)
		M.Show = kShowPath;
		if (E->bkIdx == Si && E->bkRole == Role) { M.Fix = E->bkFix; M.FixT0 = E->bkFixT0; }
		else { M.Fix = tag::V2{0, 0}; M.FixT0 = M.T0; }
	}
	else
	{
		// shown only: an opening to its first second at most, a stoned move to a beat past its moment - pinned where neither
		// part travels (the pair's relation as captured, nothing slides), as each man's one-shot where one does
		const double End = k.bkScene == 5 ? M.Cs0 + FMath::Min(static_cast<double>(C.span), kBkOpenMax) : FMath::Min(static_cast<double>(C.span), static_cast<double>(C.evT) + kBkStonedTail);
		M.EndS = FMath::Max(M.Cs0 + 0.1, FMath::Min(End, FMath::Max(BkPathEnd(C.b), BkPathEnd(C.d))));
		const bool bStill = BkTravel(C.b, FMath::Max(0.0, M.Cs0), M.EndS) < kBkCarryTravel && BkTravel(C.d, FMath::Max(0.0, M.Cs0), M.EndS) < kBkCarryTravel;
		M.Show = bStill ? kShowCarry : kShowOneShot;
		// (not over what he is already playing - the get-off at the snap, where most openings and the first stoned moves come:
		// it was cut 0.1 s in, 736 parts in a game; and a capture that stays put not on a pile that moves - played over it,
		// the walk's planted feet gave way to a stand on a moving body. Both: his locomotion shows the rep, the sim's anyway)
		const float PileCm = static_cast<float>(tag::len(k.bkD ? k.bkD->vel : tag::V2{0, 0}) * YD);
		const TCHAR* Skip = A->OneShotClipT() >= 0.f ? TEXT("his one-shot plays") : bStill && PileCm > kBkPileStill ? TEXT("a still capture on a moving pile") : nullptr;
		if (Skip)
		{
			UE_LOG(LogTemp, Display, TEXT("TAG bkplan s%d #%d %s: not shown (%s)"), Si, M.Num, BkRoleName(Role), Skip);
			return false;
		}
		// (laid on him where the sim has him, his own frame: the pair's spacing stays the sim's - laid on the defender, the
		// capture's relation pulled the blocker 0.5-1.2 m across the turf in a quarter second, and off the sim's man at once)
		M.O = tag::sub(E->pos, BkRotV(BkPathYd(W, M.Cs0), M.H));
		M.Fix = tag::V2{0, 0};
		M.FixT0 = M.T0;
	}
	// whatever of the plan had him (a loop, an older scene's carry) gives way to this
	Retire(D, E, *FString::Printf(TEXT("taken by s%d"), Si));
	M.Z = static_cast<float>(A->GetActorLocation().Z);
	M.Phase = 1;
	const double S0 = BkSAt(M, Tr);
	if (M.Show == kShowOneShot)
	{
		if (A->IsPinned()) A->UnpinSim(false); // (ours - a stand-off loop: a tackle's was ruled out above)
		const double C0 = BkClipAt(M, FMath::Max(M.Cs0, S0));
		M.EndT = M.T0 + (M.EndS - M.Cs0);
		A->PlayRepPart(M.Seq.Get(), static_cast<float>(C0), static_cast<float>(M.EndT - Tr + 0.1));
		M.StartFrame = GFrameCounter;
		++PlayOneShot;
	}
	else
	{
		FBkPlace P;
		BkPlacePath(M, Tr, P);
		M.ResDur = 0.0;
		BkSwitch(M, Tr, A->GetActorLocation(), static_cast<float>(A->GetActorRotation().Yaw), P, kBkStartEase);
		BkApply(M, A, Tr, P, M.Seq.Get(), M.G, kBkPinUp);
		if (!A->IsPinned()) { M.Phase = 4; return false; } // (a ragdoll: PinSim takes no one there)
		(M.Show == kShowPath ? PlayPath : PlayCarry)++;
	}
	UE_LOG(LogTemp, Display, TEXT("TAG bkplan start #%d %s s%d: %s %s from %.2f (s %.2f, the moment %.2f s on), body %.0f cm %.0f deg off, fix %.0f cm, K %.0f"), M.Num, BkRoleName(Role), Si,
		BkShowName(M.Show), *GetNameSafe(M.Seq.Get()), BkClipAt(M, S0), S0, k.bkTRel - Tr, M.ResOff.Size(), M.ResYaw, tag::len(M.Fix) * YD, M.K);
	Men.Add(MoveTemp(M));
	return true;
}

void FBlockPlan::UpdateScene(AMatchDirector& D, int32 Si)
{
	using namespace TagBlockPlan;
	const tag::PlaySim& S = *D.Sim;
	const tag::PlaySim::BlockScene& k = S.bks[static_cast<size_t>(Si)];
	FScene& Sc = Scenes[Si];
	Sc.TRel = k.bkTRel; // (a stoned move cut short by the rep's outcome: its moment is earlier)
	for (int32 i = 0; i < Men.Num(); ++i)
	{
		FMan& M = Men[i];
		if (M.Scene != Si || M.Phase < 1 || M.Phase >= 4 || M.bMoment) continue;
		if (k.bkCancelled)
		{
			// called off (a tackle's capture took one of them - its plan has him -, his blocker left him): back to his locomotion
			// where he stands; a one-shot plays out on its own
			if (M.Show == kShowOneShot) { LetGo(M, TEXT("called off (its one-shot plays out)")); continue; }
			Release(D, M, false, false, TEXT("called off"));
			continue;
		}
		if (!(k.bkReleased && Tr >= k.bkTRel - 1e-9)) continue;
		M.bMoment = true;
		M.TRel = k.bkTRel;
		if (!Sc.bDrive) continue; // (shown only: the moment goes by - "rushfail" for a CPU stoned move - and its part plays on)
		// (his second blocker took the moment: this one had left him)
		const bool bLeft = M.Role == 0 && k.bkB != M.E;
		switch (Sc.Kind)
		{
		case 1:
		case 4:
			// the win: both off their parts at the capture's own speed - the rusher's run past his man, the beaten blocker's lunge
			Release(D, M, !bLeft, true, M.Role == 1 ? TEXT("the moment: off his block") : bLeft ? TEXT("the moment: he had left him") : TEXT("the moment: beaten"));
			break;
		case 3:
			if (M.Role == 1)
			{
				// pancaked: on his path to its end (the sim's), then lying still until his stun is out
				M.Phase = 2;
				M.DownUntil = k.bkTRel + kBkPancakeStun;
				UE_LOG(LogTemp, Display, TEXT("TAG bkplan pancake #%d s%d: down, his path %.2f s on, up at %.2f s"), M.Num, Si, FMath::Max(0.0, BkPathEnd(BkWOf(M)) - BkSAt(M, Tr)),
					M.DownUntil - Tr);
			}
			else Release(D, M, !bLeft, true, TEXT("the moment: his man down"));
			break;
		case 2:
		case 6:
		{
			// a stoned move (a run block's drive at its end, Tune::runDrive): back in the rep - its capture plays on pinned in the
			// same frame (feet as captured) to a beat past its moment, while the sim's pile stays with it
			const BkCap& C = tag::bkcap::kCaps[M.Cap];
			M.Show = kShowCarry;
			M.EndS = FMath::Max(BkSAt(M, Tr) + 0.05, FMath::Min(static_cast<double>(C.span), FMath::Min(static_cast<double>(C.evT) + kBkStonedTail, FMath::Max(BkPathEnd(C.b), BkPathEnd(C.d)))));
			M.FarN = 0;
			UE_LOG(LogTemp, Display, TEXT("TAG bkplan moment #%d %s s%d: stoned, carried %.2f s more"), M.Num, BkRoleName(M.Role), Si, M.EndS - BkSAt(M, Tr));
			break;
		}
		default:
			Release(D, M, true, true, TEXT("the moment"));
			break;
		}
	}
}

void FBlockPlan::Release(AMatchDirector& D, FMan& M, bool bPlayOn, bool bNow, const TCHAR* Why)
{
	using namespace TagBlockPlan;
	if (M.Phase >= 4) return;
	M.Phase = 4;
	UE_LOG(LogTemp, Display, TEXT("TAG bkplan let go #%d %s %s (%s): %s, %.2f s from the moment%s"), M.Num, BkRoleName(M.Role), M.Scene >= 0 ? *FString::Printf(TEXT("s%d"), M.Scene) : TEXT("loop"),
		BkShowName(M.Show), Why, Tr - M.TRel, M.GapN ? *FString::Printf(TEXT(", shown pelvis off the sim's mean %.1f max %.1f cm over %d frames"), M.GapSum / M.GapN, M.GapMax, M.GapN) : TEXT(""));
	if (M.Show == kShowOneShot) return;
	AAthlete* A = M.A.Get();
	if (!A || !A->IsPinned() || FTacklePlan::Of(&D).Owns(A)) return;
	if (bNow) A->UnpinSim(bPlayOn);
	else PendingUnpin.Add(A, bPlayOn);
}

void FBlockPlan::LetGo(FMan& M, const TCHAR* Why)
{
	using namespace TagBlockPlan;
	if (M.Phase >= 4) return;
	M.Phase = 4;
	UE_LOG(LogTemp, Display, TEXT("TAG bkplan let go #%d %s %s (%s): %s, %.2f s from the moment%s"), M.Num, BkRoleName(M.Role), M.Scene >= 0 ? *FString::Printf(TEXT("s%d"), M.Scene) : TEXT("loop"),
		BkShowName(M.Show), Why, Tr - M.TRel, M.GapN ? *FString::Printf(TEXT(", shown pelvis off the sim's mean %.1f max %.1f cm over %d frames"), M.GapSum / M.GapN, M.GapMax, M.GapN) : TEXT(""));
}

void FBlockPlan::ResolveUnpins(AMatchDirector& D)
{
	for (const TPair<TWeakObjectPtr<AAthlete>, bool>& P : PendingUnpin)
	{
		AAthlete* A = P.Key.Get();
		if (!A || !A->IsPinned() || PinsNow(A) || FTacklePlan::Of(&D).Owns(A)) continue; // (pinned again: a loop, a new scene)
		A->UnpinSim(P.Value);
	}
	PendingUnpin.Reset();
}

bool FBlockPlan::SetUpGetUp(FMan& M)
{
	using namespace TagBlockPlan;
	M.bGuTried = true;
	AAthlete* A = M.A.Get();
	const BkMan& W = BkWOf(M);
	const BkMan& U = BkUOf(M);
	// how he lies as shown (the capture's last pose: the table has no face-up flag for blocks), and the pack's median rise for it
	const double CLie = M.G.Clamp(M.G.Len());
	const bool bFaceUp = M.G.FaceUp(CLie);
	const double Rise = bFaceUp ? tag::tkcap::kGetUpFaceUp : tag::tkcap::kGetUpFaceDown;
	FBkGuInfo Gi;
	UAnimSequence* Gu = BkPickGetUp(bFaceUp, Rise, Gi);
	if (!A || !Gu)
	{
		UE_LOG(LogTemp, Display, TEXT("TAG bkplan get-up #%d: none loaded (%s) - up out of the lie at %.2f s"), M.Num, bFaceUp ? TEXT("face up") : TEXT("face down"), M.DownUntil - Tr);
		return false;
	}
	FBkGeo GG;
	GG.Init(Gu, A);
	if (!GG.Ok()) return false;
	M.Gu.Reset(Gu);
	M.GuG = GG;
	M.GuC0 = FMath::Max(0.0, Gi.Onset - kBkGuLead);
	M.GuRate = FMath::Clamp((Gi.T85 - Gi.Onset) / FMath::Max(0.2, Rise), 0.75, 1.35);
	// timed so his hips pass 0.85 m when his stun is out - not before he lies still (his path's end and his capture's last
	// frame): then later
	M.GuT0 = M.DownUntil - (Gi.T85 - M.GuC0) / M.GuRate;
	const double LieS = FMath::Max(BkPathEnd(W), static_cast<double>(U.len - U.start));
	const double LieAt = M.T0 + (LieS - M.Cs0);
	const bool bLate = M.GuT0 < LieAt - kBkGuLead;
	if (bLate) M.GuT0 = LieAt - kBkGuLead;
	// (a capture that leaves him kneeling, hips high: taken into the get-up where its hips are as high as his)
	double HipsAt = 0.0;
	for (int32 Pass = 0; Pass < 2; ++Pass)
	{
		HipsAt = BkLockedCS(M.G.Seq, M.G.Pel, M.G.Clamp(BkClipAt(M, BkSAt(M, M.GuT0))), M.G.Lock).Z;
		const int32 Oi = FMath::FloorToInt32(Gi.Onset * 30.0);
		const double Zon = Gi.Z.IsValidIndex(Oi) ? Gi.Z[Oi] : 0.0;
		if (HipsAt < Zon + 10.0) break;
		M.GuC0 = FMath::Min(Gi.RiseAt(HipsAt), Gi.T85 - 0.1);
		M.GuT0 = M.DownUntil - (Gi.T85 - M.GuC0) / M.GuRate;
	}
	// laid on him as he lies then: its hips on his, his head the same way off them
	FBkPlace L;
	BkPlacePath(M, M.GuT0, L);
	const FVector LieDir = BkRot(L.Yaw, BkFlat(M.G.Local(M.G.Head, L.C) - M.G.Local(M.G.Pel, L.C)));
	const FTransform X0 = GG.Actor(M.GuC0);
	const FVector P0 = BkFlat(X0.TransformPosition(GG.Local(GG.Pel, M.GuC0)));
	const FVector D0 = BkFlat(X0.TransformVector(GG.Local(GG.Head, M.GuC0) - GG.Local(GG.Pel, M.GuC0)));
	const bool bLine = LieDir.Size() > 15.f && D0.Size() > 15.f;
	const float Ya = bLine ? BkYawOf(LieDir) - BkYawOf(D0) : L.Yaw - GG.Yaw(M.GuC0);
	const FVector Ta = BkFlat(L.PelW) - BkRot(Ya, P0);
	M.GuX = FTransform(FRotator(0.f, Ya, 0.f), Ta);
	UE_LOG(LogTemp, Display, TEXT("TAG bkplan get-up #%d: %s (%s, rise %.2f s at %.2fx) from %.2f s, up at %.2f s, from his hips at %.0f cm%s"), M.Num, *Gu->GetName(),
		bFaceUp ? TEXT("face up") : TEXT("face down"), Gi.T85 - Gi.Onset, M.GuRate, M.GuT0 - Tr, M.DownUntil - Tr, HipsAt, bLate ? TEXT(" - waits for him to lie still: up late") : TEXT(""));
	return true;
}

void FBlockPlan::TickMan(AMatchDirector& D, FMan& M)
{
	using namespace TagBlockPlan;
	if (M.Phase < 1 || M.Phase >= 4) return;
	const tag::PlaySim& S = *D.Sim;
	AAthlete* A = M.A.Get();
	if (!A || !M.E) { M.Phase = 4; return; }
	// (a tackle's capture has him: the tackle plan pinned him - this frame or before - and keeps him; nothing to undo here)
	if (FTacklePlan::Of(&D).Owns(A)) { LetGo(M, TEXT("a tackle's capture has him")); return; }
	if (M.Show == kShowOneShot)
	{
		if (GFrameCounter == M.StartFrame) return;
		if (A->ShownClip() != M.Seq.Get()) { LetGo(M, TEXT("its one-shot gave way")); return; }
		if (Tr >= M.EndT - 1e-9) { A->CancelOneShot(); LetGo(M, TEXT("the scene's end")); }
		return;
	}
	if (!A->IsPinned()) { LetGo(M, TEXT("taken off his pin (a scene, a fall, the next play)")); return; }
	// (the measure: the shown pelvis, as last frame's pose has it, against the sim's pelvis pinned then)
	if (M.bPelW)
	{
		const float Gap = static_cast<float>(FVector::Dist2D(A->PelvisAt(), M.LastPelW));
		M.GapMax = FMath::Max(M.GapMax, Gap);
		M.GapSum += Gap;
		++M.GapN;
		PlayGaps.Add(Gap);
	}
	if (M.Phase == 1 && M.Show == kShowCarry && S.isLive())
	{
		// a carry: to its end, or until the sim's man has gone on without it (the follower makes that up with his steps)
		const double Sx = BkSAt(M, Tr);
		const FVector SimPel = ToWorld(M.E->pos.x, M.E->pos.y, M.Dir);
		M.FarN = FVector::Dist2D(A->PelvisAt(), SimPel) > kBkCarryMax ? M.FarN + 1 : 0;
		if (Sx >= M.EndS - 1e-9 || M.FarN >= 3)
		{
			Release(D, M, false, false, Sx >= M.EndS - 1e-9 ? TEXT("the carry's end") : TEXT("the sim's man went on without it"));
			return;
		}
	}
	if (M.Phase == 2 || M.Phase == 3)
	{
		// a pancaked man: up when his stun is out (or the sim has him up first)
		const bool bSimUp = S.isLive() && !M.E->pancaked && Tr > M.TRel + 0.5;
		if (Tr >= M.DownUntil - 1e-9 || bSimUp)
		{
			++PlayPancakeUps;
			Release(D, M, true, true, bSimUp && Tr < M.DownUntil ? TEXT("up (the sim's)") : TEXT("up"));
			return;
		}
		if (M.Phase == 2)
		{
			if (!M.bGuTried && Tr >= M.DownUntil - 3.0) SetUpGetUp(M);
			if (M.Gu.IsValid() && Tr >= M.GuT0 - 1e-9)
			{
				// (no residual: the get-up is laid on him as he lies, the pose shown taken into its frame as it is - PinSim's snapshot)
				FBkPlace To;
				BkPlaceGetUp(M, Tr, To);
				M.ResOff = FVector::ZeroVector;
				M.ResYaw = 0.f;
				M.ResDur = 0.0;
				M.Phase = 3;
				BkApply(M, A, Tr, To, M.Gu.Get(), M.GuG, 2, true);
				return;
			}
			// riding his path to its end (the sim's), then lying where it left him: nobody moves him
			FBkPlace P;
			BkPlacePath(M, Tr, P);
			BkApply(M, A, Tr, P, M.Seq.Get(), M.G, 1);
			return;
		}
		FBkPlace P;
		BkPlaceGetUp(M, Tr, P);
		BkApply(M, A, Tr, P, M.Gu.Get(), M.GuG, 2);
		return;
	}
	FBkPlace P;
	BkPlacePath(M, Tr, P);
	BkApply(M, A, Tr, P, M.Seq.Get(), M.G, kBkPinUp);
}

#endif // __has_include("Sim/BlockCaps.h")
