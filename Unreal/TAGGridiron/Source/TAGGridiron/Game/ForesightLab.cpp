// The foresight experiment (ForesightLab.h). Pass A is the play as the live game showed it (its frames recorded as they
// were drawn); pass B renders the men in the action again from the play's recording, every capture chosen, placed and
// timed before the first frame, played at its own rate with its root carrying the body, the ball flown to the hand that
// meets it. None of the live path's compensations is used in B: no key time-warp, no mid-windup entry, no catch hold or
// seat, no reach / secure IK, no ball bend or attach ease, no paired-tackle anchor drive or fall placement on the sim spot,
// no one-shot cut rules. The men between their scenes run on motion matching from the recording's exact future.
#include "Game/ForesightLab.h"

#include "Game/MatchDirector.h"
#include "Game/TackleMomentum.h"
#include "Render/Athlete.h"
#include "Render/Coords.h"
#include "UI/GridironOverlay.h"
#include "Sim/CatchDiveCaps.h"
#include "Sim/Game.h"
#include "Sim/PlaySim.h"

#include "Animation/AnimSequence.h"
#include "CineCameraActor.h"
#include "CineCameraComponent.h"
#include "Components/SkeletalMeshComponent.h"
#include "Dom/JsonObject.h"
#include "Engine/Engine.h"
#include "Engine/StaticMeshActor.h"
#include "Engine/World.h"
#include "GameFramework/PlayerController.h"
#include "HAL/FileManager.h"
#include "InputCoreTypes.h"
#include "Kismet/GameplayStatics.h"
#include "Misc/CommandLine.h"
#include "Misc/FileHelper.h"
#include "Misc/Parse.h"
#include "Misc/Paths.h"
#include "UnrealClient.h"
#include "UObject/ObjectKey.h"

using namespace TagCoords;

namespace
{
	TUniquePtr<FForesightLab> GLab;
	constexpr double FsStep = 1.0 / 60.0;
	constexpr double FsFrame = 1.0 / 30.0;
	const TCHAR* const FsTypes[] = {TEXT("catch"), TEXT("catchtackle"), TEXT("run"), TEXT("sack"), TEXT("int"), TEXT("miss")};

	FVector Flat(const FVector& V) { return FVector(V.X, V.Y, 0.0); }
	float YawOf(const FVector& V) { return static_cast<float>(FMath::RadiansToDegrees(FMath::Atan2(V.Y, V.X))); }
	float DYaw(float From, float To) { return FMath::FindDeltaAngleDegrees(From, To); }
	FVector Rot(float Yaw, const FVector& V) { return FRotator(0.f, Yaw, 0.f).RotateVector(V); }

	// ---- a capture's bones from its own data (the root as raw track, as CatchContactT / ThrowReleaseMeasure read them)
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
	/** Where the evaluated pose keeps the root (the captures are root locked: their root motion moves the actor). */
	FTransform RootLockOf(const UAnimSequence* Seq)
	{
		if (Seq->RootMotionRootLock == ERootMotionRootLock::AnimFirstFrame) return LocalOf(Seq, 0, 0.0);
		if (Seq->RootMotionRootLock == ERootMotionRootLock::Zero) return FTransform::Identity;
		const TArray<FTransform>& Ref = Seq->GetSkeleton()->GetReferenceSkeleton().GetRefBonePose();
		return Ref.Num() ? Ref[0] : FTransform::Identity;
	}

	/**
	 * A capture in a scene's frame: where AAthlete::TickScene puts the actor at clip time C of a scene begun at clip time S
	 * (anchor at the origin, yaw 0) - Crel^-1 * RM(S, C) * Crel - and where a bone of the visible body is then (the locked
	 * pose's bone through the visible mesh's own transform, scale included). World = anchor + yaw-rotated.
	 */
	struct FFsClip
	{
		const UAnimSequence* Seq = nullptr;
		FTransform Crel = FTransform::Identity, CrelFull = FTransform::Identity, Lock = FTransform::Identity;
		double S = 0.0;
		FFsClip() = default;
		FFsClip(const UAnimSequence* InSeq, const FTransform& InCrel, const FTransform& InCrelFull, double InS)
			: Seq(InSeq), Crel(InCrel), CrelFull(InCrelFull), S(InS)
		{
			if (Seq) Lock = RootLockOf(Seq);
		}
		bool Ok() const { return Seq && Seq->GetSkeleton(); }
		double Len() const { return Seq ? Seq->GetPlayLength() : 0.0; }
		double Clamp(double C) const { return FMath::Clamp(C, S, FMath::Max(S, Len() - 1.0 / 30.0)); }
		FTransform Actor(double C) const
		{
			const FTransform RM = Seq->ExtractRootMotionFromRange(S, Clamp(C), FAnimExtractContext(0.0, true));
			return Crel.Inverse() * RM * Crel;
		}
		FVector Root(double C) const { return Actor(C).GetLocation(); }
		float Yaw(double C) const { return static_cast<float>(Actor(C).Rotator().Yaw); }
		FVector Point(int32 B, double C) const
		{
			if (B == INDEX_NONE) return Root(C);
			const double Cc = FMath::Clamp(C, 0.0, Len());
			const FTransform Cs = RawCS(Seq, B, Cc) * LocalOf(Seq, 0, Cc).Inverse() * Lock;
			return Actor(C).TransformPosition(CrelFull.TransformPosition(Cs.GetLocation()));
		}
		FVector Vel(double C) const
		{
			const double A = Clamp(C - 0.1), B = Clamp(C + 0.1);
			return B - A > 1e-3 ? (Root(B) - Root(A)) / (B - A) : FVector::ZeroVector;
		}
		/** The way his hips face at C, scene frame (from the thighs: UE's Y is to the right of X). */
		float BodyYaw(double C) const
		{
			const int32 L = BoneOf(Seq, TEXT("thigh_l")), R = BoneOf(Seq, TEXT("thigh_r"));
			if (L == INDEX_NONE || R == INDEX_NONE) return Yaw(C);
			const FVector Rt = Flat(Point(R, C) - Point(L, C));
			return Rt.Size() > 1.0 ? YawOf(FVector(Rt.Y, -Rt.X, 0.0)) : Yaw(C);
		}
		/** The way he travels at C (his facing when he hardly moves), scene frame. */
		float Heading(double C, float* OutSpeed = nullptr) const
		{
			const FVector V = Flat(Vel(C));
			if (OutSpeed) *OutSpeed = static_cast<float>(V.Size());
			return V.Size() > 100.0 ? YawOf(V) : BodyYaw(C);
		}
		/** Two hands at C: their middle when they are together (a two-hand catch), else the one further out. */
		FVector Hands(double C) const
		{
			const FVector L = Point(BoneOf(Seq, TEXT("hand_l")), C), R = Point(BoneOf(Seq, TEXT("hand_r")), C);
			if (FVector::Dist(L, R) < 35.0) return (L + R) * 0.5;
			const FVector Rt = Root(C);
			return FVector::DistSquared2D(L, Rt) > FVector::DistSquared2D(R, Rt) ? L : R;
		}
		/** Where he comes to rest (FallRootTravel's rule: the root moves under 10 cm over half a second), from S + 0.4. */
		double RestAt() const
		{
			const double End = FMath::Max(S, Len() - 1.0 / 30.0);
			for (double T = S + 0.4; T + 0.5 <= End; T += 1.0 / 15.0)
				if (FVector::Dist2D(Root(T), Root(T + 0.5)) < 10.0) return T;
			return End;
		}
	};
	FTransform SceneXf(const FVector& Anchor, float Yaw) { return FTransform(FRotator(0.f, Yaw, 0.f), FVector(Anchor.X, Anchor.Y, 0.0)); }
	FVector WorldOf(const FVector& Anchor, float Yaw, const FVector& P) { return FVector(Anchor.X, Anchor.Y, 0.0) + Rot(Yaw, P); }

	/** Man 2's scene frame from man 1's, for two parts of one capture begun at the same clip time S, IF the two raw root
	 *  tracks shared the capture's world. They do not (the retargeted pack keeps each man's root on its own: handoffs came
	 *  out 3.3 m off, tackle pairs on one spot), so the stored relations are used; this is kept for the comparison log. */
	FTransform PairFrame(const UAnimSequence* S1, const FTransform& Crel1, const UAnimSequence* S2, const FTransform& Crel2, double S, const FTransform& F1)
	{
		const FTransform K1 = LocalOf(S1, 0, S).Inverse() * RootLockOf(S1) * Crel1;
		const FTransform K2 = LocalOf(S2, 0, S).Inverse() * RootLockOf(S2) * Crel2;
		const FTransform F2 = K2.Inverse() * K1 * F1;
		return FTransform(FRotator(0.f, F2.Rotator().Yaw, 0.f), FVector(F2.GetLocation().X, F2.GetLocation().Y, 0.0));
	}

	/** A two-man interception's receiver frame from the defender's (pack_turnovers.json: the receiver Rx m to the
	 *  defender's left, Ry m behind him at the catch, turned RYaw deg to the left of him; the captures' root tracks are not
	 *  one world, as the handoffs' are not). */
	FTransform IntReceiverFrame(const FFsClip& GD, const FTransform& FD, const FFsClip& GR, const FAthleteAssets::FPackInt& I)
	{
		const FTransform XD = GD.Actor(I.T) * FD;
		const float DY = static_cast<float>(XD.Rotator().Yaw);
		const FVector RPos = Flat(XD.GetLocation()) + Rot(DY, FVector(-I.Ry * 100.0, -I.Rx * 100.0, 0.0));
		const float Y = DYaw(GR.Yaw(I.T), DY - I.RYaw);
		return SceneXf(RPos - Rot(Y, Flat(GR.Root(I.T))), Y);
	}

	/** A throw capture's release (the hand's top in the 0.1 s up to its fastest frame: ThrowReleaseMeasure's Rel), its
	 *  windup onset (the start of the last run of the hand faster than 1 m/s off the pelvis before it) and the root's
	 *  speed around the release (cm/s). Kept per clip. */
	struct FFsThrow { float Rel = -1.f, Onset = -1.f, Speed = 0.f; };
	FFsThrow MeasureThrow(const UAnimSequence* Seq)
	{
		static TMap<FObjectKey, FFsThrow> Seen;
		if (!Seq) return FFsThrow();
		if (const FFsThrow* Hit = Seen.Find(FObjectKey(Seq))) return *Hit;
		FFsThrow Out;
		const int32 HR = BoneOf(Seq, TEXT("hand_r")), Pv = BoneOf(Seq, TEXT("pelvis"));
		if (HR != INDEX_NONE && Pv != INDEX_NONE)
		{
			const double Len = Seq->GetPlayLength(), Dt = 1.0 / 30.0;
			TArray<FVector> H;
			TArray<float> Zs, Vs;
			for (double T = 0.0; T <= Len - Dt + 1e-4; T += Dt)
			{
				const FVector Hw = RawCS(Seq, HR, T).GetLocation();
				H.Add(Hw - RawCS(Seq, Pv, T).GetLocation());
				Zs.Add(static_cast<float>(Hw.Z - RawCS(Seq, 0, T).GetLocation().Z));
				Vs.Add(H.Num() > 1 ? static_cast<float>(FVector::Dist(H.Last(), H[H.Num() - 2]) / Dt) : 0.f);
			}
			int32 KP = -1;
			float BestV = -1.f;
			for (int32 k = 1; k < Vs.Num(); ++k) if (Vs[k] > BestV) { BestV = Vs[k]; KP = k; }
			if (KP > 0)
			{
				int32 KR = KP;
				for (int32 k = FMath::Max(0, KP - 3); k <= KP; ++k) if (Zs[k] > Zs[KR] + 2.f) KR = k;
				Out.Rel = static_cast<float>(KR * Dt);
				// the windup's start: the hand at its stillest (the ball held at the set) in the 0.9 s to 0.2 s before the release
				int32 K0 = FMath::Max(1, KR - 6);
				for (int32 k = FMath::Max(1, KR - 27); k <= KR - 6; ++k) if (Vs[k] < Vs[K0]) K0 = k;
				Out.Onset = FMath::Min(static_cast<float>(K0 * Dt), FMath::Max(0.f, Out.Rel - 0.2f));
				const double A = FMath::Max(0.0, static_cast<double>(Out.Rel) - 0.2), B = FMath::Min(Len, static_cast<double>(Out.Rel) + 0.2);
				if (B - A > 0.05) Out.Speed = static_cast<float>(Flat(Seq->ExtractRootMotionFromRange(A, B, FAnimExtractContext(0.0, true)).GetTranslation()).Size() / (B - A));
			}
		}
		Seen.Add(FObjectKey(Seq), Out);
		return Out;
	}

	/** A capture that puts its man on the turf (its hips under 45 cm at some frame: pack_index.json "pzmin"). */
	bool GoesDown(const FString& Name)
	{
		const TSharedPtr<FJsonObject>* E = FAthleteAssets::Get().PackIndex.Find(Name);
		double Z = 1.0;
		return E && E->IsValid() && (*E)->TryGetNumberField(TEXT("pzmin"), Z) && Z < 0.45;
	}
	const UAnimSequence* SeqOf(const UAnimationAsset* A) { return Cast<UAnimSequence>(A); }
	FString ClipName(const FString& Telemetry)
	{
		FString S = Telemetry;
		int32 At = INDEX_NONE;
		if (S.FindChar(TEXT(':'), At)) S.RightChopInline(At + 1);
		if (S.FindChar(TEXT('@'), At)) S.LeftInline(At);
		return S;
	}
}

// ------------------------------------------------------------------ the data
/** One man on one sim step. */
struct FFsEntStep
{
	tag::V2 Pos, Vel, Want;
	float Face = 0.f, AnimT = 0.f, Stun = 0.f, LinePush = 0.f, MoveSide = 0.f;
	uint8 Anim = 0, State = 0, Move = 0;
	int16 Engaged = -1;
	bool bBall = false, bWrap = false;
};
/** One sim step (60 Hz). */
struct FFsStep
{
	double T = 0.0;
	TArray<FFsEntStep> E;
	uint8 BallMode = 0;
	tag::V3 BallPos, BallVel;
	int16 Holder = -1;
	bool bPending = false, bPendShovel = false, bThrown = false, bDropDone = false, bWrapEnd = false;
	double PendAt = -1.0, DropDoneT = 0.0, MeshDoneT = -1.0, WrapSecs = 0.0;
	int16 PendTgt = -1, QbLook = -1;
	int8 PendStyle = 0;
	int32 ReadIdx = 0;
	tag::V2 WrapSpot;
};
/** A sim event, with both men and the ball where they were on its step. */
struct FFsEvent
{
	double T = 0.0;
	FString Type, Note;
	int16 A = -1, B = -1;
	int32 Step = 0;
	tag::V2 APos, BPos;
	tag::V3 Ball;
};

struct FForesightLab::FTrace
{
	uint64 Serial = 0;
	int32 Dir = 1, Q = 0;
	double Los = 0.0, Clock = 0.0, WhistleT = 0.0;
	TArray<tag::Player*> P;
	TArray<bool> bOffense, bLine;
	TArray<float> VMax;
	TArray<FString> Role;
	TArray<FFsStep> S;
	TArray<FFsEvent> Ev;
	int32 SeenEv = 0;
	int32 Qb = -1, RunKind = 0;
	bool bGun = false, bRun = false, bMeshOn = false, bMesh = false;
	tag::PlaySim::Mesh Mesh;
	int32 FcFate0 = 0;
	tag::PlayKind Kind = tag::PlayKind::Run;
	bool bComplete = false, bIntercepted = false;
	int32 Yards = 0;
	FString End;

	int32 StepAt(double T) const
	{
		int32 Lo = 0, Hi = S.Num() - 1;
		if (Hi < 0) return 0;
		if (T <= S[0].T) return 0;
		while (Lo < Hi)
		{
			const int32 Mid = (Lo + Hi + 1) / 2;
			if (S[Mid].T <= T) Lo = Mid; else Hi = Mid - 1;
		}
		return Lo;
	}
	double AlphaAt(double T, int32 I) const
	{
		if (I + 1 >= S.Num() || T <= S[I].T) return 0.0;
		return FMath::Clamp((T - S[I].T) / FMath::Max(1e-6, S[I + 1].T - S[I].T), 0.0, 1.0);
	}
	FVector ToW(const tag::V2& V) const { return ToWorld(V.x, V.y, Dir); }
	FVector VToW(const tag::V2& V) const { return Dir > 0 ? FVector(V.x, -V.y, 0.0) * YD : FVector(-V.x, V.y, 0.0) * YD; }
	FVector PosW(int32 E, double T) const
	{
		const int32 I = StepAt(T);
		const double A = AlphaAt(T, I);
		const FVector P0 = ToW(S[I].E[E].Pos);
		return A > 0.0 ? FMath::Lerp(P0, ToW(S[I + 1].E[E].Pos), A) : P0;
	}
	FVector VelW(int32 E, double T) const { return VToW(S[StepAt(T)].E[E].Vel); }
	FVector WantW(int32 E, double T) const { return VToW(S[StepAt(T)].E[E].Want); }
	float FaceW(int32 E, double T) const { return FaceToYaw(S[StepAt(T)].E[E].Face, Dir); }
	float SpeedCm(int32 E, double T) const { return static_cast<float>(VelW(E, T).Size2D()); }
	float HeadingW(int32 E, double T) const { const FVector V = VelW(E, T); return V.Size2D() > 100.0 ? YawOf(V) : FaceW(E, T); }
	FVector BallW(double T) const
	{
		const int32 I = StepAt(T);
		const double A = AlphaAt(T, I);
		const tag::V3& B0 = S[I].BallPos;
		const FVector P0 = ToWorld(B0.x, B0.y, Dir, B0.z);
		if (A <= 0.0) return P0;
		const tag::V3& B1 = S[I + 1].BallPos;
		return FMath::Lerp(P0, ToWorld(B1.x, B1.y, Dir, B1.z), A);
	}
	FVector BallVelW(double T) const
	{
		const tag::V3& V = S[StepAt(T)].BallVel;
		return Dir > 0 ? FVector(V.x, -V.y, V.z) * YD : FVector(-V.x, V.y, V.z) * YD;
	}
	int32 Find(const TCHAR* Type, int32 From = 0) const
	{
		for (int32 i = FMath::Max(0, From); i < Ev.Num(); ++i) if (Ev[i].Type == Type) return i;
		return -1;
	}
	/** The first wrap or tackle on carrier C at or after T. */
	int32 TackleOn(int32 C, double T) const
	{
		for (int32 i = 0; i < Ev.Num(); ++i)
			if ((Ev[i].Type == TEXT("wrap") || Ev[i].Type == TEXT("tackle")) && Ev[i].B == C && Ev[i].T >= T - 1e-6) return i;
		return -1;
	}
	double EndT() const { return S.Num() ? S.Last().T : 0.0; }
	int32 IdOf(int32 E) const { return P.IsValidIndex(E) && P[E] ? P[E]->id : -1; }
	int32 NumOf(int32 E) const { return P.IsValidIndex(E) && P[E] ? P[E]->number : -1; }
};

