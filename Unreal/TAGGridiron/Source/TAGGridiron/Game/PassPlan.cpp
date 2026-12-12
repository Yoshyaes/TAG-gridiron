// The pass's plays on the ball, as the sim commits them at the release (Game/PassPlan.h).
#include "Game/PassPlan.h"

#include "Game/MatchDirector.h"
#include "Game/TagSeams.h"
#include "Render/Athlete.h"
#include "Render/Coords.h"
#include "Sim/CatchDiveCaps.h"
#include "Sim/Game.h"
#include "Sim/PlaySim.h"

#include "Animation/AnimSequence.h"
#include "Components/SkeletalMeshComponent.h"
#include "Dom/JsonObject.h"

using namespace TagCoords;

namespace
{
	// ---- the plan's bounds
	// s of run-in the shortest start needs (crossfaded in from the pose shown: a back's dump-off 2-4 m from the passer flies
	// 0.05-0.15 s, and at 0.15 those 21 catches in 14 games had no plan, 20 of them far from the hands, tk5 2026-11-30)
	// (0.02: a flight of one or two sim steps - a ball batted at the line and picked, a pitch to a back at the mesh - was
	// unplanned at 0.05 and caught a metre off the hands, the tackle on him a frame later)
	constexpr double kMinRun = 0.02;
	constexpr double kRunCpu = 0.9;      // s of run-in at most (a CPU man)
	constexpr double kRunUser = 0.5;     // ... a man a human drives (his stick has him until then)
	// cm the body is eased onto its capture's path before the contact, at most (past it the capture is moved to the body,
	// its hands off the ball by the rest: at 45 cm that was 7 starts in 10 and the ball came through the body on short passes)
	constexpr float kWarpCap = 75.f;
	// the run-in's mean rate (the capture's clip seconds a second) the plan may pick to start the capture on the body, and the
	// turn of the capture about the sim's hand point off his facing there (deg)
	constexpr double kRateLo = 0.75, kRateHi = 1.4;
	constexpr float kYawFree = 25.f;
	// cm of start warp that cost as much as anything else the choice weighs at 1 (a quarter faster clip, a 20 deg turn, the
	// hands 4 cm off the ball's height: at 25 the choice took a 20-75 cm warp over a capture that started on the body in 1
	// plan in 4, cs2; at 8 the start warp's median is 7 cm over 600 plans re-chosen from their logged costs, cs3 - lower,
	// and picks with the ball near the torso before the hands go up)
	constexpr float kWarpPer = 8.f;
	// the choice's variety: each start of a capture on a man this match costs it kVarPer, among the captures within kVarBand of
	// the best fit only (so it never takes a clearly worse fit). One catch capture was 18 % of 966 catches in 28 games, 14 in
	// one game: a sprinting receiver's catch over the shoulder at the chest is the most common catch asked for, and its hands
	// reach 68 cm out in front of its body (the sim's 35), which lets it start on a fast man's body where the others start
	// 25-80 cm off - its runner-up was within 3 units in only 38 % of its picks. Re-chosen from 1202 logged plans: 1.5 / 3
	// took it to 13 % (9 a game at most), the start warp's median 1 -> 3.5 cm, p90 37 -> 39 cm, hands' height unchanged, cv1
	constexpr double kVarPer = 1.5, kVarBand = 3.0;
	// the choice's cost, in parts (the plan's log names the part that kept a capture starting nearer the body from being taken)
	constexpr int32 kTerms = 12;
	const TCHAR* const kTermNames[kTerms] = {TEXT("name"), TEXT("speed"), TEXT("warp"), TEXT("start turn"), TEXT("hands' height"), TEXT("root off his spot"), TEXT("exit"), TEXT("hand side"), TEXT("ball through the body"), TEXT("late run-in"), TEXT("clip rate"), TEXT("turn")};
	// cm off the plan's start the body may be at its start before the capture is chosen again from there
	constexpr float kStartTol = 8.f;
	// s from the hands' middle to the carrying socket once the sim has the catch: the sim's own time to secure it (no
	// tackle's contact on him before then)
	double HoldBlend() { return FMath::Max(0.05, tag::tune().catchSecure); }

	FVector Flat(const FVector& V) { return FVector(V.X, V.Y, 0.0); }
	float YawOf(const FVector& V) { return static_cast<float>(FMath::RadiansToDegrees(FMath::Atan2(V.Y, V.X))); }
	float DYaw(float From, float To) { return FMath::FindDeltaAngleDegrees(From, To); }
	FVector Rot(float Yaw, const FVector& V) { return FRotator(0.f, Yaw, 0.f).RotateVector(V); }
	FTransform SceneXf(const FVector& Anchor, float Yaw) { return FTransform(FRotator(0.f, Yaw, 0.f), FVector(Anchor.X, Anchor.Y, 0.0)); }
	FVector WorldOf(const FVector& Anchor, float Yaw, const FVector& P) { return FVector(Anchor.X, Anchor.Y, 0.0) + Rot(Yaw, P); }

	// ---- a capture's bones from its own data (as the foresight lab and CatchContactT read them)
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

	/** A capture in a scene's frame: where AAthlete::TickScene puts the actor at clip time C of a scene begun at clip time S
	 *  (anchor at the origin, yaw 0) and where a bone of the visible body is then (the foresight lab's FFsClip). */
	struct FClipGeo
	{
		const UAnimSequence* Seq = nullptr;
		FTransform Crel = FTransform::Identity, CrelFull = FTransform::Identity, Lock = FTransform::Identity;
		double S = 0.0;
		FClipGeo(const UAnimSequence* InSeq, const FTransform& InCrel, const FTransform& InCrelFull, double InS)
			: Seq(InSeq), Crel(InCrel), CrelFull(InCrelFull), S(InS)
		{
			if (Seq) Lock = RootLockOf(Seq);
		}
		double Len() const { return Seq ? Seq->GetPlayLength() : 0.0; }
		double Clamp(double C) const { return FMath::Clamp(C, S, FMath::Max(S, Len() - 1.0 / 30.0)); }
		FTransform Actor(double C) const
		{
			const FTransform RM = Seq->ExtractRootMotionFromRange(S, Clamp(C), FAnimExtractContext(0.0, true));
			return Crel.Inverse() * RM * Crel;
		}
		FVector Root(double C) const { return Actor(C).GetLocation(); }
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
		float Yaw(double C) const { return static_cast<float>(Actor(C).Rotator().Yaw); }
		/** The way his hips face at C (from the thighs: UE's Y is to the right of X). */
		float BodyYaw(double C) const
		{
			const int32 L = BoneOf(Seq, TEXT("thigh_l")), R = BoneOf(Seq, TEXT("thigh_r"));
			if (L == INDEX_NONE || R == INDEX_NONE) return Yaw(C);
			const FVector Rt = Flat(Point(R, C) - Point(L, C));
			return Rt.Size() > 1.0 ? YawOf(FVector(Rt.Y, -Rt.X, 0.0)) : Yaw(C);
		}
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
	};

	FTransform CrelOf(const AAthlete* A, bool bScaled)
	{
		const USkeletalMeshComponent* V = A->Visible();
		FTransform C = V ? V->GetComponentTransform().GetRelativeTransform(A->GetActorTransform()) : FTransform::Identity;
		if (!bScaled) C.SetScale3D(FVector::OneVector);
		return C;
	}

	/** A capture that puts its man on the turf (hips under 45 cm at some frame: pack_index.json "pzmin"). */
	bool GoesDown(const FString& Name)
	{
		const TSharedPtr<FJsonObject>* E = FAthleteAssets::Get().PackIndex.Find(Name);
		double Z = 1.0;
		return E && E->IsValid() && (*E)->TryGetNumberField(TEXT("pzmin"), Z) && Z < 0.45;
	}

	/** The catch model's cost of a capture's name for how he moves and where the ball comes from (BestCatchFit's). */
	float NameCost(const FString& N, int32 Gait, float Ang, float WantH)
	{
		const int32 G = N.Contains(TEXT("Catch_Run_")) ? 0 : N.Contains(TEXT("Catch_Strafe_")) ? 1 : N.Contains(TEXT("Catch_Stand_")) ? 2 : (N.Contains(TEXT("Catch_Backpedal_")) || N.Contains(TEXT("Bkpd"))) ? 3 : -1;
		const int32 CA = FAthleteAssets::NamedBallFrom(N);
		const float H = N.Contains(TEXT("Ankles")) ? 0.f : N.Contains(TEXT("Knees")) ? 1.f : N.Contains(TEXT("Waist")) ? 2.f : N.Contains(TEXT("Chest")) ? 3.f
			: N.Contains(TEXT("Helmet")) ? 4.f : (N.Contains(TEXT("AboveHead")) || N.Contains(TEXT("Jump"))) ? 5.f : -1.f;
		return (CA >= 0 ? FMath::Abs(CA - Ang) / 45.f : 1.f) + (H >= 0.f ? FMath::Abs(H - WantH) * 0.8f : 1.f) +
			(G < 0 ? 0.8f : G == Gait ? 0.f : (G == 0 && Gait == 1) || (G == 1 && Gait == 0) ? 0.7f : 1.2f);
	}

