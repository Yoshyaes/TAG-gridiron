// The quarterback's state machine (step 3 of the handoff rebuild, 2026-11-29): his body from the snap to the follow-through,
// driven by what the sim committed - PlaySim::qbAct (each action a capture-sized path, a new one when n moves on), the
// dropback (qbDrop, its plant) and the throw committed at its wind-up's start (pendingThrow: t0, at, kind). Every capture
// is chosen by what it measures (its travel, its length, where its hips face against his as shown, a throw's release and
// the way its hand goes), not by its name, and plays at its own speed where the sim's path came from the captures:
//   snap -> drop (by step count and depth, its set on qbDropPlantT) -> set (a real pocket stance, ball in both hands) ->
//   hitch / climb / slide / drift / escape / reset (one capture each, its root following the sim's path) -> throw.
// A throw starts on its commit (t0) at the frame that puts its own release on the sim's (at), rate 1.0, and plays through
// its follow-through. A throw that starts inside a moving action (a slide, a drift, an escape: the 1-2.5 m/s no capture
// throws at) is played on the upper body over the legs' own capture until its plant (UTagRetargetAnimInstance::
// UpperSource, a second hidden mesh: the copy pose takes spine_01 and up from it, the chest in mesh space); the aim layer
// turns the trunk the rest of the way to the target (a capture that throws a little wide of it, a target switched late).
// A human's stick in the pocket is continuous (the sim's cont labels): his walks and jogs to the side he goes, started from
// the stand and stopped into it with the pack's own starts and stops. Pump fakes are the pump capture for how he moves; a
// hit as he throws jolts the body through the throw; a free rusher about to arrive on a set quarterback, the brace.
// Log lines: "TAG qb act" (each action's capture, rate and root warp), "TAG qb throw", "TAG qb pump" (Tools/Realism/qb_pocket.py).
#include "Render/Athlete.h"

#include "Components/SkeletalMeshComponent.h"
#include "Animation/AnimSingleNodeInstance.h"
#include "Animation/AnimSequence.h"
#include "Engine/SkeletalMesh.h"
#include "Misc/CommandLine.h"
#include "Misc/Parse.h"
#include "UObject/StrongObjectPtr.h"
#include "Render/TagRetargetAnimInstance.h"
#include "Render/TagMotionMatchInstance.h"
#include "Sim/PlaySim.h"

namespace
{
	enum EQB : uint8 { QOff = 0, QDrop, QSet, QMove, QCont, QThrow, QFollow, QPump, QEscape, QBrace };
	const TCHAR* QBStateName(uint8 S)
	{
		static const TCHAR* N[] = {TEXT("off"), TEXT("drop"), TEXT("set"), TEXT("move"), TEXT("cont"), TEXT("throw"), TEXT("follow"), TEXT("pump"), TEXT("escape"), TEXT("brace")};
		return S < UE_ARRAY_COUNT(N) ? N[S] : TEXT("?");
	}

	FVector Flat(const FVector& V) { return FVector(V.X, V.Y, 0.0); }
	float YawOf(const FVector& V) { return static_cast<float>(FMath::RadiansToDegrees(FMath::Atan2(V.Y, V.X))); }
	float DYaw(float From, float To) { return FMath::FindDeltaAngleDegrees(From, To); }

	// ---- a capture's bones as the game shows them (as Game/ForesightLab.cpp reads them: the pose root-locked, its root
	// motion moving the actor; the source mesh turned -90 in the actor)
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
	const FTransform& Crel() { static const FTransform C(FRotator(0.f, -90.f, 0.f)); return C; } // (Body / MHBody in the actor)

	/** A capture as shown, every 1/30 s from its first frame: where its root has taken the actor (actor frame at the start: X
	 *  ahead, Y right, cm; summed from the root motion the follower applies, the root's own turn left out as the game leaves
	 *  it out), where its hips face (deg, same frame) and its root speed. Drops: when it is set for good (root under 35 cm/s
	 *  from there on) and its first move. Throws (Throw()): the release (the hand's top in the 0.1 s up to its fastest frame,
	 *  as ThrowReleaseMeasure), the wind-up's onset (the hand at its stillest 0.9-0.2 s before), the way the throwing hand
	 *  goes at the release (its bearing in the actor frame) and the root's speed around it. */
	/** Where a capture's root has taken the actor from clip time C0 to C (its start frame: X ahead, Y right; the turn in its
	 *  yaw): Crel^-1 RM(C0, C) Crel, as AAthlete::TickFall carries a fall. */
	FTransform RootRel(const UAnimSequence* Seq, double C0, double C)
	{
		if (!Seq || C <= C0 + 1e-4) return FTransform::Identity;
		const double Len = Seq->GetPlayLength();
		return Crel().Inverse() * Seq->ExtractRootMotionFromRange(FMath::Clamp(C0, 0.0, Len), FMath::Clamp(C, 0.0, Len), FAnimExtractContext(0.0, true)) * Crel();
	}

	struct FQBMeas
	{
		bool bOk = false;
		float Len = 0.f;
		TArray<FVector> Root;
		TArray<float> Hips, Speed, Yaw;
		float SetT = -1.f, MoveOnset = 0.f, RootTurn = 0.f;
		bool bThrow = false;
		float Rel = -1.f, Onset = -1.f, Bearing = 0.f, RelSpeed = 0.f;
		FVector RelTravel = FVector::ZeroVector; // root travel over the 0.3 s to the release (actor frame, cm)
		int32 N() const { return Root.Num(); }
		int32 At(float T) const { return FMath::Clamp(FMath::RoundToInt(T * 30.f), 0, FMath::Max(0, N() - 1)); }
		FVector RootAt(float T) const { return N() ? Root[At(T)] : FVector::ZeroVector; }
		float HipsAt(float T) const { return N() ? Hips[At(T)] : 0.f; }
		float SpeedAt(float T) const { return N() ? Speed[At(T)] : 0.f; }
		float YawAt(float T) const { return Yaw.Num() ? Yaw[FMath::Min(At(T), Yaw.Num() - 1)] : 0.f; }
	};

	const FQBMeas& Measure(const UAnimSequence* Seq, bool bThrow = false)
	{
		static TMap<FObjectKey, TUniquePtr<FQBMeas>> Seen; // (each measure where it is: references stay good as the map grows)
		TUniquePtr<FQBMeas>& Slot = Seen.FindOrAdd(FObjectKey(Seq));
		if (!Slot) Slot = MakeUnique<FQBMeas>();
		FQBMeas& M = *Slot;
		if (!Seq || !Seq->GetSkeleton()) return M;
		if (!M.bOk)
		{
			M.bOk = true;
			M.Len = Seq->GetPlayLength();
			const int32 TL = BoneOf(Seq, TEXT("thigh_l")), TR = BoneOf(Seq, TEXT("thigh_r"));
			const FTransform Lock = RootLockOf(Seq);
			const int32 Nf = FMath::Max(1, FMath::FloorToInt(M.Len * 30.f + 1e-3f) + 1);
			for (int32 k = 0; k < Nf; ++k)
			{
				const double T = FMath::Min(k / 30.0, static_cast<double>(M.Len));
				const FTransform Act = RootRel(Seq, 0.0, T);
				const FVector R = Flat(Act.GetLocation());
				M.Speed.Add(k > 0 ? static_cast<float>(FVector::Dist(R, M.Root.Last()) * 30.0) : 0.f);
				M.Root.Add(R);
				M.Yaw.Add(static_cast<float>(Act.Rotator().Yaw));
				float H = 0.f;
				if (TL != INDEX_NONE && TR != INDEX_NONE)
				{
					auto Shown = [&](int32 B) { return Act.TransformPosition(Crel().TransformPosition((RawCS(Seq, B, T) * LocalOf(Seq, 0, T).Inverse() * Lock).GetLocation())); };
					const FVector Rt = Flat(Shown(TR) - Shown(TL));
					H = Rt.Size() > 1.0 ? YawOf(FVector(Rt.Y, -Rt.X, 0.0)) : 0.f;
				}
				M.Hips.Add(H);
			}
			if (M.Speed.Num() > 1) M.Speed[0] = M.Speed[1];
			// (smoothed over 5 frames: the root speed steps with the feet)
			TArray<float> Sm = M.Speed;
			for (int32 k = 0; k < Sm.Num(); ++k)
			{
				float S = 0.f; int32 C = 0;
				for (int32 j = FMath::Max(0, k - 2); j <= FMath::Min(Sm.Num() - 1, k + 2); ++j) { S += M.Speed[j]; ++C; }
				Sm[k] = C ? S / C : 0.f;
			}
			M.Speed = Sm;
			int32 Last = -1;
			for (int32 k = 0; k < M.Speed.Num(); ++k) if (M.Speed[k] >= 35.f) Last = k;
			M.SetT = Last < 0 ? 0.f : FMath::Min(M.Len, (Last + 1) / 30.f);
			for (int32 k = 0; k < M.Speed.Num(); ++k) if (M.Speed[k] >= 50.f) { M.MoveOnset = k / 30.f; break; }
			M.RootTurn = M.Yaw.Num() ? M.Yaw.Last() : 0.f;
		}
		if (bThrow && !M.bThrow)
		{
			M.bThrow = true;
			const int32 HR = BoneOf(Seq, TEXT("hand_r")), Pv = BoneOf(Seq, TEXT("pelvis"));
			if (HR != INDEX_NONE && Pv != INDEX_NONE)
			{
				const FTransform Lock = RootLockOf(Seq);
				// (where the bone is in the capture's start frame, its root's travel and turn included)
				auto Shown = [&](int32 B, double T) { return RootRel(Seq, 0.0, T).TransformPosition(Crel().TransformPosition((RawCS(Seq, B, T) * LocalOf(Seq, 0, T).Inverse() * Lock).GetLocation())); };
				const double Dt = 1.0 / 30.0;
				TArray<FVector> H;
				TArray<float> Zs, Vs;
				for (double T = 0.0; T <= M.Len - Dt + 1e-4; T += Dt)
				{
					const FVector Hw = Shown(HR, T);
					H.Add(Hw - Shown(Pv, T));
					Zs.Add(static_cast<float>(Hw.Z));
					Vs.Add(H.Num() > 1 ? static_cast<float>(FVector::Dist(H.Last(), H[H.Num() - 2]) / Dt) : 0.f);
				}
				int32 KP = -1;
				float BestV = -1.f;
				// (a release the visual review confirmed, pack_index.json release_rev: the fastest hand within 0.15 s of it -
				// on the move the hand is often fastest in the last frames, the snap back to the run)
				const float RevRel = FAthleteAssets::Get().ReviewedRelease(Seq);
				for (int32 k = 1; k < Vs.Num(); ++k)
					if (Vs[k] > BestV && (RevRel < 0.f || FMath::Abs(static_cast<float>(k * Dt) - RevRel) <= 0.15f)) { BestV = Vs[k]; KP = k; }
				if (KP > 0 && BestV > 600.f)
				{
					int32 KR = KP;
					for (int32 k = FMath::Max(0, KP - 3); k <= KP; ++k) if (Zs[k] > Zs[KR] + 2.f) KR = k;
					M.Rel = static_cast<float>(KR * Dt);
					int32 K0 = FMath::Max(1, KR - 6);
					for (int32 k = FMath::Max(1, KR - 27); k <= KR - 6; ++k) if (Vs[k] < Vs[K0]) K0 = k;
					M.Onset = FMath::Min(static_cast<float>(K0 * Dt), FMath::Max(0.f, M.Rel - 0.2f));
					// the way the hand (with the root's travel) goes over the release
					const int32 A0 = FMath::Max(0, KR - 2), A1 = FMath::Min(H.Num() - 1, KR + 1);
					const FVector HandGo = Flat(Shown(HR, A1 / 30.0) - Shown(HR, A0 / 30.0));
					M.Bearing = HandGo.Size() > 5.0 ? YawOf(HandGo) : 0.f;
					M.RelTravel = M.RootAt(M.Rel) - M.RootAt(FMath::Max(0.f, M.Rel - 0.3f));
					M.RelSpeed = static_cast<float>(M.RelTravel.Size()) / FMath::Max(0.1f, FMath::Min(0.3f, M.Rel));
				}
			}
		}
		return M;
	}