/** One man as drawn on one frame. */
struct FFsAth
{
	int32 Id = 0;
	FTransform Actor = FTransform::Identity, Mesh = FTransform::Identity;
	TArray<FQuat4f> Rot;
	TArray<FVector3f> Pos;
};
struct FFsFrame
{
	double T = 0.0;
	FTransform Ball = FTransform::Identity;
	bool bBall = false;
	TArray<FFsAth> Ath;
};
struct FForesightLab::FFilm
{
	uint64 Serial = 0;
	TArray<FFsFrame> F;
	double WhistleT = -1.0, PostSecs = 0.0, LastT = 0.0;
};

/** One man measured on one frame (from the body as drawn). */
struct FFsMan
{
	int32 Id = 0;
	FVector HL = FVector::ZeroVector, HR = FVector::ZeroVector, Mid = FVector::ZeroVector, Pel = FVector::ZeroVector, FL = FVector::ZeroVector, FR = FVector::ZeroVector;
	FVector4f Sph[4];
	int32 NSph = 0;
	float FootZ = 8.f;  // (the planted threshold for the bones FL / FR are: the ball of the foot 8 cm, the ankle 15)
	FString Anim;
	float KeyT = -1.f, ClipT = -1.f, Rate = 1.f;
	bool bThrow = false;
	TWeakObjectPtr<const UAnimationAsset> ThrowClip;
};
struct FFsMeterFrame
{
	double T = 0.0;
	FVector Ball = FVector::ZeroVector;
	TArray<FFsMan> M;
	const FFsMan* Find(int32 Id) const { return M.FindByPredicate([Id](const FFsMan& X) { return X.Id == Id; }); }
};
struct FForesightLab::FMeter
{
	TArray<FFsMeterFrame> F;
	int32 FrameAt(double T) const
	{
		for (int32 i = 0; i < F.Num(); ++i) if (F[i].T >= T - 1e-6) return i;
		return F.Num() - 1;
	}
};

struct FForesightLab::FScene
{
	int32 Man = -1;              // index into Men
	FString What, Clip;
	TWeakObjectPtr<UAnimSequence> Seq;
	double ClipS = 0.0, ClipK = 0.0, ClipEnd = 0.0;
	double WallS = 0.0, WallK = 0.0, WallEnd = 0.0;
	bool bHold = false, bLoop = false, bEaseOnly = false;
	FVector Anchor = FVector::ZeroVector;
	float Yaw = 0.f;
	float PlanWarpCm = 0.f, PlanWarpDeg = 0.f;    // from the recording: where he was at its start against where it starts
	bool bLead = false;
	float Lead = 0.f;                              // seconds it starts before the sim decided the action
	int32 SyncBone = INDEX_NONE;                   // the bone placed at ClipK (INDEX_NONE: the root; -2 the hands)
	FVector PlanSyncW = FVector::ZeroVector;
	bool bCatchPoint = false;
	FVector CatchPoint = FVector::ZeroVector;      // the ball meets him here (a catch, an interception, a handoff)
	float EndShift = 0.f;                          // ... that far from the sim's ball
	float RestCm = -1.f;                           // a fall's capture comes to rest this far from the sim's spot
	FVector SpotW = FVector::ZeroVector;
	FString Note;
	// runtime
	bool bStarted = false, bSyncSeen = false;
	FVector W0 = FVector::ZeroVector;
	float WYaw0 = 0.f, EaseCm = -1.f, HandBackCm = -1.f, SyncErrCm = -1.f;
};

struct FForesightLab::FMan
{
	int32 Ent = -1;
	tag::Player* P = nullptr;
	int32 Id = 0;
	FString Why;
	double Win0 = 0.0;
	TArray<int32> Sc;
	TWeakObjectPtr<AAthlete> B;
	FTransform Crel = FTransform::Identity, CrelFull = FTransform::Identity;
	bool bTaken = false, bLine = false;
	int32 Cur = -1;
	double DownSecs = 0.0, DownM = 0.0;
};

class FForesightLab::Recorder
{
public:
	TUniquePtr<FTrace> Tr;
	TUniquePtr<FFilm> Film;
	TUniquePtr<FMeter> Meter;
	TMap<const tag::Ent*, int16> Index;
};

// ------------------------------------------------------------------ the hooks
FForesightLab* FForesightLab::Get() { return GLab.Get(); }

bool FForesightLab::Boot(AMatchDirector* D)
{
	const TCHAR* Cmd = FCommandLine::Get();
	FString Val;
	const bool bOn = FParse::Param(Cmd, TEXT("TagForesight")) || FParse::Value(Cmd, TEXT("TagForesight="), Val, false) || FParse::Value(Cmd, TEXT("TagForesightFilm="), Val, false);
	if (!bOn || !D) return false;
	if (!GLab) GLab = MakeUnique<FForesightLab>(D);
	// (another start mode starts the match: the same-seed play log check runs under -TagHitStopTest -TagNoHitStop)
	if (FParse::Param(Cmd, TEXT("TagHitStopTest")) || FParse::Param(Cmd, TEXT("TagHighlights"))) return false;
	double QLen = 300.0;
	FParse::Value(Cmd, TEXT("TagQuarterLen="), QLen);
	int32 Wx = 1, Home = 3, Away = 7;
	FParse::Value(Cmd, TEXT("TagWeather="), Wx);
	FParse::Value(Cmd, TEXT("TagHome="), Home);
	FParse::Value(Cmd, TEXT("TagAway="), Away);
	if (D->Overlay) D->Overlay->SetBroadcastOnly(true);
	D->StartMatch(Home, Away, false, true, Wx, !FParse::Param(Cmd, TEXT("TagDay")), QLen);
	GLab->HookSim(*D);
	return true;
}

bool FForesightLab::WantsPlay(AMatchDirector* D)
{
	FForesightLab* L = Get();
	if (!L || !D || !D->Sim || !D->Sim->result || D->bTwoPoint || D->bPlaceKick || D->bLiveReturn) return false;
	const Recorder& R = *L->Rec;
	// (not while the capture library is still streaming in: B's choice would be from a part of it)
	if (FAthleteAssets::Get().bPackLoading) return false;
	if (!R.Tr || !R.Film || !R.Meter || R.Tr->Serial != D->Sim->serial || R.Tr->S.Num() < 30 || R.Tr->S[0].T > 1.5 * FsStep || R.Film->F.Num() < 10) return false;
	const FString Type = L->Classify(*D);
	if (Type.IsEmpty()) return false;
	L->PlayType = Type;
	if (!L->BeginPlay(*D)) return false;
	return true;
}

void FForesightLab::TickState(AMatchDirector* D, float Dt)
{
	if (FForesightLab* L = Get(); L && D) L->Tick(*D, Dt);
	else if (D) { D->State = EMatchState::Post; D->ApplyPlay(); }
}

FForesightLab::FForesightLab(AMatchDirector* D) : Dir_(D)
{
	Rec = MakeUnique<Recorder>();
	const TCHAR* Cmd = FCommandLine::Get();
	FString V;
	FParse::Value(Cmd, TEXT("TagForesight="), V, false);
	TArray<FString> Parts;
	V.ParseIntoArray(Parts, TEXT(","));
	bool bWide = false;
	for (FString P : Parts)
	{
		P.TrimStartAndEndInline();
		P.ToLowerInline();
		if (P.StartsWith(TEXT("n="))) PerType = FMath::Clamp(FCString::Atoi(*P.Mid(2)), 1, 50);
		else if (P == TEXT("wide")) bWide = true;
		else if (P == TEXT("tight")) bTight = true;
		else for (const TCHAR* K : FsTypes) if (P == K) Types.Add(P);
	}
	if (Types.IsEmpty()) for (const TCHAR* K : FsTypes) Types.Add(K);
	bFilm = FParse::Value(Cmd, TEXT("TagForesightFilm="), FilmDir, false) && !FilmDir.IsEmpty();
	if (bFilm)
	{
		FilmDir.ReplaceInline(TEXT("\\"), TEXT("/"));
		IFileManager::Get().MakeDirectory(*FilmDir, true);
		if (!bWide) bTight = true; // (filmed close by default: hands and ball; -TagForesight=...,wide for the side-on)
	}
	PostTick = FWorldDelegates::OnWorldPostActorTick.AddRaw(this, &FForesightLab::OnPostActorTick);
	UE_LOG(LogTemp, Display, TEXT("TAG foresight lab on: types %s, %d plays each, %s%s"), *FString::Join(Types.Array(), TEXT(",")), PerType,
		bFilm ? *FString::Printf(TEXT("filming to %s"), *FilmDir) : TEXT("viewing (SPACE next pass, S speed, C wide/tight)"), bTight ? TEXT(", tight camera") : TEXT(""));
}

FForesightLab::~FForesightLab()
{
	FWorldDelegates::OnWorldPostActorTick.Remove(PostTick);
}

void FForesightLab::HookSim(AMatchDirector& D)
{
	if (!D.Game) return;
	const uint64 G = static_cast<uint64>(reinterpret_cast<UPTRINT>(D.Game.get()));
	if (bSimHooked && HookedGame == G) return;
	bSimHooked = true;
	HookedGame = G;
	// (an observer only: Game::makePlay copies it into every play, PlaySim::step calls it after each step - const)
	D.Game->onSimStep = [this](const tag::PlaySim& S) { OnSimStep(S); };
	// (a play already made and not yet stepped gets it too)
	if (D.Sim && !D.Sim->onStep && D.Sim->t == 0.0) D.Sim->onStep = D.Game->onSimStep;
	UE_LOG(LogTemp, Display, TEXT("TAG foresight: sim observer on"));
}

// ------------------------------------------------------------------ recording (pass A)
void FForesightLab::OnSimStep(const tag::PlaySim& S)
{
	AMatchDirector* D = Dir_.Get();
	if (!D || D->Sim.get() != &S || S.isReturn() || S.isPlaceKick() || !S.cfg.offPlay) return;
	Recorder& R = *Rec;
	if (!R.Tr || R.Tr->Serial != S.serial)
	{
		R.Tr = MakeUnique<FTrace>();
		R.Index.Reset();
		FTrace& T = *R.Tr;
		T.Serial = S.serial;
		T.Dir = D->Dir;
		T.Los = S.los;
		T.Q = D->Game ? D->Game->q : 0;
		T.Clock = D->Game ? D->Game->clock : 0.0;
		for (int32 i = 0; i < static_cast<int32>(S.ents.size()); ++i)
		{
			const tag::Ent* E = S.ents[i];
			R.Index.Add(E, static_cast<int16>(i));
			T.P.Add(E->p);
			T.bOffense.Add(E->side == tag::Side::Off);
			T.bLine.Add(E->isOL || E->isDL);
			T.VMax.Add(static_cast<float>(E->vmax));
			T.Role.Add(UTF8_TO_TCHAR(E->role.c_str()));
			if (E == S.qb) T.Qb = i;
		}
		T.bRun = S.cfg.offPlay->type == tag::PlayType::Run && S.cfg.offPlay->run;
		if (T.bRun) T.RunKind = S.cfg.offPlay->run->style == tag::RunStyle::Draw ? 2 : S.cfg.offPlay->run->style == tag::RunStyle::Stretch ? 1 : 0;
		T.bMeshOn = S.meshOn();
		T.bGun = S.qb && S.qb->pos.x < S.los - 2.5;
	}
	FTrace& T = *R.Tr;
	auto Idx = [&R](const tag::Ent* E) -> int16 { const int16* I = E ? R.Index.Find(E) : nullptr; return I ? *I : static_cast<int16>(-1); };
	FFsStep& St = T.S.AddDefaulted_GetRef();
	St.T = S.t;
	St.E.SetNum(static_cast<int32>(S.ents.size()));
	for (int32 i = 0; i < static_cast<int32>(S.ents.size()); ++i)
	{
		const tag::Ent* E = S.ents[i];
		FFsEntStep& X = St.E[i];
		X.Pos = E->pos;
		X.Vel = E->vel;
		X.Want = E->want;
		X.Face = static_cast<float>(E->face);
		X.Anim = static_cast<uint8>(E->anim);
		X.AnimT = static_cast<float>(E->animT);
		X.State = static_cast<uint8>(E->state);
		X.Stun = static_cast<float>(E->stun);
		X.Engaged = Idx(E->engaged);
		X.LinePush = static_cast<float>(E->linePush);
		X.Move = static_cast<uint8>(E->move);
		X.MoveSide = static_cast<float>(E->moveSide);
		X.bBall = E->hasBall;
		X.bWrap = S.inWrap(E);
	}
	St.BallMode = static_cast<uint8>(S.ball.mode);
	St.BallPos = S.ball.pos;
	St.BallVel = S.ball.vel;
	St.Holder = Idx(S.ball.holder);
	if (S.pendingThrow)
	{
		St.bPending = true;
		St.PendAt = S.pendingThrow->at;
		St.PendTgt = Idx(S.pendingThrow->tgt);
		St.PendStyle = static_cast<int8>(S.pendingThrow->style);
		St.bPendShovel = S.pendingThrow->shovel;
	}
	St.bThrown = S.passThrown;
	St.bDropDone = S.dropDone;
	St.DropDoneT = S.dropDoneT;
	St.QbLook = Idx(S.qbLook);
	St.ReadIdx = static_cast<int32>(S.readIdx);
	St.MeshDoneT = S.meshDoneT;
	St.bWrapEnd = false; // (no moving pile since the tackles are committed at reach time: PlaySim::tks)
	// (the run's exchange as the sim fixed it at the snap: read, never asked for - PlaySim::mesh() fixes it on its first call)
	if (!T.bMesh && S.mesh_.ok) { T.Mesh = S.mesh_; T.bMesh = true; }
	for (int32 i = T.SeenEv; i < static_cast<int32>(S.events.size()); ++i)
	{
		const tag::PlayEvent& E = S.events[i];
		FFsEvent& X = T.Ev.AddDefaulted_GetRef();
		X.T = E.t;
		X.Type = UTF8_TO_TCHAR(E.type.c_str());
		X.Note = UTF8_TO_TCHAR(E.note.c_str());
		X.A = Idx(E.a);
		X.B = Idx(E.b);
		X.Step = T.S.Num() - 1;
		if (E.a) X.APos = E.a->pos;
		if (E.b) X.BPos = E.b->pos;
		X.Ball = S.ball.pos;
	}
	T.SeenEv = static_cast<int32>(S.events.size());
}

void FForesightLab::OnPostActorTick(UWorld* World, ELevelTick, float Dt)
{
	AMatchDirector* D = Dir_.Get();
	if (!D || D->GetWorld() != World) return;
	HookSim(*D);
	if (bFilm && D->Game && D->Game->isFinal() && D->State == EMatchState::Final)
	{
		UE_LOG(LogTemp, Display, TEXT("TAG foresight done: the game is over (%d plays shown)"), PlayNo);
		FPlatformMisc::RequestExit(false);
		return;
	}
	if ((D->State == EMatchState::Live || D->State == EMatchState::Post) && D->Sim && Rec->Tr && Rec->Tr->Serial == D->Sim->serial)
	{
		if (!Rec->Film || Rec->Film->Serial != D->Sim->serial)
		{
			Rec->Film = MakeUnique<FFilm>();
			Rec->Film->Serial = D->Sim->serial;
			Rec->Meter = MakeUnique<FMeter>();
		}
		RecordFilmFrame(*D, Dt);
	}
	if (D->State == EMatchState::Foresight && Phase == 3 && MeterB && !bMeasuredB) SampleFrame(*D, *MeterB, false, FrameClock);
}

void FForesightLab::RecordFilmFrame(AMatchDirector& D, float Dt)
{
	FFilm& F = *Rec->Film;
	// the time the frame shows, on the sim's clock: live, the bodies are drawn Alpha of the way between the sim's last two
	// steps (SyncPlay); after the whistle the clock runs on from the last step
	double T;
	if (D.State == EMatchState::Live)
		T = D.Sim->t - (1.0 - FMath::Clamp(static_cast<double>(D.Acc) / FsStep, 0.0, 1.0)) * FsStep;
	else
	{
		if (F.WhistleT < 0.0) F.WhistleT = D.Sim->t;
		F.PostSecs += Dt;
		T = F.WhistleT + F.PostSecs;
	}
	if (F.F.Num() && T < F.LastT + 1.0 / 61.0) return; // (60 Hz at most)
	if (F.F.Num() > 60 * 40) return;
	F.LastT = T;
	FFsFrame& Fr = F.F.AddDefaulted_GetRef();
	Fr.T = T;
	if (D.Ball)
	{
		Fr.Ball = D.Ball->GetActorTransform();
		Fr.bBall = !D.Ball->IsHidden();
	}
	TArray<FTransform> Local;
	for (const auto& KV : D.Athletes)
	{
		const AAthlete* A = KV.Value;
		FTransform W;
		if (!A || A->IsHidden() || !A->CaptureReplayPose(W, Local)) continue;
		FFsAth& X = Fr.Ath.AddDefaulted_GetRef();
		X.Id = KV.Key;
		X.Actor = A->GetActorTransform();
		X.Mesh = W;
		X.Rot.SetNumUninitialized(Local.Num());
		X.Pos.SetNumUninitialized(Local.Num());
		for (int32 i = 0; i < Local.Num(); ++i)
		{
			X.Rot[i] = FQuat4f(Local[i].GetRotation());
			X.Pos[i] = FVector3f(Local[i].GetTranslation());
		}
	}
	SampleFrame(D, *Rec->Meter, true, T);
}