	/** A two-man interception's receiver frame from the defender's (pack_turnovers.json: the receiver Rx m to the
	 *  defender's left, Ry m behind him at the catch, turned RYaw deg to his left; the root tracks are not one world). */
	FTransform IntReceiverFrame(const FClipGeo& GD, const FTransform& FD, const FClipGeo& GR, const FAthleteAssets::FPackInt& I)
	{
		const FTransform XD = GD.Actor(I.T) * FD;
		const float DY = static_cast<float>(XD.Rotator().Yaw);
		const FVector RPos = Flat(XD.GetLocation()) + Rot(DY, FVector(-I.Ry * 100.0, -I.Rx * 100.0, 0.0));
		const float Y = DYaw(GR.Yaw(I.T), DY - I.RYaw);
		return SceneXf(RPos - Rot(Y, Flat(GR.Root(I.T))), Y);
	}


	/** Which hand a capture meets its ball with at C: 0 both (together), +1 his left, -1 his right (the one further out). */
	int32 HandSideOf(const FClipGeo& G, double C)
	{
		const FVector L = G.Point(BoneOf(G.Seq, TEXT("hand_l")), C), R = G.Point(BoneOf(G.Seq, TEXT("hand_r")), C);
		if (FVector::Dist(L, R) < 35.0) return 0;
		const FVector Rt = G.Root(C);
		return FVector::DistSquared2D(L, Rt) > FVector::DistSquared2D(R, Rt) ? 1 : -1;
	}

	/** A capture at its contact, against where it is 0.4 s before it (its scene's origin then): both hands, the root, the
	 *  way its hips face - measured once a capture and contact (the choice's first cut reads them for every capture). */
	struct FContactGeo
	{
		TWeakObjectPtr<const UAnimSequence> Seq;
		FVector HandL = FVector::ZeroVector, HandR = FVector::ZeroVector, Root = FVector::ZeroVector;
		float BodyYaw = 0.f, Span = 0.f;
	};
	TMap<TPair<const UAnimSequence*, int32>, FContactGeo> GContactGeo;
	const FContactGeo& ContactGeoOf(const UAnimSequence* Seq, double K, const FTransform& Crel, const FTransform& CrelFull)
	{
		const TPair<const UAnimSequence*, int32> Key(Seq, FMath::RoundToInt32(K * 1000.0));
		FContactGeo* Found = GContactGeo.Find(Key);
		// (a capture unloaded and another loaded at its address is measured again)
		if (Found && Found->Seq.Get() == Seq) return *Found;
		FContactGeo& C = GContactGeo.Add(Key);
		C.Seq = Seq;
		const double S0 = FMath::Max(0.0, K - 0.4);
		const FClipGeo G(Seq, Crel, CrelFull, S0);
		C.HandL = G.Point(BoneOf(Seq, TEXT("hand_l")), K);
		C.HandR = G.Point(BoneOf(Seq, TEXT("hand_r")), K);
		C.Root = G.Root(K);
		C.BodyYaw = G.BodyYaw(K);
		C.Span = static_cast<float>(K - S0);
		return C;
	}

	// ---- the sim, read only
	FVector WPos(int Dir, const tag::V2& P, double Z = 0.0) { return ToWorld(P.x, P.y, Dir, Z); }
	FVector WVel(int Dir, double X, double Y, double Z = 0.0) { return (Dir > 0 ? FVector(X, -Y, Z) : FVector(-X, Y, Z)) * YD; }

	TMap<const AMatchDirector*, TUniquePtr<FPassPlan>> GPlans;
}

/** A play on the ball as the sim has committed it (one of Ball::fc* / fc2*). */
struct FPassPlan::FWant
{
	const tag::Ent* E = nullptr;
	int32 Play = 1;          // 1 the first play on the ball, 2 the tipped ball's
	int32 Kind = 0;          // 1 catch, 2 drop, 3 breakup / bat, 4 interception
	tag::CatchClass Class = tag::CatchClass::None;
	double T = -1.0;         // the step it happens on
	FVector HandW = FVector::ZeroVector, ManW = FVector::ZeroVector, ManVelW = FVector::ZeroVector;
	float FaceW = 0.f;
	int32 Side = 0;          // -1 his right hand, +1 his left, 0 both
	int32 Commit = 0;        // Ball::fcCommits it was read at
	bool bTip = false;
	// a play laid out for (Class Dive): the capture the sim committed it with (Ball::fcDiveCap, Sim/CatchDiveCaps.h) and the
	// way its root faces at its contact (fcDiveH; world yaw DiveYawW) - its root there on the sim's man (ManW)
	int32 DiveCap = -1;
	// (DiveLead: s before T the sim has him on its path - Ball::fcDiveLead - its run-in, from DiveSpan s of the capture before its
	// contact, its clock starting at DiveR0 of its rate)
	double DiveH = 0.0, DiveLead = 0.0, DiveSpan = 0.0, DiveR0 = 1.0;
	float DiveYawW = 0.f;
	bool SimDive() const { return Class == tag::CatchClass::Dive && DiveCap >= 0; }
};

struct FPassPlan::FMan
{
	FWant W;
	TWeakObjectPtr<AAthlete> A;
	int32 Num = -1;
	int32 Kind = 0;             // the want's, or 6 the receiver's part of a two-man interception
	TWeakObjectPtr<UAnimSequence> Seq;
	FString Name;
	double ClipS = 0.0, ClipK = 0.0, WallS = 0.0, WallK = 0.0;
	float Rate = 1.f, R0 = 1.f; // the run-in's mean clip rate and the rate it starts at (its own at the contact)
	FVector Anchor = FVector::ZeroVector;
	float Yaw = 0.f;
	FVector HandW = FVector::ZeroVector;
	FTransform Crel = FTransform::Identity, CrelFull = FTransform::Identity;
	bool bOwnsBall = true, bStarted = false, bHandedBack = false, bDone = false, bReleased = false, bRepicked = false, bUser = false;
	float GapMin = 1e9f, GapMax = 0.f;
	double HbAt = -1.0;         // (P5, -TagMatchedHandBack) the clip time his hand-back waits for
};

FPassPlan::FPassPlan() = default;
FPassPlan::~FPassPlan() = default;

FPassPlan& FPassPlan::Of(const AMatchDirector* D)
{
	TUniquePtr<FPassPlan>& P = GPlans.FindOrAdd(D);
	if (!P) P = MakeUnique<FPassPlan>();
	return *P;
}

AAthlete* FPassPlan::AthOf(AMatchDirector& D, const tag::Ent* E)
{
	return E && D.Game ? D.AthleteFor(E->p, E->side == tag::Side::Off ? D.Game->poss : tag::other(D.Game->poss)) : nullptr;
}

void FPassPlan::Reset()
{
	Men.Reset();
	Pending.Reset();
	TriedCommit = -1;
	bRelease = false;
	RelT0 = RelT1 = -1.0;
	HeldMan = -1;
	HeldT = -1.0;
	FlightW = FVector(1e9);
	FlightMax = FlightMaxAll = 0.f;
	bHeldDone = false;
}

bool FPassPlan::Owns(const tag::Ent* E) const
{
	if (!E) return false;
	if (Pending.Contains(E)) return true; // (his plan is made when its run-in comes: nothing else is started on him meanwhile)
	for (const FMan& M : Men)
		if (M.W.E == E && !M.bReleased && !(M.bDone && !M.bHandedBack)) return true;
	return false;
}

bool FPassPlan::PairedInt() const
{
	for (const FMan& M : Men)
		if (M.Kind == 6 && !M.bReleased) return true;
	return false;
}

void FPassPlan::Wants(const AMatchDirector& D, TArray<FWant>& Out) const
{
	// the commitments as the sim has them now: the first play on the ball (fc*) until it has happened, then the tipped
	// ball's (fc2*). A pass nobody plays (fcFate 5), a throwaway and a kick have none.
	const tag::Ball& B = D.Sim->ball;
	auto Add = [&](int32 Play, int32 Fate, const tag::Ent* By, tag::CatchClass Cls, double T, const tag::V3& Hand, int32 Side, const tag::V2& ManAt, const tag::V2& ManVel, double Face,
		int32 DiveCap, double DiveH, double DiveLead, double DiveSpan, double DiveR0)
	{
		if (!By || T <= 0.0 || Fate < 1 || Fate > 4) return;
		FWant W;
		W.E = By;
		W.Play = Play;
		W.Kind = Fate;
		W.Class = Cls;
		W.T = T;
		W.Side = Side;
		W.Commit = B.fcCommits;
		W.bTip = Play == 2;
		// the hand point: x forward along his facing, y to his left (the offense frame is right-handed: left is +90 deg)
		const double Ox = Hand.x * FMath::Cos(Face) - Hand.y * FMath::Sin(Face), Oy = Hand.x * FMath::Sin(Face) + Hand.y * FMath::Cos(Face);
		W.HandW = ToWorld(ManAt.x + Ox, ManAt.y + Oy, D.Dir, Hand.z);
		W.ManW = WPos(D.Dir, ManAt);
		W.ManVelW = WVel(D.Dir, ManVel.x, ManVel.y);
		W.FaceW = FaceToYaw(Face, D.Dir);
		W.DiveCap = Cls == tag::CatchClass::Dive ? DiveCap : -1;
		W.DiveH = DiveH;
		W.DiveLead = W.DiveCap >= 0 ? DiveLead : 0.0;
		W.DiveSpan = DiveSpan;
		W.DiveR0 = DiveR0;
		W.DiveYawW = FaceToYaw(DiveH, D.Dir);
		Out.Add(W);
	};
	if (B.mode != tag::BallMode::Air || B.away || D.Sim->cfg.kick) return;
	if (!B.fcDone) Add(1, B.fcFate, B.fcBy, B.fcClass, B.fcT, B.fcHand, B.fcHandSide, B.fcManAt, B.fcManVel, B.fcManFace, B.fcDiveCap, B.fcDiveH, B.fcDiveLead, B.fcDiveSpan, B.fcDiveR0);
	else if (!B.fc2Done && (B.fc2Fate == 1 || B.fc2Fate == 3 || B.fc2Fate == 4))
		Add(2, B.fc2Fate, B.fc2By, B.fc2Class, B.fc2T, B.fc2Hand, B.fc2HandSide, B.fc2ManAt, B.fc2ManVel, B.fc2ManFace, B.fc2DiveCap, B.fc2DiveH, B.fc2DiveLead,
			B.fc2DiveSpan, B.fc2DiveR0);
}

