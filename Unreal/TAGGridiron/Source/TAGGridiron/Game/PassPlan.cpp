// The pass's play on the ball, planned at the release (Game/PassPlan.h).
#include "Game/PassPlan.h"

#include "Game/MatchDirector.h"
#include "Render/Athlete.h"
#include "Render/Coords.h"
#include "Sim/Game.h"
#include "Sim/PlaySim.h"

#include "Animation/AnimSequence.h"
#include "Components/SkeletalMeshComponent.h"
#include "Dom/JsonObject.h"

using namespace TagCoords;

namespace
{
	// ---- the plan's bounds
	constexpr double kFreeze = 0.35;     // s before the contact: nothing is re-planned or re-solved after it
	constexpr double kMinRun = 0.15;     // s of run-in the shortest (reactive) start needs
	constexpr double kRunCpu = 0.9;      // s of run-in at most (a CPU man)
	constexpr double kRunUser = 0.5;     // ... a man the user drives (his stick has him until then)
	constexpr float kWarpCap = 45.f;     // cm the body is eased onto its capture's path before the contact, at most
	constexpr float kEndCap = 70.f;      // cm the hands' point may be off the sim's ball (else no plan)
	constexpr float kShiftTol = 12.f;    // cm the sim's man moves off the plan before it is re-solved
	constexpr float kShiftMax = 60.f;    // cm off it in one re-solve and the plan is let go instead
	constexpr float kBallAccMax = 6000.f; // cm/s^2 the drawn ball is steered off the sim's flight, at most (short throws need it)
	constexpr double kHoldBlend = 0.3;   // s from the hands' middle to the carrying socket once the sim has the catch
	constexpr double kRamp = 0.5;        // s before the contact the drawn ball starts onto the hands (on the sim's flight before)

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
		int32 CA = -1;
		for (const int32 Deg : {180, 135, 90, 45, 0})
			if (N.Contains(FString::Printf(TEXT("_%d_"), Deg))) { CA = Deg; break; }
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

	// ---- the sim, read only
	FVector WPos(int Dir, const tag::V2& P, double Z = 0.0) { return ToWorld(P.x, P.y, Dir, Z); }
	FVector WVel(int Dir, double X, double Y, double Z = 0.0) { return (Dir > 0 ? FVector(X, -Y, Z) : FVector(-X, Y, Z)) * YD; }
	/** Where a man will be in s seconds running at a spot: his run carried on, blended (k) with running straight at it (the
	 *  sim's own model of the arrival, PlaySim's fateRunTo). A man the user drives: his run held. */
	tag::V2 ManAt(const tag::PlaySim& Sim, const tag::Ent* E, double S)
	{
		const tag::V2 Lin{E->pos.x + E->vel.x * S, E->pos.y + E->vel.y * S};
		if (E->userControlled) return Lin;
		const tag::V2 Spot = Sim.ballLanding();
		const double K = E == Sim.ball.target ? 0.9 : 0.6;
		const double D0 = tag::dist(E->pos, Spot);
		const double Run = FMath::Min(D0, E->vmax * S);
		const tag::V2 Chase = D0 > 1e-6 ? tag::add(E->pos, tag::scale(tag::sub(Spot, E->pos), Run / D0)) : E->pos;
		return tag::V2{Lin.x * (1 - K) + Chase.x * K, Lin.y * (1 - K) + Chase.y * K};
	}
	/** His next seconds as the sim will move him (world cm, every 1/60 s from now): the man the ball is thrown to by the
	 *  sim's own tracking (PlaySim::thinkRoute - on his route until he reads the ball, then at its landing, slowing as he
	 *  gets there), everyone else on his want held; each step by the sim's own steering law (PlaySim::steerVel). */
	struct FPath
	{
		TArray<FVector> P, V;
		FVector At(double S) const { const int32 i = FMath::Clamp(FMath::RoundToInt(S * 60.0), 0, P.Num() - 1); return P.Num() ? P[i] : FVector::ZeroVector; }
		FVector VelAt(double S) const { const int32 i = FMath::Clamp(FMath::RoundToInt(S * 60.0), 0, V.Num() - 1); return V.Num() ? V[i] : FVector::ZeroVector; }
	};
	FPath PredictPath(const tag::PlaySim& Sim, int Dir, const tag::Ent* E, double Until)
	{
		FPath Out;
		const tag::Ball& B = Sim.ball;
		tag::V2 P = E->pos, V = E->vel;
		const bool bTarget = E == B.target && B.targetSpot && !E->userControlled;
		const double AirYd = B.targetSpot ? B.targetSpot->x - Sim.los : 0.0;
		const double TrackT = bTarget ? 0.22 + (AirYd > 18 ? 0.25 : 0.0) + (99 - E->r().catching) * 0.004 : 1e9;
		const tag::V2 Land = Sim.ballLanding();
		const tag::V2 Spot{FMath::Min(Land.x, tag::END_LINE - 0.35), FMath::Clamp(Land.y, 0.35, tag::FIELD_W - 0.35)};
		const int32 N = FMath::Clamp(FMath::CeilToInt(Until * 60.0), 1, 240);
		const double H = 1.0 / 60.0;
		for (int32 i = 0; i <= N; ++i)
		{
			Out.P.Add(ToWorld(P.x, P.y, Dir));
			Out.V.Add(WVel(Dir, V.x, V.y));
			tag::V2 Want = E->want;
			if (B.t + i * H >= TrackT)
			{
				const double Dd = tag::dist(Spot, P);
				Want = Dd > 1e-6 ? tag::scale(tag::norm(tag::sub(Spot, P)), FMath::Min(E->vmax, Dd * 5 + 1)) : tag::V2{0, 0};
			}
			V = Sim.steerVel(E, V, Want, H);
			P = tag::add(P, tag::scale(V, H));
		}
		return Out;
	}
	/** When the sim's ball as it flies now gives him his go at it (PlaySim::resolveAir: inside his reach and 0.35 yd of his
	 *  feet, or no longer closing), seconds from now; < 0 none in sight. */
	double GoIn(const tag::Ball& B, const tag::Ent* E)
	{
		if (B.mode != tag::BallMode::Air || !E || !E->p) return -1.0;
		const double H = E->p->heightIn / 36.0, Reach = H * 0.5 + 0.55;
		tag::V3 P = B.pos, V = B.vel;
		tag::V2 M = E->pos;
		double Last = 1e9;
		bool bHave = false;
		for (int32 i = 0; i <= 90; ++i)
		{
			const double S = i / 60.0;
			const double Dd = FMath::Sqrt(FMath::Square(P.x - M.x) + FMath::Square(P.y - M.y));
			const bool bZ = P.z < H + 0.9 && P.z > 0.2;
			if (bZ && Dd < Reach)
			{
				if (bHave && (Dd <= 0.35 || Dd >= Last - 0.005)) return S;
				bHave = true;
				Last = Dd;
			}
			else bHave = false;
			P.x += V.x / 60.0; P.y += V.y / 60.0; P.z += V.z / 60.0;
			V.z -= tag::G / 60.0;
			M.x += E->vel.x / 60.0; M.y += E->vel.y / 60.0;
			if (P.z < 0.0) break;
		}
		return -1.0;
	}