	/** The hand a run loop keeps at his chest: its football joint (Madden's ball socket, 14 cm off the wrist) within 40 cm of
	 *  spine_05 all through the loop - 0 right, 1 left; -1 when neither stays there (both arms pump). Measured once a loop. */
	int8 LoopChestHand(const UAnimSequence* Seq)
	{
		static TMap<FObjectKey, int8> Seen;
		if (const int8* Known = Seen.Find(FObjectKey(Seq))) return *Known;
		int8 Hand = -1;
		if (Seq && Seq->GetSkeleton())
		{
			int32 BR = BoneOf(Seq, TEXT("RightFootball")), BL = BoneOf(Seq, TEXT("LeftFootball"));
			if (BR == INDEX_NONE || BL == INDEX_NONE) { BR = BoneOf(Seq, TEXT("hand_r")); BL = BoneOf(Seq, TEXT("hand_l")); }
			const int32 Ch = BoneOf(Seq, TEXT("spine_05"));
			if (BR != INDEX_NONE && BL != INDEX_NONE && Ch != INDEX_NONE)
			{
				float MaxR = 0.f, MaxL = 0.f;
				for (double T = 0.0; T <= Seq->GetPlayLength() + 1e-4; T += 1.0 / 30.0)
				{
					const FVector C = RawCS(Seq, Ch, T).GetLocation();
					MaxR = FMath::Max(MaxR, static_cast<float>(FVector::Dist(RawCS(Seq, BR, T).GetLocation(), C)));
					MaxL = FMath::Max(MaxL, static_cast<float>(FVector::Dist(RawCS(Seq, BL, T).GetLocation(), C)));
				}
				Hand = MaxR <= 40.f && MaxR <= MaxL ? 0 : MaxL <= 40.f ? 1 : -1;
				UE_LOG(LogTemp, Display, TEXT("TAG qb carry loop %s: the right ball joint up to %.0f cm from his chest, the left %.0f: %s"), *Seq->GetName(), MaxR, MaxL,
					Hand == 0 ? TEXT("the right hand at his chest") : Hand == 1 ? TEXT("the left hand at his chest") : TEXT("neither - the right arm's tuck"));
			}
		}
		Seen.Add(FObjectKey(Seq), Hand);
		return Hand;
	}

	// ---- the quarterback's own captures (loaded once: the drops, the pocket's stances and moves, the stick's starts and
	// stops, the ways out of the pocket, the pump fakes; the throws are the streamed families)
	struct FQBClip { TStrongObjectPtr<UAnimSequence> Seq; FString Name; uint8 Kind = 0; int8 Side = 0; };
	struct FQBLib
	{
		bool bLoaded = false;
		TArray<FQBClip> Drops;     // Kind: the tag::QbDrop it is (UC1..SG5, Boot)
		TArray<FQBClip> Idles, Moves, Starts, Stops, Escapes, PumpsSet, PumpsMove;
		TStrongObjectPtr<UAnimSequence> Brace;
		static FQBLib& Get() { static FQBLib L; return L; }
		UAnimSequence* Load(const TCHAR* Cat, const FString& Name) const
		{
			const FString Root = FAthleteAssets::Get().AnimRoot;
			const FString Leaf = TEXT("A_TAG_Pack_") + Name;
			return LoadObject<UAnimSequence>(nullptr, *FString::Printf(TEXT("%s/Pack/%s/%s.%s"), *Root, Cat, *Leaf, *Leaf), nullptr, LOAD_NoWarn | LOAD_Quiet);
		}
		void Add(TArray<FQBClip>& To, const TCHAR* Cat, const FString& Name, uint8 Kind = 0, int8 Side = 0)
		{
			UAnimSequence* S = Load(Cat, Name);
			if (!S) { UE_LOG(LogTemp, Warning, TEXT("TAG qb library: no %s/%s"), Cat, *Name); return; }
			FQBClip C;
			C.Seq.Reset(S);
			C.Name = Name;
			C.Kind = Kind;
			C.Side = Side;
			To.Add(MoveTemp(C));
			Measure(S);
		}
		void Ensure()
		{
			if (bLoaded) return;
			bLoaded = true;
			using tag::QbDrop;
			const TCHAR* Q = TEXT("Quarterback");
			const TCHAR* C = TEXT("Catching");
			auto D = [&](const TCHAR* N, QbDrop K, int8 Side = 0) { Add(Drops, C, N, static_cast<uint8>(K), Side); };
			D(TEXT("QB_Drop_UC_1step_Quick__P01"), QbDrop::UC1);
			D(TEXT("QB_Dropback_1step_Normal__P01"), QbDrop::UC1);
			D(TEXT("QB_Drop_UC_3step_Backpedal__P01"), QbDrop::UC3);
			D(TEXT("QB_Drop_UC_3step_Big__P01"), QbDrop::UC3);
			D(TEXT("QB_Drop_UC_3step_Quick__P01"), QbDrop::UC3);
			D(TEXT("QB_Dropback_3step_Normal__P01"), QbDrop::UC3);
			D(TEXT("QB_DropBack_1316_3_UC_3_Step_Quick_v01"), QbDrop::UC3);
			D(TEXT("QB_Drop_UC_5step_Backpedal__P01"), QbDrop::UC5);
			D(TEXT("QB_Drop_UC_5step_Big_Quick__P01"), QbDrop::UC5);
			D(TEXT("QB_Drop_UC_5step_Big_v2__P01"), QbDrop::UC5);
			D(TEXT("QB_Drop_UC_5step_Big_Hitch_v2__P01"), QbDrop::UC5);
			D(TEXT("QB_Dropback_5step_Normal__P01"), QbDrop::UC5);
			D(TEXT("QB_Drop_UC_7step_Big__P01"), QbDrop::UC7);
			D(TEXT("QB_Dropback_7step_Normal__P01"), QbDrop::UC7);
			D(TEXT("QB_Drop_SG_0step__P01"), QbDrop::SG1);
			D(TEXT("QB_Drop_SG_1step_LT__P01"), QbDrop::SG1);
			D(TEXT("QB_Drop_SG_1step_RT__P01"), QbDrop::SG1);
			D(TEXT("QB_DropBack_1330_5_SG_1_Step_v01__P01"), QbDrop::SG1);
			D(TEXT("QB_Drop_SG_3step__P01"), QbDrop::SG3);
			D(TEXT("QB_DropBack_1331_5_SG_3_Step_v01__P01"), QbDrop::SG3);
			D(TEXT("QB_Drop_SG_5step__P01"), QbDrop::SG5);
			D(TEXT("QB_DropBack_1332_5_SG_5_Step_v01__P01"), QbDrop::SG5);
			D(TEXT("QB_Drop_SG_Rollout_LT__P01"), QbDrop::Boot, 1);
			D(TEXT("QB_Drop_SG_Rollout_RT_v2__P01"), QbDrop::Boot, -1);
			D(TEXT("QB_Drop_UC_Rollout_LT__P01"), QbDrop::Boot, 1);
			D(TEXT("QB_Drop_UC_Rollout_RT__P01"), QbDrop::Boot, -1);
			D(TEXT("QB_Dropback_Rollout_L__P01"), QbDrop::Boot, 1);
			D(TEXT("QB_Dropback_Rollout_R__P01"), QbDrop::Boot, -1);
			for (const TCHAR* N : {TEXT("MG_QB_In_Pocket_BallHigh_Idle__P01"), TEXT("MG_QB_InPocket_BallLow_Idle__P01"), TEXT("MG_QB_InPocket_Stand__P01_NEW"),
				TEXT("QB_InPocket_Idle_Manning_Test__P01"), TEXT("QB_Loco_1212_5_Pocket_IdleHigh_v01__P01")})
				Add(Idles, Q, N);
			if (UAnimSequence* B = Load(Q, TEXT("QB_InPocket_Prep4Hit__P01"))) { Brace.Reset(B); Measure(B); }
			for (int32 d = 1; d <= 8; ++d) Add(Moves, Q, FString::Printf(TEXT("QB_Avoid_Small_D%d__P01"), d));
			for (const TCHAR* N : {TEXT("QB_Loco_3220_8_Pocket_Walk_Shuffle_D7_V01__P01"), TEXT("QB_Loco_3221_8_Pocket_Walk_Shuffle_D8_V01__P01"),
				TEXT("QB_Loco_3222_2_Pocket_Walk_Shuffle_D1_V01__P01"), TEXT("QB_Loco_3223_8_Pocket_Walk_Shuffle_D2_V01__P01"),
				TEXT("QB_Loco_3224_8_Pocket_Walk_Shuffle_D3_V01__P01"), TEXT("QB_Loco_3225_8_Pocket_Walk_Shuffle_D4_V01__P01"),
				TEXT("QB_Loco_3227_7_Pocket_Walk_Shuffle_D6_V01__P01"), TEXT("QB_Loco_6643_3_Pocket_Walk_D1_V01__P01__P01"),
				TEXT("QB_Loco_6643_3_Pocket_Walk_D5_V01__P01"), TEXT("Turn_QB_InPocket_Stand_to_D3__P01"), TEXT("Turn_QB_InPocket_Stand_to_D5__P01"),
				TEXT("Turn_QB_InPocket_Stand_to_D7__P01"), TEXT("QB_Contact_Avoid_Move_D6_v1__P01"), TEXT("QB_Contact_Avoid_Move_D6_v2__P01")})
				Add(Moves, Q, N);
			for (const TCHAR* N : {TEXT("QB_Loco_1226_5_Pocket_Stand_to_Jog_D1_V01__P01"), TEXT("QB_Loco_1227_5_Pocket_Stand_to_Jog_Shuffle_D2_V01__P01"),
				TEXT("QB_Loco_1228_5_Pocket_Stand_to_Jog_Shuffle_D3_V01__P01"), TEXT("QB_Loco_1229_5_Pocket_Stand_to_Jog_Shuffle_D4_V01__P01"),
				TEXT("QB_Loco_1230_5_Pocket_Stand_to_Jog_Shuffle_D5_V01__P01"), TEXT("QB_Loco_1231_5_Pocket_Stand_to_Jog_Shuffle_D6_V01__P01"),
				TEXT("QB_Loco_1232_5_Pocket_Stand_to_Jog_Shuffle_D7_V01__P01"), TEXT("QB_Loco_1233_5_Pocket_Stand_to_Jog_Shuffle_D8_V01__P01")})
				Add(Starts, Q, N);
			for (const TCHAR* N : {TEXT("QB_Loco_1226_5_Pocket_Jog_D1_Lfoot_to_Stand_V01__P01"), TEXT("QB_Loco_1226_5_Pocket_Jog_D1_Rfoot_to_Stand_V01__P01"),
				TEXT("QB_Loco_1227_5_Pocket_Jog_D2_to_Stand_V01__P01"), TEXT("QB_Loco_1228_5_Pocket_Jog_D3_to_Stand_V01__P01"),
				TEXT("QB_Loco_1229_5_Pocket_Jog_D4_to_Stand_V01__P01"), TEXT("QB_Loco_1230_5_Pocket_Jog_D5_to_Stand_V01__P01"),
				TEXT("QB_Loco_1231_5_Pocket_Jog_D6_to_Stand_V01__P01"), TEXT("QB_Loco_1232_5_Pocket_Jog_D7_to_Stand_V01__P01"),
				TEXT("QB_Loco_1233_5_Pocket_Jog_D8_to_Stand_V01__P01")})
				Add(Stops, Q, N);
			for (const TCHAR* N : {TEXT("Turn_QB_Inpocket_to_Scramble_D1__P01"), TEXT("Turn_QB_Inpocket_D5_to_Scramble_D1__P01"), TEXT("QB_CA_PrepStep_v1__P01"),
				TEXT("QB_CA_Avoid_Left_Karaoke_v1__P01"), TEXT("QB_CA_Avoid_Right_Karaoke_v1__P01"), TEXT("QB_Loco_1270_5_Pocket_Swivel_D3_to_Rollout_v01__P01"),
				TEXT("QB_Loco_1272_5_Pocket_Swivel_D7_to_Rollout_v01__P01"), TEXT("QB_Loco_1274_5_Pocket_Swivel_D4_to_Rollout_v01__P01"),
				TEXT("QB_Loco_1276_5_Pocket_Swivel_D6_to_Rollout_v01__P01"), TEXT("QB_Loco_1278_5_Pocket_Swivel_D2_to_Rollout_v01__P01"),
				TEXT("QB_Loco_1280_5_Pocket_Swivel_D8_to_Rollout_v01__P01")})
				Add(Escapes, Q, N);
			for (int32 d = 1; d <= 8; ++d)
				Add(Escapes, Q, FString::Printf(TEXT("QB_Loco_125%d_%d_Scramble_Stand_to_D%d__P01"), d + 1, (d == 5 || d == 6) ? 3 : 6, d));
			for (const TCHAR* N : {TEXT("QB_PumpFake_Set_Quick_D1_v1__P01"), TEXT("QB_PumpFake_Set_Quick_D2_v1__P01"), TEXT("QB_PumpFake_Set_Quick_D8_v1__P01")})
				Add(PumpsSet, Q, N);
			for (int32 d = 2; d <= 8; ++d) Add(PumpsMove, Q, FString::Printf(TEXT("QB_PumpFake_Scramble_Quick_D%d__P01"), d));
			Add(PumpsMove, Q, TEXT("MADNMAY04_0300_1_PumpFake_RollOut_Forward_1hand_D1__P01"));
			// (the measures, once: where each capture goes against its hips, and how long it takes)
			for (const TArray<FQBClip>* L : {&Drops, &Idles, &Moves, &Starts, &Stops, &Escapes, &PumpsSet, &PumpsMove})
				for (const FQBClip& Cl : *L)
				{
					const FQBMeas& M = Measure(Cl.Seq.Get());
					const FVector E = M.RootAt(M.Len);
					UE_LOG(LogTemp, Display, TEXT("TAG qb library %s: %.2f s, travels %.0f cm toward %+.0f deg (hips %+.0f -> %+.0f), set at %.2f s (%.0f cm), moves from %.2f, root turn %+.0f"),
						*Cl.Name, M.Len, E.Size2D(), YawOf(E), M.HipsAt(0.f), M.HipsAt(M.Len), M.SetT, M.RootAt(M.SetT).Size2D(), M.MoveOnset, M.RootTurn);
				}
			UE_LOG(LogTemp, Display, TEXT("TAG qb library: %d drops, %d stances, %d pocket moves, %d starts, %d stops, %d ways out, %d set / %d moving pumps, brace %d"),
				Drops.Num(), Idles.Num(), Moves.Num(), Starts.Num(), Stops.Num(), Escapes.Num(), PumpsSet.Num(), PumpsMove.Num(), Brace.IsValid() ? 1 : 0);
		}
	};