// ------------------------------------------------------------------ the plan
bool FPassPlan::Plan(AMatchDirector& D, const FWant& W, bool bNow)
{
	const tag::PlaySim& S = *D.Sim;
	const tag::Ball& B = S.ball;
	const tag::Ent* Who = W.E;
	AAthlete* A = AthOf(D, Who);
	const int32 Num = Who && Who->p ? Who->p->number : -1;
	if (!A || A->IsDown() || A->IsHidden()) return false;
	const double Now = S.t, TIn = W.T - Now;
	const TCHAR* ClassName = UTF8_TO_TCHAR(tag::catchClassName(W.Class));
	if (TIn < kMinRun) { UE_LOG(LogTemp, Display, TEXT("TAG plan none #%d: %.2f s to the ball, no run-in left"), Num, TIn); return false; }
	const bool bUser = Who->userControlled;
	const double RunMax = FMath::Min(bUser ? kRunUser : kRunCpu, TIn);
	const float Sp = static_cast<float>(W.ManVelW.Size2D());
	const FVector Fwd = Rot(W.FaceW, FVector::ForwardVector);
	const float Fw = Sp > 1.f ? static_cast<float>(FVector::DotProduct(W.ManVelW.GetSafeNormal2D(), Fwd)) : 1.f;
	const int32 Gait = Sp < 150.f ? 2 : Fw < -0.4f ? 3 : Fw < 0.5f ? 1 : 0;
	// where the ball comes from at his hands: the flight now, gravity on, against the way he faces
	const FVector BallV = WVel(D.Dir, B.vel.x, B.vel.y, B.vel.z - tag::G * TIn);
	const FVector From = -Flat(BallV).GetSafeNormal();
	const float Ang = From.IsNearlyZero() ? 0.f : FMath::RadiansToDegrees(FMath::Acos(FMath::Clamp(static_cast<float>(FVector::DotProduct(From, Fwd)), -1.f, 1.f)));
	const float BallZ = static_cast<float>(W.HandW.Z);
	const float WantH = BallZ < 45.f ? 0.f : BallZ < 85.f ? 1.f : BallZ < 115.f ? 2.f : BallZ < 150.f ? 3.f : BallZ < 195.f ? 4.f : 5.f;
	const FVector Body = A->GetActorLocation();
	const FVector VisOff = Flat(Body - WPos(D.Dir, Who->pos));
	const float BodyYawNow = static_cast<float>(A->GetActorRotation().Yaw);
	const float SpNow = static_cast<float>(WVel(D.Dir, Who->vel.x, Who->vel.y).Size2D());
	const FTransform Crel = CrelOf(A, false), CrelFull = CrelOf(A, true);
	// after it: what the capture's root does over the 0.4 s past its contact against the sim's man going on as he was
	// (a catch takes some of his speed: 0.6 of it; a swat, a bat none)
	const FVector WantExit = W.ManVelW * (W.Kind == 3 ? 1.f : W.Class == tag::CatchClass::Dive ? 0.3f : 0.6f);
	const FAthleteAssets& AA = FAthleteAssets::Get();
	// (Cls: the name its height / angle / gait are read from - the review's where it re-classed the capture, pack_fix.json)
	// (Terms: the cost's parts - kTermNames; the warp's parts as the measure reads them: the sim's reach against the capture's,
	// the man's run over the run-in against the capture's root, the drawn body off the sim's man then)
	struct FC { const UAnimSequence* Seq; double K; const FAthleteAssets::FPackInt* Pair; FString Name; float Cheap; double Cost = 0; double S = 0, Trun = 0; float Yaw = 0, Rate = 1, R0 = 1, Turn = 0; FVector Anchor, Hand, BodyAtS; float Warp = 0, WarpDeg = 0, Dz = 0, Gap = 0, Exit = 0, RecWarp = -1, Thru = 1e9f, ReachF = 0, ReachL = 0, PartReach = 0, PartPath = 0, PartBody = 0; float Terms[kTerms] = {}; float Pre = 0; int32 Side = 0; FString Cls; };
	// (the measure: the least warp any capture tried at any run-in had, and what its cost had over the pick's)
	FC Least{nullptr, 0.0, nullptr, FString(), 0.f};
	Least.Warp = 1e9f;
	TArray<FC> Cands;
	TSet<const UAnimationAsset*> Seen;
	auto Add = [&](const FAthleteAssets::FPackClip& Cp, float Extra, bool bName)
	{
		const UAnimSequence* Seq = Cast<UAnimSequence>(Cp.Anim.Get());
		if (!Seq || Cp.Contact < 0.f || Seen.Contains(Seq)) return;
		Seen.Add(Seq);
		const double K = Cp.Contact;
		if (K <= 0.0 || K > Seq->GetPlayLength() - 0.25) return;
		const FString& Cls = Cp.Class.Len() ? Cp.Class : Cp.Name;
		Cands.Add({Seq, K, nullptr, Cp.Name, (bName ? NameCost(Cls, Gait, Ang, WantH) : 0.5f) + Extra});
		Cands.Last().Cls = Cls;
	};
	auto AddList = [&](const TArray<FAthleteAssets::FPackClip>& L, float Extra, bool bName, bool bDownOk)
	{
		for (const FAthleteAssets::FPackClip& Cp : L)
		{
			if (!bDownOk && GoesDown(Cp.Name)) continue;
			// (nor the pack's layered user catches: an upper body made to lie over other legs, its root held still)
			if (Cp.Name.Contains(TEXT("Layered"))) continue;
			Add(Cp, Extra, bName);
		}
	};
	// a play laid out for: the capture the sim committed it with, and only it (the sim moves him on its root path from the
	// contact: drawn on the sim's man, turned his way there - not chosen here)
	const bool bSimDive = W.SimDive();
	if (W.Class == tag::CatchClass::Dive)
	{
		const FAthleteAssets::FPackClip* Sd = AA.PackCatchDive.FindByPredicate([&W](const FAthleteAssets::FPackClip& X) { return X.DiveCap == W.DiveCap && X.Anim; });
		if (!bSimDive || !Sd) { UE_LOG(LogTemp, Display, TEXT("TAG plan none #%d: the sim's dive capture %d not loaded (kind %d)"), Num, W.DiveCap, W.Kind); return false; }
		Add(*Sd, 0.f, false);
	}
	// the class's captures first (the sim's class costs nothing; the rest of the man's kind a little)
	else if (W.Kind == 1)
	{
		const tag::CatchClass C = W.Class;
		AddList(AA.PackCatchSideline, C == tag::CatchClass::ToeTap ? 0.f : 0.8f, true, false);
		AddList(AA.PackCatchOverShoulder, C == tag::CatchClass::Shoulder ? 0.f : 0.5f, true, false);
		AddList(AA.PackCatchHigh, C == tag::CatchClass::High ? 0.f : 0.5f, true, false);
		AddList(AA.PackCatchLow, C == tag::CatchClass::Low ? 0.f : 0.5f, true, false);
		AddList(AA.PackCatchStride, C == tag::CatchClass::Chest ? 0.f : 0.3f, true, false);
		AddList(AA.PackCatchStand, C == tag::CatchClass::Chest ? 0.f : 0.3f, true, false);
		AddList(AA.PackCatchComeback, C == tag::CatchClass::Chest ? 0.f : 0.3f, true, false);
		// (one-handers and fingertips only when the man reaches with one hand, or the sim committed the user's aggressive catch)
		if (W.Side != 0 || (D.Sim && D.Sim->ball.fcPlay == tag::BallPlay::Aggressive && D.Sim->ball.fcPlayBy == Who)) AddList(AA.PackCatchSpectacular, 0.3f, true, false);
	}
	else if (W.Kind == 2) AddList(AA.PackCatchDrops, 0.f, true, false);
	else if (W.Kind == 3)
	{
		if (W.Class == tag::CatchClass::Bat) { AddList(AA.PackDLBat, 0.f, false, false); AddList(AA.PackDLHandsUp, 0.f, false, false); }
		else
		{
			// (the swat for how he runs at it: on the run, strafing, back-pedalling / set - the others at a cost)
			AddList(AA.PackSwatRun, Gait == 0 ? 0.f : 0.6f, false, false);
			AddList(AA.PackSwatStrafe, Gait == 1 ? 0.f : 0.6f, false, false);
			AddList(AA.PackSwatBack, Gait >= 2 ? 0.f : 0.6f, false, false);
		}
	}
	else if (W.Kind == 4)
	{
		AddList(AA.PackIntCatch, 0.f, false, false);
		// (and the catches: a pick is a catch by a defender - the interception captures are few)
		AddList(AA.PackCatchStride, 0.6f, true, false);
		AddList(AA.PackCatchStand, 0.6f, true, false);
		AddList(AA.PackCatchHigh, 0.6f, true, false);
		const AAthlete* Rec = B.target && B.target != Who ? AthOf(D, B.target) : nullptr;
		if (Rec && !Rec->IsDown() && !W.bTip)
			for (const FAthleteAssets::FPackInt& I : AA.PackInts)
				if (I.D && I.R && !Seen.Contains(I.D.Get()) && I.T > 0.f && I.T < I.D->GetPlayLength() - 0.3f)
				{
					Seen.Add(I.D.Get());
					Cands.Add({I.D.Get(), static_cast<double>(I.T), &I, I.Name, 0.3f});
				}
	}
	if (!Cands.Num()) { UE_LOG(LogTemp, Display, TEXT("TAG plan none #%d: no %s capture loaded (kind %d)"), Num, ClassName, W.Kind); return false; }
	// the cheap part first - the name, and the capture's hands and way in at its contact (measured once a capture) against
	// the sim's hand point and where the body comes from - the full geometry for the best of them. (On the name alone the
	// 32 measured were mostly captures whose hands are at another height than the ball, or that come at it from another
	// way: a capture that would have started within 10 cm of the body was passed over for one 20 cm or more off it in 159 of
	// 597 plans, mostly for its hands' height, cs2; with this cut the least start warp tried is 15 cm at the p90, not 41)
	{
		const float Span0 = 0.4f;
		const FVector BodyAt0 = TIn <= Span0 + 1e-3 ? Body : W.ManW - W.ManVelW * Span0 + VisOff;
		const FVector Am = Rot(-W.FaceW, Flat(W.HandW - BodyAt0));
		{
			// (the measure, pass_plan.py's bins and Tools/Anim/catch_gap.py: what this play asks of a capture - the ball's height,
			// the way the body comes to the hand point over the last 0.4 s in his facing, his speed and gait, where the ball
			// comes from)
			const FVector Reach = Rot(-W.FaceW, Flat(W.HandW - W.ManW));
			UE_LOG(LogTemp, Display, TEXT("TAG plan want #%d: kind %d %s, %.2f s out, speed %.0f cm/s gait %d, ball from %.0f deg at %.0f cm, way in %.0f fwd %.0f left over 0.4 s, sim reach %.0f fwd %.0f left, side %d, %d captures"),
				Num, W.Kind, ClassName, TIn, Sp, Gait, Ang, BallZ, Am.X, -Am.Y, Reach.X, -Reach.Y, W.Side, Cands.Num());
		}
		for (FC& Cd : Cands)
		{
			const FContactGeo& Cg = ContactGeoOf(Cd.Seq, Cd.K, Crel, CrelFull);
			const FVector H = FVector::Dist(Cg.HandL, Cg.HandR) < 35.0 ? (Cg.HandL + Cg.HandR) * 0.5
				: FVector::DistSquared2D(Cg.HandL, Cg.Root) > FVector::DistSquared2D(Cg.HandR, Cg.Root) ? Cg.HandL : Cg.HandR;
			const float Dz = static_cast<float>(FMath::Abs(H.Z - BallZ));
			float Pre = Dz / 25.f + FMath::Max(0.f, Dz - 8.f) / (H.Z < BallZ ? 4.f : 6.f);
			// (its way from 0.4 s out to its contact hand, in its contact facing, against the body's to the sim's hand point
			// in his: the turn and the clip rate the fit would need, and what would be left over past their bounds)
			const FVector Ac = Rot(-Cg.BodyYaw, Flat(H));
			const float La = static_cast<float>(Ac.Size2D()), Lm = static_cast<float>(Am.Size2D());
			if (La > 10.f && Lm > 10.f)
			{
				const float Turn = FMath::Abs(DYaw(YawOf(Ac), YawOf(Am)));
				const float Rt = FMath::Clamp(Lm / La * Cg.Span / Span0, static_cast<float>(kRateLo), static_cast<float>(kRateHi));
				const float LenLeft = FMath::Abs(Lm - La * Rt * Span0 / FMath::Max(0.05f, Cg.Span));
				const float SideLeft = 2.f * Lm * FMath::Sin(FMath::DegreesToRadians(FMath::Max(0.f, Turn - kYawFree)) * 0.5f);
				Pre += FMath::Sqrt(LenLeft * LenLeft + SideLeft * SideLeft) / kWarpPer + FMath::Abs(Rt - 1.f) * 4.f + FMath::Min(Turn, kYawFree) / 20.f;
			}
			Cd.Pre = Cd.Cheap + Pre;
		}
	}
	Cands.Sort([](const FC& X, const FC& Y) { return X.Pre < Y.Pre; });
	if (Cands.Num() > 32) Cands.SetNum(32);
	const AAthlete* RecA = W.Kind == 4 && B.target ? AthOf(D, B.target) : nullptr;
	for (FC& Cd : Cands)
	{
		// each capture at a few run-ins, the full one first: the shorter its run-in the less of the man's own run its root
		// has to match (round 2's first runs: the start warp at its 45 cm cap in 7 of 10 starts at the full run-in) - at a
		// price for starting late into the reach
		FC Best = Cd;
		Best.Cost = 1e9;
		// (the capture's contact hand in its own frame at the contact: where it is from any start is that frame's root motion)
		FVector HandLocK = FVector::ZeroVector;
		{
			const FClipGeo G0(Cd.Seq, Crel, CrelFull, 0.0);
			HandLocK = G0.Actor(Cd.K).InverseTransformPosition(G0.Hands(Cd.K));
		}
		double PlainRun = -1.0;
		for (const double RunIn : {RunMax, 0.75, 0.6, 0.45, 0.35})
		{
			if (RunIn > RunMax + 1e-6 || (RunIn < RunMax - 1e-6 && RunIn < 0.35 - 1e-6) || (bNow && RunIn < RunMax - 1e-6)) continue;
			// at its own rate, turned to the sim's facing - and solved: the clip span (the run-in's mean rate) that makes the
			// capture's way from its start to its contact hand as long as the body's way to the sim's hand point, and the turn
			// about that hand point that lays it along it, so the capture starts where the body is (the captures' roots run a
			// median 1.4 m/s under the sim's man at the catch, and the start warp was the difference: median 62 cm, cs0)
			for (int32 Solve = 0; Solve < (Cd.Pair ? 1 : 2); ++Solve)
			{
				// (the sim's layout taken on its path before the contact - Ball::fcDiveLead: its run-in is that, at its own rate)
				const bool bLead = bSimDive && W.DiveLead > 1e-3;
				if (bLead && (Solve || FMath::Abs(RunIn - RunMax) > 1e-6)) continue;
				// the run-in's wall time (at its own rate the capture's whole start before the contact at most; solved, its clip
				// span fitted into it)
				if (Solve && Cd.K < kRateLo * RunIn) continue;
				const double Run = bLead ? FMath::Min(W.DiveLead, Cd.K) : Solve ? RunIn : FMath::Min(RunIn, Cd.K);
				// (at its own rate a capture whose start is nearer its contact than the run-in starts at its start for each:
				// tried once)
				if (!Solve && FMath::Abs(Run - PlainRun) < 1e-6) continue;
				if (!Solve) PlainRun = Run;
				const double WallS = W.T - Run;
				// (his body at its start: back along the sim's run onto his spot, as far off his sim spot as he is now)
				const FVector BodyAtS = WallS <= Now + 1e-3 ? Body : W.ManW - W.ManVelW * (W.T - WallS) + VisOff;
				const FVector ToHand = Flat(W.HandW - BodyAtS);
				FC Cx = Cd;
				Cx.Trun = Run;
				Cx.Rate = 1.f;
				if (Solve)
				{
					auto LenAt = [&](double R)
					{
						const FClipGeo Gr(Cd.Seq, Crel, CrelFull, FMath::Max(0.0, Cd.K - R * Run));
						return Flat(Gr.Actor(Cd.K).TransformPosition(HandLocK)).Size() - ToHand.Size();
					};
					double R = kRateLo, PrevR = -1.0, PrevF = 0.0, BestF = 1e9;
					for (double Rr = kRateLo; Rr <= kRateHi + 1e-6; Rr += 0.05)
					{
						if (Cd.K - Rr * Run < -1e-6) break;
						const double F = LenAt(Rr);
						if (FMath::Abs(F) < BestF) { BestF = FMath::Abs(F); R = Rr; }
						if (PrevR > 0.0 && PrevF * F < 0.0)
						{
							// (between the two: where the length crosses)
							const double Rx = PrevR + (Rr - PrevR) * PrevF / (PrevF - F);
							const double Fx = FMath::Abs(LenAt(Rx));
							if (Fx < BestF) { BestF = Fx; R = Rx; }
						}
						PrevR = Rr;
						PrevF = F;
					}
					Cx.Rate = static_cast<float>(R);
				}
				// (the sim's layout: its lead's clip span over its time - Ball::fcDiveSpan / fcDiveLead)
				if (bLead && Run > 1e-3) Cx.Rate = static_cast<float>(FMath::Min(W.DiveSpan, Cd.K) / Run);
				Cx.S = FMath::Max(0.0, Cx.K - Cx.Rate * Run);
				const FClipGeo G(Cx.Seq, Crel, CrelFull, Cx.S);
				float CapSp = 0.f;
				G.Heading(Cx.K, &CapSp);
				// turned so his hips at its contact face the way the sim has him facing then, its contact hand on the sim's hand
				// point: the ball comes to it on its own flight (solved: turned about the hand point, at most kYawFree off it)
				Cx.Yaw = DYaw(G.BodyYaw(Cx.K), W.FaceW);
				Cx.Hand = G.Hands(Cx.K);
				if (Solve && ToHand.Size() > 10.0 && Flat(Cx.Hand).Size() > 10.0)
				{
					Cx.Turn = FMath::Clamp(DYaw(Cx.Yaw, YawOf(ToHand) - YawOf(Flat(Cx.Hand))), -kYawFree, kYawFree);
					Cx.Yaw += Cx.Turn;
				}
				Cx.Side = HandSideOf(G, Cx.K);
				Cx.Anchor = Flat(W.HandW) - Rot(Cx.Yaw, Flat(Cx.Hand));
				if (bSimDive)
				{
					// (the sim's layout: its root at the contact on the sim's man, facing the way the sim has it face there - he goes
					// on along its root path from there, in the sim and on screen alike)
					Cx.Turn = 0.f;
					Cx.Yaw = W.DiveYawW - G.Yaw(Cx.K);
					Cx.Anchor = Flat(W.ManW) - Rot(Cx.Yaw, Flat(G.Root(Cx.K)));
				}
				Cx.BodyAtS = BodyAtS;
				Cx.Warp = static_cast<float>(FVector::Dist2D(Cx.BodyAtS, Cx.Anchor));
				{
					// (the run-in starts at the rate that matches the capture's speed there to the man's, its own at the contact)
					const float SpS = static_cast<float>(Flat(G.Vel(Cx.S)).Size());
					Cx.R0 = SpS > 150.f ? FMath::Clamp(SpNow / SpS, FMath::Min(Cx.Rate, 1.f) * 0.8f, FMath::Max(Cx.Rate, 1.f) * 1.25f) : Cx.Rate;
					if (bLead) Cx.R0 = static_cast<float>(W.DiveR0); // (on the sim's clock: PlaySim's lead, the same cubic)
				}
				const float FaceAtS = WallS <= Now + 1e-3 ? BodyYawNow : W.FaceW;
				Cx.WarpDeg = FMath::Abs(DYaw(Cx.Yaw + G.Yaw(Cx.S), FaceAtS));
				Cx.Dz = static_cast<float>(FMath::Abs(Cx.Hand.Z - BallZ));
				{
					// (the capture's own reach at its contact: its hands against its root, along and across its hips' facing)
					const FVector R = Rot(-G.BodyYaw(Cx.K), Flat(Cx.Hand - G.Root(Cx.K)));
					Cx.ReachF = static_cast<float>(R.X);
					Cx.ReachL = static_cast<float>(-R.Y);
				}
				Cx.Gap = static_cast<float>(FVector::Dist2D(WorldOf(Cx.Anchor, Cx.Yaw, G.Root(Cx.K)), W.ManW));
				const FVector ExitV = Rot(Cx.Yaw, Flat(G.Root(Cx.K + 0.4) - G.Root(Cx.K))) / 0.4;
				Cx.Exit = static_cast<float>(FVector::Dist2D(ExitV, WantExit));
				const float SideCost = W.Side == 0 ? (Cx.Side != 0 ? 0.8f : 0.f) : (Cx.Side == W.Side ? 0.f : Cx.Side == 0 ? 0.4f : 1.5f);
				// the ball's last 0.27 s on its flight against the capture's body: a ball that comes to the hands through his
				// torso (from behind a front catch, across a waist catch from the far side) is the wrong capture however well its
				// hands sit - the catch check's THRU, 6.8 % of round 2's first runs on the hand point alone. (Kept 35 cm clear of
				// the capture's own pelvis-head line: the shown body is the retargeted one, with a helmet, and 25 cm here was 3-14
				// cm on film, one frame before the hands, in 30 of 527 catches. With sim round 3f's over-the-shoulder hand points it
				// was still the cheapest for one capture - OutFront_OneHand, its hands at the waist under a ball at the helmet - in
				// 15 of its 35 picks: now all but ruled out, as is a ball coming down onto hands below it)
				float Thru = 1e9f;
				{
					const int32 BP = BoneOf(Cx.Seq, TEXT("pelvis")), BH = BoneOf(Cx.Seq, TEXT("head")), BL = BoneOf(Cx.Seq, TEXT("hand_l")), BR = BoneOf(Cx.Seq, TEXT("hand_r"));
					if (BP != INDEX_NONE && BH != INDEX_NONE && BL != INDEX_NONE && BR != INDEX_NONE)
						for (int32 k = 1; k <= 8; ++k)
						{
							const double Dt = k / 30.0, Kc = FMath::Max(Cx.S, Cx.K - Dt);
							const FVector Pb = W.HandW - BallV * Dt - FVector(0, 0, 0.5 * tag::G * YD * Dt * Dt);
							const FVector Pp = WorldOf(Cx.Anchor, Cx.Yaw, G.Point(BP, Kc)), Ph = WorldOf(Cx.Anchor, Cx.Yaw, G.Point(BH, Kc));
							const float HandD = static_cast<float>(FMath::Min(FVector::Dist(Pb, WorldOf(Cx.Anchor, Cx.Yaw, G.Point(BL, Kc))), FVector::Dist(Pb, WorldOf(Cx.Anchor, Cx.Yaw, G.Point(BR, Kc)))));
							if (HandD > 20.f) Thru = FMath::Min(Thru, static_cast<float>(FVector::Dist(Pb, FMath::ClosestPointOnSegment(Pb, Pp, Ph))));
						}
				}
				Cx.Thru = Thru;
				// (a capture whose hands at its measured contact are nowhere near the height its name says - a "Helmet" one-hander
				// met at the waist: its contact frame is not the catch, and the ball came over its hands through the head in 15 of
				// 35 picks, s5b 2026-12-01 - is taken only when nothing else will do)
				float NameOff = 0.f;
				{
					const FString& N = Cx.Cls.Len() ? Cx.Cls : Cx.Name;
					const float Hz = static_cast<float>(Cx.Hand.Z);
					const float Lo = N.Contains(TEXT("AboveHead")) ? 165.f : N.Contains(TEXT("Helmet")) ? 135.f : N.Contains(TEXT("Chest")) ? 95.f : N.Contains(TEXT("Waist")) ? 65.f : N.Contains(TEXT("Knees")) ? 20.f : -1.f;
					const float Hi = N.Contains(TEXT("AboveHead")) ? 260.f : N.Contains(TEXT("Helmet")) ? 215.f : N.Contains(TEXT("Chest")) ? 160.f : N.Contains(TEXT("Waist")) ? 125.f : N.Contains(TEXT("Knees")) ? 90.f : -1.f;
					if (Lo >= 0.f) NameOff = FMath::Max(0.f, FMath::Max(Lo - Hz, Hz - Hi));
				}
				// (the start warp is the body slid under the capture's feet over the run-in: kWarpPer cm of it a unit)
				Cx.Terms[0] = (NameOff > 15.f ? 6.f : 0.f) + Cx.Cheap;
				Cx.Terms[1] = FMath::Abs(CapSp - Sp) / 150.f;
				Cx.Terms[2] = Cx.Warp / kWarpPer + FMath::Max(0.f, Cx.Warp - kWarpCap) / 15.f;
				Cx.Terms[3] = Cx.WarpDeg / 45.f;
				Cx.Terms[4] = Cx.Dz / 25.f + FMath::Max(0.f, Cx.Dz - 8.f) / (Cx.Hand.Z < BallZ ? 4.f : 6.f);
				Cx.Terms[5] = Cx.Gap / 25.f;
				Cx.Terms[6] = Cx.Exit / 150.f;
				Cx.Terms[7] = SideCost;
				Cx.Terms[8] = Thru < 35.f ? 5.f + (35.f - Thru) / 3.f : 0.f;
				Cx.Terms[9] = static_cast<float>((RunMax - RunIn) * 2.0 + (Run < 0.3 ? 1.0 : 0.0));
				Cx.Terms[10] = FMath::Abs(Cx.Rate - 1.f) * 4.f;
				Cx.Terms[11] = FMath::Abs(Cx.Turn) / 20.f;
				Cx.Cost = 0.0;
				for (const float Tm : Cx.Terms) Cx.Cost += Tm;
				if (Cx.Pair && RecA)
				{
					// (the receiver of a two-man interception: where its part has him against where his body will be)
					const FClipGeo GR(Cx.Pair->R.Get(), CrelOf(RecA, false), CrelOf(RecA, true), Cx.S);
					const FTransform FR = IntReceiverFrame(G, SceneXf(Cx.Anchor, Cx.Yaw), GR, *Cx.Pair);
					const FVector RecAtS = WallS <= Now + 1e-3 ? RecA->GetActorLocation() : RecA->GetActorLocation() + WVel(D.Dir, B.target->vel.x, B.target->vel.y) * (WallS - Now);
					Cx.RecWarp = static_cast<float>(FVector::Dist2D(FR.GetLocation(), RecAtS));
					Cx.Cost += Cx.RecWarp / 60.0;
				}
				{
					// (the measure: the warp's parts)
					const FVector CapD = Rot(Cx.Yaw, Flat(G.Root(Cx.K)));
					Cx.PartReach = static_cast<float>(FVector::Dist2D(Flat(W.HandW - W.ManW), Rot(Cx.Yaw, Flat(Cx.Hand - G.Root(Cx.K)))));
					Cx.PartPath = static_cast<float>(FVector::Dist2D(Flat(W.ManVelW) * Run, CapD));
					Cx.PartBody = static_cast<float>(FVector::Dist2D(Cx.BodyAtS, W.ManW - W.ManVelW * Run));
					if (Cx.Warp < Least.Warp) Least = Cx;
				}
				if (Cx.Cost < Best.Cost) Best = Cx;
			}
		}
		Cd = Best;
	}
	Cands.Sort([](const FC& X, const FC& Y) { return X.Cost < Y.Cost; });
	// variety: of the captures that fit about as well as the best (kVarBand), the one least shown this match - each time a
	// capture has been started on a man this match costs it kVarPer (a capture that fits much better than any other is still
	// taken however often it has been shown)
	int32 PickI = 0;
	{
		double BestV = 1e18;
		for (int32 Ci = 0; Ci < Cands.Num() && Cands[Ci].Cost <= Cands[0].Cost + kVarBand; ++Ci)
		{
			const double V = Cands[Ci].Cost + kVarPer * Shown.FindRef(Cands[Ci].Name);
			if (V < BestV) { BestV = V; PickI = Ci; }
		}
	}
	const FC& Pick = Cands[PickI];
	const int32 PickShown = Shown.FindRef(Pick.Name);
	FMan& M = Men.AddDefaulted_GetRef();
	M.W = W;
	M.A = A;
	M.Num = Num;
	M.Kind = W.Kind;
	M.Seq = const_cast<UAnimSequence*>(Pick.Seq);
	M.Name = Pick.Name;
	M.ClipS = Pick.S;
	M.ClipK = Pick.K;
	M.WallK = W.T;
	M.WallS = W.T - Pick.Trun;
	M.Rate = Pick.Rate;
	M.R0 = Pick.R0;
	M.Anchor = Pick.Anchor;
	M.Yaw = Pick.Yaw;
	M.HandW = WorldOf(Pick.Anchor, Pick.Yaw, Pick.Hand);
	const FVector SimReach = Rot(-W.FaceW, Flat(W.HandW - W.ManW)); // (the sim's hand point against its man, along his facing)
	M.Crel = Crel;
	M.CrelFull = CrelFull;
	M.bUser = bUser;
	if (bUser) ++UserPlanCount;
	UE_LOG(LogTemp, Display, TEXT("TAG plan pick %s #%d: %s, cost %.2f of %d, %s, run-in %.2f s (%.2f s out), warp pred %.0f cm %.0f deg, its hands %.0f cm off the sim's hand point (%.0f up, the ball %.0f; side %d for %d), its root at the contact %.0f cm off his sim spot, exit %.0f cm/s off, ball to torso %.0f cm, its reach %.0f fwd %.0f left (the sim's %.0f fwd %.0f left), clip rate %.2f (from %.2f), turned %.0f deg, shown %d times this match%s%s%s"),
		W.Kind == 4 ? (Pick.Pair ? TEXT("int pair") : TEXT("int")) : W.Kind == 3 ? TEXT("breakup") : W.Kind == 2 ? TEXT("drop") : TEXT("catch"), Num, *Pick.Name, Pick.Cost, Cands.Num(), ClassName,
		Pick.Trun, TIn, Pick.Warp, Pick.WarpDeg, FVector::Dist(M.HandW, W.HandW), M.HandW.Z, BallZ, Pick.Side, W.Side, Pick.Gap, Pick.Exit, FMath::Min(Pick.Thru, 999.f), Pick.ReachF, Pick.ReachL, SimReach.X, -SimReach.Y,
		Pick.Rate, Pick.R0, Pick.Turn, PickShown,
		PickI ? *FString::Printf(TEXT(" (for variety: %.2f over the best fit, %s, shown %d)"), Pick.Cost - Cands[0].Cost, *Cands[0].Name, Shown.FindRef(Cands[0].Name)) : TEXT(""),
		bUser ? TEXT(", user") : TEXT(""),
		W.bTip ? TEXT(", tipped ball") : TEXT(""));
	{
		// (the measure, pass_plan.py: what the start warp is made of, and the capture tried that would have started nearest the
		// body - what kept it from being taken: the part of its cost most over the pick's)
		int32 Over = -1;
		float OverBy = 0.f;
		for (int32 i = 0; i < kTerms; ++i)
			if (i != 2 && Least.Terms[i] - Pick.Terms[i] > OverBy) OverBy = Least.Terms[i] - Pick.Terms[i], Over = i;
		UE_LOG(LogTemp, Display, TEXT("TAG plan why #%d: warp %.0f: reach %.0f, path %.0f, body %.0f; least %.0f %s, kept off by %s (+%.1f)"),
			Num, Pick.Warp, Pick.PartReach, Pick.PartPath, Pick.PartBody, Least.Warp, *Least.Name, Over >= 0 ? kTermNames[Over] : TEXT("nothing"), OverBy);
	}
	// the receiver's part of a two-man interception, from the same moment of the capture
	if (Pick.Pair && RecA && Pick.RecWarp >= 0.f && Pick.RecWarp < 90.f)
	{
		const FClipGeo GD(Pick.Seq, Crel, CrelFull, Pick.S);
		const FClipGeo GR(Pick.Pair->R.Get(), CrelOf(RecA, false), CrelOf(RecA, true), Pick.S);
		const FTransform FR = IntReceiverFrame(GD, SceneXf(Pick.Anchor, Pick.Yaw), GR, *Pick.Pair);
		const double WallS = M.WallS;
		FMan& R = Men.AddDefaulted_GetRef();
		R.W = W;
		R.W.E = B.target;
		R.A = const_cast<AAthlete*>(RecA);
		R.Num = B.target->p ? B.target->p->number : -1;
		R.Kind = 6;
		R.Seq = Pick.Pair->R.Get();
		R.Name = Pick.Pair->R->GetName();
		R.ClipS = Pick.S;
		R.ClipK = Pick.K;
		R.WallS = WallS;
		R.WallK = W.T;
		R.Anchor = FR.GetLocation();
		R.Yaw = static_cast<float>(FR.Rotator().Yaw);
		R.bOwnsBall = false;
		R.Crel = CrelOf(RecA, false);
		R.CrelFull = CrelOf(RecA, true);
	}
	if (W.bTip) D.FilmPlay(Who, TIn, W.Kind == 4 ? TEXT("tipped ball picked") : TEXT("tipped ball caught"), 4);
	return true;
}