void FForesightLab::SampleFrame(AMatchDirector& D, FMeter& M, bool bLive, double T)
{
	FFsMeterFrame& Fr = M.F.AddDefaulted_GetRef();
	Fr.T = T;
	Fr.Ball = D.Ball ? D.Ball->GetActorLocation() : FVector::ZeroVector;
	auto Take = [&Fr](int32 Id, const AAthlete* A)
	{
		FFsMan& X = Fr.M.AddDefaulted_GetRef();
		X.Id = Id;
		A->Hands(X.HL, X.HR);
		X.Mid = A->HandsMid();
		X.Pel = A->PelvisAt();
		if (!A->BonePair(TEXT("ball_l"), TEXT("ball_r"), X.FL, X.FR)) { A->Feet(X.FL, X.FR); X.FootZ = 15.f; }
		X.NSph = A->BodySpheres(X.Sph);
		X.Anim = A->TelemetryAnim();
		X.KeyT = A->OneShotKeyT;
		X.ClipT = A->OneShotClipT();
		X.Rate = A->OneShotRateNow();
		X.bThrow = A->IsThrowing();
		X.ThrowClip = A->QBThrowShown() ? A->ShownClip() : nullptr; // (the quarterback's state machine's throw, Render/AthleteQB.cpp)
	};
	if (bLive)
	{
		for (const auto& KV : D.Athletes)
			if (const AAthlete* A = KV.Value; A && !A->IsHidden()) Take(KV.Key, A);
		return;
	}
	for (const FMan& Mn : Men)
	{
		const AAthlete* A = Mn.bTaken ? Mn.B.Get() : D.Athletes.FindRef(Mn.Id).Get();
		if (A) Take(Mn.Id, A);
	}
}

// ------------------------------------------------------------------ which plays
FString FForesightLab::Classify(AMatchDirector& D) const
{
	const FTrace& T = *Rec->Tr;
	auto Want = [this](const TCHAR* K) { return Types.Contains(K) && Taken.FindRef(K) < PerType; };
	const tag::PlayResult& Res = *D.Sim->result;
	const int32 Thr = T.Find(TEXT("throw")), Catch = T.Find(TEXT("catch")), Int = T.Find(TEXT("int")), Hand = T.Find(TEXT("handoff"));
	if (Want(TEXT("int")) && Int >= 0 && Thr >= 0 && T.Ev[Int].A >= 0) return TEXT("int");
	if (Want(TEXT("sack")) && Res.kind == tag::PlayKind::Sack && T.Qb >= 0 && T.TackleOn(T.Qb, 0.0) >= 0) return TEXT("sack");
	if (Want(TEXT("miss")))
		for (const FFsEvent& E : T.Ev)
			if ((E.Type == TEXT("broken") || E.Type == TEXT("divemiss")) && E.A >= 0 && E.B >= 0) return TEXT("miss");
	if (Catch >= 0 && Thr >= 0 && T.Ev[Catch].A >= 0 && T.Qb >= 0)
	{
		const FFsEvent& C = T.Ev[Catch];
		const int32 Tk = T.TackleOn(C.A, C.T);
		const double After = Tk >= 0 ? T.Ev[Tk].T - C.T : 99.0;
		if (Want(TEXT("catchtackle")) && After <= 2.5) return TEXT("catchtackle");
		// a set dropback: the quarterback under 1 m/s over the 0.4 s before the release
		const double Rel = T.Ev[Thr].T;
		double Sum = 0.0;
		int32 N = 0;
		for (double X = Rel - 0.4; X <= Rel + 1e-6; X += FsStep) { Sum += T.SpeedCm(T.Qb, X); ++N; }
		if (Want(TEXT("catch")) && N && Sum / N < 100.0 && After > 1.0) return TEXT("catch");
	}
	if (Want(TEXT("run")) && T.bMeshOn && T.bMesh && Hand >= 0 && T.Ev[Hand].B >= 0 && T.TackleOn(T.Ev[Hand].B, T.Ev[Hand].T) >= 0) return TEXT("run");
	return FString();
}

bool FForesightLab::BeginPlay(AMatchDirector& D)
{
	Tr = MoveTemp(Rec->Tr);
	Film = MoveTemp(Rec->Film);
	MeterA = MoveTemp(Rec->Meter);
	MeterB = MakeUnique<FMeter>();
	const tag::PlayResult& Res = *D.Sim->result;
	Tr->Kind = Res.kind;
	Tr->bComplete = Res.complete;
	Tr->bIntercepted = Res.interception;
	Tr->Yards = Res.yards;
	Tr->End = UTF8_TO_TCHAR(D.Sim->endReason.c_str());
	Tr->FcFate0 = Res.fcFate0;
	Tr->WhistleT = D.Sim->t;
	Scenes.Reset();
	Men.Reset();
	Lines.Reset();
	HiddenLive.Reset();
	bMeasuredB = false;
	PassNo = 0;
	++PlayNo;
	PlayTag = FString::Printf(TEXT("p%02d_%s"), PlayNo, *PlayType);
	EndT = FMath::Min(Film->F.Last().T, Tr->WhistleT + 1.3);
	{
		const FAthleteAssets& A = FAthleteAssets::Get();
		int32 Pairs = 0;
		for (const TArray<FAthleteAssets::FPackPair>& L : A.PackPairs) Pairs += L.Num();
		UE_LOG(LogTemp, Display, TEXT("TAG foresight families: throws set %d quick %d deep %d rollR %d rollL %d, drops SG %d UC %d, walks %d jogs %d, catches stride %d high %d low %d shoulder %d stand %d comeback %d dive %d, int one-man %d two-man %d, handoffs %d, pairs %d, strips %d, whiffs %d, stumbles %d, get-ups down %d up %d"),
			A.PackThrowsSet.Num(), A.PackThrowsQuick.Num(), A.PackThrowsDeep.Num(), A.PackThrowsRollR.Num(), A.PackThrowsRollL.Num(), A.PackDropsSG.Num(), A.PackDropsUC.Num(),
			A.QBWalks.Clips.Num(), A.QBJogs.Clips.Num(), A.PackCatchStride.Num(), A.PackCatchHigh.Num(), A.PackCatchLow.Num(), A.PackCatchOverShoulder.Num(), A.PackCatchStand.Num(),
			A.PackCatchComeback.Num(), A.PackCatchDive.Num(), A.PackIntCatch.Num(), A.PackInts.Num(), A.RepHandoffs.Num(), Pairs, A.PackStrips.Num(), A.PackWhiffs.Num(),
			A.PackStumbles.Num(), A.PackGetUpsFaceDown.Num(), A.PackGetUpsFaceUp.Num());
	}
	if (!Plan(D))
	{
		UE_LOG(LogTemp, Display, TEXT("TAG foresight %s: not planned (no capture fits the action) - the play goes on as ever"), *PlayTag);
		DestroyMen(D);
		--PlayNo;
		return false;
	}
	Taken.FindOrAdd(PlayType)++;
	BuildCamera(D);
	Phase = 1;
	Clock = 0.0;
	FilmFrame = 0;
	Dilation = 1.f;
	if (D.Overlay) D.Overlay->SetHudVisible(false);
	D.MarkCameraCut(TEXT("foresight in"));
	UE_LOG(LogTemp, Display, TEXT("TAG foresight %s: q%d %.0f s, %s, %d yd, %d men re-rendered, %d scenes, %.2f s"), *PlayTag, Tr->Q, Tr->Clock, *Tr->End, Tr->Yards, Men.Num(),
		Scenes.Num(), EndT);
	return true;
}

// ------------------------------------------------------------------ planning
int32 FForesightLab::AddMan(AMatchDirector& D, int32 Ent, const TCHAR* Why)
{
	if (Ent < 0) return -1;
	for (int32 i = 0; i < Men.Num(); ++i) if (Men[i].Ent == Ent) { Men[i].Why += FString(TEXT("+")) + Why; return i; }
	FMan& M = Men.AddDefaulted_GetRef();
	M.Ent = Ent;
	M.P = Tr->P[Ent];
	M.Id = Tr->IdOf(Ent);
	M.Why = Why;
	M.bLine = Tr->bLine[Ent];
	SpawnMan(D, M);
	return Men.Num() - 1;
}

void FForesightLab::SpawnMan(AMatchDirector& D, FMan& M)
{
	AAthlete* Live = D.Athletes.FindRef(M.Id).Get();
	const FUniform* U = Live ? UniformOf(Live) : nullptr;
	if (!U || !D.GetWorld()) return;
	const FVector At = Tr->PosW(M.Ent, 0.0);
	AAthlete* A = D.GetWorld()->SpawnActor<AAthlete>(AAthlete::StaticClass(), FTransform(FRotator(0.f, Tr->FaceW(M.Ent, 0.0), 0.f), At));
	if (!A) return;
	A->TickAfter(&D);
	A->Setup(M.P, *U);
	A->SetActorHiddenInGame(true);
	M.B = A;
	M.Crel = CrelOf(A, false);
	M.CrelFull = CrelOf(A, true);
	M.bTaken = false;
	M.Cur = -1;
	M.DownSecs = M.DownM = 0.0;
}

void FForesightLab::DestroyMen(AMatchDirector& D)
{
	for (FMan& M : Men)
	{
		if (AAthlete* A = M.B.Get()) A->Destroy();
		M.B = nullptr;
		M.bTaken = false;
		M.Cur = -1;
	}
	for (const int32 Id : HiddenLive)
		if (AAthlete* L = D.Athletes.FindRef(Id).Get()) L->SetActorHiddenInGame(false);
	HiddenLive.Reset();
}

FForesightLab::FScene& FForesightLab::NewScene(int32 Man, const TCHAR* What, const UAnimSequence* Seq)
{
	FScene& S = Scenes.AddDefaulted_GetRef();
	S.Man = Man;
	S.What = What;
	S.Seq = const_cast<UAnimSequence*>(Seq);
	S.Clip = GetNameSafe(Seq);
	Men[Man].Sc.Add(Scenes.Num() - 1);
	return S;
}

/** The scene's warp as planned: where he is (the recording) when it starts, against where it starts him. */
void FForesightLab::PlanWarp(FScene& S) const
{
	const FMan& M = Men[S.Man];
	S.PlanWarpCm = static_cast<float>(FVector::Dist2D(Tr->PosW(M.Ent, S.WallS), S.Anchor));
	// (his hips as the capture has them at its start, against the way the sim faces him then)
	const UAnimSequence* Seq = S.Seq.Get();
	const float Body = Seq ? FFsClip(Seq, M.Crel, M.CrelFull, S.ClipS).BodyYaw(S.ClipS) : 0.f;
	S.PlanWarpDeg = FMath::Abs(DYaw(S.Yaw + Body, Tr->FaceW(M.Ent, S.WallS)));
}

double FForesightLab::HandBackT(const FScene& S, double From) const
{
	const FMan& M = Men[S.Man];
	const UAnimSequence* Seq = S.Seq.Get();
	if (!Seq) return S.ClipK;
	const FFsClip G(Seq, M.Crel, M.CrelFull, S.ClipS);
	const double Last = FMath::Max(S.ClipS, G.Len() - 0.1);
	double Best = FMath::Min(From, Last), BestGap = 1e12;
	for (double C = FMath::Min(From, Last); C <= Last + 1e-6; C += FsFrame)
	{
		const double Wall = S.WallS + (C - S.ClipS);
		if (Wall > EndT) break;
		const double Gap = FVector::Dist2D(WorldOf(S.Anchor, S.Yaw, G.Root(C)), Tr->PosW(M.Ent, Wall));
		if (Gap < BestGap) { BestGap = Gap; Best = C; }
	}
	return Best;
}

bool FForesightLab::Plan(AMatchDirector& D)
{
	const FTrace& T = *Tr;
	const int32 Qb = T.Qb;
	bool bOk = false;
	if (PlayType == TEXT("catch") || PlayType == TEXT("catchtackle") || PlayType == TEXT("int"))
	{
		const bool bInt = PlayType == TEXT("int");
		const int32 Ev = T.Find(bInt ? TEXT("int") : TEXT("catch"));
		const int32 Qm = AddMan(D, Qb, TEXT("QB"));
		double ThrowS = T.Ev[T.Find(TEXT("throw"))].T;
		if (Qm >= 0 && PlanThrow(D, Qm)) ThrowS = Scenes.Last().WallS;
		if (Qm >= 0) PlanQB(D, Qm, ThrowS);
		const int32 Cm = AddMan(D, T.Ev[Ev].A, bInt ? TEXT("interceptor") : TEXT("catcher"));
		bOk = Cm >= 0 && PlanCatch(D, Cm, Ev, bInt);
		// a tackle on him after it (the play's end: on a catch-and-tackle, the point of it)
		const int32 Tk = Cm >= 0 ? T.TackleOn(T.Ev[Ev].A, T.Ev[Ev].T) : -1;
		if (Tk >= 0 && T.Ev[Tk].A >= 0)
		{
			const int32 Dm = AddMan(D, T.Ev[Tk].A, TEXT("tackler"));
			PlanTackle(D, Cm, Dm, T.Ev[Tk].T, T.Ev[Tk].Note == TEXT("dive"), T.Find(TEXT("bighit")) >= 0, false);
		}
	}
	else if (PlayType == TEXT("sack"))
	{
		const int32 Tk = T.TackleOn(Qb, 0.0);
		const int32 Qm = AddMan(D, Qb, TEXT("QB"));
		const int32 Dm = AddMan(D, T.Ev[Tk].A, TEXT("sacker"));
		bOk = Qm >= 0 && Dm >= 0 && PlanTackle(D, Qm, Dm, T.Ev[Tk].T, T.Ev[Tk].Note == TEXT("dive"), false, true);
		if (Qm >= 0) PlanQB(D, Qm, bOk ? Scenes.Last().WallS : T.Ev[Tk].T);
	}
	else if (PlayType == TEXT("run"))
	{
		const int32 Ev = T.Find(TEXT("handoff"));
		const int32 Qm = AddMan(D, Qb, TEXT("QB"));
		const int32 Rm = AddMan(D, T.Ev[Ev].B, TEXT("carrier"));
		bOk = Qm >= 0 && Rm >= 0 && PlanHandoff(D, Qm, Rm, Ev);
		const int32 Tk = T.TackleOn(T.Ev[Ev].B, T.Ev[Ev].T);
		if (Tk >= 0 && T.Ev[Tk].A >= 0)
		{
			const int32 Dm = AddMan(D, T.Ev[Tk].A, TEXT("tackler"));
			bOk = PlanTackle(D, Rm, Dm, T.Ev[Tk].T, T.Ev[Tk].Note == TEXT("dive"), T.Find(TEXT("bighit")) >= 0, false) && bOk;
		}
	}
	else if (PlayType == TEXT("miss"))
	{
		int32 Ev = -1;
		for (int32 i = 0; i < T.Ev.Num() && Ev < 0; ++i)
			if ((T.Ev[i].Type == TEXT("broken") || T.Ev[i].Type == TEXT("divemiss")) && T.Ev[i].A >= 0 && T.Ev[i].B >= 0) Ev = i;
		if (Ev >= 0)
		{
			const int32 Cm = AddMan(D, T.Ev[Ev].A, TEXT("carrier"));
			const int32 Dm = AddMan(D, T.Ev[Ev].B, TEXT("whiffs"));
			bOk = Cm >= 0 && Dm >= 0 && PlanWhiff(D, Dm, Cm, Ev);
			const int32 Tk = T.TackleOn(T.Ev[Ev].A, T.Ev[Ev].T);
			if (Tk >= 0 && T.Ev[Tk].A >= 0 && T.Ev[Tk].A != T.Ev[Ev].B)
			{
				const int32 Km = AddMan(D, T.Ev[Tk].A, TEXT("tackler"));
				PlanTackle(D, Cm, Km, T.Ev[Tk].T, T.Ev[Tk].Note == TEXT("dive"), T.Find(TEXT("bighit")) >= 0, Tr->Kind == tag::PlayKind::Sack && T.Ev[Ev].A == Qb);
			}
		}
	}
	if (!bOk) return false;
	FinishPlans(D);
	return true;
}