	TMap<const AMatchDirector*, TUniquePtr<FPassPlan>> GPlans;
}

struct FPassPlan::FMan
{
	const tag::Ent* E = nullptr;
	TWeakObjectPtr<AAthlete> A;
	int32 Num = -1;
	int32 Kind = 0;             // 1 catch, 2 drop, 4 interception, 6 the receiver's part of a two-man interception
	TWeakObjectPtr<UAnimSequence> Seq;
	FString Name;
	double ClipS = 0.0, ClipK = 0.0, WallS = 0.0, WallK = 0.0;
	FVector Anchor = FVector::ZeroVector;
	float Yaw = 0.f;
	FVector HandW = FVector::ZeroVector;   // where the capture's hands are at its contact (world)
	FVector ManPlanW = FVector::ZeroVector; // the sim's man at the contact as the plan had him (the re-solve's reference)
	FVector BallPt = FVector::ZeroVector;   // the sim's ball where it is played, as forecast (moved with him by the re-solves)
	bool bRepicked = false;                 // chosen again at its start from where his body is
	FTransform Crel = FTransform::Identity, CrelFull = FTransform::Identity;
	bool bOwnsBall = true, bStarted = false, bHandedBack = false, bDone = false, bReleased = false;
	float GapMin = 1e9f;
	int32 Shifts = 0;
	float ShiftCm = 0.f;
};

FPassPlan::FPassPlan() = default;
FPassPlan::~FPassPlan() = default;

FPassPlan& FPassPlan::Of(const AMatchDirector* D)
{
	TUniquePtr<FPassPlan>& P = GPlans.FindOrAdd(D);
	if (!P) P = MakeUnique<FPassPlan>();
	return *P;
}

void FPassPlan::Reset()
{
	Men.Reset();
	Rev = -1;
	AttemptRev = -2;
	PendingWho = nullptr;
	bFlight = bToHands = bAttached = bRebase = false;
	C = Cv = FVector::ZeroVector;
	T1 = LastT = -1.0;
	TargetMan = AttachMan = -1;
	GPrevT = -1.0;
	GMode = -1;
	AttachT = HeldT = -1.0;
	MaxGapCm = MaxGapAllCm = 0.f;
	TRel = -1.0;
	bFlightLogged = false;
}

bool FPassPlan::Owns(const tag::Ent* E) const
{
	if (!E) return false;
	if (E == PendingWho) return true; // (his plan is made when its run-in comes: nothing else is started on him meanwhile)
	for (const FMan& M : Men)
		if (M.E == E && !M.bReleased && !(M.bDone && !M.bHandedBack)) return true;
	return false;
}

bool FPassPlan::PairedInt() const
{
	for (const FMan& M : Men)
		if (M.Kind == 6 && !M.bReleased) return true;
	return false;
}

FVector FPassPlan::SimG(const AMatchDirector& D) const
{
	const tag::Ball& B = D.Sim->ball;
	const bool bAsThrown = B.mode == tag::BallMode::Air && B.ghost && !B.tumble;
	const tag::V3& P = bAsThrown ? B.ghostPos : B.pos;
	return ToWorld(P.x, P.y, D.Dir, P.z);
}

void FPassPlan::TrackG(const AMatchDirector& D)
{
	// the sim's flight as thrown (its ghost once the outcome steers the real ball onto a man); a tipped, batted or dropped
	// ball its own; once a man has it, carried on from the last of it. A change of source moves the offset, not the ball.
	const tag::Ball& B = D.Sim->ball;
	const double Now = D.Sim->t;
	const int32 Mode = B.mode == tag::BallMode::Held ? 2 : (B.mode == tag::BallMode::Air && !B.tumble) ? 0 : 1;
	if (Mode == 2 && GPrevT >= 0.0) return;
	const bool bAsThrown = B.mode == tag::BallMode::Air && B.ghost && !B.tumble;
	const FVector G = SimG(D);
	const FVector V = bAsThrown ? WVel(D.Dir, B.ghostVel.x, B.ghostVel.y, B.ghostVel.z) : WVel(D.Dir, B.vel.x, B.vel.y, B.vel.z);
	if (GMode >= 0 && Mode != GMode && GPrevT >= 0.0) C += GAt(Now) - G;
	if (GPrevT >= 0.0 && Now > GPrevT + 1e-6 && Mode == GMode)
		GAcc = FMath::Lerp(GAcc, (V - GVel) / (Now - GPrevT), 0.5f);
	else if (GPrevT < 0.0) GAcc = FVector(0.0, 0.0, -tag::G * YD);
	GMode = Mode;
	GPrev = G;
	GVel = V;
	GPrevT = Now;
}

FVector FPassPlan::GAt(double T) const
{
	const double S = T - GPrevT;
	return GPrev + GVel * S + GAcc * (0.5 * S * S);
}

void FPassPlan::LogFlight(const TCHAR* Why)
{
	if (bFlightLogged) return;
	bFlightLogged = true;
	UE_LOG(LogTemp, Display, TEXT("TAG plan flight: drawn vs sim ball in the air, largest %.0f cm after the release blend, %.0f cm with it (%s)"), MaxGapCm, MaxGapAllCm, Why);
}