	/** Among candidates with a cost, the best - or, of those within Slack of it, the one his own pick (Seq) lands on. */
	template <typename T>
	const T* PickCost(TArray<TPair<float, const T*>>& Cands, int32 Seq, float Slack)
	{
		if (!Cands.Num()) return nullptr;
		Cands.Sort([](const TPair<float, const T*>& A, const TPair<float, const T*>& B) { return A.Key < B.Key; });
		int32 N = 1;
		while (N < Cands.Num() && N < 3 && Cands[N].Key <= Cands[0].Key + Slack) ++N;
		return Cands[FMath::Abs(Seq) % N].Value;
	}

	bool IsMove(tag::QbAct K) { return K == tag::QbAct::Hitch || K == tag::QbAct::Climb || K == tag::QbAct::SlideL || K == tag::QbAct::SlideR || K == tag::QbAct::Drift || K == tag::QbAct::Escape; }
	const TCHAR* ActName(tag::QbAct K)
	{
		static const TCHAR* N[] = {TEXT("none"), TEXT("drop"), TEXT("set"), TEXT("hitch"), TEXT("climb"), TEXT("slideL"), TEXT("slideR"), TEXT("drift"), TEXT("escape"),
			TEXT("reset"), TEXT("throw"), TEXT("pump"), TEXT("tuck"), TEXT("escapeRun")};
		const int32 I = static_cast<int32>(K);
		return I >= 0 && I < UE_ARRAY_COUNT(N) ? N[I] : TEXT("?");
	}
}

void AAthlete::QBWarm()
{
	FQBLib::Get().Ensure();
}

float AAthlete::QBHipsYaw() const
{
	FVector L, R;
	if (!BonePair(TEXT("thigh_l"), TEXT("thigh_r"), L, R)) return GetActorRotation().Yaw;
	const FVector Rt = Flat(R - L);
	return Rt.Size() > 1.0 ? YawOf(FVector(Rt.Y, -Rt.X, 0.0)) : GetActorRotation().Yaw;
}

bool AAthlete::QBYaw(float& OutYaw) const
{
	if (!QB.bYaw || QB.State == QOff || QBFeed.Frame != GFrameCounter) return false;
	if (OneShot && OneShotLeft > 0.f && (bOneShotPA || bOneShotRep || bOneShotCatch || bOneShotDrop)) return false;
	OutYaw = QB.YawW;
	return true;
}

bool AAthlete::IsThrowing() const
{
	return QBThrowShown() && !QB.bReleased;
}

bool AAthlete::QBThrowShown() const
{
	return (QB.State == QThrow || QB.State == QFollow) && QB.Throw.IsValid() && QB.ThrowT0 >= 0.0;
}

bool AAthlete::QBThrowGoesOn() const
{
	// (the release as it is now - a hit as he throws puts the ball out at the hit, before the at the wind-up was started on -
	// and 0.15 s past it: the arm through the release frame into the start of its follow-through)
	const FQBFeed& F = QBFeed;
	if (!QBThrowShown() || F.Frame != GFrameCounter || !F.bReleased || F.RelT < 0.0) return false;
	return F.Ts < FMath::Min(QB.ThrowAt, F.RelT) + 0.15;
}

bool AAthlete::QBThrowHolds(double Ts, double RelT) const
{
	if (!QBThrowShown() || RelT < 0.0) return false;
	return Ts < FMath::Min(QB.ThrowAt, RelT) + 0.15;
}

void AAthlete::QBEndAct(const TCHAR* Why)
{
	if (QB.State == QOff || !Player || QB.WarpN == 0) return; // (nothing shown of it: already logged)
	const UAnimSequence* C = QB.Clip.Get();
	// warp: how far the capture's own path would have ended off the sim's end of the action (the bend its root takes:
	// turned RootWr, scaled RootS, the rest put in along the way); off: his body off the sim's man, the largest and the mean
	UE_LOG(LogTemp, Display, TEXT("TAG qb act #%d n %d %s (%s) clip %s rate %.2f: warp %.0f cm (turn %+.0f deg, scale %.2f, rest %.0f cm), off max %.0f mean %.0f cm, stride off %.2f, slide %.1f cm, %d frames, ends %s"),
		Player->number, QB.ActN, QBStateName(QB.State), QB.Kind, *GetNameSafe(C), QB.Rate, QB.bRoot ? QB.RootWarpCm : (QB.bRootHold ? QB.RootResid.Size2D() : -1.f), QB.RootWr, QB.RootS,
		QB.RootResid.Size2D(), QB.WarpMax, QB.WarpN ? QB.WarpSum / QB.WarpN : 0.f, QB.StrideDev, QB.Slide, QB.WarpN, Why);
	QB.WarpMax = QB.WarpSum = QB.StrideDev = QB.Slide = 0.f;
	QB.WarpN = 0;
}

void AAthlete::QBStart(UAnimSequence* Clip, bool bLoop, float Rate, float From, uint8 State, double EndTs, const TCHAR* Why)
{
	if (!Clip) return;
	// (a capture of his own takes over from the snap's: a play-action, a handoff or a spike are not his to cut - DriveQB
	// does not get here while one plays)
	if (OneShot && OneShotLeft > 0.f) { OneShot = nullptr; OneShotLeft = 0.f; bPreShot = false; }
	if (QB.State != QOff) QBEndAct(Why);
	QB.Clip = Clip;
	QB.bLoop = bLoop;
	QB.Rate = Rate;
	QB.From = From;
	QB.StartTs = QBFeed.Ts;
	QB.EndTs = EndTs;
	QB.State = State;
	QB.bRoot = QB.bRootHold = false;
	QB.RootWr = 0.f;
	QB.RootS = 1.f;
	QB.RootResid = FVector::ZeroVector;
	++QB.Clips;
	// (a capture of a step played on the sim's clock - its frame set each frame, rate 0 on the body; a stance loops on its own)
	PlayClip(Clip, bLoop, bLoop ? Rate : 0.f, From);
	// (out of a capture of the pocket the switch is crossfaded a little longer: 0.25 s - an avoid's last pose is 13 cm off the
	// stances' first; the throws keep the usual 0.2)
	if (MHBody)
		if (UTagRetargetAnimInstance* RI = Cast<UTagRetargetAnimInstance>(MHBody->GetAnimInstance()))
			RI->Proc.BlendTime = State == QThrow ? 0.2f : 0.25f;
}