void FForesightLab::FinishPlans(AMatchDirector& D)
{
	for (int32 m = 0; m < Men.Num(); ++m)
	{
		FMan& M = Men[m];
		M.Sc.Sort([this](int32 A, int32 B) { return Scenes[A].WallS < Scenes[B].WallS; });
		for (int32 k = 0; k < M.Sc.Num(); ++k)
		{
			FScene& S = Scenes[M.Sc[k]];
			if (S.WallEnd <= S.WallS) S.WallEnd = EndT + 1.0;
			if (k + 1 < M.Sc.Num())
			{
				// a later scene takes over at its planned start
				const FScene& N = Scenes[M.Sc[k + 1]];
				if (N.WallS < S.WallEnd) { S.WallEnd = N.WallS; S.bHold = false; }
			}
		}
		M.Win0 = M.Ent == Tr->Qb ? 0.0 : (M.Sc.Num() ? FMath::Max(0.0, Scenes[M.Sc[0]].WallS - 1.0) : 0.0);
		UE_LOG(LogTemp, Display, TEXT("TAG foresight %s man #%d (%s): on from %.2f s, %d scenes"), *PlayTag, Tr->NumOf(M.Ent), *M.Why, M.Win0, M.Sc.Num());
	}
	for (const FScene& S : Scenes)
		UE_LOG(LogTemp, Display, TEXT("TAG foresight %s plan #%d %s: %s clip %.2f..%.2f (sync %.2f) wall %.2f..%.2f (sync %.2f), yaw %.0f, warp %.0f cm %.0f deg%s%s%s"), *PlayTag,
			Tr->NumOf(Men[S.Man].Ent), *S.What, *S.Clip, S.ClipS, S.ClipS + (S.WallEnd - S.WallS), S.ClipK, S.WallS, S.WallEnd, S.WallK, S.Yaw, S.PlanWarpCm, S.PlanWarpDeg,
			S.bLead ? *FString::Printf(TEXT(", lead %.2f s"), S.Lead) : TEXT(""), S.bCatchPoint ? *FString::Printf(TEXT(", ball end shift %.0f cm"), S.EndShift) : TEXT(""),
			S.Note.IsEmpty() ? TEXT("") : *(TEXT(" - ") + S.Note));
}

// ---- the quarterback: the snap, the drop to dropDoneT, the pocket in segments, up to Until (the throw's start or the sack)
void FForesightLab::PlanQB(AMatchDirector& D, int32 Qm, double Until)
{
	const FTrace& T = *Tr;
	const FMan& M = Men[Qm];
	const int32 Q = M.Ent;
	const FAthleteAssets& A = FAthleteAssets::Get();
	double DropDone = -1.0;
	for (const FFsStep& St : T.S) if (St.bDropDone) { DropDone = St.DropDoneT; break; }
	double Cursor = 0.0;
	// the drop: by its own travel and timing against the sim's (dropDoneT), never by name
	const TArray<FAthleteAssets::FPackClip>& Drops = T.bGun ? A.PackDropsSG : A.PackDropsUC;
	if (DropDone > 0.2 && DropDone < Until)
	{
		const FVector P0 = T.PosW(Q, 0.0), P1 = T.PosW(Q, DropDone);
		const double RecTravel = FVector::Dist2D(P0, P1);
		const UAnimSequence* Best = nullptr;
		double BestCost = 1e9, BestPlant = 0.0;
		for (const FAthleteAssets::FPackClip& C : Drops)
		{
			const UAnimSequence* Seq = SeqOf(C.Anim);
			if (!Seq) continue;
			const FFsClip G(Seq, M.Crel, M.CrelFull, 0.0);
			// its plant: the root's speed back under 0.5 m/s after its fastest
			double Peak = 0.0, PeakV = 0.0, Plant = -1.0;
			for (double Tc = 0.05; Tc < G.Len() - 0.05; Tc += FsFrame) { const double V = Flat(G.Vel(Tc)).Size(); if (V > PeakV) { PeakV = V; Peak = Tc; } }
			for (double Tc = Peak; Tc < G.Len() - 0.05; Tc += FsFrame) if (Flat(G.Vel(Tc)).Size() < 50.0) { Plant = Tc; break; }
			if (Plant < 0.0 || PeakV < 100.0) continue;
			const double Travel = Flat(G.Root(Plant)).Size();
			// (and the turn it would need: its hips at its start, with its travel laid along the sim's drop, against his facing)
			const FFsClip Gs(Seq, M.Crel, M.CrelFull, FMath::Max(0.0, Plant - DropDone));
			const FVector Tv0 = Flat(Gs.Root(Plant));
			const float Y0 = Tv0.Size() > 30.0 && RecTravel > 30.0 ? DYaw(YawOf(Tv0), YawOf(P1 - P0)) : DYaw(Gs.BodyYaw(Plant), T.FaceW(Q, DropDone));
			const double Turn = FMath::Abs(DYaw(Y0 + Gs.BodyYaw(Gs.S), T.FaceW(Q, FMath::Max(0.0, DropDone - (Plant - Gs.S)))));
			const double Cost = FMath::Abs(Plant - DropDone) / DropDone + FMath::Abs(Travel - RecTravel) / FMath::Max(RecTravel, 50.0) + Turn / 45.0;
			if (Cost < BestCost) { BestCost = Cost; Best = Seq; BestPlant = Plant; }
		}
		if (Best)
		{
			const FFsClip G(Best, M.Crel, M.CrelFull, FMath::Max(0.0, BestPlant - DropDone));
			FScene& S = NewScene(Qm, TEXT("drop"), Best);
			S.ClipS = G.S;
			S.ClipK = BestPlant;
			S.WallK = DropDone;
			S.WallS = DropDone - (S.ClipK - S.ClipS);
			const FVector Tv = Flat(G.Root(BestPlant));
			S.Yaw = Tv.Size() > 30.0 && FVector::Dist2D(P0, P1) > 30.0 ? DYaw(YawOf(Tv), YawOf(P1 - P0)) : DYaw(G.BodyYaw(BestPlant), T.FaceW(Q, DropDone));
			S.Anchor = P1 - Rot(S.Yaw, G.Root(BestPlant));
			S.bLead = true;
			S.Lead = static_cast<float>(-S.WallS); // (the drop is the play's: known at the snap)
			S.Note = FString::Printf(TEXT("capture plants at %.2f s after %.0f cm, the sim at %.2f s after %.0f cm%s; its hips %.0f deg off its travel's reverse at its start"), BestPlant,
				Flat(FFsClip(Best, M.Crel, M.CrelFull, 0.0).Root(BestPlant)).Size(), DropDone, RecTravel, FMath::Abs(BestPlant - DropDone) > 0.3 * DropDone ? TEXT(": drop timing mismatch") : TEXT(""),
				DYaw(YawOf(Tv) + 180.f, G.BodyYaw(G.S)));
			PlanWarp(S);
			const double DropWallS = S.WallS;
			if (DropWallS > 0.05)
			{
				// the snap before it
				const UAnimSequence* Snap = SeqOf(T.bGun ? A.SnapCatch.Get() : A.UnderCenterSnap.Get());
				if (Snap)
				{
					FScene& Sn = NewScene(Qm, TEXT("snap"), Snap);
					Sn.WallS = Sn.WallK = 0.0;
					Sn.WallEnd = DropWallS;
					Sn.bEaseOnly = true;
					Sn.Anchor = T.PosW(Q, 0.0);
					Sn.Yaw = T.FaceW(Q, 0.0);
					PlanWarp(Sn);
				}
			}
			Cursor = DropDone + 0.12;
		}
		else UE_LOG(LogTemp, Display, TEXT("TAG foresight %s: no drop capture (%d loaded) - the drop on locomotion"), *PlayTag, Drops.Num());
	}
	// the pocket: segments of 0.5 s or more, each a standing loop or the in-pocket walk / jog that goes his way
	const double Dur = Until - Cursor;
	if (Dur < 0.25 || Cursor <= 0.0) return;
	const int32 N = FMath::Max(1, FMath::FloorToInt(Dur / 0.5));
	const double L = Dur / N;
	for (int32 k = 0; k < N; ++k)
	{
		const double Ta = Cursor + k * L, Tb = Ta + L;
		const FVector Pa = T.PosW(Q, Ta), Pb = T.PosW(Q, Tb);
		const FVector Net = Flat(Pb - Pa);
		const float Face = T.FaceW(Q, (Ta + Tb) * 0.5);
		if (Net.Size() < 25.0 || (!A.QBWalks.Clips.Num() && !A.QBJogs.Clips.Num()))
		{
			const UAnimSequence* Loop = SeqOf(A.QBPocket.Get());
			if (!Loop) continue;
			FScene& S = NewScene(Qm, TEXT("pocket"), Loop);
			S.WallS = S.WallK = Ta;
			S.WallEnd = Tb;
			S.bLoop = true;
			S.Anchor = Pa;
			S.Yaw = Face;
			continue;
		}
		const double Want = Net.Size() / L;
		const FAthleteAssets::FWalkSet& Set = Want < 150.0 || !A.QBJogs.Clips.Num() ? A.QBWalks : A.QBJogs;
		const UAnimSequence* Best = nullptr;
		double BestCost = 1e9, BestDur = L;
		for (const TStrongObjectPtr<UAnimSequence>& Cp : Set.Clips)
		{
			const UAnimSequence* Seq = Cp.Get();
			if (!Seq) continue;
			const FFsClip G(Seq, M.Crel, M.CrelFull, 0.0);
			const double Dd = FMath::Min(L, G.Len() - 0.05);
			if (Dd < 0.2) continue;
			const FVector Tv = Flat(G.Root(Dd));
			const double Cost = FMath::Abs(DYaw(Face + YawOf(Tv), YawOf(Net))) / 45.0 + FMath::Abs(Tv.Size() / Dd - Want) / 100.0;
			if (Cost < BestCost) { BestCost = Cost; Best = Seq; BestDur = Dd; }
		}
		if (!Best) continue;
		const FFsClip G(Best, M.Crel, M.CrelFull, 0.0);
		FScene& S = NewScene(Qm, TEXT("pocket walk"), Best);
		S.ClipS = 0.0;
		S.ClipK = BestDur;
		S.WallS = Ta;
		S.WallK = Ta + BestDur;
		S.WallEnd = Tb;
		S.Yaw = Face;
		S.Anchor = T.PosW(Q, S.WallK) - Rot(S.Yaw, G.Root(BestDur)); // (warped onto the segment's end)
		PlanWarp(S);
	}
}

// ---- the throw: entered at its own windup onset, its release on the sim's, its hand swinging along the launch
bool FForesightLab::PlanThrow(AMatchDirector& D, int32 Qm)
{
	const FTrace& T = *Tr;
	const FMan& M = Men[Qm];
	const int32 Q = M.Ent;
	const int32 Ev = T.Find(TEXT("throw"));
	if (Ev < 0) return false;
	const double Rel = T.Ev[Ev].T;
	double Decide = Rel;
	for (const FFsStep& St : T.S) if (St.bPending) { Decide = St.T; break; }
	double Sum = 0.0;
	int32 N = 0;
	for (double X = Rel - 0.4; X <= Rel + 1e-6; X += FsStep) { Sum += T.SpeedCm(Q, X); ++N; }
	const double V = N ? Sum / N : 0.0;
	const FVector Launch = Flat(T.BallVelW(Rel + FsStep));
	const float LaunchYaw = Launch.Size() > 1.0 ? YawOf(Launch) : T.FaceW(Q, Rel);
	const FAthleteAssets& A = FAthleteAssets::Get();
	struct FC { const UAnimSequence* Seq; FFsThrow Mx; double Cost; float Yaw; FVector Anchor; bool bFits; };
	TArray<FC> Cands;
	for (const TArray<FAthleteAssets::FPackClip>* L : {&A.PackThrowsSet, &A.PackThrowsQuick, &A.PackThrowsDeep, &A.PackThrowsRollR, &A.PackThrowsRollL})
		for (const FAthleteAssets::FPackClip& C : *L)
		{
			const UAnimSequence* Seq = SeqOf(C.Anim);
			if (!Seq || Cands.ContainsByPredicate([Seq](const FC& X) { return X.Seq == Seq; })) continue;
			const FFsThrow Mx = MeasureThrow(Seq);
			if (Mx.Rel <= 0.f) continue;
			// by its measured root speed through the release, not its name
			const bool bFits = V < 100.0 ? Mx.Speed < 150.f : V > 250.0 ? Mx.Speed > 250.f : FMath::Abs(Mx.Speed - V) < 150.0;
			const FFsClip G(Seq, M.Crel, M.CrelFull, Mx.Onset);
			const int32 HR = BoneOf(Seq, TEXT("hand_r"));
			const FVector Hv = Flat(G.Point(HR, Mx.Rel + FsFrame) - G.Point(HR, Mx.Rel - FsFrame));
			const float Yaw = DYaw(Hv.Size() > 1.0 ? YawOf(Hv) : G.BodyYaw(Mx.Rel), LaunchYaw);
			const FVector Anchor = T.PosW(Q, Rel) - Rot(Yaw, G.Root(Mx.Rel));
			const double WallS = Rel - (Mx.Rel - Mx.Onset);
			const double Warp = FVector::Dist2D(T.PosW(Q, WallS), Anchor);
			const double YawW = FMath::Abs(DYaw(Yaw + G.BodyYaw(Mx.Onset), T.FaceW(Q, WallS)));
			Cands.Add({Seq, Mx, FMath::Abs(Mx.Speed - V) / 100.0 + Warp / 100.0 + YawW / 45.0 + (bFits ? 0.0 : 5.0), Yaw, Anchor, bFits});
		}
	if (!Cands.Num()) { UE_LOG(LogTemp, Display, TEXT("TAG foresight %s: no throw capture loaded"), *PlayTag); return false; }
	Cands.Sort([](const FC& X, const FC& Y) { return X.Cost < Y.Cost; });
	const FC& B = Cands[0];
	FScene& S = NewScene(Qm, TEXT("throw"), B.Seq);
	S.ClipS = B.Mx.Onset;
	S.ClipK = B.Mx.Rel;
	S.WallK = Rel;
	S.WallS = Rel - (S.ClipK - S.ClipS);
	S.Yaw = B.Yaw;
	S.Anchor = B.Anchor;
	S.bLead = true;
	S.Lead = static_cast<float>(Decide - S.WallS);
	S.SyncBone = BoneOf(B.Seq, TEXT("hand_r"));
	S.PlanSyncW = WorldOf(S.Anchor, S.Yaw, FFsClip(B.Seq, M.Crel, M.CrelFull, S.ClipS).Point(S.SyncBone, S.ClipK));
	S.Note = FString::Printf(TEXT("QB %.1f m/s, capture %.1f m/s%s, windup %.2f s, sim decided at %.2f s (release %.2f)"), V / 100.0, B.Mx.Speed / 100.f, B.bFits ? TEXT("") : TEXT(" (none fits his speed)"),
		B.Mx.Rel - B.Mx.Onset, Decide, Rel);
	PlanWarp(S);
	S.WallEnd = S.WallS + (HandBackT(S, S.ClipK + 0.3) - S.ClipS);
	return true;
}

/** The catch cost of a capture's name for how he moves and where the ball comes from (BestCatchFit's model). */
static float CatchNameCost(const FString& N, int32 Gait, float Ang, float WantH)
{
	const int32 G = N.Contains(TEXT("Catch_Run_")) ? 0 : N.Contains(TEXT("Catch_Strafe_")) ? 1 : N.Contains(TEXT("Catch_Stand_")) ? 2 : (N.Contains(TEXT("Catch_Backpedal_")) || N.Contains(TEXT("Bkpd"))) ? 3 : -1;
	int32 CA = -1;
	for (const int32 Deg : {180, 135, 90, 45, 0})
		if (N.Contains(FString::Printf(TEXT("_%d_"), Deg))) { CA = Deg; break; }
	const float H = N.Contains(TEXT("Ankles")) ? 0.f : N.Contains(TEXT("Knees")) ? 1.f : N.Contains(TEXT("Waist")) ? 2.f : N.Contains(TEXT("Chest")) ? 3.f
		: N.Contains(TEXT("Helmet")) ? 4.f : (N.Contains(TEXT("AboveHead")) || N.Contains(TEXT("Jump"))) ? 5.f : -1.f;
	return (CA >= 0 ? FMath::Abs(CA - Ang) / 45.f : 1.f) + (H >= 0.f ? FMath::Abs(H - WantH) * 0.8f : 1.f) +
		(G < 0 ? 0.8f : G == Gait ? 0.f : (G == 0 && Gait == 1) || (G == 1 && Gait == 0) ? 0.7f : 1.2f);
}