// ------------------------------------------------------------------ the plan
void FPassPlan::Plan(AMatchDirector& D, const tag::Ent* Who, int32 Kind, double Tc, FVector BallPt, bool bTip)
{
	const tag::PlaySim& S = *D.Sim;
	const tag::Ball& B = S.ball;
	AAthlete* A = AthOf(D, Who);
	const int32 Num = Who && Who->p ? Who->p->number : -1;
	if (!A || A->IsDown() || A->IsHidden()) return;
	const double Now = S.t, TIn = Tc - Now;
	if (TIn < kMinRun) { UE_LOG(LogTemp, Display, TEXT("TAG plan none #%d: %.2f s to the ball, no run-in left"), Num, TIn); return; }
	const bool bUser = Who->userControlled;
	const double RunMax = FMath::Min(bUser ? kRunUser : kRunCpu, TIn);
	// him at the contact (the sim's model of his run at the ball), how he moves and faces
	// (as the sim will move him: PredictPath)
	const FPath Path = PredictPath(S, D.Dir, Who, TIn + 0.05);
	const FVector ManW = Path.At(TIn);
	const FVector ManV = Flat(Path.VelAt(TIn));
	const float Sp = static_cast<float>(ManV.Size());
	const float FaceNow = FaceToYaw(Who->face, D.Dir);
	const float Head = Sp > 140.f ? YawOf(ManV) : FaceNow;
	const FVector Fwd = Rot(FaceNow, FVector::ForwardVector); // (the way he faces: a receiver tracking the ball may not face his run)
	const float Fw = Sp > 1.f ? static_cast<float>(FVector::DotProduct(ManV / Sp, Fwd)) : 1.f;
	const int32 Gait = Sp < 150.f ? 2 : Fw < -0.4f ? 3 : Fw < 0.5f ? 1 : 0;
	// the ball there: how it comes in (its flight now, gravity on), its height
	const FVector BallV = WVel(D.Dir, B.vel.x, B.vel.y, B.vel.z - tag::G * TIn);
	const FVector From = -Flat(BallV).GetSafeNormal();
	const float Ang = From.IsNearlyZero() ? 0.f : FMath::RadiansToDegrees(FMath::Acos(FMath::Clamp(static_cast<float>(FVector::DotProduct(From, Fwd)), -1.f, 1.f)));
	// (and where the sim will actually bring it: onto him - PlaySim::homeBall steers it to within 0.45 yd of his feet, between
	// 0.35 yd up and a fifth of a yard over his head - not the as-thrown flight's point the forecast names)
	BallPt = [&]
	{
		FVector Off = Flat(BallPt - WPos(D.Dir, ManAt(S, Who, TIn)));
		const FVector Man = Flat(Path.At(TIn));
		const double H = Who->p ? Who->p->heightIn / 36.0 : 2.0;
		return Man + Off.GetClampedToMaxSize(0.45 * YD) + FVector(0.0, 0.0, FMath::Clamp(BallPt.Z, 0.35 * YD, (H + 0.2) * YD));
	}();
	const float BallZ = static_cast<float>(BallPt.Z);
	const float WantH = BallZ < 45.f ? 0.f : BallZ < 85.f ? 1.f : BallZ < 115.f ? 2.f : BallZ < 150.f ? 3.f : BallZ < 195.f ? 4.f : 5.f;
	// where his body is (and will be at a later start: where the sim will have him, as far off it as he is now)
	const FVector Body = A->GetActorLocation();
	const FVector VisOff = Flat(Body - WPos(D.Dir, Who->pos));
	const float BodyYawNow = static_cast<float>(A->GetActorRotation().Yaw);
	const FTransform Crel = CrelOf(A, false), CrelFull = CrelOf(A, true);
	// after it: the sim takes momentum off the catcher (x0.45) and he runs on; what the capture's root does over the 0.4 s
	// after its contact is scored against about that
	const FVector WantExit = ManV * (Kind == 4 ? 0.5f : 0.6f);
	const bool bNearSide = Who->pos.y < 1.5 || Who->pos.y > tag::FIELD_W - 1.5;
	const FAthleteAssets& AA = FAthleteAssets::Get();
	struct FC { const UAnimSequence* Seq; double K; const FAthleteAssets::FPackInt* Pair; FString Name; float Cheap; double Cost = 0; double S = 0; float Yaw = 0; FVector Anchor, Hand, BodyAtS; float Warp = 0, WarpDeg = 0, Dz = 0, Gap = 0, Exit = 0, RecWarp = -1; };
	TArray<FC> Cands;
	TSet<const UAnimationAsset*> Seen;
	auto Add = [&](const FAthleteAssets::FPackClip& Cp, float Extra)
	{
		const UAnimSequence* Seq = Cast<UAnimSequence>(Cp.Anim.Get());
		if (!Seq || Cp.Contact < 0.f || Seen.Contains(Seq)) return;
		Seen.Add(Seq);
		const double K = Cp.Contact;
		if (K <= 0.0 || K > Seq->GetPlayLength() - 0.3) return;
		const float Nc = Kind == 4 ? 0.5f : NameCost(Cp.Name, Gait, Ang, WantH);
		Cands.Add({Seq, K, nullptr, Cp.Name, Nc + Extra});
	};
	if (Kind == 1)
	{
		// (two hands where they are: no one-handers or fingertips unless the user asks for the hard catch, nothing that lays
		// him out on a catch he runs on from)
		for (const TArray<FAthleteAssets::FPackClip>* L : {&AA.PackCatchStride, &AA.PackCatchHigh, &AA.PackCatchLow, &AA.PackCatchOverShoulder, &AA.PackCatchStand, &AA.PackCatchComeback, &AA.PackCatchSideline, &AA.PackCatchSpectacular})
			for (const FAthleteAssets::FPackClip& Cp : *L)
			{
				const bool bSpec = L == &AA.PackCatchSpectacular || FAthleteAssets::NameHas(Cp.Name, {TEXT("OneHand"), TEXT("One_Hand"), TEXT("one_hand"), TEXT("ingertip")});
				if (bSpec && !(D.bAggroCatch && Who->side == tag::Side::Off)) continue;
				if (GoesDown(Cp.Name)) continue;
				// (nor the pack's layered user catches: an upper body made to lie over other legs, its root held still)
				if (Cp.Name.Contains(TEXT("Layered"))) continue;
				const bool bSide = L == &AA.PackCatchSideline;
				if (bSide && !bNearSide) continue;
				Add(Cp, (bSpec ? 0.3f : 0.f) + (bNearSide && !bSide ? 0.6f : 0.f));
			}
	}
	else if (Kind == 2)
	{
		for (const FAthleteAssets::FPackClip& Cp : AA.PackCatchDrops)
			if (!GoesDown(Cp.Name)) Add(Cp, 0.f);
	}
	else if (Kind == 4)
	{
		for (const FAthleteAssets::FPackClip& Cp : AA.PackIntCatch) Add(Cp, 0.f);
		const AAthlete* Rec = B.target && B.target != Who ? AthOf(D, B.target) : nullptr;
		if (Rec && !Rec->IsDown() && !bTip)
			for (const FAthleteAssets::FPackInt& I : AA.PackInts)
				if (I.D && I.R && !Seen.Contains(I.D.Get()) && I.T > 0.f && I.T < I.D->GetPlayLength() - 0.3f)
				{
					Seen.Add(I.D.Get());
					Cands.Add({I.D.Get(), static_cast<double>(I.T), &I, I.Name, 0.3f});
				}
	}
	if (!Cands.Num()) { UE_LOG(LogTemp, Display, TEXT("TAG plan none #%d: no %s capture loaded"), Num, Kind == 4 ? TEXT("interception") : Kind == 2 ? TEXT("drop") : TEXT("catch")); return; }
	// the cheap part first (the name, the run-in), the geometry for the best of them
	for (FC& Cd : Cands)
	{
		Cd.S = FMath::Max(0.0, Cd.K - RunMax);
		if (Cd.K - Cd.S < 0.3) Cd.Cheap += 1.f; // (a short run-in: started late into its reach)
	}
	Cands.Sort([](const FC& X, const FC& Y) { return X.Cheap < Y.Cheap; });
	if (Cands.Num() > 28) Cands.SetNum(28);
	const AAthlete* RecA = Kind == 4 && B.target ? AthOf(D, B.target) : nullptr;
	for (FC& Cd : Cands)
	{
		const FClipGeo G(Cd.Seq, Crel, CrelFull, Cd.S);
		float CapSp = 0.f;
		const float CapHead = G.Heading(Cd.K, &CapSp);
		Cd.Yaw = DYaw(CapHead, Head);
		Cd.Hand = G.Hands(Cd.K);
		// the capture's root at its contact on the sim's man then (the sim brings its ball to him: PlaySim::homeBall), leaning
		// toward the ball's point by up to 35 cm - its hands meet the ball as near the sim's as that allows
		const FVector RootK = Flat(G.Root(Cd.K));
		const FVector AMan = Flat(ManW) - Rot(Cd.Yaw, RootK), ABall = Flat(BallPt) - Rot(Cd.Yaw, Flat(Cd.Hand));
		Cd.Anchor = AMan + (ABall - AMan).GetClampedToMaxSize(35.0);
		const double WallS = Tc - (Cd.K - Cd.S);
		Cd.BodyAtS = WallS <= Now + 1e-3 ? Body : Path.At(WallS - Now) + VisOff;
		Cd.Warp = static_cast<float>(FVector::Dist2D(Cd.BodyAtS, Cd.Anchor));
		const float FaceAtS = WallS <= Now + 1e-3 ? BodyYawNow : Head;
		Cd.WarpDeg = FMath::Abs(DYaw(Cd.Yaw + G.Yaw(Cd.S), FaceAtS));
		Cd.Dz = static_cast<float>(FMath::Abs(Cd.Hand.Z - BallZ));
		const FVector BodyAtK = WorldOf(Cd.Anchor, Cd.Yaw, G.Root(Cd.K));
		Cd.Gap = static_cast<float>(FVector::Dist2D(BodyAtK, ManW));
		const FVector ExitV = Rot(Cd.Yaw, Flat(G.Root(Cd.K + 0.4) - G.Root(Cd.K))) / 0.4;
		Cd.Exit = static_cast<float>(FVector::Dist2D(ExitV, WantExit));
		const float Reach = static_cast<float>(FVector::Dist(WorldOf(Cd.Anchor, Cd.Yaw, Cd.Hand), BallPt));
		Cd.Cost = Cd.Cheap + FMath::Abs(CapSp - Sp) / 150.0 + FMath::Max(0.f, Cd.Warp - 20.f) / 40.0 + Cd.WarpDeg / 45.0 + Reach / 40.0 + Cd.Gap / 60.0 + Cd.Exit / 250.0;
		if (Cd.Pair && RecA)
		{
			// (the receiver of a two-man interception: where its part has him against where his body is)
			const FClipGeo GR(Cd.Pair->R.Get(), CrelOf(RecA, false), CrelOf(RecA, true), Cd.S);
			const FTransform FR = IntReceiverFrame(G, SceneXf(Cd.Anchor, Cd.Yaw), GR, *Cd.Pair);
			const FVector RecAtS = WallS <= Now + 1e-3 ? RecA->GetActorLocation() : WPos(D.Dir, ManAt(*D.Sim, B.target, WallS - Now)) + Flat(RecA->GetActorLocation() - WPos(D.Dir, B.target->pos));
			Cd.RecWarp = static_cast<float>(FVector::Dist2D(FR.GetLocation(), RecAtS));
			Cd.Cost += Cd.RecWarp / 60.0;
		}
	}
	Cands.Sort([](const FC& X, const FC& Y) { return X.Cost < Y.Cost; });
	// the best whose hands stay near enough the sim's ball once the body's warp is capped
	const FC* Pick = nullptr;
	FVector Anchor = FVector::ZeroVector, HandW = FVector::ZeroVector;
	float EndShift = 0.f;
	for (const FC& Cd : Cands)
	{
		FVector An = Cd.Anchor;
		// (the body is eased onto the capture's path by at most kWarpCap: what is left moves where its hands meet the ball)
		if (Cd.Warp > kWarpCap) An += Flat(Cd.BodyAtS - Cd.Anchor) * (1.f - kWarpCap / Cd.Warp);
		const FVector Hw = WorldOf(An, Cd.Yaw, Cd.Hand);
		const float Sh = static_cast<float>(FVector::Dist(Hw, BallPt));
		if (Sh > kEndCap) continue;
		Pick = &Cd;
		Anchor = An;
		HandW = Hw;
		EndShift = Sh;
		break;
	}
	if (!Pick)
	{
		UE_LOG(LogTemp, Display, TEXT("TAG plan none #%d: of %d captures none puts its hands within %.0f cm of the ball (best %s, warp %.0f cm)"), Num, Cands.Num(), kEndCap,
			Cands.Num() ? *Cands[0].Name : TEXT("-"), Cands.Num() ? Cands[0].Warp : 0.f);
		return;
	}
	FMan& M = Men.AddDefaulted_GetRef();
	M.E = Who;
	M.A = A;
	M.Num = Num;
	M.Kind = Kind;
	M.Seq = const_cast<UAnimSequence*>(Pick->Seq);
	M.Name = Pick->Name;
	M.ClipS = Pick->S;
	M.ClipK = Pick->K;
	M.WallK = Tc;
	M.WallS = Tc - (Pick->K - Pick->S);
	M.Anchor = Anchor;
	M.Yaw = Pick->Yaw;
	M.HandW = HandW;
	M.ManPlanW = ManW;
	M.BallPt = BallPt;
	M.Crel = Crel;
	M.CrelFull = CrelFull;
	UE_LOG(LogTemp, Display, TEXT("TAG plan pick %s #%d: %s, cost %.2f of %d, run-in %.2f s (%.2f s out), warp pred %.0f cm %.0f deg, hands %.0f cm off the ball's point (%.0f up, ball %.0f), body at the contact %.0f cm off his sim man, exit %.0f cm/s off%s%s"),
		Kind == 4 ? (Pick->Pair ? TEXT("int pair") : TEXT("int")) : Kind == 2 ? TEXT("drop") : TEXT("catch"), Num, *Pick->Name, Pick->Cost, Cands.Num(), Pick->K - Pick->S, TIn,
		Pick->Warp, Pick->WarpDeg, EndShift, HandW.Z, BallZ, Pick->Gap, Pick->Exit, bUser ? TEXT(", user") : TEXT(""), bTip ? TEXT(", tipped ball") : TEXT(""));
	// the receiver's part of a two-man interception, from the same moment of the capture
	if (Pick->Pair && RecA && Pick->RecWarp >= 0.f && Pick->RecWarp < 90.f)
	{
		const FClipGeo GD(Pick->Seq, Crel, CrelFull, Pick->S);
		const FClipGeo GR(Pick->Pair->R.Get(), CrelOf(RecA, false), CrelOf(RecA, true), Pick->S);
		const FTransform FR = IntReceiverFrame(GD, SceneXf(Anchor, Pick->Yaw), GR, *Pick->Pair);
		FMan& R = Men.AddDefaulted_GetRef();
		R.E = B.target;
		R.A = const_cast<AAthlete*>(RecA);
		R.Num = B.target->p ? B.target->p->number : -1;
		R.Kind = 6;
		R.Seq = Pick->Pair->R.Get();
		R.Name = Pick->Pair->R->GetName();
		R.ClipS = Pick->S;
		R.ClipK = Pick->K;
		R.WallS = Men[Men.Num() - 2].WallS;
		R.WallK = Tc;
		R.Anchor = FR.GetLocation();
		R.Yaw = static_cast<float>(FR.Rotator().Yaw);
		R.bOwnsBall = false;
		R.Crel = CrelOf(RecA, false);
		R.CrelFull = CrelOf(RecA, true);
	}
	// (-TagPlayCam: the tipped ball's man, as the forecast's own start had him; an interception is the forecast block's, a
	// catch the catch camera's, -TagCatchCam)
	if (bTip) D.FilmPlay(Who, TIn, Kind == 4 ? TEXT("tipped ball picked") : TEXT("tipped ball caught"), 4);
}