void AAthlete::QBRootBegin(UAnimSequence* Seq, float C0, float CEnd, const FVector& WantW, float TurnDeg, bool bTurnOnly, bool bFrame, float FrameYaw)
{
	QB.bRoot = Seq != nullptr;
	QB.bRootHold = false;
	if (!Seq) return;
	QB.RootC0 = C0;
	QB.RootCEnd = FMath::Max(CEnd, C0 + 0.05f);
	QB.RootPrevC = C0;
	QB.RootYaw0 = bFrame ? FrameYaw : GetActorRotation().Yaw;
	QB.RootEaseYaw = bFrame ? DYaw(FrameYaw, GetActorRotation().Yaw) : 0.f;
	QB.RootStart = Flat(GetActorLocation());
	QB.RootPos = QB.RootStart;
	QB.RootPrevP = FVector::ZeroVector;
	const FVector Want = Flat(WantW) - QB.RootStart;
	const FVector Own = FRotator(0.f, QB.RootYaw0, 0.f).RotateVector(Flat(RootRel(Seq, C0, QB.RootCEnd).GetLocation()));
	QB.RootWarpCm = static_cast<float>((Want - Own).Size2D());
	QB.RootWr = FMath::Clamp(TurnDeg, -45.f, 45.f);
	QB.RootS = 1.f;
	if (!bTurnOnly && Own.Size2D() > 25.0 && Want.Size2D() > 25.0)
	{
		// the path turned (25 deg at most) and its steps shortened or lengthened (0.6-1.3) toward where the sim's action ends
		QB.RootWr = FMath::Clamp(DYaw(YawOf(Own), YawOf(Want)), -25.f, 25.f);
		QB.RootS = FMath::Clamp(static_cast<float>(Want.Size2D() / Own.Size2D()), 0.6f, 1.3f);
	}
	// what that leaves, put in along the path as it goes
	const int32 N = FMath::Max(2, FMath::CeilToInt((QB.RootCEnd - C0) * 30.f));
	FVector Got = FVector::ZeroVector, Prev = FVector::ZeroVector;
	for (int32 k = 1; k <= N; ++k)
	{
		const float U = static_cast<float>(k) / N;
		const FVector P = Flat(RootRel(Seq, C0, C0 + (QB.RootCEnd - C0) * U).GetLocation());
		Got += FRotator(0.f, QB.RootYaw0 + QB.RootWr * FMath::SmoothStep(0.f, 1.f, U), 0.f).RotateVector((P - Prev) * QB.RootS);
		Prev = P;
	}
	QB.RootResid = Flat(Want - Got);
}

void AAthlete::QBRootHold(const FVector& WantW)
{
	// standing: he stays where his body is (and as he faces), closing a few cm onto the sim's man over half a second
	QB.bRoot = false;
	QB.bRootHold = true;
	QB.RootHoldT = 0.f;
	QB.RootYaw0 = GetActorRotation().Yaw;
	QB.RootStart = Flat(GetActorLocation());
	QB.RootResid = (Flat(WantW) - QB.RootStart).GetClampedToMaxSize2D(35.f);
	QB.RootWr = 0.f;
	QB.RootS = 1.f;
}

void AAthlete::QBRootTick(float C, float DeltaTime, const FVector& Location)
{
	UTagRetargetAnimInstance* RI = MHBody ? Cast<UTagRetargetAnimInstance>(MHBody->GetAnimInstance()) : nullptr;
	FVector Pos;
	float Yaw;
	FVector VelW = FVector::ZeroVector;
	if (QB.bRoot)
	{
		const UAnimSequence* Seq = QB.Clip.Get();
		if (!Seq) { QB.bRoot = false; return; }
		const float Cc = FMath::Clamp(C, QB.RootC0, Seq->GetPlayLength());
		const FTransform R = RootRel(Seq, QB.RootC0, Cc);
		const FVector P = Flat(R.GetLocation());
		const float U = FMath::Clamp((Cc - QB.RootC0) / (QB.RootCEnd - QB.RootC0), 0.f, 1.f);
		const float S = FMath::SmoothStep(0.f, 1.f, U);
		const FVector Step = FRotator(0.f, QB.RootYaw0 + QB.RootWr * S, 0.f).RotateVector((P - QB.RootPrevP) * QB.RootS);
		QB.RootPos += Step;
		if (DeltaTime > 1e-4f) VelW = Step / DeltaTime;
		QB.RootPrevP = P;
		QB.RootPrevC = Cc;
		Pos = QB.RootPos + QB.RootResid * S;
		Yaw = QB.RootYaw0 + static_cast<float>(R.Rotator().Yaw) + QB.RootWr * S + QB.RootEaseYaw * (1.f - FMath::SmoothStep(0.f, 1.f, (Cc - QB.RootC0) / 0.3f));
	}
	else if (QB.bRootHold)
	{
		QB.RootHoldT += DeltaTime;
		Pos = QB.RootStart + QB.RootResid * FMath::SmoothStep(0.f, 1.f, QB.RootHoldT / 0.5f);
		Yaw = QB.RootYaw0;
	}
	else return;
	SetActorLocationAndRotation(FVector(Pos.X, Pos.Y, GetActorLocation().Z), FRotator(0.f, Yaw, 0.f));
	SmoothedYaw = Yaw;
	QB.YawW = Yaw;
	QB.bYaw = true;
	VisOffset = Flat(Pos - Location);
	bFollowActive = false; // (his root carries him, not the follower)
	if (RI && MHBody)
	{
		// the body layer as for a capture that carries its man: its root's own speed for the planted feet, its stride stretched
		// only by the path's scale, no orientation warp (the path's turn is the body's)
		RI->Proc.RootVelCS = MHBody->GetComponentTransform().InverseTransformVectorNoScale(VelW);
		RI->Proc.bRootVelValid = true;
		RI->Proc.StrideScale = QB.bRoot ? QB.RootS : 1.f;
		if (!VelW.IsNearlyZero(1.f)) RI->Proc.StrideDirCS = MHBody->GetComponentTransform().InverseTransformVectorNoScale(VelW.GetSafeNormal2D());
		OrientWarpSm = 0.f;
		RI->Proc.OrientWarpDeg = 0.f;
	}
}

void AAthlete::QBStartUpper(UAnimSequence* Clip, float From, double StartTs, uint8 Kind)
{
	if (!Clip || !UpperBody) return;
	QB.Upper = Clip;
	QB.UpperFrom = From;
	QB.UpperTs = StartTs;
	QB.UpperKind = Kind;
	QB.UpperWant = 1.f;
	UpperBody->SetComponentTickEnabled(true);
	UpperBody->PlayAnimation(Clip, false);
	UpperBody->SetPlayRate(0.f);
	UpperBody->SetPosition(From, false);
}

void AAthlete::QBTickUpper(float DeltaTime)
{
	UTagRetargetAnimInstance* RI = MHBody ? Cast<UTagRetargetAnimInstance>(MHBody->GetAnimInstance()) : nullptr;
	if (!RI || !UpperBody) return;
	RI->UpperSource = UpperBody;
	// (in over 0.15 s, out over 0.15 s)
	QB.UpperW = FMath::FInterpConstantTo(QB.UpperW, QB.Upper.IsValid() ? QB.UpperWant : 0.f, DeltaTime, 1.f / 0.15f);
	if (UAnimSequence* U = QB.Upper.Get(); U && QB.UpperW > 0.f)
	{
		const float T = FMath::Clamp(QB.UpperFrom + static_cast<float>(QBFeed.Ts - QB.UpperTs), 0.f, FMath::Max(0.f, U->GetPlayLength() - 0.04f));
		UpperBody->SetPosition(T, false);
		// (a pump over the legs: done at its end)
		if (QB.UpperKind == 2 && T >= U->GetPlayLength() - 0.05f) QB.UpperWant = 0.f;
	}
	if (QB.UpperW <= 0.f && QB.UpperWant <= 0.f)
	{
		QB.Upper = nullptr;
		UpperBody->SetComponentTickEnabled(false);
	}
	RI->UpperW = QB.UpperW;
}

void AAthlete::QBHitThrow(const FVector& HitterVelW, float HitterKg)
{
	// (the jolt of the hit on the body layer's springs, the hips with the push, the trunk and the head left behind; the throw
	// goes on to its release on top of it and the sim takes him down)
	const float Share = HitterKg / FMath::Max(1.f, HitterKg + MassKg());
	AddImpact(FVector(HitterVelW.X, HitterVelW.Y, 0.f) * Share);
	QB.bHit = true;
	QB.HitVelW = FVector(HitterVelW.X, HitterVelW.Y, 0.f);
	UE_LOG(LogTemp, Display, TEXT("TAG qb hit as he throws #%d: %.1f m/s, %s"), Player ? Player->number : -1, HitterVelW.Size2D() / 100.f, *GetNameSafe(QB.Throw.Get()));
}

void AAthlete::QBCarryInto(const UAnimSequence* Loop, float Blend)
{
	// a scrambling (or running) quarterback carries the ball high and tight in the hand his loop keeps at his chest, or tucked
	// in the right arm when it keeps neither - never low in the pumping arm (the ball stayed in the hand his scramble's capture
	// left it in and pumped with that arm, q7_41 c001). Into a new loop: a deliberate re-grip over its crossfade, the ball
	// carried from the hand it is in to that one (GetBallHoldPose) rather than a jump.
	const bool bFresh = QB.CarryFrame + 1 < GFrameCounter;
	QB.CarryFrame = GFrameCounter;
	if (!bFresh && QB.CarryLoop == Loop) return;
	const int8 H = LoopChestHand(Loop);
	const int8 To = H >= 0 ? H : 0;
	// (the jog into the run with the same hand: the re-grip under way goes on - restarted, a frame or two in, it jumped the rest)
	if (!bFresh && QB.CarryTo == To) { QB.CarryLoop = Loop; QB.bCarryTuck = H < 0; return; }
	const int8 From = bFresh || QB.CarryTo < 0 ? (bBallLeft ? 1 : 0) : QB.CarryTo;
	QB.CarryLoop = Loop;
	QB.CarryFrom = From;
	QB.CarryTo = To;
	QB.bCarryTuck = H < 0;
	QB.CarryT0 = GetWorld() ? GetWorld()->GetTimeSeconds() : 0.0;
	QB.CarryBlend = From != To ? FMath::Max(0.15f, Blend) : 0.f;
	UE_LOG(LogTemp, Display, TEXT("TAG qb carry #%d: %s, the ball %s%s"), Player ? Player->number : -1, *GetNameSafe(Loop),
		From == To ? (To ? TEXT("kept in the left hand") : TEXT("kept in the right hand")) : (To ? TEXT("re-gripped right to left") : TEXT("re-gripped left to right")),
		QB.bCarryTuck ? TEXT(", tucked high in the right arm") : TEXT(""));
}