// ---- the catch / the interception: the capture's own hands at its own contact frame put on the sim's ball
bool FForesightLab::PlanCatch(AMatchDirector& D, int32 Cm, int32 Ev, bool bInt)
{
	const FTrace& T = *Tr;
	const FMan& M = Men[Cm];
	const int32 E = M.Ent;
	const double Te = T.Ev[Ev].T;
	const double Rel = T.Find(TEXT("throw")) >= 0 ? T.Ev[T.Find(TEXT("throw"))].T : Te;
	const bool bDive = T.Ev[Ev].Type == TEXT("divecatch");
	// the sim's ball where it meets him (the step before it is his), how it comes in, how he moves
	const FVector Ball = T.BallW(Te - FsStep);
	const FVector BallV = T.BallVelW(Te - FsStep);
	const FVector Vm = Flat(T.VelW(E, Te));
	const float Sp = static_cast<float>(Vm.Size());
	const float Head = T.HeadingW(E, Te);
	const FVector Fwd = Rot(T.FaceW(E, Te), FVector::ForwardVector);
	const float Fw = Sp > 1.f ? static_cast<float>(FVector::DotProduct(Vm / Sp, Fwd)) : 1.f;
	const int32 Gait = Sp < 150.f ? 2 : Fw < -0.4f ? 3 : Fw < 0.5f ? 1 : 0;
	const FVector From = -Flat(BallV).GetSafeNormal();
	const float Ang = From.IsNearlyZero() ? 0.f : FMath::RadiansToDegrees(FMath::Acos(FMath::Clamp(static_cast<float>(FVector::DotProduct(From, Fwd)), -1.f, 1.f)));
	const float BallZ = static_cast<float>(Ball.Z);
	const float WantH = BallZ < 45.f ? 0.f : BallZ < 85.f ? 1.f : BallZ < 115.f ? 2.f : BallZ < 150.f ? 3.f : BallZ < 195.f ? 4.f : 5.f;
	const FAthleteAssets& A = FAthleteAssets::Get();
	struct FC { const UAnimSequence* Seq; double K, S, Cost; float Yaw; FVector Anchor, Hand; const FAthleteAssets::FPackInt* Pair; FString Name; };
	TArray<FC> Cands;
	auto Score = [&](const UAnimSequence* Seq, double K, const FString& Name, const FAthleteAssets::FPackInt* Pair)
	{
		if (!Seq || K <= 0.0 || K > Seq->GetPlayLength() - 0.15) return;
		const double S = FMath::Max(0.0, K - 0.9);
		const FFsClip G(Seq, M.Crel, M.CrelFull, S);
		float CapSp = 0.f;
		const float CapHead = G.Heading(K, &CapSp);
		const float Yaw = DYaw(CapHead, Head);
		const FVector Hand = G.Hands(K);
		const FVector Anchor = Flat(Ball) - Rot(Yaw, FVector(Hand.X, Hand.Y, 0.0));
		const double WallS = Te - (K - S);
		const double Warp = FVector::Dist2D(T.PosW(E, WallS), Anchor);
		const double Dz = FMath::Abs(Hand.Z - BallZ);
		double Cost = (Pair ? 0.5 : CatchNameCost(Name, Gait, Ang, WantH)) + FMath::Abs(CapSp - Sp) / 150.0 + Warp / 100.0 + Dz / 60.0 + (K - S < 0.35 ? 1.0 : 0.0);
		if (Pair)
		{
			// (the receiver of a two-man interception: where the capture has him against where the sim has him)
			const int32 Rx = T.Find(TEXT("throw")) >= 0 ? T.Ev[T.Find(TEXT("throw"))].B : -1;
			if (Rx >= 0 && Pair->R)
			{
				const FFsClip GR(Pair->R.Get(), M.Crel, M.CrelFull, S);
				const FTransform FR = IntReceiverFrame(G, SceneXf(Anchor, Yaw), GR, *Pair);
				const FVector RAt = FR.TransformPosition(GR.Root(K));
				Cost += FVector::Dist2D(RAt, T.PosW(Rx, Te)) / 100.0;
			}
		}
		Cands.Add({Seq, K, S, Cost, Yaw, Anchor, Hand, Pair, Name});
	};
	if (bInt)
	{
		for (const FAthleteAssets::FPackClip& C : A.PackIntCatch) if (C.Contact >= 0.f) Score(SeqOf(C.Anim), C.Contact, C.Name, nullptr);
		for (const FAthleteAssets::FPackInt& I : A.PackInts) if (I.D) Score(I.D.Get(), I.T, I.Name, &I);
	}
	else
	{
		const TArray<const TArray<FAthleteAssets::FPackClip>*> Fams = bDive ? TArray<const TArray<FAthleteAssets::FPackClip>*>{&A.PackCatchDive}
			: TArray<const TArray<FAthleteAssets::FPackClip>*>{&A.PackCatchStride, &A.PackCatchHigh, &A.PackCatchLow, &A.PackCatchOverShoulder, &A.PackCatchStand, &A.PackCatchComeback};
		TSet<const UAnimationAsset*> Seen;
		for (const TArray<FAthleteAssets::FPackClip>* L : Fams)
			for (const FAthleteAssets::FPackClip& C : *L)
			{
				// (a catch: not the diving incompletions the dive family also holds, Sim/CatchDiveCaps.h Cap::drop)
				if (!C.Anim || C.Contact < 0.f || Seen.Contains(C.Anim.Get()) || (C.DiveCap >= 0 && tag::cdcap::kCaps[C.DiveCap].drop)) continue;
				Seen.Add(C.Anim.Get());
				// (no one-handers: a catch made with two hands where they are, and nothing that lays him out on a catch he runs on from)
				if (C.Name.Contains(TEXT("OneHand")) || C.Name.Contains(TEXT("One_Hand")) || C.Name.Contains(TEXT("one_hand")) || C.Name.Contains(TEXT("ingertip"))) continue;
				if (!bDive && GoesDown(C.Name)) continue;
				Score(SeqOf(C.Anim), C.Contact, C.Name, nullptr);
			}
	}
	if (!Cands.Num()) { UE_LOG(LogTemp, Display, TEXT("TAG foresight %s: no %s capture with a measured contact"), *PlayTag, bInt ? TEXT("interception") : TEXT("catch")); return false; }
	Cands.Sort([](const FC& X, const FC& Y) { return X.Cost < Y.Cost; });
	const FC& B = Cands[0];
	FScene& S = NewScene(Cm, bInt ? (B.Pair ? TEXT("int (two-man)") : TEXT("int")) : bDive ? TEXT("dive catch") : TEXT("catch"), B.Seq);
	S.ClipS = B.S;
	S.ClipK = B.K;
	S.WallK = Te;
	S.WallS = Te - (B.K - B.S);
	S.Yaw = B.Yaw;
	S.Anchor = B.Anchor;
	PlanWarp(S);
	// the body takes up to 60 cm of the gap before the contact; anything more moves where the ball meets the hands
	const FVector Gap = Flat(T.PosW(E, S.WallS) - S.Anchor);
	if (Gap.Size() > 60.0) S.Anchor += Gap.GetSafeNormal() * (Gap.Size() - 60.0);
	S.bCatchPoint = true;
	S.CatchPoint = WorldOf(S.Anchor, S.Yaw, B.Hand);
	S.EndShift = static_cast<float>(FVector::Dist(S.CatchPoint, Ball));
	S.SyncBone = -2;
	S.PlanSyncW = S.CatchPoint;
	S.bLead = true;
	S.Lead = static_cast<float>(Rel - S.WallS); // (the sim knows who plays the ball at the release: its forecast)
	S.Note = FString::Printf(TEXT("%s, cost %.2f of %d, gait %d, ball from %.0f deg at %.0f cm, ball end %.0f cm up"), *B.Name, B.Cost, Cands.Num(), Gait, Ang, BallZ, S.CatchPoint.Z);
	PlanWarp(S);
	S.WallEnd = S.WallS + (HandBackT(S, S.ClipK + 0.3) - S.ClipS);
	if (B.Pair && B.Pair->R)
	{
		// the receiver plays his part of the same capture, from the same moment
		const int32 Rx = T.Find(TEXT("throw")) >= 0 ? T.Ev[T.Find(TEXT("throw"))].B : -1;
		const int32 Rm = AddMan(D, Rx, TEXT("receiver"));
		if (Rm >= 0)
		{
			const double ClipS = S.ClipS, ClipK = S.ClipK, WallS = S.WallS, WallK = S.WallK;
			const FTransform FR = IntReceiverFrame(FFsClip(B.Seq, Men[Cm].Crel, Men[Cm].CrelFull, ClipS), SceneXf(Scenes.Last().Anchor, Scenes.Last().Yaw),
				FFsClip(B.Pair->R.Get(), Men[Rm].Crel, Men[Rm].CrelFull, ClipS), *B.Pair);
			FScene& R = NewScene(Rm, TEXT("int receiver"), B.Pair->R.Get());
			R.ClipS = ClipS;
			R.ClipK = ClipK;
			R.WallS = WallS;
			R.WallK = WallK;
			R.Anchor = FR.GetLocation();
			R.Yaw = static_cast<float>(FR.Rotator().Yaw);
			PlanWarp(R);
			R.WallEnd = R.WallS + (HandBackT(R, R.ClipK + 0.3) - R.ClipS);
		}
	}
	return true;
}

// ---- the run's exchange: both men on one two-man capture from the snap, its exchange on the sim's (meshDoneT)
bool FForesightLab::PlanHandoff(AMatchDirector& D, int32 Qm, int32 Rm, int32 Ev)
{
	const FTrace& T = *Tr;
	const FAthleteAssets& A = FAthleteAssets::Get();
	if (!A.RepHandoffs.Num() || !T.bMesh) { UE_LOG(LogTemp, Display, TEXT("TAG foresight %s: no handoff captures (%d) or no mesh"), *PlayTag, A.RepHandoffs.Num()); return false; }
	const double Tx = T.Ev[Ev].T;
	const tag::PlaySim::Mesh& Mh = T.Mesh;
	const bool bQbLeft = Mh.dir.x * (Mh.qbAt.y - Mh.at.y) - Mh.dir.y * (Mh.qbAt.x - Mh.at.x) > 0.0;
	const int32 FakeSide = T.RunKind != 2 ? (Mh.away > 0.0 ? 1 : -1) : 0;
	const float BackMs = static_cast<float>(T.VMax[Men[Rm].Ent] * Mh.tempo * 0.9144);
	const float QbMs = T.bGun ? 1.3f : 1.8f;
	const float ArmCm = static_cast<float>(tag::tune().meshArm * YD);
	const FAthleteAssets::FHandoffRep* Best = nullptr;
	float BestCost = 1e9f;
	for (const FAthleteAssets::FHandoffRep& R : A.RepHandoffs)
	{
		if (!R.Q.IsValid() || !R.B.IsValid() || FMath::Abs(R.Lat) < 0.25f || (R.Lat > 0.f) != bQbLeft) continue;
		if (R.Dc > 0.26f || (R.MinSep >= 0.f && R.MinSep < 0.55f)) continue;
		// (PlayRepHandoffFit's measures; the lowest, no turns)
		float Cost = (R.bGun == T.bGun ? 0.f : 1.5f) + FMath::Abs(FMath::Abs(R.Lat) * 100.f - ArmCm) / 40.f + FMath::Abs(R.Along) * 100.f / 60.f +
			((R.Kind == 2) != (T.RunKind == 2) ? 2.f : R.Kind != T.RunKind ? 0.5f : 0.f) - (R.bSnap ? 0.4f : 0.f);
		if (R.Vb >= 0.f) Cost += FMath::Abs(R.Vb - BackMs) / 1.2f;
		if (R.Vq >= 0.f) Cost += FMath::Max(0.f, FMath::Abs(R.Vq - QbMs) - 0.8f) / 2.f;
		if (R.Fake != FakeSide) Cost += R.Fake != 0 && FakeSide != 0 ? 2.f : 1.2f;
		if (R.Dc > 0.f) Cost += R.Dc * 4.f;
		if (Cost < BestCost) { BestCost = Cost; Best = &R; }
	}
	if (!Best) { UE_LOG(LogTemp, Display, TEXT("TAG foresight %s: no handoff capture fits (quarterback on the back's %s)"), *PlayTag, bQbLeft ? TEXT("left") : TEXT("right")); return false; }
	const double ClipS = FMath::Max(0.0, static_cast<double>(Best->T) - Tx);
	const double WallS = Tx - (Best->T - ClipS);
	// the back: his root at the exchange on the sim's back there, heading his way
	const FMan& RM = Men[Rm];
	const FFsClip GB(Best->B.Get(), RM.Crel, RM.CrelFull, ClipS);
	const float BYaw = DYaw(GB.Heading(Best->T), T.HeadingW(RM.Ent, Tx));
	const FVector BAnchor = T.PosW(RM.Ent, Tx) - Rot(BYaw, GB.Root(Best->T));
	const FFsClip GQ(Best->Q.Get(), Men[Qm].Crel, Men[Qm].CrelFull, ClipS);
	// the quarterback where the capture has him at the exchange (pack_handoffs.json: the back Bx m to his left and By m
	// behind him, heading BYaw deg to his left). (The handoff captures' root tracks do not share one world as the tackle
	// pairs' do: from them the quarterback came out 5.5 m off, p01_run of the first run.)
	const FTransform XB = GB.Actor(Best->T) * SceneXf(BAnchor, BYaw);
	const float QYawT = static_cast<float>(XB.Rotator().Yaw) + Best->BYaw;
	const FVector QPosT = Flat(XB.GetLocation()) - Rot(QYawT, FVector(-Best->By * 100.0, -Best->Bx * 100.0, 0.0));
	const float QYaw = DYaw(GQ.Yaw(Best->T), QYawT);
	const FTransform FQ = SceneXf(QPosT - Rot(QYaw, Flat(GQ.Root(Best->T))), QYaw);
	{
		const FTransform FQr = PairFrame(Best->B.Get(), RM.Crel, Best->Q.Get(), Men[Qm].Crel, ClipS, SceneXf(BAnchor, BYaw));
		UE_LOG(LogTemp, Display, TEXT("TAG foresight %s handoff relation: from the json the quarterback at the exchange is %.0f cm from the back, from the root tracks %.0f cm (the two %.0f cm apart)"),
			*PlayTag, FVector::Dist2D(QPosT, XB.GetLocation()), FVector::Dist2D(FQr.TransformPosition(GQ.Root(Best->T)), XB.GetLocation()),
			FVector::Dist2D(FQr.TransformPosition(GQ.Root(Best->T)), QPosT));
	}
	{
		FScene& S = NewScene(Rm, TEXT("handoff back"), Best->B.Get());
		S.ClipS = ClipS;
		S.ClipK = Best->T;
		S.WallS = WallS;
		S.WallK = Tx;
		S.Yaw = BYaw;
		S.Anchor = BAnchor;
		S.bLead = true;
		S.Lead = static_cast<float>(-WallS); // (the exchange is fixed at the snap)
		S.bCatchPoint = true;
		S.CatchPoint = WorldOf(S.Anchor, S.Yaw, GB.Hands(Best->T));
		S.SyncBone = -2;
		S.PlanSyncW = S.CatchPoint;
		// the quarterback's ball hand there, against the back's hands: the capture's own exchange
		S.EndShift = static_cast<float>(FVector::Dist(S.CatchPoint, FQ.TransformPosition(GQ.Point(BoneOf(Best->Q.Get(), TEXT("hand_r")), Best->T))));
		S.Note = FString::Printf(TEXT("%s (%s, %s, cost %.2f), exchange at %.2f s of the capture, the sim's at %.2f s"), *GetNameSafe(Best->Q.Get()), Best->bGun ? TEXT("gun") : TEXT("under center"),
			Best->bSnap ? TEXT("from the snap") : TEXT("mesh only"), BestCost, Best->T, Tx);
		PlanWarp(S);
		S.WallEnd = S.WallS + (HandBackT(S, S.ClipK + 0.3) - S.ClipS);
	}
	{
		FScene& S = NewScene(Qm, TEXT("handoff QB"), Best->Q.Get());
		S.ClipS = ClipS;
		S.ClipK = Best->T;
		S.WallS = WallS;
		S.WallK = Tx;
		S.Yaw = static_cast<float>(FQ.Rotator().Yaw);
		S.Anchor = FQ.GetLocation();
		S.bLead = true;
		S.Lead = static_cast<float>(-WallS);
		PlanWarp(S);
		S.WallEnd = S.WallS + (HandBackT(S, S.ClipK + 0.3) - S.ClipS);
	}
	return true;
}

// ---- a tackle to the ground: the pair chosen with its rest point, started at the contact, held to the end
bool FForesightLab::PlanTackle(AMatchDirector& D, int32 Cm, int32 Dm, double Tc, bool bDive, bool bBigHit, bool bSack)
{
	const FTrace& T = *Tr;
	if (Cm < 0 || Dm < 0) return false;
	const FMan& CM = Men[Cm];
	const FMan& DM = Men[Dm];
	const int32 C = CM.Ent, Dn = DM.Ent;
	const FAthleteAssets& A = FAthleteAssets::Get();
	// both men one step before the contact (finishTackle moves the carrier in the step it happens)
	const double T0 = Tc - FsStep;
	const FVector Pc = T.PosW(C, T0), Pd = T.PosW(Dn, T0);
	const float Hc = T.HeadingW(C, T0), Hd = T.HeadingW(Dn, T0);
	const float Vc = T.SpeedCm(C, T0), Vd = T.SpeedCm(Dn, T0);
	// the sim's spot: the carrier where the tackle event left him
	FVector Spot = T.PosW(C, T.EndT());
	for (const FFsEvent& E : T.Ev)
		if (E.Type == TEXT("tackle") && E.B == C) { Spot = T.ToW(T.S[FMath::Min(E.Step, T.S.Num() - 1)].E[C].Pos); break; }
	struct FC { const UAnimSequence *TS, *CS; double Start, Cost, Rest, DPos, DYaw, Mom; float CYaw; FVector CAnchor; FTransform FT; FString Name; };
	TArray<FC> Cands;
	auto Score = [&](const UAnimationAsset* TA, const UAnimationAsset* CA, double Start, float Ox, float Oy, float YawRel, const FString& Name)
	{
		const UAnimSequence* TS = SeqOf(TA);
		const UAnimSequence* CS = SeqOf(CA);
		if (!TS || !CS || Start < 0.0 || Start > CS->GetPlayLength() - 0.3) return;
		const FFsClip GC(CS, CM.Crel, CM.CrelFull, Start), GT(TS, DM.Crel, DM.CrelFull, Start);
		const float CYaw = DYaw(GC.Heading(Start + 0.07), Hc);
		// the tackler where the pair has him at the contact (pack_pairs.json, as StartPairedTackle places him: x left and y
		// back in metres, turned by his own heading). (The pair captures' root tracks are not one world: from them both
		// men stood on one spot - the tackler 114-133 cm off on every tackle of the first production run.)
		const float TYaw = CYaw + YawRel;
		const FTransform FT = SceneXf(Pc - Rot(TYaw, FVector(-Oy * 100.0, -Ox * 100.0, 0.0)), TYaw);
		const double DPos = FVector::Dist2D(FT.GetLocation(), Pd);
		const double DY = FMath::Abs(DYaw(static_cast<float>(FT.Rotator().Yaw) + GT.Heading(Start + 0.07), Hd));
		const FVector Rest = WorldOf(Pc, CYaw, GC.Point(BoneOf(CS, TEXT("pelvis")), GC.RestAt()));
		const double RestD = FVector::Dist2D(Rest, Spot);
		const double Mom = TackleMomentum::Cost(TA, CA, static_cast<float>(Start), Vd, Vc);
		Cands.Add({TS, CS, Start, DPos + DY + RestD + Mom, RestD, DPos, DY, Mom, CYaw, Pc, FT, Name});
	};
	for (int32 K = 0; K < 6; ++K)
	{
		if ((K == 5) != bDive) continue;
		for (const FAthleteAssets::FPackPair& L : A.PackPairs[K])
		{
			if (L.Name.Contains(TEXT("Hitstick")) && !bBigHit) continue;
			if (L.Sep > 1.3f && !bDive && !bBigHit) continue;
			Score(L.T, L.C, L.Start, L.Ox, L.Oy, L.Yaw, L.Name);
		}
	}
	if (bSack)
		for (const FAthleteAssets::FPackStrip& S : A.PackStrips)
			if (S.bSack && (S.Outcome == TEXT("keeps") || S.Outcome == TEXT("tackled"))) Score(S.T, S.C, S.Start, S.Ox, S.Oy, S.Yaw, S.Name);
	if (!Cands.Num()) { UE_LOG(LogTemp, Display, TEXT("TAG foresight %s: no tackle pair loaded"), *PlayTag); return false; }
	Cands.Sort([](const FC& X, const FC& Y) { return X.Cost < Y.Cost; });
	const FC& B = Cands[0];
	{
		FScene& S = NewScene(Cm, bSack ? TEXT("sacked") : TEXT("tackled"), B.CS);
		S.ClipS = S.ClipK = B.Start;
		S.WallS = S.WallK = Tc;
		S.bHold = true;
		S.bEaseOnly = true;
		S.Anchor = B.CAnchor;
		S.Yaw = B.CYaw;
		S.RestCm = static_cast<float>(B.Rest);
		S.SpotW = Spot;
		S.bLead = true;
		S.Lead = 0.f; // (the sim decides at the contact)
		S.Note = FString::Printf(TEXT("%s, cost %.0f (tackler off %.0f cm %.0f deg, rest %.0f cm from the spot, momentum %.0f) of %d; the two raw roots %.0f cm apart at the contact"), *B.Name, B.Cost,
			B.DPos, B.DYaw, B.Rest, B.Mom, Cands.Num(), FVector::Dist2D(LocalOf(B.TS, 0, B.Start).GetLocation(), LocalOf(B.CS, 0, B.Start).GetLocation()));
		PlanWarp(S);
	}
	{
		FScene& S = NewScene(Dm, bSack ? TEXT("sack") : TEXT("tackle"), B.TS);
		S.ClipS = S.ClipK = B.Start;
		S.WallS = S.WallK = Tc;
		S.bHold = true;
		S.bEaseOnly = true;
		S.Anchor = B.FT.GetLocation();
		S.Yaw = static_cast<float>(B.FT.Rotator().Yaw);
		S.bLead = true;
		S.Lead = B.DPos > 10.0 ? 0.6f : 0.f; // (steered onto the pair's start over the 0.6 s before)
		PlanWarp(S);
	}
	return true;
}