void FPassPlan::Release(FMan& M, const TCHAR* Why, double Now)
{
	if (M.bDone || M.bReleased) return;
	M.bReleased = true;
	M.bOwnsBall = false;
	if (AAthlete* A = M.A.Get(); A && A->InPlanScene()) A->HandBackPlanScene();
	UE_LOG(LogTemp, Display, TEXT("TAG plan release #%d: %s, %.2f s to his contact%s"), M.Num, Why, M.WallK - Now, M.bStarted ? TEXT(" (in his capture: handed back)") : TEXT(""));
}

void FPassPlan::TickMan(AMatchDirector& D, int32 Mi)
{
	FMan& M = Men[Mi];
	AAthlete* A = M.A.Get();
	UAnimSequence* Seq = M.Seq.Get();
	if (M.bDone || M.bReleased || !A || !Seq) { M.bDone = true; return; }
	const double Now = D.Sim->t;
	if (!M.bStarted)
	{
		if (Now + 1e-6 < M.WallS) return;
		if (A->IsDown()) { M.bDone = true; UE_LOG(LogTemp, Display, TEXT("TAG plan dropped #%d: down at his start"), M.Num); return; }
		// started where the plan has the capture at this clip time, the body eased onto it from where it stands
		double C0 = FMath::Min(M.ClipS + (Now - M.WallS) * M.Rate, M.ClipK - 0.05);
		const FClipGeo G(Seq, M.Crel, M.CrelFull, M.ClipS);
		// (P5, -TagEntryPose: entered at the frame nearest the stride his body is in - Game/TagSeams.h - within the run-in's
		// rate 0.8-1.25 of the plan's, its contact still on the sim's moment, at a cost for that and for more warp)
		if (TagSeams::EntryPose() && M.Kind != 6 && !M.W.SimDive() && M.WallK - Now > 0.2)
		{
			const double Nom = C0, Lead = M.ClipK - Nom;
			auto WarpAt = [&](double C) { return FVector::Dist2D(A->GetActorLocation(), ((C > M.ClipS + 1e-4 ? G.Actor(C) : FTransform::Identity) * SceneXf(M.Anchor, M.Yaw)).GetLocation()); };
			const double W0n = WarpAt(Nom);
			auto Extra = [&](double C)
			{
				const double R = (M.ClipK - C) / FMath::Max(0.05, Lead);
				return static_cast<float>(4.0 * (R - 1.0) * (R - 1.0) + (WarpAt(C) - W0n) / kWarpPer);
			};
			float Was = 0.f, Cost = 0.f;
			C0 = TagSeams::PickEntry(A, Seq, Nom, FMath::Max(M.ClipS, M.ClipK - 1.25 * Lead), FMath::Min(M.ClipK - 0.05, M.ClipK - 0.8 * Lead), Extra, Was, Cost);
			UE_LOG(LogTemp, Display, TEXT("TAG seam entry #%d plan: %s from %.2f (the clock's %.2f), feet cost %.2f (%.2f)"), M.Num, *M.Name, C0, Nom, Cost, Was);
		}
		const FTransform X0 = (C0 > M.ClipS + 1e-4 ? G.Actor(C0) : FTransform::Identity) * SceneXf(M.Anchor, M.Yaw);
		FVector At(X0.GetLocation().X, X0.GetLocation().Y, 0.0);
		const float AtYaw = static_cast<float>(X0.Rotator().Yaw);
		FVector W0 = Flat(A->GetActorLocation() - At);
		// (his body is not where the plan had it - a plan made before its run-in reads his body at its start off the sim's
		// run: the capture is chosen and solved again from where it is, starting now - one that fits rather than a body moved
		// onto one; once only, a one-man play)
		// (not the sim's layout: there is nothing to choose, and the sim has the man on its path already)
		if (W0.Size() > kStartTol && !M.bRepicked && M.Kind != 6 && !M.W.SimDive() && !Men.ContainsByPredicate([](const FMan& O) { return O.Kind == 6 && !O.bReleased; }) && M.WallK - Now >= kMinRun)
		{
			const FWant Want = M.W;
			const float WasCm = static_cast<float>(W0.Size());
			const int32 Before = Men.Num();
			if (Plan(D, Want, true) && Men.Num() > Before)
			{
				FMan& Old = Men[Mi];
				Old.bReleased = true;
				Old.bOwnsBall = false;
				Men.Last().bRepicked = true;
				UE_LOG(LogTemp, Display, TEXT("TAG plan repick #%d: %.0f cm off the plan at its start, chosen again"), Old.Num, WasCm);
				return; // (the new one starts on its own tick)
			}
		}
		FMan& Mm = Men[Mi];
		float Capped = 0.f;
		// (not the sim's layout: its capture stays on the sim's man - the body is eased onto it however far)
		if (W0.Size() > kWarpCap && !Mm.W.SimDive())
		{
			// (the body is not moved more than the cap onto it: the capture moves to the body instead, and its hands with it)
			const FVector Sh = W0 * (1.f - kWarpCap / static_cast<float>(W0.Size()));
			Mm.Anchor += Sh;
			At += Sh;
			Mm.HandW += Sh;
			Capped = static_cast<float>(Sh.Size());
			W0 -= Sh;
		}
		const float WDeg = FMath::Abs(DYaw(AtYaw, static_cast<float>(A->GetActorRotation().Yaw)));
		A->BeginPlanScene(Seq, At, AtYaw, static_cast<float>(C0), static_cast<float>(Mm.ClipK), static_cast<float>(FMath::Max(0.05, Mm.WallK - Now)), Mm.R0, Mm.Kind == 2 || Mm.Kind == 3);
		Mm.bStarted = true;
		++Shown.FindOrAdd(Mm.Name);
		// (the sim's layout: the sim's man against the same start - the sim's own offset there, eased out over its lead - and
		// the body against the sim's man: what the warp is made of)
		const FString SimOff = Mm.W.SimDive() && Mm.W.E ? FString::Printf(TEXT(", sim dive: the sim's man %.0f cm off it, the body %.0f cm off him"),
			FVector::Dist2D(WPos(D.Dir, Mm.W.E->pos), At), FVector::Dist2D(A->GetActorLocation(), WPos(D.Dir, Mm.W.E->pos))) : FString();
		UE_LOG(LogTemp, Display, TEXT("TAG plan start #%d %s: %s from %.2f (contact %.2f, %.2f s to it), warp %.0f cm %.0f deg%s%s"), Mm.Num,
			Mm.Kind == 6 ? TEXT("int receiver") : Mm.Kind == 4 ? TEXT("int") : Mm.Kind == 3 ? TEXT("breakup") : Mm.Kind == 2 ? TEXT("drop") : TEXT("catch"), *Mm.Name, C0, Mm.ClipK,
			Mm.WallK - Now, W0.Size(), WDeg, Capped > 0.f ? *FString::Printf(TEXT(", %.0f cm over the cap moved onto the capture"), Capped) : TEXT(""), *SimOff);
		return;
	}
	if (M.bHandedBack) return;
	if (!A->InPlanScene())
	{
		// (taken off it: a tackle, another play)
		M.bDone = true;
		UE_LOG(LogTemp, Display, TEXT("TAG plan taken #%d: off his capture at %.2f s to its contact"), M.Num, M.WallK - Now);
		return;
	}
	const double ClipNow = A->SceneClipTime();
	if (ClipNow < M.ClipK)
	{
		// (on the step the sim plays it: where the shown hands are against the sim's ball - the measure of the plan)
		return;
	}
	// after the contact: back to the follower, on the sim's path, at the frame his body is nearest the sim's man (the
	// capture's own steps, then the follower's, make up the rest), at its end at the latest - the sim's layout at its end
	// only (the sim's man is on the same capture's root path: the landing, the slide, the crawl)
	const float Gap = M.W.E ? static_cast<float>(FVector::Dist2D(A->GetActorLocation(), WPos(D.Dir, M.W.E->pos))) : 0.f;
	const double Past = ClipNow - M.ClipK;
	const TCHAR* Why = nullptr;
	if (Past >= 0.1 && !M.W.SimDive())
	{
		if (Gap <= 25.f) Why = TEXT("on his sim spot");
		else if (Gap > M.GapMin + 4.f && Past >= 0.15) Why = TEXT("nearest passed");
	}
	M.GapMin = FMath::Min(M.GapMin, Gap);
	// (the sim's layout: the measure while the play is live, up to where it brings him to rest - after the whistle, a catch's
	// at the rest or an incompletion's when the ball is down, the sim's man stands where it ended)
	if (M.W.SimDive() && D.Sim->isLive() && Past <= tag::cdcap::kCaps[M.W.DiveCap].rest + 1e-3) M.GapMax = FMath::Max(M.GapMax, Gap);
	// (a sim layout's end is its table's, where the sim lets go of him - Sim/CatchDiveCaps.h len: an incompletion's once he is
	// up from the turf; played on to the asset's end, one walked about for five seconds more on the capture)
	const double SimEnd = M.W.SimDive() ? FMath::Min(static_cast<double>(Seq->GetPlayLength()), static_cast<double>(tag::cdcap::kCaps[M.W.DiveCap].len)) - 0.1 : 0.0;
	if (!Why && ClipNow >= (M.W.SimDive() ? SimEnd : FMath::Min(M.ClipK + 0.8, static_cast<double>(Seq->GetPlayLength()) - 0.1)))
		Why = TEXT("capture's end");
	// (P5, -TagMatchedHandBack: from the rule's moment, up to kHbLook s on at the frame of the capture most like a stride -
	// Game/TagSeams.h - never past the capture's end rule)
	if (TagSeams::MatchedHandBack() && !M.W.SimDive())
	{
		const bool bEnd = Why && FCString::Strcmp(Why, TEXT("capture's end")) == 0;
		if (M.HbAt >= 0.0)
		{
			if (!bEnd && ClipNow + 1e-4 < M.HbAt) return;
			if (!bEnd) Why = TEXT("stride frame");
		}
		else if (Why && !bEnd)
		{
			const double To = FMath::Min(ClipNow + TagSeams::kHbLook, FMath::Min(M.ClipK + 0.8, static_cast<double>(Seq->GetPlayLength()) - 0.1));
			const float Sp = M.W.E ? static_cast<float>(WVel(D.Dir, M.W.E->vel.x, M.W.E->vel.y).Size2D()) : 0.f;
			float CostNow = 0.f, Cost = 0.f;
			M.HbAt = TagSeams::PickHandBack(Seq, ClipNow, To, Sp, CostNow, Cost);
			if (M.HbAt > ClipNow + 1e-3)
			{
				UE_LOG(LogTemp, Display, TEXT("TAG seam handback #%d: %s at %.2f waits for %.2f (stride cost %.2f, now %.2f)"), M.Num, Why, ClipNow, M.HbAt, Cost, CostNow);
				return;
			}
		}
	}
	if (Why)
	{
		A->HandBackPlanScene();
		M.bHandedBack = true;
		M.bDone = true;
		UE_LOG(LogTemp, Display, TEXT("TAG plan handback #%d: gap %.0f cm, %.2f s past the contact (%s)%s"), M.Num, Gap, Past, Why,
			M.W.SimDive() ? *FString::Printf(TEXT(", sim dive %s: off the sim's man %.0f cm at most from the contact to its rest, the play live"), *M.Name, M.GapMax) : TEXT(""));
	}
}