void AAthlete::QBPump()
{
	FQBLib& L = FQBLib::Get();
	L.Ensure();
	const FQBFeed& F = QBFeed;
	if (!Player || F.Frame + 2 < GFrameCounter) return;
	if (QB.bPump && QB.State == QPump) return; // (the director's event and the vanished wind-up are the same pump)
	const float Sp = static_cast<float>(F.SimVel.Size2D());
	// the pump: the set pump whose arm goes nearest the way he is throwing (straight on, 45 to his right or his left); on the
	// move the same pump on his upper body over his footwork (the moving pumps are scrambles that travel 4-6 m)
	const FVector To = F.Target.IsNearlyZero() ? GetActorForwardVector() : Flat(F.Target - GetActorLocation());
	const float Off = DYaw(GetActorRotation().Yaw, YawOf(To));
	const FQBClip* Best = nullptr;
	float BestC = 1e9f;
	for (const FQBClip& C : L.PumpsSet)
	{
		const FQBMeas& M = Measure(C.Seq.Get(), true);
		const float Cst = FMath::Abs(DYaw(M.Rel >= 0.f ? M.Bearing : 0.f, Off));
		if (Cst < BestC) { BestC = Cst; Best = &C; }
	}
	if (!Best) return;
	QB.bPump = true;
	QB.Throw = nullptr;
	QB.UpperWant = 0.f;
	if (Sp > 100.f && UpperBody && QB.Clip.IsValid() && (QB.State == QMove || QB.State == QCont || QB.State == QEscape || QB.State == QDrop))
	{
		QBStartUpper(Best->Seq.Get(), 0.f, F.Ts, 2);
		UE_LOG(LogTemp, Display, TEXT("TAG qb pump #%d: %s over his legs (%s) at %.1f m/s"), Player->number, *Best->Name, *GetNameSafe(QB.Clip.Get()), Sp / 100.f);
		return;
	}
	QB.Kind = TEXT("pump");
	QBStart(Best->Seq.Get(), false, 1.f, 0.f, QPump, F.Ts + Best->Seq->GetPlayLength() - 0.07, TEXT("pump"));
	QBRootHold(GetActorLocation());
	UE_LOG(LogTemp, Display, TEXT("TAG qb pump #%d: %s, set (%.1f m/s), %+.0f deg off his facing"), Player->number, *Best->Name, Sp / 100.f, Off);
}

void AAthlete::QBStartThrow(const FVector& Location, float SpeedCm)
{
	const FAthleteAssets& A = FAthleteAssets::Get();
	const FQBFeed& F = QBFeed;
	using tag::ThrowKind;
	const ThrowKind K = static_cast<ThrowKind>(F.ThrowKind);
	QB.ThrowT0 = F.ThrowT0;
	QB.ThrowAt = F.ThrowAt;
	QB.ThrowShownT = -1.f;
	QB.bReleased = false;
	QB.bPump = false;
	QB.bHit = false;
	QB.bLegsOn = false;
	QB.bSplit = false;
	const float W = static_cast<float>(F.ThrowAt - F.ThrowT0);
	const FVector ToT = Flat(F.Target - GetActorLocation());
	const float LineYaw = ToT.Size() > 50.0 ? YawOf(ToT) : F.FaceYaw;
	const FVector V = Flat(F.SimVel);
	const float Sp = static_cast<float>(V.Size());
	const float Y0 = GetActorRotation().Yaw;
	const float HipsNow = QBHipsYaw();
	static int32 GSeq = 0;
	const int32 Seq = SigSeq(SigThrow, GSeq++);
	struct FT { const FAthleteAssets::FPackClip* P; float Yaw, Resid; };
	TArray<TPair<float, const FT*>> Cands;
	TArray<FT> Store;
	Store.Reserve(200);
	TSet<const UAnimationAsset*> Seen;
	const TCHAR* Why = TEXT("");
	auto Consider = [&](const TArray<FAthleteAssets::FPackClip>& Lib, float Bonus, bool bMoving)
	{
		for (const FAthleteAssets::FPackClip& P : Lib)
		{
			const UAnimSequence* S = Cast<UAnimSequence>(P.Anim.Get());
			if (!S || Seen.Contains(S) || Store.Num() >= 200) continue;
			const FQBMeas& M = Measure(S, true);
			if (M.Rel < 0.f) continue;
			const bool bMoves = M.RelSpeed >= 200.f;
			if (bMoving != bMoves || (!bMoving && M.RelSpeed >= 165.f)) continue;
			Seen.Add(S);
			FT T{&P, 0.f, 0.f};
			float Cost = Bonus;
			// (in the frame its root has where it starts from, as the root drive takes it: its hips there, the way its hand goes
			// at the release, its run into it)
			const float From = FMath::Max(0.f, M.Rel - W);
			const float Yf = M.YawAt(From);
			// (its own wind-up - the hand's first move to its release - inside the sim's, so none of it is skipped)
			if (M.Onset >= 0.f) Cost += FMath::Max(0.f, (M.Rel - M.Onset) - W - 0.03f) / 0.1f;
			const float HipsL = M.HipsAt(From) - Yf, BearL = M.Bearing - Yf;
			// his body turns into the throw over the wind-up (35 deg at most, 45 on the move) so its release goes on the line;
			// the aim layer takes what is left
			const float Turn = FMath::Clamp(DYaw(Y0 + BearL, LineYaw), bMoving ? -45.f : -35.f, bMoving ? 45.f : 35.f);
			T.Yaw = Y0 + Turn;
			T.Resid = DYaw(T.Yaw + BearL, LineYaw);
			if (bMoving)
			{
				// on the move: the capture whose run goes the way he runs, at his speed
				const float TravL = YawOf(M.RelTravel) - Yf;
				Cost += (Sp > 50.f ? FMath::Abs(DYaw(T.Yaw + TravL, YawOf(V))) / 30.f : 0.f) + FMath::Abs(M.RelSpeed - Sp) / 150.f + FMath::Abs(T.Resid) / 20.f + FMath::Abs(Turn) / 60.f;
			}
			else
			{
				// set feet: the capture whose hips start where his are
				Cost += FMath::Abs(DYaw(Y0 + HipsL, HipsNow)) / 30.f + FMath::Abs(T.Resid) / 20.f + FMath::Abs(Turn) / 60.f;
				if (K == ThrowKind::Away && (P.Name.Contains(TEXT("backFoot")) || P.Name.Contains(TEXT("BackFoot")))) Cost -= 0.5f;
			}
			Store.Add(T);
			Cands.Emplace(Cost, nullptr);
		}
	};
	const FAthleteAssets::FPackClip* Shovel = nullptr;
	if (K == ThrowKind::Shovel)
	{
		const TArray<FAthleteAssets::FPackClip>& L = Sp > 150.f && A.PackShovelMove.Num() ? A.PackShovelMove : A.PackShovelSet.Num() ? A.PackShovelSet : A.PackShovelMove;
		if (L.Num()) Shovel = &L[FMath::Abs(Seq) % L.Num()];
		Why = TEXT("shovel");
	}
	else if (K == ThrowKind::Move)
	{
		for (const TArray<FAthleteAssets::FPackClip>* L : {&A.PackThrowsRollR, &A.PackThrowsRollL, &A.PackThrowsSet, &A.PackThrowsQuick, &A.PackThrowsDeep}) Consider(*L, 0.f, true);
		Why = TEXT("on the move");
	}
	else
	{
		const TArray<FAthleteAssets::FPackClip>& Own = K == ThrowKind::Quick ? A.PackThrowsQuick : K == ThrowKind::Deep ? A.PackThrowsDeep : A.PackThrowsSet;
		Consider(Own, 0.f, false);
		for (const TArray<FAthleteAssets::FPackClip>* L : {&A.PackThrowsSet, &A.PackThrowsQuick, &A.PackThrowsDeep}) Consider(*L, 0.6f, false);
		Why = K == ThrowKind::Quick ? TEXT("quick") : K == ThrowKind::Deep ? TEXT("deep") : K == ThrowKind::Away ? TEXT("away") : TEXT("set");
	}
	for (int32 i = 0; i < Cands.Num(); ++i) Cands[i].Value = &Store[i];
	const FT* Pick = PickCost(Cands, Seq, 0.35f);
	UAnimSequence* Clip = Pick ? Cast<UAnimSequence>(Pick->P->Anim.Get()) : Shovel ? Cast<UAnimSequence>(Shovel->Anim.Get()) : nullptr;
	if (!Clip)
	{
		UE_LOG(LogTemp, Warning, TEXT("TAG qb throw #%d: no %s capture loaded"), Player ? Player->number : -1, Why);
		QB.Throw = nullptr;
		return;
	}
	const FQBMeas& M = Measure(Clip, true);
	const float Rel = M.Rel >= 0.f ? M.Rel : (Shovel ? Shovel->Start + 7.f / 30.f : 0.3f);
	QB.Throw = Clip;
	QB.ThrowRel = Rel;
	QB.ThrowOnset = M.Onset >= 0.f ? M.Onset : FMath::Max(0.f, Rel - W);
	// (released on its own frame at the sim's release, at its own speed: from Rel - W; a capture with less run-in than that
	// starts later, from its first frame)
	QB.ThrowFrom = FMath::Max(0.f, Rel - W);
	QB.ThrowBearing = M.Rel >= 0.f ? M.Bearing - M.YawAt(QB.ThrowFrom) : 0.f; // (off its root where it starts from)
	QB.AimBase = Pick ? FMath::Clamp(Pick->Resid, -35.f, 35.f) : 0.f;
	QB.AimNow = 0.f;
	const float WantYaw = Pick ? Pick->Yaw : Y0;
	QB.ThrowYaw = WantYaw;
	OneShotKeyT = Rel; // (the telemetry's key moment: OneShotKeyIn)
	// the throw over his footwork (upper body) when he is moving into it on a capture of his own - the legs keep stepping
	// until the throw's plant - else the whole body
	const UAnimSequence* Legs = QB.Clip.Get();
	QB.bSplit = K != ThrowKind::Move && K != ThrowKind::Shovel && UpperBody && Legs && CurrentClip == Legs && Sp > 90.f &&
		(QB.State == QMove || QB.State == QCont || QB.State == QDrop || QB.State == QEscape);
	const double StartTs = F.ThrowAt - (Rel - QB.ThrowFrom);
	if (QB.bSplit)
	{
		QBStartUpper(Clip, QB.ThrowFrom, StartTs, 1);
		// (his legs' capture goes on to the throw's plant, its root now bent onto the sim's path of the throw's step)
		if (UAnimSequence* LegClip = QB.Clip.Get(); LegClip && static_cast<tag::QbAct>(F.Act) == tag::QbAct::Throw)
		{
			const float Cn = QB.From + static_cast<float>(F.Ts - QB.StartTs) * QB.Rate;
			const float Ce = FMath::Min(LegClip->GetPlayLength(), Cn + static_cast<float>(FMath::Max(0.05, F.ThrowAt - 0.2 - F.Ts)) * QB.Rate);
			QBRootBegin(LegClip, Cn, Ce, F.To, 0.f, false);
		}
	}
	QBEndAct(TEXT("throw"));
	QB.Kind = Why;
	QB.State = QThrow;
	UE_LOG(LogTemp, Display, TEXT("TAG qb throw #%d %s: %s, wind-up %.2f s (the capture's hands from %.2f to its release %.2f: %.2f s), from %.2f at rate 1, turned %+.0f deg, aim %+.0f, %.1f m/s%s"),
		Player ? Player->number : -1, Why, *GetNameSafe(Clip), W, QB.ThrowOnset, Rel, Rel - QB.ThrowOnset, QB.ThrowFrom, DYaw(Y0, WantYaw), QB.AimBase, Sp / 100.f,
		QB.bSplit ? *FString::Printf(TEXT(", upper body over %s"), *GetNameSafe(Legs)) : TEXT(""));
}