// ---- a missed tackle: the whiff's hit on the carrier where the sim had him, the defender left where it leaves him
bool FForesightLab::PlanWhiff(AMatchDirector& D, int32 Dm, int32 Cm, int32 Ev)
{
	const FTrace& T = *Tr;
	const FAthleteAssets& A = FAthleteAssets::Get();
	const FMan& DM = Men[Dm];
	const FMan& CM = Men[Cm];
	const double Te = T.Ev[Ev].T;
	const FVector Pc = T.PosW(CM.Ent, Te), Pd = T.PosW(DM.Ent, Te);
	const float Toward = YawOf(Flat(Pc - Pd));
	const float Vd = T.SpeedCm(DM.Ent, Te);
	const UAnimSequence* Best = nullptr;
	double BestCost = 1e9, BestHit = 0.0, BestS = 0.0;
	float BestYaw = 0.f;
	FVector BestAnchor = FVector::ZeroVector;
	for (const FAthleteAssets::FPackClip& C : A.PackWhiffs)
	{
		const UAnimSequence* Seq = SeqOf(C.Anim);
		if (!Seq) continue;
		const double Hit = C.Start + 10.0 / 30.0;
		if (Hit >= Seq->GetPlayLength() - 0.1) continue;
		const double S = FMath::Max(0.0, Hit - 0.6);
		const FFsClip G(Seq, DM.Crel, DM.CrelFull, S);
		float CapSp = 0.f;
		const float Yaw = DYaw(G.Heading(Hit - 0.1, &CapSp), Toward);
		const FVector Hands = G.Hands(Hit);
		const FVector Anchor = Flat(Pc) - Rot(Yaw, FVector(Hands.X, Hands.Y, 0.0));
		const double Warp = FVector::Dist2D(T.PosW(DM.Ent, Te - (Hit - S)), Anchor);
		const double Cost = Warp / 100.0 + FMath::Abs(CapSp - Vd) / 150.0;
		if (Cost < BestCost) { BestCost = Cost; Best = Seq; BestHit = Hit; BestS = S; BestYaw = Yaw; BestAnchor = Anchor; }
	}
	if (!Best) { UE_LOG(LogTemp, Display, TEXT("TAG foresight %s: no whiff captures (%d)"), *PlayTag, A.PackWhiffs.Num()); return false; }
	const FFsClip G(Best, DM.Crel, DM.CrelFull, BestS);
	double WhiffEnd;
	{
		FScene& S = NewScene(Dm, TEXT("whiff"), Best);
		S.ClipS = BestS;
		S.ClipK = BestHit;
		S.WallS = Te - (BestHit - BestS);
		S.WallK = Te;
		S.Yaw = BestYaw;
		S.Anchor = BestAnchor;
		S.bLead = true;
		S.Lead = static_cast<float>(Te - S.WallS);
		S.SyncBone = -2;
		S.PlanSyncW = WorldOf(S.Anchor, S.Yaw, G.Hands(BestHit));
		S.Note = FString::Printf(TEXT("%s (%s), cost %.2f"), *GetNameSafe(Best), *T.Ev[Ev].Type, BestCost);
		PlanWarp(S);
		WhiffEnd = S.WallS + (G.Len() - 1.0 / 30.0 - S.ClipS);
		S.WallEnd = WhiffEnd;
	}
	// down at its end: he gets up from where he lies (face down or up, by his chest), never put back on the sim's spot
	const double LastC = G.Len() - 1.0 / 30.0;
	const FVector Pel = G.Point(BoneOf(Best, TEXT("pelvis")), LastC);
	if (Pel.Z < 60.0)
	{
		const FVector Lf = G.Point(BoneOf(Best, TEXT("clavicle_l")), LastC) - G.Point(BoneOf(Best, TEXT("clavicle_r")), LastC);
		const FVector Up = G.Point(BoneOf(Best, TEXT("head")), LastC) - Pel;
		const bool bFaceDown = FVector::CrossProduct(Up, Lf).Z < 0.0;
		const TArray<TObjectPtr<UAnimationAsset>>& Ups = bFaceDown ? A.PackGetUpsFaceDown : A.PackGetUpsFaceUp;
		const UAnimSequence* Gu = Ups.Num() ? SeqOf(Ups[FMath::Abs(DM.Id) % Ups.Num()].Get()) : nullptr;
		if (Gu)
		{
			const FTransform EndX = G.Actor(LastC) * SceneXf(Scenes.Last().Anchor, Scenes.Last().Yaw);
			FScene& S = NewScene(Dm, bFaceDown ? TEXT("get-up (face down)") : TEXT("get-up (face up)"), Gu);
			S.ClipS = S.ClipK = 0.0;
			S.WallS = S.WallK = WhiffEnd;
			S.bEaseOnly = true;
			S.Anchor = FVector(EndX.GetLocation().X, EndX.GetLocation().Y, 0.0);
			S.Yaw = static_cast<float>(EndX.Rotator().Yaw);
			S.WallEnd = WhiffEnd + Gu->GetPlayLength() - 0.1;
		}
		else
		{
			// (no get-up in the draw: he stays where the capture left him, down - never stood up by locomotion)
			for (int32 i = Scenes.Num() - 1; i >= 0; --i)
				if (Scenes[i].Man == Dm && Scenes[i].What == TEXT("whiff")) { Scenes[i].bHold = true; Scenes[i].Note += TEXT(", no get-up loaded: held down"); break; }
		}
	}
	// the carrier: the move that beat him, or a stumble off the contact, its onset on the event
	const FString Move = T.Ev[Ev].Note;
	const float Side = T.S[T.StepAt(Te)].E[CM.Ent].MoveSide;
	const TArray<FAthleteAssets::FPackClip>* Fam = &A.PackStumbles;
	double Lead = 3.0 / 30.0;
	if (Move == TEXT("juke")) { Fam = Side > 0.f ? &A.PackJukesL : &A.PackJukesR; Lead = 5.0 / 30.0; }
	else if (Move == TEXT("spin")) { Fam = Side > 0.f ? &A.PackSpinsL : &A.PackSpinsR; Lead = 5.0 / 30.0; }
	else if (Move == TEXT("truck")) { Fam = &A.PackTrucks; Lead = 5.0 / 30.0; }
	else if (Move == TEXT("hurdle")) { Fam = &A.PackHurdles; Lead = 5.0 / 30.0; }
	else if (Move == TEXT("stiffarm")) { Fam = Side > 0.f ? &A.PackStiffArmsL : &A.PackStiffArmsR; Lead = 6.0 / 30.0; }
	const float Hc = T.HeadingW(CM.Ent, Te);
	const UAnimSequence* CBest = nullptr;
	double CCost = 1e9, COnset = 0.0;
	for (const FAthleteAssets::FPackClip& C : *Fam)
	{
		const UAnimSequence* Seq = SeqOf(C.Anim);
		if (!Seq) continue;
		const double On = C.Start + Lead;
		if (On >= Seq->GetPlayLength() - 0.3) continue;
		const FFsClip Gc(Seq, CM.Crel, CM.CrelFull, FMath::Max(0.0, On - 0.3));
		float CapSp = 0.f;
		Gc.Heading(On, &CapSp);
		const double Cost = FMath::Abs(CapSp - T.SpeedCm(CM.Ent, Te)) / 150.0;
		if (Cost < CCost) { CCost = Cost; CBest = Seq; COnset = On; }
	}
	if (CBest)
	{
		const FFsClip Gc(CBest, CM.Crel, CM.CrelFull, FMath::Max(0.0, COnset - 0.3));
		FScene& S = NewScene(Cm, *FString::Printf(TEXT("beats him (%s)"), Move.IsEmpty() ? TEXT("stumble") : *Move), CBest);
		S.ClipS = Gc.S;
		S.ClipK = COnset;
		S.WallK = Te;
		S.WallS = Te - (COnset - Gc.S);
		S.Yaw = DYaw(Gc.Heading(COnset), Hc);
		S.Anchor = Pc - Rot(S.Yaw, Gc.Root(COnset));
		S.bLead = true;
		S.Lead = static_cast<float>(Te - S.WallS);
		PlanWarp(S);
		S.WallEnd = S.WallS + (HandBackT(S, S.ClipK + 0.3) - S.ClipS);
	}
	return true;
}

// ------------------------------------------------------------------ the passes
void FForesightLab::BuildCamera(AMatchDirector& D)
{
	// one path from the recording, for both passes: 0.7 the ball, 0.3 the man in the action (the holder, the man the ball
	// is in the air to), smoothed forward and back (no lag either way)
	CamFocus.Reset();
	const FTrace& T = *Tr;
	const int32 Thr = T.Find(TEXT("throw"));
	const int32 Tgt = Thr >= 0 ? T.Ev[Thr].B : -1;
	for (double X = 0.0; X <= EndT + 1e-6; X += FsFrame)
	{
		const FFsStep& St = T.S[T.StepAt(X)];
		int32 Man = St.Holder >= 0 ? St.Holder : St.BallMode == static_cast<uint8>(tag::BallMode::Air) && Tgt >= 0 ? Tgt : T.Qb;
		if (Man < 0) Man = 0;
		FVector B = T.BallW(X);
		B.Z = FMath::Clamp(B.Z, 0.0, 250.0);
		CamFocus.Add(B * 0.7 + (T.PosW(Man, X) + FVector(0, 0, 100.0)) * 0.3);
	}
	const double K = 1.0 - FMath::Exp(-FsFrame / 0.35);
	for (int32 i = 1; i < CamFocus.Num(); ++i) CamFocus[i] = FMath::Lerp(CamFocus[i - 1], CamFocus[i], K);
	for (int32 i = CamFocus.Num() - 2; i >= 0; --i) CamFocus[i] = FMath::Lerp(CamFocus[i + 1], CamFocus[i], K);
}

void FForesightLab::ApplyCamera(AMatchDirector& D, double T)
{
	if (!D.Camera || !CamFocus.Num()) return;
	const double F = FMath::Clamp(T / FsFrame, 0.0, static_cast<double>(CamFocus.Num() - 1));
	const int32 I = FMath::Min(FMath::FloorToInt(F), CamFocus.Num() - 1);
	FVector Focus = FMath::Lerp(CamFocus[I], CamFocus[FMath::Min(I + 1, CamFocus.Num() - 1)], F - I);
	Focus.Z = FMath::Clamp(Focus.Z, 60.0, 200.0);
	// square to the focus, from the TV side: 28 m out and 8 m up (tight: 12 m out, 4 m up)
	const FVector P = Focus + (bTight ? FVector(0.0, 1200.0, 400.0) : FVector(0.0, 2800.0, 800.0));
	D.Camera->SetActorLocation(P);
	D.Camera->SetActorRotation((Focus - P).Rotation());
	if (UCineCameraComponent* C = D.Camera->GetCineCameraComponent())
	{
		C->CurrentFocalLength = bTight ? 40.f : 30.f;
		C->CurrentAperture = 5.6f;
		C->FocusSettings.ManualFocusDistance = (Focus - P).Size();
	}
}

void FForesightLab::ShowFilmAt(AMatchDirector& D, double T, bool bExcludeMen, bool bBall)
{
	const TArray<FFsFrame>& F = Film->F;
	if (!F.Num()) return;
	int32 I = 0;
	while (I + 1 < F.Num() && F[I + 1].T <= T) ++I;
	const FFsFrame& A = F[I];
	const FFsFrame& B = F[FMath::Min(I + 1, F.Num() - 1)];
	const float Al = B.T > A.T ? static_cast<float>(FMath::Clamp((T - A.T) / (B.T - A.T), 0.0, 1.0)) : 0.f;
	TArray<FTransform> Local;
	for (const FFsAth& RA : A.Ath)
	{
		AAthlete* L = D.Athletes.FindRef(RA.Id).Get();
		if (!L) continue;
		if (bExcludeMen && Men.ContainsByPredicate([&RA](const FMan& M) { return M.Id == RA.Id && M.bTaken; })) continue;
		const FFsAth* RB = B.Ath.FindByPredicate([&RA](const FFsAth& X) { return X.Id == RA.Id; });
		if (!RB || RB->Rot.Num() != RA.Rot.Num()) RB = &RA;
		Local.SetNum(RA.Rot.Num());
		for (int32 i = 0; i < RA.Rot.Num(); ++i)
			Local[i] = FTransform(FQuat::Slerp(FQuat(RA.Rot[i]), FQuat(RB->Rot[i]), Al).GetNormalized(), FMath::Lerp(FVector(RA.Pos[i]), FVector(RB->Pos[i]), Al));
		FTransform W, Ax;
		W.Blend(RA.Mesh, RB->Mesh, Al);
		Ax.Blend(RA.Actor, RB->Actor, Al);
		if (L->IsHidden() && !HiddenLive.Contains(RA.Id)) L->SetActorHiddenInGame(false);
		L->SetActorTransform(Ax);
		L->ShowReplayPose(W, Local);
	}
	if (bBall && D.Ball)
	{
		FTransform Bt;
		Bt.Blend(A.Ball, B.Ball, Al);
		D.Ball->SetActorTransform(Bt);
		D.Ball->SetActorHiddenInGame(!A.bBall);
	}
}

void FForesightLab::Takeover(AMatchDirector& D, FMan& M, double T)
{
	AAthlete* A = M.B.Get();
	if (!A) return;
	// he starts from the pose A shows him in now: the body put where A's is, the pose blended out of it (EndReplay)
	const TArray<FFsFrame>& F = Film->F;
	int32 I = 0;
	while (I + 1 < F.Num() && F[I + 1].T <= T) ++I;
	const FFsAth* RA = F.Num() ? F[I].Ath.FindByPredicate([&M](const FFsAth& X) { return X.Id == M.Id; }) : nullptr;
	A->SetActorHiddenInGame(false);
	if (RA)
	{
		TArray<FTransform> Local;
		Local.SetNum(RA->Rot.Num());
		for (int32 i = 0; i < RA->Rot.Num(); ++i) Local[i] = FTransform(FQuat(RA->Rot[i]), FVector(RA->Pos[i]));
		A->SetActorTransform(RA->Actor);
		A->ShowReplayPose(RA->Mesh, Local);
		A->EndReplay();
	}
	SetVisOffset(A, Flat(A->GetActorLocation() - Tr->PosW(M.Ent, T)));
	if (AAthlete* L = D.Athletes.FindRef(M.Id).Get()) { L->SetActorHiddenInGame(true); HiddenLive.Add(M.Id); }
	M.bTaken = true;
	UE_LOG(LogTemp, Display, TEXT("TAG foresight %s: #%d (%s) on his B body at %.2f s, %.0f cm off his sim spot"), *PlayTag, Tr->NumOf(M.Ent), *M.Why, T,
		FVector::Dist2D(A->GetActorLocation(), Tr->PosW(M.Ent, T)));
}