void FPassPlan::Tick(AMatchDirector& D, float Dt)
{
	if (!D.Sim || !D.Game) return;
	const tag::PlaySim& S = *D.Sim;
	const tag::Ball& B = S.ball;
	const double Now = S.t;
	// a new pass leaves the passer's hand: drawn from the hand, the offset off the sim's launch point eased out over its
	// first 0.15-0.3 s (the sim's flight from there)
	if (B.mode == tag::BallMode::Air && !S.cfg.kick && B.thrower && B.thrower == S.qb && Serial != S.serial && B.t < 0.25 && S.isLive())
	{
		Reset();
		Serial = S.serial;
		// (against the sim's launch point - Ball::relAt / relZ, or the flight carried back to its start - not the ball now:
		// the plan first sees a pass up to two steps into its flight, and the ball's own travel then read as the hand's
		// offset, 124 cm median in round 2's first runs, eased out as a lurch)
		const double Bt = B.t;
		const FVector Launch = B.relZ > 0.0 ? ToWorld(B.relAt.x, B.relAt.y, D.Dir, B.relZ)
			: ToWorld(B.pos.x - B.vel.x * Bt, B.pos.y - B.vel.y * Bt, D.Dir, B.pos.z - B.vel.z * Bt - 0.5 * tag::G * Bt * Bt);
		RelOff = D.ReleaseSerial == S.serial ? D.ReleaseHandW - Launch : FVector::ZeroVector;
		RelT0 = Now;
		// (over half the flight, 0.3 s at most - and done before the ball meets anyone: a 0.1 s dump-off was still carrying
		// the hand's 80 cm offset when it was caught)
		RelT1 = Now + FMath::Clamp(0.5 * (B.flightT - B.t), 0.03, 0.3);
		if (B.fcT > Now) RelT1 = FMath::Min(RelT1, Now + 0.5 * (B.fcT - Now));
		bRelease = !RelOff.IsNearlyZero(1.0);
		UE_LOG(LogTemp, Display, TEXT("TAG plan release: the ball %.0f cm off the sim's launch at the hand%s; commit %d, fate %d #%d %s at %.2f s"), RelOff.Size(),
			B.away ? TEXT(" (thrown away)") : TEXT(""), B.fcCommits, B.fcFate, B.fcBy && B.fcBy->p ? B.fcBy->p->number : -1, UTF8_TO_TCHAR(tag::catchClassName(B.fcClass)), B.fcT - Now);
	}
	if (Serial != S.serial) return;
	// (the measure: the ball drawn last frame against the sim's ball that frame - after the release blend it is the sim's)
	if (FlightW.X < 1e8 && D.BallDrawnSerial == S.serial)
	{
		const float Gap = static_cast<float>(FVector::Dist(D.BallDrawnW, FlightW));
		FlightMaxAll = FMath::Max(FlightMaxAll, Gap);
		if (!bFlightBlend) FlightMax = FMath::Max(FlightMax, Gap);
	}
	if (B.mode == tag::BallMode::Air && !B.away)
	{
		FlightW = ToWorld(B.pos.x, B.pos.y, D.Dir, B.pos.z);
		bFlightBlend = Now < RelT1;
	}
	else if (FlightW.X < 1e8)
	{
		UE_LOG(LogTemp, Display, TEXT("TAG plan flight: drawn vs sim ball in the air, largest %.0f cm after the release blend, %.0f cm with it"), FlightMax, FlightMaxAll);
		FlightW = FVector(1e9);
	}
	// the commitments now, against the plans: a play no longer committed (another man, another play, re-committed
	// before its freeze) is let go; a play committed and not planned yet is planned when its run-in comes
	TArray<FWant> Ws;
	Wants(D, Ws);
	Pending.Reset();
	for (FMan& M : Men)
	{
		if (M.bDone || M.bReleased || M.Kind == 6) continue;
		// (a layout the same capture, turned the same way: another one, or turned, is planned again)
		const FWant* Same = Ws.FindByPredicate([&M](const FWant& W)
		{
			return W.Play == M.W.Play && W.E == M.W.E && W.Kind == M.W.Kind && W.Class == M.W.Class && W.DiveCap == M.W.DiveCap && FMath::Abs(W.DiveH - M.W.DiveH) < 1e-6;
		});
		const bool bPlayed = M.WallK <= Now + 1e-6; // (its moment has come: what follows is the sim's)
		if (bPlayed) continue;
		if (!Same)
		{
			Release(M, TEXT("re-committed to another play"), Now);
			for (FMan& O : Men) if (O.Kind == 6 && O.W.Play == M.W.Play) Release(O, TEXT("his interceptor's play re-committed"), Now);
			continue;
		}
		if (Same->Commit != M.W.Commit)
		{
			// the same play re-committed (a human's man moved, pressed for it): the hand point moved and maybe the moment -
			// moved with it when the scene can take it, chosen again otherwise
			// (the sim's layout goes where his spot goes: its root is on it)
			const FVector Dl = M.W.SimDive() ? Flat(Same->ManW - M.W.ManW) : Flat(Same->HandW - M.W.HandW);
			const bool bSameT = FMath::Abs(Same->T - M.W.T) < 0.5 / 60.0;
			if (bSameT && (!M.bStarted || (Dl.Size() < 60.f && M.A.IsValid() && M.A->ShiftPlanScene(Dl))))
			{
				M.Anchor += Dl;
				M.HandW += Same->HandW - M.W.HandW;
				M.W = *Same;
				// (a man a human took over after his plan was made: from here it is a human's - his re-commits move it)
				if (!M.bUser && M.W.E->userControlled)
				{
					M.bUser = true;
					++UserPlanCount;
				}
				UE_LOG(LogTemp, Display, TEXT("TAG plan shift #%d: %.0f cm, %.2f s to his contact%s"), M.Num, Dl.Size(), M.WallK - Now, M.bUser ? TEXT(" (user)") : TEXT(""));
			}
			else
			{
				Release(M, TEXT("re-committed: chosen again"), Now);
				for (FMan& O : Men) if (O.Kind == 6 && O.W.Play == M.W.Play) Release(O, TEXT("his interceptor's play re-committed"), Now);
			}
		}
	}
	for (const FWant& W : Ws)
	{
		const bool bHave = Men.ContainsByPredicate([&W](const FMan& M) { return M.W.Play == W.Play && M.W.E == W.E && M.Kind != 6 && !M.bReleased; });
		if (bHave) continue;
		const bool bTried = Men.ContainsByPredicate([&W](const FMan& M) { return M.W.Play == W.Play && M.W.E == W.E && M.W.Commit == W.Commit && M.bReleased; });
		const double Run = W.E->userControlled ? kRunUser : kRunCpu;
		if (W.T - Now > Run + 1.0 / 60.0) { Pending.Add(W.E); continue; }
		if (bTried || TriedCommit == W.Commit * 4 + W.Play) continue;
		TriedCommit = W.Commit * 4 + W.Play;
		Plan(D, W);
	}
	for (int32 i = 0; i < Men.Num(); ++i) TickMan(D, i);
	// the catch: the ball the sim gives the planned man goes from between his hands into his arm (both on his body)
	if (B.mode == tag::BallMode::Held && HeldMan < 0 && !bHeldDone)
		for (int32 i = 0; i < Men.Num(); ++i)
			if (Men[i].W.E == B.holder && (Men[i].Kind == 1 || Men[i].Kind == 4) && !Men[i].bReleased && Men[i].A.IsValid())
			{
				HeldMan = i;
				HeldT = Now;
				bHeldDone = true; // (once: it was taken again every 0.3 s while he held it, the ball jumping hands-to-arm on a loop)
				AAthlete* A = Men[i].A.Get();
				const FVector Bw = ToWorld(B.pos.x, B.pos.y, D.Dir, B.pos.z);
				UE_LOG(LogTemp, Display, TEXT("TAG plan contact #%d: caught %.3f s off the planned contact, his hands %.0f cm from the ball as it was last drawn"), Men[i].Num,
					Now - Men[i].WallK, FVector::Dist(HandsPoint(A, D.BallDrawnW), D.BallDrawnW));
				break;
			}
}