void FPassPlan::ReleaseMen(AMatchDirector& D, const TCHAR* Why, bool bEvenFrozen)
{
	const double Now = D.Sim ? D.Sim->t : 0.0;
	for (FMan& M : Men)
	{
		if (M.bDone || M.bReleased) continue;
		const bool bFrozen = M.WallK - Now <= kFreeze;
		if (bFrozen && !bEvenFrozen)
		{
			// (after the freeze his capture plays out - the ball goes where the sim gives it)
			M.bOwnsBall = false;
			continue;
		}
		M.bReleased = true;
		M.bOwnsBall = false;
		if (AAthlete* A = M.A.Get(); A && A->InPlanScene()) A->HandBackPlanScene();
		UE_LOG(LogTemp, Display, TEXT("TAG plan release #%d: %s, %.2f s to his contact%s"), M.Num, Why, M.WallK - Now, M.bStarted ? TEXT(" (in his capture: handed back)") : TEXT(""));
	}
}

void FPassPlan::TickMan(AMatchDirector& D, int32 Mi, float Dt)
{
	FMan& M = Men[Mi];
	AAthlete* A = M.A.Get();
	UAnimSequence* Seq = M.Seq.Get();
	if (M.bDone || M.bReleased || !A || !Seq) { M.bDone = true; return; }
	const double Now = D.Sim->t;
	// (before the freeze) the sim's man at the contact against where the plan had him: the plan follows him - the body's
	// capture and its hands' point (the ball's end) move with him, the sim's homing bringing its ball to him the same way
	auto Resolve = [&]()
	{
		if (M.Kind == 6 || M.WallK - Now <= kFreeze || !M.E) return;
		const FVector ManW = PredictPath(*D.Sim, D.Dir, M.E, M.WallK - Now + 0.02).At(M.WallK - Now);
		const FVector Delta = Flat(ManW - M.ManPlanW);
		if (Delta.Size() < kShiftTol) return;
		// (a jump - the sim has him going somewhere else now - is not followed: the plan is let go and the ball goes onto the
		// sim's; a frozen plan keeps its point)
		if (Delta.Size() > kShiftMax)
		{
			M.bReleased = true;
			M.bOwnsBall = false;
			if (M.bStarted && A->InPlanScene()) A->HandBackPlanScene();
			UE_LOG(LogTemp, Display, TEXT("TAG plan release #%d: the sim's man %.0f cm off the plan, %.2f s to his contact"), M.Num, Delta.Size(), M.WallK - Now);
			return;
		}
		if (M.bStarted && !A->ShiftPlanScene(Delta)) return;
		M.Anchor += Delta;
		M.HandW += Delta;
		M.ManPlanW += Delta;
		M.BallPt += Delta;
		++M.Shifts;
		M.ShiftCm += static_cast<float>(Delta.Size());
		UE_LOG(LogTemp, Display, TEXT("TAG plan shift #%d: %.0f cm, %.2f s to his contact%s"), M.Num, Delta.Size(), M.WallK - Now, M.E->userControlled ? TEXT(" (user)") : TEXT(""));
	};
	// the contact on the sim's moment: when the ball as it flies now gives him his go (PlaySim::resolveAir's test on its flight
	// and his run, 0.15 s either side of the forecast's at the most). Only the capture's clock moves (0.85-1.2), so this goes
	// on past the freeze to the last 0.08 s; the hands' point stays where it was frozen.
	auto Retime = [&]()
	{
		if (!M.bOwnsBall || M.WallK - Now <= 0.08 || !M.E) return;
		const double Go = GoIn(D.Sim->ball, M.E);
		if (Go < 0.0) return;
		const double Want = Now + Go;
		if (FMath::Abs(Want - M.WallK) > 0.15 || FMath::Abs(Want - M.WallK) < 0.01) return;
		if (!M.bStarted)
		{
			for (FMan& O : Men)
				if (O.Kind == 6 && !O.bDone && !O.bStarted) { O.WallS += Want - M.WallK; O.WallK = Want; }
			M.WallS += Want - M.WallK;
			M.WallK = Want;
			return;
		}
		const double ClipNow = A->SceneClipTime();
		const float Rate = FMath::Clamp(static_cast<float>((M.ClipK - ClipNow) / FMath::Max(0.05, Want - Now)), 0.85f, 1.2f);
		A->SetPlanSceneRate(Rate);
		M.WallK = Now + (M.ClipK - ClipNow) / Rate;
		// (the receiver of a two-man capture keeps in step with the defender)
		for (FMan& O : Men)
			if (O.Kind == 6 && !O.bDone) { O.WallK = M.WallK; if (AAthlete* Ao = O.A.Get()) Ao->SetPlanSceneRate(Rate); }
	};
	if (!M.bStarted)
	{
		// (the ball played already - caught, dropped, dead - before his capture was due: it is not started)
		if (D.Sim->ball.mode != tag::BallMode::Air) { M.bDone = true; UE_LOG(LogTemp, Display, TEXT("TAG plan dropped #%d: the ball played before his start"), M.Num); return; }
		if (Now + 1e-6 < M.WallS) { Resolve(); Retime(); return; }
		if (A->IsDown()) { M.bDone = true; UE_LOG(LogTemp, Display, TEXT("TAG plan dropped #%d: down at his start"), M.Num); return; }
		// started where the plan has the capture at this clip time, the body eased onto it from where it stands
		const double C0 = FMath::Min(M.ClipS + (Now - M.WallS), M.ClipK - 0.05);
		const FClipGeo G(Seq, M.Crel, M.CrelFull, M.ClipS);
		FTransform X0 = (C0 > M.ClipS + 1e-4 ? G.Actor(C0) : FTransform::Identity) * SceneXf(M.Anchor, M.Yaw);
		FVector At(X0.GetLocation().X, X0.GetLocation().Y, 0.0);
		const float AtYaw = static_cast<float>(X0.Rotator().Yaw);
		FVector W0 = Flat(A->GetActorLocation() - At);
		// (his body is not where the plan had it: the capture is chosen again from where it is - one that fits rather than a
		// body moved onto one; once only, a one-man play)
		if (W0.Size() > 30.f && !M.bRepicked && M.Kind != 6 && !Men.ContainsByPredicate([](const FMan& O) { return O.Kind == 6 && !O.bReleased; }) && M.WallK - Now >= kMinRun)
		{
			const int32 Before = Men.Num();
			const FVector Bp = M.BallPt;
			const tag::Ent* Who = M.E;
			const int32 Kind = M.Kind;
			const double Tc = M.WallK;
			const float WasCm = static_cast<float>(W0.Size());
			Plan(D, Who, Kind, Tc, Bp, false);
			if (Men.Num() > Before)
			{
				FMan& Old = Men[Mi];
				Old.bReleased = true;
				Old.bOwnsBall = false;
				Men.Last().bRepicked = true;
				UE_LOG(LogTemp, Display, TEXT("TAG plan repick #%d: %.0f cm off the plan at its start, chosen again"), Old.Num, WasCm);
				return; // (the new one starts on its own tick)
			}
		}
		float Capped = 0.f;
		if (W0.Size() > kWarpCap)
		{
			// (the body is not moved more than the cap onto it: the capture moves to the body instead, and with it its hands'
			// point - the ball's end)
			const FVector Sh = W0 * (1.f - kWarpCap / static_cast<float>(W0.Size()));
			// (and if that takes its hands too far off the sim's ball, no plan: he stays on his run and catches it as it comes)
			if (M.bOwnsBall && FVector::Dist(M.HandW + Sh, M.BallPt) > kEndCap)
			{
				M.bReleased = true;
				M.bOwnsBall = false;
				UE_LOG(LogTemp, Display, TEXT("TAG plan release #%d: %.0f cm off the plan at its start, the hands would be %.0f cm off the ball"), M.Num, W0.Size(),
					FVector::Dist(M.HandW + Sh, M.BallPt));
				return;
			}
			M.Anchor += Sh;
			At += Sh;
			if (M.bOwnsBall) M.HandW += Sh;
			Capped = static_cast<float>(Sh.Size());
			W0 -= Sh;
		}
		const float WDeg = FMath::Abs(DYaw(AtYaw, static_cast<float>(A->GetActorRotation().Yaw)));
		A->BeginPlanScene(Seq, At, AtYaw, static_cast<float>(C0), static_cast<float>(M.ClipK), static_cast<float>(M.ClipK - C0), M.Kind == 2);
		M.bStarted = true;
		UE_LOG(LogTemp, Display, TEXT("TAG plan start #%d %s: %s from %.2f (contact %.2f, %.2f s to it), warp %.0f cm %.0f deg%s"), M.Num,
			M.Kind == 6 ? TEXT("int receiver") : M.Kind == 4 ? TEXT("int") : M.Kind == 2 ? TEXT("drop") : TEXT("catch"), *M.Name, C0, M.ClipK, M.WallK - Now, W0.Size(), WDeg,
			Capped > 0.f ? *FString::Printf(TEXT(", %.0f cm over the cap moved onto the capture"), Capped) : TEXT(""));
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
	if (ClipNow < M.ClipK) { Resolve(); Retime(); return; }
	A->SetPlanSceneRate(1.f);
	// after the contact: back to the follower at the frame his body is nearest his sim man (the capture's own steps, then the
	// follower's, make up the rest), at its end at the latest
	const float Gap = M.E ? static_cast<float>(FVector::Dist2D(A->GetActorLocation(), WPos(D.Dir, M.E->pos))) : 0.f;
	const double Past = ClipNow - M.ClipK;
	const TCHAR* Why = nullptr;
	if (Past >= 0.1)
	{
		if (Gap <= 25.f) Why = TEXT("on his sim spot");
		else if (Gap > M.GapMin + 4.f && Past >= 0.15) Why = TEXT("nearest passed");
	}
	M.GapMin = FMath::Min(M.GapMin, Gap);
	if (!Why && ClipNow >= FMath::Min(M.ClipK + 0.8, static_cast<double>(Seq->GetPlayLength()) - 0.1)) Why = TEXT("capture's end");
	if (Why)
	{
		A->HandBackPlanScene();
		M.bHandedBack = true;
		M.bDone = true;
		UE_LOG(LogTemp, Display, TEXT("TAG plan handback #%d: gap %.0f cm, %.2f s past the contact (%s), %d re-solves %.0f cm"), M.Num, Gap, Past, Why, M.Shifts, M.ShiftCm);
	}
}

void FPassPlan::Tick(AMatchDirector& D, float Dt)
{
	if (!D.Sim || !D.Game) return;
	const tag::PlaySim& S = *D.Sim;
	const tag::Ball& B = S.ball;
	const double Now = S.t;
	// a new pass leaves the passer's hand: its drawn flight starts at the hand (the offset closes by the hands that meet it,
	// or over its first 0.15-0.3 s when nobody's are planned)
	if (B.mode == tag::BallMode::Air && !S.cfg.kick && B.thrower && B.thrower == S.qb && Serial != S.serial && B.t < 0.25 && S.isLive())
	{
		Reset();
		Serial = S.serial;
		TipSerial = 0;
		bFlight = true;
		TrackG(D);
		C = D.ReleaseSerial == S.serial ? D.ReleaseHandW - SimG(D) : FVector::ZeroVector;
		Cv = FVector::ZeroVector;
		LastT = Now;
		bToHands = false;
		T1 = TRel = Now + FMath::Clamp(0.5 * (B.flightT - B.t), 0.15, 0.3);
		UE_LOG(LogTemp, Display, TEXT("TAG plan release: the ball %.0f cm off the sim's launch at the hand%s"), C.Size(), B.away ? TEXT(" (thrown away)") : TEXT(""));
	}
	if (Serial != S.serial) return;
	// what the forecast has happen at the ball, and the man to plan for
	const tag::Ent* Who = nullptr;
	int32 Kind = 0;
	double Tc = -1.0;
	FVector BallPt = FVector::ZeroVector;
	bool bTip = false;
	if (B.mode == tag::BallMode::Air && S.isLive() && !B.away)
	{
		if (!B.tumble && B.fcFate != 0 && B.fcT > 0.0)
		{
			if (B.fcFate == 1 && !B.fcDive && B.fcBy) Kind = 1;
			else if (B.fcFate == 2 && B.fcBy) Kind = 2;
			else if (B.fcFate == 4 && B.fcBy) Kind = 4;
			if (Kind) { Who = B.fcBy; Tc = B.fcT; BallPt = ToWorld(B.fcAt.x, B.fcAt.y, D.Dir, B.fcZ); }
		}
		else if (B.tumble && (B.fc2Fate == 1 || B.fc2Fate == 4) && B.fc2By && B.fc2T > 0.0)
		{
			Kind = B.fc2Fate == 1 ? 1 : 4;
			Who = B.fc2By;
			Tc = B.fc2T;
			BallPt = ToWorld(B.fc2At.x, B.fc2At.y, D.Dir, B.fc2Z);
			bTip = true;
		}
	}
	// the plan as it stands for the ball's next play
	auto CurMan = [this]() -> FMan* { for (FMan& M : Men) if (M.bOwnsBall && !M.bDone && !M.bReleased) return &M; return nullptr; };
	FMan* Cur = CurMan();
	const bool bTipNew = bTip && TipSerial != S.serial;
	if (B.mode == tag::BallMode::Air && (B.fcRev != Rev || bTipNew))
	{
		// the forecast changed (or the ball came off the first man's hands): the same man and play keeps his plan - or a catch
		// turned drop past the freeze, the hands still going to the ball to fail - anyone else's is let go (handed back before
		// its freeze; after it his capture plays out and only the ball goes to whoever the sim gives it to)
		const bool bSame = Cur && Who == Cur->E && !bTipNew && (Kind == Cur->Kind || (Kind == 2 && Cur->Kind == 1) || (Kind == 1 && Cur->Kind == 2));
		const bool bFrozen = Cur && !bTipNew && Cur->WallK - Now <= kFreeze && Now < Cur->WallK + 0.05;
		if (!(Cur && bSame && (Kind == Cur->Kind || bFrozen)))
		{
			ReleaseMen(D, bTipNew ? TEXT("the ball tipped") : !Kind ? (B.tumble ? TEXT("the ball knocked away") : TEXT("the forecast revised to a play not planned"))
				: bFrozen ? TEXT("the forecast revised past the freeze") : TEXT("the forecast revised"), false);
			AttemptRev = -2;
		}
		Rev = B.fcRev;
		if (bTipNew) TipSerial = S.serial;
	}
	else if (B.mode == tag::BallMode::Air && B.tumble && Cur && !bTip)
	{
		// (knocked away before it got to him: batted at the line, a tip nobody forecast)
		ReleaseMen(D, TEXT("the ball knocked away"), false);
	}
	// the plan is made when its run-in comes (0.9 s out, a man the user drives 0.5 s): from where his body is then, the sim's
	// man then a short prediction away - not from the release, 1-3 s out, when where he would be was guesswork
	Cur = CurMan();
	PendingWho = nullptr;
	if (!Cur && Who && Kind && B.mode == tag::BallMode::Air && AttemptRev != Rev)
	{
		const double Run = Who->userControlled ? kRunUser : kRunCpu;
		if (Tc - Now <= Run + 1.0 / 60.0)
		{
			AttemptRev = Rev;
			Plan(D, Who, Kind, Tc, BallPt, bTip);
		}
		else PendingWho = Who;
	}
	for (int32 i = 0; i < Men.Num(); ++i) TickMan(D, i, Dt);
	// the ball: in the hands that met it, out of them (a drop, a breakup), or someone else's
	if (bFlight && bAttached && AttachMan >= 0 && Men.IsValidIndex(AttachMan))
	{
		const FMan& M = Men[AttachMan];
		const bool bHis = B.mode == tag::BallMode::Held && B.holder == M.E;
		// (still coming to him: the sim's go at it a step or two off the planned contact - not a ball flying on past him)
		const bool bStill = B.mode == tag::BallMode::Air && !B.tumble && Now - AttachT < (B.target == M.E || B.fcBy == M.E ? 0.45 : 0.2);
		if (bHis && HeldT < 0.0) HeldT = Now;
		if (!bHis && !bStill)
		{
			// (the sim's ball goes on without him - a drop, a breakup: out of his hands onto its own path, or into the hands of
			// the tipped ball's man if there is a plan for him; held by another man: the director's catch ease as before)
			Men[AttachMan].bOwnsBall = false;
			bAttached = false;
			AttachMan = -1;
			UE_LOG(LogTemp, Display, TEXT("TAG plan out of his hands #%d: the sim's ball %s"), M.Num, B.mode == tag::BallMode::Held ? TEXT("someone else's") : TEXT("knocked loose"));
			if (B.mode == tag::BallMode::Held) { bFlight = false; LogFlight(TEXT("held by another man")); }
			else { bRebase = true; bToHands = false; T1 = Now + 0.25; }
		}
	}
	else if (bFlight && !bAttached && B.mode == tag::BallMode::Held)
	{
		// the sim gave it to a man: his, if his hands were planned for it (they get it now, whatever is left of the flight -
		// a frame or two of it); someone else's: the director's catch ease as before
		int32 Mine = -1;
		for (int32 i = 0; i < Men.Num(); ++i)
			if (Men[i].E == B.holder && (Men[i].Kind == 1 || Men[i].Kind == 2 || Men[i].Kind == 4) && !Men[i].bReleased) Mine = i;
		if (Mine >= 0 && Men[Mine].A.IsValid())
		{
			const FVector Hands = HandsPoint(Men[Mine].A.Get());
			UE_LOG(LogTemp, Display, TEXT("TAG plan contact #%d: the sim's catch %.3f s before the planned one, the drawn ball %.0f cm from his hands (taken there)"), Men[Mine].Num,
				Men[Mine].WallK - Now, FVector::Dist(Hands, LastDrawn));
			bAttached = true;
			AttachMan = Mine;
			AttachT = HeldT = Now;
		}
		else { bFlight = false; LogFlight(TEXT("held by a man not planned")); }
	}
}

void FPassPlan::AimBall(AMatchDirector& D)
{
	// the next ball-playing man's hands, at his contact; none: the sim's ball, by when the forecast plays it
	int32 Best = -1;
	for (int32 i = 0; i < Men.Num(); ++i)
	{
		const FMan& M = Men[i];
		if (!M.bOwnsBall || M.bReleased || (M.bDone && !M.bHandedBack) || M.Kind == 6) continue;
		if (Best < 0 || M.WallK < Men[Best].WallK) Best = i;
	}
	const double Now = D.Sim->t;
	if (Best >= 0 && !Men[Best].bHandedBack)
	{
		bToHands = true;
		TargetMan = Best;
		Target = Men[Best].HandW;
		T1 = Men[Best].WallK;
		return;
	}
	if (bToHands)
	{
		// (let go: onto the sim's ball by its play, a quarter second at the least, no rate left there)
		bToHands = false;
		TargetMan = -1;
		const tag::Ball& B = D.Sim->ball;
		T1 = FMath::Max(Now + 0.25, B.fcT > Now ? FMath::Min(B.fcT, Now + 0.6) : Now + 0.35);
	}
}

bool FPassPlan::DrawAir(AMatchDirector& D, FVector& OutLoc)
{
	if (!bFlight || !D.Sim || Serial != D.Sim->serial) return false;
	const tag::Ball& B = D.Sim->ball;
	const double Now = D.Sim->t;
	const FVector SimBall = ToWorld(B.pos.x, B.pos.y, D.Dir, B.pos.z);
	if (bAttached && Men.IsValidIndex(AttachMan))
	{
		// in his hands before the sim's catch: held in them
		if (AAthlete* A = Men[AttachMan].A.Get()) { OutLoc = LastDrawn = HandsPoint(A); return true; }
	}
	TrackG(D);
	if (bRebase)
	{
		// (out of his hands: on from where it was drawn, onto the sim's ball or the next man's hands)
		bRebase = false;
		C = LastDrawn - GAt(Now);
		Cv = FVector::ZeroVector;
		LastT = Now;
		TRel = Now + 0.25;
	}
	AimBall(D);
	const double Dt = LastT >= 0.0 ? FMath::Max(0.0, Now - LastT) : 0.0;
	LastT = Now;
	const double Tau = T1 - Now;
	// (the release's offset goes as it did - onto the sim's flight over its first 0.15-0.3 s - and the ball stays on that
	// flight, the one the defenders read, until the last half second: only then is it steered onto the hands)
	const bool bOnHands = bToHands && Tau <= kRamp;
	const double TauZ = bToHands ? FMath::Max(0.0, FMath::Min(TRel, T1 - kRamp) - Now) : Tau;
	if (Dt > 0.0)
	{
		if (bOnHands)
		{
			// a constant pull onto the hands' point by the contact, solved again every frame (its rate carried over: no kink)
			const FVector R = Target - GAt(T1);
			if (Tau > Dt)
			{
				FVector Acc = (R - C - Cv * Tau) * (2.0 / (Tau * Tau));
				Acc = Acc.GetClampedToMaxSize(kBallAccMax);
				C += Cv * Dt + Acc * (0.5 * Dt * Dt);
				Cv += Acc * Dt;
			}
			else { Cv = Tau > 1e-4 ? (R - C) / Tau : Cv; C = R; }
		}
		else if (TauZ > Dt)
		{
			// onto the sim's ball, arriving with no rate left (the release's smooth step, from wherever it is)
			const FVector A2 = (C * -3.0 - Cv * (2.0 * TauZ)) / (TauZ * TauZ);
			const FVector A3 = (C * 2.0 + Cv * TauZ) / (TauZ * TauZ * TauZ);
			C += Cv * Dt + A2 * (Dt * Dt) + A3 * (Dt * Dt * Dt);
			Cv += A2 * (2.0 * Dt) + A3 * (3.0 * Dt * Dt);
		}
		else { C = FVector::ZeroVector; Cv = FVector::ZeroVector; }
	}
	FVector P = GAt(Now) + C;
	if (bToHands && Now >= T1 - 1e-6 && Men.IsValidIndex(TargetMan))
	{
		// the planned contact: into his hands (the sim's catch, if it is one, comes on it or a step either side)
		FMan& M = Men[TargetMan];
		if (AAthlete* A = M.A.Get())
		{
			const FVector Hands = HandsPoint(A);
			UE_LOG(LogTemp, Display, TEXT("TAG plan contact #%d: the planned contact, the drawn ball %.0f cm from his hands, %.0f cm from the sim's ball, its play %s"), M.Num,
				FVector::Dist(Hands, P), FVector::Dist(SimBall, P), B.mode == tag::BallMode::Air ? TEXT("still to come") : TEXT("made"));
			bAttached = true;
			AttachMan = TargetMan;
			AttachT = Now;
			if (B.mode == tag::BallMode::Held && B.holder == M.E) HeldT = Now;
			P = Hands;
		}
	}
	if (B.mode == tag::BallMode::Air && !bAttached)
	{
		const float Gap = static_cast<float>(FVector::Dist(P, SimBall));
		MaxGapAllCm = FMath::Max(MaxGapAllCm, Gap);
		// (after the release blend, the flight the defenders play against)
		if (Now > TRel) MaxGapCm = FMath::Max(MaxGapCm, Gap);
	}
	if (!bToHands && !bAttached && Now >= T1 && C.Size() < 0.5)
	{
		bFlight = false;
		LogFlight(TEXT("on the sim's ball"));
	}
	OutLoc = LastDrawn = P;
	return true;
}

bool FPassPlan::DrawHeld(AMatchDirector& D, FVector& OutLoc, FRotator& OutRot)
{
	if (!bFlight || !bAttached || !D.Sim || Serial != D.Sim->serial || !Men.IsValidIndex(AttachMan)) return false;
	const tag::Ball& B = D.Sim->ball;
	const FMan& M = Men[AttachMan];
	AAthlete* A = M.A.Get();
	if (!A || B.mode != tag::BallMode::Held || B.holder != M.E) return false;
	const double Now = D.Sim->t;
	if (HeldT < 0.0) HeldT = Now;
	// from between his hands (where the planned flight put it) to his carrying socket, both on his body
	FVector Hold;
	FRotator HoldR;
	if (!A->GetBallHold(Hold, HoldR)) return false;
	const float S = FMath::SmoothStep(0.f, static_cast<float>(kHoldBlend), static_cast<float>(Now - HeldT));
	OutLoc = LastDrawn = FMath::Lerp(HandsPoint(A), Hold, S);
	OutRot = HoldR;
	if (S >= 1.f) { bFlight = false; LogFlight(TEXT("caught")); }
	return true;
}

FVector FPassPlan::HandsPoint(const AAthlete* A) const
{
	FVector L, R;
	if (!A || !A->Hands(L, R)) return A ? A->HandsMid() : LastDrawn;
	if (FVector::Dist(L, R) < 35.f) return (L + R) * 0.5f;
	return FVector::DistSquared(L, LastDrawn) < FVector::DistSquared(R, LastDrawn) ? L : R;
}

AAthlete* FPassPlan::AthOf(AMatchDirector& D, const tag::Ent* E)
{
	return E && D.Game ? D.AthleteFor(E->p, E->side == tag::Side::Off ? D.Game->poss : tag::other(D.Game->poss)) : nullptr;
}