void FForesightLab::TickMen(AMatchDirector& D, double T, float Dt)
{
	const FTrace& Tc = *Tr;
	const FFsStep& St = Tc.S[Tc.StepAt(T)];
	for (int32 m = 0; m < Men.Num(); ++m)
	{
		FMan& M = Men[m];
		AAthlete* A = M.B.Get();
		if (!A) continue;
		if (!M.bTaken && T >= M.Win0) Takeover(D, M, T);
		const FVector Loc = Tc.PosW(M.Ent, T);
		const FVector Vel = Tc.VelW(M.Ent, T);
		const float Yaw = Tc.FaceW(M.Ent, T);
		const float VMax = Tc.VMax[M.Ent];
		FAthleteFootball F;
		F.bHasBall = St.Holder == M.Ent;
		F.bLive = true;
		F.CarrierDist = -1.f;
		A->SetFootball(F, Dt);
		// the scene he is in now (a later one takes over at its start)
		int32 Want = -1;
		for (const int32 i : M.Sc)
		{
			const FScene& S = Scenes[i];
			if (T >= S.WallS - 1e-6 && (S.bHold || T < S.WallEnd)) Want = i;
		}
		if (Want >= 0 && M.bTaken)
		{
			FScene& S = Scenes[Want];
			UAnimSequence* Seq = S.Seq.Get();
			if (!Seq) { M.Cur = -1; continue; }
			if (Want != M.Cur)
			{
				// started where its plan has the actor at this clip time (a frame late: its own time on)
				const double C0 = S.bLoop ? 0.0 : FMath::Min(S.ClipS + (T - S.WallS), FMath::Max(S.ClipS, static_cast<double>(Seq->GetPlayLength()) - 1.0 / 30.0));
				const FFsClip G(Seq, M.Crel, M.CrelFull, S.ClipS);
				const FTransform X0 = (C0 > S.ClipS + 1e-4 ? G.Actor(C0) : FTransform::Identity) * SceneXf(S.Anchor, S.Yaw);
				const FVector Before = A->GetActorLocation();
				const float YawBefore = static_cast<float>(A->GetActorRotation().Yaw);
				const FVector At(X0.GetLocation().X, X0.GetLocation().Y, Before.Z);
				const float AtYaw = static_cast<float>(X0.Rotator().Yaw);
				if (S.bLoop) A->BeginScene(Seq, Before, YawBefore, 0.f, true); // (a standing loop: where he is, the way he faces)
				else
				{
					if (!S.bEaseOnly) A->SetActorLocationAndRotation(At, FRotator(0.f, AtYaw, 0.f)); // (the warp below carries him from where he was)
					A->BeginScene(Seq, At, AtYaw, static_cast<float>(C0), false);
					if (S.bEaseOnly)
					{
						S.EaseCm = static_cast<float>(SceneEaseOf(A).Size2D());
						if (FVector::Dist2D(Before, At) > 80.f)
							UE_LOG(LogTemp, Display, TEXT("TAG foresight %s: #%d %s starts %.0f cm from where he is: a cut (the plan was wrong)"), *PlayTag, Tc.NumOf(M.Ent), *S.What, FVector::Dist2D(Before, At));
					}
					else
					{
						S.W0 = Flat(Before - At);
						S.WYaw0 = DYaw(AtYaw, YawBefore);
					}
				}
				S.bStarted = true;
				// (out of a scene into another: the gap the last one left, as its hand-back)
				if (M.Cur >= 0 && Scenes[M.Cur].HandBackCm < 0.f) Scenes[M.Cur].HandBackCm = static_cast<float>(FVector::Dist2D(Before, At));
				M.Cur = Want;
			}
			A->ForceBallHand(true, S.What == TEXT("throw") && T < S.WallK ? 0.2f : 0.f);
			A->Drive(Loc, Yaw, Vel, VMax, TEXT("scene"), 0.f, Dt, M.bLine);
			// the warp: before the sync frame only, from where he was onto the capture's own path
			if (!S.bLoop && !S.bEaseOnly && S.WallK > S.WallS && T < S.WallK)
			{
				const float W = 1.f - FMath::SmoothStep(static_cast<float>(S.WallS), static_cast<float>(S.WallK), static_cast<float>(T));
				A->SetActorLocationAndRotation(A->GetActorLocation() + S.W0 * W, FRotator(0.f, A->GetActorRotation().Yaw + S.WYaw0 * W, 0.f));
			}
		}
		else
		{
			if (M.Cur >= 0 && M.bTaken)
			{
				FScene& Was = Scenes[M.Cur];
				if (Was.HandBackCm < 0.f) Was.HandBackCm = static_cast<float>(FVector::Dist2D(A->GetActorLocation(), Loc));
				M.Cur = -1;
			}
			// between scenes: motion matching on the recording's exact future; a tackler steered onto his pair's start over
			// the 0.6 s before it
			FVector Steer = FVector::ZeroVector;
			for (const int32 i : M.Sc)
			{
				const FScene& S = Scenes[i];
				if (S.bEaseOnly && T < S.WallS && T > S.WallS - 0.6)
					Steer = Flat(S.Anchor - Tc.PosW(M.Ent, S.WallS)) * FMath::SmoothStep(static_cast<float>(S.WallS - 0.6), static_cast<float>(S.WallS), static_cast<float>(T));
			}
			TArray<FVector> Fut;
			Fut.SetNum(49);
			for (int32 k = 0; k < Fut.Num(); ++k) Fut[k] = Tc.PosW(M.Ent, T + k * FsFrame) + Steer;
			SetSimFutureExact(A, Fut);
			A->SetIntent(Tc.WantW(M.Ent, T));
			const bool bMoving = Vel.Size2D() > 30.f;
			A->Drive(Loc + Steer, Yaw, Vel, VMax, bMoving ? TEXT("run") : TEXT("idle"), 0.f, Dt, M.bLine);
		}
		if (!M.bTaken) continue;
		// a capture keeping him down while the sim has him running
		const FFsEntStep& Es = St.E[M.Ent];
		if (A->PelvisZ() - A->GetActorLocation().Z < 60.f && Vel.Size2D() > 100.f && Es.State != static_cast<uint8>(tag::EntState::Down))
		{
			M.DownSecs += Dt;
			M.DownM += Vel.Size2D() * Dt / 100.0;
		}
	}
}

void FForesightLab::TickBall(AMatchDirector& D, double T)
{
	if (!D.Ball) return;
	const FTrace& Tc = *Tr;
	const FFsStep& St = Tc.S[Tc.StepAt(T)];
	auto ManOf = [this](int32 Ent) -> FMan* { for (FMan& M : Men) if (M.Ent == Ent && M.bTaken && M.B.IsValid()) return &M; return nullptr; };
	// the planned flight: from the hand that throws it to the hands that meet it
	const FScene* Throw = Scenes.FindByPredicate([](const FScene& S) { return S.What == TEXT("throw"); });
	const FScene* Meet = Scenes.FindByPredicate([](const FScene& S) { return S.bCatchPoint && S.What != TEXT("handoff back"); });
	FVector P = FVector::ZeroVector;
	FRotator R = FRotator::ZeroRotator;
	bool bHave = false;
	FMan* Holder = St.Holder >= 0 ? ManOf(St.Holder) : nullptr;
	if (Throw && Meet && T >= Throw->WallK && T < Meet->WallK && ManOf(Men[Throw->Man].Ent))
	{
		if (!bFlight)
		{
			// launched from where the hand has it now, timed to meet the hands at the sim's contact
			bFlight = true;
			FlightT0 = T;
			FlightT1 = Meet->WallK;
			FlightP0 = BallShownPrev;
			FlightP1 = Meet->CatchPoint;
			const double Span = FMath::Max(0.05, FlightT1 - FlightT0);
			FlightV0 = (FlightP1 - FlightP0 - FVector(0, 0, -980.0) * (0.5 * Span * Span)) / Span;
			ReleaseGapCm = static_cast<float>(FVector::Dist(FlightP0, Throw->PlanSyncW)); // (the hand's ball against the plan's hand)
		}
		const double Tau = T - FlightT0;
		P = FlightP0 + FlightV0 * Tau + FVector(0, 0, -980.0) * (0.5 * Tau * Tau);
		const FVector V = FlightV0 + FVector(0, 0, -980.0) * Tau;
		R = V.Rotation();
		bHave = true;
		MidFlightGapCm = FMath::Max(MidFlightGapCm, static_cast<float>(FVector::Dist(P, Tc.BallW(T))));
	}
	else if (St.BallMode == static_cast<uint8>(tag::BallMode::Held) && Holder)
	{
		AAthlete* A = Holder->B.Get();
		if (BallHolderWas != St.Holder) { BallHolderWas = St.Holder; BallHolderT = T; }
		FVector Hold;
		FRotator HoldR;
		if (A->GetBallHold(Hold, HoldR))
		{
			// out of the air or another man's hands: from between his hands to his hold over 0.3 s (both on his body)
			const bool bFresh = T - BallHolderT < 0.3 && T > 0.5;
			P = bFresh ? FMath::Lerp(A->HandsMid(), Hold, FMath::SmoothStep(0.f, 0.3f, static_cast<float>(T - BallHolderT))) : Hold;
			R = HoldR;
			bHave = true;
		}
	}
	else if (St.BallMode == static_cast<uint8>(tag::BallMode::Snap) && Tc.Qb >= 0)
	{
		if (FMan* Q = ManOf(Tc.Qb))
		{
			// the snap: off the turf at the line to his hands as the sim has it there
			double Held = 0.4;
			for (const FFsStep& X : Tc.S) if (X.BallMode == static_cast<uint8>(tag::BallMode::Held)) { Held = X.T; break; }
			P = FMath::Lerp(Tc.BallW(0.0), Q->B->HandsMid(), FMath::SmoothStep(0.f, 1.f, static_cast<float>(T / FMath::Max(0.05, Held))));
			R = Tc.Dir > 0 ? FRotator::ZeroRotator : FRotator(0.f, 180.f, 0.f);
			bHave = true;
		}
	}
	if (St.BallMode != static_cast<uint8>(tag::BallMode::Held)) BallHolderWas = -2;
	if (bHave)
	{
		D.Ball->SetActorLocationAndRotation(P, R);
		D.Ball->SetActorHiddenInGame(false);
	}
	else
	{
		// nobody in the lab has it: A's ball
		const TArray<FFsFrame>& F = Film->F;
		int32 I = 0;
		while (I + 1 < F.Num() && F[I + 1].T <= T) ++I;
		const FFsFrame& A = F[I];
		const FFsFrame& B = F[FMath::Min(I + 1, F.Num() - 1)];
		const float Al = B.T > A.T ? static_cast<float>(FMath::Clamp((T - A.T) / (B.T - A.T), 0.0, 1.0)) : 0.f;
		FTransform Bt;
		Bt.Blend(A.Ball, B.Ball, Al);
		D.Ball->SetActorTransform(Bt);
		D.Ball->SetActorHiddenInGame(!A.bBall);
	}
	BallShownPrev = D.Ball->GetActorLocation();
}

void FForesightLab::Tick(AMatchDirector& D, float Dt)
{
	if (!Tr || !Film) { Finish(D); return; }
	APlayerController* PC = D.GetWorld() ? D.GetWorld()->GetFirstPlayerController() : nullptr;
	bool bNext = false;
	if (PC && !bFilm)
	{
		bNext = PC->WasInputKeyJustPressed(EKeys::SpaceBar) || PC->WasInputKeyJustPressed(EKeys::Gamepad_FaceButton_Bottom);
		if (PC->WasInputKeyJustPressed(EKeys::S))
		{
			Dilation = Dilation > 0.75f ? 0.5f : Dilation > 0.375f ? 0.25f : 1.f;
			UGameplayStatics::SetGlobalTimeDilation(D.GetWorld(), Dilation);
		}
		if (PC->WasInputKeyJustPressed(EKeys::C)) { bTight = !bTight; D.MarkCameraCut(TEXT("foresight framing")); }
	}
	const bool bB = Phase >= 2;
	if (D.Overlay)
		D.Overlay->SetHint(FString::Printf(TEXT("%s   %s   %.2f s%s"), bB ? TEXT("FORESIGHT, planned (B)") : TEXT("LIVE, as played (A)"), *PlayTag, Clock,
			bFilm ? TEXT("") : *FString::Printf(TEXT("   SPACE next  S %.2gx  C %s"), Dilation, bTight ? TEXT("tight") : TEXT("wide"))));
	if (GEngine)
		for (int32 i = 0; i < Lines.Num() && i < 14; ++i)
			GEngine->AddOnScreenDebugMessage(static_cast<uint64>(0xF0E5000 + i), 0.05f, FColor::White, Lines[i]);
	FrameClock = Clock;
	if (Phase == 1)
	{
		// pass A: the play as it was drawn
		ShowFilmAt(D, Clock, false, true);
		ApplyCamera(D, Clock);
		if (bFilm) FScreenshotRequest::RequestScreenshot(FString::Printf(TEXT("%s/fs_%s_A_%05d.png"), *FilmDir, *PlayTag, FilmFrame++), true, false);
		Clock += Dt;
		if (Clock > EndT + 1e-4 || bNext)
		{
			Phase = 2;
			WarmFrames = 0;
			FilmFrame = 0;
			Clock = 0.0;
		}
		return;
	}
	if (Phase == 2)
	{
		// pass B's bodies: fresh ones for a second showing, warmed for a few frames out of sight
		if (WarmFrames == 0)
		{
			if (PassNo > 0)
				for (FMan& M : Men) { if (AAthlete* A = M.B.Get()) A->Destroy(); SpawnMan(D, M); }
			for (FScene& S : Scenes) { S.bStarted = S.bSyncSeen = false; S.EaseCm = S.HandBackCm = S.SyncErrCm = -1.f; S.W0 = FVector::ZeroVector; S.WYaw0 = 0.f; }
			for (const int32 Id : HiddenLive) if (AAthlete* L = D.Athletes.FindRef(Id).Get()) L->SetActorHiddenInGame(false);
			HiddenLive.Reset();
			bFlight = false;
			BallHolderWas = -2;
			MidFlightGapCm = 0.f;
			ReleaseGapCm = -1.f;
			if (!bMeasuredB) MeterB = MakeUnique<FMeter>();
		}
		for (FMan& M : Men)
			if (AAthlete* A = M.B.Get())
			{
				FAthleteFootball F;
				F.bLive = true;
				F.CarrierDist = -1.f;
				A->SetFootball(F, Dt);
				A->Drive(Tr->PosW(M.Ent, 0.0), Tr->FaceW(M.Ent, 0.0), FVector::ZeroVector, Tr->VMax[M.Ent], TEXT("idle"), 0.f, Dt, M.bLine);
			}
		ShowFilmAt(D, 0.0, false, true);
		ApplyCamera(D, 0.0);
		if (++WarmFrames >= 4)
		{
			Phase = 3;
			Clock = 0.0;
			D.MarkCameraCut(TEXT("foresight B"));
		}
		return;
	}
	if (Phase == 3)
	{
		// pass B: the men in the action on their planned captures, everyone else as A showed him
		TickMen(D, Clock, Dt);
		ShowFilmAt(D, Clock, true, false);
		TickBall(D, Clock);
		ApplyCamera(D, Clock);
		for (FScene& S : Scenes)
		{
			// the planner checked: the hand placed at the sync frame against where it is drawn
			if (S.bSyncSeen || !S.bStarted || Clock < S.WallK || S.SyncBone == INDEX_NONE) continue;
			S.bSyncSeen = true;
			if (const AAthlete* A = Men[S.Man].B.Get())
			{
				FVector Hl, Hr;
				const FVector Shown = S.SyncBone == -2 ? A->HandsMid() : (A->Hands(Hl, Hr) ? Hr : A->HandsMid());
				// (the plan at the clip time this frame shows, not at the sync frame itself: frames fall between)
				const FFsClip G(S.Seq.Get(), Men[S.Man].Crel, Men[S.Man].CrelFull, S.ClipS);
				const double C = S.ClipS + (Clock - S.WallS);
				const FVector Planned = WorldOf(S.Anchor, S.Yaw, S.SyncBone == -2 ? G.Hands(C) : G.Point(S.SyncBone, C));
				S.SyncErrCm = static_cast<float>(FVector::Dist(Shown, Planned));
			}
		}
		if (bFilm) FScreenshotRequest::RequestScreenshot(FString::Printf(TEXT("%s/fs_%s_B_%05d.png"), *FilmDir, *PlayTag, FilmFrame++), true, false);
		Clock += Dt;
		if (Clock > EndT + 1e-4 || bNext)
		{
			if (!bMeasuredB && Clock > EndT) { bMeasuredB = true; Measure(D); }
			++PassNo;
			for (FMan& M : Men) if (AAthlete* A = M.B.Get()) A->SetActorHiddenInGame(true);
			if (bFilm || PassNo >= 2) { Finish(D); return; }
			Phase = 1;
			Clock = 0.0;
			FilmFrame = 0;
			for (const int32 Id : HiddenLive) if (AAthlete* L = D.Athletes.FindRef(Id).Get()) L->SetActorHiddenInGame(false);
			HiddenLive.Reset();
			D.MarkCameraCut(TEXT("foresight A"));
		}
	}
}

void FForesightLab::Finish(AMatchDirector& D)
{
	if (!bMeasuredB && Tr && MeterB && MeterB->F.Num()) { bMeasuredB = true; Measure(D); }
	DestroyMen(D);
	for (auto& KV : D.Athletes) if (KV.Value) KV.Value->EndReplay();
	if (D.GetWorld()) UGameplayStatics::SetGlobalTimeDilation(D.GetWorld(), 1.f);
	if (D.Overlay)
	{
		D.Overlay->SetHint(TEXT(""));
		D.Overlay->SetHudVisible(true);
		D.Overlay->SetClockOffset(0);
	}
	Phase = 0;
	D.bCutNext = true;
	D.MarkCameraCut(TEXT("foresight out"));
	D.State = EMatchState::Post;
	D.ApplyPlay();
	bool bAll = true;
	for (const FString& K : Types) bAll = bAll && Taken.FindRef(K) >= PerType;
	if (bAll && bFilm)
	{
		UE_LOG(LogTemp, Display, TEXT("TAG foresight done: %d plays of %s"), PlayNo, *FString::Join(Types.Array(), TEXT(",")));
		FPlatformMisc::RequestExit(false);
	}
}

// ------------------------------------------------------------------ the numbers
void FForesightLab::Report(const FString& Line)
{
	Lines.Add(Line);
	UE_LOG(LogTemp, Display, TEXT("TAG foresight %s %s"), *PlayTag, *Line);
}