bool AAthlete::DriveQB(const FVector& Location, const FVector& VelWorld, float SpeedCm, float DeltaTime, const FString& Anim)
{
	FAthleteAssets& A = FAthleteAssets::Get();
	const FQBFeed& F = QBFeed;
	UTagRetargetAnimInstance* RI = MHBody ? Cast<UTagRetargetAnimInstance>(MHBody->GetAnimInstance()) : nullptr;
	const bool bFeed = Player && Player->pos == tag::Pos::QB && F.Frame == GFrameCounter && !bPreSnap && bLiveF;
	if (!bFeed || QB.Serial != F.Serial)
	{
		if (QB.State != QOff) QBEndAct(TEXT("play over"));
		const uint64 Was = QB.Serial;
		QB = FQBRun();
		QB.Serial = bFeed ? F.Serial : Was;
		if (RI) { RI->UpperW = 0.f; RI->Proc.AimYawDeg = 0.f; }
		if (UpperBody) UpperBody->SetComponentTickEnabled(false);
		if (!bFeed) return false;
	}
	FQBLib& L = FQBLib::Get();
	L.Ensure();
	QBTickUpper(DeltaTime);
	const double Ts = F.Ts;
	static int32 GPick = 0;
	// someone else's capture has him (a play-action fake, a handoff, a toss, a spike: two-man or held captures): theirs
	if (OneShot && OneShotLeft > 0.f && (bOneShotPA || bOneShotRep || bOneShotCatch || bOneShotDrop))
	{
		if (QB.State != QOff) { QBEndAct(TEXT("another capture")); QB.State = QOff; QB.bYaw = false; QB.bRoot = QB.bRootHold = false; }
		return false;
	}
	// this action's measures: his body off the sim's man, the planted feet's slide as shown, the stride warp
	if (QB.State != QOff)
	{
		const float Wp = static_cast<float>(VisOffset.Size2D());
		QB.WarpMax = FMath::Max(QB.WarpMax, Wp);
		QB.WarpSum += Wp;
		++QB.WarpN;
		QB.Slide += LastSlideShown;
		if (RI) QB.StrideDev = FMath::Max(QB.StrideDev, FMath::Abs(RI->Proc.StrideScale - 1.f));
	}
	// the clip under way on the sim's clock (a stance loops on its own), its root carrying him where it drives him
	auto PlayNow = [&]() -> bool
	{
		UAnimSequence* C = QB.Clip.Get();
		if (!C) return false;
		if (QB.bLoop)
		{
			PlayClip(C, true, QB.Rate, QB.From);
			QBRootTick(0.f, DeltaTime, Location);
		}
		else
		{
			float Ct = FMath::Clamp(QB.From + static_cast<float>(Ts - QB.StartTs) * QB.Rate, 0.f, FMath::Max(0.f, C->GetPlayLength() - 1.f / 30.f));
			// (the throw never runs backwards when the sim's release moves later: it holds until its clock catches up)
			if (C == QB.Throw.Get()) { Ct = FMath::Max(Ct, QB.ThrowShownT); QB.ThrowShownT = Ct; }
			PlayClip(C, false, 0.f, Ct);
			if (UAnimSingleNodeInstance* SI = Body->GetSingleNodeInstance(); SI && CurrentClip == C) SI->SetPosition(Ct, false);
			QBRootTick(Ct, DeltaTime, Location);
		}
		bRepClip = true; // (his captures hold the ball themselves: no hands pulled to it)
		return true;
	};
	// ---- the throw: committed, its wind-up from t0
	if (F.bPending && QB.ThrowT0 != F.ThrowT0) QBStartThrow(Location, SpeedCm);
	if (F.bReleased && !QB.bReleased && (QB.State == QThrow || QB.State == QFollow))
	{
		QB.bReleased = true;
		QB.State = QFollow;
	}
	// the throw's clock on the sim's release as it is now: pendingThrow's at while it is pending, the release itself once
	// the ball is out. A hit as he throws (PlaySim "hitthrow", the hit in the last 0.12 s) puts the ball out at the hit, up to
	// 0.12 s before the at the wind-up was started on: the arm is taken on to its release frame then, through a 0.1 s
	// crossfade, instead of letting go of a ball already 0.1 s gone (the full gate's feel test: +118 ms off the ball)
	if ((QB.State == QThrow || QB.State == QFollow) && QB.Throw.IsValid())
	{
		const double AtNow = F.bReleased && F.RelT >= 0.0 ? F.RelT : F.bPending && F.ThrowT0 == QB.ThrowT0 ? F.ThrowAt : QB.ThrowAt;
		const double Shift = AtNow - QB.ThrowAt;
		if (FMath::Abs(Shift) > 1e-3)
		{
			QB.ThrowAt = AtNow;
			if (QB.Clip.Get() == QB.Throw.Get()) QB.StartTs += Shift; // (the clip on the body runs on the same clock)
			if (QB.Upper.Get() == QB.Throw.Get()) QB.UpperTs += Shift;
			if (Shift < 0.0 && RI)
			{
				RI->Proc.BlendTime = 0.1f;
				++RI->Proc.ClipSerial;
			}
			UE_LOG(LogTemp, Display, TEXT("TAG qb throw #%d: its release moved %+.0f ms (%s)"), Player ? Player->number : -1, Shift * 1000.0,
				F.bReleased ? (Shift < 0.0 ? TEXT("the ball out early: a hit as he throws") : TEXT("the ball out")) : TEXT("the sim's planned release"));
		}
	}
	// (a wind-up called off with the ball still in his hands: the pump)
	if (QB.State == QThrow && !F.bPending && !F.bReleased && bHasBallF && !QB.bPump) QBPump();
	if (QB.State == QThrow || QB.State == QFollow)
	{
		UAnimSequence* T = QB.Throw.Get();
		if (!T) { QB.State = QOff; return false; }
		const double StartTs = QB.ThrowAt - (QB.ThrowRel - QB.ThrowFrom);
		const float ClipT = QB.ThrowFrom + static_cast<float>(Ts - StartTs);
		const float Len = T->GetPlayLength();
		// the aim: the trunk turned the rest of the way to the man it is going to (switched late: the new man) by the release,
		// eased in over the wind-up and out after the follow-through
		if (!QB.bReleased)
		{
			const FVector ToT = Flat(F.Target - GetActorLocation());
			const float Line = ToT.Size() > 50.0 ? YawOf(ToT) : QB.YawW;
			// (where his release goes as the capture turns him: its bearing off the frame it started in, that frame where the
			// root drive will have him at the release)
			const float RelYaw = QB.bRoot && QB.Clip.Get() == T ? QB.RootYaw0 + QB.RootWr : QB.ThrowYaw;
			const float Need = FMath::Clamp(DYaw(RelYaw + QB.ThrowBearing, Line), -40.f, 40.f);
			const float Left = static_cast<float>(QB.ThrowAt - Ts) - 0.05f;
			const float Step = Left > DeltaTime ? DeltaTime / Left : 1.f;
			QB.AimNow += (Need - QB.AimNow) * FMath::Clamp(Step, 0.f, 1.f);
		}
		else if (ClipT > QB.ThrowRel + 0.25f) QB.AimNow = FMath::FInterpTo(QB.AimNow, 0.f, DeltaTime, 4.f);
		if (RI) RI->Proc.AimYawDeg = QB.AimNow;
		// the follow-through plays out; then he is free (never a stance from before the snap)
		// (or walked away from it: the follow-through's root stays on the throw's step - over 1 m off a sim's man walking on in 93
		// of 699 follow-throughs, s5b)
		const bool bRunOff = QB.bReleased && ClipT > QB.ThrowRel + 0.35f && (SpeedCm > 320.f || FVector::Dist2D(GetActorLocation(), Location) > 100.f);
		if (ClipT >= Len - 0.07f || bRunOff)
		{
			QBEndAct(bRunOff ? TEXT("runs off") : TEXT("follow-through done"));
			QB.State = QOff;
			QB.bYaw = false;
			QB.bRoot = QB.bRootHold = false;
			QB.Throw = nullptr;
			QB.UpperWant = 0.f;
			if (RI) RI->Proc.AimYawDeg = 0.f;
			CurrentAnim.Reset();
			return false;
		}
		// (a capture with less run-in than the wind-up: what he was doing goes on until it starts; split, the legs stay on
		// his footwork until the throw's plant)
		const bool bWait = QB.bSplit ? (!QB.bLegsOn && Ts < QB.ThrowAt - 0.2) : Ts < StartTs;
		if (bWait) return PlayNow() || true;
		if (QB.Clip.Get() != T)
		{
			// the throw on the whole body from here, its root carrying him to the sim's end of the throw's step, turned into it
			const float WantYaw = QB.ThrowYaw;
			QB.Clip = T;
			QB.bLoop = false;
			QB.Rate = 1.f;
			QB.From = FMath::Max(0.f, ClipT);
			QB.StartTs = Ts;
			PlayClip(T, false, 0.f, QB.From);
			if (RI) RI->Proc.BlendTime = 0.2f;
			const FVector WantW = static_cast<tag::QbAct>(F.Act) == tag::QbAct::Throw ? F.To : Location;
			QBRootBegin(T, QB.From, FMath::Max(QB.From + 0.05f, QB.ThrowRel), WantW, DYaw(GetActorRotation().Yaw, WantYaw), true);
			if (QB.bSplit) { QB.bLegsOn = true; QB.UpperWant = 0.f; } // (the legs on the throw now: the same clip, the same frame - the upper layer goes)
		}
		return PlayNow() || true;
	}
	if (RI) RI->Proc.AimYawDeg = FMath::FInterpTo(RI->Proc.AimYawDeg, 0.f, DeltaTime, 6.f);
	if (!bHasBallF) { if (QB.State != QOff) { QBEndAct(TEXT("no ball")); QB.State = QOff; QB.bRoot = QB.bRootHold = false; } return false; }
	using tag::QbAct;
	const QbAct Act = static_cast<QbAct>(F.Act);
	const float Y = GetActorRotation().Yaw; // (his captures turn him: the frame each new one starts in is where he faces now)
	// set: a pocket stance whose hips start where his are (the settle out of a step is the crossfade's), his own of those
	auto StartStance = [&](uint8 State, const TCHAR* Kind, const TCHAR* Why)
	{
		const float HipsNow = QBHipsYaw();
		TArray<TPair<float, const FQBClip*>> Cands;
		for (const FQBClip& C : L.Idles) Cands.Emplace(FMath::Abs(DYaw(Y + Measure(C.Seq.Get()).HipsAt(0.f), HipsNow)) / 20.f, &C);
		if (const FQBClip* C = PickCost(Cands, SigBase(SigMove), 1.f))
		{
			QB.Kind = Kind;
			QBStart(C->Seq.Get(), true, 1.f + StyleJitter * 0.05f, FMath::Frac(Player->id * 0.37f) * 1.2f, State, 1e9, Why);
			QBRootHold(Location);
		}
	};
	// ---- the pump fake on the whole body, then his stance
	if (QB.State == QPump)
	{
		if (Ts < QB.EndTs && QB.Clip.IsValid()) return PlayNow() || true;
		StartStance(QSet, TEXT("set after the pump"), TEXT("pump done"));
		QB.ActN = F.ActN;
	}
	// ---- a new action from the sim
	const bool bNew = F.ActN != QB.ActN;
	// (the sim's way out of the pocket - a tuck, an escape to a run - is committed open-ended, cont: the sim steers him on it,
	// PlaySim::startScramble. It is not the human's stick: his escape capture all the same. Read as the stick's, it was
	// never started - none in 14 games - and a stance from before it held him while the sim's man ran 5-16 m away, s5b)
	const bool bEscapeAct = Act == QbAct::Tuck || Act == QbAct::EscapeRun;
	if (bNew && (!F.bCont || bEscapeAct) && Act != QbAct::None && Act != QbAct::Throw && Act != QbAct::Pump)
	{
		const bool bSameReplan = QB.State == QDrop && Act == QbAct::Drop;
		QB.ActN = F.ActN;
		QB.ActT0 = F.ActT0;
		QB.bBraced = false;
		if (bSameReplan)
		{
			// (bumped off the drop's path: the same capture, its end bent onto the sim's new path from where the body is)
			if (UAnimSequence* C = QB.Clip.Get())
			{
				const float Ct = QB.From + static_cast<float>(Ts - QB.StartTs) * QB.Rate;
				QBRootBegin(C, Ct, FMath::Max(Ct + 0.05f, QB.RootCEnd), F.To, 0.f, false);
			}
		}
		else if (bEscapeAct && F.ActDur <= 1e-3)
		{
			// (a human over the line of scrimmage with it: no committed path to lay a capture on - his running, as the stick has him)
			if (QB.State != QOff) QBEndAct(TEXT("runs"));
			QB.State = QOff;
			QB.bYaw = false;
			QB.bRoot = QB.bRootHold = false;
		}
		else if (Act == QbAct::Drop && F.Drop != static_cast<uint8>(tag::QbDrop::PA))
		{
			// the drop: of the captures of his step count (a boot's rollouts: the side he goes), the one whose depth is the sim's
			// and whose set, played from where it stands at the snap's end, comes on his plant at its own pace
			const bool bUC = F.Drop >= static_cast<uint8>(tag::QbDrop::UC1) && F.Drop <= static_cast<uint8>(tag::QbDrop::UC7);
			const float SimT = static_cast<float>(FMath::Max(0.1, F.DropPlantT - F.DropT0));
			const FVector Dp = Flat(F.To - F.From);
			const float HipsNow = QBHipsYaw();
			// (the drop of his step count; from the gun the under-centre drop of the same count too, from where its snap ends -
			// the gun's deeper drops are filmed from a quarterback already side-on)
			const uint8 UcTwin = F.Drop == static_cast<uint8>(tag::QbDrop::SG1) ? static_cast<uint8>(tag::QbDrop::UC1)
				: F.Drop == static_cast<uint8>(tag::QbDrop::SG3) ? static_cast<uint8>(tag::QbDrop::UC3) : F.Drop == static_cast<uint8>(tag::QbDrop::SG5) ? static_cast<uint8>(tag::QbDrop::UC5) : 255;
			struct FDropFit { float E0, Yaw; };
			TArray<FDropFit> Fits;
			Fits.Reserve(L.Drops.Num());
			TArray<TPair<float, const FQBClip*>> Cands;
			for (int32 Pass = 0; Pass < 2 && !Cands.Num(); ++Pass)
				for (const FQBClip& C : L.Drops)
				{
					const bool bTwin = C.Kind == UcTwin;
					if (Pass == 0 && C.Kind != F.Drop && !bTwin) continue;
					if (Pass == 1 && (C.Kind == static_cast<uint8>(tag::QbDrop::Boot)) != (F.Drop == static_cast<uint8>(tag::QbDrop::Boot))) continue;
					const FQBMeas& M = Measure(C.Seq.Get());
					const bool bCapUC = C.Kind >= static_cast<uint8>(tag::QbDrop::UC1) && C.Kind <= static_cast<uint8>(tag::QbDrop::UC7);
					const float E0 = bCapUC ? 0.18f : FMath::Clamp(M.SetT - 0.1f - SimT, 0.f, M.MoveOnset);
					const float CapT = FMath::Max(0.1f, M.SetT - 0.1f - E0);
					const FVector Tr = Flat(RootRel(C.Seq.Get(), E0, M.SetT).GetLocation());
					// its path laid on the sim's: the frame it starts in faces where that puts it; the body turns into that
					const float Fy = Dp.Size2D() > 50.0 && Tr.Size2D() > 30.0 ? YawOf(Dp) - YawOf(Tr) : Y;
					const float HipsGap = DYaw(Fy + M.HipsAt(E0) - M.YawAt(E0), HipsNow);
					float Cost = FMath::Abs(static_cast<float>(Tr.Size2D()) - F.DropDepthCm) / 60.f + FMath::Abs(FMath::Loge(CapT / SimT)) / 0.2f + FMath::Abs(HipsGap) / 60.f
						+ (Pass ? 2.f : 0.f) + (bTwin ? 0.3f : 0.f);
					Fits.Add({E0, Fy});
					Cands.Emplace(Cost, &C);
				}
			TMap<const FQBClip*, FDropFit> FitOf;
			for (int32 i = 0; i < Cands.Num(); ++i) FitOf.Add(Cands[i].Value, Fits[i]);
			if (const FQBClip* C = PickCost(Cands, SigSeq(SigDrop, GPick++), 0.4f))
			{
				const FQBMeas& M = Measure(C->Seq.Get());
				const FDropFit Fit = FitOf.FindRef(C);
				const float E0 = Fit.E0;
				const float Rate = FMath::Clamp((M.SetT - 0.1f - E0) / SimT, 0.8f, 1.25f);
				const float From = E0 + static_cast<float>(FMath::Max(0.0, Ts - F.DropT0)) * Rate;
				QB.Kind = TEXT("drop");
				QBStart(C->Seq.Get(), false, Rate, From, QDrop, F.DropT0 + FMath::Min(M.Len - 0.07f - E0, M.SetT - E0 + 0.5f) / Rate, TEXT("new action"));
				QBRootBegin(C->Seq.Get(), From, FMath::Max(From + 0.05f, M.SetT - 0.1f), F.To, 0.f, false, true, Fit.Yaw);
				UE_LOG(LogTemp, Display, TEXT("TAG qb drop #%d %s: %s, depth %.0f cm (sim %.0f), set %.2f s from %.2f at rate %.2f (sim plant %.2f s), opens %+.0f deg, hips off %+.0f, turns %+.0f"), Player->number,
					UTF8_TO_TCHAR(tag::qbDropName(static_cast<tag::QbDrop>(F.Drop))), *C->Name, RootRel(C->Seq.Get(), E0, M.SetT).GetLocation().Size2D(), F.DropDepthCm, M.SetT, E0, Rate, SimT,
					DYaw(Y, Fit.Yaw), DYaw(Fit.Yaw + M.HipsAt(E0) - M.YawAt(E0), HipsNow), M.RootTurn);
			}
		}
		else if (IsMove(Act) || Act == QbAct::Drop || Act == QbAct::Tuck || Act == QbAct::EscapeRun)
		{
			// a pocket move (and the rest of a play-action's drop): the capture that goes his path's way off where he faces, as
			// far, in about as long, starting about as fast; its root carries him, bent onto the path's end. A way out of the
			// pocket (tuck, escape to a run): the captures that end running.
			const bool bRunOut = Act == QbAct::Tuck || Act == QbAct::EscapeRun;
			const TArray<FQBClip>& Pool = bRunOut ? L.Escapes : L.Moves;
			const float Dur = static_cast<float>(FMath::Max(0.2, F.ActDur - FMath::Max(0.0, Ts - F.ActT0)));
			const FVector Rem = Flat(F.To - Location);
			const float RemLen = static_cast<float>(Rem.Size());
			const float V0 = static_cast<float>(Flat(F.V0).Size()), V1 = static_cast<float>(Flat(F.V1).Size());
			TArray<TPair<float, const FQBClip*>> Cands;
			for (const FQBClip& C : Pool)
			{
				const FQBMeas& M = Measure(C.Seq.Get());
				const float End = bRunOut ? M.Len - 0.07f : FMath::Max(0.3f, FMath::Min(M.Len - 0.07f, M.SetT + 0.1f));
				const FVector Tr = M.RootAt(End);
				const float Tl = static_cast<float>(Tr.Size2D());
				// (its length: what the steps' scale cannot take, 0.6-1.3, costs most)
				const float LenK = RemLen > 20.f && Tl > 20.f ? FMath::Loge(Tl / RemLen) : 0.f;
				const float LenOut = FMath::Max(0.f, LenK - FMath::Loge(1.f / 0.6f)) + FMath::Max(0.f, -LenK - FMath::Loge(1.3f));
				float Cost = FMath::Abs(FMath::Loge(FMath::Max(0.2f, End) / Dur)) / 0.3f + LenOut / 0.15f + FMath::Abs(LenK) / 1.2f
					+ (RemLen <= 20.f || Tl <= 20.f ? FMath::Abs(Tl - RemLen) / 40.f : 0.f) + FMath::Abs(M.SpeedAt(0.f) - V0) / 150.f;
				if (RemLen > 30.f && Tl > 20.f) Cost += FMath::Abs(DYaw(Y + YawOf(Tr), YawOf(Rem))) / 20.f;
				if (bRunOut) Cost += FMath::Abs(M.SpeedAt(End) - V1) / 200.f;
				Cands.Emplace(Cost, &C);
			}
			if (const FQBClip* C = PickCost(Cands, SigSeq(SigMove, GPick++), 0.3f))
			{
				const FQBMeas& M = Measure(C->Seq.Get());
				const float End = bRunOut ? M.Len - 0.07f : FMath::Max(0.3f, FMath::Min(M.Len - 0.07f, M.SetT + 0.1f));
				const float Rate = FMath::Clamp(End / Dur, 0.75f, 1.33f);
				QB.Kind = ActName(Act);
				QBStart(C->Seq.Get(), false, Rate, 0.f, bRunOut ? QEscape : QMove, Ts + FMath::Min(M.Len - 0.07f, End + 0.3f) / Rate, TEXT("new action"));
				QBRootBegin(C->Seq.Get(), 0.f, End, F.To, 0.f, false);
				UE_LOG(LogTemp, Display, TEXT("TAG qb move #%d %s: %s, %.0f cm in %.2f s (sim %.0f cm in %.2f s) at rate %.2f, way off %+.0f deg, turns %+.0f"), Player->number,
					ActName(Act), *C->Name, M.RootAt(End).Size2D(), End, RemLen, Dur, Rate, DYaw(Y + YawOf(M.RootAt(End)), YawOf(Rem)), M.Yaw.Num() ? M.Yaw[M.At(End)] : 0.f);
			}
		}
		// (set or reset: a capture of a step or a drop under way ends still on its own - it goes into the stance at its end)
		else if ((Act == QbAct::Set || Act == QbAct::Reset) && QB.State != QSet && QB.State != QPump &&
			!((QB.State == QMove || QB.State == QDrop || QB.State == QBrace) && Ts < QB.EndTs && QB.Clip.IsValid()))
			StartStance(QSet, ActName(Act), TEXT("new action"));
	}
	// (a human's pump: the sim labels him Pump while the pump capture plays; set again after it)
	if (Act == QbAct::Pump && QB.State == QOff) StartStance(QSet, TEXT("set after the pump"), TEXT("pump label"));
	// ---- a human's stick in the pocket: continuous (still, starting, moving, stopping)
	// (running at 3 m/s or more: his scramble loops below, not the pocket's jogs)
	if (F.bCont && SpeedCm >= 300.f && QB.State == QCont) { QBEndAct(TEXT("runs")); QB.State = QOff; QB.bYaw = false; }
	if (F.bCont && (Act == QbAct::Set || IsMove(Act)) && MHBody && SpeedCm < (QB.State == QCont ? 300.f : 260.f))
	{
		if (QB.State != QCont)
		{
			QBEndAct(TEXT("the stick"));
			QB.State = QCont;
			QB.Kind = TEXT("stick");
			QB.ContRole = 3;
			QB.bContMoving = false;
			QB.ContSince = Ts;
			QB.bRoot = QB.bRootHold = false;
			QB.YawW = Y; // (he keeps facing as he faces: the stick moves him, the loops go his way off it)
			QB.bYaw = true;
		}
		QB.ActN = F.ActN;
		const bool bMoving = SpeedCm > (QB.bContMoving ? 35.f : 60.f);
		const float VelYaw = YawOf(VelWorld);
		const float HipsNow = QBHipsYaw();
		if (bMoving && !QB.bContMoving)
		{
			// a start out of the stand: the pack's start whose first steps go his way off where he faces, if one does
			QB.bContMoving = true;
			TArray<TPair<float, const FQBClip*>> Cands;
			for (const FQBClip& C : L.Starts)
			{
				const FQBMeas& M = Measure(C.Seq.Get());
				const float Way = DYaw(Y + YawOf(M.RootAt(0.4f)), VelYaw);
				if (FMath::Abs(Way) < 35.f) Cands.Emplace(FMath::Abs(Way) / 25.f + FMath::Abs(DYaw(Y + M.HipsAt(0.f), HipsNow)) / 45.f, &C);
			}
			if (const FQBClip* C = PickCost(Cands, GPick++, 0.2f))
			{
				QB.ContRole = 1;
				QB.Kind = TEXT("stick start");
				QBStart(C->Seq.Get(), false, 1.f, 0.f, QCont, Ts + FMath::Min(0.6f, Measure(C->Seq.Get()).Len - 0.07f), TEXT("start"));
			}
			else QB.ContRole = 0;
		}
		else if (!bMoving && QB.bContMoving)
		{
			// a stop into the stand: the pack's stop going his last way
			QB.bContMoving = false;
			TArray<TPair<float, const FQBClip*>> Cands;
			const float LastYaw = YawOf(LastVelW);
			for (const FQBClip& C : L.Stops)
			{
				const FQBMeas& M = Measure(C.Seq.Get());
				const float Way = DYaw(Y + YawOf(M.RootAt(M.Len) - M.RootAt(FMath::Max(0.f, M.Len - 0.9f))), LastYaw);
				if (FMath::Abs(Way) < 40.f) Cands.Emplace(FMath::Abs(Way) / 25.f, &C);
			}
			const FQBClip* C = LastVelW.Size2D() > 120.f ? PickCost(Cands, GPick++, 0.2f) : nullptr;
			if (C)
			{
				QB.ContRole = 2;
				QB.Kind = TEXT("stick stop");
				QBStart(C->Seq.Get(), false, 1.f, FMath::Max(0.f, Measure(C->Seq.Get()).Len - 0.9f), QCont, Ts + FMath::Min(0.9f, Measure(C->Seq.Get()).Len - 0.07f), TEXT("stop"));
			}
			else QB.ContRole = 3;
		}
		if ((QB.ContRole == 1 || QB.ContRole == 2) && QB.Clip.IsValid() && Ts < QB.EndTs)
		{
			// (on the follower, as the loops: the stick moves him, the capture's steps are steered at it)
			const float Ct = QB.From + static_cast<float>(Ts - QB.StartTs);
			PlayClip(QB.Clip.Get(), false, 1.f, QB.From);
			(void)Ct;
			bRepClip = true;
			return true;
		}
		if (bMoving && A.QBWalks.Clips.Num())
		{
			// moving: the pack's quarterback walk or jog that goes his way (the old pocket choice, now only under the stick)
			QB.ContRole = 0;
			const bool bJog = A.QBJogs.Clips.Num() && (QBWalk >= 100 ? SpeedCm > 170.f : SpeedCm > 230.f);
			const FAthleteAssets::FWalkSet& Set = bJog ? A.QBJogs : A.QBWalks;
			const FVector VelCS = MHBody->GetComponentTransform().InverseTransformVectorNoScale(Flat(VelWorld).GetSafeNormal());
			const int32 Cur = QBWalk >= 100 ? QBWalk - 100 : QBWalk;
			const bool bSameSet = QBWalk >= 0 && (QBWalk >= 100) == bJog && Set.Clips.IsValidIndex(Cur);
			QBWalkT += DeltaTime;
			int32 Best = bSameSet ? Cur : -1;
			float BestDot = bSameSet ? static_cast<float>(FVector::DotProduct(Set.Dir[Cur], VelCS)) + (QBWalkT < 0.5f ? 2.f : 0.25f) : -2.f;
			for (int32 i = 0; i < Set.Clips.Num(); ++i)
			{
				const float Dot = static_cast<float>(FVector::DotProduct(Set.Dir[i], VelCS));
				if (Dot > BestDot) { BestDot = Dot; Best = i; }
			}
			if (Best >= 0)
			{
				if (Best != Cur || !bSameSet) QBWalkT = 0.f;
				QBWalk = Best + (bJog ? 100 : 0);
				bRepClip = true;
				QB.Clip = Set.Clips[Best].Get();
				QB.bLoop = true;
				PlayClip(Set.Clips[Best].Get(), true, FMath::Clamp(SpeedCm / FMath::Max(Set.Speed[Best], 1.f), 0.5f, 1.2f));
				return true;
			}
		}
		QBWalk = -1;
		if (!bMoving)
		{
			// still: a pocket stance
			if (QB.ContRole != 3 || !QB.Clip.IsValid() || !L.Idles.ContainsByPredicate([&](const FQBClip& C) { return C.Seq.Get() == QB.Clip.Get(); }))
			{
				QB.ContRole = 3;
				TArray<TPair<float, const FQBClip*>> Cands;
				for (const FQBClip& C : L.Idles) Cands.Emplace(FMath::Abs(DYaw(Y + Measure(C.Seq.Get()).HipsAt(0.f), HipsNow)) / 20.f, &C);
				if (const FQBClip* C = PickCost(Cands, SigBase(SigMove), 1.f))
				{
					QBStart(C->Seq.Get(), true, 1.f, FMath::Frac(Player->id * 0.37f) * 1.2f, QCont, 1e9, TEXT("still"));
					QB.Kind = TEXT("stick still");
				}
			}
			if (QB.Clip.IsValid()) { PlayClip(QB.Clip.Get(), true, QB.Rate, QB.From); bRepClip = true; return true; }
		}
	}
	// ---- a stance holds him where his body is, closing at most 35 cm onto the sim's man (QBRootHold): while he is set that man
	// is never more than a settle away. Over 1 m away, the sim has him going on something this machine has no action for (a
	// designed run, a carrier made without one): the pocket is over, his running from here
	if ((QB.State == QSet || QB.State == QBrace) && FVector::Dist2D(GetActorLocation(), Location) > 100.f)
	{
		UE_LOG(LogTemp, Display, TEXT("TAG qb #%d: the sim's man %.0f cm from his stance (act %s, sim act n %d), his running from here"), Player->number,
			FVector::Dist2D(GetActorLocation(), Location), ActName(Act), F.ActN);
		QBEndAct(TEXT("the sim's man away"));
		QB.State = QOff;
		QB.bYaw = false;
		QB.bRoot = QB.bRootHold = false;
		CurrentAnim.Reset();
	}
	// ---- a free man about to arrive and the sim keeps him set: he braces for it
	if (QB.State == QSet && !QB.bBraced && L.Brace.IsValid() && F.RushEta < 0.45f && FVector::Dist2D(F.RushAt, Location) < 320.f && (Act == QbAct::Set || Act == QbAct::Reset))
	{
		QB.bBraced = true;
		QB.Kind = TEXT("brace");
		QBStart(L.Brace.Get(), false, 1.f, 0.f, QBrace, Ts + L.Brace->GetPlayLength() - 0.07f, TEXT("brace"));
		QBRootHold(GetActorLocation());
		UE_LOG(LogTemp, Display, TEXT("TAG qb brace #%d: a free rusher %.2f s off, %.0f cm"), Player->number, F.RushEta, FVector::Dist2D(F.RushAt, Location));
	}
	// ---- the clip under way
	if (QB.State == QDrop || QB.State == QMove || QB.State == QEscape || QB.State == QBrace)
	{
		if (Ts < QB.EndTs && QB.Clip.IsValid()) return PlayNow() || true;
		// over: an escape hands him to his running (below); a step, a drop or a brace to the pocket stance
		const bool bWasEscape = QB.State == QEscape;
		QBEndAct(TEXT("its end"));
		if (bWasEscape) { QB.State = QOff; QB.bYaw = false; QB.bRoot = QB.bRootHold = false; }
		else StartStance(QSet, TEXT("set after"), TEXT("its end"));
	}
	if (QB.State == QSet && QB.Clip.IsValid()) return PlayNow() || true;
	// ---- out of the pocket with the ball, running: the pack's quarterback scramble (ball in one hand, eyes up), flat out his run
	if (SpeedCm >= 300.f && Anim == TEXT("run") && A.QBScramble.IsValid())
	{
		QB.bYaw = false;
		const bool bFlat = SpeedCm > 600.f && A.QBRun.IsValid();
		UAnimSequence* Rn = bFlat ? A.QBRun.Get() : A.QBScramble.Get();
		QBCarryInto(Rn, 0.25f);
		bRepClip = true;
		PlayClip(Rn, true, FMath::Clamp(SpeedCm / FMath::Max(bFlat ? A.QBRunSpeed : A.QBScrambleSpeed, 1.f), 0.75f, 1.45f));
		return true;
	}
	QB.bYaw = QB.State != QOff;
	return QB.State != QOff;
}