bool FPassPlan::DrawAir(AMatchDirector& D, FVector& OutLoc)
{
	if (!bRelease || !D.Sim || Serial != D.Sim->serial) return false;
	const tag::Ball& B = D.Sim->ball;
	const double Now = D.Sim->t;
	if (B.mode != tag::BallMode::Air || Now >= RelT1) { bRelease = false; return false; }
	const double K = 1.0 - FMath::SmoothStep(0.0, 1.0, (Now - RelT0) / FMath::Max(1e-3, RelT1 - RelT0));
	OutLoc = ToWorld(B.pos.x, B.pos.y, D.Dir, B.pos.z) + RelOff * K;
	return true;
}

bool FPassPlan::DrawHeld(AMatchDirector& D, FVector& OutLoc, FRotator& OutRot)
{
	if (HeldMan < 0 || !Men.IsValidIndex(HeldMan) || !D.Sim || Serial != D.Sim->serial) return false;
	const tag::Ball& B = D.Sim->ball;
	const FMan& M = Men[HeldMan];
	AAthlete* A = M.A.Get();
	const double Now = D.Sim->t;
	if (!A || B.mode != tag::BallMode::Held || B.holder != M.W.E || Now - HeldT > HoldBlend()) { HeldMan = -1; return false; }
	FVector Hold;
	FRotator HoldR;
	if (!A->GetBallHold(Hold, HoldR)) return false;
	const float S = FMath::SmoothStep(0.f, static_cast<float>(HoldBlend()), static_cast<float>(Now - HeldT));
	OutLoc = FMath::Lerp(HandsPoint(A, Hold), Hold, S);
	OutRot = HoldR;
	return true;
}

FVector FPassPlan::HandsPoint(const AAthlete* A, const FVector& Near) const
{
	FVector L, R;
	if (!A || !A->Hands(L, R)) return A ? A->HandsMid() : Near;
	if (FVector::Dist(L, R) < 35.f) return (L + R) * 0.5f;
	return FVector::DistSquared(L, Near) < FVector::DistSquared(R, Near) ? L : R;
}