void FForesightLab::Measure(AMatchDirector& D)
{
	const FTrace& T = *Tr;
	const FMeter* Ms[2] = {MeterA.Get(), MeterB.Get()};
	TArray<FString> Csv;
	Csv.Add(TEXT("play,type,metric,live,foresight"));
	auto Num = [](double V) { return V < -1e8 ? FString(TEXT("-")) : FString::Printf(TEXT("%.2f"), V); };
	auto Both = [&](const FString& Name, double A, double B)
	{
		Report(FString::Printf(TEXT("%s live %s foresight %s"), *Name, *Num(A), *Num(B)));
		Csv.Add(FString::Printf(TEXT("%s,%s,%s,%s,%s"), *PlayTag, *PlayType, *Name, *Num(A), *Num(B)));
	};
	auto BOnly = [&](const FString& Name, double B)
	{
		Report(FString::Printf(TEXT("%s foresight %s"), *Name, *Num(B)));
		Csv.Add(FString::Printf(TEXT("%s,%s,%s,-,%s"), *PlayTag, *PlayType, *Name, *Num(B)));
	};
	constexpr double None = -1e9;
	auto ManId = [&T](int32 E) { return T.IdOf(E); };
	// ---- the ball at a contact (catch, interception, handoff): to the nearer hand and the hands' middle; frames with it
	// inside his body (helmet, pads, hips) from 0.5 s before to 0.35 s after
	auto Contact = [&](const TCHAR* Name, double Te, int32 Ent)
	{
		double Out[2][3];
		for (int32 p = 0; p < 2; ++p)
		{
			const FMeter& M = *Ms[p];
			Out[p][0] = Out[p][1] = Out[p][2] = None;
			const int32 F = M.FrameAt(Te);
			const FFsMan* S = F >= 0 ? M.F[F].Find(ManId(Ent)) : nullptr;
			if (!S) continue;
			const FVector B = M.F[F].Ball;
			Out[p][0] = FMath::Min(FVector::Dist(B, S->HL), FVector::Dist(B, S->HR));
			Out[p][1] = FVector::Dist(B, S->Mid);
			int32 In = 0;
			for (const FFsMeterFrame& Fr : M.F)
			{
				if (Fr.T < Te - 0.5 || Fr.T > Te + 0.35) continue;
				const FFsMan* X = Fr.Find(ManId(Ent));
				if (!X) continue;
				for (int32 k = 0; k < X->NSph; ++k)
					if (FVector::Dist(Fr.Ball, FVector(X->Sph[k].X, X->Sph[k].Y, X->Sph[k].Z)) < X->Sph[k].W) { ++In; break; }
			}
			Out[p][2] = In;
		}
		Both(FString::Printf(TEXT("%s_ball_to_hand_cm"), Name), Out[0][0], Out[1][0]);
		Both(FString::Printf(TEXT("%s_ball_to_hands_mid_cm"), Name), Out[0][1], Out[1][1]);
		Both(FString::Printf(TEXT("%s_ball_in_body_frames"), Name), Out[0][2], Out[1][2]);
	};
	const int32 Thr = T.Find(TEXT("throw"));
	const int32 Cat = FMath::Max(T.Find(TEXT("catch")), FMath::Max(T.Find(TEXT("divecatch")), T.Find(TEXT("int"))));
	if (Cat >= 0 && T.Ev[Cat].A >= 0) Contact(*T.Ev[Cat].Type, T.Ev[Cat].T, T.Ev[Cat].A);
	const int32 Hof = T.Find(TEXT("handoff"));
	if (Hof >= 0 && T.Ev[Hof].B >= 0 && PlayType == TEXT("run")) Contact(TEXT("handoff"), T.Ev[Hof].T, T.Ev[Hof].B);
	// ---- the release: the ball to the throwing hand on the first frame it is away; the hand's way against the ball's
	if (Thr >= 0 && T.Qb >= 0)
	{
		double Gap[2] = {None, None}, Ang[2] = {None, None};
		for (int32 p = 0; p < 2; ++p)
		{
			const FMeter& M = *Ms[p];
			const int32 F = M.FrameAt(T.Ev[Thr].T);
			if (F < 1 || F + 1 >= M.F.Num()) continue;
			const FFsMan* S0 = M.F[F - 1].Find(ManId(T.Qb));
			const FFsMan* S1 = M.F[F].Find(ManId(T.Qb));
			if (!S0 || !S1) continue;
			Gap[p] = FVector::Dist(M.F[F].Ball, S1->HR);
			const FVector Hv = S1->HR - S0->HR, Bv = M.F[F + 1].Ball - M.F[F].Ball;
			if (Hv.Size() > 1.0 && Bv.Size() > 1.0) Ang[p] = FMath::RadiansToDegrees(FMath::Acos(FMath::Clamp(FVector::DotProduct(Hv.GetSafeNormal(), Bv.GetSafeNormal()), -1.0, 1.0)));
		}
		Both(TEXT("release_ball_to_hand_cm"), Gap[0], Gap[1]);
		Both(TEXT("release_hand_vs_ball_deg"), Ang[0], Ang[1]);
		// ---- the windup shown against the capture's own
		double ShownA = None, CapA = None, RMin = 9.0, RMax = 0.0;
		for (const FFsMeterFrame& Fr : MeterA->F)
		{
			const FFsMan* S = Fr.Find(ManId(T.Qb));
			if (!S || !S->bThrow || Fr.T > T.Ev[Thr].T + 0.1) continue;
			if (ShownA < -1e8 && S->KeyT >= 0.f && S->ClipT >= 0.f)
			{
				ShownA = (S->KeyT - S->ClipT) / FMath::Max(0.1f, S->Rate);
				const FFsThrow Mx = MeasureThrow(Cast<UAnimSequence>(S->ThrowClip.Get()));
				if (Mx.Rel > 0.f) CapA = Mx.Rel - Mx.Onset;
			}
			RMin = FMath::Min(RMin, static_cast<double>(S->Rate));
			RMax = FMath::Max(RMax, static_cast<double>(S->Rate));
		}
		const FScene* Ts = Scenes.FindByPredicate([](const FScene& S) { return S.What == TEXT("throw"); });
		Both(TEXT("windup_shown_s"), ShownA, Ts ? Ts->ClipK - Ts->ClipS : None);
		Both(TEXT("windup_capture_s"), CapA, Ts ? Ts->ClipK - Ts->ClipS : None);
		Both(TEXT("windup_rate_min"), RMin < 8.0 ? RMin : None, Ts ? 1.0 : None);
		Both(TEXT("windup_rate_max"), RMax > 0.0 ? RMax : None, Ts ? 1.0 : None);
		// ---- the ball in flight: its frame-to-frame jerk (cm / frame^2)
		const double T1 = Cat >= 0 ? T.Ev[Cat].T : T.EndT();
		double Jerk[2] = {None, None};
		for (int32 p = 0; p < 2; ++p)
		{
			const FMeter& M = *Ms[p];
			double J = 0.0;
			for (int32 i = 1; i + 1 < M.F.Num(); ++i)
				if (M.F[i - 1].T > T.Ev[Thr].T + 0.05 && M.F[i + 1].T < T1 - 0.02)
					J = FMath::Max(J, (M.F[i + 1].Ball - 2.0 * M.F[i].Ball + M.F[i - 1].Ball).Size());
			Jerk[p] = J;
		}
		Both(TEXT("ball_flight_jerk_cm_per_frame2"), Jerk[0], Jerk[1]);
	}
	// ---- the tackle: the tackler's hands to the carrier's body at the contact, planted feet sliding after, the carrier's
	// body at rest against the sim's spot
	for (const FScene& Sc : Scenes)
	{
		if (Sc.What != TEXT("tackled") && Sc.What != TEXT("sacked")) continue;
		const int32 C = Men[Sc.Man].Ent;
		const FScene* Tk = Scenes.FindByPredicate([&Sc](const FScene& X) { return (X.What == TEXT("tackle") || X.What == TEXT("sack")) && FMath::Abs(X.WallS - Sc.WallS) < 1e-6; });
		const int32 Dn = Tk ? Men[Tk->Man].Ent : -1;
		double Reach[2] = {None, None}, Slide[2] = {None, None}, Rest[2] = {None, None};
		for (int32 p = 0; p < 2; ++p)
		{
			const FMeter& M = *Ms[p];
			const int32 F = M.FrameAt(Sc.WallS);
			const FFsMan* Cs = F >= 0 ? M.F[F].Find(ManId(C)) : nullptr;
			const FFsMan* Ds = F >= 0 && Dn >= 0 ? M.F[F].Find(ManId(Dn)) : nullptr;
			if (Cs && Ds)
			{
				double R = 1e9;
				for (const FVector& H : {Ds->HL, Ds->HR})
					for (int32 k = 0; k < Cs->NSph; ++k)
						R = FMath::Min(R, FMath::Max(0.0, FVector::Dist(H, FVector(Cs->Sph[k].X, Cs->Sph[k].Y, Cs->Sph[k].Z)) - Cs->Sph[k].W));
				Reach[p] = R < 1e8 ? R : None;
			}
			// planted feet (under their threshold for 3 frames or more) and how far they travel from the contact to the end
			double S = 0.0;
			for (const int32 Who : {C, Dn})
			{
				if (Who < 0) continue;
				for (int32 Foot = 0; Foot < 2; ++Foot)
				{
					int32 Run = 0;
					double RunTravel = 0.0;
					for (int32 i = FMath::Max(1, F); i < M.F.Num(); ++i)
					{
						const FFsMan* X = M.F[i].Find(ManId(Who));
						const FFsMan* Xp = M.F[i - 1].Find(ManId(Who));
						if (!X || !Xp) { Run = 0; RunTravel = 0.0; continue; }
						const FVector Fp = Foot ? X->FR : X->FL, Fq = Foot ? Xp->FR : Xp->FL;
						if (Fp.Z < X->FootZ && Fq.Z < X->FootZ)
						{
							++Run;
							RunTravel += FVector::Dist2D(Fp, Fq);
							if (Run == 3) S += RunTravel;
							else if (Run > 3) S += FVector::Dist2D(Fp, Fq);
						}
						else { Run = 0; RunTravel = 0.0; }
					}
				}
			}
			Slide[p] = S;
			if (M.F.Num())
				if (const FFsMan* X = M.F.Last().Find(ManId(C))) Rest[p] = FVector::Dist2D(X->Pel, Sc.SpotW);
		}
		Both(TEXT("tackle_hands_to_body_cm"), Reach[0], Reach[1]);
		Both(TEXT("tackle_planted_foot_slide_cm"), Slide[0], Slide[1]);
		Both(TEXT("tackle_carrier_rest_vs_spot_cm"), Rest[0], Rest[1]);
	}
	// ---- per man in the action, over his window: clip changes a second (motion matching's own picks apart) and ground glide
	double Changes[2] = {0, 0}, MMChanges[2] = {0, 0}, Secs[2] = {0, 0}, Glide[2] = {0, 0};
	for (const FMan& Mn : Men)
		for (int32 p = 0; p < 2; ++p)
		{
			const FMeter& M = *Ms[p];
			FString Last;
			bool bLastMM = false;
			FVector PelPrev = FVector::ZeroVector;
			bool bHavePrev = false;
			int32 PlantRun[2] = {0, 0};
			double TPrev = 0.0;
			for (const FFsMeterFrame& Fr : M.F)
			{
				if (Fr.T < Mn.Win0 || Fr.T > EndT) continue;
				const FFsMan* X = Fr.Find(Mn.Id);
				if (!X) continue;
				const FString Clip = ClipName(X->Anim);
				const bool bMM = X->Anim.StartsWith(TEXT("mm:"));
				if (!Last.IsEmpty() && Clip != Last) (bMM && bLastMM ? MMChanges[p] : Changes[p]) += 1.0;
				Last = Clip;
				bLastMM = bMM;
				PlantRun[0] = X->FL.Z < X->FootZ ? PlantRun[0] + 1 : 0;
				PlantRun[1] = X->FR.Z < X->FootZ ? PlantRun[1] + 1 : 0;
				if (bHavePrev)
				{
					const double Dt = FMath::Max(1e-3, Fr.T - TPrev);
					const double V = FVector::Dist2D(X->Pel, PelPrev) / Dt;
					if (X->Pel.Z < 60.0 && V > 100.0 && PlantRun[0] < 3 && PlantRun[1] < 3) Glide[p] += FVector::Dist2D(X->Pel, PelPrev);
					Secs[p] += Dt;
				}
				PelPrev = X->Pel;
				TPrev = Fr.T;
				bHavePrev = true;
			}
		}
	Both(TEXT("clip_changes_per_man_s"), Secs[0] > 0 ? Changes[0] / Secs[0] : None, Secs[1] > 0 ? Changes[1] / Secs[1] : None);
	Both(TEXT("mm_pick_changes_per_man_s"), Secs[0] > 0 ? MMChanges[0] / Secs[0] : None, Secs[1] > 0 ? MMChanges[1] / Secs[1] : None);
	Both(TEXT("ground_glide_cm"), Glide[0], Glide[1]);
	// ---- B only: what foresight needed and where it still had to give
	for (const FScene& S : Scenes)
	{
		const FString Who = FString::Printf(TEXT("%s_%d"), *S.What.Replace(TEXT(" "), TEXT("_")), Tr->NumOf(Men[S.Man].Ent));
		if (S.bLead) BOnly(Who + TEXT("_lead_needed_s"), S.Lead);
		BOnly(Who + TEXT("_warp_planned_cm"), S.PlanWarpCm);
		BOnly(Who + TEXT("_warp_planned_deg"), S.PlanWarpDeg);
		if (S.bStarted && !S.bEaseOnly && !S.bLoop) { BOnly(Who + TEXT("_warp_shown_cm"), S.W0.Size2D()); BOnly(Who + TEXT("_warp_shown_deg"), FMath::Abs(S.WYaw0)); }
		if (S.EaseCm >= 0.f) BOnly(Who + TEXT("_entry_ease_cm"), S.EaseCm);
		if (S.bCatchPoint) BOnly(Who + TEXT("_ball_endpoint_shift_cm"), S.EndShift);
		if (S.RestCm >= 0.f) BOnly(Who + TEXT("_capture_rest_vs_spot_cm"), S.RestCm);
		if (S.HandBackCm >= 0.f) BOnly(Who + TEXT("_hand_back_gap_cm"), S.HandBackCm);
		if (S.SyncErrCm >= 0.f) BOnly(Who + TEXT("_planned_vs_shown_hand_cm"), S.SyncErrCm);
	}
	if (Scenes.ContainsByPredicate([](const FScene& S) { return S.What == TEXT("throw"); }))
	{
		BOnly(TEXT("ball_mid_flight_gap_to_sim_cm"), MidFlightGapCm);
		if (ReleaseGapCm >= 0.f) BOnly(TEXT("ball_launch_vs_planned_hand_cm"), ReleaseGapCm);
	}
	for (const FMan& M : Men)
		if (M.DownSecs > 0.0)
		{
			BOnly(FString::Printf(TEXT("down_while_sim_runs_s_%d"), Tr->NumOf(M.Ent)), M.DownSecs);
			BOnly(FString::Printf(TEXT("down_while_sim_runs_m_%d"), Tr->NumOf(M.Ent)), M.DownM);
		}
	// the file: Saved/Foresight/<seed>_<q>_<clock>.csv
	int32 Seed = -1;
	FParse::Value(FCommandLine::Get(), TEXT("TagWeatherSeed="), Seed);
	const FString Dir = FPaths::ProjectSavedDir() / TEXT("Foresight");
	IFileManager::Get().MakeDirectory(*Dir, true);
	const int32 Cl = FMath::Max(0, FMath::RoundToInt(T.Clock));
	const FString Path = Dir / FString::Printf(TEXT("%d_q%d_%02d-%02d_%s.csv"), Seed >= 0 ? Seed : static_cast<int32>(D.BroadcastSeed), T.Q, Cl / 60, Cl % 60, *PlayType);
	FFileHelper::SaveStringToFile(FString::Join(Csv, TEXT("\n")) + TEXT("\n"), *Path);
	UE_LOG(LogTemp, Display, TEXT("TAG foresight %s numbers: %s"), *PlayTag, *Path);
}

// ------------------------------------------------------------------ the body's private parts
void FForesightLab::SetSimFutureExact(AAthlete* A, const TArray<FVector>& Fut)
{
	// the recording's own future, every 1/30 s for 1.6 s from this frame (no lag: the recording is the shown time)
	const int32 N = FMath::Min(Fut.Num(), static_cast<int32>(UE_ARRAY_COUNT(A->SimFut)));
	for (int32 k = 0; k < N; ++k) A->SimFut[k] = Fut[k];
	for (int32 k = N; k < static_cast<int32>(UE_ARRAY_COUNT(A->SimFut)); ++k) A->SimFut[k] = Fut.Num() ? Fut.Last() : A->GetActorLocation();
	A->SimFutFrame = GFrameCounter;
	A->SimFutKind = 1;
	A->SimFutLag = 0.f;
}

void FForesightLab::SetVisOffset(AAthlete* A, const FVector& Off) { A->VisOffset = FVector(Off.X, Off.Y, 0.0); A->LastSimLoc = A->GetActorLocation() - A->VisOffset; }
FVector FForesightLab::SceneEaseOf(const AAthlete* A) { return A->SceneEaseOff; }
const FUniform* FForesightLab::UniformOf(const AAthlete* A) { return &A->CurUniform; }
FTransform FForesightLab::CrelOf(const AAthlete* A, bool bScaled)
{
	const USkeletalMeshComponent* V = A->Visible();
	FTransform C = V ? V->GetComponentTransform().GetRelativeTransform(A->GetActorTransform()) : FTransform::Identity;
	if (!bScaled) C.SetScale3D(FVector::OneVector);
	return C;
}
